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

inline __m256 fast_rcp_ps(__m256 d) noexcept {
  const __m256 r = _mm256_rcp_ps(d);
  return _mm256_mul_ps(r, _mm256_fnmadd_ps(d, r, _mm256_set1_ps(2.0f)));
}

inline double hsum256_ps(__m256 v) noexcept {
  const __m128 lo = _mm256_castps256_ps128(v);
  const __m128 hi = _mm256_extractf128_ps(v, 1);
  const __m128 s = _mm_add_ps(lo, hi);
  const __m128 sh = _mm_movehdup_ps(s);
  const __m128 s2 = _mm_add_ps(s, sh);
  return static_cast<double>(_mm_cvtss_f32(_mm_add_ss(s2, _mm_movehl_ps(sh, s2))));
}

}  // namespace

void precompute_ssimulacra2_source(const color::Image3F& src_linear_rgb,
                                   Ssimulacra2SourcePyramid& pyr,
                                   Ssimulacra2Scratch& sc) {
  pyr.num_scales = 0;
  const color::Image3F* active = &src_linear_rgb;
  for (int s = 0; s < kSsimu2Scales; ++s) {
    if (active->width() < 8 || active->height() < 8) break;
    auto& st = pyr.scales[s];
    color::linear_rgb_to_xyb(*active, st.xyb);
    const int w = st.xyb.width(), h = st.xyb.height();
    for (int c = 0; c < 3; ++c) {
      st.mu[c].allocate(w, h);
      gaussian_blur_plane(st.xyb.plane(c), w, h, st.xyb.stride(), st.mu[c].data(),
                          st.mu[c].stride(), sc.tmp, 1.5f);
      mul_planes(st.xyb.plane(c), st.xyb.plane(c), w, h, st.xyb.stride(), st.xyb.stride(), sc.sq2);
      sc.sq2_blur.allocate(w, h);
      gaussian_blur_plane(sc.sq2.data(), w, h, sc.sq2.stride(), sc.sq2_blur.data(), sc.sq2_blur.stride(), sc.tmp, 1.5f);
      compute_var_and_sig(st.mu[c], sc.sq2_blur, st.var[c], st.sig[c]);
    }
    ++pyr.num_scales;
    if (s + 1 < kSsimu2Scales) {
      downsample_2x_linear(*active, sc.next_rgb);
      std::swap(sc.cur_rgb, sc.next_rgb);
      active = &sc.cur_rgb;
    }
  }
}

Ssimulacra2SourcePyramid precompute_ssimulacra2_source(const color::Image3F& src_linear_rgb) {
  Ssimulacra2SourcePyramid pyr;
  Ssimulacra2Scratch sc;
  precompute_ssimulacra2_source(src_linear_rgb, pyr, sc);
  return pyr;
}

