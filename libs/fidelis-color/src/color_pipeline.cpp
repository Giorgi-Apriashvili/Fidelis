#include "fidelis/color/color_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <immintrin.h>

namespace fidelis::color {

Image3F::~Image3F() { reset(); }

Image3F::Image3F(Image3F&& o) noexcept
    : width_(o.width_), height_(o.height_), stride_(o.stride_), cap_bytes_(o.cap_bytes_), ch_(o.ch_) {
  o.ch_ = {nullptr, nullptr, nullptr};
  o.width_ = o.height_ = 0;
  o.stride_ = 0;
  o.cap_bytes_ = 0;
}

Image3F& Image3F::operator=(Image3F&& o) noexcept {
  if (this != &o) {
    reset();
    width_ = o.width_;
    height_ = o.height_;
    stride_ = o.stride_;
    cap_bytes_ = o.cap_bytes_;
    ch_ = o.ch_;
    o.ch_ = {nullptr, nullptr, nullptr};
    o.width_ = o.height_ = 0;
    o.stride_ = 0;
    o.cap_bytes_ = 0;
  }
  return *this;
}

void Image3F::reset() noexcept {
  for (auto* p : ch_) core::aligned_free_bytes(p);
  ch_ = {nullptr, nullptr, nullptr};
  width_ = height_ = 0;
  stride_ = 0;
  cap_bytes_ = 0;
}

void Image3F::allocate(int width, int height) {
  const size_t new_stride = (static_cast<size_t>(width) + 15u) & ~size_t{15u};
  const size_t bytes = new_stride * static_cast<size_t>(height) * sizeof(float);
  const size_t tail_bytes = (new_stride - static_cast<size_t>(width)) * sizeof(float);
  if (ch_[0] != nullptr && bytes <= cap_bytes_) {
    if (width_ == width && height_ == height) return;
    width_ = width;
    height_ = height;
    stride_ = new_stride;
    if (tail_bytes > 0) {
      for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < height; ++y) {
          std::memset(ch_[c] + static_cast<size_t>(y) * stride_ + width, 0, tail_bytes);
        }
      }
    }
    return;
  }
  reset();
  width_ = width;
  height_ = height;
  stride_ = new_stride;
  cap_bytes_ = bytes;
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

constexpr int kLutN = 4096;

const float* get_eotf_lut(core::ColorTransfer tf) noexcept {
  auto build = [](float (*fn)(float) noexcept) {
    std::array<float, kLutN + 2> t{};
    for (int i = 0; i <= kLutN; ++i) t[i] = fn(static_cast<float>(i) / kLutN);
    t[kLutN + 1] = t[kLutN];
    return t;
  };
  static const auto kBt1886 = build(eotf_bt1886);
  static const auto kSrgb = build(eotf_srgb);
  static const auto kPq = build(eotf_pq_st2084);
  static const auto kHlg = build(eotf_hlg);
  switch (tf) {
    case core::ColorTransfer::Linear: return nullptr;
    case core::ColorTransfer::SRGB: return kSrgb.data();
    case core::ColorTransfer::PQ_HDR10: return kPq.data();
    case core::ColorTransfer::HLG: return kHlg.data();
    case core::ColorTransfer::BT709:
    case core::ColorTransfer::Unspecified:
    default: return kBt1886.data();
  }
}

inline float eval_eotf_lut(const float* lut, float v) noexcept {
  if (!lut) return std::max(v, 0.0f);
  const float pos = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(kLutN);
  const int idx = static_cast<int>(pos);
  const float frac = pos - static_cast<float>(idx);
  return lut[idx] + frac * (lut[idx + 1] - lut[idx]);
}

inline __m256 eval_eotf_lut_ps(const float* lut, __m256 v) noexcept {
  const __m256 vzero = _mm256_setzero_ps();
  if (!lut) return _mm256_max_ps(v, vzero);
  const __m256 vc = _mm256_min_ps(_mm256_max_ps(v, vzero), _mm256_set1_ps(1.0f));
  const __m256 pos = _mm256_mul_ps(vc, _mm256_set1_ps(static_cast<float>(kLutN)));
  const __m256i idx = _mm256_cvttps_epi32(pos);
  const __m256 frac = _mm256_sub_ps(pos, _mm256_cvtepi32_ps(idx));
  const __m256 y0 = _mm256_i32gather_ps(lut, idx, 4);
  const __m256 y1 = _mm256_i32gather_ps(lut + 1, idx, 4);
  return _mm256_fmadd_ps(frac, _mm256_sub_ps(y1, y0), y0);
}

