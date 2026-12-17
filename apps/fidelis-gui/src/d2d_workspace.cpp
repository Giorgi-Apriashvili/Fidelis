#include "d2d_panels.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace fidelis::gui {

void GuiPanels::render_workspace(const DrawCtx& ctx, D2D1_RECT_F ws, GuiState& state) {
  const float gap = 8.0f;
  const float total_h = ws.bottom - ws.top;
  const float tl_h = 68.0f;
  const float res_h = std::clamp(total_h * 0.36f, 220.0f, 320.0f);
  const float insp_h = std::max(180.0f, total_h - tl_h - res_h - 2.0f * gap);

  const D2D1_RECT_F insp_r = D2D1::RectF(ws.left, ws.top, ws.right, ws.top + insp_h);
  const D2D1_RECT_F tl_r = D2D1::RectF(ws.left, insp_r.bottom + gap, ws.right, insp_r.bottom + gap + tl_h);
  const D2D1_RECT_F res_r = D2D1::RectF(ws.left, tl_r.bottom + gap, ws.right, ws.bottom);

  render_inspector(ctx, insp_r, state);
  render_timeline(ctx, tl_r, state);
  render_results(ctx, res_r, state);
}

void GuiPanels::render_inspector(const DrawCtx& ctx, D2D1_RECT_F area, GuiState& state) {
  ctx.fill_rrect(area, 6.0f, theme::kPanel);
  ctx.stroke_rrect(area, 6.0f, theme::kBorder);

  const float tb_h = 34.0f;
  const float info_h = 22.0f;
  float x = area.left + 8.0f;
  const float ty0 = area.top + 5.0f;
  const float ty1 = area.top + tb_h - 5.0f;

  auto mode_btn = [&](std::string_view lbl, InspectorViewMode m, float bw) {
    ctx.button(D2D1::RectF(x, ty0, x + bw, ty1), lbl, HitId::BtnViewMode, static_cast<int>(m), 0, state.view_mode == m);
    x += bw + 4.0f;
  };
  mode_btn("1: Normal", InspectorViewMode::NormalSdr, 74.0f);
  mode_btn("2: A/B", InspectorViewMode::AbCompare, 58.0f);
  mode_btn("3: Hist(Luma)", InspectorViewMode::HistogramLuma, 94.0f);
  mode_btn("4: Heatmap", InspectorViewMode::PerceptualHeatmap, 80.0f);
  mode_btn("5: Edge Strips", InspectorViewMode::EdgeStrips, 96.0f);

  if (state.has_cached_ref) {
    x += 6.0f;
    ctx.button(D2D1::RectF(x, ty0, x + 94.0f, ty1),
               state.ab_show_source ? "Show: B (Src)" : "Show: A (Tgt)",
               HitId::BtnAbToggle, 0, 0, state.ab_show_source, theme::kAmber);
    x += 98.0f;
    if (state.view_mode == InspectorViewMode::AbCompare) {
      ctx.button(D2D1::RectF(x, ty0, x + 78.0f, ty1), "W: Split", HitId::BtnAbSplit, 0, 0, state.ab_split_wipe);
      x += 82.0f;
    }
  }

  // Zoom controls on the right of inspector toolbar
  float zx = area.right - 8.0f;
  auto zbtn = [&](std::string_view lbl, HitId hid, bool act, float bw) {
    ctx.button(D2D1::RectF(zx - bw, ty0, zx, ty1), lbl, hid, 0, 0, act);
    zx -= (bw + 4.0f);
  };
  zbtn("400%", HitId::BtnZoom400, std::fabs(state.zoom - 4.0f) < 0.05f, 44.0f);
  zbtn("200%", HitId::BtnZoom200, std::fabs(state.zoom - 2.0f) < 0.05f, 44.0f);
  zbtn("1:1", HitId::BtnZoom100, std::fabs(state.zoom - 1.0f) < 0.05f, 36.0f);
  zbtn("Fit", HitId::BtnZoomFit, state.zoom <= 0.0f, 36.0f);

  viewport_rect_ = D2D1::RectF(area.left + 6.0f, area.top + tb_h, area.right - 6.0f, area.bottom - info_h - 4.0f);
  ctx.brush->SetColor(theme::kViewportBg);
  ctx.rt->FillRectangle(viewport_rect_, ctx.brush);
  ctx.register_hit(HitId::ViewportCanvas, viewport_rect_);

  image_dest_rect_ = {};
  if (state.view_mode == InspectorViewMode::EdgeStrips) {
    render_edge_strips(ctx, state);
  } else if (state.rendered.width > 0 && state.rendered.height > 0 && !state.rendered.bgra.empty()) {
    if (!frame_bmp_ || bmp_w_ != state.rendered.width || bmp_h_ != state.rendered.height) {
      frame_bmp_.reset();
      D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
          D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
      if (SUCCEEDED(ctx.rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(state.rendered.width),
                                                     static_cast<UINT32>(state.rendered.height)),
                                         state.rendered.bgra.data(),
                                         static_cast<UINT32>(state.rendered.width * 4), props, frame_bmp_.put()))) {
        bmp_w_ = state.rendered.width;
        bmp_h_ = state.rendered.height;
        uploaded_gen_ = state.rendered_generation;
      }
    } else if (uploaded_gen_ != state.rendered_generation) {
      D2D1_RECT_U dst_u = D2D1::RectU(0, 0, static_cast<UINT32>(bmp_w_), static_cast<UINT32>(bmp_h_));
      frame_bmp_->CopyFromMemory(&dst_u, state.rendered.bgra.data(), static_cast<UINT32>(bmp_w_ * 4));
      uploaded_gen_ = state.rendered_generation;
    }

    if (frame_bmp_) {
      const float vw = viewport_rect_.right - viewport_rect_.left;
      const float vh = viewport_rect_.bottom - viewport_rect_.top;
      const float fit = std::min(vw / static_cast<float>(bmp_w_), vh / static_cast<float>(bmp_h_));
      const float scale = (state.zoom <= 0.0f) ? fit : state.zoom;
      const float dw = static_cast<float>(bmp_w_) * scale;
      const float dh = static_cast<float>(bmp_h_) * scale;
      const float cx = 0.5f * (viewport_rect_.left + viewport_rect_.right) + state.pan_x;
      const float cy = 0.5f * (viewport_rect_.top + viewport_rect_.bottom) + state.pan_y;
      image_dest_rect_ = D2D1::RectF(cx - 0.5f * dw, cy - 0.5f * dh, cx + 0.5f * dw, cy + 0.5f * dh);

      ctx.rt->PushAxisAlignedClip(viewport_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
      const auto interp = (scale >= 1.0f) ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                                          : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
      ctx.rt->DrawBitmap(frame_bmp_.get(), image_dest_rect_, 1.0f, interp);
      if (state.view_mode == InspectorViewMode::AbCompare && state.ab_split_wipe && state.has_cached_ref) {
        const float sx = image_dest_rect_.left + (image_dest_rect_.right - image_dest_rect_.left) * state.ab_split_x;
        const float py = std::max(viewport_rect_.top + 6.0f, image_dest_rect_.top + 8.0f);
        auto draw_tag = [&](float lx, std::string_view tag, const D2D1_COLOR_F& col) {
          const D2D1_RECT_F tr = D2D1::RectF(lx, py, lx + 78.0f, py + 20.0f);
          ctx.fill_rrect(tr, 4.0f, D2D1::ColorF(0.04f, 0.06f, 0.09f, 0.82f));
          ctx.stroke_rrect(tr, 4.0f, col, 1.0f);
          ctx.text(tr, tag, ctx.fonts->mono_small.get(), col, DWRITE_TEXT_ALIGNMENT_CENTER);
        };
        if (sx - image_dest_rect_.left > 86.0f) draw_tag(image_dest_rect_.left + 8.0f, "B: SOURCE", theme::kAmber);
        if (image_dest_rect_.right - sx > 86.0f) {
          draw_tag(image_dest_rect_.right - 86.0f,
                   state.active_tab == ActiveTab::Check ? "A: ENCODE" : "A: TARGET", theme::kCyan);
        }
      }
      ctx.rt->PopAxisAlignedClip();
    }
  } else {
    ctx.text(viewport_rect_, "Visual Frame Inspector - add or drop an .avs / .mkv / .y4m clip to preview",
             ctx.fonts->ui.get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
  }

  // Bottom readout bar
  const D2D1_RECT_F ir = D2D1::RectF(area.left + 10.0f, viewport_rect_.bottom + 2.0f, area.right - 10.0f, area.bottom - 2.0f);
  std::string probe_txt;
  if (state.hover_probe.valid) {
    const auto& p = state.hover_probe;
    if (p.edge_side >= 0) {
      probe_txt = std::format("({}, {}) | {}={},{},{} ({}-bit) | {:.2f} cd/m2 | {} d={} ({:+.2f} JND)",
                              p.x, p.y, p.is_rgb ? "RGB" : "YCbCr", p.raw_c0, p.raw_c1, p.raw_c2,
                              p.bit_depth, p.display_nits,
                              metrics::edge_side_name(static_cast<metrics::EdgeSide>(p.edge_side)),
                              p.edge_depth, p.edge_delta_jnd);
    } else {
      probe_txt = std::format("({}, {}) | {}={},{},{} ({}-bit) | {:.2f} cd/m2 | Tile {:.2f} JND",
                              p.x, p.y, p.is_rgb ? "RGB" : "YCbCr", p.raw_c0, p.raw_c1, p.raw_c2,
                              p.bit_depth, p.display_nits, p.tile_jnd);
    }
  } else if (state.rendered.width > 0) {
    probe_txt = std::format("{}x{} | {} | Wheel: Zoom  Drag: Pan  1-5: Modes  Space: A/B  Left/Right: Step  [/]: Ranges",
                            state.rendered.width, state.rendered.height, inspector_view_mode_name(state.view_mode));
  } else {
    probe_txt = "Hotkeys: 1-5 View Modes (5=Edge Strips) | Space A/B | Left/Right Step | [ / ] Prev/Next Range";
  }
  ctx.text(ir, probe_txt, ctx.fonts->mono_small.get(), theme::kTextDim);
}

