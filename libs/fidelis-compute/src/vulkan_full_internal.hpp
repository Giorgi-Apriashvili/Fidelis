#pragma once

#include "fidelis/compute/vulkan_full_pipeline.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fidelis::compute {

namespace vkfull {

struct ColorPush {
  uint32_t width, height, cw, ch;
  uint32_t p0_byte_off, p1_byte_off, p2_byte_off, flags;
  uint32_t rgb_float_base, dkl_float_base;
  float y_off, y_scale, c_off, c_scale;
  float rv, gu, gv, bu;
  float dkl_scale, black_nits;
};
static_assert(sizeof(ColorPush) == 80);

struct BlurPush {
  uint32_t width, height, radius, dir;
  uint32_t src_off, dst_off, pad0, pad1;
  float w[16];
};
static_assert(sizeof(BlurPush) == 96);

struct GrainLumaPush {
  uint32_t count, rgb_off, perc_off, lin_off;
};
static_assert(sizeof(GrainLumaPush) == 16);

struct GrainTilesPush {
  uint32_t width, height, tiles_x, mode;
  uint32_t mask_off, hf_out_off, cur_src_hf_off, prev_src_hf_off, prev_enc_hf_off, tile_out_off;
};
static_assert(sizeof(GrainTilesPush) == 40);

struct CvTempPush {
  uint32_t count, ch_kind;
  uint32_t s0, s1, s2, s3;
  uint32_t e0, e1, e2, e3;
};
static_assert(sizeof(CvTempPush) == 40);

struct CvDiffPush {
  uint32_t w, h, dw, dh, last_band;
};
static_assert(sizeof(CvDiffPush) == 20);

struct CvEvalPush {
  uint32_t w, h, tiles_x, ch_kind;
  uint32_t tile_out_off;
  float csf_gain, cpd_c;
};
static_assert(sizeof(CvEvalPush) == 28);

struct BuMaskPush {
  uint32_t count, src_xyb_off, enc_xyb_off;
};
static_assert(sizeof(BuMaskPush) == 12);

struct BuEvalPush {
  uint32_t w, h, tiles_x, src_xyb_off, enc_xyb_off, tile_out_off;
};
static_assert(sizeof(BuEvalPush) == 24);

struct BandJndPush {
  uint32_t count, rgb_off, jnd_off, nits_off;
  float nit_scale, black_nits;
};
static_assert(sizeof(BandJndPush) == 24);

struct BandEvalPush {
  uint32_t w0, h0, w1, h1;
  uint32_t w2, h2, w3, h3;
  uint32_t num_scales, tiles_x, tile_out_off, pad0;
};
static_assert(sizeof(BandEvalPush) == 48);

struct S2TileHost {
  float v[20];
};

struct GrainTileOutHost {
  float v[8];
};

struct GpuBuffer {
  VkBuffer buf = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  void* mapped = nullptr;
  VkDeviceSize size = 0;

  void destroy(VkDevice dev);
};

struct SrcGrainFrameCache {
  double source_grain_sigma = 0.0;
  metrics::GrainRegime regime = metrics::GrainRegime::CleanDigital;
  std::vector<metrics::GrainTileStats> tiles;
};

inline VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a) noexcept {
  return (v + a - 1) & ~(a - 1);
}

inline int dkl_slot_for(int total_prev, int b, int lag) noexcept {
  const int g = std::max(0, total_prev + b - lag);
  return 3 + (g - total_prev);
}

struct VramTracker {
  VkDeviceSize max_ssbo_range = 0;
  VkDeviceSize budget_bytes = 0;
  VkDeviceSize used_dev_bytes = 0;
};

bool is_software_vulkan_device(const VkPhysicalDeviceProperties& props) noexcept;
bool supports_fidelis_vulkan_1_3(const VkPhysicalDeviceProperties& props) noexcept;
int score_vulkan_queue(const VkPhysicalDeviceProperties& props,
                       const VkQueueFamilyProperties& qf, bool allow_software) noexcept;
std::string format_submit_wait_error(const std::string& dev_name, VkResult vr,
                                     GpuEvalStatus& out_status);

bool create_buffer(VkPhysicalDevice phys, VkDevice dev, VkDeviceSize bytes,
                   VkBufferUsageFlags usage, bool device_local, GpuBuffer& out,
                   VramTracker* tracker = nullptr);

VkDeviceSize packed_planar_bytes(const core::PlanarFrame& f) noexcept;

void pack_planar_frame(const core::PlanarFrame& f, uint8_t* dst,
                       uint32_t& p0_off, uint32_t& p1_off, uint32_t& p2_off) noexcept;

