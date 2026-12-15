#include "fidelis/metrics/grain_texture.hpp"

#include <algorithm>
#include <cmath>

namespace fidelis::metrics {

namespace {

constexpr int kTileSize = 32;

void extract_perceptual_and_linear_luma(const color::Image3F& rgb, PlaneF& perc, PlaneF& lin) {
  const int w = rgb.width(), h = rgb.height();
  perc.allocate(w, h);
  lin.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    const float* r = rgb.row(0, y);
    const float* g = rgb.row(1, y);
    const float* b = rgb.row(2, y);
    float* pl = perc.row(y);
    float* ll = lin.row(y);
    for (int x = 0; x < w; ++x) {
      float lv = std::max(0.0f, 0.2126f * r[x] + 0.7152f * g[x] + 0.0722f * b[x]);
      ll[x] = lv;
      pl[x] = std::cbrtf(lv + 1e-4f);
    }
  }
}

struct DogBands {
  PlaneF fine;
  PlaneF med;
  PlaneF coarse;
  PlaneF g2;
};

DogBands compute_dog_bands(const PlaneF& perc) {
  const int w = perc.width(), h = perc.height();
  PlaneF g1, g2, g4, tmp;
  g1.allocate(w, h);
  g2.allocate(w, h);
  g4.allocate(w, h);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), g1.data(), g1.stride(), tmp, 1.0f);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), g2.data(), g2.stride(), tmp, 2.2f);
  gaussian_blur_plane(perc.data(), w, h, perc.stride(), g4.data(), g4.stride(), tmp, 4.5f);

  DogBands b;
  b.fine.allocate(w, h);
  b.med.allocate(w, h);
  b.coarse.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    const float* p = perc.row(y);
    const float* r1 = g1.row(y);
    const float* r2 = g2.row(y);
    const float* r4 = g4.row(y);
    float* bf = b.fine.row(y);
    float* bm = b.med.row(y);
    float* bc = b.coarse.row(y);
    for (int x = 0; x < w; ++x) {
      bf[x] = p[x] - r1[x];
      bm[x] = r1[x] - r2[x];
      bc[x] = r2[x] - r4[x];
    }
  }
  b.g2 = std::move(g2);
  return b;
}

std::vector<uint8_t> compute_non_edge_mask(const PlaneF& g2) {
  const int w = g2.width(), h = g2.height();
  std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 1);
  for (int y = 1; y < h - 1; ++y) {
    const float* rm = g2.row(y - 1);
    const float* rc = g2.row(y);
    const float* rp = g2.row(y + 1);
    for (int x = 1; x < w - 1; ++x) {
      const float gx = -rm[x - 1] + rm[x + 1] - 2.0f * rc[x - 1] + 2.0f * rc[x + 1] - rp[x - 1] + rp[x + 1];
      const float gy = -rm[x - 1] - 2.0f * rm[x] - rm[x + 1] + rp[x - 1] + 2.0f * rp[x] + rp[x + 1];
      const float mag = std::sqrt(gx * gx + gy * gy);
      if (mag > 0.14f) mask[static_cast<size_t>(y) * w + x] = 0;
    }
  }
  return mask;
}

GrainRegime classify_regime(double sigma) noexcept {
  if (sigma < 0.0045) return GrainRegime::CleanDigital;
  if (sigma < 0.0115) return GrainRegime::FineGrain;
  if (sigma < 0.0220) return GrainRegime::MediumFilmGrain;
  return GrainRegime::Heavy35mmGrain;
}

}  // namespace

