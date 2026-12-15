#include "fidelis/metrics/ssimulacra2.hpp"

#include <algorithm>
#include <cmath>
#include <immintrin.h>

namespace fidelis::metrics {

namespace {

void mul_planes(const float* a, const float* b, int w, int h, size_t sa, size_t sb, PlaneF& out) {
  out.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    const float* ra = a + static_cast<size_t>(y) * sa;
    const float* rb = b + static_cast<size_t>(y) * sb;
    float* ro = out.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      _mm256_store_ps(ro + x, _mm256_mul_ps(_mm256_load_ps(ra + x), _mm256_load_ps(rb + x)));
    }
    for (; x < w; ++x) ro[x] = ra[x] * rb[x];
  }
}

void compute_var_and_sig(const PlaneF& mu, const PlaneF& sq_blur, PlaneF& var, PlaneF& sig) {
  const int w = mu.width(), h = mu.height();
  var.allocate(w, h);
  sig.allocate(w, h);
  const __m256 vzero = _mm256_setzero_ps();
  for (int y = 0; y < h; ++y) {
    const float* m = mu.row(y);
    const float* sq = sq_blur.row(y);
    float* v = var.row(y);
    float* s = sig.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      __m256 vm = _mm256_load_ps(m + x);
      __m256 vv = _mm256_max_ps(vzero, _mm256_fnmadd_ps(vm, vm, _mm256_load_ps(sq + x)));
      _mm256_store_ps(v + x, vv);
      _mm256_store_ps(s + x, _mm256_sqrt_ps(vv));
    }
    for (; x < w; ++x) {
      float vv = std::max(0.0f, std::fmaf(-m[x], m[x], sq[x]));
      v[x] = vv;
      s[x] = std::sqrt(vv);
    }
  }
}

}  // namespace

Ssimulacra2SourcePyramid precompute_ssimulacra2_source(const color::Image3F& src_linear_rgb) {
  Ssimulacra2SourcePyramid pyr;
  color::Image3F cur_rgb, next_rgb;
  PlaneF sq, sq_blur, tmp;

  const color::Image3F* active = &src_linear_rgb;
  for (int s = 0; s < kSsimu2Scales; ++s) {
    if (active->width() < 8 || active->height() < 8) break;
    auto& st = pyr.scales[s];
    color::linear_rgb_to_xyb(*active, st.xyb);
    const int w = st.xyb.width(), h = st.xyb.height();
    for (int c = 0; c < 3; ++c) {
      st.mu[c].allocate(w, h);
      gaussian_blur_plane(st.xyb.plane(c), w, h, st.xyb.stride(), st.mu[c].data(),
                          st.mu[c].stride(), tmp, 1.5f);
      mul_planes(st.xyb.plane(c), st.xyb.plane(c), w, h, st.xyb.stride(), st.xyb.stride(), sq);
      sq_blur.allocate(w, h);
      gaussian_blur_plane(sq.data(), w, h, sq.stride(), sq_blur.data(), sq_blur.stride(), tmp, 1.5f);
      compute_var_and_sig(st.mu[c], sq_blur, st.var[c], st.sig[c]);
    }
    ++pyr.num_scales;
    if (s + 1 < kSsimu2Scales) {
      downsample_2x_linear(*active, next_rgb);
      cur_rgb = std::move(next_rgb);
      active = &cur_rgb;
    }
  }
  return pyr;
}

