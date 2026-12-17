#include "gui_state.hpp"

#include "fidelis/compute/vulkan_banding_pipeline.hpp"
#include "fidelis/core/update.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <sstream>

namespace fidelis::gui {

namespace {

bool is_supported_media_file(const std::filesystem::path& p) {
  std::string ext = p.extension().string();
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".avs" || ext == ".vpy" || ext == ".mkv" || ext == ".mp4" || ext == ".m2ts" ||
         ext == ".ts" || ext == ".avi" || ext == ".mov" || ext == ".webm" || ext == ".y4m" || ext == ".yuv";
}

}  // namespace

GuiState::GuiState() {
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  auto vk = compute::VulkanBandingPipeline::try_create();
  if (vk && vk->is_available()) {
    detected_gpu_label = std::format("Vulkan: {} + AVX2 ({}T)", vk->device_name(), hw);
  } else {
    detected_gpu_label = std::format("CPU AVX2 ({}T)", hw);
  }
}

GuiState::~GuiState() {
  request_cancel();
  preview_req_id_.fetch_add(1, std::memory_order_relaxed);
  if (worker_thread_.joinable()) worker_thread_.join();
  if (preview_thread_.joinable()) preview_thread_.join();
  if (update_thread_.joinable()) update_thread_.join();
}

void GuiState::add_dropped_files(const std::vector<std::filesystem::path>& files) {
  int added = 0;
  for (const auto& f : files) {
    if (!is_supported_media_file(f)) continue;
    if (active_tab == ActiveTab::Check) {
      if (!check_source_path.has_value()) {
        check_source_path = f;
      } else {
        check_encode_paths.push_back(f);
      }
    } else if (active_tab == ActiveTab::Band) {
      band_input_paths.push_back(f);
    } else {
      lines_input_paths.push_back(f);
    }
    ++added;
  }
  if (added > 0) {
    status_message = std::format("Added {} file(s).", added);
    refresh_inspector_sources(true);
  }
}

void GuiState::set_reference_file(const std::filesystem::path& path) {
  if (active_tab == ActiveTab::Check) check_source_path = path;
  else band_ref_path = path;
  status_message = "Reference set: " + path.filename().string();
  refresh_inspector_sources(true);
}

void GuiState::clear_reference_file() {
  if (active_tab == ActiveTab::Check) check_source_path.reset();
  else band_ref_path.reset();
  refresh_inspector_sources(true);
}

void GuiState::remove_selected_input() {
  auto& list = (active_tab == ActiveTab::Check) ? check_encode_paths
             : (active_tab == ActiveTab::Band)  ? band_input_paths
                                                : lines_input_paths;
  if (list.empty()) return;
  const int idx = std::clamp(selected_input_idx, 0, static_cast<int>(list.size()) - 1);
  list.erase(list.begin() + idx);
  selected_input_idx = std::clamp(idx, 0, std::max(0, static_cast<int>(list.size()) - 1));
  refresh_inspector_sources(true);
}

void GuiState::clear_inputs() {
  if (active_tab == ActiveTab::Check) {
    check_source_path.reset();
    check_encode_paths.clear();
  } else if (active_tab == ActiveTab::Band) {
    band_ref_path.reset();
    band_input_paths.clear();
  } else {
    lines_input_paths.clear();
  }
  selected_input_idx = 0;
  refresh_inspector_sources(true);
}

void GuiState::cycle_backend() {
  if (backend == grading::ComputeBackendPref::Auto) backend = grading::ComputeBackendPref::Vulkan;
  else if (backend == grading::ComputeBackendPref::Vulkan) backend = grading::ComputeBackendPref::Cpu;
  else backend = grading::ComputeBackendPref::Auto;
}

void GuiState::cycle_decoder() {
  if (decoder == io::DecoderBackend::Auto) decoder = io::DecoderBackend::AviSynth;
  else if (decoder == io::DecoderBackend::AviSynth) decoder = io::DecoderBackend::Ffmpeg;
  else decoder = io::DecoderBackend::Auto;
}

void GuiState::cycle_stride() {
  if (frame_stride == 1) frame_stride = 5;
  else if (frame_stride == 5) frame_stride = 10;
  else frame_stride = 1;
}

void GuiState::adjust_threshold(double delta) {
  if (active_tab == ActiveTab::Lines) {
    lines_threshold_jnd = std::clamp(std::round((lines_threshold_jnd + delta) * 20.0) / 20.0, 0.25, 6.0);
    frame_dirty = true;
  } else {
    band_threshold_jnd = std::clamp(std::round((band_threshold_jnd + delta) * 20.0) / 20.0, 0.25, 6.0);
  }
}

void GuiState::toggle_lines_autocrop() {
  lines_auto_crop = !lines_auto_crop;
  frame_dirty = true;
}

void GuiState::cycle_repair_preset() {
  if (lines_cr_config.preset == grading::EdgeRepairPreset::ContinuityFixer) {
    lines_cr_config.preset = grading::EdgeRepairPreset::BalanceBorders;
  } else if (lines_cr_config.preset == grading::EdgeRepairPreset::BalanceBorders) {
    lines_cr_config.preset = grading::EdgeRepairPreset::FillMargins;
  } else {
    lines_cr_config.preset = grading::EdgeRepairPreset::ContinuityFixer;
  }
}

void GuiState::toggle_cr_mode() {
  if (active_tab == ActiveTab::Lines) {
    lines_cr_config.use_int_mode = !lines_cr_config.use_int_mode;
    if (lines_cr_config.use_int_mode && lines_cr_config.variable_name == "HasDirtyLines") lines_cr_config.variable_name = "dl";
    if (!lines_cr_config.use_int_mode && lines_cr_config.variable_name == "dl") lines_cr_config.variable_name = "HasDirtyLines";
    return;
  }
  cr_config.use_int_mode = !cr_config.use_int_mode;
  if (cr_config.use_int_mode && cr_config.variable_name == "IsBanded") cr_config.variable_name = "st";
  if (!cr_config.use_int_mode && cr_config.variable_name == "st") cr_config.variable_name = "IsBanded";
}

void GuiState::adjust_category_cr_id(size_t cat_idx, int delta) {
  if (cat_idx >= cr_config.category_ids.size()) return;
  cr_config.category_ids[cat_idx] = std::clamp(cr_config.category_ids[cat_idx] + delta, 0, 99);
}

void GuiState::adjust_range_cr_id(size_t rep_idx, size_t range_idx, int delta) {
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value() || rep_idx >= lines_result->reports.size()) return;
    const auto& rep = lines_result->reports[rep_idx];
    if (range_idx >= rep.dirty_ranges.size()) return;
    if (lines_range_overrides.size() != lines_result->reports.size()) {
      lines_range_overrides.resize(lines_result->reports.size());
    }
    auto& ovs = lines_range_overrides[rep_idx];
    if (ovs.size() != rep.dirty_ranges.size()) ovs.resize(rep.dirty_ranges.size());
    const int cur = effective_range_cr_id(rep_idx, range_idx);
    ovs[range_idx] = std::clamp(cur + delta, 0, 99);
    return;
  }
  if (!band_result.has_value() || rep_idx >= band_result->reports.size()) return;
  const auto& rep = band_result->reports[rep_idx];
  if (range_idx >= rep.banded_ranges.size()) return;
  if (band_range_overrides.size() != band_result->reports.size()) {
    band_range_overrides.resize(band_result->reports.size());
  }
  auto& ovs = band_range_overrides[rep_idx];
  if (ovs.size() != rep.banded_ranges.size()) ovs.resize(rep.banded_ranges.size());
  const int cur = effective_range_cr_id(rep_idx, range_idx);
  ovs[range_idx] = std::clamp(cur + delta, 0, 99);
}

