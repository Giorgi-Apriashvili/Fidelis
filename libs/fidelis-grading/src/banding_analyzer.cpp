#include "fidelis/grading/banding_analyzer.hpp"

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/compute/vulkan_banding_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/io/preflight.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <memory>
#include <thread>

namespace fidelis::grading {

namespace {

double percentile_v(std::vector<double> vals, double q) {
  if (vals.empty()) return 0.0;
  std::sort(vals.begin(), vals.end());
  const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(vals.size() - 1);
  const size_t lo = static_cast<size_t>(std::floor(pos));
  const size_t hi = std::min(lo + 1, vals.size() - 1);
  return vals[lo] + (pos - static_cast<double>(lo)) * (vals[hi] - vals[lo]);
}

double harmonic_mean_v(const std::vector<double>& vals) {
  if (vals.empty()) return 100.0;
  double inv_sum = 0.0;
  for (double v : vals) inv_sum += 1.0 / std::max(v, 1.0);
  return static_cast<double>(vals.size()) / inv_sum;
}

BandingInputReport finalize_input_report(
    const std::string& name,
    const core::VideoMetadata& meta,
    const std::string& backend_desc,
    std::vector<std::string> warnings,
    const std::vector<int>& frame_indices,
    const std::vector<metrics::BandingFrameResult>& frames,
    double threshold_jnd,
    int stride,
    bool has_ref,
    bool keep_trace) {
  BandingInputReport rep;
  rep.input_path = name;
  rep.meta = meta;
  rep.input_backend = backend_desc;
  rep.warnings = std::move(warnings);
  const size_t n = std::min(frame_indices.size(), frames.size());
  rep.frames_evaluated = static_cast<int>(n);
  if (n == 0) return rep;

  const double fps = (meta.fps() > 1e-3) ? meta.fps() : 24.0;
  std::vector<double> v_sev, v_intro, v_active_score;
  v_sev.reserve(n); v_intro.reserve(n); v_active_score.reserve(n);
  double sum_sev = 0, sum_intro = 0, sum_src = 0, sum_luma = 0, sum_sh = 0, sum_ch = 0, sum_fl = 0, sum_area = 0;
  double peak_sev = 0.0;

  if (keep_trace) rep.frame_trace.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const auto& fr = frames[i];
    const double act_sev = has_ref ? fr.introduced_jnd : fr.severity_jnd;
    const double act_sc = has_ref ? fr.introduced_score : fr.banding_score;
    v_sev.push_back(fr.severity_jnd);
    v_intro.push_back(fr.introduced_jnd);
    v_active_score.push_back(act_sc);
    sum_sev += fr.severity_jnd;
    sum_intro += fr.introduced_jnd;
    sum_src += fr.source_jnd;
    sum_luma += fr.luma_jnd;
    sum_sh += fr.shadow_jnd;
    sum_ch += fr.chroma_jnd;
    sum_fl += fr.temporal_flicker_jnd;
    sum_area += fr.banded_area_pct;
    peak_sev = std::max(peak_sev, act_sev);
    if (act_sev >= threshold_jnd) ++rep.banded_frame_count;
    if (keep_trace) {
      rep.frame_trace.push_back({frame_indices[i], static_cast<double>(frame_indices[i]) / fps, fr});
    }
  }

  const double inv_n = 1.0 / static_cast<double>(n);
  rep.severity_mean = sum_sev * inv_n;
  rep.severity_p95 = percentile_v(v_sev, 0.95);
  rep.peak_severity = peak_sev;
  rep.introduced_mean = sum_intro * inv_n;
  rep.introduced_p95 = percentile_v(v_intro, 0.95);
  rep.source_mean = sum_src * inv_n;
  rep.luma_mean = sum_luma * inv_n;
  rep.shadow_mean = sum_sh * inv_n;
  rep.chroma_mean = sum_ch * inv_n;
  rep.flicker_mean = sum_fl * inv_n;
  rep.banded_area_pct = sum_area * inv_n;

