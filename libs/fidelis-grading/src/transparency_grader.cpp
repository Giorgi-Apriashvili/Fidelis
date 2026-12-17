#include "fidelis/grading/transparency_grader.hpp"

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/compute/vulkan_full_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/io/preflight.hpp"
#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis/metrics/ssimulacra2.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <memory>
#include <numeric>
#include <thread>

namespace fidelis::grading {

namespace {

double piecewise_lerp(double x, const std::vector<std::pair<double, double>>& pts) {
  if (x <= pts.front().first) return pts.front().second;
  if (x >= pts.back().first) return pts.back().second;
  for (size_t i = 1; i < pts.size(); ++i) {
    if (x <= pts[i].first) {
      const double t = (x - pts[i - 1].first) / (pts[i].first - pts[i - 1].first);
      return pts[i - 1].second + t * (pts[i].second - pts[i - 1].second);
    }
  }
  return pts.back().second;
}

double map_cvvdp_grade(double jod) {
  static const std::vector<std::pair<double, double>> kPts = {
      {7.50, 0.0}, {9.10, 38.0}, {9.50, 64.0}, {9.70, 80.0},
      {9.80, 88.5}, {9.88, 94.0}, {9.94, 97.5}, {10.0, 100.0}};
  return piecewise_lerp(jod, kPts);
}

double map_ssimu2_grade(double s) {
  static const std::vector<std::pair<double, double>> kPts = {
      {0.0, 0.0}, {55.0, 40.0}, {76.0, 68.0}, {85.0, 82.0},
      {89.0, 88.0}, {93.0, 93.0}, {96.5, 97.0}, {100.0, 100.0}};
  return piecewise_lerp(s, kPts);
}

double map_peak_grade(double peak) {
  static const std::vector<std::pair<double, double>> kPts = {
      {0.00, 100.0}, {0.12, 97.5}, {0.28, 93.0}, {0.50, 85.0},
      {0.90, 68.0}, {1.80, 40.0}, {4.00, 0.0}};
  return piecewise_lerp(peak, kPts);
}

TransparencyTier classify_tier(double score) noexcept {
  if (score >= 97.0) return TransparencyTier::ReferenceMaster;
  if (score >= 93.0) return TransparencyTier::ArchivalTransparent;
  if (score >= 88.0) return TransparencyTier::VisuallyTransparent;
  if (score >= 82.0) return TransparencyTier::PlaybackTransparent;
  if (score >= 70.0) return TransparencyTier::NearTransparent;
  if (score >= 50.0) return TransparencyTier::PerceptibleLoss;
  return TransparencyTier::Degraded;
}

double percentile(std::vector<double> vals, double q) {
  if (vals.empty()) return 0.0;
  std::sort(vals.begin(), vals.end());
  const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(vals.size() - 1);
  const size_t lo = static_cast<size_t>(std::floor(pos));
  const size_t hi = std::min(lo + 1, vals.size() - 1);
  return vals[lo] + (pos - static_cast<double>(lo)) * (vals[hi] - vals[lo]);
}

double harmonic_mean(const std::vector<double>& vals) {
  if (vals.empty()) return 100.0;
  double inv_sum = 0.0;
  for (double v : vals) inv_sum += 1.0 / std::max(v, 1.0);
  return static_cast<double>(vals.size()) / inv_sum;
}

struct FrameSample {
  int frame_idx = 0;
  double composite = 100.0;
  double cvvdp_jod = 10.0;
  double ssimu2 = 100.0;
  double grain = 100.0;
  double shadow_ret = 1.0;
  double bald_p5 = 1.0;
  double temp_ref = 1.0;
  double oversharp = 0.0;
  double b_norm3 = 0.0;
  double b_peak = 0.0;
  double flicker_d = 0.0;
  double ring_d = 0.0;
  metrics::BandingFrameResult band;
  bool zero_dist = false;
};

std::string diagnose_window(const std::vector<FrameSample>& fs, size_t lo, size_t hi, double win_score) {
  double sh = 0, bald = 0, tr = 0, fl = 0, rg = 0, pk = 0, ov = 0, bi = 0, bch = 0, bsh = 0;
  const double inv = 1.0 / static_cast<double>(hi - lo);
  for (size_t i = lo; i < hi; ++i) {
    sh += fs[i].shadow_ret; bald += fs[i].bald_p5; tr += fs[i].temp_ref;
    fl += fs[i].flicker_d; rg += fs[i].ring_d; pk += fs[i].b_peak; ov += fs[i].oversharp;
    bi += fs[i].band.introduced_jnd; bch += fs[i].band.chroma_jnd; bsh += fs[i].band.shadow_jnd;
  }
  sh *= inv; bald *= inv; tr *= inv; fl *= inv; rg *= inv; pk *= inv; ov *= inv;
  bi *= inv; bch *= inv; bsh *= inv;
  if (ov > 4.0) return "Artificial oversharpening / HF boost";
  if (bi > 1.8) {
    if (bch > 0.70 && bch > 0.65 * bsh) return "Encoder-introduced chroma banding";
    if (bsh >= 0.75) return "Encoder-introduced shadow banding";
    return "Encoder-introduced gradient banding";
  }
  if (tr < 0.65) return "Sticky / frozen temporal grain";
  if (sh < 0.78) return "Shadow grain stripping";
  if (bald < 0.78) return "Localized bald patch / smearing";
  if (fl > 0.35) return "Temporal flicker / quantizer pumping";
  if (pk > 2.2) return "Localized peak defect";
  if (rg > 0.12) return "Ringing / blockiness artifact";
  if (win_score >= 97.0) return "Negligible master-level variance";
  if (bi > 0.85) return "Mild encoder-introduced banding";
  if (ov > 1.2) return "Mild HF sharpening / grain boost";
  if (tr < 0.86) return "Mild temporal grain damping";
  if (sh < 0.93) return "Mild dark-shadow grain softening";
  if (bald < 0.88) return "Mild localized grain softening";
  if (fl > 0.16) return "Mild temporal B-frame fluctuation";
  if (pk > 0.55) return "Mild localized detail / edge loss";
  if (rg > 0.05) return "Mild ringing / mosquito noise";
  return "General structural compression loss";
}

struct SpatialWorkspace {
  std::vector<color::Image3F> src_rgb;
  std::vector<color::Image3F> enc_rgb;
  metrics::Ssimulacra2SourcePyramid ssimu2_pyr;
  metrics::Ssimulacra2Scratch ssimu2_sc;
  metrics::ButteraugliScratch butter_sc;
  metrics::SourceGrainPrecompute grain_pre;
  metrics::GrainScratch grain_sc;
  metrics::BandingScratch band_sc;
};

struct CropBatchRing {
  core::CropRect rect;
  std::array<color::Image3F, 3> carry_dkl;  // lag -1, -2, -3 before current batch
  metrics::PlaneF carry_hf;
  std::vector<color::Image3F> batch_dkl;
  std::vector<metrics::PlaneF> batch_hf;
  std::vector<std::vector<uint8_t>> batch_non_edge;
  std::vector<double> batch_sigma;
  std::vector<metrics::GrainRegime> batch_regime;
  std::vector<std::vector<metrics::BandingTileStats>> batch_band_tiles;
  std::vector<int> batch_band_tx, batch_band_ty;