int GuiState::effective_range_cr_id(size_t rep_idx, size_t range_idx) const noexcept {
  if (active_tab == ActiveTab::Lines) {
    if (!lines_result.has_value() || rep_idx >= lines_result->reports.size()) return 0;
    const auto& rep = lines_result->reports[rep_idx];
    if (range_idx >= rep.dirty_ranges.size()) return 0;
    std::optional<int> ov;
    if (rep_idx < lines_range_overrides.size() && range_idx < lines_range_overrides[rep_idx].size()) {
      ov = lines_range_overrides[rep_idx][range_idx];
    }
    return grading::resolve_lines_range_slot(rep, range_idx, ov);
  }
  if (!band_result.has_value() || rep_idx >= band_result->reports.size()) return 0;
  const auto& rep = band_result->reports[rep_idx];
  if (range_idx >= rep.banded_ranges.size()) return 0;
  std::optional<int> ov;
  if (rep_idx < band_range_overrides.size() && range_idx < band_range_overrides[rep_idx].size()) {
    ov = band_range_overrides[rep_idx][range_idx];
  }
  return grading::resolve_range_cr_id(rep.banded_ranges[range_idx], cr_config, ov);
}

std::optional<core::CropRect> GuiState::parse_crop_opt() const {
  if (manual_crop_text.empty()) return std::nullopt;
  int vals[4] = {};
  std::stringstream ss(manual_crop_text);
  std::string tok;
  int idx = 0;
  while (std::getline(ss, tok, ':') && idx < 4) {
    try { vals[idx++] = std::stoi(tok); }
    catch (...) { return std::nullopt; }
  }
  if (idx != 4 || vals[0] < 0 || vals[1] < 0 || vals[2] <= 0 || vals[3] <= 0) return std::nullopt;
  return core::CropRect{vals[0], vals[1], vals[2], vals[3]};
}

