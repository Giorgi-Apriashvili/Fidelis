#pragma once

#include "fidelis/core/types.hpp"
#include "fidelis/io/video_source.hpp"
#include "fidelis/metrics/banding.hpp"
#include "fidelis/metrics/grain_texture.hpp"

#include <atomic>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fidelis::grading {

enum class ComputeBackendPref : uint8_t { Auto, Vulkan, Cpu };

enum class TransparencyTier : uint8_t {
  ReferenceMaster,
  ArchivalTransparent,
  VisuallyTransparent,
  PlaybackTransparent,
  NearTransparent,
  PerceptibleLoss,
  Degraded
};

[[nodiscard]] inline const char* transparency_tier_name(TransparencyTier t) noexcept {
  switch (t) {
    case TransparencyTier::ReferenceMaster: return "Reference / Master";
    case TransparencyTier::ArchivalTransparent: return "Archival Transparent";
    case TransparencyTier::VisuallyTransparent: return "Visually Transparent";
    case TransparencyTier::PlaybackTransparent: return "Playback Transparent";
    case TransparencyTier::NearTransparent: return "Near-Transparent";
    case TransparencyTier::PerceptibleLoss: return "Perceptible Loss";
    case TransparencyTier::Degraded: return "Degraded / Non-Transparent";
  }
  return "Unknown";
}

struct WorstSceneWindow {
  int start_frame = 0;
  int end_frame = 0;
  double start_sec = 0.0;
  double window_score = 100.0;
  std::string diagnosis;
};

struct CheckFrameTrace {
  int frame_idx = 0;
  double timestamp_sec = 0.0;
  double composite_score = 100.0;
  double cvvdp_jod = 10.0;
  double ssimulacra2 = 100.0;
  double grain_fidelity = 100.0;
  double butteraugli_peak = 0.0;
  double banding_intro_jnd = 0.0;
};

struct EncodeReport {
  std::string encode_path;
  double transparency_score = 100.0;
  TransparencyTier tier = TransparencyTier::ReferenceMaster;

  double cvvdp_jod_mean = 10.0;
  double cvvdp_jod_p5 = 10.0;
  double ssimulacra2_mean = 100.0;
  double ssimulacra2_p5 = 100.0;
  double ssimulacra2_p1 = 100.0;

  double grain_fidelity_mean = 100.0;
  double shadow_grain_retention = 1.0;
  double bald_patch_p5 = 1.0;
  double temporal_grain_refresh = 1.0;
  double oversharpen_penalty = 0.0;

  double butteraugli_3norm = 0.0;
  double butteraugli_peak_p99 = 0.0;

  double banding_score = 100.0;
  double banding_intro_jnd = 0.0;
  double banding_raw_jnd = 0.0;

  metrics::GrainRegime detected_regime = metrics::GrainRegime::CleanDigital;
  std::vector<metrics::BandedRange> banded_ranges;
  std::vector<WorstSceneWindow> worst_windows;
  std::vector<CheckFrameTrace> frame_trace;
  std::vector<std::string> warnings;
};

struct GradeOptions {
  ComputeBackendPref backend = ComputeBackendPref::Auto;
  io::DecoderBackend decoder = io::DecoderBackend::Auto;
  std::optional<core::CropRect> manual_crop;
  int start_frame = 0;
  int max_frames = 0;
  int frame_stride = 1;
  int num_threads = 0;  // 0 = auto (all hardware threads)
  float sdr_white_nits = 100.0f;
  bool keep_frame_trace = false;
  const std::atomic<bool>* cancel_requested = nullptr;
  std::function<void(int done, int total, double fps)> on_progress;
};

struct GradeSessionResult {
  core::VideoMetadata source_meta;
  std::string source_backend;
  std::string compute_backend;
  int threads_used = 1;
  metrics::GrainRegime dominant_regime = metrics::GrainRegime::CleanDigital;
  int frames_evaluated = 0;
  std::vector<EncodeReport> reports;
};

[[nodiscard]] std::expected<GradeSessionResult, std::string> grade_encodes(
    io::IVideoSource& source,
    const std::vector<std::pair<std::string, io::IVideoSource*>>& encodes,
    const GradeOptions& opts = {});

[[nodiscard]] std::expected<GradeSessionResult, std::string> grade_encode_files(
    const std::filesystem::path& source_path,
    const std::vector<std::filesystem::path>& encode_paths,
    const GradeOptions& opts = {});

}  // namespace fidelis::grading
