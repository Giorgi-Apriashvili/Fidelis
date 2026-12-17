#pragma once

#include "fidelis/color/color_pipeline.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fidelis::metrics {

enum class EdgeSide : uint8_t { Left = 0, Top = 1, Right = 2, Bottom = 3 };

[[nodiscard]] inline const char* edge_side_name(EdgeSide e) noexcept {
  switch (e) {
    case EdgeSide::Left: return "Left";
    case EdgeSide::Top: return "Top";
    case EdgeSide::Right: return "Right";
    case EdgeSide::Bottom: return "Bottom";
  }
  return "Unknown";
}

enum class DirtyLineCategory : uint8_t {
  Clean = 0,
  DimmedLuma = 1,
  BrightOvershoot = 2,
  ChromaBleed = 3,
  DeadBlanked = 4
};

[[nodiscard]] inline const char* dirty_line_category_name(DirtyLineCategory c) noexcept {
  switch (c) {
    case DirtyLineCategory::Clean: return "Clean border";
    case DirtyLineCategory::DimmedLuma: return "Dimmed / soft-matte edge";
    case DirtyLineCategory::BrightOvershoot: return "Bright overshoot / ringing halo";
    case DirtyLineCategory::ChromaBleed: return "4:2:0 chroma bleed / edge fringe";
    case DirtyLineCategory::DeadBlanked: return "Dead / blanked scanline";
  }
  return "Unknown";
}

enum class DirtyLinesTier : uint8_t { Clean, Negligible, Mild, Moderate, Noticeable, Severe };

[[nodiscard]] inline const char* dirty_lines_tier_name(DirtyLinesTier t) noexcept {
  switch (t) {
    case DirtyLinesTier::Clean: return "Clean Borders";
    case DirtyLinesTier::Negligible: return "Negligible Edge Trace";
    case DirtyLinesTier::Mild: return "Mild Dirty Lines";
    case DirtyLinesTier::Moderate: return "Moderate Dirty Lines";
    case DirtyLinesTier::Noticeable: return "Noticeable Dirty Borders";
    case DirtyLinesTier::Severe: return "Severe Dirty Borders";
  }
  return "Unknown";
}

struct DirtyLinesConfig {
  float peak_nits = 100.0f;
  float black_nits = 0.05f;
  double fps = 23.976;
  core::ColorTransfer transfer = core::ColorTransfer::BT709;
  double range_threshold_jnd = 1.0;
  bool auto_crop = true;
  std::optional<core::CropRect> manual_crop;
};

// Shared bit-for-bit between CPU AVX2 and Vulkan 1.3 dirty_lines.comp.
struct DirtyFrameBounds {
  int32_t raw_left = 0, raw_top = 0, raw_right = 0, raw_bottom = 0;
  int32_t crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
  uint32_t is_dark_fade = 0, has_matte_bars = 0, pad0 = 0, pad1 = 0;
};
static_assert(sizeof(DirtyFrameBounds) == 48);

// Per 32 px tangent segment descriptor along one active edge (d = 0..3).
struct DirtySegmentStats {
  float dl[4]{};
  float dc[4]{};
  float ac_ratio[4]{};
  float ac_corr[4]{};
  float dead_frac[4]{};
  float ctrl_luma = 0.0f;
  float ctrl_chroma = 0.0f;
  float ref_jnd_l = 0.0f;
  float ref_nits = 0.0f;
};
static_assert(sizeof(DirtySegmentStats) == 96);

struct DirtyFrameRaw {
  DirtyFrameBounds bounds{};
  std::array<float, 16> shot_grid{};
  std::array<std::array<float, 4>, 4> depth_luma{};     // [edge][d] signed excess JND
  std::array<std::array<float, 4>, 4> depth_chroma{};   // [edge][d] excess chroma JND
  std::array<std::array<float, 4>, 4> depth_dead{};     // [edge][d] dead blanked severity JND
  std::array<std::array<float, 4>, 4> depth_span{};     // [edge][d] coherent span fraction
  std::array<float, 4> edge_active_frac{};
  std::array<float, 4> edge_mean_ref_jnd{};
};

