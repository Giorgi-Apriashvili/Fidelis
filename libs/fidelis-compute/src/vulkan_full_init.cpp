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

#include <format>
#include <initializer_list>
#include <utility>

namespace fidelis::compute {

namespace {

alignas(4) constexpr uint32_t kXybSpv[] = {
#include "xyb_transform_spv.inc"
};
alignas(4) constexpr uint32_t kDownSpv[] = {
#include "downsample_2x_spv.inc"
};
alignas(4) constexpr uint32_t kSsimu2Spv[] = {
#include "ssimu2_scale_spv.inc"
};
alignas(4) constexpr uint32_t kColorSpv[] = {
#include "color_to_rgb_dkl_spv.inc"
};
alignas(4) constexpr uint32_t kBlurSpv[] = {
#include "blur_1d_spv.inc"
};
alignas(4) constexpr uint32_t kGrainLumaSpv[] = {
#include "grain_luma_spv.inc"
};
alignas(4) constexpr uint32_t kGrainTilesSpv[] = {
#include "grain_tiles_spv.inc"
};
alignas(4) constexpr uint32_t kCvTempSpv[] = {
#include "cvvdp_temporal_spv.inc"
};
alignas(4) constexpr uint32_t kCvDiffSpv[] = {
#include "cvvdp_band_diff_spv.inc"
};
alignas(4) constexpr uint32_t kCvEvalSpv[] = {
#include "cvvdp_band_eval_spv.inc"
};
alignas(4) constexpr uint32_t kBuMaskSpv[] = {
#include "butteraugli_mask_spv.inc"
};
alignas(4) constexpr uint32_t kBuEvalSpv[] = {
#include "butteraugli_eval_spv.inc"
};

}  // namespace

using namespace vkfull;

void VulkanFullPipeline::Impl::destroy_buffers() {
  if (!device) return;
  stg_raw.destroy(device); stg_bu_tiles.destroy(device); stg_s2_tiles.destroy(device);
  stg_grain_src.destroy(device); stg_grain_enc.destroy(device); stg_cvvdp.destroy(device);
  dev_raw.destroy(device); dev_src_rgb.destroy(device); dev_enc_rgb.destroy(device);
  dev_src_xyb.destroy(device); dev_enc_xyb.destroy(device);
  dev_ds_src[0].destroy(device); dev_ds_src[1].destroy(device);
  dev_ds_enc[0].destroy(device); dev_ds_enc[1].destroy(device);
  dev_bu_slf.destroy(device); dev_bu_elf.destroy(device);
  dev_bu_tiles.destroy(device); dev_s2_tiles.destroy(device);
  dev_src_dkl.destroy(device); dev_enc_dkl.destroy(device);
  dev_dkl_rot_tmp.destroy(device); dev_enc_carry_dkl.destroy(device);
  dev_src_mask.destroy(device); dev_src_hf.destroy(device);
  dev_enc_hf.destroy(device); dev_enc_carry_hf.destroy(device);
  dev_grain_src.destroy(device); dev_grain_enc.destroy(device);
  dev_perc.destroy(device); dev_lin.destroy(device);
  dev_g1.destroy(device); dev_g2.destroy(device); dev_g4.destroy(device); dev_blur_tmp.destroy(device);
  dev_cv_pyr[0].destroy(device); dev_cv_pyr[1].destroy(device);
  dev_cv_bdiff.destroy(device); dev_cv_mraw.destroy(device); dev_cv_mblur.destroy(device);
  dev_cvvdp.destroy(device);
  stg_band_src.destroy(device); stg_band_enc.destroy(device);
  dev_band_jraw.destroy(device); dev_band_nits.destroy(device); dev_band_ds.destroy(device);
  for (int s = 0; s < 4; ++s) dev_band_s[s].destroy(device);
  dev_band_src_tiles.destroy(device); dev_band_enc_tiles.destroy(device);
}

VulkanFullPipeline::Impl::~Impl() {
  if (device) {
    vkDeviceWaitIdle(device);
    destroy_buffers();
    destroy_banding_resources();
    if (dpool) vkDestroyDescriptorPool(device, dpool, nullptr);
    auto dp = [&](VkPipeline& p, VkPipelineLayout& pl) {
      if (p) vkDestroyPipeline(device, p, nullptr);
      if (pl) vkDestroyPipelineLayout(device, pl, nullptr);
    };
    dp(pipe_xyb, pl_xyb); dp(pipe_down, pl_down); dp(pipe_s2, pl_s2);
    dp(pipe_color, pl_color); dp(pipe_blur, pl_blur); dp(pipe_gluma, pl_gluma);
    dp(pipe_gtiles, pl_gtiles); dp(pipe_cvtemp, pl_cvtemp);
    dp(pipe_cvdiff, pl_cvdiff); dp(pipe_cveval, pl_cveval);
    dp(pipe_bumask, pl_bumask); dp(pipe_bueval, pl_bueval);
    if (dsl_dyn2) vkDestroyDescriptorSetLayout(device, dsl_dyn2, nullptr);
    if (dsl_dyn3) vkDestroyDescriptorSetLayout(device, dsl_dyn3, nullptr);
    if (dsl_buf2) vkDestroyDescriptorSetLayout(device, dsl_buf2, nullptr);
    if (dsl_buf3) vkDestroyDescriptorSetLayout(device, dsl_buf3, nullptr);
    if (dsl_buf4) vkDestroyDescriptorSetLayout(device, dsl_buf4, nullptr);
    if (dsl_buf5) vkDestroyDescriptorSetLayout(device, dsl_buf5, nullptr);
    if (dsl_buf6) vkDestroyDescriptorSetLayout(device, dsl_buf6, nullptr);
    if (dsl_buf11) vkDestroyDescriptorSetLayout(device, dsl_buf11, nullptr);
    if (fence) vkDestroyFence(device, fence, nullptr);
    if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
    vkDestroyDevice(device, nullptr);
  }
  if (instance) vkDestroyInstance(instance, nullptr);
}

bool VulkanFullPipeline::Impl::submit_and_wait() {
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

bool VulkanFullPipeline::Impl::ensure_capacity(int w, int h, int cap, int n_enc, VkDeviceSize raw_stride) {
  const VkDeviceSize aligned_raw = align_up(std::max<VkDeviceSize>(raw_stride, 256), 256);
  if (w == alloc_w && h == alloc_h && cap <= alloc_cap && n_enc <= alloc_enc &&
      aligned_raw <= alloc_raw_stride && dev_src_rgb.buf != VK_NULL_HANDLE) {
    return true;
  }
  vkDeviceWaitIdle(device);
  const int new_cap = (w == alloc_w && h == alloc_h) ? std::max(cap, alloc_cap) : cap;
  const int new_enc = (w == alloc_w && h == alloc_h) ? std::max(n_enc, alloc_enc) : n_enc;
  const VkDeviceSize new_raw_stride =
      (w == alloc_w && h == alloc_h) ? std::max(aligned_raw, alloc_raw_stride) : aligned_raw;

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
  tile32_x = static_cast<uint32_t>((w + 31) / 32);
  tile32_y = static_cast<uint32_t>((h + 31) / 32);
  ntiles32 = tile32_x * tile32_y;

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
    sw = std::max(1, sw / 2); sh = std::max(1, sh / 2);
  }

  cv_num_bands = 0; cv_tiles_per_ch = 0;
  int cw = w, ch = h;
  for (int b = 0; b < 5; ++b) {
    if (cw < 8 || ch < 8) break;
    cv_w[b] = cw; cv_h[b] = ch;
    cv_tx[b] = static_cast<uint32_t>((cw + 15) / 16);
    cv_ty[b] = static_cast<uint32_t>((ch + 15) / 16);
    cv_tile_base[b] = cv_tiles_per_ch;
    cv_tiles_per_ch += cv_tx[b] * cv_ty[b];
    ++cv_num_bands;
    if (cw / 2 < 8 || ch / 2 < 8) break;
    cw /= 2; ch /= 2;
  }

  const VkDeviceSize tot_raw = new_raw_stride * new_cap;
  const VkDeviceSize tot_img = img_stride * new_cap;
  const VkDeviceSize tot_ds = ds_stride * new_cap;
  const VkDeviceSize tot_bu =
      std::max<VkDeviceSize>(256, static_cast<VkDeviceSize>(ntiles16) * 2 * new_cap * sizeof(float));
  const VkDeviceSize tot_s2 = std::max<VkDeviceSize>(
      256, static_cast<VkDeviceSize>(s2_tiles_per_pair) * new_cap * sizeof(S2TileHost));
  const VkDeviceSize tot_gtiles =
      std::max<VkDeviceSize>(256, static_cast<VkDeviceSize>(ntiles32) * new_cap * sizeof(GrainTileOutHost));
  const VkDeviceSize tot_cv = std::max<VkDeviceSize>(
      256, static_cast<VkDeviceSize>(cv_tiles_per_ch) * 4 * new_cap * sizeof(float));

  const VkBufferUsageFlags stg_u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  const VkBufferUsageFlags dev_u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                   VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VramTracker trk{max_ssbo_range, vram_budget_override, 0};
  auto fail_oom = [&]() {
    destroy_buffers();
    alloc_w = alloc_h = alloc_cap = alloc_enc = 0;
    alloc_raw_stride = 0;
    last_status = GpuEvalStatus::OutOfVram;
    last_error = std::format(
        "Insufficient GPU VRAM on '{}' for {}x{} (batch={}); retry with --backend cpu",
        dev_name, w, h, new_cap);
    return false;
  };

  if (!create_buffer(phys, device, tot_raw, stg_u, false, stg_raw, &trk) ||
      !create_buffer(phys, device, tot_bu, stg_u, false, stg_bu_tiles, &trk) ||
      !create_buffer(phys, device, tot_s2, stg_u, false, stg_s2_tiles, &trk) ||
      !create_buffer(phys, device, tot_gtiles, stg_u, false, stg_grain_src, &trk) ||
      !create_buffer(phys, device, tot_gtiles, stg_u, false, stg_grain_enc, &trk) ||
      !create_buffer(phys, device, tot_cv, stg_u, false, stg_cvvdp, &trk) ||
      !create_buffer(phys, device, tot_raw, dev_u, true, dev_raw, &trk) ||
      !create_buffer(phys, device, tot_img, dev_u, true, dev_src_rgb, &trk) ||
      !create_buffer(phys, device, tot_img, dev_u, true, dev_enc_rgb, &trk) ||
      !create_buffer(phys, device, tot_img, dev_u, true, dev_src_xyb, &trk) ||
      !create_buffer(phys, device, tot_img, dev_u, true, dev_enc_xyb, &trk) ||
      !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_src[0], &trk) ||
      !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_src[1], &trk) ||
      !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_enc[0], &trk) ||
      !create_buffer(phys, device, tot_ds, dev_u, true, dev_ds_enc[1], &trk) ||
      !create_buffer(phys, device, plane_bytes * 3, dev_u, true, dev_bu_slf, &trk) ||
      !create_buffer(phys, device, plane_bytes * 3, dev_u, true, dev_bu_elf, &trk) ||
      !create_buffer(phys, device, tot_bu, dev_u, true, dev_bu_tiles, &trk) ||
      !create_buffer(phys, device, tot_s2, dev_u, true, dev_s2_tiles, &trk) ||
      !create_buffer(phys, device, img_stride * (3 + new_cap), dev_u, true, dev_src_dkl, &trk) ||
      !create_buffer(phys, device, img_stride * (3 + new_cap), dev_u, true, dev_enc_dkl, &trk) ||
      !create_buffer(phys, device, img_stride * 3, dev_u, true, dev_dkl_rot_tmp, &trk) ||
      !create_buffer(phys, device, img_stride * 3 * new_enc, dev_u, true, dev_enc_carry_dkl, &trk) ||
      !create_buffer(phys, device, n * sizeof(uint32_t) * new_cap, dev_u, true, dev_src_mask, &trk) ||
      !create_buffer(phys, device, plane_bytes * (1 + new_cap), dev_u, true, dev_src_hf, &trk) ||
      !create_buffer(phys, device, plane_bytes * (1 + new_cap), dev_u, true, dev_enc_hf, &trk) ||
      !create_buffer(phys, device, plane_bytes * new_enc, dev_u, true, dev_enc_carry_hf, &trk) ||
      !create_buffer(phys, device, tot_gtiles, dev_u, true, dev_grain_src, &trk) ||
      !create_buffer(phys, device, tot_gtiles, dev_u, true, dev_grain_enc, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_perc, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_lin, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_g1, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_g2, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_g4, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_blur_tmp, &trk) ||
      !create_buffer(phys, device, img_stride, dev_u, true, dev_cv_pyr[0], &trk) ||
      !create_buffer(phys, device, img_stride, dev_u, true, dev_cv_pyr[1], &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_cv_bdiff, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_cv_mraw, &trk) ||
      !create_buffer(phys, device, plane_bytes, dev_u, true, dev_cv_mblur, &trk) ||
      !create_buffer(phys, device, tot_cv, dev_u, true, dev_cvvdp, &trk)) {
    return fail_oom();
  }

  auto bind_dyn = [&](VkDescriptorSet ds, std::initializer_list<std::pair<VkBuffer, VkDeviceSize>> list) {
    std::vector<VkDescriptorBufferInfo> infos;
    std::vector<VkWriteDescriptorSet> writes;
    infos.reserve(list.size()); writes.reserve(list.size());
    for (const auto& [buf, rng] : list) infos.push_back({buf, 0, rng});
    for (size_t i = 0; i < infos.size(); ++i) {
      writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, static_cast<uint32_t>(i),
                        0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &infos[i], nullptr});
    }
    vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
  };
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

  bind_dyn(ds_xyb_src, {{dev_src_rgb.buf, img_stride}, {dev_src_xyb.buf, img_stride}});
  bind_dyn(ds_xyb_enc, {{dev_enc_rgb.buf, img_stride}, {dev_enc_xyb.buf, img_stride}});
  bind_dyn(ds_down_0_src, {{dev_src_rgb.buf, img_stride}, {dev_ds_src[0].buf, ds_stride}});
  bind_dyn(ds_down_0_enc, {{dev_enc_rgb.buf, img_stride}, {dev_ds_enc[0].buf, ds_stride}});
  bind_dyn(ds_down_ping_src[0], {{dev_ds_src[0].buf, ds_stride}, {dev_ds_src[1].buf, ds_stride}});
  bind_dyn(ds_down_ping_src[1], {{dev_ds_src[1].buf, ds_stride}, {dev_ds_src[0].buf, ds_stride}});
  bind_dyn(ds_down_ping_enc[0], {{dev_ds_enc[0].buf, ds_stride}, {dev_ds_enc[1].buf, ds_stride}});
  bind_dyn(ds_down_ping_enc[1], {{dev_ds_enc[1].buf, ds_stride}, {dev_ds_enc[0].buf, ds_stride}});
  bind_dyn(ds_xyb_ds_src[0], {{dev_ds_src[0].buf, ds_stride}, {dev_src_xyb.buf, img_stride}});
  bind_dyn(ds_xyb_ds_src[1], {{dev_ds_src[1].buf, ds_stride}, {dev_src_xyb.buf, img_stride}});
  bind_dyn(ds_xyb_ds_enc[0], {{dev_ds_enc[0].buf, ds_stride}, {dev_enc_xyb.buf, img_stride}});
  bind_dyn(ds_xyb_ds_enc[1], {{dev_ds_enc[1].buf, ds_stride}, {dev_enc_xyb.buf, img_stride}});
  bind_dyn(ds_s2, {{dev_src_xyb.buf, img_stride}, {dev_enc_xyb.buf, img_stride}, {dev_s2_tiles.buf, tot_s2}});
  bind_dyn(ds_cv_down[0], {{dev_cv_pyr[0].buf, img_stride}, {dev_cv_pyr[1].buf, img_stride}});
  bind_dyn(ds_cv_down[1], {{dev_cv_pyr[1].buf, img_stride}, {dev_cv_pyr[0].buf, img_stride}});

  bind_static(ds_color_src, {dev_raw.buf, dev_src_rgb.buf, dev_src_dkl.buf});
  bind_static(ds_color_enc, {dev_raw.buf, dev_enc_rgb.buf, dev_enc_dkl.buf});
  bind_static(ds_gluma_src, {dev_src_rgb.buf, dev_perc.buf, dev_lin.buf});
  bind_static(ds_gluma_enc, {dev_enc_rgb.buf, dev_perc.buf, dev_lin.buf});
  bind_static(ds_blur_h_perc, {dev_perc.buf, dev_blur_tmp.buf});
  bind_static(ds_blur_v_g1, {dev_blur_tmp.buf, dev_g1.buf});
  bind_static(ds_blur_v_g2, {dev_blur_tmp.buf, dev_g2.buf});
  bind_static(ds_blur_v_g4, {dev_blur_tmp.buf, dev_g4.buf});
  bind_static(ds_blur_h_cv, {dev_cv_mraw.buf, dev_blur_tmp.buf});
  bind_static(ds_blur_v_cv, {dev_blur_tmp.buf, dev_cv_mblur.buf});
  bind_static(ds_blur_h_sxyb, {dev_src_xyb.buf, dev_blur_tmp.buf});
  bind_static(ds_blur_v_slf, {dev_blur_tmp.buf, dev_bu_slf.buf});
  bind_static(ds_blur_h_exyb, {dev_enc_xyb.buf, dev_blur_tmp.buf});
  bind_static(ds_blur_v_elf, {dev_blur_tmp.buf, dev_bu_elf.buf});
  bind_static(ds_grain_src, {dev_perc.buf, dev_lin.buf, dev_g1.buf, dev_g2.buf, dev_g4.buf,
                             dev_src_mask.buf, dev_src_hf.buf, dev_src_hf.buf, dev_src_hf.buf,
                             dev_src_hf.buf, dev_grain_src.buf});
  bind_static(ds_grain_enc, {dev_perc.buf, dev_lin.buf, dev_g1.buf, dev_g2.buf, dev_g4.buf,
                             dev_src_mask.buf, dev_enc_hf.buf, dev_src_hf.buf, dev_src_hf.buf,
                             dev_enc_hf.buf, dev_grain_enc.buf});
  bind_static(ds_cv_temp, {dev_src_dkl.buf, dev_enc_dkl.buf, dev_cv_pyr[0].buf});
  bind_static(ds_cv_bdiff[0], {dev_cv_pyr[0].buf, dev_cv_pyr[1].buf, dev_cv_bdiff.buf, dev_cv_mraw.buf});
  bind_static(ds_cv_bdiff[1], {dev_cv_pyr[1].buf, dev_cv_pyr[0].buf, dev_cv_bdiff.buf, dev_cv_mraw.buf});
  bind_static(ds_cv_eval[0], {dev_cv_pyr[0].buf, dev_cv_bdiff.buf, dev_cv_mblur.buf, dev_cvvdp.buf});
  bind_static(ds_cv_eval[1], {dev_cv_pyr[1].buf, dev_cv_bdiff.buf, dev_cv_mblur.buf, dev_cvvdp.buf});
  bind_static(ds_bu_mask, {dev_src_xyb.buf, dev_bu_slf.buf, dev_enc_xyb.buf, dev_bu_elf.buf, dev_cv_mraw.buf});
  bind_static(ds_bu_eval, {dev_src_xyb.buf, dev_bu_slf.buf, dev_enc_xyb.buf, dev_bu_elf.buf, dev_cv_mblur.buf, dev_bu_tiles.buf});

  if (!ensure_banding_capacity(w, h, new_cap, &trk)) return fail_oom();
  alloc_w = w; alloc_h = h; alloc_cap = new_cap; alloc_enc = new_enc;
  alloc_raw_stride = new_raw_stride;
  last_status = GpuEvalStatus::Ok;
  last_error.clear();
  return true;
}

