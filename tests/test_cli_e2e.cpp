#include "fidelis_test.hpp"

#include <cstdio>
#include <cstdlib>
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

double extract_score_for_encode(const std::string& json, const std::string& enc_name) {
  auto pos = json.find("\"" + enc_name + "\"");
  if (pos == std::string::npos) return -1.0;
  auto sc = json.find("\"transparency_score\":", pos);
  if (sc == std::string::npos) return -1.0;
  return std::stod(json.substr(sc + 21));
}

void write_grainy_letterbox_y4m(const fs::path& p, int w, int h, int frames, int bar) {
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(w * h), cbuf((w / 2) * (h / 2), 128);
  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    uint32_t st = 777u + static_cast<uint32_t>(f) * 3571u;
    for (int y = 0; y < h; ++y) {
      bool is_bar = (y < bar || y >= h - bar);
      for (int x = 0; x < w; ++x) {
        if (is_bar) {
          ybuf[y * w + x] = 16;
        } else {
          int ay = y - bar;
          int blk = (((x + f * 3) / 24 + ay / 24) & 1) ? 55 : 135;
          st = st * 1664525u + 1013904223u;
          int grain = static_cast<int>((st >> 16) % 21) - 10;
          int v = std::clamp(blk + (x / 8) + grain, 16, 235);
          ybuf[y * w + x] = static_cast<uint8_t>(v);
        }
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), ybuf.size());
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), cbuf.size());
    ofs.write(reinterpret_cast<const char*>(cbuf.data()), cbuf.size());
  }
}

}  // namespace

