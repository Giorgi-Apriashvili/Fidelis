#pragma once

#include "d2d_panels.hpp"
#include "gui_state.hpp"

#include <windows.h>
#include <filesystem>
#include <vector>

namespace fidelis::gui {

class GuiApp {
 public:
  GuiApp() = default;
  ~GuiApp();

  GuiApp(const GuiApp&) = delete;
  GuiApp& operator=(const GuiApp&) = delete;

  bool init_window(HINSTANCE hinst, int ncmdshow, const std::vector<std::filesystem::path>& initial_files);
  int run_message_loop();

  // Public helpers for both Win32 events and headless interaction tests
  GuiState& state() noexcept { return state_; }
  GuiPanels& panels() noexcept { return panels_; }
  bool dispatch_hit(const HitRegion& hr, bool allow_dialogs = true);
  bool handle_key_down(WPARAM vk, bool shift, bool ctrl);
  bool handle_char(wchar_t ch);

 private:
  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT on_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

  bool ensure_render_target();
  void paint();
  void scrub_timeline_at(float dip_x);
  void update_split_at(float dip_x);
  void zoom_viewport_at(float dip_x, float dip_y, int wheel_delta);

  std::vector<std::filesystem::path> open_files_dialog(bool multi, const wchar_t* title);
  std::optional<std::filesystem::path> save_file_dialog(const wchar_t* title, const wchar_t* def_name,
                                                        const wchar_t* filter_name, const wchar_t* filter_spec);
  bool copy_text_to_clipboard(const std::string& utf8);

  HWND hwnd_ = nullptr;
  float dpi_ = 96.0f;
  float hover_x_ = -1.0f;
  float hover_y_ = -1.0f;
  bool dragging_pan_ = false;
  bool dragging_timeline_ = false;
  bool dragging_split_ = false;
  float drag_last_x_ = 0.0f;
  float drag_last_y_ = 0.0f;

  ComPtr<ID2D1Factory> d2d_factory_;
  ComPtr<ID2D1HwndRenderTarget> hwnd_rt_;
  GuiState state_;
  GuiPanels panels_;
};

}  // namespace fidelis::gui
