#include "fidelis/grading/banding_analyzer.hpp"
#include "fidelis/grading/conditional_reader_export.hpp"
#include "fidelis/grading/dirty_lines_analyzer.hpp"
#include "fidelis/grading/dirty_lines_export.hpp"
#include "fidelis/grading/transparency_grader.hpp"
#include "fidelis_test.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

using namespace fidelis::core;
using namespace fidelis::io;
using namespace fidelis::grading;

namespace {

enum class DistortionMode { Identical, Transparent1Lsb, DenoisedPlastic, OneRuinedScene, OversharpenHack };

class SyntheticBluRaySource final : public IVideoSource {
 public:
  SyntheticBluRaySource(int w, int h, int frames, DistortionMode mode) : mode_(mode) {
    meta_.width = w; meta_.height = h; meta_.num_frames = frames;
    meta_.fps_num = 24; meta_.fps_den = 1;
    meta_.format = PixelFormat::YUV420; meta_.sample_type = SampleType::UInt8;
    meta_.bit_depth = 8; meta_.matrix = ColorMatrix::BT709;
    meta_.transfer = ColorTransfer::BT709; meta_.range = ColorRange::Limited;
  }

  const VideoMetadata& metadata() const noexcept override { return meta_; }
  bool is_random_access() const noexcept override { return true; }
  std::string backend_description() const override { return "SyntheticBluRay"; }

  std::expected<void, std::string> read_frame(int idx, PlanarFrame& out) override {
    out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
    const int w = meta_.width, h = meta_.height;
    std::vector<float> y_base(w * h);
    std::vector<float> y_grain(w * h);
    uint32_t st = 1000u + static_cast<uint32_t>(idx) * 7919u;

    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        float bg = (x < w / 2) ? 45.0f : (95.0f + 50.0f * (static_cast<float>(x) / w));
        float obj = (((x + idx * 2) / 24 + y / 24) & 1) ? 18.0f : -12.0f;
        st = st * 1664525u + 1013904223u;
        float g = (static_cast<float>(st >> 16) / 65535.0f - 0.5f) * 26.0f;  // 35mm grain
        y_base[y * w + x] = bg + obj;
        y_grain[y * w + x] = g;
      }
    }

    for (int y = 0; y < h; ++y) {
      uint8_t* row = out.data(0) + y * out.stride(0);
      for (int x = 0; x < w; ++x) {
        float val = y_base[y * w + x] + y_grain[y * w + x];
        if (mode_ == DistortionMode::Transparent1Lsb) {
          val = std::round(val / 2.0f) * 2.0f;  // Subtle 1-LSB quantization keeping grain intact
        } else if (mode_ == DistortionMode::DenoisedPlastic) {
          val = y_base[y * w + x];  // Completely stripped film grain!
        } else if (mode_ == DistortionMode::OneRuinedScene && idx >= 18) {
          int bx = (x / 16) * 16, by = (y / 16) * 16;
          val = y_base[by * w + bx] * 0.65f;  // Severe macroblocking on frames 18..23
        } else if (mode_ == DistortionMode::OversharpenHack) {
          val = y_base[y * w + x] + y_grain[y * w + x] * 1.9f;  // Unsharp HF boost cheat
        }
        row[x] = static_cast<uint8_t>(std::clamp(std::lround(val), 16L, 235L));
      }
    }
    for (int p = 1; p <= 2; ++p) {
      for (int y = 0; y < out.plane_height(p); ++y) {
        std::fill_n(out.data(p) + y * out.stride(p), out.plane_width(p), uint8_t{128});
      }
    }
    return {};
  }

 private:
  VideoMetadata meta_;
  DistortionMode mode_;
};

}  // namespace

