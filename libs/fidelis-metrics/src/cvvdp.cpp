#include "fidelis/metrics/cvvdp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <immintrin.h>

namespace fidelis::metrics {

void CvvdpTemporalState::push_linear_rgb(const color::Image3F& rgb, const CvvdpConfig& cfg) {
  head_ = (count_ == 0) ? 0 : (head_ + 1) % kHistory;
  color::linear_rgb_to_dklnits(rgb, cfg.peak_nits, cfg.black_nits, cfg.transfer, ring_[head_]);
  count_ = std::min(count_ + 1, kHistory);
}

const color::Image3F& CvvdpTemporalState::frame_at_lag(int lag) const noexcept {
  const int clamped = std::clamp(lag, 0, std::max(0, count_ - 1));
  const int idx = (head_ - clamped + kHistory) % kHistory;
  return ring_[idx];
}

namespace {

constexpr int kMaskLutN = 1024;
constexpr float kMaskLutMax = 16.0f;

const float* get_mask_denom_lut() noexcept {
  static const auto kTable = []() {
    std::array<float, kMaskLutN + 2> t{};
    for (int i = 0; i <= kMaskLutN; ++i) {
      float m = (static_cast<float>(i) / kMaskLutN) * kMaskLutMax;
      t[i] = 1.0f + 0.55f * std::pow(m, 1.35f);
    }
    t[kMaskLutN + 1] = t[kMaskLutN];
    return t;
  }();
  return kTable.data();
}

inline __m256 eval_mask_denom_ps(const float* lut, __m256 m_energy) noexcept {
  const __m256 vmax = _mm256_set1_ps(kMaskLutMax);
  const __m256 vscale = _mm256_set1_ps(static_cast<float>(kMaskLutN) / kMaskLutMax);
  const __m256 mc = _mm256_min_ps(m_energy, vmax);
  const __m256 pos = _mm256_mul_ps(mc, vscale);
  const __m256i idx = _mm256_cvttps_epi32(pos);
  const __m256 frac = _mm256_sub_ps(pos, _mm256_cvtepi32_ps(idx));
  const __m256 y0 = _mm256_i32gather_ps(lut, idx, 4);
  const __m256 y1 = _mm256_i32gather_ps(lut + 1, idx, 4);
  const __m256 base = _mm256_fmadd_ps(frac, _mm256_sub_ps(y1, y0), y0);
  // Smooth linear slope continuation above kMaskLutMax (16.0): d/dm(0.55*m^1.35)|16 = 1.96
  const __m256 extra = _mm256_max_ps(_mm256_setzero_ps(), _mm256_sub_ps(m_energy, vmax));
  return _mm256_fmadd_ps(extra, _mm256_set1_ps(1.96f), base);
}

inline __m256 fast_rcp_ps(__m256 d) noexcept {
  const __m256 r = _mm256_rcp_ps(d);
  return _mm256_mul_ps(r, _mm256_fnmadd_ps(d, r, _mm256_set1_ps(2.0f)));
}

inline __m256 fast_sqrt_pos_ps(__m256 x) noexcept {
  const __m256 mask = _mm256_cmp_ps(x, _mm256_setzero_ps(), _CMP_GT_OQ);
  const __m256 r0 = _mm256_rsqrt_ps(x);
  const __m256 r1 = _mm256_mul_ps(
      r0, _mm256_mul_ps(_mm256_set1_ps(0.5f),
                        _mm256_fnmadd_ps(_mm256_mul_ps(x, r0), r0, _mm256_set1_ps(3.0f))));
  return _mm256_and_ps(_mm256_mul_ps(x, r1), mask);
}

inline double hsum256_ps(__m256 v) noexcept {
  const __m128 lo = _mm256_castps256_ps128(v);
  const __m128 hi = _mm256_extractf128_ps(v, 1);
  const __m128 s = _mm_add_ps(lo, hi);
  const __m128 s2 = _mm_add_ps(s, _mm_movehdup_ps(s));
  return static_cast<double>(_mm_cvtss_f32(_mm_add_ss(s2, _mm_movehl_ps(s2, s2))));
}

// Per-band 256-entry CSF LUT indexed by lum_adapt in [0, 1] for AchSustained (eliminates log/pow/exp per pixel)
void build_ach_sust_csf_lut(float cpd, std::array<float, 258>& lut) noexcept {
  const float hf_cut = 18.0f * std::exp(-0.085f * cpd);
  const float cpd_c = std::max(cpd, 0.25f);
  for (int i = 0; i <= 256; ++i) {
    const float la = static_cast<float>(i) / 256.0f;
    const float peak = 4.5f * (0.55f + 0.45f * la);
    const float ratio = cpd_c / peak;
    const float shape = std::exp(-0.55f * std::pow(std::fabs(std::log(ratio)), 1.75f));
    lut[i] = hf_cut * la * shape;
  }
  lut[257] = lut[256];
}

void build_temporal_plane_avx2(const std::array<const color::Image3F*, 4>& lags,
                               int dkl_ch, const float taps[4], PlaneF& out) {
  const auto& f0 = *lags[0];
  const auto& f1 = *lags[1];
  const auto& f2 = *lags[2];
  const auto& f3 = *lags[3];
  const int w = f0.width(), h = f0.height();
  out.allocate(w, h);
  const __m256 t0 = _mm256_set1_ps(taps[0]), t1 = _mm256_set1_ps(taps[1]);
  const __m256 t2 = _mm256_set1_ps(taps[2]), t3 = _mm256_set1_ps(taps[3]);
  for (int y = 0; y < h; ++y) {
    const float *r0 = f0.row(dkl_ch, y), *r1 = f1.row(dkl_ch, y);
    const float *r2 = f2.row(dkl_ch, y), *r3 = f3.row(dkl_ch, y);
    float* d = out.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      __m256 acc = _mm256_mul_ps(t0, _mm256_load_ps(r0 + x));
      acc = _mm256_fmadd_ps(t1, _mm256_load_ps(r1 + x), acc);
      acc = _mm256_fmadd_ps(t2, _mm256_load_ps(r2 + x), acc);
      acc = _mm256_fmadd_ps(t3, _mm256_load_ps(r3 + x), acc);
      _mm256_store_ps(d + x, acc);
    }
    for (; x < w; ++x) d[x] = taps[0] * r0[x] + taps[1] * r1[x] + taps[2] * r2[x] + taps[3] * r3[x];
  }
}

void copy_plane_fast(const PlaneF& src, PlaneF& dst) {
  dst.allocate(src.width(), src.height());
  const size_t row_bytes = static_cast<size_t>(src.width()) * sizeof(float);
  for (int y = 0; y < src.height(); ++y) std::memcpy(dst.row(y), src.row(y), row_bytes);
}

double eval_channel_pyramid(int ch_kind, float ppd, float fps_scale, CvvdpChannelScratch& sc) {
  constexpr int kBands = 5;

  const float* mask_lut = get_mask_denom_lut();
  const __m256 vsign = _mm256_set1_ps(-0.0f);
  const __m256 vhalf = _mm256_set1_ps(0.5f);
  const __m256 v135 = _mm256_set1_ps(1.35f);
  const __m256 v256 = _mm256_set1_ps(256.0f);

  double band_err_sq = 0.0;
  int bands_used = 0;

  for (int b = 0; b < kBands; ++b) {
    const int w = sc.s_cur.width(), h = sc.s_cur.height();
    if (w < 8 || h < 8) break;
    const bool last_band = (b + 1 == kBands || w / 2 < 8 || h / 2 < 8);
    const float cpd = ppd / static_cast<float>(1 << (b + 1));

    if (!last_band) {
      downsample_2x_plane(sc.s_cur, sc.s_dn);
      downsample_2x_plane(sc.e_cur, sc.e_dn);
      downsample_2x_plane(sc.l_cur, sc.l_dn);
      upsample_2x_plane(sc.s_dn, w, h, sc.s_up);
      upsample_2x_plane(sc.e_dn, w, h, sc.e_up);
    }

    sc.band_diff.allocate(w, h);
    sc.mask_raw.allocate(w, h);
    for (int y = 0; y < h; ++y) {
      const float *s0 = sc.s_cur.row(y), *e0 = sc.e_cur.row(y), *la = sc.l_cur.row(y);
      const float *su = last_band ? nullptr : sc.s_up.row(y);
      const float *eu = last_band ? nullptr : sc.e_up.row(y);
      float *bd = sc.band_diff.row(y), *mr = sc.mask_raw.row(y);
      int x = 0;
      for (; x + 8 <= w; x += 8) {
        const __m256 vs = last_band ? _mm256_load_ps(s0 + x)
                                    : _mm256_sub_ps(_mm256_load_ps(s0 + x), _mm256_load_ps(su + x));
        const __m256 ve = last_band ? _mm256_load_ps(e0 + x)
                                    : _mm256_sub_ps(_mm256_load_ps(e0 + x), _mm256_load_ps(eu + x));
        const __m256 lbg = _mm256_max_ps(_mm256_load_ps(la + x), vhalf);
        const __m256 cs = _mm256_andnot_ps(vsign, vs);
        const __m256 ce = _mm256_andnot_ps(vsign, ve);
        _mm256_store_ps(bd + x, _mm256_andnot_ps(vsign, _mm256_sub_ps(vs, ve)));
        _mm256_store_ps(mr + x, _mm256_mul_ps(_mm256_min_ps(cs, ce), fast_rcp_ps(lbg)));
      }
      for (; x < w; ++x) {
        const float vs = last_band ? s0[x] : (s0[x] - su[x]);
        const float ve = last_band ? e0[x] : (e0[x] - eu[x]);
        const float lbg = std::max(la[x], 0.5f);
        bd[x] = std::fabs(vs - ve);
        mr[x] = std::min(std::fabs(vs), std::fabs(ve)) / lbg;
      }
    }
    sc.mask_blur.allocate(w, h);
    gaussian_blur_plane(sc.mask_raw.data(), w, h, sc.mask_raw.stride(),
                        sc.mask_blur.data(), sc.mask_blur.stride(), sc.tmp, 1.5f);

    // Precompute per-band CSF gain or LUT once per band (zero log/exp/pow in inner pixel loop!)
    std::array<float, 258> ach_lut{};
    float const_csf_gain = 1.0f;
    if (ch_kind == 0) {
      build_ach_sust_csf_lut(cpd, ach_lut);
    } else if (ch_kind == 1) {
      const_csf_gain = 24.0f * fps_scale * std::exp(-0.18f * cpd) *
                       (0.65f + 0.35f * std::min(cpd / 2.0f, 1.0f));
    } else if (ch_kind == 2) {
      const_csf_gain = 95.0f * std::exp(-0.26f * cpd);
    } else {
      const_csf_gain = 32.0f * std::exp(-0.32f * cpd);
    }
    const __m256 vgain = _mm256_set1_ps(const_csf_gain);

    double lp_sum = 0.0;
    const double inv_n = 1.0 / (static_cast<double>(w) * h);
    for (int y = 0; y < h; ++y) {
      const float *bd = sc.band_diff.row(y);
      const float *la = sc.l_cur.row(y), *mb = sc.mask_blur.row(y);

      __m256 r_lp = _mm256_setzero_ps();
      int x = 0;
      for (; x + 8 <= w; x += 8) {
        const __m256 diff = _mm256_load_ps(bd + x);
        if (_mm256_testz_si256(_mm256_castps_si256(diff), _mm256_castps_si256(diff))) continue;
        const __m256 lbg = _mm256_max_ps(_mm256_load_ps(la + x), vhalf);
        const __m256 inv_lbg = fast_rcp_ps(lbg);
        const __m256 sql = fast_sqrt_pos_ps(lbg);
        const __m256 lum_ad = _mm256_mul_ps(sql, fast_rcp_ps(_mm256_add_ps(sql, v135)));
        __m256 csf;
        if (ch_kind == 0) {
          const __m256 pos = _mm256_mul_ps(lum_ad, v256);
          const __m256i idx = _mm256_cvttps_epi32(pos);
          const __m256 frac = _mm256_sub_ps(pos, _mm256_cvtepi32_ps(idx));
          const __m256 y0 = _mm256_i32gather_ps(ach_lut.data(), idx, 4);
          const __m256 y1 = _mm256_i32gather_ps(ach_lut.data() + 1, idx, 4);
          csf = _mm256_fmadd_ps(frac, _mm256_sub_ps(y1, y0), y0);
        } else {
          csf = _mm256_mul_ps(vgain, lum_ad);
        }
        const __m256 c_diff = _mm256_mul_ps(diff, inv_lbg);
        const __m256 m_en = _mm256_mul_ps(_mm256_load_ps(mb + x), csf);
        const __m256 mask_den = eval_mask_denom_ps(mask_lut, m_en);
        const __m256 vis = _mm256_mul_ps(_mm256_mul_ps(c_diff, csf), fast_rcp_ps(mask_den));
        // Exact vis^3.5 = (vis * vis) * (vis * sqrt(vis)) — zero std::pow & zero vdivps/vsqrtps!
        const __m256 v2 = _mm256_mul_ps(vis, vis);
        const __m256 v35 = _mm256_mul_ps(v2, _mm256_mul_ps(vis, fast_sqrt_pos_ps(vis)));
        r_lp = _mm256_add_ps(r_lp, v35);
      }
      lp_sum += hsum256_ps(r_lp);

      for (; x < w; ++x) {
        const float diff = bd[x];
        if (diff == 0.0f) continue;
        const float lbg = std::max(la[x], 0.5f);
        const float sql = std::sqrt(lbg);
        const float lum_ad = sql / (sql + 1.35f);
        float csf = 0.0f;
        if (ch_kind == 0) {
          const float pos = lum_ad * 256.0f;
          const int idx = std::min(static_cast<int>(pos), 255);
          csf = ach_lut[idx] + (pos - idx) * (ach_lut[idx + 1] - ach_lut[idx]);
        } else {
          csf = const_csf_gain * lum_ad;
        }
        const float m_en = mb[x] * csf;
        const float mask_den = 1.0f + 0.55f * std::pow(m_en, 1.35f);
        const double vis = static_cast<double>(((diff / lbg) * csf) / mask_den);
        lp_sum += (vis * vis) * (vis * std::sqrt(vis));
      }
    }

    const double band_d = std::pow(lp_sum * inv_n, 1.0 / 3.5);
    band_err_sq += band_d * band_d;
    ++bands_used;

    if (last_band) break;
    std::swap(sc.s_cur, sc.s_dn);
    std::swap(sc.e_cur, sc.e_dn);
    std::swap(sc.l_cur, sc.l_dn);
  }
  return bands_used > 0 ? std::sqrt(band_err_sq) : 0.0;
}

}  // namespace

