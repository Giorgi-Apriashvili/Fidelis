#include "fidelis/compute/vulkan_engine.hpp"

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#include <vulkan/vulkan.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fidelis::compute {

namespace {

alignas(4) constexpr uint32_t kXybTransformSpv[] = {
#include "xyb_transform_spv.inc"
};

alignas(4) constexpr uint32_t kTileMetricsSpv[] = {
#include "tile_metrics_spv.inc"
};

alignas(4) constexpr uint32_t kDownsample2xSpv[] = {
#include "downsample_2x_spv.inc"
};

alignas(4) constexpr uint32_t kSsimu2ScaleSpv[] = {
#include "ssimu2_scale_spv.inc"
};

struct TileOutHost {
  float l1_sum, l4_sum, src_var_y, enc_var_y, tile_rms, valid_px, pad0, pad1;
};

struct S2TileHost {
  float v[20];
};

struct GpuBuffer {
  VkBuffer buf = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  void* mapped = nullptr;
  VkDeviceSize size = 0;

  void destroy(VkDevice dev) {
    if (mapped) { vkUnmapMemory(dev, mem); mapped = nullptr; }
    if (buf) { vkDestroyBuffer(dev, buf, nullptr); buf = VK_NULL_HANDLE; }
    if (mem) { vkFreeMemory(dev, mem, nullptr); mem = VK_NULL_HANDLE; }
    size = 0;
  }
};

uint32_t find_mem_type(VkPhysicalDevice phys, uint32_t type_bits, VkMemoryPropertyFlags props) {
  VkPhysicalDeviceMemoryProperties mp{};
  vkGetPhysicalDeviceMemoryProperties(phys, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
  }
  return UINT32_MAX;
}

bool create_buffer(VkPhysicalDevice phys, VkDevice dev, VkDeviceSize bytes,
                   VkBufferUsageFlags usage, bool device_local, GpuBuffer& out) {
  out.destroy(dev);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<VkDeviceSize>(bytes, 256);
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(dev, &bi, nullptr, &out.buf) != VK_SUCCESS) return false;
  VkMemoryRequirements mr{};
  vkGetBufferMemoryRequirements(dev, out.buf, &mr);

  uint32_t mt = UINT32_MAX;
  if (device_local) {
    mt = find_mem_type(phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  }
  if (mt == UINT32_MAX) {
    mt = find_mem_type(phys, mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  }
  if (mt == UINT32_MAX) return false;

  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size;
  ai.memoryTypeIndex = mt;
  if (vkAllocateMemory(dev, &ai, nullptr, &out.mem) != VK_SUCCESS) return false;
  if (vkBindBufferMemory(dev, out.buf, out.mem, 0) != VK_SUCCESS) return false;
  if (!device_local) {
    if (vkMapMemory(dev, out.mem, 0, bi.size, 0, &out.mapped) != VK_SUCCESS) return false;
  }
  out.size = bi.size;
  return true;
}

inline VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a) noexcept {
  return (v + a - 1) & ~(a - 1);
}

GpuFrameMetrics reduce_tiles(const TileOutHost* tiles, size_t ntiles) {
  double l1 = 0.0, l4 = 0.0, sv = 0.0, ev = 0.0, peak = 0.0, px = 0.0, b3 = 0.0, bpk = 0.0;
  for (size_t i = 0; i < ntiles; ++i) {
    l1 += tiles[i].l1_sum; l4 += tiles[i].l4_sum;
    sv += tiles[i].src_var_y; ev += tiles[i].enc_var_y;
    peak = std::max(peak, static_cast<double>(tiles[i].tile_rms));
    px += tiles[i].valid_px;
    b3 += tiles[i].pad0;
    bpk = std::max(bpk, static_cast<double>(tiles[i].pad1));
  }
  GpuFrameMetrics out;
  out.xyb_l1_mean = px > 0.0 ? l1 / px : 0.0;
  out.xyb_l4_norm = px > 0.0 ? std::pow(l4 / px, 0.25) : 0.0;
  out.peak_tile_rms = peak;
  out.y_var_retention = sv > 1e-8 ? std::sqrt(ev / sv) : 1.0;
  out.butter_norm3 = px > 0.0 ? std::cbrt(b3 / px) : 0.0;
  out.butter_peak_local = bpk;
  return out;
}

void reduce_ssimu2(const S2TileHost* pair_tiles, int num_scales,
                   const int sw[6], const int sh[6],
                   const uint32_t tx[6], const uint32_t ty[6],
                   const uint32_t tbase[6], GpuFrameMetrics& out) {
  constexpr double kScaleW[6] = {0.22, 0.28, 0.22, 0.14, 0.09, 0.05};
  constexpr double kChanW[3] = {0.16, 0.74, 0.10};
  double total_ssim = 0.0, total_ring = 0.0, total_smooth = 0.0, scale_w_sum = 0.0;
  for (int s = 0; s < num_scales; ++s) {
    const double inv_n = 1.0 / (static_cast<double>(sw[s]) * sh[s]);
    const uint32_t ntiles = tx[s] * ty[s];
    const S2TileHost* st = pair_tiles + tbase[s];
    double sums[18]{};
    for (uint32_t t = 0; t < ntiles; ++t) {
      for (int k = 0; k < 18; ++k) sums[k] += static_cast<double>(st[t].v[k]);
    }
    scale_w_sum += kScaleW[s];
    for (int c = 0; c < 3; ++c) {
      const double w_sc = kScaleW[s] * kChanW[c];
      const int o = c * 6;
      total_ssim += w_sc * (0.55 * (sums[o + 0] * inv_n) + 0.45 * std::pow(sums[o + 1] * inv_n, 0.25));
      total_ring += w_sc * (0.55 * (sums[o + 2] * inv_n) + 0.45 * std::pow(sums[o + 3] * inv_n, 0.25));
      total_smooth += w_sc * (0.55 * (sums[o + 4] * inv_n) + 0.45 * std::pow(sums[o + 5] * inv_n, 0.25));
    }
  }
  const double norm = (scale_w_sum > 0.0) ? (1.0 / scale_w_sum) : 1.0;
  out.ssimu2_ssim_loss = total_ssim * norm;
  out.ssimu2_ringing = total_ring * norm;
  out.ssimu2_smoothing = total_smooth * norm;
  const double d = 1.65 * out.ssimu2_ssim_loss + 0.42 * out.ssimu2_ringing + 0.52 * out.ssimu2_smoothing;
  out.ssimu2_score = (d <= 1e-12) ? 100.0 : (100.0 - 118.0 * std::pow(d, 0.62) - 42.0 * d);
}

}  // namespace

