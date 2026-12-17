#include "fidelis/metrics/dirty_lines.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace fidelis;

namespace {

color::Image3F make_base_frame(int w, int h, float grain_amp = 0.0f, uint32_t seed = 1u) {
  color::Image3F img;
  img.allocate(w, h);
  uint32_t st = seed;
  for (int y = 0; y < h; ++y) {
    const float v = static_cast<float>(y) / static_cast<float>(h - 1);
    for (int x = 0; x < w; ++x) {
      const float u = static_cast<float>(x) / static_cast<float>(w - 1);
      // Smooth varied-luminance landscape gradient
      float base = 0.14f + 0.16f * u + 0.08f * std::sin(u * 6.28318f) + 0.06f * (1.0f - v);
      if (grain_amp > 0.0f) {
        st = st * 1664525u + 1013904223u;
        const float n = (static_cast<float>(st >> 8) / static_cast<float>(1u << 24)) * 2.0f - 1.0f;
        base = std::clamp(base + n * grain_amp, 0.005f, 0.98f);
      }
      img.row(0, y)[x] = base;
      img.row(1, y)[x] = base;
      img.row(2, y)[x] = base;
    }
  }
  return img;
}

metrics::DirtyLinesSequenceSummary run_seq(const std::vector<color::Image3F>& frames, const metrics::DirtyLinesConfig& cfg) {
  metrics::DirtyLinesScratch sc;
  std::vector<int> idx;
  std::vector<metrics::DirtyFrameRaw> raws;
  const float j_black = metrics::barten_jnd_black_floor(cfg.black_nits);
  for (size_t i = 0; i < frames.size(); ++i) {
    metrics::DirtyFrameBounds b{};
    std::array<float, 16> g{};
    int ms = 0;
    metrics::compute_dirty_lines_segments_cpu(frames[i], cfg, sc, b, g, sc.segs, ms);
    raws.push_back(metrics::reduce_dirty_frame_raw(b, g, sc.segs.data(), ms, j_black));
    idx.push_back(static_cast<int>(i));
  }
  return metrics::finalize_dirty_lines_sequence(idx, raws, frames[0].width(), frames[0].height(), cfg.fps, cfg.range_threshold_jnd);
}

}  // namespace

FIDELIS_TEST(dirty_lines_clean_and_heavy_grain_zero_fp) {
  metrics::DirtyLinesConfig cfg;
  std::vector<color::Image3F> clean_frames, grain_frames;
  for (int i = 0; i < 8; ++i) {
    clean_frames.push_back(make_base_frame(320, 180, 0.0f, 1u + static_cast<uint32_t>(i)));
    grain_frames.push_back(make_base_frame(320, 180, 0.035f, 100u + static_cast<uint32_t>(i)));
  }
  auto r_clean = run_seq(clean_frames, cfg);
  REQUIRE(r_clean.ranges.empty());
  REQUIRE(r_clean.frames[0].cleanliness_score >= 99.0);

  auto r_grain = run_seq(grain_frames, cfg);
  REQUIRE(r_grain.ranges.empty());
  REQUIRE(r_grain.frames[0].cleanliness_score >= 97.0);
}

FIDELIS_TEST(dirty_lines_stripes_false_positive_immunity) {
  metrics::DirtyLinesConfig cfg;
  std::vector<color::Image3F> blinds;
  for (int i = 0; i < 8; ++i) {
    auto img = make_base_frame(320, 180);
    for (int y = 0; y < 180; ++y) {
      const float stripe = (((y + i) % 4) < 2) ? 0.25f : 0.06f;
      for (int x = 0; x < 320; ++x) img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = stripe;
    }
    blinds.push_back(std::move(img));
  }
  auto res = run_seq(blinds, cfg);
  REQUIRE(res.ranges.empty());
}

