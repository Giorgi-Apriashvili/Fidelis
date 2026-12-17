#pragma once

#include "fidelis/grading/conditional_reader_export.hpp"
#include "fidelis/grading/dirty_lines_analyzer.hpp"
#include "fidelis/grading/report_format.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fidelis::grading {

[[nodiscard]] inline std::string format_avs_crop_call(const core::VideoMetadata& meta,
                                                      const core::CropRect& cr) {
  const int r = std::max(0, meta.width - (cr.x + cr.width));
  const int b = std::max(0, meta.height - (cr.y + cr.height));
  return std::format("Crop({}, {}, -{}, -{})", cr.x, cr.y, r, b);
}

[[nodiscard]] inline int resolve_lines_range_slot(const DirtyLinesInputReport& rep,
                                                  size_t range_idx,
                                                  std::optional<int> manual_override = std::nullopt) noexcept {
  if (manual_override.has_value()) return std::max(0, *manual_override);
  if (range_idx < rep.range_default_slots.size()) return std::max(0, rep.range_default_slots[range_idx]);
  return 1;
}

[[nodiscard]] inline std::string format_lines_avisynth_snippet(
    const DirtyLinesInputReport& rep,
    const DirtyLinesCrConfig& cfg,
    const std::string& cr_filename,
    const std::vector<std::optional<int>>& range_overrides = {}) {
  std::ostringstream o;
  o << std::format("# Fidelis v{} Dirty-Lines Repair (Preset: {})\n",
                   FIDELIS_VERSION, edge_repair_preset_name(cfg.preset));
  if (rep.has_matte_bars) {
    o << std::format("{}  # detected active box {}x{} (omit if already cropped)\n",
                     format_avs_crop_call(rep.meta, rep.recommended_crop),
                     rep.recommended_crop.width, rep.recommended_crop.height);
  }
  if (rep.dirty_ranges.empty() || rep.repair_slots.empty()) {
    o << "# No dirty lines detected above threshold; no edge fixer needed.\n";
    return o.str();
  }
  if (rep.is_global_uniform_fix && range_overrides.empty()) {
    o << "# Global border defect across clip:\n";
    o << rep.repair_slots[0].format_avs_filter_expr(cfg.preset) << "\n";
    return o.str();
  }

  const std::string var = cfg.variable_name.empty() ? (cfg.use_int_mode ? "dl" : "HasDirtyLines") : cfg.variable_name;
  if (!cfg.use_int_mode) {
    o << std::format("fixed = {}\n", rep.repair_slots[0].format_avs_filter_expr(cfg.preset));
    o << std::format("ConditionalFilter(last, fixed, last, \"{}\")\n", var);
    o << std::format("ConditionalReader(\"{}\", \"{}\", false)\n", cr_filename, var);
    return o.str();
  }

  int max_slot = static_cast<int>(rep.repair_slots.size());
  for (size_t i = 0; i < rep.dirty_ranges.size(); ++i) {
    const auto ov = (i < range_overrides.size()) ? range_overrides[i] : std::nullopt;
    max_slot = std::max(max_slot, resolve_lines_range_slot(rep, i, ov));
  }
  max_slot = std::max(1, max_slot);

  for (int sid = 1; sid <= max_slot; ++sid) {
    const DirtyLinesSlotProfile* sp = nullptr;
    for (const auto& p : rep.repair_slots) if (p.slot_id == sid) { sp = &p; break; }
    if (sp) {
      o << std::format("fix_{} = {}  # L{} T{} R{} B{}\n",
                       sid, sp->format_avs_filter_expr(cfg.preset),
                       sp->depth[0], sp->depth[1], sp->depth[2], sp->depth[3]);
    } else {
      o << std::format("fix_{} = {}  # custom slot {}\n",
                       sid, rep.repair_slots[0].format_avs_filter_expr(cfg.preset), sid);
    }
  }
  o << std::format("ConditionalSelect(\"{}\", last", var);
  for (int sid = 1; sid <= max_slot; ++sid) o << std::format(", fix_{}", sid);
  o << ")\n";
  o << std::format("ConditionalReader(\"{}\", \"{}\")\n", cr_filename, var);
  return o.str();
}

