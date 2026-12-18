#include "gui_app.hpp"

#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstring>

namespace fidelis::gui {

namespace {
constexpr UINT_PTR kPollTimerId = 101;
}  // namespace

LRESULT CALLBACK GuiApp::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  GuiApp* self = reinterpret_cast<GuiApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = reinterpret_cast<GuiApp*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
  }
  return self ? self->on_message(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT GuiApp::on_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  const float inv_s = 96.0f / std::max(48.0f, dpi_);
  switch (msg) {
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      mmi->ptMinTrackSize.x = static_cast<LONG>(1024.0f * dpi_ / 96.0f);
      mmi->ptMinTrackSize.y = static_cast<LONG>(680.0f * dpi_ / 96.0f);
      return 0;
    }
    case WM_DPICHANGED: {
      dpi_ = static_cast<float>(HIWORD(wp));
      if (hwnd_rt_) hwnd_rt_->SetDpi(dpi_, dpi_);
      const RECT* rc = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_SIZE:
      if (hwnd_rt_) {
        hwnd_rt_->Resize(D2D1::SizeU(std::max<UINT32>(1, LOWORD(lp)), std::max<UINT32>(1, HIWORD(lp))));
      }
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_TIMER:
      if (wp == kPollTimerId) {
        const bool active = state_.poll_worker();
        const bool prev_done = state_.poll_preview();
        const bool upd_changed = state_.poll_update_check();
        if (state_.update_restart_requested) {
          DestroyWindow(hwnd);
          return 0;
        }
        if (active || prev_done || upd_changed) InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_DROPFILES: {
      HDROP drop = reinterpret_cast<HDROP>(wp);
      const UINT cnt = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      std::vector<std::filesystem::path> paths;
      for (UINT i = 0; i < cnt; ++i) {
        const UINT len = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring buf(len + 1, L'\0');
        DragQueryFileW(drop, i, buf.data(), len + 1);
        buf.resize(len);
        paths.emplace_back(buf);
      }
      DragFinish(drop);
      state_.add_dropped_files(paths);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEMOVE: {
      hover_x_ = static_cast<float>(GET_X_LPARAM(lp)) * inv_s;
      hover_y_ = static_cast<float>(GET_Y_LPARAM(lp)) * inv_s;
      if (dragging_timeline_) {
        scrub_timeline_at(hover_x_);
      } else if (dragging_split_) {
        update_split_at(hover_x_);
      } else if (dragging_pan_) {
        state_.pan_x += (hover_x_ - drag_last_x_);
        state_.pan_y += (hover_y_ - drag_last_y_);
        drag_last_x_ = hover_x_;
        drag_last_y_ = hover_y_;
      }
      int ix = 0, iy = 0;
      if (panels_.dip_to_image_pixel(hover_x_, hover_y_, state_, ix, iy)) {
        state_.update_hover_probe(ix, iy);
      } else {
        state_.hover_probe.valid = false;
      }
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      const float dx = static_cast<float>(GET_X_LPARAM(lp)) * inv_s;
      const float dy = static_cast<float>(GET_Y_LPARAM(lp)) * inv_s;
      if (auto hit = panels_.hit_test(dx, dy); hit.has_value()) {
        if (hit->id == HitId::TimelineCanvas) {
          dragging_timeline_ = true; SetCapture(hwnd); scrub_timeline_at(dx);
        } else if (hit->id == HitId::ViewportCanvas) {
          if (state_.view_mode == InspectorViewMode::AbCompare && state_.ab_split_wipe) {
            dragging_split_ = true; SetCapture(hwnd); update_split_at(dx);
          } else {
            dragging_pan_ = true; SetCapture(hwnd); drag_last_x_ = dx; drag_last_y_ = dy;
          }
        } else {
          dispatch_hit(*hit, true);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_LBUTTONUP:
      if (dragging_pan_ || dragging_timeline_ || dragging_split_) {
        dragging_pan_ = dragging_timeline_ = dragging_split_ = false;
        ReleaseCapture();
      }
      return 0;
    case WM_MOUSEWHEEL: {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &pt);
      const float dx = static_cast<float>(pt.x) * inv_s;
      const float dy = static_cast<float>(pt.y) * inv_s;
      const int delta = GET_WHEEL_DELTA_WPARAM(wp);
      if (pt_in_rect(panels_.viewport_rect(), dx, dy)) {
        zoom_viewport_at(dx, dy, delta);
      } else {
        state_.range_scroll_offset = std::max(0, state_.range_scroll_offset + (delta > 0 ? -1 : 1));
      }
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_KEYDOWN:
      if (handle_key_down(wp, (GetKeyState(VK_SHIFT) & 0x8000) != 0, (GetKeyState(VK_CONTROL) & 0x8000) != 0)) {
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_CHAR:
      if (handle_char(static_cast<wchar_t>(wp))) InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      BeginPaint(hwnd, &ps);
      paint();
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_DESTROY:
      KillTimer(hwnd, kPollTimerId);
      state_.request_cancel();
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}

std::vector<std::filesystem::path> GuiApp::open_files_dialog(bool multi, const wchar_t* title) {
  std::vector<std::filesystem::path> out;
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dlg.put())))) return out;
  DWORD opts = 0;
  dlg->GetOptions(&opts);
  dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (multi ? FOS_ALLOWMULTISELECT : 0));
  dlg->SetTitle(title);
  const COMDLG_FILTERSPEC filters[] = {
      {L"Video & AviSynth Scripts", L"*.avs;*.vpy;*.mkv;*.mp4;*.m2ts;*.ts;*.avi;*.mov;*.webm;*.y4m;*.yuv"},
      {L"All Files (*.*)", L"*.*"}};
  dlg->SetFileTypes(2, filters);
  if (FAILED(dlg->Show(hwnd_))) return out;
  if (multi) {
    ComPtr<IShellItemArray> arr;
    if (SUCCEEDED(dlg->GetResults(arr.put()))) {
      DWORD n = 0; arr->GetCount(&n);
      for (DWORD i = 0; i < n; ++i) {
        ComPtr<IShellItem> item;
        if (SUCCEEDED(arr->GetItemAt(i, item.put()))) {
          PWSTR psz = nullptr;
          if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
            out.emplace_back(psz);
            CoTaskMemFree(psz);
          }
        }
      }
    }
  } else {
    ComPtr<IShellItem> item;
    if (SUCCEEDED(dlg->GetResult(item.put()))) {
      PWSTR psz = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
        out.emplace_back(psz);
        CoTaskMemFree(psz);
      }
    }
  }
  return out;
}