void VulkanComputeEngine::pack_linear_rgb(const color::Image3F& img, float* dst) noexcept {
  const size_t n = static_cast<size_t>(img.width()) * img.height();
  for (int c = 0; c < 3; ++c) {
    float* plane_dst = dst + c * n;
    for (int y = 0; y < img.height(); ++y) {
      std::memcpy(plane_dst + static_cast<size_t>(y) * img.width(), img.row(c, y),
                  static_cast<size_t>(img.width()) * sizeof(float));
    }
  }
}

struct VulkanComputeEngine::Impl {
  static constexpr int kMaxCmdSlices = 8;
  static constexpr int kPairsPerSlice = 4;

  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t q_family = 0;
  bool async_compute_queue = false;
  VkDeviceSize min_align = 256;
  std::string dev_name;

  VkCommandPool cmd_pool = VK_NULL_HANDLE;
  std::array<VkCommandBuffer, kMaxCmdSlices> cmds{};
  VkFence fence = VK_NULL_HANDLE;

  VkDescriptorSetLayout dsl_xyb = VK_NULL_HANDLE;
  VkPipelineLayout pl_xyb = VK_NULL_HANDLE;
  VkPipeline pipe_xyb = VK_NULL_HANDLE;
  VkPipelineLayout pl_down = VK_NULL_HANDLE;
  VkPipeline pipe_down = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_tile = VK_NULL_HANDLE;
  VkPipelineLayout pl_tile = VK_NULL_HANDLE;
  VkPipeline pipe_tile = VK_NULL_HANDLE;
  VkPipelineLayout pl_s2 = VK_NULL_HANDLE;
  VkPipeline pipe_s2 = VK_NULL_HANDLE;

