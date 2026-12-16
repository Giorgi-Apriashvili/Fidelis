#include "fidelis_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::pair<int, std::string> run_cmd_capture(const std::string& cmd) {
  std::string out;
  std::string wrapped = "\"" + cmd + " 2>&1\"";
  FILE* fp = _popen(wrapped.c_str(), "r");
  if (!fp) return {-1, ""};
  char buf[512];
  while (std::fgets(buf, sizeof(buf), fp)) out += buf;
  int rc = _pclose(fp);
  return {rc, out};
}

std::string read_all(const fs::path& p) {
  std::ifstream ifs(p);
  std::stringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

void write_band_test_y4m(const fs::path& p, int w, int h, int frames, bool banded_shots) {
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(static_cast<size_t>(w * h));
  const int cw = w / 2, ch = h / 2;
  std::vector<uint8_t> ubuf(static_cast<size_t>(cw * ch));
  std::vector<uint8_t> vbuf(static_cast<size_t>(cw * ch));

  uint32_t rng = 0x51A7F321u;
  auto next_tpdf = [&]() -> float {
    rng = rng * 1664525u + 1013904223u;
    const float r1 = static_cast<float>(rng >> 8) / static_cast<float>(1u << 24);
    rng = rng * 1664525u + 1013904223u;
    const float r2 = static_cast<float>(rng >> 8) / static_cast<float>(1u << 24);
    return (r1 + r2 - 1.0f) * 0.75f;
  };

  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    // Shot 0 (frames 0..7): smooth midtone luma ramp
    // Shot 1 (frames 8..15): dark shadow ramp (quantized in banded_shots, TPDF-dithered when clean)
    // Shot 2 (frames 16..23): constant-luma chroma ramp (quantized in banded_shots)
    const int shot = (f < 8) ? 0 : ((f < 16) ? 1 : 2);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(w - 1);
        float yv = 95.0f + t * 65.0f;
        if (shot == 1) {
          yv = 22.0f + (banded_shots ? (std::floor(t * 9.0f + 0.5f) / 9.0f) : t) * 42.0f;
        } else if (shot == 2) {
          yv = 120.0f;
        }
        if (!banded_shots && shot != 2) yv += next_tpdf();
        ybuf[static_cast<size_t>(y * w + x)] =
            static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
      }
    }
    for (int y = 0; y < ch; ++y) {
      for (int x = 0; x < cw; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(cw - 1);
        float u = 128.0f, v = 128.0f;
        if (shot == 2) {
          const float q = banded_shots ? (std::floor(t * 8.0f + 0.5f) / 8.0f) : t;
          u = 98.0f + q * 60.0f;
          v = 158.0f - q * 60.0f;
          if (!banded_shots) {
            u += next_tpdf();
            v += next_tpdf();
          }
        }
        ubuf[static_cast<size_t>(y * cw + x)] = static_cast<uint8_t>(std::clamp(std::lround(u), 16L, 240L));
        vbuf[static_cast<size_t>(y * cw + x)] = static_cast<uint8_t>(std::clamp(std::lround(v), 16L, 240L));
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), static_cast<std::streamsize>(ybuf.size()));
    ofs.write(reinterpret_cast<const char*>(ubuf.data()), static_cast<std::streamsize>(ubuf.size()));
    ofs.write(reinterpret_cast<const char*>(vbuf.data()), static_cast<std::streamsize>(vbuf.size()));
  }
}

}  // namespace

