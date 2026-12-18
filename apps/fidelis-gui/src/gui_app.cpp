#include "gui_app.hpp"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>

namespace fidelis::gui {

namespace {
constexpr UINT_PTR kPollTimerId = 101;
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr wchar_t kWndClassName[] = L"FidelisWorkstationWindow";
}  // namespace

GuiApp::~GuiApp() {
  panels_.discard_device_resources();
  hwnd_rt_.reset();
  d2d_factory_.reset();
}

bool GuiApp::init_window(HINSTANCE hinst, int ncmdshow, const std::vector<std::filesystem::path>& initial_files) {
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.put()))) return false;
  if (!panels_.init_fonts()) return false;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &GuiApp::wnd_proc;
  wc.hInstance = hinst;
  wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  wc.hbrBackground = CreateSolidBrush(RGB(13, 16, 21));
  wc.lpszClassName = kWndClassName;
  RegisterClassExW(&wc);

  const std::wstring title = to_wide_utf8(std::format("Fidelis v{} - Video Encoding Verification Workstation", FIDELIS_VERSION));
  hwnd_ = CreateWindowExW(
      WS_EX_ACCEPTFILES, kWndClassName, title.c_str(), WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 1380, 880, nullptr, nullptr, hinst, this);
  if (!hwnd_) return false;

  dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
  if (dpi_ < 48.0f) dpi_ = 96.0f;

  BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd_, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
  DragAcceptFiles(hwnd_, TRUE);
  state_.async_preview_mode = true;

  if (!initial_files.empty()) {
    state_.add_dropped_files(initial_files);
  }

  ShowWindow(hwnd_, ncmdshow);
  UpdateWindow(hwnd_);
  SetTimer(hwnd_, kPollTimerId, 33, nullptr);
  if (std::getenv("FIDELIS_NO_AUTO_UPDATE_CHECK") == nullptr) {
    state_.start_update_check(true);
  }
  return true;
}

int GuiApp::run_message_loop() {
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return static_cast<int>(msg.wParam);
}

bool GuiApp::ensure_render_target() {
  if (hwnd_rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                                     static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(hwnd_, sz), hwnd_rt_.put()))) {
    return false;
  }
  hwnd_rt_->SetDpi(dpi_, dpi_);
  return true;
}

void GuiApp::paint() {
  if (!ensure_render_target()) return;
  hwnd_rt_->BeginDraw();
  panels_.render(hwnd_rt_.get(), hwnd_rt_->GetSize(), state_, hover_x_, hover_y_);
  const HRESULT hr = hwnd_rt_->EndDraw();
  if (hr == D2DERR_RECREATE_TARGET) {
    panels_.discard_device_resources();
    hwnd_rt_.reset();
  }
}

void GuiApp::scrub_timeline_at(float dip_x) {
  const auto tr = panels_.timeline_rect();
  const float w = tr.right - tr.left;
  if (w <= 1.0f || state_.total_frames <= 0) return;
  const float frac = std::clamp((dip_x - tr.left) / w, 0.0f, 1.0f);
  state_.seek_frame(static_cast<int>(std::lround(frac * static_cast<float>(state_.total_frames - 1))));
}

void GuiApp::update_split_at(float dip_x) {
  const auto ir = panels_.image_dest_rect();
  const float w = ir.right - ir.left;
  if (w <= 1.0f) return;
  state_.ab_split_x = std::clamp((dip_x - ir.left) / w, 0.02f, 0.98f);
  state_.frame_dirty = true;
}

