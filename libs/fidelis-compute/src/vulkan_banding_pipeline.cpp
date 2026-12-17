#include "fidelis/compute/vulkan_banding_pipeline.hpp"
#include "vulkan_full_internal.hpp"

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <format>
#include <initializer_list>
#include <stdexcept>
#include <utility>

namespace fidelis::compute {

namespace {

alignas(4) constexpr uint32_t kColorSpv[] = {
#include "color_to_rgb_dkl_spv.inc"
};
alignas(4) constexpr uint32_t kBlurSpv[] = {
#include "blur_1d_spv.inc"
};
alignas(4) constexpr uint32_t kDownSpv[] = {
#include "downsample_2x_spv.inc"
};
alignas(4) constexpr uint32_t kBandJndSpv[] = {
#include "banding_jnd_spv.inc"
};
alignas(4) constexpr uint32_t kBandEvalSpv[] = {
#include "banding_eval_spv.inc"
};

}  // namespace

using namespace vkfull;

struct VulkanBandingPipeline::Impl {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t q_family = 0;
  bool async_compute_queue = false;
  VkDeviceSize min_align = 256;
  VkDeviceSize max_ssbo_range = 0;
  VkDeviceSize vram_budget_override = 0;
  std::string dev_name;
  GpuEvalStatus last_status = GpuEvalStatus::Ok;
  std::string last_error;

  VkCommandPool cmd_pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;

  VkDescriptorSetLayout dsl_dyn2 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf2 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf3 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf7 = VK_NULL_HANDLE;

  VkPipelineLayout pl_color = VK_NULL_HANDLE, pl_blur = VK_NULL_HANDLE, pl_down = VK_NULL_HANDLE;
  VkPipelineLayout pl_bjnd = VK_NULL_HANDLE, pl_beval = VK_NULL_HANDLE;
  VkPipeline pipe_color = VK_NULL_HANDLE, pipe_blur = VK_NULL_HANDLE, pipe_down = VK_NULL_HANDLE;
  VkPipeline pipe_bjnd = VK_NULL_HANDLE, pipe_beval = VK_NULL_HANDLE;

  VkDescriptorPool dpool = VK_NULL_HANDLE;
  VkDescriptorSet ds_color = VK_NULL_HANDLE;
  VkDescriptorSet ds_bjnd = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_raw = VK_NULL_HANDLE, ds_blur_v_s0 = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_ds = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_v_s[3]{};
  VkDescriptorSet ds_down[3]{};
  VkDescriptorSet ds_eval_ref = VK_NULL_HANDLE, ds_eval_in = VK_NULL_HANDLE;

  GpuBuffer stg_raw, stg_ref_tiles, stg_in_tiles;
  GpuBuffer dev_raw, dev_rgb, dev_dkl_dummy;
  GpuBuffer dev_jraw, dev_nits, dev_blur_tmp, dev_ds, dev_s[4];
  GpuBuffer dev_ref_tiles, dev_in_tiles;

  int alloc_w = 0, alloc_h = 0, alloc_cap = 0;
  VkDeviceSize alloc_raw_stride = 0, img_stride = 0, ds_stride = 0, plane_bytes = 0;
  uint32_t img_floats = 0, plane_floats = 0;
  uint32_t tile16_x = 0, tile16_y = 0, ntiles16 = 0;
  int num_scales = 0, sw[4]{}, sh[4]{};

  metrics::BandingTemporalState ref_temp;
  std::vector<metrics::BandingTemporalState> in_temp;

  void destroy_buffers() {
    if (!device) return;
    stg_raw.destroy(device); stg_ref_tiles.destroy(device); stg_in_tiles.destroy(device);
    dev_raw.destroy(device); dev_rgb.destroy(device); dev_dkl_dummy.destroy(device);
    dev_jraw.destroy(device); dev_nits.destroy(device); dev_blur_tmp.destroy(device);
    dev_ds.destroy(device);
    for (int s = 0; s < 4; ++s) dev_s[s].destroy(device);
    dev_ref_tiles.destroy(device); dev_in_tiles.destroy(device);
  }

