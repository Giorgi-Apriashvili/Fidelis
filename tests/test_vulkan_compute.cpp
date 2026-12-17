#include "fidelis/compute/vulkan_banding_pipeline.hpp"
#include "fidelis/compute/vulkan_dirty_lines_pipeline.hpp"
#include "fidelis/compute/vulkan_engine.hpp"
#include "fidelis/compute/vulkan_full_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis/metrics/grain_texture.hpp"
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

FIDELIS_TEST(vulkan_full_pipeline_all_metrics_and_formats_cpu_parity) {
  auto full = VulkanFullPipeline::try_create();
  if (!full || !full->is_available()) {
    if (const char* req = std::getenv("FIDELIS_REQUIRE_VULKAN"); req && req[0] != '\0') {
      REQUIRE(full != nullptr && full->is_available());
    }
    std::cout << "  [SKIP] No Vulkan physical GPU available\n";
    return;
  }

  auto make_planar = [](int w, int h, int idx, fidelis::core::PixelFormat fmt,
                        fidelis::core::SampleType st, int bits, bool distort) {
    fidelis::core::PlanarFrame f;
    f.allocate(w, h, fmt, st, bits);
    const int shift = (bits > 8) ? (bits - 8) : 0;
    uint32_t rng = 9001u + static_cast<uint32_t>(idx) * 7919u;
    auto write_px = [&](int p, int x, int y, float val) {
      if (st == fidelis::core::SampleType::UInt8) {
        f.data(p)[static_cast<size_t>(y) * f.stride(p) + x] =
            static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 255L));
      } else {
        auto* row = reinterpret_cast<uint16_t*>(f.data(p) + static_cast<size_t>(y) * f.stride(p));
        row[x] = static_cast<uint16_t>(std::clamp(std::lround(val), 0L, (1L << bits) - 1L));
      }
    };
    if (fmt == fidelis::core::PixelFormat::PlanarRGB) {
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          rng = rng * 1664525u + 1013904223u;
          float g = (static_cast<float>(rng >> 16) / 65535.0f - 0.5f) * 20.0f;
          float base_r = 50.0f + 120.0f * (static_cast<float>(x) / w);
          float base_g = 60.0f + 110.0f * (static_cast<float>(y) / h);
          float base_b = 70.0f + 90.0f * (1.0f - static_cast<float>(x) / w);
          float gf = distort ? 0.65f : 1.0f;
          float r = base_r + g * gf;
          float gv = base_g + g * gf;
          float b = base_b + g * gf;
          if (distort) { r = std::round(r / 4.0f) * 4.0f; gv = std::round(gv / 4.0f) * 4.0f; }
          write_px(0, x, y, r * (1 << shift));
          write_px(1, x, y, gv * (1 << shift));
          write_px(2, x, y, b * (1 << shift));
        }
      }
    } else {
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          float bg = (x < w / 2) ? 48.0f : (96.0f + 50.0f * (static_cast<float>(x) / w));
          float obj = (((x + idx * 2) / 24 + y / 24) & 1) ? 16.0f : -12.0f;
          rng = rng * 1664525u + 1013904223u;
          float g = (static_cast<float>(rng >> 16) / 65535.0f - 0.5f) * 24.0f;
          float val = bg + obj + g * (distort ? 0.72f : 1.0f);
          if (distort) val = std::round(val / 3.0f) * 3.0f;
          val = std::clamp(val, 16.0f, 235.0f) * static_cast<float>(1 << shift);
          write_px(0, x, y, val);
        }
      }
      for (int p = 1; p <= 2; ++p) {
        const int pw = f.plane_width(p), ph = f.plane_height(p);
        for (int y = 0; y < ph; ++y) {
          for (int x = 0; x < pw; ++x) {
            float cval = (p == 1 ? 120.0f : 136.0f) + 12.0f * (static_cast<float>(x) / pw);
            if (distort) cval += 2.0f;
            write_px(p, x, y, std::clamp(cval, 16.0f, 240.0f) * static_cast<float>(1 << shift));
          }
        }
      }
    }
    return f;
  };

  auto check_format = [&](fidelis::core::PixelFormat fmt, fidelis::core::SampleType st,
                          int bits, int nframes) {
    const int w = 160, h = 128;
    fidelis::core::VideoMetadata meta;
    meta.width = w; meta.height = h; meta.num_frames = nframes;
    meta.fps_num = 24; meta.fps_den = 1;
    meta.format = fmt; meta.sample_type = st; meta.bit_depth = bits;
    meta.matrix = (fmt == fidelis::core::PixelFormat::PlanarRGB)
                      ? fidelis::core::ColorMatrix::IdentityRGB
                      : fidelis::core::ColorMatrix::BT709;
    meta.transfer = fidelis::core::ColorTransfer::BT709;
    meta.range = (fmt == fidelis::core::PixelFormat::PlanarRGB)
                     ? fidelis::core::ColorRange::Full
                     : fidelis::core::ColorRange::Limited;

    std::vector<fidelis::core::PlanarFrame> src_all, id_all, dist_all;
    for (int i = 0; i < nframes; ++i) {
      src_all.push_back(make_planar(w, h, i, fmt, st, bits, false));
      id_all.push_back(make_planar(w, h, i, fmt, st, bits, false));
      dist_all.push_back(make_planar(w, h, i, fmt, st, bits, true));
    }

    fidelis::metrics::CvvdpConfig cv_cfg;
    cv_cfg.peak_nits = 100.0f; cv_cfg.fps = 24.0; cv_cfg.transfer = meta.transfer;
    fidelis::core::ThreadPool pool(4);
    fidelis::core::CropRect crop{0, 0, w, h};
    std::vector<fidelis::core::VideoMetadata> emetas = {meta, meta};

    // CPU oracle histories
    fidelis::metrics::CvvdpTemporalState cpu_src_cv, cpu_dist_cv;
    fidelis::metrics::PlaneF prev_src_hf, prev_dist_hf;
    fidelis::metrics::BandingScratch bsc_s, bsc_d;
    fidelis::metrics::BandingTemporalState btemp_s, btemp_d;
    fidelis::metrics::BandingConfig bcfg;
    bcfg.peak_nits = cv_cfg.peak_nits; bcfg.black_nits = cv_cfg.black_nits;
    bcfg.fps = cv_cfg.fps; bcfg.transfer = cv_cfg.transfer;

    int done = 0;
    while (done < nframes) {
      const int cnt = std::min(8, nframes - done);
      std::vector<fidelis::core::PlanarFrame> bs(static_cast<size_t>(cnt));
      std::vector<std::vector<fidelis::core::PlanarFrame>> be(2);
      be[0].resize(static_cast<size_t>(cnt));
      be[1].resize(static_cast<size_t>(cnt));
      for (int b = 0; b < cnt; ++b) {
        auto sv = src_all[static_cast<size_t>(done + b)].cropped_view(crop);
        auto iv = id_all[static_cast<size_t>(done + b)].cropped_view(crop);
        auto dv = dist_all[static_cast<size_t>(done + b)].cropped_view(crop);
        REQUIRE(sv.has_value() && iv.has_value() && dv.has_value());
        bs[static_cast<size_t>(b)] = std::move(*sv);
        be[0][static_cast<size_t>(b)] = std::move(*iv);
        be[1][static_cast<size_t>(b)] = std::move(*dv);
      }

      std::vector<fidelis::metrics::GrainRegime> regimes;
      std::vector<std::vector<FullGpuFrameResult>> gpu_res;
      REQUIRE(full->evaluate_batch(cnt, done, 1, crop, bs, meta, be, emetas, cv_cfg, pool,
                                   regimes, gpu_res));
      REQUIRE(gpu_res.size() == 2 && gpu_res[0].size() == static_cast<size_t>(cnt));

      for (int b = 0; b < cnt; ++b) {
        // Identical encode must be lossless
        const auto& gid = gpu_res[0][static_cast<size_t>(b)];
        REQUIRE_NEAR(gid.s2.score, 100.0, 1e-5);
        REQUIRE_NEAR(gid.cv.jod, 10.0, 1e-5);
        REQUIRE_NEAR(gid.gr.grain_score, 100.0, 1e-4);
        REQUIRE_NEAR(gid.bu.norm3_distance, 0.0, 1e-5);
        REQUIRE_NEAR(gid.bu.peak_local_distance, 0.0, 1e-5);
        REQUIRE_NEAR(gid.band.introduced_jnd, 0.0, 1e-4);

        // Compare distorted encode against CPU reference oracle
        Image3F s_rgb, d_rgb;
        convert_to_linear_rgb(src_all[static_cast<size_t>(done + b)], meta, s_rgb);
        convert_to_linear_rgb(dist_all[static_cast<size_t>(done + b)], meta, d_rgb);
        cpu_src_cv.push_linear_rgb(s_rgb, cv_cfg);
        cpu_dist_cv.push_linear_rgb(d_rgb, cv_cfg);
        auto cpu_cv = fidelis::metrics::evaluate_cvvdp_step(cpu_src_cv, cpu_dist_cv, cv_cfg);
        auto cpu_s2_pyr = fidelis::metrics::precompute_ssimulacra2_source(s_rgb);
        auto cpu_s2 = fidelis::metrics::evaluate_ssimulacra2(cpu_s2_pyr, d_rgb);
        auto cpu_bu = fidelis::metrics::evaluate_butteraugli(s_rgb, d_rgb);
        auto cpu_gp = fidelis::metrics::precompute_grain_source(s_rgb);
        fidelis::metrics::PlaneF cur_dist_hf;
        auto cpu_gr = fidelis::metrics::evaluate_grain_texture(
            cpu_gp, d_rgb, (done + b > 0) ? &prev_src_hf : nullptr,
            (done + b > 0) ? &prev_dist_hf : nullptr, &cur_dist_hf);
        prev_src_hf = std::move(cpu_gp.hf_combined);
        prev_dist_hf = std::move(cur_dist_hf);

        const auto& gd = gpu_res[1][static_cast<size_t>(b)];
        auto cpu_band = fidelis::metrics::evaluate_banding_pair_cpu(
            s_rgb, d_rgb, bcfg, bsc_s, bsc_d, &btemp_s, &btemp_d, 1);
        REQUIRE_NEAR(gd.cv.jod, cpu_cv.jod, 0.05);
        REQUIRE_NEAR(gd.s2.score, cpu_s2.score, 0.35);
        REQUIRE_NEAR(gd.gr.grain_score, cpu_gr.grain_score, 0.50);
        REQUIRE_NEAR(gd.gr.temporal_refresh_ratio, cpu_gr.temporal_refresh_ratio, 0.02);
        REQUIRE_NEAR(gd.bu.norm3_distance, cpu_bu.norm3_distance, 0.005);
        REQUIRE_NEAR(gd.bu.peak_local_distance, cpu_bu.peak_local_distance, 0.005);
        REQUIRE_NEAR(gd.band.severity_jnd, cpu_band.severity_jnd, 0.06);
        REQUIRE_NEAR(gd.band.introduced_jnd, cpu_band.introduced_jnd, 0.06);
      }
      done += cnt;
    }
  };

  check_format(fidelis::core::PixelFormat::YUV420, fidelis::core::SampleType::UInt8, 8, 12);
  check_format(fidelis::core::PixelFormat::YUV420, fidelis::core::SampleType::UInt16, 10, 4);
  check_format(fidelis::core::PixelFormat::PlanarRGB, fidelis::core::SampleType::UInt8, 8, 4);
}