void GuiApp::zoom_viewport_at(float dip_x, float dip_y, int wheel_delta) {
  if (state_.rendered.width <= 0 || state_.rendered.height <= 0) return;
  const auto vr = panels_.viewport_rect();
  const float vw = vr.right - vr.left, vh = vr.bottom - vr.top;
  const float fit = std::min(vw / static_cast<float>(state_.rendered.width),
                             vh / static_cast<float>(state_.rendered.height));
  const float cur = (state_.zoom <= 0.0f) ? fit : state_.zoom;
  const float factor = (wheel_delta > 0) ? 1.25f : 0.8f;
  const float nxt = std::clamp(cur * factor, 0.20f, 8.0f);
  const float cx = 0.5f * (vr.left + vr.right);
  const float cy = 0.5f * (vr.top + vr.bottom);
  const float rel_x = (dip_x - cx - state_.pan_x) / std::max(cur, 1e-4f);
  const float rel_y = (dip_y - cy - state_.pan_y) / std::max(cur, 1e-4f);
  state_.zoom = nxt;
  state_.pan_x = (dip_x - cx) - rel_x * nxt;
  state_.pan_y = (dip_y - cy) - rel_y * nxt;
}

bool GuiApp::dispatch_hit(const HitRegion& hr, bool allow_dialogs) {
  if (hr.id != HitId::EditCrVar && hr.id != HitId::EditCrop) state_.active_edit = EditField::None;

  switch (hr.id) {
    case HitId::TabCheck:
      state_.active_tab = ActiveTab::Check;
      state_.selected_report_idx = 0; state_.selected_range_idx = -1;
      state_.refresh_inspector_sources(true);
      return true;
    case HitId::TabBand:
      state_.active_tab = ActiveTab::Band;
      state_.selected_report_idx = 0; state_.selected_range_idx = -1;
      state_.refresh_inspector_sources(true);
      return true;
    case HitId::TabLines:
      state_.active_tab = ActiveTab::Lines;
      state_.selected_report_idx = 0; state_.selected_range_idx = -1;
      state_.refresh_inspector_sources(true);
      return true;
    case HitId::BtnCheckUpdate:
      if (allow_dialogs) {
        if (state_.update_phase == GuiUpdatePhase::Available) {
          state_.start_update_install();
        } else if (state_.update_phase == GuiUpdatePhase::Idle) {
          state_.start_update_check(false);
        }
      }
      return true;
    case HitId::BtnBrowseRef:
      if (allow_dialogs) {
        auto fs = open_files_dialog(false, L"Select Reference / Source Video or AviSynth Script");
        if (!fs.empty()) state_.set_reference_file(fs[0]);
      }
      return true;
    case HitId::BtnClearRef:
      state_.clear_reference_file();
      return true;
    case HitId::BtnAddFiles:
      if (allow_dialogs) {
        auto fs = open_files_dialog(true, L"Add Video / AviSynth Files");
        if (!fs.empty()) state_.add_dropped_files(fs);
      }
      return true;
    case HitId::BtnRemoveFile:
      state_.remove_selected_input();
      return true;
    case HitId::BtnClearFiles:
      state_.clear_inputs();
      return true;
    case HitId::InputListRow:
      state_.selected_input_idx = hr.p0;
      state_.refresh_inspector_sources(true);
      return true;
    case HitId::BtnBackend: state_.cycle_backend(); return true;
    case HitId::BtnDecoder: state_.cycle_decoder(); return true;
    case HitId::BtnStride: state_.cycle_stride(); return true;
    case HitId::BtnThresholdMinus: state_.adjust_threshold(-0.10); return true;
    case HitId::BtnThresholdPlus: state_.adjust_threshold(+0.10); return true;
    case HitId::BtnAutoCrop: state_.toggle_lines_autocrop(); return true;
    case HitId::BtnRepairPreset: state_.cycle_repair_preset(); return true;
    case HitId::EditCrop: state_.active_edit = EditField::CropText; return true;
    case HitId::EditCrVar: state_.active_edit = EditField::CrVarName; return true;
    case HitId::BtnCrMode: state_.toggle_cr_mode(); return true;
    case HitId::BtnCatIdMinus: state_.adjust_category_cr_id(static_cast<size_t>(hr.p0), -1); return true;
    case HitId::BtnCatIdPlus: state_.adjust_category_cr_id(static_cast<size_t>(hr.p0), +1); return true;
    case HitId::BtnRunOrCancel:
      if (state_.is_running) state_.request_cancel();
      else state_.start_run();
      return true;
    case HitId::BtnViewMode:
      state_.view_mode = static_cast<InspectorViewMode>(hr.p0);
      state_.frame_dirty = true;
      return true;
    case HitId::BtnAbToggle:
      state_.ab_show_source = !state_.ab_show_source;
      state_.frame_dirty = true;
      return true;
    case HitId::BtnAbSplit:
      state_.ab_split_wipe = !state_.ab_split_wipe;
      state_.frame_dirty = true;
      return true;
    case HitId::BtnZoomFit: state_.zoom = 0.0f; state_.pan_x = state_.pan_y = 0.0f; return true;
    case HitId::BtnZoom100: state_.zoom = 1.0f; state_.pan_x = state_.pan_y = 0.0f; return true;
    case HitId::BtnZoom200: state_.zoom = 2.0f; return true;
    case HitId::BtnZoom400: state_.zoom = 4.0f; return true;
    case HitId::BtnStepFirst: state_.seek_frame(0); return true;
    case HitId::BtnStepPrev: state_.step_frame(-1); return true;
    case HitId::BtnStepNext: state_.step_frame(+1); return true;
    case HitId::BtnStepLast: state_.seek_frame(std::max(0, state_.total_frames - 1)); return true;
    case HitId::BtnPrevFlagged: state_.jump_prev_flagged(); return true;
    case HitId::BtnNextFlagged: state_.jump_next_flagged(); return true;
    case HitId::ReportRow: state_.select_report(hr.p0); return true;
    case HitId::RangeRow: state_.select_range(hr.p0); return true;
    case HitId::BtnRangeIdMinus: state_.adjust_range_cr_id(static_cast<size_t>(hr.p0), static_cast<size_t>(hr.p1), -1); return true;
    case HitId::BtnRangeIdPlus: state_.adjust_range_cr_id(static_cast<size_t>(hr.p0), static_cast<size_t>(hr.p1), +1); return true;
    case HitId::BtnRangeScrollUp: state_.range_scroll_offset = std::max(0, state_.range_scroll_offset - 1); return true;
    case HitId::BtnRangeScrollDown: ++state_.range_scroll_offset; return true;
    case HitId::BtnExportCr:
      if (allow_dialogs) {
        if (auto p = save_file_dialog(L"Save AviSynth+ ConditionalReader File", L"fidelis_conditionalreader.txt",
                                      L"Text Files (*.txt)", L"*.txt")) {
          auto ok = state_.export_conditional_reader(*p);
          state_.status_message = ok ? ("Saved ConditionalReader: " + p->string()) : ("Export error: " + ok.error());
        }
      }
      return true;
    case HitId::BtnCopyAvs: {
      const std::string snip = state_.build_avisynth_snippet("fidelis_conditionalreader.txt");
      if (allow_dialogs && copy_text_to_clipboard(snip)) {
        state_.status_message = "Copied AviSynth+ ConditionalSelect / ConditionalReader snippet to clipboard.";
      }
      return true;
    }
    case HitId::BtnExportRanges:
      if (allow_dialogs) {
        if (auto p = save_file_dialog(L"Save ReplaceFramesSimple Ranges", L"fidelis_ranges.txt",
                                      L"Text Files (*.txt)", L"*.txt")) {
          auto ok = state_.export_replace_frames(*p);
          state_.status_message = ok ? ("Saved ranges: " + p->string()) : ("Export error: " + ok.error());
        }
      }
      return true;
    case HitId::BtnExportLog:
      if (allow_dialogs) {
        const std::wstring def_log = to_wide_utf8(state_.default_log_filename());
        if (auto p = save_file_dialog(L"Save Report Log", def_log.c_str(), L"Log Files (*.log)", L"*.log")) {
          auto ok = state_.export_log(*p);
          if (ok.has_value()) {
            state_.status_message = (*ok ? "Appended log: " : "Saved log: ") + p->string();
          } else {
            state_.status_message = "Export error: " + ok.error();
          }
        }
      }
      return true;
    case HitId::BtnExportJson:
      if (allow_dialogs) {
        if (auto p = save_file_dialog(L"Save JSON Report", L"fidelis_report.json", L"JSON Files (*.json)", L"*.json")) {
          auto ok = state_.export_json(*p);
          state_.status_message = ok ? ("Saved JSON: " + p->string()) : ("Export error: " + ok.error());
        }
      }
      return true;
    case HitId::BtnExportCsv:
      if (allow_dialogs) {
        if (auto p = save_file_dialog(L"Save Frame Trace CSV", L"fidelis_trace.csv", L"CSV Files (*.csv)", L"*.csv")) {
          auto ok = state_.export_trace_csv(*p);
          state_.status_message = ok ? ("Saved CSV: " + p->string()) : ("Export error: " + ok.error());
        }
      }
      return true;
    default:
      return false;
  }
}

