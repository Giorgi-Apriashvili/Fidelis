#include "fidelis/metrics/grain_texture.hpp"

#include <algorithm>
#include <cmath>
#include <immintrin.h>

namespace fidelis::metrics {

namespace {

constexpr int kTileSize = 32;
constexpr double kGrainFloor = 0.0025;

void extract_perceptual_and_linear_luma(const color::Image3F& rgb, PlaneF& perc, PlaneF& lin) {
  const int w = rgb.width(), h = rgb.height();
  perc.allocate(w, h);
  lin.allocate(w, h);
  const __m256 vr = _mm256_set1_ps(0.2126f), vg = _mm256_set1_ps(0.7152f), vb = _mm256_set1_ps(0.0722f);
  const __m256 vzero = _mm256_setzero_ps(), veps = _mm256_set1_ps(1e-4f);
  for (int y = 0; y < h; ++y) {
    const float* r = rgb.row(0, y);
    const float* g = rgb.row(1, y);
    const float* b = rgb.row(2, y);
    float* pl = perc.row(y);
    float* ll = lin.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 lv = _mm256_max_ps(vzero, _mm256_fmadd_ps(vr, _mm256_load_ps(r + x),
          _mm256_fmadd_ps(vg, _mm256_load_ps(g + x), _mm256_mul_ps(vb, _mm256_load_ps(b + x)))));
      _mm256_store_ps(ll + x, lv);
      _mm256_store_ps(pl + x, color::fast_cbrt_ps(_mm256_add_ps(lv, veps)));
    }
    for (; x < w; ++x) {
      float lv = std::max(0.0f, 0.2126f * r[x] + 0.7152f * g[x] + 0.0722f * b[x]);
      ll[x] = lv;
      pl[x] = std::cbrtf(lv + 1e-4f);
    }
  }
}

void compute_dog_bands(const PlaneF& perc, GrainScratch& sc) {
  const int w = perc.width(), h = perc.height();
  sc.g1.allocate(w, h); sc.g2.allocate(w, h); sc.g4.allocate(w, h);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), sc.g1.data(), sc.g1.stride(), sc.tmp, 1.0f);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), sc.g2.data(), sc.g2.stride(), sc.tmp, 2.2f);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), sc.g4.data(), sc.g4.stride(), sc.tmp, 4.5f);

  sc.fine.allocate(w, h); sc.med.allocate(w, h); sc.coarse.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    const float *p = perc.row(y), *r1 = sc.g1.row(y), *r2 = sc.g2.row(y), *r4 = sc.g4.row(y);
    float *bf = sc.fine.row(y), *bm = sc.med.row(y), *bc = sc.coarse.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 vp = _mm256_load_ps(p + x), v1 = _mm256_load_ps(r1 + x);
      const __m256 v2 = _mm256_load_ps(r2 + x), v4 = _mm256_load_ps(r4 + x);
      _mm256_store_ps(bf + x, _mm256_sub_ps(vp, v1));
      _mm256_store_ps(bm + x, _mm256_sub_ps(v1, v2));
      _mm256_store_ps(bc + x, _mm256_sub_ps(v2, v4));
    }
    for (; x < w; ++x) {
      bf[x] = p[x] - r1[x]; bm[x] = r1[x] - r2[x]; bc[x] = r2[x] - r4[x];
    }
  }
}

void fill_non_edge_mask(const PlaneF& g2, std::vector<uint8_t>& mask) {
  const int w = g2.width(), h = g2.height();
  mask.assign(static_cast<size_t>(w) * h, 1);
  for (int y = 1; y < h - 1; ++y) {
    const float *rm = g2.row(y - 1), *rc = g2.row(y), *rp = g2.row(y + 1);
    uint8_t* mrow = mask.data() + static_cast<size_t>(y) * w;
    for (int x = 1; x < w - 1; ++x) {
      const float gx = -rm[x - 1] + rm[x + 1] - 2.0f * rc[x - 1] + 2.0f * rc[x + 1] - rp[x - 1] + rp[x + 1];
      const float gy = -rm[x - 1] - 2.0f * rm[x] - rm[x + 1] + rp[x - 1] + 2.0f * rp[x] + rp[x + 1];
      if (gx * gx + gy * gy > 0.0196f) mrow[x] = 0;  // 0.14^2 = 0.0196 (avoids sqrt)
    }
  }
}

