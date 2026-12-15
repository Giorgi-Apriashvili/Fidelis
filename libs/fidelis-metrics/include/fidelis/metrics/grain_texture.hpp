#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <cstdint>
#include <vector>

namespace fidelis::metrics {

enum class GrainRegime : uint8_t {
  CleanDigital,
  FineGrain,
  MediumFilmGrain,
  Heavy35mmGrain
};

[[nodiscard]] inline const char* grain_regime_name(GrainRegime r) noexcept {
  switch (r) {
    case GrainRegime::CleanDigital: return "Clean Digital";
    case GrainRegime::FineGrain: return "Fine Grain";
    case GrainRegime::MediumFilmGrain: return "Medium Film Grain";
    case GrainRegime::Heavy35mmGrain: return "Heavy 35mm Film Grain";
  }
  return "Unknown";
}

struct GrainFrameResult {
  GrainRegime regime = GrainRegime::CleanDigital;
  double source_grain_sigma = 0.0;
  double fine_retention = 1.0;
  double medium_retention = 1.0;
  double coarse_retention = 1.0;
  double shadow_grain_retention = 1.0;
  double p5_tile_retention = 1.0;
  double temporal_refresh_ratio = 1.0;
  double oversharpen_penalty = 0.0;
  double grain_score = 100.0;
};

struct GrainTileStats {
  double fine_rms = 0.0;
  double med_rms = 0.0;
  double coarse_rms = 0.0;
  double mean_lin_luma = 0.0;
  int valid_pixels = 0;
};

struct SourceGrainPrecompute {
  int width = 0;
  int height = 0;
  int tiles_x = 0;
  int tiles_y = 0;
  GrainRegime regime = GrainRegime::CleanDigital;
  double source_grain_sigma = 0.0;
  PlaneF hf_combined;       // Fine + Medium DoG plane (for temporal sticky-grain comparison)
  std::vector<uint8_t> non_edge_mask;
  std::vector<GrainTileStats> tiles;
};

struct GrainScratch {
  PlaneF perc, lin, g1, g2, g4, fine, med, coarse, tmp;
  std::vector<double> tile_retentions;
};

void precompute_grain_source(const color::Image3F& src_linear_rgb,
                             SourceGrainPrecompute& out,
                             GrainScratch& scratch);

[[nodiscard]] SourceGrainPrecompute precompute_grain_source(const color::Image3F& src_linear_rgb);

[[nodiscard]] GrainFrameResult evaluate_grain_texture(
    const SourceGrainPrecompute& src_pre,
    const color::Image3F& enc_linear_rgb,
    const PlaneF* prev_src_hf,
    const PlaneF* prev_enc_hf,
    PlaneF* out_enc_hf,
    GrainScratch& scratch);

[[nodiscard]] GrainFrameResult evaluate_grain_texture(
    const SourceGrainPrecompute& src_pre,
    const color::Image3F& enc_linear_rgb,
    const PlaneF* prev_src_hf = nullptr,
    const PlaneF* prev_enc_hf = nullptr,
    PlaneF* out_enc_hf = nullptr);

[[nodiscard]] double compute_temporal_grain_refresh(
    const PlaneF& cur_src_hf, const PlaneF& prev_src_hf,
    const PlaneF& cur_enc_hf, const PlaneF& prev_enc_hf,
    const std::vector<uint8_t>& non_edge_mask, double source_grain_sigma);

void recompute_grain_score(GrainFrameResult& res) noexcept;

}  // namespace fidelis::metrics
