#include "vulkan_full_internal.hpp"

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#include <stdexcept>

namespace fidelis::compute {

using namespace vkfull;

bool VulkanFullPipeline::evaluate_batch(
    int count, int total_prev, int frame_stride,
    const core::CropRect& src_crop,
    const std::vector<core::PlanarFrame>& raw_src_frames,
    const core::VideoMetadata& src_meta,
    const std::vector<std::vector<core::PlanarFrame>>& raw_enc_frames,
    const std::vector<core::VideoMetadata>& enc_metas,
    const metrics::CvvdpConfig& cvvdp_cfg,
    core::ThreadPool& pool,
    std::vector<metrics::GrainRegime>& out_source_regimes,
    std::vector<std::vector<FullGpuFrameResult>>& out_results) {
  const int n_enc = static_cast<int>(raw_enc_frames.size());
  if (!is_available() || count <= 0 || n_enc <= 0) return false;
  const int w = src_crop.width, h = src_crop.height;
  if (w <= 0 || h <= 0) return false;

  // Determine worst-case packed planar bytes across source (cropped) and all encodes
  auto crop_if_needed = [&](const core::PlanarFrame& sf, core::PlanarFrame& view_hold) -> const core::PlanarFrame* {
    if (src_crop.x == 0 && src_crop.y == 0 && src_crop.width == sf.width() && src_crop.height == sf.height()) {
      return &sf;
    }
    auto v = sf.cropped_view(src_crop);
    if (!v.has_value()) return nullptr;
    view_hold = std::move(*v);
    return &view_hold;
  };
  core::PlanarFrame tmp_view;
  const core::PlanarFrame* s0 = crop_if_needed(raw_src_frames[0], tmp_view);
  if (!s0) return false;
  VkDeviceSize max_raw = packed_planar_bytes(*s0);
  for (int e = 0; e < n_enc; ++e) {
    max_raw = std::max(max_raw, packed_planar_bytes(raw_enc_frames[static_cast<size_t>(e)][0]));
  }
  if (!impl_->ensure_capacity(w, h, count, n_enc, max_raw)) return false;

  const VkDeviceSize raw_stride = impl_->alloc_raw_stride;
  const uint32_t n_px = impl_->plane_floats;
  const uint32_t tx16 = impl_->tile16_x, ty16 = impl_->tile16_y;
  const uint32_t tx32 = impl_->tile32_x, ty32 = impl_->tile32_y;
  const bool band_is_hdr = (cvvdp_cfg.transfer == core::ColorTransfer::PQ_HDR10 ||
                            cvvdp_cfg.transfer == core::ColorTransfer::HLG);
  const float band_nit_scale = band_is_hdr ? -100.0f : cvvdp_cfg.peak_nits;
  if (total_prev == 0) {
    impl_->band_src_temp.reset();
    impl_->band_enc_temp.assign(static_cast<size_t>(n_enc), metrics::BandingTemporalState{});
  } else if (impl_->band_enc_temp.size() != static_cast<size_t>(n_enc)) {
    impl_->band_enc_temp.resize(static_cast<size_t>(n_enc));
  }
  VkCommandBuffer cmd = impl_->cmd;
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
  VkMemoryBarrier b_t2t{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};

  // === Step A: Source batch upload -> Color (RGB+DKL) -> Grain precompute ===
  std::vector<ColorPush> src_color_pcs(static_cast<size_t>(count));
  auto* raw_dst = static_cast<uint8_t*>(impl_->stg_raw.mapped);
  pool.parallel_for(count, [&](int b, int) {
    core::PlanarFrame view;
    const core::PlanarFrame* active = crop_if_needed(raw_src_frames[static_cast<size_t>(b)], view);
    if (!active) throw std::runtime_error("Invalid crop view in GPU pipeline");
    const uint32_t fbase = static_cast<uint32_t>(static_cast<VkDeviceSize>(b) * raw_stride);
    uint32_t p0 = 0, p1 = 0, p2 = 0;
    pack_planar_frame(*active, raw_dst + fbase, p0, p1, p2);
    src_color_pcs[static_cast<size_t>(b)] = make_color_push(
        *active, src_meta, cvvdp_cfg, fbase, p0, p1, p2,
        static_cast<uint32_t>(b) * impl_->img_floats,
        static_cast<uint32_t>(3 + b) * impl_->img_floats);
  });

  if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;
  VkBufferCopy cp_raw{0, 0, raw_stride * count};
  vkCmdCopyBuffer(cmd, impl_->stg_raw.buf, impl_->dev_raw.buf, 1, &cp_raw);
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       0, 1, &b_t2c, 0, nullptr, 0, nullptr);

  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_color);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_color, 0, 1, &impl_->ds_color_src, 0, nullptr);
  for (int b = 0; b < count; ++b) {
    vkCmdPushConstants(cmd, impl_->pl_color, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       sizeof(ColorPush), &src_color_pcs[static_cast<size_t>(b)]);
    vkCmdDispatch(cmd, tx16, ty16, 1);
  }
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       0, 1, &b_c2c, 0, nullptr, 0, nullptr);

  for (int b = 0; b < count; ++b) {
    GrainLumaPush lp{n_px, static_cast<uint32_t>(b) * impl_->img_floats, 0u, 0u};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_gluma);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_gluma, 0, 1, &impl_->ds_gluma_src, 0, nullptr);
    vkCmdPushConstants(cmd, impl_->pl_gluma, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(lp), &lp);
    vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g1, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1.0f);
    impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g2, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 2.2f);
    impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g4, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 4.5f);

    GrainTilesPush gp{};
    gp.width = static_cast<uint32_t>(w); gp.height = static_cast<uint32_t>(h);
    gp.tiles_x = tx32; gp.mode = 0u;
    gp.mask_off = static_cast<uint32_t>(b) * n_px;
    gp.hf_out_off = static_cast<uint32_t>(1 + b) * n_px;
    gp.tile_out_off = static_cast<uint32_t>(b) * impl_->ntiles32 * 8u;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_gtiles);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_gtiles, 0, 1, &impl_->ds_grain_src, 0, nullptr);
    vkCmdPushConstants(cmd, impl_->pl_gtiles, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gp), &gp);
    vkCmdDispatch(cmd, tx32, ty32, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_crw, 0, nullptr, 0, nullptr);
    impl_->record_banding_frame(true, static_cast<uint32_t>(b), band_nit_scale, cvvdp_cfg.black_nits);
  }

  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       0, 1, &b_c2t, 0, nullptr, 0, nullptr);
  VkBufferCopy cp_gsrc{0, 0, static_cast<VkDeviceSize>(impl_->ntiles32) * count * sizeof(GrainTileOutHost)};
  vkCmdCopyBuffer(cmd, impl_->dev_grain_src.buf, impl_->stg_grain_src.buf, 1, &cp_gsrc);
  VkBufferCopy cp_bsrc{0, 0, static_cast<VkDeviceSize>(impl_->ntiles16) * count * sizeof(metrics::BandingTileStats)};
  vkCmdCopyBuffer(cmd, impl_->dev_band_src_tiles.buf, impl_->stg_band_src.buf, 1, &cp_bsrc);
  if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return false;
  if (!impl_->submit_and_wait()) return false;

  std::vector<SrcGrainFrameCache> src_grain(static_cast<size_t>(count));
  out_source_regimes.resize(static_cast<size_t>(count));
  const auto* gsrc_ptr = static_cast<const GrainTileOutHost*>(impl_->stg_grain_src.mapped);
  for (int b = 0; b < count; ++b) {
    parse_src_grain_tiles(gsrc_ptr + static_cast<size_t>(b) * impl_->ntiles32,
                          impl_->ntiles32, src_grain[static_cast<size_t>(b)]);
    out_source_regimes[static_cast<size_t>(b)] = src_grain[static_cast<size_t>(b)].regime;
  }

  // === Step B: Per-encode full GPU evaluation (Color + SSIMU2 + Butteraugli + Grain + CVVDP + Banding) ===
  out_results.resize(static_cast<size_t>(n_enc));
  const float fps_scale = static_cast<float>(std::clamp(cvvdp_cfg.fps / 24.0, 0.7, 1.6));
  const uint32_t zero2[2] = {0u, 0u};
  const metrics::BandingTemporalState band_src_start = impl_->band_src_temp;
  metrics::BandingTemporalState band_src_end = band_src_start;
  const auto* bsrc_base = static_cast<const metrics::BandingTileStats*>(impl_->stg_band_src.mapped);

  for (int e = 0; e < n_enc; ++e) {
    std::vector<ColorPush> enc_color_pcs(static_cast<size_t>(count));
    pool.parallel_for(count, [&](int b, int) {
      const auto& ef = raw_enc_frames[static_cast<size_t>(e)][static_cast<size_t>(b)];
      const uint32_t fbase = static_cast<uint32_t>(static_cast<VkDeviceSize>(b) * raw_stride);
      uint32_t p0 = 0, p1 = 0, p2 = 0;
      pack_planar_frame(ef, raw_dst + fbase, p0, p1, p2);
      enc_color_pcs[static_cast<size_t>(b)] = make_color_push(
          ef, enc_metas[static_cast<size_t>(e)], cvvdp_cfg, fbase, p0, p1, p2,
          static_cast<uint32_t>(b) * impl_->img_floats,
          static_cast<uint32_t>(3 + b) * impl_->img_floats);
    });

    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return false;
    vkCmdCopyBuffer(cmd, impl_->stg_raw.buf, impl_->dev_raw.buf, 1, &cp_raw);
    if (total_prev > 0) {
      VkBufferCopy cp_cdkl{static_cast<VkDeviceSize>(e) * 3 * impl_->img_stride, 0, 3 * impl_->img_stride};
      vkCmdCopyBuffer(cmd, impl_->dev_enc_carry_dkl.buf, impl_->dev_enc_dkl.buf, 1, &cp_cdkl);
      VkBufferCopy cp_chf{static_cast<VkDeviceSize>(e) * impl_->plane_bytes, 0, impl_->plane_bytes};
      vkCmdCopyBuffer(cmd, impl_->dev_enc_carry_hf.buf, impl_->dev_enc_hf.buf, 1, &cp_chf);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_t2c, 0, nullptr, 0, nullptr);

    // 1. Encode Color -> LinearRGB + DKL
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_color);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_color, 0, 1, &impl_->ds_color_enc, 0, nullptr);
    for (int b = 0; b < count; ++b) {
      vkCmdPushConstants(cmd, impl_->pl_color, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                         sizeof(ColorPush), &enc_color_pcs[static_cast<size_t>(b)]);
      vkCmdDispatch(cmd, tx16, ty16, 1);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    // 2. Scale-0 XYB + Butteraugli + 6-scale SSIMULACRA2
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
    vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n_px);
    for (int p = 0; p < count; ++p) {
      const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
      const uint32_t o2[2] = {ioff, ioff};
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_src, 2, o2);
      vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_enc, 2, o2);
      vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b_c2c, 0, nullptr, 0, nullptr);

    // Exact Butteraugli matching CPU butteraugli.cpp (sigma=1.5 LF + sigma=2.0 mutual mask blur)
    for (int p = 0; p < count; ++p) {
      const uint32_t xyb_off = static_cast<uint32_t>(p) * impl_->img_floats;
      for (uint32_t c = 0; c < 3u; ++c) {
        impl_->record_blur(impl_->ds_blur_h_sxyb, impl_->ds_blur_v_slf,
                           static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1.5f,
                           xyb_off + c * n_px, c * n_px);
        impl_->record_blur(impl_->ds_blur_h_exyb, impl_->ds_blur_v_elf,
                           static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1.5f,
                           xyb_off + c * n_px, c * n_px);
      }
      BuMaskPush mp{n_px, xyb_off, xyb_off};
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_bumask);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_bumask, 0, 1, &impl_->ds_bu_mask, 0, nullptr);
      vkCmdPushConstants(cmd, impl_->pl_bumask, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mp), &mp);
      vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_c2c, 0, nullptr, 0, nullptr);

      impl_->record_blur(impl_->ds_blur_h_cv, impl_->ds_blur_v_cv,
                         static_cast<uint32_t>(w), static_cast<uint32_t>(h), 2.0f, 0u, 0u);

      BuEvalPush bep{static_cast<uint32_t>(w), static_cast<uint32_t>(h), tx16,
                     xyb_off, xyb_off, static_cast<uint32_t>(p) * impl_->ntiles16 * 2u};
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_bueval);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_bueval, 0, 1, &impl_->ds_bu_eval, 0, nullptr);
      vkCmdPushConstants(cmd, impl_->pl_bueval, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(bep), &bep);
      vkCmdDispatch(cmd, tx16, ty16, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_crw, 0, nullptr, 0, nullptr);
    }

    if (impl_->s2_num_scales > 0) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_s2);
      for (int p = 0; p < count; ++p) {
        const uint32_t ioff = static_cast<uint32_t>(p * impl_->img_stride);
        const uint32_t o3[3] = {ioff, ioff, 0u};
        const uint32_t s2_pc[4] = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), tx16,
                                   static_cast<uint32_t>(p) * impl_->s2_tiles_per_pair};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_s2, 0, 1, &impl_->ds_s2, 3, o3);
        vkCmdPushConstants(cmd, impl_->pl_s2, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, s2_pc);
        vkCmdDispatch(cmd, tx16, ty16, 1);
      }
      for (int s = 1; s < impl_->s2_num_scales; ++s) {
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &b_crw, 0, nullptr, 0, nullptr);
        const int dst_k = (s - 1) & 1;
        const uint32_t down_pc[4] = {static_cast<uint32_t>(impl_->s2_w[s - 1]),
                                     static_cast<uint32_t>(impl_->s2_h[s - 1]),
                                     static_cast<uint32_t>(impl_->s2_w[s]),
                                     static_cast<uint32_t>(impl_->s2_h[s])};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_down);
        vkCmdPushConstants(cmd, impl_->pl_down, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, down_pc);
        for (int p = 0; p < count; ++p) {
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
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &b_c2c, 0, nullptr, 0, nullptr);
        const uint32_t count_s = static_cast<uint32_t>(impl_->s2_w[s] * impl_->s2_h[s]);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_xyb);
        vkCmdPushConstants(cmd, impl_->pl_xyb, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &count_s);
        for (int p = 0; p < count; ++p) {
          const uint32_t o2[2] = {static_cast<uint32_t>(p * impl_->ds_stride),
                                  static_cast<uint32_t>(p * impl_->img_stride)};
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_ds_src[dst_k], 2, o2);
          vkCmdDispatch(cmd, (count_s + 255u) / 256u, 1, 1);
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_xyb, 0, 1, &impl_->ds_xyb_ds_enc[dst_k], 2, o2);
          vkCmdDispatch(cmd, (count_s + 255u) / 256u, 1, 1);
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &b_c2c, 0, nullptr, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_s2);
        for (int p = 0; p < count; ++p) {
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

    // 3. Encode Grain + Consecutive-Frame Temporal Grain Refresh
    for (int b = 0; b < count; ++b) {
      GrainLumaPush lp{n_px, static_cast<uint32_t>(b) * impl_->img_floats, 0u, 0u};
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_gluma);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_gluma, 0, 1, &impl_->ds_gluma_enc, 0, nullptr);
      vkCmdPushConstants(cmd, impl_->pl_gluma, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(lp), &lp);
      vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_c2c, 0, nullptr, 0, nullptr);

      impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g1, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1.0f);
      impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g2, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 2.2f);
      impl_->record_blur(impl_->ds_blur_h_perc, impl_->ds_blur_v_g4, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 4.5f);

      const bool has_prev = (frame_stride == 1) && ((total_prev + b) > 0);
      GrainTilesPush gp{};
      gp.width = static_cast<uint32_t>(w); gp.height = static_cast<uint32_t>(h);
      gp.tiles_x = tx32; gp.mode = has_prev ? 3u : 1u;
      gp.mask_off = static_cast<uint32_t>(b) * n_px;
      gp.hf_out_off = static_cast<uint32_t>(1 + b) * n_px;
      gp.cur_src_hf_off = static_cast<uint32_t>(1 + b) * n_px;
      gp.prev_src_hf_off = static_cast<uint32_t>(b) * n_px;
      gp.prev_enc_hf_off = static_cast<uint32_t>(b) * n_px;
      gp.tile_out_off = static_cast<uint32_t>(b) * impl_->ntiles32 * 8u;
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_gtiles);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_gtiles, 0, 1, &impl_->ds_grain_enc, 0, nullptr);
      vkCmdPushConstants(cmd, impl_->pl_gtiles, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gp), &gp);
      vkCmdDispatch(cmd, tx32, ty32, 1);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &b_crw, 0, nullptr, 0, nullptr);
      impl_->record_banding_frame(false, static_cast<uint32_t>(b), band_nit_scale, cvvdp_cfg.black_nits);
    }

    // 4. 4-Channel x 5-Band Spatio-Temporal CVVDP
    for (int b = 0; b < count; ++b) {
      const uint32_t sl0 = static_cast<uint32_t>(dkl_slot_for(total_prev, b, 0)) * impl_->img_floats;
      const uint32_t sl1 = static_cast<uint32_t>(dkl_slot_for(total_prev, b, 1)) * impl_->img_floats;
      const uint32_t sl2 = static_cast<uint32_t>(dkl_slot_for(total_prev, b, 2)) * impl_->img_floats;
      const uint32_t sl3 = static_cast<uint32_t>(dkl_slot_for(total_prev, b, 3)) * impl_->img_floats;
      for (int ch = 0; ch < 4; ++ch) {
        CvTempPush tp{n_px, static_cast<uint32_t>(ch), sl0, sl1, sl2, sl3, sl0, sl1, sl2, sl3};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_cvtemp);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_cvtemp, 0, 1, &impl_->ds_cv_temp, 0, nullptr);
        vkCmdPushConstants(cmd, impl_->pl_cvtemp, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(tp), &tp);
        vkCmdDispatch(cmd, (n_px + 255u) / 256u, 1, 1);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &b_c2c, 0, nullptr, 0, nullptr);

        for (int band = 0; band < impl_->cv_num_bands; ++band) {
          const int cur_k = band & 1;
          const bool last_band = (band + 1 == impl_->cv_num_bands);
          const uint32_t bw = static_cast<uint32_t>(impl_->cv_w[band]);
          const uint32_t bh = static_cast<uint32_t>(impl_->cv_h[band]);
          const uint32_t dw = last_band ? 1u : static_cast<uint32_t>(impl_->cv_w[band + 1]);
          const uint32_t dh = last_band ? 1u : static_cast<uint32_t>(impl_->cv_h[band + 1]);

          if (!last_band) {
            const uint32_t down_pc[4] = {bw, bh, dw, dh};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_down);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_down, 0, 1,
                                    &impl_->ds_cv_down[cur_k], 2, zero2);
            vkCmdPushConstants(cmd, impl_->pl_down, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, down_pc);
            vkCmdDispatch(cmd, impl_->cv_tx[band + 1], impl_->cv_ty[band + 1], 1);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &b_c2c, 0, nullptr, 0, nullptr);
          }

          CvDiffPush dp{bw, bh, dw, dh, last_band ? 1u : 0u};
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_cvdiff);
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_cvdiff, 0, 1,
                                  &impl_->ds_cv_bdiff[cur_k], 0, nullptr);
          vkCmdPushConstants(cmd, impl_->pl_cvdiff, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dp), &dp);
          vkCmdDispatch(cmd, impl_->cv_tx[band], impl_->cv_ty[band], 1);
          vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &b_c2c, 0, nullptr, 0, nullptr);

          impl_->record_blur(impl_->ds_blur_h_cv, impl_->ds_blur_v_cv, bw, bh, 1.5f);

          const float cpd = cvvdp_cfg.ppd / static_cast<float>(1 << (band + 1));
          const float cpd_c = std::max(cpd, 0.25f);
          float csf_gain = 1.0f;
          if (ch == 0) {
            csf_gain = 18.0f * std::exp(-0.085f * cpd);
          } else if (ch == 1) {
            csf_gain = 24.0f * fps_scale * std::exp(-0.18f * cpd) *
                       (0.65f + 0.35f * std::min(cpd / 2.0f, 1.0f));
          } else if (ch == 2) {
            csf_gain = 95.0f * std::exp(-0.26f * cpd);
          } else {
            csf_gain = 32.0f * std::exp(-0.32f * cpd);
          }

          CvEvalPush ep{};
          ep.w = bw; ep.h = bh; ep.tiles_x = impl_->cv_tx[band];
          ep.ch_kind = static_cast<uint32_t>(ch);
          ep.tile_out_off = static_cast<uint32_t>(b * 4 + ch) * impl_->cv_tiles_per_ch + impl_->cv_tile_base[band];
          ep.csf_gain = csf_gain;
          ep.cpd_c = cpd_c;
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pipe_cveval);
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->pl_cveval, 0, 1,
                                  &impl_->ds_cv_eval[cur_k], 0, nullptr);
          vkCmdPushConstants(cmd, impl_->pl_cveval, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ep), &ep);
          vkCmdDispatch(cmd, impl_->cv_tx[band], impl_->cv_ty[band], 1);
          vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &b_crw, 0, nullptr, 0, nullptr);
        }
      }
    }

    // 5. Save encode carry state + copy compact tile outputs to HOST_CACHED staging
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &b_c2t, 0, nullptr, 0, nullptr);
    for (int k = 0; k < 3; ++k) {
      const int src_slot = dkl_slot_for(total_prev, count - 1, 2 - k);
      VkBufferCopy cp_sd{static_cast<VkDeviceSize>(src_slot) * impl_->img_stride,
                         static_cast<VkDeviceSize>(e * 3 + k) * impl_->img_stride, impl_->img_stride};
      vkCmdCopyBuffer(cmd, impl_->dev_enc_dkl.buf, impl_->dev_enc_carry_dkl.buf, 1, &cp_sd);
    }
    VkBufferCopy cp_shf{static_cast<VkDeviceSize>(count) * impl_->plane_bytes,
                        static_cast<VkDeviceSize>(e) * impl_->plane_bytes, impl_->plane_bytes};
    vkCmdCopyBuffer(cmd, impl_->dev_enc_hf.buf, impl_->dev_enc_carry_hf.buf, 1, &cp_shf);

    // On the final encode, rotate source carry history in VRAM cleanly with zero aliasing
    if (e + 1 == n_enc) {
      for (int k = 0; k < 3; ++k) {
        const int src_slot = dkl_slot_for(total_prev, count - 1, 2 - k);
        VkBufferCopy cp_r0{static_cast<VkDeviceSize>(src_slot) * impl_->img_stride,
                           static_cast<VkDeviceSize>(k) * impl_->img_stride, impl_->img_stride};
        vkCmdCopyBuffer(cmd, impl_->dev_src_dkl.buf, impl_->dev_dkl_rot_tmp.buf, 1, &cp_r0);
      }
      VkBufferCopy cp_shf_rot{static_cast<VkDeviceSize>(count) * impl_->plane_bytes, 0, impl_->plane_bytes};
      vkCmdCopyBuffer(cmd, impl_->dev_src_hf.buf, impl_->dev_src_hf.buf, 1, &cp_shf_rot);
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 1, &b_t2t, 0, nullptr, 0, nullptr);
      VkBufferCopy cp_r1{0, 0, 3 * impl_->img_stride};
      vkCmdCopyBuffer(cmd, impl_->dev_dkl_rot_tmp.buf, impl_->dev_src_dkl.buf, 1, &cp_r1);
    }

    VkBufferCopy cp_bu{0, 0, static_cast<VkDeviceSize>(impl_->ntiles16) * 2 * count * sizeof(float)};
    vkCmdCopyBuffer(cmd, impl_->dev_bu_tiles.buf, impl_->stg_bu_tiles.buf, 1, &cp_bu);
    if (impl_->s2_tiles_per_pair > 0) {
      VkBufferCopy cp_s2{0, 0, static_cast<VkDeviceSize>(impl_->s2_tiles_per_pair) * count * sizeof(S2TileHost)};
      vkCmdCopyBuffer(cmd, impl_->dev_s2_tiles.buf, impl_->stg_s2_tiles.buf, 1, &cp_s2);
    }
    VkBufferCopy cp_ge{0, 0, static_cast<VkDeviceSize>(impl_->ntiles32) * count * sizeof(GrainTileOutHost)};
    vkCmdCopyBuffer(cmd, impl_->dev_grain_enc.buf, impl_->stg_grain_enc.buf, 1, &cp_ge);
    if (impl_->cv_tiles_per_ch > 0) {
      VkBufferCopy cp_cv{0, 0, static_cast<VkDeviceSize>(impl_->cv_tiles_per_ch) * 4 * count * sizeof(float)};
      vkCmdCopyBuffer(cmd, impl_->dev_cvvdp.buf, impl_->stg_cvvdp.buf, 1, &cp_cv);
    }
    VkBufferCopy cp_be{0, 0, static_cast<VkDeviceSize>(impl_->ntiles16) * count * sizeof(metrics::BandingTileStats)};
    vkCmdCopyBuffer(cmd, impl_->dev_band_enc_tiles.buf, impl_->stg_band_enc.buf, 1, &cp_be);

    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return false;
    if (!impl_->submit_and_wait()) return false;

    // Reduce compact HOST_CACHED tiles into exact metric structs on CPU
    auto& er = out_results[static_cast<size_t>(e)];
    er.resize(static_cast<size_t>(count));
    const auto* bu_base = static_cast<const float*>(impl_->stg_bu_tiles.mapped);
    const auto* s2_base = static_cast<const S2TileHost*>(impl_->stg_s2_tiles.mapped);
    const auto* ge_base = static_cast<const GrainTileOutHost*>(impl_->stg_grain_enc.mapped);
    const auto* cv_base = static_cast<const float*>(impl_->stg_cvvdp.mapped);

    pool.parallel_for(count, [&](int b, int) {
      auto& out = er[static_cast<size_t>(b)];
      out.bu = reduce_butteraugli_exact(
          bu_base + static_cast<size_t>(b) * impl_->ntiles16 * 2u, impl_->ntiles16, w, h);
      if (impl_->s2_num_scales > 0) {
        out.s2 = reduce_ssimu2_tiles(s2_base + static_cast<size_t>(b) * impl_->s2_tiles_per_pair,
                                     impl_->s2_num_scales, impl_->s2_w, impl_->s2_h,
                                     impl_->s2_tx, impl_->s2_ty, impl_->s2_tile_base);
      }
      const bool has_prev = (frame_stride == 1) && ((total_prev + b) > 0);
      out.gr = reduce_enc_grain_tiles(src_grain[static_cast<size_t>(b)],
                                      ge_base + static_cast<size_t>(b) * impl_->ntiles32, has_prev);
      if (impl_->cv_num_bands > 0) {
        out.cv = reduce_cvvdp_frame(cv_base + static_cast<size_t>(b) * 4 * impl_->cv_tiles_per_ch,
                                    impl_->cv_num_bands, impl_->cv_w, impl_->cv_h,
                                    impl_->cv_tx, impl_->cv_ty, impl_->cv_tile_base,
                                    impl_->cv_tiles_per_ch);
      }
    });

    const auto* benc_base = static_cast<const metrics::BandingTileStats*>(impl_->stg_band_enc.mapped);
    metrics::BandingTemporalState band_src_cur = band_src_start;
    for (int b = 0; b < count; ++b) {
      er[static_cast<size_t>(b)].band = metrics::reduce_banding_tiles(
          benc_base + static_cast<size_t>(b) * impl_->ntiles16,
          bsrc_base + static_cast<size_t>(b) * impl_->ntiles16,
          static_cast<int>(tx16), static_cast<int>(ty16), frame_stride,
          &impl_->band_enc_temp[static_cast<size_t>(e)], &band_src_cur);
    }
    if (e == 0) band_src_end = std::move(band_src_cur);
  }
  impl_->band_src_temp = std::move(band_src_end);
  return true;
}

}  // namespace fidelis::compute
