#include "frame_renderer.hpp"
#include "gui_state.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace fidelis::gui;

namespace {

std::string read_all_text(const fs::path& p) {
  std::ifstream ifs(p);
  std::stringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

void write_gui_test_y4m(const fs::path& p, int w, int h, int frames, bool banded) {
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(static_cast<size_t>(w * h));
  const int cw = w / 2, ch = h / 2;
  std::vector<uint8_t> ubuf(static_cast<size_t>(cw * ch));
  std::vector<uint8_t> vbuf(static_cast<size_t>(cw * ch));
  uint32_t rng = 0x1234ABCDu;
  auto next_dither = [&]() -> float {
    rng = rng * 1664525u + 1013904223u;
    const float a = static_cast<float>(rng >> 8) / static_cast<float>(1u << 24);
    rng = rng * 1664525u + 1013904223u;
    const float b = static_cast<float>(rng >> 8) / static_cast<float>(1u << 24);
    return (a + b - 1.0f) * 0.75f;
  };
  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    const int shot = (f < 8) ? 0 : ((f < 16) ? 1 : 2);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(w - 1);
        float yv = 95.0f + t * 65.0f;
        if (shot == 1) {
          yv = 22.0f + (banded ? (std::floor(t * 9.0f + 0.5f) / 9.0f) : t) * 42.0f;
        } else if (shot == 2) {
          yv = 120.0f;
        }
        if (!banded && shot != 2) yv += next_dither();
        ybuf[static_cast<size_t>(y * w + x)] = static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
      }
    }
    for (int y = 0; y < ch; ++y) {
      for (int x = 0; x < cw; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(cw - 1);
        float u = 128.0f, v = 128.0f;
        if (shot == 2) {
          const float q = banded ? (std::floor(t * 8.0f + 0.5f) / 8.0f) : t;
          u = 98.0f + q * 60.0f;
          v = 158.0f - q * 60.0f;
          if (!banded) { u += next_dither(); v += next_dither(); }
        }
        ubuf[static_cast<size_t>(y * cw + x)] = static_cast<uint8_t>(std::clamp(std::lround(u), 16L, 240L));
        vbuf[static_cast<size_t>(y * cw + x)] = static_cast<uint8_t>(std::clamp(std::lround(v), 16L, 240L));
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), static_cast<std::streamsize>(ybuf.size()));
    ofs.write(reinterpret_cast<const char*>(ubuf.data()), static_cast<std::streamsize>(ubuf.size()));
    ofs.write(reinterpret_cast<const char*>(vbuf.data()), static_cast<std::streamsize>(vbuf.size()));
  }
}

}  // namespace

