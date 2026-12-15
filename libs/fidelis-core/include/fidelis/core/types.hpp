#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

namespace fidelis::core {

enum class PixelFormat : uint8_t { YUV420, YUV422, YUV444, Gray, PlanarRGB };
enum class SampleType : uint8_t { UInt8, UInt16, Float32 };

enum class ColorMatrix : uint8_t {
  Unspecified,
  BT709,
  BT601,
  BT2020_NCL,
  IdentityRGB
};

enum class ColorTransfer : uint8_t {
  Unspecified,
  BT709,
  SRGB,
  Linear,
  PQ_HDR10,
  HLG
};

enum class ColorPrimaries : uint8_t { Unspecified, BT709, BT601, BT2020 };
enum class ColorRange : uint8_t { Limited, Full };

struct CropRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const CropRect&) const = default;
  [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
};

struct VideoMetadata {
  int width = 0;
  int height = 0;
  uint32_t fps_num = 24000;
  uint32_t fps_den = 1001;
  int num_frames = 0;
  PixelFormat format = PixelFormat::YUV420;
  SampleType sample_type = SampleType::UInt8;
  int bit_depth = 8;
  ColorMatrix matrix = ColorMatrix::Unspecified;
  ColorTransfer transfer = ColorTransfer::Unspecified;
  ColorPrimaries primaries = ColorPrimaries::Unspecified;
  ColorRange range = ColorRange::Limited;

  [[nodiscard]] double fps() const noexcept {
    return fps_den > 0 ? static_cast<double>(fps_num) / fps_den : 24.0;
  }
  [[nodiscard]] int subsampling_x() const noexcept {
    return (format == PixelFormat::YUV420 || format == PixelFormat::YUV422) ? 1 : 0;
  }
  [[nodiscard]] int subsampling_y() const noexcept {
    return format == PixelFormat::YUV420 ? 1 : 0;
  }
  [[nodiscard]] int num_planes() const noexcept {
    return format == PixelFormat::Gray ? 1 : 3;
  }
  [[nodiscard]] int bytes_per_sample() const noexcept {
    switch (sample_type) {
      case SampleType::UInt8: return 1;
      case SampleType::UInt16: return 2;
      case SampleType::Float32: return 4;
    }
    return 1;
  }
};

constexpr size_t kSimdAlignment = 64;

[[nodiscard]] void* aligned_alloc_bytes(size_t bytes);
void aligned_free_bytes(void* ptr) noexcept;

class PlanarFrame {
 public:
  PlanarFrame() = default;
  ~PlanarFrame();

  PlanarFrame(const PlanarFrame&) = delete;
  PlanarFrame& operator=(const PlanarFrame&) = delete;
  PlanarFrame(PlanarFrame&& other) noexcept;
  PlanarFrame& operator=(PlanarFrame&& other) noexcept;

  void allocate(int width, int height, PixelFormat fmt, SampleType sample_type, int bit_depth);
  void reset() noexcept;

  [[nodiscard]] std::expected<PlanarFrame, std::string> cropped_view(CropRect rect) const;

  [[nodiscard]] int width() const noexcept { return width_; }
  [[nodiscard]] int height() const noexcept { return height_; }
  [[nodiscard]] PixelFormat format() const noexcept { return format_; }
  [[nodiscard]] SampleType sample_type() const noexcept { return sample_type_; }
  [[nodiscard]] int bit_depth() const noexcept { return bit_depth_; }
  [[nodiscard]] int num_planes() const noexcept { return format_ == PixelFormat::Gray ? 1 : 3; }
  [[nodiscard]] bool is_owning() const noexcept { return owning_; }

  [[nodiscard]] int plane_width(int p) const noexcept { return plane_w_[p]; }
  [[nodiscard]] int plane_height(int p) const noexcept { return plane_h_[p]; }
  [[nodiscard]] size_t stride(int p) const noexcept { return stride_[p]; }
  [[nodiscard]] uint8_t* data(int p) noexcept { return planes_[p]; }
  [[nodiscard]] const uint8_t* data(int p) const noexcept { return planes_[p]; }

 private:
  int width_ = 0;
  int height_ = 0;
  PixelFormat format_ = PixelFormat::YUV420;
  SampleType sample_type_ = SampleType::UInt8;
  int bit_depth_ = 8;
  bool owning_ = false;
  std::array<uint8_t*, 3> planes_{nullptr, nullptr, nullptr};
  std::array<size_t, 3> stride_{0, 0, 0};
  std::array<int, 3> plane_w_{0, 0, 0};
  std::array<int, 3> plane_h_{0, 0, 0};
};

}  // namespace fidelis::core
