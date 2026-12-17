#include "gui_state.hpp"

#include "fidelis/io/preflight.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace fidelis::gui {

std::optional<std::filesystem::path> GuiState::resolve_active_target_path() const {
  if (active_tab == ActiveTab::Check) {
    if (check_result.has_value() && !check_result->reports.empty()) {
      const int idx = std::clamp(selected_report_idx, 0, static_cast<int>(check_result->reports.size()) - 1);
      const std::string& name = check_result->reports[static_cast<size_t>(idx)].encode_path;
      for (const auto& p : check_encode_paths) {
        if (p.filename().string() == name || p.string() == name) return p;
      }
    }
    if (!check_encode_paths.empty()) {
      const int idx = std::clamp(selected_input_idx, 0, static_cast<int>(check_encode_paths.size()) - 1);
      return check_encode_paths[static_cast<size_t>(idx)];
    }
    return check_source_path;
  }
  if (active_tab == ActiveTab::Lines) {
    if (lines_result.has_value() && !lines_result->reports.empty()) {
      const int idx = std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1);
      const std::string& name = lines_result->reports[static_cast<size_t>(idx)].input_path;
      for (const auto& p : lines_input_paths) {
        if (p.filename().string() == name || p.string() == name) return p;
      }
    }
    if (!lines_input_paths.empty()) {
      const int idx = std::clamp(selected_input_idx, 0, static_cast<int>(lines_input_paths.size()) - 1);
      return lines_input_paths[static_cast<size_t>(idx)];
    }
    return std::nullopt;
  }
  if (band_result.has_value() && !band_result->reports.empty()) {
    const int idx = std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1);
    const std::string& name = band_result->reports[static_cast<size_t>(idx)].input_path;
    for (const auto& p : band_input_paths) {
      if (p.filename().string() == name || p.string() == name) return p;
    }
  }
  if (!band_input_paths.empty()) {
    const int idx = std::clamp(selected_input_idx, 0, static_cast<int>(band_input_paths.size()) - 1);
    return band_input_paths[static_cast<size_t>(idx)];
  }
  return band_ref_path;
}

std::optional<std::filesystem::path> GuiState::resolve_active_ref_path() const {
  if (active_tab == ActiveTab::Check) return check_source_path;
  if (active_tab == ActiveTab::Band) return band_ref_path;
  return std::nullopt;
}

void GuiState::apply_preview_result(PreviewLoadResult& res) {
  input_validation_error = res.validation_error;
  if (!res.validation_error.empty()) {
    status_message = res.validation_error;
    insp_ref_src_.reset(); insp_ref_path_.clear(); insp_ref_crop_.reset();
  }
  if (res.target_src) {
    insp_target_src_ = std::move(res.target_src);
    insp_target_path_ = res.target_path;
    total_frames = insp_target_src_->metadata().num_frames;
    current_fps = insp_target_src_->metadata().fps();
    current_frame = std::clamp(current_frame, 0, std::max(0, total_frames - 1));
  }
  if (res.validation_error.empty()) {
    if (res.ref_src) {
      insp_ref_src_ = std::move(res.ref_src);
      insp_ref_path_ = res.ref_path;
      insp_ref_crop_ = res.ref_crop;
    } else if (res.ref_path.empty()) {
      insp_ref_src_.reset(); insp_ref_path_.clear(); insp_ref_crop_.reset();
    }
    if (insp_target_src_ && status_message == "Loading clip preview...") {
      status_message = std::format("Loaded preview: {} ({}x{}, {} frames)",
                                   insp_target_path_.filename().string(),
                                   insp_target_src_->metadata().width, insp_target_src_->metadata().height, total_frames);
    }
  }
  if (res.reload_frame && insp_target_src_) seek_frame(current_frame);
}

bool GuiState::poll_preview() {
  std::optional<PreviewLoadResult> ready;
  {
    std::lock_guard<std::mutex> lk(preview_inbox_->mtx);
    if (preview_inbox_->pending.has_value()) {
      ready = std::move(preview_inbox_->pending);
      preview_inbox_->pending.reset();
    }
  }
  if (!ready.has_value()) return false;
  if (ready->req_id != preview_req_id_.load(std::memory_order_relaxed)) return false;
  preview_loading = false;
  apply_preview_result(*ready);
  return true;
}

void GuiState::wait_for_preview() {
  if (preview_thread_.joinable()) preview_thread_.join();
  poll_preview();
}