FIDELIS_TEST(frame_renderer_modes_and_exact_histogram_luma_16x_delta) {
  fidelis::core::PlanarFrame f_a, f_b;
  f_a.allocate(64, 64, fidelis::core::PixelFormat::YUV420, fidelis::core::SampleType::UInt8, 8);
  f_b.allocate(64, 64, fidelis::core::PixelFormat::YUV420, fidelis::core::SampleType::UInt8, 8);
  for (int y = 0; y < 64; ++y) {
    uint8_t* ra = f_a.data(0) + y * f_a.stride(0);
    uint8_t* rb = f_b.data(0) + y * f_b.stride(0);
    for (int x = 0; x < 64; ++x) {
      // Left half Y=20, right half Y=21 -> 1-LSB luma step
      ra[x] = (x < 32) ? 20 : 21;
      rb[x] = 180;
    }
  }
  for (int p = 1; p <= 2; ++p) {
    for (int y = 0; y < f_a.plane_height(p); ++y) {
      std::fill_n(f_a.data(p) + y * f_a.stride(p), f_a.plane_width(p), uint8_t{128});
      std::fill_n(f_b.data(p) + y * f_b.stride(p), f_b.plane_width(p), uint8_t{128});
    }
  }
  fidelis::core::VideoMetadata meta;
  meta.width = 64; meta.height = 64; meta.bit_depth = 8;
  meta.format = fidelis::core::PixelFormat::YUV420;
  meta.sample_type = fidelis::core::SampleType::UInt8;
  meta.matrix = fidelis::core::ColorMatrix::BT709;
  meta.transfer = fidelis::core::ColorTransfer::BT709;
  meta.range = fidelis::core::ColorRange::Limited;

  RenderedFrameBuffer buf;
  FrameRenderOptions ro;

  // 1. Histogram("luma"): Y=20 -> 20*16=320 -> 511-320=191; Y=21 -> 21*16=336 -> 511-336=175 (exact 16 delta!)
  ro.mode = InspectorViewMode::HistogramLuma;
  render_frame_bgra(f_a, meta, &f_b, &meta, ro, buf);
  REQUIRE(buf.width == 64 && buf.height == 64);
  const int g_left = buf.bgra[(16 * 64 + 10) * 4 + 0];
  const int g_right = buf.bgra[(16 * 64 + 48) * 4 + 0];
  REQUIRE(std::abs(g_left - g_right) == 16);

  // 2. A/B Split wipe: left comes from ref (Y=180, bright), right comes from target (Y=21, dark)
  ro.mode = InspectorViewMode::AbCompare;
  ro.ab_split_wipe = true;
  ro.ab_split_x = 0.5f;
  render_frame_bgra(f_a, meta, &f_b, &meta, ro, buf);
  REQUIRE(buf.bgra[(16 * 64 + 8) * 4 + 1] > 160);
  REQUIRE(buf.bgra[(16 * 64 + 52) * 4 + 1] < 40);

  // 3. PerceptualHeatmap + pixel probe
  ro.mode = InspectorViewMode::PerceptualHeatmap;
  ro.check_diff_heatmap = true;
  render_frame_bgra(f_a, meta, &f_b, &meta, ro, buf);
  auto probe = probe_frame_pixel(f_a, meta, buf, 100.0f, 10, 16);
  REQUIRE(probe.valid);
  REQUIRE(probe.raw_c0 == 20 && probe.raw_c1 == 128 && probe.raw_c2 == 128);
  REQUIRE(probe.display_nits >= 0.05f && probe.display_nits < 2.0f);
}