void build_hf_combined(const PlaneF& fine, const PlaneF& med, PlaneF& dst) {
  const int w = fine.width(), h = fine.height();
  dst.allocate(w, h);
  const __m256 v075 = _mm256_set1_ps(0.75f);
  for (int y = 0; y < h; ++y) {
    const float *bf = fine.row(y), *bm = med.row(y);
    float* out = dst.row(y);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      _mm256_store_ps(out + x, _mm256_fmadd_ps(v075, _mm256_load_ps(bm + x), _mm256_load_ps(bf + x)));
    }
    for (; x < w; ++x) out[x] = bf[x] + 0.75f * bm[x];
  }
}

GrainRegime classify_regime(double sigma) noexcept {
  if (sigma < 0.0045) return GrainRegime::CleanDigital;
  if (sigma < 0.0115) return GrainRegime::FineGrain;
  if (sigma < 0.0220) return GrainRegime::MediumFilmGrain;
  return GrainRegime::Heavy35mmGrain;
}

}  // namespace

void precompute_grain_source(const color::Image3F& src_linear_rgb,
                             SourceGrainPrecompute& pre,
                             GrainScratch& sc) {
  pre.width = src_linear_rgb.width();
  pre.height = src_linear_rgb.height();
  pre.tiles_x = std::max(1, (pre.width + kTileSize - 1) / kTileSize);
  pre.tiles_y = std::max(1, (pre.height + kTileSize - 1) / kTileSize);

  extract_perceptual_and_linear_luma(src_linear_rgb, sc.perc, sc.lin);
  compute_dog_bands(sc.perc, sc);
  fill_non_edge_mask(sc.g2, pre.non_edge_mask);
  build_hf_combined(sc.fine, sc.med, pre.hf_combined);

  pre.tiles.resize(static_cast<size_t>(pre.tiles_x) * pre.tiles_y);
  double total_hf_sq = 0.0;
  int total_valid = 0;

  for (int ty = 0; ty < pre.tiles_y; ++ty) {
    const int y0 = ty * kTileSize, y1 = std::min(y0 + kTileSize, pre.height);
    for (int tx = 0; tx < pre.tiles_x; ++tx) {
      const int x0 = tx * kTileSize, x1 = std::min(x0 + kTileSize, pre.width);
      double sf = 0.0, sm = 0.0, sc_v = 0.0, sl = 0.0;
      int cnt = 0;
      for (int y = y0; y < y1; ++y) {
        const float *bf = sc.fine.row(y), *bm = sc.med.row(y), *bc = sc.coarse.row(y), *ll = sc.lin.row(y);
        const uint8_t* mrow = pre.non_edge_mask.data() + static_cast<size_t>(y) * pre.width;
        for (int x = x0; x < x1; ++x) {
          if (!mrow[x]) continue;
          sf += static_cast<double>(bf[x]) * bf[x];
          sm += static_cast<double>(bm[x]) * bm[x];
          sc_v += static_cast<double>(bc[x]) * bc[x];
          sl += static_cast<double>(ll[x]);
          ++cnt;
        }
      }
      auto& ts = pre.tiles[static_cast<size_t>(ty) * pre.tiles_x + tx];
      ts.valid_pixels = cnt;
      if (cnt > 0) {
        const double inv = 1.0 / cnt;
        ts.fine_rms = std::sqrt(sf * inv);
        ts.med_rms = std::sqrt(sm * inv);
        ts.coarse_rms = std::sqrt(sc_v * inv);
        ts.mean_lin_luma = sl * inv;
        total_hf_sq += sf + sm;
        total_valid += cnt;
      } else {
        ts.fine_rms = ts.med_rms = ts.coarse_rms = ts.mean_lin_luma = 0.0;
      }
    }
  }
  pre.source_grain_sigma = total_valid > 0 ? std::sqrt(total_hf_sq / total_valid) : 0.0;
  pre.regime = classify_regime(pre.source_grain_sigma);
}