void GuiPanels::render_timeline(const DrawCtx& ctx, D2D1_RECT_F area, const GuiState& state) {
  ctx.fill_rrect(area, 6.0f, theme::kPanel);
  ctx.stroke_rrect(area, 6.0f, theme::kBorder);

  const float y0 = area.top + 5.0f;
  const float y1 = area.top + 27.0f;
  float x = area.left + 8.0f;
  auto tbtn = [&](std::string_view lbl, HitId hid, float bw) {
    ctx.button(D2D1::RectF(x, y0, x + bw, y1), lbl, hid);
    x += bw + 4.0f;
  };
  tbtn("|<", HitId::BtnStepFirst, 28.0f);
  tbtn("<", HitId::BtnStepPrev, 26.0f);
  tbtn(">", HitId::BtnStepNext, 26.0f);
  tbtn(">|", HitId::BtnStepLast, 28.0f);

  const double sec = (state.current_fps > 1e-3) ? (static_cast<double>(state.current_frame) / state.current_fps) : 0.0;
  ctx.text(D2D1::RectF(x + 6.0f, y0, area.right - 208.0f, y1),
           std::format("Frame {} / {}  ({})", state.current_frame, std::max(0, state.total_frames - 1),
                       grading::format_hms_timestamp(sec)),
           ctx.fonts->mono.get(), theme::kText);

  ctx.button(D2D1::RectF(area.right - 202.0f, y0, area.right - 106.0f, y1), "[ Prev Range", HitId::BtnPrevFlagged);
  ctx.button(D2D1::RectF(area.right - 102.0f, y0, area.right - 8.0f, y1), "Next Range ]", HitId::BtnNextFlagged);

  timeline_rect_ = D2D1::RectF(area.left + 8.0f, y1 + 5.0f, area.right - 8.0f, area.bottom - 6.0f);
  ctx.fill_rrect(timeline_rect_, 3.0f, theme::kViewportBg);
  ctx.stroke_rrect(timeline_rect_, 3.0f, theme::kBorder);
  ctx.register_hit(HitId::TimelineCanvas, timeline_rect_);

  const float tw = timeline_rect_.right - timeline_rect_.left;
  const float th = timeline_rect_.bottom - timeline_rect_.top;
  const int denom = std::max(1, state.total_frames - 1);

  if (state.active_tab == ActiveTab::Band && state.band_result.has_value() && !state.band_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(state.band_result->reports.size()) - 1));
    const auto& rep = state.band_result->reports[ri];
    // Shaded flagged ranges
    ctx.brush->SetColor(D2D1::ColorF(0.961f, 0.620f, 0.043f, 0.28f));
    for (const auto& rg : rep.banded_ranges) {
      const float rx0 = timeline_rect_.left + tw * static_cast<float>(rg.start_frame) / static_cast<float>(denom);
      const float rx1 = std::max(rx0 + 2.0f, timeline_rect_.left + tw * static_cast<float>(rg.end_frame) / static_cast<float>(denom));
      ctx.rt->FillRectangle(D2D1::RectF(rx0, timeline_rect_.top + 1.0f, rx1, timeline_rect_.bottom - 1.0f), ctx.brush);
    }
    // Severity bars
    ctx.brush->SetColor(theme::kAmber);
    for (const auto& tr : rep.frame_trace) {
      const double sv = state.band_result->has_reference ? tr.metrics.introduced_jnd : tr.metrics.severity_jnd;
      const float hfrac = std::clamp(static_cast<float>(sv / 5.0), 0.0f, 1.0f);
      const float px = timeline_rect_.left + tw * static_cast<float>(tr.frame_idx) / static_cast<float>(denom);
      ctx.rt->DrawLine(D2D1::Point2F(px, timeline_rect_.bottom - 1.0f),
                       D2D1::Point2F(px, timeline_rect_.bottom - 1.0f - hfrac * (th - 3.0f)), ctx.brush, 1.2f);
    }
  } else if (state.active_tab == ActiveTab::Check && state.check_result.has_value() && !state.check_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(state.check_result->reports.size()) - 1));
    const auto& rep = state.check_result->reports[ri];
    ctx.brush->SetColor(theme::kEmerald);
    for (const auto& tr : rep.frame_trace) {
      const float hfrac = std::clamp(static_cast<float>((tr.composite_score - 60.0) / 40.0), 0.05f, 1.0f);
      const float px = timeline_rect_.left + tw * static_cast<float>(tr.frame_idx) / static_cast<float>(denom);
      ctx.rt->DrawLine(D2D1::Point2F(px, timeline_rect_.bottom - 1.0f),
                       D2D1::Point2F(px, timeline_rect_.bottom - 1.0f - hfrac * (th - 3.0f)), ctx.brush, 1.2f);
    }
  } else if (state.active_tab == ActiveTab::Lines && state.lines_result.has_value() && !state.lines_result->reports.empty()) {
    const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(state.lines_result->reports.size()) - 1));
    const auto& rep = state.lines_result->reports[ri];
    ctx.brush->SetColor(D2D1::ColorF(0.957f, 0.247f, 0.369f, 0.28f));
    for (const auto& rg : rep.dirty_ranges) {
      const float rx0 = timeline_rect_.left + tw * static_cast<float>(rg.start_frame) / static_cast<float>(denom);
      const float rx1 = std::max(rx0 + 2.0f, timeline_rect_.left + tw * static_cast<float>(rg.end_frame) / static_cast<float>(denom));
      ctx.rt->FillRectangle(D2D1::RectF(rx0, timeline_rect_.top + 1.0f, rx1, timeline_rect_.bottom - 1.0f), ctx.brush);
    }
    ctx.brush->SetColor(theme::kRose);
    for (const auto& tr : rep.frame_trace) {
      const float hfrac = std::clamp(static_cast<float>(tr.metrics.frame_severity_jnd / 6.0), 0.0f, 1.0f);
      const float px = timeline_rect_.left + tw * static_cast<float>(tr.frame_idx) / static_cast<float>(denom);
      ctx.rt->DrawLine(D2D1::Point2F(px, timeline_rect_.bottom - 1.0f),
                       D2D1::Point2F(px, timeline_rect_.bottom - 1.0f - hfrac * (th - 3.0f)), ctx.brush, 1.2f);
    }
  }

  // Playhead cursor
  if (state.total_frames > 0) {
    const float cx = timeline_rect_.left + tw * std::clamp(static_cast<float>(state.current_frame) / static_cast<float>(denom), 0.0f, 1.0f);
    ctx.brush->SetColor(theme::kCyan);
    ctx.rt->DrawLine(D2D1::Point2F(cx, timeline_rect_.top), D2D1::Point2F(cx, timeline_rect_.bottom), ctx.brush, 2.0f);
  }
}

