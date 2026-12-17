#include "banding_report.hpp"
#include "cli_parser.hpp"
#include "json_writer.hpp"
#include "lines_runner.hpp"

#include "fidelis/color/color_pipeline.hpp"
#include "fidelis/core/hardware_check.hpp"
#include "fidelis/core/update.hpp"
#include "fidelis/io/video_source.hpp"
#include "fidelis/metrics/grain_texture.hpp"

#include <chrono>
#include <ctime>
#include <format>
#include <fstream>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef FIDELIS_VERSION
#define FIDELIS_VERSION "1.1.0"
#endif

using namespace fidelis;

namespace {

void print_help() {
  std::cout <<
      "Fidelis v" FIDELIS_VERSION " - Native C++23 Video Encoding Verification Suite\n\n"
      "Usage:\n"
      "  fidelis check  <source> <enc1> [enc2 ...] [options]\n"
      "  fidelis band   <input1> [input2 ...] [options]\n"
      "  fidelis lines  <input1> [input2 ...] [options]\n"
      "  fidelis info   <input>  [--decoder auto|avs|ffmpeg|y4m]\n"
      "  fidelis gui    [file1 file2 ...]\n"
      "  fidelis update [--check]\n\n"
      "Common Options:\n"
      "  --json <file>               Export structured metrics, ranges & worst scenes to JSON\n"
      "  --log [file]                Write human-readable log (appends if file exists)\n"
      "  --backend <auto|vulkan|cpu> Compute backend (default: auto)\n"
      "  --decoder <auto|avs|ffmpeg> Container decoder preference (default: auto)\n"
      "  --start <frame>             Start frame index (default: 0)\n"
      "  --frames <count>            Maximum frames to evaluate (default: all)\n"
      "  --every <stride>            Evaluate every Nth frame (default: 1)\n"
      "  --threads <N>               Worker thread count (default: 0 = all CPU threads)\n"
      "  --crop <x:y:w:h>            Manual crop override (default: auto-detect)\n"
      "  --nits <float>              SDR reference white luminance (default: 100.0)\n"
      "  --no-progress               Disable interactive progress line\n\n"
      "Banding Options (fidelis band):\n"
      "  --ref <source>              Compare against reference to isolate encoder-introduced banding\n"
      "  --threshold <jnd>           Frame-range detection threshold in JND (default: 1.00)\n"
      "  --ranges <file|dir>         Export [start end] + severity table (AviSynth ReplaceFramesSimple compatible)\n"
      "  --conditionalreader [path]  Export AviSynth+ ConditionalReader bool file(s) (Type Bool / R start end True)\n"
      "  --trace <file.csv>          Export per-frame banding timeline trace CSV\n\n"
      "Dirty-Lines Options (fidelis lines / fidelis borders):\n"
      "  --threshold <jnd>           Border discontinuity threshold in JND (default: 1.00)\n"
      "  --no-autocrop               Inspect outer frame edges directly without letterbox detection\n"
      "  --preset <continuity|balance|fillmargins>\n"
      "                              AviSynth+ repair preset (default: continuity)\n"
      "  --ranges <file|dir>         Export [start end] ranges (AviSynth ReplaceFramesSimple compatible)\n"
      "  --conditionalreader [path]  Export AviSynth+ ConditionalReader multi-slot file (Type int / Default 0)\n"
      "  --cr-bool                   Use single-filter Type Bool mode for --conditionalreader\n"
      "  --trace <file.csv>          Export per-frame border severity & active crop CSV\n";
}

const char* matrix_name(core::ColorMatrix m) {
  switch (m) {
    case core::ColorMatrix::BT709: return "BT.709";
    case core::ColorMatrix::BT601: return "BT.601";
    case core::ColorMatrix::BT2020_NCL: return "BT.2020";
    case core::ColorMatrix::IdentityRGB: return "RGB";
    default: return "Auto (BT.709/601)";
  }
}

int run_info(const cli::ParsedArgs& args) {
  auto src = io::open_video_source(args.source, args.opts.decoder);
  if (!src.has_value()) {
    std::cerr << "[ERROR] " << src.error() << "\n";
    return 1;
  }
  const auto& m = (*src)->metadata();
  core::PlanarFrame f0;
  color::Image3F rgb;
  std::string regime_str = "Unknown";
  double sigma = 0.0;
  if ((*src)->read_frame(0, f0).has_value()) {
    color::convert_to_linear_rgb(f0, m, rgb);
    auto pre = metrics::precompute_grain_source(rgb);
    regime_str = metrics::grain_regime_name(pre.regime);
    sigma = pre.source_grain_sigma;
  }
  std::cout << std::format("Input:   {}\n", args.source.string());
  std::cout << std::format("Backend: {}\n", (*src)->backend_description());
  std::cout << std::format("Video:   {}x{} @ {:.3f} fps ({} frames, {}-bit)\n",
                           m.width, m.height, m.fps(), m.num_frames, m.bit_depth);
  std::cout << std::format("Color:   {} / {}\n", matrix_name(m.matrix),
                           m.range == core::ColorRange::Full ? "Full" : "Limited");
  std::cout << std::format("Profile: {} (grain sigma={:.5f})\n", regime_str, sigma);
  return 0;
}

std::string current_local_timestamp() {
  return grading::current_local_timestamp();
}

std::string format_human_report(const std::filesystem::path& source_path,
                                const grading::GradeSessionResult& res) {
  return grading::format_check_human_report(source_path.filename().string(), res, current_local_timestamp());
}

int run_check(cli::ParsedArgs& args) {
  if (!args.no_progress) {
    args.opts.on_progress = [](int done, int total, double fps) {
      const double pct = total > 0 ? (100.0 * done / total) : 100.0;
      const double eta = (fps > 0.01 && total > done) ? (total - done) / fps : 0.0;
      std::cerr << std::format("\r[Fidelis] Frame {}/{} ({:5.1f}%) | {:5.1f} fps | ETA {:02d}:{:02d}   ",
                               done, total, pct, fps,
                               static_cast<int>(eta) / 60, static_cast<int>(eta) % 60)
                << std::flush;
    };
  }

  auto res = grading::grade_encode_files(args.source, args.encodes, args.opts);
  if (!args.no_progress) std::cerr << "\r" << std::string(78, ' ') << "\r";
  if (!res.has_value()) {
    std::cerr << "[ERROR] " << res.error() << "\n";
    return 1;
  }

  const std::string report_text = format_human_report(args.source, *res);
  std::cout << report_text;

  if (args.write_log) {
    const auto log_path = cli::resolve_log_path(args);
    bool appended = false;
    auto ok = grading::append_log_report_file(log_path, report_text, appended);
    if (!ok) {
      std::cerr << "[ERROR] " << ok.error() << "\n";
      return 1;
    }
    std::cout << (appended ? "\nLog report appended to: " : "\nLog report written to: ")
              << log_path.string() << "\n";
  }

  if (args.json_out.has_value()) {
    if (!cli::write_session_json(*args.json_out, args.source.string(), *res)) {
      std::cerr << "[ERROR] Failed to write JSON report: " << args.json_out->string() << "\n";
      return 1;
    }
    std::cout << "\nJSON report written to: " << args.json_out->string() << "\n";
  }
  return 0;
}

int run_band(cli::ParsedArgs& args) {
  grading::BandingOptions bo;
  bo.backend = args.opts.backend;
  bo.decoder = args.opts.decoder;
  bo.manual_crop = args.opts.manual_crop;
  bo.start_frame = args.opts.start_frame;
  bo.max_frames = args.opts.max_frames;
  bo.frame_stride = args.opts.frame_stride;
  bo.num_threads = args.opts.num_threads;
  bo.sdr_white_nits = args.opts.sdr_white_nits;
  bo.range_threshold_jnd = args.band_threshold_jnd;
  bo.keep_frame_trace = args.trace_out.has_value();

  if (!args.no_progress) {
    bo.on_progress = [](int done, int total, double fps) {
      const double pct = total > 0 ? (100.0 * done / total) : 100.0;
      const double eta = (fps > 0.01 && total > done) ? (total - done) / fps : 0.0;
      std::cerr << std::format("\r[Fidelis Band] Frame {}/{} ({:5.1f}%) | {:5.1f} fps | ETA {:02d}:{:02d}   ",
                               done, total, pct, fps,
                               static_cast<int>(eta) / 60, static_cast<int>(eta) % 60)
                << std::flush;
    };
  }

  auto res = grading::analyze_banding_files(args.ref_source, args.encodes, bo);
  if (!args.no_progress) std::cerr << "\r" << std::string(82, ' ') << "\r";
  if (!res.has_value()) {
    std::cerr << "[ERROR] " << res.error() << "\n";
    return 1;
  }

  const std::string report_text = cli::format_banding_human_report(*res, current_local_timestamp());
  std::cout << report_text;

  if (args.write_log) {
    const auto log_path = cli::resolve_log_path(args);
    bool appended = false;
    auto ok = grading::append_log_report_file(log_path, report_text, appended);
    if (!ok) {
      std::cerr << "[ERROR] " << ok.error() << "\n";
      return 1;
    }
    std::cout << (appended ? "\nLog report appended to: " : "\nLog report written to: ")
              << log_path.string() << "\n";
  }

  if (args.ranges_out.has_value()) {
    auto written = cli::write_banding_ranges(*args.ranges_out, *res);
    if (!written.has_value()) {
      std::cerr << "[ERROR] " << written.error() << "\n";
      return 1;
    }
    for (const auto& p : *written) {
      std::cout << "\nBanded frame ranges written to: " << p.string() << "\n";
    }
  }

  if (args.write_conditional_reader) {
    auto written = cli::write_banding_conditional_reader(args.conditional_reader_out, args.encodes, *res);
    if (!written.has_value()) {
      std::cerr << "[ERROR] " << written.error() << "\n";
      return 1;
    }
    for (const auto& p : *written) {
      std::cout << "\nConditionalReader file written to: " << p.string() << "\n";
    }
  }

  if (args.trace_out.has_value()) {
    if (!cli::write_banding_trace_csv(*args.trace_out, *res)) {
      std::cerr << "[ERROR] Failed to write trace CSV: " << args.trace_out->string() << "\n";
      return 1;
    }
    std::cout << "\nFrame trace CSV written to: " << args.trace_out->string() << "\n";
  }

  if (args.json_out.has_value()) {
    if (!cli::write_banding_json(*args.json_out, *res, bo.keep_frame_trace)) {
      std::cerr << "[ERROR] Failed to write JSON report: " << args.json_out->string() << "\n";
      return 1;
    }
    std::cout << "\nJSON report written to: " << args.json_out->string() << "\n";
  }
  return 0;
}

int run_gui(const cli::ParsedArgs& args) {
#ifndef _WIN32
  (void)args;
  std::cerr << "[ERROR] `fidelis gui` is currently available on Windows only.\n";
  return 1;
#else
  const auto self = core::update::self_exe_path();
  auto gui_exe = self.parent_path() / "fidelis-gui.exe";
  std::error_code ec;
  if (!std::filesystem::exists(gui_exe, ec)) {
    const auto dev_gui = self.parent_path().parent_path() / "fidelis-gui" / "fidelis-gui.exe";
    if (std::filesystem::exists(dev_gui, ec)) gui_exe = dev_gui;
  }
  if (!std::filesystem::exists(gui_exe, ec)) {
    std::cerr << "[ERROR] Could not find fidelis-gui.exe next to fidelis.exe (" << gui_exe.string() << ")\n";
    return 1;
  }
  std::wstring cmd = L"\"" + gui_exe.native() + L"\"";
  for (const auto& p : args.encodes) {
    cmd += L" \"" + p.native() + L"\"";
  }
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
    std::cerr << "[ERROR] Failed to launch fidelis-gui.exe (Win32 error " << GetLastError() << ")\n";
    return 1;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return 0;
#endif
}

}  // namespace

int main(int argc, char** argv) {
  core::verify_cpu_or_exit();
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
#endif
  core::update::clean_up_at_start();
  auto parsed = cli::parse_cli_args(argc, argv);
  if (!parsed.has_value()) {
    std::cerr << "[ERROR] " << parsed.error() << "\n";
    return 2;
  }
  switch (parsed->cmd) {
    case cli::Command::Help: print_help(); return 0;
    case cli::Command::Version: std::cout << "Fidelis " FIDELIS_VERSION "\n"; return 0;
    case cli::Command::Info: return run_info(*parsed);
    case cli::Command::Check: return run_check(*parsed);
    case cli::Command::Band: return run_band(*parsed);
    case cli::Command::Lines: return cli::run_lines(*parsed);
    case cli::Command::Gui: return run_gui(*parsed);
    case cli::Command::Update: return core::update::run(parsed->update_check_only);
  }
  return 0;
}