FIDELIS_TEST(vulkan_banding_pipeline_cpu_parity) {
  auto bp = VulkanBandingPipeline::try_create();
  if (!bp || !bp->is_available()) {
    std::cout << "  [SKIP] No Vulkan device available on this host\n";
    return;
  }

  const int w = 256, h = 128, nframes = 10;
  fidelis::core::VideoMetadata meta;
  meta.width = w; meta.height = h; meta.num_frames = nframes;
  meta.fps_num = 24; meta.fps_den = 1;
  meta.format = fidelis::core::PixelFormat::YUV420;
  meta.sample_type = fidelis::core::SampleType::UInt8;
  meta.bit_depth = 8;
  meta.matrix = fidelis::core::ColorMatrix::BT709;
  meta.transfer = fidelis::core::ColorTransfer::BT709;
  meta.range = fidelis::core::ColorRange::Limited;

  auto make_yuv_frame = [&](int mode) {
    fidelis::core::PlanarFrame f;
    f.allocate(w, h, meta.format, meta.sample_type, meta.bit_depth);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(w - 1);
        float yv = 60.0f + t * 110.0f;
        if (mode == 1) {
          // Quantized luma staircase (10 bands)
          yv = 60.0f + std::floor(t * 10.0f + 0.5f) * 11.0f;
        } else if (mode == 2) {
          // Constant luma for pure chroma banding test
          yv = 110.0f;
        }
        f.data(0)[static_cast<size_t>(y) * f.stride(0) + x] =
            static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
      }
    }
    const int cw = f.plane_width(1), ch = f.plane_height(1);
    for (int y = 0; y < ch; ++y) {
      for (int x = 0; x < cw; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(cw - 1);
        float u = 128.0f, v = 128.0f;
        if (mode == 2) {
          const float q = std::floor(t * 9.0f + 0.5f) / 9.0f;
          u = 100.0f + q * 56.0f;
          v = 156.0f - q * 56.0f;
        }
        f.data(1)[static_cast<size_t>(y) * f.stride(1) + x] = static_cast<uint8_t>(std::lround(u));
        f.data(2)[static_cast<size_t>(y) * f.stride(2) + x] = static_cast<uint8_t>(std::lround(v));
      }
    }
    return f;
  };

  std::vector<fidelis::core::PlanarFrame> ref_all, luma_band_all, chroma_band_all;
  for (int i = 0; i < nframes; ++i) {
    ref_all.push_back(make_yuv_frame(0));
    // Alternate to exercise temporal state across 2 batches (6 + 4 frames)
    luma_band_all.push_back(make_yuv_frame((i % 3 == 0) ? 0 : 1));
    chroma_band_all.push_back(make_yuv_frame(2));
  }

  fidelis::metrics::BandingConfig cfg;
  cfg.peak_nits = 100.0f; cfg.fps = 24.0; cfg.transfer = meta.transfer;
  fidelis::core::ThreadPool pool(4);
  fidelis::core::CropRect crop{0, 0, w, h};
  std::vector<fidelis::core::VideoMetadata> imetas = {meta, meta};

  fidelis::metrics::BandingScratch sc_r, sc_l, sc_c;
  fidelis::metrics::BandingTemporalState ts_r1, ts_r2, ts_l, ts_c;
  bp->reset_temporal_state();

  int done = 0;
  while (done < nframes) {
    const int cnt = std::min(6, nframes - done);
    std::vector<fidelis::core::PlanarFrame> bref(static_cast<size_t>(cnt));
    std::vector<std::vector<fidelis::core::PlanarFrame>> bin(2);
    bin[0].resize(static_cast<size_t>(cnt));
    bin[1].resize(static_cast<size_t>(cnt));
    for (int b = 0; b < cnt; ++b) {
      auto rv = ref_all[static_cast<size_t>(done + b)].cropped_view(crop);
      auto lv = luma_band_all[static_cast<size_t>(done + b)].cropped_view(crop);
      auto cv = chroma_band_all[static_cast<size_t>(done + b)].cropped_view(crop);
      REQUIRE(rv.has_value() && lv.has_value() && cv.has_value());
      bref[static_cast<size_t>(b)] = std::move(*rv);
      bin[0][static_cast<size_t>(b)] = std::move(*lv);
      bin[1][static_cast<size_t>(b)] = std::move(*cv);
    }

    std::vector<std::vector<fidelis::metrics::BandingFrameResult>> gres;
    REQUIRE(bp->evaluate_batch(cnt, 1, crop, &bref, &meta, bin, imetas, cfg, pool, gres));
    REQUIRE(gres.size() == 2 && gres[0].size() == static_cast<size_t>(cnt));

    for (int b = 0; b < cnt; ++b) {
      Image3F r_rgb, l_rgb, c_rgb;
      convert_to_linear_rgb(ref_all[static_cast<size_t>(done + b)], meta, r_rgb);
      convert_to_linear_rgb(luma_band_all[static_cast<size_t>(done + b)], meta, l_rgb);
      convert_to_linear_rgb(chroma_band_all[static_cast<size_t>(done + b)], meta, c_rgb);

      auto cpu_l = fidelis::metrics::evaluate_banding_pair_cpu(r_rgb, l_rgb, cfg, sc_r, sc_l, &ts_r1, &ts_l, 1);
      auto cpu_c = fidelis::metrics::evaluate_banding_pair_cpu(r_rgb, c_rgb, cfg, sc_r, sc_c, &ts_r2, &ts_c, 1);

      REQUIRE_NEAR(gres[0][static_cast<size_t>(b)].severity_jnd, cpu_l.severity_jnd, 0.06);
      REQUIRE_NEAR(gres[0][static_cast<size_t>(b)].introduced_jnd, cpu_l.introduced_jnd, 0.06);
      REQUIRE_NEAR(gres[0][static_cast<size_t>(b)].banding_score, cpu_l.banding_score, 0.40);
      REQUIRE_NEAR(gres[1][static_cast<size_t>(b)].chroma_jnd, cpu_c.chroma_jnd, 0.06);
      REQUIRE_NEAR(gres[1][static_cast<size_t>(b)].severity_jnd, cpu_c.severity_jnd, 0.06);
      REQUIRE(gres[1][static_cast<size_t>(b)].chroma_jnd > 1.0);
    }
    done += cnt;
  }
}

