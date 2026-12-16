#pragma once

#include "json_writer.hpp"

#include "fidelis/grading/banding_analyzer.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fidelis::cli {

inline std::string format_banding_human_report(const grading::BandingSessionResult& res,
                                               const std::string& date_str) {
  std::ostringstream o;
  o << "=====================================================================================\n";
  if (res.has_reference) {
    const auto& m = res.reference_meta;
    o << std::format("Fidelis v{} | Mode: Banding Analysis (Ref: {}, {}x{}, {:.3f} fps, {}-bit)\n",
                     FIDELIS_VERSION, res.reference_path, m.width, m.height, m.fps(), m.bit_depth);
  } else if (res.reports.size() == 1) {
    const auto& r = res.reports[0];
    o << std::format("Fidelis v{} | Mode: Banding Analysis (Blind) | Input: {} ({}x{}, {:.3f} fps, {}-bit, {})\n",
                     FIDELIS_VERSION, r.input_path, r.meta.width, r.meta.height, r.meta.fps(),
                     r.meta.bit_depth, r.input_backend);
  } else {
    o << std::format("Fidelis v{} | Mode: Banding Analysis (Blind, {} inputs)\n",
                     FIDELIS_VERSION, res.reports.size());
  }
  o << std::format("Compute: {} | Threshold: {:.2f} JND | Evaluated: {} frames\n",
                   res.compute_backend, res.range_threshold_jnd, res.total_frames_evaluated);
  o << std::format("Date: {}\n", date_str);
  o << "=====================================================================================\n";

  for (const auto& r : res.reports) {
    for (const auto& w : r.warnings) {
      o << std::format("[WARN] [{}] {}\n", r.input_path, w);
    }
  }

  if (res.has_reference) {
    o << std::format("\n{:<4} {:<22} {:>6}  {:<22} {:>12} {:>5} {:>5} {:>11} {:>6} {:>6}\n",
                     "Rank", "Input", "Score", "Verdict Tier", "Intro(M/P95)", "RawM",
                     "Peak", "Luma/Chroma", "Area%", "Ranges");
    o << std::string(108, '-') << "\n";
  } else {
    o << std::format("\n{:<4} {:<24} {:>6}  {:<22} {:>11} {:>5} {:>11} {:>6} {:>6}\n",
                     "Rank", "Input", "Score", "Verdict Tier", "Sev(M/P95)",
                     "Peak", "Luma/Chroma", "Area%", "Ranges");
    o << std::string(104, '-') << "\n";
  }

  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    const size_t max_lbl = res.has_reference ? 22 : 24;
    std::string label = r.input_path;
    if (label.size() > max_lbl) label = label.substr(0, max_lbl - 3) + "...";
    if (res.has_reference) {
      o << std::format("#{:<3} {:<22} {:>6.2f}  {:<22} {:>5.2f}/{:<6.2f} {:>5.2f} {:>5.2f} {:>5.2f}/{:<5.2f} {:>5.1f}% {:>6}\n",
                       i + 1, label, r.banding_score, metrics::banding_tier_name(r.tier),
                       r.introduced_mean, r.introduced_p95, r.severity_mean, r.peak_severity,
                       r.luma_mean, r.chroma_mean, r.banded_area_pct, r.banded_ranges.size());
    } else {
      o << std::format("#{:<3} {:<24} {:>6.2f}  {:<22} {:>5.2f}/{:<5.2f} {:>5.2f} {:>5.2f}/{:<5.2f} {:>5.1f}% {:>6}\n",
                       i + 1, label, r.banding_score, metrics::banding_tier_name(r.tier),
                       r.severity_mean, r.severity_p95, r.peak_severity,
                       r.luma_mean, r.chroma_mean, r.banded_area_pct, r.banded_ranges.size());
    }
  }

  o << std::format("\nDetected Banded Frame Ranges (Threshold >= {:.2f} JND):\n", res.range_threshold_jnd);
  for (const auto& r : res.reports) {
    if (r.banded_ranges.empty()) {
      o << std::format("  {}: none (0 banded ranges detected)\n", r.input_path);
      continue;
    }
    const double pct = r.frames_evaluated > 0
                           ? (100.0 * static_cast<double>(r.banded_frame_count) / r.frames_evaluated)
                           : 0.0;
    o << std::format("  {} ({} ranges, {} / {} frames = {:.1f}%)\n",
                     r.input_path, r.banded_ranges.size(), r.banded_frame_count, r.frames_evaluated, pct);
    o << std::format("    {:<13} {:<25} {:>5} {:>8} {:>8} {:>6}  {}\n",
                     "Frames", "Start-End Time", "Len", "MeanSev", "PeakSev", "Area%", "Diagnosis");
    o << "    " << std::string(100, '-') << "\n";
    for (const auto& rg : r.banded_ranges) {
      const int len = rg.end_frame - rg.start_frame + 1;
      const double mean_s = res.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
      o << std::format("    {:<13} {}-{} {:>5} {:>8.2f} {:>8.2f} {:>5.1f}%  {}\n",
                       std::format("{}-{}", rg.start_frame, rg.end_frame),
                       format_timestamp(rg.start_sec), format_timestamp(rg.end_sec),
                       len, mean_s, rg.peak_severity_jnd, rg.banded_area_pct, rg.diagnosis);
    }
  }

  o << "\nWorst Banded Scene Windows:\n";
  for (const auto& r : res.reports) {
    o << std::format("  {}\n", r.input_path);
    int shown = 0;
    for (const auto& ww : r.worst_windows) {
      if (shown++ >= 3) break;
      o << std::format("    [{} | frames {:>5}-{:<5}] score {:>6.2f} | sev {:>5.2f} - {}\n",
                       format_timestamp(ww.start_sec), ww.start_frame, ww.end_frame,
                       ww.window_score, ww.window_severity_jnd, ww.diagnosis);
    }
  }
  return o.str();
}

