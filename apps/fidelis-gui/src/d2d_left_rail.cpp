#include "d2d_panels.hpp"

#include <algorithm>
#include <format>

namespace fidelis::gui {

namespace {

const char* backend_label(grading::ComputeBackendPref b) noexcept {
  switch (b) {
    case grading::ComputeBackendPref::Auto: return "Auto (Vulkan)";
    case grading::ComputeBackendPref::Vulkan: return "Vulkan GPU";
    case grading::ComputeBackendPref::Cpu: return "CPU AVX2";
  }
  return "Auto";
}

const char* decoder_label(io::DecoderBackend d) noexcept {
  switch (d) {
    case io::DecoderBackend::Auto: return "Auto";
    case io::DecoderBackend::AviSynth: return "AviSynth+";
    case io::DecoderBackend::Ffmpeg: return "FFmpeg";
    case io::DecoderBackend::Y4m: return "Y4M";
  }
  return "Auto";
}

const char* short_category_label(metrics::BandingCategory c) noexcept {
  switch (c) {
    case metrics::BandingCategory::DarkShadowLuma: return "Dark Shadow Luma";
    case metrics::BandingCategory::MidtoneSkyLuma: return "Midtone / Sky Luma";
    case metrics::BandingCategory::ChromaGradient: return "4:2:0 Chroma Gradient";
    case metrics::BandingCategory::TemporalFlicker: return "Temporal Contour Flicker";
    case metrics::BandingCategory::SubtleContouring: return "Subtle Contouring";
    default: return "Other";
  }
}

D2D1_COLOR_F category_dot_color(metrics::BandingCategory c) noexcept {
  switch (c) {
    case metrics::BandingCategory::DarkShadowLuma: return theme::kAmber;
    case metrics::BandingCategory::MidtoneSkyLuma: return theme::kCyan;
    case metrics::BandingCategory::ChromaGradient: return theme::kViolet;
    case metrics::BandingCategory::TemporalFlicker: return theme::kRose;
    default: return theme::kTextDim;
  }
}

}  // namespace

void GuiPanels::render(ID2D1RenderTarget* rt, D2D1_SIZE_F dip_size, GuiState& state, float hover_x, float hover_y) {
  if (!rt || !fonts_.dwrite) return;
  if (!brush_) {
    if (FAILED(rt->CreateSolidColorBrush(theme::kText, brush_.put()))) return;
  }
  state.ensure_frame_rendered();
  hits_.clear();
  hits_.reserve(128);

  DrawCtx ctx{rt, brush_.get(), &fonts_, &hits_, hover_x, hover_y};

  rt->Clear(theme::kBg);

  const float kHeaderH = 44.0f;
  const float kStatusH = 24.0f;
  const float kRailW = 342.0f;
  const float kPad = 8.0f;

  render_header(ctx, dip_size, state);

  const D2D1_RECT_F rail = D2D1::RectF(kPad, kHeaderH + kPad, kPad + kRailW, dip_size.height - kStatusH - kPad);
  const D2D1_RECT_F ws = D2D1::RectF(rail.right + kPad, kHeaderH + kPad, dip_size.width - kPad,
                                     dip_size.height - kStatusH - kPad);
  render_left_rail(ctx, rail, state);
  render_workspace(ctx, ws, state);

  // Bottom status bar
  const D2D1_RECT_F sbar = D2D1::RectF(0.0f, dip_size.height - kStatusH, dip_size.width, dip_size.height);
  brush_->SetColor(theme::kHeader);
  rt->FillRectangle(sbar, brush_.get());
  brush_->SetColor(theme::kBorder);
  rt->DrawLine(D2D1::Point2F(0.0f, sbar.top), D2D1::Point2F(dip_size.width, sbar.top), brush_.get(), 1.0f);
  const bool is_err = state.status_message.starts_with("[ERROR]") || !state.input_validation_error.empty();
  ctx.text(D2D1::RectF(12.0f, sbar.top, dip_size.width - 12.0f, sbar.bottom),
           state.status_message, is_err ? fonts_.ui_bold.get() : fonts_.ui_small.get(),
           is_err ? theme::kRose : theme::kTextDim);
}

void GuiPanels::render_header(const DrawCtx& ctx, D2D1_SIZE_F sz, const GuiState& state) {
  const float kHeaderH = 44.0f;
  ctx.brush->SetColor(theme::kHeader);
  ctx.rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, sz.width, kHeaderH), ctx.brush);
  ctx.brush->SetColor(theme::kBorder);
  ctx.rt->DrawLine(D2D1::Point2F(0.0f, kHeaderH), D2D1::Point2F(sz.width, kHeaderH), ctx.brush, 1.0f);

  // Accent bar + Title
  ctx.fill_rrect(D2D1::RectF(12.0f, 11.0f, 16.0f, 33.0f), 2.0f, theme::kCyan);
  ctx.text(D2D1::RectF(24.0f, 0.0f, 175.0f, kHeaderH),
           std::format("Fidelis v{}", FIDELIS_VERSION), ctx.fonts->title.get(), theme::kText);

  ctx.button(D2D1::RectF(182.0f, 7.0f, 344.0f, 37.0f), "Transparency Check",
             HitId::TabCheck, 0, 0, state.active_tab == ActiveTab::Check);
  ctx.button(D2D1::RectF(350.0f, 7.0f, 544.0f, 37.0f), "Banding & Deband Builder",
             HitId::TabBand, 0, 0, state.active_tab == ActiveTab::Band);
  ctx.button(D2D1::RectF(550.0f, 7.0f, 668.0f, 37.0f), "Dirty Lines",
             HitId::TabLines, 0, 0, state.active_tab == ActiveTab::Lines);

  std::string upd_label = "Check Update";
  float upd_w = 108.0f;
  bool upd_active = false;
  D2D1_COLOR_F upd_accent = theme::kCyan;
  if (state.update_phase == GuiUpdatePhase::Available && state.available_update.has_value()) {
    upd_label = std::format("Update to v{}", core::update::to_string(state.available_update->release.version));
    upd_w = 132.0f;
    upd_active = true;
    upd_accent = theme::kEmerald;
  } else if (state.update_phase == GuiUpdatePhase::Checking) {
    upd_label = "Checking...";
  } else if (state.update_phase == GuiUpdatePhase::Downloading ||
             state.update_phase == GuiUpdatePhase::ReadyToRestart) {
    upd_label = (state.update_download_pct >= 0)
                    ? std::format("Updating {}%", state.update_download_pct)
                    : std::string("Updating...");
    upd_w = 118.0f;
    upd_active = true;
    upd_accent = theme::kAmber;
  }
  const D2D1_RECT_F upd_r = D2D1::RectF(sz.width - upd_w - 12.0f, 8.0f, sz.width - 12.0f, 36.0f);
  ctx.button(upd_r, upd_label, HitId::BtnCheckUpdate, 0, 0, upd_active, upd_accent);

  const std::string right_info = state.update_status_label.empty()
                                     ? state.detected_gpu_label
                                     : (state.detected_gpu_label + "  |  " + state.update_status_label);
  ctx.text(D2D1::RectF(678.0f, 0.0f, upd_r.left - 12.0f, kHeaderH), right_info,
           ctx.fonts->ui_small.get(), theme::kTextDim, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

void GuiPanels::render_left_rail(const DrawCtx& ctx, D2D1_RECT_F rail, const GuiState& state) {
  ctx.fill_rrect(rail, 6.0f, theme::kPanel);
  ctx.stroke_rrect(rail, 6.0f, theme::kBorder);

  const float x0 = rail.left + 10.0f;
  const float x1 = rail.right - 10.0f;
  const float w = x1 - x0;
  float y = rail.top + 10.0f;

  // --- 1. Inputs Card ---
  ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f),
           state.active_tab == ActiveTab::Check ? "INPUTS (SOURCE + ENCODES)" : "INPUTS (CLIPS / SCRIPTS)",
           ctx.fonts->ui_bold.get(), theme::kCyan);
  y += 22.0f;

  if (state.active_tab != ActiveTab::Lines) {
    const auto& ref_opt = (state.active_tab == ActiveTab::Check) ? state.check_source_path : state.band_ref_path;
    ctx.text(D2D1::RectF(x0, y, x1, y + 16.0f),
             state.active_tab == ActiveTab::Check ? "Reference Source (required):" : "Reference Source (optional --ref):",
             ctx.fonts->ui_small.get(), theme::kTextDim);
    y += 18.0f;

    const D2D1_RECT_F ref_box = D2D1::RectF(x0, y, x1 - 74.0f, y + 26.0f);
    ctx.fill_rrect(ref_box, 4.0f, theme::kCard);
    ctx.stroke_rrect(ref_box, 4.0f, theme::kBorder);
    ctx.text(D2D1::RectF(ref_box.left + 8.0f, ref_box.top, ref_box.right - 6.0f, ref_box.bottom),
             ref_opt ? ref_opt->filename().string() : "(none - blind mode)",
             ctx.fonts->mono_small.get(), ref_opt ? theme::kText : theme::kTextMuted);
    ctx.button(D2D1::RectF(ref_box.right + 4.0f, y, x1 - 26.0f, y + 26.0f), "Set", HitId::BtnBrowseRef);
    ctx.button(D2D1::RectF(x1 - 22.0f, y, x1, y + 26.0f), "x", HitId::BtnClearRef);
    y += 32.0f;
  }

  const auto& files = (state.active_tab == ActiveTab::Check) ? state.check_encode_paths
                    : (state.active_tab == ActiveTab::Band)  ? state.band_input_paths
                                                             : state.lines_input_paths;
  const float list_h = 92.0f;
  const D2D1_RECT_F list_r = D2D1::RectF(x0, y, x1, y + list_h);
  ctx.fill_rrect(list_r, 4.0f, theme::kViewportBg);
  ctx.stroke_rrect(list_r, 4.0f, theme::kBorder);
  if (files.empty()) {
    ctx.text(list_r, "Drop .avs / .mkv / .y4m files here", ctx.fonts->ui_small.get(),
             theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
  } else {
    const int max_vis = 4;
    for (int i = 0; i < static_cast<int>(files.size()) && i < max_vis; ++i) {
      const D2D1_RECT_F rr = D2D1::RectF(list_r.left + 2.0f, list_r.top + 2.0f + i * 22.0f,
                                         list_r.right - 2.0f, list_r.top + 23.0f + i * 22.0f);
      if (i == state.selected_input_idx) ctx.fill_rrect(rr, 3.0f, theme::kCyanDim);
      ctx.text(D2D1::RectF(rr.left + 6.0f, rr.top, rr.right - 6.0f, rr.bottom),
               std::format("{}. {}", i + 1, files[static_cast<size_t>(i)].filename().string()),
               ctx.fonts->mono_small.get(), theme::kText);
      ctx.register_hit(HitId::InputListRow, rr, i, 0);
    }
  }
  y += list_h + 6.0f;

  const float bw3 = (w - 8.0f) / 3.0f;
  ctx.button(D2D1::RectF(x0, y, x0 + bw3, y + 26.0f), "+ Add Files", HitId::BtnAddFiles);
  ctx.button(D2D1::RectF(x0 + bw3 + 4.0f, y, x0 + 2 * bw3 + 4.0f, y + 26.0f), "Remove", HitId::BtnRemoveFile);
  ctx.button(D2D1::RectF(x0 + 2 * bw3 + 8.0f, y, x1, y + 26.0f), "Clear", HitId::BtnClearFiles);
  y += 36.0f;

  // --- 2. Scan Settings ---
  ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f), "SCAN SETTINGS", ctx.fonts->ui_bold.get(), theme::kCyan);
  y += 22.0f;

  auto row_kv_btn = [&](std::string_view k, std::string_view v, HitId hid) {
    ctx.text(D2D1::RectF(x0, y, x0 + 110.0f, y + 24.0f), k, ctx.fonts->ui_small.get(), theme::kTextDim);
    ctx.button(D2D1::RectF(x0 + 114.0f, y, x1, y + 24.0f), v, hid);
    y += 28.0f;
  };
  row_kv_btn("Compute Backend:", backend_label(state.backend), HitId::BtnBackend);
  row_kv_btn("Decoder:", decoder_label(state.decoder), HitId::BtnDecoder);
  row_kv_btn("Frame Stride:", std::format("Every {} frame(s)", state.frame_stride), HitId::BtnStride);

  if (state.active_tab == ActiveTab::Band || state.active_tab == ActiveTab::Lines) {
    const double thr_val = (state.active_tab == ActiveTab::Lines) ? state.lines_threshold_jnd : state.band_threshold_jnd;
    ctx.text(D2D1::RectF(x0, y, x0 + 110.0f, y + 24.0f), "Threshold (JND):", ctx.fonts->ui_small.get(), theme::kTextDim);
    ctx.button(D2D1::RectF(x0 + 114.0f, y, x0 + 144.0f, y + 24.0f), "-", HitId::BtnThresholdMinus);
    const D2D1_RECT_F tv = D2D1::RectF(x0 + 148.0f, y, x1 - 34.0f, y + 24.0f);
    ctx.fill_rrect(tv, 4.0f, theme::kViewportBg);
    ctx.stroke_rrect(tv, 4.0f, theme::kBorder);
    ctx.text(tv, std::format("{:.2f} JND", thr_val), ctx.fonts->mono.get(), theme::kText,
             DWRITE_TEXT_ALIGNMENT_CENTER);
    ctx.button(D2D1::RectF(x1 - 30.0f, y, x1, y + 24.0f), "+", HitId::BtnThresholdPlus);
    y += 28.0f;
  }
  if (state.active_tab == ActiveTab::Lines) {
    row_kv_btn("Active Borders:", state.lines_auto_crop ? "Auto-detect bars" : "Outer frame", HitId::BtnAutoCrop);
  }

  // Manual Crop inline input
  ctx.text(D2D1::RectF(x0, y, x0 + 110.0f, y + 24.0f), "Crop (x:y:w:h):", ctx.fonts->ui_small.get(), theme::kTextDim);
  const D2D1_RECT_F crp = D2D1::RectF(x0 + 114.0f, y, x1, y + 24.0f);
  const bool crop_ed = (state.active_edit == EditField::CropText);
  ctx.fill_rrect(crp, 4.0f, theme::kViewportBg);
  ctx.stroke_rrect(crp, 4.0f, crop_ed ? theme::kCyan : theme::kBorder, crop_ed ? 1.5f : 1.0f);
  ctx.text(D2D1::RectF(crp.left + 8.0f, crp.top, crp.right - 6.0f, crp.bottom),
           state.manual_crop_text.empty() ? (crop_ed ? "|" : "Auto-detect") : (state.manual_crop_text + (crop_ed ? "|" : "")),
           ctx.fonts->mono_small.get(), state.manual_crop_text.empty() ? theme::kTextMuted : theme::kText);
  ctx.register_hit(HitId::EditCrop, crp);
  y += 34.0f;

  // --- 3. Pre-Check ConditionalReader Category ID Mapping (Band tab) ---
  if (state.active_tab == ActiveTab::Band) {
    ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f), "CONDITIONALREADER ID MAPPING", ctx.fonts->ui_bold.get(), theme::kAmber);
    y += 20.0f;

    ctx.text(D2D1::RectF(x0, y, x0 + 52.0f, y + 24.0f), "Var:", ctx.fonts->ui_small.get(), theme::kTextDim);
    const D2D1_RECT_F vb = D2D1::RectF(x0 + 36.0f, y, x0 + 124.0f, y + 24.0f);
    const bool var_ed = (state.active_edit == EditField::CrVarName);
    ctx.fill_rrect(vb, 4.0f, theme::kViewportBg);
    ctx.stroke_rrect(vb, 4.0f, var_ed ? theme::kCyan : theme::kBorder, var_ed ? 1.5f : 1.0f);
    ctx.text(D2D1::RectF(vb.left + 6.0f, vb.top, vb.right - 4.0f, vb.bottom),
             state.cr_config.variable_name + (var_ed ? "|" : ""), ctx.fonts->mono_small.get(), theme::kText);
    ctx.register_hit(HitId::EditCrVar, vb);

    ctx.button(D2D1::RectF(x0 + 130.0f, y, x1, y + 24.0f),
               state.cr_config.use_int_mode ? "Type int (Select)" : "Type Bool (Filter)",
               HitId::BtnCrMode, 0, 0, state.cr_config.use_int_mode, theme::kAmber);
    y += 28.0f;

    for (size_t k = 0; k < static_cast<size_t>(metrics::BandingCategory::Count); ++k) {
      const auto cat = static_cast<metrics::BandingCategory>(k);
      const int id_val = state.cr_config.category_ids[k];
      ctx.fill_rrect(D2D1::RectF(x0 + 2.0f, y + 7.0f, x0 + 10.0f, y + 15.0f), 4.0f, category_dot_color(cat));
      ctx.text(D2D1::RectF(x0 + 16.0f, y, x1 - 92.0f, y + 22.0f),
               short_category_label(cat), ctx.fonts->ui_small.get(), theme::kText);
      ctx.button(D2D1::RectF(x1 - 88.0f, y, x1 - 62.0f, y + 22.0f), "-", HitId::BtnCatIdMinus, static_cast<int>(k));
      const D2D1_RECT_F idb = D2D1::RectF(x1 - 58.0f, y, x1 - 30.0f, y + 22.0f);
      ctx.fill_rrect(idb, 3.0f, theme::kViewportBg);
      ctx.stroke_rrect(idb, 3.0f, id_val > 0 ? theme::kAmber : theme::kBorder);
      ctx.text(idb, std::to_string(id_val), ctx.fonts->mono_small.get(),
               id_val > 0 ? theme::kAmber : theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
      ctx.button(D2D1::RectF(x1 - 26.0f, y, x1, y + 22.0f), "+", HitId::BtnCatIdPlus, static_cast<int>(k));
      y += 25.0f;
    }
    ctx.text(D2D1::RectF(x0, y, x1, y + 15.0f),
             "0 = skip (Default 0) | 1,2,3... = ConditionalSelect slot",
             ctx.fonts->ui_small.get(), theme::kTextMuted);
  } else if (state.active_tab == ActiveTab::Lines) {
    ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f), "AVISYNTH+ EDGE FIXER & SLOTS", ctx.fonts->ui_bold.get(), theme::kAmber);
    y += 22.0f;
    row_kv_btn("Repair Preset:", grading::edge_repair_preset_name(state.lines_cr_config.preset), HitId::BtnRepairPreset);

    ctx.text(D2D1::RectF(x0, y, x0 + 36.0f, y + 24.0f), "Var:", ctx.fonts->ui_small.get(), theme::kTextDim);
    const D2D1_RECT_F vb = D2D1::RectF(x0 + 36.0f, y, x0 + 124.0f, y + 24.0f);
    const bool var_ed = (state.active_edit == EditField::CrVarName);
    ctx.fill_rrect(vb, 4.0f, theme::kViewportBg);
    ctx.stroke_rrect(vb, 4.0f, var_ed ? theme::kCyan : theme::kBorder, var_ed ? 1.5f : 1.0f);
    ctx.text(D2D1::RectF(vb.left + 6.0f, vb.top, vb.right - 4.0f, vb.bottom),
             state.lines_cr_config.variable_name + (var_ed ? "|" : ""), ctx.fonts->mono_small.get(), theme::kText);
    ctx.register_hit(HitId::EditCrVar, vb);

    ctx.button(D2D1::RectF(x0 + 130.0f, y, x1, y + 24.0f),
               state.lines_cr_config.use_int_mode ? "Type int (Select)" : "Type Bool (Filter)",
               HitId::BtnCrMode, 0, 0, state.lines_cr_config.use_int_mode, theme::kAmber);
    y += 30.0f;

    if (state.lines_result.has_value() && !state.lines_result->reports.empty()) {
      const size_t ri = static_cast<size_t>(std::clamp(state.selected_report_idx, 0, static_cast<int>(state.lines_result->reports.size()) - 1));
      const auto& rep = state.lines_result->reports[ri];
      if (rep.repair_slots.empty()) {
        ctx.text(D2D1::RectF(x0, y, x1, y + 20.0f), "All borders clean (0 repair slots needed).",
                 ctx.fonts->ui_small.get(), theme::kEmerald);
      } else {
        const size_t max_s = std::min<size_t>(4, rep.repair_slots.size());
        for (size_t s = 0; s < max_s; ++s) {
          const auto& sp = rep.repair_slots[s];
          const D2D1_RECT_F sr = D2D1::RectF(x0, y, x1, y + 20.0f);
          ctx.fill_rrect(sr, 3.0f, theme::kViewportBg);
          ctx.stroke_rrect(sr, 3.0f, theme::kBorder);
          ctx.text(D2D1::RectF(sr.left + 5.0f, sr.top, sr.right - 5.0f, sr.bottom),
                   std::format("Slot {}: L{} T{} R{} B{} ({}f) {}",
                               sp.slot_id, sp.depth[0], sp.depth[1], sp.depth[2], sp.depth[3],
                               sp.frame_count, sp.format_avs_filter_expr(state.lines_cr_config.preset)),
                   ctx.fonts->mono_small.get(), theme::kAmber);
          y += 22.0f;
        }
      }
    } else {
      ctx.text(D2D1::RectF(x0, y, x1, y + 18.0f), "Press '5' for magnified 4-Edge Strips view.",
               ctx.fonts->ui_small.get(), theme::kTextMuted);
    }
  }

  // --- 4. Run / Cancel Action Footer (pinned to rail bottom) ---
  const float foot_top = rail.bottom - 72.0f;
  const D2D1_RECT_F run_r = D2D1::RectF(x0, foot_top, x1, foot_top + 36.0f);
  const bool hov_run = pt_in_rect(run_r, ctx.hover_x, ctx.hover_y);
  const D2D1_COLOR_F run_fill = state.is_running ? theme::kRose : (hov_run ? theme::kCyan : theme::kCyanDim);
  ctx.fill_rrect(run_r, 5.0f, run_fill);
  ctx.stroke_rrect(run_r, 5.0f, state.is_running ? theme::kRose : theme::kCyan, 1.4f);
  const std::string run_lbl = state.is_running
                                  ? "CANCEL SCAN"
                                  : (state.active_tab == ActiveTab::Check ? "RUN TRANSPARENCY CHECK"
                                   : state.active_tab == ActiveTab::Band  ? "RUN BANDING CHECK"
                                                                          : "RUN DIRTY-LINES CHECK");
  ctx.text(run_r, run_lbl, ctx.fonts->ui_bold.get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
  ctx.register_hit(HitId::BtnRunOrCancel, run_r);

  // Progress bar
  const D2D1_RECT_F pb = D2D1::RectF(x0, foot_top + 44.0f, x1, foot_top + 62.0f);
  ctx.fill_rrect(pb, 4.0f, theme::kViewportBg);
  ctx.stroke_rrect(pb, 4.0f, theme::kBorder);
  const float frac = (state.progress_total > 0)
                         ? std::clamp(static_cast<float>(state.progress_done) / static_cast<float>(state.progress_total), 0.0f, 1.0f)
                         : 0.0f;
  if (frac > 0.0f) {
    ctx.fill_rrect(D2D1::RectF(pb.left + 1.0f, pb.top + 1.0f, pb.left + 1.0f + (pb.right - pb.left - 2.0f) * frac, pb.bottom - 1.0f),
                   3.0f, theme::kCyanDim);
  }
  const std::string ptxt = state.is_running
                               ? std::format("{}/{} ({:.0f}%) | {:.1f} fps",
                                             state.progress_done, state.progress_total, frac * 100.0f, state.progress_fps)
                               : "Idle";
  ctx.text(pb, ptxt, ctx.fonts->mono_small.get(), theme::kTextDim, DWRITE_TEXT_ALIGNMENT_CENTER);
}

}  // namespace fidelis::gui
