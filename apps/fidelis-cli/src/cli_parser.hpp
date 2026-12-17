#pragma once

#include "fidelis/grading/dirty_lines_analyzer.hpp"
#include "fidelis/grading/transparency_grader.hpp"

#include <cctype>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fidelis::cli {

enum class Command { Help, Version, Check, Band, Lines, Info, Gui, Update };

struct ParsedArgs {
  Command cmd = Command::Help;
  bool update_check_only = false;
  std::filesystem::path source;
  std::optional<std::filesystem::path> ref_source;
  std::vector<std::filesystem::path> encodes;
  std::optional<std::filesystem::path> json_out;
  bool write_log = false;
  std::optional<std::filesystem::path> log_out;
  std::optional<std::filesystem::path> ranges_out;
  bool write_conditional_reader = false;
  std::optional<std::filesystem::path> conditional_reader_out;
  std::optional<std::filesystem::path> trace_out;
  double band_threshold_jnd = 1.0;
  bool no_autocrop = false;
  bool cr_bool_mode = false;
  grading::EdgeRepairPreset repair_preset = grading::EdgeRepairPreset::ContinuityFixer;
  bool no_progress = false;
  grading::GradeOptions opts;
};

inline bool is_video_or_script_path(std::string_view sv) {
  std::string ext = std::filesystem::path(sv).extension().string();
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".avs" || ext == ".vpy" || ext == ".mkv" || ext == ".mp4" ||
         ext == ".m2ts" || ext == ".ts" || ext == ".avi" || ext == ".mov" ||
         ext == ".webm" || ext == ".y4m" || ext == ".yuv";
}

inline std::filesystem::path resolve_log_path(const ParsedArgs& args) {
  const bool is_band = (args.cmd == Command::Band);
  const bool is_lines = (args.cmd == Command::Lines);
  const std::filesystem::path anchor =
      (is_band || is_lines)
          ? (args.ref_source.has_value() ? *args.ref_source
                                         : (!args.encodes.empty() ? args.encodes[0] : args.source))
          : args.source;
  const char* suffix = is_lines ? "_fidelis_lines.log"
                                : (is_band ? "_fidelis_band.log" : "_fidelis_check.log");
  const std::string default_name = anchor.stem().string() + suffix;
  if (args.log_out.has_value()) {
    const auto& p = *args.log_out;
    std::error_code ec;
    if (p.filename().empty() || std::filesystem::is_directory(p, ec)) {
      return p / default_name;
    }
    return p;
  }
  const auto dir = anchor.parent_path();
  return dir.empty() ? std::filesystem::path(default_name) : (dir / default_name);
}

inline std::expected<core::CropRect, std::string> parse_crop_rect(std::string_view s) {
  int vals[4] = {};
  std::stringstream ss{std::string(s)};
  std::string tok;
  int idx = 0;
  while (std::getline(ss, tok, ':') && idx < 4) {
    try { vals[idx++] = std::stoi(tok); }
    catch (...) { return std::unexpected("Invalid integer in --crop (expected x:y:w:h)"); }
  }
  if (idx != 4 || vals[2] <= 0 || vals[3] <= 0 || vals[0] < 0 || vals[1] < 0) {
    return std::unexpected("Invalid --crop format; expected x:y:w:h with positive w,h");
  }
  return core::CropRect{vals[0], vals[1], vals[2], vals[3]};
}

