#include "banding_report.hpp"
#include "cli_parser.hpp"
#include "json_writer.hpp"

#include "fidelis/color/color_pipeline.hpp"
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
#define FIDELIS_VERSION "0.1.0"
#endif

using namespace fidelis;

namespace {

void print_help() {
  std::cout <<
      "Fidelis v" FIDELIS_VERSION " - Native C++23 Video Encoding Verification Suite\n\n"
      "Usage:\n"
      "  fidelis check  <source> <enc1> [enc2 ...] [options]\n"
      "  fidelis band   <input1> [input2 ...] [options]\n"
      "  fidelis info   <input>  [--decoder auto|avs|ffmpeg|y4m]\n"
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
      "  --trace <file.csv>          Export per-frame banding timeline trace CSV\n";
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
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm_local{};
#ifdef _WIN32
  localtime_s(&tm_local, &now);
#else
  localtime_r(&now, &tm_local);
#endif
  return std::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}",
                     tm_local.tm_year + 1900, tm_local.tm_mon + 1, tm_local.tm_mday,
                     tm_local.tm_hour, tm_local.tm_min, tm_local.tm_sec);
}

std::string format_human_report(const std::filesystem::path& source_path,
                                const grading::GradeSessionResult& res) {
  std::ostringstream o;
  const auto& m = res.source_meta;
  o << "=====================================================================================\n";
  o << std::format("Fidelis v{} | Source: {} ({}x{}, {:.3f} fps, {}-bit, {})\n",
                   FIDELIS_VERSION, source_path.filename().string(), m.width, m.height, m.fps(),
                   m.bit_depth, res.source_backend);
  o << std::format("Compute: {} | Content Profile: {} | Evaluated: {} frames\n",
                   res.compute_backend, metrics::grain_regime_name(res.dominant_regime),
                   res.frames_evaluated);
  o << std::format("Date: {}\n", current_local_timestamp());
  o << "=====================================================================================\n";

  for (const auto& r : res.reports) {
    for (const auto& w : r.warnings) {
      o << std::format("[WARN] [{}] {}\n", r.encode_path, w);
    }
  }

  o << std::format("\n{:<4} {:<24} {:>8}  {:<28} {:>7} {:>11} {:>6} {:>6} {:>6} {:>5}\n",
                   "Rank", "Encode", "Score", "Verdict Tier", "CVVDP",
                   "SSIMU2(M/P5)", "Grain", "Shad%", "Peak", "Band");
  o << std::string(113, '-') << "\n";

  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    std::string label = r.encode_path;
    if (label.size() > 24) label = label.substr(0, 21) + "...";
    o << std::format("#{:<3} {:<24} {:>8.2f}  {:<28} {:>7.3f} {:>5.1f}/{:<5.1f} {:>6.1f} {:>5.1f}% {:>6.2f} {:>5.2f}\n",
                     i + 1, label, r.transparency_score,
                     grading::transparency_tier_name(r.tier), r.cvvdp_jod_mean,
                     r.ssimulacra2_mean, r.ssimulacra2_p5, r.grain_fidelity_mean,
                     r.shadow_grain_retention * 100.0, r.butteraugli_peak_p99, r.banding_intro_jnd);
  }

  o << "\nWorst Scene Windows (Diagnostic Breakdown):\n";
  for (const auto& r : res.reports) {
    o << std::format("  {}\n", r.encode_path);
    int shown = 0;
    for (const auto& ww : r.worst_windows) {
      if (shown++ >= 3) break;
      o << std::format("    [{} | frames {:>5}-{:<5}] score {:>6.2f} - {}\n",
                       cli::format_timestamp(ww.start_sec), ww.start_frame, ww.end_frame,
                       ww.window_score, ww.diagnosis);
    }
  }
  return o.str();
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
    std::error_code ec;
    if (log_path.has_parent_path()) {
      std::filesystem::create_directories(log_path.parent_path(), ec);
    }
    const bool had_content =
        std::filesystem::exists(log_path, ec) && !ec && std::filesystem::file_size(log_path, ec) > 0 && !ec;
    std::ofstream ofs(log_path, std::ios::out | std::ios::app);
    if (!ofs || (had_content && !(ofs << "\n")) || !(ofs << report_text)) {
      std::cerr << "[ERROR] Failed to write log report: " << log_path.string() << "\n";
      return 1;
    }
    std::cout << (had_content ? "\nLog report appended to: " : "\nLog report written to: ")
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
    std::error_code ec;
    if (log_path.has_parent_path()) std::filesystem::create_directories(log_path.parent_path(), ec);
    const bool had_content =
        std::filesystem::exists(log_path, ec) && !ec && std::filesystem::file_size(log_path, ec) > 0 && !ec;
    std::ofstream ofs(log_path, std::ios::out | std::ios::app);
    if (!ofs || (had_content && !(ofs << "\n")) || !(ofs << report_text)) {
      std::cerr << "[ERROR] Failed to write log report: " << log_path.string() << "\n";
      return 1;
    }
    std::cout << (had_content ? "\nLog report appended to: " : "\nLog report written to: ")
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

}  // namespace

int main(int argc, char** argv) {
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
    case cli::Command::Update: return core::update::run(parsed->update_check_only);
  }
  return 0;
}
