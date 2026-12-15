#pragma once

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <array>

namespace fidelis::metrics {

struct CvvdpConfig {
  float peak_nits = 100.0f;
  float black_nits = 0.05f;
  float ppd = 60.0f;
  double fps = 23.976;
  core::ColorTransfer transfer = core::ColorTransfer::BT709;
};

struct CvvdpFrameResult {
  double jod = 10.0;
  double sustained_dist = 0.0;
  double transient_flicker_dist = 0.0;
  double chroma_dist = 0.0;
};

struct CvvdpChannelScratch {
  PlaneF src_p, enc_p, lum_p;
  PlaneF s_cur, e_cur, l_cur;
  PlaneF s_dn, e_dn, l_dn;
  PlaneF s_up, e_up;
  PlaneF band_s, band_e, mask_raw, mask_blur, tmp;
};

class CvvdpTemporalState {
 public:
  static constexpr int kHistory = 4;

  void push_linear_rgb(const color::Image3F& rgb, const CvvdpConfig& cfg);
  void reset() noexcept { count_ = 0; head_ = 0; }

  [[nodiscard]] int count() const noexcept { return count_; }
  // lag = 0 is most recent frame, lag = 1..3 are previous frames (clamped if history < 4)
  [[nodiscard]] const color::Image3F& frame_at_lag(int lag) const noexcept;

 private:
  std::array<color::Image3F, kHistory> ring_;
  int head_ = 0;
  int count_ = 0;
};

// Parallelizable single-channel evaluator (channel_kind: 0=AchSust, 1=AchTrans, 2=RG, 3=YB).
[[nodiscard]] double evaluate_cvvdp_channel(
    const std::array<const color::Image3F*, 4>& src_dkl_lags,
    const std::array<const color::Image3F*, 4>& enc_dkl_lags,
    int channel_kind,
    const CvvdpConfig& cfg,
    CvvdpChannelScratch& scratch);

[[nodiscard]] CvvdpFrameResult combine_cvvdp_channels(double sust, double trans,
                                                      double rg, double yb) noexcept;

[[nodiscard]] CvvdpFrameResult evaluate_cvvdp_step(const CvvdpTemporalState& src_hist,
                                                   const CvvdpTemporalState& enc_hist,
                                                   const CvvdpConfig& cfg);

}  // namespace fidelis::metrics
