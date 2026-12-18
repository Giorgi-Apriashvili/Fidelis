#include "fidelis/core/update.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <fstream>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

namespace fidelis::core::update {

namespace {

std::string_view trim_sv(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

std::string to_lower_ascii(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string bytes_to_hex(const uint8_t* data, size_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out.push_back(kHex[data[i] >> 4]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

#ifdef _WIN32
std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}
#endif

// Minimal strict JSON parser for GitHub Releases API payloads.
struct JVal {
  enum class Kind { Null, Bool, Num, Str, Arr, Obj } kind = Kind::Null;
  std::string str;
  std::vector<JVal> arr;
  std::vector<std::pair<std::string, JVal>> obj;

  const JVal* find(std::string_view k) const noexcept {
    if (kind != Kind::Obj) return nullptr;
    for (const auto& [key, val] : obj) if (key == k) return &val;
    return nullptr;
  }
  std::optional<std::string> str_of(std::string_view k) const {
    const auto* v = find(k);
    return (v && v->kind == Kind::Str) ? std::optional<std::string>(v->str) : std::nullopt;
  }
  std::optional<uint64_t> uint_of(std::string_view k) const noexcept {
    const auto* v = find(k);
    if (!v || v->kind != Kind::Num || v->str.empty()) return std::nullopt;
    uint64_t out = 0;
    const auto [p, ec] = std::from_chars(v->str.data(), v->str.data() + v->str.size(), out);
    return (ec == std::errc{} && p == v->str.data() + v->str.size()) ? std::optional<uint64_t>(out) : std::nullopt;
  }
};

struct JParser {
  std::string_view s;
  size_t pos = 0;

  void skip_ws() noexcept {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) ++pos;
  }
  bool consume(char c) noexcept {
    skip_ws();
    if (pos < s.size() && s[pos] == c) { ++pos; return true; }
    return false;
  }
  std::expected<std::string, std::string> parse_str() {
    skip_ws();
    if (pos >= s.size() || s[pos] != '"') return std::unexpected("expected string");
    ++pos;
    std::string out;
    while (pos < s.size()) {
      const char c = s[pos++];
      if (c == '"') return out;
      if (static_cast<unsigned char>(c) < 0x20) return std::unexpected("unescaped control char");
      if (c != '\\') { out.push_back(c); continue; }
      if (pos >= s.size()) return std::unexpected("truncated escape");
      const char e = s[pos++];
      switch (e) {
        case '"': case '\\': case '/': out.push_back(e); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          if (pos + 4 > s.size()) return std::unexpected("truncated unicode escape");
          uint32_t cp = 0;
          const auto [p, ec] = std::from_chars(s.data() + pos, s.data() + pos + 4, cp, 16);
          if (ec != std::errc{} || p != s.data() + pos + 4) return std::unexpected("bad unicode escape");
          pos += 4;
          if (cp < 0x80) out.push_back(static_cast<char>(cp));
          else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          }
          break;
        }
        default: return std::unexpected("unknown escape");
      }
    }
    return std::unexpected("unterminated string");
  }
  std::expected<JVal, std::string> parse_val(int depth = 0) {
    if (depth > 32) return std::unexpected("JSON nesting too deep");
    skip_ws();
    if (pos >= s.size()) return std::unexpected("unexpected end of JSON");
    const char c = s[pos];
    if (c == '"') {
      auto st = parse_str();
      if (!st) return std::unexpected(st.error());
      JVal v; v.kind = JVal::Kind::Str; v.str = std::move(*st); return v;
    }
    if (c == '{') {
      ++pos;
      JVal v; v.kind = JVal::Kind::Obj;
      if (consume('}')) return v;
      for (;;) {
        auto k = parse_str();
        if (!k) return std::unexpected(k.error());
        if (!consume(':')) return std::unexpected("expected ':'");
        auto val = parse_val(depth + 1);
        if (!val) return std::unexpected(val.error());
        v.obj.emplace_back(std::move(*k), std::move(*val));
        if (consume(',')) continue;
        if (consume('}')) return v;
        return std::unexpected("expected ',' or '}'");
      }
    }
    if (c == '[') {
      ++pos;
      JVal v; v.kind = JVal::Kind::Arr;
      if (consume(']')) return v;
      for (;;) {
        auto item = parse_val(depth + 1);
        if (!item) return std::unexpected(item.error());
        v.arr.push_back(std::move(*item));
        if (consume(',')) continue;
        if (consume(']')) return v;
        return std::unexpected("expected ',' or ']'");
      }
    }
    if (s.substr(pos).starts_with("true")) { pos += 4; JVal v; v.kind = JVal::Kind::Bool; return v; }
    if (s.substr(pos).starts_with("false")) { pos += 5; JVal v; v.kind = JVal::Kind::Bool; return v; }
    if (s.substr(pos).starts_with("null")) { pos += 4; return JVal{}; }
    if (c == '-' || (c >= '0' && c <= '9')) {
      const size_t start = pos;
      if (s[pos] == '-') ++pos;
      while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
      if (pos < s.size() && s[pos] == '.') {
        ++pos;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
      }
      if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
        ++pos;
        if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
      }
      if (pos == start) return std::unexpected("invalid number");
      JVal v; v.kind = JVal::Kind::Num; v.str = std::string(s.substr(start, pos - start)); return v;
    }
    return std::unexpected("unexpected token in JSON");
  }
};

std::string_view origin_of(std::string_view url) {
  size_t start = 0;
  if (url.starts_with("https://")) start = 8;
  else if (url.starts_with("http://")) start = 7;
  else return {};
  const size_t end = url.find_first_of("/?#", start);
  if (end == start) return {};
  return url.substr(0, end == std::string_view::npos ? url.size() : end);
}

bool take_segment(std::string_view& path) {
  const size_t slash = path.find('/');
  if (slash == 0 || slash == std::string_view::npos) return false;
  const auto seg = path.substr(0, slash);
  if (seg == "." || seg == "..") return false;
  for (char c : seg) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    if (!ok) return false;
  }
  path.remove_prefix(slash + 1);
  return true;
}

