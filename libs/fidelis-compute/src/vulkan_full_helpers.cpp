#include "vulkan_full_internal.hpp"

#include <cctype>
#include <format>

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

namespace fidelis::compute {

bool is_software_vulkan_adapter_name(std::string_view device_name) noexcept {
  std::string low;
  low.reserve(device_name.size());
  for (char c : device_name) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  return low.find("lavapipe") != std::string::npos ||
         low.find("llvmpipe") != std::string::npos ||
         low.find("swiftshader") != std::string::npos ||
         low.find("microsoft basic render") != std::string::npos ||
         low.find("warp") != std::string::npos;
}

}  // namespace fidelis::compute

namespace fidelis::compute::vkfull {

namespace {

uint32_t find_mem_type(VkPhysicalDevice phys, uint32_t type_bits, VkMemoryPropertyFlags props) {
  VkPhysicalDeviceMemoryProperties mp{};
  vkGetPhysicalDeviceMemoryProperties(phys, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
  }
  return UINT32_MAX;
}

inline size_t frame_bps(const core::PlanarFrame& f) noexcept {
  switch (f.sample_type()) {
    case core::SampleType::UInt8: return 1;
    case core::SampleType::UInt16: return 2;
    case core::SampleType::Float32: return 4;
  }
  return 1;
}

metrics::GrainRegime classify_grain_regime(double sigma) noexcept {
  if (sigma < 0.0045) return metrics::GrainRegime::CleanDigital;
  if (sigma < 0.0115) return metrics::GrainRegime::FineGrain;
  if (sigma < 0.0220) return metrics::GrainRegime::MediumFilmGrain;
  return metrics::GrainRegime::Heavy35mmGrain;
}

}  // namespace

void GpuBuffer::destroy(VkDevice dev) {
  if (mapped) { vkUnmapMemory(dev, mem); mapped = nullptr; }
  if (buf) { vkDestroyBuffer(dev, buf, nullptr); buf = VK_NULL_HANDLE; }
  if (mem) { vkFreeMemory(dev, mem, nullptr); mem = VK_NULL_HANDLE; }
  size = 0;
}

bool is_software_vulkan_device(const VkPhysicalDeviceProperties& props) noexcept {
  return props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
         is_software_vulkan_adapter_name(props.deviceName);
}

bool supports_fidelis_vulkan_1_3(const VkPhysicalDeviceProperties& props) noexcept {
  return props.apiVersion >= VK_API_VERSION_1_3 &&
         props.limits.maxComputeSharedMemorySize >= 16384u &&
         props.limits.maxComputeWorkGroupInvocations >= 256u &&
         props.limits.maxStorageBufferRange >= (128u << 20);
}

int score_vulkan_queue(const VkPhysicalDeviceProperties& props,
                       const VkQueueFamilyProperties& qf, bool allow_software) noexcept {
  if (!supports_fidelis_vulkan_1_3(props)) return -1;
  if ((qf.queueFlags & VK_QUEUE_COMPUTE_BIT) == 0 || qf.queueCount == 0) return -1;
  const bool sw = is_software_vulkan_device(props);
  if (sw && !allow_software) return -1;
  int base = 100;
  if (sw) base = 10;
  else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) base = 1000;
  else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) base = 250;
  const bool dedicated_async = (qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0;
  return base + (dedicated_async ? 50 : 0);
}

std::string format_submit_wait_error(const std::string& dev_name, VkResult vr,
                                     GpuEvalStatus& out_status) {
  if (vr == VK_ERROR_DEVICE_LOST || vr == VK_TIMEOUT) {
    out_status = GpuEvalStatus::DeviceLost;
    return std::format(
        "GPU device lost or driver timeout (TDR) on '{}' (VkResult={}); retry or use --backend cpu",
        dev_name, static_cast<int>(vr));
  }
  if (vr == VK_ERROR_OUT_OF_DEVICE_MEMORY || vr == VK_ERROR_OUT_OF_HOST_MEMORY) {
    out_status = GpuEvalStatus::OutOfVram;
    return std::format("Out of GPU memory on '{}'; retry or use --backend cpu", dev_name);
  }
  out_status = GpuEvalStatus::FatalError;
  return std::format("Vulkan compute execution failed on '{}' (VkResult={}); retry or use --backend cpu",
                     dev_name, static_cast<int>(vr));
}