FIDELIS_TEST(cli_band_blind_ref_ranges_trace_and_check_integration) {
  const fs::path cli = FIDELIS_CLI_PATH;
  REQUIRE(fs::exists(cli));

  const fs::path dir = fs::temp_directory_path() / "fidelis_cli_band_e2e_test";
  fs::remove_all(dir);
  fs::create_directories(dir);

  const fs::path clean_y4m = dir / "clean_src.y4m";
  const fs::path banded_y4m = dir / "banded_enc.y4m";
  write_band_test_y4m(clean_y4m, 256, 144, 24, false);
  write_band_test_y4m(banded_y4m, 256, 144, 24, true);

  // 1. Blind mode with 2 inputs + --log + --json + --ranges <dir> + --trace <csv>
  const fs::path blind_json = dir / "blind.json";
  const fs::path blind_ranges_dir = dir / "ranges_out";
  const fs::path blind_trace = dir / "trace.csv";
  const fs::path default_log = dir / "banded_enc_fidelis_band.log";

  std::string cmd_blind = "\"" + cli.string() + "\" band \"" + banded_y4m.string() + "\" \"" +
                          clean_y4m.string() + "\" --json \"" + blind_json.string() +
                          "\" --log --ranges \"" + blind_ranges_dir.string() +
                          "\" --trace \"" + blind_trace.string() + "\" --no-progress";
  auto [rc1, out1] = run_cmd_capture(cmd_blind);
  if (rc1 != 0) std::cerr << out1 << "\n";
  REQUIRE(rc1 == 0);
  for (char ch : out1) REQUIRE(static_cast<unsigned char>(ch) < 128);
  REQUIRE(out1.find("Detected Banded Frame Ranges") != std::string::npos);
  REQUIRE(out1.find("Dark shadow luma banding") != std::string::npos);
  REQUIRE(out1.find("4:2:0 chroma gradient banding") != std::string::npos);
  std::cout << out1 << "\n";

  REQUIRE(fs::exists(default_log));
  REQUIRE(fs::exists(blind_json));
  REQUIRE(fs::exists(blind_trace));
  const fs::path banded_ranges_file = blind_ranges_dir / "banded_enc_fidelis_ranges.txt";
  const fs::path clean_ranges_file = blind_ranges_dir / "clean_src_fidelis_ranges.txt";
  REQUIRE(fs::exists(banded_ranges_file));
  REQUIRE(fs::exists(clean_ranges_file));

  const std::string rng_banded = read_all(banded_ranges_file);
  REQUIRE(rng_banded.find("8 15") != std::string::npos);
  REQUIRE(rng_banded.find("16 23") != std::string::npos);
  REQUIRE(rng_banded.find("ReplaceFramesSimple") != std::string::npos);

  const std::string rng_clean = read_all(clean_ranges_file);
  REQUIRE(rng_clean.find("no banded frame ranges") != std::string::npos);

  const std::string trace_txt = read_all(blind_trace);
  REQUIRE(trace_txt.find("input,frame,timestamp_sec,banding_score") != std::string::npos);
  REQUIRE(trace_txt.find("\"banded_enc.y4m\",8,") != std::string::npos);

  const std::string json_txt = read_all(blind_json);
  REQUIRE(json_txt.find("\"banded_ranges\"") != std::string::npos);
  REQUIRE(json_txt.find("\"frame_trace\"") != std::string::npos);

  // 2. Reference-differential mode + single ranges file + log append check
  const fs::path ref_ranges_file = dir / "intro_ranges.txt";
  const fs::path ref_json = dir / "ref.json";
  std::string cmd_ref = "\"" + cli.string() + "\" band \"" + banded_y4m.string() + "\" --ref \"" +
                        clean_y4m.string() + "\" --ranges \"" + ref_ranges_file.string() +
                        "\" --json \"" + ref_json.string() + "\" --log \"" + default_log.string() +
                        "\" --no-progress";
  auto [rc2, out2] = run_cmd_capture(cmd_ref);
  if (rc2 != 0) std::cerr << out2 << "\n";
  REQUIRE(rc2 == 0);
  REQUIRE(out2.find("Intro(M/P95)") != std::string::npos);
  REQUIRE(out2.find("[Introduced]") != std::string::npos);
  REQUIRE(out2.find("Log report appended to:") != std::string::npos);
  REQUIRE(fs::exists(ref_ranges_file));
  const std::string ref_rng = read_all(ref_ranges_file);
  REQUIRE(ref_rng.find("8 15") != std::string::npos);
  REQUIRE(ref_rng.find("16 23") != std::string::npos);

  // 3. Verify `fidelis check` shows Band column & exports introduced_banded_ranges in JSON
  const fs::path chk_json = dir / "check.json";
  std::string cmd_chk = "\"" + cli.string() + "\" check \"" + clean_y4m.string() + "\" \"" +
                        banded_y4m.string() + "\" --json \"" + chk_json.string() + "\" --no-progress";
  auto [rc3, out3] = run_cmd_capture(cmd_chk);
  if (rc3 != 0) std::cerr << out3 << "\n";
  REQUIRE(rc3 == 0);
  REQUIRE(out3.find("Band") != std::string::npos);
  const std::string chk_js = read_all(chk_json);
  REQUIRE(chk_js.find("\"banding_introduced_jnd\":") != std::string::npos);
  REQUIRE(chk_js.find("\"introduced_banded_ranges\": [{\"start_frame\":") != std::string::npos);

  fs::remove_all(dir);
}
