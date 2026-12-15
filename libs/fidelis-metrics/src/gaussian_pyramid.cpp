#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <immintrin.h>
#include <vector>

namespace fidelis::metrics {

PlaneF::~PlaneF() { reset(); }

PlaneF::PlaneF(PlaneF&& o) noexcept
    : width_(o.width_), height_(o.height_), stride_(o.stride_), ptr_(o.ptr_) {
  o.ptr_ = nullptr;
  o.width_ = o.height_ = 0;
  o.stride_ = 0;
}

PlaneF& PlaneF::operator=(PlaneF&& o) noexcept {
  if (this != &o) {
    reset();
    width_ = o.width_;
    height_ = o.height_;
    stride_ = o.stride_;
    ptr_ = o.ptr_;
    o.ptr_ = nullptr;
    o.width_ = o.height_ = 0;
    o.stride_ = 0;
  }
  return *this;
}

void PlaneF::reset() noexcept {
  core::aligned_free_bytes(ptr_);
  ptr_ = nullptr;
  width_ = height_ = 0;
  stride_ = 0;
}

void PlaneF::allocate(int width, int height) {
  if (width_ == width && height_ == height && ptr_ != nullptr) return;
  reset();
  width_ = width;
  height_ = height;
  stride_ = (static_cast<size_t>(width) + 15u) & ~size_t{15u};
  const size_t bytes = stride_ * static_cast<size_t>(height) * sizeof(float);
  const size_t tail_bytes = (stride_ - static_cast<size_t>(width)) * sizeof(float);
  ptr_ = static_cast<float*>(core::aligned_alloc_bytes(bytes));
  if (tail_bytes > 0) {
    for (int y = 0; y < height; ++y) {
      std::memset(ptr_ + static_cast<size_t>(y) * stride_ + width, 0, tail_bytes);
    }
  }
}

void gaussian_blur_plane(const float* src, int w, int h, size_t src_stride,
                         float* dst, size_t dst_stride, PlaneF& tmp, float sigma) {
  const int radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 16);
  float kernel[33];
  float sum = 0.0f;
  const float inv_2s2 = 0.5f / (sigma * sigma);
  for (int i = -radius; i <= radius; ++i) {
    float v = std::exp(-static_cast<float>(i * i) * inv_2s2);
    kernel[i + radius] = v;
    sum += v;
  }
  const float inv_sum = 1.0f / sum;
  for (int i = 0; i <= 2 * radius; ++i) kernel[i] *= inv_sum;

  tmp.allocate(w, h);
  const size_t ts = tmp.stride();

  // Horizontal pass
  for (int y = 0; y < h; ++y) {
    const float* srow = src + static_cast<size_t>(y) * src_stride;
    float* trow = tmp.row(y);
    const int x_mid_start = std::min(radius, w);
    const int x_mid_end = std::max(x_mid_start, w - radius);

    for (int x = 0; x < x_mid_start; ++x) {
      float acc = 0.0f;
      for (int k = -radius; k <= radius; ++k) {
        acc += srow[std::clamp(x + k, 0, w - 1)] * kernel[k + radius];
      }
      trow[x] = acc;
    }
    int x = x_mid_start;
    for (; x + 8 <= x_mid_end; x += 8) {
      __m256 acc = _mm256_setzero_ps();
      for (int k = -radius; k <= radius; ++k) {
        acc = _mm256_fmadd_ps(_mm256_loadu_ps(srow + x + k), _mm256_set1_ps(kernel[k + radius]), acc);
      }
      _mm256_storeu_ps(trow + x, acc);
    }
    for (; x < x_mid_end; ++x) {
      float acc = 0.0f;
      for (int k = -radius; k <= radius; ++k) acc += srow[x + k] * kernel[k + radius];
      trow[x] = acc;
    }
    for (int xr = x_mid_end; xr < w; ++xr) {
      float acc = 0.0f;
      for (int k = -radius; k <= radius; ++k) {
        acc += srow[std::clamp(xr + k, 0, w - 1)] * kernel[k + radius];
      }
      trow[xr] = acc;
    }
  }

