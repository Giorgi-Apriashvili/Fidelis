#include "d2d_panels.hpp"

#include "fidelis/grading/dirty_lines_export.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace fidelis::gui {

namespace {

constexpr int kStripDepth = 12;

D2D1_COLOR_F edge_cat_color(metrics::DirtyLineCategory c) noexcept {
  switch (c) {
    case metrics::DirtyLineCategory::DeadBlanked: return theme::kRose;
    case metrics::DirtyLineCategory::ChromaBleed: return theme::kViolet;
    case metrics::DirtyLineCategory::BrightOvershoot: return theme::kCyan;
    case metrics::DirtyLineCategory::DimmedLuma: return theme::kAmber;
    default: return theme::kEmerald;
  }
}

void build_strip_bgra(const RenderedFrameBuffer& src, const core::CropRect& cr,
                      int edge, std::vector<uint8_t>& out, int& out_w, int& out_h) {
  const int w = src.width, h = src.height;
  const int len = (edge == 1 || edge == 3) ? cr.width : cr.height;
  const int dep = std::min(kStripDepth, (edge == 1 || edge == 3) ? cr.height : cr.width);
  out_w = std::max(1, len);
  out_h = std::max(1, dep);
  out.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u, 0);
  if (w <= 0 || h <= 0 || src.bgra.empty()) return;

  for (int d = 0; d < out_h; ++d) {
    uint8_t* dst_row = out.data() + static_cast<size_t>(d) * static_cast<size_t>(out_w) * 4u;
    for (int u = 0; u < out_w; ++u) {
      int sx = 0, sy = 0;
      if (edge == 1) { sx = cr.x + u; sy = cr.y + d; }                         // Top
      else if (edge == 3) { sx = cr.x + u; sy = cr.y + cr.height - 1 - d; }    // Bottom (d=0 outermost)
      else if (edge == 0) { sx = cr.x + d; sy = cr.y + u; }                    // Left (rotated 90 deg)
      else { sx = cr.x + cr.width - 1 - d; sy = cr.y + u; }                    // Right (rotated 90 deg)
      sx = std::clamp(sx, 0, w - 1);
      sy = std::clamp(sy, 0, h - 1);
      const uint8_t* sp = src.bgra.data() + (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 4u;
      std::memcpy(dst_row + static_cast<size_t>(u) * 4u, sp, 4u);
    }
  }
}

}  // namespace

