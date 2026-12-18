#pragma once

#include "frame_renderer.hpp"
#include "gui_exports.hpp"

#include "fidelis/core/update.hpp"
#include "fidelis/grading/banding_analyzer.hpp"
#include "fidelis/grading/conditional_reader_export.hpp"
#include "fidelis/grading/dirty_lines_analyzer.hpp"
#include "fidelis/grading/transparency_grader.hpp"
#include "fidelis/io/video_source.hpp"

#include <atomic>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fidelis::gui {

enum class ActiveTab : uint8_t { Check = 0, Band = 1, Lines = 2 };

enum class EditField : uint8_t {
  None = 0,
  CrVarName = 1,
  CropText = 2
};

enum class GuiUpdatePhase : uint8_t {
  Idle = 0,
  Checking = 1,
  Available = 2,
  Downloading = 3,
  ReadyToRestart = 4
};

struct GuiState {
  GuiState();
  ~GuiState();

  GuiState(const GuiState&) = delete;
  GuiState& operator=(const GuiState&) = delete;

  // Tab & input queues
  ActiveTab active_tab = ActiveTab::Band;
  std::optional<std::filesystem::path> check_source_path;
  std::vector<std::filesystem::path> check_encode_paths;
  std::optional<std::filesystem::path> band_ref_path;
  std::vector<std::filesystem::path> band_input_paths;
  std::vector<std::filesystem::path> lines_input_paths;
  int selected_input_idx = 0;

  // Shared scan settings
  grading::ComputeBackendPref backend = grading::ComputeBackendPref::Auto;
  io::DecoderBackend decoder = io::DecoderBackend::Auto;
  double band_threshold_jnd = 1.0;
  double lines_threshold_jnd = 1.0;
  bool lines_auto_crop = true;
  int start_frame = 0;
  int max_frames = 0;
  int frame_stride = 1;
  std::string manual_crop_text;
  float sdr_white_nits = 100.0f;

  // Pre-check & post-check ConditionalReader configuration
  grading::ConditionalReaderConfig cr_config;
  std::vector<std::vector<std::optional<int>>> band_range_overrides;
  grading::DirtyLinesCrConfig lines_cr_config;
  std::vector<std::vector<std::optional<int>>> lines_range_overrides;

  // Inline text editing focus
  EditField active_edit = EditField::None;

  // Scan results
  std::optional<grading::GradeSessionResult> check_result;
  std::optional<grading::BandingSessionResult> band_result;
  std::optional<grading::DirtyLinesSessionResult> lines_result;
  int selected_report_idx = 0;
  int selected_range_idx = -1;
  int range_scroll_offset = 0;

  // Background worker status
  bool is_running = false;
  ActiveTab running_tab = ActiveTab::Band;
  int progress_done = 0;
  int progress_total = 0;
  double progress_fps = 0.0;
  std::string status_message = "Ready - drop .avs / .mkv / .y4m files or click + Add Files";
  std::string input_validation_error;
  std::string detected_gpu_label = "Detecting...";
  std::string update_status_label;
  GuiUpdatePhase update_phase = GuiUpdatePhase::Idle;
  std::optional<core::update::Check> available_update;
  int update_download_pct = -1;
  bool update_restart_requested = false;
  bool async_preview_mode = false;
  bool preview_loading = false;

  // Frame Inspector state
  InspectorViewMode view_mode = InspectorViewMode::NormalSdr;
  bool ab_show_source = false;
  bool ab_split_wipe = false;
  float ab_split_x = 0.5f;
  float zoom = 0.0f;  // 0.0 = Fit viewport, > 0 = explicit scale factor
  float pan_x = 0.0f;
  float pan_y = 0.0f;
  int current_frame = 0;
  int total_frames = 0;
  double current_fps = 24.0;
  bool frame_dirty = true;
  uint64_t rendered_generation = 0;

  core::PlanarFrame cached_target_frame;
  core::VideoMetadata cached_target_meta;
  core::PlanarFrame cached_ref_frame;
  core::VideoMetadata cached_ref_meta;
  bool has_cached_ref = false;
  RenderedFrameBuffer rendered;
  PixelProbeInfo hover_probe;

  // Actions
  void add_dropped_files(const std::vector<std::filesystem::path>& files);
  void set_reference_file(const std::filesystem::path& path);
  void clear_reference_file();
  void remove_selected_input();
  void clear_inputs();

