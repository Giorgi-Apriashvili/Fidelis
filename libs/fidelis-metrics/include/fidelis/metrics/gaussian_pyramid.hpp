#pragma once

#include "fidelis/color/color_pipeline.hpp"

#include <cstddef>

namespace fidelis::metrics {

class PlaneF {
 public:
  PlaneF() = default;
  ~PlaneF();
  PlaneF(const PlaneF&) = delete;
  PlaneF& operator=(const PlaneF&) = delete;
  PlaneF(PlaneF&& o) noexcept;
  PlaneF& operator=(PlaneF&& o) noexcept;

  void allocate(int width, int height);
  void reset() noexcept;

  [[nodiscard]] int width() const noexcept { return width_; }
  [[nodiscard]] int height() const noexcept { return height_; }
  [[nodiscard]] size_t stride() const noexcept { return stride_; }
  [[nodiscard]] float* data() noexcept { return ptr_; }
  [[nodiscard]] const float* data() const noexcept { return ptr_; }
  [[nodiscard]] float* row(int y) noexcept { return ptr_ + static_cast<size_t>(y) * stride_; }
  [[nodiscard]] const float* row(int y) const noexcept {
    return ptr_ + static_cast<size_t>(y) * stride_;
  }

 private:
  int width_ = 0;
  int height_ = 0;
  size_t stride_ = 0;
  size_t cap_bytes_ = 0;
  float* ptr_ = nullptr;
};

void gaussian_blur_plane(const float* src, int w, int h, size_t src_stride,
                         float* dst, size_t dst_stride, PlaneF& tmp, float sigma = 1.5f);

void downsample_2x_linear(const color::Image3F& src, color::Image3F& dst);
void downsample_2x_plane(const PlaneF& src, PlaneF& dst);
void upsample_2x_plane(const PlaneF& src, int dst_w, int dst_h, PlaneF& dst);

}  // namespace fidelis::metrics