  VkDescriptorPool dpool = VK_NULL_HANDLE;
  VkDescriptorSet ds_xyb_src = VK_NULL_HANDLE;
  VkDescriptorSet ds_xyb_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_down_0_src = VK_NULL_HANDLE;
  VkDescriptorSet ds_down_0_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_down_ping_src[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkDescriptorSet ds_down_ping_enc[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkDescriptorSet ds_xyb_ds_src[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkDescriptorSet ds_xyb_ds_enc[2]{VK_NULL_HANDLE, VK_NULL_HANDLE};
  VkDescriptorSet ds_tile = VK_NULL_HANDLE;
  VkDescriptorSet ds_s2 = VK_NULL_HANDLE;

  // Staging (HOST_VISIBLE) + Compute (DEVICE_LOCAL VRAM) batched rings
  GpuBuffer stg_src_rgb, stg_enc_rgb, stg_xyb_read, stg_tiles, stg_s2_tiles;
  GpuBuffer dev_src_rgb, dev_enc_rgb, dev_src_xyb, dev_enc_xyb, dev_tiles;
  GpuBuffer dev_ds_src[2], dev_ds_enc[2], dev_s2_tiles;

  int alloc_w = 0, alloc_h = 0, alloc_cap = 0;
  VkDeviceSize img_stride = 0, ds_stride = 0, tile_stride = 0;
  int s2_num_scales = 0, s2_w[6]{}, s2_h[6]{};
  uint32_t s2_tx[6]{}, s2_ty[6]{}, s2_tile_base[6]{}, s2_tiles_per_pair = 0;
  int res_w = 0, res_h = 0;
  int pending_pairs = 0, pending_ntiles = 0;

  ~Impl() {
    if (device) {
      vkDeviceWaitIdle(device);
      stg_src_rgb.destroy(device); stg_enc_rgb.destroy(device);
      stg_xyb_read.destroy(device); stg_tiles.destroy(device); stg_s2_tiles.destroy(device);
      dev_src_rgb.destroy(device); dev_enc_rgb.destroy(device);
      dev_src_xyb.destroy(device); dev_enc_xyb.destroy(device); dev_tiles.destroy(device);
      dev_ds_src[0].destroy(device); dev_ds_src[1].destroy(device);
      dev_ds_enc[0].destroy(device); dev_ds_enc[1].destroy(device);
      dev_s2_tiles.destroy(device);
      if (dpool) vkDestroyDescriptorPool(device, dpool, nullptr);
      if (pipe_xyb) vkDestroyPipeline(device, pipe_xyb, nullptr);
      if (pl_xyb) vkDestroyPipelineLayout(device, pl_xyb, nullptr);
      if (pipe_down) vkDestroyPipeline(device, pipe_down, nullptr);
      if (pl_down) vkDestroyPipelineLayout(device, pl_down, nullptr);
      if (dsl_xyb) vkDestroyDescriptorSetLayout(device, dsl_xyb, nullptr);
      if (pipe_tile) vkDestroyPipeline(device, pipe_tile, nullptr);
      if (pl_tile) vkDestroyPipelineLayout(device, pl_tile, nullptr);
      if (pipe_s2) vkDestroyPipeline(device, pipe_s2, nullptr);
      if (pl_s2) vkDestroyPipelineLayout(device, pl_s2, nullptr);
      if (dsl_tile) vkDestroyDescriptorSetLayout(device, dsl_tile, nullptr);
      if (fence) vkDestroyFence(device, fence, nullptr);
      if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
  }

  bool ensure_capacity(int w, int h, int cap) {
    if (w == alloc_w && h == alloc_h && cap <= alloc_cap && dev_src_rgb.buf != VK_NULL_HANDLE) {
      return true;
    }
    const int new_cap = std::max(cap, alloc_cap);
    const VkDeviceSize raw_img = static_cast<VkDeviceSize>(w) * h * 3 * sizeof(float);
    const VkDeviceSize raw_ds = static_cast<VkDeviceSize>(std::max(1, w / 2)) *
                                std::max(1, h / 2) * 3 * sizeof(float);
    const uint32_t tx = (w + 15) / 16, ty = (h + 15) / 16;
    const VkDeviceSize raw_tile = static_cast<VkDeviceSize>(tx) * ty * sizeof(TileOutHost);
    img_stride = align_up(raw_img, min_align);
    ds_stride = align_up(raw_ds, min_align);
    tile_stride = align_up(raw_tile, min_align);

    s2_num_scales = 0; s2_tiles_per_pair = 0;
    int sw = w, sh = h;
    for (int s = 0; s < 6; ++s) {
      if (sw < 8 || sh < 8) break;
      s2_w[s] = sw; s2_h[s] = sh;
      s2_tx[s] = static_cast<uint32_t>((sw + 15) / 16);
      s2_ty[s] = static_cast<uint32_t>((sh + 15) / 16);
      s2_tile_base[s] = s2_tiles_per_pair;
      s2_tiles_per_pair += s2_tx[s] * s2_ty[s];
      ++s2_num_scales;
      sw = std::max(1, sw / 2);
      sh = std::max(1, sh / 2);
    }

    const VkDeviceSize tot_img = img_stride * new_cap;
    const VkDeviceSize tot_ds = ds_stride * new_cap;
    const VkDeviceSize tot_tile = tile_stride * new_cap;
    const VkDeviceSize tot_s2 = std::max<VkDeviceSize>(
        256, static_cast<VkDeviceSize>(s2_tiles_per_pair) * new_cap * sizeof(S2TileHost));

    const VkBufferUsageFlags stg_u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkBufferUsageFlags dev_u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!create_buffer(phys, device, tot_img, stg_u, false, stg_src_rgb) ||
        !create_buffer(phys, device, tot_img, stg_u, false, stg_enc_rgb) ||
        !create_buffer(phys, device, img_stride, stg_u, false, stg_xyb_read) ||
        !create_buffer(phys, device, tot_tile, stg_u, false, stg_tiles) ||
        !create_buffer(phys, device, tot_s2, stg_u, false, stg_s2_tiles) ||
        !create_buffer(phys, device, tot_img, dev_u, true, dev_src_rgb) ||
        !create_buffer(phys, device, tot_img, dev_u, true, dev_enc_rgb) ||
        !create_buffer(phys, device, tot_img, dev_u, true, dev_src_xyb) ||
        !create_buffer(phys, device, tot_img, dev_u, true, dev_enc_xyb) ||
        !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_src[0]) ||
        !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_src[1]) ||
        !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_enc[0]) ||
        !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_enc[1]) ||
        !create_buffer(phys, device, tot_tile, dev_u, true, dev_tiles) ||
        !create_buffer(phys, device, tot_s2, dev_u, true, dev_s2_tiles)) {
      return false;
    }

