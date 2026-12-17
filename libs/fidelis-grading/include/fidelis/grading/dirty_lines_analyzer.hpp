#pragma once

#include "fidelis/core/types.hpp"
#include "fidelis/grading/transparency_grader.hpp"
#include "fidelis/io/video_source.hpp"
#include "fidelis/metrics/dirty_lines.hpp"

#include <array>
#include <atomic>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fidelis::grading {

enum class EdgeRepairPreset : uint8_t {
  ContinuityFixer = 0,
  BalanceBorders = 1,
  FillMargins = 2
};

[[nodiscard]] inline const char* edge_repair_preset_name(EdgeRepairPreset p) noexcept {
  switch (p) {
    case EdgeRepairPreset::ContinuityFixer: return "ContinuityFixer";
    case EdgeRepairPreset::BalanceBorders: return "BalanceBorders";
    case EdgeRepairPreset::FillMargins: return "FillMargins";
  }
  return "ContinuityFixer";
}

struct DirtyLinesSlotProfile {
  int slot_id = 1;
  std::array<int, 4> depth{0, 0, 0, 0};      // [Left, Top, Right, Bottom]
  std::array<bool, 4> is_dead{false, false, false, false};
  int frame_count = 0;

  [[nodiscard]] std::string format_avs_filter_expr(EdgeRepairPreset preset) const {
    const int L = depth[0], T = depth[1], R = depth[2], B = depth[3];
    const int max_d = std::max({L, T, R, B});
    if (max_d <= 0) return "last";

    std::array<int, 4> dead_d{0, 0, 0, 0}, rec_d{0, 0, 0, 0};
    bool any_dead = false, any_rec = false;
    for (int e = 0; e < 4; ++e) {
      if (depth[e] <= 0) continue;
      if (preset == EdgeRepairPreset::FillMargins || is_dead[e]) {
        dead_d[e] = depth[e]; any_dead = true;
      } else {
        rec_d[e] = depth[e]; any_rec = true;
      }
    }

    std::string out;
    if (any_dead) {
      out = std::format("FillMargins({}, {}, {}, {})", dead_d[0], dead_d[1], dead_d[2], dead_d[3]);
    }
    if (any_rec) {
      const int r_max = std::max({rec_d[0], rec_d[1], rec_d[2], rec_d[3]});
      std::string rec_call;
      if (preset == EdgeRepairPreset::BalanceBorders) {
        rec_call = std::format("BalanceBorders(cTop={}, cBottom={}, cLeft={}, cRight={})",
                               rec_d[1], rec_d[3], rec_d[0], rec_d[2]);
      } else {
        rec_call = std::format("ContinuityFixer(left={}, top={}, right={}, bottom={}, radius={})",
                               rec_d[0], rec_d[1], rec_d[2], rec_d[3], std::max(2, r_max + 1));
      }
      out = out.empty() ? rec_call : (out + "." + rec_call);
    }
    return out;
  }
};

struct DirtyLinesCrConfig {
  bool use_int_mode = true;
  std::string variable_name = "dl";
  EdgeRepairPreset preset = EdgeRepairPreset::ContinuityFixer;
};

struct DirtyLinesOptions {
  ComputeBackendPref backend = ComputeBackendPref::Auto;
  io::DecoderBackend decoder = io::DecoderBackend::Auto;
  bool auto_crop = true;
  std::optional<core::CropRect> manual_crop;
  int start_frame = 0;
  int max_frames = 0;
  int frame_stride = 1;
  int num_threads = 0;
  float sdr_white_nits = 100.0f;
  double range_threshold_jnd = 1.0;
  bool keep_frame_trace = false;
  const std::atomic<bool>* cancel_requested = nullptr;
  std::function<void(int done, int total, double fps)> on_progress;
};

struct DirtyLinesFrameTrace {
  int frame_idx = 0;
  double timestamp_sec = 0.0;
  metrics::DirtyLinesFrameResult metrics;
};

struct DirtyLinesInputReport {
  std::string input_path;
  core::VideoMetadata meta;
  std::string input_backend;
  int frames_evaluated = 0;

  double cleanliness_score = 100.0;
  metrics::DirtyLinesTier tier = metrics::DirtyLinesTier::Clean;
  double severity_mean = 0.0;
  double severity_p95 = 0.0;
  double peak_severity = 0.0;
  int dirty_frame_count = 0;

  core::CropRect recommended_crop{};
  bool has_matte_bars = false;
  bool has_variable_aspect = false;
  std::array<metrics::DirtyEdgeSummary, 4> edges{};

  bool is_global_uniform_fix = false;
  std::array<int, 4> dominant_depths{0, 0, 0, 0};
  std::array<bool, 4> dominant_dead{false, false, false, false};
  std::vector<DirtyLinesSlotProfile> repair_slots;
  std::vector<int> range_default_slots;

  std::vector<metrics::DirtyLinesRange> dirty_ranges;
  std::vector<DirtyLinesFrameTrace> frame_trace;
  std::vector<std::string> warnings;
};

struct DirtyLinesSessionResult {
  std::string compute_backend;
  int threads_used = 1;
  double range_threshold_jnd = 1.0;
  bool auto_crop = true;
  int total_frames_evaluated = 0;
  std::vector<DirtyLinesInputReport> reports;
};

[[nodiscard]] std::expected<DirtyLinesSessionResult, std::string> analyze_dirty_lines(
    const std::vector<std::pair<std::string, io::IVideoSource*>>& inputs,
    const DirtyLinesOptions& opts = {});

[[nodiscard]] std::expected<DirtyLinesSessionResult, std::string> analyze_dirty_lines_files(
    const std::vector<std::filesystem::path>& input_paths,
    const DirtyLinesOptions& opts = {});

}  // namespace fidelis::grading