  void cycle_backend();
  void cycle_decoder();
  void cycle_stride();
  void adjust_threshold(double delta);
  void toggle_lines_autocrop();
  void cycle_repair_preset();
  void toggle_cr_mode();
  void adjust_category_cr_id(size_t cat_idx, int delta);
  void adjust_range_cr_id(size_t rep_idx, size_t range_idx, int delta);
  [[nodiscard]] int effective_range_cr_id(size_t rep_idx, size_t range_idx) const noexcept;

  bool start_run();
  void request_cancel();
  bool poll_worker();
  bool poll_preview();
  void wait_for_worker();
  void wait_for_preview();

  void select_report(int idx);
  void select_range(int idx);
  void seek_frame(int frame_idx);
  void step_frame(int delta);
  void jump_prev_flagged();
  void jump_next_flagged();
  void refresh_inspector_sources(bool reload_frame = true);
  void ensure_frame_rendered();
  void update_hover_probe(int img_x, int img_y);

  [[nodiscard]] std::expected<void, std::string> export_conditional_reader(const std::filesystem::path& path) const;
  [[nodiscard]] std::string build_avisynth_snippet(const std::string& cr_filename) const;
  [[nodiscard]] std::string default_log_filename() const;
  [[nodiscard]] std::expected<void, std::string> export_replace_frames(const std::filesystem::path& path) const;
  [[nodiscard]] std::expected<bool, std::string> export_log(const std::filesystem::path& path) const;
  [[nodiscard]] std::expected<void, std::string> export_json(const std::filesystem::path& path) const;
  [[nodiscard]] std::expected<void, std::string> export_trace_csv(const std::filesystem::path& path) const;

  void start_update_check(bool silent_on_error = false);
  bool start_update_install(std::optional<uint32_t> pid_override = std::nullopt,
                            std::optional<std::filesystem::path> relaunch_exe_override = std::nullopt);
  bool poll_update_check();

 private:
  std::optional<std::filesystem::path> resolve_active_target_path() const;
  std::optional<std::filesystem::path> resolve_active_ref_path() const;
  std::optional<core::CropRect> parse_crop_opt() const;

  std::unique_ptr<io::IVideoSource> insp_target_src_;
  std::filesystem::path insp_target_path_;
  std::unique_ptr<io::IVideoSource> insp_ref_src_;
  std::filesystem::path insp_ref_path_;
  std::optional<core::CropRect> insp_ref_crop_;

  std::atomic<bool> cancel_flag_{false};
  std::thread worker_thread_;
  std::mutex worker_mtx_;
  bool worker_finished_ = false;
  int pending_done_ = 0;
  int pending_total_ = 0;
  double pending_fps_ = 0.0;
  std::expected<grading::GradeSessionResult, std::string> pending_check_res_{std::unexpected("")};
  std::expected<grading::BandingSessionResult, std::string> pending_band_res_{std::unexpected("")};
  std::expected<grading::DirtyLinesSessionResult, std::string> pending_lines_res_{std::unexpected("")};
  bool has_pending_check_ = false;
  bool has_pending_band_ = false;
  bool has_pending_lines_ = false;

  std::thread update_thread_;
  std::mutex update_mtx_;
  bool update_silent_ = false;
  bool update_check_done_ = false;
  std::expected<core::update::Check, std::string> pending_check_upd_{std::unexpected("")};
  bool update_dl_done_ = false;
  uint64_t pending_dl_got_ = 0;
  uint64_t pending_dl_total_ = 0;
  bool pending_dl_dirty_ = false;
  std::expected<core::update::VerifiedPayload, std::string> pending_verified_{std::unexpected("")};
  std::optional<uint32_t> pending_install_pid_;
  std::optional<std::filesystem::path> pending_relaunch_exe_;

  struct PreviewLoadResult {
    uint64_t req_id = 0;
    std::filesystem::path target_path;
    std::filesystem::path ref_path;
    std::unique_ptr<io::IVideoSource> target_src;
    std::unique_ptr<io::IVideoSource> ref_src;
    std::optional<core::CropRect> ref_crop;
    std::string validation_error;
    bool reload_frame = true;
  };
  struct PreviewInbox {
    std::mutex mtx;
    std::optional<PreviewLoadResult> pending;
  };
  void apply_preview_result(PreviewLoadResult& res);
  std::atomic<uint64_t> preview_req_id_{0};
  std::thread preview_thread_;
  std::shared_ptr<PreviewInbox> preview_inbox_ = std::make_shared<PreviewInbox>();
};

}  // namespace fidelis::gui
