#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/core/types.hpp"
#include "fidelis/metrics/banding.hpp"
#include "fidelis/metrics/dirty_lines.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace fidelis::gui {

enum class InspectorViewMode : uint8_t {
  NormalSdr = 0,
  AbCompare = 1,
  HistogramLuma = 2,
  PerceptualHeatmap = 3,
  EdgeStrips = 4
};

[[nodiscard]] inline const char* inspector_view_mode_name(InspectorViewMode m) noexcept {
  switch (m) {
    case InspectorViewMode::NormalSdr: return "Normal SDR";
    case InspectorViewMode::AbCompare: return "A/B Compare";
    case InspectorViewMode::HistogramLuma: return "Histogram(\"luma\")";
    case InspectorViewMode::PerceptualHeatmap: return "JND Heatmap";
    case InspectorViewMode::EdgeStrips: return "Edge Strips";
  }
  return "Normal SDR";
}

struct PixelProbeInfo {
  bool valid = false;
  int x = 0;
  int y = 0;
  int bit_depth = 8;
  bool is_rgb = false;
  int raw_c0 = 0;
  int raw_c1 = 0;
  int raw_c2 = 0;
  float display_nits = 0.0f;
  float tile_jnd = 0.0f;
  int edge_side = -1;
  int edge_depth = -1;
  float edge_delta_jnd = 0.0f;
};

struct RenderedFrameBuffer {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> bgra;  // width * height * 4 (B, G, R, A=255)
  int tiles_x = 0;
  int tiles_y = 0;
  std::vector<float> tile_jnd;  // 16x16 macro-tile banding JND map
  bool has_live_lines = false;
  metrics::DirtyLinesFrameResult live_lines_info{};
};

struct FrameRenderOptions {
  InspectorViewMode mode = InspectorViewMode::NormalSdr;
  bool ab_show_source = false;
  bool ab_split_wipe = false;
  float ab_split_x = 0.5f;
  bool check_diff_heatmap = false;
  float sdr_white_nits = 100.0f;
  bool compute_lines_info = false;
  bool lines_auto_crop = true;
  double lines_threshold_jnd = 1.0;
  std::optional<core::CropRect> lines_manual_crop;
};

void render_frame_bgra(
    const core::PlanarFrame& target_frame,
    const core::VideoMetadata& target_meta,
    const core::PlanarFrame* ref_frame,
    const core::VideoMetadata* ref_meta,
    const FrameRenderOptions& opts,
    RenderedFrameBuffer& out);

[[nodiscard]] PixelProbeInfo probe_frame_pixel(
    const core::PlanarFrame& frame,
    const core::VideoMetadata& meta,
    const RenderedFrameBuffer& rendered,
    float sdr_white_nits,
    int x,
    int y) noexcept;

}  // namespace fidelis::gui