FIDELIS_TEST(vulkan_software_adapter_filter_and_adaptive_vram_stepdown) {
  // Verify software/emulated Vulkan adapter detection across all host environments
  REQUIRE(is_software_vulkan_adapter_name("llvmpipe (LLVM 17.0.6, 256 bits)"));
  REQUIRE(is_software_vulkan_adapter_name("Mesa Lavapipe CPU"));
  REQUIRE(is_software_vulkan_adapter_name("SwiftShader Device (Subzero)"));
  REQUIRE(is_software_vulkan_adapter_name("Microsoft Basic Render Driver"));
  REQUIRE(is_software_vulkan_adapter_name("Direct3D12 (WARP)"));
  REQUIRE(!is_software_vulkan_adapter_name("NVIDIA GeForce RTX 4090"));
  REQUIRE(!is_software_vulkan_adapter_name("AMD Radeon RX 7900 XTX"));
  REQUIRE(!is_software_vulkan_adapter_name("Intel(R) Arc(TM) A770 Graphics"));

  auto full = VulkanFullPipeline::try_create(false);
  auto bp = VulkanBandingPipeline::try_create(false);
  if (!full || !full->is_available() || !bp || !bp->is_available()) {
    std::cout << "  [SKIP] No hardware Vulkan 1.3 GPU available on this host\n";
    return;
  }

  // 1. Verify full batch succeeds at default unlimited VRAM budget
  const int w = 320, h = 192;
  const size_t raw_bytes = static_cast<size_t>(w) * h * 3 + 64;
  REQUIRE(full->reserve_for_stream(w, h, 8, 1, raw_bytes) == 8);
  REQUIRE(full->last_error_status() == GpuEvalStatus::Ok);
  REQUIRE(bp->reserve_for_stream(w, h, 8, raw_bytes) == 8);
  REQUIRE(bp->last_error_status() == GpuEvalStatus::Ok);

  // 2. Constrain VRAM budget so batch=8 fails and adaptive step-down lands in [1..4]
  // At 320x192, img_stride ~ 737 KB; full batch=8 needs ~55 MB, batch=2 needs ~22 MB
  full->set_vram_budget_override_for_test(30ULL << 20);
  const int stepped_full = full->reserve_for_stream(w, h, 8, 1, raw_bytes);
  REQUIRE(stepped_full >= 1 && stepped_full < 8);
  REQUIRE(full->last_error_status() == GpuEvalStatus::Ok);

  bp->set_vram_budget_override_for_test(8ULL << 20);
  const int stepped_band = bp->reserve_for_stream(w, h, 8, raw_bytes);
  REQUIRE(stepped_band >= 1 && stepped_band < 8);
  REQUIRE(bp->last_error_status() == GpuEvalStatus::Ok);

  // 3. Impossible VRAM cap (1 KB) must cleanly fail with OutOfVram diagnostic
  full->set_vram_budget_override_for_test(1024);
  REQUIRE(full->reserve_for_stream(w, h, 8, 1, raw_bytes) == 0);
  REQUIRE(full->last_error_status() == GpuEvalStatus::OutOfVram);
  REQUIRE(full->last_error_message().find("Insufficient GPU VRAM") != std::string::npos);

  bp->set_vram_budget_override_for_test(1024);
  REQUIRE(bp->reserve_for_stream(w, h, 8, raw_bytes) == 0);
  REQUIRE(bp->last_error_status() == GpuEvalStatus::OutOfVram);
  REQUIRE(bp->last_error_message().find("Insufficient GPU VRAM") != std::string::npos);

  // 4. Restoring unlimited budget re-enables full batch=8 cleanly
  full->set_vram_budget_override_for_test(0);
  REQUIRE(full->reserve_for_stream(w, h, 8, 1, raw_bytes) == 8);

  // 5. Dirty-lines pipeline adaptive VRAM step-down & OOM diagnostic
  auto dlp = VulkanDirtyLinesPipeline::try_create(false);
  REQUIRE(dlp && dlp->is_available());
  REQUIRE(dlp->reserve_for_stream(w, h, 8, raw_bytes) == 8);
  dlp->set_vram_budget_override_for_test(8ULL << 20);
  const int stepped_dl = dlp->reserve_for_stream(w, h, 8, raw_bytes);
  REQUIRE(stepped_dl >= 1 && stepped_dl < 8);
  REQUIRE(dlp->last_error_status() == GpuEvalStatus::Ok);
  dlp->set_vram_budget_override_for_test(1024);
  REQUIRE(dlp->reserve_for_stream(w, h, 8, raw_bytes) == 0);
  REQUIRE(dlp->last_error_status() == GpuEvalStatus::OutOfVram);
  dlp->set_vram_budget_override_for_test(0);
  REQUIRE(dlp->reserve_for_stream(w, h, 8, raw_bytes) == 8);
}

