#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fidelis::gui {

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ComPtr(ComPtr&& o) noexcept : ptr_(o.ptr_) { o.ptr_ = nullptr; }
  ComPtr& operator=(ComPtr&& o) noexcept {
    if (this != &o) {
      reset();
      ptr_ = o.ptr_;
      o.ptr_ = nullptr;
    }
    return *this;
  }

  void reset(T* p = nullptr) noexcept {
    if (ptr_) ptr_->Release();
    ptr_ = p;
  }
  [[nodiscard]] T** put() noexcept {
    reset();
    return &ptr_;
  }
  [[nodiscard]] T* get() const noexcept { return ptr_; }
  [[nodiscard]] T* operator->() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

 private:
  T* ptr_ = nullptr;
};

namespace theme {
inline constexpr D2D1_COLOR_F kBg = {0.051f, 0.063f, 0.082f, 1.0f};          // #0D1015
inline constexpr D2D1_COLOR_F kHeader = {0.063f, 0.078f, 0.110f, 1.0f};      // #10141C
inline constexpr D2D1_COLOR_F kPanel = {0.078f, 0.098f, 0.133f, 1.0f};       // #141922
inline constexpr D2D1_COLOR_F kCard = {0.106f, 0.133f, 0.188f, 1.0f};        // #1B2230
inline constexpr D2D1_COLOR_F kCardHover = {0.137f, 0.173f, 0.243f, 1.0f};   // #232C3E
inline constexpr D2D1_COLOR_F kBorder = {0.165f, 0.204f, 0.275f, 1.0f};      // #2A3446
inline constexpr D2D1_COLOR_F kCyan = {0.133f, 0.827f, 0.933f, 1.0f};        // #22D3EE
inline constexpr D2D1_COLOR_F kCyanDim = {0.082f, 0.369f, 0.459f, 1.0f};     // #155E75
inline constexpr D2D1_COLOR_F kAmber = {0.961f, 0.620f, 0.043f, 1.0f};       // #F59E0B
inline constexpr D2D1_COLOR_F kEmerald = {0.063f, 0.725f, 0.506f, 1.0f};     // #10B981
inline constexpr D2D1_COLOR_F kRose = {0.957f, 0.247f, 0.369f, 1.0f};        // #F43F5E
inline constexpr D2D1_COLOR_F kViolet = {0.655f, 0.545f, 0.980f, 1.0f};      // #A78BFA
inline constexpr D2D1_COLOR_F kText = {0.945f, 0.961f, 0.976f, 1.0f};        // #F1F5F9
inline constexpr D2D1_COLOR_F kTextDim = {0.580f, 0.639f, 0.722f, 1.0f};     // #94A3B8
inline constexpr D2D1_COLOR_F kTextMuted = {0.392f, 0.455f, 0.545f, 1.0f};   // #64748B
inline constexpr D2D1_COLOR_F kViewportBg = {0.031f, 0.039f, 0.055f, 1.0f};  // #080A0E
}  // namespace theme

enum class HitId : int {
  None = 0,
  TabCheck,
  TabBand,
  TabLines,
  BtnCheckUpdate,
  BtnBrowseRef,
  BtnClearRef,
  BtnAddFiles,
  BtnRemoveFile,
  BtnClearFiles,
  InputListRow,
  BtnBackend,
  BtnDecoder,
  BtnStride,
  BtnThresholdMinus,
  BtnThresholdPlus,
  BtnAutoCrop,
  BtnRepairPreset,
  EditCrop,
  EditCrVar,
  BtnCrMode,
  BtnCatIdMinus,
  BtnCatIdPlus,
  BtnRunOrCancel,
  BtnViewMode,
  BtnAbToggle,
  BtnAbSplit,
  BtnZoomFit,
  BtnZoom100,
  BtnZoom200,
  BtnZoom400,
  ViewportCanvas,
  BtnStepFirst,
  BtnStepPrev,
  BtnStepNext,
  BtnStepLast,
  BtnPrevFlagged,
  BtnNextFlagged,
  TimelineCanvas,
  ReportRow,
  RangeRow,
  BtnRangeIdMinus,
  BtnRangeIdPlus,
  BtnRangeScrollUp,
  BtnRangeScrollDown,
  BtnExportCr,
  BtnCopyAvs,
  BtnExportRanges,
  BtnExportLog,
  BtnExportJson,
  BtnExportCsv
};

