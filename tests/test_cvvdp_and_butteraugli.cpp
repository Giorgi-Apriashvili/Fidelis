#include "fidelis/metrics/butteraugli.hpp"
#include "fidelis/metrics/cvvdp.hpp"
#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>

using namespace fidelis::color;
using namespace fidelis::metrics;

namespace {

Image3F make_scene(int w, int h, float luma_bias = 0.0f, float red_bias = 0.0f) {
  Image3F img;
  img.allocate(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float base = 0.25f + 0.30f * (static_cast<float>(x) / w);
      float shape = ((x / 32 + y / 32) & 1) ? 0.08f : -0.06f;
      img.row(0, y)[x] = std::clamp(base + shape + luma_bias + red_bias, 0.01f, 0.98f);
      img.row(1, y)[x] = std::clamp(base + shape + luma_bias - 0.5f * red_bias, 0.01f, 0.98f);
      img.row(2, y)[x] = std::clamp(base + shape + luma_bias, 0.01f, 0.98f);
    }
  }
  return img;
}

}  // namespace

FIDELIS_TEST(cvvdp_identical_and_temporal_flicker_sensitivity) {
  CvvdpConfig cfg;
  cfg.fps = 23.976;
  auto base = make_scene(128, 128);

  CvvdpTemporalState st_src, st_id, st_static, st_flicker;
  CvvdpFrameResult r_id, r_static, r_flicker;
  for (int f = 0; f < 4; ++f) {
    st_src.push_linear_rgb(base, cfg);
    st_id.push_linear_rgb(base, cfg);
    st_static.push_linear_rgb(make_scene(128, 128, 0.025f), cfg);
    float sign = (f & 1) ? 0.025f : -0.025f;  // Keyframe/B-frame flicker pumping
    st_flicker.push_linear_rgb(make_scene(128, 128, sign), cfg);
  }

  r_id = evaluate_cvvdp_step(st_src, st_id, cfg);
  r_static = evaluate_cvvdp_step(st_src, st_static, cfg);
  r_flicker = evaluate_cvvdp_step(st_src, st_flicker, cfg);

  REQUIRE_NEAR(r_id.jod, 10.0, 1e-6);
  REQUIRE(r_flicker.transient_flicker_dist > r_static.transient_flicker_dist * 3.0);
  REQUIRE(r_flicker.jod < r_static.jod);
}

FIDELIS_TEST(cvvdp_chromatic_bleed_and_butteraugli_peak_defect) {
  CvvdpConfig cfg;
  auto src = make_scene(128, 128);
  auto bleed = make_scene(128, 128, 0.0f, 0.08f);

  CvvdpTemporalState s_st, c_st;
  s_st.push_linear_rgb(src, cfg);
  c_st.push_linear_rgb(bleed, cfg);
  auto r_chr = evaluate_cvvdp_step(s_st, c_st, cfg);
  REQUIRE(r_chr.chroma_dist > 0.10);
  REQUIRE(r_chr.jod < 9.6);

  // Butteraugli identical == 0.0; localized 16x16 patch spikes peak_local_distance
  auto b_id = evaluate_butteraugli(src, src);
  REQUIRE_NEAR(b_id.norm3_distance, 0.0, 1e-6);
  REQUIRE_NEAR(b_id.peak_local_distance, 0.0, 1e-6);

  auto patched = make_scene(128, 128);
  for (int y = 32; y < 48; ++y) {
    for (int x = 32; x < 48; ++x) {
      patched.row(0, y)[x] = 0.90f;
      patched.row(1, y)[x] = 0.05f;
      patched.row(2, y)[x] = 0.05f;
    }
  }
  auto b_patch = evaluate_butteraugli(src, patched);
  REQUIRE(b_patch.peak_local_distance > 2.5);
  REQUIRE(b_patch.peak_local_distance > b_patch.norm3_distance * 2.0);
}
