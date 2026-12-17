#pragma once

#include "cli_parser.hpp"
#include "fidelis/grading/dirty_lines_analyzer.hpp"
#include "fidelis/grading/dirty_lines_export.hpp"
#include "fidelis/grading/report_format.hpp"

#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fidelis::cli {

inline std::expected<std::vector<std::filesystem::path>, std::string> write_lines_ranges_files(
    const std::filesystem::path& out_path,
    const grading::DirtyLinesSessionResult& sess) {
  std::vector<std::filesystem::path> written;
  std::error_code ec;
  const bool is_dir = (sess.reports.size() > 1) ||
                      out_path.filename().empty() ||
                      std::filesystem::is_directory(out_path, ec) ||
                      (!out_path.has_extension() && !std::filesystem::exists(out_path, ec));
  if (is_dir) std::filesystem::create_directories(out_path, ec);

  for (const auto& r : sess.reports) {
    const std::filesystem::path dst =
        is_dir ? (out_path / (std::filesystem::path(r.input_path).stem().string() + "_fidelis_lines_ranges.txt"))
               : out_path;
    if (dst.has_parent_path()) std::filesystem::create_directories(dst.parent_path(), ec);
    std::ofstream ofs(dst);
    if (!ofs) return std::unexpected("Failed to write dirty-lines ranges file: " + dst.string());
    ofs << grading::format_lines_replace_frames_text(r, sess);
    written.push_back(dst);
  }
  return written;
}

inline std::expected<std::vector<std::filesystem::path>, std::string> write_lines_cr_files(
    const std::optional<std::filesystem::path>& out_opt,
    const grading::DirtyLinesSessionResult& sess,
    const grading::DirtyLinesCrConfig& cr_cfg) {
  std::vector<std::filesystem::path> written;
  std::error_code ec;
  const bool explicit_path = out_opt.has_value();
  const bool explicit_dir = explicit_path &&
                            ((sess.reports.size() > 1) || out_opt->filename().empty() ||
                             std::filesystem::is_directory(*out_opt, ec) ||
                             (!out_opt->has_extension() && !std::filesystem::exists(*out_opt, ec)));
  if (explicit_dir) std::filesystem::create_directories(*out_opt, ec);

  for (const auto& r : sess.reports) {
    const std::filesystem::path src_p(r.input_path);
    const std::string def_name = src_p.stem().string() + "_fidelis_lines_conditionalreader.txt";
    std::filesystem::path dst;
    if (!explicit_path) {
      dst = src_p.parent_path().empty() ? std::filesystem::path(def_name) : (src_p.parent_path() / def_name);
    } else if (explicit_dir) {
      dst = *out_opt / def_name;
    } else {
      dst = *out_opt;
    }
    if (dst.has_parent_path()) std::filesystem::create_directories(dst.parent_path(), ec);
    std::ofstream ofs(dst);
    if (!ofs) return std::unexpected("Failed to write ConditionalReader file: " + dst.string());
    ofs << grading::format_lines_conditional_reader_text(r, sess, cr_cfg, dst.filename().string());
    written.push_back(dst);
  }
  return written;
}

inline int run_lines(ParsedArgs& args) {
  grading::DirtyLinesOptions lo;
  lo.backend = args.opts.backend;
  lo.decoder = args.opts.decoder;
  lo.auto_crop = !args.no_autocrop;
  lo.manual_crop = args.opts.manual_crop;
  lo.start_frame = args.opts.start_frame;
  lo.max_frames = args.opts.max_frames;
  lo.frame_stride = args.opts.frame_stride;
  lo.num_threads = args.opts.num_threads;
  lo.sdr_white_nits = args.opts.sdr_white_nits;
  lo.range_threshold_jnd = args.band_threshold_jnd;
  lo.keep_frame_trace = args.trace_out.has_value();

  if (!args.no_progress) {
    lo.on_progress = [](int done, int total, double fps) {
      const double pct = total > 0 ? (100.0 * done / total) : 100.0;
      const double eta = (fps > 0.01 && total > done) ? (total - done) / fps : 0.0;
      std::cerr << std::format("\r[Fidelis Lines] Frame {}/{} ({:5.1f}%) | {:5.1f} fps | ETA {:02d}:{:02d}   ",
                               done, total, pct, fps,
                               static_cast<int>(eta) / 60, static_cast<int>(eta) % 60)
                << std::flush;
    };
  }

  auto res = grading::analyze_dirty_lines_files(args.encodes, lo);
  if (!args.no_progress) std::cerr << "\r" << std::string(78, ' ') << "\r";
  if (!res.has_value()) {
    std::cerr << "[ERROR] " << res.error() << "\n";
    return 1;
  }

  const std::string report_text =
      grading::format_lines_human_report(*res, args.repair_preset, grading::current_local_timestamp());
  std::cout << report_text;

  if (args.write_log) {
    const auto log_path = resolve_log_path(args);
    bool appended = false;
    auto ok = grading::append_log_report_file(log_path, report_text, appended);
    if (!ok.has_value()) {
      std::cerr << "[ERROR] " << ok.error() << "\n";
      return 1;
    }
    std::cout << (appended ? "\nHuman-readable log appended to: " : "\nHuman-readable log written to: ")
              << log_path.string() << "\n";
  }

  if (args.ranges_out.has_value()) {
    auto w = write_lines_ranges_files(*args.ranges_out, *res);
    if (!w.has_value()) { std::cerr << "[ERROR] " << w.error() << "\n"; return 1; }
    for (const auto& p : *w) std::cout << "\nDirty-lines frame ranges written to: " << p.string() << "\n";
  }

  if (args.write_conditional_reader) {
    grading::DirtyLinesCrConfig cr_cfg;
    cr_cfg.use_int_mode = !args.cr_bool_mode;
    cr_cfg.variable_name = cr_cfg.use_int_mode ? "dl" : "HasDirtyLines";
    cr_cfg.preset = args.repair_preset;
    auto w = write_lines_cr_files(args.conditional_reader_out, *res, cr_cfg);
    if (!w.has_value()) { std::cerr << "[ERROR] " << w.error() << "\n"; return 1; }
    for (const auto& p : *w) std::cout << "\nConditionalReader file written to: " << p.string() << "\n";
  }

  if (args.trace_out.has_value()) {
    std::ofstream ofs(*args.trace_out);
    if (!ofs) { std::cerr << "[ERROR] Failed to write trace CSV: " << args.trace_out->string() << "\n"; return 1; }
    ofs << grading::format_lines_trace_csv(*res);
    std::cout << "\nFrame trace CSV written to: " << args.trace_out->string() << "\n";
  }

  if (args.json_out.has_value()) {
    std::ofstream ofs(*args.json_out);
    if (!ofs) { std::cerr << "[ERROR] Failed to write JSON report: " << args.json_out->string() << "\n"; return 1; }
    ofs << grading::format_lines_json(*res, args.repair_preset, lo.keep_frame_trace);
    std::cout << "\nJSON report written to: " << args.json_out->string() << "\n";
  }
  return 0;
}

}  // namespace fidelis::cli