  ~Impl() {
    if (device) {
      vkDeviceWaitIdle(device);
      destroy_buffers();
      if (dpool) vkDestroyDescriptorPool(device, dpool, nullptr);
      auto dp = [&](VkPipeline& p, VkPipelineLayout& pl) {
        if (p) vkDestroyPipeline(device, p, nullptr);
        if (pl) vkDestroyPipelineLayout(device, pl, nullptr);
      };
      dp(pipe_color, pl_color); dp(pipe_blur, pl_blur); dp(pipe_down, pl_down);
      dp(pipe_bjnd, pl_bjnd); dp(pipe_beval, pl_beval);
      if (dsl_dyn2) vkDestroyDescriptorSetLayout(device, dsl_dyn2, nullptr);
      if (dsl_buf2) vkDestroyDescriptorSetLayout(device, dsl_buf2, nullptr);
      if (dsl_buf3) vkDestroyDescriptorSetLayout(device, dsl_buf3, nullptr);
      if (dsl_buf7) vkDestroyDescriptorSetLayout(device, dsl_buf7, nullptr);
      if (fence) vkDestroyFence(device, fence, nullptr);
      if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
  }

  bool submit_and_wait() {
    vkResetFences(device, 1, &fence);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkResult vr = vkQueueSubmit(queue, 1, &si, fence);
    if (vr != VK_SUCCESS) {
      last_error = format_submit_wait_error(dev_name, vr, last_status);
      return false;
    }
    vr = vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL);
    if (vr != VK_SUCCESS) {
      last_error = format_submit_wait_error(dev_name, vr, last_status);
      return false;
    }
    last_status = GpuEvalStatus::Ok;
    last_error.clear();
    return true;
  }

