#include "fidelis/io/runtime_paths.hpp"
#include "fidelis/io/video_source.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <sstream>
#include <vector>

namespace fidelis::io {

namespace {

std::string lower_ext(const std::filesystem::path& p) {
  std::string s = p.extension().string();
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string quote_cmd(const std::string& s) { return "\"" + s + "\""; }

class Y4mVideoSource final : public IVideoSource {
 public:
  static std::expected<std::unique_ptr<IVideoSource>, std::string> open(
      const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return std::unexpected("Failed to open Y4M: " + path.string());
    std::string header;
    if (!std::getline(ifs, header) || !header.starts_with("YUV4MPEG2")) {
      return std::unexpected("Invalid YUV4MPEG2 header");
    }
    core::VideoMetadata m;
    m.format = core::PixelFormat::YUV420;
    m.sample_type = core::SampleType::UInt8;
    m.bit_depth = 8;
    std::istringstream iss(header);
    std::string tok;
    iss >> tok;
    while (iss >> tok) {
      if (tok.starts_with('W')) m.width = std::stoi(tok.substr(1));
      else if (tok.starts_with('H')) m.height = std::stoi(tok.substr(1));
      else if (tok.starts_with('F')) {
        auto colon = tok.find(':');
        if (colon != std::string::npos) {
          m.fps_num = static_cast<uint32_t>(std::stoul(tok.substr(1, colon - 1)));
          m.fps_den = static_cast<uint32_t>(std::stoul(tok.substr(colon + 1)));
        }
      } else if (tok.starts_with('C')) {
        auto cs = tok.substr(1);
        if (cs.starts_with("422")) m.format = core::PixelFormat::YUV422;
        else if (cs.starts_with("444")) m.format = core::PixelFormat::YUV444;
        else if (cs.starts_with("mono")) m.format = core::PixelFormat::Gray;
        if (cs.find("p10") != std::string::npos) { m.bit_depth = 10; m.sample_type = core::SampleType::UInt16; }
        else if (cs.find("p12") != std::string::npos) { m.bit_depth = 12; m.sample_type = core::SampleType::UInt16; }
        else if (cs.find("p16") != std::string::npos) { m.bit_depth = 16; m.sample_type = core::SampleType::UInt16; }
      }
    }
    if (m.width <= 0 || m.height <= 0) return std::unexpected("Y4M missing width/height");

    size_t frame_bytes = 0;
    for (int p = 0; p < m.num_planes(); ++p) {
      int pw = (p == 0) ? m.width : (m.width >> m.subsampling_x());
      int ph = (p == 0) ? m.height : (m.height >> m.subsampling_y());
      frame_bytes += static_cast<size_t>(pw) * ph * m.bytes_per_sample();
    }

    std::vector<std::streamoff> offsets;
    std::string fline;
    while (std::getline(ifs, fline)) {
      if (!fline.starts_with("FRAME")) break;
      offsets.push_back(static_cast<std::streamoff>(ifs.tellg()));
      ifs.seekg(static_cast<std::streamoff>(frame_bytes), std::ios::cur);
      if (!ifs) { offsets.pop_back(); break; }
    }
    if (offsets.empty()) return std::unexpected("Y4M contains zero frames");
    m.num_frames = static_cast<int>(offsets.size());
    return std::make_unique<Y4mVideoSource>(path, m, std::move(offsets));
  }

  Y4mVideoSource(std::filesystem::path p, core::VideoMetadata m, std::vector<std::streamoff> off)
      : path_(std::move(p)), meta_(m), offsets_(std::move(off)) {}

  const core::VideoMetadata& metadata() const noexcept override { return meta_; }
  bool is_random_access() const noexcept override { return true; }
  std::string backend_description() const override { return "Native Y4M"; }

  std::expected<void, std::string> read_frame(int idx, core::PlanarFrame& out) override {
    if (idx < 0 || idx >= meta_.num_frames) return std::unexpected("Y4M frame out of range");
    std::ifstream ifs(path_, std::ios::binary);
    if (!ifs) return std::unexpected("Failed to open Y4M for read");
    ifs.seekg(offsets_[idx], std::ios::beg);
    out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
    const size_t bps = static_cast<size_t>(meta_.bytes_per_sample());
    for (int p = 0; p < meta_.num_planes(); ++p) {
      const size_t row_bytes = static_cast<size_t>(out.plane_width(p)) * bps;
      for (int y = 0; y < out.plane_height(p); ++y) {
        ifs.read(reinterpret_cast<char*>(out.data(p) + y * out.stride(p)),
                 static_cast<std::streamsize>(row_bytes));
        if (!ifs) return std::unexpected("Unexpected EOF reading Y4M frame");
      }
    }
    return {};
  }

 private:
  std::filesystem::path path_;
  core::VideoMetadata meta_;
  std::vector<std::streamoff> offsets_;
};

std::string build_popen_cmd(const std::string& exe, const std::string& args) {
#ifdef _WIN32
  return "\"\"" + exe + "\" " + args + "\"";
#else
  return "\"" + exe + "\" " + args;
#endif
}

std::string run_pipe_text(const std::string& cmd) {
  std::string out;
  FILE* fp = _popen(cmd.c_str(), "r");
  if (!fp) return out;
  char buf[1024];
  while (std::fgets(buf, sizeof(buf), fp)) out += buf;
  _pclose(fp);
  return out;
}

std::string extract_json_str(const std::string& text, const std::string& key) {
  std::string pat = "\"" + key + "\"";
  auto pos = text.find(pat);
  if (pos == std::string::npos) return {};
  pos = text.find(':', pos + pat.size());
  if (pos == std::string::npos) return {};
  auto q1 = text.find('"', pos + 1);
  if (q1 == std::string::npos) return {};
  auto q2 = text.find('"', q1 + 1);
  return (q2 == std::string::npos) ? std::string{} : text.substr(q1 + 1, q2 - q1 - 1);
}

int extract_json_int(const std::string& text, const std::string& key, int def = 0) {
  std::string pat = "\"" + key + "\"";
  auto pos = text.find(pat);
  if (pos == std::string::npos) return def;
  pos = text.find(':', pos + pat.size());
  if (pos == std::string::npos) return def;
  while (pos + 1 < text.size() && (text[pos + 1] == ' ' || text[pos + 1] == '"')) ++pos;
  try { return std::stoi(text.substr(pos + 1)); } catch (...) { return def; }
}

class FfmpegStreamSource final : public IVideoSource {
 public:
  static std::expected<std::unique_ptr<IVideoSource>, std::string> open(
      const std::filesystem::path& path) {
    auto abs = std::filesystem::absolute(path).string();
    const std::string ffprobe_exe = resolve_media_tool_utf8("ffprobe");
    std::string probe_cmd = build_popen_cmd(
        ffprobe_exe,
        "-v quiet -print_format json -show_format -show_streams -select_streams v:0 " + quote_cmd(abs));
    std::string j = run_pipe_text(probe_cmd);
    core::VideoMetadata m;
    m.width = extract_json_int(j, "width");
    m.height = extract_json_int(j, "height");
    if (m.width <= 0 || m.height <= 0) {
      return std::unexpected("ffprobe failed to inspect video stream: " + path.string());
    }
    auto fps_s = extract_json_str(j, "r_frame_rate");
    if (auto sl = fps_s.find('/'); sl != std::string::npos) {
      m.fps_num = static_cast<uint32_t>(std::stoul(fps_s.substr(0, sl)));
      m.fps_den = static_cast<uint32_t>(std::stoul(fps_s.substr(sl + 1)));
    }
    m.num_frames = extract_json_int(j, "nb_frames", 0);
    if (m.num_frames <= 0) m.num_frames = extract_json_int(j, "NUMBER_OF_FRAMES", 0);
    if (m.num_frames <= 0) {
      auto dur = extract_json_str(j, "duration");
      if (!dur.empty()) {
        try { m.num_frames = static_cast<int>(std::stod(dur) * m.fps() + 0.5); } catch (...) {}
      }
      if (m.num_frames <= 0) m.num_frames = 10000000;
    }
    auto pix = extract_json_str(j, "pix_fmt");
    bool tenbit = pix.find("10") != std::string::npos || pix.find("12") != std::string::npos;
    m.format = core::PixelFormat::YUV420;
    m.bit_depth = tenbit ? 10 : 8;
    m.sample_type = tenbit ? core::SampleType::UInt16 : core::SampleType::UInt8;
    std::string out_pix = tenbit ? "yuv420p10le" : "yuv420p";

    auto cs = extract_json_str(j, "color_space");
    if (cs == "bt709") m.matrix = core::ColorMatrix::BT709;
    else if (cs == "smpte170m" || cs == "bt470bg") m.matrix = core::ColorMatrix::BT601;
    else if (cs.find("bt2020") != std::string::npos) m.matrix = core::ColorMatrix::BT2020_NCL;
    auto cr = extract_json_str(j, "color_range");
    m.range = (cr == "pc") ? core::ColorRange::Full : core::ColorRange::Limited;

    return std::make_unique<FfmpegStreamSource>(abs, out_pix, m);
  }

  FfmpegStreamSource(std::string path, std::string out_pix, core::VideoMetadata m)
      : path_(std::move(path)), out_pix_(std::move(out_pix)), meta_(m) {}

  ~FfmpegStreamSource() override { close_pipe(); }

  const core::VideoMetadata& metadata() const noexcept override { return meta_; }
  bool is_random_access() const noexcept override { return false; }
  std::string backend_description() const override { return "FFmpeg Stream"; }

  std::expected<void, std::string> read_frame(int frame_index, core::PlanarFrame& out) override {
    if (!pipe_ || frame_index < next_frame_) {
      close_pipe();
      const std::string ffmpeg_exe = resolve_media_tool_utf8("ffmpeg");
      std::string cmd = build_popen_cmd(
          ffmpeg_exe, "-nostdin -v quiet -i " + quote_cmd(path_) + " -f rawvideo -pix_fmt " + out_pix_ + " -");
      pipe_ = _popen(cmd.c_str(), "rb");
      if (!pipe_) return std::unexpected("Failed to spawn ffmpeg decoder");
      next_frame_ = 0;
    }
    out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
    const size_t bps = static_cast<size_t>(meta_.bytes_per_sample());
    while (next_frame_ <= frame_index) {
      for (int p = 0; p < meta_.num_planes(); ++p) {
        const size_t row_bytes = static_cast<size_t>(out.plane_width(p)) * bps;
        for (int y = 0; y < out.plane_height(p); ++y) {
          if (std::fread(out.data(p) + y * out.stride(p), 1, row_bytes, pipe_) != row_bytes) {
            return std::unexpected("EOF from ffmpeg decoder");
          }
        }
      }
      ++next_frame_;
    }
    return {};
  }

 private:
  void close_pipe() {
    if (pipe_) { _pclose(pipe_); pipe_ = nullptr; }
    next_frame_ = 0;
  }
  std::string path_;
  std::string out_pix_;
  core::VideoMetadata meta_;
  FILE* pipe_ = nullptr;
  int next_frame_ = 0;
};

}  // namespace

std::expected<std::unique_ptr<IVideoSource>, std::string> open_video_source(
    const std::filesystem::path& path, DecoderBackend backend) {
  if (!std::filesystem::exists(path)) {
    return std::unexpected("Input file not found: " + path.string());
  }
  const auto ext = lower_ext(path);
  if (ext == ".avs" || backend == DecoderBackend::AviSynth) {
    return (ext == ".avs") ? open_avs_script(path) : open_container_via_avs(path);
  }
  if (ext == ".y4m" || backend == DecoderBackend::Y4m) {
    return Y4mVideoSource::open(path);
  }
  if (backend == DecoderBackend::Auto && is_avisynth_available()) {
    if (auto avs = open_container_via_avs(path); avs.has_value()) return avs;
  }
  return FfmpegStreamSource::open(path);
}

}  // namespace fidelis::io