void GuiState::refresh_inspector_sources(bool reload_frame) {
  const auto target_p = resolve_active_target_path();
  const auto ref_p = resolve_active_ref_path();
  const auto all_targets = (active_tab == ActiveTab::Check) ? check_encode_paths
                         : (active_tab == ActiveTab::Band)  ? band_input_paths
                                                            : lines_input_paths;
  const uint64_t req_id = preview_req_id_.fetch_add(1, std::memory_order_relaxed) + 1;

  if (!target_p.has_value()) {
    input_validation_error.clear();
    preview_loading = false;
    insp_target_src_.reset(); insp_target_path_.clear();
    insp_ref_src_.reset(); insp_ref_path_.clear(); insp_ref_crop_.reset();
    total_frames = 0; current_frame = 0;
    cached_target_frame.reset(); cached_ref_frame.reset(); has_cached_ref = false;
    rendered = {};
    ++rendered_generation;
    return;
  }

  const bool need_target = (insp_target_path_ != *target_p || !insp_target_src_);
  const bool want_ref = (ref_p.has_value() && *ref_p != *target_p);
  const bool need_ref = want_ref && (insp_ref_path_ != *ref_p || !insp_ref_src_);
  const auto dec = decoder;
  const auto crop_opt = parse_crop_opt();

  auto run_load = [req_id, target_p = *target_p, ref_p, all_targets, need_target, want_ref, need_ref,
                   dec, crop_opt, reload_frame]() -> PreviewLoadResult {
    PreviewLoadResult res;
    res.req_id = req_id;
    res.target_path = target_p;
    res.reload_frame = reload_frame;
    res.validation_error = validate_ref_vs_targets_fast(ref_p, all_targets, dec);

    if (need_target) {
      if (auto s = io::open_preview_video_source(target_p, dec); s.has_value()) {
        res.target_src = std::move(*s);
      }
    }
    if (res.validation_error.empty() && want_ref) {
      res.ref_path = *ref_p;
      if (need_ref) {
        if (auto s = io::open_preview_video_source(*ref_p, dec); s.has_value()) {
          res.ref_src = std::move(*s);
          if (res.target_src && (res.ref_src->metadata().width != res.target_src->metadata().width ||
                                 res.ref_src->metadata().height != res.target_src->metadata().height)) {
            if (auto al = io::run_preflight_alignment(*res.ref_src, *res.target_src, crop_opt); al.has_value()) {
              res.ref_crop = al->source_crop;
            }
          }
        }
      }
    }
    return res;
  };

  if (async_preview_mode) {
    if (preview_thread_.joinable()) preview_thread_.detach();
    preview_loading = true;
    input_validation_error.clear();
    status_message = "Loading clip preview...";
    auto inbox = preview_inbox_;
    preview_thread_ = std::thread([inbox = std::move(inbox), fn = std::move(run_load)]() mutable {
      auto res = fn();
      std::lock_guard<std::mutex> lk(inbox->mtx);
      inbox->pending = std::move(res);
    });
  } else {
    auto res = run_load();
    apply_preview_result(res);
  }
}

void GuiState::select_report(int idx) {
  selected_report_idx = std::max(0, idx);
  selected_range_idx = -1;
  range_scroll_offset = 0;
  refresh_inspector_sources(true);
}

void GuiState::select_range(int idx) {
  selected_range_idx = idx;
  if (active_tab == ActiveTab::Band && band_result.has_value() && !band_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
    const auto& rgs = band_result->reports[ri].banded_ranges;
    if (idx >= 0 && idx < static_cast<int>(rgs.size())) {
      seek_frame(rgs[static_cast<size_t>(idx)].start_frame);
    }
  } else if (active_tab == ActiveTab::Check && check_result.has_value() && !check_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(check_result->reports.size()) - 1));
    const auto& wins = check_result->reports[ri].worst_windows;
    if (idx >= 0 && idx < static_cast<int>(wins.size())) {
      seek_frame(wins[static_cast<size_t>(idx)].start_frame);
    }
  } else if (active_tab == ActiveTab::Lines && lines_result.has_value() && !lines_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
    const auto& rgs = lines_result->reports[ri].dirty_ranges;
    if (idx >= 0 && idx < static_cast<int>(rgs.size())) {
      seek_frame(rgs[static_cast<size_t>(idx)].start_frame);
    }
  }
}

void GuiState::seek_frame(int frame_idx) {
  if (!insp_target_src_) return;
  const int max_f = std::max(0, insp_target_src_->metadata().num_frames - 1);
  current_frame = std::clamp(frame_idx, 0, max_f);
  if (insp_target_src_->read_frame(current_frame, cached_target_frame).has_value()) {
    cached_target_meta = insp_target_src_->metadata();
  }
  has_cached_ref = false;
  if (insp_ref_src_ && insp_ref_src_->read_frame(current_frame, cached_ref_frame).has_value()) {
    cached_ref_meta = insp_ref_src_->metadata();
    if (insp_ref_crop_.has_value()) {
      const auto& c = *insp_ref_crop_;
      if (c.x != 0 || c.y != 0 || c.width != cached_ref_frame.width() || c.height != cached_ref_frame.height()) {
        if (auto v = cached_ref_frame.cropped_view(c); v.has_value()) {
          cached_ref_frame = std::move(*v);
          cached_ref_meta.width = c.width;
          cached_ref_meta.height = c.height;
        }
      }
    }
    has_cached_ref = true;
  }
  frame_dirty = true;
  ensure_frame_rendered();
}

