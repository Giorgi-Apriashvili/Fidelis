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

void write_lines_y4m(const fs::path& p, int w, int h, int frames, bool dirty, int bar_px) {
  std::ofstream ofs(p, std::ios::binary);
  ofs << "YUV4MPEG2 W" << w << " H" << h << " F24:1 Ip A1:1 C420mpeg2\n";
  std::vector<uint8_t> ybuf(static_cast<size_t>(w * h));
  const int cw = w / 2, ch = h / 2;
  std::vector<uint8_t> uv(static_cast<size_t>(cw * ch), 128);

  for (int f = 0; f < frames; ++f) {
    ofs << "FRAME\n";
    for (int y = 0; y < h; ++y) {
      const bool matte = (bar_px > 0) && (y < bar_px || y >= h - bar_px);
      for (int x = 0; x < w; ++x) {
        float yv = matte ? 16.0f : (115.0f + 45.0f * static_cast<float>(x) / static_cast<float>(w));
        if (dirty && !matte && f >= 4 && f <= 11) {
          if (y == bar_px || y == h - bar_px - 1) yv = 60.0f;
        }
        ybuf[static_cast<size_t>(y * w + x)] =
            static_cast<uint8_t>(std::clamp(std::lround(yv), 16L, 235L));
      }
    }
    ofs.write(reinterpret_cast<const char*>(ybuf.data()), static_cast<std::streamsize>(ybuf.size()));
    ofs.write(reinterpret_cast<const char*>(uv.data()), static_cast<std::streamsize>(uv.size()));
    ofs.write(reinterpret_cast<const char*>(uv.data()), static_cast<std::streamsize>(uv.size()));
  }
}

}  // namespace

FIDELIS_TEST(cli_lines_e2e_letterbox_exports_and_presets) {
  const fs::path tmp = fs::temp_directory_path() / "fidelis_cli_lines_e2e";
  fs::remove_all(tmp);
  fs::create_directories(tmp);

  const fs::path dirty_y4m = tmp / "dirty_lb.y4m";
  const fs::path clean_y4m = tmp / "fixed_lb.y4m";
  write_lines_y4m(dirty_y4m, 320, 180, 16, true, 24);
  write_lines_y4m(clean_y4m, 320, 180, 16, false, 24);

  const fs::path json_out = tmp / "lines.json";
  const fs::path trace_out = tmp / "trace.csv";
  const fs::path ranges_dir = tmp / "ranges_out";
  const fs::path cr_dir = tmp / "cr_out";
  const fs::path log_out = tmp / "lines.log";

  const std::string cmd = std::string("\"") + FIDELIS_CLI_PATH + "\" lines \"" + dirty_y4m.string() +
                          "\" \"" + clean_y4m.string() + "\" --preset balance --backend cpu --no-progress" +
                          " --json \"" + json_out.string() + "\" --trace \"" + trace_out.string() +
                          "\" --ranges \"" + ranges_dir.string() + "\" --conditionalreader \"" + cr_dir.string() +
                          "\" --log \"" + log_out.string() + "\"";
  auto [rc, out] = run_cmd_capture(cmd);
  REQUIRE(rc == 0);
  REQUIRE(out.find("Dirty-Lines Analysis") != std::string::npos);
  REQUIRE(out.find("Crop(0, 24, -0, -24)") != std::string::npos);
  REQUIRE(out.find("BalanceBorders(") != std::string::npos);

  const auto pos_clean = out.find("#1   fixed_lb.y4m");
  const auto pos_dirty = out.find("#2   dirty_lb.y4m");
  REQUIRE(pos_clean != std::string::npos && pos_dirty != std::string::npos && pos_clean < pos_dirty);

  const std::string cr = read_all(cr_dir / "dirty_lb_fidelis_lines_conditionalreader.txt");
  REQUIRE(cr.find("Type int\nDefault 0\n") != std::string::npos);
  REQUIRE(cr.find("ConditionalSelect(\"dl\", last") != std::string::npos);
  REQUIRE(cr.find("R 4 11 1\n") != std::string::npos);

  const std::string rg = read_all(ranges_dir / "dirty_lb_fidelis_lines_ranges.txt");
  REQUIRE(rg.find("4 11   #") != std::string::npos);

  const std::string js = read_all(json_out);
  REQUIRE(js.find("\"tool\": \"lines\"") != std::string::npos);
  REQUIRE(js.find("\"repair_preset\": \"BalanceBorders\"") != std::string::npos);
  REQUIRE(js.find("\"recommended_crop\": {\"x\": 0, \"y\": 24, \"width\": 320, \"height\": 132}") != std::string::npos);

  const std::string csv = read_all(trace_out);
  REQUIRE(csv.find("dirty_lb.y4m,4,") != std::string::npos);

  // Running a second time appends cleanly to existing log file
  const size_t first_log_sz = read_all(log_out).size();
  auto [rc2, out2] = run_cmd_capture(std::string("\"") + FIDELIS_CLI_PATH + "\" borders \"" + clean_y4m.string() +
                                     "\" --no-autocrop --backend cpu --no-progress --log \"" + log_out.string() + "\"");
  REQUIRE(rc2 == 0);
  REQUIRE(out2.find("Auto-Crop: Off") != std::string::npos);
  const std::string log2 = read_all(log_out);
  REQUIRE(log2.size() > first_log_sz + 400);
  REQUIRE(log2.find("Auto-Crop: Off") != std::string::npos);

  fs::remove_all(tmp);
}
