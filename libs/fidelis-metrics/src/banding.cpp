#include "fidelis/metrics/banding.hpp"

#include <algorithm>
#include <cmath>

namespace fidelis::metrics {

namespace {

struct DirSpec {
  int ux, uy;
  int tx, ty;
  float px_step;
};

constexpr DirSpec kDirs[4] = {
    {1, 0, 0, 1, 4.0f},
    {0, 1, 1, 0, 4.0f},
    {1, 1, -1, 1, 5.6568542f},
    {-1, 1, 1, 1, 5.6568542f},
};

struct RibbonOut {
  float rf = 0.0f;
  float rj = 0.0f;
  float rg = 0.0f;
};

struct MarchOut {
  float sgn = 0.0f;
  float val = 0.0f;
};

inline const float* cell_at(const float* cells, size_t ch_stride, int cx_n, int c, int x, int y) noexcept {
  return cells + (static_cast<size_t>(c) * ch_stride + static_cast<size_t>(y) * static_cast<size_t>(cx_n) +
                  static_cast<size_t>(x)) * 4u;
}

inline RibbonOut eval_ribbon(const float* cells, size_t ch_stride, int cx_n, int cy_n,
                             int c, int x, int y, int txv, int tyv) noexcept {
  const float* c0 = cell_at(cells, ch_stride, cx_n, c, x, y);
  const float f0 = c0[0];
  if (f0 < 0.68f) return {};
  const float j0 = c0[1];
  float fsum = f0;
  float jsum = j0;
  float gsum = c0[2];
  int valid = 1;
  const int ks[4] = {-2, -1, 1, 2};
  for (int i = 0; i < 4; ++i) {
    const int rx = x + txv * ks[i];
    const int ry = y + tyv * ks[i];
    if (rx >= 0 && rx < cx_n && ry >= 0 && ry < cy_n) {
      const float* ck = cell_at(cells, ch_stride, cx_n, c, rx, ry);
      if (ck[0] >= 0.68f && std::fabs(ck[1] - j0) < 0.42f) {
        fsum += ck[0];
        jsum += ck[1];
        gsum += ck[2];
        ++valid;
      }
    }
  }
  if (valid < 4) return {};
  const float inv_v = 1.0f / static_cast<float>(valid);
  return {fsum * 0.20f, jsum * inv_v, gsum * inv_v};
}

inline MarchOut march_ribbon(const float* cells, size_t ch_stride, int cx_n, int cy_n,
                             int c, int x0, int y0, float rj0, float rg0,
                             int ux, int uy, int txv, int tyv, float pxs) noexcept {
  const float max_step = (c == 0) ? 20.0f : 10.0f;
  for (int d = 1; d <= 48; ++d) {
    const int nx = x0 + ux * d;
    const int ny = y0 + uy * d;
    if (nx < 0 || nx >= cx_n || ny < 0 || ny >= cy_n) break;
    const float* cn = cell_at(cells, ch_stride, cx_n, c, nx, ny);
    if (cn[3] > max_step || std::fabs(cn[1] - rj0) > max_step) break;
    if (c > 0 && cell_at(cells, ch_stride, cx_n, 0, nx, ny)[3] > 5.0f) break;
    const RibbonOut r = eval_ribbon(cells, ch_stride, cx_n, cy_n, c, nx, ny, txv, tyv);
    if (r.rf >= 0.55f) {
      const float dj = r.rj - rj0;
      const float adj = std::fabs(dj);
      if (adj < 0.55f) continue;
      const float exc = adj - 1.35f * (static_cast<float>(d) * pxs) * 0.5f * (rg0 + r.rg);
      if (exc <= 0.50f || adj > 19.0f) return {};
      return {(dj > 0.0f) ? 1.0f : -1.0f, r.rf * std::pow(exc, 0.78f)};
    }
  }
  return {};
}

inline float eval_cell_staircase(const float* cells, size_t ch_stride, int cx_n, int cy_n,
                                 int c, int cx, int cy) noexcept {
  if (cell_at(cells, ch_stride, cx_n, c, cx, cy)[0] < 0.68f) return 0.0f;
  float best = 0.0f;
  for (int di = 0; di < 4; ++di) {
    const auto& dir = kDirs[di];
    const RibbonOut r0 = eval_ribbon(cells, ch_stride, cx_n, cy_n, c, cx, cy, dir.tx, dir.ty);
    if (r0.rf < 0.55f) continue;
    const MarchOut mp = march_ribbon(cells, ch_stride, cx_n, cy_n, c, cx, cy, r0.rj, r0.rg,
                                     dir.ux, dir.uy, dir.tx, dir.ty, dir.px_step);
    if (mp.sgn == 0.0f) continue;
    const MarchOut mm = march_ribbon(cells, ch_stride, cx_n, cy_n, c, cx, cy, r0.rj, r0.rg,
                                     -dir.ux, -dir.uy, dir.tx, dir.ty, dir.px_step);
    if (mm.sgn * mp.sgn < 0.0f) {
      best = std::max(best, r0.rf * std::sqrt(mp.val * mm.val));
    }
  }
  return best;
}

}  // namespace

void compute_banding_tiles_cpu(const color::Image3F& linear_rgb,
                               const BandingConfig& cfg,
                               BandingScratch& sc,
                               std::vector<BandingTileStats>& out_tiles,
                               int& out_tiles_x,
                               int& out_tiles_y) {
  const int w = linear_rgb.width();
  const int h = linear_rgb.height();
  out_tiles_x = (w + 15) / 16;
  out_tiles_y = (h + 15) / 16;
  out_tiles.assign(static_cast<size_t>(out_tiles_x) * static_cast<size_t>(out_tiles_y), BandingTileStats{});
  const int cx_n = w / 4;
  const int cy_n = h / 4;
  if (w <= 0 || h <= 0 || cx_n < 3 || cy_n < 3) return;

  sc.j_raw.allocate(w, h);
  sc.l_nits.allocate(w, h);

  const bool is_hdr = (cfg.transfer == core::ColorTransfer::PQ_HDR10 ||
                       cfg.transfer == core::ColorTransfer::HLG);
  const float lw = std::max(cfg.peak_nits, 1.0f);
  const float lb = std::clamp(cfg.black_nits, 1e-4f, 0.2f * lw);
  const float rb = std::pow(lb / lw, 1.0f / 2.4f);
  const float b_off = rb / std::max(1.0f - rb, 1e-4f);
  const float inv_1b = 1.0f / (1.0f + b_off);
  auto to_sdr_nits = [&](float c) noexcept -> float {
    const float v = (c > 0.0f) ? std::pow(c, 1.0f / 2.4f) : 0.0f;
    return lw * std::pow((v + b_off) * inv_1b, 2.4f);
  };

  // Stage 1: True ITU-R BT.1886 Physical Luminance + Barten CSF Opponent JND
  for (int y = 0; y < h; ++y) {
    const float* rr = linear_rgb.row(0, y);
    const float* gr = linear_rgb.row(1, y);
    const float* br = linear_rgb.row(2, y);
    float* jl = sc.j_raw.row(0, y);
    float* jrg = sc.j_raw.row(1, y);
    float* jby = sc.j_raw.row(2, y);
    float* ln = sc.l_nits.row(y);
    for (int x = 0; x < w; ++x) {
      float rn, gn, bn;
      if (is_hdr) {
        rn = std::max(0.0f, rr[x]) * 100.0f + cfg.black_nits;
        gn = std::max(0.0f, gr[x]) * 100.0f + cfg.black_nits;
        bn = std::max(0.0f, br[x]) * 100.0f + cfg.black_nits;
      } else {
        rn = to_sdr_nits(rr[x]);
        gn = to_sdr_nits(gr[x]);
        bn = to_sdr_nits(br[x]);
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

  // Stage 2: 4x4 Cell Raw Baldness, Internal Slope & Non-Edge Roughness Grid
  const size_t ch_stride = static_cast<size_t>(cx_n) * static_cast<size_t>(cy_n);
  sc.cell_stats.resize(3u * ch_stride * 4u);
  sc.cell_rough.resize(ch_stride);

  const float* pL = sc.j_raw.plane(0);
  const float* planes[3] = {pL, sc.j_raw.plane(1), sc.j_raw.plane(2)};
  const size_t st = sc.j_raw.stride();
  const int max_x = std::max(1, w - 2);
  const int max_y = std::max(1, h - 2);

  for (int cy = 0; cy < cy_n; ++cy) {
    for (int cx = 0; cx < cx_n; ++cx) {
      const size_t cidx = static_cast<size_t>(cy) * static_cast<size_t>(cx_n) + static_cast<size_t>(cx);
      for (int c = 0; c < 3; ++c) {
        const float* pl = planes[c];
        int bald = 0;
        float sj = 0.0f, sg = 0.0f, sall = 0.0f, maxd = 0.0f, rough = 0.0f;
        for (int dy = 0; dy < 4; ++dy) {
          const int y = std::clamp(cy * 4 + dy, 1, max_y);
          const size_t r0 = static_cast<size_t>(y) * st;
          const size_t rm = static_cast<size_t>(y - 1) * st;
          const size_t rp = static_cast<size_t>(y + 1) * st;
          for (int dx = 0; dx < 4; ++dx) {
            const int x = std::clamp(cx * 4 + dx, 1, max_x);
            const float jc = pl[r0 + x];
            const float xp = pl[r0 + x + 1], xm = pl[r0 + x - 1];
            const float yp = pl[rp + x], ym = pl[rm + x];
            sall += jc;
            const float gx = 0.5f * std::fabs(xp - xm);
            const float gy = 0.5f * std::fabs(yp - ym);
            const float g = std::sqrt(gx * gx + gy * gy);
            const float md = std::max(std::max(std::fabs(xp - jc), std::fabs(xm - jc)),
                                      std::max(std::fabs(yp - jc), std::fabs(ym - jc)));
            if (md > maxd) maxd = md;
            bool is_bald = (md < 0.36f);
            if (c == 0) {
              rough += std::min(md, 4.0f);
            } else if (is_bald) {
              const float lc = pL[r0 + x];
              const float mdl = std::max(std::max(std::fabs(pL[r0 + x + 1] - lc), std::fabs(pL[r0 + x - 1] - lc)),
                                         std::max(std::fabs(pL[rp + x] - lc), std::fabs(pL[rm + x] - lc)));
              is_bald = (mdl < 1.20f);
            }
            if (is_bald) {
              ++bald;
              sj += jc;
              sg += g;
            }
          }
        }
        float* dst = sc.cell_stats.data() + (static_cast<size_t>(c) * ch_stride + cidx) * 4u;
        if (bald >= 11) {
          const float inv_b = 1.0f / static_cast<float>(bald);
          dst[0] = static_cast<float>(bald) * (1.0f / 16.0f);
          dst[1] = sj * inv_b;
          dst[2] = sg * inv_b;
        } else {
          dst[0] = 0.0f;
          dst[1] = sall * (1.0f / 16.0f);
          dst[2] = maxd;
        }
        dst[3] = maxd;
        if (c == 0) sc.cell_rough[cidx] = rough * (1.0f / 16.0f);
      }
    }
  }

  // Stage 3: 4-Direction 3-Ribbon (20x4 px) Edge-Blocked Bald-Staircase Macro-Tile Reduction
  const float* cells = sc.cell_stats.data();
  for (int mty = 0; mty < out_tiles_y; ++mty) {
    for (int mtx = 0; mtx < out_tiles_x; ++mtx) {
      float acc_l3 = 0.0f, acc_c3 = 0.0f, rough_acc = 0.0f, max_edge = 0.0f;
      int cell_cnt = 0;
      for (int sy = 0; sy < 4; ++sy) {
        const int cy = mty * 4 + sy;
        if (cy >= cy_n) continue;
        for (int sx = 0; sx < 4; ++sx) {
          const int cx = mtx * 4 + sx;
          if (cx >= cx_n) continue;
          const float bl = eval_cell_staircase(cells, ch_stride, cx_n, cy_n, 0, cx, cy);
          const float brg = eval_cell_staircase(cells, ch_stride, cx_n, cy_n, 1, cx, cy);
          const float bby = eval_cell_staircase(cells, ch_stride, cx_n, cy_n, 2, cx, cy);
          const float bc = std::sqrt(brg * brg + bby * bby);
          acc_l3 += bl * bl * bl;
          acc_c3 += bc * bc * bc;
          const size_t cidx = static_cast<size_t>(cy) * static_cast<size_t>(cx_n) + static_cast<size_t>(cx);
          rough_acc += sc.cell_rough[cidx];
          max_edge = std::max(max_edge, cells[cidx * 4u + 3u]);
          ++cell_cnt;
        }
      }

      float nits_sum = 0.0f, jndl_sum = 0.0f;
      int n0 = 0;
      const int px0 = mtx * 16, py0 = mty * 16;
      const int px1 = std::min(w, px0 + 16), py1 = std::min(h, py0 + 16);
      for (int py = py0; py < py1; ++py) {
        const float* nr = sc.l_nits.row(py);
        const float* jr = sc.j_raw.row(0, py);
        for (int px = px0; px < px1; ++px) {
          nits_sum += nr[px];
          jndl_sum += jr[px];
          ++n0;
        }
      }

      auto& tile = out_tiles[static_cast<size_t>(mty) * static_cast<size_t>(out_tiles_x) +
                             static_cast<size_t>(mtx)];
      const float inv_c = (cell_cnt > 0) ? (1.0f / static_cast<float>(cell_cnt)) : 0.0f;
      const float inv_n = (n0 > 0) ? (1.0f / static_cast<float>(n0)) : 0.0f;
      tile.v[0] = (cell_cnt > 0) ? (1.85f * std::cbrt(acc_l3 * inv_c)) : 0.0f;
      tile.v[1] = (cell_cnt > 0) ? (1.85f * std::cbrt(acc_c3 * inv_c)) : 0.0f;
      tile.v[2] = rough_acc * inv_c;
      tile.v[3] = nits_sum * inv_n;
      tile.v[4] = jndl_sum * inv_n;
      tile.v[5] = max_edge;
      tile.v[6] = 0.0f;
      tile.v[7] = 0.0f;
    }
  }
}

BandingFrameResult evaluate_banding_cpu(
    const color::Image3F& linear_rgb,
    const BandingConfig& cfg,
    BandingScratch& scratch,
    BandingTemporalState* temp_state,
    int frame_stride) {
  std::vector<BandingTileStats> tiles;
  int tx = 0, ty = 0;
  compute_banding_tiles_cpu(linear_rgb, cfg, scratch, tiles, tx, ty);
  return reduce_banding_tiles(tiles.data(), nullptr, tx, ty, frame_stride, temp_state, nullptr);
}

BandingFrameResult evaluate_banding_pair_cpu(
    const color::Image3F& src_linear_rgb,
    const color::Image3F& enc_linear_rgb,
    const BandingConfig& cfg,
    BandingScratch& src_scratch,
    BandingScratch& enc_scratch,
    BandingTemporalState* src_temp_state,
    BandingTemporalState* enc_temp_state,
    int frame_stride) {
  std::vector<BandingTileStats> stiles, etiles;
  int stx = 0, sty = 0, etx = 0, ety = 0;
  compute_banding_tiles_cpu(src_linear_rgb, cfg, src_scratch, stiles, stx, sty);
  compute_banding_tiles_cpu(enc_linear_rgb, cfg, enc_scratch, etiles, etx, ety);
  const BandingTileStats* ref_ptr = (stx == etx && sty == ety) ? stiles.data() : nullptr;
  return reduce_banding_tiles(etiles.data(), ref_ptr, etx, ety, frame_stride,
                              enc_temp_state, src_temp_state);
}

}  // namespace fidelis::metrics
