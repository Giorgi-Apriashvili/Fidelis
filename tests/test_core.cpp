#include "fidelis/core/hardware_check.hpp"
#include "fidelis/core/thread_pool.hpp"
#include "fidelis/core/types.hpp"
#include "fidelis_test.hpp"

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <vector>

using namespace fidelis::core;

FIDELIS_TEST(planar_frame_alignment_and_dimensions) {
  PlanarFrame frame;
  frame.allocate(1920, 1080, PixelFormat::YUV420, SampleType::UInt16, 10);
  REQUIRE(frame.is_owning());
  REQUIRE(frame.num_planes() == 3);
  REQUIRE(frame.plane_width(0) == 1920);
  REQUIRE(frame.plane_height(0) == 1080);
  REQUIRE(frame.plane_width(1) == 960);
  REQUIRE(frame.plane_height(1) == 540);
  for (int p = 0; p < 3; ++p) {
    REQUIRE((reinterpret_cast<uintptr_t>(frame.data(p)) % kSimdAlignment) == 0);
    REQUIRE((frame.stride(p) % kSimdAlignment) == 0);
  }
}

FIDELIS_TEST(planar_frame_zero_copy_crop_view) {
  PlanarFrame frame;
  frame.allocate(64, 48, PixelFormat::YUV420, SampleType::UInt8, 8);
  for (int y = 0; y < 48; ++y) {
    auto* row = frame.data(0) + y * frame.stride(0);
    for (int x = 0; x < 64; ++x) row[x] = static_cast<uint8_t>((x + y) & 0xFF);
  }
  for (int y = 0; y < 24; ++y) {
    auto* urow = frame.data(1) + y * frame.stride(1);
    for (int x = 0; x < 32; ++x) urow[x] = static_cast<uint8_t>((x * 3 + y) & 0xFF);
  }

  auto view_res = frame.cropped_view({10, 8, 32, 24});
  REQUIRE(view_res.has_value());
  const auto& v = *view_res;
  REQUIRE(!v.is_owning());
  REQUIRE(v.width() == 32);
  REQUIRE(v.height() == 24);
  REQUIRE(v.data(0)[0] == static_cast<uint8_t>((10 + 8) & 0xFF));
  REQUIRE(v.data(1)[0] == static_cast<uint8_t>((5 * 3 + 4) & 0xFF));

  auto bad_odd = frame.cropped_view({1, 0, 32, 24});
  REQUIRE(!bad_odd.has_value());
  auto bad_oob = frame.cropped_view({40, 0, 32, 24});
  REQUIRE(!bad_oob.has_value());
}

FIDELIS_TEST(metadata_helpers) {
  VideoMetadata meta;
  meta.fps_num = 24000;
  meta.fps_den = 1001;
  meta.format = PixelFormat::YUV420;
  meta.sample_type = SampleType::UInt16;
  REQUIRE_NEAR(meta.fps(), 23.976023976, 1e-6);
  REQUIRE(meta.subsampling_x() == 1);
  REQUIRE(meta.subsampling_y() == 1);
  REQUIRE(meta.bytes_per_sample() == 2);
}

FIDELIS_TEST(thread_pool_parallel_for_and_exceptions) {
  for (int nt : {1, 4, 16}) {
    ThreadPool pool(nt);
    REQUIRE(pool.num_threads() == nt);
    std::vector<int> out(512, 0);
    std::atomic<bool> bad_wid{false};
    pool.parallel_for(512, [&](int idx, int wid) {
      if (wid < 0 || wid >= nt) bad_wid.store(true);
      out[static_cast<size_t>(idx)] = idx * 3 + 1;
    });
    REQUIRE(!bad_wid.load());
    for (int i = 0; i < 512; ++i) REQUIRE(out[static_cast<size_t>(i)] == i * 3 + 1);
  }

  ThreadPool pool(4);
  bool caught = false;
  try {
    pool.parallel_for(16, [](int idx, int) {
      if (idx == 7) throw std::runtime_error("boom");
    });
  } catch (const std::runtime_error&) {
    caught = true;
  }
  REQUIRE(caught);
}

FIDELIS_TEST(cpu_avx2_fma_hardware_guard) {
  REQUIRE(cpu_supports_avx2_fma());
  const std::string msg = unsupported_cpu_message();
  REQUIRE(msg.find("AVX2") != std::string::npos);
  REQUIRE(msg.find("FMA") != std::string::npos);
  for (char ch : msg) REQUIRE(static_cast<unsigned char>(ch) < 128);
}