bool GuiState::start_run() {
  if (is_running) return false;
  if (preview_loading) {
    status_message = "Wait for clip validation / preview to finish before running.";
    return false;
  }
  if (!input_validation_error.empty()) {
    status_message = input_validation_error;
    return false;
  }
  if (worker_thread_.joinable()) worker_thread_.join();

  if (active_tab == ActiveTab::Check) {
    if (!check_source_path.has_value() || check_encode_paths.empty()) {
      status_message = "Check requires 1 Source file and at least 1 Encode file.";
      return false;
    }
  } else if (active_tab == ActiveTab::Band) {
    if (band_input_paths.empty()) {
      status_message = "Banding analysis requires at least 1 input video or AviSynth script.";
      return false;
    }
  } else {
    if (lines_input_paths.empty()) {
      status_message = "Dirty-lines analysis requires at least 1 input video or AviSynth script.";
      return false;
    }
  }

  cancel_flag_.store(false, std::memory_order_relaxed);
  is_running = true;
  running_tab = active_tab;
  progress_done = progress_total = 0;
  progress_fps = 0.0;
  {
    std::lock_guard<std::mutex> lk(worker_mtx_);
    worker_finished_ = false;
    pending_done_ = pending_total_ = 0;
    pending_fps_ = 0.0;
    has_pending_check_ = has_pending_band_ = has_pending_lines_ = false;
  }
  status_message = (active_tab == ActiveTab::Check) ? "Running transparency check..."
                 : (active_tab == ActiveTab::Band)  ? "Running banding analysis..."
                                                    : "Running dirty-lines analysis...";

  const auto crop_opt = parse_crop_opt();
  const auto pref_backend = backend;
  const auto pref_decoder = decoder;
  const int sf = start_frame, mf = max_frames, st = frame_stride;
  const float nits = sdr_white_nits;
  const double thr = (active_tab == ActiveTab::Lines) ? lines_threshold_jnd : band_threshold_jnd;
  const bool lac = lines_auto_crop;

  if (active_tab == ActiveTab::Check) {
    const auto src_p = *check_source_path;
    const auto enc_ps = check_encode_paths;
    worker_thread_ = std::thread([this, src_p, enc_ps, crop_opt, pref_backend, pref_decoder, sf, mf, st, nits]() {
      grading::GradeOptions opts;
      opts.backend = pref_backend;
      opts.decoder = pref_decoder;
      opts.manual_crop = crop_opt;
      opts.start_frame = sf;
      opts.max_frames = mf;
      opts.frame_stride = st;
      opts.sdr_white_nits = nits;
      opts.keep_frame_trace = true;
      opts.cancel_requested = &cancel_flag_;
      opts.on_progress = [this](int d, int tot, double fps) {
        std::lock_guard<std::mutex> lk(worker_mtx_);
        pending_done_ = d; pending_total_ = tot; pending_fps_ = fps;
      };
      auto res = grading::grade_encode_files(src_p, enc_ps, opts);
      std::lock_guard<std::mutex> lk(worker_mtx_);
      pending_check_res_ = std::move(res);
      has_pending_check_ = true;
      worker_finished_ = true;
    });
  } else if (active_tab == ActiveTab::Band) {
    const auto ref_p = band_ref_path;
    const auto in_ps = band_input_paths;
    worker_thread_ = std::thread([this, ref_p, in_ps, crop_opt, pref_backend, pref_decoder, sf, mf, st, nits, thr]() {
      grading::BandingOptions opts;
      opts.backend = pref_backend;
      opts.decoder = pref_decoder;
      opts.manual_crop = crop_opt;
      opts.start_frame = sf;
      opts.max_frames = mf;
      opts.frame_stride = st;
      opts.sdr_white_nits = nits;
      opts.range_threshold_jnd = thr;
      opts.keep_frame_trace = true;
      opts.cancel_requested = &cancel_flag_;
      opts.on_progress = [this](int d, int tot, double fps) {
        std::lock_guard<std::mutex> lk(worker_mtx_);
        pending_done_ = d; pending_total_ = tot; pending_fps_ = fps;
      };
      auto res = grading::analyze_banding_files(ref_p, in_ps, opts);
      std::lock_guard<std::mutex> lk(worker_mtx_);
      pending_band_res_ = std::move(res);
      has_pending_band_ = true;
      worker_finished_ = true;
    });
  } else {
    const auto in_ps = lines_input_paths;
    worker_thread_ = std::thread([this, in_ps, crop_opt, lac, pref_backend, pref_decoder, sf, mf, st, nits, thr]() {
      grading::DirtyLinesOptions opts;
      opts.backend = pref_backend;
      opts.decoder = pref_decoder;
      opts.auto_crop = lac;
      opts.manual_crop = crop_opt;
      opts.start_frame = sf;
      opts.max_frames = mf;
      opts.frame_stride = st;
      opts.sdr_white_nits = nits;
      opts.range_threshold_jnd = thr;
      opts.keep_frame_trace = true;
      opts.cancel_requested = &cancel_flag_;
      opts.on_progress = [this](int d, int tot, double fps) {
        std::lock_guard<std::mutex> lk(worker_mtx_);
        pending_done_ = d; pending_total_ = tot; pending_fps_ = fps;
      };
      auto res = grading::analyze_dirty_lines_files(in_ps, opts);
      std::lock_guard<std::mutex> lk(worker_mtx_);
      pending_lines_res_ = std::move(res);
      has_pending_lines_ = true;
      worker_finished_ = true;
    });
  }
  return true;
}

