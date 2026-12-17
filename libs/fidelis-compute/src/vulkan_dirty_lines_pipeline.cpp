#include "fidelis/compute/vulkan_dirty_lines_pipeline.hpp"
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

namespace fidelis::compute {

namespace {

alignas(4) constexpr uint32_t kColorSpv[] = {
#include "color_to_rgb_dkl_spv.inc"
};
alignas(4) constexpr uint32_t kBandJndSpv[] = {
#include "banding_jnd_spv.inc"
};
alignas(4) constexpr uint32_t kDirtyLinesSpv[] = {
#include "dirty_lines_spv.inc"
};

struct DirtyLinesPush {
  uint32_t width, height, max_segs, frame_slot;
  uint32_t mode, auto_crop;
  int32_t fixed_x, fixed_y, fixed_w, fixed_h;
  float j_black;
  uint32_t pad0;
};
static_assert(sizeof(DirtyLinesPush) == 48);

}  // namespace

using namespace vkfull;

struct VulkanDirtyLinesPipeline::Impl {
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

  VkDescriptorSetLayout dsl_buf3 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf5 = VK_NULL_HANDLE;
  VkPipelineLayout pl_color = VK_NULL_HANDLE, pl_bjnd = VK_NULL_HANDLE, pl_dl = VK_NULL_HANDLE;
  VkPipeline pipe_color = VK_NULL_HANDLE, pipe_bjnd = VK_NULL_HANDLE, pipe_dl = VK_NULL_HANDLE;
  VkDescriptorPool dpool = VK_NULL_HANDLE;
  VkDescriptorSet ds_color = VK_NULL_HANDLE, ds_bjnd = VK_NULL_HANDLE, ds_dl = VK_NULL_HANDLE;

  GpuBuffer stg_raw, stg_bounds, stg_grid, stg_segs;
  GpuBuffer dev_raw, dev_rgb, dev_dkl_dummy, dev_jraw, dev_nits;
  GpuBuffer dev_bounds, dev_grid, dev_segs;

  int alloc_w = 0, alloc_h = 0, alloc_cap = 0, alloc_max_segs = 0;
  VkDeviceSize alloc_raw_stride = 0, img_stride = 0, plane_bytes = 0;
  uint32_t img_floats = 0, plane_floats = 0;

