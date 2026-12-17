#pragma once

#include "fidelis/grading/banding_analyzer.hpp"
#include "fidelis/grading/conditional_reader_export.hpp"
#include "fidelis/grading/transparency_grader.hpp"

#include <chrono>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>

#ifndef FIDELIS_VERSION
#define FIDELIS_VERSION "1.1.0"
#endif

namespace fidelis::grading {

inline std::string current_local_timestamp() {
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

inline std::string report_json_escape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 8);
  for (char c : in) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out += c; break;
    }
  }
  return out;
}

inline std::string format_check_human_report(const std::string& source_filename,
                                             const GradeSessionResult& res,
                                             const std::string& date_str) {
  std::ostringstream o;
  const auto& m = res.source_meta;
  o << "=====================================================================================\n";
  o << std::format("Fidelis v{} | Source: {} ({}x{}, {:.3f} fps, {}-bit, {})\n",
                   FIDELIS_VERSION, source_filename, m.width, m.height, m.fps(),
                   m.bit_depth, res.source_backend);
  o << std::format("Compute: {} | Content Profile: {} | Evaluated: {} frames\n",
                   res.compute_backend, metrics::grain_regime_name(res.dominant_regime),
                   res.frames_evaluated);
  o << std::format("Date: {}\n", date_str);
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
                     transparency_tier_name(r.tier), r.cvvdp_jod_mean,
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
                       format_hms_timestamp(ww.start_sec), ww.start_frame, ww.end_frame,
                       ww.window_score, ww.diagnosis);
    }
  }
  return o.str();
}

inline std::string format_banding_human_report(const BandingSessionResult& res,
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
                       format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec),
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
                       format_hms_timestamp(ww.start_sec), ww.start_frame, ww.end_frame,
                       ww.window_score, ww.window_severity_jnd, ww.diagnosis);
    }
  }
  return o.str();
}

inline std::expected<void, std::string> append_log_report_file(
    const std::filesystem::path& log_path,
    const std::string& report_text,
    bool& out_appended) {
  std::error_code ec;
  if (log_path.has_parent_path()) std::filesystem::create_directories(log_path.parent_path(), ec);
  const bool had_content =
      std::filesystem::exists(log_path, ec) && !ec && std::filesystem::file_size(log_path, ec) > 0 && !ec;
  std::ofstream ofs(log_path, std::ios::out | std::ios::app);
  if (!ofs || (had_content && !(ofs << "\n")) || !(ofs << report_text)) {
    return std::unexpected("Failed to write log report: " + log_path.string());
  }
  out_appended = had_content;
  return {};
}

inline std::string format_replace_frames_single(const BandingInputReport& r,
                                                const BandingSessionResult& res) {
  std::ostringstream o;
  o << std::format("# Fidelis v{} Banding Frame Ranges | Input: {} | Mode: {} | Threshold: {:.2f} JND | Ranges: {}\n",
                   FIDELIS_VERSION, r.input_path, res.has_reference ? ("Ref:" + res.reference_path) : "Blind",
                   res.range_threshold_jnd, r.banded_ranges.size());
  o << "# Format: <start_frame> <end_frame>   # compatible with AviSynth ReplaceFramesSimple\n";
  o << "# Columns: Start  End  # Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis\n";
  if (r.banded_ranges.empty()) {
    o << "# (no banded frame ranges detected above threshold)\n";
    return o.str();
  }
  for (const auto& rg : r.banded_ranges) {
    const int len = rg.end_frame - rg.start_frame + 1;
    const double mean_s = res.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
    o << std::format("{} {}   # {:>4}f | {}-{} | sev {:.2f} (peak {:.2f}) | score {:.2f} | area {:.1f}% | {}\n",
                     rg.start_frame, rg.end_frame, len,
                     format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec),
                     mean_s, rg.peak_severity_jnd, rg.range_score, rg.banded_area_pct, rg.diagnosis);
  }
  return o.str();
}

