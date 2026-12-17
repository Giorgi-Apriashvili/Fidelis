#include "fidelis/io/runtime_paths.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <mutex>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fidelis::io {

namespace {

std::mutex g_vendor_mtx;
std::filesystem::path g_vendor_override;

#ifdef _WIN32
std::filesystem::path self_exe_dir() {
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size()) return {};
  buf.resize(n);
  return std::filesystem::path(buf).parent_path();
}

std::wstring normalize_dir_lower(std::wstring s) {
  while (!s.empty() && (s.front() == L' ' || s.front() == L'"')) s.erase(s.begin());
  while (!s.empty() && (s.back() == L' ' || s.back() == L'"')) s.pop_back();
  for (auto& ch : s) {
    if (ch == L'/') ch = L'\\';
    ch = static_cast<wchar_t>(std::towlower(ch));
  }
  while (s.size() > 3 && s.back() == L'\\') s.pop_back();
  return s;
}

std::filesystem::path find_in_path_excluding_self(std::wstring_view filename) {
  const DWORD need = GetEnvironmentVariableW(L"PATH", nullptr, 0);
  if (need == 0) return {};
  std::wstring env_path(need, L'\0');
  const DWORD got = GetEnvironmentVariableW(L"PATH", env_path.data(), need);
  if (got == 0) return {};
  env_path.resize(got);

  const std::wstring self_norm = normalize_dir_lower(self_exe_dir().native());
  std::error_code ec;
  size_t pos = 0;
  while (pos <= env_path.size()) {
    size_t semi = env_path.find(L';', pos);
    if (semi == std::wstring::npos) semi = env_path.size();
    std::wstring dir = env_path.substr(pos, semi - pos);
    pos = semi + 1;
    while (!dir.empty() && (dir.front() == L' ' || dir.front() == L'"')) dir.erase(dir.begin());
    while (!dir.empty() && (dir.back() == L' ' || dir.back() == L'"')) dir.pop_back();
    if (dir.empty()) continue;
    if (!self_norm.empty() && normalize_dir_lower(dir) == self_norm) continue;
    const std::filesystem::path cand = std::filesystem::path(dir) / filename;
    if (std::filesystem::is_regular_file(cand, ec)) return cand;
  }
  return {};
}

std::wstring utf8_to_wide(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}
#endif

}  // namespace

void set_vendor_root_override_for_test(const std::filesystem::path& vendor_dir) {
  std::lock_guard<std::mutex> lk(g_vendor_mtx);
  g_vendor_override = vendor_dir;
}

std::filesystem::path find_vendor_root() {
  {
    std::lock_guard<std::mutex> lk(g_vendor_mtx);
    if (!g_vendor_override.empty()) return g_vendor_override;
  }
#ifdef _WIN32
  std::error_code ec;
  const auto exe_dir = self_exe_dir();
  if (!exe_dir.empty()) {
    const auto v1 = exe_dir / "vendor";
    if (std::filesystem::is_directory(v1, ec)) return v1;
    const auto v2 = exe_dir.parent_path() / "vendor";
    if (std::filesystem::is_directory(v2, ec)) return v2;
  }
#endif
  return {};
}

void* load_avisynth_dll(bool* out_used_bundled) {
  if (out_used_bundled) *out_used_bundled = false;
#ifdef _WIN32
  // 1. Prefer system-installed AviSynth+ in System32 (preserves user plugins64+ autoloading)
  if (HMODULE mod = LoadLibraryExW(L"avisynth.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    return mod;
  }
  // 2. Check user PATH directories (excluding Fidelis exe dir so system/CI installs still win)
  if (const auto path_dll = find_in_path_excluding_self(L"AviSynth.dll"); !path_dll.empty()) {
    if (HMODULE mod = LoadLibraryExW(path_dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) {
      return mod;
    }
  }
  // 3. Fallback to bundled vendor/avisynth/AviSynth.dll
  const auto vendor = find_vendor_root();
  if (!vendor.empty()) {
    std::error_code ec;
    const auto bundled = vendor / "avisynth" / "AviSynth.dll";
    if (std::filesystem::is_regular_file(bundled, ec)) {
      if (HMODULE mod = LoadLibraryExW(bundled.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) {
        if (out_used_bundled) *out_used_bundled = true;
        return mod;
      }
    }
  }
#endif
  return nullptr;
}

std::filesystem::path find_bundled_ffms2_dll() {
  const auto vendor = find_vendor_root();
  if (vendor.empty()) return {};
  std::error_code ec;
  const auto p = vendor / "ffms2" / "ffms2.dll";
  if (std::filesystem::is_regular_file(p, ec)) return p;
  return {};
}

std::wstring resolve_media_tool_wide(std::wstring_view stem) {
#ifdef _WIN32
  std::wstring exe_name(stem);
  if (exe_name.size() < 4 || exe_name.substr(exe_name.size() - 4) != L".exe") {
    exe_name += L".exe";
  }
  // 1. Always prefer user's PATH installation first
  if (const auto on_path = find_in_path_excluding_self(exe_name); !on_path.empty()) {
    return on_path.native();
  }
  // 2. Fallback to bundled vendor/ffmpeg/<stem>.exe
  const auto vendor = find_vendor_root();
  if (!vendor.empty()) {
    std::error_code ec;
    const auto cand = vendor / "ffmpeg" / exe_name;
    if (std::filesystem::is_regular_file(cand, ec)) return cand.native();
  }
  return std::wstring(stem);
#else
  return std::wstring(stem);
#endif
}

std::string resolve_media_tool_utf8(std::string_view stem) {
#ifdef _WIN32
  return wide_to_utf8(resolve_media_tool_wide(utf8_to_wide(stem)));
#else
  return std::string(stem);
#endif
}

}  // namespace fidelis::io
