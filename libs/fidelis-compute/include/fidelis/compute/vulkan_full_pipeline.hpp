#pragma once

#include "fidelis/core/thread_pool.hpp"
#include "fidelis/core/types.hpp"
#include "fidelis/metrics/banding.hpp"
#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis/metrics/grain_texture.hpp"
#include "fidelis/metrics/ssimulacra2.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fidelis::compute {

enum class GpuEvalStatus : uint8_t {
  Ok = 0,
  OutOfVram = 1,
  DeviceLost = 2,
  FatalError = 3
};

[[nodiscard]] bool is_software_vulkan_adapter_name(std::string_view device_name) noexcept;

struct FullGpuFrameResult {
  metrics::Ssimulacra2Result s2;
  metrics::GrainFrameResult gr;
  metrics::ButteraugliResult bu;
  metrics::CvvdpFrameResult cv;
  metrics::BandingFrameResult band;
};

class VulkanFullPipeline {
 public:
  static std::unique_ptr<VulkanFullPipeline> try_create(bool allow_software = false);
  ~VulkanFullPipeline();

  VulkanFullPipeline(const VulkanFullPipeline&) = delete;
  VulkanFullPipeline& operator=(const VulkanFullPipeline&) = delete;

  [[nodiscard]] bool is_available() const noexcept;
  [[nodiscard]] std::string device_name() const;
  [[nodiscard]] bool uses_dedicated_async_queue() const noexcept;
  [[nodiscard]] int max_batch_frames(int width, int height) const noexcept;
  [[nodiscard]] GpuEvalStatus last_error_status() const noexcept;
  [[nodiscard]] std::string last_error_message() const;

  void set_vram_budget_override_for_test(uint64_t max_device_local_bytes) noexcept;
  [[nodiscard]] int reserve_for_stream(int width, int height, int desired_batch,
                                       int num_encodes, size_t max_raw_bytes);

  void reset_temporal_state() noexcept;

  [[nodiscard]] bool evaluate_batch(
      int count,
      int total_prev,
      int frame_stride,
      const core::CropRect& src_crop,
      const std::vector<core::PlanarFrame>& raw_src_frames,
      const core::VideoMetadata& src_meta,
      const std::vector<std::vector<core::PlanarFrame>>& raw_enc_frames,
      const std::vector<core::VideoMetadata>& enc_metas,
      const metrics::CvvdpConfig& cvvdp_cfg,
      core::ThreadPool& pool,
      std::vector<metrics::GrainRegime>& out_source_regimes,
      std::vector<std::vector<FullGpuFrameResult>>& out_results);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanFullPipeline(std::unique_ptr<Impl> impl);
};

}  // namespace fidelis::compute
