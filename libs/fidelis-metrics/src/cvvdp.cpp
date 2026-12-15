#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <algorithm>
#include <array>
#include <cmath>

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

enum class CsfChannel { AchSustained, AchTransient, RedGreen, YellowBlue };

// castleCSF-inspired spatio-temporal-luminance contrast sensitivity function
inline float castle_csf(float cpd, float l_nits, CsfChannel ch, float fps_scale) noexcept {
  const float l = std::max(l_nits, 0.02f);
  const float sqrt_l = std::sqrt(l);
  const float lum_adapt = sqrt_l / (sqrt_l + 1.35f);  // DeVries-Rose -> Weber transition
  if (ch == CsfChannel::AchSustained) {
    // Band-pass peaking near 4-5 cpd
    const float peak = 4.5f * (0.55f + 0.45f * lum_adapt);
    const float ratio = std::max(cpd, 0.25f) / peak;
    const float shape = std::exp(-0.55f * std::pow(std::fabs(std::log(ratio)), 1.75f));
    const float hf_cut = std::exp(-0.085f * cpd);
    return 18.0f * lum_adapt * shape * hf_cut;
  }
  if (ch == CsfChannel::AchTransient) {
    // Temporal flicker CSF peaks at 1-4 cpd & mid temporal frequencies (4-10 Hz)
    const float shape = std::exp(-0.18f * cpd) * (0.65f + 0.35f * std::min(cpd / 2.0f, 1.0f));
    return 24.0f * lum_adapt * shape * fps_scale;
  }
  if (ch == CsfChannel::RedGreen) {
    // Low-pass chromatic RG CSF: high foveal cone-contrast sensitivity <= 2 cpd
    return 95.0f * lum_adapt * std::exp(-0.26f * cpd);
  }
  // Yellow-Blue chromatic CSF: slightly lower spatial cutoff than RG
  return 32.0f * lum_adapt * std::exp(-0.32f * cpd);
}

void build_temporal_plane(const CvvdpTemporalState& hist, int ch, const float taps[4], PlaneF& out) {
  const auto& f0 = hist.frame_at_lag(0);
  const auto& f1 = hist.frame_at_lag(1);
  const auto& f2 = hist.frame_at_lag(2);
  const auto& f3 = hist.frame_at_lag(3);
  const int w = f0.width(), h = f0.height();
  out.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    const float* r0 = f0.row(ch, y);
    const float* r1 = f1.row(ch, y);
    const float* r2 = f2.row(ch, y);
    const float* r3 = f3.row(ch, y);
    float* d = out.row(y);
    for (int x = 0; x < w; ++x) {
      d[x] = taps[0] * r0[x] + taps[1] * r1[x] + taps[2] * r2[x] + taps[3] * r3[x];
    }
  }
}

double eval_channel_pyramid(const PlaneF& src_p, const PlaneF& enc_p, const PlaneF& lum_adapt_p,
                            CsfChannel ch, float ppd, float fps_scale) {
  constexpr int kBands = 5;
  PlaneF s_cur, e_cur, l_cur, s_dn, e_dn, l_dn, s_up, e_up, band_s, band_e, mask_raw, mask_blur, tmp;

  auto copy_plane = [](const PlaneF& a, PlaneF& b) {
    b.allocate(a.width(), a.height());
    for (int y = 0; y < a.height(); ++y) {
      std::copy(a.row(y), a.row(y) + a.width(), b.row(y));
    }
  };
  copy_plane(src_p, s_cur);
  copy_plane(enc_p, e_cur);
  copy_plane(lum_adapt_p, l_cur);

  double band_err_sq = 0.0;
  int bands_used = 0;

  for (int b = 0; b < kBands; ++b) {
    const int w = s_cur.width(), h = s_cur.height();
    if (w < 8 || h < 8) break;
    const bool last_band = (b + 1 == kBands || w / 2 < 8 || h / 2 < 8);
    const float cpd = ppd / static_cast<float>(1 << (b + 1));

    band_s.allocate(w, h);
    band_e.allocate(w, h);
    if (!last_band) {
      downsample_2x_plane(s_cur, s_dn);
      downsample_2x_plane(e_cur, e_dn);
      downsample_2x_plane(l_cur, l_dn);
      upsample_2x_plane(s_dn, w, h, s_up);
      upsample_2x_plane(e_dn, w, h, e_up);
      for (int y = 0; y < h; ++y) {
        const float* sc = s_cur.row(y);
        const float* su = s_up.row(y);
        const float* ec = e_cur.row(y);
        const float* eu = e_up.row(y);
        float* bs = band_s.row(y);
        float* be = band_e.row(y);
        for (int x = 0; x < w; ++x) {
          bs[x] = sc[x] - su[x];
          be[x] = ec[x] - eu[x];
        }
      }
    } else {
      copy_plane(s_cur, band_s);
      copy_plane(e_cur, band_e);
    }

    // Phase-uncertain local masking energy (blurred mutual contrast energy)
    mask_raw.allocate(w, h);
    for (int y = 0; y < h; ++y) {
      const float* bs = band_s.row(y);
      const float* be = band_e.row(y);
      const float* la = l_cur.row(y);
      float* mr = mask_raw.row(y);
      for (int x = 0; x < w; ++x) {
        const float l_bg = std::max(la[x], 0.5f);
        const float cs = std::fabs(bs[x]) / l_bg;
        const float ce = std::fabs(be[x]) / l_bg;
        mr[x] = std::min(cs, ce);
      }
    }
    mask_blur.allocate(w, h);
    gaussian_blur_plane(mask_raw.data(), w, h, mask_raw.stride(),
                        mask_blur.data(), mask_blur.stride(), tmp, 1.5f);

    double lp_sum = 0.0;
    const double inv_n = 1.0 / (static_cast<double>(w) * h);
    for (int y = 0; y < h; ++y) {
      const float* bs = band_s.row(y);
      const float* be = band_e.row(y);
      const float* la = l_cur.row(y);
      const float* mb = mask_blur.row(y);
      for (int x = 0; x < w; ++x) {
        const float diff = std::fabs(bs[x] - be[x]);
        if (diff == 0.0f) continue;
        const float l_bg = std::max(la[x], 0.5f);
        const float c_diff = diff / l_bg;
        const float csf = castle_csf(cpd, l_bg, ch, fps_scale);
        const float m_energy = mb[x] * csf;
        const float mask_den = 1.0f + 0.55f * std::pow(m_energy, 1.35f);
        const double vis = static_cast<double>((c_diff * csf) / mask_den);
        lp_sum += std::pow(vis, 3.5);
      }
    }
    const double band_d = std::pow(lp_sum * inv_n, 1.0 / 3.5);
    band_err_sq += band_d * band_d;
    ++bands_used;

    if (last_band) break;
    s_cur = std::move(s_dn);
    e_cur = std::move(e_dn);
    l_cur = std::move(l_dn);
  }
  return bands_used > 0 ? std::sqrt(band_err_sq) : 0.0;
}

}  // namespace