double evaluate_cvvdp_channel(const std::array<const color::Image3F*, 4>& src_dkl_lags,
                              const std::array<const color::Image3F*, 4>& enc_dkl_lags,
                              int channel_kind,
                              const CvvdpConfig& cfg,
                              CvvdpChannelScratch& sc) {
  constexpr float kSustTaps[4] = {0.35f, 0.30f, 0.20f, 0.15f};
  constexpr float kTransTaps[4] = {0.50f, -0.50f, 0.25f, -0.25f};
  constexpr float kChrTaps[4] = {0.40f, 0.30f, 0.20f, 0.10f};
  const float fps_scale = static_cast<float>(std::clamp(cfg.fps / 24.0, 0.7, 1.6));

  if (channel_kind == 0) {
    build_temporal_plane_avx2(src_dkl_lags, 0, kSustTaps, sc.s_cur);
    copy_plane_fast(sc.s_cur, sc.l_cur);
    build_temporal_plane_avx2(enc_dkl_lags, 0, kSustTaps, sc.e_cur);
    return eval_channel_pyramid(0, cfg.ppd, fps_scale, sc);
  }
  build_temporal_plane_avx2(src_dkl_lags, 0, kSustTaps, sc.l_cur);
  if (channel_kind == 1) {
    build_temporal_plane_avx2(src_dkl_lags, 0, kTransTaps, sc.s_cur);
    build_temporal_plane_avx2(enc_dkl_lags, 0, kTransTaps, sc.e_cur);
    return eval_channel_pyramid(1, cfg.ppd, fps_scale, sc);
  }
  const int dkl_ch = (channel_kind == 2) ? 1 : 2;
  build_temporal_plane_avx2(src_dkl_lags, dkl_ch, kChrTaps, sc.s_cur);
  build_temporal_plane_avx2(enc_dkl_lags, dkl_ch, kChrTaps, sc.e_cur);
  return eval_channel_pyramid(channel_kind, cfg.ppd, fps_scale, sc);
}