[[nodiscard]] inline std::string format_lines_conditional_reader_text(
    const DirtyLinesInputReport& rep,
    const DirtyLinesSessionResult& sess,
    const DirtyLinesCrConfig& cfg,
    const std::string& out_filename,
    const std::vector<std::optional<int>>& range_overrides = {}) {
  struct Emitted { const metrics::DirtyLinesRange* rg = nullptr; int slot = 0; };
  std::vector<Emitted> active;
  for (size_t i = 0; i < rep.dirty_ranges.size(); ++i) {
    const auto ov = (i < range_overrides.size()) ? range_overrides[i] : std::nullopt;
    const int sid = resolve_lines_range_slot(rep, i, ov);
    if (sid > 0) active.push_back({&rep.dirty_ranges[i], sid});
  }

  std::ostringstream o;
  o << std::format("# Fidelis v{} AviSynth+ ConditionalReader Dirty-Lines Ranges\n", FIDELIS_VERSION);
  o << std::format("# Input: {} | Threshold: {:.2f} JND | Preset: {} | Active Ranges: {} / {}\n",
                   rep.input_path, sess.range_threshold_jnd, edge_repair_preset_name(cfg.preset),
                   active.size(), rep.dirty_ranges.size());
  o << "# AviSynth+ usage:\n";
  std::istringstream ss(format_lines_avisynth_snippet(rep, cfg, out_filename, range_overrides));
  std::string ln;
  while (std::getline(ss, ln)) o << "#   " << ln << "\n";
  o << "# Detected ranges (Start-End | Len | Start-End Time | Edges(L,T,R,B) | MeanSev | PeakSev | Slot | Diagnosis):\n";
  for (const auto& a : active) {
    const auto& r = *a.rg;
    const int len = std::max(1, r.end_frame - r.start_frame + 1);
    o << std::format("#   {}-{} | {:4d}f | {}-{} | L{} T{} R{} B{} | sev {:.2f} (peak {:.2f}) | slot {} | {}\n",
                     r.start_frame, r.end_frame, len,
                     format_hms_timestamp(r.start_sec), format_hms_timestamp(r.end_sec),
                     r.edge_depth[0], r.edge_depth[1], r.edge_depth[2], r.edge_depth[3],
                     r.mean_severity_jnd, r.peak_severity_jnd, a.slot, r.diagnosis);
  }
  if (cfg.use_int_mode) {
    o << "Type int\nDefault 0\n\n";
    for (const auto& a : active) {
      if (a.rg->start_frame == a.rg->end_frame) o << std::format("{} {}\n", a.rg->start_frame, a.slot);
      else o << std::format("R {} {} {}\n", a.rg->start_frame, a.rg->end_frame, a.slot);
    }
  } else {
    o << "Type Bool\nDefault False\n\n";
    for (const auto& a : active) {
      if (a.rg->start_frame == a.rg->end_frame) o << std::format("{} True\n", a.rg->start_frame);
      else o << std::format("R {} {} True\n", a.rg->start_frame, a.rg->end_frame);
    }
  }
  return o.str();
}

[[nodiscard]] inline std::string format_lines_replace_frames_text(
    const DirtyLinesInputReport& rep,
    const DirtyLinesSessionResult& sess) {
  std::ostringstream o;
  o << std::format("# Fidelis v{} Dirty-Lines Frame Ranges | Input: {} | Threshold: {:.2f} JND | Ranges: {}\n",
                   FIDELIS_VERSION, rep.input_path, sess.range_threshold_jnd, rep.dirty_ranges.size());
  o << "# Format: <start_frame> <end_frame>   # compatible with AviSynth ReplaceFramesSimple\n";
  for (const auto& r : rep.dirty_ranges) {
    const int len = std::max(1, r.end_frame - r.start_frame + 1);
    o << std::format("{} {}   # {:4d}f | {}-{} | L{} T{} R{} B{} | sev {:.2f} (peak {:.2f}) | {}\n",
                     r.start_frame, r.end_frame, len,
                     format_hms_timestamp(r.start_sec), format_hms_timestamp(r.end_sec),
                     r.edge_depth[0], r.edge_depth[1], r.edge_depth[2], r.edge_depth[3],
                     r.mean_severity_jnd, r.peak_severity_jnd, r.diagnosis);
  }
  return o.str();
}

