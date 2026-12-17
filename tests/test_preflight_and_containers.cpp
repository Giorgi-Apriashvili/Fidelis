#include "fidelis/io/preflight.hpp"
#include "fidelis/io/runtime_paths.hpp"
#include "fidelis/io/video_source.hpp"
#include "fidelis_test.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace fidelis::core;
using namespace fidelis::io;

namespace {

std::filesystem::path write_synthetic_y4m(const std::string& name, int w, int h, int frames,
                                          int bar_top, int bar_bot, int frame_shift,
                                          int scale = 1) {
  auto p = std::filesystem::temp_directory_path() / ("fidelis_t_" + name + ".y4m");
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(w * h);
  std::vector<uint8_t> cbuf((w / 2) * (h / 2), 128);
  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    int ft = f + frame_shift;
    for (int y = 0; y < h; ++y) {
      bool is_bar = (y < bar_top || y >= h - bar_bot);
      for (int x = 0; x < w; ++x) {
        if (is_bar) {
          ybuf[y * w + x] = 16;
        } else {
          int sx = x * scale;
          int sy = (y - bar_top) * scale;
          int bx = (sx / 40 + sy / 30 + ft) & 1;
          int v = bx ? (50 + (sx / 2) % 90) : (140 + (sy / 2) % 80);
          ybuf[y * w + x] = static_cast<uint8_t>(v);
        }
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), ybuf.size());
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), cbuf.size());
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), cbuf.size());
  }
  return p;
}

}  // namespace

FIDELIS_TEST(y4m_roundtrip_and_autocrop_warning) {
  auto src_p = write_synthetic_y4m("src_lb", 320, 240, 10, 24, 24, 0);
  auto enc_p = write_synthetic_y4m("enc_cr", 320, 192, 10, 0, 0, 0);
  auto s = open_video_source(src_p);
  auto e = open_video_source(enc_p);
  REQUIRE(s.has_value() && e.has_value());

  auto align = run_preflight_alignment(**s, **e);
  REQUIRE(align.has_value());
  REQUIRE(align->source_crop.x == 0);
  REQUIRE(align->source_crop.y == 24);
  REQUIRE(align->source_crop.width == 320);
  REQUIRE(align->source_crop.height == 192);
  REQUIRE(align->encode_frame_offset == 0);
  REQUIRE(!align->warnings.empty());

  std::filesystem::remove(src_p);
  std::filesystem::remove(enc_p);
}

FIDELIS_TEST(preflight_rejects_scaling_and_detects_frame_offset) {
  auto src_p = write_synthetic_y4m("src_sc", 320, 240, 10, 0, 0, 0, 1);
  auto bad_p = write_synthetic_y4m("enc_sc", 160, 120, 10, 0, 0, 0, 2);
  {
    auto s = open_video_source(src_p);
    auto b = open_video_source(bad_p);
    auto align = run_preflight_alignment(**s, **b);
    REQUIRE(!align.has_value());  // Scaling mismatch must fail cleanly
  }
  auto sh_p = write_synthetic_y4m("enc_sh", 320, 240, 10, 0, 0, 1, 1);
  {
    auto s = open_video_source(src_p);
    auto sh = open_video_source(sh_p);
    auto align = run_preflight_alignment(**s, **sh);
    REQUIRE(align.has_value());
    REQUIRE(align->encode_frame_offset == -1);
    REQUIRE(!align->warnings.empty());
  }
  // Duration / frame-count mismatch (> 2 frames) must fail cleanly; <= 2 frames warns
  auto short_p = write_synthetic_y4m("enc_short", 320, 240, 4, 0, 0, 0, 1);
  auto minor_p = write_synthetic_y4m("enc_minor", 320, 240, 9, 0, 0, 0, 1);
  {
    auto s = open_video_source(src_p);
    auto shrt = open_video_source(short_p);
    auto align = run_preflight_alignment(**s, **shrt);
    REQUIRE(!align.has_value());
    REQUIRE(align.error().find("duration mismatch") != std::string::npos);

    auto mnr = open_video_source(minor_p);
    auto al_ok = run_preflight_alignment(**s, **mnr);
    REQUIRE(al_ok.has_value());
    REQUIRE(!al_ok->warnings.empty());
  }
  std::filesystem::remove(src_p);
  std::filesystem::remove(bad_p);
  std::filesystem::remove(sh_p);
  std::filesystem::remove(short_p);
  std::filesystem::remove(minor_p);
}