inline std::string serialize_check_json(const std::string& source_path, const GradeSessionResult& res) {
  std::ostringstream o;
  o << "{\n";
  o << std::format("  \"fidelis_version\": \"{}\",\n", FIDELIS_VERSION);
  o << std::format("  \"source\": \"{}\",\n", report_json_escape(source_path));
  o << std::format("  \"source_backend\": \"{}\",\n", report_json_escape(res.source_backend));
  o << std::format("  \"compute_backend\": \"{}\",\n", report_json_escape(res.compute_backend));
  o << std::format("  \"width\": {}, \"height\": {}, \"fps\": {:.4f}, \"bit_depth\": {},\n",
                   res.source_meta.width, res.source_meta.height, res.source_meta.fps(), res.source_meta.bit_depth);
  o << std::format("  \"dominant_regime\": \"{}\",\n", metrics::grain_regime_name(res.dominant_regime));
  o << std::format("  \"frames_evaluated\": {},\n", res.frames_evaluated);
  o << "  \"reports\": [\n";
  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    o << "    {\n";
    o << std::format("      \"rank\": {},\n", i + 1);
    o << std::format("      \"encode\": \"{}\",\n", report_json_escape(r.encode_path));
    o << std::format("      \"transparency_score\": {:.2f},\n", r.transparency_score);
    o << std::format("      \"tier\": \"{}\",\n", transparency_tier_name(r.tier));
    o << std::format("      \"cvvdp_jod_mean\": {:.4f}, \"cvvdp_jod_p5\": {:.4f},\n", r.cvvdp_jod_mean, r.cvvdp_jod_p5);
    o << std::format("      \"ssimulacra2_mean\": {:.3f}, \"ssimulacra2_p5\": {:.3f}, \"ssimulacra2_p1\": {:.3f},\n",
                     r.ssimulacra2_mean, r.ssimulacra2_p5, r.ssimulacra2_p1);
    o << std::format("      \"grain_fidelity\": {:.3f}, \"shadow_grain_retention\": {:.4f}, \"bald_patch_p5\": {:.4f},\n",
                     r.grain_fidelity_mean, r.shadow_grain_retention, r.bald_patch_p5);
    o << std::format("      \"temporal_grain_refresh\": {:.4f}, \"oversharpen_penalty\": {:.3f},\n",
                     r.temporal_grain_refresh, r.oversharpen_penalty);
    o << std::format("      \"butteraugli_3norm\": {:.4f}, \"butteraugli_peak_p99\": {:.4f},\n",
                     r.butteraugli_3norm, r.butteraugli_peak_p99);
    o << std::format("      \"banding_score\": {:.2f}, \"banding_introduced_jnd\": {:.4f}, \"banding_raw_jnd\": {:.4f},\n",
                     r.banding_score, r.banding_intro_jnd, r.banding_raw_jnd);
    o << "      \"introduced_banded_ranges\": [";
    for (size_t k = 0; k < r.banded_ranges.size(); ++k) {
      const auto& rg = r.banded_ranges[k];
      if (k) o << ", ";
      o << std::format("{{\"start_frame\": {}, \"end_frame\": {}, \"mean_introduced_jnd\": {:.4f}, \"peak_severity_jnd\": {:.4f}, \"diagnosis\": \"{}\"}}",
                       rg.start_frame, rg.end_frame, rg.mean_introduced_jnd, rg.peak_severity_jnd, report_json_escape(rg.diagnosis));
    }
    o << "],\n      \"warnings\": [";
    for (size_t w = 0; w < r.warnings.size(); ++w) {
      if (w) o << ", ";
      o << "\"" << report_json_escape(r.warnings[w]) << "\"";
    }
    o << "],\n      \"worst_windows\": [\n";
    for (size_t k = 0; k < r.worst_windows.size(); ++k) {
      const auto& ww = r.worst_windows[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"timestamp\": \"{}\", \"score\": {:.2f}, \"diagnosis\": \"{}\"}}{}\n",
                       ww.start_frame, ww.end_frame, format_hms_timestamp(ww.start_sec),
                       ww.window_score, report_json_escape(ww.diagnosis), (k + 1 < r.worst_windows.size()) ? "," : "");
    }
    o << "      ]\n    }" << ((i + 1 < res.reports.size()) ? "," : "") << "\n";
  }
  o << "  ]\n}\n";
  return o.str();
}

