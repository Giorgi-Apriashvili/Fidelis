#include "fidelis/grading/transparency_grader.hpp"

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/compute/vulkan_engine.hpp"
#include "fidelis/io/preflight.hpp"
#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis/metrics/ssimulacra2.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>
#include <numeric>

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
      {5.0, 0.0}, {8.0, 45.0}, {9.0, 70.0}, {9.5, 85.0}, {9.85, 95.0}, {10.0, 100.0}};
  return piecewise_lerp(jod, kPts);
}

double map_ssimu2_grade(double s) {
  static const std::vector<std::pair<double, double>> kPts = {
      {0.0, 0.0}, {50.0, 45.0}, {72.0, 70.0}, {84.0, 85.0}, {90.0, 95.0}, {100.0, 100.0}};
  return piecewise_lerp(s, kPts);
}

double map_peak_grade(double peak) {
  static const std::vector<std::pair<double, double>> kPts = {
      {0.0, 100.0}, {0.8, 96.0}, {1.25, 88.0}, {2.0, 72.0}, {3.5, 45.0}, {6.0, 0.0}};
  return piecewise_lerp(peak, kPts);
}

TransparencyTier classify_tier(double score) noexcept {
  if (score >= 95.0) return TransparencyTier::ArchivalFlickerTransparent;
  if (score >= 85.0) return TransparencyTier::VisuallyTransparent;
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
  bool zero_dist = false;
};

std::string diagnose_window(const std::vector<FrameSample>& fs, size_t lo, size_t hi) {
  double sh = 0, bald = 0, tr = 0, fl = 0, rg = 0, pk = 0, ov = 0;
  const double inv = 1.0 / static_cast<double>(hi - lo);
  for (size_t i = lo; i < hi; ++i) {
    sh += fs[i].shadow_ret; bald += fs[i].bald_p5; tr += fs[i].temp_ref;
    fl += fs[i].flicker_d; rg += fs[i].ring_d; pk += fs[i].b_peak; ov += fs[i].oversharp;
  }
  sh *= inv; bald *= inv; tr *= inv; fl *= inv; rg *= inv; pk *= inv; ov *= inv;
  if (ov > 4.0) return "Artificial oversharpening / HF boost";
  if (tr < 0.65) return "Sticky / frozen temporal grain";
  if (sh < 0.78) return "Shadow grain stripping";
  if (bald < 0.78) return "Localized bald patch / smearing";
  if (fl > 0.35) return "Temporal flicker / quantizer pumping";
  if (pk > 2.2) return "Localized peak defect";
  if (rg > 0.12) return "Ringing / blockiness artifact";
  return "General structural compression loss";
}

struct CropSourceCache {
  core::CropRect rect;
  color::Image3F linear_rgb;
  metrics::Ssimulacra2SourcePyramid ssimu2_pyr;
  metrics::SourceGrainPrecompute grain_pre;
  metrics::PlaneF prev_src_hf;
  bool has_prev_hf = false;
  metrics::CvvdpTemporalState cvvdp_hist;
};

struct EncodeRuntime {
  std::string name;
  io::IVideoSource* source = nullptr;
  io::AlignmentResult align;
  size_t crop_cache_idx = 0;
  metrics::CvvdpTemporalState cvvdp_hist;
  metrics::PlaneF prev_enc_hf;
  bool has_prev_hf = false;
  std::vector<FrameSample> samples;
};

}  // namespace