FIDELIS_TEST(mkv_container_decode_auto_and_ffmpeg_fallback) {
  auto y4m = write_synthetic_y4m("mkv_in", 160, 96, 8, 0, 0, 0);
  auto mkv = std::filesystem::temp_directory_path() / "fidelis_t_out.mkv";
  auto idx = mkv;
  idx += ".ffindex";
  std::error_code ec;
  std::filesystem::remove(idx, ec);

  std::string cmd = "ffmpeg -y -v error -i \"" + y4m.string() +
                    "\" -c:v libx264 -crf 10 -pix_fmt yuv420p \"" + mkv.string() + "\"";
  REQUIRE(std::system(cmd.c_str()) == 0);

  bool has_ffvideosource = false;
  if (is_avisynth_available()) {
    const auto orig_cwd = std::filesystem::current_path(ec);
    const auto probe_avs = std::filesystem::temp_directory_path() / "fidelis_t_probe_ffms.avs";
    {
      std::ofstream ofs(probe_avs);
      ofs << "Assert(FunctionExists(\"FFVideoSource\"))\nBlankClip(length=1, pixel_type=\"YV12\")\n";
    }
    has_ffvideosource = open_avs_script(probe_avs).has_value();
    if (!orig_cwd.empty()) std::filesystem::current_path(orig_cwd, ec);
    std::filesystem::remove(probe_avs, ec);
  }

  {
    auto auto_src = open_video_source(mkv, DecoderBackend::Auto);
    REQUIRE(auto_src.has_value());
    if (has_ffvideosource) {
      REQUIRE((*auto_src)->backend_description() == "AviSynth+ (FFVideoSource)");
      REQUIRE(std::filesystem::exists(idx));
    }
    REQUIRE((*auto_src)->metadata().width == 160);
    REQUIRE((*auto_src)->metadata().height == 96);
    PlanarFrame f_auto, f_ff;
    REQUIRE((*auto_src)->read_frame(3, f_auto).has_value());

    auto ff_src = open_video_source(mkv, DecoderBackend::Ffmpeg);
    REQUIRE(ff_src.has_value());
    REQUIRE((*ff_src)->read_frame(3, f_ff).has_value());
    REQUIRE(f_auto.data(0)[50] == f_ff.data(0)[50]);
  }
  std::filesystem::remove(y4m, ec);
  std::filesystem::remove(mkv, ec);
  std::filesystem::remove(idx, ec);
}

FIDELIS_TEST(runtime_vendor_fallback_prefers_path_first) {
  std::error_code ec;
  const auto root = std::filesystem::temp_directory_path() / "fidelis vendor test dir";
  std::filesystem::remove_all(root, ec);
  const auto vendor = root / "vendor";
  std::filesystem::create_directories(vendor / "ffmpeg", ec);
  std::filesystem::create_directories(vendor / "ffms2", ec);

  const auto dummy_ffmpeg = vendor / "ffmpeg" / "ffmpeg.exe";
  const auto dummy_mock = vendor / "ffmpeg" / "fidelis_mock_probe.exe";
  const auto dummy_ffms2 = vendor / "ffms2" / "ffms2.dll";
  {
    std::ofstream(dummy_ffmpeg) << "stub";
    std::ofstream(dummy_mock) << "stub";
    std::ofstream(dummy_ffms2) << "stub";
  }

  set_vendor_root_override_for_test(vendor);
  REQUIRE(find_vendor_root() == vendor);
  REQUIRE(find_bundled_ffms2_dll() == dummy_ffms2);

  // Real ffmpeg on PATH must beat the bundled vendor stub
  const std::string resolved_ff = resolve_media_tool_utf8("ffmpeg");
  REQUIRE(resolved_ff != dummy_ffmpeg.string());

  // A tool NOT on PATH must fall back cleanly to <vendor>/ffmpeg/<tool>.exe (including spaces in path)
  const std::string resolved_mock = resolve_media_tool_utf8("fidelis_mock_probe");
  REQUIRE(resolved_mock == dummy_mock.string());

  set_vendor_root_override_for_test({});
  std::filesystem::remove_all(root, ec);
}