  void destroy_buffers() {
    if (!device) return;
    stg_raw.destroy(device); stg_bounds.destroy(device); stg_grid.destroy(device); stg_segs.destroy(device);
    dev_raw.destroy(device); dev_rgb.destroy(device); dev_dkl_dummy.destroy(device);
    dev_jraw.destroy(device); dev_nits.destroy(device);
    dev_bounds.destroy(device); dev_grid.destroy(device); dev_segs.destroy(device);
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
      dp(pipe_color, pl_color); dp(pipe_bjnd, pl_bjnd); dp(pipe_dl, pl_dl);
      if (dsl_buf3) vkDestroyDescriptorSetLayout(device, dsl_buf3, nullptr);
      if (dsl_buf5) vkDestroyDescriptorSetLayout(device, dsl_buf5, nullptr);
      if (fence) vkDestroyFence(device, fence, nullptr);
      if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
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
    const int msegs = metrics::dirty_lines_max_segs(w, h);
    const VkDeviceSize n = static_cast<VkDeviceSize>(w) * h;
    plane_floats = static_cast<uint32_t>(n);
    plane_bytes = n * sizeof(float);
    img_stride = align_up(n * 3 * sizeof(float), min_align);
    img_floats = static_cast<uint32_t>(img_stride / sizeof(float));

    const VkDeviceSize tot_raw = new_raw * new_cap;
    const VkDeviceSize tot_b = align_up(static_cast<VkDeviceSize>(new_cap) * sizeof(metrics::DirtyFrameBounds), 256);
    const VkDeviceSize tot_g = align_up(static_cast<VkDeviceSize>(new_cap) * 16 * sizeof(float), 256);
    const VkDeviceSize tot_s = align_up(
        static_cast<VkDeviceSize>(new_cap) * 4 * static_cast<VkDeviceSize>(msegs) * sizeof(metrics::DirtySegmentStats), 256);
    const VkBufferUsageFlags stg_u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkBufferUsageFlags dev_u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VramTracker trk{max_ssbo_range, vram_budget_override, 0};
    auto fail_oom = [&]() {
      destroy_buffers();
      alloc_w = alloc_h = alloc_cap = alloc_max_segs = 0; alloc_raw_stride = 0;
      last_status = GpuEvalStatus::OutOfVram;
      last_error = std::format("Insufficient GPU VRAM on '{}' for {}x{} (batch={}); retry with --backend cpu",
                               dev_name, w, h, new_cap);
      return false;
    };
    if (!create_buffer(phys, device, tot_raw, stg_u, false, stg_raw, &trk) ||
        !create_buffer(phys, device, tot_b, stg_u, false, stg_bounds, &trk) ||
        !create_buffer(phys, device, tot_g, stg_u, false, stg_grid, &trk) ||
        !create_buffer(phys, device, tot_s, stg_u, false, stg_segs, &trk) ||
        !create_buffer(phys, device, tot_raw, dev_u, true, dev_raw, &trk) ||
        !create_buffer(phys, device, img_stride * new_cap, dev_u, true, dev_rgb, &trk) ||
        !create_buffer(phys, device, img_stride, dev_u, true, dev_dkl_dummy, &trk) ||
        !create_buffer(phys, device, plane_bytes * 3, dev_u, true, dev_jraw, &trk) ||
        !create_buffer(phys, device, plane_bytes, dev_u, true, dev_nits, &trk) ||
        !create_buffer(phys, device, tot_b, dev_u, true, dev_bounds, &trk) ||
        !create_buffer(phys, device, tot_g, dev_u, true, dev_grid, &trk) ||
        !create_buffer(phys, device, tot_s, dev_u, true, dev_segs, &trk)) {
      return fail_oom();
    }
    auto bind_static = [&](VkDescriptorSet ds, std::initializer_list<VkBuffer> bufs) {
      std::vector<VkDescriptorBufferInfo> infos;
      std::vector<VkWriteDescriptorSet> writes;
      for (VkBuffer b : bufs) infos.push_back({b, 0, VK_WHOLE_SIZE});
      for (size_t i = 0; i < infos.size(); ++i) {
        writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                          0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr});
      }
      vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    };
    bind_static(ds_color, {dev_raw.buf, dev_rgb.buf, dev_dkl_dummy.buf});
    bind_static(ds_bjnd, {dev_rgb.buf, dev_jraw.buf, dev_nits.buf});
    bind_static(ds_dl, {dev_jraw.buf, dev_nits.buf, dev_bounds.buf, dev_grid.buf, dev_segs.buf});
    alloc_w = w; alloc_h = h; alloc_cap = new_cap; alloc_max_segs = msegs; alloc_raw_stride = new_raw;
    last_status = GpuEvalStatus::Ok; last_error.clear();
    return true;
  }
};