  void record_blur(VkDescriptorSet ds_h, VkDescriptorSet ds_v, uint32_t w, uint32_t h,
                   float sigma, uint32_t src_off, uint32_t dst_off) {
    const uint32_t gx = (w + 15u) / 16u;
    const uint32_t gy = (h + 15u) / 16u;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    BlurPush ph = make_blur_push(w, h, sigma, 0u);
    ph.src_off = src_off; ph.dst_off = 0u;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_blur);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_blur, 0, 1, &ds_h, 0, nullptr);
    vkCmdPushConstants(cmd, pl_blur, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ph), &ph);
    vkCmdDispatch(cmd, gx, gy, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    BlurPush pv = make_blur_push(w, h, sigma, 1u);
    pv.src_off = 0u; pv.dst_off = dst_off;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_blur, 0, 1, &ds_v, 0, nullptr);
    vkCmdPushConstants(cmd, pl_blur, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pv), &pv);
    vkCmdDispatch(cmd, gx, gy, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
  }

  bool ensure_capacity(int w, int h, int cap, VkDeviceSize raw_stride) {
    const VkDeviceSize aligned_raw = align_up(std::max<VkDeviceSize>(raw_stride, 256), 256);
    if (w == alloc_w && h == alloc_h && cap <= alloc_cap && aligned_raw <= alloc_raw_stride &&
        dev_rgb.buf != VK_NULL_HANDLE) {
      return true;
    }
    vkDeviceWaitIdle(device);
    const int new_cap = (w == alloc_w && h == alloc_h) ? std::max(cap, alloc_cap) : cap;
    const VkDeviceSize new_raw = (w == alloc_w && h == alloc_h) ? std::max(aligned_raw, alloc_raw_stride) : aligned_raw;

    const VkDeviceSize n = static_cast<VkDeviceSize>(w) * h;
    plane_floats = static_cast<uint32_t>(n);
    plane_bytes = n * sizeof(float);
    img_stride = align_up(n * 3 * sizeof(float), min_align);
    img_floats = static_cast<uint32_t>(img_stride / sizeof(float));
    ds_stride = align_up(static_cast<VkDeviceSize>(std::max(1, w / 2)) *
                             std::max(1, h / 2) * 3 * sizeof(float), min_align);
    tile16_x = static_cast<uint32_t>((w + 15) / 16);
    tile16_y = static_cast<uint32_t>((h + 15) / 16);
    ntiles16 = tile16_x * tile16_y;

    num_scales = 1;
    sw[0] = w; sh[0] = h;
    for (int s = 1; s < 4; ++s) {
      const int dw = std::max(1, sw[s - 1] / 2);
      const int dh = std::max(1, sh[s - 1] / 2);
      sw[s] = dw; sh[s] = dh;
      if (dw >= 16 && dh >= 16) num_scales = s + 1;
      else break;
    }
    for (int s = num_scales; s < 4; ++s) { sw[s] = 1; sh[s] = 1; }

    const VkDeviceSize tot_raw = new_raw * new_cap;
    const VkDeviceSize tot_tiles = std::max<VkDeviceSize>(
        256, static_cast<VkDeviceSize>(ntiles16) * new_cap * sizeof(metrics::BandingTileStats));
    const VkBufferUsageFlags stg_u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkBufferUsageFlags dev_u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VramTracker trk{max_ssbo_range, vram_budget_override, 0};
    auto fail_oom = [&]() {
      destroy_buffers();
      alloc_w = alloc_h = alloc_cap = 0;
      alloc_raw_stride = 0;
      last_status = GpuEvalStatus::OutOfVram;
      last_error = std::format(
          "Insufficient GPU VRAM on '{}' for {}x{} (batch={}); retry with --backend cpu",
          dev_name, w, h, new_cap);
      return false;
    };

    if (!create_buffer(phys, device, tot_raw, stg_u, false, stg_raw, &trk) ||
        !create_buffer(phys, device, tot_tiles, stg_u, false, stg_ref_tiles, &trk) ||
        !create_buffer(phys, device, tot_tiles, stg_u, false, stg_in_tiles, &trk) ||
        !create_buffer(phys, device, tot_raw, dev_u, true, dev_raw, &trk) ||
        !create_buffer(phys, device, img_stride * new_cap, dev_u, true, dev_rgb, &trk) ||
        !create_buffer(phys, device, img_stride, dev_u, true, dev_dkl_dummy, &trk) ||
        !create_buffer(phys, device, plane_bytes * 3, dev_u, true, dev_jraw, &trk) ||
        !create_buffer(phys, device, plane_bytes, dev_u, true, dev_nits, &trk) ||
        !create_buffer(phys, device, plane_bytes, dev_u, true, dev_blur_tmp, &trk) ||
        !create_buffer(phys, device, ds_stride, dev_u, true, dev_ds, &trk) ||
        !create_buffer(phys, device, tot_tiles, dev_u, true, dev_ref_tiles, &trk) ||
        !create_buffer(phys, device, tot_tiles, dev_u, true, dev_in_tiles, &trk)) {
      return fail_oom();
    }
    for (int s = 0; s < 4; ++s) {
      VkDeviceSize min_cells = (s == 1)
                                   ? static_cast<VkDeviceSize>(std::max(1, w / 4) * std::max(1, h / 4))
                                   : 0;
      VkDeviceSize floats = std::max(static_cast<VkDeviceSize>(sw[s]) * sh[s] * 3, min_cells);
      const VkDeviceSize sb = std::max<VkDeviceSize>(256, align_up(floats * sizeof(float), min_align));
      if (!create_buffer(phys, device, sb, dev_u, true, dev_s[s], &trk)) return fail_oom();
    }

    auto bind_static = [&](VkDescriptorSet ds, std::initializer_list<VkBuffer> bufs) {
      std::vector<VkDescriptorBufferInfo> infos;
      std::vector<VkWriteDescriptorSet> writes;
      infos.reserve(bufs.size()); writes.reserve(bufs.size());
      for (VkBuffer b : bufs) infos.push_back({b, 0, VK_WHOLE_SIZE});
      for (size_t i = 0; i < infos.size(); ++i) {
        writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                          0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr});
      }
      vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    };
    auto bind_dyn = [&](VkDescriptorSet ds, VkBuffer b0, VkDeviceSize r0, VkBuffer b1, VkDeviceSize r1) {
      VkDescriptorBufferInfo infos[2] = {{b0, 0, r0}, {b1, 0, r1}};
      VkWriteDescriptorSet writes[2] = {
          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 0, 0, 1,
           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &infos[0], nullptr},
          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 1, 0, 1,
           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &infos[1], nullptr}};
      vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    };

    bind_static(ds_color, {dev_raw.buf, dev_rgb.buf, dev_dkl_dummy.buf});
    bind_static(ds_bjnd, {dev_rgb.buf, dev_jraw.buf, dev_nits.buf});
    bind_static(ds_blur_h_raw, {dev_jraw.buf, dev_blur_tmp.buf});
    bind_static(ds_blur_v_s0, {dev_blur_tmp.buf, dev_s[0].buf});
    bind_static(ds_blur_h_ds, {dev_ds.buf, dev_blur_tmp.buf});
    for (int s = 1; s < 4; ++s) {
      bind_static(ds_blur_v_s[s - 1], {dev_blur_tmp.buf, dev_s[s].buf});
      bind_dyn(ds_down[s - 1], dev_s[s - 1].buf, dev_s[s - 1].size, dev_ds.buf, dev_ds.size);
    }
    bind_static(ds_eval_ref, {dev_jraw.buf, dev_nits.buf, dev_s[0].buf, dev_s[1].buf,
                              dev_s[2].buf, dev_s[3].buf, dev_ref_tiles.buf});
    bind_static(ds_eval_in, {dev_jraw.buf, dev_nits.buf, dev_s[0].buf, dev_s[1].buf,
                             dev_s[2].buf, dev_s[3].buf, dev_in_tiles.buf});

    alloc_w = w; alloc_h = h; alloc_cap = new_cap; alloc_raw_stride = new_raw;
    last_status = GpuEvalStatus::Ok;
    last_error.clear();
    return true;
  }

  bool run_stream_batch(int count, const std::vector<ColorPush>& pcs, bool to_ref,
                        float nit_scale, float black_nits) {
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkMemoryBarrier b_t2c{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    VkMemoryBarrier b_c2c{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                          VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    VkMemoryBarrier b_crw{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    VkMemoryBarrier b_c2t{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                          VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};

    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;
    VkBufferCopy cp_raw{0, 0, alloc_raw_stride * count};
    vkCmdCopyBuffer(cmd, stg_raw.buf, dev_raw.buf, 1, &cp_raw);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_t2c, 0, nullptr, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_color);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_color, 0, 1, &ds_color, 0, nullptr);
    for (int b = 0; b < count; ++b) {
      vkCmdPushConstants(cmd, pl_color, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                         sizeof(ColorPush), &pcs[static_cast<size_t>(b)]);
      vkCmdDispatch(cmd, tile16_x, tile16_y, 1);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    for (int b = 0; b < count; ++b) {
      BandJndPush jp{plane_floats, static_cast<uint32_t>(b) * img_floats, 0u, 0u, nit_scale, black_nits};
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_bjnd);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_bjnd, 0, 1, &ds_bjnd, 0, nullptr);
      vkCmdPushConstants(cmd, pl_bjnd, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(jp), &jp);
      vkCmdDispatch(cmd, (plane_floats + 255u) / 256u, 1, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_c2c, 0, nullptr, 0, nullptr);

      BandEvalPush ep{};
      ep.w0 = static_cast<uint32_t>(sw[0]); ep.h0 = static_cast<uint32_t>(sh[0]);
      ep.num_scales = 0u;
      ep.tiles_x = tile16_x;
      ep.tile_out_off = static_cast<uint32_t>(b) * ntiles16 * 8u;
      const uint32_t cx_n = ep.w0 / 4u;
      const uint32_t cy_n = ep.h0 / 4u;
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_beval);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_beval, 0, 1,
                              to_ref ? &ds_eval_ref : &ds_eval_in, 0, nullptr);
      if (cx_n >= 3u && cy_n >= 3u) {
        vkCmdPushConstants(cmd, pl_beval, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ep), &ep);
        vkCmdDispatch(cmd, (cx_n + 15u) / 16u, (cy_n + 15u) / 16u, 1);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &b_c2c, 0, nullptr, 0, nullptr);
      }

      ep.num_scales = 1u;
      vkCmdPushConstants(cmd, pl_beval, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ep), &ep);
      vkCmdDispatch(cmd, tile16_x, tile16_y, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_crw, 0, nullptr, 0, nullptr);
    }

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &b_c2t, 0, nullptr, 0, nullptr);
    VkBufferCopy cp_t{0, 0, static_cast<VkDeviceSize>(ntiles16) * count * sizeof(metrics::BandingTileStats)};
    vkCmdCopyBuffer(cmd, to_ref ? dev_ref_tiles.buf : dev_in_tiles.buf,
                    to_ref ? stg_ref_tiles.buf : stg_in_tiles.buf, 1, &cp_t);
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return false;
    return submit_and_wait();
  }
};

