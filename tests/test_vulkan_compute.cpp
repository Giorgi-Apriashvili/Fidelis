#include "fidelis/compute/vulkan_engine.hpp"
#include "fidelis/metrics/ssimulacra2.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace fidelis::color;
using namespace fidelis::compute;

namespace {

Image3F make_rgb(int w, int h, float offset = 0.0f) {
  Image3F img;
  img.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float fx = static_cast<float>(x) / w;
      float fy = static_cast<float>(y) / h;
      img.row(0, y)[x] = std::clamp(0.15f + 0.65f * fx + offset, 0.0f, 1.0f);
      img.row(1, y)[x] = std::clamp(0.20f + 0.55f * fy + offset * 0.5f, 0.0f, 1.0f);
      img.row(2, y)[x] = std::clamp(0.30f + 0.40f * (1.0f - fx), 0.0f, 1.0f);
    }
  }
  return img;
}

}  // namespace

FIDELIS_TEST(vulkan_rtx4090_xyb_and_tile_reduction_cpu_parity) {
  auto vk = VulkanComputeEngine::try_create();
  if (!vk || !vk->is_available()) {
    if (const char* req = std::getenv("FIDELIS_REQUIRE_VULKAN"); req && req[0] != '\0') {
      REQUIRE(vk != nullptr && vk->is_available());
    }
    std::cout << "  [SKIP] No Vulkan physical GPU available\n";
    return;
  }
  std::cout << "  Vulkan GPU active: " << vk->device_name()
            << (vk->uses_dedicated_async_queue() ? " [dedicated async compute]\n"
                                                 : " [shared compute]\n");

  auto src = make_rgb(160, 120, 0.0f);
  auto enc = make_rgb(160, 120, 0.04f);

  // 1. Verify GPU XYB vs CPU AVX2 XYB parity
  Image3F cpu_xyb, gpu_xyb, enc_xyb;
  linear_rgb_to_xyb(src, cpu_xyb);
  linear_rgb_to_xyb(enc, enc_xyb);
  REQUIRE(vk->linear_rgb_to_xyb_gpu(src, gpu_xyb));

  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < 120; ++y) {
      for (int x = 0; x < 160; ++x) {
        REQUIRE_NEAR(gpu_xyb.row(c, y)[x], cpu_xyb.row(c, y)[x], 1e-3);
      }
    }
  }

  // 2. Verify resident source dispatch against identical & distorted encodes
  REQUIRE(vk->upload_source_linear_rgb(src));
  auto r_id = vk->evaluate_encode_against_resident_source(src);
  REQUIRE(r_id.has_value());
  REQUIRE_NEAR(r_id->xyb_l1_mean, 0.0, 1e-5);
  REQUIRE_NEAR(r_id->peak_tile_rms, 0.0, 1e-5);
  REQUIRE_NEAR(r_id->y_var_retention, 1.0, 1e-4);

  auto r_dist = vk->evaluate_encode_against_resident_source(enc);
  REQUIRE(r_dist.has_value());

  // Compute exact CPU reference L1/L4
  double cpu_l1 = 0.0, cpu_l4 = 0.0;
  for (int y = 0; y < 120; ++y) {
    for (int x = 0; x < 160; ++x) {
      double d = 0.16 * std::fabs(cpu_xyb.row(0, y)[x] - enc_xyb.row(0, y)[x]) +
                 0.74 * std::fabs(cpu_xyb.row(1, y)[x] - enc_xyb.row(1, y)[x]) +
                 0.10 * std::fabs(cpu_xyb.row(2, y)[x] - enc_xyb.row(2, y)[x]);
      cpu_l1 += d;
      cpu_l4 += d * d * d * d;
    }
  }
  const double inv_n = 1.0 / (160.0 * 120.0);
  REQUIRE_NEAR(r_dist->xyb_l1_mean, cpu_l1 * inv_n, 1e-3);
  REQUIRE_NEAR(r_dist->xyb_l4_norm, std::pow(cpu_l4 * inv_n, 0.25), 1e-3);
  REQUIRE(r_dist->peak_tile_rms > 0.1);
}