FIDELIS_TEST(gui_state_precheck_category_cr_mapping_overrides_and_async_runs) {
  const fs::path dir = fs::temp_directory_path() / "fidelis_gui_model_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const fs::path clean_p = dir / "clean.y4m";
  const fs::path banded_p = dir / "banded.y4m";
  write_gui_test_y4m(clean_p, 256, 144, 24, false);
  write_gui_test_y4m(banded_p, 256, 144, 24, true);

  GuiState st;
  st.active_tab = ActiveTab::Band;
  // Pre-check user assignment: DarkShadowLuma = 1, MidtoneSkyLuma = 2, ChromaGradient = 3
  st.cr_config.variable_name = "st";
  st.cr_config.use_int_mode = true;
  st.cr_config.category_ids = {1, 2, 3, 1, 0};

  st.add_dropped_files({banded_p});
  REQUIRE(st.total_frames == 24);
  REQUIRE(st.start_run());
  st.wait_for_worker();

  REQUIRE(st.band_result.has_value());
  REQUIRE(st.band_result->reports.size() == 1);
  REQUIRE(st.band_result->reports[0].banded_ranges.size() == 2);

  // Range 0 = dark shadow (ID 1), Range 1 = chroma (ID 3)
  REQUIRE(st.effective_range_cr_id(0, 0) == 1);
  REQUIRE(st.effective_range_cr_id(0, 1) == 3);

  const fs::path cr_out = dir / "filter.txt";
  REQUIRE(st.export_conditional_reader(cr_out).has_value());
  const std::string cr1 = read_all_text(cr_out);
  REQUIRE(cr1.find("Type int\nDefault 0\n") != std::string::npos);
  REQUIRE(cr1.find("R 8 15 1\n") != std::string::npos);
  REQUIRE(cr1.find("R 16 23 3\n") != std::string::npos);

  const std::string snip1 = st.build_avisynth_snippet("filter.txt");
  REQUIRE(snip1.find("ConditionalSelect(\"st\", last, db_1, db_2, db_3)") != std::string::npos);

  // Post-check per-range override without re-scanning: change range 1 from 3 -> 2
  st.adjust_range_cr_id(0, 1, -1);
  REQUIRE(st.effective_range_cr_id(0, 1) == 2);
  REQUIRE(st.export_conditional_reader(cr_out).has_value());
  const std::string cr2 = read_all_text(cr_out);
  REQUIRE(cr2.find("R 16 23 2\n") != std::string::npos);
  const std::string snip2 = st.build_avisynth_snippet("filter.txt");
  REQUIRE(snip2.find("ConditionalSelect(\"st\", last, db_dark, db_light)") != std::string::npos);

  // Verify Band tab Save Log matches exact CLI formatting & appends cleanly
  const fs::path band_log = dir / st.default_log_filename();
  REQUIRE(st.default_log_filename() == "banded_fidelis_band.log");
  auto bl1 = st.export_log(band_log);
  REQUIRE(bl1.has_value() && !(*bl1));
  const std::string bl_txt = read_all_text(band_log);
  for (char ch : bl_txt) REQUIRE(static_cast<unsigned char>(ch) < 128);
  REQUIRE(bl_txt.find("=====================================================================================\n") != std::string::npos);
  REQUIRE(bl_txt.find("Detected Banded Frame Ranges") != std::string::npos);
  REQUIRE(bl_txt.find("Worst Banded Scene Windows:\n") != std::string::npos);

  // Also test Check tab async grading + frame trace + CLI-identical log & append + JSON
  st.active_tab = ActiveTab::Check;
  st.add_dropped_files({clean_p, banded_p});
  REQUIRE(st.start_run());
  st.wait_for_worker();
  REQUIRE(st.check_result.has_value());
  REQUIRE(!st.check_result->reports[0].frame_trace.empty());
  const fs::path chk_log = dir / st.default_log_filename();
  REQUIRE(st.default_log_filename() == "clean_fidelis_check.log");
  auto cl1 = st.export_log(chk_log);
  REQUIRE(cl1.has_value() && !(*cl1));
  const std::string cl_txt1 = read_all_text(chk_log);
  for (char ch : cl_txt1) REQUIRE(static_cast<unsigned char>(ch) < 128);
  REQUIRE(cl_txt1.find("=====================================================================================\n") != std::string::npos);
  REQUIRE(cl_txt1.find("Rank Encode") != std::string::npos);
  REQUIRE(cl_txt1.find("SSIMU2(M/P5)") != std::string::npos);
  REQUIRE(cl_txt1.find("Worst Scene Windows (Diagnostic Breakdown):\n") != std::string::npos);
  auto cl2 = st.export_log(chk_log);
  REQUIRE(cl2.has_value() && *cl2);
  const std::string cl_txt2 = read_all_text(chk_log);
  const size_t p1 = cl_txt2.find("Worst Scene Windows (Diagnostic Breakdown):");
  REQUIRE(p1 != std::string::npos && cl_txt2.find("Worst Scene Windows (Diagnostic Breakdown):", p1 + 1) != std::string::npos);
  REQUIRE(st.export_json(dir / "check.json").has_value());
  const std::string cj = read_all_text(dir / "check.json");
  REQUIRE(cj.find("\"worst_windows\"") != std::string::npos);
  REQUIRE(cj.find("\"introduced_banded_ranges\"") != std::string::npos);

  // Duration mismatch in Check tab must immediately flag an error and refuse start_run()
  const fs::path short_p = dir / "short_snippet.y4m";
  write_gui_test_y4m(short_p, 256, 144, 8, true);
  st.clear_inputs();
  st.add_dropped_files({clean_p, short_p});
  REQUIRE(!st.input_validation_error.empty());
  REQUIRE(st.input_validation_error.find("duration mismatch") != std::string::npos);
  REQUIRE(!st.start_run());

  fs::remove_all(dir);
}