void GuiPanels::render_edge_strips(const DrawCtx& ctx, const GuiState& state) {
  for (int i = 0; i < 4; ++i) strip_img_rects_[i] = {};
  if (state.rendered.width <= 0 || state.rendered.height <= 0 || state.rendered.bgra.empty()) {
    ctx.text(viewport_rect_, "Edge Strips Inspector - load an .avs / .mkv / .y4m clip to inspect 0..11 px borders",
             ctx.fonts->ui.get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    return;
  }

  // Prefer scanned frame result when available on Lines tab, else live single-frame metrics.
  metrics::DirtyLinesFrameResult info{};
  bool has_info = false;
  if (state.active_tab == ActiveTab::Lines && state.lines_result.has_value() && !state.lines_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(state.lines_result->reports.size()) - 1));
    const auto& tr = state.lines_result->reports[ri].frame_trace;
    for (const auto& ft : tr) {
      if (ft.frame_idx == state.current_frame) { info = ft.metrics; has_info = true; break; }
    }
  }
  if (!has_info && state.rendered.has_live_lines) {
    info = state.rendered.live_lines_info;
    has_info = true;
  }
  core::CropRect cr = has_info && info.active_crop.width > 0 && info.active_crop.height > 0
                          ? info.active_crop
                          : core::CropRect{0, 0, state.rendered.width, state.rendered.height};
  cr.x = std::clamp(cr.x, 0, std::max(0, state.rendered.width - 1));
  cr.y = std::clamp(cr.y, 0, std::max(0, state.rendered.height - 1));
  cr.width = std::clamp(cr.width, 1, state.rendered.width - cr.x);
  cr.height = std::clamp(cr.height, 1, state.rendered.height - cr.y);

  const bool need_rebuild = (strip_uploaded_gen_ != state.rendered_generation) ||
                            (strip_crop_.x != cr.x || strip_crop_.y != cr.y ||
                             strip_crop_.width != cr.width || strip_crop_.height != cr.height) ||
                            !strip_bmps_[0];
  constexpr int kLaneEdges[4] = {1, 3, 0, 2};  // TOP, BOTTOM, LEFT, RIGHT
  if (need_rebuild) {
    std::vector<uint8_t> tmp;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    for (int lane = 0; lane < 4; ++lane) {
      int sw = 0, sh = 0;
      build_strip_bgra(state.rendered, cr, kLaneEdges[lane], tmp, sw, sh);
      strip_bmps_[lane].reset();
      strip_w_[lane] = sw;
      strip_h_[lane] = sh;
      ctx.rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(sw), static_cast<UINT32>(sh)),
                           tmp.data(), static_cast<UINT32>(sw * 4), props, strip_bmps_[lane].put());
    }
    strip_crop_ = cr;
    strip_uploaded_gen_ = state.rendered_generation;
  }

  ctx.rt->PushAxisAlignedClip(viewport_rect_, D2D1_ANTIALIAS_MODE_ALIASED);

  // Top summary strip banner
  const float hdr_h = 22.0f;
  const D2D1_RECT_F hdr = D2D1::RectF(viewport_rect_.left + 4.0f, viewport_rect_.top + 2.0f,
                                      viewport_rect_.right - 4.0f, viewport_rect_.top + hdr_h);
  const std::string banner = std::format(
      "Edge Strips (0..11 px, nearest-neighbor) | Active Box: {}x{} ({}) | Live Edges: L{} T{} R{} B{}",
      cr.width, cr.height, grading::format_avs_crop_call(state.cached_target_meta, cr),
      info.edge_depth_px[0], info.edge_depth_px[1], info.edge_depth_px[2], info.edge_depth_px[3]);
  ctx.text(hdr, banner, ctx.fonts->mono_small.get(), theme::kCyan);

  const float pad = 4.0f;
  const float gutter_l = 52.0f;
  const float usable_h = std::max(40.0f, (viewport_rect_.bottom - (hdr.bottom + 2.0f)) - 5.0f * pad);
  const float lane_h = usable_h / 4.0f;
  constexpr const char* kLaneNames[4] = {"TOP", "BTM", "LEFT", "RGHT"};

  for (int lane = 0; lane < 4; ++lane) {
    const int e = kLaneEdges[lane];
    const float ly0 = hdr.bottom + 2.0f + pad + static_cast<float>(lane) * (lane_h + pad);
    const float ly1 = ly0 + lane_h;
    const D2D1_RECT_F lane_r = D2D1::RectF(viewport_rect_.left + 4.0f, ly0, viewport_rect_.right - 4.0f, ly1);
    const D2D1_RECT_F img_r = D2D1::RectF(lane_r.left + gutter_l, ly0 + 1.0f, lane_r.right - 2.0f, ly1 - 1.0f);
    strip_img_rects_[lane] = img_r;

    ctx.fill_rrect(lane_r, 3.0f, theme::kCard);
    if (strip_bmps_[lane]) {
      ctx.rt->DrawBitmap(strip_bmps_[lane].get(), img_r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }

    const int dep_px = std::max(1, strip_h_[lane]);
    const float row_h = (img_r.bottom - img_r.top) / static_cast<float>(dep_px);
    const int dirty_d = has_info ? info.edge_depth_px[e] : 0;
    const D2D1_COLOR_F e_col = (dirty_d > 0) ? edge_cat_color(info.edge_category[e]) : theme::kEmerald;

    // Pixel row guides for d=0..4 & colored dirty depth indicator on left gutter
    for (int d = 0; d < std::min(dep_px, 4); ++d) {
      const float ry0 = img_r.top + static_cast<float>(d) * row_h;
      const float ry1 = ry0 + row_h;
      if (d < dirty_d) {
        ctx.brush->SetColor(e_col);
        ctx.rt->FillRectangle(D2D1::RectF(img_r.left - 5.0f, ry0 + 0.5f, img_r.left - 1.0f, ry1 - 0.5f), ctx.brush);
      }
      ctx.brush->SetColor(D2D1::ColorF(0.95f, 0.96f, 0.98f, (d + 1 == dirty_d) ? 0.55f : 0.16f));
      ctx.rt->DrawLine(D2D1::Point2F(img_r.left, ry1), D2D1::Point2F(img_r.right, ry1),
                       ctx.brush, (d + 1 == dirty_d) ? 1.2f : 0.6f);
    }

    // Left gutter label & d=0 / d=11 ruler
    ctx.text(D2D1::RectF(lane_r.left + 4.0f, ly0 + 1.0f, lane_r.left + gutter_l - 8.0f, ly0 + 16.0f),
             kLaneNames[lane], ctx.fonts->ui_bold.get(), e_col);
    ctx.text(D2D1::RectF(lane_r.left + 4.0f, ly0 + 16.0f, lane_r.left + gutter_l - 8.0f, ly0 + 30.0f),
             "d=0", ctx.fonts->mono_small.get(), theme::kTextDim);
    if (lane_h > 44.0f) {
      ctx.text(D2D1::RectF(lane_r.left + 4.0f, ly1 - 15.0f, lane_r.left + gutter_l - 8.0f, ly1 - 1.0f),
               std::format("d={}", dep_px - 1), ctx.fonts->mono_small.get(), theme::kTextMuted);
    }

    // Right status pill overlay
    const std::string pill = (dirty_d > 0)
                                 ? std::format("{} {}px {} ({:.2f} JND)",
                                               kLaneNames[lane], dirty_d,
                                               metrics::dirty_line_category_name(info.edge_category[e]),
                                               info.edge_severity_jnd[e])
                                 : std::format("{} CLEAN ({:.2f} JND)", kLaneNames[lane], info.edge_severity_jnd[e]);
    const float pw = std::min(275.0f, (img_r.right - img_r.left) * 0.48f);
    const D2D1_RECT_F pr = D2D1::RectF(img_r.right - pw - 4.0f, ly0 + 3.0f, img_r.right - 4.0f, ly0 + 21.0f);
    ctx.fill_rrect(pr, 3.0f, D2D1::ColorF(0.04f, 0.06f, 0.09f, 0.84f));
    ctx.stroke_rrect(pr, 3.0f, e_col, 1.0f);
    ctx.text(D2D1::RectF(pr.left + 5.0f, pr.top, pr.right - 5.0f, pr.bottom),
             pill, ctx.fonts->mono_small.get(), e_col, DWRITE_TEXT_ALIGNMENT_TRAILING);

    ctx.stroke_rrect(lane_r, 3.0f, (dirty_d > 0) ? e_col : theme::kBorder, (dirty_d > 0) ? 1.1f : 0.8f);
  }
  ctx.rt->PopAxisAlignedClip();
}

