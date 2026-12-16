#include "fidelis/grading/transparency_grader.hpp"
#include "fidelis_test.hpp"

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
