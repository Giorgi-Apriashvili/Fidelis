#include "fidelis/grading/dirty_lines_analyzer.hpp"

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/compute/vulkan_dirty_lines_pipeline.hpp"
#include "fidelis/core/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <memory>
#include <thread>

namespace fidelis::grading {

namespace {

double percentile_d(std::vector<double> v, double q) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(v.size() - 1);
  const size_t lo = static_cast<size_t>(std::floor(pos));
  const size_t hi = std::min(lo + 1, v.size() - 1);
  return v[lo] + (pos - static_cast<double>(lo)) * (v[hi] - v[lo]);
}

double harmonic_mean_d(const std::vector<double>& v) {
  if (v.empty()) return 100.0;
  double inv = 0.0;
  for (double x : v) inv += 1.0 / std::max(x, 1.0);
  return static_cast<double>(v.size()) / inv;
}

DirtyLinesInputReport finalize_report(const std::string& name,
                                      const core::VideoMetadata& meta,
                                      const std::string& backend_desc,
                                      std::vector<std::string> warnings,
                                      const std::vector<int>& indices,
                                      const std::vector<metrics::DirtyFrameRaw>& raws,
                                      double threshold_jnd,
                                      int stride,
                                      bool keep_trace) {
  DirtyLinesInputReport rep;
  rep.input_path = name;
  rep.meta = meta;
  rep.input_backend = backend_desc;
  rep.warnings = std::move(warnings);
  rep.recommended_crop = {0, 0, meta.width, meta.height};
  const size_t n = std::min(indices.size(), raws.size());
  rep.frames_evaluated = static_cast<int>(n);
  if (n == 0) return rep;

  const double fps = (meta.fps() > 1e-3) ? meta.fps() : 24.0;
  auto seq = metrics::finalize_dirty_lines_sequence(indices, raws, meta.width, meta.height, fps, threshold_jnd);
  rep.recommended_crop = seq.recommended_crop;
  rep.has_matte_bars = seq.has_matte_bars;
  rep.has_variable_aspect = seq.has_variable_aspect;
  rep.edges = seq.edges;
  rep.dirty_ranges = std::move(seq.ranges);

  std::vector<double> v_sev, v_sc;
  v_sev.reserve(n); v_sc.reserve(n);
  if (keep_trace) rep.frame_trace.reserve(n);
  double sev_sum = 0.0, peak = 0.0;
  int active_nonfade = 0, clean_active = 0;

  for (size_t i = 0; i < n; ++i) {
    const auto& fr = seq.frames[i];
    v_sev.push_back(fr.frame_severity_jnd);
    v_sc.push_back(fr.cleanliness_score);
    sev_sum += fr.frame_severity_jnd;
    peak = std::max(peak, fr.frame_severity_jnd);
    if (fr.frame_severity_jnd >= threshold_jnd) ++rep.dirty_frame_count;
    if (!fr.is_dark_fade) {
      ++active_nonfade;
      if (fr.frame_severity_jnd < threshold_jnd * 0.85) ++clean_active;
    }
    if (keep_trace) {
      rep.frame_trace.push_back({indices[i], static_cast<double>(indices[i]) / fps, fr});
    }
  }
  rep.severity_mean = sev_sum / static_cast<double>(n);
  rep.severity_p95 = percentile_d(v_sev, 0.95);
  rep.peak_severity = peak;

  const int win_len = std::max(1, static_cast<int>(std::lround(fps / std::max(1, stride))));
  std::vector<double> win_scores, wbuf;
  wbuf.reserve(static_cast<size_t>(win_len));
  for (size_t i = 0; i < n; i += static_cast<size_t>(win_len)) {
    const size_t hi = std::min(i + static_cast<size_t>(win_len), n);
    wbuf.clear();
    double ssum = 0.0;
    for (size_t j = i; j < hi; ++j) { ssum += v_sc[j]; wbuf.push_back(v_sc[j]); }
    win_scores.push_back(0.75 * (ssum / static_cast<double>(hi - i)) + 0.25 * percentile_d(wbuf, 0.10));
  }
  rep.cleanliness_score = std::clamp(
      0.55 * harmonic_mean_d(win_scores) + 0.30 * percentile_d(win_scores, 0.05) +
          0.15 * percentile_d(win_scores, 0.01),
      0.0, 100.0);
  rep.tier = metrics::classify_dirty_lines_tier(rep.cleanliness_score);

  // Deduplicate unique (L, T, R, B, dead_mask) signatures across detected ranges into ConditionalSelect slots 1..K.
  struct SigKey {
    std::array<int, 4> d{};
    std::array<bool, 4> dead{};
    bool operator==(const SigKey& o) const = default;
  };
  std::vector<SigKey> keys;
  std::vector<int> key_frames;
  std::vector<int> range_key_idx(rep.dirty_ranges.size(), -1);
  for (size_t r = 0; r < rep.dirty_ranges.size(); ++r) {
    const auto& rg = rep.dirty_ranges[r];
    SigKey k{};
    k.d = rg.edge_depth;
    for (int e = 0; e < 4; ++e) k.dead[e] = (rg.edge_depth[e] > 0 && rg.edge_category[e] == metrics::DirtyLineCategory::DeadBlanked);
    if (k.d[0] == 0 && k.d[1] == 0 && k.d[2] == 0 && k.d[3] == 0) continue;
    int found = -1;
    for (size_t j = 0; j < keys.size(); ++j) if (keys[j] == k) { found = static_cast<int>(j); break; }
    const int rlen = std::max(1, rg.end_frame - rg.start_frame + 1);
    if (found < 0) {
      found = static_cast<int>(keys.size());
      keys.push_back(k);
      key_frames.push_back(rlen);
    } else {
      key_frames[static_cast<size_t>(found)] += rlen;
    }
    range_key_idx[r] = found;
  }

  std::vector<size_t> order(keys.size());
  for (size_t j = 0; j < keys.size(); ++j) order[j] = j;
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return key_frames[a] > key_frames[b]; });
  std::vector<int> key_to_slot(keys.size(), 0);
  rep.repair_slots.reserve(keys.size());
  for (size_t s = 0; s < order.size(); ++s) {
    const size_t kidx = order[s];
    const int sid = static_cast<int>(s) + 1;
    key_to_slot[kidx] = sid;
    rep.repair_slots.push_back({sid, keys[kidx].d, keys[kidx].dead, key_frames[kidx]});
  }
  rep.range_default_slots.assign(rep.dirty_ranges.size(), 0);
  for (size_t r = 0; r < rep.dirty_ranges.size(); ++r) {
    if (range_key_idx[r] >= 0) rep.range_default_slots[r] = key_to_slot[static_cast<size_t>(range_key_idx[r])];
  }
  if (!rep.repair_slots.empty()) {
    rep.dominant_depths = rep.repair_slots[0].depth;
    rep.dominant_dead = rep.repair_slots[0].is_dead;
    const double dom_frac = (active_nonfade > 0)
                                ? (static_cast<double>(rep.repair_slots[0].frame_count) /
                                   static_cast<double>(active_nonfade * std::max(1, stride)))
                                : 0.0;
    const double clean_frac = (active_nonfade > 0)
                                  ? (static_cast<double>(clean_active) / static_cast<double>(active_nonfade))
                                  : 1.0;
    rep.is_global_uniform_fix = (dom_frac >= 0.85 && clean_frac < 0.05 && !rep.has_variable_aspect);
  }
  return rep;
}