VulkanDirtyLinesPipeline::VulkanDirtyLinesPipeline(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanDirtyLinesPipeline::~VulkanDirtyLinesPipeline() = default;
bool VulkanDirtyLinesPipeline::is_available() const noexcept { return impl_ && impl_->device != VK_NULL_HANDLE; }
std::string VulkanDirtyLinesPipeline::device_name() const { return impl_ ? impl_->dev_name : ""; }
bool VulkanDirtyLinesPipeline::uses_dedicated_async_queue() const noexcept { return impl_ && impl_->async_compute_queue; }
GpuEvalStatus VulkanDirtyLinesPipeline::last_error_status() const noexcept {
  return impl_ ? impl_->last_status : GpuEvalStatus::FatalError;
}
std::string VulkanDirtyLinesPipeline::last_error_message() const {
  return (impl_ && !impl_->last_error.empty()) ? impl_->last_error : "Vulkan dirty-lines pipeline error";
}
void VulkanDirtyLinesPipeline::set_vram_budget_override_for_test(uint64_t b) noexcept {
  if (!impl_) return;
  impl_->vram_budget_override = static_cast<VkDeviceSize>(b);
  if (impl_->device) {
    vkDeviceWaitIdle(impl_->device);
    impl_->destroy_buffers();
    impl_->alloc_w = impl_->alloc_h = impl_->alloc_cap = impl_->alloc_max_segs = 0;
    impl_->alloc_raw_stride = 0;
  }
}

int VulkanDirtyLinesPipeline::max_batch_frames(int width, int height) const noexcept {
  const int64_t px = static_cast<int64_t>(width) * height;
  return (px > 2'200'000) ? 4 : 8;
}

int VulkanDirtyLinesPipeline::reserve_for_stream(int width, int height, int desired_batch, size_t max_raw_bytes) {
  if (!is_available() || width <= 0 || height <= 0 || desired_batch <= 0) return 0;
  int cap = std::max(1, desired_batch);
  while (cap >= 1) {
    if (impl_->ensure_capacity(width, height, cap, static_cast<VkDeviceSize>(max_raw_bytes))) return cap;
    cap = (cap > 1) ? (cap / 2) : 0;
  }
  return 0;
}

std::unique_ptr<VulkanDirtyLinesPipeline> VulkanDirtyLinesPipeline::try_create(bool allow_software) {
#ifdef _WIN32
  static const bool kHasVulkanLoader = (LoadLibraryW(L"vulkan-1.dll") != nullptr);
  if (!kHasVulkanLoader) return nullptr;
#endif
  auto im = std::make_unique<Impl>();
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  ai.pApplicationName = "FidelisDirtyLines"; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &ai;
  if (vkCreateInstance(&ici, nullptr, &im->instance) != VK_SUCCESS) return nullptr;

  uint32_t dc = 0;
  vkEnumeratePhysicalDevices(im->instance, &dc, nullptr);
  if (dc == 0) return nullptr;
  std::vector<VkPhysicalDevice> devs(dc);
  vkEnumeratePhysicalDevices(im->instance, &dc, devs.data());
  int best = -1;
  for (auto pd : devs) {
    VkPhysicalDeviceProperties p{}; vkGetPhysicalDeviceProperties(pd, &p);
    uint32_t qc = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qc);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, qf.data());
    for (uint32_t qi = 0; qi < qc; ++qi) {
      const int sc = score_vulkan_queue(p, qf[qi], allow_software);
      if (sc > best) {
        best = sc; im->phys = pd; im->q_family = qi;
        im->async_compute_queue = (qf[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0;
        im->min_align = std::max<VkDeviceSize>(256, p.limits.minStorageBufferOffsetAlignment);
        im->max_ssbo_range = p.limits.maxStorageBufferRange;
        im->dev_name = p.deviceName;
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
  cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; cpci.queueFamilyIndex = im->q_family;
  if (vkCreateCommandPool(im->device, &cpci, nullptr, &im->cmd_pool) != VK_SUCCESS) return nullptr;
  VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = im->cmd_pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(im->device, &cbai, &im->cmd) != VK_SUCCESS) return nullptr;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateFence(im->device, &fci, nullptr, &im->fence) != VK_SUCCESS) return nullptr;

  auto make_dsl = [&](uint32_t nbuf, VkDescriptorSetLayout& dsl) {
    std::vector<VkDescriptorSetLayoutBinding> b(nbuf);
    for (uint32_t i = 0; i < nbuf; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.bindingCount = nbuf; dlci.pBindings = b.data();
    return vkCreateDescriptorSetLayout(im->device, &dlci, nullptr, &dsl) == VK_SUCCESS;
  };
  auto make_pipe = [&](const uint32_t* spv, size_t bytes, VkDescriptorSetLayout dsl, uint32_t pb,
                       VkPipelineLayout& pl, VkPipeline& pipe) {
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, pb};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1; plci.pSetLayouts = &dsl; plci.pushConstantRangeCount = 1; plci.pPushConstantRanges = &pcr;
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
  if (!make_dsl(3, im->dsl_buf3) || !make_dsl(5, im->dsl_buf5) ||
      !make_pipe(kColorSpv, sizeof(kColorSpv), im->dsl_buf3, sizeof(ColorPush), im->pl_color, im->pipe_color) ||
      !make_pipe(kBandJndSpv, sizeof(kBandJndSpv), im->dsl_buf3, sizeof(BandJndPush), im->pl_bjnd, im->pipe_bjnd) ||
      !make_pipe(kDirtyLinesSpv, sizeof(kDirtyLinesSpv), im->dsl_buf5, sizeof(DirtyLinesPush), im->pl_dl, im->pipe_dl)) {
    return nullptr;
  }

  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = 4; dpci.poolSizeCount = 1; dpci.pPoolSizes = &ps;
  if (vkCreateDescriptorPool(im->device, &dpci, nullptr, &im->dpool) != VK_SUCCESS) return nullptr;
  VkDescriptorSetLayout lays[3] = {im->dsl_buf3, im->dsl_buf3, im->dsl_buf5};
  VkDescriptorSet sets[3]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = im->dpool; dsai.descriptorSetCount = 3; dsai.pSetLayouts = lays;
  if (vkAllocateDescriptorSets(im->device, &dsai, sets) != VK_SUCCESS) return nullptr;
  im->ds_color = sets[0]; im->ds_bjnd = sets[1]; im->ds_dl = sets[2];
  return std::unique_ptr<VulkanDirtyLinesPipeline>(new VulkanDirtyLinesPipeline(std::move(im)));
}

bool VulkanDirtyLinesPipeline::evaluate_batch(int count,
                                              const std::vector<core::PlanarFrame>& raw_frames,
                                              const core::VideoMetadata& meta,
                                              const metrics::DirtyLinesConfig& cfg,
                                              core::ThreadPool& pool,
                                              std::vector<metrics::DirtyFrameRaw>& out_raw) {
  if (!is_available() || count <= 0 || raw_frames.empty()) return false;
  const int w = raw_frames[0].width(), h = raw_frames[0].height();
  if (w < 16 || h < 16) return false;
  const VkDeviceSize max_raw = std::max<VkDeviceSize>(256, packed_planar_bytes(raw_frames[0]));
  if (!impl_->ensure_capacity(w, h, count, max_raw)) return false;

  metrics::CvvdpConfig cv;
  cv.peak_nits = cfg.peak_nits; cv.black_nits = cfg.black_nits; cv.transfer = cfg.transfer;
  const bool is_hdr = (cfg.transfer == core::ColorTransfer::PQ_HDR10 || cfg.transfer == core::ColorTransfer::HLG);
  const float nit_scale = is_hdr ? -100.0f : cfg.peak_nits;
  const float lb = std::clamp(cfg.black_nits, 1e-4f, 0.2f * std::max(cfg.peak_nits, 1.0f));
  const float j_black = metrics::barten_jnd_black_floor(lb);

  auto* raw_dst = static_cast<uint8_t*>(impl_->stg_raw.mapped);
  std::vector<ColorPush> pcs(static_cast<size_t>(count));
  pool.parallel_for(count, [&](int b, int) {
    const uint32_t fb = static_cast<uint32_t>(static_cast<VkDeviceSize>(b) * impl_->alloc_raw_stride);
    uint32_t p0 = 0, p1 = 0, p2 = 0;
    pack_planar_frame(raw_frames[static_cast<size_t>(b)], raw_dst + fb, p0, p1, p2);
    pcs[static_cast<size_t>(b)] = make_color_push(
        raw_frames[static_cast<size_t>(b)], meta, cv, fb, p0, p1, p2,
        static_cast<uint32_t>(b) * impl_->img_floats, 0u);
  });

  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VkMemoryBarrier b_t2c{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
  VkMemoryBarrier b_c2c{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  VkMemoryBarrier b_c2t{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};

  if (vkBeginCommandBuffer(impl_->cmd, &bi) != VK_SUCCESS) return false;
  VkBufferCopy cp_raw{0, 0, impl_->alloc_raw_stride * count};
  vkCmdCopyBuffer(impl_->cmd, impl_->stg_raw.buf, impl_->dev_raw.buf, 1, &cp_raw);
  vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       0, 1, &b_t2c, 0, nullptr, 0, nullptr);

  vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_color);
  vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_color, 0, 1, &impl_->ds_color, 0, nullptr);
  for (int b = 0; b < count; ++b) {
    vkCmdPushConstants(impl_->cmd, impl_->pl_color, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ColorPush), &pcs[static_cast<size_t>(b)]);
    vkCmdDispatch(impl_->cmd, (static_cast<uint32_t>(w) + 15u) / 16u, (static_cast<uint32_t>(h) + 15u) / 16u, 1);
  }
  vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       0, 1, &b_c2c, 0, nullptr, 0, nullptr);

  const uint32_t n = impl_->plane_floats;
  const uint32_t msegs = static_cast<uint32_t>(impl_->alloc_max_segs);
  for (int b = 0; b < count; ++b) {
    BandJndPush bp{n, static_cast<uint32_t>(b) * impl_->img_floats, 0u, 0u, nit_scale, lb};
    vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_bjnd);
    vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_bjnd, 0, 1, &impl_->ds_bjnd, 0, nullptr);
    vkCmdPushConstants(impl_->cmd, impl_->pl_bjnd, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(bp), &bp);
    vkCmdDispatch(impl_->cmd, (n + 255u) / 256u, 1, 1);
    vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    DirtyLinesPush dp{static_cast<uint32_t>(w), static_cast<uint32_t>(h), msegs, static_cast<uint32_t>(b),
                      0u, cfg.auto_crop ? 1u : 0u,
                      cfg.manual_crop ? cfg.manual_crop->x : 0, cfg.manual_crop ? cfg.manual_crop->y : 0,
                      cfg.manual_crop ? cfg.manual_crop->width : 0, cfg.manual_crop ? cfg.manual_crop->height : 0,
                      j_black, 0u};
    vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_dl);
    vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_dl, 0, 1, &impl_->ds_dl, 0, nullptr);
    vkCmdPushConstants(impl_->cmd, impl_->pl_dl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dp), &dp);
    vkCmdDispatch(impl_->cmd, 1, 1, 1);
    vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    dp.mode = 1u;
    vkCmdPushConstants(impl_->cmd, impl_->pl_dl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dp), &dp);
    vkCmdDispatch(impl_->cmd, (msegs + 63u) / 64u, 4, 1);
    vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);
  }
  vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       0, 1, &b_c2t, 0, nullptr, 0, nullptr);
  VkBufferCopy cp_b{0, 0, static_cast<VkDeviceSize>(count) * sizeof(metrics::DirtyFrameBounds)};
  VkBufferCopy cp_g{0, 0, static_cast<VkDeviceSize>(count) * 16 * sizeof(float)};
  VkBufferCopy cp_s{0, 0, static_cast<VkDeviceSize>(count) * 4 * msegs * sizeof(metrics::DirtySegmentStats)};
  vkCmdCopyBuffer(impl_->cmd, impl_->dev_bounds.buf, impl_->stg_bounds.buf, 1, &cp_b);
  vkCmdCopyBuffer(impl_->cmd, impl_->dev_grid.buf, impl_->stg_grid.buf, 1, &cp_g);
  vkCmdCopyBuffer(impl_->cmd, impl_->dev_segs.buf, impl_->stg_segs.buf, 1, &cp_s);
  if (vkEndCommandBuffer(impl_->cmd) != VK_SUCCESS) return false;

  vkResetFences(impl_->device, 1, &impl_->fence);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1; si.pCommandBuffers = &impl_->cmd;
  VkResult vr = vkQueueSubmit(impl_->queue, 1, &si, impl_->fence);
  if (vr != VK_SUCCESS) { impl_->last_error = format_submit_wait_error(impl_->dev_name, vr, impl_->last_status); return false; }
  vr = vkWaitForFences(impl_->device, 1, &impl_->fence, VK_TRUE, 10'000'000'000ULL);
  if (vr != VK_SUCCESS) { impl_->last_error = format_submit_wait_error(impl_->dev_name, vr, impl_->last_status); return false; }

  const auto* b_ptr = static_cast<const metrics::DirtyFrameBounds*>(impl_->stg_bounds.mapped);
  const auto* g_ptr = static_cast<const float*>(impl_->stg_grid.mapped);
  const auto* s_ptr = static_cast<const metrics::DirtySegmentStats*>(impl_->stg_segs.mapped);
  out_raw.resize(static_cast<size_t>(count));
  pool.parallel_for(count, [&](int b, int) {
    std::array<float, 16> grid{};
    for (int k = 0; k < 16; ++k) grid[static_cast<size_t>(k)] = g_ptr[b * 16 + k];
    out_raw[static_cast<size_t>(b)] = metrics::reduce_dirty_frame_raw(
        b_ptr[b], grid, s_ptr + static_cast<size_t>(b) * 4 * msegs, impl_->alloc_max_segs, j_black);
  });
  impl_->last_status = GpuEvalStatus::Ok; impl_->last_error.clear();
  return true;
}

}  // namespace fidelis::compute