    auto bind2 = [&](VkDescriptorSet ds, const GpuBuffer& b0, VkDeviceSize r0,
                     const GpuBuffer& b1, VkDeviceSize r1) {
      VkDescriptorBufferInfo info[2] = {{b0.buf, 0, r0}, {b1.buf, 0, r1}};
      VkWriteDescriptorSet wr[2]{};
      for (int i = 0; i < 2; ++i) {
        wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &info[i], nullptr};
      }
      vkUpdateDescriptorSets(device, 2, wr, 0, nullptr);
    };
    bind2(ds_xyb_src, dev_src_rgb, img_stride, dev_src_xyb, img_stride);
    bind2(ds_xyb_enc, dev_enc_rgb, img_stride, dev_enc_xyb, img_stride);
    bind2(ds_down_0_src, dev_src_rgb, img_stride, dev_ds_src[0], ds_stride);
    bind2(ds_down_0_enc, dev_enc_rgb, img_stride, dev_ds_enc[0], ds_stride);
    bind2(ds_down_ping_src[0], dev_ds_src[0], ds_stride, dev_ds_src[1], ds_stride);
    bind2(ds_down_ping_src[1], dev_ds_src[1], ds_stride, dev_ds_src[0], ds_stride);
    bind2(ds_down_ping_enc[0], dev_ds_enc[0], ds_stride, dev_ds_enc[1], ds_stride);
    bind2(ds_down_ping_enc[1], dev_ds_enc[1], ds_stride, dev_ds_enc[0], ds_stride);
    bind2(ds_xyb_ds_src[0], dev_ds_src[0], ds_stride, dev_src_xyb, img_stride);
    bind2(ds_xyb_ds_src[1], dev_ds_src[1], ds_stride, dev_src_xyb, img_stride);
    bind2(ds_xyb_ds_enc[0], dev_ds_enc[0], ds_stride, dev_enc_xyb, img_stride);
    bind2(ds_xyb_ds_enc[1], dev_ds_enc[1], ds_stride, dev_enc_xyb, img_stride);

    auto bind3 = [&](VkDescriptorSet ds, const GpuBuffer& b0, const GpuBuffer& b1,
                     const GpuBuffer& b2, VkDeviceSize r2) {
      VkDescriptorBufferInfo info[3] = {{b0.buf, 0, img_stride}, {b1.buf, 0, img_stride}, {b2.buf, 0, r2}};
      VkWriteDescriptorSet wr[3]{};
      for (int i = 0; i < 3; ++i) {
        wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &info[i], nullptr};
      }
      vkUpdateDescriptorSets(device, 3, wr, 0, nullptr);
    };
    bind3(ds_tile, dev_src_xyb, dev_enc_xyb, dev_tiles, tile_stride);
    bind3(ds_s2, dev_src_xyb, dev_enc_xyb, dev_s2_tiles, tot_s2);
    alloc_w = w; alloc_h = h; alloc_cap = new_cap;
    return true;
  }

  bool submit(bool wait_now) {
    vkResetFences(device, 1, &fence);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmds[0];
    if (vkQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) return false;
    if (!wait_now) return true;
    return vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ULL) == VK_SUCCESS;
  }
};

VulkanComputeEngine::VulkanComputeEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanComputeEngine::~VulkanComputeEngine() = default;
bool VulkanComputeEngine::is_available() const noexcept { return impl_ && impl_->device != VK_NULL_HANDLE; }
std::string VulkanComputeEngine::device_name() const { return impl_ ? impl_->dev_name : "None"; }
bool VulkanComputeEngine::uses_dedicated_async_queue() const noexcept {
  return impl_ && impl_->async_compute_queue;
}