  void init(int bsize) {
    batch_dkl.resize(static_cast<size_t>(bsize));
    batch_hf.resize(static_cast<size_t>(bsize));
    batch_non_edge.resize(static_cast<size_t>(bsize));
    batch_sigma.assign(static_cast<size_t>(bsize), 0.0);
    batch_regime.assign(static_cast<size_t>(bsize), metrics::GrainRegime::CleanDigital);
    batch_band_tiles.resize(static_cast<size_t>(bsize));
    batch_band_tx.assign(static_cast<size_t>(bsize), 0);
    batch_band_ty.assign(static_cast<size_t>(bsize), 0);
  }

  const color::Image3F* dkl_at(int total_prev, int b, int lag) const noexcept {
    const int g = std::max(0, total_prev + b - lag);
    const int rel = g - total_prev;
    if (rel >= 0) return &batch_dkl[static_cast<size_t>(rel)];
    return &carry_dkl[static_cast<size_t>(-rel - 1)];
  }

  void rotate_carry(int total_prev, int count) {
    if (count <= 0) return;
    std::array<color::Image3F, 3> next_carry;
    auto copy_img = [](const color::Image3F& s, color::Image3F& d) {
      d.allocate(s.width(), s.height());
      const size_t rb = static_cast<size_t>(s.width()) * sizeof(float);
      for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < s.height(); ++y) std::memcpy(d.row(c, y), s.row(c, y), rb);
      }
    };
    if (count >= 3) {
      std::swap(carry_dkl[0], batch_dkl[static_cast<size_t>(count - 1)]);
      std::swap(carry_dkl[1], batch_dkl[static_cast<size_t>(count - 2)]);
      std::swap(carry_dkl[2], batch_dkl[static_cast<size_t>(count - 3)]);
    } else {
      for (int k = 0; k < 3; ++k) copy_img(*dkl_at(total_prev, count - 1, k), next_carry[static_cast<size_t>(k)]);
      carry_dkl = std::move(next_carry);
    }
    std::swap(carry_hf, batch_hf[static_cast<size_t>(count - 1)]);
  }
};

struct BatchSlotTemp {
  metrics::Ssimulacra2Result s2;
  metrics::GrainFrameResult gr;
  metrics::ButteraugliResult bu;
  metrics::BandingFrameResult band;
  std::vector<metrics::BandingTileStats> band_tiles;
  int band_tx = 0, band_ty = 0;
  double cv_ch[4] = {0.0, 0.0, 0.0, 0.0};
};

struct EncodeRuntime {
  std::string name;
  io::IVideoSource* source = nullptr;
  io::AlignmentResult align;
  size_t crop_cache_idx = 0;
  std::array<color::Image3F, 3> carry_dkl;
  metrics::PlaneF carry_hf;
  std::vector<color::Image3F> batch_dkl;
  std::vector<metrics::PlaneF> batch_hf;
  std::vector<BatchSlotTemp> temp;
  std::vector<FrameSample> samples;
  metrics::BandingTemporalState band_src_temp;
  metrics::BandingTemporalState band_enc_temp;

  void init(int bsize) {
    batch_dkl.resize(static_cast<size_t>(bsize));
    batch_hf.resize(static_cast<size_t>(bsize));
    temp.resize(static_cast<size_t>(bsize));
  }

  const color::Image3F* dkl_at(int total_prev, int b, int lag) const noexcept {
    const int g = std::max(0, total_prev + b - lag);
    const int rel = g - total_prev;
    if (rel >= 0) return &batch_dkl[static_cast<size_t>(rel)];
    return &carry_dkl[static_cast<size_t>(-rel - 1)];
  }