Ssimulacra2Result evaluate_ssimulacra2(const Ssimulacra2SourcePyramid& src_pyr,
                                       const color::Image3F& enc_linear_rgb,
                                       Ssimulacra2Scratch& sc,
                                       bool keep_scale0) {
  constexpr double kScaleW[kSsimu2Scales] = {0.22, 0.28, 0.22, 0.14, 0.09, 0.05};
  constexpr double kChanW[3] = {0.16, 0.74, 0.10};  // X, Y, B
  constexpr float kC2 = 0.0009f;
  constexpr float kEdgeEps = 0.03f;

  const __m256 vc2 = _mm256_set1_ps(kC2), veps = _mm256_set1_ps(kEdgeEps);
  const __m256 vzero = _mm256_setzero_ps();
  const __m256 vtwo = _mm256_set1_ps(2.0f), vhalf = _mm256_set1_ps(0.5f);

  double total_ssim = 0.0, total_ring = 0.0, total_smooth = 0.0, scale_w_sum = 0.0;
  const color::Image3F* active = &enc_linear_rgb;

  for (int s = 0; s < src_pyr.num_scales; ++s) {
    const auto& src_st = src_pyr.scales[s];
    color::Image3F& enc_xyb = (s == 0 && keep_scale0) ? sc.scale0_xyb : sc.enc_xyb;
    color::linear_rgb_to_xyb(*active, enc_xyb);
    const int w = enc_xyb.width(), h = enc_xyb.height();
    const double inv_n = 1.0 / (static_cast<double>(w) * h);
    const double sw = kScaleW[s];
    scale_w_sum += sw;

    for (int c = 0; c < 3; ++c) {
      PlaneF& mu2 = (s == 0 && keep_scale0) ? sc.scale0_mu[c] : sc.mu2;
      mu2.allocate(w, h);
      gaussian_blur_plane(enc_xyb.plane(c), w, h, enc_xyb.stride(), mu2.data(), mu2.stride(), sc.tmp, 1.5f);
      mul_planes(enc_xyb.plane(c), enc_xyb.plane(c), w, h, enc_xyb.stride(), enc_xyb.stride(), sc.sq2);
      sc.sq2_blur.allocate(w, h);
      gaussian_blur_plane(sc.sq2.data(), w, h, sc.sq2.stride(), sc.sq2_blur.data(), sc.sq2_blur.stride(), sc.tmp, 1.5f);
      compute_var_and_sig(mu2, sc.sq2_blur, sc.var2, sc.sig2);

      mul_planes(src_st.xyb.plane(c), enc_xyb.plane(c), w, h, src_st.xyb.stride(), enc_xyb.stride(), sc.sq2);
      gaussian_blur_plane(sc.sq2.data(), w, h, sc.sq2.stride(), sc.sq2_blur.data(), sc.sq2_blur.stride(), sc.tmp, 1.5f);

      double ssim_l1 = 0.0, ssim_l4 = 0.0;
      double ring_l1 = 0.0, ring_l4 = 0.0;
      double smooth_l1 = 0.0, smooth_l4 = 0.0;

      for (int y = 0; y < h; ++y) {
        const float* m1 = src_st.mu[c].row(y);
        const float* m2 = mu2.row(y);
        const float* v1 = src_st.var[c].row(y);
        const float* v2 = sc.var2.row(y);
        const float* sg1 = src_st.sig[c].row(y);
        const float* sg2 = sc.sig2.row(y);
        const float* b12 = sc.sq2_blur.row(y);

        __m256 rs1 = vzero, rs4 = vzero, rr1 = vzero, rr4 = vzero, rm1 = vzero, rm4 = vzero;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
          const __m256 vm1 = _mm256_load_ps(m1 + x), vm2 = _mm256_load_ps(m2 + x);
          const __m256 vv1 = _mm256_load_ps(v1 + x), vv2 = _mm256_load_ps(v2 + x);
          const __m256 vg1 = _mm256_load_ps(sg1 + x), vg2 = _mm256_load_ps(sg2 + x);
          const __m256 vb12 = _mm256_load_ps(b12 + x);
          const __m256 dm = _mm256_sub_ps(vm1, vm2);
          const __m256 vsum = _mm256_add_ps(vv1, vv2);
          const __m256 cs_lo = _mm256_sub_ps(vzero, _mm256_mul_ps(vg1, vg2));
          const __m256 s12 = _mm256_min_ps(_mm256_max_ps(_mm256_fnmadd_ps(vm1, vm2, vb12), cs_lo),
                                           _mm256_mul_ps(vhalf, vsum));
          const __m256 m_den = _mm256_fmadd_ps(vm1, vm1, _mm256_fmadd_ps(vm2, vm2, vc2));
          // Exact zero-preserving SSIM loss: 1 - (1 - a)(1 - b) = a + b - a*b (zero vdivps!)
          const __m256 a = _mm256_mul_ps(_mm256_mul_ps(dm, dm), fast_rcp_ps(m_den));
          const __m256 b = _mm256_mul_ps(_mm256_fnmadd_ps(vtwo, s12, vsum),
                                         fast_rcp_ps(_mm256_add_ps(vsum, vc2)));
          const __m256 ds = _mm256_min_ps(_mm256_max_ps(_mm256_fnmadd_ps(a, b, _mm256_add_ps(a, b)), vzero), vtwo);
          const __m256 inv_den = fast_rcp_ps(_mm256_add_ps(vg1, veps));
          const __m256 dr = _mm256_mul_ps(_mm256_max_ps(vzero, _mm256_sub_ps(vg2, vg1)), inv_den);
          const __m256 dsm = _mm256_mul_ps(_mm256_max_ps(vzero, _mm256_sub_ps(vg1, vg2)), inv_den);

          rs1 = _mm256_add_ps(rs1, ds);
          const __m256 ds2 = _mm256_mul_ps(ds, ds);
          rs4 = _mm256_fmadd_ps(ds2, ds2, rs4);
          rr1 = _mm256_add_ps(rr1, dr);
          const __m256 dr2 = _mm256_mul_ps(dr, dr);
          rr4 = _mm256_fmadd_ps(dr2, dr2, rr4);
          rm1 = _mm256_add_ps(rm1, dsm);
          const __m256 dm2 = _mm256_mul_ps(dsm, dsm);
          rm4 = _mm256_fmadd_ps(dm2, dm2, rm4);
        }
        ssim_l1 += hsum256_ps(rs1); ssim_l4 += hsum256_ps(rs4);
        ring_l1 += hsum256_ps(rr1); ring_l4 += hsum256_ps(rr4);
        smooth_l1 += hsum256_ps(rm1); smooth_l4 += hsum256_ps(rm4);

        for (; x < w; ++x) {
          const float dm = m1[x] - m2[x];
          const float s12 = std::clamp(std::fmaf(-m1[x], m2[x], b12[x]),
                                       -sg1[x] * sg2[x], 0.5f * (v1[x] + v2[x]));
          const float sl = 1.0f - (dm * dm) / (m1[x] * m1[x] + m2[x] * m2[x] + kC2);
          const float sc_v = (2.0f * s12 + kC2) / (v1[x] + v2[x] + kC2);
          const double d_ssim = std::clamp(1.0 - static_cast<double>(sl * sc_v), 0.0, 2.0);
          const double denom = static_cast<double>(sg1[x]) + kEdgeEps;
          const double d_ring = std::max(0.0, static_cast<double>(sg2[x] - sg1[x])) / denom;
          const double d_sm = std::max(0.0, static_cast<double>(sg1[x] - sg2[x])) / denom;
          ssim_l1 += d_ssim; ssim_l4 += (d_ssim * d_ssim) * (d_ssim * d_ssim);
          ring_l1 += d_ring; ring_l4 += (d_ring * d_ring) * (d_ring * d_ring);
          smooth_l1 += d_sm; smooth_l4 += (d_sm * d_sm) * (d_sm * d_sm);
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
      downsample_2x_linear(*active, sc.next_rgb);
      std::swap(sc.cur_rgb, sc.next_rgb);
      active = &sc.cur_rgb;
    }
  }

  const double norm = (scale_w_sum > 0.0) ? (1.0 / scale_w_sum) : 1.0;
  Ssimulacra2Result res;
  res.ssim_loss = total_ssim * norm;
  res.ringing_artifact = total_ring * norm;
  res.detail_smoothing_loss = total_smooth * norm;
  const double d = 1.65 * res.ssim_loss + 0.42 * res.ringing_artifact + 0.52 * res.detail_smoothing_loss;
  res.score = (d <= 1e-12) ? 100.0 : (100.0 - 118.0 * std::pow(d, 0.62) - 42.0 * d);
  return res;
}

Ssimulacra2Result evaluate_ssimulacra2(const Ssimulacra2SourcePyramid& src_pyr,
                                       const color::Image3F& enc_linear_rgb) {
  Ssimulacra2Scratch sc;
  return evaluate_ssimulacra2(src_pyr, enc_linear_rgb, sc);
}

}  // namespace fidelis::metrics
