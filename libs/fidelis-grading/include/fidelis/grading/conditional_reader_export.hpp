#pragma once

#include "fidelis/grading/banding_analyzer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef FIDELIS_VERSION
#define FIDELIS_VERSION "1.0.0"
#endif

namespace fidelis::grading {

struct ConditionalReaderConfig {
  bool use_int_mode = true;
  std::string variable_name = "st";
  // Order matches metrics::BandingCategory:
  // [0]=DarkShadowLuma, [1]=MidtoneSkyLuma, [2]=ChromaGradient, [3]=TemporalFlicker, [4]=SubtleContouring
  std::array<int, static_cast<size_t>(metrics::BandingCategory::Count)> category_ids = {1, 2, 2, 1, 1};
};

[[nodiscard]] inline std::string format_hms_timestamp(double sec) {
  if (sec < 0.0) sec = 0.0;
  const int total_ms = static_cast<int>(std::llround(sec * 1000.0));
  const int ms = total_ms % 1000;
  const int total_s = total_ms / 1000;
  const int s = total_s % 60;
  const int total_m = total_s / 60;
  const int m = total_m % 60;
  const int h = total_m / 60;
  return std::format("{:02d}:{:02d}:{:02d}.{:03d}", h, m, s, ms);
}

[[nodiscard]] inline int resolve_range_cr_id(
    const metrics::BandedRange& rg,
    const ConditionalReaderConfig& cfg,
    std::optional<int> manual_override = std::nullopt) noexcept {
  if (manual_override.has_value()) return std::max(0, *manual_override);
  const size_t idx = static_cast<size_t>(rg.category);
  if (idx >= cfg.category_ids.size()) return 1;
  return std::max(0, cfg.category_ids[idx]);
}

[[nodiscard]] inline std::string format_avisynth_conditional_snippet(
    const std::string& cr_filename,
    const ConditionalReaderConfig& cfg,
    const std::vector<int>& active_ids) {
  const std::string var = cfg.variable_name.empty() ? (cfg.use_int_mode ? "st" : "IsBanded") : cfg.variable_name;
  std::ostringstream o;
  if (!cfg.use_int_mode) {
    o << "# Selective debanding via AviSynth+ ConditionalFilter + ConditionalReader\n";
    o << std::format("ConditionalFilter(last, debanded, last, \"{}\")\n", var);
    o << std::format("ConditionalReader(\"{}\", \"{}\", false)\n", cr_filename, var);
    return o.str();
  }
  int max_id = 0;
  for (int id : active_ids) max_id = std::max(max_id, id);
  if (max_id <= 0) max_id = 2;

  o << "# Selective debanding via AviSynth+ ConditionalSelect + ConditionalReader\n";
  o << "# Slot 0: last (untouched)";
  for (int k = 1; k <= max_id; ++k) {
    if (max_id == 2) {
      o << std::format(" | Slot {}: {}", k, (k == 1 ? "db_dark" : "db_light"));
    } else {
      o << std::format(" | Slot {}: db_{}", k, k);
    }
  }
  o << "\n";
  o << std::format("ConditionalSelect(\"{}\", last", var);
  for (int k = 1; k <= max_id; ++k) {
    if (max_id == 2) {
      o << (k == 1 ? ", db_dark" : ", db_light");
    } else {
      o << std::format(", db_{}", k);
    }
  }
  o << ")\n";
  o << std::format("ConditionalReader(\"{}\", \"{}\")\n", cr_filename, var);
  return o.str();
}

[[nodiscard]] inline std::string format_conditional_reader_text(
    const BandingInputReport& report,
    const BandingSessionResult& session,
    const ConditionalReaderConfig& cfg,
    const std::string& out_filename,
    const std::vector<std::optional<int>>& range_overrides = {}) {
  struct EmittedRange {
    const metrics::BandedRange* rg = nullptr;
    int id = 0;
  };
  std::vector<EmittedRange> active;
  std::vector<int> active_ids;
  active.reserve(report.banded_ranges.size());
  for (size_t i = 0; i < report.banded_ranges.size(); ++i) {
    const std::optional<int> ov = (i < range_overrides.size()) ? range_overrides[i] : std::nullopt;
    const int id = resolve_range_cr_id(report.banded_ranges[i], cfg, ov);
    if (id > 0) {
      active.push_back({&report.banded_ranges[i], id});
      active_ids.push_back(id);
    }
  }

  std::ostringstream o;
  o << std::format("# Fidelis v{} AviSynth+ ConditionalReader Banding Ranges\n", FIDELIS_VERSION);
  o << std::format("# Input: {} | Mode: {} | Threshold: {:.2f} JND | Active Ranges: {} / {}\n",
                   report.input_path, session.has_reference ? ("Ref:" + session.reference_path) : "Blind",
                   session.range_threshold_jnd, active.size(), report.banded_ranges.size());
  if (cfg.use_int_mode) {
    o << "# Category IDs (0 = skip / Default 0):";
    for (size_t k = 0; k < cfg.category_ids.size(); ++k) {
      o << std::format(" [{}={}]",
                       metrics::banding_category_name(static_cast<metrics::BandingCategory>(k)),
                       cfg.category_ids[k]);
    }
    o << "\n";
  }
  o << "# AviSynth+ usage:\n";
  std::istringstream snip(format_avisynth_conditional_snippet(out_filename, cfg, active_ids));
  std::string line;
  while (std::getline(snip, line)) {
    if (!line.empty() && line[0] != '#') o << "#   " << line << "\n";
  }

  if (active.empty()) {
    o << (cfg.use_int_mode ? "# Active ranges: none (all frames use Default 0)\n"
                           : "# Active ranges: none (all frames use Default False)\n");
  } else {
    o << "# Active ranges (ID | Start-End | Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis):\n";
    for (const auto& er : active) {
      const auto& rg = *er.rg;
      const int len = rg.end_frame - rg.start_frame + 1;
      const double mean_s = session.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
      o << std::format("#   ID {:>2} | {}-{} | {:>4}f | {}-{} | sev {:.2f} (peak {:.2f}) | score {:.2f} | area {:.1f}% | {}\n",
                       er.id, rg.start_frame, rg.end_frame, len,
                       format_hms_timestamp(rg.start_sec), format_hms_timestamp(rg.end_sec),
                       mean_s, rg.peak_severity_jnd, rg.range_score, rg.banded_area_pct, rg.diagnosis);
    }
  }

  if (cfg.use_int_mode) {
    o << "Type int\n";
    o << "Default 0\n";
    if (!active.empty()) {
      o << "\n";
      for (const auto& er : active) {
        if (er.rg->start_frame == er.rg->end_frame) {
          o << std::format("{} {}\n", er.rg->start_frame, er.id);
        } else {
          o << std::format("R {} {} {}\n", er.rg->start_frame, er.rg->end_frame, er.id);
        }
      }
    }
  } else {
    o << "Type Bool\n";
    o << "Default False\n";
    if (!active.empty()) {
      o << "\n";
      for (const auto& er : active) {
        if (er.rg->start_frame == er.rg->end_frame) {
          o << std::format("{} True\n", er.rg->start_frame);
        } else {
          o << std::format("R {} {} True\n", er.rg->start_frame, er.rg->end_frame);
        }
      }
    }
  }
  return o.str();
}

}  // namespace fidelis::grading