inline __m256 load_4_to_8_chroma_u8(const uint8_t* p, int cx) noexcept {
  const __m128i raw0 = _mm_cvtsi32_si128(*reinterpret_cast<const int*>(p + cx));
  const __m128i raw1 = _mm_cvtsi32_si128(*reinterpret_cast<const int*>(p + cx + 1));
  const __m128 c0 = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(raw0));
  const __m128 c1 = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(raw1));
  const __m128 mid = _mm_mul_ps(_mm_set1_ps(0.5f), _mm_add_ps(c0, c1));
  const __m128 lo = _mm_unpacklo_ps(c0, mid);  // [c0, (c0+c1)/2, c1, (c1+c2)/2]
  const __m128 hi = _mm_unpackhi_ps(c0, mid);  // [c2, (c2+c3)/2, c3, (c3+c4)/2]
  return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
}

inline __m256 load_4_to_8_chroma_u16(const uint8_t* p, int cx) noexcept {
  const auto* u16 = reinterpret_cast<const uint16_t*>(p) + cx;
  const __m128i raw0 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(u16));
  const __m128i raw1 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(u16 + 1));
  const __m128 c0 = _mm_cvtepi32_ps(_mm_cvtepu16_epi32(raw0));
  const __m128 c1 = _mm_cvtepi32_ps(_mm_cvtepu16_epi32(raw1));
  const __m128 mid = _mm_mul_ps(_mm_set1_ps(0.5f), _mm_add_ps(c0, c1));
  const __m128 lo = _mm_unpacklo_ps(c0, mid);
  const __m128 hi = _mm_unpackhi_ps(c0, mid);
  return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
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
  const float* lut = get_eotf_lut(tf);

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
        dst_r[x] = eval_eotf_lut(lut, r);
        dst_g[x] = eval_eotf_lut(lut, g);
        dst_b[x] = eval_eotf_lut(lut, b);
      }
    }
    return;
  }

  const MatrixCoeffs mat = resolve_matrix(meta.matrix, h);
  const int cw = src.plane_width(1);
  const int ch = src.plane_height(1);
  const bool sub_x = (fmt == core::PixelFormat::YUV420 || fmt == core::PixelFormat::YUV422);
  const bool sub_y = (fmt == core::PixelFormat::YUV420);

  const __m256 vy_off = _mm256_set1_ps(y_off), vy_sc = _mm256_set1_ps(y_scale);
  const __m256 vc_off = _mm256_set1_ps(c_off), vc_sc = _mm256_set1_ps(c_scale);
  const __m256 vrv = _mm256_set1_ps(mat.rv), vgu = _mm256_set1_ps(mat.gu);
  const __m256 vgv = _mm256_set1_ps(mat.gv), vbu = _mm256_set1_ps(mat.bu);
  const __m256 vzero = _mm256_setzero_ps(), vone = _mm256_set1_ps(1.0f);

  for (int y = 0; y < h; ++y) {
    const uint8_t* y_row = src.data(0) + static_cast<size_t>(y) * src.stride(0);
    int cy0 = sub_y ? (y >> 1) : y;
    int cy1 = cy0;
    float wy = 0.0f;
    if (sub_y) {
      cy1 = ((y & 1) == 0) ? std::max(cy0 - 1, 0) : std::min(cy0 + 1, ch - 1);
      wy = 0.25f;
    }
    const uint8_t* u0 = src.data(1) + static_cast<size_t>(cy0) * src.stride(1);
    const uint8_t* u1 = src.data(1) + static_cast<size_t>(cy1) * src.stride(1);
    const uint8_t* v0 = src.data(2) + static_cast<size_t>(cy0) * src.stride(2);
    const uint8_t* v1 = src.data(2) + static_cast<size_t>(cy1) * src.stride(2);

    float* dst_r = out_rgb.row(0, y);
    float* dst_g = out_rgb.row(1, y);
    float* dst_b = out_rgb.row(2, y);

    int x = 0;
    if (sub_x && (st == core::SampleType::UInt8 || st == core::SampleType::UInt16)) {
      const __m256 vwy = _mm256_set1_ps(wy);
      const __m256 v1wy = _mm256_set1_ps(1.0f - wy);
      const int avx_end = std::min(w - 7, (cw - 4) * 2);
      for (; x < avx_end; x += 8) {
        const int cx = x >> 1;
        __m256 vy, ua, ub, va, vb;
        if (st == core::SampleType::UInt8) {
          vy = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(y_row + x))));
          ua = load_4_to_8_chroma_u8(u0, cx); ub = load_4_to_8_chroma_u8(u1, cx);
          va = load_4_to_8_chroma_u8(v0, cx); vb = load_4_to_8_chroma_u8(v1, cx);
        } else {
          const auto* y16 = reinterpret_cast<const uint16_t*>(y_row) + x;
          vy = _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(y16))));
          ua = load_4_to_8_chroma_u16(u0, cx); ub = load_4_to_8_chroma_u16(u1, cx);
          va = load_4_to_8_chroma_u16(v0, cx); vb = load_4_to_8_chroma_u16(v1, cx);
        }
        const __m256 yf = _mm256_mul_ps(_mm256_sub_ps(vy, vy_off), vy_sc);
        const __m256 uf = _mm256_mul_ps(_mm256_sub_ps(_mm256_fmadd_ps(vwy, ub, _mm256_mul_ps(v1wy, ua)), vc_off), vc_sc);
        const __m256 vf = _mm256_mul_ps(_mm256_sub_ps(_mm256_fmadd_ps(vwy, vb, _mm256_mul_ps(v1wy, va)), vc_off), vc_sc);
        const __m256 vr = _mm256_min_ps(_mm256_max_ps(_mm256_fmadd_ps(vrv, vf, yf), vzero), vone);
        const __m256 vg = _mm256_min_ps(_mm256_max_ps(_mm256_fmadd_ps(vgv, vf, _mm256_fmadd_ps(vgu, uf, yf)), vzero), vone);
        const __m256 vb_c = _mm256_min_ps(_mm256_max_ps(_mm256_fmadd_ps(vbu, uf, yf), vzero), vone);
        _mm256_store_ps(dst_r + x, eval_eotf_lut_ps(lut, vr));
        _mm256_store_ps(dst_g + x, eval_eotf_lut_ps(lut, vg));
        _mm256_store_ps(dst_b + x, eval_eotf_lut_ps(lut, vb_c));
      }
    }

    for (; x < w; ++x) {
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
      dst_r[x] = eval_eotf_lut(lut, r);
      dst_g[x] = eval_eotf_lut(lut, g);
      dst_b[x] = eval_eotf_lut(lut, b);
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
  const __m256 v_cbias = _mm256_set1_ps(kCbrtBias);
  const __m256 v_min = _mm256_set1_ps(1e-7f);
  const __m256 v_half = _mm256_set1_ps(0.5f);
  const __m256 v_14 = _mm256_set1_ps(14.0f);
  const __m256 v_042 = _mm256_set1_ps(0.42f);
  const __m256 v_001 = _mm256_set1_ps(0.01f);
  const __m256 v_055 = _mm256_set1_ps(0.55f);
  const __m256 v_l0 = _mm256_set1_ps(0.30f), v_l1 = _mm256_set1_ps(0.622f), v_l2 = _mm256_set1_ps(0.078f);
  const __m256 v_m0 = _mm256_set1_ps(0.23f), v_m1 = _mm256_set1_ps(0.692f);
  const __m256 v_s0 = _mm256_set1_ps(0.24342268924547819f), v_s1 = _mm256_set1_ps(0.20476744424496821f);
  const __m256 v_s2 = _mm256_set1_ps(0.55180986650955360f);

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
      const __m256 vl = _mm256_max_ps(v_min, _mm256_fmadd_ps(v_l0, vr, _mm256_fmadd_ps(v_l1, vg, _mm256_fmadd_ps(v_l2, vb, v_bias))));
      const __m256 vm = _mm256_max_ps(v_min, _mm256_fmadd_ps(v_m0, vr, _mm256_fmadd_ps(v_m1, vg, _mm256_fmadd_ps(v_l2, vb, v_bias))));
      const __m256 vs = _mm256_max_ps(v_min, _mm256_fmadd_ps(v_s0, vr, _mm256_fmadd_ps(v_s1, vg, _mm256_fmadd_ps(v_s2, vb, v_bias))));
      const __m256 lg = _mm256_sub_ps(fast_cbrt_ps(vl), v_cbias);
      const __m256 mg = _mm256_sub_ps(fast_cbrt_ps(vm), v_cbias);
      const __m256 sg = _mm256_sub_ps(fast_cbrt_ps(vs), v_cbias);
      const __m256 x_raw = _mm256_mul_ps(v_half, _mm256_sub_ps(lg, mg));
      const __m256 y_raw = _mm256_mul_ps(v_half, _mm256_add_ps(lg, mg));
      _mm256_store_ps(ox + x, _mm256_fmadd_ps(x_raw, v_14, v_042));
      _mm256_store_ps(oy + x, _mm256_add_ps(y_raw, v_001));
      _mm256_store_ps(ob + x, _mm256_add_ps(_mm256_sub_ps(sg, y_raw), v_055));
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