CvvdpFrameResult combine_cvvdp_channels(double sust, double trans, double rg, double yb) noexcept {
  CvvdpFrameResult res;
  res.sustained_dist = sust;
  res.transient_flicker_dist = trans;
  res.chroma_dist = std::sqrt(0.55 * rg * rg + 0.45 * yb * yb);
  const double d_total = std::sqrt(sust * sust + 1.35 * trans * trans + 0.85 * res.chroma_dist * res.chroma_dist);
  res.jod = (d_total <= 1e-12) ? 10.0 : std::clamp(10.0 - 0.95 * std::pow(d_total, 0.78), 0.0, 10.0);
  return res;
}

CvvdpFrameResult evaluate_cvvdp_step(const CvvdpTemporalState& src_hist,
                                     const CvvdpTemporalState& enc_hist,
                                     const CvvdpConfig& cfg) {
  if (src_hist.count() == 0 || enc_hist.count() == 0) return {};
  std::array<const color::Image3F*, 4> s_lags = {
      &src_hist.frame_at_lag(0), &src_hist.frame_at_lag(1),
      &src_hist.frame_at_lag(2), &src_hist.frame_at_lag(3)};
  std::array<const color::Image3F*, 4> e_lags = {
      &enc_hist.frame_at_lag(0), &enc_hist.frame_at_lag(1),
      &enc_hist.frame_at_lag(2), &enc_hist.frame_at_lag(3)};
  CvvdpChannelScratch sc;
  const double sust = evaluate_cvvdp_channel(s_lags, e_lags, 0, cfg, sc);
  const double trans = evaluate_cvvdp_channel(s_lags, e_lags, 1, cfg, sc);
  const double rg = evaluate_cvvdp_channel(s_lags, e_lags, 2, cfg, sc);
  const double yb = evaluate_cvvdp_channel(s_lags, e_lags, 3, cfg, sc);
  return combine_cvvdp_channels(sust, trans, rg, yb);
}

}  // namespace fidelis::metrics