void GuiState::step_frame(int delta) { seek_frame(current_frame + delta); }

void GuiState::jump_prev_flagged() {
  if (active_tab == ActiveTab::Band && band_result.has_value() && !band_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
    const auto& rgs = band_result->reports[ri].banded_ranges;
    if (rgs.empty()) return;
    int target = static_cast<int>(rgs.size()) - 1;
    for (int i = static_cast<int>(rgs.size()) - 1; i >= 0; --i) {
      if (rgs[static_cast<size_t>(i)].start_frame < current_frame) { target = i; break; }
    }
    select_range(target);
  } else if (active_tab == ActiveTab::Check && check_result.has_value() && !check_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(check_result->reports.size()) - 1));
    const auto& ws = check_result->reports[ri].worst_windows;
    if (ws.empty()) return;
    const int nxt = (selected_range_idx <= 0) ? static_cast<int>(ws.size()) - 1 : (selected_range_idx - 1);
    select_range(nxt);
  } else if (active_tab == ActiveTab::Lines && lines_result.has_value() && !lines_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
    const auto& rgs = lines_result->reports[ri].dirty_ranges;
    if (rgs.empty()) return;
    int target = static_cast<int>(rgs.size()) - 1;
    for (int i = static_cast<int>(rgs.size()) - 1; i >= 0; --i) {
      if (rgs[static_cast<size_t>(i)].start_frame < current_frame) { target = i; break; }
    }
    select_range(target);
  }
}

void GuiState::jump_next_flagged() {
  if (active_tab == ActiveTab::Band && band_result.has_value() && !band_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
    const auto& rgs = band_result->reports[ri].banded_ranges;
    if (rgs.empty()) return;
    int target = 0;
    for (size_t i = 0; i < rgs.size(); ++i) {
      if (rgs[i].start_frame > current_frame) { target = static_cast<int>(i); break; }
    }
    select_range(target);
  } else if (active_tab == ActiveTab::Check && check_result.has_value() && !check_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(check_result->reports.size()) - 1));
    const auto& ws = check_result->reports[ri].worst_windows;
    if (ws.empty()) return;
    const int nxt = (selected_range_idx + 1) % static_cast<int>(ws.size());
    select_range(nxt);
  } else if (active_tab == ActiveTab::Lines && lines_result.has_value() && !lines_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
    const auto& rgs = lines_result->reports[ri].dirty_ranges;
    if (rgs.empty()) return;
    int target = 0;
    for (size_t i = 0; i < rgs.size(); ++i) {
      if (rgs[i].start_frame > current_frame) { target = static_cast<int>(i); break; }
    }
    select_range(target);
  }
}

void GuiState::ensure_frame_rendered() {
  if (!frame_dirty || cached_target_frame.width() <= 0 || cached_target_frame.data(0) == nullptr) return;
  FrameRenderOptions opts;
  opts.mode = view_mode;
  opts.ab_show_source = ab_show_source;
  opts.ab_split_wipe = ab_split_wipe;
  opts.ab_split_x = ab_split_x;
  opts.check_diff_heatmap = (active_tab == ActiveTab::Check);
  opts.sdr_white_nits = sdr_white_nits;
  opts.compute_lines_info = (active_tab == ActiveTab::Lines || view_mode == InspectorViewMode::EdgeStrips);
  opts.lines_auto_crop = lines_auto_crop;
  opts.lines_threshold_jnd = lines_threshold_jnd;
  opts.lines_manual_crop = parse_crop_opt();
  render_frame_bgra(cached_target_frame, cached_target_meta,
                    has_cached_ref ? &cached_ref_frame : nullptr,
                    has_cached_ref ? &cached_ref_meta : nullptr, opts, rendered);
  frame_dirty = false;
  ++rendered_generation;
}

void GuiState::update_hover_probe(int img_x, int img_y) {
  const bool use_src = (view_mode == InspectorViewMode::AbCompare && ab_show_source && has_cached_ref);
  hover_probe = probe_frame_pixel(use_src ? cached_ref_frame : cached_target_frame,
                                  use_src ? cached_ref_meta : cached_target_meta,
                                  rendered, sdr_white_nits, img_x, img_y);
}