FIDELIS_TEST(multi_encode_1_to_5_grading_and_bluray_tail_gating) {
  SyntheticBluRaySource src(160, 128, 24, DistortionMode::Identical);
  SyntheticBluRaySource e_id(160, 128, 24, DistortionMode::Identical);
  SyntheticBluRaySource e_tr(160, 128, 24, DistortionMode::Transparent1Lsb);
  SyntheticBluRaySource e_dn(160, 128, 24, DistortionMode::DenoisedPlastic);
  SyntheticBluRaySource e_bad(160, 128, 24, DistortionMode::OneRuinedScene);
  SyntheticBluRaySource e_sh(160, 128, 24, DistortionMode::OversharpenHack);

  std::vector<std::pair<std::string, IVideoSource*>> list = {
      {"denoised_plastic", &e_dn},
      {"one_ruined_scene", &e_bad},
      {"identical", &e_id},
      {"oversharpen_hack", &e_sh},
      {"transparent_grain", &e_tr},
  };

  GradeOptions opts;
  opts.backend = ComputeBackendPref::Auto;
  auto res = grade_encodes(src, list, opts);
  REQUIRE(res.has_value());
  REQUIRE(res->frames_evaluated == 24);
  REQUIRE(res->reports.size() == 5);
  REQUIRE(res->dominant_regime != fidelis::metrics::GrainRegime::CleanDigital);

  auto find_rep = [&](const std::string& n) -> const EncodeReport& {
    for (const auto& r : res->reports) if (r.encode_path == n) return r;
    throw std::runtime_error("Missing report: " + n);
  };

  const auto& r_id = find_rep("identical");
  const auto& r_tr = find_rep("transparent_grain");
  const auto& r_dn = find_rep("denoised_plastic");
  const auto& r_bad = find_rep("one_ruined_scene");
  const auto& r_sh = find_rep("oversharpen_hack");

  REQUIRE_NEAR(r_id.transparency_score, 100.0, 1e-6);
  REQUIRE(r_id.tier == TransparencyTier::ReferenceMaster);
  REQUIRE(res->reports[0].encode_path == "identical");

  REQUIRE(r_tr.transparency_score >= 88.0);
  REQUIRE(r_tr.transparency_score > r_dn.transparency_score + 10.0);
  REQUIRE(r_tr.transparency_score > r_sh.transparency_score + 5.0);
  REQUIRE(r_dn.transparency_score < 78.0);
  REQUIRE(r_sh.oversharpen_penalty > 5.0);

  // One ruined scene at frames 18..23 must pull down score and appear as worst_windows[0]
  REQUIRE(r_bad.transparency_score < r_tr.transparency_score);
  REQUIRE(!r_bad.worst_windows.empty());
  REQUIRE(r_bad.worst_windows[0].window_score < 85.0);
}

