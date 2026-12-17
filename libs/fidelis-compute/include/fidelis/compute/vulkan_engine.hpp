#pragma once

#include "fidelis/color/color_pipeline.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fidelis::compute {

struct GpuFrameMetrics {
  double xyb_l1_mean = 0.0;
  double xyb_l4_norm = 0.0;
  double peak_tile_rms = 0.0;
  double y_var_retention = 1.0;
  double butter_norm3 = 0.0;
  double butter_peak_local = 0.0;
  double ssimu2_score = 100.0;
  double ssimu2_ssim_loss = 0.0;
  double ssimu2_ringing = 0.0;
  double ssimu2_smoothing = 0.0;
};

class VulkanComputeEngine {
 public:
  static std::unique_ptr<VulkanComputeEngine> try_create(bool allow_software = false);
  ~VulkanComputeEngine();

  VulkanComputeEngine(const VulkanComputeEngine&) = delete;
  VulkanComputeEngine& operator=(const VulkanComputeEngine&) = delete;

  [[nodiscard]] bool is_available() const noexcept;
  [[nodiscard]] std::string device_name() const;
  [[nodiscard]] bool uses_dedicated_async_queue() const noexcept;

  [[nodiscard]] bool linear_rgb_to_xyb_gpu(const color::Image3F& rgb, color::Image3F& out_xyb);
  [[nodiscard]] bool upload_source_linear_rgb(const color::Image3F& src_rgb);
  [[nodiscard]] std::optional<GpuFrameMetrics> evaluate_encode_against_resident_source(
      const color::Image3F& enc_rgb);

  // Batched async DEVICE_LOCAL GPU dispatch overlapped with CPU worker threads.
  static void pack_linear_rgb(const color::Image3F& img, float* dst) noexcept;
  [[nodiscard]] bool begin_batch_staging(int num_pairs, int width, int height);
  [[nodiscard]] float* batch_src_staging_ptr(int pair_idx) noexcept;
  [[nodiscard]] float* batch_enc_staging_ptr(int pair_idx) noexcept;
  [[nodiscard]] bool submit_staged_batch_async(int num_pairs, int width, int height);
  [[nodiscard]] bool dispatch_batch_async(
      int num_pairs, int width, int height,
      const std::function<void(int pair_idx, float* src_rgb_dst, float* enc_rgb_dst)>& packer);
  [[nodiscard]] std::vector<GpuFrameMetrics> collect_batch_results();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanComputeEngine(std::unique_ptr<Impl> impl);
};

}  // namespace fidelis::compute
