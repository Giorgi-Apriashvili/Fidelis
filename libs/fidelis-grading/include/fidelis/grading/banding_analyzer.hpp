#pragma once

#include "fidelis/core/types.hpp"
#include "fidelis/grading/transparency_grader.hpp"
#include "fidelis/io/video_source.hpp"
#include "fidelis/metrics/banding.hpp"

#include <atomic>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fidelis::grading {

struct BandingOptions {
  ComputeBackendPref backend = ComputeBackendPref::Auto;
  io::DecoderBackend decoder = io::DecoderBackend::Auto;
  std::optional<core::CropRect> manual_crop;
  int start_frame = 0;
  int max_frames = 0;
  int frame_stride = 1;
  int num_threads = 0;  // 0 = auto (all CPU threads)
  float sdr_white_nits = 100.0f;
  double range_threshold_jnd = 1.0;
  bool keep_frame_trace = false;
  const std::atomic<bool>* cancel_requested = nullptr;
  std::function<void(int done, int total, double fps)> on_progress;
};

struct BandingFrameTrace {
  int frame_idx = 0;
  double timestamp_sec = 0.0;
  metrics::BandingFrameResult metrics;
};

struct BandingWorstWindow {
  int start_frame = 0;
  int end_frame = 0;
  double start_sec = 0.0;
  double window_score = 100.0;
  double window_severity_jnd = 0.0;
  std::string diagnosis;
};

struct BandingInputReport {
  std::string input_path;
  core::VideoMetadata meta;
  std::string input_backend;
  int frames_evaluated = 0;

  double banding_score = 100.0;
  metrics::BandingTier tier = metrics::BandingTier::Clean;

  double severity_mean = 0.0;
  double severity_p95 = 0.0;
  double peak_severity = 0.0;
  double introduced_mean = 0.0;
  double introduced_p95 = 0.0;
  double source_mean = 0.0;

  double luma_mean = 0.0;
  double shadow_mean = 0.0;
  double chroma_mean = 0.0;
  double flicker_mean = 0.0;
  double banded_area_pct = 0.0;
  int banded_frame_count = 0;

  std::vector<metrics::BandedRange> banded_ranges;
  std::vector<BandingWorstWindow> worst_windows;
  std::vector<BandingFrameTrace> frame_trace;
  std::vector<std::string> warnings;
};

struct BandingSessionResult {
  bool has_reference = false;
  std::string reference_path;
  core::VideoMetadata reference_meta;
  std::string reference_backend;
  std::string compute_backend;
  int threads_used = 1;
  double range_threshold_jnd = 1.0;
  int total_frames_evaluated = 0;
  std::vector<BandingInputReport> reports;
};

[[nodiscard]] std::expected<BandingSessionResult, std::string> analyze_banding(
    io::IVideoSource* ref_source,
    const std::string& ref_name,
    const std::vector<std::pair<std::string, io::IVideoSource*>>& inputs,
    const BandingOptions& opts = {});

[[nodiscard]] std::expected<BandingSessionResult, std::string> analyze_banding_files(
    const std::optional<std::filesystem::path>& ref_path,
    const std::vector<std::filesystem::path>& input_paths,
    const BandingOptions& opts = {});

}  // namespace fidelis::grading
