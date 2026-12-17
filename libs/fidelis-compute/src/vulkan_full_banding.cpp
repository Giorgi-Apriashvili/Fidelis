#include "vulkan_full_internal.hpp"

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#include <initializer_list>
#include <utility>

namespace fidelis::compute {

namespace {

alignas(4) constexpr uint32_t kBandJndSpv[] = {
#include "banding_jnd_spv.inc"
};
alignas(4) constexpr uint32_t kBandEvalSpv[] = {
#include "banding_eval_spv.inc"
};

}  // namespace

using namespace vkfull;

bool VulkanFullPipeline::Impl::init_banding_pipelines() {
  std::vector<VkDescriptorSetLayoutBinding> b7(7);
  for (uint32_t i = 0; i < 7; ++i) {
    b7[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  }
  VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  dlci.bindingCount = 7;
  dlci.pBindings = b7.data();
  if (vkCreateDescriptorSetLayout(device, &dlci, nullptr, &dsl_buf7) != VK_SUCCESS) return false;

  auto make_pipe = [&](const uint32_t* spv, size_t bytes, VkDescriptorSetLayout dsl,
                       uint32_t push_bytes, VkPipelineLayout& pl, VkPipeline& pipe) -> bool {
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1; plci.pSetLayouts = &dsl;
    plci.pushConstantRangeCount = 1; plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(device, &plci, nullptr, &pl) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = bytes; smci.pCode = spv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &smci, nullptr, &mod) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo pci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                 VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    pci.layout = pl;
    bool ok = (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe) == VK_SUCCESS);
    vkDestroyShaderModule(device, mod, nullptr);
    return ok;
  };

  if (!make_pipe(kBandJndSpv, sizeof(kBandJndSpv), dsl_buf3, sizeof(BandJndPush), pl_bjnd, pipe_bjnd) ||
      !make_pipe(kBandEvalSpv, sizeof(kBandEvalSpv), dsl_buf7, sizeof(BandEvalPush), pl_beval, pipe_beval)) {
    return false;
  }

  VkDescriptorSetLayout layouts[13] = {
      dsl_buf3, dsl_buf3,
      dsl_buf2, dsl_buf2, dsl_buf2,
      dsl_buf2, dsl_buf2, dsl_buf2,
      dsl_dyn2, dsl_dyn2, dsl_dyn2,
      dsl_buf7, dsl_buf7};
  VkDescriptorSet sets[13]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = dpool;
  dsai.descriptorSetCount = 13;
  dsai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(device, &dsai, sets) != VK_SUCCESS) return false;

  ds_bjnd_src = sets[0]; ds_bjnd_enc = sets[1];
  ds_bblur_h_raw = sets[2]; ds_bblur_v_s0 = sets[3]; ds_bblur_h_ds = sets[4];
  ds_bblur_v_s[0] = sets[5]; ds_bblur_v_s[1] = sets[6]; ds_bblur_v_s[2] = sets[7];
  ds_bdown[0] = sets[8]; ds_bdown[1] = sets[9]; ds_bdown[2] = sets[10];
  ds_beval_src = sets[11]; ds_beval_enc = sets[12];
  return true;
}

void VulkanFullPipeline::Impl::destroy_banding_resources() {
  if (!device) return;
  stg_band_src.destroy(device);
  stg_band_enc.destroy(device);
  dev_band_jraw.destroy(device);
  dev_band_nits.destroy(device);
  dev_band_ds.destroy(device);
  for (int s = 0; s < 4; ++s) dev_band_s[s].destroy(device);
  dev_band_src_tiles.destroy(device);
  dev_band_enc_tiles.destroy(device);
  if (pipe_bjnd) { vkDestroyPipeline(device, pipe_bjnd, nullptr); pipe_bjnd = VK_NULL_HANDLE; }
  if (pl_bjnd) { vkDestroyPipelineLayout(device, pl_bjnd, nullptr); pl_bjnd = VK_NULL_HANDLE; }
  if (pipe_beval) { vkDestroyPipeline(device, pipe_beval, nullptr); pipe_beval = VK_NULL_HANDLE; }
  if (pl_beval) { vkDestroyPipelineLayout(device, pl_beval, nullptr); pl_beval = VK_NULL_HANDLE; }
  if (dsl_buf7) { vkDestroyDescriptorSetLayout(device, dsl_buf7, nullptr); dsl_buf7 = VK_NULL_HANDLE; }
}

