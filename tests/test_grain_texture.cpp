#include "fidelis/metrics/grain_texture.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

using namespace fidelis::color;
using namespace fidelis::metrics;

namespace {

Image3F make_film_frame(int w, int h, float grain_amp, uint32_t seed, bool dark_left = false) {
  Image3F img;
  img.allocate(w, h);
  uint32_t st = seed;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float base = (dark_left && x < w / 2) ? 0.03f : (0.22f + 0.18f * (static_cast<float>(x) / w));
      st = st * 1664525u + 1013904223u;
      float g1 = (static_cast<float>(st >> 16) / 65535.0f - 0.5f) * 2.0f * grain_amp;
      float v = std::clamp(base + g1, 0.002f, 0.95f);
      img.row(0, y)[x] = v;
      img.row(1, y)[x] = v;
      img.row(2, y)[x] = v;
    }
  }
  return img;
}

Image3F blur_image(const Image3F& src, float sigma) {
  Image3F out;
  out.allocate(src.width(), src.height());
  PlaneF tmp;
  for (int c = 0; c < 3; ++c) {
    gaussian_blur_plane(src.plane(c), src.width(), src.height(), src.stride(),
                        out.plane(c), out.stride(), tmp, sigma);
  }
  return out;
}

}  // namespace

FIDELIS_TEST(grain_regime_classification_and_identical_score) {
  auto clean = make_film_frame(160, 128, 0.0005f, 11u);
  auto heavy = make_film_frame(160, 128, 0.065f, 22u);

  auto pre_clean = precompute_grain_source(clean);
  auto pre_heavy = precompute_grain_source(heavy);
  REQUIRE(pre_clean.regime == GrainRegime::CleanDigital);
  REQUIRE(pre_heavy.regime == GrainRegime::Heavy35mmGrain || pre_heavy.regime == GrainRegime::MediumFilmGrain);

  auto id = evaluate_grain_texture(pre_heavy, heavy);
  REQUIRE_NEAR(id.grain_score, 100.0, 1e-6);
  REQUIRE_NEAR(id.fine_retention, 1.0, 1e-6);

  // Organic re-seeded grain with identical spectrum scores high, whereas denoised drops hard
  auto organic = make_film_frame(160, 128, 0.065f, 99u);
  auto r_org = evaluate_grain_texture(pre_heavy, organic);
  auto r_den = evaluate_grain_texture(pre_heavy, blur_image(heavy, 1.8f));
  REQUIRE(r_org.grain_score > 90.0);
  REQUIRE(r_den.grain_score < 65.0);
}

FIDELIS_TEST(shadow_grain_stripping_bald_patch_and_oversharpen_cheat) {
  auto src = make_film_frame(160, 128, 0.045f, 42u, true);
  auto pre = precompute_grain_source(src);
  auto blurred = blur_image(src, 2.0f);

  // 1. Strip grain ONLY in dark left half (shadow AQ starvation)
  auto shadow_stripped = make_film_frame(160, 128, 0.045f, 42u, true);
  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < 128; ++y) {
      for (int x = 0; x < 80; ++x) shadow_stripped.row(c, y)[x] = blurred.row(c, y)[x];
    }
  }
  auto r_sh = evaluate_grain_texture(pre, shadow_stripped);
  REQUIRE(r_sh.shadow_grain_retention < 0.65);
  REQUIRE(r_sh.grain_score < 85.0);

  // 2. Localized 32x32 bald patch in otherwise untouched frame
  auto bald = make_film_frame(160, 128, 0.045f, 42u, true);
  for (int c = 0; c < 3; ++c) {
    for (int y = 32; y < 64; ++y) {
      for (int x = 96; x < 128; ++x) bald.row(c, y)[x] = blurred.row(c, y)[x];
    }
  }
  auto r_bald = evaluate_grain_texture(pre, bald);
  REQUIRE(r_bald.p5_tile_retention < 0.60);

  // 3. Unsharp mask oversharpening cheat
  Image3F sharp;
  sharp.allocate(160, 128);
  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < 128; ++y) {
      for (int x = 0; x < 160; ++x) {
        float d = src.row(c, y)[x] - blurred.row(c, y)[x];
        sharp.row(c, y)[x] = std::clamp(src.row(c, y)[x] + 0.9f * d, 0.002f, 0.99f);
      }
    }
  }
  auto r_sharp = evaluate_grain_texture(pre, sharp);
  REQUIRE(r_sharp.oversharpen_penalty > 5.0);
}

FIDELIS_TEST(temporal_sticky_frozen_grain_detection) {
  auto s0 = make_film_frame(128, 128, 0.05f, 100u);
  auto s1 = make_film_frame(128, 128, 0.05f, 200u);  // Fresh organic grain on frame 1
  auto pre0 = precompute_grain_source(s0);
  auto pre1 = precompute_grain_source(s1);

  PlaneF enc_hf0;
  (void)evaluate_grain_texture(pre0, s0, nullptr, nullptr, &enc_hf0);

  // Sticky/frozen encode repeats frame 0 grain on frame 1
  auto r_sticky = evaluate_grain_texture(pre1, s0, &pre0.hf_combined, &enc_hf0);
  auto r_fresh = evaluate_grain_texture(pre1, s1, &pre0.hf_combined, &enc_hf0);
  REQUIRE(r_sticky.temporal_refresh_ratio < 0.25);
  REQUIRE(r_fresh.temporal_refresh_ratio > 0.90);
  REQUIRE(r_fresh.grain_score > r_sticky.grain_score + 20.0);
}