std::unique_ptr<VulkanComputeEngine> VulkanComputeEngine::try_create() {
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
    const int dev_base = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 1000 : 100;
    for (uint32_t qi = 0; qi < nq; ++qi) {
      if ((qps[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) && qps[qi].queueCount > 0) {
        const bool dedicated_async = (qps[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0;
        const int sc = dev_base + (dedicated_async ? 50 : 0);
        if (sc > best_score) {
          best_score = sc; im->phys = pd; im->q_family = qi;
          im->async_compute_queue = dedicated_async;
          im->dev_name = props.deviceName;
          im->min_align = std::max<VkDeviceSize>(props.limits.minStorageBufferOffsetAlignment, 256);
        }
      }
    }
  }
  if (!im->phys) return nullptr;

  float prio = 0.5f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = im->q_family; qci.queueCount = 1; qci.pQueuePriorities = &prio;

  uint32_t nexts = 0;
  vkEnumerateDeviceExtensionProperties(im->phys, nullptr, &nexts, nullptr);
  std::vector<VkExtensionProperties> exts(nexts);
  if (nexts > 0) vkEnumerateDeviceExtensionProperties(im->phys, nullptr, &nexts, exts.data());
  bool has_global_prio = false;
  for (const auto& ext : exts) {
    if (std::strcmp(ext.extensionName, VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME) == 0) {
      has_global_prio = true;
      break;
    }
  }

  VkResult dev_res = VK_ERROR_INITIALIZATION_FAILED;
  if (has_global_prio) {
    VkDeviceQueueGlobalPriorityCreateInfoKHR gpci{
        VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
    gpci.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    qci.pNext = &gpci;
    const char* ext_name = VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = &ext_name;
    dev_res = vkCreateDevice(im->phys, &dci, nullptr, &im->device);
  }
  if (dev_res != VK_SUCCESS) {
    im->device = VK_NULL_HANDLE;
    qci.pNext = nullptr;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dev_res = vkCreateDevice(im->phys, &dci, nullptr, &im->device);
  }
  if (dev_res != VK_SUCCESS) return nullptr;
  vkGetDeviceQueue(im->device, im->q_family, 0, &im->queue);

  VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cpci.queueFamilyIndex = im->q_family;
  if (vkCreateCommandPool(im->device, &cpci, nullptr, &im->cmd_pool) != VK_SUCCESS) return nullptr;
  VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = im->cmd_pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = static_cast<uint32_t>(Impl::kMaxCmdSlices);
  if (vkAllocateCommandBuffers(im->device, &cbai, im->cmds.data()) != VK_SUCCESS) return nullptr;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateFence(im->device, &fci, nullptr, &im->fence) != VK_SUCCESS) return nullptr;

  auto make_pipe_dsl = [&](const uint32_t* spv, size_t bytes, VkDescriptorSetLayout dsl,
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
  auto make_dsl = [&](uint32_t nbuf, VkDescriptorSetLayout& dsl) -> bool {
    std::vector<VkDescriptorSetLayoutBinding> b(nbuf);
    for (uint32_t i = 0; i < nbuf; ++i) {
      b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.bindingCount = nbuf; dlci.pBindings = b.data();
    return vkCreateDescriptorSetLayout(im->device, &dlci, nullptr, &dsl) == VK_SUCCESS;
  };

  if (!make_dsl(2, im->dsl_xyb) || !make_dsl(3, im->dsl_tile) ||
      !make_pipe_dsl(kXybTransformSpv, sizeof(kXybTransformSpv), im->dsl_xyb, 4, im->pl_xyb, im->pipe_xyb) ||
      !make_pipe_dsl(kDownsample2xSpv, sizeof(kDownsample2xSpv), im->dsl_xyb, 16, im->pl_down, im->pipe_down) ||
      !make_pipe_dsl(kTileMetricsSpv, sizeof(kTileMetricsSpv), im->dsl_tile, 12, im->pl_tile, im->pipe_tile) ||
      !make_pipe_dsl(kSsimu2ScaleSpv, sizeof(kSsimu2ScaleSpv), im->dsl_tile, 16, im->pl_s2, im->pipe_s2)) {
    return nullptr;
  }

  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 48};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = 16; dpci.poolSizeCount = 1; dpci.pPoolSizes = &ps;
  if (vkCreateDescriptorPool(im->device, &dpci, nullptr, &im->dpool) != VK_SUCCESS) return nullptr;
  VkDescriptorSetLayout layouts[14] = {
      im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb,
      im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb, im->dsl_xyb,
      im->dsl_tile, im->dsl_tile};
  VkDescriptorSet sets[14]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = im->dpool; dsai.descriptorSetCount = 14; dsai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(im->device, &dsai, sets) != VK_SUCCESS) return nullptr;
  im->ds_xyb_src = sets[0]; im->ds_xyb_enc = sets[1];
  im->ds_down_0_src = sets[2]; im->ds_down_0_enc = sets[3];
  im->ds_down_ping_src[0] = sets[4]; im->ds_down_ping_src[1] = sets[5];
  im->ds_down_ping_enc[0] = sets[6]; im->ds_down_ping_enc[1] = sets[7];
  im->ds_xyb_ds_src[0] = sets[8]; im->ds_xyb_ds_src[1] = sets[9];
  im->ds_xyb_ds_enc[0] = sets[10]; im->ds_xyb_ds_enc[1] = sets[11];
  im->ds_tile = sets[12]; im->ds_s2 = sets[13];
  return std::unique_ptr<VulkanComputeEngine>(new VulkanComputeEngine(std::move(im)));
}

bool VulkanComputeEngine::upload_source_linear_rgb(const color::Image3F& src_rgb) {
  if (!is_available() || !impl_->ensure_capacity(src_rgb.width(), src_rgb.height(), 1)) return false;
  pack_linear_rgb(src_rgb, static_cast<float*>(impl_->stg_src_rgb.mapped));
  const uint32_t count = static_cast<uint32_t>(src_rgb.width() * src_rgb.height());
  const uint32_t offs[2] = {0, 0};

  VkCommandBuffer cmd = impl_->cmds[0];
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  VkBufferCopy cp{0, 0, impl_->img_stride};
  vkCmdCopyBuffer(cmd, impl_->stg_src_rgb.buf, impl_->dev_src_rgb.buf, 1, &cp);
  VkMemoryBarrier b1{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b1, 0, nullptr, 0, nullptr);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_src, 2, offs);
  vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count);
  vkCmdDispatch(cmd, (count + 255) / 256, 1, 1);
  vkEndCommandBuffer(cmd);
  if (!impl_->submit(true)) return false;
  impl_->res_w = src_rgb.width(); impl_->res_h = src_rgb.height();
  return true;
}