CvvdpFrameResult evaluate_cvvdp_step(const CvvdpTemporalState& src_hist,
                                     const CvvdpTemporalState& enc_hist,
                                     const CvvdpConfig& cfg) {
  CvvdpFrameResult res;
  if (src_hist.count() == 0 || enc_hist.count() == 0) return res;

  constexpr float kSustTaps[4] = {0.35f, 0.30f, 0.20f, 0.15f};
  constexpr float kTransTaps[4] = {0.50f, -0.50f, 0.25f, -0.25f};
  constexpr float kChrTaps[4] = {0.40f, 0.30f, 0.20f, 0.10f};
  const float fps_scale = static_cast<float>(std::clamp(cfg.fps / 24.0, 0.7, 1.6));

  PlaneF src_ach, enc_ach, src_tr, enc_tr, src_rg, enc_rg, src_yb, enc_yb;
  build_temporal_plane(src_hist, 0, kSustTaps, src_ach);
  build_temporal_plane(enc_hist, 0, kSustTaps, enc_ach);
  build_temporal_plane(src_hist, 0, kTransTaps, src_tr);
  build_temporal_plane(enc_hist, 0, kTransTaps, enc_tr);
  build_temporal_plane(src_hist, 1, kChrTaps, src_rg);
  build_temporal_plane(enc_hist, 1, kChrTaps, enc_rg);
  build_temporal_plane(src_hist, 2, kChrTaps, src_yb);
  build_temporal_plane(enc_hist, 2, kChrTaps, enc_yb);

  res.sustained_dist = eval_channel_pyramid(src_ach, enc_ach, src_ach, CsfChannel::AchSustained, cfg.ppd, fps_scale);
  res.transient_flicker_dist = eval_channel_pyramid(src_tr, enc_tr, src_ach, CsfChannel::AchTransient, cfg.ppd, fps_scale);
  const double d_rg = eval_channel_pyramid(src_rg, enc_rg, src_ach, CsfChannel::RedGreen, cfg.ppd, fps_scale);
  const double d_yb = eval_channel_pyramid(src_yb, enc_yb, src_ach, CsfChannel::YellowBlue, cfg.ppd, fps_scale);
  res.chroma_dist = std::sqrt(0.55 * d_rg * d_rg + 0.45 * d_yb * d_yb);

  const double d_total = std::sqrt(
      res.sustained_dist * res.sustained_dist +
      1.35 * res.transient_flicker_dist * res.transient_flicker_dist +
      0.85 * res.chroma_dist * res.chroma_dist);

  if (d_total <= 1e-12) {
    res.jod = 10.0;
  } else {
    res.jod = std::clamp(10.0 - 0.95 * std::pow(d_total, 0.78), 0.0, 10.0);
  }
  return res;
}

}  // namespace fidelis::metrics