void GuiPanels::render_results(const DrawCtx& ctx, D2D1_RECT_F area, const GuiState& state) {
  ctx.fill_rrect(area, 6.0f, theme::kPanel);
  ctx.stroke_rrect(area, 6.0f, theme::kBorder);

  const float x0 = area.left + 10.0f;
  const float x1 = area.right - 10.0f;
  float y = area.top + 8.0f;
  const float exp_bar_y = area.bottom - 34.0f;

  if (state.active_tab == ActiveTab::Band) {
    if (!state.band_result.has_value() || state.band_result->reports.empty()) {
      ctx.text(D2D1::RectF(x0, y, x1, exp_bar_y),
               "No banding results yet. Configure ConditionalReader IDs on the left and click RUN BANDING CHECK.",
               ctx.fonts->ui.get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
      const auto& sess = *state.band_result;
      const int max_reps = std::min(3, static_cast<int>(sess.reports.size()));
      for (int i = 0; i < max_reps; ++i) {
        const auto& r = sess.reports[static_cast<size_t>(i)];
        const D2D1_RECT_F rr = D2D1::RectF(x0, y, x1, y + 22.0f);
        if (i == state.selected_report_idx) ctx.fill_rrect(rr, 3.0f, theme::kCyanDim);
        const std::string line = std::format(
            "#{:<2} {:<22} Score {:>6.2f} ({:<21}) | Sev {:.2f}/{:.2f} | Peak {:.2f} | Area {:>4.1f}% | Ranges: {}",
            i + 1, r.input_path.substr(0, 22), r.banding_score, metrics::banding_tier_name(r.tier),
            sess.has_reference ? r.introduced_mean : r.severity_mean,
            sess.has_reference ? r.introduced_p95 : r.severity_p95,
            r.peak_severity, r.banded_area_pct, r.banded_ranges.size());
        ctx.text(D2D1::RectF(rr.left + 6.0f, rr.top, rr.right - 6.0f, rr.bottom), line, ctx.fonts->mono_small.get(),
                 r.banding_score >= 91.0 ? theme::kEmerald : (r.banding_score >= 70.0 ? theme::kAmber : theme::kRose));
        ctx.register_hit(HitId::ReportRow, rr, i, 0);
        y += 23.0f;
      }

      y += 4.0f;
      const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(sess.reports.size()) - 1));
      const auto& rep = sess.reports[ri];

      ctx.text(D2D1::RectF(x0, y, x1 - 120.0f, y + 18.0f),
               std::format("Detected Ranges ({}) - click row to inspect frame, adjust CR ID with -/+:", rep.banded_ranges.size()),
               ctx.fonts->ui_small.get(), theme::kTextDim);
      ctx.button(D2D1::RectF(x1 - 54.0f, y, x1 - 28.0f, y + 18.0f), "^", HitId::BtnRangeScrollUp);
      ctx.button(D2D1::RectF(x1 - 24.0f, y, x1, y + 18.0f), "v", HitId::BtnRangeScrollDown);
      y += 21.0f;

      const int row_h = 22;
      const int vis_rows = std::max(1, static_cast<int>((exp_bar_y - 6.0f - y) / static_cast<float>(row_h)));
      const int total_r = static_cast<int>(rep.banded_ranges.size());
      const int start_i = std::clamp(state.range_scroll_offset, 0, std::max(0, total_r - vis_rows));
      if (total_r == 0) {
        ctx.text(D2D1::RectF(x0, y, x1, y + 24.0f), "0 banded frame ranges detected above threshold.",
                 ctx.fonts->ui_small.get(), theme::kEmerald);
      } else {
        for (int idx = start_i; idx < total_r && idx < start_i + vis_rows; ++idx) {
          const auto& rg = rep.banded_ranges[static_cast<size_t>(idx)];
          const D2D1_RECT_F rr = D2D1::RectF(x0, y, x1 - 92.0f, y + 20.0f);
          if (idx == state.selected_range_idx) ctx.fill_rrect(rr, 3.0f, theme::kCardHover);
          const double ms = sess.has_reference ? rg.mean_introduced_jnd : rg.mean_severity_jnd;
          const std::string rtxt = std::format("{:>6}-{:<6} ({:>4}f) | {}-{} | sev {:>4.2f}/{:<4.2f} | {:>4.1f}% | {}",
                                               rg.start_frame, rg.end_frame, rg.end_frame - rg.start_frame + 1,
                                               grading::format_hms_timestamp(rg.start_sec),
                                               grading::format_hms_timestamp(rg.end_sec),
                                               ms, rg.peak_severity_jnd, rg.banded_area_pct, rg.diagnosis);
          ctx.text(D2D1::RectF(rr.left + 4.0f, rr.top, rr.right - 4.0f, rr.bottom), rtxt,
                   ctx.fonts->mono_small.get(), theme::kText);
          ctx.register_hit(HitId::RangeRow, rr, idx, 0);

          const int cr_id = state.effective_range_cr_id(ri, static_cast<size_t>(idx));
          ctx.button(D2D1::RectF(x1 - 88.0f, y, x1 - 64.0f, y + 20.0f), "-", HitId::BtnRangeIdMinus, static_cast<int>(ri), idx);
          const D2D1_RECT_F idr = D2D1::RectF(x1 - 60.0f, y, x1 - 28.0f, y + 20.0f);
          ctx.fill_rrect(idr, 3.0f, theme::kViewportBg);
          ctx.stroke_rrect(idr, 3.0f, cr_id > 0 ? theme::kAmber : theme::kBorder);
          ctx.text(idr, std::to_string(cr_id), ctx.fonts->mono_small.get(),
                   cr_id > 0 ? theme::kAmber : theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
          ctx.button(D2D1::RectF(x1 - 24.0f, y, x1, y + 20.0f), "+", HitId::BtnRangeIdPlus, static_cast<int>(ri), idx);
          y += static_cast<float>(row_h);
        }
      }
    }

    // Band export buttons
    float ex = x0;
    auto ebtn = [&](std::string_view lbl, HitId hid, float bw, bool hi = false) {
      ctx.button(D2D1::RectF(ex, exp_bar_y, ex + bw, exp_bar_y + 26.0f), lbl, hid, 0, 0, hi, theme::kAmber);
      ex += bw + 6.0f;
    };
    ebtn("Save ConditionalReader", HitId::BtnExportCr, 154.0f, true);
    ebtn("Copy .avs Snippet", HitId::BtnCopyAvs, 122.0f);
    ebtn("Save ReplaceFrames", HitId::BtnExportRanges, 132.0f);
    ebtn("Save Log", HitId::BtnExportLog, 74.0f);
    ebtn("Save JSON", HitId::BtnExportJson, 80.0f);
    ebtn("Save CSV", HitId::BtnExportCsv, 74.0f);
  } else if (state.active_tab == ActiveTab::Lines) {
    if (!state.lines_result.has_value() || state.lines_result->reports.empty()) {
      ctx.text(D2D1::RectF(x0, y, x1, exp_bar_y),
               "No dirty-lines results yet. Add .avs / .mkv / .y4m clips (press '5' for live Edge Strips) and click RUN DIRTY-LINES CHECK.",
               ctx.fonts->ui.get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
      const auto& sess = *state.lines_result;
      const int max_reps = std::min(3, static_cast<int>(sess.reports.size()));
      for (int i = 0; i < max_reps; ++i) {
        const auto& r = sess.reports[static_cast<size_t>(i)];
        const D2D1_RECT_F rr = D2D1::RectF(x0, y, x1, y + 22.0f);
        if (i == state.selected_report_idx) ctx.fill_rrect(rr, 3.0f, theme::kCyanDim);
        const std::string line = std::format(
            "#{:<2} {:<20} Score {:>6.2f} ({:<22}) | L{} T{} R{} B{} | Sev {:.2f}/{:.2f} | Crop {}x{} | Ranges: {}",
            i + 1, std::filesystem::path(r.input_path).filename().string().substr(0, 20),
            r.cleanliness_score, metrics::dirty_lines_tier_name(r.tier),
            r.dominant_depths[0], r.dominant_depths[1], r.dominant_depths[2], r.dominant_depths[3],
            r.severity_mean, r.severity_p95, r.recommended_crop.width, r.recommended_crop.height, r.dirty_ranges.size());
        ctx.text(D2D1::RectF(rr.left + 6.0f, rr.top, rr.right - 6.0f, rr.bottom), line, ctx.fonts->mono_small.get(),
                 r.cleanliness_score >= 91.0 ? theme::kEmerald : (r.cleanliness_score >= 70.0 ? theme::kAmber : theme::kRose));
        ctx.register_hit(HitId::ReportRow, rr, i, 0);
        y += 23.0f;
      }

      y += 4.0f;
      const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(sess.reports.size()) - 1));
      const auto& rep = sess.reports[ri];
      const std::string rec_txt = rep.repair_slots.empty()
                                      ? "Recommended: Clean borders (no edge fixer required)"
                                      : (rep.is_global_uniform_fix
                                             ? ("Global Fix: " + rep.repair_slots[0].format_avs_filter_expr(state.lines_cr_config.preset))
                                             : std::format("Detected Ranges ({}) | {} ConditionalSelect slot(s) - adjust Slot with -/+:",
                                                           rep.dirty_ranges.size(), rep.repair_slots.size()));
      ctx.text(D2D1::RectF(x0, y, x1 - 62.0f, y + 18.0f), rec_txt, ctx.fonts->ui_small.get(), theme::kTextDim);
      ctx.button(D2D1::RectF(x1 - 54.0f, y, x1 - 28.0f, y + 18.0f), "^", HitId::BtnRangeScrollUp);
      ctx.button(D2D1::RectF(x1 - 24.0f, y, x1, y + 18.0f), "v", HitId::BtnRangeScrollDown);
      y += 21.0f;

      const int row_h = 22;
      const int vis_rows = std::max(1, static_cast<int>((exp_bar_y - 6.0f - y) / static_cast<float>(row_h)));
      const int total_r = static_cast<int>(rep.dirty_ranges.size());
      const int start_i = std::clamp(state.range_scroll_offset, 0, std::max(0, total_r - vis_rows));
      if (total_r == 0) {
        ctx.text(D2D1::RectF(x0, y, x1, y + 24.0f), "0 dirty-line frame ranges detected above threshold.",
                 ctx.fonts->ui_small.get(), theme::kEmerald);
      } else {
        for (int idx = start_i; idx < total_r && idx < start_i + vis_rows; ++idx) {
          const auto& rg = rep.dirty_ranges[static_cast<size_t>(idx)];
          const D2D1_RECT_F rr = D2D1::RectF(x0, y, x1 - 92.0f, y + 20.0f);
          if (idx == state.selected_range_idx) ctx.fill_rrect(rr, 3.0f, theme::kCardHover);
          const std::string rtxt = std::format("{:>6}-{:<6} ({:>4}f) | {}-{} | L{} T{} R{} B{} | sev {:>4.2f}/{:<4.2f} | {}",
                                               rg.start_frame, rg.end_frame, rg.end_frame - rg.start_frame + 1,
                                               grading::format_hms_timestamp(rg.start_sec),
                                               grading::format_hms_timestamp(rg.end_sec),
                                               rg.edge_depth[0], rg.edge_depth[1], rg.edge_depth[2], rg.edge_depth[3],
                                               rg.mean_severity_jnd, rg.peak_severity_jnd, rg.diagnosis);
          ctx.text(D2D1::RectF(rr.left + 4.0f, rr.top, rr.right - 4.0f, rr.bottom), rtxt,
                   ctx.fonts->mono_small.get(), theme::kText);
          ctx.register_hit(HitId::RangeRow, rr, idx, 0);

          const int cr_id = state.effective_range_cr_id(ri, static_cast<size_t>(idx));
          ctx.button(D2D1::RectF(x1 - 88.0f, y, x1 - 64.0f, y + 20.0f), "-", HitId::BtnRangeIdMinus, static_cast<int>(ri), idx);
          const D2D1_RECT_F idr = D2D1::RectF(x1 - 60.0f, y, x1 - 28.0f, y + 20.0f);
          ctx.fill_rrect(idr, 3.0f, theme::kViewportBg);
          ctx.stroke_rrect(idr, 3.0f, cr_id > 0 ? theme::kAmber : theme::kBorder);
          ctx.text(idr, std::to_string(cr_id), ctx.fonts->mono_small.get(),
                   cr_id > 0 ? theme::kAmber : theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
          ctx.button(D2D1::RectF(x1 - 24.0f, y, x1, y + 20.0f), "+", HitId::BtnRangeIdPlus, static_cast<int>(ri), idx);
          y += static_cast<float>(row_h);
        }
      }
    }

    float ex = x0;
    auto ebtn = [&](std::string_view lbl, HitId hid, float bw, bool hi = false) {
      ctx.button(D2D1::RectF(ex, exp_bar_y, ex + bw, exp_bar_y + 26.0f), lbl, hid, 0, 0, hi, theme::kAmber);
      ex += bw + 6.0f;
    };
    ebtn("Save ConditionalReader", HitId::BtnExportCr, 154.0f, true);
    ebtn("Copy .avs Fix", HitId::BtnCopyAvs, 110.0f);
    ebtn("Save ReplaceFrames", HitId::BtnExportRanges, 132.0f);
    ebtn("Save Log", HitId::BtnExportLog, 74.0f);
    ebtn("Save JSON", HitId::BtnExportJson, 80.0f);
    ebtn("Save CSV", HitId::BtnExportCsv, 74.0f);
  } else {
    if (!state.check_result.has_value() || state.check_result->reports.empty()) {
      ctx.text(D2D1::RectF(x0, y, x1, exp_bar_y),
               "No transparency check results yet. Set Source + 1..N Encodes on the left and click RUN TRANSPARENCY CHECK.",
               ctx.fonts->ui.get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
      const auto& sess = *state.check_result;
      const int max_reps = std::min(4, static_cast<int>(sess.reports.size()));
      for (int i = 0; i < max_reps; ++i) {
        const auto& r = sess.reports[static_cast<size_t>(i)];
        const D2D1_RECT_F rr = D2D1::RectF(x0, y, x1, y + 22.0f);
        if (i == state.selected_report_idx) ctx.fill_rrect(rr, 3.0f, theme::kCyanDim);
        const std::string line = std::format(
            "#{:<2} {:<18} {:>6.2f} ({:<20}) CVVDP {:>5.3f} S2 {:>4.1f}/{:<4.1f} Gr {:>4.1f} Sh {:>4.1f}% Pk {:>4.2f} Bd {:>4.2f}",
            i + 1, r.encode_path.substr(0, 18), r.transparency_score, grading::transparency_tier_name(r.tier),
            r.cvvdp_jod_mean, r.ssimulacra2_mean, r.ssimulacra2_p5, r.grain_fidelity_mean,
            r.shadow_grain_retention * 100.0, r.butteraugli_peak_p99, r.banding_intro_jnd);
        ctx.text(D2D1::RectF(rr.left + 4.0f, rr.top, rr.right - 4.0f, rr.bottom), line, ctx.fonts->mono_small.get(),
                 r.transparency_score >= 93.0 ? theme::kEmerald : (r.transparency_score >= 82.0 ? theme::kAmber : theme::kRose));
        ctx.register_hit(HitId::ReportRow, rr, i, 0);
        y += 23.0f;
      }

      y += 6.0f;
      const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(sess.reports.size()) - 1));
      const auto& rep = sess.reports[ri];
      ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f), "Worst Scene Windows (click row to inspect frame):",
               ctx.fonts->ui_small.get(), theme::kTextDim);
      y += 20.0f;
      for (size_t k = 0; k < rep.worst_windows.size() && y + 20.0f < exp_bar_y; ++k) {
        const auto& ww = rep.worst_windows[k];
        const D2D1_RECT_F wr = D2D1::RectF(x0, y, x1, y + 20.0f);
        if (static_cast<int>(k) == state.selected_range_idx) ctx.fill_rrect(wr, 3.0f, theme::kCardHover);
        ctx.text(D2D1::RectF(wr.left + 4.0f, wr.top, wr.right - 4.0f, wr.bottom),
                 std::format("[{} | frames {:>5}-{:<5}] score {:>6.2f} - {}",
                             grading::format_hms_timestamp(ww.start_sec), ww.start_frame, ww.end_frame,
                             ww.window_score, ww.diagnosis),
                 ctx.fonts->mono_small.get(), theme::kText);
        ctx.register_hit(HitId::RangeRow, wr, static_cast<int>(k), 0);
        y += 22.0f;
      }
    }
    ctx.button(D2D1::RectF(x0, exp_bar_y, x0 + 96.0f, exp_bar_y + 26.0f), "Save Log", HitId::BtnExportLog);
    ctx.button(D2D1::RectF(x0 + 104.0f, exp_bar_y, x0 + 204.0f, exp_bar_y + 26.0f), "Save JSON", HitId::BtnExportJson);
  }
}