FIDELIS_TEST(vulkan_dirty_lines_pipeline_parity) {
  auto dlp = VulkanDirtyLinesPipeline::try_create(false);
  if (!dlp || !dlp->is_available()) {
    std::cout << "  [SKIP] No hardware Vulkan 1.3 GPU available on this host\n";
    return;
  }

  auto make_clip = [](int w, int h, int nframes, fidelis::core::PixelFormat fmt,
                      fidelis::core::SampleType st, int bits, int mode) {
    std::vector<fidelis::core::PlanarFrame> frames(static_cast<size_t>(nframes));
    const float maxv = static_cast<float>((1 << bits) - 1);
    const bool is_rgb = (fmt == fidelis::core::PixelFormat::PlanarRGB);
    for (int f = 0; f < nframes; ++f) {
      frames[static_cast<size_t>(f)].allocate(w, h, fmt, st, bits);
      auto& fr = frames[static_cast<size_t>(f)];
      const int cw = fr.plane_width(1), ch = fr.plane_height(1);
      for (int y = 0; y < h; ++y) {
        const bool matte = (mode == 4) && (y < 24 || y >= h - 24);
        for (int x = 0; x < w; ++x) {
          float yv = matte ? 0.0f : (0.35f + 0.18f * static_cast<float>(x) / w + 0.05f * std::sin(x * 0.06f));
          if (mode == 1 && (y == 0 || y == h - 1)) yv *= 0.65f;
          if (mode == 2 && y == 0) yv = std::min(0.95f, yv * 1.35f + 0.08f);
          if (mode == 2 && y == 1) yv *= 0.78f;
          if (mode == 3 && y == h - 1) yv = 0.0f;
          if (mode == 4 && y == 24) yv *= 0.62f;
          if (is_rgb) {
            const float r = std::clamp(yv, 0.0f, 1.0f);
            for (int p = 0; p < 3; ++p) {
              fr.data(p)[static_cast<size_t>(y) * fr.stride(p) + static_cast<size_t>(x)] =
                  static_cast<uint8_t>(std::lround(r * 255.0f));
            }
          } else {
            const float yn = 16.0f / 255.0f + (219.0f / 255.0f) * std::clamp(yv, 0.0f, 1.0f);
            uint8_t* row = fr.data(0) + static_cast<size_t>(y) * fr.stride(0);
            if (st == fidelis::core::SampleType::UInt8) row[x] = static_cast<uint8_t>(std::lround(yn * 255.0f));
            else reinterpret_cast<uint16_t*>(row)[x] = static_cast<uint16_t>(std::lround(yn * maxv));
          }
        }
      }
      if (!is_rgb) {
        for (int p = 1; p < 3; ++p) {
          for (int y = 0; y < ch; ++y) {
            uint8_t* row = fr.data(p) + static_cast<size_t>(y) * fr.stride(p);
            for (int x = 0; x < cw; ++x) {
              if (st == fidelis::core::SampleType::UInt8) row[x] = 128;
              else reinterpret_cast<uint16_t*>(row)[x] = static_cast<uint16_t>(1 << (bits - 1));
            }
          }
        }
      }
    }
    return frames;
  };

  fidelis::core::ThreadPool pool(4);
  fidelis::metrics::DirtyLinesConfig cfg;
  for (int mode : {0, 1, 2, 3, 4}) {
    const auto fmt = (mode == 2) ? fidelis::core::PixelFormat::PlanarRGB : fidelis::core::PixelFormat::YUV420;
    const auto st = (mode == 1) ? fidelis::core::SampleType::UInt16 : fidelis::core::SampleType::UInt8;
    const int bits = (mode == 1) ? 10 : 8;
    const int w = 320, h = 180, nf = 6;
    fidelis::core::VideoMetadata meta;
    meta.width = w; meta.height = h; meta.num_frames = nf;
    meta.fps_num = 24; meta.fps_den = 1; meta.format = fmt; meta.sample_type = st; meta.bit_depth = bits;
    meta.matrix = (fmt == fidelis::core::PixelFormat::PlanarRGB) ? fidelis::core::ColorMatrix::IdentityRGB
                                                                 : fidelis::core::ColorMatrix::BT709;
    meta.transfer = fidelis::core::ColorTransfer::BT709;
    meta.range = (fmt == fidelis::core::PixelFormat::PlanarRGB) ? fidelis::core::ColorRange::Full
                                                                : fidelis::core::ColorRange::Limited;

    auto clip = make_clip(w, h, nf, fmt, st, bits, mode);
    std::vector<fidelis::metrics::DirtyFrameRaw> gpu_raw, cpu_raw;
    REQUIRE(dlp->evaluate_batch(nf, clip, meta, cfg, pool, gpu_raw));
    fidelis::metrics::DirtyLinesScratch sc;
    const float jb = fidelis::metrics::barten_jnd_black_floor(cfg.black_nits);
    std::vector<int> idx;
    for (int i = 0; i < nf; ++i) {
      Image3F rgb;
      convert_to_linear_rgb(clip[static_cast<size_t>(i)], meta, rgb);
      fidelis::metrics::DirtyFrameBounds b{};
      std::array<float, 16> g{};
      int ms = 0;
      fidelis::metrics::compute_dirty_lines_segments_cpu(rgb, cfg, sc, b, g, sc.segs, ms);
      cpu_raw.push_back(fidelis::metrics::reduce_dirty_frame_raw(b, g, sc.segs.data(), ms, jb));
      idx.push_back(i);
    }
    auto sg = fidelis::metrics::finalize_dirty_lines_sequence(idx, gpu_raw, w, h, 24.0, cfg.range_threshold_jnd);
    auto scpu = fidelis::metrics::finalize_dirty_lines_sequence(idx, cpu_raw, w, h, 24.0, cfg.range_threshold_jnd);
    REQUIRE(sg.recommended_crop.y == scpu.recommended_crop.y);
    REQUIRE(sg.recommended_crop.height == scpu.recommended_crop.height);
    for (int i = 0; i < nf; ++i) {
      REQUIRE_NEAR(sg.frames[static_cast<size_t>(i)].frame_severity_jnd,
                   scpu.frames[static_cast<size_t>(i)].frame_severity_jnd, 0.08);
      REQUIRE_NEAR(sg.frames[static_cast<size_t>(i)].cleanliness_score,
                   scpu.frames[static_cast<size_t>(i)].cleanliness_score, 0.25);
    }
  }
}