SourceGrainPrecompute precompute_grain_source(const color::Image3F& src_linear_rgb) {
  SourceGrainPrecompute pre;
  GrainScratch sc;
  precompute_grain_source(src_linear_rgb, pre, sc);
  return pre;
}

double compute_temporal_grain_refresh(
    const PlaneF& cur_src_hf, const PlaneF& prev_src_hf,
    const PlaneF& cur_enc_hf, const PlaneF& prev_enc_hf,
    const std::vector<uint8_t>& non_edge_mask, double source_grain_sigma) {
  if (source_grain_sigma <= kGrainFloor || prev_src_hf.width() != cur_src_hf.width() ||
      prev_src_hf.height() != cur_src_hf.height()) {
    return 1.0;
  }
  const int w = cur_src_hf.width(), h = cur_src_hf.height();
  double s_td = 0.0, e_td = 0.0;
  for (int y = 0; y < h; ++y) {
    const float *sc = cur_src_hf.row(y), *sp = prev_src_hf.row(y);
    const float *ec = cur_enc_hf.row(y), *ep = prev_enc_hf.row(y);
    const uint8_t* mrow = non_edge_mask.data() + static_cast<size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      if (!mrow[x]) continue;
      s_td += std::fabs(static_cast<double>(sc[x] - sp[x]));
      e_td += std::fabs(static_cast<double>(ec[x] - ep[x]));
    }
  }
  return s_td > 1e-4 ? e_td / s_td : 1.0;
}

void recompute_grain_score(GrainFrameResult& res) noexcept {
  res.oversharpen_penalty = (res.fine_retention > 1.07)
                                ? std::min(35.0, (res.fine_retention - 1.07) * 55.0)
                                : 0.0;
  auto dev_pen = [](double r, double loss_w, double gain_w) {
    if (r < 1.0) return (1.0 - r) * loss_w;
    if (r > 1.03) return (r - 1.03) * gain_w;
    return 0.0;
  };
  double penalty = 0.0;
  if (res.regime != GrainRegime::CleanDigital) {
    penalty += dev_pen(res.fine_retention, 32.0, 22.0);
    penalty += dev_pen(res.medium_retention, 38.0, 22.0);
    penalty += dev_pen(res.coarse_retention, 18.0, 14.0);
    penalty += dev_pen(res.shadow_grain_retention, 42.0, 14.0);
    if (res.p5_tile_retention < 0.90) penalty += (0.90 - res.p5_tile_retention) * 55.0;
    if (res.temporal_refresh_ratio < 0.85) penalty += (0.85 - res.temporal_refresh_ratio) * 45.0;
  } else {
    penalty += dev_pen(res.fine_retention, 12.0, 28.0);
    penalty += dev_pen(res.medium_retention, 15.0, 25.0);
  }
  penalty += res.oversharpen_penalty;
  res.grain_score = std::clamp(100.0 - penalty, 0.0, 100.0);
}