  void rotate_carry(int total_prev, int count) {
    if (count <= 0) return;
    if (count >= 3) {
      std::swap(carry_dkl[0], batch_dkl[static_cast<size_t>(count - 1)]);
      std::swap(carry_dkl[1], batch_dkl[static_cast<size_t>(count - 2)]);
      std::swap(carry_dkl[2], batch_dkl[static_cast<size_t>(count - 3)]);
    } else {
      std::array<color::Image3F, 3> next_carry;
      for (int k = 0; k < 3; ++k) {
        const auto* s = dkl_at(total_prev, count - 1, k);
        next_carry[static_cast<size_t>(k)].allocate(s->width(), s->height());
        const size_t rb = static_cast<size_t>(s->width()) * sizeof(float);
        for (int c = 0; c < 3; ++c) {
          for (int y = 0; y < s->height(); ++y) std::memcpy(next_carry[static_cast<size_t>(k)].row(c, y), s->row(c, y), rb);
        }
      }
      carry_dkl = std::move(next_carry);
    }
    std::swap(carry_hf, batch_hf[static_cast<size_t>(count - 1)]);
  }
};

struct RawDecodeBatch {
  int count = 0;
  bool hit_eof = false;
  std::vector<int> frame_indices;
  std::vector<core::PlanarFrame> src_frames;
  std::vector<std::vector<core::PlanarFrame>> enc_frames;
  std::string error;

  void init(int bsize, size_t n_enc) {
    frame_indices.resize(static_cast<size_t>(bsize));
    src_frames.resize(static_cast<size_t>(bsize));
    enc_frames.resize(n_enc);
    for (auto& v : enc_frames) v.resize(static_cast<size_t>(bsize));
  }
};

void decode_raw_batch(RawDecodeBatch& dst, io::IVideoSource& source,
                      const std::vector<EncodeRuntime>& runtimes,
                      int start_f, int stride, int end_f, int max_count,
                      bool parallel_io, int already_decoded) {
  dst.count = 0;
  dst.hit_eof = false;
  dst.error.clear();
  int n = 0;
  for (int f = start_f; f < end_f && n < max_count; f += stride) {
    dst.frame_indices[static_cast<size_t>(n++)] = f;
  }
  if (n == 0) return;

  std::vector<std::string> stream_errs(1 + runtimes.size());
  int src_got = 0;
  std::vector<int> enc_got(runtimes.size(), 0);
  auto read_src = [&]() {
    for (int i = 0; i < n; ++i) {
      auto r = source.read_frame(dst.frame_indices[static_cast<size_t>(i)],
                                 dst.src_frames[static_cast<size_t>(i)]);
      if (r.has_value()) {
        ++src_got;
      } else if (!source.is_random_access() && r.error().find("EOF") != std::string::npos &&
                 (already_decoded + i) > 0) {
        break;
      } else {
        stream_errs[0] = "Source read failed: " + r.error();
        return;
      }
    }
  };
  auto read_enc = [&](size_t e) {
    const auto& rt = runtimes[e];
    const int max_ef = rt.source->metadata().num_frames - 1;
    for (int i = 0; i < n; ++i) {
      const int ef = std::clamp(dst.frame_indices[static_cast<size_t>(i)] + rt.align.encode_frame_offset, 0, max_ef);
      auto r = rt.source->read_frame(ef, dst.enc_frames[e][static_cast<size_t>(i)]);
      if (r.has_value()) {
        ++enc_got[e];
      } else if (!rt.source->is_random_access() && r.error().find("EOF") != std::string::npos &&
                 (already_decoded + i) > 0) {
        break;
      } else {
        stream_errs[1 + e] = std::format("[{}] Frame {} read failed: {}", rt.name, ef, r.error());
        return;
      }
    }
  };

  if (parallel_io && !runtimes.empty()) {
    std::vector<std::jthread> io_threads;
    io_threads.reserve(1 + runtimes.size());
    io_threads.emplace_back(read_src);
    for (size_t e = 0; e < runtimes.size(); ++e) io_threads.emplace_back([&, e]() { read_enc(e); });
  } else {
    read_src();
    for (size_t e = 0; e < runtimes.size(); ++e) read_enc(e);
  }

  for (const auto& err : stream_errs) {
    if (!err.empty()) { dst.error = err; return; }
  }
  int common_got = src_got;
  for (int g : enc_got) common_got = std::min(common_got, g);
  dst.count = common_got;
  dst.hit_eof = (common_got < n);
}

}  // namespace