  rep.banded_ranges = metrics::segment_banded_ranges(frame_indices, frames, fps, threshold_jnd, has_ref);

  const int win_len = std::max(1, static_cast<int>(std::lround(fps / std::max(1, stride))));
  std::vector<double> win_scores;
  std::vector<BandingWorstWindow> all_wins;
  std::vector<double> w_sc_buf;
  w_sc_buf.reserve(static_cast<size_t>(win_len));

  for (size_t i = 0; i < n; i += static_cast<size_t>(win_len)) {
    const size_t hi = std::min(i + static_cast<size_t>(win_len), n);
    w_sc_buf.clear();
    double sc_sum = 0.0, sev_sum = 0.0;
    for (size_t j = i; j < hi; ++j) {
      sc_sum += v_active_score[j];
      sev_sum += has_ref ? frames[j].introduced_jnd : frames[j].severity_jnd;
      w_sc_buf.push_back(v_active_score[j]);
    }
    const double inv_w = 1.0 / static_cast<double>(hi - i);
    const double ws = 0.75 * (sc_sum * inv_w) + 0.25 * percentile_v(w_sc_buf, 0.10);
    win_scores.push_back(ws);
    all_wins.push_back({frame_indices[i], frame_indices[hi - 1],
                        static_cast<double>(frame_indices[i]) / fps, ws, sev_sum * inv_w,
                        metrics::diagnose_banding_segment(frames, i, hi, has_ref)});
  }
  std::sort(all_wins.begin(), all_wins.end(),
            [](const auto& a, const auto& b) { return a.window_score < b.window_score; });
  if (all_wins.size() > 5) all_wins.resize(5);
  rep.worst_windows = std::move(all_wins);

  rep.banding_score = std::clamp(
      0.55 * harmonic_mean_v(win_scores) + 0.30 * percentile_v(win_scores, 0.05) +
          0.15 * percentile_v(win_scores, 0.01),
      0.0, 100.0);
  rep.tier = metrics::classify_banding_tier(rep.banding_score);
  return rep;
}

struct BandDecodeBatch {
  int count = 0;
  bool hit_eof = false;
  std::vector<int> indices;
  std::vector<core::PlanarFrame> ref_frames;
  std::vector<std::vector<core::PlanarFrame>> in_frames;
  std::string error;