[[nodiscard]] inline std::string format_lines_human_report(const DirtyLinesSessionResult& sess,
                                                           EdgeRepairPreset preset,
                                                           const std::string& date_str) {
  std::ostringstream o;
  o << "=====================================================================================\n";
  o << std::format("Fidelis v{} | Mode: Dirty-Lines Analysis ({} input{}, Auto-Crop: {})\n",
                   FIDELIS_VERSION, sess.reports.size(), sess.reports.size() == 1 ? "" : "s",
                   sess.auto_crop ? "On" : "Off");
  o << std::format("Compute: {} | Threshold: {:.2f} JND | Evaluated: {} frames\n",
                   sess.compute_backend, sess.range_threshold_jnd, sess.total_frames_evaluated);
  o << std::format("Date: {}\n", date_str);
  o << "=====================================================================================\n\n";

  o << std::format("{:<4} {:<24} {:>6}  {:<24} {:<11} {:>10} {:>6} {:<11} {:>6}\n",
                   "Rank", "Input", "Score", "Verdict Tier", "Edges(LTRB)", "Sev(M/P95)", "Peak", "ActiveCrop", "Ranges");
  o << std::string(111, '-') << "\n";
  for (size_t i = 0; i < sess.reports.size(); ++i) {
    const auto& r = sess.reports[i];
    std::string nm = std::filesystem::path(r.input_path).filename().string();
    if (nm.size() > 24) nm = nm.substr(0, 21) + "...";
    const std::string ed = std::format("L{} T{} R{} B{}",
                                       r.dominant_depths[0], r.dominant_depths[1],
                                       r.dominant_depths[2], r.dominant_depths[3]);
    const std::string sp = std::format("{:4.2f}/{:4.2f}", r.severity_mean, r.severity_p95);
    const std::string ac = std::format("{}x{}", r.recommended_crop.width, r.recommended_crop.height);
    o << std::format("#{:<3} {:<24} {:>6.2f}  {:<24} {:<11} {:>10} {:>6.2f} {:<11} {:>6}\n",
                     i + 1, nm, r.cleanliness_score, metrics::dirty_lines_tier_name(r.tier),
                     ed, sp, r.peak_severity, ac, r.dirty_ranges.size());
  }

  for (const auto& r : sess.reports) {
    const std::string nm = std::filesystem::path(r.input_path).filename().string();
    o << "\nPer-Edge Breakdown (" << nm << "):\n";
    if (r.has_matte_bars) {
      o << std::format("  Detected Active Box: {}x{} -> {} {}\n",
                       r.recommended_crop.width, r.recommended_crop.height,
                       format_avs_crop_call(r.meta, r.recommended_crop),
                       r.has_variable_aspect ? "[Variable Aspect / IMAX]" : "");
    }
    o << std::format("  {:<7} {:>5} {:>6} {:>7} {:>7} {:>8} {:>7}  {}\n",
                     "Edge", "Depth", "MaxPx", "Aff%", "MeanJND", "LumaJND", "ChJND", "Dominant Class");
    for (int e = 0; e < 4; ++e) {
      const auto& es = r.edges[e];
      o << std::format("  {:<7} {:>3}px {:>4}px {:>6.1f}% {:>7.2f} {:>+8.2f} {:>7.2f}  {}\n",
                       metrics::edge_side_name(es.side), es.dominant_depth_px, es.max_depth_px,
                       es.affected_frame_pct, es.mean_severity_jnd, es.mean_signed_luma_jnd,
                       es.mean_chroma_jnd, metrics::dirty_line_category_name(es.dominant_category));
    }

    DirtyLinesCrConfig dcfg;
    dcfg.preset = preset;
    const std::string cr_name = std::filesystem::path(r.input_path).stem().string() + "_fidelis_lines_conditionalreader.txt";
    o << "\nRecommended AviSynth+ Repair (" << nm << "):\n";
    std::istringstream sn(format_lines_avisynth_snippet(r, dcfg, cr_name));
    std::string sl;
    while (std::getline(sn, sl)) o << "  " << sl << "\n";

    o << "\nDetected Dirty-Line Ranges (" << nm << "):\n";
    if (r.dirty_ranges.empty()) {
      o << "  none (0 dirty-line ranges detected)\n";
    } else {
      o << std::format("  {:<13} {:<27} {:>5} {:<11} {:>7} {:>7} {:>4}  {}\n",
                       "Frames", "Start-End Time", "Len", "Edges", "MeanSev", "PeakSev", "Slot", "Diagnosis");
      for (size_t k = 0; k < r.dirty_ranges.size(); ++k) {
        const auto& rg = r.dirty_ranges[k];
        const int len = std::max(1, rg.end_frame - rg.start_frame + 1);
        const int sid = resolve_lines_range_slot(r, k);
        o << std::format("  {:<13} {:<27} {:>5} L{} T{} R{} B{}  {:>7.2f} {:>7.2f} {:>4}  {}\n",
                         std::format("{}-{}", rg.start_frame, rg.end_frame),
                         std::format("{}-{}", format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec)),
                         len, rg.edge_depth[0], rg.edge_depth[1], rg.edge_depth[2], rg.edge_depth[3],
                         rg.mean_severity_jnd, rg.peak_severity_jnd, sid, rg.diagnosis);
      }
    }
    for (const auto& w : r.warnings) o << "  [WARN] " << w << "\n";
  }
  return o.str();
}