FIDELIS_TEST(parallel_multithreaded_determinism_and_1080p_speed) {
  // 36 frames spans 3 batches (16 + 16 + 4) to verify carry-over history parity across threads
  SyntheticBluRaySource src(160, 128, 36, DistortionMode::Identical);
  SyntheticBluRaySource enc(160, 128, 36, DistortionMode::Transparent1Lsb);
  std::vector<std::pair<std::string, IVideoSource*>> list = {{"enc", &enc}};

  GradeOptions o1; o1.num_threads = 1; o1.backend = ComputeBackendPref::Auto;
  GradeOptions o16; o16.num_threads = 16; o16.backend = ComputeBackendPref::Auto;
  GradeOptions o_cpu; o_cpu.num_threads = 16; o_cpu.backend = ComputeBackendPref::Cpu;
  auto r1 = grade_encodes(src, list, o1);
  auto r16 = grade_encodes(src, list, o16);
  auto r_cpu = grade_encodes(src, list, o_cpu);
  REQUIRE(r1.has_value() && r16.has_value() && r_cpu.has_value());
  REQUIRE_NEAR(r1->reports[0].transparency_score, r16->reports[0].transparency_score, 1e-4);
  REQUIRE_NEAR(r1->reports[0].cvvdp_jod_mean, r16->reports[0].cvvdp_jod_mean, 1e-4);
  REQUIRE_NEAR(r1->reports[0].ssimulacra2_mean, r16->reports[0].ssimulacra2_mean, 1e-4);
  REQUIRE_NEAR(r1->reports[0].temporal_grain_refresh, r16->reports[0].temporal_grain_refresh, 1e-4);
  REQUIRE_NEAR(r16->reports[0].transparency_score, r_cpu->reports[0].transparency_score, 0.08);
  REQUIRE_NEAR(r16->reports[0].cvvdp_jod_mean, r_cpu->reports[0].cvvdp_jod_mean, 0.05);
  REQUIRE_NEAR(r16->reports[0].ssimulacra2_mean, r_cpu->reports[0].ssimulacra2_mean, 0.35);
  REQUIRE_NEAR(r16->reports[0].grain_fidelity_mean, r_cpu->reports[0].grain_fidelity_mean, 0.50);
  REQUIRE_NEAR(r16->reports[0].temporal_grain_refresh, r_cpu->reports[0].temporal_grain_refresh, 0.02);
  REQUIRE_NEAR(r16->reports[0].butteraugli_peak_p99, r_cpu->reports[0].butteraugli_peak_p99, 0.005);

  // Pre-rendered 1920x1080 source/encode measuring steady-state multi-threaded + RTX 4090 throughput
  class Cached1080pSource final : public IVideoSource {
   public:
    Cached1080pSource(int frames, uint8_t bias) {
      meta_.width = 1920; meta_.height = 1080; meta_.num_frames = frames;
      meta_.fps_num = 24; meta_.fps_den = 1;
      meta_.format = PixelFormat::YUV420; meta_.sample_type = SampleType::UInt8;
      meta_.bit_depth = 8; meta_.matrix = ColorMatrix::BT709;
      meta_.transfer = ColorTransfer::BT709; meta_.range = ColorRange::Limited;
      cached_.allocate(1920, 1080, PixelFormat::YUV420, SampleType::UInt8, 8);
      for (int y = 0; y < 1080; ++y) {
        auto* row = cached_.data(0) + y * cached_.stride(0);
        for (int x = 0; x < 1920; ++x) row[x] = static_cast<uint8_t>(40 + ((x + y + bias) % 160));
      }
      for (int p = 1; p <= 2; ++p) {
        for (int y = 0; y < cached_.plane_height(p); ++y) {
          std::fill_n(cached_.data(p) + y * cached_.stride(p), cached_.plane_width(p), uint8_t{128});
        }
      }
    }
    const VideoMetadata& metadata() const noexcept override { return meta_; }
    bool is_random_access() const noexcept override { return true; }
    std::string backend_description() const override { return "Cached1080p"; }
    std::expected<void, std::string> read_frame(int, PlanarFrame& out) override {
      out.allocate(1920, 1080, PixelFormat::YUV420, SampleType::UInt8, 8);
      for (int p = 0; p < 3; ++p) {
        std::memcpy(out.data(p), cached_.data(p), out.stride(p) * out.plane_height(p));
      }
      return {};
    }
   private:
    VideoMetadata meta_;
    PlanarFrame cached_;
  };

  const int kBenchFrames = (std::thread::hardware_concurrency() >= 16) ? 64 : 16;
  Cached1080pSource src1080(kBenchFrames, 0);
  Cached1080pSource enc1080(kBenchFrames, 2);
  std::vector<std::pair<std::string, IVideoSource*>> list1080 = {{"1080p", &enc1080}};
  GradeOptions o_fast; o_fast.num_threads = 0; o_fast.backend = ComputeBackendPref::Auto;
  std::chrono::steady_clock::time_point t_warm{}, t_last{};
  int warm_frames = 0, last_frames = 0;
  o_fast.on_progress = [&](int done, int total, double) {
    const auto now = std::chrono::steady_clock::now();
    if (warm_frames == 0 && done > 0 && done < total) {
      t_warm = now;
      warm_frames = done;
    }
    t_last = now;
    last_frames = done;
  };
  const auto t0 = std::chrono::steady_clock::now();
  auto r1080 = grade_encodes(src1080, list1080, o_fast);
  const auto t1 = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration<double>(t1 - t0).count();
  REQUIRE(r1080.has_value());
  const double total_fps = static_cast<double>(kBenchFrames) / std::max(elapsed, 1e-6);
  const bool has_steady = (warm_frames > 0 && last_frames > warm_frames);
  const double steady_sec = has_steady ? std::chrono::duration<double>(t_last - t_warm).count() : elapsed;
  const double steady_fps = has_steady
                                ? static_cast<double>(last_frames - warm_frames) / std::max(steady_sec, 1e-6)
                                : total_fps;
  std::cout << "  1080p throughput (" << r1080->compute_backend << "): total=" << total_fps
            << " fps (" << elapsed << "s/" << kBenchFrames << "f), steady-state=" << steady_fps
            << " fps (" << steady_sec << "s/" << (last_frames - warm_frames) << "f)\n";
  if (r1080->threads_used >= 16 && r1080->compute_backend.starts_with("Vulkan")) {
    REQUIRE(steady_fps > 15.0);
  } else {
    REQUIRE(steady_fps > 0.5);
  }
}

