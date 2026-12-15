#include "fidelis/color/color_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <immintrin.h>

namespace fidelis::color {

Image3F::~Image3F() { reset(); }

Image3F::Image3F(Image3F&& o) noexcept
    : width_(o.width_), height_(o.height_), stride_(o.stride_), ch_(o.ch_) {
  o.ch_ = {nullptr, nullptr, nullptr};
  o.width_ = o.height_ = 0;
  o.stride_ = 0;
}

Image3F& Image3F::operator=(Image3F&& o) noexcept {
  if (this != &o) {
    reset();
    width_ = o.width_;
    height_ = o.height_;
    stride_ = o.stride_;
    ch_ = o.ch_;
    o.ch_ = {nullptr, nullptr, nullptr};
    o.width_ = o.height_ = 0;
    o.stride_ = 0;
  }
  return *this;
}

void Image3F::reset() noexcept {
  for (auto* p : ch_) core::aligned_free_bytes(p);
  ch_ = {nullptr, nullptr, nullptr};
  width_ = height_ = 0;
  stride_ = 0;
}

void Image3F::allocate(int width, int height) {
  if (width_ == width && height_ == height && ch_[0] != nullptr) return;
  reset();
  width_ = width;
  height_ = height;
  stride_ = (static_cast<size_t>(width) + 15u) & ~size_t{15u};
  const size_t bytes = stride_ * static_cast<size_t>(height) * sizeof(float);
  const size_t tail_bytes = (stride_ - static_cast<size_t>(width)) * sizeof(float);
  for (int c = 0; c < 3; ++c) {
    ch_[c] = static_cast<float*>(core::aligned_alloc_bytes(bytes));
    if (tail_bytes > 0) {
      for (int y = 0; y < height; ++y) {
        std::memset(ch_[c] + static_cast<size_t>(y) * stride_ + width, 0, tail_bytes);
      }
    }
  }
}

float eotf_bt1886(float v) noexcept {
  return v <= 0.0f ? 0.0f : std::pow(v, 2.4f);
}

float eotf_srgb(float v) noexcept {
  if (v <= 0.0f) return 0.0f;
  if (v <= 0.04045f) return v / 12.92f;
  return std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float eotf_pq_st2084(float v) noexcept {
  constexpr float m1 = 2610.0f / 16384.0f;
  constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
  constexpr float c1 = 3424.0f / 4096.0f;
  constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
  constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
  const float vc = std::clamp(v, 0.0f, 1.0f);
  const float vp = std::pow(vc, 1.0f / m2);
  const float num = std::max(vp - c1, 0.0f);
  const float den = std::max(c2 - c3 * vp, 1e-6f);
  return 100.0f * std::pow(num / den, 1.0f / m1);  // 100 nits -> 1.0, 10000 nits -> 100.0
}

float eotf_hlg(float v) noexcept {
  constexpr float a = 0.17883277f;
  constexpr float b = 1.0f - 4.0f * a;
  constexpr float c = 0.55991073f;
  const float vc = std::clamp(v, 0.0f, 1.0f);
  const float scene = vc <= 0.5f ? (vc * vc) / 3.0f : (std::exp((vc - c) / a) + b) / 12.0f;
  return std::pow(scene, 1.2f) * 10.0f;  // 1000-nit reference HLG OOTF hook (100 nits = 1.0)
}

namespace {

inline float read_sample(const uint8_t* row, int x, core::SampleType st) noexcept {
  switch (st) {
    case core::SampleType::UInt8: return static_cast<float>(row[x]);
    case core::SampleType::UInt16: return static_cast<float>(reinterpret_cast<const uint16_t*>(row)[x]);
    case core::SampleType::Float32: return reinterpret_cast<const float*>(row)[x];
  }
  return 0.0f;
}

inline float apply_transfer(float v, core::ColorTransfer tf) noexcept {
  switch (tf) {
    case core::ColorTransfer::Linear: return std::max(v, 0.0f);
    case core::ColorTransfer::SRGB: return eotf_srgb(v);
    case core::ColorTransfer::PQ_HDR10: return eotf_pq_st2084(v);
    case core::ColorTransfer::HLG: return eotf_hlg(v);
    case core::ColorTransfer::BT709:
    case core::ColorTransfer::Unspecified:
    default: return eotf_bt1886(v);
  }
}

struct MatrixCoeffs {
  float rv, gu, gv, bu;
};

MatrixCoeffs resolve_matrix(core::ColorMatrix m, int height) noexcept {
  float kr = 0.2126f, kb = 0.0722f;
  if (m == core::ColorMatrix::BT601 || (m == core::ColorMatrix::Unspecified && height < 720)) {
    kr = 0.299f;
    kb = 0.114f;
  } else if (m == core::ColorMatrix::BT2020_NCL) {
    kr = 0.2627f;
    kb = 0.0593f;
  }
  const float kg = 1.0f - kr - kb;
  return {2.0f * (1.0f - kr), -2.0f * kb * (1.0f - kb) / kg,
          -2.0f * kr * (1.0f - kr) / kg, 2.0f * (1.0f - kb)};
}

}  // namespace

void convert_to_linear_rgb(const core::PlanarFrame& src, const core::VideoMetadata& meta,
                           Image3F& out_rgb) {
  const int w = src.width();
  const int h = src.height();
  out_rgb.allocate(w, h);

  const auto st = src.sample_type();
  const int bits = src.bit_depth();
  const float scale_full = (st == core::SampleType::Float32)
                               ? 1.0f
                               : 1.0f / static_cast<float>((1u << bits) - 1u);
  const int shift = (bits > 8) ? (bits - 8) : 0;
  const bool limited = (meta.range == core::ColorRange::Limited) && (st != core::SampleType::Float32);
  const float y_off = limited ? static_cast<float>(16 << shift) : 0.0f;
  const float y_scale = limited ? 1.0f / static_cast<float>(219 << shift) : scale_full;
  const float c_off = (st == core::SampleType::Float32) ? 0.0f : static_cast<float>(128 << shift);
  const float c_scale = limited ? 1.0f / static_cast<float>(224 << shift) : scale_full;

  const auto fmt = src.format();
  const auto tf = meta.transfer;

  if (fmt == core::PixelFormat::PlanarRGB || fmt == core::PixelFormat::Gray) {
    for (int y = 0; y < h; ++y) {
      float* dst_r = out_rgb.row(0, y);
      float* dst_g = out_rgb.row(1, y);
      float* dst_b = out_rgb.row(2, y);
      const uint8_t* p0 = src.data(0) + static_cast<size_t>(y) * src.stride(0);
      const uint8_t* p1 = (fmt == core::PixelFormat::Gray) ? p0 : src.data(1) + static_cast<size_t>(y) * src.stride(1);
      const uint8_t* p2 = (fmt == core::PixelFormat::Gray) ? p0 : src.data(2) + static_cast<size_t>(y) * src.stride(2);
      for (int x = 0; x < w; ++x) {
        const float r = std::clamp((read_sample(p0, x, st) - y_off) * y_scale, 0.0f, 1.0f);
        const float g = (fmt == core::PixelFormat::Gray)
                            ? r
                            : std::clamp((read_sample(p1, x, st) - y_off) * y_scale, 0.0f, 1.0f);
        const float b = (fmt == core::PixelFormat::Gray)
                            ? r
                            : std::clamp((read_sample(p2, x, st) - y_off) * y_scale, 0.0f, 1.0f);
        dst_r[x] = apply_transfer(r, tf);
        dst_g[x] = apply_transfer(g, tf);
        dst_b[x] = apply_transfer(b, tf);
      }
    }
    return;
  }

  const MatrixCoeffs mat = resolve_matrix(meta.matrix, h);
  const int cw = src.plane_width(1);
  const int ch = src.plane_height(1);
  const bool sub_x = (fmt == core::PixelFormat::YUV420 || fmt == core::PixelFormat::YUV422);
  const bool sub_y = (fmt == core::PixelFormat::YUV420);

  for (int y = 0; y < h; ++y) {
    const uint8_t* y_row = src.data(0) + static_cast<size_t>(y) * src.stride(0);
    int cy0 = sub_y ? (y >> 1) : y;
    int cy1 = cy0;
    float wy = 0.0f;
    if (sub_y) {
      if ((y & 1) == 0) {
        cy1 = std::max(cy0 - 1, 0);
        wy = 0.25f;
      } else {
        cy1 = std::min(cy0 + 1, ch - 1);
        wy = 0.25f;
      }
    }
    const uint8_t* u0 = src.data(1) + static_cast<size_t>(cy0) * src.stride(1);
    const uint8_t* u1 = src.data(1) + static_cast<size_t>(cy1) * src.stride(1);
    const uint8_t* v0 = src.data(2) + static_cast<size_t>(cy0) * src.stride(2);
    const uint8_t* v1 = src.data(2) + static_cast<size_t>(cy1) * src.stride(2);

    float* dst_r = out_rgb.row(0, y);
    float* dst_g = out_rgb.row(1, y);
    float* dst_b = out_rgb.row(2, y);

    for (int x = 0; x < w; ++x) {
      const float yf = (read_sample(y_row, x, st) - y_off) * y_scale;
      float uf = 0.0f, vf = 0.0f;
      if (!sub_x) {
        const float u_v = (1.0f - wy) * read_sample(u0, x, st) + wy * read_sample(u1, x, st);
        const float v_v = (1.0f - wy) * read_sample(v0, x, st) + wy * read_sample(v1, x, st);
        uf = (u_v - c_off) * c_scale;
        vf = (v_v - c_off) * c_scale;
      } else {
        const int cx0 = x >> 1;
        const int cx1 = std::min(cx0 + 1, cw - 1);
        const float wx = (x & 1) ? 0.5f : 0.0f;
        const float ua = (1.0f - wx) * read_sample(u0, cx0, st) + wx * read_sample(u0, cx1, st);
        const float ub = (1.0f - wx) * read_sample(u1, cx0, st) + wx * read_sample(u1, cx1, st);
        const float va = (1.0f - wx) * read_sample(v0, cx0, st) + wx * read_sample(v0, cx1, st);
        const float vb = (1.0f - wx) * read_sample(v1, cx0, st) + wx * read_sample(v1, cx1, st);
        uf = ((1.0f - wy) * ua + wy * ub - c_off) * c_scale;
        vf = ((1.0f - wy) * va + wy * vb - c_off) * c_scale;
      }
      const float r = std::clamp(yf + mat.rv * vf, 0.0f, 1.0f);
      const float g = std::clamp(yf + mat.gu * uf + mat.gv * vf, 0.0f, 1.0f);
      const float b = std::clamp(yf + mat.bu * uf, 0.0f, 1.0f);
      dst_r[x] = apply_transfer(r, tf);
      dst_g[x] = apply_transfer(g, tf);
      dst_b[x] = apply_transfer(b, tf);
    }
  }
}

void linear_rgb_to_xyb(const Image3F& linear_rgb, Image3F& out_xyb) {
  const int w = linear_rgb.width();
  const int h = linear_rgb.height();
  out_xyb.allocate(w, h);

  constexpr float kBias = 0.0037930732552754493f;
  constexpr float kCbrtBias = 0.15595420054924863f;

  const __m256 v_bias = _mm256_set1_ps(kBias);
  const __m256 v_zero = _mm256_setzero_ps();
  const __m256 v_l0 = _mm256_set1_ps(0.30f);
  const __m256 v_l1 = _mm256_set1_ps(0.622f);
  const __m256 v_l2 = _mm256_set1_ps(0.078f);
  const __m256 v_m0 = _mm256_set1_ps(0.23f);
  const __m256 v_m1 = _mm256_set1_ps(0.692f);
  const __m256 v_s0 = _mm256_set1_ps(0.24342268924547819f);
  const __m256 v_s1 = _mm256_set1_ps(0.20476744424496821f);
  const __m256 v_s2 = _mm256_set1_ps(0.55180986650955360f);

  alignas(32) float l_buf[8], m_buf[8], s_buf[8];
  for (int y = 0; y < h; ++y) {
    const float* r = linear_rgb.row(0, y);
    const float* g = linear_rgb.row(1, y);
    const float* b = linear_rgb.row(2, y);
    float* ox = out_xyb.row(0, y);
    float* oy = out_xyb.row(1, y);
    float* ob = out_xyb.row(2, y);

    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 vr = _mm256_load_ps(r + x);
      const __m256 vg = _mm256_load_ps(g + x);
      const __m256 vb = _mm256_load_ps(b + x);
      const __m256 vl = _mm256_max_ps(v_zero, _mm256_fmadd_ps(v_l0, vr, _mm256_fmadd_ps(v_l1, vg, _mm256_fmadd_ps(v_l2, vb, v_bias))));
      const __m256 vm = _mm256_max_ps(v_zero, _mm256_fmadd_ps(v_m0, vr, _mm256_fmadd_ps(v_m1, vg, _mm256_fmadd_ps(v_l2, vb, v_bias))));
      const __m256 vs = _mm256_max_ps(v_zero, _mm256_fmadd_ps(v_s0, vr, _mm256_fmadd_ps(v_s1, vg, _mm256_fmadd_ps(v_s2, vb, v_bias))));
      _mm256_store_ps(l_buf, vl);
      _mm256_store_ps(m_buf, vm);
      _mm256_store_ps(s_buf, vs);
      for (int i = 0; i < 8; ++i) {
        const float lg = std::cbrtf(l_buf[i]) - kCbrtBias;
        const float mg = std::cbrtf(m_buf[i]) - kCbrtBias;
        const float sg = std::cbrtf(s_buf[i]) - kCbrtBias;
        const float x_raw = 0.5f * (lg - mg);
        const float y_raw = 0.5f * (lg + mg);
        ox[x + i] = x_raw * 14.0f + 0.42f;
        oy[x + i] = y_raw + 0.01f;
        ob[x + i] = (sg - y_raw) + 0.55f;
      }
    }
    for (; x < w; ++x) {
      const float lm = std::max(0.0f, 0.30f * r[x] + 0.622f * g[x] + 0.078f * b[x] + kBias);
      const float mm = std::max(0.0f, 0.23f * r[x] + 0.692f * g[x] + 0.078f * b[x] + kBias);
      const float sm = std::max(0.0f, 0.24342268924547819f * r[x] + 0.20476744424496821f * g[x] +
                                          0.55180986650955360f * b[x] + kBias);
      const float lg = std::cbrtf(lm) - kCbrtBias;
      const float mg = std::cbrtf(mm) - kCbrtBias;
      const float sg = std::cbrtf(sm) - kCbrtBias;
      const float x_raw = 0.5f * (lg - mg);
      const float y_raw = 0.5f * (lg + mg);
      ox[x] = x_raw * 14.0f + 0.42f;
      oy[x] = y_raw + 0.01f;
      ob[x] = (sg - y_raw) + 0.55f;
    }
  }
}

void linear_rgb_to_dklnits(const Image3F& linear_rgb, float sdr_white_nits, float black_nits,
                           core::ColorTransfer transfer, Image3F& out_dkl) {
  const int w = linear_rgb.width();
  const int h = linear_rgb.height();
  out_dkl.allocate(w, h);

  const bool is_hdr = (transfer == core::ColorTransfer::PQ_HDR10 || transfer == core::ColorTransfer::HLG);
  const float scale = is_hdr ? 100.0f : (sdr_white_nits - black_nits);
  const __m256 v_scale = _mm256_set1_ps(scale);
  const __m256 v_black = _mm256_set1_ps(black_nits);
  const __m256 v_rg_m = _mm256_set1_ps(2.2531f);  // D65 white-balanced L - (L_w/M_w)*M = 0 on gray

  // Rec.709 linear -> CIE 2006 LMS (D65 white normalized to L+M = Y nits, S = Y nits)
  const __m256 lr = _mm256_set1_ps(0.2072f), lg = _mm256_set1_ps(0.4596f), lb = _mm256_set1_ps(0.0258f);
  const __m256 mr = _mm256_set1_ps(0.0566f), mg = _mm256_set1_ps(0.2279f), mb = _mm256_set1_ps(0.0229f);
  const __m256 sr = _mm256_set1_ps(0.0088f), sg = _mm256_set1_ps(0.0684f), sb = _mm256_set1_ps(0.9228f);

  for (int y = 0; y < h; ++y) {
    const float* r = linear_rgb.row(0, y);
    const float* g = linear_rgb.row(1, y);
    const float* b = linear_rgb.row(2, y);
    float* oa = out_dkl.row(0, y);
    float* org = out_dkl.row(1, y);
    float* oyb = out_dkl.row(2, y);

    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 rn = _mm256_fmadd_ps(_mm256_load_ps(r + x), v_scale, v_black);
      const __m256 gn = _mm256_fmadd_ps(_mm256_load_ps(g + x), v_scale, v_black);
      const __m256 bn = _mm256_fmadd_ps(_mm256_load_ps(b + x), v_scale, v_black);
      const __m256 L = _mm256_fmadd_ps(lr, rn, _mm256_fmadd_ps(lg, gn, _mm256_mul_ps(lb, bn)));
      const __m256 M = _mm256_fmadd_ps(mr, rn, _mm256_fmadd_ps(mg, gn, _mm256_mul_ps(mb, bn)));
      const __m256 S = _mm256_fmadd_ps(sr, rn, _mm256_fmadd_ps(sg, gn, _mm256_mul_ps(sb, bn)));
      const __m256 ach = _mm256_add_ps(L, M);
      _mm256_store_ps(oa + x, ach);
      _mm256_store_ps(org + x, _mm256_fnmadd_ps(v_rg_m, M, L));
      _mm256_store_ps(oyb + x, _mm256_sub_ps(S, ach));
    }
    for (; x < w; ++x) {
      const float rn = r[x] * scale + black_nits;
      const float gn = g[x] * scale + black_nits;
      const float bn = b[x] * scale + black_nits;
      const float L = 0.2072f * rn + 0.4596f * gn + 0.0258f * bn;
      const float M = 0.0566f * rn + 0.2279f * gn + 0.0229f * bn;
      const float S = 0.0088f * rn + 0.0684f * gn + 0.9228f * bn;
      oa[x] = L + M;
      org[x] = L - 2.2531f * M;
      oyb[x] = S - (L + M);
    }
  }
}

}  // namespace fidelis::color