bool VulkanFullPipeline::Impl::ensure_banding_capacity(int w, int h, int new_cap, VramTracker* tracker) {
  band_num_scales = 1;
  band_w[0] = w; band_h[0] = h;
  for (int s = 1; s < 4; ++s) {
    const int dw = std::max(1, band_w[s - 1] / 2);
    const int dh = std::max(1, band_h[s - 1] / 2);
    band_w[s] = dw; band_h[s] = dh;
    if (dw >= 16 && dh >= 16) band_num_scales = s + 1;
    else break;
  }
  for (int s = band_num_scales; s < 4; ++s) {
    band_w[s] = 1; band_h[s] = 1;
  }

  const VkDeviceSize tot_btiles = std::max<VkDeviceSize>(
      256, static_cast<VkDeviceSize>(ntiles16) * new_cap * sizeof(metrics::BandingTileStats));
  const VkBufferUsageFlags stg_u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  const VkBufferUsageFlags dev_u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                   VK_BUFFER_USAGE_TRANSFER_DST_BIT;

  if (!create_buffer(phys, device, tot_btiles, stg_u, false, stg_band_src, tracker) ||
      !create_buffer(phys, device, tot_btiles, stg_u, false, stg_band_enc, tracker) ||
      !create_buffer(phys, device, plane_bytes * 3, dev_u, true, dev_band_jraw, tracker) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_band_nits, tracker) ||
      !create_buffer(phys, device, ds_stride, dev_u, true, dev_band_ds, tracker) ||
      !create_buffer(phys, device, tot_btiles, dev_u, true, dev_band_src_tiles, tracker) ||
      !create_buffer(phys, device, tot_btiles, dev_u, true, dev_band_enc_tiles, tracker)) {
    return false;
  }
  for (int s = 0; s < 4; ++s) {
    VkDeviceSize min_cells = (s == 1)
                                 ? static_cast<VkDeviceSize>(std::max(1, w / 4) * std::max(1, h / 4))
                                 : 0;
    VkDeviceSize floats = std::max(static_cast<VkDeviceSize>(band_w[s]) * band_h[s] * 3, min_cells);
    const VkDeviceSize sb = std::max<VkDeviceSize>(256, align_up(floats * sizeof(float), min_align));
    if (!create_buffer(phys, device, sb, dev_u, true, dev_band_s[s], tracker)) return false;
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

  bind_static(ds_bjnd_src, {dev_src_rgb.buf, dev_band_jraw.buf, dev_band_nits.buf});
  bind_static(ds_bjnd_enc, {dev_enc_rgb.buf, dev_band_jraw.buf, dev_band_nits.buf});
  bind_static(ds_bblur_h_raw, {dev_band_jraw.buf, dev_blur_tmp.buf});
  bind_static(ds_bblur_v_s0, {dev_blur_tmp.buf, dev_band_s[0].buf});
  bind_static(ds_bblur_h_ds, {dev_band_ds.buf, dev_blur_tmp.buf});
  for (int s = 1; s < 4; ++s) {
    bind_static(ds_bblur_v_s[s - 1], {dev_blur_tmp.buf, dev_band_s[s].buf});
    bind_dyn(ds_bdown[s - 1], dev_band_s[s - 1].buf, dev_band_s[s - 1].size, dev_band_ds.buf, dev_band_ds.size);
  }
  bind_static(ds_beval_src, {dev_band_jraw.buf, dev_band_nits.buf, dev_band_s[0].buf, dev_band_s[1].buf,
                             dev_band_s[2].buf, dev_band_s[3].buf, dev_band_src_tiles.buf});
  bind_static(ds_beval_enc, {dev_band_jraw.buf, dev_band_nits.buf, dev_band_s[0].buf, dev_band_s[1].buf,
                             dev_band_s[2].buf, dev_band_s[3].buf, dev_band_enc_tiles.buf});
  return true;
}

void VulkanFullPipeline::Impl::record_banding_frame(bool is_src, uint32_t frame_idx,
                                                    float nit_scale, float black_nits) {
  VkMemoryBarrier b_c2c{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
  VkMemoryBarrier b_crw{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};

  BandJndPush jp{plane_floats, frame_idx * img_floats, 0u, 0u, nit_scale, black_nits};
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_bjnd);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_bjnd, 0, 1,
                          is_src ? &ds_bjnd_src : &ds_bjnd_enc, 0, nullptr);
  vkCmdPushConstants(cmd, pl_bjnd, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(jp), &jp);
  vkCmdDispatch(cmd, (plane_floats + 255u) / 256u, 1, 1);
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       0, 1, &b_c2c, 0, nullptr, 0, nullptr);

  BandEvalPush ep{};
  ep.w0 = static_cast<uint32_t>(band_w[0]); ep.h0 = static_cast<uint32_t>(band_h[0]);
  ep.num_scales = 0u;
  ep.tiles_x = tile16_x;
  ep.tile_out_off = frame_idx * ntiles16 * 8u;
  const uint32_t cx_n = ep.w0 / 4u;
  const uint32_t cy_n = ep.h0 / 4u;
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_beval);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_beval, 0, 1,
                          is_src ? &ds_beval_src : &ds_beval_enc, 0, nullptr);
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

}  // namespace fidelis::compute