SourceGrainPrecompute precompute_grain_source(const color::Image3F& src_linear_rgb) {
  SourceGrainPrecompute pre;
  pre.width = src_linear_rgb.width();
  pre.height = src_linear_rgb.height();
  pre.tiles_x = std::max(1, (pre.width + kTileSize - 1) / kTileSize);
  pre.tiles_y = std::max(1, (pre.height + kTileSize - 1) / kTileSize);

  PlaneF perc, lin;
  extract_perceptual_and_linear_luma(src_linear_rgb, perc, lin);
  auto bands = compute_dog_bands(perc);
  pre.non_edge_mask = compute_non_edge_mask(bands.g2);

  pre.hf_combined.allocate(pre.width, pre.height);
  for (int y = 0; y < pre.height; ++y) {
    const float* bf = bands.fine.row(y);
    const float* bm = bands.med.row(y);
    float* dst = pre.hf_combined.row(y);
    for (int x = 0; x < pre.width; ++x) dst[x] = bf[x] + 0.75f * bm[x];
  }

  pre.tiles.resize(static_cast<size_t>(pre.tiles_x) * pre.tiles_y);
  double total_hf_sq = 0.0;
  int total_valid = 0;

  for (int ty = 0; ty < pre.tiles_y; ++ty) {
    const int y0 = ty * kTileSize;
    const int y1 = std::min(y0 + kTileSize, pre.height);
    for (int tx = 0; tx < pre.tiles_x; ++tx) {
      const int x0 = tx * kTileSize;
      const int x1 = std::min(x0 + kTileSize, pre.width);
      double sf = 0.0, sm = 0.0, sc = 0.0, sl = 0.0;
      int cnt = 0;
      for (int y = y0; y < y1; ++y) {
        const float* bf = bands.fine.row(y);
        const float* bm = bands.med.row(y);
        const float* bc = bands.coarse.row(y);
        const float* ll = lin.row(y);
        const uint8_t* mrow = pre.non_edge_mask.data() + static_cast<size_t>(y) * pre.width;
        for (int x = x0; x < x1; ++x) {
          if (!mrow[x]) continue;
          sf += static_cast<double>(bf[x]) * bf[x];
          sm += static_cast<double>(bm[x]) * bm[x];
          sc += static_cast<double>(bc[x]) * bc[x];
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
        ts.coarse_rms = std::sqrt(sc * inv);
        ts.mean_lin_luma = sl * inv;
        total_hf_sq += sf + sm;
        total_valid += cnt;
      }
    }
  }

  pre.source_grain_sigma = total_valid > 0 ? std::sqrt(total_hf_sq / total_valid) : 0.0;
  pre.regime = classify_regime(pre.source_grain_sigma);
  return pre;
}

GrainFrameResult evaluate_grain_texture(const SourceGrainPrecompute& src_pre,
                                        const color::Image3F& enc_linear_rgb,
                                        const PlaneF* prev_src_hf,
                                        const PlaneF* prev_enc_hf,
                                        PlaneF* out_enc_hf) {
  GrainFrameResult res;
  res.regime = src_pre.regime;
  res.source_grain_sigma = src_pre.source_grain_sigma;

  PlaneF perc, lin;
  extract_perceptual_and_linear_luma(enc_linear_rgb, perc, lin);
  auto bands = compute_dog_bands(perc);

  PlaneF local_enc_hf;
  PlaneF& enc_hf = out_enc_hf ? *out_enc_hf : local_enc_hf;
  enc_hf.allocate(src_pre.width, src_pre.height);
  for (int y = 0; y < src_pre.height; ++y) {
    const float* bf = bands.fine.row(y);
    const float* bm = bands.med.row(y);
    float* dst = enc_hf.row(y);
    for (int x = 0; x < src_pre.width; ++x) dst[x] = bf[x] + 0.75f * bm[x];
  }

  double src_f_sum = 0.0, enc_f_sum = 0.0;
  double src_m_sum = 0.0, enc_m_sum = 0.0;
  double src_c_sum = 0.0, enc_c_sum = 0.0;
  double sh_src_sum = 0.0, sh_enc_sum = 0.0;
  std::vector<double> tile_retentions;
  tile_retentions.reserve(src_pre.tiles.size());

  constexpr double kGrainFloor = 0.0025;
  for (int ty = 0; ty < src_pre.tiles_y; ++ty) {
    const int y0 = ty * kTileSize;
    const int y1 = std::min(y0 + kTileSize, src_pre.height);
    for (int tx = 0; tx < src_pre.tiles_x; ++tx) {
      const auto& st = src_pre.tiles[static_cast<size_t>(ty) * src_pre.tiles_x + tx];
      if (st.valid_pixels < 32) continue;
      const int x0 = tx * kTileSize;
      const int x1 = std::min(x0 + kTileSize, src_pre.width);
      double ef = 0.0, em = 0.0, ec = 0.0;
      for (int y = y0; y < y1; ++y) {
        const float* bf = bands.fine.row(y);
        const float* bm = bands.med.row(y);
        const float* bc = bands.coarse.row(y);
        const uint8_t* mrow = src_pre.non_edge_mask.data() + static_cast<size_t>(y) * src_pre.width;
        for (int x = x0; x < x1; ++x) {
          if (!mrow[x]) continue;
          ef += static_cast<double>(bf[x]) * bf[x];
          em += static_cast<double>(bm[x]) * bm[x];
          ec += static_cast<double>(bc[x]) * bc[x];
        }
      }
      const double inv = 1.0 / st.valid_pixels;
      const double e_f = std::sqrt(ef * inv);
      const double e_m = std::sqrt(em * inv);
      const double e_c = std::sqrt(ec * inv);

      src_f_sum += st.fine_rms; enc_f_sum += e_f;
      src_m_sum += st.med_rms;  enc_m_sum += e_m;
      src_c_sum += st.coarse_rms; enc_c_sum += e_c;

      const double s_comb = 0.55 * st.fine_rms + 0.45 * st.med_rms;
      const double e_comb = 0.55 * e_f + 0.45 * e_m;
      if (s_comb > kGrainFloor) {
        tile_retentions.push_back(e_comb / s_comb);
        if (st.mean_lin_luma < 0.08) {
          sh_src_sum += s_comb;
          sh_enc_sum += e_comb;
        }
      }
    }
  }

  auto safe_ratio = [](double num, double den) {
    return den > 1e-5 ? num / den : 1.0;
  };
  res.fine_retention = safe_ratio(enc_f_sum, src_f_sum);
  res.medium_retention = safe_ratio(enc_m_sum, src_m_sum);
  res.coarse_retention = safe_ratio(enc_c_sum, src_c_sum);
  res.shadow_grain_retention = safe_ratio(sh_enc_sum, sh_src_sum);

  if (!tile_retentions.empty()) {
    std::sort(tile_retentions.begin(), tile_retentions.end());
    size_t p5_idx = static_cast<size_t>(0.05 * static_cast<double>(tile_retentions.size() - 1));
    res.p5_tile_retention = tile_retentions[p5_idx];
  }

  // Temporal sticky/frozen grain detection across consecutive frames
  if (prev_src_hf && prev_enc_hf && prev_src_hf->width() == src_pre.width &&
      prev_src_hf->height() == src_pre.height && src_pre.source_grain_sigma > kGrainFloor) {
    double s_td = 0.0, e_td = 0.0;
    for (int y = 0; y < src_pre.height; ++y) {
      const float* sc = src_pre.hf_combined.row(y);
      const float* sp = prev_src_hf->row(y);
      const float* ec = enc_hf.row(y);
      const float* ep = prev_enc_hf->row(y);
      const uint8_t* mrow = src_pre.non_edge_mask.data() + static_cast<size_t>(y) * src_pre.width;
      for (int x = 0; x < src_pre.width; ++x) {
        if (!mrow[x]) continue;
        s_td += std::fabs(static_cast<double>(sc[x] - sp[x]));
        e_td += std::fabs(static_cast<double>(ec[x] - ep[x]));
      }
    }
    if (s_td > 1e-4) res.temporal_refresh_ratio = e_td / s_td;
  }

  // Anti-gaming oversharpening penalty (triggers when fine HF energy inflated > 1.07x source)
  if (res.fine_retention > 1.07) {
    res.oversharpen_penalty = std::min(35.0, (res.fine_retention - 1.07) * 55.0);
  }

  auto dev_pen = [](double r, double loss_w, double gain_w) {
    if (r < 1.0) return (1.0 - r) * loss_w;
    if (r > 1.03) return (r - 1.03) * gain_w;
    return 0.0;
  };
  double penalty = 0.0;
  if (src_pre.regime != GrainRegime::CleanDigital) {
    penalty += dev_pen(res.fine_retention, 32.0, 22.0);
    penalty += dev_pen(res.medium_retention, 38.0, 22.0);
    penalty += dev_pen(res.coarse_retention, 18.0, 14.0);
    penalty += dev_pen(res.shadow_grain_retention, 42.0, 14.0);
    if (res.p5_tile_retention < 0.90) penalty += (0.90 - res.p5_tile_retention) * 55.0;
    if (res.temporal_refresh_ratio < 0.85) penalty += (0.85 - res.temporal_refresh_ratio) * 45.0;
  } else {
    // On clean digital sources, mainly guard against oversharpening or spurious noise injection
    penalty += dev_pen(res.fine_retention, 12.0, 28.0);
    penalty += dev_pen(res.medium_retention, 15.0, 25.0);
  }
  penalty += res.oversharpen_penalty;
  res.grain_score = std::clamp(100.0 - penalty, 0.0, 100.0);
  return res;
}

}  // namespace fidelis::metrics