ColorPush make_color_push(const core::PlanarFrame& f, const core::VideoMetadata& meta,
                          const metrics::CvvdpConfig& cv_cfg, uint32_t frame_byte_base,
                          uint32_t p0_off, uint32_t p1_off, uint32_t p2_off,
                          uint32_t rgb_float_base, uint32_t dkl_float_base) noexcept;

BlurPush make_blur_push(uint32_t w, uint32_t h, float sigma, uint32_t dir) noexcept;

void parse_src_grain_tiles(const GrainTileOutHost* raw_tiles, uint32_t ntiles, SrcGrainFrameCache& out);

metrics::GrainFrameResult reduce_enc_grain_tiles(const SrcGrainFrameCache& src,
                                                 const GrainTileOutHost* enc_tiles,
                                                 bool has_temporal_prev);

metrics::ButteraugliResult reduce_butteraugli_exact(const float* tiles, uint32_t ntiles, int w, int h);

metrics::Ssimulacra2Result reduce_ssimu2_tiles(const S2TileHost* pair_tiles, int num_scales,
                                               const int sw[6], const int sh[6],
                                               const uint32_t tx[6], const uint32_t ty[6],
                                               const uint32_t tbase[6]);

metrics::CvvdpFrameResult reduce_cvvdp_frame(const float* frame_tiles, int num_bands,
                                             const int bw[5], const int bh[5],
                                             const uint32_t tx[5], const uint32_t ty[5],
                                             const uint32_t tbase[5], uint32_t tiles_per_ch);

}  // namespace vkfull

struct VulkanFullPipeline::Impl {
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

  // Descriptor set layouts
  VkDescriptorSetLayout dsl_dyn2 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_dyn3 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf2 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf3 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf4 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf5 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf6 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf7 = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_buf11 = VK_NULL_HANDLE;

  // Pipelines & layouts
  VkPipelineLayout pl_xyb = VK_NULL_HANDLE, pl_down = VK_NULL_HANDLE;
  VkPipelineLayout pl_s2 = VK_NULL_HANDLE;
  VkPipelineLayout pl_color = VK_NULL_HANDLE, pl_blur = VK_NULL_HANDLE;
  VkPipelineLayout pl_gluma = VK_NULL_HANDLE, pl_gtiles = VK_NULL_HANDLE;
  VkPipelineLayout pl_cvtemp = VK_NULL_HANDLE, pl_cvdiff = VK_NULL_HANDLE, pl_cveval = VK_NULL_HANDLE;
  VkPipelineLayout pl_bumask = VK_NULL_HANDLE, pl_bueval = VK_NULL_HANDLE;
  VkPipelineLayout pl_bjnd = VK_NULL_HANDLE, pl_beval = VK_NULL_HANDLE;

  VkPipeline pipe_xyb = VK_NULL_HANDLE, pipe_down = VK_NULL_HANDLE;
  VkPipeline pipe_s2 = VK_NULL_HANDLE;
  VkPipeline pipe_color = VK_NULL_HANDLE, pipe_blur = VK_NULL_HANDLE;
  VkPipeline pipe_gluma = VK_NULL_HANDLE, pipe_gtiles = VK_NULL_HANDLE;
  VkPipeline pipe_cvtemp = VK_NULL_HANDLE, pipe_cvdiff = VK_NULL_HANDLE, pipe_cveval = VK_NULL_HANDLE;
  VkPipeline pipe_bumask = VK_NULL_HANDLE, pipe_bueval = VK_NULL_HANDLE;
  VkPipeline pipe_bjnd = VK_NULL_HANDLE, pipe_beval = VK_NULL_HANDLE;

