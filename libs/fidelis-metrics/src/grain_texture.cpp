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

inline double hsum256_ps(__m256 v) noexcept {
  const __m128 lo = _mm256_castps256_ps128(v);
  const __m128 hi = _mm256_extractf128_ps(v, 1);
  const __m128 s = _mm_add_ps(lo, hi);
  const __m128 s2 = _mm_add_ps(s, _mm_movehdup_ps(s));
  return static_cast<double>(_mm_cvtss_f32(_mm_add_ss(s2, _mm_movehl_ps(s2, s2))));
}

void fill_non_edge_mask(const PlaneF& g2, std::vector<uint8_t>& mask) {
  const int w = g2.width(), h = g2.height();
  mask.assign(static_cast<size_t>(w) * h, 1);
  const __m256 vtwo = _mm256_set1_ps(2.0f);
  const __m256 vthr = _mm256_set1_ps(0.0196f);  // 0.14^2 = 0.0196 (avoids sqrt)
  for (int y = 1; y < h - 1; ++y) {
    const float *rm = g2.row(y - 1), *rc = g2.row(y), *rp = g2.row(y + 1);
    uint8_t* mrow = mask.data() + static_cast<size_t>(y) * w;
    int x = 1;
    for (; x + 8 <= w - 1; x += 8) {
      const __m256 rm_l = _mm256_loadu_ps(rm + x - 1), rm_c = _mm256_loadu_ps(rm + x), rm_r = _mm256_loadu_ps(rm + x + 1);
      const __m256 rc_l = _mm256_loadu_ps(rc + x - 1), rc_r = _mm256_loadu_ps(rc + x + 1);
      const __m256 rp_l = _mm256_loadu_ps(rp + x - 1), rp_c = _mm256_loadu_ps(rp + x), rp_r = _mm256_loadu_ps(rp + x + 1);
      const __m256 gx = _mm256_add_ps(_mm256_sub_ps(rm_r, rm_l),
          _mm256_fmadd_ps(vtwo, _mm256_sub_ps(rc_r, rc_l), _mm256_sub_ps(rp_r, rp_l)));
      const __m256 gy = _mm256_add_ps(_mm256_sub_ps(rp_l, rm_l),
          _mm256_fmadd_ps(vtwo, _mm256_sub_ps(rp_c, rm_c), _mm256_sub_ps(rp_r, rm_r)));
      const __m256 mag2 = _mm256_fmadd_ps(gx, gx, _mm256_mul_ps(gy, gy));
      const __m256 cmp = _mm256_cmp_ps(mag2, vthr, _CMP_NGT_UQ);
      const __m256i m32 = _mm256_srli_epi32(_mm256_castps_si256(cmp), 31);
      const __m128i p16 = _mm_packs_epi32(_mm256_castsi256_si128(m32), _mm256_extracti128_si256(m32, 1));
      const __m128i p8 = _mm_packus_epi16(p16, p16);
      _mm_storel_epi64(reinterpret_cast<__m128i*>(mrow + x), p8);
    }
    for (; x < w - 1; ++x) {
      const float gx = -rm[x - 1] + rm[x + 1] - 2.0f * rc[x - 1] + 2.0f * rc[x + 1] - rp[x - 1] + rp[x + 1];
      const float gy = -rm[x - 1] - 2.0f * rm[x] - rm[x + 1] + rp[x - 1] + 2.0f * rp[x] + rp[x + 1];
      if (gx * gx + gy * gy > 0.0196f) mrow[x] = 0;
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
      __m256 vf = _mm256_setzero_ps(), vm_s = _mm256_setzero_ps(), vc = _mm256_setzero_ps();
      __m256 vl = _mm256_setzero_ps(), vcnt = _mm256_setzero_ps();
      double sf = 0.0, sm = 0.0, sc_v = 0.0, sl = 0.0;
      int cnt = 0;
      for (int y = y0; y < y1; ++y) {
        const float *bf = sc.fine.row(y), *bm = sc.med.row(y), *bc = sc.coarse.row(y), *ll = sc.lin.row(y);
        const uint8_t* mrow = pre.non_edge_mask.data() + static_cast<size_t>(y) * pre.width;
        int x = x0;
        for (; x + 8 <= x1; x += 8) {
          const __m256 mask = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
              _mm_loadl_epi64(reinterpret_cast<const __m128i*>(mrow + x))));
          const __m256 bfv = _mm256_load_ps(bf + x), bmv = _mm256_load_ps(bm + x), bcv = _mm256_load_ps(bc + x);
          vf = _mm256_fmadd_ps(_mm256_mul_ps(bfv, bfv), mask, vf);
          vm_s = _mm256_fmadd_ps(_mm256_mul_ps(bmv, bmv), mask, vm_s);
          vc = _mm256_fmadd_ps(_mm256_mul_ps(bcv, bcv), mask, vc);
          vl = _mm256_fmadd_ps(_mm256_load_ps(ll + x), mask, vl);
          vcnt = _mm256_add_ps(vcnt, mask);
        }
        for (; x < x1; ++x) {
          if (!mrow[x]) continue;
          sf += static_cast<double>(bf[x]) * bf[x];
          sm += static_cast<double>(bm[x]) * bm[x];
          sc_v += static_cast<double>(bc[x]) * bc[x];
          sl += static_cast<double>(ll[x]);
          ++cnt;
        }
      }
      sf += hsum256_ps(vf);
      sm += hsum256_ps(vm_s);
      sc_v += hsum256_ps(vc);
      sl += hsum256_ps(vl);
      cnt += static_cast<int>(std::lround(hsum256_ps(vcnt)));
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
  const __m256 vsign = _mm256_set1_ps(-0.0f);
  double s_td = 0.0, e_td = 0.0;
  for (int y = 0; y < h; ++y) {
    const float *sc = cur_src_hf.row(y), *sp = prev_src_hf.row(y);
    const float *ec = cur_enc_hf.row(y), *ep = prev_enc_hf.row(y);
    const uint8_t* mrow = non_edge_mask.data() + static_cast<size_t>(y) * w;
    __m256 vs = _mm256_setzero_ps(), ve = _mm256_setzero_ps();
    int x = 0;
    for (; x + 8 <= w; x += 8) {
      const __m256 mask = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
          _mm_loadl_epi64(reinterpret_cast<const __m128i*>(mrow + x))));
      const __m256 ds = _mm256_andnot_ps(vsign, _mm256_sub_ps(_mm256_load_ps(sc + x), _mm256_load_ps(sp + x)));
      const __m256 de = _mm256_andnot_ps(vsign, _mm256_sub_ps(_mm256_load_ps(ec + x), _mm256_load_ps(ep + x)));
      vs = _mm256_fmadd_ps(ds, mask, vs);
      ve = _mm256_fmadd_ps(de, mask, ve);
    }
    s_td += hsum256_ps(vs);
    e_td += hsum256_ps(ve);
    for (; x < w; ++x) {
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
    if (r > 1.02) return (r - 1.02) * gain_w;
    return 0.0;
  };
  double penalty = 0.0;
  if (res.regime != GrainRegime::CleanDigital) {
    penalty += dev_pen(res.fine_retention, 36.0, 24.0);
    penalty += dev_pen(res.medium_retention, 42.0, 24.0);
    penalty += dev_pen(res.coarse_retention, 20.0, 15.0);
    penalty += dev_pen(res.shadow_grain_retention, 48.0, 16.0);
    if (res.p5_tile_retention < 0.98) {
      const double mild = std::min(0.98 - res.p5_tile_retention, 0.08) * 18.0;
      const double deep = std::max(0.0, 0.90 - res.p5_tile_retention) * 55.0;
      penalty += mild + deep;
    }
    if (res.temporal_refresh_ratio < 0.96) {
      const double mild = std::min(0.96 - res.temporal_refresh_ratio, 0.11) * 15.0;
      const double deep = std::max(0.0, 0.85 - res.temporal_refresh_ratio) * 45.0;
      penalty += mild + deep;
    }
  } else {
    penalty += dev_pen(res.fine_retention, 14.0, 30.0);
    penalty += dev_pen(res.medium_retention, 18.0, 26.0);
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
      __m256 vf = _mm256_setzero_ps(), vm_s = _mm256_setzero_ps(), vc = _mm256_setzero_ps();
      double ef = 0.0, em = 0.0, ec = 0.0;
      for (int y = y0; y < y1; ++y) {
        const float *bf = sc.fine.row(y), *bm = sc.med.row(y), *bc = sc.coarse.row(y);
        const uint8_t* mrow = src_pre.non_edge_mask.data() + static_cast<size_t>(y) * src_pre.width;
        int x = x0;
        for (; x + 8 <= x1; x += 8) {
          const __m256 mask = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
              _mm_loadl_epi64(reinterpret_cast<const __m128i*>(mrow + x))));
          const __m256 bfv = _mm256_load_ps(bf + x), bmv = _mm256_load_ps(bm + x), bcv = _mm256_load_ps(bc + x);
          vf = _mm256_fmadd_ps(_mm256_mul_ps(bfv, bfv), mask, vf);
          vm_s = _mm256_fmadd_ps(_mm256_mul_ps(bmv, bmv), mask, vm_s);
          vc = _mm256_fmadd_ps(_mm256_mul_ps(bcv, bcv), mask, vc);
        }
        for (; x < x1; ++x) {
          if (!mrow[x]) continue;
          ef += static_cast<double>(bf[x]) * bf[x];
          em += static_cast<double>(bm[x]) * bm[x];
          ec += static_cast<double>(bc[x]) * bc[x];
        }
      }
      ef += hsum256_ps(vf);
      em += hsum256_ps(vm_s);
      ec += hsum256_ps(vc);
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