std::string normalized_dir(std::string_view s) {
  const std::string lower = to_lower_ascii(trim_sv(s));
  std::string out;
  for (size_t i = 0; i < lower.size(); ++i) {
    const char c = (lower[i] == '/') ? '\\' : lower[i];
    if (c == '\\' && i > 1 && !out.empty() && out.back() == '\\') continue;
    out.push_back(c);
  }
  while (out.size() > 1 && out.back() == '\\') out.pop_back();
  return out;
}

}  // namespace

std::optional<Version> parse_version(std::string_view text) {
  text = trim_sv(text);
  if (text.starts_with('v') || text.starts_with('V')) text.remove_prefix(1);
  int nums[3]{};
  for (int i = 0; i < 3; ++i) {
    const size_t dot = text.find('.');
    if ((i < 2 && dot == std::string_view::npos) || (i == 2 && dot != std::string_view::npos)) return std::nullopt;
    const auto part = (i < 2) ? text.substr(0, dot) : text;
    if (part.empty()) return std::nullopt;
    const auto [p, ec] = std::from_chars(part.data(), part.data() + part.size(), nums[i]);
    if (ec != std::errc{} || p != part.data() + part.size() || nums[i] < 0) return std::nullopt;
    if (i < 2) text.remove_prefix(dot + 1);
  }
  return Version{nums[0], nums[1], nums[2]};
}

std::string to_string(const Version& v) { return std::format("{}.{}.{}", v.major, v.minor, v.patch); }

bool is_release_page(std::string_view url) {
  constexpr std::string_view kPrefix = "https://github.com/";
  if (!url.starts_with(kPrefix) || url.size() <= kPrefix.size()) return false;
  if (url.find_first_of(" \"'<>\\`") != std::string_view::npos) return false;
  return std::all_of(url.begin(), url.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x20; });
}

