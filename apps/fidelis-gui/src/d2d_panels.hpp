#pragma once

#include "d2d_theme.hpp"
#include "gui_state.hpp"

#include <optional>
#include <vector>

namespace fidelis::gui {

class GuiPanels {
 public:
  bool init_fonts() { return fonts_.init(); }

  void discard_device_resources() noexcept {
    brush_.reset();
    frame_bmp_.reset();
    for (int i = 0; i < 4; ++i) {
      strip_bmps_[i].reset();
      strip_w_[i] = strip_h_[i] = 0;
    }
    bmp_w_ = bmp_h_ = 0;
    uploaded_gen_ = 0;
    strip_uploaded_gen_ = 0;
  }

  void render(ID2D1RenderTarget* rt, D2D1_SIZE_F dip_size, GuiState& state, float hover_x, float hover_y);

  [[nodiscard]] std::optional<HitRegion> hit_test(float dip_x, float dip_y) const noexcept;
  [[nodiscard]] D2D1_RECT_F viewport_rect() const noexcept { return viewport_rect_; }
  [[nodiscard]] D2D1_RECT_F timeline_rect() const noexcept { return timeline_rect_; }
  [[nodiscard]] D2D1_RECT_F image_dest_rect() const noexcept { return image_dest_rect_; }

  [[nodiscard]] bool dip_to_image_pixel(float dip_x, float dip_y, const GuiState& state,
                                        int& out_ix, int& out_iy) const noexcept;

 private:
  void render_header(const DrawCtx& ctx, D2D1_SIZE_F sz, const GuiState& state);
  void render_left_rail(const DrawCtx& ctx, D2D1_RECT_F rail, const GuiState& state);
  void render_workspace(const DrawCtx& ctx, D2D1_RECT_F ws, GuiState& state);
  void render_inspector(const DrawCtx& ctx, D2D1_RECT_F area, GuiState& state);
  void render_edge_strips(const DrawCtx& ctx, const GuiState& state);
  [[nodiscard]] bool dip_to_edge_strip_pixel(float dip_x, float dip_y, const GuiState& state,
                                             int& out_ix, int& out_iy) const noexcept;
  void render_timeline(const DrawCtx& ctx, D2D1_RECT_F area, const GuiState& state);
  void render_results(const DrawCtx& ctx, D2D1_RECT_F area, const GuiState& state);

  D2DFonts fonts_;
  ComPtr<ID2D1SolidColorBrush> brush_;
  ComPtr<ID2D1Bitmap> frame_bmp_;
  int bmp_w_ = 0;
  int bmp_h_ = 0;
  uint64_t uploaded_gen_ = 0;
  ComPtr<ID2D1Bitmap> strip_bmps_[4];
  int strip_w_[4]{};
  int strip_h_[4]{};
  D2D1_RECT_F strip_img_rects_[4]{};
  core::CropRect strip_crop_{};
  uint64_t strip_uploaded_gen_ = 0;

  std::vector<HitRegion> hits_;
  D2D1_RECT_F viewport_rect_{};
  D2D1_RECT_F image_dest_rect_{};
  D2D1_RECT_F timeline_rect_{};
};

}  // namespace fidelis::gui