bool VulkanComputeEngine::linear_rgb_to_xyb_gpu(const color::Image3F& rgb, color::Image3F& out_xyb) {
  if (!upload_source_linear_rgb(rgb)) return false;
  VkCommandBuffer cmd = impl_->cmds[0];
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  VkBufferCopy cp{0, 0, impl_->img_stride};
  vkCmdCopyBuffer(cmd, impl_->dev_src_xyb.buf, impl_->stg_xyb_read.buf, 1, &cp);
  vkEndCommandBuffer(cmd);
  if (!impl_->submit(true)) return false;
  out_xyb.allocate(rgb.width(), rgb.height());
  const float* src = static_cast<const float*>(impl_->stg_xyb_read.mapped);
  const size_t n = static_cast<size_t>(rgb.width()) * rgb.height();
  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < rgb.height(); ++y) {
      std::memcpy(out_xyb.row(c, y), src + c * n + static_cast<size_t>(y) * rgb.width(),
                  static_cast<size_t>(rgb.width()) * sizeof(float));
    }
  }
  return true;
}

std::optional<GpuFrameMetrics> VulkanComputeEngine::evaluate_encode_against_resident_source(
    const color::Image3F& enc_rgb) {
  if (!is_available() || enc_rgb.width() != impl_->res_w || enc_rgb.height() != impl_->res_h) return std::nullopt;
  pack_linear_rgb(enc_rgb, static_cast<float*>(impl_->stg_enc_rgb.mapped));
  const uint32_t count = static_cast<uint32_t>(enc_rgb.width() * enc_rgb.height());
  const uint32_t tx = static_cast<uint32_t>((enc_rgb.width() + 15) / 16);
  const uint32_t ty = static_cast<uint32_t>((enc_rgb.height() + 15) / 16);
  const uint32_t tile_pc[3] = {static_cast<uint32_t>(enc_rgb.width()), static_cast<uint32_t>(enc_rgb.height()), tx};
  const uint32_t offs2[2] = {0, 0}, offs3[3] = {0, 0, 0};

  VkCommandBuffer cmd = impl_->cmds[0];
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  VkBufferCopy cp_in{0, 0, impl_->img_stride};
  vkCmdCopyBuffer(cmd, impl_->stg_enc_rgb.buf, impl_->dev_enc_rgb.buf, 1, &cp_in);
  VkMemoryBarrier b1{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b1, 0, nullptr, 0, nullptr);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_enc, 2, offs2);
  vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count);
  vkCmdDispatch(cmd, (count + 255) / 256, 1, 1);
  VkMemoryBarrier b2{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b2, 0, nullptr, 0, nullptr);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_tile);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_tile, 0, 1, &impl_->ds_tile, 3, offs3);
  vkCmdPushConstants(cmd, impl_->pl_tile, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, tile_pc);
  vkCmdDispatch(cmd, tx, ty, 1);
  VkMemoryBarrier b3{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b3, 0, nullptr, 0, nullptr);
  VkBufferCopy cp_out{0, 0, impl_->tile_stride};
  vkCmdCopyBuffer(cmd, impl_->dev_tiles.buf, impl_->stg_tiles.buf, 1, &cp_out);
  vkEndCommandBuffer(cmd);
  if (!impl_->submit(true)) return std::nullopt;
  return reduce_tiles(static_cast<const TileOutHost*>(impl_->stg_tiles.mapped), static_cast<size_t>(tx) * ty);
}

bool VulkanComputeEngine::begin_batch_staging(int num_pairs, int width, int height) {
  if (!is_available() || num_pairs <= 0 || width <= 0 || height <= 0) return false;
  if (impl_->pending_pairs > 0) (void)collect_batch_results();
  return impl_->ensure_capacity(width, height, num_pairs);
}

float* VulkanComputeEngine::batch_src_staging_ptr(int pair_idx) noexcept {
  if (!impl_ || !impl_->stg_src_rgb.mapped || pair_idx < 0 || pair_idx >= impl_->alloc_cap) return nullptr;
  return reinterpret_cast<float*>(static_cast<uint8_t*>(impl_->stg_src_rgb.mapped) +
                                  static_cast<VkDeviceSize>(pair_idx) * impl_->img_stride);
}

float* VulkanComputeEngine::batch_enc_staging_ptr(int pair_idx) noexcept {
  if (!impl_ || !impl_->stg_enc_rgb.mapped || pair_idx < 0 || pair_idx >= impl_->alloc_cap) return nullptr;
  return reinterpret_cast<float*>(static_cast<uint8_t*>(impl_->stg_enc_rgb.mapped) +
                                  static_cast<VkDeviceSize>(pair_idx) * impl_->img_stride);
}

