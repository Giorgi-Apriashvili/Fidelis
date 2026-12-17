#pragma once

#include "json_writer.hpp"

#include "fidelis/grading/banding_analyzer.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fidelis::cli {

inline std::string format_banding_human_report(const grading::BandingSessionResult& res,
                                               const std::string& date_str) {
  return grading::format_banding_human_report(res, date_str);
}

inline std::expected<std::vector<std::filesystem::path>, std::string> write_banding_ranges(
    const std::filesystem::path& target,
    const grading::BandingSessionResult& res) {
  std::error_code ec;
  const bool treat_as_dir =
      target.filename().empty() || std::filesystem::is_directory(target, ec) ||
      (!target.has_extension() && res.reports.size() > 1);

  auto write_single_report = [&](std::ostream& ofs, const grading::BandingInputReport& r) {
    ofs << grading::format_replace_frames_single(r, res);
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

inline std::expected<std::vector<std::filesystem::path>, std::string> write_banding_conditional_reader(
    const std::optional<std::filesystem::path>& target_opt,
    const std::vector<std::filesystem::path>& input_paths,
    const grading::BandingSessionResult& res) {
  std::error_code ec;

  std::vector<bool> matched_input(input_paths.size(), false);
  auto find_anchor_path = [&](const grading::BandingInputReport& r) -> std::filesystem::path {
    for (size_t k = 0; k < input_paths.size(); ++k) {
      if (matched_input[k]) continue;
      if (input_paths[k].filename().string() == r.input_path || input_paths[k].string() == r.input_path) {
        matched_input[k] = true;
        return input_paths[k];
      }
    }
    return std::filesystem::path(r.input_path);
  };

  auto write_single_cr = [&](const std::filesystem::path& out_path,
                             const grading::BandingInputReport& r) -> std::expected<void, std::string> {
    if (out_path.has_parent_path()) std::filesystem::create_directories(out_path.parent_path(), ec);
    std::ofstream ofs(out_path);
    if (!ofs) return std::unexpected("Failed to write ConditionalReader file: " + out_path.string());

    ofs << std::format("# Fidelis v{} AviSynth+ ConditionalReader Banding Ranges\n", FIDELIS_VERSION);
    ofs << std::format("# Input: {} | Mode: {} | Threshold: {:.2f} JND | Ranges: {}\n",
                       r.input_path, res.has_reference ? ("Ref:" + res.reference_path) : "Blind",
                       res.range_threshold_jnd, r.banded_ranges.size());
    ofs << "# AviSynth+ usage:\n";
    ofs << "#   ConditionalFilter(src, debanded, src, \"IsBanded\")\n";
    ofs << std::format("#   ConditionalReader(\"{}\", \"IsBanded\", false)\n", out_path.filename().string());
    if (r.banded_ranges.empty()) {
      ofs << "# Detected ranges: none (all frames use Default False)\n";
    } else {
      ofs << "# Detected ranges (Start-End | Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis):\n";
      for (const auto& rg : r.banded_ranges) {
        const int len = rg.end_frame - rg.start_frame + 1;
        const double mean_s = res.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
        ofs << std::format("#   {}-{} | {:>4}f | {}-{} | sev {:.2f} (peak {:.2f}) | score {:.2f} | area {:.1f}% | {}\n",
                           rg.start_frame, rg.end_frame, len,
                           format_timestamp(rg.start_sec), format_timestamp(rg.end_sec),
                           mean_s, rg.peak_severity_jnd, rg.range_score, rg.banded_area_pct, rg.diagnosis);
      }
    }
    ofs << "Type Bool\n";
    ofs << "Default False\n";
    if (!r.banded_ranges.empty()) {
      ofs << "\n";
      for (const auto& rg : r.banded_ranges) {
        if (rg.start_frame == rg.end_frame) {
          ofs << std::format("{} True\n", rg.start_frame);
        } else {
          ofs << std::format("R {} {} True\n", rg.start_frame, rg.end_frame);
        }
      }
    }
    if (!ofs) return std::unexpected("Failed to flush ConditionalReader file: " + out_path.string());
    return {};
  };

  std::vector<std::filesystem::path> written;
  if (!target_opt.has_value()) {
    for (const auto& r : res.reports) {
      const auto anchor = find_anchor_path(r);
      const std::string fname = anchor.stem().string() + "_fidelis_conditionalreader.txt";
      const auto dir = anchor.parent_path();
      const auto out_p = dir.empty() ? std::filesystem::path(fname) : (dir / fname);
      auto ok = write_single_cr(out_p, r);
      if (!ok) return std::unexpected(ok.error());
      written.push_back(out_p);
    }
    return written;
  }

  const auto& target = *target_opt;
  const bool treat_as_dir =
      target.filename().empty() || std::filesystem::is_directory(target, ec) ||
      (!target.has_extension() && res.reports.size() > 1);

  if (treat_as_dir) {
    std::filesystem::create_directories(target, ec);
    for (const auto& r : res.reports) {
      const std::string stem = std::filesystem::path(r.input_path).stem().string();
      const auto out_p = target / (stem + "_fidelis_conditionalreader.txt");
      auto ok = write_single_cr(out_p, r);
      if (!ok) return std::unexpected(ok.error());
      written.push_back(out_p);
    }
  } else if (res.reports.size() == 1) {
    auto ok = write_single_cr(target, res.reports[0]);
    if (!ok) return std::unexpected(ok.error());
    written.push_back(target);
  } else {
    const auto parent = target.parent_path();
    const std::string t_stem = target.stem().string();
    const std::string t_ext = target.extension().string();
    for (const auto& r : res.reports) {
      const std::string r_stem = std::filesystem::path(r.input_path).stem().string();
      const std::string fname = t_stem + "_" + r_stem + t_ext;
      const auto out_p = parent.empty() ? std::filesystem::path(fname) : (parent / fname);
      auto ok = write_single_cr(out_p, r);
      if (!ok) return std::unexpected(ok.error());
      written.push_back(out_p);
    }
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
  std::ofstream ofs(path);
  if (!ofs) return false;
  ofs << grading::serialize_banding_json(res, include_trace);
  return static_cast<bool>(ofs);
}

}  // namespace fidelis::cli