  void init(int bsize, size_t n_in, bool has_ref) {
    indices.resize(static_cast<size_t>(bsize));
    if (has_ref) ref_frames.resize(static_cast<size_t>(bsize));
    in_frames.resize(n_in);
    for (auto& v : in_frames) v.resize(static_cast<size_t>(bsize));
  }
};

struct RefAlignedInput {
  std::string name;
  io::IVideoSource* source = nullptr;
  io::AlignmentResult align;
  std::vector<int> frame_indices;
  std::vector<metrics::BandingFrameResult> frames;
  metrics::BandingTemporalState temp_state;
};

void decode_ref_batch(BandDecodeBatch& dst, io::IVideoSource& ref_src,
                      const std::vector<RefAlignedInput>& ins,
                      int start_f, int stride, int end_f, int max_cnt,
                      bool parallel_io, int already) {
  dst.count = 0; dst.hit_eof = false; dst.error.clear();
  int n = 0;
  for (int f = start_f; f < end_f && n < max_cnt; f += stride) dst.indices[static_cast<size_t>(n++)] = f;
  if (n == 0) return;

  std::vector<std::string> errs(1 + ins.size());
  int ref_got = 0;
  std::vector<int> in_got(ins.size(), 0);

  auto read_ref = [&]() {
    for (int i = 0; i < n; ++i) {
      auto r = ref_src.read_frame(dst.indices[static_cast<size_t>(i)], dst.ref_frames[static_cast<size_t>(i)]);
      if (r.has_value()) ++ref_got;
      else if (!ref_src.is_random_access() && r.error().find("EOF") != std::string::npos && (already + i) > 0) break;
      else { errs[0] = "Reference read failed: " + r.error(); return; }
    }
  };
  auto read_in = [&](size_t e) {
    const int max_ef = ins[e].source->metadata().num_frames - 1;
    for (int i = 0; i < n; ++i) {
      const int ef = std::clamp(dst.indices[static_cast<size_t>(i)] + ins[e].align.encode_frame_offset, 0, max_ef);
      auto r = ins[e].source->read_frame(ef, dst.in_frames[e][static_cast<size_t>(i)]);
      if (r.has_value()) ++in_got[e];
      else if (!ins[e].source->is_random_access() && r.error().find("EOF") != std::string::npos && (already + i) > 0) break;
      else { errs[1 + e] = std::format("[{}] Frame {} read failed: {}", ins[e].name, ef, r.error()); return; }
    }
  };

  if (parallel_io) {
    std::vector<std::jthread> ths;
    ths.reserve(1 + ins.size());
    ths.emplace_back(read_ref);
    for (size_t e = 0; e < ins.size(); ++e) ths.emplace_back([&, e]() { read_in(e); });
  } else {
    read_ref();
    for (size_t e = 0; e < ins.size(); ++e) read_in(e);
  }
  for (const auto& er : errs) if (!er.empty()) { dst.error = er; return; }
  int common = ref_got;
  for (int g : in_got) common = std::min(common, g);
  dst.count = common;
  dst.hit_eof = (common < n);
}

void decode_single_batch(BandDecodeBatch& dst, io::IVideoSource& src, const std::string& name,
                         int start_f, int stride, int end_f, int max_cnt, int already) {
  dst.count = 0; dst.hit_eof = false; dst.error.clear();
  int n = 0;
  for (int f = start_f; f < end_f && n < max_cnt; f += stride) dst.indices[static_cast<size_t>(n++)] = f;
  if (n == 0) return;
  int got = 0;
  for (int i = 0; i < n; ++i) {
    auto r = src.read_frame(dst.indices[static_cast<size_t>(i)], dst.in_frames[0][static_cast<size_t>(i)]);
    if (r.has_value()) ++got;
    else if (!src.is_random_access() && r.error().find("EOF") != std::string::npos && (already + i) > 0) break;
    else { dst.error = std::format("[{}] Frame {} read failed: {}", name, dst.indices[static_cast<size_t>(i)], r.error()); return; }
  }
  dst.count = got;
  dst.hit_eof = (got < n);
}

}  // namespace

