#include "fidelis/metrics/banding.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace fidelis::metrics {

namespace {

inline double smoothstep_d(double a, double b, double v) noexcept {
  const double t = std::clamp((v - a) / (b - a), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

double percentile_sorted(const std::vector<double>& sorted, double q) noexcept {
  if (sorted.empty()) return 0.0;
  const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(sorted.size() - 1);
  const size_t lo = static_cast<size_t>(std::floor(pos));
  const size_t hi = std::min(lo + 1, sorted.size() - 1);
  return sorted[lo] + (pos - static_cast<double>(lo)) * (sorted[hi] - sorted[lo]);
}

double mean_top_fraction_sorted(const std::vector<double>& sorted, double frac) noexcept {
  if (sorted.empty()) return 0.0;
  const size_t k = std::max<size_t>(1, static_cast<size_t>(std::ceil(static_cast<double>(sorted.size()) * frac)));
  const size_t start = sorted.size() - k;
  double sum = 0.0;
  for (size_t i = start; i < sorted.size(); ++i) sum += sorted[i];
  return sum / static_cast<double>(k);
}

double pool_tile_vector(std::vector<double>& vals) {
  if (vals.empty()) return 0.0;
  std::sort(vals.begin(), vals.end());
  return 0.55 * mean_top_fraction_sorted(vals, 0.06) +
         0.35 * percentile_sorted(vals, 0.98) +
         0.10 * mean_top_fraction_sorted(vals, 0.15);
}

void compute_masked_temporal_tiles(const BandingTileStats* tiles,
                                   int ntiles,
                                   int tiles_x,
                                   int tiles_y,
                                   int frame_stride,
                                   BandingTemporalState* state,
                                   std::vector<double>& out_b_final,
                                   std::vector<double>& out_luma,
                                   std::vector<double>& out_chroma,
                                   std::vector<double>& out_shadow,
                                   std::vector<double>& out_midhi,
                                   std::vector<double>& out_flicker,
                                   double& out_grain_mask,
                                   bool& out_scene_cut) {
  out_b_final.resize(static_cast<size_t>(ntiles));
  out_luma.resize(static_cast<size_t>(ntiles));
  out_chroma.resize(static_cast<size_t>(ntiles));
  out_flicker.assign(static_cast<size_t>(ntiles), 0.0);
  out_shadow.clear();
  out_midhi.clear();
  out_shadow.reserve(static_cast<size_t>(ntiles));
  out_midhi.reserve(static_cast<size_t>(ntiles));

  std::vector<double> raw_bs(static_cast<size_t>(ntiles));
  std::vector<float> spatial_b(static_cast<size_t>(ntiles));
  std::vector<float> cur_jnd_l(static_cast<size_t>(ntiles));
  double stoch_sum = 0.0;

  for (int t = 0; t < ntiles; ++t) {
    const float* v = tiles[t].v;
    const double stoch = std::max(0.0, static_cast<double>(v[2]));
    stoch_sum += stoch;
    const double bl = std::max(0.0, static_cast<double>(v[0]));
    const double bc = std::max(0.0, static_cast<double>(v[1]));
    const double bs = std::sqrt(bl * bl + (0.85 * bc) * (0.85 * bc));
    out_luma[static_cast<size_t>(t)] = bl;
    out_chroma[static_cast<size_t>(t)] = bc;
    raw_bs[static_cast<size_t>(t)] = bs;
    cur_jnd_l[static_cast<size_t>(t)] = v[4];
  }
  out_grain_mask = (ntiles > 0) ? (stoch_sum / static_cast<double>(ntiles)) : 0.0;

  // 2D 3x3 macro-tile Rank-3 connected contour support + structural-edge halo suppression
  if (ntiles >= 9 && tiles_x >= 3 && tiles_y >= 3) {
    for (int ty = 0; ty < tiles_y; ++ty) {
      for (int tx = 0; tx < tiles_x; ++tx) {
        const size_t idx = static_cast<size_t>(ty) * static_cast<size_t>(tiles_x) + static_cast<size_t>(tx);
        std::array<double, 9> nb{};
        int ncnt = 0;
        double max_edge = 0.0;
        for (int dy = -1; dy <= 1; ++dy) {
          const int ny = ty + dy;
          if (ny < 0 || ny >= tiles_y) continue;
          for (int dx = -1; dx <= 1; ++dx) {
            const int nx = tx + dx;
            if (nx < 0 || nx >= tiles_x) continue;
            const size_t nidx = static_cast<size_t>(ny) * static_cast<size_t>(tiles_x) + static_cast<size_t>(nx);
            nb[static_cast<size_t>(ncnt++)] = raw_bs[nidx];
            max_edge = std::max(max_edge, static_cast<double>(tiles[nidx].v[5]));
          }
        }
        std::sort(nb.begin(), nb.begin() + ncnt);
        const int k_req = (ncnt >= 9) ? 3 : 2;
        const double b_rank = (ncnt >= k_req) ? nb[static_cast<size_t>(ncnt - k_req)] : nb[0];
        const double sup_b = std::min(raw_bs[idx], 1.30 * b_rank);
        const double ratio = (raw_bs[idx] > 1e-9) ? (sup_b / raw_bs[idx]) : 0.0;
        out_luma[idx] *= ratio;
        out_chroma[idx] *= ratio;
        spatial_b[idx] = static_cast<float>(sup_b);
      }
    }
  } else {
    for (int t = 0; t < ntiles; ++t) spatial_b[static_cast<size_t>(t)] = static_cast<float>(raw_bs[static_cast<size_t>(t)]);
  }

  out_scene_cut = false;
  double mean_dj = 0.0;
  const bool have_prev = (state != nullptr && state->valid && frame_stride == 1 &&
                          state->tiles_x == tiles_x && state->tiles_y == tiles_y &&
                          static_cast<int>(state->prev_spatial_b.size()) == ntiles);
  if (have_prev && ntiles > 0) {
    double dj_sum = 0.0;
    int changed_tiles = 0;
    for (int t = 0; t < ntiles; ++t) {
      const double d = std::fabs(static_cast<double>(cur_jnd_l[static_cast<size_t>(t)] -
                                                     state->prev_mean_jnd_l[static_cast<size_t>(t)]));
      dj_sum += d;
      if (d > 7.5) ++changed_tiles;
    }
    mean_dj = dj_sum / static_cast<double>(ntiles);
    const double changed_frac = static_cast<double>(changed_tiles) / static_cast<double>(ntiles);
    const bool impulsive = (state->prev_frame_dj <= 1e-6) || (mean_dj > 2.2 * state->prev_frame_dj + 5.0);
    if (mean_dj > 15.0 && changed_frac > 0.55 && impulsive) {
      out_scene_cut = true;
    }
  }

  for (int t = 0; t < ntiles; ++t) {
    const double bs = static_cast<double>(spatial_b[static_cast<size_t>(t)]);
    double bf = bs;
    if (have_prev && !out_scene_cut) {
      const double dj = std::fabs(static_cast<double>(cur_jnd_l[static_cast<size_t>(t)] -
                                                      state->prev_mean_jnd_l[static_cast<size_t>(t)]));
      const double pb = static_cast<double>(state->prev_spatial_b[static_cast<size_t>(t)]);
      const double m_mot = 1.0 - 0.40 * smoothstep_d(4.5, 12.0, dj);
      const double persist = (bs > 0.35 && pb > 0.35 && dj < 2.5) ? 1.14 : 1.0;
      const double diff_b = std::fabs(bs - pb);
      const double static_w = 1.0 - smoothstep_d(2.0, 4.5, dj);
      const double flick = (diff_b > 0.38 && std::max(bs, pb) > 0.55) ? (diff_b * static_w) : 0.0;
      out_flicker[static_cast<size_t>(t)] = flick;
      const double flick_boost = (bs > 0.25) ? (0.30 * flick) : 0.0;
      bf = bs * m_mot * persist + flick_boost;
    }
    out_b_final[static_cast<size_t>(t)] = bf;
    if (tiles[t].v[3] < 5.0f) out_shadow.push_back(out_luma[static_cast<size_t>(t)]);
    else out_midhi.push_back(out_luma[static_cast<size_t>(t)]);
  }

  if (state != nullptr) {
    state->tiles_x = tiles_x;
    state->tiles_y = tiles_y;
    state->valid = true;
    state->prev_frame_dj = out_scene_cut ? 0.0 : mean_dj;
    state->prev_spatial_b = std::move(spatial_b);
    state->prev_mean_jnd_l = std::move(cur_jnd_l);
  }
}

}  // namespace

BandingFrameResult reduce_banding_tiles(
    const BandingTileStats* tiles,
    const BandingTileStats* ref_tiles,
    int tiles_x,
    int tiles_y,
    int frame_stride,
    BandingTemporalState* temp_state,
    BandingTemporalState* ref_temp_state) {
  BandingFrameResult res;
  const int ntiles = tiles_x * tiles_y;
  if (!tiles || ntiles <= 0) return res;

  std::vector<double> b_final, v_luma, v_chroma, v_shadow, v_midhi, v_flick;
  compute_masked_temporal_tiles(tiles, ntiles, tiles_x, tiles_y, frame_stride, temp_state,
                                b_final, v_luma, v_chroma, v_shadow, v_midhi, v_flick,
                                res.grain_mask_jnd, res.is_scene_cut);

  int banded_cnt = 0;
  for (double v : b_final) {
    if (v >= 1.0) ++banded_cnt;
  }
  res.banded_area_pct = 100.0 * static_cast<double>(banded_cnt) / static_cast<double>(ntiles);

  std::vector<double> b_sorted = b_final;
  std::sort(b_sorted.begin(), b_sorted.end());
  res.peak_tile_jnd = percentile_sorted(b_sorted, 0.99);
  res.severity_jnd = pool_tile_vector(b_sorted);
  res.banding_score = map_banding_score(res.severity_jnd);

  std::sort(v_luma.begin(), v_luma.end());
  std::sort(v_chroma.begin(), v_chroma.end());
  std::sort(v_flick.begin(), v_flick.end());
  res.luma_jnd = mean_top_fraction_sorted(v_luma, 0.06);
  res.chroma_jnd = mean_top_fraction_sorted(v_chroma, 0.06);
  res.temporal_flicker_jnd = mean_top_fraction_sorted(v_flick, 0.06);
  if (!v_shadow.empty()) {
    std::sort(v_shadow.begin(), v_shadow.end());
    res.shadow_jnd = mean_top_fraction_sorted(v_shadow, 0.06);
  }
  if (!v_midhi.empty()) {
    std::sort(v_midhi.begin(), v_midhi.end());
    res.mid_high_jnd = mean_top_fraction_sorted(v_midhi, 0.06);
  }

  if (ref_tiles != nullptr) {
    std::vector<double> r_final, rl, rc, rsh, rmh, rfl;
    double r_mask = 0.0;
    bool r_cut = false;
    compute_masked_temporal_tiles(ref_tiles, ntiles, tiles_x, tiles_y, frame_stride, ref_temp_state,
                                  r_final, rl, rc, rsh, rmh, rfl, r_mask, r_cut);
    std::vector<double> r_sorted = r_final;
    res.source_jnd = pool_tile_vector(r_sorted);

    std::vector<double> b_intro(static_cast<size_t>(ntiles));
    for (int t = 0; t < ntiles; ++t) {
      b_intro[static_cast<size_t>(t)] = std::max(0.0, b_final[static_cast<size_t>(t)] - r_final[static_cast<size_t>(t)]);
    }
    res.introduced_jnd = pool_tile_vector(b_intro);
    res.introduced_score = map_banding_score(res.introduced_jnd);
  } else {
    res.introduced_jnd = res.severity_jnd;
    res.introduced_score = res.banding_score;
  }
  return res;
}

double map_banding_score(double severity_jnd) noexcept {
  static const std::pair<double, double> kPts[] = {
      {0.00, 100.0}, {0.35, 97.5}, {0.85, 93.0}, {1.60, 86.0},
      {3.00, 74.0},  {5.50, 52.0}, {9.00, 25.0}, {14.0, 0.0}};
  if (severity_jnd <= kPts[0].first) return kPts[0].second;
  constexpr size_t kN = sizeof(kPts) / sizeof(kPts[0]);
  if (severity_jnd >= kPts[kN - 1].first) return kPts[kN - 1].second;
  for (size_t i = 1; i < kN; ++i) {
    if (severity_jnd <= kPts[i].first) {
      const double t = (severity_jnd - kPts[i - 1].first) / (kPts[i].first - kPts[i - 1].first);
      return kPts[i - 1].second + t * (kPts[i].second - kPts[i - 1].second);
    }
  }
  return 0.0;
}

BandingTier classify_banding_tier(double banding_score) noexcept {
  if (banding_score >= 96.0) return BandingTier::Clean;
  if (banding_score >= 91.0) return BandingTier::Negligible;
  if (banding_score >= 82.0) return BandingTier::Subtle;
  if (banding_score >= 68.0) return BandingTier::Moderate;
  if (banding_score >= 45.0) return BandingTier::Noticeable;
  return BandingTier::Severe;
}

BandingCategory classify_banding_segment(
    const std::vector<BandingFrameResult>& frames,
    size_t lo,
    size_t hi) noexcept {
  if (lo >= hi || hi > frames.size()) return BandingCategory::SubtleContouring;
  double luma = 0, sh = 0, mh = 0, ch = 0, fl = 0;
  const double inv = 1.0 / static_cast<double>(hi - lo);
  for (size_t i = lo; i < hi; ++i) {
    luma += frames[i].luma_jnd;
    sh += frames[i].shadow_jnd;
    mh += frames[i].mid_high_jnd;
    ch += frames[i].chroma_jnd;
    fl += frames[i].temporal_flicker_jnd;
  }
  luma *= inv; sh *= inv; mh *= inv; ch *= inv; fl *= inv;
  if (fl >= 0.65 && fl >= 0.35 * std::max(luma, ch)) return BandingCategory::TemporalFlicker;
  if (ch >= 0.70 && ch > 0.75 * luma) return BandingCategory::ChromaGradient;
  if (sh >= mh && sh >= 0.50) return BandingCategory::DarkShadowLuma;
  if (luma >= 0.45) return BandingCategory::MidtoneSkyLuma;
  return BandingCategory::SubtleContouring;
}

std::string diagnose_banding_segment(
    const std::vector<BandingFrameResult>& frames,
    size_t lo,
    size_t hi,
    bool has_reference) {
  if (lo >= hi || hi > frames.size()) return "Clean gradient";
  double intro = 0, raw = 0;
  const double inv = 1.0 / static_cast<double>(hi - lo);
  for (size_t i = lo; i < hi; ++i) {
    intro += frames[i].introduced_jnd;
    raw += frames[i].severity_jnd;
  }
  intro *= inv; raw *= inv;
  const BandingCategory cat = classify_banding_segment(frames, lo, hi);
  std::string base = (cat == BandingCategory::SubtleContouring && raw < 0.35)
                         ? "Clean gradient"
                         : std::string(banding_category_name(cat));
  if (has_reference) {
    return (intro >= 0.55) ? ("[Introduced] " + base) : ("[Source] " + base);
  }
  return base;
}

std::vector<BandedRange> segment_banded_ranges(
    const std::vector<int>& frame_indices,
    const std::vector<BandingFrameResult>& frames,
    double fps,
    double threshold_jnd,
    bool has_reference) {
  std::vector<BandedRange> out;
  const size_t n = std::min(frame_indices.size(), frames.size());
  if (n == 0) return out;

  const double safe_fps = (fps > 1e-3) ? fps : 24.0;
  const double entry_thr = std::max(0.15, threshold_jnd);
  const double sustain_thr = 0.72 * entry_thr;
  auto metric_at = [&](size_t i) {
    return has_reference ? frames[i].introduced_jnd : frames[i].severity_jnd;
  };

  auto emit_range = [&](size_t lo, size_t hi_inc) {
    const size_t len = hi_inc - lo + 1;
    double sum_sev = 0.0, peak_sev = 0.0, sum_intro = 0.0, sum_area = 0.0, sum_src = 0.0;
    double sum_luma = 0.0, sum_sh = 0.0, sum_mh = 0.0, sum_ch = 0.0, sum_fl = 0.0;
    for (size_t i = lo; i <= hi_inc; ++i) {
      const double m = metric_at(i);
      sum_sev += frames[i].severity_jnd;
      sum_intro += frames[i].introduced_jnd;
      sum_src += frames[i].source_jnd;
      sum_area += frames[i].banded_area_pct;
      sum_luma += frames[i].luma_jnd;
      sum_sh += frames[i].shadow_jnd;
      sum_mh += frames[i].mid_high_jnd;
      sum_ch += frames[i].chroma_jnd;
      sum_fl += frames[i].temporal_flicker_jnd;
      peak_sev = std::max(peak_sev, m);
    }
    if (n >= 16 && len < 4 && peak_sev < 2.2 * entry_thr) return;
    if (n >= 6 && n < 16 && len < 2 && peak_sev < 1.6 * entry_thr) return;
    const double inv = 1.0 / static_cast<double>(len);
    const double active_mean = has_reference ? (sum_intro * inv) : (sum_sev * inv);
    BandedRange r;
    r.start_frame = frame_indices[lo];
    r.end_frame = frame_indices[hi_inc];
    r.start_sec = static_cast<double>(r.start_frame) / safe_fps;
    r.end_sec = static_cast<double>(r.end_frame) / safe_fps;
    r.mean_severity_jnd = sum_sev * inv;
    r.peak_severity_jnd = peak_sev;
    r.mean_introduced_jnd = sum_intro * inv;
    r.range_score = map_banding_score(active_mean);
    r.banded_area_pct = sum_area * inv;
    r.from_source = has_reference && (sum_src * inv >= 0.75 * (sum_sev * inv)) && (sum_intro * inv < 0.55);
    r.category = classify_banding_segment(frames, lo, hi_inc + 1);
    r.mean_luma_jnd = sum_luma * inv;
    r.mean_shadow_jnd = sum_sh * inv;
    r.mean_mid_high_jnd = sum_mh * inv;
    r.mean_chroma_jnd = sum_ch * inv;
    r.mean_flicker_jnd = sum_fl * inv;
    r.diagnosis = diagnose_banding_segment(frames, lo, hi_inc + 1, has_reference);
    out.push_back(std::move(r));
  };

  bool active = false;
  size_t run_start = 0;
  size_t last_good = 0;
  int dip_count = 0;

  for (size_t i = 0; i < n; ++i) {
    const double m = metric_at(i);
    if (active && frames[i].is_scene_cut) {
      emit_range(run_start, last_good);
      active = false;
      dip_count = 0;
    }
    if (!active) {
      if (m >= entry_thr) {
        active = true;
        run_start = i;
        last_good = i;
        dip_count = 0;
      }
    } else {
      if (m >= sustain_thr) {
        last_good = i;
        dip_count = 0;
      } else {
        ++dip_count;
        if (dip_count > 3) {
          emit_range(run_start, last_good);
          active = false;
          dip_count = 0;
        }
      }
    }
  }
  if (active) emit_range(run_start, last_good);
  return out;
}

}  // namespace fidelis::metrics