std::optional<HitRegion> GuiPanels::hit_test(float dip_x, float dip_y) const noexcept {
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (pt_in_rect(it->rect, dip_x, dip_y)) return *it;
  }
  return std::nullopt;
}

bool GuiPanels::dip_to_image_pixel(float dip_x, float dip_y, const GuiState& state,
                                   int& out_ix, int& out_iy) const noexcept {
  if (state.rendered.width <= 0 || state.rendered.height <= 0) return false;
  if (state.view_mode == InspectorViewMode::EdgeStrips) {
    return dip_to_edge_strip_pixel(dip_x, dip_y, state, out_ix, out_iy);
  }
  if (!pt_in_rect(viewport_rect_, dip_x, dip_y) || !pt_in_rect(image_dest_rect_, dip_x, dip_y)) return false;
  const float dw = image_dest_rect_.right - image_dest_rect_.left;
  const float dh = image_dest_rect_.bottom - image_dest_rect_.top;
  if (dw <= 1e-3f || dh <= 1e-3f) return false;
  out_ix = std::clamp(static_cast<int>((dip_x - image_dest_rect_.left) * state.rendered.width / dw),
                      0, state.rendered.width - 1);
  out_iy = std::clamp(static_cast<int>((dip_y - image_dest_rect_.top) * state.rendered.height / dh),
                      0, state.rendered.height - 1);
  return true;
}

}  // namespace fidelis::gui