bool create_buffer(VkPhysicalDevice phys, VkDevice dev, VkDeviceSize bytes,
                   VkBufferUsageFlags usage, bool device_local, GpuBuffer& out,
                   VramTracker* tracker) {
  out.destroy(dev);
  const VkDeviceSize req_bytes = std::max<VkDeviceSize>(bytes, 256);
  if (tracker) {
    if ((usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) && tracker->max_ssbo_range > 0 &&
        req_bytes > tracker->max_ssbo_range) {
      return false;
    }
    if (device_local && tracker->budget_bytes > 0 &&
        (tracker->used_dev_bytes + req_bytes) > tracker->budget_bytes) {
      return false;
    }
  }
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = req_bytes;
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(dev, &bi, nullptr, &out.buf) != VK_SUCCESS) return false;
  VkMemoryRequirements mr{};
  vkGetBufferMemoryRequirements(dev, out.buf, &mr);
  if (tracker && device_local && tracker->budget_bytes > 0 &&
      (tracker->used_dev_bytes + mr.size) > tracker->budget_bytes) {
    out.destroy(dev);
    return false;
  }

  uint32_t mt = UINT32_MAX;
  if (device_local) {
    mt = find_mem_type(phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  } else {
    mt = find_mem_type(phys, mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                           VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  }
  if (mt == UINT32_MAX) {
    mt = find_mem_type(phys, mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  }
  if (mt == UINT32_MAX) { out.destroy(dev); return false; }

  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size;
  ai.memoryTypeIndex = mt;
  if (vkAllocateMemory(dev, &ai, nullptr, &out.mem) != VK_SUCCESS) { out.destroy(dev); return false; }
  if (vkBindBufferMemory(dev, out.buf, out.mem, 0) != VK_SUCCESS) { out.destroy(dev); return false; }
  if (!device_local) {
    if (vkMapMemory(dev, out.mem, 0, bi.size, 0, &out.mapped) != VK_SUCCESS) { out.destroy(dev); return false; }
  }
  if (tracker && device_local) tracker->used_dev_bytes += mr.size;
  out.size = bi.size;
  return true;
}

VkDeviceSize packed_planar_bytes(const core::PlanarFrame& f) noexcept {
  const VkDeviceSize bps = static_cast<VkDeviceSize>(frame_bps(f));
  VkDeviceSize cur = 0;
  for (int p = 0; p < f.num_planes(); ++p) {
    cur = align_up(cur, 4);
    cur += static_cast<VkDeviceSize>(f.plane_width(p)) * f.plane_height(p) * bps;
  }
  return align_up(std::max<VkDeviceSize>(cur, 4), 4);
}

void pack_planar_frame(const core::PlanarFrame& f, uint8_t* dst,
                       uint32_t& p0_off, uint32_t& p1_off, uint32_t& p2_off) noexcept {
  const size_t bps = frame_bps(f);
  uint32_t offs[3]{0, 0, 0};
  uint32_t cur = 0;
  for (int p = 0; p < f.num_planes(); ++p) {
    const uint32_t aligned = (cur + 3u) & ~3u;
    if (aligned > cur) std::memset(dst + cur, 0, aligned - cur);
    cur = aligned;
    offs[p] = cur;
    const size_t row_bytes = static_cast<size_t>(f.plane_width(p)) * bps;
    const int ph = f.plane_height(p);
    for (int y = 0; y < ph; ++y) {
      std::memcpy(dst + cur + static_cast<size_t>(y) * row_bytes,
                  f.data(p) + static_cast<size_t>(y) * f.stride(p), row_bytes);
    }
    cur += static_cast<uint32_t>(row_bytes * static_cast<size_t>(ph));
  }
  const uint32_t end_aligned = (cur + 3u) & ~3u;
  if (end_aligned > cur) std::memset(dst + cur, 0, end_aligned - cur);
  p0_off = offs[0];
  p1_off = (f.num_planes() >= 2) ? offs[1] : offs[0];
  p2_off = (f.num_planes() >= 3) ? offs[2] : offs[0];
}

ColorPush make_color_push(const core::PlanarFrame& f, const core::VideoMetadata& meta,
                          const metrics::CvvdpConfig& cv_cfg, uint32_t frame_byte_base,
                          uint32_t p0_off, uint32_t p1_off, uint32_t p2_off,
                          uint32_t rgb_float_base, uint32_t dkl_float_base) noexcept {
  ColorPush pc{};
  pc.width = static_cast<uint32_t>(f.width());
  pc.height = static_cast<uint32_t>(f.height());
  pc.cw = static_cast<uint32_t>((f.num_planes() >= 2) ? f.plane_width(1) : f.width());
  pc.ch = static_cast<uint32_t>((f.num_planes() >= 2) ? f.plane_height(1) : f.height());
  pc.p0_byte_off = frame_byte_base + p0_off;
  pc.p1_byte_off = frame_byte_base + p1_off;
  pc.p2_byte_off = frame_byte_base + p2_off;
  pc.rgb_float_base = rgb_float_base;
  pc.dkl_float_base = dkl_float_base;

  uint32_t fmt_id = 0;
  switch (f.format()) {
    case core::PixelFormat::YUV420: fmt_id = 0; break;
    case core::PixelFormat::YUV422: fmt_id = 1; break;
    case core::PixelFormat::YUV444: fmt_id = 2; break;
    case core::PixelFormat::PlanarRGB: fmt_id = 3; break;
    case core::PixelFormat::Gray: fmt_id = 4; break;
  }
  uint32_t st_id = 0;
  switch (f.sample_type()) {
    case core::SampleType::UInt8: st_id = 0; break;
    case core::SampleType::UInt16: st_id = 1; break;
    case core::SampleType::Float32: st_id = 2; break;
  }
  uint32_t tf_id = 0;
  switch (meta.transfer) {
    case core::ColorTransfer::SRGB: tf_id = 1; break;
    case core::ColorTransfer::Linear: tf_id = 2; break;
    case core::ColorTransfer::PQ_HDR10: tf_id = 3; break;
    case core::ColorTransfer::HLG: tf_id = 4; break;
    default: tf_id = 0; break;
  }
  const uint32_t sub_x = (f.format() == core::PixelFormat::YUV420 || f.format() == core::PixelFormat::YUV422) ? 1u : 0u;
  const uint32_t sub_y = (f.format() == core::PixelFormat::YUV420) ? 1u : 0u;
  pc.flags = fmt_id | (st_id << 3u) | (tf_id << 5u) | (sub_x << 8u) | (sub_y << 9u);

  const int bits = f.bit_depth();
  const float scale_full = (f.sample_type() == core::SampleType::Float32)
                               ? 1.0f
                               : 1.0f / static_cast<float>((1u << bits) - 1u);
  const int shift = (bits > 8) ? (bits - 8) : 0;
  const bool limited = (meta.range == core::ColorRange::Limited) && (f.sample_type() != core::SampleType::Float32);
  pc.y_off = limited ? static_cast<float>(16 << shift) : 0.0f;
  pc.y_scale = limited ? 1.0f / static_cast<float>(219 << shift) : scale_full;
  pc.c_off = (f.sample_type() == core::SampleType::Float32) ? 0.0f : static_cast<float>(128 << shift);
  pc.c_scale = limited ? 1.0f / static_cast<float>(224 << shift) : scale_full;

  float kr = 0.2126f, kb = 0.0722f;
  if (meta.matrix == core::ColorMatrix::BT601 ||
      (meta.matrix == core::ColorMatrix::Unspecified && f.height() < 720)) {
    kr = 0.299f; kb = 0.114f;
  } else if (meta.matrix == core::ColorMatrix::BT2020_NCL) {
    kr = 0.2627f; kb = 0.0593f;
  }
  const float kg = 1.0f - kr - kb;
  pc.rv = 2.0f * (1.0f - kr);
  pc.gu = -2.0f * kb * (1.0f - kb) / kg;
  pc.gv = -2.0f * kr * (1.0f - kr) / kg;
  pc.bu = 2.0f * (1.0f - kb);

  const bool is_hdr = (cv_cfg.transfer == core::ColorTransfer::PQ_HDR10 ||
                       cv_cfg.transfer == core::ColorTransfer::HLG);
  pc.dkl_scale = is_hdr ? 100.0f : (cv_cfg.peak_nits - cv_cfg.black_nits);
  pc.black_nits = cv_cfg.black_nits;
  return pc;
}

BlurPush make_blur_push(uint32_t w, uint32_t h, float sigma, uint32_t dir) noexcept {
  BlurPush pc{};
  const int radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 15);
  pc.width = w; pc.height = h; pc.radius = static_cast<uint32_t>(radius); pc.dir = dir;
  pc.w[0] = 1.0f;
  float sum = 1.0f;
  const float inv_2s2 = 0.5f / (sigma * sigma);
  for (int k = 1; k <= radius; ++k) {
    const float v = std::exp(-static_cast<float>(k * k) * inv_2s2);
    pc.w[k] = v;
    sum += 2.0f * v;
  }
  const float inv_sum = 1.0f / sum;
  for (int k = 0; k <= radius; ++k) pc.w[k] *= inv_sum;
  return pc;
}

void parse_src_grain_tiles(const GrainTileOutHost* raw_tiles, uint32_t ntiles, SrcGrainFrameCache& out) {
  out.tiles.resize(ntiles);
  double total_hf_sq = 0.0;
  int total_valid = 0;
  for (uint32_t i = 0; i < ntiles; ++i) {
    const float* v = raw_tiles[i].v;
    const int cnt = static_cast<int>(std::lround(static_cast<double>(v[4])));
    auto& ts = out.tiles[i];
    ts.valid_pixels = cnt;
    if (cnt > 0) {
      const double inv = 1.0 / cnt;
      ts.fine_rms = std::sqrt(std::max(0.0, static_cast<double>(v[0])) * inv);
      ts.med_rms = std::sqrt(std::max(0.0, static_cast<double>(v[1])) * inv);
      ts.coarse_rms = std::sqrt(std::max(0.0, static_cast<double>(v[2])) * inv);
      ts.mean_lin_luma = static_cast<double>(v[3]) * inv;
      total_hf_sq += static_cast<double>(v[0]) + static_cast<double>(v[1]);
      total_valid += cnt;
    } else {
      ts.fine_rms = ts.med_rms = ts.coarse_rms = ts.mean_lin_luma = 0.0;
    }
  }
  out.source_grain_sigma = total_valid > 0 ? std::sqrt(total_hf_sq / total_valid) : 0.0;
  out.regime = classify_grain_regime(out.source_grain_sigma);
}

metrics::GrainFrameResult reduce_enc_grain_tiles(const SrcGrainFrameCache& src,
                                                 const GrainTileOutHost* enc_tiles,
                                                 bool has_temporal_prev) {
  constexpr double kGrainFloor = 0.0025;
  metrics::GrainFrameResult res;
  res.regime = src.regime;
  res.source_grain_sigma = src.source_grain_sigma;

  double src_f_sum = 0.0, enc_f_sum = 0.0, src_m_sum = 0.0, enc_m_sum = 0.0;
  double src_c_sum = 0.0, enc_c_sum = 0.0, sh_src_sum = 0.0, sh_enc_sum = 0.0;
  double s_td_sum = 0.0, e_td_sum = 0.0;
  std::vector<double> tile_retentions;
  tile_retentions.reserve(src.tiles.size());

  for (size_t i = 0; i < src.tiles.size(); ++i) {
    const float* ev = enc_tiles[i].v;
    if (has_temporal_prev) {
      s_td_sum += static_cast<double>(ev[3]);
      e_td_sum += static_cast<double>(ev[4]);
    }
    const auto& st = src.tiles[i];
    if (st.valid_pixels < 32) continue;
    const double inv = 1.0 / st.valid_pixels;
    const double e_f = std::sqrt(std::max(0.0, static_cast<double>(ev[0])) * inv);
    const double e_m = std::sqrt(std::max(0.0, static_cast<double>(ev[1])) * inv);
    const double e_c = std::sqrt(std::max(0.0, static_cast<double>(ev[2])) * inv);
    src_f_sum += st.fine_rms; enc_f_sum += e_f;
    src_m_sum += st.med_rms;  enc_m_sum += e_m;
    src_c_sum += st.coarse_rms; enc_c_sum += e_c;
    const double s_comb = 0.55 * st.fine_rms + 0.45 * st.med_rms;
    const double e_comb = 0.55 * e_f + 0.45 * e_m;
    if (s_comb > kGrainFloor) {
      tile_retentions.push_back(e_comb / s_comb);
      if (st.mean_lin_luma < 0.08) { sh_src_sum += s_comb; sh_enc_sum += e_comb; }
    }
  }

  auto safe_ratio = [](double num, double den) { return den > 1e-5 ? num / den : 1.0; };
  res.fine_retention = safe_ratio(enc_f_sum, src_f_sum);
  res.medium_retention = safe_ratio(enc_m_sum, src_m_sum);
  res.coarse_retention = safe_ratio(enc_c_sum, src_c_sum);
  res.shadow_grain_retention = safe_ratio(sh_enc_sum, sh_src_sum);
  if (!tile_retentions.empty()) {
    std::sort(tile_retentions.begin(), tile_retentions.end());
    size_t p5_idx = static_cast<size_t>(0.05 * static_cast<double>(tile_retentions.size() - 1));
    res.p5_tile_retention = tile_retentions[p5_idx];
  }
  if (has_temporal_prev && src.source_grain_sigma > kGrainFloor) {
    res.temporal_refresh_ratio = (s_td_sum > 1e-4) ? (e_td_sum / s_td_sum) : 1.0;
  }
  metrics::recompute_grain_score(res);
  return res;
}

metrics::ButteraugliResult reduce_butteraugli_exact(const float* tiles, uint32_t ntiles, int w, int h) {
  double sum3 = 0.0, peak_blk = 0.0;
  for (uint32_t t = 0; t < ntiles; ++t) {
    sum3 += static_cast<double>(tiles[static_cast<size_t>(t) * 2u + 0u]);
    peak_blk = std::max(peak_blk, static_cast<double>(tiles[static_cast<size_t>(t) * 2u + 1u]));
  }
  metrics::ButteraugliResult bu;
  bu.norm3_distance = std::cbrt(sum3 / (static_cast<double>(w) * h));
  bu.peak_local_distance = peak_blk;
  return bu;
}

metrics::Ssimulacra2Result reduce_ssimu2_tiles(const S2TileHost* pair_tiles, int num_scales,
                                               const int sw[6], const int sh[6],
                                               const uint32_t tx[6], const uint32_t ty[6],
                                               const uint32_t tbase[6]) {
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
  metrics::Ssimulacra2Result out;
  const double norm = (scale_w_sum > 0.0) ? (1.0 / scale_w_sum) : 1.0;
  out.ssim_loss = total_ssim * norm;
  out.ringing_artifact = total_ring * norm;
  out.detail_smoothing_loss = total_smooth * norm;
  const double d = 1.65 * out.ssim_loss + 0.42 * out.ringing_artifact + 0.52 * out.detail_smoothing_loss;
  out.score = (d <= 1e-12) ? 100.0 : (100.0 - 118.0 * std::pow(d, 0.62) - 42.0 * d);
  return out;
}

metrics::CvvdpFrameResult reduce_cvvdp_frame(const float* frame_tiles, int num_bands,
                                             const int bw[5], const int bh[5],
                                             const uint32_t tx[5], const uint32_t ty[5],
                                             const uint32_t tbase[5], uint32_t tiles_per_ch) {
  double ch_d[4]{};
  for (int ch = 0; ch < 4; ++ch) {
    const float* ch_ptr = frame_tiles + static_cast<size_t>(ch) * tiles_per_ch;
    double band_err_sq = 0.0;
    for (int b = 0; b < num_bands; ++b) {
      const uint32_t ntiles = tx[b] * ty[b];
      const float* bp = ch_ptr + tbase[b];
      double lp_sum = 0.0;
      for (uint32_t t = 0; t < ntiles; ++t) lp_sum += static_cast<double>(bp[t]);
      const double inv_n = 1.0 / (static_cast<double>(bw[b]) * bh[b]);
      const double bd = std::pow(lp_sum * inv_n, 1.0 / 3.5);
      band_err_sq += bd * bd;
    }
    ch_d[ch] = num_bands > 0 ? std::sqrt(band_err_sq) : 0.0;
  }
  return metrics::combine_cvvdp_channels(ch_d[0], ch_d[1], ch_d[2], ch_d[3]);
}

}  // namespace fidelis::compute::vkfull
