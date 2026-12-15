#pragma once

#include "fidelis/core/types.hpp"

#include <array>
#include <cstddef>

namespace fidelis::color {

class Image3F {
 public:
  Image3F() = default;
  ~Image3F();

  Image3F(const Image3F&) = delete;
  Image3F& operator=(const Image3F&) = delete;
  Image3F(Image3F&& other) noexcept;
  Image3F& operator=(Image3F&& other) noexcept;

  void allocate(int width, int height);
  void reset() noexcept;

  [[nodiscard]] int width() const noexcept { return width_; }
  [[nodiscard]] int height() const noexcept { return height_; }
  [[nodiscard]] size_t stride() const noexcept { return stride_; }
  [[nodiscard]] float* plane(int c) noexcept { return ch_[c]; }
  [[nodiscard]] const float* plane(int c) const noexcept { return ch_[c]; }
  [[nodiscard]] float* row(int c, int y) noexcept { return ch_[c] + static_cast<size_t>(y) * stride_; }
  [[nodiscard]] const float* row(int c, int y) const noexcept {
    return ch_[c] + static_cast<size_t>(y) * stride_;
  }

 private:
  int width_ = 0;
  int height_ = 0;
  size_t stride_ = 0;
  std::array<float*, 3> ch_{nullptr, nullptr, nullptr};
};

// Transfer EOTF helpers (SDR active + HDR PQ/HLG hooks ready).
[[nodiscard]] float eotf_bt1886(float v) noexcept;
[[nodiscard]] float eotf_srgb(float v) noexcept;
[[nodiscard]] float eotf_pq_st2084(float v) noexcept;  // Returns nits / 100.0f (10000 nits = 100.0)
[[nodiscard]] float eotf_hlg(float v) noexcept;        // Returns relative linear light (SDR/HDR hook)

void convert_to_linear_rgb(const core::PlanarFrame& src, const core::VideoMetadata& meta,
                           Image3F& out_rgb);

// Exact JPEG XL / SSIMULACRA2 opsin absorbance transform + MakePositiveXYB normalization.
void linear_rgb_to_xyb(const Image3F& linear_rgb, Image3F& out_xyb);

// Physical display luminance (cd/m^2) -> CIE LMS / DKL opponent channels for ColorVideoVDP.
void linear_rgb_to_dklnits(const Image3F& linear_rgb, float sdr_white_nits, float black_nits,
                           core::ColorTransfer transfer, Image3F& out_dkl);

}  // namespace fidelis::color
