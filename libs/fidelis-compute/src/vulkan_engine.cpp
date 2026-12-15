#include "fidelis/compute/vulkan_engine.hpp"

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#include <vulkan/vulkan.h>

#include <algorithm>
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

struct TileOutHost {
  float l1_sum, l4_sum, src_var_y, enc_var_y, tile_rms, valid_px, pad0, pad1;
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

bool create_host_buffer(VkPhysicalDevice phys, VkDevice dev, VkDeviceSize bytes, GpuBuffer& out) {
  out.destroy(dev);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<VkDeviceSize>(bytes, 256);
  bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(dev, &bi, nullptr, &out.buf) != VK_SUCCESS) return false;
  VkMemoryRequirements mr{};
  vkGetBufferMemoryRequirements(dev, out.buf, &mr);
  uint32_t mt = find_mem_type(phys, mr.memoryTypeBits,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (mt == UINT32_MAX) return false;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size;
  ai.memoryTypeIndex = mt;
  if (vkAllocateMemory(dev, &ai, nullptr, &out.mem) != VK_SUCCESS) return false;
  if (vkBindBufferMemory(dev, out.buf, out.mem, 0) != VK_SUCCESS) return false;
  if (vkMapMemory(dev, out.mem, 0, bi.size, 0, &out.mapped) != VK_SUCCESS) return false;
  out.size = bi.size;
  return true;
}

void pack_image3f(const color::Image3F& img, float* dst) {
  const size_t n = static_cast<size_t>(img.width()) * img.height();
  for (int c = 0; c < 3; ++c) {
    float* plane_dst = dst + c * n;
    for (int y = 0; y < img.height(); ++y) {
      std::memcpy(plane_dst + static_cast<size_t>(y) * img.width(), img.row(c, y),
                  static_cast<size_t>(img.width()) * sizeof(float));
    }
  }
}

void unpack_image3f(const float* src, color::Image3F& img) {
  const size_t n = static_cast<size_t>(img.width()) * img.height();
  for (int c = 0; c < 3; ++c) {
    const float* plane_src = src + c * n;
    for (int y = 0; y < img.height(); ++y) {
      std::memcpy(img.row(c, y), plane_src + static_cast<size_t>(y) * img.width(),
                  static_cast<size_t>(img.width()) * sizeof(float));
    }
  }
}

}  // namespace

struct VulkanComputeEngine::Impl {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t q_family = 0;
  std::string dev_name;

  VkCommandPool cmd_pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;

  VkDescriptorSetLayout dsl_xyb = VK_NULL_HANDLE;
  VkPipelineLayout pl_xyb = VK_NULL_HANDLE;
  VkPipeline pipe_xyb = VK_NULL_HANDLE;

  VkDescriptorSetLayout dsl_tile = VK_NULL_HANDLE;
  VkPipelineLayout pl_tile = VK_NULL_HANDLE;
  VkPipeline pipe_tile = VK_NULL_HANDLE;

  VkDescriptorPool dpool = VK_NULL_HANDLE;
  VkDescriptorSet ds_xyb_src = VK_NULL_HANDLE;
  VkDescriptorSet ds_xyb_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_tile = VK_NULL_HANDLE;

  GpuBuffer rgb_stage, src_xyb, enc_xyb, tile_out;
  int alloc_w = 0, alloc_h = 0;
  int res_w = 0, res_h = 0;