FIDELIS_TEST(upper_bound_high_resolution_discrimination_and_tiers) {
  class QuantizedBluRaySource final : public IVideoSource {
   public:
    QuantizedBluRaySource(int w, int h, int frames, float q_step, float grain_keep)
        : q_step_(q_step), grain_keep_(grain_keep) {
      meta_.width = w; meta_.height = h; meta_.num_frames = frames;
      meta_.fps_num = 24; meta_.fps_den = 1;
      meta_.format = PixelFormat::YUV420; meta_.sample_type = SampleType::UInt8;
      meta_.bit_depth = 8; meta_.matrix = ColorMatrix::BT709;
      meta_.transfer = ColorTransfer::BT709; meta_.range = ColorRange::Limited;
    }
    const VideoMetadata& metadata() const noexcept override { return meta_; }
    bool is_random_access() const noexcept override { return true; }
    std::string backend_description() const override { return "QuantizedBluRay"; }
    std::expected<void, std::string> read_frame(int idx, PlanarFrame& out) override {
      out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
      const int w = meta_.width, h = meta_.height;
      uint32_t st = 4000u + static_cast<uint32_t>(idx) * 6151u;
      for (int y = 0; y < h; ++y) {
        uint8_t* row = out.data(0) + y * out.stride(0);
        for (int x = 0; x < w; ++x) {
          float bg = (x < w / 2) ? 48.0f : (96.0f + 45.0f * (static_cast<float>(x) / w));
          float obj = (((x + idx * 2) / 24 + y / 24) & 1) ? 16.0f : -12.0f;
          st = st * 1664525u + 1013904223u;
          float g = (static_cast<float>(st >> 16) / 65535.0f - 0.5f) * 24.0f;
          float val = bg + obj + g * grain_keep_;
          if (q_step_ > 0.0f) val = std::round(val / q_step_) * q_step_;
          row[x] = static_cast<uint8_t>(std::clamp(std::lround(val), 16L, 235L));
        }
      }
      for (int p = 1; p <= 2; ++p) {
        for (int y = 0; y < out.plane_height(p); ++y) {
          std::fill_n(out.data(p) + y * out.stride(p), out.plane_width(p), uint8_t{128});
        }
      }
      return {};
    }
   private:
    VideoMetadata meta_;
    float q_step_;
    float grain_keep_;
  };

  QuantizedBluRaySource src(160, 128, 12, 0.0f, 1.00f);
  QuantizedBluRaySource e0(160, 128, 12, 0.0f, 1.00f);
  QuantizedBluRaySource e1(160, 128, 12, 1.4f, 0.96f);
  QuantizedBluRaySource e2(160, 128, 12, 3.0f, 0.90f);
  QuantizedBluRaySource e3(160, 128, 12, 5.2f, 0.82f);
  QuantizedBluRaySource e4(160, 128, 12, 8.5f, 0.72f);

  std::vector<std::pair<std::string, IVideoSource*>> list = {
      {"q0", &e0}, {"q1", &e1}, {"q2", &e2}, {"q3", &e3}, {"q4", &e4}};
  GradeOptions opts;
  opts.backend = ComputeBackendPref::Auto;
  auto res = grade_encodes(src, list, opts);
  REQUIRE(res.has_value());

  auto score_of = [&](const std::string& n) -> const EncodeReport& {
    for (const auto& r : res->reports) if (r.encode_path == n) return r;
    throw std::runtime_error("Missing " + n);
  };
  const auto& r0 = score_of("q0");
  const auto& r1 = score_of("q1");
  const auto& r2 = score_of("q2");
  const auto& r3 = score_of("q3");
  const auto& r4 = score_of("q4");
  std::cout << "  Upper-bound spread: q0=" << r0.transparency_score << " (" << transparency_tier_name(r0.tier)
            << "), q1=" << r1.transparency_score << " (" << transparency_tier_name(r1.tier)
            << "), q2=" << r2.transparency_score << " (" << transparency_tier_name(r2.tier)
            << "), q3=" << r3.transparency_score << " (" << transparency_tier_name(r3.tier)
            << "), q4=" << r4.transparency_score << " (" << transparency_tier_name(r4.tier) << ")\n";

  REQUIRE_NEAR(r0.transparency_score, 100.0, 1e-6);
  REQUIRE(r0.tier == TransparencyTier::ReferenceMaster);
  REQUIRE(r0.transparency_score > r1.transparency_score + 1.5);
  REQUIRE(r1.transparency_score > r2.transparency_score + 2.5);
  REQUIRE(r2.transparency_score > r3.transparency_score + 2.5);
  REQUIRE(r3.transparency_score > r4.transparency_score + 2.5);
  REQUIRE(r1.transparency_score >= 92.0);
  REQUIRE(r2.tier != r0.tier);
  REQUIRE(r3.tier != r1.tier);
}

