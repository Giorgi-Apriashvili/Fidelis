#pragma once

#include "fidelis/grading/transparency_grader.hpp"

#include <cmath>
#include <format>
#include <fstream>
#include <sstream>
#include <string>

#ifndef FIDELIS_VERSION
#define FIDELIS_VERSION "0.1.0"
#endif

namespace fidelis::cli {

inline std::string format_timestamp(double sec) {
  if (sec < 0.0) sec = 0.0;
  int total_ms = static_cast<int>(std::lround(sec * 1000.0));
  int ms = total_ms % 1000;
  int total_s = total_ms / 1000;
  int s = total_s % 60;
  int m = (total_s / 60) % 60;
  int h = total_s / 3600;
  return std::format("{:02d}:{:02d}:{:02d}.{:03d}", h, m, s, ms);
}

inline std::string json_escape(const std::string& in) {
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

inline std::string serialize_session_json(const std::string& source_path,
                                          const grading::GradeSessionResult& res) {
  std::ostringstream o;
  o << "{\n";
  o << std::format("  \"fidelis_version\": \"{}\",\n", FIDELIS_VERSION);
  o << std::format("  \"source\": \"{}\",\n", json_escape(source_path));
  o << std::format("  \"source_backend\": \"{}\",\n", json_escape(res.source_backend));
  o << std::format("  \"compute_backend\": \"{}\",\n", json_escape(res.compute_backend));
  o << std::format("  \"width\": {}, \"height\": {}, \"fps\": {:.4f}, \"bit_depth\": {},\n",
                   res.source_meta.width, res.source_meta.height, res.source_meta.fps(),
                   res.source_meta.bit_depth);
  o << std::format("  \"dominant_regime\": \"{}\",\n",
                   metrics::grain_regime_name(res.dominant_regime));
  o << std::format("  \"frames_evaluated\": {},\n", res.frames_evaluated);
  o << "  \"reports\": [\n";
  for (size_t i = 0; i < res.reports.size(); ++i) {
    const auto& r = res.reports[i];
    o << "    {\n";
    o << std::format("      \"rank\": {},\n", i + 1);
    o << std::format("      \"encode\": \"{}\",\n", json_escape(r.encode_path));
    o << std::format("      \"transparency_score\": {:.2f},\n", r.transparency_score);
    o << std::format("      \"tier\": \"{}\",\n", grading::transparency_tier_name(r.tier));
    o << std::format("      \"cvvdp_jod_mean\": {:.4f}, \"cvvdp_jod_p5\": {:.4f},\n",
                     r.cvvdp_jod_mean, r.cvvdp_jod_p5);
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
                       rg.start_frame, rg.end_frame, rg.mean_introduced_jnd, rg.peak_severity_jnd,
                       json_escape(rg.diagnosis));
    }
    o << "],\n";
    o << "      \"warnings\": [";
    for (size_t w = 0; w < r.warnings.size(); ++w) {
      if (w) o << ", ";
      o << "\"" << json_escape(r.warnings[w]) << "\"";
    }
    o << "],\n      \"worst_windows\": [\n";
    for (size_t k = 0; k < r.worst_windows.size(); ++k) {
      const auto& ww = r.worst_windows[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"timestamp\": \"{}\", \"score\": {:.2f}, \"diagnosis\": \"{}\"}}{}\n",
                       ww.start_frame, ww.end_frame, format_timestamp(ww.start_sec),
                       ww.window_score, json_escape(ww.diagnosis),
                       (k + 1 < r.worst_windows.size()) ? "," : "");
    }
    o << "      ]\n    }" << ((i + 1 < res.reports.size()) ? "," : "") << "\n";
  }
  o << "  ]\n}\n";
  return o.str();
}

inline bool write_session_json(const std::filesystem::path& path, const std::string& source_path,
                               const grading::GradeSessionResult& res) {
  std::ofstream ofs(path);
  if (!ofs) return false;
  ofs << serialize_session_json(source_path, res);
  return static_cast<bool>(ofs);
}

}  // namespace fidelis::cli