std::expected<void, std::string> GuiState::export_conditional_reader(const std::filesystem::path& path) const {
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value() || lines_result->reports.empty()) return std::unexpected("No dirty-lines results to export");
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
    const std::vector<std::optional<int>> ovs = (ri < lines_range_overrides.size()) ? lines_range_overrides[ri] : std::vector<std::optional<int>>{};
    return write_text_file(path, grading::format_lines_conditional_reader_text(
                                     lines_result->reports[ri], *lines_result, lines_cr_config, path.filename().string(), ovs));
  }
  if (!band_result.has_value() || band_result->reports.empty()) return std::unexpected("No banding results to export");
  const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
  const std::vector<std::optional<int>> ovs = (ri < band_range_overrides.size()) ? band_range_overrides[ri] : std::vector<std::optional<int>>{};
  const std::string text = grading::format_conditional_reader_text(
      band_result->reports[ri], *band_result, cr_config, path.filename().string(), ovs);
  return write_text_file(path, text);
}

std::string GuiState::build_avisynth_snippet(const std::string& cr_filename) const {
  if (active_tab == ActiveTab::Lines) {
    if (lines_result.has_value() && !lines_result->reports.empty()) {
      const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
      const std::vector<std::optional<int>> ovs = (ri < lines_range_overrides.size()) ? lines_range_overrides[ri] : std::vector<std::optional<int>>{};
      return grading::format_lines_avisynth_snippet(lines_result->reports[ri], lines_cr_config, cr_filename, ovs);
    }
    return "# Run Dirty-Lines scan to generate AviSynth+ ContinuityFixer / BalanceBorders / FillMargins snippet.\n";
  }
  std::vector<int> ids;
  if (band_result.has_value() && !band_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
    const auto& rgs = band_result->reports[ri].banded_ranges;
    for (size_t k = 0; k < rgs.size(); ++k) {
      const int id = effective_range_cr_id(ri, k);
      if (id > 0) ids.push_back(id);
    }
  } else {
    for (int id : cr_config.category_ids) if (id > 0) ids.push_back(id);
  }
  return grading::format_avisynth_conditional_snippet(cr_filename, cr_config, ids);
}

std::string GuiState::default_log_filename() const {
  if (active_tab == ActiveTab::Check) {
    if (check_source_path.has_value()) return check_source_path->stem().string() + "_fidelis_check.log";
    return "fidelis_check.log";
  }
  if (active_tab == ActiveTab::Lines) {
    if (!lines_input_paths.empty()) return lines_input_paths[0].stem().string() + "_fidelis_lines.log";
    return "fidelis_lines.log";
  }
  if (band_ref_path.has_value()) return band_ref_path->stem().string() + "_fidelis_band.log";
  if (!band_input_paths.empty()) return band_input_paths[0].stem().string() + "_fidelis_band.log";
  return "fidelis_band.log";
}

std::expected<void, std::string> GuiState::export_replace_frames(const std::filesystem::path& path) const {
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value() || lines_result->reports.empty()) return std::unexpected("No dirty-lines results to export");
    const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(lines_result->reports.size()) - 1));
    return export_gui_lines_replace_frames(path, lines_result->reports[ri], *lines_result);
  }
  if (!band_result.has_value() || band_result->reports.empty()) return std::unexpected("No banding results to export");
  const size_t ri = static_cast<size_t>(std::clamp(selected_report_idx, 0, static_cast<int>(band_result->reports.size()) - 1));
  return export_gui_replace_frames(path, band_result->reports[ri], *band_result);
}

std::expected<bool, std::string> GuiState::export_log(const std::filesystem::path& path) const {
  if (active_tab == ActiveTab::Check) {
    if (!check_result.has_value()) return std::unexpected("No check results to export");
    const std::string src = check_source_path ? check_source_path->filename().string() : "source";
    return export_gui_check_log(path, src, *check_result);
  }
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value()) return std::unexpected("No dirty-lines results to export");
    return export_gui_lines_log(path, *lines_result, lines_cr_config.preset);
  }
  if (!band_result.has_value()) return std::unexpected("No banding results to export");
  return export_gui_band_log(path, *band_result);
}

std::expected<void, std::string> GuiState::export_json(const std::filesystem::path& path) const {
  if (active_tab == ActiveTab::Check) {
    if (!check_result.has_value()) return std::unexpected("No check results to export");
    const std::string src = check_source_path ? check_source_path->string() : "source";
    return export_gui_check_json(path, src, *check_result);
  }
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value()) return std::unexpected("No dirty-lines results to export");
    return export_gui_lines_json(path, *lines_result, lines_cr_config.preset);
  }
  if (!band_result.has_value()) return std::unexpected("No banding results to export");
  return export_gui_band_json(path, *band_result);
}

std::expected<void, std::string> GuiState::export_trace_csv(const std::filesystem::path& path) const {
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value()) return std::unexpected("No dirty-lines trace to export");
    return export_gui_lines_csv(path, *lines_result);
  }
  if (!band_result.has_value()) return std::unexpected("No banding trace to export");
  return export_gui_band_csv(path, *band_result);
}

}  // namespace fidelis::gui
