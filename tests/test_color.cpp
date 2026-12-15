#include "fidelis/color/color_pipeline.hpp"
#include "fidelis_test.hpp"

#include <cmath>
#include <cstdint>

using namespace fidelis::core;
using namespace fidelis::color;

FIDELIS_TEST(limited_range_8bit_and_10bit_equivalence) {
  PlanarFrame f8, f10;
  f8.allocate(16, 8, PixelFormat::YUV420, SampleType::UInt8, 8);
  f10.allocate(16, 8, PixelFormat::YUV420, SampleType::UInt16, 10);

  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 16; ++x) {
      uint8_t yv = (x < 8) ? 16 : 235;
      f8.data(0)[y * f8.stride(0) + x] = yv;
      reinterpret_cast<uint16_t*>(f10.data(0) + y * f10.stride(0))[x] = static_cast<uint16_t>(yv << 2);
    }
  }
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 8; ++x) {
      f8.data(1)[y * f8.stride(1) + x] = 128;
      f8.data(2)[y * f8.stride(2) + x] = 128;
      reinterpret_cast<uint16_t*>(f10.data(1) + y * f10.stride(1))[x] = 512;
      reinterpret_cast<uint16_t*>(f10.data(2) + y * f10.stride(2))[x] = 512;
    }
  }

  VideoMetadata m8;
  m8.width = 16; m8.height = 8; m8.matrix = ColorMatrix::BT709;
  m8.transfer = ColorTransfer::BT709; m8.range = ColorRange::Limited;
  VideoMetadata m10 = m8;
  m10.sample_type = SampleType::UInt16; m10.bit_depth = 10;

  Image3F rgb8, rgb10;
  convert_to_linear_rgb(f8, m8, rgb8);
  convert_to_linear_rgb(f10, m10, rgb10);

  for (int c = 0; c < 3; ++c) {
    REQUIRE_NEAR(rgb8.row(c, 0)[0], 0.0f, 1e-4f);
    REQUIRE_NEAR(rgb8.row(c, 0)[12], 1.0f, 1e-4f);
    REQUIRE_NEAR(rgb8.row(c, 4)[4], rgb10.row(c, 4)[4], 1e-4f);
    REQUIRE_NEAR(rgb8.row(c, 4)[12], rgb10.row(c, 4)[12], 1e-4f);
  }
}

FIDELIS_TEST(xyb_positivity_across_gamut_and_monotonicity) {
  Image3F rgb, xyb;
  rgb.allocate(16, 1);
  const float samples[8][3] = {
      {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1},
      {1, 1, 0}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}
  };
  for (int i = 0; i < 16; ++i) {
    const auto& s = samples[i % 8];
    rgb.row(0, 0)[i] = s[0];
    rgb.row(1, 0)[i] = s[1];
    rgb.row(2, 0)[i] = s[2];
  }
  linear_rgb_to_xyb(rgb, xyb);
  for (int i = 0; i < 16; ++i) {
    REQUIRE(xyb.row(0, 0)[i] > 0.0f);
    REQUIRE(xyb.row(1, 0)[i] > 0.0f);
    REQUIRE(xyb.row(2, 0)[i] > 0.0f);
  }
  REQUIRE(xyb.row(1, 0)[7] > xyb.row(1, 0)[0]);  // white Y > black Y
}

FIDELIS_TEST(hdr_pq_and_hlg_hooks_and_dkl_nits) {
  // ST.2084 PQ code value ~0.508078 corresponds to 100 nits -> normalized 1.0
  REQUIRE_NEAR(eotf_pq_st2084(0.0f), 0.0f, 1e-5f);
  REQUIRE_NEAR(eotf_pq_st2084(0.5080784f), 1.0f, 1e-2f);
  REQUIRE_NEAR(eotf_pq_st2084(0.751827f), 10.0f, 5e-2f);  // 1000 nits
  REQUIRE(eotf_hlg(1.0f) > eotf_hlg(0.5f));

  Image3F rgb, dkl;
  rgb.allocate(16, 1);
  for (int i = 0; i < 16; ++i) {
    rgb.row(0, 0)[i] = 1.0f;
    rgb.row(1, 0)[i] = 1.0f;
    rgb.row(2, 0)[i] = 1.0f;
  }
  linear_rgb_to_dklnits(rgb, 100.0f, 0.05f, ColorTransfer::BT709, dkl);
  REQUIRE_NEAR(dkl.row(0, 0)[0], 100.0f, 0.5f);  // White peak ~100 cd/m^2
  REQUIRE_NEAR(dkl.row(0, 0)[15], 100.0f, 0.5f);
}
