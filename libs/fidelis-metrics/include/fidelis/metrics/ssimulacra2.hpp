#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <array>

namespace fidelis::metrics {

constexpr int kSsimu2Scales = 6;

struct Ssimulacra2Result {
  double score = 100.0;
  double ssim_loss = 0.0;
  double ringing_artifact = 0.0;
  double detail_smoothing_loss = 0.0;
};

struct Ssimulacra2ScaleStats {
  color::Image3F xyb;
  std::array<PlaneF, 3> mu;
  std::array<PlaneF, 3> var;
  std::array<PlaneF, 3> sig;
};

struct Ssimulacra2SourcePyramid {
  int num_scales = 0;
  std::array<Ssimulacra2ScaleStats, kSsimu2Scales> scales;
};

struct Ssimulacra2Scratch {
  color::Image3F cur_rgb, next_rgb, enc_xyb, scale0_xyb;
  std::array<PlaneF, 3> scale0_mu;
  PlaneF mu2, sq2, sq2_blur, var2, sig2, tmp;
};

void precompute_ssimulacra2_source(const color::Image3F& src_linear_rgb,
                                   Ssimulacra2SourcePyramid& out_pyr,
                                   Ssimulacra2Scratch& scratch);

[[nodiscard]] Ssimulacra2SourcePyramid precompute_ssimulacra2_source(
    const color::Image3F& src_linear_rgb);

[[nodiscard]] Ssimulacra2Result evaluate_ssimulacra2(
    const Ssimulacra2SourcePyramid& src_pyr, const color::Image3F& enc_linear_rgb,
    Ssimulacra2Scratch& scratch, bool keep_scale0 = true);

[[nodiscard]] Ssimulacra2Result evaluate_ssimulacra2(
    const Ssimulacra2SourcePyramid& src_pyr, const color::Image3F& enc_linear_rgb);

}  // namespace fidelis::metrics