inline std::expected<std::vector<std::filesystem::path>, std::string> write_banding_ranges(
    const std::filesystem::path& target,
    const grading::BandingSessionResult& res) {
  std::error_code ec;
  const bool treat_as_dir =
      target.filename().empty() || std::filesystem::is_directory(target, ec) ||
      (!target.has_extension() && res.reports.size() > 1);

  auto write_single_report = [&](std::ostream& ofs, const grading::BandingInputReport& r) {
    ofs << std::format("# Fidelis v{} Banding Frame Ranges | Input: {} | Mode: {} | Threshold: {:.2f} JND | Ranges: {}\n",
                       FIDELIS_VERSION, r.input_path, res.has_reference ? ("Ref:" + res.reference_path) : "Blind",
                       res.range_threshold_jnd, r.banded_ranges.size());
    ofs << "# Format: <start_frame> <end_frame>   # compatible with AviSynth ReplaceFramesSimple\n";
    ofs << "# Columns: Start  End  # Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis\n";
    if (r.banded_ranges.empty()) {
      ofs << "# (no banded frame ranges detected above threshold)\n";
      return;
    }
    for (const auto& rg : r.banded_ranges) {
      const int len = rg.end_frame - rg.start_frame + 1;
      const double mean_s = res.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
      ofs << std::format("{} {}   # {:>4}f | {}-{} | sev {:.2f} (peak {:.2f}) | score {:.2f} | area {:.1f}% | {}\n",
                         rg.start_frame, rg.end_frame, len,
                         format_timestamp(rg.start_sec), format_timestamp(rg.end_sec),
                         mean_s, rg.peak_severity_jnd, rg.range_score, rg.banded_area_pct, rg.diagnosis);
    }
  };

  std::vector<std::filesystem::path> written;
  if (treat_as_dir) {
    std::filesystem::create_directories(target, ec);
    for (const auto& r : res.reports) {
      const std::string stem = std::filesystem::path(r.input_path).stem().string();
      const auto p = target / (stem + "_fidelis_ranges.txt");
      std::ofstream ofs(p);
      if (!ofs) return std::unexpected("Failed to write ranges file: " + p.string());
      write_single_report(ofs, r);
      if (!ofs) return std::unexpected("Failed to flush ranges file: " + p.string());
      written.push_back(p);
    }
  } else {
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream ofs(target);
    if (!ofs) return std::unexpected("Failed to write ranges file: " + target.string());
    for (size_t i = 0; i < res.reports.size(); ++i) {
      if (i > 0) ofs << "\n";
      write_single_report(ofs, res.reports[i]);
    }
    if (!ofs) return std::unexpected("Failed to flush ranges file: " + target.string());
    written.push_back(target);
  }
  return written;
}

inline bool write_banding_trace_csv(const std::filesystem::path& path,
                                    const grading::BandingSessionResult& res) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path);
  if (!ofs) return false;
  ofs << "input,frame,timestamp_sec,banding_score,severity_jnd,introduced_jnd,source_jnd,"
         "luma_jnd,shadow_jnd,chroma_jnd,flicker_jnd,banded_area_pct,grain_mask_jnd,scene_cut\n";
  for (const auto& r : res.reports) {
    for (const auto& tr : r.frame_trace) {
      const auto& m = tr.metrics;
      ofs << std::format("\"{}\",{},{:.4f},{:.2f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.2f},{:.4f},{}\n",
                         json_escape(r.input_path), tr.frame_idx, tr.timestamp_sec,
                         res.has_reference ? m.introduced_score : m.banding_score,
                         m.severity_jnd, m.introduced_jnd, m.source_jnd,
                         m.luma_jnd, m.shadow_jnd, m.chroma_jnd, m.temporal_flicker_jnd,
                         m.banded_area_pct, m.grain_mask_jnd, m.is_scene_cut ? 1 : 0);
    }
  }
  return static_cast<bool>(ofs);
}

