#include "fidelis/metrics/butteraugli.hpp"

#include <algorithm>
#include <cmath>
#include <immintrin.h>

namespace fidelis::metrics {

ButteraugliResult evaluate_butteraugli_reuse_xyb(
    const color::Image3F& s_xyb, const std::array<PlaneF, 3>& s_lf,
    const color::Image3F& e_xyb, const std::array<PlaneF, 3>& e_lf,
    ButteraugliScratch& sc) {
  const int w = s_xyb.width(), h = s_xyb.height();
  sc.mask_raw.allocate(w, h);
  sc.mask_blur.allocate(w, h);
  sc.dist_map.allocate(w, h);

  const __m256 vsign = _mm256_set1_ps(-0.0f);
  for (int y = 0; y < h; ++y) {
    const float* sy = s_xyb.row(1, y);
    const float* syl = s_lf[1].row(y);
    const float* ey = e_xyb.row(1, y);
    const float* eyl = e_lf[1].row(y);
    float* mr = sc.mask_raw.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 a = _mm256_andnot_ps(vsign, _mm256_sub_ps(_mm256_load_ps(sy + x), _mm256_load_ps(syl + x)));
      const __m256 b = _mm256_andnot_ps(vsign, _mm256_sub_ps(_mm256_load_ps(ey + x), _mm256_load_ps(eyl + x)));
      _mm256_store_ps(mr + x, _mm256_min_ps(a, b));
    }
    for (; x < w; ++x) mr[x] = std::min(std::fabs(sy[x] - syl[x]), std::fabs(ey[x] - eyl[x]));
  }
  gaussian_blur_plane(sc.mask_raw.data(), w, h, sc.mask_raw.stride(),
                      sc.mask_blur.data(), sc.mask_blur.stride(), sc.tmp, 2.0f);

  constexpr float kLfW[3] = {10.5f, 24.0f, 6.5f};
  constexpr float kHfW[3] = {5.5f, 18.0f, 2.5f};
  const __m256 v1 = _mm256_set1_ps(1.0f), v16 = _mm256_set1_ps(16.0f);
  const __m256 vlw0 = _mm256_set1_ps(kLfW[0]), vlw1 = _mm256_set1_ps(kLfW[1]), vlw2 = _mm256_set1_ps(kLfW[2]);
  const __m256 vhw0 = _mm256_set1_ps(kHfW[0]), vhw1 = _mm256_set1_ps(kHfW[1]), vhw2 = _mm256_set1_ps(kHfW[2]);
  double sum3 = 0.0;

  for (int y = 0; y < h; ++y) {
    const float* mb = sc.mask_blur.row(y);
    float* dm = sc.dist_map.row(y);
    const float *sx0 = s_xyb.row(0, y), *sx1 = s_xyb.row(1, y), *sx2 = s_xyb.row(2, y);
    const float *ex0 = e_xyb.row(0, y), *ex1 = e_xyb.row(1, y), *ex2 = e_xyb.row(2, y);
    const float *sl0 = s_lf[0].row(y), *sl1 = s_lf[1].row(y), *sl2 = s_lf[2].row(y);
    const float *el0 = e_lf[0].row(y), *el1 = e_lf[1].row(y), *el2 = e_lf[2].row(y);

    __m256 r3 = _mm256_setzero_ps();
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 minv = _mm256_div_ps(v1, _mm256_fmadd_ps(v16, _mm256_load_ps(mb + x), v1));
      auto ch_sq = [&](const float* s, const float* sl, const float* e, const float* el, __m256 lw, __m256 hw) {
        const __m256 vsl = _mm256_load_ps(sl + x), vel = _mm256_load_ps(el + x);
        const __m256 dl = _mm256_mul_ps(_mm256_sub_ps(vsl, vel), lw);
        const __m256 dh = _mm256_mul_ps(_mm256_sub_ps(_mm256_sub_ps(_mm256_load_ps(s + x), vsl),
                                                      _mm256_sub_ps(_mm256_load_ps(e + x), vel)),
                                        _mm256_mul_ps(hw, minv));
        return _mm256_fmadd_ps(dl, dl, _mm256_mul_ps(dh, dh));
      };
      const __m256 sq = _mm256_add_ps(ch_sq(sx0, sl0, ex0, el0, vlw0, vhw0),
                                      _mm256_add_ps(ch_sq(sx1, sl1, ex1, el1, vlw1, vhw1),
                                                    ch_sq(sx2, sl2, ex2, el2, vlw2, vhw2)));
      const __m256 d = _mm256_sqrt_ps(sq);
      _mm256_store_ps(dm + x, d);
      r3 = _mm256_fmadd_ps(d, sq, r3);
    }
    const __m128 lo = _mm256_castps256_ps128(r3), hi = _mm256_extractf128_ps(r3, 1);
    const __m128 s = _mm_add_ps(lo, hi);
    const __m128 s2 = _mm_add_ps(s, _mm_movehdup_ps(s));
    sum3 += static_cast<double>(_mm_cvtss_f32(_mm_add_ss(s2, _mm_movehl_ps(s2, s2))));