struct DirtyLinesFrameResult {
  std::array<double, 4> edge_severity_jnd{};
  std::array<int, 4> edge_depth_px{};
  std::array<DirtyLineCategory, 4> edge_category{
      DirtyLineCategory::Clean, DirtyLineCategory::Clean,
      DirtyLineCategory::Clean, DirtyLineCategory::Clean};
  std::array<double, 4> edge_signed_luma_jnd{};
  std::array<double, 4> edge_chroma_jnd{};
  std::array<std::array<float, 4>, 4> edge_row_jnd{};  // [edge][d] signed/total for Edge Strips overlay
  core::CropRect active_crop{};
  bool has_matte_bars = false;
  bool is_dark_fade = false;
  bool is_scene_cut = false;
  double frame_severity_jnd = 0.0;
  double cleanliness_score = 100.0;
};

struct DirtyEdgeSummary {
  EdgeSide side = EdgeSide::Left;
  int dominant_depth_px = 0;
  int max_depth_px = 0;
  double affected_frame_pct = 0.0;
  double mean_severity_jnd = 0.0;
  double peak_severity_jnd = 0.0;
  double mean_signed_luma_jnd = 0.0;
  double mean_chroma_jnd = 0.0;
  DirtyLineCategory dominant_category = DirtyLineCategory::Clean;
};

struct DirtyLinesRange {
  int start_frame = 0;
  int end_frame = 0;
  double start_sec = 0.0;
  double end_sec = 0.0;
  std::array<int, 4> edge_depth{};
  std::array<DirtyLineCategory, 4> edge_category{
      DirtyLineCategory::Clean, DirtyLineCategory::Clean,
      DirtyLineCategory::Clean, DirtyLineCategory::Clean};
  bool has_dead_edge = false;
  core::CropRect active_crop{};
  double mean_severity_jnd = 0.0;
  double peak_severity_jnd = 0.0;
  double range_score = 100.0;
  DirtyLineCategory dominant_category = DirtyLineCategory::Clean;
  std::string diagnosis;
};

struct DirtyLinesSequenceSummary {
  std::vector<DirtyLinesFrameResult> frames;
  std::array<DirtyEdgeSummary, 4> edges{};
  std::vector<DirtyLinesRange> ranges;
  core::CropRect recommended_crop{};
  bool has_matte_bars = false;
  bool has_variable_aspect = false;
};

struct DirtyLinesScratch {
  color::Image3F j_raw;
  std::vector<float> nits;
  std::vector<DirtySegmentStats> segs;
};

[[nodiscard]] inline float barten_jnd_black_floor(float black_nits) noexcept {
  const float L = (black_nits > 0.02f) ? black_nits : 0.02f;
  const float us = std::sqrt(L) + 0.55f;
  return (2.0f / 0.0155f) * (std::log(us) + 0.55f / us) - 183.14f;
}

[[nodiscard]] inline int dirty_lines_max_segs(int w, int h) noexcept {
  const int m = (w > h) ? w : h;
  return (m > 0) ? ((m + 31) / 32) : 1;
}

void compute_dirty_lines_segments_cpu(const color::Image3F& linear_rgb,
                                      const DirtyLinesConfig& cfg,
                                      DirtyLinesScratch& scratch,
                                      DirtyFrameBounds& out_bounds,
                                      std::array<float, 16>& out_shot_grid,
                                      std::vector<DirtySegmentStats>& out_segs,
                                      int& out_max_segs);

[[nodiscard]] DirtyFrameRaw reduce_dirty_frame_raw(const DirtyFrameBounds& bounds,
                                                   const std::array<float, 16>& shot_grid,
                                                   const DirtySegmentStats* segs,
                                                   int max_segs,
                                                   float j_black);

[[nodiscard]] DirtyLinesSequenceSummary finalize_dirty_lines_sequence(
    const std::vector<int>& frame_indices,
    const std::vector<DirtyFrameRaw>& raw_frames,
    int full_width,
    int full_height,
    double fps,
    double threshold_jnd);

[[nodiscard]] DirtyLinesFrameResult analyze_single_frame_dirty_lines(
    const color::Image3F& linear_rgb,
    const DirtyLinesConfig& cfg,
    DirtyLinesScratch& scratch);

[[nodiscard]] double map_dirty_lines_score(double severity_jnd) noexcept;
[[nodiscard]] DirtyLinesTier classify_dirty_lines_tier(double score) noexcept;
[[nodiscard]] std::string format_dirty_range_diagnosis(const std::array<int, 4>& depths,
                                                       const std::array<DirtyLineCategory, 4>& cats);

}  // namespace fidelis::metrics