std::expected<GradeSessionResult, std::string> grade_encodes(
    io::IVideoSource& source,
    const std::vector<std::pair<std::string, io::IVideoSource*>>& encodes,
    const GradeOptions& opts) {
  if (encodes.empty()) return std::unexpected("At least one encode input is required");

  core::ThreadPool pool(opts.num_threads);
  GradeSessionResult session;
  session.source_meta = source.metadata();
  session.source_backend = source.backend_description();
  session.threads_used = pool.num_threads();

  std::unique_ptr<compute::VulkanFullPipeline> vk_full;
  const bool allow_sw_vk = (opts.backend == ComputeBackendPref::Vulkan);
  if (opts.backend != ComputeBackendPref::Cpu) vk_full = compute::VulkanFullPipeline::try_create(allow_sw_vk);
  if (vk_full && vk_full->is_available()) {
    session.compute_backend = std::format("Vulkan ({}) + AVX2 ({}T)", vk_full->device_name(), pool.num_threads());
  } else if (opts.backend == ComputeBackendPref::Vulkan) {
    return std::unexpected(
        "Vulkan 1.3 compute backend requested explicitly, but no compatible Vulkan 1.3 GPU was found "
        "(update GPU drivers or use --backend cpu)");
  } else {
    session.compute_backend = std::format("CPU AVX2 ({}T)", pool.num_threads());
  }

  std::vector<CropBatchRing> crop_caches;
  std::vector<EncodeRuntime> runtimes;
  runtimes.reserve(encodes.size());

  int common_frames = source.metadata().num_frames;
  for (const auto& [name, enc_ptr] : encodes) {
    auto align_res = io::run_preflight_alignment(source, *enc_ptr, opts.manual_crop);
    if (!align_res.has_value()) return std::unexpected(std::format("[{}] {}", name, align_res.error()));
    common_frames = std::min(common_frames, align_res->comparable_frames);

    size_t cache_idx = crop_caches.size();
    for (size_t i = 0; i < crop_caches.size(); ++i) {
      if (crop_caches[i].rect == align_res->source_crop) { cache_idx = i; break; }
    }
    if (cache_idx == crop_caches.size()) {
      CropBatchRing c; c.rect = align_res->source_crop;
      crop_caches.push_back(std::move(c));
    }
    EncodeRuntime rt;
    rt.name = name; rt.source = enc_ptr; rt.align = std::move(*align_res); rt.crop_cache_idx = cache_idx;
    runtimes.push_back(std::move(rt));
  }

  const int stride = std::max(1, opts.frame_stride);
  const int start_f = std::clamp(opts.start_frame, 0, std::max(0, common_frames - 1));
  const int end_f = (opts.max_frames > 0)
                        ? std::min(common_frames, start_f + opts.max_frames * stride)
                        : common_frames;
  const int total_steps = (end_f > start_f) ? ((end_f - start_f + stride - 1) / stride) : 0;
  if (total_steps <= 0) return std::unexpected("No frames selected in requested range");

  const int n_enc = static_cast<int>(runtimes.size());
  const int gpu_w = crop_caches[0].rect.width;
  const int gpu_h = crop_caches[0].rect.height;
  bool use_gpu_full = (vk_full != nullptr && vk_full->is_available() && crop_caches.size() == 1);
  int batch_size = 12;
  if (use_gpu_full) {
    const int desired = std::min(total_steps, vk_full->max_batch_frames(gpu_w, gpu_h));
    size_t worst_bps = static_cast<size_t>(source.metadata().bytes_per_sample());
    for (const auto& rt : runtimes) {
      worst_bps = std::max(worst_bps, static_cast<size_t>(rt.source->metadata().bytes_per_sample()));
    }
    const size_t est_raw = static_cast<size_t>(gpu_w) * static_cast<size_t>(gpu_h) * 3 * worst_bps + 64;
    const int reserved = vk_full->reserve_for_stream(gpu_w, gpu_h, desired, n_enc, est_raw);
    if (reserved > 0) {
      batch_size = reserved;
      if (reserved < desired) {
        runtimes[0].align.warnings.push_back(std::format(
            "GPU VRAM constrained on {}: stepped batch size from {} -> {} frames",
            vk_full->device_name(), desired, reserved));
      }
    } else if (opts.backend == ComputeBackendPref::Vulkan) {
      return std::unexpected(vk_full->last_error_message());
    } else {
      runtimes[0].align.warnings.push_back(std::format(
          "{}; falling back to CPU AVX2 ({}T)", vk_full->last_error_message(), pool.num_threads()));
      use_gpu_full = false;
      session.compute_backend = std::format("CPU AVX2 ({}T)", pool.num_threads());
    }
  }
  if (!use_gpu_full) {
    batch_size = std::min(total_steps, (encodes.size() == 1 && pool.num_threads() >= 16) ? 16 : 12);
  }

  std::vector<core::VideoMetadata> enc_metas;
  enc_metas.reserve(runtimes.size());
  for (auto& rt : runtimes) {
    rt.samples.reserve(static_cast<size_t>(total_steps));
    enc_metas.push_back(rt.source->metadata());
  }

  std::vector<SpatialWorkspace> spatial_ws;
  std::vector<metrics::CvvdpChannelScratch> cvvdp_ws;
  if (!use_gpu_full) {
    for (auto& cc : crop_caches) cc.init(batch_size);
    for (auto& rt : runtimes) rt.init(batch_size);
    spatial_ws.resize(static_cast<size_t>(batch_size));
    for (auto& ws : spatial_ws) {
      ws.src_rgb.resize(crop_caches.size());
      ws.enc_rgb.resize(runtimes.size());
    }
    cvvdp_ws.resize(static_cast<size_t>(pool.num_threads()));
  }
  RawDecodeBatch raw_bufs[2];
  raw_bufs[0].init(batch_size, runtimes.size());
  raw_bufs[1].init(batch_size, runtimes.size());

  metrics::CvvdpConfig cvvdp_cfg;
  cvvdp_cfg.peak_nits = opts.sdr_white_nits;
  cvvdp_cfg.fps = source.metadata().fps();
  cvvdp_cfg.transfer = source.metadata().transfer;

  metrics::BandingConfig band_cfg;
  band_cfg.peak_nits = opts.sdr_white_nits;
  band_cfg.fps = source.metadata().fps();
  band_cfg.transfer = source.metadata().transfer;

  std::array<int, 4> regime_votes{0, 0, 0, 0};
  const auto t0 = std::chrono::steady_clock::now();
  const bool parallel_io = (pool.num_threads() > 1);

  auto record_frame_sample = [&](EncodeRuntime& rt, int f, const metrics::CvvdpFrameResult& cv,
                                 const metrics::Ssimulacra2Result& s2,
                                 const metrics::GrainFrameResult& gr,
                                 const metrics::ButteraugliResult& bu,
                                 const metrics::BandingFrameResult& band) {
    const double g_cv = map_cvvdp_grade(cv.jod);
    const double g_s2 = map_ssimu2_grade(s2.score);
    const double g_pk = map_peak_grade(bu.peak_local_distance);
    const double g_gr = gr.grain_score;

    double w_cv = 0.40, w_s2 = 0.35, w_gr = 0.10, w_pk = 0.15;
    if (gr.regime == metrics::GrainRegime::Heavy35mmGrain ||
        gr.regime == metrics::GrainRegime::MediumFilmGrain) {
      w_cv = 0.33; w_s2 = 0.25; w_gr = 0.32; w_pk = 0.10;
    } else if (gr.regime == metrics::GrainRegime::FineGrain) {
      w_cv = 0.36; w_s2 = 0.30; w_gr = 0.22; w_pk = 0.12;
    }
    const bool zero_dist = (s2.score >= 99.9999 && cv.jod >= 9.9999 && bu.peak_local_distance < 1e-6);
    const double band_pen =
        (!zero_dist && band.introduced_jnd > 0.45)
            ? std::min(22.0, 2.6 * std::pow(band.introduced_jnd - 0.45, 1.15))
            : 0.0;
    const double comp = zero_dist
                            ? 100.0
                            : std::clamp(w_cv * g_cv + w_s2 * g_s2 + w_gr * g_gr + w_pk * g_pk -
                                             gr.oversharpen_penalty * 0.45 - band_pen,
                                         0.0, 100.0);
    rt.samples.push_back({f, comp, cv.jod, s2.score, gr.grain_score, gr.shadow_grain_retention,
                          gr.p5_tile_retention, gr.temporal_refresh_ratio, gr.oversharpen_penalty,
                          bu.norm3_distance, bu.peak_local_distance, cv.transient_flicker_dist,
                          s2.ringing_artifact, band, zero_dist});
  };

  std::vector<metrics::GrainRegime> gpu_regimes;
  std::vector<std::vector<compute::FullGpuFrameResult>> gpu_results;

  int next_start_f = start_f;
  decode_raw_batch(raw_bufs[0], source, runtimes, next_start_f, stride, end_f, batch_size, parallel_io, 0);
  if (raw_bufs[0].hit_eof) next_start_f = end_f;
  else next_start_f += raw_bufs[0].count * stride;

  int cur_buf = 0;
  int total_prev = 0;

  while (raw_bufs[cur_buf].count > 0 || !raw_bufs[cur_buf].error.empty()) {
    if (opts.cancel_requested && opts.cancel_requested->load(std::memory_order_relaxed)) {
      return std::unexpected("Operation cancelled by user");
    }
    if (!raw_bufs[cur_buf].error.empty()) return std::unexpected(raw_bufs[cur_buf].error);
    auto& raw = raw_bufs[cur_buf];
    const int count = raw.count;
    const int nxt_buf = 1 - cur_buf;

    // Launch background async prefetch decode for the NEXT batch while GPU/CPU process THIS batch
    std::future<void> prefetch_fut;
    if (next_start_f < end_f) {
      int pf_start = next_start_f;
      int pf_done = total_prev + count;
      prefetch_fut = std::async(std::launch::async, [&, nxt_buf, pf_start, pf_done]() {
        decode_raw_batch(raw_bufs[nxt_buf], source, runtimes, pf_start, stride, end_f, batch_size, parallel_io, pf_done);
      });
    } else {
      raw_bufs[nxt_buf].count = 0;
      raw_bufs[nxt_buf].hit_eof = false;
      raw_bufs[nxt_buf].error.clear();
    }

    if (use_gpu_full) {
      if (!vk_full->evaluate_batch(count, total_prev, stride, crop_caches[0].rect, raw.src_frames,
                                   source.metadata(), raw.enc_frames, enc_metas, cvvdp_cfg, pool,
                                   gpu_regimes, gpu_results)) {
        return std::unexpected(vk_full->last_error_message());
      }
      for (int b = 0; b < count; ++b) {
        ++regime_votes[static_cast<size_t>(gpu_regimes[static_cast<size_t>(b)])];
        const int f = raw.frame_indices[static_cast<size_t>(b)];
        for (int e = 0; e < n_enc; ++e) {
          const auto& gr_res = gpu_results[static_cast<size_t>(e)][static_cast<size_t>(b)];
          record_frame_sample(runtimes[static_cast<size_t>(e)], f, gr_res.cv, gr_res.s2, gr_res.gr, gr_res.bu, gr_res.band);
        }
      }
    } else {
      const int n_crops = static_cast<int>(crop_caches.size());
      const int stride_1a = n_crops + n_enc;

      pool.parallel_for(count * stride_1a, [&](int task, int) {
        const int b = task / stride_1a;
        const int slot = task % stride_1a;
        auto& ws = spatial_ws[static_cast<size_t>(b)];
        if (slot < n_crops) {
          const size_t c_idx = static_cast<size_t>(slot);
          auto& cc = crop_caches[c_idx];
          const auto& sf = raw.src_frames[static_cast<size_t>(b)];
          const core::PlanarFrame* active_src = &sf;
          core::PlanarFrame cropped;
          if (cc.rect.x != 0 || cc.rect.y != 0 || cc.rect.width != sf.width() || cc.rect.height != sf.height()) {
            auto view = sf.cropped_view(cc.rect);
            if (!view.has_value()) throw std::runtime_error(view.error());
            cropped = std::move(*view);
            active_src = &cropped;
          }
          color::convert_to_linear_rgb(*active_src, source.metadata(), ws.src_rgb[c_idx]);
          color::linear_rgb_to_dklnits(ws.src_rgb[c_idx], cvvdp_cfg.peak_nits, cvvdp_cfg.black_nits,
                                       cvvdp_cfg.transfer, cc.batch_dkl[static_cast<size_t>(b)]);
        } else {
          const size_t e = static_cast<size_t>(slot - n_crops);
          auto& rt = runtimes[e];
          color::convert_to_linear_rgb(raw.enc_frames[e][static_cast<size_t>(b)], rt.source->metadata(),
                                       ws.enc_rgb[e]);
          color::linear_rgb_to_dklnits(ws.enc_rgb[e], cvvdp_cfg.peak_nits, cvvdp_cfg.black_nits,
                                       cvvdp_cfg.transfer, rt.batch_dkl[static_cast<size_t>(b)]);
        }
      });

      auto run_grain_slot = [&](int b) {
        auto& ws = spatial_ws[static_cast<size_t>(b)];
        for (size_t c_idx = 0; c_idx < crop_caches.size(); ++c_idx) {
          auto& cc = crop_caches[c_idx];
          metrics::precompute_grain_source(ws.src_rgb[c_idx], ws.grain_pre, ws.grain_sc);
          metrics::compute_banding_tiles_cpu(ws.src_rgb[c_idx], band_cfg, ws.band_sc,
                                             cc.batch_band_tiles[static_cast<size_t>(b)],
                                             cc.batch_band_tx[static_cast<size_t>(b)],
                                             cc.batch_band_ty[static_cast<size_t>(b)]);
          std::swap(cc.batch_hf[static_cast<size_t>(b)], ws.grain_pre.hf_combined);
          cc.batch_sigma[static_cast<size_t>(b)] = ws.grain_pre.source_grain_sigma;
          cc.batch_regime[static_cast<size_t>(b)] = ws.grain_pre.regime;
          for (size_t e = 0; e < runtimes.size(); ++e) {
            if (runtimes[e].crop_cache_idx != c_idx) continue;
            auto& rt = runtimes[e];
            rt.temp[static_cast<size_t>(b)].gr = metrics::evaluate_grain_texture(
                ws.grain_pre, ws.enc_rgb[e], nullptr, nullptr,
                &rt.batch_hf[static_cast<size_t>(b)], ws.grain_sc);
            metrics::compute_banding_tiles_cpu(ws.enc_rgb[e], band_cfg, ws.band_sc,
                                               rt.temp[static_cast<size_t>(b)].band_tiles,
                                               rt.temp[static_cast<size_t>(b)].band_tx,
                                               rt.temp[static_cast<size_t>(b)].band_ty);
          }
          std::swap(cc.batch_non_edge[static_cast<size_t>(b)], ws.grain_pre.non_edge_mask);
        }
      };

      auto run_cvvdp_task = [&](int b, int e, int ch, int wid) {
        auto& rt = runtimes[static_cast<size_t>(e)];
        const auto& cc = crop_caches[rt.crop_cache_idx];
        std::array<const color::Image3F*, 4> s_lags = {
            cc.dkl_at(total_prev, b, 0), cc.dkl_at(total_prev, b, 1),
            cc.dkl_at(total_prev, b, 2), cc.dkl_at(total_prev, b, 3)};
        std::array<const color::Image3F*, 4> e_lags = {
            rt.dkl_at(total_prev, b, 0), rt.dkl_at(total_prev, b, 1),
            rt.dkl_at(total_prev, b, 2), rt.dkl_at(total_prev, b, 3)};
        rt.temp[static_cast<size_t>(b)].cv_ch[ch] = metrics::evaluate_cvvdp_channel(
            s_lags, e_lags, ch, cvvdp_cfg, cvvdp_ws[static_cast<size_t>(wid)]);
      };

      auto run_temporal_grain = [&](int b, int e) {
        if (stride != 1 || (total_prev + b) <= 0) return;
        auto& rt = runtimes[static_cast<size_t>(e)];
        const auto& cc = crop_caches[rt.crop_cache_idx];
        const auto& prev_s = (b == 0) ? cc.carry_hf : cc.batch_hf[static_cast<size_t>(b - 1)];
        const auto& prev_e = (b == 0) ? rt.carry_hf : rt.batch_hf[static_cast<size_t>(b - 1)];
        auto& gr = rt.temp[static_cast<size_t>(b)].gr;
        gr.temporal_refresh_ratio = metrics::compute_temporal_grain_refresh(
            cc.batch_hf[static_cast<size_t>(b)], prev_s,
            rt.batch_hf[static_cast<size_t>(b)], prev_e,
            cc.batch_non_edge[static_cast<size_t>(b)], cc.batch_sigma[static_cast<size_t>(b)]);
        metrics::recompute_grain_score(gr);
      };

      // CPU AVX2 path: SSIMULACRA2 + Butteraugli + Grain + CVVDP across all worker threads
      pool.parallel_for(count * 2, [&](int task, int) {
        const int b = task >> 1;
        if ((task & 1) == 0) {
          auto& ws = spatial_ws[static_cast<size_t>(b)];
          for (size_t c_idx = 0; c_idx < crop_caches.size(); ++c_idx) {
            metrics::precompute_ssimulacra2_source(ws.src_rgb[c_idx], ws.ssimu2_pyr, ws.ssimu2_sc);
            for (size_t e = 0; e < runtimes.size(); ++e) {
              if (runtimes[e].crop_cache_idx != c_idx) continue;
              auto& tmp = runtimes[e].temp[static_cast<size_t>(b)];
              tmp.s2 = metrics::evaluate_ssimulacra2(ws.ssimu2_pyr, ws.enc_rgb[e], ws.ssimu2_sc, true);
              tmp.bu = metrics::evaluate_butteraugli_reuse_xyb(
                  ws.ssimu2_pyr.scales[0].xyb, ws.ssimu2_pyr.scales[0].mu,
                  ws.ssimu2_sc.scale0_xyb, ws.ssimu2_sc.scale0_mu, ws.butter_sc);
            }
          }
        } else {
          run_grain_slot(b);
        }
      });
      pool.parallel_for(count * n_enc * 5, [&](int task, int wid) {
        const int sub = task % 5;
        const int be = task / 5;
        if (sub < 4) run_cvvdp_task(be / n_enc, be % n_enc, sub, wid);
        else run_temporal_grain(be / n_enc, be % n_enc);
      });

      for (int b = 0; b < count; ++b) {
        for (const auto& cc : crop_caches) ++regime_votes[static_cast<size_t>(cc.batch_regime[static_cast<size_t>(b)])];
        const int f = raw.frame_indices[static_cast<size_t>(b)];
        for (int e = 0; e < n_enc; ++e) {
          auto& rt = runtimes[static_cast<size_t>(e)];
          auto& tmp = rt.temp[static_cast<size_t>(b)];
          const auto& cc = crop_caches[rt.crop_cache_idx];
          const auto& stiles = cc.batch_band_tiles[static_cast<size_t>(b)];
          const metrics::BandingTileStats* ref_ptr =
              (cc.batch_band_tx[static_cast<size_t>(b)] == tmp.band_tx &&
               cc.batch_band_ty[static_cast<size_t>(b)] == tmp.band_ty)
                  ? stiles.data()
                  : nullptr;
          tmp.band = metrics::reduce_banding_tiles(
              tmp.band_tiles.data(), ref_ptr, tmp.band_tx, tmp.band_ty, stride,
              &rt.band_enc_temp, ref_ptr ? &rt.band_src_temp : nullptr);
          auto cv = metrics::combine_cvvdp_channels(tmp.cv_ch[0], tmp.cv_ch[1], tmp.cv_ch[2], tmp.cv_ch[3]);
          record_frame_sample(rt, f, cv, tmp.s2, tmp.gr, tmp.bu, tmp.band);
        }
      }

      for (auto& cc : crop_caches) cc.rotate_carry(total_prev, count);
      for (auto& rt : runtimes) rt.rotate_carry(total_prev, count);
    }
    total_prev += count;

    if (opts.on_progress) {
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      opts.on_progress(total_prev, total_steps, sec > 1e-6 ? total_prev / sec : 0.0);
    }

    if (prefetch_fut.valid()) {
      prefetch_fut.get();
      if (raw_bufs[nxt_buf].hit_eof) next_start_f = end_f;
      else next_start_f += raw_bufs[nxt_buf].count * stride;
    }
    cur_buf = nxt_buf;
  }

  session.frames_evaluated = total_prev;
  size_t best_reg = 0;
  for (size_t i = 1; i < 4; ++i) if (regime_votes[i] > regime_votes[best_reg]) best_reg = i;
  session.dominant_regime = static_cast<metrics::GrainRegime>(best_reg);

  const int win_len = std::max(1, static_cast<int>(std::lround(source.metadata().fps() / stride)));
  const double fps = source.metadata().fps();

  for (auto& rt : runtimes) {
    EncodeReport rep;
    rep.encode_path = rt.name;
    rep.detected_regime = session.dominant_regime;
    rep.warnings = std::move(rt.align.warnings);
    const size_t n = rt.samples.size();
    if (n == 0) continue;

    std::vector<double> v_jod, v_s2, v_pk, v_bintro;
    std::vector<int> f_idxs;
    std::vector<metrics::BandingFrameResult> f_bands;
    v_jod.reserve(n); v_s2.reserve(n); v_pk.reserve(n); v_bintro.reserve(n);
    f_idxs.reserve(n); f_bands.reserve(n);
    bool all_zero = true;
    double sum_jod = 0, sum_s2 = 0, sum_gr = 0, sum_sh = 0, sum_bp = 0, sum_tr = 0, sum_ov = 0, sum_b3 = 0;
    double sum_braw = 0, sum_bintro = 0;
    for (const auto& s : rt.samples) {
      all_zero &= s.zero_dist;
      v_jod.push_back(s.cvvdp_jod); v_s2.push_back(s.ssimu2); v_pk.push_back(s.b_peak);
      v_bintro.push_back(s.band.introduced_jnd);
      f_idxs.push_back(s.frame_idx); f_bands.push_back(s.band);
      sum_jod += s.cvvdp_jod; sum_s2 += s.ssimu2; sum_gr += s.grain;
      sum_sh += s.shadow_ret; sum_bp += s.bald_p5; sum_tr += s.temp_ref;
      sum_ov += s.oversharp; sum_b3 += s.b_norm3;
      sum_braw += s.band.severity_jnd; sum_bintro += s.band.introduced_jnd;
    }
    const double inv_n = 1.0 / static_cast<double>(n);
    rep.cvvdp_jod_mean = sum_jod * inv_n; rep.cvvdp_jod_p5 = percentile(v_jod, 0.05);
    rep.ssimulacra2_mean = sum_s2 * inv_n; rep.ssimulacra2_p5 = percentile(v_s2, 0.05);
    rep.ssimulacra2_p1 = percentile(v_s2, 0.01);
    rep.grain_fidelity_mean = sum_gr * inv_n; rep.shadow_grain_retention = sum_sh * inv_n;
    rep.bald_patch_p5 = sum_bp * inv_n; rep.temporal_grain_refresh = sum_tr * inv_n;
    rep.oversharpen_penalty = sum_ov * inv_n; rep.butteraugli_3norm = sum_b3 * inv_n;
    rep.butteraugli_peak_p99 = percentile(v_pk, 0.99);
    rep.banding_raw_jnd = sum_braw * inv_n;
    rep.banding_intro_jnd = 0.50 * (sum_bintro * inv_n) + 0.50 * percentile(v_bintro, 0.95);
    rep.banding_score = metrics::map_banding_score(rep.banding_intro_jnd);
    rep.banded_ranges = metrics::segment_banded_ranges(f_idxs, f_bands, fps, 1.0, true);
    if (opts.keep_frame_trace) {
      rep.frame_trace.reserve(n);
      for (const auto& s : rt.samples) {
        rep.frame_trace.push_back({s.frame_idx, s.frame_idx / fps, s.composite, s.cvvdp_jod,
                                   s.ssimu2, s.grain, s.b_peak, s.band.introduced_jnd});
      }
    }

    std::vector<double> win_scores;
    std::vector<WorstSceneWindow> all_wins;
    std::vector<double> win_frames;
    win_frames.reserve(static_cast<size_t>(win_len));
    for (size_t i = 0; i < n; i += static_cast<size_t>(win_len)) {
      const size_t hi = std::min(i + static_cast<size_t>(win_len), n);
      win_frames.clear();
      double wmean = 0.0;
      for (size_t j = i; j < hi; ++j) {
        wmean += rt.samples[j].composite;
        win_frames.push_back(rt.samples[j].composite);
      }
      wmean /= static_cast<double>(hi - i);
      const double ws = 0.75 * wmean + 0.25 * percentile(win_frames, 0.10);
      win_scores.push_back(ws);
      all_wins.push_back({rt.samples[i].frame_idx, rt.samples[hi - 1].frame_idx,
                          rt.samples[i].frame_idx / fps, ws, diagnose_window(rt.samples, i, hi, ws)});
    }
    std::sort(all_wins.begin(), all_wins.end(),
              [](const auto& a, const auto& b) { return a.window_score < b.window_score; });
    if (all_wins.size() > 5) all_wins.resize(5);
    rep.worst_windows = std::move(all_wins);

    if (all_zero) {
      rep.transparency_score = 100.0;
    } else {
      rep.transparency_score = std::clamp(
          0.55 * harmonic_mean(win_scores) + 0.30 * percentile(win_scores, 0.05) + 0.15 * percentile(win_scores, 0.01),
          0.0, 100.0);
    }
    rep.tier = classify_tier(rep.transparency_score);
    session.reports.push_back(std::move(rep));
  }

  std::sort(session.reports.begin(), session.reports.end(),
            [](const auto& a, const auto& b) { return a.transparency_score > b.transparency_score; });
  return session;
}