struct HitRegion {
  HitId id = HitId::None;
  D2D1_RECT_F rect{};
  int p0 = 0;
  int p1 = 0;
};

inline std::wstring to_wide_utf8(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

inline std::string to_utf8_wide(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

inline bool pt_in_rect(const D2D1_RECT_F& r, float x, float y) noexcept {
  return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

struct D2DFonts {
  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IDWriteTextFormat> title;
  ComPtr<IDWriteTextFormat> ui;
  ComPtr<IDWriteTextFormat> ui_bold;
  ComPtr<IDWriteTextFormat> ui_small;
  ComPtr<IDWriteTextFormat> mono;
  ComPtr<IDWriteTextFormat> mono_small;

  bool init() {
    if (dwrite) return true;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite.put())))) {
      return false;
    }
    auto mk = [&](const wchar_t* fam, DWRITE_FONT_WEIGHT w, float sz, ComPtr<IDWriteTextFormat>& out) {
      if (FAILED(dwrite->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          sz, L"en-us", out.put()))) {
        return false;
      }
      out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      ComPtr<IDWriteInlineObject> ell;
      if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(out.get(), ell.put()))) {
        out->SetTrimming(&trim, ell.get());
      }
      return true;
    };
    return mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0f, title) &&
           mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f, ui) &&
           mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f, ui_bold) &&
           mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 11.0f, ui_small) &&
           mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL, 12.0f, mono) &&
           mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL, 10.8f, mono_small);
  }
};

struct DrawCtx {
  ID2D1RenderTarget* rt = nullptr;
  ID2D1SolidColorBrush* brush = nullptr;
  D2DFonts* fonts = nullptr;
  std::vector<HitRegion>* hits = nullptr;
  float hover_x = -1.0f;
  float hover_y = -1.0f;

  void fill_rrect(const D2D1_RECT_F& r, float rad, const D2D1_COLOR_F& col) const {
    brush->SetColor(col);
    rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush);
  }
  void stroke_rrect(const D2D1_RECT_F& r, float rad, const D2D1_COLOR_F& col, float w = 1.0f) const {
    brush->SetColor(col);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush, w);
  }
  void text(const D2D1_RECT_F& r, std::string_view s, IDWriteTextFormat* fmt, const D2D1_COLOR_F& col,
            DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) const {
    if (s.empty()) return;
    fmt->SetTextAlignment(align);
    brush->SetColor(col);
    const std::wstring w = to_wide_utf8(s);
    rt->DrawText(w.c_str(), static_cast<UINT32>(w.size()), fmt, r, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  void register_hit(HitId id, const D2D1_RECT_F& r, int p0 = 0, int p1 = 0) const {
    hits->push_back({id, r, p0, p1});
  }
  bool button(const D2D1_RECT_F& r, std::string_view label, HitId id, int p0 = 0, int p1 = 0,
              bool active = false, const D2D1_COLOR_F& accent = theme::kCyan) const {
    const bool hov = pt_in_rect(r, hover_x, hover_y);
    const D2D1_COLOR_F fill = active ? theme::kCyanDim : (hov ? theme::kCardHover : theme::kCard);
    const D2D1_COLOR_F bdr = active ? accent : theme::kBorder;
    fill_rrect(r, 4.0f, fill);
    stroke_rrect(r, 4.0f, bdr, active ? 1.3f : 1.0f);
    text(r, label, active ? fonts->ui_bold.get() : fonts->ui.get(), active ? theme::kText : theme::kText,
         DWRITE_TEXT_ALIGNMENT_CENTER);
    register_hit(id, r, p0, p1);
    return hov;
  }
};

}  // namespace fidelis::gui