[[nodiscard]] inline std::string format_lines_trace_csv(const DirtyLinesSessionResult& sess) {
  std::ostringstream o;
  o << "input,frame,timestamp_sec,cleanliness_score,frame_severity_jnd,left_px,top_px,right_px,bottom_px,"
       "left_jnd,top_jnd,right_jnd,bottom_jnd,crop_x,crop_y,crop_w,crop_h,is_scene_cut\n";
  for (const auto& r : sess.reports) {
    const std::string nm = std::filesystem::path(r.input_path).filename().string();
    for (const auto& ft : r.frame_trace) {
      const auto& m = ft.metrics;
      o << std::format("{},{},{:.3f},{:.3f},{:.4f},{},{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},{},{},{},{},{}\n",
                       nm, ft.frame_idx, ft.timestamp_sec, m.cleanliness_score, m.frame_severity_jnd,
                       m.edge_depth_px[0], m.edge_depth_px[1], m.edge_depth_px[2], m.edge_depth_px[3],
                       m.edge_severity_jnd[0], m.edge_severity_jnd[1], m.edge_severity_jnd[2], m.edge_severity_jnd[3],
                       m.active_crop.x, m.active_crop.y, m.active_crop.width, m.active_crop.height,
                       m.is_scene_cut ? 1 : 0);
    }
  }
  return o.str();
}

