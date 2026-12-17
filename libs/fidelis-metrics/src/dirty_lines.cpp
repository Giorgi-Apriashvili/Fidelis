#include "fidelis/metrics/dirty_lines.hpp"

#include <algorithm>
#include <cmath>

namespace fidelis::metrics {

namespace {

constexpr int kBoundsSamples = 64;
constexpr int kMinMatteBarPx = 6;

inline float med4(float a, float b, float c, float d) noexcept {
  const float mn = std::min(std::min(a, b), std::min(c, d));
  const float mx = std::max(std::max(a, b), std::max(c, d));
  return 0.5f * (a + b + c + d - mn - mx);
}

bool is_flat_matte_line(const float* jl, size_t stride, int w, int h, bool horizontal, int line_idx, float j_black) noexcept {
  const int span = horizontal ? w : h;
  const int lo = (span * 8) / 100;
  const int hi = std::max(lo + 1, (span * 92) / 100);
  int cnt_bright = 0;
  float sum = 0.0f, sum2 = 0.0f;
  for (int k = 0; k < kBoundsSamples; ++k) {
    const int u = lo + ((hi - lo - 1) * k) / (kBoundsSamples - 1);
    const int px = horizontal ? u : line_idx;
    const int py = horizontal ? line_idx : u;
    const float ja = std::max(0.0f, jl[static_cast<size_t>(py) * stride + static_cast<size_t>(px)] - j_black);
    if (ja > 2.4f) ++cnt_bright;
    const float jc = std::min(ja, 8.0f);
    sum += jc;
    sum2 += jc * jc;
  }
  if (cnt_bright > 4) return false;
  const float mean = sum / static_cast<float>(kBoundsSamples);
  const float var = std::max(0.0f, sum2 / static_cast<float>(kBoundsSamples) - mean * mean);
  return std::sqrt(var) <= 0.75f;
}

DirtyFrameBounds detect_bounds_jnd(const float* jl, size_t stride, int w, int h, const DirtyLinesConfig& cfg, float j_black) noexcept {
  DirtyFrameBounds b{};
  b.raw_left = 0; b.raw_top = 0; b.raw_right = w - 1; b.raw_bottom = h - 1;
  b.crop_x = 0; b.crop_y = 0; b.crop_w = w; b.crop_h = h;
  if (cfg.manual_crop.has_value()) {
    const auto& cr = *cfg.manual_crop;
    const int cx = std::clamp(cr.x, 0, std::max(0, w - 1));
    const int cy = std::clamp(cr.y, 0, std::max(0, h - 1));
    const int cw = std::clamp(cr.width, 1, w - cx);
    const int ch = std::clamp(cr.height, 1, h - cy);
    b.raw_left = cx; b.raw_top = cy; b.raw_right = cx + cw - 1; b.raw_bottom = cy + ch - 1;
    b.crop_x = cx; b.crop_y = cy; b.crop_w = cw; b.crop_h = ch;
    b.has_matte_bars = (cx > 0 || cy > 0 || cw < w || ch < h) ? 1u : 0u;
    b.pad0 = 1u;
    return b;
  }
  if (!cfg.auto_crop || w < 24 || h < 24) return b;

  int top = 0, bot = h - 1, lft = 0, rgt = w - 1;
  while (top < h / 2 && is_flat_matte_line(jl, stride, w, h, true, top, j_black)) ++top;
  while (bot > top && is_flat_matte_line(jl, stride, w, h, true, bot, j_black)) --bot;
  while (lft < w / 2 && is_flat_matte_line(jl, stride, w, h, false, lft, j_black)) ++lft;
  while (rgt > lft && is_flat_matte_line(jl, stride, w, h, false, rgt, j_black)) --rgt;

  if ((bot - top + 1) < h / 3 || (rgt - lft + 1) < w / 3) {
    b.is_dark_fade = 1u;
    return b;
  }
  const int m_top = (top >= kMinMatteBarPx) ? top : 0;
  const int m_bot = ((h - 1 - bot) >= kMinMatteBarPx) ? (h - 1 - bot) : 0;
  const int m_lft = (lft >= kMinMatteBarPx) ? lft : 0;
  const int m_rgt = ((w - 1 - rgt) >= kMinMatteBarPx) ? (w - 1 - rgt) : 0;

  b.raw_top = m_top;
  b.raw_bottom = h - 1 - m_bot;
  b.raw_left = m_lft;
  b.raw_right = w - 1 - m_rgt;

  // Snap matte margins to mod2 floor so odd-pixel leftovers remain at d=0 inside YV12 Crop.
  const int ct = (m_top / 2) * 2;
  const int cb = (m_bot / 2) * 2;
  const int cl = (m_lft / 2) * 2;
  const int cr = (m_rgt / 2) * 2;
  b.crop_x = cl;
  b.crop_y = ct;
  b.crop_w = std::max(16, w - cl - cr);
  b.crop_h = std::max(16, h - ct - cb);
  b.has_matte_bars = (ct > 0 || cb > 0 || cl > 0 || cr > 0) ? 1u : 0u;
  return b;
}

inline void edge_coord(int edge, const DirtyFrameBounds& b, int u, int v, int& x, int& y) noexcept {
  if (edge == 0) { x = b.crop_x + v; y = b.crop_y + u; }                    // Left
  else if (edge == 1) { x = b.crop_x + u; y = b.crop_y + v; }               // Top
  else if (edge == 2) { x = b.crop_x + b.crop_w - 1 - v; y = b.crop_y + u; }// Right
  else { x = b.crop_x + u; y = b.crop_y + b.crop_h - 1 - v; }               // Bottom
}

}  // namespace

void compute_dirty_lines_segments_cpu(const color::Image3F& linear_rgb,
                                      const DirtyLinesConfig& cfg,
                                      DirtyLinesScratch& sc,
                                      DirtyFrameBounds& out_bounds,
                                      std::array<float, 16>& out_shot_grid,
                                      std::vector<DirtySegmentStats>& out_segs,
                                      int& out_max_segs) {
  const int w = linear_rgb.width();
  const int h = linear_rgb.height();
  out_max_segs = dirty_lines_max_segs(w, h);
  out_segs.assign(static_cast<size_t>(4 * out_max_segs), DirtySegmentStats{});
  out_shot_grid.fill(0.0f);
  out_bounds = DirtyFrameBounds{0, 0, std::max(0, w - 1), std::max(0, h - 1), 0, 0, w, h, 0, 0, 0, 0};
  if (w < 16 || h < 16) return;

  sc.j_raw.allocate(w, h);
  sc.nits.resize(static_cast<size_t>(w) * static_cast<size_t>(h));

  const bool is_hdr = (cfg.transfer == core::ColorTransfer::PQ_HDR10 || cfg.transfer == core::ColorTransfer::HLG);
  const float lw = std::max(cfg.peak_nits, 1.0f);
  const float lb = std::clamp(cfg.black_nits, 1e-4f, 0.2f * lw);
  const float rb = std::pow(lb / lw, 1.0f / 2.4f);
  const float b_off = rb / std::max(1.0f - rb, 1e-4f);
  const float inv_1b = 1.0f / (1.0f + b_off);
  const float j_black = barten_jnd_black_floor(lb);

  for (int y = 0; y < h; ++y) {
    const float* rr = linear_rgb.row(0, y);
    const float* gr = linear_rgb.row(1, y);
    const float* br = linear_rgb.row(2, y);
    float* jl = sc.j_raw.row(0, y);
    float* jrg = sc.j_raw.row(1, y);
    float* jby = sc.j_raw.row(2, y);
    float* ln = sc.nits.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
    for (int x = 0; x < w; ++x) {
      float rn, gn, bn;
      if (is_hdr) {
        rn = std::max(0.0f, rr[x]) * 100.0f + lb;
        gn = std::max(0.0f, gr[x]) * 100.0f + lb;
        bn = std::max(0.0f, br[x]) * 100.0f + lb;
      } else {
        auto sdr = [&](float c) noexcept -> float {
          const float v = (c > 0.0f) ? std::pow(c, 1.0f / 2.4f) : 0.0f;
          return lw * std::pow((v + b_off) * inv_1b, 2.4f);
        };
        rn = sdr(rr[x]); gn = sdr(gr[x]); bn = sdr(br[x]);
      }
      const float L = std::max(0.2126f * rn + 0.7152f * gn + 0.0722f * bn, 0.02f);
      const float us = std::sqrt(L) + 0.55f;
      jl[x] = (2.0f / 0.0155f) * (std::log(us) + 0.55f / us) - 183.14f;
      const float inv_c = 1.0f / (L + 6.50f);
      jrg[x] = 24.0f * (rn - gn) * inv_c;
      jby[x] = 16.0f * (0.5f * (rn + gn) - bn) * inv_c;
      ln[x] = L;
    }
  }

  const float* jl_buf = sc.j_raw.plane(0);
  const float* rg_buf = sc.j_raw.plane(1);
  const float* by_buf = sc.j_raw.plane(2);
  const size_t jst = sc.j_raw.stride();
  const float* ln_buf = sc.nits.data();

  // 4x4 coarse shot-cut grid (8x8 samples per cell -> bit-identical to GPU mode 0).
  for (int gy = 0; gy < 4; ++gy) {
    for (int gx = 0; gx < 4; ++gx) {
      float acc = 0.0f;
      for (int sy = 0; sy < 8; ++sy) {
        const int py = std::clamp(((gy * 8 + sy) * h) / 32, 0, h - 1);
        for (int sx = 0; sx < 8; ++sx) {
          const int px = std::clamp(((gx * 8 + sx) * w) / 32, 0, w - 1);
          acc += jl_buf[static_cast<size_t>(py) * jst + static_cast<size_t>(px)];
        }
      }
      out_shot_grid[static_cast<size_t>(gy * 4 + gx)] = acc / 64.0f;
    }
  }

  out_bounds = detect_bounds_jnd(jl_buf, jst, w, h, cfg, j_black);

  // Per-edge 32 px segment analysis (v = 0..13 inward from active crop edge).
  for (int e = 0; e < 4; ++e) {
    const int len = (e == 1 || e == 3) ? out_bounds.crop_w : out_bounds.crop_h;
    const int depth_avail = (e == 1 || e == 3) ? out_bounds.crop_h : out_bounds.crop_w;
    if (len < 8 || depth_avail < 16) continue;
    const int nsegs = std::min(out_max_segs, std::max(1, len / 32));
    for (int s = 0; s < nsegs; ++s) {
      const int u0 = s * 32;
      const int u1 = (s + 1 == nsegs) ? len : std::min(len, u0 + 32);
      const int cnt = std::max(1, u1 - u0);
      const float inv_cnt = 1.0f / static_cast<float>(cnt);

      float mL[14]{}, mRG[14]{}, mBY[14]{};
      float ref_nits_sum = 0.0f;
      for (int v = 0; v < 14; ++v) {
        float sL = 0.0f, sRG = 0.0f, sBY = 0.0f;
        for (int u = u0; u < u1; ++u) {
          int px = 0, py = 0;
          edge_coord(e, out_bounds, u, v, px, py);
          const size_t idx = static_cast<size_t>(py) * jst + static_cast<size_t>(px);
          sL += jl_buf[idx]; sRG += rg_buf[idx]; sBY += by_buf[idx];
          if (v == 4) ref_nits_sum += ln_buf[static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)];
        }
        mL[v] = sL * inv_cnt; mRG[v] = sRG * inv_cnt; mBY[v] = sBY * inv_cnt;
      }

      const int vc[4] = {6, 8, 10, 12};
      float cL[4], cC[4];
      for (int k = 0; k < 4; ++k) {
        const int v = vc[k];
        cL[k] = std::fabs(mL[v] - 0.5f * (mL[v - 1] + mL[v + 1]));
        cC[k] = std::hypot(mRG[v] - 0.5f * (mRG[v - 1] + mRG[v + 1]),
                           mBY[v] - 0.5f * (mBY[v - 1] + mBY[v + 1]));
      }
      constexpr float kEdgeCsfL[4] = {0.36f, 0.42f, 0.48f, 0.52f};
      constexpr float kEdgeCsfC[4] = {0.45f, 0.50f, 0.55f, 0.58f};

      DirtySegmentStats st{};
      st.ctrl_luma = med4(cL[0], cL[1], cL[2], cL[3]) * 0.42f * 1.35f;
      st.ctrl_chroma = med4(cC[0], cC[1], cC[2], cC[3]) * 0.50f * 1.35f;
      st.ref_jnd_l = mL[4] - j_black;
      st.ref_nits = ref_nits_sum * inv_cnt;

      // Symmetric OLS linear ramp fit over clean interior v = 4..12 (absorbs 8-bit ramp steps & steep gradients).
      auto fit_ols = [](const float* arr, float& mean_i, float& slope_i, float& rmse) noexcept {
        mean_i = (arr[4] + arr[5] + arr[6] + arr[7] + arr[8] + arr[9] + arr[10] + arr[11] + arr[12]) / 9.0f;
        slope_i = std::clamp((4.0f * (arr[4] - arr[12]) + 3.0f * (arr[5] - arr[11]) +
                              2.0f * (arr[6] - arr[10]) + (arr[7] - arr[9])) / 60.0f, -24.0f, 24.0f);
        float sq = 0.0f;
        for (int v = 4; v <= 12; ++v) {
          const float e = arr[v] - (mean_i + static_cast<float>(8 - v) * slope_i);
          sq += e * e;
        }
        rmse = std::sqrt(sq / 9.0f);
      };
      float mL_i = 0.0f, sL_i = 0.0f, rL_i = 0.0f;
      float mR_i = 0.0f, sR_i = 0.0f, rR_i = 0.0f;
      float mB_i = 0.0f, sB_i = 0.0f, rB_i = 0.0f;
      fit_ols(mL, mL_i, sL_i, rL_i);
      fit_ols(mRG, mR_i, sR_i, rR_i);
      fit_ols(mBY, mB_i, sB_i, rB_i);

      // Inward-to-outward adaptive clean anchor a (starts at v = 4).
      int a = 4;
      for (int d = 3; d >= 0; --d) {
        auto pred = [&](const float* arr) noexcept -> float {
          const float s1 = arr[a] - arr[a + 1];
          const float s2 = arr[a + 1] - arr[a + 2];
          const float s3 = arr[a + 2] - arr[a + 3];
          const float curv = s1 - s2;
          const float curv2 = s2 - s3;
          const float tol = 2.0f + 0.35f * std::fabs(s1);
          const float w_col = std::clamp(1.0f - std::max(std::fabs(curv), std::fabs(curv2)) / tol, 0.0f, 1.0f);
          const float step = static_cast<float>(a - d);
          const float acc = std::clamp(0.5f * (curv + curv2), -2.5f, 2.5f) * w_col;
          const float quad = (a - d == 1)
                                 ? (0.5f * std::clamp(curv, -2.5f, 2.5f) * w_col)
                                 : (0.5f * step * (step - 1.0f) * acc);
          return arr[a] + step * std::clamp(s1, -24.0f, 24.0f) * w_col + quad;
        };
        auto step_kink = [&](const float* arr, float res) noexcept -> float {
          if (a != d + 1) return res;
          const float step0 = arr[d] - arr[d + 1];
          const float step1 = arr[d + 1] - arr[d + 2];
          if (step0 * step1 > 0.0f && std::fabs(step0) <= 1.35f * std::fabs(step1) + 0.8f) {
            const float cap = std::max(0.0f, std::fabs(step0) - std::fabs(step1));
            if (std::fabs(res) > cap) return (res >= 0.0f) ? cap : -cap;
          }
          return res;
        };

        float dl_loc = mL[d] - pred(mL);
        if (rL_i < 1.35f + 0.22f * std::fabs(sL_i)) {
          const float dl_ols = mL[d] - (mL_i + static_cast<float>(8 - d) * sL_i);
          if (std::fabs(dl_ols) < std::fabs(dl_loc)) dl_loc = dl_ols;
        }
        const float dl_flat = mL[d] - mL[a];
        if (std::fabs(dl_flat) < std::fabs(dl_loc)) dl_loc = dl_flat;
        dl_loc = step_kink(mL, dl_loc);
        st.dl[d] = dl_loc * kEdgeCsfL[d];

        float dr_loc = mRG[d] - pred(mRG), db_loc = mBY[d] - pred(mBY);
        if (rR_i < 1.35f + 0.22f * std::fabs(sR_i) && rB_i < 1.35f + 0.22f * std::fabs(sB_i)) {
          const float dr_ols = mRG[d] - (mR_i + static_cast<float>(8 - d) * sR_i);
          const float db_ols = mBY[d] - (mB_i + static_cast<float>(8 - d) * sB_i);
          if (std::hypot(dr_ols, db_ols) < std::hypot(dr_loc, db_loc)) { dr_loc = dr_ols; db_loc = db_ols; }
        }
        const float dr_flat = mRG[d] - mRG[a];
        const float db_flat = mBY[d] - mBY[a];
        if (std::hypot(dr_flat, db_flat) < std::hypot(dr_loc, db_loc)) { dr_loc = dr_flat; db_loc = db_flat; }
        dr_loc = step_kink(mRG, dr_loc);
        db_loc = step_kink(mBY, db_loc);
        st.dc[d] = std::hypot(dr_loc, db_loc) * kEdgeCsfC[d];

        float vd = 0.0f, va = 0.0f, cov = 0.0f;
        int dead_cnt = 0;
        for (int u = u0; u < u1; ++u) {
          int x_d = 0, y_d = 0, x_a = 0, y_a = 0;
          edge_coord(e, out_bounds, u, d, x_d, y_d);
          edge_coord(e, out_bounds, u, a, x_a, y_a);
          const float jd = jl_buf[static_cast<size_t>(y_d) * jst + static_cast<size_t>(x_d)];
          const float ja = jl_buf[static_cast<size_t>(y_a) * jst + static_cast<size_t>(x_a)];
          const float dd = jd - mL[d];
          const float da = ja - mL[a];
          vd += dd * dd; va += da * da; cov += dd * da;
          if ((jd - j_black) < 3.0f && (ja - j_black) > 14.0f) ++dead_cnt;
        }
        const float sd = std::sqrt(vd * inv_cnt);
        const float sa = std::sqrt(va * inv_cnt);
        st.ac_ratio[d] = (sd < 0.08f) ? 0.0f : ((sa > 0.35f) ? std::min(4.0f, sd / sa) : 1.0f);
        st.ac_corr[d] = (sd > 0.25f && sa > 0.25f) ? std::clamp((cov * inv_cnt) / (sd * sa), -1.0f, 1.0f) : 0.0f;
        st.dead_frac[d] = static_cast<float>(dead_cnt) * inv_cnt;

        const bool is_clean = (std::fabs(st.dl[d]) < 0.72f + st.ctrl_luma) &&
                              (st.dc[d] < 0.72f + st.ctrl_chroma) &&
                              (st.dead_frac[d] < 0.20f);
        if (is_clean) a = d;
      }
      out_segs[static_cast<size_t>(e * out_max_segs + s)] = st;
    }
  }
}

}  // namespace fidelis::metrics
