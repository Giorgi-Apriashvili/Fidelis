#pragma once

#include "fidelis/compute/vulkan_full_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/core/types.hpp"
#include "fidelis/metrics/dirty_lines.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fidelis::compute {

class VulkanDirtyLinesPipeline {
 public:
  static std::unique_ptr<VulkanDirtyLinesPipeline> try_create(bool allow_software = false);
  ~VulkanDirtyLinesPipeline();

  VulkanDirtyLinesPipeline(const VulkanDirtyLinesPipeline&) = delete;
  VulkanDirtyLinesPipeline& operator=(const VulkanDirtyLinesPipeline&) = delete;

  [[nodiscard]] bool is_available() const noexcept;
  [[nodiscard]] std::string device_name() const;
  [[nodiscard]] bool uses_dedicated_async_queue() const noexcept;
  [[nodiscard]] int max_batch_frames(int width, int height) const noexcept;
  [[nodiscard]] GpuEvalStatus last_error_status() const noexcept;
  [[nodiscard]] std::string last_error_message() const;

  void set_vram_budget_override_for_test(uint64_t max_device_local_bytes) noexcept;
  [[nodiscard]] int reserve_for_stream(int width, int height, int desired_batch,
                                       size_t max_raw_bytes);

  [[nodiscard]] bool evaluate_batch(
      int count,
      const std::vector<core::PlanarFrame>& raw_frames,
      const core::VideoMetadata& meta,
      const metrics::DirtyLinesConfig& cfg,
      core::ThreadPool& pool,
      std::vector<metrics::DirtyFrameRaw>& out_raw);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanDirtyLinesPipeline(std::unique_ptr<Impl> impl);
};

}  // namespace fidelis::compute