FIDELIS_TEST(banding_analyzer_and_grader_banding_integration) {
  class GradientSceneSource final : public IVideoSource {
   public:
    GradientSceneSource(int w, int h, int frames, bool quantize_mid_scene)
        : quant_(quantize_mid_scene) {
      meta_.width = w; meta_.height = h; meta_.num_frames = frames;
      meta_.fps_num = 24; meta_.fps_den = 1;
      meta_.format = PixelFormat::YUV420; meta_.sample_type = SampleType::UInt8;
      meta_.bit_depth = 8; meta_.matrix = ColorMatrix::BT709;
      meta_.transfer = ColorTransfer::BT709; meta_.range = ColorRange::Limited;
    }
    const VideoMetadata& metadata() const noexcept override { return meta_; }
    bool is_random_access() const noexcept override { return true; }
    std::string backend_description() const override { return "GradientScene"; }
    std::expected<void, std::string> read_frame(int idx, PlanarFrame& out) override {
      out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
      const int w = meta_.width, h = meta_.height;
      const bool band_shot = quant_ && (idx >= 4 && idx < 10);
      for (int y = 0; y < h; ++y) {
        auto* row = out.data(0) + y * out.stride(0);
        for (int x = 0; x < w; ++x) {
          const float t = static_cast<float>(x) / static_cast<float>(w - 1);
          float v = 42.0f + t * 90.0f;
          if (band_shot) v = 42.0f + std::floor(t * 9.0f + 0.5f) * 10.0f;
          row[x] = static_cast<uint8_t>(std::clamp(std::lround(v), 16L, 235L));
        }
      }
      for (int p = 1; p <= 2; ++p) {
        for (int y = 0; y < out.plane_height(p); ++y) {
          std::fill_n(out.data(p) + y * out.stride(p), out.plane_width(p), uint8_t{128});
        }
      }
      return {};
    }
   private:
    VideoMetadata meta_;
    bool quant_;
  };

  GradientSceneSource clean_src(256, 128, 14, false);
  GradientSceneSource banded_enc(256, 128, 14, true);

  // 1. Standalone BandingAnalyzer GPU vs CPU parity (blind + --ref)
  BandingOptions bo_gpu; bo_gpu.backend = ComputeBackendPref::Auto; bo_gpu.keep_frame_trace = true;
  BandingOptions bo_cpu; bo_cpu.backend = ComputeBackendPref::Cpu; bo_cpu.keep_frame_trace = true;
  std::vector<std::pair<std::string, IVideoSource*>> ins = {{"clean", &clean_src}, {"banded", &banded_enc}};

  auto bg = analyze_banding(nullptr, "", ins, bo_gpu);
  auto bc = analyze_banding(nullptr, "", ins, bo_cpu);
  REQUIRE(bg.has_value() && bc.has_value());
  REQUIRE(bg->reports.size() == 2 && bc->reports.size() == 2);
  REQUIRE(bg->reports[0].input_path == "clean");
  REQUIRE(bg->reports[0].banding_score > 96.0);
  REQUIRE(bg->reports[0].banded_ranges.empty());
  REQUIRE(bg->reports[1].input_path == "banded");
  REQUIRE(bg->reports[1].banding_score < 85.0);
  REQUIRE(bg->reports[1].banded_ranges.size() == 1);
  REQUIRE(bg->reports[1].banded_ranges[0].start_frame == 4);
  REQUIRE(bg->reports[1].banded_ranges[0].end_frame == 9);
  REQUIRE(bg->reports[1].frame_trace.size() == 14);
  REQUIRE_NEAR(bg->reports[1].banding_score, bc->reports[1].banding_score, 0.5);
  REQUIRE_NEAR(bg->reports[1].severity_mean, bc->reports[1].severity_mean, 0.06);

  // 2. Reference-differential mode: banded_enc vs banded_enc => 0 introduced; vs clean_src => range 4..9
  std::vector<std::pair<std::string, IVideoSource*>> ref_in = {{"banded", &banded_enc}};
  auto bref_same = analyze_banding(&banded_enc, "banded_src", ref_in, bo_gpu);
  auto bref_diff = analyze_banding(&clean_src, "clean_src", ref_in, bo_gpu);
  REQUIRE(bref_same.has_value() && bref_diff.has_value());
  REQUIRE(bref_same->reports[0].introduced_mean < 0.05);
  REQUIRE(bref_same->reports[0].banded_ranges.empty());
  REQUIRE(bref_diff->reports[0].introduced_p95 > 1.8);
  REQUIRE(bref_diff->reports[0].banded_ranges.size() == 1);
  REQUIRE(bref_diff->reports[0].banded_ranges[0].start_frame == 4);
  REQUIRE(bref_diff->reports[0].banded_ranges[0].end_frame == 9);

  // 3. TransparencyGrader integration catches encoder-introduced banding on GPU and CPU
  GradeOptions go_gpu; go_gpu.backend = ComputeBackendPref::Auto; go_gpu.keep_frame_trace = true;
  GradeOptions go_cpu; go_cpu.backend = ComputeBackendPref::Cpu;
  auto gg = grade_encodes(clean_src, ref_in, go_gpu);
  auto gc = grade_encodes(clean_src, ref_in, go_cpu);
  REQUIRE(gg.has_value() && gc.has_value());
  REQUIRE(gg->reports[0].banding_intro_jnd > 1.5);
  REQUIRE(!gg->reports[0].banded_ranges.empty());
  REQUIRE(gg->reports[0].frame_trace.size() == 14);
  REQUIRE_NEAR(gg->reports[0].banding_intro_jnd, gc->reports[0].banding_intro_jnd, 0.08);
  REQUIRE_NEAR(gg->reports[0].transparency_score, gc->reports[0].transparency_score, 0.25);

  // 4. Cancellation hook aborts both grade_encodes and analyze_banding cleanly
  std::atomic<bool> cancelled{true};
  GradeOptions go_cancel; go_cancel.cancel_requested = &cancelled;
  BandingOptions bo_cancel; bo_cancel.cancel_requested = &cancelled;
  auto r_gc = grade_encodes(clean_src, ref_in, go_cancel);
  auto r_bc = analyze_banding(nullptr, "", ins, bo_cancel);
  REQUIRE(!r_gc.has_value() && r_gc.error().find("cancelled") != std::string::npos);
  REQUIRE(!r_bc.has_value() && r_bc.error().find("cancelled") != std::string::npos);

  // 5. ConditionalReader Type int category mapping, overrides, skip=0, and live AviSynth+ ConditionalSelect
  BandingSessionResult mock_sess;
  mock_sess.range_threshold_jnd = 1.0;
  BandingInputReport mock_rep;
  mock_rep.input_path = "movie.avs";
  fidelis::metrics::BandedRange r_dark;
  r_dark.start_frame = 2; r_dark.end_frame = 5; r_dark.category = fidelis::metrics::BandingCategory::DarkShadowLuma;
  r_dark.mean_severity_jnd = 2.1; r_dark.peak_severity_jnd = 2.6; r_dark.diagnosis = "Dark shadow luma banding";
  fidelis::metrics::BandedRange r_sky;
  r_sky.start_frame = 8; r_sky.end_frame = 11; r_sky.category = fidelis::metrics::BandingCategory::MidtoneSkyLuma;
  r_sky.mean_severity_jnd = 1.8; r_sky.peak_severity_jnd = 2.2; r_sky.diagnosis = "Midtone / sky luma gradient banding";
  fidelis::metrics::BandedRange r_skip;
  r_skip.start_frame = 13; r_skip.end_frame = 13; r_skip.category = fidelis::metrics::BandingCategory::SubtleContouring;
  r_skip.mean_severity_jnd = 1.1; r_skip.peak_severity_jnd = 1.1; r_skip.diagnosis = "Subtle localized false contouring";
  mock_rep.banded_ranges = {r_dark, r_sky, r_skip};

  ConditionalReaderConfig cr_cfg;
  cr_cfg.use_int_mode = true;
  cr_cfg.variable_name = "st";
  cr_cfg.category_ids = {1, 2, 3, 1, 0};  // SubtleContouring = 0 (skip)
  const std::string cr_text = format_conditional_reader_text(mock_rep, mock_sess, cr_cfg, "filter.txt",
                                                             {std::nullopt, std::nullopt, std::nullopt});
  REQUIRE(cr_text.find("Type int\nDefault 0\n") != std::string::npos);
  REQUIRE(cr_text.find("R 2 5 1\n") != std::string::npos);
  REQUIRE(cr_text.find("R 8 11 2\n") != std::string::npos);
  REQUIRE(cr_text.find("13 ") == std::string::npos);

  const std::string cr_ov = format_conditional_reader_text(mock_rep, mock_sess, cr_cfg, "filter.txt",
                                                           {std::nullopt, 3, 2});
  REQUIRE(cr_ov.find("R 8 11 3\n") != std::string::npos);
  REQUIRE(cr_ov.find("13 2\n") != std::string::npos);

  if (fidelis::io::is_avisynth_available()) {
    const auto orig_cwd = std::filesystem::current_path();
    const auto tmp_dir = std::filesystem::temp_directory_path() / "fidelis_cr_select_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    const auto cr_path = tmp_dir / "filter.txt";
    const auto avs_path = tmp_dir / "select_test.avs";
    {
      std::ofstream ofs(cr_path);
      ofs << cr_text;
    }
    {
      std::ofstream ofs(avs_path);
      ofs << "BlankClip(length=16, width=64, height=64, pixel_type=\"YUV420P8\", color_yuv=$208080)\n"
          << "db_dark  = BlankClip(length=16, width=64, height=64, pixel_type=\"YUV420P8\", color_yuv=$708080)\n"
          << "db_light = BlankClip(length=16, width=64, height=64, pixel_type=\"YUV420P8\", color_yuv=$D08080)\n"
          << "ConditionalSelect(\"st\", last, db_dark, db_light)\n"
          << "ConditionalReader(\"" << cr_path.generic_string() << "\", \"st\")\n";
    }
    auto avs = fidelis::io::open_avs_script(avs_path);
    REQUIRE(avs.has_value());
    PlanarFrame fr;
    REQUIRE((*avs)->read_frame(0, fr).has_value() && fr.data(0)[0] == 0x20);
    REQUIRE((*avs)->read_frame(3, fr).has_value() && fr.data(0)[0] == 0x70);
    REQUIRE((*avs)->read_frame(6, fr).has_value() && fr.data(0)[0] == 0x20);
    REQUIRE((*avs)->read_frame(9, fr).has_value() && fr.data(0)[0] == 0xD0);
    REQUIRE((*avs)->read_frame(13, fr).has_value() && fr.data(0)[0] == 0x20);
    avs->reset();
    std::filesystem::current_path(orig_cwd);
    std::filesystem::remove_all(tmp_dir);
  }
}