struct LinesDecodeBatch {
  int count = 0;
  bool hit_eof = false;
  std::vector<int> indices;
  std::vector<core::PlanarFrame> frames;
  std::string error;
};

}  // namespace

std::expected<DirtyLinesSessionResult, std::string> analyze_dirty_lines(
    const std::vector<std::pair<std::string, io::IVideoSource*>>& inputs,
    const DirtyLinesOptions& opts) {
  if (inputs.empty()) return std::unexpected("No inputs provided for dirty-lines analysis");

  const int hw = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
  const int n_threads = (opts.num_threads > 0) ? opts.num_threads : hw;
  core::ThreadPool pool(n_threads);

  std::unique_ptr<compute::VulkanDirtyLinesPipeline> gpu;
  if (opts.backend != ComputeBackendPref::Cpu) {
    gpu = compute::VulkanDirtyLinesPipeline::try_create(opts.backend == ComputeBackendPref::Vulkan);
    if (opts.backend == ComputeBackendPref::Vulkan && (!gpu || !gpu->is_available())) {
      return std::unexpected("Vulkan 1.3 compute backend requested (--backend vulkan) but unavailable on this system");
    }
  }

  DirtyLinesSessionResult session;
  session.threads_used = n_threads;
  session.range_threshold_jnd = opts.range_threshold_jnd;
  session.auto_crop = opts.auto_crop;
  session.compute_backend =
      (gpu && gpu->is_available())
          ? std::format("Vulkan ({}) + AVX2 ({}T)", gpu->device_name(), n_threads)
          : std::format("CPU AVX2 ({}T)", n_threads);

  const int stride = std::max(1, opts.frame_stride);
  const int start = std::max(0, opts.start_frame);
  int grand_total = 0;
  for (const auto& [nm, src] : inputs) {
    if (!src) return std::unexpected("Null input source for " + nm);
    const int avail = std::max(0, src->metadata().num_frames - start);
    int planned = (avail > 0) ? ((avail + stride - 1) / stride) : 0;
    if (opts.max_frames > 0 && planned > opts.max_frames) planned = opts.max_frames;
    grand_total += planned;
  }

  int grand_done = 0;
  const auto t0 = std::chrono::steady_clock::now();

  for (const auto& [name, src] : inputs) {
    const auto& meta = src->metadata();
    const int avail = std::max(0, meta.num_frames - start);
    int planned = (avail > 0) ? ((avail + stride - 1) / stride) : 0;
    if (opts.max_frames > 0 && planned > opts.max_frames) planned = opts.max_frames;

    metrics::DirtyLinesConfig cfg;
    cfg.peak_nits = opts.sdr_white_nits;
    cfg.fps = (meta.fps() > 1e-3) ? meta.fps() : 24.0;
    cfg.transfer = meta.transfer;
    cfg.range_threshold_jnd = opts.range_threshold_jnd;
    cfg.auto_crop = opts.auto_crop;
    cfg.manual_crop = opts.manual_crop;

    std::vector<std::string> warnings;
    bool use_gpu = (gpu && gpu->is_available());
    int batch_cap = use_gpu ? gpu->max_batch_frames(meta.width, meta.height) : std::max(1, std::min(8, n_threads));
    if (use_gpu) {
      const size_t est_raw = static_cast<size_t>(meta.width) * static_cast<size_t>(meta.height) * 4u + 1024u;
      const int reserved = gpu->reserve_for_stream(meta.width, meta.height, batch_cap, est_raw);
      if (reserved <= 0) {
        if (opts.backend == ComputeBackendPref::Vulkan) return std::unexpected(gpu->last_error_message());
        warnings.push_back(gpu->last_error_message() + "; falling back to CPU AVX2");
        use_gpu = false;
        session.compute_backend = std::format("CPU AVX2 ({}T)", n_threads);
      } else {
        if (reserved < batch_cap) {
          warnings.push_back(std::format("Vulkan VRAM constrained on '{}': stepped batch size down {} -> {}",
                                         gpu->device_name(), batch_cap, reserved));
        }
        batch_cap = reserved;
      }
    }

    auto decode_one_batch = [&](int next_sample) -> LinesDecodeBatch {
      LinesDecodeBatch b;
      b.indices.reserve(static_cast<size_t>(batch_cap));
      b.frames.reserve(static_cast<size_t>(batch_cap));
      for (int k = 0; k < batch_cap; ++k) {
        if (planned > 0 && next_sample + k >= planned) break;
        const int fidx = start + (next_sample + k) * stride;
        if (meta.num_frames > 0 && fidx >= meta.num_frames) { b.hit_eof = true; break; }
        core::PlanarFrame pf;
        auto r = src->read_frame(fidx, pf);
        if (!r.has_value()) {
          if (meta.num_frames == 0) { b.hit_eof = true; break; }
          b.error = r.error();
          return b;
        }
        b.indices.push_back(fidx);
        b.frames.push_back(std::move(pf));
        ++b.count;
      }
      return b;
    };

    std::vector<int> all_indices;
    std::vector<metrics::DirtyFrameRaw> all_raw;
    const float j_black = metrics::barten_jnd_black_floor(std::clamp(cfg.black_nits, 1e-4f, 0.2f * std::max(cfg.peak_nits, 1.0f)));
    std::vector<color::Image3F> rgb_tls(static_cast<size_t>(n_threads));
    std::vector<metrics::DirtyLinesScratch> sc_tls(static_cast<size_t>(n_threads));

    int sample_cursor = 0;
    std::future<LinesDecodeBatch> next_fut = std::async(std::launch::async, decode_one_batch, sample_cursor);

    while (true) {
      LinesDecodeBatch cur = next_fut.get();
      if (!cur.error.empty()) return std::unexpected(cur.error);
      if (cur.count == 0) break;
      sample_cursor += cur.count;

      const bool cancel_now = (opts.cancel_requested && opts.cancel_requested->load(std::memory_order_relaxed));
      const bool more = !cancel_now && !cur.hit_eof && (planned == 0 || sample_cursor < planned);
      if (more) next_fut = std::async(std::launch::async, decode_one_batch, sample_cursor);

      std::vector<metrics::DirtyFrameRaw> batch_raw(static_cast<size_t>(cur.count));
      bool ok_gpu = false;
      if (use_gpu) {
        ok_gpu = gpu->evaluate_batch(cur.count, cur.frames, meta, cfg, pool, batch_raw);
        if (!ok_gpu) {
          if (opts.backend == ComputeBackendPref::Vulkan) return std::unexpected(gpu->last_error_message());
          warnings.push_back(gpu->last_error_message() + "; falling back to CPU AVX2");
          use_gpu = false;
          session.compute_backend = std::format("CPU AVX2 ({}T)", n_threads);
        }
      }
      if (!ok_gpu) {
        pool.parallel_for(cur.count, [&](int i, int tid) {
          auto& rgb = rgb_tls[static_cast<size_t>(tid)];
          auto& sc = sc_tls[static_cast<size_t>(tid)];
          color::convert_to_linear_rgb(cur.frames[static_cast<size_t>(i)], meta, rgb);
          metrics::DirtyFrameBounds b{};
          std::array<float, 16> g{};
          int ms = 0;
          metrics::compute_dirty_lines_segments_cpu(rgb, cfg, sc, b, g, sc.segs, ms);
          batch_raw[static_cast<size_t>(i)] = metrics::reduce_dirty_frame_raw(b, g, sc.segs.data(), ms, j_black);
        });
      }

      for (int i = 0; i < cur.count; ++i) {
        all_indices.push_back(cur.indices[static_cast<size_t>(i)]);
        all_raw.push_back(batch_raw[static_cast<size_t>(i)]);
      }
      grand_done += cur.count;
      if (opts.on_progress) {
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        opts.on_progress(grand_done, std::max(grand_total, grand_done), dt > 1e-4 ? grand_done / dt : 0.0);
      }
      if (!more) break;
    }

    if (opts.cancel_requested && opts.cancel_requested->load(std::memory_order_relaxed)) {
      return std::unexpected("Dirty-lines scan cancelled by user");
    }
    session.total_frames_evaluated += static_cast<int>(all_raw.size());
    session.reports.push_back(finalize_report(
        name, meta, src->backend_description(), std::move(warnings),
        all_indices, all_raw, opts.range_threshold_jnd, stride, opts.keep_frame_trace));
  }

  std::stable_sort(session.reports.begin(), session.reports.end(),
                   [](const auto& a, const auto& b) { return a.cleanliness_score > b.cleanliness_score; });
  return session;
}

std::expected<DirtyLinesSessionResult, std::string> analyze_dirty_lines_files(
    const std::vector<std::filesystem::path>& input_paths,
    const DirtyLinesOptions& opts) {
  if (input_paths.empty()) return std::unexpected("No input files provided");
  std::vector<std::unique_ptr<io::IVideoSource>> owned;
  std::vector<std::pair<std::string, io::IVideoSource*>> pairs;
  owned.reserve(input_paths.size());
  pairs.reserve(input_paths.size());
  for (const auto& p : input_paths) {
    auto s = io::open_video_source(p, opts.decoder);
    if (!s.has_value()) return std::unexpected(std::format("{}: {}", p.string(), s.error()));
    pairs.emplace_back(p.string(), s->get());
    owned.push_back(std::move(*s));
  }
  return analyze_dirty_lines(pairs, opts);
}

}  // namespace fidelis::grading
