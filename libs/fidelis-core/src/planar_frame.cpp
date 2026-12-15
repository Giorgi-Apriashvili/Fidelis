#include "fidelis/core/types.hpp"

#include <cstdlib>
#include <cstring>
#include <format>
#include <utility>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace fidelis::core {

void* aligned_alloc_bytes(size_t bytes) {
  if (bytes == 0) return nullptr;
  const size_t padded = (bytes + kSimdAlignment - 1) & ~(kSimdAlignment - 1);
#ifdef _WIN32
  return _aligned_malloc(padded, kSimdAlignment);
#else
  return std::aligned_alloc(kSimdAlignment, padded);
#endif
}

void aligned_free_bytes(void* ptr) noexcept {
  if (!ptr) return;
#ifdef _WIN32
  _aligned_free(ptr);
#else
  std::free(ptr);
#endif
}

PlanarFrame::~PlanarFrame() { reset(); }

PlanarFrame::PlanarFrame(PlanarFrame&& other) noexcept
    : width_(other.width_),
      height_(other.height_),
      format_(other.format_),
      sample_type_(other.sample_type_),
      bit_depth_(other.bit_depth_),
      owning_(other.owning_),
      planes_(other.planes_),
      stride_(other.stride_),
      plane_w_(other.plane_w_),
      plane_h_(other.plane_h_) {
  other.owning_ = false;
  other.planes_ = {nullptr, nullptr, nullptr};
  other.width_ = other.height_ = 0;
}

PlanarFrame& PlanarFrame::operator=(PlanarFrame&& other) noexcept {
  if (this != &other) {
    reset();
    width_ = other.width_;
    height_ = other.height_;
    format_ = other.format_;
    sample_type_ = other.sample_type_;
    bit_depth_ = other.bit_depth_;
    owning_ = other.owning_;
    planes_ = other.planes_;
    stride_ = other.stride_;
    plane_w_ = other.plane_w_;
    plane_h_ = other.plane_h_;
    other.owning_ = false;
    other.planes_ = {nullptr, nullptr, nullptr};
    other.width_ = other.height_ = 0;
  }
  return *this;
}

void PlanarFrame::reset() noexcept {
  if (owning_) {
    for (auto* p : planes_) aligned_free_bytes(p);
  }
  planes_ = {nullptr, nullptr, nullptr};
  stride_ = {0, 0, 0};
  plane_w_ = {0, 0, 0};
  plane_h_ = {0, 0, 0};
  width_ = height_ = 0;
  owning_ = false;
}

void PlanarFrame::allocate(int width, int height, PixelFormat fmt, SampleType st, int bit_depth) {
  if (owning_ && width_ == width && height_ == height && format_ == fmt &&
      sample_type_ == st && bit_depth_ == bit_depth) {
    return;
  }
  reset();
  width_ = width;
  height_ = height;
  format_ = fmt;
  sample_type_ = st;
  bit_depth_ = bit_depth;
  owning_ = true;

  const int sub_x = (fmt == PixelFormat::YUV420 || fmt == PixelFormat::YUV422) ? 1 : 0;
  const int sub_y = (fmt == PixelFormat::YUV420) ? 1 : 0;
  const size_t bps = (st == SampleType::UInt8) ? 1 : (st == SampleType::UInt16 ? 2 : 4);
  const int nplanes = num_planes();

  for (int p = 0; p < nplanes; ++p) {
    plane_w_[p] = (p == 0) ? width : (width + (1 << sub_x) - 1) >> sub_x;
    plane_h_[p] = (p == 0) ? height : (height + (1 << sub_y) - 1) >> sub_y;
    const size_t raw_row = static_cast<size_t>(plane_w_[p]) * bps;
    stride_[p] = (raw_row + kSimdAlignment - 1) & ~(kSimdAlignment - 1);
    const size_t total = stride_[p] * static_cast<size_t>(plane_h_[p]);
    planes_[p] = static_cast<uint8_t*>(aligned_alloc_bytes(total));
    const size_t pad = stride_[p] - raw_row;
    if (pad > 0) {
      for (int y = 0; y < plane_h_[p]; ++y) {
        std::memset(planes_[p] + static_cast<size_t>(y) * stride_[p] + raw_row, 0, pad);
      }
    }
  }
}

std::expected<PlanarFrame, std::string> PlanarFrame::cropped_view(CropRect r) const {
  if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 ||
      r.x + r.width > width_ || r.y + r.height > height_) {
    return std::unexpected(std::format("Invalid crop ({},{},{}x{}) for {}x{} frame",
                                       r.x, r.y, r.width, r.height, width_, height_));
  }
  const int sub_x = (format_ == PixelFormat::YUV420 || format_ == PixelFormat::YUV422) ? 1 : 0;
  const int sub_y = (format_ == PixelFormat::YUV420) ? 1 : 0;
  if ((sub_x && ((r.x & 1) || (r.width & 1))) || (sub_y && ((r.y & 1) || (r.height & 1)))) {
    return std::unexpected("Crop coordinates must be even-aligned for subsampled YUV formats");
  }
  PlanarFrame view;
  view.width_ = r.width;
  view.height_ = r.height;
  view.format_ = format_;
  view.sample_type_ = sample_type_;
  view.bit_depth_ = bit_depth_;
  view.owning_ = false;
  const size_t bps = (sample_type_ == SampleType::UInt8) ? 1 : (sample_type_ == SampleType::UInt16 ? 2 : 4);
  for (int p = 0; p < num_planes(); ++p) {
    const int sx = (p == 0) ? 0 : sub_x;
    const int sy = (p == 0) ? 0 : sub_y;
    view.plane_w_[p] = r.width >> sx;
    view.plane_h_[p] = r.height >> sy;
    view.stride_[p] = stride_[p];
    view.planes_[p] = planes_[p] + static_cast<size_t>(r.y >> sy) * stride_[p] +
                      static_cast<size_t>(r.x >> sx) * bps;
  }
  return view;
}

}  // namespace fidelis::core