VulkanBandingPipeline::VulkanBandingPipeline(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanBandingPipeline::~VulkanBandingPipeline() = default;
bool VulkanBandingPipeline::is_available() const noexcept { return impl_ && impl_->device != VK_NULL_HANDLE; }
std::string VulkanBandingPipeline::device_name() const { return impl_ ? impl_->dev_name : "None"; }
bool VulkanBandingPipeline::uses_dedicated_async_queue() const noexcept {
  return impl_ && impl_->async_compute_queue;
}
int VulkanBandingPipeline::max_batch_frames(int width, int height) const noexcept {
  const int64_t px = static_cast<int64_t>(width) * height;
  return (px > 2'200'000) ? 4 : 8;
}
void VulkanBandingPipeline::reset_temporal_state() noexcept {
  if (!impl_) return;
  impl_->ref_temp.reset();
  for (auto& s : impl_->in_temp) s.reset();
}
GpuEvalStatus VulkanBandingPipeline::last_error_status() const noexcept {
  return impl_ ? impl_->last_status : GpuEvalStatus::FatalError;
}
std::string VulkanBandingPipeline::last_error_message() const {
  return (impl_ && !impl_->last_error.empty()) ? impl_->last_error
                                               : "Vulkan banding pipeline error";
}
void VulkanBandingPipeline::set_vram_budget_override_for_test(uint64_t max_device_local_bytes) noexcept {
  if (!impl_) return;
  impl_->vram_budget_override = static_cast<VkDeviceSize>(max_device_local_bytes);
  if (impl_->device) {
    vkDeviceWaitIdle(impl_->device);
    impl_->destroy_buffers();
    impl_->alloc_w = impl_->alloc_h = impl_->alloc_cap = 0;
    impl_->alloc_raw_stride = 0;
  }
}
int VulkanBandingPipeline::reserve_for_stream(int width, int height, int desired_batch,
                                              size_t max_raw_bytes) {
  if (!is_available() || width <= 0 || height <= 0) return 0;
  int cap = std::max(1, desired_batch);
  while (cap >= 1) {
    if (impl_->ensure_capacity(width, height, cap, static_cast<VkDeviceSize>(max_raw_bytes))) {
      return cap;
    }
    cap = (cap > 1) ? (cap / 2) : 0;
  }
  return 0;
}

std::unique_ptr<VulkanBandingPipeline> VulkanBandingPipeline::try_create(bool allow_software) {
#ifdef _WIN32
  static const bool kHasVulkanLoader = (LoadLibraryW(L"vulkan-1.dll") != nullptr);
  if (!kHasVulkanLoader) return nullptr;
#endif
  auto im = std::make_unique<Impl>();
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Fidelis"; app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  if (vkCreateInstance(&ici, nullptr, &im->instance) != VK_SUCCESS) return nullptr;

  uint32_t ndev = 0;
  vkEnumeratePhysicalDevices(im->instance, &ndev, nullptr);
  if (ndev == 0) return nullptr;
  std::vector<VkPhysicalDevice> devs(ndev);
  vkEnumeratePhysicalDevices(im->instance, &ndev, devs.data());

  int best_score = -1;
  for (auto pd : devs) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd, &props);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qps(nq);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qps.data());
    for (uint32_t qi = 0; qi < nq; ++qi) {
      const int sc = score_vulkan_queue(props, qps[qi], allow_software);
      if (sc > best_score) {
        best_score = sc; im->phys = pd; im->q_family = qi;
        im->async_compute_queue = (qps[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0;
        im->dev_name = props.deviceName;
        im->min_align = std::max<VkDeviceSize>(props.limits.minStorageBufferOffsetAlignment, 256);
        im->max_ssbo_range = props.limits.maxStorageBufferRange;
      }
    }
  }
  if (!im->phys) return nullptr;

  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = im->q_family; qci.queueCount = 1; qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
  if (vkCreateDevice(im->phys, &dci, nullptr, &im->device) != VK_SUCCESS) return nullptr;
  vkGetDeviceQueue(im->device, im->q_family, 0, &im->queue);

  VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cpci.queueFamilyIndex = im->q_family;
  if (vkCreateCommandPool(im->device, &cpci, nullptr, &im->cmd_pool) != VK_SUCCESS) return nullptr;
  VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = im->cmd_pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(im->device, &cbai, &im->cmd) != VK_SUCCESS) return nullptr;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateFence(im->device, &fci, nullptr, &im->fence) != VK_SUCCESS) return nullptr;

  auto make_dsl = [&](uint32_t nbuf, VkDescriptorType dtype, VkDescriptorSetLayout& dsl) -> bool {
    std::vector<VkDescriptorSetLayoutBinding> b(nbuf);
    for (uint32_t i = 0; i < nbuf; ++i) b[i] = {i, dtype, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.bindingCount = nbuf; dlci.pBindings = b.data();
    return vkCreateDescriptorSetLayout(im->device, &dlci, nullptr, &dsl) == VK_SUCCESS;
  };
  auto make_pipe = [&](const uint32_t* spv, size_t bytes, VkDescriptorSetLayout dsl,
                       uint32_t push_bytes, VkPipelineLayout& pl, VkPipeline& pipe) -> bool {
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1; plci.pSetLayouts = &dsl;
    plci.pushConstantRangeCount = 1; plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(im->device, &plci, nullptr, &pl) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = bytes; smci.pCode = spv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(im->device, &smci, nullptr, &mod) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo pci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                 VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    pci.layout = pl;
    bool ok = (vkCreateComputePipelines(im->device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe) == VK_SUCCESS);
    vkDestroyShaderModule(im->device, mod, nullptr);
    return ok;
  };

  if (!make_dsl(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, im->dsl_dyn2) ||
      !make_dsl(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf2) ||
      !make_dsl(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf3) ||
      !make_dsl(7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf7) ||
      !make_pipe(kColorSpv, sizeof(kColorSpv), im->dsl_buf3, sizeof(ColorPush), im->pl_color, im->pipe_color) ||
      !make_pipe(kBlurSpv, sizeof(kBlurSpv), im->dsl_buf2, sizeof(BlurPush), im->pl_blur, im->pipe_blur) ||
      !make_pipe(kDownSpv, sizeof(kDownSpv), im->dsl_dyn2, 16, im->pl_down, im->pipe_down) ||
      !make_pipe(kBandJndSpv, sizeof(kBandJndSpv), im->dsl_buf3, sizeof(BandJndPush), im->pl_bjnd, im->pipe_bjnd) ||
      !make_pipe(kBandEvalSpv, sizeof(kBandEvalSpv), im->dsl_buf7, sizeof(BandEvalPush), im->pl_beval, im->pipe_beval)) {
    return nullptr;
  }

  VkDescriptorPoolSize ps[2] = {
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 16},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64}};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = 24; dpci.poolSizeCount = 2; dpci.pPoolSizes = ps;
  if (vkCreateDescriptorPool(im->device, &dpci, nullptr, &im->dpool) != VK_SUCCESS) return nullptr;

  VkDescriptorSetLayout layouts[13] = {
      im->dsl_buf3, im->dsl_buf3,
      im->dsl_buf2, im->dsl_buf2, im->dsl_buf2,
      im->dsl_buf2, im->dsl_buf2, im->dsl_buf2,
      im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2,
      im->dsl_buf7, im->dsl_buf7};
  VkDescriptorSet sets[13]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = im->dpool; dsai.descriptorSetCount = 13; dsai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(im->device, &dsai, sets) != VK_SUCCESS) return nullptr;

  im->ds_color = sets[0]; im->ds_bjnd = sets[1];
  im->ds_blur_h_raw = sets[2]; im->ds_blur_v_s0 = sets[3]; im->ds_blur_h_ds = sets[4];
  im->ds_blur_v_s[0] = sets[5]; im->ds_blur_v_s[1] = sets[6]; im->ds_blur_v_s[2] = sets[7];
  im->ds_down[0] = sets[8]; im->ds_down[1] = sets[9]; im->ds_down[2] = sets[10];
  im->ds_eval_ref = sets[11]; im->ds_eval_in = sets[12];

  return std::unique_ptr<VulkanBandingPipeline>(new VulkanBandingPipeline(std::move(im)));
}

