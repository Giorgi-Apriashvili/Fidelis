#include "fidelis/metrics/ssimulacra2.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

using namespace fidelis::color;
using namespace fidelis::metrics;

namespace {

Image3F make_textured_scene(int w, int h) {
  Image3F img;
  img.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float base = 0.25f + 0.45f * (static_cast<float>(x) / w);
      float edge = ((x / 20 + y / 20) & 1) ? 0.14f : -0.10f;
      float fine = 0.04f * std::sin(x * 1.1f) * std::cos(y * 0.9f);
      img.row(0, y)[x] = std::clamp(base + edge + fine, 0.02f, 0.95f);
      img.row(1, y)[x] = std::clamp(base * 0.9f + edge + fine, 0.02f, 0.95f);
      img.row(2, y)[x] = std::clamp(base * 0.8f - edge * 0.5f + fine, 0.02f, 0.95f);
    }
  }
  return img;
}

Image3F add_noise(const Image3F& src, float amp) {
  Image3F out;
  out.allocate(src.width(), src.height());
  uint32_t st = 1337u;
  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < src.height(); ++y) {
      for (int x = 0; x < src.width(); ++x) {
        st = st * 1664525u + 1013904223u;
        float n = (static_cast<float>(st >> 16) / 65535.0f - 0.5f) * 2.0f * amp;
        out.row(c, y)[x] = std::clamp(src.row(c, y)[x] + n, 0.0f, 1.0f);
      }
    }
  }
  return out;
}

}  // namespace

FIDELIS_TEST(ssimulacra2_identical_and_monotonic_noise) {
  auto src = make_textured_scene(160, 160);
  auto pyr = precompute_ssimulacra2_source(src);

  auto r_id = evaluate_ssimulacra2(pyr, src);
  REQUIRE_NEAR(r_id.score, 100.0, 1e-6);

  auto r_tiny = evaluate_ssimulacra2(pyr, add_noise(src, 0.004f));
  auto r_med = evaluate_ssimulacra2(pyr, add_noise(src, 0.025f));
  auto r_heavy = evaluate_ssimulacra2(pyr, add_noise(src, 0.12f));

  REQUIRE(r_tiny.score > 90.0 && r_tiny.score < 100.0);
  REQUIRE(r_tiny.score > r_med.score);
  REQUIRE(r_med.score > r_heavy.score);
  REQUIRE(r_heavy.score < 70.0);
}

FIDELIS_TEST(ssimulacra2_asymmetric_blur_vs_oversharpen_and_localized_error) {
  auto src = make_textured_scene(160, 160);
  auto pyr = precompute_ssimulacra2_source(src);

  // Blurred encode -> detail_smoothing_loss must dominate ringing_artifact
  Image3F blurred;
  blurred.allocate(160, 160);
  PlaneF tmp;
  for (int c = 0; c < 3; ++c) {
    gaussian_blur_plane(src.plane(c), 160, 160, src.stride(), blurred.plane(c), blurred.stride(), tmp, 1.8f);
  }
  auto r_blur = evaluate_ssimulacra2(pyr, blurred);
  REQUIRE(r_blur.detail_smoothing_loss > r_blur.ringing_artifact * 2.0);

  // Oversharpened encode -> ringing_artifact must dominate detail_smoothing_loss
  Image3F sharp;
  sharp.allocate(160, 160);
  for (int c = 0; c < 3; ++c) {
    for (int y = 0; y < 160; ++y) {
      for (int x = 0; x < 160; ++x) {
        float detail = src.row(c, y)[x] - blurred.row(c, y)[x];
        sharp.row(c, y)[x] = std::clamp(src.row(c, y)[x] + 1.2f * detail, 0.0f, 1.0f);
      }
    }
  }
  auto r_sharp = evaluate_ssimulacra2(pyr, sharp);
  REQUIRE(r_sharp.ringing_artifact > r_sharp.detail_smoothing_loss * 2.0);

  // Localized 24x24 defect catches drop via L4 norm
  auto local_bad = add_noise(src, 0.0f);
  for (int c = 0; c < 3; ++c) {
    for (int y = 40; y < 64; ++y) {
      for (int x = 40; x < 64; ++x) local_bad.row(c, y)[x] = 0.05f;
    }
  }
  auto r_local = evaluate_ssimulacra2(pyr, local_bad);
  REQUIRE(r_local.score < 92.0);
}