  ~Impl() {
    if (device) {
      vkDeviceWaitIdle(device);
      rgb_stage.destroy(device);
      src_xyb.destroy(device);
      enc_xyb.destroy(device);
      tile_out.destroy(device);
      if (dpool) vkDestroyDescriptorPool(device, dpool, nullptr);
      if (pipe_xyb) vkDestroyPipeline(device, pipe_xyb, nullptr);
      if (pl_xyb) vkDestroyPipelineLayout(device, pl_xyb, nullptr);
      if (dsl_xyb) vkDestroyDescriptorSetLayout(device, dsl_xyb, nullptr);
      if (pipe_tile) vkDestroyPipeline(device, pipe_tile, nullptr);
      if (pl_tile) vkDestroyPipelineLayout(device, pl_tile, nullptr);
      if (dsl_tile) vkDestroyDescriptorSetLayout(device, dsl_tile, nullptr);
      if (fence) vkDestroyFence(device, fence, nullptr);
      if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
  }

  bool ensure_buffers(int w, int h) {
    if (w == alloc_w && h == alloc_h && rgb_stage.buf != VK_NULL_HANDLE) return true;
    const VkDeviceSize img_bytes = static_cast<VkDeviceSize>(w) * h * 3 * sizeof(float);
    const uint32_t tx = (w + 15) / 16, ty = (h + 15) / 16;
    const VkDeviceSize tile_bytes = static_cast<VkDeviceSize>(tx) * ty * sizeof(TileOutHost);
    if (!create_host_buffer(phys, device, img_bytes, rgb_stage) ||
        !create_host_buffer(phys, device, img_bytes, src_xyb) ||
        !create_host_buffer(phys, device, img_bytes, enc_xyb) ||
        !create_host_buffer(phys, device, tile_bytes, tile_out)) {
      return false;
    }
    auto bind2 = [&](VkDescriptorSet ds, const GpuBuffer& b0, const GpuBuffer& b1) {
      VkDescriptorBufferInfo info[2] = {{b0.buf, 0, b0.size}, {b1.buf, 0, b1.size}};
      VkWriteDescriptorSet wr[2]{};
      for (int i = 0; i < 2; ++i) {
        wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info[i], nullptr};
      }
      vkUpdateDescriptorSets(device, 2, wr, 0, nullptr);
    };
    bind2(ds_xyb_src, rgb_stage, src_xyb);
    bind2(ds_xyb_enc, rgb_stage, enc_xyb);
    VkDescriptorBufferInfo tinfo[3] = {
        {src_xyb.buf, 0, src_xyb.size}, {enc_xyb.buf, 0, enc_xyb.size}, {tile_out.buf, 0, tile_out.size}};
    VkWriteDescriptorSet twr[3]{};
    for (int i = 0; i < 3; ++i) {
      twr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_tile, static_cast<uint32_t>(i),
                0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &tinfo[i], nullptr};
    }
    vkUpdateDescriptorSets(device, 3, twr, 0, nullptr);
    alloc_w = w; alloc_h = h;
    return true;
  }

  bool submit_and_wait() {
    vkResetFences(device, 1, &fence);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (vkQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) return false;
    return vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ULL) == VK_SUCCESS;
  }
};

VulkanComputeEngine::VulkanComputeEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanComputeEngine::~VulkanComputeEngine() = default;
bool VulkanComputeEngine::is_available() const noexcept { return impl_ && impl_->device != VK_NULL_HANDLE; }
std::string VulkanComputeEngine::device_name() const { return impl_ ? impl_->dev_name : "None"; }

std::unique_ptr<VulkanComputeEngine> VulkanComputeEngine::try_create() {
  auto im = std::make_unique<Impl>();
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Fidelis";
  app.apiVersion = VK_API_VERSION_1_3;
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
      if (qps[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) {
        int sc = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 100 : 10;
        if (sc > best_score) {
          best_score = sc;
          im->phys = pd;
          im->q_family = qi;
          im->dev_name = props.deviceName;
        }
        break;
      }
    }
  }
  if (!im->phys) return nullptr;

  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = im->q_family;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  if (vkCreateDevice(im->phys, &dci, nullptr, &im->device) != VK_SUCCESS) return nullptr;
  vkGetDeviceQueue(im->device, im->q_family, 0, &im->queue);

  VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cpci.queueFamilyIndex = im->q_family;
  if (vkCreateCommandPool(im->device, &cpci, nullptr, &im->cmd_pool) != VK_SUCCESS) return nullptr;
  VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = im->cmd_pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(im->device, &cbai, &im->cmd) != VK_SUCCESS) return nullptr;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateFence(im->device, &fci, nullptr, &im->fence) != VK_SUCCESS) return nullptr;

  auto make_pipe = [&](const uint32_t* spv, size_t bytes, uint32_t nbuf, uint32_t push_bytes,
                       VkDescriptorSetLayout& dsl, VkPipelineLayout& pl, VkPipeline& pipe) -> bool {
    std::vector<VkDescriptorSetLayoutBinding> b(nbuf);
    for (uint32_t i = 0; i < nbuf; ++i) {
      b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.bindingCount = nbuf;
    dlci.pBindings = b.data();
    if (vkCreateDescriptorSetLayout(im->device, &dlci, nullptr, &dsl) != VK_SUCCESS) return false;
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

  if (!make_pipe(kXybTransformSpv, sizeof(kXybTransformSpv), 2, 4, im->dsl_xyb, im->pl_xyb, im->pipe_xyb) ||
      !make_pipe(kTileMetricsSpv, sizeof(kTileMetricsSpv), 3, 12, im->dsl_tile, im->pl_tile, im->pipe_tile)) {
    return nullptr;
  }

  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 12};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = 4; dpci.poolSizeCount = 1; dpci.pPoolSizes = &ps;
  if (vkCreateDescriptorPool(im->device, &dpci, nullptr, &im->dpool) != VK_SUCCESS) return nullptr;
  VkDescriptorSetLayout layouts[3] = {im->dsl_xyb, im->dsl_xyb, im->dsl_tile};
  VkDescriptorSet sets[3]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = im->dpool; dsai.descriptorSetCount = 3; dsai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(im->device, &dsai, sets) != VK_SUCCESS) return nullptr;
  im->ds_xyb_src = sets[0]; im->ds_xyb_enc = sets[1]; im->ds_tile = sets[2];

  return std::unique_ptr<VulkanComputeEngine>(new VulkanComputeEngine(std::move(im)));
}