FIDELIS_TEST(dirty_lines_session_and_avisynth_slot_exports) {
  class SyntheticBorderSource final : public IVideoSource {
   public:
    SyntheticBorderSource(int w, int h, int frames, int dirty_mode) : mode_(dirty_mode) {
      meta_.width = w; meta_.height = h; meta_.num_frames = frames;
      meta_.fps_num = 24; meta_.fps_den = 1;
      meta_.format = PixelFormat::YUV420; meta_.sample_type = SampleType::UInt8;
      meta_.bit_depth = 8; meta_.matrix = ColorMatrix::BT709;
      meta_.transfer = ColorTransfer::BT709; meta_.range = ColorRange::Limited;
    }
    const VideoMetadata& metadata() const noexcept override { return meta_; }
    bool is_random_access() const noexcept override { return true; }
    std::string backend_description() const override { return "SyntheticBorder"; }
    std::expected<void, std::string> read_frame(int idx, PlanarFrame& out) override {
      out.allocate(meta_.width, meta_.height, meta_.format, meta_.sample_type, meta_.bit_depth);
      const int w = meta_.width, h = meta_.height;
      for (int y = 0; y < h; ++y) {
        uint8_t* row = out.data(0) + y * out.stride(0);
        for (int x = 0; x < w; ++x) {
          float yv = 115.0f + 45.0f * static_cast<float>(x) / w;
          if (mode_ == 1 && idx >= 4 && idx <= 9) {
            if (y == 0 || y == h - 1) yv = 62.0f;
          } else if (mode_ == 1 && idx >= 14 && idx <= 19) {
            if (y == h - 1) yv = 16.0f;  // dead bottom line on scene 2
          }
          row[x] = static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
        }
      }
      for (int p = 1; p <= 2; ++p)
        for (int y = 0; y < out.plane_height(p); ++y)
          std::fill_n(out.data(p) + y * out.stride(p), out.plane_width(p), uint8_t{128});
      return {};
    }
   private:
    VideoMetadata meta_;
    int mode_;
  };

  SyntheticBorderSource clean_src(320, 180, 24, 0);
  SyntheticBorderSource dirty_src(320, 180, 24, 1);
  DirtyLinesOptions opts;
  opts.backend = ComputeBackendPref::Auto;
  opts.keep_frame_trace = true;
  auto res = analyze_dirty_lines({{"dirty.avs", &dirty_src}, {"fixed.avs", &clean_src}}, opts);
  REQUIRE(res.has_value());
  REQUIRE(res->reports.size() == 2);
  REQUIRE(res->reports[0].input_path == "fixed.avs");
  REQUIRE(res->reports[0].cleanliness_score >= 98.0);
  REQUIRE(res->reports[0].dirty_ranges.empty());

  const auto& dr = res->reports[1];
  REQUIRE(dr.input_path == "dirty.avs");
  REQUIRE(dr.cleanliness_score < 90.0);
  REQUIRE(dr.dirty_ranges.size() >= 2);
  REQUIRE(dr.repair_slots.size() >= 2);
  REQUIRE(!dr.is_global_uniform_fix);

  DirtyLinesCrConfig cf;
  cf.preset = EdgeRepairPreset::ContinuityFixer;
  const std::string sn_cf = format_lines_avisynth_snippet(dr, cf, "dirty_cr.txt");
  REQUIRE(sn_cf.find("ContinuityFixer(") != std::string::npos);
  REQUIRE(sn_cf.find("FillMargins(") != std::string::npos);
  REQUIRE(sn_cf.find("ConditionalSelect(\"dl\", last") != std::string::npos);

  cf.preset = EdgeRepairPreset::BalanceBorders;
  const std::string sn_bb = format_lines_avisynth_snippet(dr, cf, "dirty_cr.txt");
  REQUIRE(sn_bb.find("BalanceBorders(") != std::string::npos);

  const std::string cr = format_lines_conditional_reader_text(dr, *res, cf, "dirty_cr.txt");
  REQUIRE(cr.find("Type int\nDefault 0\n") != std::string::npos);
  REQUIRE(cr.find("R ") != std::string::npos);

  const std::string rep_txt = format_lines_human_report(*res, EdgeRepairPreset::ContinuityFixer, "2026-12-17 00:00:00");
  REQUIRE(rep_txt.find("Dirty-Lines Analysis") != std::string::npos);
  const std::string js = format_lines_json(*res, EdgeRepairPreset::ContinuityFixer, true);
  REQUIRE(js.find("\"tool\": \"lines\"") != std::string::npos);
  REQUIRE(js.find("\"repair_slots\":") != std::string::npos);
  const std::string csv = format_lines_trace_csv(*res);
  REQUIRE(csv.find("input,frame,timestamp_sec") != std::string::npos);
}