inline bool write_banding_json(const std::filesystem::path& path,
                               const grading::BandingSessionResult& res,
                               bool include_trace) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ostringstream o;
  o << "{\n";
  o << std::format("  \"fidelis_version\": \"{}\",\n", FIDELIS_VERSION);
  o << std::format("  \"mode\": \"{}\",\n", res.has_reference ? "reference_differential" : "blind");
  if (res.has_reference) o << std::format("  \"reference\": \"{}\",\n", json_escape(res.reference_path));
  o << std::format("  \"compute_backend\": \"{}\",\n", json_escape(res.compute_backend));
  o << std::format("  \"range_threshold_jnd\": {:.3f},\n", res.range_threshold_jnd);
  o << std::format("  \"total_frames_evaluated\": {},\n", res.total_frames_evaluated);
  o << "  \"reports\": [\n";
  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    o << "    {\n";
    o << std::format("      \"rank\": {}, \"input\": \"{}\",\n", i + 1, json_escape(r.input_path));
    o << std::format("      \"width\": {}, \"height\": {}, \"fps\": {:.4f}, \"bit_depth\": {}, \"frames_evaluated\": {},\n",
                     r.meta.width, r.meta.height, r.meta.fps(), r.meta.bit_depth, r.frames_evaluated);
    o << std::format("      \"banding_score\": {:.2f}, \"tier\": \"{}\",\n",
                     r.banding_score, metrics::banding_tier_name(r.tier));
    o << std::format("      \"severity_mean_jnd\": {:.4f}, \"severity_p95_jnd\": {:.4f}, \"peak_severity_jnd\": {:.4f},\n",
                     r.severity_mean, r.severity_p95, r.peak_severity);
    o << std::format("      \"introduced_mean_jnd\": {:.4f}, \"introduced_p95_jnd\": {:.4f}, \"source_mean_jnd\": {:.4f},\n",
                     r.introduced_mean, r.introduced_p95, r.source_mean);
    o << std::format("      \"luma_mean_jnd\": {:.4f}, \"shadow_mean_jnd\": {:.4f}, \"chroma_mean_jnd\": {:.4f}, \"flicker_mean_jnd\": {:.4f},\n",
                     r.luma_mean, r.shadow_mean, r.chroma_mean, r.flicker_mean);
    o << std::format("      \"banded_area_pct\": {:.2f}, \"banded_frame_count\": {},\n",
                     r.banded_area_pct, r.banded_frame_count);
    o << "      \"banded_ranges\": [\n";
    for (size_t k = 0; k < r.banded_ranges.size(); ++k) {
      const auto& rg = r.banded_ranges[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"start_time\": \"{}\", \"end_time\": \"{}\", \"mean_severity_jnd\": {:.4f}, \"peak_severity_jnd\": {:.4f}, \"mean_introduced_jnd\": {:.4f}, \"range_score\": {:.2f}, \"banded_area_pct\": {:.2f}, \"diagnosis\": \"{}\"}}{}\n",
                       rg.start_frame, rg.end_frame, format_timestamp(rg.start_sec), format_timestamp(rg.end_sec),
                       rg.mean_severity_jnd, rg.peak_severity_jnd, rg.mean_introduced_jnd,
                       rg.range_score, rg.banded_area_pct, json_escape(rg.diagnosis),
                       (k + 1 < r.banded_ranges.size()) ? "," : "");
    }
    o << "      ],\n      \"worst_windows\": [\n";
    for (size_t k = 0; k < r.worst_windows.size(); ++k) {
      const auto& ww = r.worst_windows[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"timestamp\": \"{}\", \"score\": {:.2f}, \"severity_jnd\": {:.4f}, \"diagnosis\": \"{}\"}}{}\n",
                       ww.start_frame, ww.end_frame, format_timestamp(ww.start_sec),
                       ww.window_score, ww.window_severity_jnd, json_escape(ww.diagnosis),
                       (k + 1 < r.worst_windows.size()) ? "," : "");
    }
    o << "      ]";
    if (include_trace) {
      o << ",\n      \"frame_trace\": [\n";
      for (size_t k = 0; k < r.frame_trace.size(); ++k) {
        const auto& tr = r.frame_trace[k];
        const auto& m = tr.metrics;
        o << std::format("        {{\"frame\": {}, \"sec\": {:.4f}, \"score\": {:.2f}, \"sev\": {:.4f}, \"intro\": {:.4f}, \"luma\": {:.4f}, \"chroma\": {:.4f}, \"flicker\": {:.4f}, \"area_pct\": {:.2f}, \"cut\": {}}}{}\n",
                         tr.frame_idx, tr.timestamp_sec,
                         res.has_reference ? m.introduced_score : m.banding_score,
                         m.severity_jnd, m.introduced_jnd, m.luma_jnd, m.chroma_jnd,
                         m.temporal_flicker_jnd, m.banded_area_pct, m.is_scene_cut ? "true" : "false",
                         (k + 1 < r.frame_trace.size()) ? "," : "");
      }
      o << "      ]";
    }
    o << "\n    }" << ((i + 1 < res.reports.size()) ? "," : "") << "\n";
  }
  o << "  ]\n}\n";
  std::ofstream ofs(path);
  if (!ofs) return false;
  ofs << o.str();
  return static_cast<bool>(ofs);
}

}  // namespace fidelis::cli