std::expected<GradeSessionResult, std::string> grade_encodes(
    io::IVideoSource& source,
    const std::vector<std::pair<std::string, io::IVideoSource*>>& encodes,
    const GradeOptions& opts) {
  if (encodes.empty()) return std::unexpected("At least one encode input is required");

  GradeSessionResult session;
  session.source_meta = source.metadata();
  session.source_backend = source.backend_description();

  std::unique_ptr<compute::VulkanComputeEngine> vk;
  if (opts.backend != ComputeBackendPref::Cpu) vk = compute::VulkanComputeEngine::try_create();
  if (vk && vk->is_available()) {
    session.compute_backend = "Vulkan (" + vk->device_name() + ") + AVX2";
  } else if (opts.backend == ComputeBackendPref::Vulkan) {
    return std::unexpected("Vulkan backend requested explicitly, but no Vulkan compute GPU was found");
  } else {
    session.compute_backend = "CPU AVX2";
  }

  std::vector<CropSourceCache> crop_caches;
  std::vector<EncodeRuntime> runtimes;
  runtimes.reserve(encodes.size());

  int common_frames = source.metadata().num_frames;
  for (const auto& [name, enc_ptr] : encodes) {
    auto align_res = io::run_preflight_alignment(source, *enc_ptr, opts.manual_crop);
    if (!align_res.has_value()) {
      return std::unexpected(std::format("[{}] {}", name, align_res.error()));
    }
    common_frames = std::min(common_frames, align_res->comparable_frames);

    size_t cache_idx = crop_caches.size();
    for (size_t i = 0; i < crop_caches.size(); ++i) {
      if (crop_caches[i].rect == align_res->source_crop) { cache_idx = i; break; }
    }
    if (cache_idx == crop_caches.size()) {
      CropSourceCache c;
      c.rect = align_res->source_crop;
      crop_caches.push_back(std::move(c));
    }
    EncodeRuntime rt;
    rt.name = name;
    rt.source = enc_ptr;
    rt.align = std::move(*align_res);
    rt.crop_cache_idx = cache_idx;
    runtimes.push_back(std::move(rt));
  }

  const int stride = std::max(1, opts.frame_stride);
  const int start_f = std::clamp(opts.start_frame, 0, std::max(0, common_frames - 1));
  const int end_f = (opts.max_frames > 0)
                        ? std::min(common_frames, start_f + opts.max_frames * stride)
                        : common_frames;
  const int total_steps = (end_f > start_f) ? ((end_f - start_f + stride - 1) / stride) : 0;
  if (total_steps <= 0) return std::unexpected("No frames selected in requested range");

  metrics::CvvdpConfig cvvdp_cfg;
  cvvdp_cfg.peak_nits = opts.sdr_white_nits;
  cvvdp_cfg.fps = source.metadata().fps();
  cvvdp_cfg.transfer = source.metadata().transfer;

  core::PlanarFrame src_frame, enc_frame;
  color::Image3F enc_rgb;
  std::array<int, 4> regime_votes{0, 0, 0, 0};
  const auto t0 = std::chrono::steady_clock::now();
  int step = 0;

  for (int f = start_f; f < end_f; f += stride) {
    if (auto r = source.read_frame(f, src_frame); !r.has_value()) {
      if (step == 0) return std::unexpected("Source read failed: " + r.error());
      break;
    }

    // Prepare source features ONCE per unique CropRect
    for (auto& cc : crop_caches) {
      const core::PlanarFrame* active_src = &src_frame;
      core::PlanarFrame cropped;
      if (cc.rect.x != 0 || cc.rect.y != 0 ||
          cc.rect.width != src_frame.width() || cc.rect.height != src_frame.height()) {
        auto view = src_frame.cropped_view(cc.rect);
        if (!view.has_value()) return std::unexpected(view.error());
        cropped = std::move(*view);
        active_src = &cropped;
      }
      color::convert_to_linear_rgb(*active_src, source.metadata(), cc.linear_rgb);
      cc.ssimu2_pyr = metrics::precompute_ssimulacra2_source(cc.linear_rgb);
      cc.grain_pre = metrics::precompute_grain_source(cc.linear_rgb);
      cc.cvvdp_hist.push_linear_rgb(cc.linear_rgb, cvvdp_cfg);
      ++regime_votes[static_cast<size_t>(cc.grain_pre.regime)];
    }

    // Upload resident source to Vulkan GPU once when all encodes share a crop
    bool vk_resident = false;
    if (vk && crop_caches.size() == 1) {
      vk_resident = vk->upload_source_linear_rgb(crop_caches[0].linear_rgb);
    }

    for (auto& rt : runtimes) {
      const int ef_idx = std::clamp(f + rt.align.encode_frame_offset, 0,
                                    rt.source->metadata().num_frames - 1);
      if (auto r = rt.source->read_frame(ef_idx, enc_frame); !r.has_value()) {
        return std::unexpected(std::format("[{}] Frame {} read failed: {}", rt.name, ef_idx, r.error()));
      }
      color::convert_to_linear_rgb(enc_frame, rt.source->metadata(), enc_rgb);
      auto& cc = crop_caches[rt.crop_cache_idx];

      auto s2 = metrics::evaluate_ssimulacra2(cc.ssimu2_pyr, enc_rgb);
      metrics::PlaneF cur_enc_hf;
      auto gr = metrics::evaluate_grain_texture(
          cc.grain_pre, enc_rgb,
          (cc.has_prev_hf && rt.has_prev_hf && stride == 1) ? &cc.prev_src_hf : nullptr,
          (cc.has_prev_hf && rt.has_prev_hf && stride == 1) ? &rt.prev_enc_hf : nullptr,
          &cur_enc_hf);
      rt.prev_enc_hf = std::move(cur_enc_hf);
      rt.has_prev_hf = true;

      rt.cvvdp_hist.push_linear_rgb(enc_rgb, cvvdp_cfg);
      auto cv = metrics::evaluate_cvvdp_step(cc.cvvdp_hist, rt.cvvdp_hist, cvvdp_cfg);
      auto bu = metrics::evaluate_butteraugli(cc.linear_rgb, enc_rgb);
      if (vk_resident) {
        if (auto gpu = vk->evaluate_encode_against_resident_source(enc_rgb); gpu.has_value()) {
          bu.peak_local_distance = std::max(bu.peak_local_distance, gpu->peak_tile_rms * 0.65);
        }
      }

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
      const double comp = zero_dist
                              ? 100.0
                              : std::clamp(w_cv * g_cv + w_s2 * g_s2 + w_gr * g_gr + w_pk * g_pk -
                                               gr.oversharpen_penalty * 0.45,
                                           0.0, 100.0);

      rt.samples.push_back({f, comp, cv.jod, s2.score, gr.grain_score, gr.shadow_grain_retention,
                            gr.p5_tile_retention, gr.temporal_refresh_ratio, gr.oversharpen_penalty,
                            bu.norm3_distance, bu.peak_local_distance, cv.transient_flicker_dist,
                            s2.ringing_artifact, zero_dist});
    }

    for (auto& cc : crop_caches) {
      cc.prev_src_hf = std::move(cc.grain_pre.hf_combined);
      cc.has_prev_hf = true;
    }

    ++step;
    if (opts.on_progress) {
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      opts.on_progress(step, total_steps, sec > 1e-6 ? step / sec : 0.0);
    }
  }

  session.frames_evaluated = step;
  size_t best_reg = 0;
  for (size_t i = 1; i < 4; ++i) {
    if (regime_votes[i] > regime_votes[best_reg]) best_reg = i;
  }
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

    std::vector<double> v_jod, v_s2, v_pk;
    v_jod.reserve(n); v_s2.reserve(n); v_pk.reserve(n);
    bool all_zero = true;
    double sum_jod = 0, sum_s2 = 0, sum_gr = 0, sum_sh = 0, sum_bp = 0, sum_tr = 0, sum_ov = 0, sum_b3 = 0;
    for (const auto& s : rt.samples) {
      all_zero &= s.zero_dist;
      v_jod.push_back(s.cvvdp_jod);
      v_s2.push_back(s.ssimu2);
      v_pk.push_back(s.b_peak);
      sum_jod += s.cvvdp_jod; sum_s2 += s.ssimu2; sum_gr += s.grain;
      sum_sh += s.shadow_ret; sum_bp += s.bald_p5; sum_tr += s.temp_ref;
      sum_ov += s.oversharp; sum_b3 += s.b_norm3;
    }
    const double inv_n = 1.0 / static_cast<double>(n);
    rep.cvvdp_jod_mean = sum_jod * inv_n;
    rep.cvvdp_jod_p5 = percentile(v_jod, 0.05);
    rep.ssimulacra2_mean = sum_s2 * inv_n;
    rep.ssimulacra2_p5 = percentile(v_s2, 0.05);
    rep.ssimulacra2_p1 = percentile(v_s2, 0.01);
    rep.grain_fidelity_mean = sum_gr * inv_n;
    rep.shadow_grain_retention = sum_sh * inv_n;
    rep.bald_patch_p5 = sum_bp * inv_n;
    rep.temporal_grain_refresh = sum_tr * inv_n;
    rep.oversharpen_penalty = sum_ov * inv_n;
    rep.butteraugli_3norm = sum_b3 * inv_n;
    rep.butteraugli_peak_p99 = percentile(v_pk, 0.99);

    // ~1-second temporal window pooling & worst-window diagnosis
    std::vector<double> win_scores;
    std::vector<WorstSceneWindow> all_wins;
    for (size_t i = 0; i < n; i += static_cast<size_t>(win_len)) {
      const size_t hi = std::min(i + static_cast<size_t>(win_len), n);
      double ws = 0.0;
      for (size_t j = i; j < hi; ++j) ws += rt.samples[j].composite;
      ws /= static_cast<double>(hi - i);
      win_scores.push_back(ws);
      all_wins.push_back({rt.samples[i].frame_idx, rt.samples[hi - 1].frame_idx,
                          rt.samples[i].frame_idx / fps, ws, diagnose_window(rt.samples, i, hi)});
    }
    std::sort(all_wins.begin(), all_wins.end(),
              [](const auto& a, const auto& b) { return a.window_score < b.window_score; });
    if (all_wins.size() > 5) all_wins.resize(5);
    rep.worst_windows = std::move(all_wins);

    if (all_zero) {
      rep.transparency_score = 100.0;
    } else {
      const double hm = harmonic_mean(win_scores);
      const double p5 = percentile(win_scores, 0.05);
      const double p1 = percentile(win_scores, 0.01);
      rep.transparency_score = std::clamp(0.65 * hm + 0.25 * p5 + 0.10 * p1, 0.0, 100.0);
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