std::optional<std::filesystem::path> GuiApp::save_file_dialog(
    const wchar_t* title, const wchar_t* def_name, const wchar_t* filter_name, const wchar_t* filter_spec) {
  ComPtr<IFileSaveDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dlg.put())))) return std::nullopt;
  dlg->SetTitle(title);
  dlg->SetFileName(def_name);
  const COMDLG_FILTERSPEC filters[] = {{filter_name, filter_spec}, {L"All Files (*.*)", L"*.*"}};
  dlg->SetFileTypes(2, filters);
  if (FAILED(dlg->Show(hwnd_))) return std::nullopt;
  ComPtr<IShellItem> item;
  if (FAILED(dlg->GetResult(item.put()))) return std::nullopt;
  PWSTR psz = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) || !psz) return std::nullopt;
  std::filesystem::path p(psz);
  CoTaskMemFree(psz);
  return p;
}

bool GuiApp::copy_text_to_clipboard(const std::string& utf8) {
  const std::wstring w = to_wide_utf8(utf8);
  if (!OpenClipboard(hwnd_)) return false;
  EmptyClipboard();
  const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
  HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!hmem) { CloseClipboard(); return false; }
  void* dst = GlobalLock(hmem);
  if (dst) {
    std::memcpy(dst, w.c_str(), bytes);
    GlobalUnlock(hmem);
    SetClipboardData(CF_UNICODETEXT, hmem);
  }
  CloseClipboard();
  return true;
}

}  // namespace fidelis::gui