inline std::expected<ParsedArgs, std::string> parse_cli_args(int argc, char** argv) {
  ParsedArgs out;
  if (argc <= 1) return out;
  std::string_view first = argv[1];
  if (first == "-h" || first == "--help" || first == "help") { out.cmd = Command::Help; return out; }
  if (first == "-v" || first == "--version" || first == "version") { out.cmd = Command::Version; return out; }

  int i = 2;
  if (first == "check") out.cmd = Command::Check;
  else if (first == "band" || first == "banding") out.cmd = Command::Band;
  else if (first == "lines" || first == "borders" || first == "dirty-lines") out.cmd = Command::Lines;
  else if (first == "info") out.cmd = Command::Info;
  else if (first == "gui") {
    out.cmd = Command::Gui;
    for (; i < argc; ++i) out.encodes.emplace_back(argv[i]);
    return out;
  } else if (first == "update") {
    out.cmd = Command::Update;
    for (; i < argc; ++i) {
      std::string_view a = argv[i];
      if (a == "--check") out.update_check_only = true;
      else return std::unexpected(std::format("Unknown option '{}' for 'fidelis update'. Usage: fidelis update [--check]", a));
    }
    return out;
  } else return std::unexpected(std::format("Unknown command '{}'. Use 'fidelis --help'.", first));

  std::vector<std::string> pos;
  auto need_val = [&](std::string_view flag) -> std::expected<std::string_view, std::string> {
    if (i + 1 >= argc) return std::unexpected(std::format("Missing value for {}", flag));
    return std::string_view(argv[++i]);
  };

  for (; i < argc; ++i) {
    std::string_view a = argv[i];
    if (a == "--json") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.json_out = std::filesystem::path(*v);
    } else if (a == "--log") {
      out.write_log = true;
      if (i + 1 < argc) {
        std::string_view nxt(argv[i + 1]);
        if (nxt.empty()) return std::unexpected("Invalid empty path passed to --log");
        if (!nxt.starts_with("-") && !is_video_or_script_path(nxt)) {
          out.log_out = std::filesystem::path(argv[++i]);
        }
      }
    } else if (a.starts_with("--log=")) {
      std::string_view val = a.substr(6);
      if (val.empty()) return std::unexpected("Invalid empty path passed to --log=");
      out.write_log = true;
      out.log_out = std::filesystem::path(val);
    } else if (a == "--backend") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      if (*v == "auto") out.opts.backend = grading::ComputeBackendPref::Auto;
      else if (*v == "vulkan") out.opts.backend = grading::ComputeBackendPref::Vulkan;
      else if (*v == "cpu") out.opts.backend = grading::ComputeBackendPref::Cpu;
      else return std::unexpected(std::format("Invalid --backend '{}'", *v));
    } else if (a == "--decoder") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      if (*v == "auto") out.opts.decoder = io::DecoderBackend::Auto;
      else if (*v == "avs") out.opts.decoder = io::DecoderBackend::AviSynth;
      else if (*v == "ffmpeg") out.opts.decoder = io::DecoderBackend::Ffmpeg;
      else if (*v == "y4m") out.opts.decoder = io::DecoderBackend::Y4m;
      else return std::unexpected(std::format("Invalid --decoder '{}'", *v));
    } else if (a == "--start") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.opts.start_frame = std::stoi(std::string(*v));
    } else if (a == "--frames") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.opts.max_frames = std::stoi(std::string(*v));
    } else if (a == "--every") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.opts.frame_stride = std::max(1, std::stoi(std::string(*v)));
    } else if (a == "--threads") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.opts.num_threads = std::max(0, std::stoi(std::string(*v)));
    } else if (a == "--crop") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      auto cr = parse_crop_rect(*v); if (!cr) return std::unexpected(cr.error());
      out.opts.manual_crop = *cr;
    } else if (a == "--nits") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.opts.sdr_white_nits = std::stof(std::string(*v));
    } else if (a == "--ref") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.ref_source = std::filesystem::path(*v);
    } else if (a == "--threshold") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      const double thr = std::stod(std::string(*v));
      if (thr <= 0.0) return std::unexpected("Invalid --threshold value; expected positive JND float");
      out.band_threshold_jnd = thr;
    } else if (a == "--ranges") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.ranges_out = std::filesystem::path(*v);
    } else if (a == "--conditionalreader" || a == "--conditional-reader") {
      out.write_conditional_reader = true;
      if (i + 1 < argc) {
        std::string_view nxt(argv[i + 1]);
        if (nxt.empty()) return std::unexpected("Invalid empty path passed to --conditionalreader");
        if (!nxt.starts_with("-") && !is_video_or_script_path(nxt)) {
          out.conditional_reader_out = std::filesystem::path(argv[++i]);
        }
      }
    } else if (a.starts_with("--conditionalreader=") || a.starts_with("--conditional-reader=")) {
      const auto eq = a.find('=');
      std::string_view val = a.substr(eq + 1);
      if (val.empty()) return std::unexpected("Invalid empty path passed to --conditionalreader=");
      out.write_conditional_reader = true;
      out.conditional_reader_out = std::filesystem::path(val);
    } else if (a == "--trace") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      out.trace_out = std::filesystem::path(*v);
    } else if (a == "--no-autocrop") {
      out.no_autocrop = true;
    } else if (a == "--cr-bool") {
      out.cr_bool_mode = true;
    } else if (a == "--preset") {
      auto v = need_val(a); if (!v) return std::unexpected(v.error());
      if (*v == "continuity" || *v == "continuityfixer" || *v == "edgefixer") {
        out.repair_preset = grading::EdgeRepairPreset::ContinuityFixer;
      } else if (*v == "balance" || *v == "balanceborders") {
        out.repair_preset = grading::EdgeRepairPreset::BalanceBorders;
      } else if (*v == "fillmargins" || *v == "fill") {
        out.repair_preset = grading::EdgeRepairPreset::FillMargins;
      } else {
        return std::unexpected(std::format("Invalid --preset '{}' (expected continuity|balance|fillmargins)", *v));
      }
    } else if (a == "--no-progress") {
      out.no_progress = true;
    } else if (a.starts_with("--")) {
      return std::unexpected(std::format("Unknown option '{}'", a));
    } else {
      pos.emplace_back(a);
    }
  }

  if (out.cmd == Command::Info) {
    if (pos.size() != 1) return std::unexpected("Usage: fidelis info <input>");
    out.source = pos[0];
  } else if (out.cmd == Command::Check) {
    if (pos.size() < 2) return std::unexpected("Usage: fidelis check <source> <enc1> [enc2 ...]");
    out.source = pos[0];
    for (size_t k = 1; k < pos.size(); ++k) out.encodes.emplace_back(pos[k]);
  } else if (out.cmd == Command::Band) {
    if (pos.empty()) return std::unexpected("Usage: fidelis band <input1> [input2 ...] [--ref <source>]");
    for (const auto& p : pos) out.encodes.emplace_back(p);
  } else if (out.cmd == Command::Lines) {
    if (pos.empty()) return std::unexpected("Usage: fidelis lines <input1> [input2 ...] [options]");
    for (const auto& p : pos) out.encodes.emplace_back(p);
  }
  return out;
}

}  // namespace fidelis::cli
