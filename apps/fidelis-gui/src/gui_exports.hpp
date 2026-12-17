#pragma once

#include "fidelis/grading/dirty_lines_export.hpp"
#include "fidelis/grading/report_format.hpp"
#include "fidelis/io/video_source.hpp"

#include <cmath>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fidelis::gui {

inline std::expected<void, std::string> write_text_file(const std::filesystem::path& path, const std::string& text) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path);
  if (!ofs) return std::unexpected("Failed to open for writing: " + path.string());
  ofs << text;
  if (!ofs) return std::unexpected("Failed to flush file: " + path.string());
  return {};
}

inline std::expected<void, std::string> export_gui_replace_frames(
    const std::filesystem::path& path,
    const grading::BandingInputReport& r,
    const grading::BandingSessionResult& sess) {
  return write_text_file(path, grading::format_replace_frames_single(r, sess));
}

inline std::expected<void, std::string> export_gui_band_csv(
    const std::filesystem::path& path,
    const grading::BandingSessionResult& sess) {
  std::ostringstream o;
  o << "input,frame,timestamp_sec,banding_score,severity_jnd,introduced_jnd,source_jnd,"
       "luma_jnd,shadow_jnd,chroma_jnd,flicker_jnd,banded_area_pct,grain_mask_jnd,scene_cut\n";
  for (const auto& r : sess.reports) {
    for (const auto& tr : r.frame_trace) {
      const auto& m = tr.metrics;
      o << std::format("\"{}\",{},{:.4f},{:.2f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.2f},{:.4f},{}\n",
                       grading::report_json_escape(r.input_path), tr.frame_idx, tr.timestamp_sec,
                       sess.has_reference ? m.introduced_score : m.banding_score,
                       m.severity_jnd, m.introduced_jnd, m.source_jnd,
                       m.luma_jnd, m.shadow_jnd, m.chroma_jnd, m.temporal_flicker_jnd,
                       m.banded_area_pct, m.grain_mask_jnd, m.is_scene_cut ? 1 : 0);
    }
  }
  return write_text_file(path, o.str());
}

inline std::expected<bool, std::string> export_gui_band_log(
    const std::filesystem::path& path,
    const grading::BandingSessionResult& sess) {
  const std::string text = grading::format_banding_human_report(sess, grading::current_local_timestamp());
  bool appended = false;
  auto ok = grading::append_log_report_file(path, text, appended);
  if (!ok) return std::unexpected(ok.error());
  return appended;
}

inline std::expected<void, std::string> export_gui_band_json(
    const std::filesystem::path& path,
    const grading::BandingSessionResult& sess) {
  return write_text_file(path, grading::serialize_banding_json(sess, false));
}

inline std::expected<bool, std::string> export_gui_check_log(
    const std::filesystem::path& path,
    const std::string& source_name,
    const grading::GradeSessionResult& sess) {
  const std::string text = grading::format_check_human_report(source_name, sess, grading::current_local_timestamp());
  bool appended = false;
  auto ok = grading::append_log_report_file(path, text, appended);
  if (!ok) return std::unexpected(ok.error());
  return appended;
}

inline std::expected<void, std::string> export_gui_check_json(
    const std::filesystem::path& path,
    const std::string& source_name,
    const grading::GradeSessionResult& sess) {
  return write_text_file(path, grading::serialize_check_json(source_name, sess));
}

inline std::expected<bool, std::string> export_gui_lines_log(
    const std::filesystem::path& path,
    const grading::DirtyLinesSessionResult& sess,
    grading::EdgeRepairPreset preset) {
  const std::string text = grading::format_lines_human_report(sess, preset, grading::current_local_timestamp());
  bool appended = false;
  auto ok = grading::append_log_report_file(path, text, appended);
  if (!ok) return std::unexpected(ok.error());
  return appended;
}

inline std::expected<void, std::string> export_gui_lines_json(
    const std::filesystem::path& path,
    const grading::DirtyLinesSessionResult& sess,
    grading::EdgeRepairPreset preset) {
  return write_text_file(path, grading::format_lines_json(sess, preset, false));
}

inline std::expected<void, std::string> export_gui_lines_csv(
    const std::filesystem::path& path,
    const grading::DirtyLinesSessionResult& sess) {
  return write_text_file(path, grading::format_lines_trace_csv(sess));
}

inline std::expected<void, std::string> export_gui_lines_replace_frames(
    const std::filesystem::path& path,
    const grading::DirtyLinesInputReport& rep,
    const grading::DirtyLinesSessionResult& sess) {
  return write_text_file(path, grading::format_lines_replace_frames_text(rep, sess));
}

inline std::string validate_ref_vs_targets_fast(const std::optional<std::filesystem::path>& ref_p,
                                                const std::vector<std::filesystem::path>& targets,
                                                io::DecoderBackend dec) {
  if (!ref_p.has_value() || targets.empty()) return {};
  auto sm = io::probe_video_metadata_fast(*ref_p, dec);
  if (!sm.has_value()) return "[ERROR] Cannot inspect reference '" + ref_p->filename().string() + "': " + sm.error();
  const double s_fps = sm->fps();
  const double s_sec = (sm->num_frames > 0 && s_fps > 1e-3) ? (sm->num_frames / s_fps) : 0.0;
  for (const auto& tp : targets) {
    if (tp == *ref_p) continue;
    auto em = io::probe_video_metadata_fast(tp, dec);
    if (!em.has_value()) return "[ERROR] Cannot inspect '" + tp.filename().string() + "': " + em.error();
    const double e_fps = em->fps();
    if (s_fps > 0.0 && e_fps > 0.0 && std::fabs(s_fps - e_fps) > 0.15) {
      return std::format("[ERROR] Frame rate mismatch: '{}' is {:.3f} fps vs '{}' is {:.3f} fps",
                         ref_p->filename().string(), s_fps, tp.filename().string(), e_fps);
    }
    const double e_sec = (em->num_frames > 0 && e_fps > 1e-3) ? (em->num_frames / e_fps) : 0.0;
    const bool frame_mismatch = (sm->num_frames > 0 && em->num_frames > 0 && std::abs(sm->num_frames - em->num_frames) > 2);
    const bool dur_mismatch = (s_sec > 0.0 && e_sec > 0.0 && std::fabs(s_sec - e_sec) > 0.40);
    if (frame_mismatch || dur_mismatch) {
      return std::format(
          "[ERROR] Clip duration mismatch: Source '{}' is {} ({}f) vs '{}' is {} ({}f). Clips must have matching length.",
          ref_p->filename().string(), grading::format_hms_timestamp(s_sec), sm->num_frames,
          tp.filename().string(), grading::format_hms_timestamp(e_sec), em->num_frames);
    }
    if (em->width > sm->width || em->height > sm->height) {
      return std::format("[ERROR] Resolution mismatch: '{}' ({}x{}) is larger than Source '{}' ({}x{})",
                         tp.filename().string(), em->width, em->height, ref_p->filename().string(), sm->width, sm->height);
    }
  }
  return {};
}

}  // namespace fidelis::gui
