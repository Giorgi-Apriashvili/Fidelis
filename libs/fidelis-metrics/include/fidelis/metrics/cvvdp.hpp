#pragma once

#include "fidelis/color/color_pipeline.hpp"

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

[[nodiscard]] CvvdpFrameResult evaluate_cvvdp_step(const CvvdpTemporalState& src_hist,
                                                   const CvvdpTemporalState& enc_hist,
                                                   const CvvdpConfig& cfg);

}  // namespace fidelis::metrics