inline std::string serialize_banding_json(const BandingSessionResult& res, bool include_trace) {
  std::ostringstream o;
  o << "{\n";
  o << std::format("  \"fidelis_version\": \"{}\",\n", FIDELIS_VERSION);
  o << std::format("  \"mode\": \"{}\",\n", res.has_reference ? "reference_differential" : "blind");
  if (res.has_reference) o << std::format("  \"reference\": \"{}\",\n", report_json_escape(res.reference_path));
  o << std::format("  \"compute_backend\": \"{}\",\n", report_json_escape(res.compute_backend));
  o << std::format("  \"range_threshold_jnd\": {:.3f},\n", res.range_threshold_jnd);
  o << std::format("  \"total_frames_evaluated\": {},\n", res.total_frames_evaluated);
  o << "  \"reports\": [\n";
  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    o << "    {\n";
    o << std::format("      \"rank\": {}, \"input\": \"{}\",\n", i + 1, report_json_escape(r.input_path));
    o << std::format("      \"width\": {}, \"height\": {}, \"fps\": {:.4f}, \"bit_depth\": {}, \"frames_evaluated\": {},\n",
                     r.meta.width, r.meta.height, r.meta.fps(), r.meta.bit_depth, r.frames_evaluated);
    o << std::format("      \"banding_score\": {:.2f}, \"tier\": \"{}\",\n", r.banding_score, metrics::banding_tier_name(r.tier));
    o << std::format("      \"severity_mean_jnd\": {:.4f}, \"severity_p95_jnd\": {:.4f}, \"peak_severity_jnd\": {:.4f},\n",
                     r.severity_mean, r.severity_p95, r.peak_severity);
    o << std::format("      \"introduced_mean_jnd\": {:.4f}, \"introduced_p95_jnd\": {:.4f}, \"source_mean_jnd\": {:.4f},\n",
                     r.introduced_mean, r.introduced_p95, r.source_mean);
    o << std::format("      \"luma_mean_jnd\": {:.4f}, \"shadow_mean_jnd\": {:.4f}, \"chroma_mean_jnd\": {:.4f}, \"flicker_mean_jnd\": {:.4f},\n",
                     r.luma_mean, r.shadow_mean, r.chroma_mean, r.flicker_mean);
    o << std::format("      \"banded_area_pct\": {:.2f}, \"banded_frame_count\": {},\n", r.banded_area_pct, r.banded_frame_count);
    o << "      \"banded_ranges\": [\n";
    for (size_t k = 0; k < r.banded_ranges.size(); ++k) {
      const auto& rg = r.banded_ranges[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"start_time\": \"{}\", \"end_time\": \"{}\", \"mean_severity_jnd\": {:.4f}, \"peak_severity_jnd\": {:.4f}, \"mean_introduced_jnd\": {:.4f}, \"range_score\": {:.2f}, \"banded_area_pct\": {:.2f}, \"diagnosis\": \"{}\"}}{}\n",
                       rg.start_frame, rg.end_frame, format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec),
                       rg.mean_severity_jnd, rg.peak_severity_jnd, rg.mean_introduced_jnd,
                       rg.range_score, rg.banded_area_pct, report_json_escape(rg.diagnosis),
                       (k + 1 < r.banded_ranges.size()) ? "," : "");
    }
    o << "      ],\n      \"worst_windows\": [\n";
    for (size_t k = 0; k < r.worst_windows.size(); ++k) {
      const auto& ww = r.worst_windows[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"timestamp\": \"{}\", \"score\": {:.2f}, \"severity_jnd\": {:.4f}, \"diagnosis\": \"{}\"}}{}\n",
                       ww.start_frame, ww.end_frame, format_hms_timestamp(ww.start_sec),
                       ww.window_score, ww.window_severity_jnd, report_json_escape(ww.diagnosis),
                       (k + 1 < r.worst_windows.size()) ? "," : "");
    }
    o << "      ]";
    if (include_trace) {
      o << ",\n      \"frame_trace\": [\n";
      for (size_t k = 0; k < r.frame_trace.size(); ++k) {
        const auto& tr = r.frame_trace[k];
        const auto& m = tr.metrics;
        o << std::format("        {{\"frame\": {}, \"sec\": {:.4f}, \"score\": {:.2f}, \"sev\": {:.4f}, \"intro\": {:.4f}, \"luma\": {:.4f}, \"chroma\": {:.4f}, \"flicker\": {:.4f}, \"area_pct\": {:.2f}, \"cut\": {}}}{}\n",
                         tr.frame_idx, tr.timestamp_sec, res.has_reference ? m.introduced_score : m.banding_score,
                         m.severity_jnd, m.introduced_jnd, m.luma_jnd, m.chroma_jnd,
                         m.temporal_flicker_jnd, m.banded_area_pct, m.is_scene_cut ? "true" : "false",
                         (k + 1 < r.frame_trace.size()) ? "," : "");
      }
      o << "      ]";
    }
    o << "\n    }" << ((i + 1 < res.reports.size()) ? "," : "") << "\n";
  }
  o << "  ]\n}\n";
  return o.str();
}

}  // namespace fidelis::grading