bool GuiPanels::dip_to_edge_strip_pixel(float dip_x, float dip_y, const GuiState& state,
                                        int& out_ix, int& out_iy) const noexcept {
  constexpr int kLaneEdges[4] = {1, 3, 0, 2};
  for (int lane = 0; lane < 4; ++lane) {
    const auto& r = strip_img_rects_[lane];
    const float rw = r.right - r.left, rh = r.bottom - r.top;
    if (rw <= 1e-3f || rh <= 1e-3f || !pt_in_rect(r, dip_x, dip_y)) continue;
    const int u = std::clamp(static_cast<int>((dip_x - r.left) * strip_w_[lane] / rw), 0, std::max(0, strip_w_[lane] - 1));
    const int d = std::clamp(static_cast<int>((dip_y - r.top) * strip_h_[lane] / rh), 0, std::max(0, strip_h_[lane] - 1));
    const int e = kLaneEdges[lane];
    if (e == 1) { out_ix = strip_crop_.x + u; out_iy = strip_crop_.y + d; }
    else if (e == 3) { out_ix = strip_crop_.x + u; out_iy = strip_crop_.y + strip_crop_.height - 1 - d; }
    else if (e == 0) { out_ix = strip_crop_.x + d; out_iy = strip_crop_.y + u; }
    else { out_ix = strip_crop_.x + strip_crop_.width - 1 - d; out_iy = strip_crop_.y + u; }
    out_ix = std::clamp(out_ix, 0, std::max(0, state.rendered.width - 1));
    out_iy = std::clamp(out_iy, 0, std::max(0, state.rendered.height - 1));
    return true;
  }
  return false;
}

}  // namespace fidelis::gui