GrainFrameResult evaluate_grain_texture(const SourceGrainPrecompute& src_pre,
                                        const color::Image3F& enc_linear_rgb,
                                        const PlaneF* prev_src_hf,
                                        const PlaneF* prev_enc_hf,
                                        PlaneF* out_enc_hf,
                                        GrainScratch& sc) {
  GrainFrameResult res;
  res.regime = src_pre.regime;
  res.source_grain_sigma = src_pre.source_grain_sigma;

  extract_perceptual_and_linear_luma(enc_linear_rgb, sc.perc, sc.lin);
  compute_dog_bands(sc.perc, sc);

  PlaneF local_enc_hf;
  PlaneF& enc_hf = out_enc_hf ? *out_enc_hf : local_enc_hf;
  build_hf_combined(sc.fine, sc.med, enc_hf);

  double src_f_sum = 0.0, enc_f_sum = 0.0, src_m_sum = 0.0, enc_m_sum = 0.0;
  double src_c_sum = 0.0, enc_c_sum = 0.0, sh_src_sum = 0.0, sh_enc_sum = 0.0;
  sc.tile_retentions.clear();
  sc.tile_retentions.reserve(src_pre.tiles.size());

  for (int ty = 0; ty < src_pre.tiles_y; ++ty) {
    const int y0 = ty * kTileSize, y1 = std::min(y0 + kTileSize, src_pre.height);
    for (int tx = 0; tx < src_pre.tiles_x; ++tx) {
      const auto& st = src_pre.tiles[static_cast<size_t>(ty) * src_pre.tiles_x + tx];
      if (st.valid_pixels < 32) continue;
      const int x0 = tx * kTileSize, x1 = std::min(x0 + kTileSize, src_pre.width);
      double ef = 0.0, em = 0.0, ec = 0.0;
      for (int y = y0; y < y1; ++y) {
        const float *bf = sc.fine.row(y), *bm = sc.med.row(y), *bc = sc.coarse.row(y);
        const uint8_t* mrow = src_pre.non_edge_mask.data() + static_cast<size_t>(y) * src_pre.width;
        for (int x = x0; x < x1; ++x) {
          if (!mrow[x]) continue;
          ef += static_cast<double>(bf[x]) * bf[x];
          em += static_cast<double>(bm[x]) * bm[x];
          ec += static_cast<double>(bc[x]) * bc[x];
        }
      }
      const double inv = 1.0 / st.valid_pixels;
      const double e_f = std::sqrt(ef * inv), e_m = std::sqrt(em * inv), e_c = std::sqrt(ec * inv);
      src_f_sum += st.fine_rms; enc_f_sum += e_f;
      src_m_sum += st.med_rms;  enc_m_sum += e_m;
      src_c_sum += st.coarse_rms; enc_c_sum += e_c;
      const double s_comb = 0.55 * st.fine_rms + 0.45 * st.med_rms;
      const double e_comb = 0.55 * e_f + 0.45 * e_m;
      if (s_comb > kGrainFloor) {
        sc.tile_retentions.push_back(e_comb / s_comb);
        if (st.mean_lin_luma < 0.08) { sh_src_sum += s_comb; sh_enc_sum += e_comb; }
      }
    }
  }

  auto safe_ratio = [](double num, double den) { return den > 1e-5 ? num / den : 1.0; };
  res.fine_retention = safe_ratio(enc_f_sum, src_f_sum);
  res.medium_retention = safe_ratio(enc_m_sum, src_m_sum);
  res.coarse_retention = safe_ratio(enc_c_sum, src_c_sum);
  res.shadow_grain_retention = safe_ratio(sh_enc_sum, sh_src_sum);
  if (!sc.tile_retentions.empty()) {
    std::sort(sc.tile_retentions.begin(), sc.tile_retentions.end());
    size_t p5_idx = static_cast<size_t>(0.05 * static_cast<double>(sc.tile_retentions.size() - 1));
    res.p5_tile_retention = sc.tile_retentions[p5_idx];
  }
  if (prev_src_hf && prev_enc_hf) {
    res.temporal_refresh_ratio = compute_temporal_grain_refresh(
        src_pre.hf_combined, *prev_src_hf, enc_hf, *prev_enc_hf,
        src_pre.non_edge_mask, src_pre.source_grain_sigma);
  }
  recompute_grain_score(res);
  return res;
}

GrainFrameResult evaluate_grain_texture(const SourceGrainPrecompute& src_pre,
                                        const color::Image3F& enc_linear_rgb,
                                        const PlaneF* prev_src_hf,
                                        const PlaneF* prev_enc_hf,
                                        PlaneF* out_enc_hf) {
  GrainScratch sc;
  return evaluate_grain_texture(src_pre, enc_linear_rgb, prev_src_hf, prev_enc_hf, out_enc_hf, sc);
}

}  // namespace fidelis::metrics
