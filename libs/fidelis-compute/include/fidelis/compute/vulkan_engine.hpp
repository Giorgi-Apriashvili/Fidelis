#pragma once

#include "fidelis/color/color_pipeline.hpp"

#include <memory>
#include <optional>
#include <string>

namespace fidelis::compute {

struct GpuFrameMetrics {
  double xyb_l1_mean = 0.0;
  double xyb_l4_norm = 0.0;
  double peak_tile_rms = 0.0;
  double y_var_retention = 1.0;
};

class VulkanComputeEngine {
 public:
  static std::unique_ptr<VulkanComputeEngine> try_create();
  ~VulkanComputeEngine();

  VulkanComputeEngine(const VulkanComputeEngine&) = delete;
  VulkanComputeEngine& operator=(const VulkanComputeEngine&) = delete;

  [[nodiscard]] bool is_available() const noexcept;
  [[nodiscard]] std::string device_name() const;

  [[nodiscard]] bool linear_rgb_to_xyb_gpu(const color::Image3F& rgb, color::Image3F& out_xyb);
  [[nodiscard]] bool upload_source_linear_rgb(const color::Image3F& src_rgb);
  [[nodiscard]] std::optional<GpuFrameMetrics> evaluate_encode_against_resident_source(
      const color::Image3F& enc_rgb);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanComputeEngine(std::unique_ptr<Impl> impl);
};

}  // namespace fidelis::compute