[[nodiscard]] inline std::string format_lines_json(const DirtyLinesSessionResult& sess,
                                                   EdgeRepairPreset preset,
                                                   bool include_trace = false) {
  std::ostringstream o;
  o << "{\n";
  o << std::format("  \"fidelis_version\": \"{}\",\n", FIDELIS_VERSION);
  o << "  \"tool\": \"lines\",\n";
  o << std::format("  \"compute_backend\": \"{}\",\n", report_json_escape(sess.compute_backend));
  o << std::format("  \"threads\": {},\n", sess.threads_used);
  o << std::format("  \"threshold_jnd\": {:.3f},\n", sess.range_threshold_jnd);
  o << std::format("  \"auto_crop\": {},\n", sess.auto_crop ? "true" : "false");
  o << std::format("  \"repair_preset\": \"{}\",\n", edge_repair_preset_name(preset));
  o << "  \"results\": [\n";
  for (size_t i = 0; i < sess.reports.size(); ++i) {
    const auto& r = sess.reports[i];
    o << "    {\n";
    o << std::format("      \"rank\": {},\n", i + 1);
    o << std::format("      \"input\": \"{}\",\n", report_json_escape(r.input_path));
    o << std::format("      \"cleanliness_score\": {:.2f},\n", r.cleanliness_score);
    o << std::format("      \"tier\": \"{}\",\n", metrics::dirty_lines_tier_name(r.tier));
    o << std::format("      \"severity_mean_jnd\": {:.4f},\n", r.severity_mean);
    o << std::format("      \"severity_p95_jnd\": {:.4f},\n", r.severity_p95);
    o << std::format("      \"peak_severity_jnd\": {:.4f},\n", r.peak_severity);
    o << std::format("      \"dirty_frames\": {},\n", r.dirty_frame_count);
    o << std::format("      \"frames_evaluated\": {},\n", r.frames_evaluated);
    o << std::format("      \"has_matte_bars\": {},\n", r.has_matte_bars ? "true" : "false");
    o << std::format("      \"has_variable_aspect\": {},\n", r.has_variable_aspect ? "true" : "false");
    o << std::format("      \"is_global_uniform_fix\": {},\n", r.is_global_uniform_fix ? "true" : "false");
    o << std::format("      \"recommended_crop\": {{\"x\": {}, \"y\": {}, \"width\": {}, \"height\": {}}},\n",
                     r.recommended_crop.x, r.recommended_crop.y, r.recommended_crop.width, r.recommended_crop.height);
    o << "      \"edges\": [";
    for (int e = 0; e < 4; ++e) {
      const auto& es = r.edges[e];
      o << std::format("{{\"side\": \"{}\", \"dominant_depth_px\": {}, \"max_depth_px\": {}, \"affected_pct\": {:.2f}, \"mean_jnd\": {:.4f}, \"peak_jnd\": {:.4f}, \"category\": \"{}\"}}{}",
                       metrics::edge_side_name(es.side), es.dominant_depth_px, es.max_depth_px,
                       es.affected_frame_pct, es.mean_severity_jnd, es.peak_severity_jnd,
                       metrics::dirty_line_category_name(es.dominant_category), (e < 3 ? ", " : ""));
    }
    o << "],\n";
    o << "      \"repair_slots\": [";
    for (size_t s = 0; s < r.repair_slots.size(); ++s) {
      const auto& sp = r.repair_slots[s];
      o << std::format("{{\"slot\": {}, \"left\": {}, \"top\": {}, \"right\": {}, \"bottom\": {}, \"frames\": {}, \"expr\": \"{}\"}}{}",
                       sp.slot_id, sp.depth[0], sp.depth[1], sp.depth[2], sp.depth[3], sp.frame_count,
                       report_json_escape(sp.format_avs_filter_expr(preset)), (s + 1 < r.repair_slots.size() ? ", " : ""));
    }
    o << "],\n";
    o << "      \"dirty_ranges\": [\n";
    for (size_t k = 0; k < r.dirty_ranges.size(); ++k) {
      const auto& rg = r.dirty_ranges[k];
      o << std::format("        {{\"start_frame\": {}, \"end_frame\": {}, \"start_time\": \"{}\", \"end_time\": \"{}\", \"left\": {}, \"top\": {}, \"right\": {}, \"bottom\": {}, \"mean_jnd\": {:.4f}, \"peak_jnd\": {:.4f}, \"slot\": {}, \"diagnosis\": \"{}\"}}{}\n",
                       rg.start_frame, rg.end_frame, format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec),
                       rg.edge_depth[0], rg.edge_depth[1], rg.edge_depth[2], rg.edge_depth[3],
                       rg.mean_severity_jnd, rg.peak_severity_jnd, resolve_lines_range_slot(r, k),
                       report_json_escape(rg.diagnosis), (k + 1 < r.dirty_ranges.size() ? "," : ""));
    }
    o << "      ]";
    if (include_trace) {
      o << ",\n      \"frame_trace\": [";
      for (size_t t = 0; t < r.frame_trace.size(); ++t) {
        const auto& ft = r.frame_trace[t];
        o << std::format("{{\"frame\": {}, \"score\": {:.2f}, \"sev_jnd\": {:.4f}, \"edges\": [{},{},{},{}]}}{}",
                         ft.frame_idx, ft.metrics.cleanliness_score, ft.metrics.frame_severity_jnd,
                         ft.metrics.edge_depth_px[0], ft.metrics.edge_depth_px[1],
                         ft.metrics.edge_depth_px[2], ft.metrics.edge_depth_px[3],
                         (t + 1 < r.frame_trace.size() ? ", " : ""));
      }
      o << "]";
    }
    o << "\n    }" << (i + 1 < sess.reports.size() ? "," : "") << "\n";
  }
  o << "  ]\n}\n";
  return o.str();
}

}  // namespace fidelis::grading