bool is_api_asset_url(std::string_view url, std::string_view api) {
  const auto orig = origin_of(api);
  if (orig.empty() || !url.starts_with(orig)) return false;
  auto path = url.substr(orig.size());
  if (!path.starts_with("/repos/")) return false;
  path.remove_prefix(7);
  if (!take_segment(path) || !take_segment(path) || !path.starts_with("releases/assets/")) return false;
  path.remove_prefix(16);
  return !path.empty() && path.size() <= 20 &&
         std::all_of(path.begin(), path.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::expected<Release, std::string> parse_release(std::string_view json_text, std::string_view api) {
  JParser jp{json_text, 0};
  auto doc = jp.parse_val();
  if (!doc) return std::unexpected("release metadata: " + doc.error());
  if (doc->kind != JVal::Kind::Obj) return std::unexpected("release metadata is not a JSON object");

  auto tag = doc->str_of("tag_name");
  if (!tag) {
    if (auto msg = doc->str_of("message")) {
      if (*msg == "Not Found") return std::unexpected(std::format("no published release found yet at {}", releases_page));
      return std::unexpected("GitHub answered: " + *msg);
    }
    return std::unexpected("release metadata has no tag_name");
  }
  auto ver = parse_version(*tag);
  if (!ver) return std::unexpected(std::format("latest release tag '{}' is not a version like v1.2.3", *tag));

  Release r;
  r.tag = std::move(*tag);
  r.version = *ver;
  if (auto pg = doc->str_of("html_url"); pg && is_release_page(*pg)) r.page = std::move(*pg);
  if (const auto* assets = doc->find("assets"); assets && assets->kind == JVal::Kind::Arr) {
    for (const auto& a : assets->arr) {
      auto nm = a.str_of("name");
      auto dl = a.str_of("browser_download_url");
      if (!nm || !dl) continue;
      auto api_u = a.str_of("url");
      if (api_u && !is_api_asset_url(*api_u, api)) api_u.reset();
      r.assets.push_back({std::move(*nm), std::move(*dl), api_u.value_or(""), a.uint_of("size").value_or(0)});
    }
  }
  return r;
}

const Asset* find_asset(const Release& release, std::string_view name) {
  for (const auto& a : release.assets) if (a.name == name) return &a;
  return nullptr;
}

std::string asset_name(const Version& v, InstallMode mode) {
  return std::format("fidelis-{}-windows-x64{}", to_string(v),
                     mode == InstallMode::installer ? "-setup.exe" : ".zip");
}

std::optional<std::string> find_sha256(std::string_view sums_text, std::string_view file_name) {
  size_t start = 0;
  while (start < sums_text.size()) {
    size_t end = sums_text.find('\n', start);
    if (end == std::string_view::npos) end = sums_text.size();
    const auto line = trim_sv(sums_text.substr(start, end - start));
    start = end + 1;
    const size_t sp = line.find_first_of(" \t");
    if (sp == std::string_view::npos) continue;
    const auto hash = line.substr(0, sp);
    auto name = trim_sv(line.substr(sp));
    if (name.starts_with('*')) name.remove_prefix(1);
    if (name != file_name || hash.size() != 64) continue;
    const std::string lo = to_lower_ascii(hash);
    if (lo.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
    return lo;
  }
  return std::nullopt;
}

bool same_dir(std::string_view a, std::string_view b) { return normalized_dir(a) == normalized_dir(b); }

std::string folder_key(std::string_view dir) {
  const std::string norm = normalized_dir(dir);
  auto h = sha256_bytes(norm);
  return h.value_or(norm);
}

std::expected<std::string, std::string> sha256_bytes(std::string_view data) {
#ifndef _WIN32
  (void)data;
  return std::unexpected("SHA-256 CNG is Windows-only");
#else
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    return std::unexpected("BCryptOpenAlgorithmProvider failed");
  }
  struct Guard {
    BCRYPT_ALG_HANDLE& a; BCRYPT_HASH_HANDLE& h;
    ~Guard() { if (h) BCryptDestroyHash(h); if (a) BCryptCloseAlgorithmProvider(a, 0); }
  } guard{alg, hash};
  if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) return std::unexpected("BCryptCreateHash failed");
  if (!data.empty()) {
    if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                       static_cast<ULONG>(data.size()), 0) < 0) {
      return std::unexpected("BCryptHashData failed");
    }
  }
  std::array<uint8_t, 32> digest{};
  if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
    return std::unexpected("BCryptFinishHash failed");
  }
  return bytes_to_hex(digest.data(), digest.size());
#endif
}

std::expected<std::string, std::string> sha256_file(const std::filesystem::path& path) {
#ifndef _WIN32
  (void)path;
  return std::unexpected("SHA-256 CNG is Windows-only");
#else
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return std::unexpected("cannot open file for SHA-256: " + wide_to_utf8(path.native()));
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    return std::unexpected("BCryptOpenAlgorithmProvider failed");
  }
  struct Guard {
    BCRYPT_ALG_HANDLE& a; BCRYPT_HASH_HANDLE& h;
    ~Guard() { if (h) BCryptDestroyHash(h); if (a) BCryptCloseAlgorithmProvider(a, 0); }
  } guard{alg, hash};
  if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) return std::unexpected("BCryptCreateHash failed");
  std::vector<char> buf(65536);
  while (ifs) {
    ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const auto got = static_cast<ULONG>(ifs.gcount());
    if (got > 0 && BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), got, 0) < 0) {
      return std::unexpected("BCryptHashData failed");
    }
  }
  if (ifs.bad()) return std::unexpected("I/O error while hashing file");
  std::array<uint8_t, 32> digest{};
  if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
    return std::unexpected("BCryptFinishHash failed");
  }
  return bytes_to_hex(digest.data(), digest.size());
#endif
}

std::string fresh_url(std::string_view url, int64_t stamp, int n) {
  if (url.starts_with("file://")) return std::string(url);
  const size_t hash = url.find('#');
  const auto base = url.substr(0, hash);
  std::string out(base);
  out += (base.find('?') == std::string_view::npos) ? '?' : '&';
  out += std::format("fidelis={}-{}", stamp, n);
  if (hash != std::string_view::npos) out += url.substr(hash);
  return out;
}

}  // namespace fidelis::core::update