bool VulkanComputeEngine::submit_staged_batch_async(int num_pairs, int width, int height) {
  if (!is_available() || num_pairs <= 0 || num_pairs > impl_->alloc_cap ||
      width != impl_->alloc_w || height != impl_->alloc_h) {
    return false;
  }
  const uint32_t count = static_cast<uint32_t>(width * height);
  const uint32_t tx = static_cast<uint32_t>((width + 15) / 16);
  const uint32_t ty = static_cast<uint32_t>((height + 15) / 16);
  const uint32_t tile_pc[3] = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), tx};
  const int pairs_per_slice = std::max(
      Impl::kPairsPerSlice, (num_pairs + Impl::kMaxCmdSlices - 1) / Impl::kMaxCmdSlices);
  const int num_slices = (num_pairs + pairs_per_slice - 1) / pairs_per_slice;
  const VkDeviceSize s2_pair_bytes =
      static_cast<VkDeviceSize>(impl_->s2_tiles_per_pair) * sizeof(S2TileHost);

  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VkMemoryBarrier b1{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  VkMemoryBarrier b2{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  VkMemoryBarrier b_rw{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
  VkMemoryBarrier b3{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};

  for (int sl = 0; sl < num_slices; ++sl) {
    const int p_beg = sl * pairs_per_slice;
    const int p_end = std::min(num_pairs, p_beg + pairs_per_slice);
    const int slice_pairs = p_end - p_beg;
    VkCommandBuffer cmd = impl_->cmds[static_cast<size_t>(sl)];
    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;

    const VkDeviceSize img_off = impl_->img_stride * p_beg;
    VkBufferCopy cp_img{img_off, img_off, impl_->img_stride * slice_pairs};
    vkCmdCopyBuffer(cmd, impl_->stg_src_rgb.buf, impl_->dev_src_rgb.buf, 1, &cp_img);
    vkCmdCopyBuffer(cmd, impl_->stg_enc_rgb.buf, impl_->dev_enc_rgb.buf, 1, &cp_img);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b1, 0, nullptr, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
    vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count);
    for (int p = p_beg; p < p_end; ++p) {
      const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
      const uint32_t o2[2] = {ioff, ioff};
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_src, 2, o2);
      vkCmdDispatch(cmd, (count + 255) / 256, 1, 1);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_enc, 2, o2);
      vkCmdDispatch(cmd, (count + 255) / 256, 1, 1);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b2, 0, nullptr, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_tile);
    vkCmdPushConstants(cmd, impl_->pl_tile, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, tile_pc);
    for (int p = p_beg; p < p_end; ++p) {
      const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
      const uint32_t toff = static_cast<uint32_t>(p * impl_->tile_stride);
      const uint32_t o3[3] = {ioff, ioff, toff};
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_tile, 0, 1, &impl_->ds_tile, 3, o3);
      vkCmdDispatch(cmd, tx, ty, 1);
    }

    // 6-scale SSIMULACRA2 pyramid on DEVICE_LOCAL VRAM (scale 0 reuses scale-0 XYB directly)
    if (impl_->s2_num_scales > 0) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_s2);
      for (int p = p_beg; p < p_end; ++p) {
        const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
        const uint32_t o3[3] = {ioff, ioff, 0u};
        const uint32_t s2_pc[4] = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), tx,
                                   static_cast<uint32_t>(p) * impl_->s2_tiles_per_pair};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_s2, 0, 1, &impl_->ds_s2, 3, o3);
        vkCmdPushConstants(cmd, impl_->pl_s2, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, s2_pc);
        vkCmdDispatch(cmd, tx, ty, 1);
      }

      for (int s = 1; s < impl_->s2_num_scales; ++s) {
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b_rw, 0, nullptr, 0, nullptr);
        const int dst_k = (s - 1) & 1;
        const uint32_t down_pc[4] = {static_cast<uint32_t>(impl_->s2_w[s - 1]),
                                     static_cast<uint32_t>(impl_->s2_h[s - 1]),
                                     static_cast<uint32_t>(impl_->s2_w[s]),
                                     static_cast<uint32_t>(impl_->s2_h[s])};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_down);
        vkCmdPushConstants(cmd, impl_->pl_down, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, down_pc);
        for (int p = p_beg; p < p_end; ++p) {
          const uint32_t doff = static_cast<uint32_t>(p * impl_->ds_stride);
          if (s == 1) {
            const uint32_t o2[2] = {static_cast<uint32_t>(p * impl_->img_stride), doff};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_down, 0, 1, &impl_->ds_down_0_src, 2, o2);
            vkCmdDispatch(cmd, impl_->s2_tx[s], impl_->s2_ty[s], 1);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_down, 0, 1, &impl_->ds_down_0_enc, 2, o2);
            vkCmdDispatch(cmd, impl_->s2_tx[s], impl_->s2_ty[s], 1);
          } else {
            const int src_k = (s - 2) & 1;
            const uint32_t o2[2] = {doff, doff};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_down, 0, 1, &impl_->ds_down_ping_src[src_k], 2, o2);
            vkCmdDispatch(cmd, impl_->s2_tx[s], impl_->s2_ty[s], 1);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_down, 0, 1, &impl_->ds_down_ping_enc[src_k], 2, o2);
            vkCmdDispatch(cmd, impl_->s2_tx[s], impl_->s2_ty[s], 1);
          }
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b2, 0, nullptr, 0, nullptr);
        const uint32_t count_s = static_cast<uint32_t>(impl_->s2_w[s] * impl_->s2_h[s]);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
        vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count_s);
        for (int p = p_beg; p < p_end; ++p) {
          const uint32_t o2[2] = {static_cast<uint32_t>(p * impl_->ds_stride),
                                  static_cast<uint32_t>(p * impl_->img_stride)};
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_ds_src[dst_k], 2, o2);
          vkCmdDispatch(cmd, (count_s + 255) / 256, 1, 1);
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_ds_enc[dst_k], 2, o2);
          vkCmdDispatch(cmd, (count_s + 255) / 256, 1, 1);
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b2, 0, nullptr, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_s2);
        for (int p = p_beg; p < p_end; ++p) {
          const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
          const uint32_t o3[3] = {ioff, ioff, 0u};
          const uint32_t s2_pc[4] = {static_cast<uint32_t>(impl_->s2_w[s]),
                                     static_cast<uint32_t>(impl_->s2_h[s]), impl_->s2_tx[s],
                                     static_cast<uint32_t>(p) * impl_->s2_tiles_per_pair + impl_->s2_tile_base[s]};
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_s2, 0, 1, &impl_->ds_s2, 3, o3);
          vkCmdPushConstants(cmd, impl_->pl_s2, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, s2_pc);
          vkCmdDispatch(cmd, impl_->s2_tx[s], impl_->s2_ty[s], 1);
        }
      }
    }

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &b3, 0, nullptr, 0, nullptr);
    const VkDeviceSize tile_off = impl_->tile_stride * p_beg;
    VkBufferCopy cp_out{tile_off, tile_off, impl_->tile_stride * slice_pairs};
    vkCmdCopyBuffer(cmd, impl_->dev_tiles.buf, impl_->stg_tiles.buf, 1, &cp_out);
    if (impl_->s2_tiles_per_pair > 0) {
      VkBufferCopy cp_s2{s2_pair_bytes * p_beg, s2_pair_bytes * p_beg, s2_pair_bytes * slice_pairs};
      vkCmdCopyBuffer(cmd, impl_->dev_s2_tiles.buf, impl_->stg_s2_tiles.buf, 1, &cp_s2);
    }
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return false;
  }

  // Submit each slice independently to create fine-grained WDDM DMA preemption boundaries.
  vkResetFences(impl_->device, 1, &impl_->fence);
  for (int sl = 0; sl < num_slices; ++sl) {
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &impl_->cmds[static_cast<size_t>(sl)];
    VkFence sig_fence = (sl + 1 == num_slices) ? impl_->fence : VK_NULL_HANDLE;
    if (vkQueueSubmit(impl_->queue, 1, &si, sig_fence) != VK_SUCCESS) {
      vkQueueWaitIdle(impl_->queue);
      return false;
    }
  }
  impl_->pending_pairs = num_pairs;
  impl_->pending_ntiles = static_cast<int>(tx * ty);
  return true;
}

