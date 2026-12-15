#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <array>

namespace fidelis::metrics {

struct ButteraugliResult {
  double norm3_distance = 0.0;
  double peak_local_distance = 0.0;  // Worst 16x16 local perceptual spike (<1.0 transparent, >2.0 visible)
};

struct ButteraugliScratch {
  color::Image3F s_xyb, e_xyb;
  std::array<PlaneF, 3> s_lf, e_lf;
  PlaneF mask_raw, mask_blur, tmp, dist_map;
};

[[nodiscard]] ButteraugliResult evaluate_butteraugli_reuse_xyb(
    const color::Image3F& s_xyb, const std::array<PlaneF, 3>& s_lf,
    const color::Image3F& e_xyb, const std::array<PlaneF, 3>& e_lf,
    ButteraugliScratch& scratch);

[[nodiscard]] ButteraugliResult evaluate_butteraugli(const color::Image3F& src_linear_rgb,
                                                     const color::Image3F& enc_linear_rgb);

}  // namespace fidelis::metrics