  VkDescriptorPool dpool = VK_NULL_HANDLE;
  // Dynamic SSBO sets (existing SSIMULACRA2 + 3-plane downsample)
  VkDescriptorSet ds_xyb_src = VK_NULL_HANDLE, ds_xyb_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_down_0_src = VK_NULL_HANDLE, ds_down_0_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_down_ping_src[2]{}, ds_down_ping_enc[2]{};
  VkDescriptorSet ds_xyb_ds_src[2]{}, ds_xyb_ds_enc[2]{};
  VkDescriptorSet ds_s2 = VK_NULL_HANDLE;
  VkDescriptorSet ds_cv_down[2]{};
  // Static SSBO sets (new full-pipeline shaders)
  VkDescriptorSet ds_color_src = VK_NULL_HANDLE, ds_color_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_gluma_src = VK_NULL_HANDLE, ds_gluma_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_perc = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_v_g1 = VK_NULL_HANDLE, ds_blur_v_g2 = VK_NULL_HANDLE, ds_blur_v_g4 = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_cv = VK_NULL_HANDLE, ds_blur_v_cv = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_sxyb = VK_NULL_HANDLE, ds_blur_v_slf = VK_NULL_HANDLE;
  VkDescriptorSet ds_blur_h_exyb = VK_NULL_HANDLE, ds_blur_v_elf = VK_NULL_HANDLE;
  VkDescriptorSet ds_grain_src = VK_NULL_HANDLE, ds_grain_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_cv_temp = VK_NULL_HANDLE;
  VkDescriptorSet ds_cv_bdiff[2]{}, ds_cv_eval[2]{};
  VkDescriptorSet ds_bu_mask = VK_NULL_HANDLE, ds_bu_eval = VK_NULL_HANDLE;
  // Banding descriptor sets
  VkDescriptorSet ds_bjnd_src = VK_NULL_HANDLE, ds_bjnd_enc = VK_NULL_HANDLE;
  VkDescriptorSet ds_bblur_h_raw = VK_NULL_HANDLE, ds_bblur_v_s0 = VK_NULL_HANDLE;
  VkDescriptorSet ds_bblur_h_ds = VK_NULL_HANDLE;
  VkDescriptorSet ds_bblur_v_s[3]{};
  VkDescriptorSet ds_bdown[3]{};
  VkDescriptorSet ds_beval_src = VK_NULL_HANDLE, ds_beval_enc = VK_NULL_HANDLE;

  // Staging (HOST_CACHED)
  vkfull::GpuBuffer stg_raw, stg_bu_tiles, stg_s2_tiles, stg_grain_src, stg_grain_enc, stg_cvvdp;
  vkfull::GpuBuffer stg_band_src, stg_band_enc;
  // DEVICE_LOCAL VRAM
  vkfull::GpuBuffer dev_raw, dev_src_rgb, dev_enc_rgb, dev_src_xyb, dev_enc_xyb;
  vkfull::GpuBuffer dev_ds_src[2], dev_ds_enc[2], dev_bu_slf, dev_bu_elf, dev_bu_tiles, dev_s2_tiles;
  vkfull::GpuBuffer dev_src_dkl, dev_enc_dkl, dev_dkl_rot_tmp, dev_enc_carry_dkl;
  vkfull::GpuBuffer dev_src_mask, dev_src_hf, dev_enc_hf, dev_enc_carry_hf;
  vkfull::GpuBuffer dev_grain_src, dev_grain_enc;
  vkfull::GpuBuffer dev_perc, dev_lin, dev_g1, dev_g2, dev_g4, dev_blur_tmp;
  vkfull::GpuBuffer dev_cv_pyr[2], dev_cv_bdiff, dev_cv_mraw, dev_cv_mblur, dev_cvvdp;
  vkfull::GpuBuffer dev_band_jraw, dev_band_nits, dev_band_ds, dev_band_s[4];
  vkfull::GpuBuffer dev_band_src_tiles, dev_band_enc_tiles;

  int alloc_w = 0, alloc_h = 0, alloc_cap = 0, alloc_enc = 0;
  VkDeviceSize alloc_raw_stride = 0;
  VkDeviceSize img_stride = 0, ds_stride = 0, plane_bytes = 0;
  uint32_t img_floats = 0, plane_floats = 0;
  uint32_t tile16_x = 0, tile16_y = 0, ntiles16 = 0;
  uint32_t tile32_x = 0, tile32_y = 0, ntiles32 = 0;
  int s2_num_scales = 0, s2_w[6]{}, s2_h[6]{};
  uint32_t s2_tx[6]{}, s2_ty[6]{}, s2_tile_base[6]{}, s2_tiles_per_pair = 0;
  int cv_num_bands = 0, cv_w[5]{}, cv_h[5]{};
  uint32_t cv_tx[5]{}, cv_ty[5]{}, cv_tile_base[5]{}, cv_tiles_per_ch = 0;
  int band_num_scales = 0, band_w[4]{}, band_h[4]{};
  metrics::BandingTemporalState band_src_temp;
  std::vector<metrics::BandingTemporalState> band_enc_temp;

  void destroy_buffers();
  void destroy_banding_resources();
  ~Impl();
  bool submit_and_wait();
  bool init_banding_pipelines();
  bool ensure_banding_capacity(int w, int h, int new_cap, vkfull::VramTracker* tracker);
  bool ensure_capacity(int w, int h, int cap, int n_enc, VkDeviceSize raw_stride);
  void record_blur(VkDescriptorSet ds_h, VkDescriptorSet ds_v, uint32_t w, uint32_t h, float sigma,
                   uint32_t src_off = 0u, uint32_t dst_off = 0u);
  void record_banding_frame(bool is_src, uint32_t frame_idx, float nit_scale, float black_nits);
};

}  // namespace fidelis::compute
