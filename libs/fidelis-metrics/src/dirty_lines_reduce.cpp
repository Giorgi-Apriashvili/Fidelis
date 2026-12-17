#include "fidelis/metrics/dirty_lines.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace fidelis::metrics {

namespace {

inline double smoothstep_d(double a, double b, double x) noexcept {
  const double t = std::clamp((x - a) / std::max(b - a, 1e-6), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

int snap_mod2_floor(int v) noexcept { return (v >= 0) ? ((v / 2) * 2) : 0; }

double edge_severity_from_depths(const std::array<float, 4>& dl,
                                 const std::array<float, 4>& dc,
                                 const std::array<float, 4>& dd,
                                 double thr,
                                 int& out_depth,
                                 DirtyLineCategory& out_cat,
                                 double& out_signed_l,
                                 double& out_ch,
                                 std::array<float, 4>& out_row_jnd) noexcept {
  out_depth = 0;
  out_cat = DirtyLineCategory::Clean;
  out_signed_l = 0.0;
  out_ch = 0.0;
  double peak = 0.0, sum_active = 0.0;
  bool any_dead = false, any_bright = false, any_dim = false, any_ch = false;
  double max_l = 0.0, max_c = 0.0, max_d = 0.0;

  for (int d = 0; d < 4; ++d) {
    const double al = std::fabs(static_cast<double>(dl[d]));
    const double ac = static_cast<double>(dc[d]);
    const double ad = static_cast<double>(dd[d]);
    const double row_tot = std::max({ad, std::hypot(al, ac * 0.90)});
    out_row_jnd[d] = (ad >= std::max(al, ac) && ad > 0.0)
                         ? static_cast<float>(-ad)
                         : ((ac > al) ? static_cast<float>(ac) : dl[d]);
    if (d == 0) {
      out_signed_l = dl[0];
      out_ch = ac;
    }
    if (row_tot >= thr * 0.85 && out_depth == d) {
      out_depth = d + 1;
      sum_active += row_tot;
      peak = std::max(peak, row_tot);
      if (ad > max_d) max_d = ad;
      if (al > max_l) { max_l = al; out_signed_l = dl[d]; }
      if (ac > max_c) { max_c = ac; out_ch = ac; }
      if (ad >= thr) any_dead = true;
      else if (ac > al * 1.15 && ac >= thr) any_ch = true;
      else if (dl[d] > 0.0f && al >= thr) any_bright = true;
      else if (dl[d] < 0.0f && al >= thr) any_dim = true;
    }
  }
  if (out_depth == 0) {
    return std::max({static_cast<double>(dd[0]),
                     std::hypot(std::fabs(static_cast<double>(dl[0])), static_cast<double>(dc[0]) * 0.90)});
  }
  if (any_dead) out_cat = DirtyLineCategory::DeadBlanked;
  else if (any_ch && max_c >= max_l * 1.10) out_cat = DirtyLineCategory::ChromaBleed;
  else if (any_bright && (!any_dim || dl[0] > 0.0f)) out_cat = DirtyLineCategory::BrightOvershoot;
  else out_cat = DirtyLineCategory::DimmedLuma;

  const double mean_d = sum_active / static_cast<double>(out_depth);
  return (0.72 * peak + 0.28 * mean_d) * (1.0 + 0.16 * static_cast<double>(out_depth - 1));
}

}  // namespace

double map_dirty_lines_score(double sev) noexcept {
  if (sev <= 0.0) return 100.0;
  constexpr double kX[8] = {0.0, 0.35, 0.90, 1.70, 3.20, 5.80, 9.50, 14.50};
  constexpr double kY[8] = {100.0, 97.5, 92.5, 84.0, 70.0, 48.0, 22.0, 0.0};
  if (sev >= kX[7]) return 0.0;
  for (int i = 0; i < 7; ++i) {
    if (sev <= kX[i + 1]) {
      const double t = (sev - kX[i]) / (kX[i + 1] - kX[i]);
      return kY[i] + t * (kY[i + 1] - kY[i]);
    }
  }
  return 0.0;
}

DirtyLinesTier classify_dirty_lines_tier(double s) noexcept {
  if (s >= 96.0) return DirtyLinesTier::Clean;
  if (s >= 91.0) return DirtyLinesTier::Negligible;
  if (s >= 82.0) return DirtyLinesTier::Mild;
  if (s >= 68.0) return DirtyLinesTier::Moderate;
  if (s >= 45.0) return DirtyLinesTier::Noticeable;
  return DirtyLinesTier::Severe;
}

std::string format_dirty_range_diagnosis(const std::array<int, 4>& depths,
                                         const std::array<DirtyLineCategory, 4>& cats) {
  std::string edges_str;
  DirtyLineCategory dom = DirtyLineCategory::Clean;
  for (int e = 0; e < 4; ++e) {
    if (depths[e] <= 0) continue;
    if (!edges_str.empty()) edges_str += " + ";
    edges_str += std::format("{} {}px", edge_side_name(static_cast<EdgeSide>(e)), depths[e]);
    if (cats[e] == DirtyLineCategory::DeadBlanked || dom == DirtyLineCategory::Clean) dom = cats[e];
    else if (dom != DirtyLineCategory::DeadBlanked && cats[e] == DirtyLineCategory::BrightOvershoot) dom = cats[e];
  }
  if (edges_str.empty()) return "Clean border";
  return edges_str + " " + dirty_line_category_name(dom);
}

DirtyFrameRaw reduce_dirty_frame_raw(const DirtyFrameBounds& bounds,
                                     const std::array<float, 16>& shot_grid,
                                     const DirtySegmentStats* segs,
                                     int max_segs,
                                     float /*j_black*/) {
  DirtyFrameRaw out{};
  out.bounds = bounds;
  out.shot_grid = shot_grid;
  if (!segs || max_segs <= 0 || bounds.is_dark_fade != 0u) return out;

  for (int e = 0; e < 4; ++e) {
    const int len = (e == 1 || e == 3) ? bounds.crop_w : bounds.crop_h;
    const int nsegs = std::min(max_segs, std::max(1, len / 32));
    const DirtySegmentStats* es = segs + static_cast<size_t>(e * max_segs);

    int active_n = 0;
    double ref_sum = 0.0, ref_sq = 0.0;
    for (int s = 0; s < nsegs; ++s) {
      if (es[s].ref_jnd_l > 6.0f) {
        ++active_n;
        ref_sum += es[s].ref_jnd_l;
        ref_sq += static_cast<double>(es[s].ref_jnd_l) * es[s].ref_jnd_l;
      }
    }
    out.edge_active_frac[e] = static_cast<float>(active_n) / static_cast<float>(nsegs);
    if (active_n == 0) continue;
    const double ref_mean = ref_sum / static_cast<double>(active_n);
    const double ref_std = std::sqrt(std::max(0.0, ref_sq / static_cast<double>(active_n) - ref_mean * ref_mean));
    out.edge_mean_ref_jnd[e] = static_cast<float>(ref_mean);

    for (int d = 0; d < 4; ++d) {
      int pos_n = 0, neg_n = 0, ch_n = 0, dead_n = 0, dead_run = 0, max_dead_run = 0;
      double dl_signed_sum = 0.0, ctrl_l_sum = 0.0, ch_sum = 0.0, dead_ref_sum = 0.0;
      double corr_sum = 0.0;
      int corr_n = 0;

      for (int s = 0; s < nsegs; ++s) {
        if (es[s].ref_jnd_l <= 6.0f) { dead_run = 0; continue; }
        dl_signed_sum += static_cast<double>(es[s].dl[d]);
        ctrl_l_sum += static_cast<double>(es[s].ctrl_luma);
        const double al = std::fabs(static_cast<double>(es[s].dl[d]));
        const double cl = static_cast<double>(es[s].ctrl_luma);
        const double ex_l = std::max(0.0, al - 1.10 * cl) * smoothstep_d(1.20, 2.20, al / (cl + 0.35));
        if (ex_l > 0.35) {
          if (es[s].dl[d] >= 0.0f) ++pos_n;
          else ++neg_n;
          if (es[s].ac_ratio[d] > 0.20f) { corr_sum += es[s].ac_corr[d]; ++corr_n; }
        }
        const double ac = static_cast<double>(es[s].dc[d]);
        const double cc = static_cast<double>(es[s].ctrl_chroma);
        const double ex_c = std::max(0.0, ac - 1.15 * cc) * smoothstep_d(1.25, 2.25, ac / (cc + 0.35));
        if (ex_c > 0.45) { ++ch_n; ch_sum += ex_c; }

        if (es[s].dead_frac[d] >= 0.65f && es[s].ac_ratio[d] < 0.22f) {
          ++dead_n; ++dead_run; max_dead_run = std::max(max_dead_run, dead_run);
          dead_ref_sum += es[s].ref_jnd_l;
        } else {
          dead_run = 0;
        }
      }

      const double inv_act = 1.0 / static_cast<double>(active_n);
      const double inv_span = 1.0 / std::max(static_cast<double>(active_n), 0.50 * static_cast<double>(nsegs));
      const double dead_span = static_cast<double>(dead_n) * inv_act;
      const double dead_run_frac = static_cast<double>(max_dead_run) * inv_act;
      if (dead_span >= 0.40 || (d == 0 && dead_run_frac >= 0.22 && max_dead_run >= 2)) {
        const double mean_r = dead_ref_sum / static_cast<double>(std::max(1, dead_n));
        out.depth_dead[e][d] = static_cast<float>(std::clamp(mean_r * 0.14 + 2.2, 2.5, 11.0));
        out.depth_span[e][d] = static_cast<float>(dead_span);
      }

      const int dom_n = std::max(pos_n, neg_n);
      const double dom_span = static_cast<double>(dom_n) * inv_span;
      const double sign_coh = static_cast<double>(dom_n) / static_cast<double>(std::max(1, pos_n + neg_n));
      const double net_l = dl_signed_sum * inv_act;
      const double ctrl_mean = ctrl_l_sum * inv_act;
      const double abs_net = std::fabs(net_l);
      const double net_excess =
          std::max(0.0, abs_net - 0.85 * ctrl_mean) * smoothstep_d(1.25, 2.35, abs_net / (ctrl_mean + 0.35));
      if (dom_span >= 0.48 && sign_coh >= 0.68 && net_excess > 0.35) {
        const double mean_corr = (corr_n > 0) ? (corr_sum / static_cast<double>(corr_n)) : 1.0;
        const double occ_gate = (ref_std > 4.0 && corr_n >= 4 && mean_corr < 0.22 && net_excess < 3.5) ? 0.35 : 1.0;
        out.depth_luma[e][d] = static_cast<float>((net_l >= 0.0 ? net_excess : -net_excess) * occ_gate);
        out.depth_span[e][d] = std::max(out.depth_span[e][d], static_cast<float>(dom_span));
      }

      const double ch_span = static_cast<double>(ch_n) * inv_span;
      if (ch_span >= 0.48) {
        out.depth_chroma[e][d] = static_cast<float>(ch_sum / static_cast<double>(ch_n));
        out.depth_span[e][d] = std::max(out.depth_span[e][d], static_cast<float>(ch_span));
      }
    }
  }
  return out;
}

DirtyLinesSequenceSummary finalize_dirty_lines_sequence(const std::vector<int>& frame_indices,
                                                        const std::vector<DirtyFrameRaw>& raw,
                                                        int full_w,
                                                        int full_h,
                                                        double fps,
                                                        double threshold_jnd) {
  DirtyLinesSequenceSummary seq{};
  const size_t n = std::min(frame_indices.size(), raw.size());
  seq.recommended_crop = {0, 0, full_w, full_h};
  for (int e = 0; e < 4; ++e) seq.edges[e].side = static_cast<EdgeSide>(e);
  if (n == 0) return seq;

  seq.frames.resize(n);
  std::vector<size_t> cuts = {0};
  double prev_dj = 0.0;
  for (size_t i = 1; i < n; ++i) {
    double dj = 0.0;
    for (int k = 0; k < 16; ++k) dj += std::fabs(raw[i].shot_grid[k] - raw[i - 1].shot_grid[k]);
    dj /= 16.0;
    const bool is_cut = (dj > 14.0) && (dj > 2.2 * prev_dj + 4.5);
    if (is_cut) {
      cuts.push_back(i);
      seq.frames[i].is_scene_cut = true;
    }
    prev_dj = dj;
  }
  cuts.push_back(n);

  struct ShotCropCand {
    int p10_l = 0, p10_t = 0, p10_r = 0, p10_b = 0;
    bool has_samples = false;
    bool manual = false;
    bool h_valid = false, v_valid = false;
    bool h_lit = false, v_lit = false;
    core::CropRect manual_rect{0, 0, 0, 0};
    size_t weight = 0;
  };
  const size_t num_shots = cuts.size() - 1;
  std::vector<ShotCropCand> cands(num_shots);
  auto pct_mod2 = [](const std::vector<int>& v, size_t num, size_t den) noexcept {
    const size_t idx = std::min(v.size() - 1, (v.size() * num) / den);
    return snap_mod2_floor(v[idx]);
  };

  for (size_t c = 0; c < num_shots; ++c) {
    const size_t s0 = cuts[c], s1 = cuts[c + 1];
    auto& cd = cands[c];
    cd.weight = s1 - s0;
    if (raw[s0].bounds.pad0 != 0u) {
      cd.manual = true;
      cd.has_samples = true;
      cd.manual_rect = {raw[s0].bounds.crop_x, raw[s0].bounds.crop_y,
                        raw[s0].bounds.crop_w, raw[s0].bounds.crop_h};
      continue;
    }
    std::vector<int> ml, mt, mr, mb;
    double act_sum[4]{}, ref_sum[4]{};
    int ref_cnt[4]{};
    for (size_t i = s0; i < s1; ++i) {
      if (raw[i].bounds.is_dark_fade != 0u) continue;
      ml.push_back(raw[i].bounds.crop_x);
      mt.push_back(raw[i].bounds.crop_y);
      mr.push_back(full_w - (raw[i].bounds.crop_x + raw[i].bounds.crop_w));
      mb.push_back(full_h - (raw[i].bounds.crop_y + raw[i].bounds.crop_h));
      for (int e = 0; e < 4; ++e) {
        act_sum[e] += raw[i].edge_active_frac[e];
        if (raw[i].edge_active_frac[e] > 0.0f) {
          ref_sum[e] += raw[i].edge_mean_ref_jnd[e];
          ++ref_cnt[e];
        }
      }
    }
    if (ml.empty()) continue;
    cd.has_samples = true;
    std::sort(ml.begin(), ml.end());
    std::sort(mt.begin(), mt.end());
    std::sort(mr.begin(), mr.end());
    std::sort(mb.begin(), mb.end());
    cd.p10_l = pct_mod2(ml, 1, 10);
    cd.p10_t = pct_mod2(mt, 1, 10);
    cd.p10_r = pct_mod2(mr, 1, 10);
    cd.p10_b = pct_mod2(mb, 1, 10);
    const int p90_l = pct_mod2(ml, 9, 10), p90_t = pct_mod2(mt, 9, 10);
    const int p90_r = pct_mod2(mr, 9, 10), p90_b = pct_mod2(mb, 9, 10);

    double avg_act[4]{}, avg_ref[4]{};
    const double inv_s = 1.0 / static_cast<double>(ml.size());
    for (int e = 0; e < 4; ++e) {
      avg_act[e] = act_sum[e] * inv_s;
      avg_ref[e] = (ref_cnt[e] > 0) ? (ref_sum[e] / static_cast<double>(ref_cnt[e])) : 0.0;
    }

    const double h_act = 0.5 * (avg_act[0] + avg_act[2]);
    const double h_ref = 0.5 * (avg_ref[0] + avg_ref[2]);
    if (cd.p10_l == 0 && cd.p10_r == 0) {
      cd.h_valid = true;
      cd.h_lit = (h_act >= 0.35 && h_ref >= 24.0);
    } else {
      const bool h_stable = (p90_l - cd.p10_l <= 2) && (p90_r - cd.p10_r <= 2);
      const bool h_sym = std::abs(cd.p10_l - cd.p10_r) <= 8;
      const bool h_sharp = (h_act >= 0.40 && h_ref >= 28.0 &&
                            std::min(avg_act[0], avg_act[2]) >= 0.30 &&
                            std::min(avg_ref[0], avg_ref[2]) >= 22.0);
      cd.h_valid = h_stable && h_sym && h_sharp;
      cd.h_lit = cd.h_valid;
    }

    const double v_act = 0.5 * (avg_act[1] + avg_act[3]);
    const double v_ref = 0.5 * (avg_ref[1] + avg_ref[3]);
    if (cd.p10_t == 0 && cd.p10_b == 0) {
      cd.v_valid = true;
      cd.v_lit = (v_act >= 0.35 && v_ref >= 24.0);
    } else {
      const bool v_stable = (p90_t - cd.p10_t <= 2) && (p90_b - cd.p10_b <= 2);
      const bool v_sym = std::abs(cd.p10_t - cd.p10_b) <= 8;
      const bool v_sharp = (v_act >= 0.40 && v_ref >= 28.0 &&
                            std::min(avg_act[1], avg_act[3]) >= 0.30 &&
                            std::min(avg_ref[1], avg_ref[3]) >= 22.0);
      cd.v_valid = v_stable && v_sym && v_sharp;
      cd.v_lit = cd.v_valid;
    }
  }

  // Clip-wide bright-shot consensus margins per axis (fallback for dark/vignetted shots).
  int cons_l = 0, cons_r = 0, cons_t = 0, cons_b = 0;
  size_t best_hw = 0, best_vw = 0;
  for (size_t c = 0; c < num_shots; ++c) {
    if (cands[c].h_valid && cands[c].h_lit) {
      size_t w = 0;
      for (size_t o = 0; o < num_shots; ++o) {
        if (cands[o].h_valid && cands[o].h_lit &&
            cands[o].p10_l == cands[c].p10_l && cands[o].p10_r == cands[c].p10_r) {
          w += cands[o].weight;
        }
      }
      if (w > best_hw) { best_hw = w; cons_l = cands[c].p10_l; cons_r = cands[c].p10_r; }
    }
    if (cands[c].v_valid && cands[c].v_lit) {
      size_t w = 0;
      for (size_t o = 0; o < num_shots; ++o) {
        if (cands[o].v_valid && cands[o].v_lit &&
            cands[o].p10_t == cands[c].p10_t && cands[o].p10_b == cands[c].p10_b) {
          w += cands[o].weight;
        }
      }
      if (w > best_vw) { best_vw = w; cons_t = cands[c].p10_t; cons_b = cands[c].p10_b; }
    }
  }

  std::vector<std::pair<core::CropRect, size_t>> shot_crops;
  for (size_t c = 0; c < num_shots; ++c) {
    const size_t s0 = cuts[c], s1 = cuts[c + 1];
    const auto& cd = cands[c];
    double motion_sum = 0.0;
    int motion_n = 0;
    for (size_t i = s0 + 1; i < s1; ++i) {
      double dj = 0.0;
      for (int k = 0; k < 16; ++k) dj += std::fabs(raw[i].shot_grid[k] - raw[i - 1].shot_grid[k]);
      motion_sum += dj / 16.0; ++motion_n;
    }
    core::CropRect scrop{0, 0, full_w, full_h};
    if (cd.manual) {
      scrop = cd.manual_rect;
    } else {
      const int cl = cd.h_valid ? cd.p10_l : cons_l;
      const int cr = cd.h_valid ? cd.p10_r : cons_r;
      const int ct = cd.v_valid ? cd.p10_t : cons_t;
      const int cb = cd.v_valid ? cd.p10_b : cons_b;
      scrop = {cl, ct, std::max(16, full_w - cl - cr), std::max(16, full_h - ct - cb)};
    }
    if (cd.has_samples) shot_crops.push_back({scrop, s1 - s0});

    const bool has_motion = (motion_n >= 3) && (motion_sum / static_cast<double>(motion_n) > 1.2);
    const size_t shot_len = s1 - s0;

    auto edge_matches = [&](size_t idx, int e) noexcept -> bool {
      const int rm = (e == 0) ? raw[idx].bounds.crop_x
                   : (e == 1) ? raw[idx].bounds.crop_y
                   : (e == 2) ? (full_w - (raw[idx].bounds.crop_x + raw[idx].bounds.crop_w))
                              : (full_h - (raw[idx].bounds.crop_y + raw[idx].bounds.crop_h));
      const int vm = (e == 0) ? scrop.x
                   : (e == 1) ? scrop.y
                   : (e == 2) ? (full_w - (scrop.x + scrop.width))
                              : (full_h - (scrop.y + scrop.height));
      return std::abs(rm - vm) <= 2;
    };

    // Bidirectional within-shot temporal pinning per edge & depth.
    std::array<std::array<float, 4>, 4> pin_scale{};
    for (int e = 0; e < 4; ++e) {
      for (int d = 0; d < 4; ++d) {
        int act_f = 0, pos_f = 0, neg_f = 0, ch_f = 0, dead_f = 0;
        for (size_t i = s0; i < s1; ++i) {
          if (raw[i].bounds.is_dark_fade || !edge_matches(i, e) || raw[i].edge_active_frac[e] < 0.15f) continue;
          ++act_f;
          if (raw[i].depth_luma[e][d] >= threshold_jnd * 0.7) ++pos_f;
          else if (raw[i].depth_luma[e][d] <= -threshold_jnd * 0.7) ++neg_f;
          if (raw[i].depth_chroma[e][d] >= threshold_jnd * 0.7) ++ch_f;
          if (raw[i].depth_dead[e][d] >= threshold_jnd * 0.7) ++dead_f;
        }
        float sc = 1.0f;
        if (shot_len >= 4 && act_f >= 3) {
          const double cons = static_cast<double>(std::max({pos_f, neg_f, ch_f, dead_f})) / static_cast<double>(act_f);
          if (has_motion && cons < 0.65) sc = static_cast<float>(cons * 0.55);
          else if (cons >= 0.80) sc = 1.08f;
        }
        pin_scale[e][d] = sc;
      }
    }

    for (size_t i = s0; i < s1; ++i) {
      auto& fr = seq.frames[i];
      fr.active_crop = scrop;
      fr.has_matte_bars = (scrop.x > 0 || scrop.y > 0 || scrop.width < full_w || scrop.height < full_h);
      fr.is_dark_fade = (raw[i].bounds.is_dark_fade != 0u);

      double max_e = 0.0, sum_e = 0.0;
      for (int e = 0; e < 4; ++e) {
        std::array<float, 4> dl{}, dc{}, dd{};
        if (edge_matches(i, e)) {
          for (int d = 0; d < 4; ++d) {
            dl[d] = raw[i].depth_luma[e][d] * pin_scale[e][d];
            dc[d] = raw[i].depth_chroma[e][d] * pin_scale[e][d];
            dd[d] = raw[i].depth_dead[e][d] * pin_scale[e][d];
          }
        }
        const double sev = edge_severity_from_depths(
            dl, dc, dd, threshold_jnd, fr.edge_depth_px[e], fr.edge_category[e],
            fr.edge_signed_luma_jnd[e], fr.edge_chroma_jnd[e], fr.edge_row_jnd[e]);
        fr.edge_severity_jnd[e] = sev;
        max_e = std::max(max_e, sev);
        sum_e += sev;
      }
      fr.frame_severity_jnd = max_e + 0.30 * (sum_e - max_e);
      fr.cleanliness_score = map_dirty_lines_score(fr.frame_severity_jnd);
    }
  }

  if (!shot_crops.empty()) {
    seq.recommended_crop = shot_crops[0].first;
    size_t best_votes = 0;
    for (const auto& [cr, _w] : shot_crops) {
      size_t v = 0;
      for (const auto& [o, ow] : shot_crops) {
        if (o.x == cr.x && o.y == cr.y && o.width == cr.width && o.height == cr.height) v += ow;
      }
      if (v > best_votes) { best_votes = v; seq.recommended_crop = cr; }
    }
    for (const auto& [cr, _w] : shot_crops) {
      if (std::abs(cr.x - seq.recommended_crop.x) >= 4 || std::abs(cr.y - seq.recommended_crop.y) >= 4 ||
          std::abs(cr.width - seq.recommended_crop.width) >= 4 || std::abs(cr.height - seq.recommended_crop.height) >= 4) {
        seq.has_variable_aspect = true;
      }
    }
    seq.has_matte_bars = (seq.recommended_crop.x > 0 || seq.recommended_crop.y > 0 ||
                          seq.recommended_crop.width < full_w || seq.recommended_crop.height < full_h);
  }

  // Per-edge clip summaries
  for (int e = 0; e < 4; ++e) {
    auto& es = seq.edges[e];
    int aff = 0;
    int depth_hist[5]{}, cat_hist[5]{};
    double s_sum = 0.0, l_sum = 0.0, c_sum = 0.0;
    for (const auto& fr : seq.frames) {
      s_sum += fr.edge_severity_jnd[e];
      l_sum += fr.edge_signed_luma_jnd[e];
      c_sum += fr.edge_chroma_jnd[e];
      es.peak_severity_jnd = std::max(es.peak_severity_jnd, fr.edge_severity_jnd[e]);
      es.max_depth_px = std::max(es.max_depth_px, fr.edge_depth_px[e]);
      if (fr.edge_depth_px[e] > 0 && fr.edge_severity_jnd[e] >= threshold_jnd) {
        ++aff;
        ++depth_hist[std::clamp(fr.edge_depth_px[e], 1, 4)];
        ++cat_hist[static_cast<int>(fr.edge_category[e])];
      }
    }
    es.affected_frame_pct = 100.0 * static_cast<double>(aff) / static_cast<double>(n);
    es.mean_severity_jnd = s_sum / static_cast<double>(n);
    es.mean_signed_luma_jnd = l_sum / static_cast<double>(n);
    es.mean_chroma_jnd = c_sum / static_cast<double>(n);
    if (aff > 0) {
      int bd = 1;
      for (int d = 2; d <= 4; ++d) if (depth_hist[d] > depth_hist[bd]) bd = d;
      es.dominant_depth_px = bd;
      int bc = 1;
      for (int k = 2; k <= 4; ++k) if (cat_hist[k] > cat_hist[bc]) bc = k;
      es.dominant_category = static_cast<DirtyLineCategory>(bc);
    }
  }

  // Contiguous hysteresis range segmentation (splits on shot cuts and distinct edge signatures).
  auto has_dirty_edge = [](const DirtyLinesFrameResult& fr) noexcept {
    return (fr.edge_depth_px[0] | fr.edge_depth_px[1] | fr.edge_depth_px[2] | fr.edge_depth_px[3]) > 0;
  };
  const double sustain = threshold_jnd * 0.72;
  const double safe_fps = (fps > 1e-3) ? fps : 24.0;
  size_t i = 0;
  while (i < n) {
    if (seq.frames[i].frame_severity_jnd < threshold_jnd || !has_dirty_edge(seq.frames[i])) { ++i; continue; }
    const size_t lo = i;
    size_t hi = i;
    int gap = 0;
    const auto base_depths = seq.frames[lo].edge_depth_px;
    while (i + 1 < n) {
      ++i;
      if (seq.frames[i].is_scene_cut) { --i; break; }
      const bool active = (seq.frames[i].frame_severity_jnd >= sustain) && has_dirty_edge(seq.frames[i]);
      if (active) {
        if (seq.frames[i].edge_depth_px != base_depths && (i - lo) >= 4) { --i; break; }
        hi = i; gap = 0;
      } else {
        ++gap;
        if (gap > 3) break;
      }
    }
    ++i;
    DirtyLinesRange rg{};
    rg.start_frame = frame_indices[lo];
    rg.end_frame = frame_indices[hi];
    rg.start_sec = static_cast<double>(rg.start_frame) / safe_fps;
    rg.end_sec = static_cast<double>(rg.end_frame) / safe_fps;
    rg.active_crop = seq.frames[lo].active_crop;
    double sev_sum = 0.0;
    for (int e = 0; e < 4; ++e) {
      int dh[5]{}, ch[5]{};
      for (size_t j = lo; j <= hi; ++j) {
        ++dh[std::clamp(seq.frames[j].edge_depth_px[e], 0, 4)];
        ++ch[static_cast<int>(seq.frames[j].edge_category[e])];
      }
      int best_d = 0;
      for (int d = 1; d <= 4; ++d) if (dh[d] > dh[best_d]) best_d = d;
      rg.edge_depth[e] = best_d;
      if (best_d > 0) {
        int best_c = 1;
        for (int k = 2; k <= 4; ++k) if (ch[k] > ch[best_c]) best_c = k;
        rg.edge_category[e] = static_cast<DirtyLineCategory>(best_c);
        if (rg.edge_category[e] == DirtyLineCategory::DeadBlanked) rg.has_dead_edge = true;
      }
    }
    if ((rg.edge_depth[0] | rg.edge_depth[1] | rg.edge_depth[2] | rg.edge_depth[3]) == 0) continue;
    for (size_t j = lo; j <= hi; ++j) {
      sev_sum += seq.frames[j].frame_severity_jnd;
      rg.peak_severity_jnd = std::max(rg.peak_severity_jnd, seq.frames[j].frame_severity_jnd);
    }
    const size_t len = hi - lo + 1;
    if (n >= 16 && len < 4 && rg.peak_severity_jnd < 2.2 * threshold_jnd) continue;
    const bool cut_bounded = (lo == 0 || seq.frames[lo].is_scene_cut) &&
                             (hi + 1 >= n || seq.frames[hi + 1].is_scene_cut);
    if (n >= 8 && len == 1 && !cut_bounded && !rg.has_dead_edge) continue;
    rg.mean_severity_jnd = sev_sum / static_cast<double>(len);
    rg.range_score = map_dirty_lines_score(rg.mean_severity_jnd);
    for (int e = 0; e < 4; ++e) {
      if (rg.edge_depth[e] > 0 &&
          (rg.edge_category[e] == DirtyLineCategory::DeadBlanked || rg.dominant_category == DirtyLineCategory::Clean)) {
        rg.dominant_category = rg.edge_category[e];
      }
    }
    rg.diagnosis = format_dirty_range_diagnosis(rg.edge_depth, rg.edge_category);
    seq.ranges.push_back(std::move(rg));
  }
  return seq;
}

DirtyLinesFrameResult analyze_single_frame_dirty_lines(const color::Image3F& linear_rgb,
                                                       const DirtyLinesConfig& cfg,
                                                       DirtyLinesScratch& sc) {
  DirtyFrameBounds bounds{};
  std::array<float, 16> grid{};
  int max_segs = 0;
  compute_dirty_lines_segments_cpu(linear_rgb, cfg, sc, bounds, grid, sc.segs, max_segs);
  const float j_black = barten_jnd_black_floor(std::clamp(cfg.black_nits, 1e-4f, 0.2f * std::max(cfg.peak_nits, 1.0f)));
  const DirtyFrameRaw raw = reduce_dirty_frame_raw(bounds, grid, sc.segs.data(), max_segs, j_black);
  auto seq = finalize_dirty_lines_sequence({0}, {raw}, linear_rgb.width(), linear_rgb.height(), cfg.fps, cfg.range_threshold_jnd);
  return seq.frames.empty() ? DirtyLinesFrameResult{} : seq.frames[0];
}

}  // namespace fidelis::metrics
