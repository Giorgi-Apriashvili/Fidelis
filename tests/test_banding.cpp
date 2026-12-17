#include "fidelis/metrics/banding.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace fidelis;

namespace {

color::Image3F make_smooth_ramp(int w, int h, float lo, float hi) {
  color::Image3F img;
  img.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const float t = static_cast<float>(x) / static_cast<float>(w - 1);
      const float v = lo + t * (hi - lo);
      img.row(0, y)[x] = v;
      img.row(1, y)[x] = v;
      img.row(2, y)[x] = v;
    }
  }
  return img;
}

color::Image3F make_staircase_ramp(int w, int h, float lo, float hi, int steps, float dither_amp = 0.0f, uint32_t seed = 42u) {
  color::Image3F img;
  img.allocate(w, h);
  uint32_t st = seed;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const float t = static_cast<float>(x) / static_cast<float>(w - 1);
      const float q = std::floor(t * static_cast<float>(steps) + 0.5f) / static_cast<float>(steps);
      float v = lo + q * (hi - lo);
      if (dither_amp > 0.0f) {
        st = st * 1664525u + 1013904223u;
        const float n = (static_cast<float>(st >> 8) / static_cast<float>(1u << 24)) * 2.0f - 1.0f;
        v = std::clamp(v + n * dither_amp, 0.0f, 1.0f);
      }
      img.row(0, y)[x] = v;
      img.row(1, y)[x] = v;
      img.row(2, y)[x] = v;
    }
  }
  return img;
}

color::Image3F make_chroma_staircase(int w, int h, int steps) {
  color::Image3F img;
  img.allocate(w, h);
  // Constant linear luma L ~= 0.20 (20 nits) while R-G / B-Y shift in quantized steps
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const float t = static_cast<float>(x) / static_cast<float>(w - 1);
      const float q = std::floor(t * static_cast<float>(steps)) / static_cast<float>(steps);
      const float shift = (q - 0.5f) * 0.24f;
      // Preserve 0.2126*R + 0.7152*G + 0.0722*B = 0.20
      const float r = std::clamp(0.20f + shift, 0.01f, 0.95f);
      const float b = std::clamp(0.20f - shift * 0.8f, 0.01f, 0.95f);
      const float g = std::clamp((0.20f - 0.2126f * r - 0.0722f * b) / 0.7152f, 0.01f, 0.95f);
      img.row(0, y)[x] = r;
      img.row(1, y)[x] = g;
      img.row(2, y)[x] = b;
    }
  }
  return img;
}

color::Image3F make_sharp_geometric_boxes(int w, int h) {
  color::Image3F img;
  img.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      // High-contrast anime/UI blocks: > 60 JND edges on flat background
      const bool box = (x >= 40 && x < 120 && y >= 24 && y < 104) ||
                       (x >= 150 && x < 220 && y >= 32 && y < 96);
      const float v = box ? 0.82f : 0.04f;
      img.row(0, y)[x] = v;
      img.row(1, y)[x] = v;
      img.row(2, y)[x] = v;
    }
  }
  return img;
}

}  // namespace

FIDELIS_TEST(smooth_gradient_zero_false_positives) {
  metrics::BandingConfig cfg;
  metrics::BandingScratch sc;
  auto smooth_mid = make_smooth_ramp(256, 128, 0.06f, 0.45f);
  auto smooth_dark = make_smooth_ramp(256, 128, 0.005f, 0.05f);
  auto r_mid = metrics::evaluate_banding_cpu(smooth_mid, cfg, sc);
  auto r_dark = metrics::evaluate_banding_cpu(smooth_dark, cfg, sc);
  REQUIRE(r_mid.severity_jnd < 0.25);
  REQUIRE(r_mid.banding_score > 98.0);
  REQUIRE(r_dark.severity_jnd < 0.25);
  REQUIRE(r_dark.banding_score > 98.0);
}

