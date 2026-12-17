#pragma once

#include "fidelis/compute/vulkan_full_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/core/types.hpp"
#include "fidelis/metrics/banding.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fidelis::compute {

class VulkanBandingPipeline {
 public:
  static std::unique_ptr<VulkanBandingPipeline> try_create(bool allow_software = false);
  ~VulkanBandingPipeline();

  VulkanBandingPipeline(const VulkanBandingPipeline&) = delete;
  VulkanBandingPipeline& operator=(const VulkanBandingPipeline&) = delete;

  [[nodiscard]] bool is_available() const noexcept;
  [[nodiscard]] std::string device_name() const;
  [[nodiscard]] bool uses_dedicated_async_queue() const noexcept;
  [[nodiscard]] int max_batch_frames(int width, int height) const noexcept;
  [[nodiscard]] GpuEvalStatus last_error_status() const noexcept;
  [[nodiscard]] std::string last_error_message() const;

  void set_vram_budget_override_for_test(uint64_t max_device_local_bytes) noexcept;
  [[nodiscard]] int reserve_for_stream(int width, int height, int desired_batch,
                                       size_t max_raw_bytes);

  void reset_temporal_state() noexcept;

  // Evaluates 1-to-N inputs in DEVICE_LOCAL VRAM.
  // When raw_ref_frames != nullptr (and ref_meta != nullptr), computes differential
  // encoder-introduced banding against the cropped reference frames.
  [[nodiscard]] bool evaluate_batch(
      int count,
      int frame_stride,
      const core::CropRect& ref_crop,
      const std::vector<core::PlanarFrame>* raw_ref_frames,
      const core::VideoMetadata* ref_meta,
      const std::vector<std::vector<core::PlanarFrame>>& raw_input_frames,
      const std::vector<core::VideoMetadata>& input_metas,
      const metrics::BandingConfig& cfg,
      core::ThreadPool& pool,
      std::vector<std::vector<metrics::BandingFrameResult>>& out_results);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanBandingPipeline(std::unique_ptr<Impl> impl);
};

}  // namespace fidelis::compute