FIDELIS_TEST(vulkan_batched_async_device_local_8_frames) {
  auto vk = VulkanComputeEngine::try_create();
  if (!vk || !vk->is_available()) {
    if (const char* req = std::getenv("FIDELIS_REQUIRE_VULKAN"); req && req[0] != '\0') {
      REQUIRE(vk != nullptr && vk->is_available());
    }
    std::cout << "  [SKIP] No Vulkan physical GPU available\n";
    return;
  }
  auto src = make_rgb(160, 120, 0.0f);
  std::vector<Image3F> encs;
  for (int i = 0; i < 8; ++i) encs.push_back(make_rgb(160, 120, 0.01f * i));

  bool ok = vk->dispatch_batch_async(8, 160, 120, [&](int idx, float* s_dst, float* e_dst) {
    VulkanComputeEngine::pack_linear_rgb(src, s_dst);
    VulkanComputeEngine::pack_linear_rgb(encs[static_cast<size_t>(idx)], e_dst);
  });
  REQUIRE(ok);
  auto res = vk->collect_batch_results();
  REQUIRE(res.size() == 8);
  auto cpu_pyr = fidelis::metrics::precompute_ssimulacra2_source(src);
  REQUIRE_NEAR(res[0].xyb_l1_mean, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].peak_tile_rms, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].butter_norm3, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].butter_peak_local, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].ssimu2_score, 100.0, 1e-6);
  for (size_t i = 1; i < 8; ++i) {
    REQUIRE(res[i].xyb_l1_mean > res[i - 1].xyb_l1_mean);
    REQUIRE(res[i].peak_tile_rms > res[i - 1].peak_tile_rms);
    REQUIRE(res[i].butter_norm3 > res[i - 1].butter_norm3);
    REQUIRE(res[i].butter_peak_local > res[i - 1].butter_peak_local);
    auto cpu_s2 = fidelis::metrics::evaluate_ssimulacra2(cpu_pyr, encs[i]);
    REQUIRE_NEAR(res[i].ssimu2_score, cpu_s2.score, 0.25);
  }

  // Verify zero-copy parallel staging API produces identical metrics
  REQUIRE(vk->begin_batch_staging(2, 160, 120));
  VulkanComputeEngine::pack_linear_rgb(src, vk->batch_src_staging_ptr(0));
  VulkanComputeEngine::pack_linear_rgb(src, vk->batch_enc_staging_ptr(0));
  VulkanComputeEngine::pack_linear_rgb(src, vk->batch_src_staging_ptr(1));
  VulkanComputeEngine::pack_linear_rgb(encs[5], vk->batch_enc_staging_ptr(1));
  REQUIRE(vk->submit_staged_batch_async(2, 160, 120));
  auto staged = vk->collect_batch_results();
  REQUIRE(staged.size() == 2);
  REQUIRE_NEAR(staged[0].butter_norm3, 0.0, 1e-5);
  REQUIRE_NEAR(staged[1].butter_norm3, res[5].butter_norm3, 1e-5);
  REQUIRE_NEAR(staged[1].butter_peak_local, res[5].butter_peak_local, 1e-5);
}

FIDELIS_TEST(vulkan_batched_staging_16_frames_cpu_parity) {
  auto vk = VulkanComputeEngine::try_create();
  if (!vk || !vk->is_available()) {
    if (const char* req = std::getenv("FIDELIS_REQUIRE_VULKAN"); req && req[0] != '\0') {
      REQUIRE(vk != nullptr && vk->is_available());
    }
    std::cout << "  [SKIP] No Vulkan physical GPU available\n";
    return;
  }
  auto src = make_rgb(160, 120, 0.0f);
  std::vector<Image3F> encs;
  encs.reserve(16);
  for (int i = 0; i < 16; ++i) encs.push_back(make_rgb(160, 120, 0.005f * i));

  REQUIRE(vk->begin_batch_staging(16, 160, 120));
  for (int i = 0; i < 16; ++i) {
    VulkanComputeEngine::pack_linear_rgb(src, vk->batch_src_staging_ptr(i));
    VulkanComputeEngine::pack_linear_rgb(encs[static_cast<size_t>(i)], vk->batch_enc_staging_ptr(i));
  }
  REQUIRE(vk->submit_staged_batch_async(16, 160, 120));
  auto res = vk->collect_batch_results();
  REQUIRE(res.size() == 16);

  auto cpu_pyr = fidelis::metrics::precompute_ssimulacra2_source(src);
  REQUIRE_NEAR(res[0].xyb_l1_mean, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].peak_tile_rms, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].butter_norm3, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].butter_peak_local, 0.0, 1e-5);
  REQUIRE_NEAR(res[0].ssimu2_score, 100.0, 1e-6);
  for (size_t i = 1; i < 16; ++i) {
    REQUIRE(res[i].xyb_l1_mean > res[i - 1].xyb_l1_mean);
    REQUIRE(res[i].butter_norm3 > res[i - 1].butter_norm3);
    REQUIRE(res[i].butter_peak_local > res[i - 1].butter_peak_local);
    auto cpu_s2 = fidelis::metrics::evaluate_ssimulacra2(cpu_pyr, encs[i]);
    REQUIRE_NEAR(res[i].ssimu2_score, cpu_s2.score, 0.25);
  }
}