FIDELIS_TEST(quantized_staircase_monotonic_severity) {
  metrics::BandingConfig cfg;
  metrics::BandingScratch sc;
  // Ramp spanning ~80 JND (0.10 to 0.35 linear): 24 steps (~3.3 JND/step), 12 steps (~6.6 JND), 7 steps (~11.4 JND)
  auto s_fine = make_staircase_ramp(256, 128, 0.10f, 0.35f, 24);
  auto s_med = make_staircase_ramp(256, 128, 0.10f, 0.35f, 12);
  auto s_coarse = make_staircase_ramp(256, 128, 0.10f, 0.35f, 7);
  auto rf = metrics::evaluate_banding_cpu(s_fine, cfg, sc);
  auto rm = metrics::evaluate_banding_cpu(s_med, cfg, sc);
  auto rc = metrics::evaluate_banding_cpu(s_coarse, cfg, sc);
  std::cout << "  [staircase] 24-step=" << rf.severity_jnd << " (" << rf.banding_score
            << "), 12-step=" << rm.severity_jnd << " (" << rm.banding_score
            << "), 7-step=" << rc.severity_jnd << " (" << rc.banding_score << ")\n";
  REQUIRE(rf.severity_jnd > 1.2);
  REQUIRE(rm.severity_jnd > rf.severity_jnd);
  REQUIRE(rc.severity_jnd > rm.severity_jnd);
  REQUIRE(rc.banding_score < rm.banding_score);
  REQUIRE(rm.banding_score < rf.banding_score);
}

FIDELIS_TEST(dark_shadow_and_pure_chroma_banding_diagnosis) {
  metrics::BandingConfig cfg;
  metrics::BandingScratch sc;

  auto shadow = make_staircase_ramp(256, 128, 0.004f, 0.036f, 12);
  auto r_sh = metrics::evaluate_banding_cpu(shadow, cfg, sc);
  std::cout << "  [shadow] sev=" << r_sh.severity_jnd << " shadow=" << r_sh.shadow_jnd
            << " midhi=" << r_sh.mid_high_jnd << "\n";
  REQUIRE(r_sh.severity_jnd > 1.2);
  REQUIRE(r_sh.shadow_jnd > r_sh.mid_high_jnd);
  std::vector<metrics::BandingFrameResult> sh_vec{r_sh, r_sh, r_sh};
  auto sh_diag = metrics::diagnose_banding_segment(sh_vec, 0, sh_vec.size(), false);
  REQUIRE(sh_diag.find("Dark shadow") != std::string::npos);
  auto sh_ranges = metrics::segment_banded_ranges({0, 1, 2}, sh_vec, 24.0, 1.0, false);
  REQUIRE(sh_ranges.size() == 1);
  REQUIRE(sh_ranges[0].category == metrics::BandingCategory::DarkShadowLuma);
  REQUIRE(sh_ranges[0].mean_shadow_jnd > 1.0);

  auto chroma = make_chroma_staircase(256, 128, 10);
  auto r_ch = metrics::evaluate_banding_cpu(chroma, cfg, sc);
  std::cout << "  [chroma] sev=" << r_ch.severity_jnd << " luma=" << r_ch.luma_jnd
            << " chroma=" << r_ch.chroma_jnd << "\n";
  REQUIRE(r_ch.chroma_jnd > 1.2);
  REQUIRE(r_ch.chroma_jnd > r_ch.luma_jnd * 2.0);
  std::vector<metrics::BandingFrameResult> ch_vec{r_ch, r_ch, r_ch};
  auto ch_diag = metrics::diagnose_banding_segment(ch_vec, 0, ch_vec.size(), false);
  REQUIRE(ch_diag.find("chroma") != std::string::npos);
  auto ch_ranges = metrics::segment_banded_ranges({0, 1, 2}, ch_vec, 24.0, 1.0, false);
  REQUIRE(ch_ranges.size() == 1);
  REQUIRE(ch_ranges[0].category == metrics::BandingCategory::ChromaGradient);
  REQUIRE(ch_ranges[0].mean_chroma_jnd > 1.0);
}