  // Vertical pass (AVX2 across columns)
  for (int y = 0; y < h; ++y) {
    float* drow = dst + static_cast<size_t>(y) * dst_stride;
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      __m256 acc = _mm256_setzero_ps();
      for (int k = -radius; k <= radius; ++k) {
        const int sy = std::clamp(y + k, 0, h - 1);
        const float* trow = tmp.data() + static_cast<size_t>(sy) * ts;
        acc = _mm256_fmadd_ps(_mm256_load_ps(trow + x), _mm256_set1_ps(kernel[k + radius]), acc);
      }
      _mm256_store_ps(drow + x, acc);
    }
    for (; x < w; ++x) {
      float acc = 0.0f;
      for (int k = -radius; k <= radius; ++k) {
        const int sy = std::clamp(y + k, 0, h - 1);
        acc += tmp.row(sy)[x] * kernel[k + radius];
      }
      drow[x] = acc;
    }
  }
}

static void downsample_2x_raw(const float* src, int sw, int sh, size_t sstride,
                              float* dst, int dw, int dh, size_t dstride) {
  const __m256 v_quarter = _mm256_set1_ps(0.25f);
  for (int y = 0; y < dh; ++y) {
    const float* r0 = src + static_cast<size_t>(std::min(2 * y, sh - 1)) * sstride;
    const float* r1 = src + static_cast<size_t>(std::min(2 * y + 1, sh - 1)) * sstride;
    float* d = dst + static_cast<size_t>(y) * dstride;
    int x = 0;
    for (; x + 8 <= dw && (2 * x + 16) <= sw; x += 8) {
      const __m256 a0 = _mm256_add_ps(_mm256_loadu_ps(r0 + 2 * x), _mm256_loadu_ps(r1 + 2 * x));
      const __m256 a1 = _mm256_add_ps(_mm256_loadu_ps(r0 + 2 * x + 8), _mm256_loadu_ps(r1 + 2 * x + 8));
      const __m256 p = _mm256_hadd_ps(a0, a1);  // [0+1, 2+3, 8+9, 10+11 | 4+5, 6+7, 12+13, 14+15]
      const __m256 fixed = _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(p), 0xD8));
      _mm256_store_ps(d + x, _mm256_mul_ps(fixed, v_quarter));
    }
    for (; x < dw; ++x) {
      const int x0 = std::min(2 * x, sw - 1);
      const int x1 = std::min(2 * x + 1, sw - 1);
      d[x] = 0.25f * (r0[x0] + r0[x1] + r1[x0] + r1[x1]);
    }
  }
}

void downsample_2x_linear(const color::Image3F& src, color::Image3F& dst) {
  const int dw = std::max(1, src.width() / 2);
  const int dh = std::max(1, src.height() / 2);
  dst.allocate(dw, dh);
  for (int c = 0; c < 3; ++c) {
    downsample_2x_raw(src.plane(c), src.width(), src.height(), src.stride(),
                      dst.plane(c), dw, dh, dst.stride());
  }
}

void downsample_2x_plane(const PlaneF& src, PlaneF& dst) {
  const int dw = std::max(1, src.width() / 2);
  const int dh = std::max(1, src.height() / 2);
  dst.allocate(dw, dh);
  downsample_2x_raw(src.data(), src.width(), src.height(), src.stride(),
                    dst.data(), dw, dh, dst.stride());
}

void upsample_2x_plane(const PlaneF& src, int dst_w, int dst_h, PlaneF& dst) {
  dst.allocate(dst_w, dst_h);
  const int sw = src.width(), sh = src.height();
  for (int y = 0; y < dst_h; ++y) {
    const float fy = (static_cast<float>(y) + 0.5f) * 0.5f - 0.5f;
    const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, sh - 1);
    const int y1 = std::clamp(y0 + 1, 0, sh - 1);
    const float wy = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
    const float* r0 = src.row(y0);
    const float* r1 = src.row(y1);
    float* d = dst.row(y);
    for (int x = 0; x < dst_w; ++x) {
      const float fx = (static_cast<float>(x) + 0.5f) * 0.5f - 0.5f;
      const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, sw - 1);
      const int x1 = std::clamp(x0 + 1, 0, sw - 1);
      const float wx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
      const float a = r0[x0] * (1.0f - wx) + r0[x1] * wx;
      const float b = r1[x0] * (1.0f - wx) + r1[x1] * wx;
      d[x] = a * (1.0f - wy) + b * wy;
    }
  }
}

}  // namespace fidelis::metrics