void GuiState::request_cancel() {
  if (is_running) {
    cancel_flag_.store(true, std::memory_order_relaxed);
    status_message = "Cancelling...";
  }
}

bool GuiState::poll_worker() {
  if (!is_running) return false;
  bool done = false;
  {
    std::lock_guard<std::mutex> lk(worker_mtx_);
    progress_done = pending_done_;
    progress_total = pending_total_;
    progress_fps = pending_fps_;
    done = worker_finished_;
  }
  if (!done) return true;

  if (worker_thread_.joinable()) worker_thread_.join();
  is_running = false;
  if (has_pending_check_) {
    if (pending_check_res_.has_value()) {
      check_result = std::move(*pending_check_res_);
      selected_report_idx = 0;
      selected_range_idx = -1;
      status_message = std::format("Check complete ({} frames, {})",
                                   check_result->frames_evaluated, check_result->compute_backend);
      refresh_inspector_sources(true);
    } else {
      status_message = "Check stopped: " + pending_check_res_.error();
    }
    has_pending_check_ = false;
  } else if (has_pending_band_) {
    if (pending_band_res_.has_value()) {
      band_result = std::move(*pending_band_res_);
      band_range_overrides.assign(band_result->reports.size(), {});
      for (size_t i = 0; i < band_result->reports.size(); ++i) {
        band_range_overrides[i].resize(band_result->reports[i].banded_ranges.size());
      }
      selected_report_idx = 0;
      selected_range_idx = (!band_result->reports.empty() && !band_result->reports[0].banded_ranges.empty()) ? 0 : -1;
      range_scroll_offset = 0;
      status_message = std::format("Banding analysis complete ({} frames, {})",
                                   band_result->total_frames_evaluated, band_result->compute_backend);
      refresh_inspector_sources(false);
      if (selected_range_idx == 0) {
        seek_frame(band_result->reports[0].banded_ranges[0].start_frame);
      } else {
        seek_frame(0);
      }
    } else {
      status_message = "Banding analysis stopped: " + pending_band_res_.error();
    }
    has_pending_band_ = false;
  } else if (has_pending_lines_) {
    if (pending_lines_res_.has_value()) {
      lines_result = std::move(*pending_lines_res_);
      lines_range_overrides.assign(lines_result->reports.size(), {});
      for (size_t i = 0; i < lines_result->reports.size(); ++i) {
        lines_range_overrides[i].resize(lines_result->reports[i].dirty_ranges.size());
      }
      selected_report_idx = 0;
      selected_range_idx = (!lines_result->reports.empty() && !lines_result->reports[0].dirty_ranges.empty()) ? 0 : -1;
      range_scroll_offset = 0;
      status_message = std::format("Dirty-lines analysis complete ({} frames, {})",
                                   lines_result->total_frames_evaluated, lines_result->compute_backend);
      refresh_inspector_sources(false);
      if (selected_range_idx == 0) {
        seek_frame(lines_result->reports[0].dirty_ranges[0].start_frame);
      } else {
        seek_frame(0);
      }
    } else {
      status_message = "Dirty-lines analysis stopped: " + pending_lines_res_.error();
    }
    has_pending_lines_ = false;
  }
  return true;
}

void GuiState::wait_for_worker() {
  while (is_running) {
    poll_worker();
    if (is_running) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

void GuiState::start_update_check() {
  if (update_checking_) return;
  if (update_thread_.joinable()) update_thread_.join();
  update_checking_ = true;
  update_done_ = false;
  update_status_label = "Checking...";
  update_thread_ = std::thread([this]() {
    auto res = core::update::check();
    std::string msg = !res.has_value() ? "Update check failed"
                    : res->available() ? std::format("v{} available (run 'fidelis update')", core::update::to_string(res->release.version))
                                       : std::format("v{} (up to date)", core::update::to_string(res->current));
    std::lock_guard<std::mutex> lk(update_mtx_);
    pending_update_msg_ = std::move(msg);
    update_done_ = true;
  });
}

void GuiState::poll_update_check() {
  if (!update_checking_) return;
  std::string msg;
  bool done = false;
  {
    std::lock_guard<std::mutex> lk(update_mtx_);
    if (update_done_) { msg = std::move(pending_update_msg_); done = true; }
  }
  if (done) {
    if (update_thread_.joinable()) update_thread_.join();
    update_checking_ = false;
    update_status_label = msg;
    status_message = "Update: " + msg;
  }
}

}  // namespace fidelis::gui