Ssimulacra2Result evaluate_ssimulacra2(const Ssimulacra2SourcePyramid& src_pyr,
                                       const color::Image3F& enc_linear_rgb) {
  constexpr double kScaleW[kSsimu2Scales] = {0.22, 0.28, 0.22, 0.14, 0.09, 0.05};
  constexpr double kChanW[3] = {0.16, 0.74, 0.10};  // X, Y, B
  constexpr float kC2 = 0.0009f;
  constexpr float kEdgeEps = 0.03f;

  color::Image3F cur_rgb, next_rgb, enc_xyb;
  PlaneF mu2, sq2, sq2_blur, var2, sig2, prod12, blur12, tmp;

  double total_ssim = 0.0;
  double total_ring = 0.0;
  double total_smooth = 0.0;
  double scale_w_sum = 0.0;

  const color::Image3F* active = &enc_linear_rgb;
  for (int s = 0; s < src_pyr.num_scales; ++s) {
    const auto& src_st = src_pyr.scales[s];
    color::linear_rgb_to_xyb(*active, enc_xyb);
    const int w = enc_xyb.width(), h = enc_xyb.height();
    const double inv_n = 1.0 / (static_cast<double>(w) * h);
    const double sw = kScaleW[s];
    scale_w_sum += sw;

    for (int c = 0; c < 3; ++c) {
      mu2.allocate(w, h);
      gaussian_blur_plane(enc_xyb.plane(c), w, h, enc_xyb.stride(), mu2.data(), mu2.stride(), tmp, 1.5f);
      mul_planes(enc_xyb.plane(c), enc_xyb.plane(c), w, h, enc_xyb.stride(), enc_xyb.stride(), sq2);
      sq2_blur.allocate(w, h);
      gaussian_blur_plane(sq2.data(), w, h, sq2.stride(), sq2_blur.data(), sq2_blur.stride(), tmp, 1.5f);
      compute_var_and_sig(mu2, sq2_blur, var2, sig2);

      mul_planes(src_st.xyb.plane(c), enc_xyb.plane(c), w, h, src_st.xyb.stride(), enc_xyb.stride(), prod12);
      blur12.allocate(w, h);
      gaussian_blur_plane(prod12.data(), w, h, prod12.stride(), blur12.data(), blur12.stride(), tmp, 1.5f);

      double ssim_l1 = 0.0, ssim_l4 = 0.0;
      double ring_l1 = 0.0, ring_l4 = 0.0;
      double smooth_l1 = 0.0, smooth_l4 = 0.0;

      for (int y = 0; y < h; ++y) {
        const float* m1 = src_st.mu[c].row(y);
        const float* m2 = mu2.row(y);
        const float* v1 = src_st.var[c].row(y);
        const float* v2 = var2.row(y);
        const float* sg1 = src_st.sig[c].row(y);
        const float* sg2 = sig2.row(y);
        const float* b12 = blur12.row(y);

        for (int x = 0; x < w; ++x) {
          const float dm = m1[x] - m2[x];
          const float s12 = std::clamp(std::fmaf(-m1[x], m2[x], b12[x]),
                                       -sg1[x] * sg2[x],
                                       0.5f * (v1[x] + v2[x]));
          const float sl = 1.0f - (dm * dm) / (m1[x] * m1[x] + m2[x] * m2[x] + kC2);
          const float sc = (2.0f * s12 + kC2) / (v1[x] + v2[x] + kC2);
          const double d_ssim = std::clamp(1.0 - static_cast<double>(sl * sc), 0.0, 2.0);
          const double denom = static_cast<double>(sg1[x]) + kEdgeEps;
          const double d_ring = std::max(0.0, static_cast<double>(sg2[x] - sg1[x])) / denom;
          const double d_sm = std::max(0.0, static_cast<double>(sg1[x] - sg2[x])) / denom;

          ssim_l1 += d_ssim;
          const double ds2 = d_ssim * d_ssim;
          ssim_l4 += ds2 * ds2;

          ring_l1 += d_ring;
          const double dr2 = d_ring * d_ring;
          ring_l4 += dr2 * dr2;

          smooth_l1 += d_sm;
          const double dm2 = d_sm * d_sm;
          smooth_l4 += dm2 * dm2;
        }
      }

      const double w_sc = sw * kChanW[c];
      const double p_ssim = 0.55 * (ssim_l1 * inv_n) + 0.45 * std::pow(ssim_l4 * inv_n, 0.25);
      const double p_ring = 0.55 * (ring_l1 * inv_n) + 0.45 * std::pow(ring_l4 * inv_n, 0.25);
      const double p_sm = 0.55 * (smooth_l1 * inv_n) + 0.45 * std::pow(smooth_l4 * inv_n, 0.25);
      total_ssim += w_sc * p_ssim;
      total_ring += w_sc * p_ring;
      total_smooth += w_sc * p_sm;
    }

    if (s + 1 < src_pyr.num_scales) {
      downsample_2x_linear(*active, next_rgb);
      cur_rgb = std::move(next_rgb);
      active = &cur_rgb;
    }
  }

  const double norm = (scale_w_sum > 0.0) ? (1.0 / scale_w_sum) : 1.0;
  Ssimulacra2Result res;
  res.ssim_loss = total_ssim * norm;
  res.ringing_artifact = total_ring * norm;
  res.detail_smoothing_loss = total_smooth * norm;

  const double d = 1.65 * res.ssim_loss + 0.42 * res.ringing_artifact + 0.52 * res.detail_smoothing_loss;
  if (d <= 1e-12) {
    res.score = 100.0;
  } else {
    // Smooth psychometric curve calibrated to SSIMULACRA2 transparency anchors (90 flicker, 85 swap)
    res.score = 100.0 - 118.0 * std::pow(d, 0.62) - 42.0 * d;
  }
  return res;
}

}  // namespace fidelis::metrics