FIDELIS_TEST(sharp_edges_rejected_and_dither_masks_banding) {
  metrics::BandingConfig cfg;
  metrics::BandingScratch sc;

  auto boxes = make_sharp_geometric_boxes(256, 128);
  auto r_box = metrics::evaluate_banding_cpu(boxes, cfg, sc);
  std::cout << "  [sharp_boxes] sev=" << r_box.severity_jnd << " score=" << r_box.banding_score << "\n";
  REQUIRE(r_box.severity_jnd < 0.35);

  auto undithered = make_staircase_ramp(256, 128, 0.10f, 0.35f, 12, 0.0f);
  auto dithered = make_staircase_ramp(256, 128, 0.10f, 0.35f, 12, 0.022f, 1337u);
  auto r_raw = metrics::evaluate_banding_cpu(undithered, cfg, sc);
  auto r_dith = metrics::evaluate_banding_cpu(dithered, cfg, sc);
  std::cout << "  [dither_mask] raw=" << r_raw.severity_jnd << " dithered=" << r_dith.severity_jnd
            << " grain_mask=" << r_dith.grain_mask_jnd << "\n";
  REQUIRE(r_raw.severity_jnd > 2.0);
  REQUIRE(r_dith.severity_jnd < r_raw.severity_jnd * 0.50);
  REQUIRE(r_dith.grain_mask_jnd > r_raw.grain_mask_jnd + 0.5);
}

FIDELIS_TEST(temporal_flicker_scene_cut_and_reference_differential) {
  metrics::BandingConfig cfg;
  metrics::BandingScratch sc1, sc2;
  metrics::BandingTemporalState st;

  auto clean_dark = make_smooth_ramp(256, 128, 0.08f, 0.28f);
  auto banded_dark = make_staircase_ramp(256, 128, 0.08f, 0.28f, 10);
  auto banded_bright = make_staircase_ramp(256, 128, 0.45f, 0.85f, 10);

  // Alternate smooth & banded at same luminance to simulate GOP quantizer contour flicker
  std::vector<int> idxs;
  std::vector<metrics::BandingFrameResult> frames;
  for (int f = 0; f < 10; ++f) {
    idxs.push_back(f);
    if (f < 2) {
      frames.push_back(metrics::evaluate_banding_cpu(clean_dark, cfg, sc1, &st, 1));
    } else if (f < 6) {
      const auto& img = (f % 2 == 0) ? banded_dark : clean_dark;
      frames.push_back(metrics::evaluate_banding_cpu(img, cfg, sc1, &st, 1));
    } else {
      // Hard scene cut at frame 6 to bright banded shot
      frames.push_back(metrics::evaluate_banding_cpu(banded_bright, cfg, sc1, &st, 1));
    }
  }
  REQUIRE(frames[3].temporal_flicker_jnd > 0.8);
  REQUIRE(frames[6].is_scene_cut);

  // Verify segment_banded_ranges splits cleanly at the hard scene cut (frame 6)
  std::vector<int> s_idxs{0, 1, 2, 3, 4, 5, 6, 7};
  std::vector<metrics::BandingFrameResult> s_frames;
  st.reset();
  for (int f = 0; f < 8; ++f) {
    const auto& img = (f < 4) ? banded_dark : banded_bright;
    s_frames.push_back(metrics::evaluate_banding_cpu(img, cfg, sc1, &st, 1));
  }
  REQUIRE(s_frames[4].is_scene_cut);
  auto ranges = metrics::segment_banded_ranges(s_idxs, s_frames, 24.0, 1.0, false);
  REQUIRE(ranges.size() == 2);
  REQUIRE(ranges[0].start_frame == 0 && ranges[0].end_frame == 3);
  REQUIRE(ranges[0].category == metrics::BandingCategory::MidtoneSkyLuma);
  REQUIRE(ranges[0].mean_mid_high_jnd > 1.0);
  REQUIRE(ranges[1].start_frame == 4 && ranges[1].end_frame == 7);
  REQUIRE(ranges[1].category == metrics::BandingCategory::MidtoneSkyLuma);
  REQUIRE(ranges[1].mean_mid_high_jnd > 1.0);

  // Reference-differential mode: identical banded encode vs banded source => ~0 introduced
  auto r_inherited = metrics::evaluate_banding_pair_cpu(banded_dark, banded_dark, cfg, sc1, sc2);
  auto r_introduced = metrics::evaluate_banding_pair_cpu(clean_dark, banded_dark, cfg, sc1, sc2);
  std::cout << "  [diff] inherited_intro=" << r_inherited.introduced_jnd
            << " new_intro=" << r_introduced.introduced_jnd << "\n";
  REQUIRE(r_inherited.introduced_jnd < 0.25);
  REQUIRE(r_introduced.introduced_jnd > 2.0);
}