bool GuiApp::handle_key_down(WPARAM vk, bool shift, bool ctrl) {
  if (vk == VK_ESCAPE) {
    if (state_.active_edit != EditField::None) { state_.active_edit = EditField::None; return true; }
    if (state_.is_running) { state_.request_cancel(); return true; }
    return false;
  }
  if (state_.active_edit != EditField::None) {
    if (vk == VK_RETURN) { state_.active_edit = EditField::None; return true; }
    if (vk == VK_BACK) {
      std::string& dst = (state_.active_edit == EditField::CrVarName)
                             ? (state_.active_tab == ActiveTab::Lines ? state_.lines_cr_config.variable_name : state_.cr_config.variable_name)
                             : state_.manual_crop_text;
      if (!dst.empty()) dst.pop_back();
      return true;
    }
    return false;
  }

  if (ctrl && vk == '1') { state_.zoom = 1.0f; state_.pan_x = state_.pan_y = 0.0f; return true; }
  switch (vk) {
    case '1': state_.view_mode = InspectorViewMode::NormalSdr; state_.frame_dirty = true; return true;
    case '2': state_.view_mode = InspectorViewMode::AbCompare; state_.frame_dirty = true; return true;
    case '3': state_.view_mode = InspectorViewMode::HistogramLuma; state_.frame_dirty = true; return true;
    case '4': state_.view_mode = InspectorViewMode::PerceptualHeatmap; state_.frame_dirty = true; return true;
    case '5': state_.view_mode = InspectorViewMode::EdgeStrips; state_.frame_dirty = true; return true;
    case VK_SPACE: state_.ab_show_source = !state_.ab_show_source; state_.frame_dirty = true; return true;
    case 'W': state_.ab_split_wipe = !state_.ab_split_wipe; state_.frame_dirty = true; return true;
    case '0': case 'F': state_.zoom = 0.0f; state_.pan_x = state_.pan_y = 0.0f; return true;
    case VK_LEFT: state_.step_frame(shift ? -24 : -1); return true;
    case VK_RIGHT: state_.step_frame(shift ? +24 : +1); return true;
    case VK_OEM_4: state_.jump_prev_flagged(); return true;  // '['
    case VK_OEM_6: state_.jump_next_flagged(); return true;  // ']'
    default: return false;
  }
}

bool GuiApp::handle_char(wchar_t ch) {
  if (state_.active_edit == EditField::None || ch < 32 || ch > 126) return false;
  std::string& dst = (state_.active_edit == EditField::CrVarName)
                         ? (state_.active_tab == ActiveTab::Lines ? state_.lines_cr_config.variable_name : state_.cr_config.variable_name)
                         : state_.manual_crop_text;
  if (dst.size() < 32) dst.push_back(static_cast<char>(ch));
  return true;
}

}  // namespace fidelis::gui