FIDELIS_TEST(dirty_lines_detects_dimmed_ringing_chroma_and_dead) {
  metrics::DirtyLinesConfig cfg;
  // 1) Top 1px + Bottom 1px dimmed soft-matte edge with intact grain
  std::vector<color::Image3F> dimmed;
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180, 0.015f, 10u + static_cast<uint32_t>(i));
    for (int x = 0; x < 320; ++x) {
      for (int c = 0; c < 3; ++c) {
        img.row(c, 0)[x] *= 0.68f;
        img.row(c, 179)[x] *= 0.68f;
      }
    }
    dimmed.push_back(std::move(img));
  }
  auto r_dim = run_seq(dimmed, cfg);
  REQUIRE(r_dim.ranges.size() == 1);
  REQUIRE(r_dim.edges[1].dominant_depth_px == 1);
  REQUIRE(r_dim.edges[3].dominant_depth_px == 1);
  REQUIRE(r_dim.edges[0].dominant_depth_px == 0);
  REQUIRE(r_dim.edges[1].dominant_category == metrics::DirtyLineCategory::DimmedLuma);

  // 2) Top 2px bright ringing overshoot (+Y at d=0, -Y trough at d=1)
  std::vector<color::Image3F> ring;
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180, 0.01f, 30u + static_cast<uint32_t>(i));
    for (int x = 0; x < 320; ++x) {
      for (int c = 0; c < 3; ++c) {
        img.row(c, 0)[x] = std::min(0.95f, img.row(c, 0)[x] * 1.45f + 0.05f);
        img.row(c, 1)[x] = std::max(0.01f, img.row(c, 1)[x] * 0.78f);
      }
    }
    ring.push_back(std::move(img));
  }
  auto r_ring = run_seq(ring, cfg);
  REQUIRE(r_ring.edges[1].dominant_depth_px == 2);
  REQUIRE(r_ring.edges[1].dominant_category == metrics::DirtyLineCategory::BrightOvershoot);

  // 3) Left 2px + Right 2px chroma bleed fringe (constant luma, shifted R/B)
  std::vector<color::Image3F> ch;
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180);
    for (int y = 0; y < 180; ++y) {
      for (int x : {0, 1, 318, 319}) {
        const float L = img.row(0, y)[x];
        const float r = std::clamp(L + 0.08f, 0.01f, 0.95f);
        const float b = std::clamp(L - 0.06f, 0.01f, 0.95f);
        const float g = std::clamp((L - 0.2126f * r - 0.0722f * b) / 0.7152f, 0.01f, 0.95f);
        img.row(0, y)[x] = r; img.row(1, y)[x] = g; img.row(2, y)[x] = b;
      }
    }
    ch.push_back(std::move(img));
  }
  auto r_ch = run_seq(ch, cfg);
  REQUIRE(r_ch.edges[0].dominant_depth_px == 2);
  REQUIRE(r_ch.edges[2].dominant_depth_px == 2);
  REQUIRE(r_ch.edges[0].dominant_category == metrics::DirtyLineCategory::ChromaBleed);

  // 4) Bottom 1px dead black scanline on pre-cropped frame
  std::vector<color::Image3F> dead;
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180);
    for (int x = 0; x < 320; ++x) img.row(0, 179)[x] = img.row(1, 179)[x] = img.row(2, 179)[x] = 0.0f;
    dead.push_back(std::move(img));
  }
  auto r_dead = run_seq(dead, cfg);
  REQUIRE(r_dead.edges[3].dominant_depth_px == 1);
  REQUIRE(r_dead.edges[3].dominant_category == metrics::DirtyLineCategory::DeadBlanked);

  // 5) 2px equally dimmed flat border (tests inward-to-outward adaptive anchor) + single-frame helper
  auto flat2 = make_base_frame(320, 180, 0.01f, 77u);
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 320; ++x)
      for (int c = 0; c < 3; ++c) flat2.row(c, y)[x] *= 0.65f;
  metrics::DirtyLinesScratch sc;
  auto sf = metrics::analyze_single_frame_dirty_lines(flat2, cfg, sc);
  REQUIRE(sf.edge_depth_px[1] == 2);
  REQUIRE(sf.edge_category[1] == metrics::DirtyLineCategory::DimmedLuma);

  // 6) Half-blanked telecine scanline (left 50% of bottom row black)
  auto half = make_base_frame(320, 180);
  for (int x = 0; x < 160; ++x) half.row(0, 179)[x] = half.row(1, 179)[x] = half.row(2, 179)[x] = 0.0f;
  auto sf_half = metrics::analyze_single_frame_dirty_lines(half, cfg, sc);
  REQUIRE(sf_half.edge_depth_px[3] == 1);
  REQUIRE(sf_half.edge_category[3] == metrics::DirtyLineCategory::DeadBlanked);
}

FIDELIS_TEST(dirty_lines_autocrop_letterbox_and_imax_switch) {
  metrics::DirtyLinesConfig cfg;
  std::vector<color::Image3F> frames;
  // Shot 1 (frames 0..5): letterboxed 24px top/bottom bars + dimmed line right inside at y=24
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180);
    for (int y = 0; y < 24; ++y)
      for (int x = 0; x < 320; ++x) img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = 0.0f;
    for (int y = 156; y < 180; ++y)
      for (int x = 0; x < 320; ++x) img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = 0.0f;
    for (int x = 0; x < 320; ++x)
      for (int c = 0; c < 3; ++c) img.row(c, 24)[x] *= 0.62f;
    frames.push_back(std::move(img));
  }
  // Shot 2 (frames 6..11): IMAX full-frame bright scene (hard shot cut) with clean borders
  for (int i = 0; i < 6; ++i) {
    auto img = make_base_frame(320, 180);
    for (int y = 0; y < 180; ++y)
      for (int x = 0; x < 320; ++x)
        for (int c = 0; c < 3; ++c) img.row(c, y)[x] = std::min(0.92f, img.row(c, y)[x] + 0.45f);
    frames.push_back(std::move(img));
  }
  auto res = run_seq(frames, cfg);
  REQUIRE(res.has_variable_aspect);
  REQUIRE(res.frames[0].active_crop.y == 24);
  REQUIRE(res.frames[0].active_crop.height == 132);
  REQUIRE(res.frames[0].edge_depth_px[1] == 1);
  REQUIRE(res.frames[6].is_scene_cut);
  REQUIRE(res.frames[6].active_crop.y == 0);
  REQUIRE(res.frames[6].active_crop.height == 180);
  REQUIRE(res.frames[6].edge_depth_px[1] == 0);
}