    for (; x < w; ++x) {
      const float mask_inv = 1.0f / (1.0f + 16.0f * mb[x]);
      float acc_sq = 0.0f;
      for (int c = 0; c < 3; ++c) {
        const float sl = s_lf[c].row(y)[x], el = e_lf[c].row(y)[x];
        const float dl = (sl - el) * kLfW[c];
        const float dh = ((s_xyb.row(c, y)[x] - sl) - (e_xyb.row(c, y)[x] - el)) * kHfW[c] * mask_inv;
        acc_sq += dl * dl + dh * dh;
      }
      const float d = std::sqrt(acc_sq);
      dm[x] = d;
      sum3 += static_cast<double>(d) * acc_sq;
    }
  }

  constexpr int kBlk = 16;
  double peak_blk = 0.0;
  for (int by = 0; by < h; by += kBlk) {
    const int y1 = std::min(by + kBlk, h);
    for (int bx = 0; bx < w; bx += kBlk) {
      const int x1 = std::min(bx + kBlk, w);
      double bsq = 0.0;
      int cnt = 0;
      for (int y = by; y < y1; ++y) {
        const float* dm = sc.dist_map.row(y);
        for (int x = bx; x < x1; ++x) { bsq += static_cast<double>(dm[x]) * dm[x]; ++cnt; }
      }
      if (cnt > 0) peak_blk = std::max(peak_blk, std::sqrt(bsq / cnt));
    }
  }

  ButteraugliResult res;
  res.norm3_distance = std::cbrt(sum3 / (static_cast<double>(w) * h));
  res.peak_local_distance = peak_blk;
  return res;
}

ButteraugliResult evaluate_butteraugli(const color::Image3F& src_linear_rgb,
                                       const color::Image3F& enc_linear_rgb) {
  ButteraugliScratch sc;
  color::linear_rgb_to_xyb(src_linear_rgb, sc.s_xyb);
  color::linear_rgb_to_xyb(enc_linear_rgb, sc.e_xyb);
  const int w = sc.s_xyb.width(), h = sc.s_xyb.height();
  for (int c = 0; c < 3; ++c) {
    sc.s_lf[c].allocate(w, h);
    sc.e_lf[c].allocate(w, h);
    gaussian_blur_plane(sc.s_xyb.plane(c), w, h, sc.s_xyb.stride(), sc.s_lf[c].data(), sc.s_lf[c].stride(), sc.tmp, 1.5f);
    gaussian_blur_plane(sc.e_xyb.plane(c), w, h, sc.e_xyb.stride(), sc.e_lf[c].data(), sc.e_lf[c].stride(), sc.tmp, 1.5f);
  }
  return evaluate_butteraugli_reuse_xyb(sc.s_xyb, sc.s_lf, sc.e_xyb, sc.e_lf, sc);
}

}  // namespace fidelis::metrics