std::expected<GradeSessionResult, std::string> grade_encode_files(
    const std::filesystem::path& source_path,
    const std::vector<std::filesystem::path>& encode_paths,
    const GradeOptions& opts) {
  // Fast container duration/fps pre-check before triggering container indexing on multi-GB MKVs
  std::error_code ec;
  const bool big_src = (!ec && std::filesystem::file_size(source_path, ec) > (64ULL << 20));
  if (big_src) {
    if (auto sm = io::probe_video_metadata_fast(source_path, opts.decoder); sm.has_value() && sm->num_frames > 0) {
      const double s_sec = sm->num_frames / std::max(1e-3, sm->fps());
      for (const auto& ep : encode_paths) {
        if (auto em = io::probe_video_metadata_fast(ep, opts.decoder); em.has_value() && em->num_frames > 0) {
          const double e_sec = em->num_frames / std::max(1e-3, em->fps());
          if (std::fabs(sm->fps() - em->fps()) > 0.15) {
            return std::unexpected(std::format("Frame rate mismatch: source {:.3f} fps vs [{}] {:.3f} fps",
                                               sm->fps(), ep.filename().string(), em->fps()));
          }
          if (std::fabs(s_sec - e_sec) > 0.50) {
            return std::unexpected(std::format(
                "Clip duration mismatch: source has {} frames ({:.1f}s) vs [{}] has {} frames ({:.1f}s); cannot compare clips of different lengths",
                sm->num_frames, s_sec, ep.filename().string(), em->num_frames, e_sec));
          }
        }
      }
    }
  }

  auto src = io::open_video_source(source_path, opts.decoder);
  if (!src.has_value()) return std::unexpected("Source open failed: " + src.error());

  std::vector<std::unique_ptr<io::IVideoSource>> owned;
  std::vector<std::pair<std::string, io::IVideoSource*>> refs;
  owned.reserve(encode_paths.size());
  refs.reserve(encode_paths.size());
  for (const auto& ep : encode_paths) {
    auto enc = io::open_video_source(ep, opts.decoder);
    if (!enc.has_value()) return std::unexpected(std::format("Encode [{}] open failed: {}", ep.string(), enc.error()));
    refs.emplace_back(ep.filename().string(), enc->get());
    owned.push_back(std::move(*enc));
  }
  return grade_encodes(**src, refs, opts);
}

}  // namespace fidelis::grading
