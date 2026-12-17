#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace fidelis::metrics {

enum class BandingTier : uint8_t {
  Clean,
  Negligible,
  Subtle,
  Moderate,
  Noticeable,
  Severe
};

[[nodiscard]] inline const char* banding_tier_name(BandingTier t) noexcept {
  switch (t) {
    case BandingTier::Clean: return "Clean / Imperceptible";
    case BandingTier::Negligible: return "Negligible / Trace";
    case BandingTier::Subtle: return "Subtle Banding";
    case BandingTier::Moderate: return "Moderate Banding";
    case BandingTier::Noticeable: return "Noticeable Banding";
    case BandingTier::Severe: return "Severe Banding";
  }
  return "Unknown";
}

struct BandingConfig {
  float peak_nits = 100.0f;
  float black_nits = 0.05f;
  float ppd = 60.0f;
  double fps = 23.976;
  core::ColorTransfer transfer = core::ColorTransfer::BT709;
  double range_threshold_jnd = 1.0;
};

// Compact 16x16 full-res macro-tile descriptor shared bit-for-bit by CPU and Vulkan GPU.
// Layout: [0]=raw_luma_sev, [1]=raw_chroma_sev, [2]=stoch_hf, [3]=mean_nits, [4]=mean_jnd_l, [5..7]=0.
struct BandingTileStats {
  float v[8]{};
};
static_assert(sizeof(BandingTileStats) == 32);

struct BandingFrameResult {
  double severity_jnd = 0.0;
  double banding_score = 100.0;
  double introduced_jnd = 0.0;
  double introduced_score = 100.0;
  double source_jnd = 0.0;

  double luma_jnd = 0.0;
  double shadow_jnd = 0.0;
  double mid_high_jnd = 0.0;
  double chroma_jnd = 0.0;
  double temporal_flicker_jnd = 0.0;
  double banded_area_pct = 0.0;
  double peak_tile_jnd = 0.0;
  double grain_mask_jnd = 0.0;
  bool is_scene_cut = false;
};

enum class BandingCategory : uint8_t {
  DarkShadowLuma = 0,
  MidtoneSkyLuma = 1,
  ChromaGradient = 2,
  TemporalFlicker = 3,
  SubtleContouring = 4,
  Count = 5
};

[[nodiscard]] inline const char* banding_category_name(BandingCategory c) noexcept {
  switch (c) {
    case BandingCategory::DarkShadowLuma: return "Dark shadow luma banding";
    case BandingCategory::MidtoneSkyLuma: return "Midtone / sky luma gradient banding";
    case BandingCategory::ChromaGradient: return "4:2:0 chroma gradient banding";
    case BandingCategory::TemporalFlicker: return "Temporal contour flicker / GOP pumping";
    case BandingCategory::SubtleContouring: return "Subtle localized false contouring";
    default: return "Clean gradient";
  }
}

struct BandedRange {
  int start_frame = 0;
  int end_frame = 0;
  double start_sec = 0.0;
  double end_sec = 0.0;
  double mean_severity_jnd = 0.0;
  double peak_severity_jnd = 0.0;
  double mean_introduced_jnd = 0.0;
  double range_score = 100.0;
  double banded_area_pct = 0.0;
  bool from_source = false;
  BandingCategory category = BandingCategory::SubtleContouring;
  double mean_luma_jnd = 0.0;
  double mean_shadow_jnd = 0.0;
  double mean_mid_high_jnd = 0.0;
  double mean_chroma_jnd = 0.0;
  double mean_flicker_jnd = 0.0;
  std::string diagnosis;
};

struct BandingTemporalState {
  int tiles_x = 0;
  int tiles_y = 0;
  bool valid = false;
  double prev_frame_dj = 0.0;
  std::vector<float> prev_spatial_b;
  std::vector<float> prev_mean_jnd_l;

  void reset() noexcept {
    valid = false;
    tiles_x = 0;
    tiles_y = 0;
    prev_frame_dj = 0.0;
  }
};

struct BandingScratch {
  color::Image3F j_raw;
  PlaneF l_nits;
  std::array<color::Image3F, 4> j_smooth;
  color::Image3F ds_tmp;
  PlaneF blur_tmp;
  std::vector<float> cell_stats;
  std::vector<float> cell_rough;
};

void compute_banding_tiles_cpu(const color::Image3F& linear_rgb,
                               const BandingConfig& cfg,
                               BandingScratch& scratch,
                               std::vector<BandingTileStats>& out_tiles,
                               int& out_tiles_x,
                               int& out_tiles_y);

[[nodiscard]] BandingFrameResult reduce_banding_tiles(
    const BandingTileStats* tiles,
    const BandingTileStats* ref_tiles,
    int tiles_x,
    int tiles_y,
    int frame_stride,
    BandingTemporalState* temp_state,
    BandingTemporalState* ref_temp_state);

[[nodiscard]] BandingFrameResult evaluate_banding_cpu(
    const color::Image3F& linear_rgb,
    const BandingConfig& cfg,
    BandingScratch& scratch,
    BandingTemporalState* temp_state = nullptr,
    int frame_stride = 1);

[[nodiscard]] BandingFrameResult evaluate_banding_pair_cpu(
    const color::Image3F& src_linear_rgb,
    const color::Image3F& enc_linear_rgb,
    const BandingConfig& cfg,
    BandingScratch& src_scratch,
    BandingScratch& enc_scratch,
    BandingTemporalState* src_temp_state = nullptr,
    BandingTemporalState* enc_temp_state = nullptr,
    int frame_stride = 1);

[[nodiscard]] double map_banding_score(double severity_jnd) noexcept;
[[nodiscard]] BandingTier classify_banding_tier(double banding_score) noexcept;

[[nodiscard]] BandingCategory classify_banding_segment(
    const std::vector<BandingFrameResult>& frames,
    size_t lo,
    size_t hi) noexcept;

[[nodiscard]] std::string diagnose_banding_segment(
    const std::vector<BandingFrameResult>& frames,
    size_t lo,
    size_t hi,
    bool has_reference);

[[nodiscard]] std::vector<BandedRange> segment_banded_ranges(
    const std::vector<int>& frame_indices,
    const std::vector<BandingFrameResult>& frames,
    double fps,
    double threshold_jnd,
    bool has_reference);

}  // namespace fidelis::metrics
