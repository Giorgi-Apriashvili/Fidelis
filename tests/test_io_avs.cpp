#include "fidelis/io/video_source.hpp"
#include "fidelis_test.hpp"

#include <filesystem>
#include <fstream>

using namespace fidelis::core;
using namespace fidelis::io;

namespace {

std::filesystem::path write_temp_avs(const std::string& name, const std::string& script) {
  auto p = std::filesystem::temp_directory_path() / ("fidelis_test_" + name + ".avs");
  std::ofstream ofs(p);
  ofs << script;
  return p;
}

}  // namespace

FIDELIS_TEST(avisynth_8bit_cropped_script_and_random_access) {
  REQUIRE(is_avisynth_available());
  auto avs = write_temp_avs(
      "8bit_crop",
      "ColorBarsHD(width=640, height=480)\n"
      "ConvertToYUV420(matrix=\"Rec709\")\n"
      "Crop(0, 60, -0, -60)\n"
      "Trim(0, 11)\n");

  auto src_res = open_avs_script(avs);
  REQUIRE(src_res.has_value());
  auto& src = **src_res;
  const auto& m = src.metadata();
  REQUIRE(m.width == 640);
  REQUIRE(m.height == 360);
  REQUIRE(m.num_frames == 12);
  REQUIRE(m.format == PixelFormat::YUV420);
  REQUIRE(m.bit_depth == 8);
  REQUIRE(src.is_random_access());

  PlanarFrame f0, f9;
  REQUIRE(src.read_frame(9, f9).has_value());
  REQUIRE(src.read_frame(0, f0).has_value());
  REQUIRE(f0.width() == 640);
  REQUIRE(f0.height() == 360);
  REQUIRE(f0.data(0)[10] == f9.data(0)[10]);  // Static ColorBarsHD matches across frames
  REQUIRE(!src.read_frame(12, f0).has_value());
  std::filesystem::remove(avs);
}

FIDELIS_TEST(avisynth_10bit_and_itu_frame_properties) {
  REQUIRE(is_avisynth_available());
  auto avs = write_temp_avs(
      "10bit_props",
      "BlankClip(length=5, width=160, height=96, pixel_type=\"YUV420P10\", color_yuv=$808080)\n"
      "propSet(\"_Matrix\", 1)\n"
      "propSet(\"_Transfer\", 1)\n"
      "propSet(\"_ColorRange\", 1)\n");

  auto src_res = open_avs_script(avs);
  REQUIRE(src_res.has_value());
  auto& src = **src_res;
  const auto& m = src.metadata();
  REQUIRE(m.width == 160);
  REQUIRE(m.height == 96);
  REQUIRE(m.bit_depth == 10);
  REQUIRE(m.sample_type == SampleType::UInt16);
  REQUIRE(m.matrix == ColorMatrix::BT709);
  REQUIRE(m.transfer == ColorTransfer::BT709);
  REQUIRE(m.range == ColorRange::Limited);

  PlanarFrame f;
  REQUIRE(src.read_frame(2, f).has_value());
  const auto* yrow = reinterpret_cast<const uint16_t*>(f.data(0));
  REQUIRE(yrow[0] >= 500 && yrow[0] <= 520);  // $80 << 2 = 512
  std::filesystem::remove(avs);
}

FIDELIS_TEST(avisynth_interleaved_rgb32_and_yuy2_auto_planar_conversion) {
  REQUIRE(is_avisynth_available());
  std::error_code ec;
  const auto orig_cwd = std::filesystem::current_path(ec);

  auto rgb_avs = write_temp_avs(
      "rgb32_interleaved",
      "BlankClip(length=4, width=64, height=48, color=$204080)\n");
  {
    auto src_res = open_avs_script(rgb_avs);
    REQUIRE(src_res.has_value());
    auto& src = **src_res;
    const auto& m = src.metadata();
    REQUIRE(m.width == 64);
    REQUIRE(m.height == 48);
    REQUIRE(m.format == PixelFormat::PlanarRGB);
    REQUIRE(m.bit_depth == 8);
    PlanarFrame f;
    REQUIRE(src.read_frame(0, f).has_value());
    REQUIRE(f.data(0)[0] == 0x20);
    REQUIRE(f.data(1)[0] == 0x40);
    REQUIRE(f.data(2)[0] == 0x80);
  }

  auto yuy2_avs = write_temp_avs(
      "yuy2_interleaved",
      "ColorBars(width=64, height=48, pixel_type=\"YUY2\")\nTrim(0, 3)\n");
  {
    auto src_res = open_avs_script(yuy2_avs);
    REQUIRE(src_res.has_value());
    auto& src = **src_res;
    const auto& m = src.metadata();
    REQUIRE(m.width == 64);
    REQUIRE(m.height == 48);
    REQUIRE(m.format == PixelFormat::YUV422);
    REQUIRE(m.bit_depth == 8);
    PlanarFrame f;
    REQUIRE(src.read_frame(1, f).has_value());
  }

  if (!orig_cwd.empty()) std::filesystem::current_path(orig_cwd, ec);
  std::filesystem::remove(rgb_avs, ec);
  std::filesystem::remove(yuy2_avs, ec);
}
