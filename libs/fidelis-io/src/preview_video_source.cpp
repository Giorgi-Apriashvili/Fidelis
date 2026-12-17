#include "fidelis/io/runtime_paths.hpp"
#include "fidelis/io/video_source.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fidelis::io {

namespace {

std::string lower_ext_p(const std::filesystem::path& p) {
  std::string s = p.extension().string();
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool is_container_ext(const std::string& ext) {
  return ext == ".mkv" || ext == ".mp4" || ext == ".m2ts" || ext == ".ts" ||
         ext == ".avi" || ext == ".mov" || ext == ".webm";
}

#ifdef _WIN32
std::wstring utf8_to_w(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::wstring quote_w(const std::wstring& s) {
  return L"\"" + s + L"\"";
}

bool run_silent_pipe_bytes(const std::wstring& cmdline, std::vector<uint8_t>& out, size_t max_bytes = 0) {
  out.clear();
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

  HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = nul ? nul : wr;
  si.hStdInput = nullptr;

  std::wstring cmd = cmdline;
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(wr);
  if (nul) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    return false;
  }

  uint8_t buf[65536];
  DWORD got = 0;
  while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
    out.insert(out.end(), buf, buf + got);
    if (max_bytes > 0 && out.size() >= max_bytes) break;
  }
  CloseHandle(rd);
  WaitForSingleObject(pi.hProcess, 15000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return (code == 0) || (max_bytes > 0 && out.size() >= max_bytes);
}
#else
bool run_silent_pipe_bytes(const std::string& cmd, std::vector<uint8_t>& out, size_t max_bytes = 0) {
  out.clear();
  FILE* fp = popen(cmd.c_str(), "r");
  if (!fp) return false;
  uint8_t buf[65536];
  size_t got = 0;
  while ((got = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
    out.insert(out.end(), buf, buf + got);
    if (max_bytes > 0 && out.size() >= max_bytes) break;
  }
  const int rc = pclose(fp);
  return (rc == 0) || (max_bytes > 0 && out.size() >= max_bytes);
}
#endif

std::string find_json_str(const std::string& text, const std::string& key_prefix) {
  size_t pos = 0;
  while ((pos = text.find("\"" + key_prefix, pos)) != std::string::npos) {
    const size_t key_end = text.find('"', pos + 1);
    if (key_end == std::string::npos) break;
    const size_t colon = text.find(':', key_end + 1);
    if (colon == std::string::npos) break;
    size_t v = colon + 1;
    while (v < text.size() && (text[v] == ' ' || text[v] == '\t')) ++v;
    if (v < text.size() && text[v] == '"') {
      const size_t q2 = text.find('"', v + 1);
      if (q2 != std::string::npos) return text.substr(v + 1, q2 - v - 1);
    }
    pos = key_end + 1;
  }
  return {};
}

int find_json_int(const std::string& text, const std::string& key_prefix, int def = 0) {
  size_t pos = 0;
  while ((pos = text.find("\"" + key_prefix, pos)) != std::string::npos) {
    const size_t key_end = text.find('"', pos + 1);
    if (key_end == std::string::npos) break;
    const size_t colon = text.find(':', key_end + 1);
    if (colon == std::string::npos) break;
    size_t v = colon + 1;
    while (v < text.size() && (text[v] == ' ' || text[v] == '\t' || text[v] == '"')) ++v;
    try { return std::stoi(text.substr(v)); } catch (...) {}
    pos = key_end + 1;
  }
  return def;
}

double parse_hms_duration(const std::string& s) {
  int h = 0, m = 0;
  double sec = 0.0;
  if (std::sscanf(s.c_str(), "%d:%d:%lf", &h, &m, &sec) == 3) {
    return h * 3600.0 + m * 60.0 + sec;
  }
  try { return std::stod(s); } catch (...) { return 0.0; }
}

std::expected<core::VideoMetadata, std::string> ffprobe_metadata_silent(const std::filesystem::path& path) {
  const auto abs = std::filesystem::absolute(path);
  std::vector<uint8_t> raw;
#ifdef _WIN32
  const std::wstring ffprobe_exe = resolve_media_tool_wide(L"ffprobe");
  const std::wstring cmd = quote_w(ffprobe_exe) +
                           L" -v quiet -print_format json -show_format -show_streams -select_streams v:0 " +
                           quote_w(abs.native());
  if (!run_silent_pipe_bytes(cmd, raw)) {
    return std::unexpected("ffprobe failed to inspect container: " + path.string());
  }
#else
  const std::string cmd = "\"" + resolve_media_tool_utf8("ffprobe") +
                          "\" -v quiet -print_format json -show_format -show_streams -select_streams v:0 \"" +
                          abs.string() + "\"";
  if (!run_silent_pipe_bytes(cmd, raw)) {
    return std::unexpected("ffprobe failed to inspect container: " + path.string());
  }
#endif
  const std::string j(reinterpret_cast<const char*>(raw.data()), raw.size());
  core::VideoMetadata m;
  m.width = find_json_int(j, "width");
  m.height = find_json_int(j, "height");
  if (m.width <= 0 || m.height <= 0) {
    return std::unexpected("ffprobe did not find a video stream in: " + path.string());
  }
  const std::string fps_s = find_json_str(j, "r_frame_rate");
  if (const auto sl = fps_s.find('/'); sl != std::string::npos) {
    try {
      m.fps_num = static_cast<uint32_t>(std::stoul(fps_s.substr(0, sl)));
      m.fps_den = static_cast<uint32_t>(std::stoul(fps_s.substr(sl + 1)));
    } catch (...) {}
  }

  m.num_frames = find_json_int(j, "nb_frames", 0);
  if (m.num_frames <= 0) m.num_frames = find_json_int(j, "NUMBER_OF_FRAMES", 0);
  if (m.num_frames <= 0) {
    double dur = 0.0;
    if (const std::string d1 = find_json_str(j, "duration"); !d1.empty()) dur = parse_hms_duration(d1);
    if (dur <= 0.0) {
      if (const std::string d2 = find_json_str(j, "DURATION"); !d2.empty()) dur = parse_hms_duration(d2);
    }
    if (dur > 0.0 && m.fps() > 0.0) {
      m.num_frames = static_cast<int>(std::llround(dur * m.fps()));
    }
  }

  const std::string pix = find_json_str(j, "pix_fmt");
  const bool tenbit = (pix.find("10") != std::string::npos || pix.find("12") != std::string::npos);
  m.format = core::PixelFormat::YUV420;
  m.bit_depth = tenbit ? 10 : 8;
  m.sample_type = tenbit ? core::SampleType::UInt16 : core::SampleType::UInt8;

  const std::string cs = find_json_str(j, "color_space");
  if (cs == "bt709") m.matrix = core::ColorMatrix::BT709;
  else if (cs == "smpte170m" || cs == "bt470bg") m.matrix = core::ColorMatrix::BT601;
  else if (cs.find("bt2020") != std::string::npos) m.matrix = core::ColorMatrix::BT2020_NCL;
  const std::string cr = find_json_str(j, "color_range");
  m.range = (cr == "pc") ? core::ColorRange::Full : core::ColorRange::Limited;
  return m;
}

class FfmpegSeekPreviewSource final : public IVideoSource {
 public:
  FfmpegSeekPreviewSource(std::filesystem::path path, core::VideoMetadata meta)
      : path_(std::filesystem::absolute(std::move(path))), meta_(meta) {}

  const core::VideoMetadata& metadata() const noexcept override { return meta_; }
  bool is_random_access() const noexcept override { return true; }
  std::string backend_description() const override { return "FFmpeg Fast Preview"; }

  std::expected<void, std::string> read_frame(int frame_index, core::PlanarFrame& out) override {
    std::scoped_lock lock(mtx_);
    const int max_f = std::max(0, meta_.num_frames - 1);
    frame_index = std::clamp(frame_index, 0, max_f);
    const double sec = (meta_.fps() > 1e-3) ? (static_cast<double>(frame_index) / meta_.fps()) : 0.0;
    const std::string out_pix = (meta_.bit_depth > 8) ? "yuv420p10le" : "yuv420p";

    out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
    const size_t bps = static_cast<size_t>(meta_.bytes_per_sample());
    size_t need_bytes = 0;
    for (int p = 0; p < meta_.num_planes(); ++p) {
      need_bytes += static_cast<size_t>(out.plane_width(p)) * static_cast<size_t>(out.plane_height(p)) * bps;
    }

    std::vector<uint8_t> raw;
#ifdef _WIN32
    const std::wstring ffmpeg_exe = resolve_media_tool_wide(L"ffmpeg");
    const std::wstring cmd = quote_w(ffmpeg_exe) + L" -nostdin -v quiet -ss " + utf8_to_w(std::format("{:.4f}", sec)) +
                             L" -i " + quote_w(path_.native()) +
                             L" -frames:v 1 -f rawvideo -pix_fmt " + utf8_to_w(out_pix) + L" -";
    if (!run_silent_pipe_bytes(cmd, raw, need_bytes) || raw.size() < need_bytes) {
      return std::unexpected("FFmpeg preview seek failed at frame " + std::to_string(frame_index));
    }
#else
    const std::string cmd = std::format("\"{}\" -nostdin -v quiet -ss {:.4f} -i \"{}\" -frames:v 1 -f rawvideo -pix_fmt {} -",
                                        resolve_media_tool_utf8("ffmpeg"), sec, path_.string(), out_pix);
    if (!run_silent_pipe_bytes(cmd, raw, need_bytes) || raw.size() < need_bytes) {
      return std::unexpected("FFmpeg preview seek failed at frame " + std::to_string(frame_index));
    }
#endif

    size_t off = 0;
    for (int p = 0; p < meta_.num_planes(); ++p) {
      const size_t row_bytes = static_cast<size_t>(out.plane_width(p)) * bps;
      for (int y = 0; y < out.plane_height(p); ++y) {
        std::memcpy(out.data(p) + static_cast<size_t>(y) * out.stride(p), raw.data() + off, row_bytes);
        off += row_bytes;
      }
    }
    return {};
  }

 private:
  std::mutex mtx_;
  std::filesystem::path path_;
  core::VideoMetadata meta_;
};

}  // namespace

std::expected<core::VideoMetadata, std::string> probe_video_metadata_fast(
    const std::filesystem::path& path, DecoderBackend backend) {
  if (!std::filesystem::exists(path)) {
    return std::unexpected("Input file not found: " + path.string());
  }
  const std::string ext = lower_ext_p(path);
  if (is_container_ext(ext)) {
    if (auto m = ffprobe_metadata_silent(path); m.has_value()) return m;
  }
  auto s = open_video_source(path, backend);
  if (!s.has_value()) return std::unexpected(s.error());
  return (*s)->metadata();
}

std::expected<std::unique_ptr<IVideoSource>, std::string> open_preview_video_source(
    const std::filesystem::path& path, DecoderBackend backend) {
  if (!std::filesystem::exists(path)) {
    return std::unexpected("Input file not found: " + path.string());
  }
  const std::string ext = lower_ext_p(path);
  std::error_code ec_sz, ec_idx;
  const uintmax_t fsize = std::filesystem::file_size(path, ec_sz);
  std::filesystem::path idx_path = path;
  idx_path += ".ffindex";
  const bool has_ffindex = std::filesystem::exists(idx_path, ec_idx);
  // Avoid indexing unindexed multi-gigabyte containers just for GUI single-frame preview;
  // when an FFMS2 .ffindex already exists, FFVideoSource opens it instantaneously.
  if (is_container_ext(ext) && !has_ffindex && !ec_sz && fsize > (256ULL << 20)) {
    if (auto meta = ffprobe_metadata_silent(path); meta.has_value()) {
      return std::make_unique<FfmpegSeekPreviewSource>(path, *meta);
    }
  }
  return open_video_source(path, backend);
}

}  // namespace fidelis::io