void VulkanFullPipeline::Impl::record_blur(VkDescriptorSet ds_h, VkDescriptorSet ds_v, uint32_t w, uint32_t h,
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

VulkanFullPipeline::VulkanFullPipeline(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanFullPipeline::~VulkanFullPipeline() = default;
bool VulkanFullPipeline::is_available() const noexcept { return impl_ && impl_->device != VK_NULL_HANDLE; }
std::string VulkanFullPipeline::device_name() const { return impl_ ? impl_->dev_name : "None"; }
bool VulkanFullPipeline::uses_dedicated_async_queue() const noexcept {
  return impl_ && impl_->async_compute_queue;
}
int VulkanFullPipeline::max_batch_frames(int width, int height) const noexcept {
  const int64_t px = static_cast<int64_t>(width) * height;
  return (px > 2'200'000) ? 4 : 8;
}
GpuEvalStatus VulkanFullPipeline::last_error_status() const noexcept {
  return impl_ ? impl_->last_status : GpuEvalStatus::FatalError;
}
std::string VulkanFullPipeline::last_error_message() const {
  return (impl_ && !impl_->last_error.empty()) ? impl_->last_error
                                               : "Vulkan full GPU pipeline error";
}
void VulkanFullPipeline::set_vram_budget_override_for_test(uint64_t max_device_local_bytes) noexcept {
  if (!impl_) return;
  impl_->vram_budget_override = static_cast<VkDeviceSize>(max_device_local_bytes);
  if (impl_->device) {
    vkDeviceWaitIdle(impl_->device);
    impl_->destroy_buffers();
    impl_->alloc_w = impl_->alloc_h = impl_->alloc_cap = impl_->alloc_enc = 0;
    impl_->alloc_raw_stride = 0;
  }
}
int VulkanFullPipeline::reserve_for_stream(int width, int height, int desired_batch,
                                           int num_encodes, size_t max_raw_bytes) {
  if (!is_available() || width <= 0 || height <= 0 || num_encodes <= 0) return 0;
  int cap = std::max(1, desired_batch);
  while (cap >= 1) {
    if (impl_->ensure_capacity(width, height, cap, num_encodes, static_cast<VkDeviceSize>(max_raw_bytes))) {
      return cap;
    }
    cap = (cap > 1) ? (cap / 2) : 0;
  }
  return 0;
}
void VulkanFullPipeline::reset_temporal_state() noexcept {
  if (!impl_) return;
  impl_->band_src_temp.reset();
  for (auto& s : impl_->band_enc_temp) s.reset();
}

std::unique_ptr<VulkanFullPipeline> VulkanFullPipeline::try_create(bool allow_software) {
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
    for (uint32_t i = 0; i < nbuf; ++i) {
      b[i] = {i, dtype, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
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
      !make_dsl(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, im->dsl_dyn3) ||
      !make_dsl(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf2) ||
      !make_dsl(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf3) ||
      !make_dsl(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf4) ||
      !make_dsl(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf5) ||
      !make_dsl(6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf6) ||
      !make_dsl(11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, im->dsl_buf11) ||
      !make_pipe(kXybSpv, sizeof(kXybSpv), im->dsl_dyn2, 4, im->pl_xyb, im->pipe_xyb) ||
      !make_pipe(kDownSpv, sizeof(kDownSpv), im->dsl_dyn2, 16, im->pl_down, im->pipe_down) ||
      !make_pipe(kSsimu2Spv, sizeof(kSsimu2Spv), im->dsl_dyn3, 16, im->pl_s2, im->pipe_s2) ||
      !make_pipe(kColorSpv, sizeof(kColorSpv), im->dsl_buf3, sizeof(ColorPush), im->pl_color, im->pipe_color) ||
      !make_pipe(kBlurSpv, sizeof(kBlurSpv), im->dsl_buf2, sizeof(BlurPush), im->pl_blur, im->pipe_blur) ||
      !make_pipe(kGrainLumaSpv, sizeof(kGrainLumaSpv), im->dsl_buf3, sizeof(GrainLumaPush), im->pl_gluma, im->pipe_gluma) ||
      !make_pipe(kGrainTilesSpv, sizeof(kGrainTilesSpv), im->dsl_buf11, sizeof(GrainTilesPush), im->pl_gtiles, im->pipe_gtiles) ||
      !make_pipe(kCvTempSpv, sizeof(kCvTempSpv), im->dsl_buf3, sizeof(CvTempPush), im->pl_cvtemp, im->pipe_cvtemp) ||
      !make_pipe(kCvDiffSpv, sizeof(kCvDiffSpv), im->dsl_buf4, sizeof(CvDiffPush), im->pl_cvdiff, im->pipe_cvdiff) ||
      !make_pipe(kCvEvalSpv, sizeof(kCvEvalSpv), im->dsl_buf4, sizeof(CvEvalPush), im->pl_cveval, im->pipe_cveval) ||
      !make_pipe(kBuMaskSpv, sizeof(kBuMaskSpv), im->dsl_buf5, sizeof(BuMaskPush), im->pl_bumask, im->pipe_bumask) ||
      !make_pipe(kBuEvalSpv, sizeof(kBuEvalSpv), im->dsl_buf6, sizeof(BuEvalPush), im->pl_bueval, im->pipe_bueval)) {
    return nullptr;
  }

  VkDescriptorPoolSize ps[2] = {
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 80},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 200}};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = 80; dpci.poolSizeCount = 2; dpci.pPoolSizes = ps;
  if (vkCreateDescriptorPool(im->device, &dpci, nullptr, &im->dpool) != VK_SUCCESS) return nullptr;

  VkDescriptorSetLayout layouts[38] = {
      im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2,
      im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2, im->dsl_dyn2,
      im->dsl_dyn3, im->dsl_dyn2, im->dsl_dyn2,
      im->dsl_buf3, im->dsl_buf3, im->dsl_buf3, im->dsl_buf3,
      im->dsl_buf2, im->dsl_buf2, im->dsl_buf2, im->dsl_buf2, im->dsl_buf2, im->dsl_buf2,
      im->dsl_buf2, im->dsl_buf2, im->dsl_buf2, im->dsl_buf2,
      im->dsl_buf11, im->dsl_buf11, im->dsl_buf3,
      im->dsl_buf4, im->dsl_buf4, im->dsl_buf4, im->dsl_buf4,
      im->dsl_buf5, im->dsl_buf6};
  VkDescriptorSet sets[38]{};
  VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dsai.descriptorPool = im->dpool; dsai.descriptorSetCount = 38; dsai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(im->device, &dsai, sets) != VK_SUCCESS) return nullptr;

  im->ds_xyb_src = sets[0]; im->ds_xyb_enc = sets[1];
  im->ds_down_0_src = sets[2]; im->ds_down_0_enc = sets[3];
  im->ds_down_ping_src[0] = sets[4]; im->ds_down_ping_src[1] = sets[5];
  im->ds_down_ping_enc[0] = sets[6]; im->ds_down_ping_enc[1] = sets[7];
  im->ds_xyb_ds_src[0] = sets[8]; im->ds_xyb_ds_src[1] = sets[9];
  im->ds_xyb_ds_enc[0] = sets[10]; im->ds_xyb_ds_enc[1] = sets[11];
  im->ds_s2 = sets[12];
  im->ds_cv_down[0] = sets[13]; im->ds_cv_down[1] = sets[14];
  im->ds_color_src = sets[15]; im->ds_color_enc = sets[16];
  im->ds_gluma_src = sets[17]; im->ds_gluma_enc = sets[18];
  im->ds_blur_h_perc = sets[19]; im->ds_blur_v_g1 = sets[20];
  im->ds_blur_v_g2 = sets[21]; im->ds_blur_v_g4 = sets[22];
  im->ds_blur_h_cv = sets[23]; im->ds_blur_v_cv = sets[24];
  im->ds_blur_h_sxyb = sets[25]; im->ds_blur_v_slf = sets[26];
  im->ds_blur_h_exyb = sets[27]; im->ds_blur_v_elf = sets[28];
  im->ds_grain_src = sets[29]; im->ds_grain_enc = sets[30];
  im->ds_cv_temp = sets[31];
  im->ds_cv_bdiff[0] = sets[32]; im->ds_cv_bdiff[1] = sets[33];
  im->ds_cv_eval[0] = sets[34]; im->ds_cv_eval[1] = sets[35];
  im->ds_bu_mask = sets[36]; im->ds_bu_eval = sets[37];
  if (!im->init_banding_pipelines()) return nullptr;

  return std::unique_ptr<VulkanFullPipeline>(new VulkanFullPipeline(std::move(im)));
}

}  // namespace fidelis::compute