FIDELIS_TEST(dirty_lines_steep_curved_bokeh_and_dark_vignette_zero_fp) {
  metrics::DirtyLinesConfig cfg;
  cfg.auto_crop = true;

  // 1) Steep curved out-of-focus bokeh (~6-9 raw JND/px) along top edge + subtle 1.5% d=0 shading
  std::vector<color::Image3F> bokeh;
  for (int i = 0; i < 6; ++i) {
    color::Image3F img;
    img.allocate(640, 240);
    uint32_t st = 900u + static_cast<uint32_t>(i);
    for (int y = 0; y < 240; ++y) {
      const float yf = static_cast<float>(std::min(y, 24));
      const float v_bokeh = std::clamp(0.08f + 0.022f * yf - 0.00025f * yf * yf, 0.05f, 0.90f);
      const float lin_bokeh = std::pow(v_bokeh, 2.4f);
      for (int x = 0; x < 640; ++x) {
        st = st * 1664525u + 1013904223u;
        const float n = (static_cast<float>(st >> 8) / static_cast<float>(1u << 24)) * 2.0f - 1.0f;
        float val = (x < 384) ? lin_bokeh : 0.085f;  // steep bokeh on left/center, subtle flat grain on right
        if (y == 0 && x >= 384) val *= 0.985f;       // imperceptible ~1.5% edge roll-off
        val = std::clamp(val + n * 0.003f, 0.001f, 0.95f);
        img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = val;
      }
    }
    bokeh.push_back(std::move(img));
  }
  auto r_bokeh = run_seq(bokeh, cfg);
  REQUIRE(r_bokeh.ranges.empty());
  REQUIRE(r_bokeh.edges[1].dominant_depth_px == 0);
  REQUIRE(r_bokeh.frames[0].edge_depth_px[1] == 0);

  // 2) Dark room with studio-black outer 180-column vignette into a dim center lantern (auto_crop = true)
  std::vector<color::Image3F> vignette;
  for (int i = 0; i < 6; ++i) {
    color::Image3F img;
    img.allocate(640, 240);
    for (int y = 0; y < 240; ++y) {
      const float dy = (static_cast<float>(y) - 120.0f) / 100.0f;
      for (int x = 0; x < 640; ++x) {
        float val = 0.0f;
        if (x >= 180 && x < 460) {
          const float dx = (static_cast<float>(x) - 320.0f) / 140.0f;
          const float r = std::hypot(dx, dy);
          if (r < 1.0f) {
            const float t = 1.0f - r;
            val = 0.16f * t * t * t;
          }
        }
        img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = val;
      }
    }
    vignette.push_back(std::move(img));
  }
  auto r_vig = run_seq(vignette, cfg);
  REQUIRE(r_vig.recommended_crop.x == 0);
  REQUIRE(r_vig.recommended_crop.y == 0);
  REQUIRE(r_vig.recommended_crop.width == 640);
  REQUIRE(r_vig.recommended_crop.height == 240);
  REQUIRE(r_vig.frames[0].active_crop.x == 0);
  REQUIRE(r_vig.frames[0].active_crop.width == 640);
  REQUIRE(!r_vig.has_matte_bars);
  REQUIRE(r_vig.ranges.empty());

  // 3) Localized diagonal bright beam crossing a mostly dark Left border (20% height, crest peaking at x=4)
  std::vector<color::Image3F> beam;
  for (int i = 0; i < 6; ++i) {
    color::Image3F img;
    img.allocate(320, 480);
    for (int y = 0; y < 480; ++y) {
      const bool in_band = (y >= 192 && y < 288);  // 96px = 20% of Left edge
      for (int x = 0; x < 320; ++x) {
        float val = 0.0f;
        if (in_band) {
          const float d = static_cast<float>(x) - 4.0f;
          // Smooth ridge peaking at x=4 (~0.12 linear), rolling off to ~0.045 at x=0 and ~0.08 at x=8
          val = (x <= 4) ? (0.045f + 0.075f * std::exp(-(d * d) / 10.0f))
                         : (0.065f + 0.055f * std::exp(-(d * d) / 14.0f));
        } else if (x >= 100 && x < 220) {
          val = 0.14f;  // lit center cabin spanning full height (no top/bottom matte bars)
        }
        img.row(0, y)[x] = img.row(1, y)[x] = img.row(2, y)[x] = val;
      }
    }
    beam.push_back(std::move(img));
  }
  auto r_beam = run_seq(beam, cfg);
  REQUIRE(r_beam.ranges.empty());
  REQUIRE(r_beam.edges[0].dominant_depth_px == 0);
  REQUIRE(r_beam.frames[0].edge_depth_px[0] == 0);
}
