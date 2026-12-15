#pragma once

#include "fidelis/color/color_pipeline.hpp"

namespace fidelis::metrics {

struct ButteraugliResult {
  double norm3_distance = 0.0;
  double peak_local_distance = 0.0;  // Worst 16x16 local perceptual spike (<1.0 transparent, >2.0 visible)
};

[[nodiscard]] ButteraugliResult evaluate_butteraugli(const color::Image3F& src_linear_rgb,
                                                     const color::Image3F& enc_linear_rgb);

}  // namespace fidelis::metrics