FIDELIS_TEST(cli_e2e_avs_source_vs_three_mkv_encodes_and_autocrop) {
  const fs::path cli = FIDELIS_CLI_PATH;
  REQUIRE(fs::exists(cli));

  const fs::path dir = fs::temp_directory_path() / "fidelis_cli_e2e_test";
  fs::remove_all(dir);
  fs::create_directories(dir);

  const fs::path src_y4m = dir / "source_uncropped.y4m";
  const fs::path src_mkv = dir / "source_uncropped.mkv";
  const fs::path src_avs = dir / "source.avs";
  const fs::path enc_hi = dir / "enc_high.mkv";
  const fs::path enc_mid = dir / "enc_mid.mkv";
  const fs::path enc_lo = dir / "enc_low.mkv";
  const fs::path rep_json = dir / "report.json";
  const fs::path rep_auto = dir / "report_auto.json";

  write_grainy_letterbox_y4m(src_y4m, 320, 240, 14, 24);

  auto enc_cmd = [&](const std::string& args) {
    REQUIRE(std::system(("ffmpeg -y -v error -i \"" + src_y4m.string() + "\" " + args).c_str()) == 0);
  };
  enc_cmd("-c:v libx264 -crf 0 -pix_fmt yuv420p \"" + src_mkv.string() + "\"");
  enc_cmd("-vf crop=320:192:0:24 -c:v libx264 -crf 10 -tune grain -pix_fmt yuv420p \"" + enc_hi.string() + "\"");
  enc_cmd("-vf crop=320:192:0:24 -c:v libx264 -crf 24 -pix_fmt yuv420p \"" + enc_mid.string() + "\"");
  enc_cmd("-vf crop=320:192:0:24 -c:v libx264 -crf 38 -pix_fmt yuv420p \"" + enc_lo.string() + "\"");

  // Realistic pre-encode AviSynth+ script cropping source MKV
  {
    std::ofstream avs(src_avs);
    avs << "BSSource(\"" << src_mkv.filename().string() << "\", cachemode=0)\n";
    avs << "Crop(0, 24, -0, -24)\n";
  }

  // 0. Verify --help output is pure 7-bit ASCII (no CP437 mojibake on Windows consoles)
  auto [rc_help, out_help] = run_cmd_capture("\"" + cli.string() + "\" --help");
  REQUIRE(rc_help == 0);
  for (char ch : out_help) REQUIRE(static_cast<unsigned char>(ch) < 128);

  // 1. Test `fidelis info source.avs` (falls back to built-in ColorBarsHD + cropped MKV when BestSource is absent)
  fs::path check_src = src_avs;
  auto [rc_info, out_info] = run_cmd_capture("\"" + cli.string() + "\" info \"" + src_avs.string() + "\"");
  if (rc_info == 0) {
    REQUIRE(out_info.find("320x192") != std::string::npos);
    REQUIRE(out_info.find("AviSynth+") != std::string::npos);
  } else {
    const fs::path info_avs = dir / "info_builtin.avs";
    {
      std::ofstream avs(info_avs);
      avs << "ColorBarsHD(width=320, height=240)\nConvertToYUV420(matrix=\"Rec709\")\nCrop(0, 24, -0, -24)\nTrim(0, 13)\n";
    }
    auto [rc_bi, out_bi] = run_cmd_capture("\"" + cli.string() + "\" info \"" + info_avs.string() + "\"");
    REQUIRE(rc_bi == 0);
    REQUIRE(out_bi.find("320x192") != std::string::npos);
    REQUIRE(out_bi.find("AviSynth+") != std::string::npos);

    const fs::path src_cropped = dir / "source_cropped.mkv";
    enc_cmd("-vf crop=320:192:0:24 -c:v libx264 -crf 0 -pix_fmt yuv420p \"" + src_cropped.string() + "\"");
    check_src = src_cropped;
  }

  // 2. Test `fidelis check <source> enc_mid.mkv enc_high.mkv enc_low.mkv --json report.json --log`
  const fs::path default_log = dir / (check_src.stem().string() + "_fidelis_check.log");
  const std::string expected_header = std::string("Fidelis v") + FIDELIS_VERSION + " | Source: " + check_src.filename().string();
  std::string check_cmd = "\"" + cli.string() + "\" check \"" + check_src.string() + "\" \"" +
                          enc_mid.string() + "\" \"" + enc_hi.string() + "\" \"" +
                          enc_lo.string() + "\" --json \"" + rep_json.string() + "\" --log --no-progress";
  auto [rc_chk, out_chk] = run_cmd_capture(check_cmd);
  if (rc_chk != 0) std::cerr << out_chk << "\n";
  REQUIRE(rc_chk == 0);
  REQUIRE(fs::exists(rep_json));
  REQUIRE(fs::exists(default_log));
  for (char ch : out_chk) REQUIRE(static_cast<unsigned char>(ch) < 128);
  std::cout << out_chk << "\n";

  {
    std::ifstream lfs(default_log);
    std::stringstream lbuf;
    lbuf << lfs.rdbuf();
    std::string log_txt = lbuf.str();
    REQUIRE(log_txt.find(expected_header) != std::string::npos);
    REQUIRE(log_txt.find("Date: ") != std::string::npos);
    REQUIRE(log_txt.find("Worst Scene Windows (Diagnostic Breakdown):") != std::string::npos);
    REQUIRE(log_txt.find("enc_high.mkv") != std::string::npos);
    for (char ch : log_txt) REQUIRE(static_cast<unsigned char>(ch) < 128);
  }

  // 2b. Verify running --log again appends to the existing default log rather than overwriting
  std::string append_cmd = "\"" + cli.string() + "\" check \"" + check_src.string() + "\" \"" +
                           enc_hi.string() + "\" --log --no-progress";
  auto [rc_app, out_app] = run_cmd_capture(append_cmd);
  REQUIRE(rc_app == 0);
  REQUIRE(out_app.find("Log report appended to:") != std::string::npos);
  {
    std::ifstream lfs(default_log);
    std::stringstream lbuf;
    lbuf << lfs.rdbuf();
    std::string log_txt = lbuf.str();
    size_t first = log_txt.find(expected_header);
    REQUIRE(first != std::string::npos);
    size_t second = log_txt.find(expected_header, first + 1);
    REQUIRE(second != std::string::npos);
    REQUIRE(log_txt.find("enc_low.mkv") != std::string::npos);  // Preserved from first run
    for (char ch : log_txt) REQUIRE(static_cast<unsigned char>(ch) < 128);
  }

  std::string js;
  {
    std::ifstream ifs(rep_json);
    std::stringstream buf;
    buf << ifs.rdbuf();
    js = buf.str();
  }
  double s_hi = extract_score_for_encode(js, "enc_high.mkv");
  double s_mid = extract_score_for_encode(js, "enc_mid.mkv");
  double s_lo = extract_score_for_encode(js, "enc_low.mkv");
  REQUIRE(s_hi > 93.0);
  REQUIRE(s_hi > s_mid + 12.0);
  REQUIRE(s_mid > s_lo + 15.0);
  REQUIRE(s_lo < 50.0);

  // 3. Test uncropped letterboxed source.mkv vs cropped enc_high.mkv (auto-crop warning + custom --log path!)
  const fs::path custom_log = dir / "logs" / "custom_check.log";
  std::string auto_cmd = "\"" + cli.string() + "\" check \"" + src_mkv.string() + "\" \"" +
                         enc_hi.string() + "\" --json \"" + rep_auto.string() + "\" --log \"" +
                         custom_log.string() + "\" --no-progress";
  auto [rc_auto, out_auto] = run_cmd_capture(auto_cmd);
  REQUIRE(rc_auto == 0);
  REQUIRE(out_auto.find("[WARN]") != std::string::npos);
  REQUIRE(out_auto.find("auto-cropped") != std::string::npos);
  REQUIRE(fs::exists(custom_log));
  {
    std::ifstream lfs2(custom_log);
    std::stringstream lbuf2;
    lbuf2 << lfs2.rdbuf();
    std::string log_txt2 = lbuf2.str();
    REQUIRE(log_txt2.find("[WARN]") != std::string::npos);
    REQUIRE(log_txt2.find("auto-cropped") != std::string::npos);
    REQUIRE(log_txt2.find("Worst Scene Windows") != std::string::npos);
  }

  double s_hi_auto = -1.0;
  {
    std::ifstream ifs2(rep_auto);
    std::stringstream buf2;
    buf2 << ifs2.rdbuf();
    s_hi_auto = extract_score_for_encode(buf2.str(), "enc_high.mkv");
  }
  REQUIRE_NEAR(s_hi_auto, s_hi, 2.0);

  // 4. Verify explicit --decoder ffmpeg MKV grading works end-to-end across batches
  std::string ff_cmd = "\"" + cli.string() + "\" check \"" + src_mkv.string() + "\" \"" +
                       enc_hi.string() + "\" --decoder ffmpeg --no-progress";
  auto [rc_ff, out_ff] = run_cmd_capture(ff_cmd);
  if (rc_ff != 0) std::cerr << out_ff << "\n";
  REQUIRE(rc_ff == 0);
  REQUIRE(out_ff.find("FFmpeg Stream") != std::string::npos);

  fs::remove_all(dir);
}