std::expected<BandingSessionResult, std::string> analyze_banding(
    io::IVideoSource* ref_source,
    const std::string& ref_name,
    const std::vector<std::pair<std::string, io::IVideoSource*>>& inputs,
    const BandingOptions& opts) {
  if (inputs.empty()) return std::unexpected("At least one input video/script is required");

  core::ThreadPool pool(opts.num_threads);
  BandingSessionResult session;
  session.has_reference = (ref_source != nullptr);
  session.reference_path = ref_name;
  session.threads_used = pool.num_threads();
  session.range_threshold_jnd = opts.range_threshold_jnd;

  std::unique_ptr<compute::VulkanBandingPipeline> vk_band;
  const bool allow_sw_vk = (opts.backend == ComputeBackendPref::Vulkan);
  if (opts.backend != ComputeBackendPref::Cpu) vk_band = compute::VulkanBandingPipeline::try_create(allow_sw_vk);
  if (vk_band && vk_band->is_available()) {
    session.compute_backend = std::format("Vulkan ({}) + AVX2 ({}T)", vk_band->device_name(), pool.num_threads());
  } else if (opts.backend == ComputeBackendPref::Vulkan) {
    return std::unexpected(
        "Vulkan 1.3 compute backend requested explicitly, but no compatible Vulkan 1.3 GPU was found "
        "(update GPU drivers or use --backend cpu)");
  } else {
    session.compute_backend = std::format("CPU AVX2 ({}T)", pool.num_threads());
  }

  const int stride = std::max(1, opts.frame_stride);
  const auto t0 = std::chrono::steady_clock::now();

  if (ref_source != nullptr) {
    session.reference_meta = ref_source->metadata();
    session.reference_backend = ref_source->backend_description();

    std::vector<RefAlignedInput> ins;
    ins.reserve(inputs.size());
    int common_frames = ref_source->metadata().num_frames;
    bool single_crop = true;
    core::CropRect first_crop{};
    for (size_t i = 0; i < inputs.size(); ++i) {
      auto al = io::run_preflight_alignment(*ref_source, *inputs[i].second, opts.manual_crop);
      if (!al.has_value()) return std::unexpected(std::format("[{}] {}", inputs[i].first, al.error()));
      common_frames = std::min(common_frames, al->comparable_frames);
      if (i == 0) first_crop = al->source_crop;
      else if (!(al->source_crop == first_crop)) single_crop = false;
      RefAlignedInput ri;
      ri.name = inputs[i].first; ri.source = inputs[i].second; ri.align = std::move(*al);
      ins.push_back(std::move(ri));
    }

    const int start_f = std::clamp(opts.start_frame, 0, std::max(0, common_frames - 1));
    const int end_f = (opts.max_frames > 0) ? std::min(common_frames, start_f + opts.max_frames * stride) : common_frames;
    const int total_steps = (end_f > start_f) ? ((end_f - start_f + stride - 1) / stride) : 0;
    if (total_steps <= 0) return std::unexpected("No frames selected in requested range");

    bool use_gpu = (vk_band != nullptr && vk_band->is_available() && single_crop);
    int bsize = std::min(total_steps, 8);
    if (use_gpu) {
      const int desired = std::min(total_steps, vk_band->max_batch_frames(first_crop.width, first_crop.height));
      size_t worst_bps = static_cast<size_t>(ref_source->metadata().bytes_per_sample());
      for (const auto& ri : ins) {
        worst_bps = std::max(worst_bps, static_cast<size_t>(ri.source->metadata().bytes_per_sample()));
      }
      const size_t est_raw = static_cast<size_t>(first_crop.width) * static_cast<size_t>(first_crop.height) * 3 * worst_bps + 64;
      const int reserved = vk_band->reserve_for_stream(first_crop.width, first_crop.height, desired, est_raw);
      if (reserved > 0) {
        bsize = reserved;
        if (reserved < desired) {
          ins[0].align.warnings.push_back(std::format(
              "GPU VRAM constrained on {}: stepped batch size from {} -> {} frames",
              vk_band->device_name(), desired, reserved));
        }
      } else if (opts.backend == ComputeBackendPref::Vulkan) {
        return std::unexpected(vk_band->last_error_message());
      } else {
        ins[0].align.warnings.push_back(std::format(
            "{}; falling back to CPU AVX2 ({}T)", vk_band->last_error_message(), pool.num_threads()));
        use_gpu = false;
        session.compute_backend = std::format("CPU AVX2 ({}T)", pool.num_threads());
      }
    }
    if (use_gpu) vk_band->reset_temporal_state();

    std::vector<core::VideoMetadata> in_metas;
    for (auto& ri : ins) {
      ri.frame_indices.reserve(static_cast<size_t>(total_steps));
      ri.frames.reserve(static_cast<size_t>(total_steps));
      in_metas.push_back(ri.source->metadata());
    }

    BandDecodeBatch bufs[2];
    bufs[0].init(bsize, ins.size(), true);
    bufs[1].init(bsize, ins.size(), true);

    metrics::BandingConfig cfg;
    cfg.peak_nits = opts.sdr_white_nits;
    cfg.fps = ref_source->metadata().fps();
    cfg.transfer = ref_source->metadata().transfer;
    cfg.range_threshold_jnd = opts.range_threshold_jnd;

    const bool parallel_io = (pool.num_threads() > 1);
    int next_f = start_f;
    decode_ref_batch(bufs[0], *ref_source, ins, next_f, stride, end_f, bsize, parallel_io, 0);
    next_f = bufs[0].hit_eof ? end_f : (next_f + bufs[0].count * stride);

    int cur = 0, done_total = 0;
    std::vector<metrics::BandingTemporalState> ref_temps(ins.size());
    std::vector<std::vector<metrics::BandingFrameResult>> gpu_out;

    while (bufs[cur].count > 0 || !bufs[cur].error.empty()) {
      if (opts.cancel_requested && opts.cancel_requested->load(std::memory_order_relaxed)) {
        return std::unexpected("Operation cancelled by user");
      }
      if (!bufs[cur].error.empty()) return std::unexpected(bufs[cur].error);
      auto& raw = bufs[cur];
      const int cnt = raw.count;
      const int nxt = 1 - cur;
      std::future<void> pf;
      if (next_f < end_f) {
        int pfs = next_f, pfd = done_total + cnt;
        pf = std::async(std::launch::async, [&, nxt, pfs, pfd]() {
          decode_ref_batch(bufs[nxt], *ref_source, ins, pfs, stride, end_f, bsize, parallel_io, pfd);
        });
      } else {
        bufs[nxt].count = 0; bufs[nxt].hit_eof = false; bufs[nxt].error.clear();
      }

      if (use_gpu) {
        if (!vk_band->evaluate_batch(cnt, stride, first_crop, &raw.ref_frames, &ref_source->metadata(),
                                     raw.in_frames, in_metas, cfg, pool, gpu_out)) {
          return std::unexpected(vk_band->last_error_message());
        }
        for (size_t e = 0; e < ins.size(); ++e) {
          for (int b = 0; b < cnt; ++b) {
            ins[e].frame_indices.push_back(raw.indices[static_cast<size_t>(b)]);
            ins[e].frames.push_back(gpu_out[e][static_cast<size_t>(b)]);
          }
        }
      } else {
        std::vector<std::vector<metrics::BandingTileStats>> ref_tiles(static_cast<size_t>(cnt));
        std::vector<int> rtx(static_cast<size_t>(cnt)), rty(static_cast<size_t>(cnt));
        std::vector<std::vector<std::vector<metrics::BandingTileStats>>> in_tiles(
            ins.size(), std::vector<std::vector<metrics::BandingTileStats>>(static_cast<size_t>(cnt)));
        std::vector<std::vector<int>> itx(ins.size(), std::vector<int>(static_cast<size_t>(cnt)));
        std::vector<std::vector<int>> ity(ins.size(), std::vector<int>(static_cast<size_t>(cnt)));

        pool.parallel_for(cnt * static_cast<int>(1 + ins.size()), [&](int task, int) {
          const int b = task / static_cast<int>(1 + ins.size());
          const int slot = task % static_cast<int>(1 + ins.size());
          color::Image3F rgb;
          metrics::BandingScratch sc;
          if (slot == 0) {
            const auto& sf = raw.ref_frames[static_cast<size_t>(b)];
            core::PlanarFrame hold;
            const core::PlanarFrame* active = &sf;
            if (first_crop.x != 0 || first_crop.y != 0 || first_crop.width != sf.width() || first_crop.height != sf.height()) {
              auto v = sf.cropped_view(first_crop);
              if (v.has_value()) { hold = std::move(*v); active = &hold; }
            }
            color::convert_to_linear_rgb(*active, ref_source->metadata(), rgb);
            metrics::compute_banding_tiles_cpu(rgb, cfg, sc, ref_tiles[static_cast<size_t>(b)],
                                               rtx[static_cast<size_t>(b)], rty[static_cast<size_t>(b)]);
          } else {
            const size_t e = static_cast<size_t>(slot - 1);
            color::convert_to_linear_rgb(raw.in_frames[e][static_cast<size_t>(b)], in_metas[e], rgb);
            metrics::compute_banding_tiles_cpu(rgb, cfg, sc, in_tiles[e][static_cast<size_t>(b)],
                                               itx[e][static_cast<size_t>(b)], ity[e][static_cast<size_t>(b)]);
          }
        });
        for (size_t e = 0; e < ins.size(); ++e) {
          for (int b = 0; b < cnt; ++b) {
            const auto& rt = ref_tiles[static_cast<size_t>(b)];
            const auto& it = in_tiles[e][static_cast<size_t>(b)];
            const metrics::BandingTileStats* rptr =
                (rtx[static_cast<size_t>(b)] == itx[e][static_cast<size_t>(b)] &&
                 rty[static_cast<size_t>(b)] == ity[e][static_cast<size_t>(b)]) ? rt.data() : nullptr;
            ins[e].frame_indices.push_back(raw.indices[static_cast<size_t>(b)]);
            ins[e].frames.push_back(metrics::reduce_banding_tiles(
                it.data(), rptr, itx[e][static_cast<size_t>(b)], ity[e][static_cast<size_t>(b)],
                stride, &ins[e].temp_state, rptr ? &ref_temps[e] : nullptr));
          }
        }
      }

      done_total += cnt;
      if (opts.on_progress) {
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        opts.on_progress(done_total, total_steps, sec > 1e-6 ? done_total / sec : 0.0);
      }
      if (pf.valid()) {
        pf.get();
        next_f = bufs[nxt].hit_eof ? end_f : (next_f + bufs[nxt].count * stride);
      }
      cur = nxt;
    }

    session.total_frames_evaluated = done_total;
    for (auto& ri : ins) {
      session.reports.push_back(finalize_input_report(
          ri.name, ri.source->metadata(), ri.source->backend_description(), std::move(ri.align.warnings),
          ri.frame_indices, ri.frames, opts.range_threshold_jnd, stride, true, opts.keep_frame_trace));
    }
  } else {
    // Blind mode: evaluate each input independently with double-buffered prefetch + GPU/CPU batching
    int grand_total_steps = 0;
    for (const auto& [name, ptr] : inputs) {
      const int nf = ptr->metadata().num_frames;
      const int sf = std::clamp(opts.start_frame, 0, std::max(0, nf - 1));
      const int ef = (opts.max_frames > 0) ? std::min(nf, sf + opts.max_frames * stride) : nf;
      grand_total_steps += (ef > sf) ? ((ef - sf + stride - 1) / stride) : 0;
    }
    int grand_done = 0;

    for (const auto& [name, ptr] : inputs) {
      const auto& meta = ptr->metadata();
      const int nf = meta.num_frames;
      const int start_f = std::clamp(opts.start_frame, 0, std::max(0, nf - 1));
      const int end_f = (opts.max_frames > 0) ? std::min(nf, start_f + opts.max_frames * stride) : nf;
      const int total_steps = (end_f > start_f) ? ((end_f - start_f + stride - 1) / stride) : 0;
      if (total_steps <= 0) return std::unexpected(std::format("[{}] No frames selected in requested range", name));

      core::CropRect active_crop{0, 0, meta.width, meta.height};
      if (opts.manual_crop.has_value()) active_crop = *opts.manual_crop;
      std::vector<std::string> blind_warnings;
      bool use_gpu = (vk_band != nullptr && vk_band->is_available());
      int bsize = std::min(total_steps, 8);
      if (use_gpu) {
        const int desired = std::min(total_steps, vk_band->max_batch_frames(active_crop.width, active_crop.height));
        const size_t est_raw = static_cast<size_t>(active_crop.width) * static_cast<size_t>(active_crop.height) *
                               3 * static_cast<size_t>(meta.bytes_per_sample()) + 64;
        const int reserved = vk_band->reserve_for_stream(active_crop.width, active_crop.height, desired, est_raw);
        if (reserved > 0) {
          bsize = reserved;
          if (reserved < desired) {
            blind_warnings.push_back(std::format(
                "GPU VRAM constrained on {}: stepped batch size from {} -> {} frames",
                vk_band->device_name(), desired, reserved));
          }
        } else if (opts.backend == ComputeBackendPref::Vulkan) {
          return std::unexpected(vk_band->last_error_message());
        } else {
          blind_warnings.push_back(std::format(
              "{}; falling back to CPU AVX2 ({}T)", vk_band->last_error_message(), pool.num_threads()));
          use_gpu = false;
          session.compute_backend = std::format("CPU AVX2 ({}T)", pool.num_threads());
        }
      }
      if (use_gpu) vk_band->reset_temporal_state();

      BandDecodeBatch bufs[2];
      bufs[0].init(bsize, 1, false);
      bufs[1].init(bsize, 1, false);

      metrics::BandingConfig cfg;
      cfg.peak_nits = opts.sdr_white_nits;
      cfg.fps = meta.fps();
      cfg.transfer = meta.transfer;
      cfg.range_threshold_jnd = opts.range_threshold_jnd;

      std::vector<int> frame_indices;
      std::vector<metrics::BandingFrameResult> frames;
      frame_indices.reserve(static_cast<size_t>(total_steps));
      frames.reserve(static_cast<size_t>(total_steps));
      metrics::BandingTemporalState cpu_temp;
      std::vector<core::VideoMetadata> imetas{meta};
      std::vector<std::vector<metrics::BandingFrameResult>> gpu_out;

      int next_f = start_f;
      decode_single_batch(bufs[0], *ptr, name, next_f, stride, end_f, bsize, 0);
      next_f = bufs[0].hit_eof ? end_f : (next_f + bufs[0].count * stride);

      int cur = 0, done_in = 0;
      while (bufs[cur].count > 0 || !bufs[cur].error.empty()) {
        if (opts.cancel_requested && opts.cancel_requested->load(std::memory_order_relaxed)) {
          return std::unexpected("Operation cancelled by user");
        }
        if (!bufs[cur].error.empty()) return std::unexpected(bufs[cur].error);
        auto& raw = bufs[cur];
        const int cnt = raw.count;
        const int nxt = 1 - cur;
        std::future<void> pf;
        if (next_f < end_f) {
          int pfs = next_f, pfd = done_in + cnt;
          pf = std::async(std::launch::async, [&, nxt, pfs, pfd]() {
            decode_single_batch(bufs[nxt], *ptr, name, pfs, stride, end_f, bsize, pfd);
          });
        } else {
          bufs[nxt].count = 0; bufs[nxt].hit_eof = false; bufs[nxt].error.clear();
        }

        // Apply optional manual crop view before GPU/CPU evaluation
        if (opts.manual_crop.has_value()) {
          for (int b = 0; b < cnt; ++b) {
            auto v = raw.in_frames[0][static_cast<size_t>(b)].cropped_view(active_crop);
            if (!v.has_value()) return std::unexpected(v.error());
            raw.in_frames[0][static_cast<size_t>(b)] = std::move(*v);
          }
        }

        if (use_gpu) {
          if (!vk_band->evaluate_batch(cnt, stride, active_crop, nullptr, nullptr,
                                       raw.in_frames, imetas, cfg, pool, gpu_out)) {
            return std::unexpected(vk_band->last_error_message());
          }
          for (int b = 0; b < cnt; ++b) {
            frame_indices.push_back(raw.indices[static_cast<size_t>(b)]);
            frames.push_back(gpu_out[0][static_cast<size_t>(b)]);
          }
        } else {
          std::vector<std::vector<metrics::BandingTileStats>> tiles(static_cast<size_t>(cnt));
          std::vector<int> tx(static_cast<size_t>(cnt)), ty(static_cast<size_t>(cnt));
          pool.parallel_for(cnt, [&](int b, int) {
            color::Image3F rgb;
            metrics::BandingScratch sc;
            color::convert_to_linear_rgb(raw.in_frames[0][static_cast<size_t>(b)], meta, rgb);
            metrics::compute_banding_tiles_cpu(rgb, cfg, sc, tiles[static_cast<size_t>(b)],
                                               tx[static_cast<size_t>(b)], ty[static_cast<size_t>(b)]);
          });
          for (int b = 0; b < cnt; ++b) {
            frame_indices.push_back(raw.indices[static_cast<size_t>(b)]);
            frames.push_back(metrics::reduce_banding_tiles(
                tiles[static_cast<size_t>(b)].data(), nullptr,
                tx[static_cast<size_t>(b)], ty[static_cast<size_t>(b)], stride, &cpu_temp, nullptr));
          }
        }

        done_in += cnt;
        grand_done += cnt;
        if (opts.on_progress) {
          const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
          opts.on_progress(grand_done, grand_total_steps, sec > 1e-6 ? grand_done / sec : 0.0);
        }
        if (pf.valid()) {
          pf.get();
          next_f = bufs[nxt].hit_eof ? end_f : (next_f + bufs[nxt].count * stride);
        }
        cur = nxt;
      }

      session.total_frames_evaluated = std::max(session.total_frames_evaluated, done_in);
      session.reports.push_back(finalize_input_report(
          name, meta, ptr->backend_description(), std::move(blind_warnings), frame_indices, frames,
          opts.range_threshold_jnd, stride, false, opts.keep_frame_trace));
    }
  }

  std::sort(session.reports.begin(), session.reports.end(),
            [](const auto& a, const auto& b) { return a.banding_score > b.banding_score; });
  return session;
}