bool VulkanComputeEngine::dispatch_batch_async(
    int num_pairs, int width, int height,
    const std::function<void(int pair_idx, float* src_rgb_dst, float* enc_rgb_dst)>& packer) {
  if (!begin_batch_staging(num_pairs, width, height)) return false;
  for (int p = 0; p < num_pairs; ++p) {
    packer(p, batch_src_staging_ptr(p), batch_enc_staging_ptr(p));
  }
  return submit_staged_batch_async(num_pairs, width, height);
}

std::vector<GpuFrameMetrics> VulkanComputeEngine::collect_batch_results() {
  std::vector<GpuFrameMetrics> out;
  if (!is_available() || impl_->pending_pairs <= 0) return out;
  const int n = impl_->pending_pairs;
  impl_->pending_pairs = 0;
  if (vkWaitForFences(impl_->device, 1, &impl_->fence, VK_TRUE, 5'000'000'000ULL) != VK_SUCCESS) return out;
  out.reserve(static_cast<size_t>(n));
  const auto* base = static_cast<const uint8_t*>(impl_->stg_tiles.mapped);
  const auto* s2_base = static_cast<const S2TileHost*>(impl_->stg_s2_tiles.mapped);
  for (int p = 0; p < n; ++p) {
    const auto* tiles = reinterpret_cast<const TileOutHost*>(base + p * impl_->tile_stride);
    auto m = reduce_tiles(tiles, static_cast<size_t>(impl_->pending_ntiles));
    if (impl_->s2_num_scales > 0) {
      reduce_ssimu2(s2_base + static_cast<size_t>(p) * impl_->s2_tiles_per_pair,
                    impl_->s2_num_scales, impl_->s2_w, impl_->s2_h,
                    impl_->s2_tx, impl_->s2_ty, impl_->s2_tile_base, m);
    }
    out.push_back(m);
  }
  return out;
}

}  // namespace fidelis::compute
