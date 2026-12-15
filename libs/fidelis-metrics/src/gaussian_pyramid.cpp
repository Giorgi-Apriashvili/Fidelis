#include "fidelis/metrics/gaussian_pyramid.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <immintrin.h>
#include <vector>

namespace fidelis::metrics {

PlaneF::~PlaneF() { reset(); }

PlaneF::PlaneF(PlaneF&& o) noexcept
    : width_(o.width_), height_(o.height_), stride_(o.stride_), cap_bytes_(o.cap_bytes_), ptr_(o.ptr_) {
  o.ptr_ = nullptr;
  o.width_ = o.height_ = 0;
  o.stride_ = 0;
  o.cap_bytes_ = 0;
}

PlaneF& PlaneF::operator=(PlaneF&& o) noexcept {
  if (this != &o) {
    reset();
    width_ = o.width_;
    height_ = o.height_;
    stride_ = o.stride_;
    cap_bytes_ = o.cap_bytes_;
    ptr_ = o.ptr_;
    o.ptr_ = nullptr;
    o.width_ = o.height_ = 0;
    o.stride_ = 0;
    o.cap_bytes_ = 0;
  }
  return *this;
}

void PlaneF::reset() noexcept {
  core::aligned_free_bytes(ptr_);
  ptr_ = nullptr;
  width_ = height_ = 0;
  stride_ = 0;
  cap_bytes_ = 0;
}

void PlaneF::allocate(int width, int height) {
  const size_t new_stride = (static_cast<size_t>(width) + 15u) & ~size_t{15u};
  const size_t bytes = new_stride * static_cast<size_t>(height) * sizeof(float);
  const size_t tail_bytes = (new_stride - static_cast<size_t>(width)) * sizeof(float);
  if (ptr_ != nullptr && bytes <= cap_bytes_) {
    if (width_ == width && height_ == height) return;
    width_ = width;
    height_ = height;
    stride_ = new_stride;
    if (tail_bytes > 0) {
      for (int y = 0; y < height; ++y) {
        std::memset(ptr_ + static_cast<size_t>(y) * stride_ + width, 0, tail_bytes);
      }
    }
    return;
  }
  reset();
  width_ = width;
  height_ = height;
  stride_ = new_stride;
  cap_bytes_ = bytes;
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
  float w_sym[17];
  w_sym[0] = 1.0f;
  float sum = 1.0f;
  const float inv_2s2 = 0.5f / (sigma * sigma);
  for (int k = 1; k <= radius; ++k) {
    const float v = std::exp(-static_cast<float>(k * k) * inv_2s2);
    w_sym[k] = v;
    sum += 2.0f * v;
  }
  const float inv_sum = 1.0f / sum;
  for (int k = 0; k <= radius; ++k) w_sym[k] *= inv_sum;

  // L2-resident 64-row circular ring buffer (radius <= 16 => span <= 33 < 64)
  constexpr int kRingH = 64;
  constexpr int kRingMask = kRingH - 1;
  tmp.allocate(w, kRingH);

  const int x_mid_start = std::min(radius, w);
  const int x_mid_end = std::max(x_mid_start, w - radius);
  const __m256 vw0 = _mm256_set1_ps(w_sym[0]);
  __m256 vwk[17];
  for (int k = 1; k <= radius; ++k) vwk[k] = _mm256_set1_ps(w_sym[k]);

  auto blur_h_row = [&](int sy) {
    const float* srow = src + static_cast<size_t>(sy) * src_stride;
    float* trow = tmp.row(sy & kRingMask);

    for (int x = 0; x < x_mid_start; ++x) {
      float acc = srow[x] * w_sym[0];
      for (int k = 1; k <= radius; ++k) {
        acc = std::fmaf(srow[std::clamp(x - k, 0, w - 1)] + srow[std::clamp(x + k, 0, w - 1)], w_sym[k], acc);
      }
      trow[x] = acc;
    }
    int x = x_mid_start;
    if (radius == 5) {
      const __m256 w1 = vwk[1], w2 = vwk[2], w3 = vwk[3], w4 = vwk[4], w5 = vwk[5];
      for (; x + 16 <= x_mid_end; x += 16) {
        const float* p = srow + x;
        const float* q = p + 8;
        __m256 a0 = _mm256_mul_ps(_mm256_loadu_ps(p), vw0);
        __m256 a1 = _mm256_mul_ps(_mm256_loadu_ps(q), vw0);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(p - 1), _mm256_loadu_ps(p + 1)), w1, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(q - 1), _mm256_loadu_ps(q + 1)), w1, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(p - 2), _mm256_loadu_ps(p + 2)), w2, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(q - 2), _mm256_loadu_ps(q + 2)), w2, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(p - 3), _mm256_loadu_ps(p + 3)), w3, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(q - 3), _mm256_loadu_ps(q + 3)), w3, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(p - 4), _mm256_loadu_ps(p + 4)), w4, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(q - 4), _mm256_loadu_ps(q + 4)), w4, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(p - 5), _mm256_loadu_ps(p + 5)), w5, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_loadu_ps(q - 5), _mm256_loadu_ps(q + 5)), w5, a1);
        _mm256_storeu_ps(trow + x, a0);
        _mm256_storeu_ps(trow + x + 8, a1);
      }
    } else {
      for (; x + 16 <= x_mid_end; x += 16) {
        __m256 a0 = _mm256_mul_ps(_mm256_loadu_ps(srow + x), vw0);
        __m256 a1 = _mm256_mul_ps(_mm256_loadu_ps(srow + x + 8), vw0);
        for (int k = 1; k <= radius; ++k) {
          const __m256 p0 = _mm256_add_ps(_mm256_loadu_ps(srow + x - k), _mm256_loadu_ps(srow + x + k));
          const __m256 p1 = _mm256_add_ps(_mm256_loadu_ps(srow + x + 8 - k), _mm256_loadu_ps(srow + x + 8 + k));
          a0 = _mm256_fmadd_ps(p0, vwk[k], a0);
          a1 = _mm256_fmadd_ps(p1, vwk[k], a1);
        }
        _mm256_storeu_ps(trow + x, a0);
        _mm256_storeu_ps(trow + x + 8, a1);
      }
    }
    for (; x + 8 <= x_mid_end; x += 8) {
      __m256 acc = _mm256_mul_ps(_mm256_loadu_ps(srow + x), vw0);
      for (int k = 1; k <= radius; ++k) {
        const __m256 pair = _mm256_add_ps(_mm256_loadu_ps(srow + x - k), _mm256_loadu_ps(srow + x + k));
        acc = _mm256_fmadd_ps(pair, vwk[k], acc);
      }
      _mm256_storeu_ps(trow + x, acc);
    }
    for (; x < x_mid_end; ++x) {
      float acc = srow[x] * w_sym[0];
      for (int k = 1; k <= radius; ++k) acc = std::fmaf(srow[x - k] + srow[x + k], w_sym[k], acc);
      trow[x] = acc;
    }
    for (int xr = x_mid_end; xr < w; ++xr) {
      float acc = srow[xr] * w_sym[0];
      for (int k = 1; k <= radius; ++k) {
        acc = std::fmaf(srow[std::clamp(xr - k, 0, w - 1)] + srow[std::clamp(xr + k, 0, w - 1)], w_sym[k], acc);
      }
      trow[xr] = acc;
    }
  };

  // Fused rolling vertical pass consuming freshly blurred ring rows directly from L2 cache
  int next_h = 0;
  const float* r_neg[17];
  const float* r_pos[17];
  for (int y = 0; y < h; ++y) {
    const int need_hi = std::min(y + radius, h - 1);
    while (next_h <= need_hi) {
      blur_h_row(next_h);
      ++next_h;
    }

    const float* r0 = tmp.row(y & kRingMask);
    for (int k = 1; k <= radius; ++k) {
      r_neg[k] = tmp.row(std::max(y - k, 0) & kRingMask);
      r_pos[k] = tmp.row(std::min(y + k, h - 1) & kRingMask);
    }

    float* drow = dst + static_cast<size_t>(y) * dst_stride;
    int x = 0;
    if (radius == 5) {
      const __m256 w1 = vwk[1], w2 = vwk[2], w3 = vwk[3], w4 = vwk[4], w5 = vwk[5];
      const float *rn1 = r_neg[1], *rp1 = r_pos[1], *rn2 = r_neg[2], *rp2 = r_pos[2];
      const float *rn3 = r_neg[3], *rp3 = r_pos[3], *rn4 = r_neg[4], *rp4 = r_pos[4];
      const float *rn5 = r_neg[5], *rp5 = r_pos[5];
      for (; x + 16 <= w; x += 16) {
        __m256 a0 = _mm256_mul_ps(_mm256_load_ps(r0 + x), vw0);
        __m256 a1 = _mm256_mul_ps(_mm256_load_ps(r0 + x + 8), vw0);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn1 + x), _mm256_load_ps(rp1 + x)), w1, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn1 + x + 8), _mm256_load_ps(rp1 + x + 8)), w1, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn2 + x), _mm256_load_ps(rp2 + x)), w2, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn2 + x + 8), _mm256_load_ps(rp2 + x + 8)), w2, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn3 + x), _mm256_load_ps(rp3 + x)), w3, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn3 + x + 8), _mm256_load_ps(rp3 + x + 8)), w3, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn4 + x), _mm256_load_ps(rp4 + x)), w4, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn4 + x + 8), _mm256_load_ps(rp4 + x + 8)), w4, a1);
        a0 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn5 + x), _mm256_load_ps(rp5 + x)), w5, a0);
        a1 = _mm256_fmadd_ps(_mm256_add_ps(_mm256_load_ps(rn5 + x + 8), _mm256_load_ps(rp5 + x + 8)), w5, a1);
        _mm256_store_ps(drow + x, a0);
        _mm256_store_ps(drow + x + 8, a1);
      }
    } else {
      for (; x + 16 <= w; x += 16) {
        __m256 a0 = _mm256_mul_ps(_mm256_load_ps(r0 + x), vw0);
        __m256 a1 = _mm256_mul_ps(_mm256_load_ps(r0 + x + 8), vw0);
        for (int k = 1; k <= radius; ++k) {
          const __m256 p0 = _mm256_add_ps(_mm256_load_ps(r_neg[k] + x), _mm256_load_ps(r_pos[k] + x));
          const __m256 p1 = _mm256_add_ps(_mm256_load_ps(r_neg[k] + x + 8), _mm256_load_ps(r_pos[k] + x + 8));
          a0 = _mm256_fmadd_ps(p0, vwk[k], a0);
          a1 = _mm256_fmadd_ps(p1, vwk[k], a1);
        }
        _mm256_store_ps(drow + x, a0);
        _mm256_store_ps(drow + x + 8, a1);
      }
    }
    for (; x + 8 <= w; x += 8) {
      __m256 acc = _mm256_mul_ps(_mm256_load_ps(r0 + x), vw0);
      for (int k = 1; k <= radius; ++k) {
        const __m256 pair = _mm256_add_ps(_mm256_load_ps(r_neg[k] + x), _mm256_load_ps(r_pos[k] + x));
        acc = _mm256_fmadd_ps(pair, vwk[k], acc);
      }
      _mm256_store_ps(drow + x, acc);
    }
    for (; x < w; ++x) {
      float acc = r0[x] * w_sym[0];
      for (int k = 1; k <= radius; ++k) acc = std::fmaf(r_neg[k][x] + r_pos[k][x], w_sym[k], acc);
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
  const __m256 v075 = _mm256_set1_ps(0.75f);
  const __m256 v025 = _mm256_set1_ps(0.25f);
  for (int y = 0; y < dst_h; ++y) {
    const float fy = (static_cast<float>(y) + 0.5f) * 0.5f - 0.5f;
    const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, sh - 1);
    const int y1 = std::clamp(y0 + 1, 0, sh - 1);
    const float wy = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
    const float omwy = 1.0f - wy;
    const float* r0 = src.row(y0);
    const float* r1 = src.row(y1);
    float* d = dst.row(y);

    if (dst_w > 0) d[0] = r0[0] * omwy + r1[0] * wy;
    const __m256 vwy = _mm256_set1_ps(wy);
    const __m256 v1mwy = _mm256_set1_ps(omwy);
    int i = 0;
    for (; i + 8 < sw && 2 * i + 16 < dst_w; i += 8) {
      const __m256 v0 = _mm256_fmadd_ps(vwy, _mm256_loadu_ps(r1 + i),
                                        _mm256_mul_ps(v1mwy, _mm256_loadu_ps(r0 + i)));
      const __m256 v1 = _mm256_fmadd_ps(vwy, _mm256_loadu_ps(r1 + i + 1),
                                        _mm256_mul_ps(v1mwy, _mm256_loadu_ps(r0 + i + 1)));
      const __m256 odd = _mm256_fmadd_ps(v075, v0, _mm256_mul_ps(v025, v1));
      const __m256 even = _mm256_fmadd_ps(v025, v0, _mm256_mul_ps(v075, v1));
      const __m256 ulo = _mm256_unpacklo_ps(odd, even);
      const __m256 uhi = _mm256_unpackhi_ps(odd, even);
      _mm256_storeu_ps(d + 2 * i + 1, _mm256_permute2f128_ps(ulo, uhi, 0x20));
      _mm256_storeu_ps(d + 2 * i + 9, _mm256_permute2f128_ps(ulo, uhi, 0x31));
    }
    for (int x = 1 + 2 * i; x < dst_w; ++x) {
      const float fx = (static_cast<float>(x) + 0.5f) * 0.5f - 0.5f;
      const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, sw - 1);
      const int x1 = std::clamp(x0 + 1, 0, sw - 1);
      const float wx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
      const float a = r0[x0] * (1.0f - wx) + r0[x1] * wx;
      const float b = r1[x0] * (1.0f - wx) + r1[x1] * wx;
      d[x] = a * omwy + b * wy;
    }
  }
}

}  // namespace fidelis::metrics