std::expected<BandingSessionResult, std::string> analyze_banding_files(
    const std::optional<std::filesystem::path>& ref_path,
    const std::vector<std::filesystem::path>& input_paths,
    const BandingOptions& opts) {
  if (ref_path.has_value()) {
    std::error_code ec;
    if (std::filesystem::file_size(*ref_path, ec) > (64ULL << 20) && !ec) {
      if (auto sm = io::probe_video_metadata_fast(*ref_path, opts.decoder); sm.has_value() && sm->num_frames > 0) {
        const double s_sec = sm->num_frames / std::max(1e-3, sm->fps());
        for (const auto& ip : input_paths) {
          if (auto em = io::probe_video_metadata_fast(ip, opts.decoder); em.has_value() && em->num_frames > 0) {
            const double e_sec = em->num_frames / std::max(1e-3, em->fps());
            if (std::fabs(s_sec - e_sec) > 0.50) {
              return std::unexpected(std::format(
                  "Clip duration mismatch: reference has {} frames ({:.1f}s) vs [{}] has {} frames ({:.1f}s)",
                  sm->num_frames, s_sec, ip.filename().string(), em->num_frames, e_sec));
            }
          }
        }
      }
    }
  }

  std::unique_ptr<io::IVideoSource> ref_owned;
  std::string ref_name;
  if (ref_path.has_value()) {
    auto r = io::open_video_source(*ref_path, opts.decoder);
    if (!r.has_value()) return std::unexpected("Reference open failed: " + r.error());
    ref_owned = std::move(*r);
    ref_name = ref_path->filename().string();
  }

  std::vector<std::unique_ptr<io::IVideoSource>> owned;
  std::vector<std::pair<std::string, io::IVideoSource*>> refs;
  owned.reserve(input_paths.size());
  refs.reserve(input_paths.size());
  for (const auto& ip : input_paths) {
    auto s = io::open_video_source(ip, opts.decoder);
    if (!s.has_value()) return std::unexpected(std::format("Input [{}] open failed: {}", ip.string(), s.error()));
    refs.emplace_back(ip.filename().string(), s->get());
    owned.push_back(std::move(*s));
  }
  return analyze_banding(ref_owned.get(), ref_name, refs, opts);
}

}  // namespace fidelis::grading