bool VulkanBandingPipeline::evaluate_batch(
    int count,
    int frame_stride,
    const core::CropRect& ref_crop,
    const std::vector<core::PlanarFrame>* raw_ref_frames,
    const core::VideoMetadata* ref_meta,
    const std::vector<std::vector<core::PlanarFrame>>& raw_input_frames,
    const std::vector<core::VideoMetadata>& input_metas,
    const metrics::BandingConfig& cfg,
    core::ThreadPool& pool,
    std::vector<std::vector<metrics::BandingFrameResult>>& out_results) {
  const int n_in = static_cast<int>(raw_input_frames.size());
  if (!is_available() || count <= 0 || n_in <= 0) return false;
  const bool has_ref = (raw_ref_frames != nullptr && ref_meta != nullptr);
  const int w = has_ref ? ref_crop.width : raw_input_frames[0][0].width();
  const int h = has_ref ? ref_crop.height : raw_input_frames[0][0].height();
  if (w <= 0 || h <= 0) return false;

  auto crop_ref = [&](const core::PlanarFrame& sf, core::PlanarFrame& hold) -> const core::PlanarFrame* {
    if (ref_crop.x == 0 && ref_crop.y == 0 && ref_crop.width == sf.width() && ref_crop.height == sf.height()) {
      return &sf;
    }
    auto v = sf.cropped_view(ref_crop);
    if (!v.has_value()) return nullptr;
    hold = std::move(*v);
    return &hold;
  };

  VkDeviceSize max_raw = 256;
  if (has_ref) {
    core::PlanarFrame tmp;
    const auto* r0 = crop_ref((*raw_ref_frames)[0], tmp);
    if (!r0) return false;
    max_raw = std::max(max_raw, packed_planar_bytes(*r0));
  }
  for (int e = 0; e < n_in; ++e) {
    max_raw = std::max(max_raw, packed_planar_bytes(raw_input_frames[static_cast<size_t>(e)][0]));
  }
  if (!impl_->ensure_capacity(w, h, count, max_raw)) return false;

  metrics::CvvdpConfig dummy_cv;
  dummy_cv.peak_nits = cfg.peak_nits;
  dummy_cv.black_nits = cfg.black_nits;
  dummy_cv.transfer = cfg.transfer;
  const bool is_hdr = (cfg.transfer == core::ColorTransfer::PQ_HDR10 || cfg.transfer == core::ColorTransfer::HLG);
  const float nit_scale = is_hdr ? -100.0f : cfg.peak_nits;

  auto* raw_dst = static_cast<uint8_t*>(impl_->stg_raw.mapped);
  const VkDeviceSize raw_stride = impl_->alloc_raw_stride;

  if (has_ref) {
    std::vector<ColorPush> rpcs(static_cast<size_t>(count));
    pool.parallel_for(count, [&](int b, int) {
      core::PlanarFrame hold;
      const auto* rf = crop_ref((*raw_ref_frames)[static_cast<size_t>(b)], hold);
      if (!rf) throw std::runtime_error("Invalid crop view in VulkanBandingPipeline");
      const uint32_t fbase = static_cast<uint32_t>(static_cast<VkDeviceSize>(b) * raw_stride);
      uint32_t p0 = 0, p1 = 0, p2 = 0;
      pack_planar_frame(*rf, raw_dst + fbase, p0, p1, p2);
      rpcs[static_cast<size_t>(b)] = make_color_push(
          *rf, *ref_meta, dummy_cv, fbase, p0, p1, p2, static_cast<uint32_t>(b) * impl_->img_floats, 0u);
    });
    if (!impl_->run_stream_batch(count, rpcs, true, nit_scale, cfg.black_nits)) return false;
  }

  if (impl_->in_temp.size() != static_cast<size_t>(n_in)) {
    impl_->in_temp.resize(static_cast<size_t>(n_in));
  }
  const metrics::BandingTemporalState ref_state_start = impl_->ref_temp;
  metrics::BandingTemporalState ref_state_end = ref_state_start;

  out_results.resize(static_cast<size_t>(n_in));
  const auto* ref_tiles_base = static_cast<const metrics::BandingTileStats*>(impl_->stg_ref_tiles.mapped);
  const auto* in_tiles_base = static_cast<const metrics::BandingTileStats*>(impl_->stg_in_tiles.mapped);

  for (int e = 0; e < n_in; ++e) {
    std::vector<ColorPush> pcs(static_cast<size_t>(count));
    pool.parallel_for(count, [&](int b, int) {
      const auto& f = raw_input_frames[static_cast<size_t>(e)][static_cast<size_t>(b)];
      const uint32_t fbase = static_cast<uint32_t>(static_cast<VkDeviceSize>(b) * raw_stride);
      uint32_t p0 = 0, p1 = 0, p2 = 0;
      pack_planar_frame(f, raw_dst + fbase, p0, p1, p2);
      pcs[static_cast<size_t>(b)] = make_color_push(
          f, input_metas[static_cast<size_t>(e)], dummy_cv, fbase, p0, p1, p2,
          static_cast<uint32_t>(b) * impl_->img_floats, 0u);
    });
    if (!impl_->run_stream_batch(count, pcs, false, nit_scale, cfg.black_nits)) return false;

    metrics::BandingTemporalState ref_cur = ref_state_start;
    auto& er = out_results[static_cast<size_t>(e)];
    er.resize(static_cast<size_t>(count));
    for (int b = 0; b < count; ++b) {
      const auto* it = in_tiles_base + static_cast<size_t>(b) * impl_->ntiles16;
      const auto* rt = has_ref ? (ref_tiles_base + static_cast<size_t>(b) * impl_->ntiles16) : nullptr;
      er[static_cast<size_t>(b)] = metrics::reduce_banding_tiles(
          it, rt, static_cast<int>(impl_->tile16_x), static_cast<int>(impl_->tile16_y),
          frame_stride, &impl_->in_temp[static_cast<size_t>(e)], has_ref ? &ref_cur : nullptr);
    }
    if (e == 0 && has_ref) ref_state_end = std::move(ref_cur);
  }
  if (has_ref) impl_->ref_temp = std::move(ref_state_end);
  return true;
}

}  // namespace fidelis::compute
