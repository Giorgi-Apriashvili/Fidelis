#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <algorithm>
#include <cmath>

namespace fidelis::metrics {

ButteraugliResult evaluate_butteraugli(const color::Image3F& src_linear_rgb,
                                       const color::Image3F& enc_linear_rgb) {
  color::Image3F s_xyb, e_xyb;
  color::linear_rgb_to_xyb(src_linear_rgb, s_xyb);
  color::linear_rgb_to_xyb(enc_linear_rgb, e_xyb);

  const int w = s_xyb.width(), h = s_xyb.height();
  PlaneF s_lf[3], e_lf[3], mask_raw, mask_blur, tmp, dist_map;
  mask_raw.allocate(w, h);
  dist_map.allocate(w, h);

  for (int c = 0; c < 3; ++c) {
    s_lf[c].allocate(w, h);
    e_lf[c].allocate(w, h);
    gaussian_blur_plane(s_xyb.plane(c), w, h, s_xyb.stride(), s_lf[c].data(), s_lf[c].stride(), tmp, 1.4f);
    gaussian_blur_plane(e_xyb.plane(c), w, h, e_xyb.stride(), e_lf[c].data(), e_lf[c].stride(), tmp, 1.4f);
  }

  // Local psychovisual masking energy from mutual HF luma activity
  for (int y = 0; y < h; ++y) {
    const float* sy = s_xyb.row(1, y);
    const float* syl = s_lf[1].row(y);
    const float* ey = e_xyb.row(1, y);
    const float* eyl = e_lf[1].row(y);
    float* mr = mask_raw.row(y);
    for (int x = 0; x < w; ++x) {
      mr[x] = std::min(std::fabs(sy[x] - syl[x]), std::fabs(ey[x] - eyl[x]));
    }
  }
  mask_blur.allocate(w, h);
  gaussian_blur_plane(mask_raw.data(), w, h, mask_raw.stride(), mask_blur.data(), mask_blur.stride(), tmp, 2.0f);

  constexpr float kLfW[3] = {10.5f, 24.0f, 6.5f};   // X, Y, B LF weights
  constexpr float kHfW[3] = {5.5f, 18.0f, 2.5f};    // X, Y, B HF weights
  double sum3 = 0.0;

  for (int y = 0; y < h; ++y) {
    const float* mb = mask_blur.row(y);
    float* dm = dist_map.row(y);
    for (int x = 0; x < w; ++x) {
      const float mask_inv = 1.0f / (1.0f + 16.0f * mb[x]);
      float acc_sq = 0.0f;
      for (int c = 0; c < 3; ++c) {
        const float sl = s_lf[c].row(y)[x];
        const float el = e_lf[c].row(y)[x];
        const float sh = s_xyb.row(c, y)[x] - sl;
        const float eh = e_xyb.row(c, y)[x] - el;
        const float dl = (sl - el) * kLfW[c];
        const float dh = (sh - eh) * kHfW[c] * mask_inv;
        acc_sq += dl * dl + dh * dh;
      }
      const float d = std::sqrt(acc_sq);
      dm[x] = d;
      sum3 += static_cast<double>(d) * d * d;
    }
  }

  // Compute worst 16x16 block local RMS error
  constexpr int kBlk = 16;
  double peak_blk = 0.0;
  for (int by = 0; by < h; by += kBlk) {
    const int y1 = std::min(by + kBlk, h);
    for (int bx = 0; bx < w; bx += kBlk) {
      const int x1 = std::min(bx + kBlk, w);
      double bsq = 0.0;
      int cnt = 0;
      for (int y = by; y < y1; ++y) {
        const float* dm = dist_map.row(y);
        for (int x = bx; x < x1; ++x) {
          bsq += static_cast<double>(dm[x]) * dm[x];
          ++cnt;
        }
      }
      if (cnt > 0) peak_blk = std::max(peak_blk, std::sqrt(bsq / cnt));
    }
  }

  ButteraugliResult res;
  res.norm3_distance = std::cbrt(sum3 / (static_cast<double>(w) * h));
  res.peak_local_distance = peak_blk;
  return res;
}

}  // namespace fidelis::metrics