FIDELIS_TEST(realistic_cinema_interior_zero_false_positives_vs_posterized) {
  auto make_cinema_interior = [](int w, int h, bool posterized) {
    color::Image3F img;
    img.allocate(w, h);
    uint32_t st = 918273u;
    std::vector<float> coarse_grain(static_cast<size_t>(((w + 1) / 2) * ((h + 1) / 2)));
    for (float& g : coarse_grain) {
      st = st * 1664525u + 1013904223u;
      g = (static_cast<float>(st >> 8) / static_cast<float>(1u << 24)) * 2.0f - 1.0f;
    }
    const int gw = (w + 1) / 2;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const float dx = static_cast<float>(x - 180);
        const float dy = static_cast<float>(y - 12);
        const float dist = std::sqrt(dx * dx + dy * dy);
        float t = std::clamp(1.0f - dist / 220.0f, 0.0f, 1.0f);
        if (posterized) {
          t = std::floor(t * 10.0f + 0.5f) / 10.0f;
        }
        const float base_l = 0.008f + (0.22f - 0.008f) * (t * t);
        float r = base_l * 1.06f;
        float g = base_l * 0.98f;
        float b = base_l * 0.84f;

        if (x >= 16 && x < 110 && y >= 96 && y < 152) {
          // Dark-red vinyl booth block with sharp colored edge
          r = 0.065f; g = 0.010f; b = 0.012f;
        } else if (x >= 120 && x < 165 && y >= 78 && y < 104) {
          // Dark-blue crate block with sharp chromatic boundary
          r = 0.012f; g = 0.022f; b = 0.070f;
        } else if (x >= 8 && x < 72 && y >= 20 && y < 88) {
          // Diagonal diamond-tufted wall lattice
          const float lat = 0.5f + 0.5f * std::sin(static_cast<float>(x + y) * 0.45f) *
                                       std::sin(static_cast<float>(x - y) * 0.45f);
          const float v = 0.012f + 0.018f * lat;
          r = v * 1.35f; g = v * 0.72f; b = v * 0.70f;
        } else if (x >= 190 && x < 308 && y >= 108 && y < 154) {
          // Vertical wood-grain table stripes
          const float wood = 0.045f + 0.018f * std::sin(static_cast<float>(x) * 0.70f);
          r = wood * 1.25f; g = wood * 0.88f; b = wood * 0.55f;
        }

        if (!posterized) {
          const float cg = coarse_grain[static_cast<size_t>((y / 2) * gw + (x / 2))];
          st = st * 1664525u + 1013904223u;
          const float fg = (static_cast<float>(st >> 8) / static_cast<float>(1u << 24)) * 2.0f - 1.0f;
          const float amp = 0.0045f * std::sqrt(std::max(0.01f, g));
          const float gn = (0.65f * cg + 0.35f * fg) * amp;
          r = std::clamp(r + gn, 0.001f, 1.0f);
          g = std::clamp(g + gn, 0.001f, 1.0f);
          b = std::clamp(b + gn, 0.001f, 1.0f);
        }
        img.row(0, y)[x] = r;
        img.row(1, y)[x] = g;
        img.row(2, y)[x] = b;
      }
    }
    return img;
  };

  metrics::BandingConfig cfg;
  metrics::BandingScratch sc;
  auto clean_scene = make_cinema_interior(320, 160, false);
  auto post_scene = make_cinema_interior(320, 160, true);
  auto r_clean = metrics::evaluate_banding_cpu(clean_scene, cfg, sc);
  auto r_post = metrics::evaluate_banding_cpu(post_scene, cfg, sc);
  std::cout << "  [cinema] clean sev=" << r_clean.severity_jnd << " score=" << r_clean.banding_score
            << " chroma=" << r_clean.chroma_jnd << " | posterized sev=" << r_post.severity_jnd
            << " score=" << r_post.banding_score << "\n";
  REQUIRE(r_clean.severity_jnd < 0.50);
  REQUIRE(r_clean.banding_score >= 96.0);
  REQUIRE(r_clean.chroma_jnd < 0.25);
  REQUIRE(r_post.severity_jnd > 1.60);
  REQUIRE(r_post.banding_score < 86.0);
}