bool VulkanComputeEngine::upload_source_linear_rgb(const color::Image3F& src_rgb) {
  if (!is_available() || !impl_->ensure_buffers(src_rgb.width(), src_rgb.height())) return false;
  pack_image3f(src_rgb, static_cast<float*>(impl_->rgb_stage.mapped));
  uint32_t count = static_cast<uint32_t>(src_rgb.width() * src_rgb.height());
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  vkBeginCommandBuffer(impl_->cmd, &bi);
  vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
  vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_src, 0, nullptr);
  vkCmdPushConstants(impl_->cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count);
  vkCmdDispatch(impl_->cmd, (count + 255) / 256, 1, 1);
  vkEndCommandBuffer(impl_->cmd);
  if (!impl_->submit_and_wait()) return false;
  impl_->res_w = src_rgb.width();
  impl_->res_h = src_rgb.height();
  return true;
}

bool VulkanComputeEngine::linear_rgb_to_xyb_gpu(const color::Image3F& rgb, color::Image3F& out_xyb) {
  if (!upload_source_linear_rgb(rgb)) return false;
  out_xyb.allocate(rgb.width(), rgb.height());
  unpack_image3f(static_cast<const float*>(impl_->src_xyb.mapped), out_xyb);
  return true;
}

std::optional<GpuFrameMetrics> VulkanComputeEngine::evaluate_encode_against_resident_source(
    const color::Image3F& enc_rgb) {
  if (!is_available() || enc_rgb.width() != impl_->res_w || enc_rgb.height() != impl_->res_h) {
    return std::nullopt;
  }
  pack_image3f(enc_rgb, static_cast<float*>(impl_->rgb_stage.mapped));
  uint32_t count = static_cast<uint32_t>(enc_rgb.width() * enc_rgb.height());
  uint32_t tx = static_cast<uint32_t>((enc_rgb.width() + 15) / 16);
  uint32_t ty = static_cast<uint32_t>((enc_rgb.height() + 15) / 16);
  uint32_t tile_pc[3] = {static_cast<uint32_t>(enc_rgb.width()), static_cast<uint32_t>(enc_rgb.height()), tx};

  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  vkBeginCommandBuffer(impl_->cmd, &bi);
  vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
  vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_enc, 0, nullptr);
  vkCmdPushConstants(impl_->cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count);
  vkCmdDispatch(impl_->cmd, (count + 255) / 256, 1, 1);

  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(impl_->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);

  vkCmdBindPipeline(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_tile);
  vkCmdBindDescriptorSets(impl_->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_tile, 0, 1, &impl_->ds_tile, 0, nullptr);
  vkCmdPushConstants(impl_->cmd, impl_->pl_tile, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, tile_pc);
  vkCmdDispatch(impl_->cmd, tx, ty, 1);
  vkEndCommandBuffer(impl_->cmd);
  if (!impl_->submit_and_wait()) return std::nullopt;

  const auto* tiles = static_cast<const TileOutHost*>(impl_->tile_out.mapped);
  const size_t ntiles = static_cast<size_t>(tx) * ty;
  double l1 = 0.0, l4 = 0.0, sv = 0.0, ev = 0.0, peak = 0.0, px = 0.0;
  for (size_t i = 0; i < ntiles; ++i) {
    l1 += tiles[i].l1_sum;
    l4 += tiles[i].l4_sum;
    sv += tiles[i].src_var_y;
    ev += tiles[i].enc_var_y;
    peak = std::max(peak, static_cast<double>(tiles[i].tile_rms));
    px += tiles[i].valid_px;
  }
  GpuFrameMetrics out;
  out.xyb_l1_mean = px > 0.0 ? l1 / px : 0.0;
  out.xyb_l4_norm = px > 0.0 ? std::pow(l4 / px, 0.25) : 0.0;
  out.peak_tile_rms = peak;
  out.y_var_retention = sv > 1e-8 ? std::sqrt(ev / sv) : 1.0;
  return out;
}

}  // namespace fidelis::compute
