#include "frame_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fidelis::gui {

namespace {

inline uint8_t linear_to_srgb_u8(float c) noexcept {
  c = std::clamp(c, 0.0f, 1.0f);
  const float s = (c <= 0.0031308f) ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
  return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0L, 255L));
}

inline void linear_rgb_to_bgra(const color::Image3F& rgb, std::vector<uint8_t>& out_bgra) {
  const int w = rgb.width(), h = rgb.height();
  out_bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
  for (int y = 0; y < h; ++y) {
    const float* rr = rgb.row(0, y);
    const float* gg = rgb.row(1, y);
    const float* bb = rgb.row(2, y);
    uint8_t* dst = out_bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
    for (int x = 0; x < w; ++x) {
      dst[x * 4 + 0] = linear_to_srgb_u8(bb[x]);
      dst[x * 4 + 1] = linear_to_srgb_u8(gg[x]);
      dst[x * 4 + 2] = linear_to_srgb_u8(rr[x]);
      dst[x * 4 + 3] = 255;
    }
  }
}

inline float read_plane_sample_norm(const core::PlanarFrame& f, int p, int x, int y, int& out_raw) noexcept {
  const int pw = f.plane_width(p), ph = f.plane_height(p);
  x = std::clamp(x, 0, std::max(0, pw - 1));
  y = std::clamp(y, 0, std::max(0, ph - 1));
  const uint8_t* row = f.data(p) + static_cast<size_t>(y) * f.stride(p);
  if (f.sample_type() == core::SampleType::UInt8) {
    out_raw = row[x];
    return static_cast<float>(out_raw) / 255.0f;
  }
  if (f.sample_type() == core::SampleType::UInt16) {
    const uint16_t v = reinterpret_cast<const uint16_t*>(row)[x];
    out_raw = static_cast<int>(v);
    const float denom = static_cast<float>((1 << std::clamp(f.bit_depth(), 8, 16)) - 1);
    return static_cast<float>(v) / denom;
  }
  const float fv = reinterpret_cast<const float*>(row)[x];
  out_raw = static_cast<int>(std::lround(fv * 255.0f));
  return fv;
}

inline void render_histogram_luma(const core::PlanarFrame& f, const core::VideoMetadata& meta,
                                  std::vector<uint8_t>& out_bgra) {
  const int w = f.width(), h = f.height();
  out_bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
  const bool is_rgb = (f.format() == core::PixelFormat::PlanarRGB);
  const float bit_scale =
      (f.sample_type() == core::SampleType::UInt16)
          ? (1.0f / static_cast<float>(1 << std::max(0, f.bit_depth() - 8)))
          : 1.0f;

  color::Image3F rgb_tmp;
  if (is_rgb) color::convert_to_linear_rgb(f, meta, rgb_tmp);

  for (int y = 0; y < h; ++y) {
    uint8_t* dst = out_bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
    const uint8_t* yrow = f.data(0) + static_cast<size_t>(y) * f.stride(0);
    for (int x = 0; x < w; ++x) {
      float y8 = 0.0f;
      if (is_rgb) {
        const float l = 0.2126f * std::pow(std::clamp(rgb_tmp.row(0, y)[x], 0.0f, 1.0f), 1.0f / 2.4f) +
                        0.7152f * std::pow(std::clamp(rgb_tmp.row(1, y)[x], 0.0f, 1.0f), 1.0f / 2.4f) +
                        0.0722f * std::pow(std::clamp(rgb_tmp.row(2, y)[x], 0.0f, 1.0f), 1.0f / 2.4f);
        y8 = 16.0f + 219.0f * std::clamp(l, 0.0f, 1.0f);
      } else if (f.sample_type() == core::SampleType::UInt8) {
        y8 = static_cast<float>(yrow[x]);
      } else if (f.sample_type() == core::SampleType::UInt16) {
        y8 = static_cast<float>(reinterpret_cast<const uint16_t*>(yrow)[x]) * bit_scale;
      } else {
        y8 = std::clamp(reinterpret_cast<const float*>(yrow)[x], 0.0f, 1.0f) * 255.0f;
      }
      // AviSynth+ Histogram("luma"): 16x folded triangle wave (period = 32 8-bit luma steps).
      const float wv = std::fmod(std::max(0.0f, y8) * 16.0f, 512.0f);
      const float tri = (wv >= 256.0f) ? (511.0f - wv) : wv;
      const uint8_t g = static_cast<uint8_t>(std::clamp(std::lround(tri), 0L, 255L));
      dst[x * 4 + 0] = g;
      dst[x * 4 + 1] = g;
      dst[x * 4 + 2] = g;
      dst[x * 4 + 3] = 255;
    }
  }
}

inline void thermal_color(float jnd, uint8_t& out_r, uint8_t& out_g, uint8_t& out_b, float& out_alpha) noexcept {
  if (jnd < 0.45f) {
    out_r = out_g = out_b = 0;
    out_alpha = 0.0f;
    return;
  }
  if (jnd < 1.00f) {
    const float t = (jnd - 0.45f) / 0.55f;
    out_r = static_cast<uint8_t>(20.0f + 14.0f * t);
    out_g = static_cast<uint8_t>(145.0f + 66.0f * t);
    out_b = static_cast<uint8_t>(185.0f + 53.0f * t);
    out_alpha = 0.25f + 0.30f * t;
    return;
  }
  if (jnd < 2.20f) {
    const float t = (jnd - 1.00f) / 1.20f;
    out_r = static_cast<uint8_t>(245.0f);
    out_g = static_cast<uint8_t>(185.0f - 85.0f * t);
    out_b = static_cast<uint8_t>(35.0f - 15.0f * t);
    out_alpha = 0.55f + 0.20f * t;
    return;
  }
  const float t = std::clamp((jnd - 2.20f) / 2.20f, 0.0f, 1.0f);
  out_r = static_cast<uint8_t>(248.0f);
  out_g = static_cast<uint8_t>(70.0f - 35.0f * t);
  out_b = static_cast<uint8_t>(95.0f + 115.0f * t);
  out_alpha = 0.78f;
}

inline void compute_tile_jnd_grid(const color::Image3F& target_rgb,
                                  const color::Image3F* ref_rgb,
                                  const core::VideoMetadata& meta,
                                  float peak_nits,
                                  int& out_tx,
                                  int& out_ty,
                                  std::vector<float>& out_jnd) {
  metrics::BandingConfig cfg;
  cfg.peak_nits = peak_nits;
  cfg.fps = meta.fps();
  cfg.transfer = meta.transfer;
  metrics::BandingScratch sc;
  std::vector<metrics::BandingTileStats> tiles;
  metrics::compute_banding_tiles_cpu(target_rgb, cfg, sc, tiles, out_tx, out_ty);
  const size_t n = tiles.size();
  out_jnd.resize(n);
  for (size_t i = 0; i < n; ++i) {
    const float bl = std::max(0.0f, tiles[i].v[0]);
    const float bc = std::max(0.0f, tiles[i].v[1]);
    out_jnd[i] = std::sqrt(bl * bl + (0.85f * bc) * (0.85f * bc));
  }
  if (ref_rgb && ref_rgb->width() == target_rgb.width() && ref_rgb->height() == target_rgb.height()) {
    std::vector<metrics::BandingTileStats> rtiles;
    int rtx = 0, rty = 0;
    metrics::compute_banding_tiles_cpu(*ref_rgb, cfg, sc, rtiles, rtx, rty);
    if (rtx == out_tx && rty == out_ty) {
      for (size_t i = 0; i < n; ++i) {
        const float rbl = std::max(0.0f, rtiles[i].v[0]);
        const float rbc = std::max(0.0f, rtiles[i].v[1]);
        const float rbs = std::sqrt(rbl * rbl + (0.85f * rbc) * (0.85f * rbc));
        out_jnd[i] = std::max(0.0f, out_jnd[i] - rbs);
      }
    }
  }
}

}  // namespace

void render_frame_bgra(
    const core::PlanarFrame& target_frame,
    const core::VideoMetadata& target_meta,
    const core::PlanarFrame* ref_frame,
    const core::VideoMetadata* ref_meta,
    const FrameRenderOptions& opts,
    RenderedFrameBuffer& out) {
  if (target_frame.width() <= 0 || target_frame.height() <= 0 || target_frame.data(0) == nullptr) {
    out.width = out.height = out.tiles_x = out.tiles_y = 0;
    out.bgra.clear();
    out.tile_jnd.clear();
    return;
  }

  const int w = target_frame.width(), h = target_frame.height();
  out.width = w;
  out.height = h;

  const bool has_valid_ref = (ref_frame != nullptr && ref_frame->width() > 0 && ref_frame->data(0) != nullptr &&
                              ref_meta != nullptr && ref_frame->width() == w && ref_frame->height() == h);

  color::Image3F target_rgb, ref_rgb;
  color::convert_to_linear_rgb(target_frame, target_meta, target_rgb);
  if (has_valid_ref) color::convert_to_linear_rgb(*ref_frame, *ref_meta, ref_rgb);

  // Always update the 16x16 banding JND map for cursor readout and Heatmap mode.
  compute_tile_jnd_grid(target_rgb, has_valid_ref ? &ref_rgb : nullptr,
                        target_meta, opts.sdr_white_nits, out.tiles_x, out.tiles_y, out.tile_jnd);

  if (opts.mode == InspectorViewMode::HistogramLuma) {
    const core::PlanarFrame& src_f = (opts.ab_show_source && has_valid_ref) ? *ref_frame : target_frame;
    const core::VideoMetadata& src_m = (opts.ab_show_source && has_valid_ref) ? *ref_meta : target_meta;
    render_histogram_luma(src_f, src_m, out.bgra);
    return;
  }

  if (opts.mode == InspectorViewMode::NormalSdr ||
      opts.mode == InspectorViewMode::EdgeStrips ||
      (opts.mode == InspectorViewMode::AbCompare && !opts.ab_split_wipe)) {
    const bool pick_src = (opts.mode == InspectorViewMode::AbCompare && opts.ab_show_source && has_valid_ref);
    linear_rgb_to_bgra(pick_src ? ref_rgb : target_rgb, out.bgra);
    out.has_live_lines = false;
    if (opts.compute_lines_info || opts.mode == InspectorViewMode::EdgeStrips) {
      metrics::DirtyLinesConfig dcfg;
      dcfg.peak_nits = opts.sdr_white_nits;
      dcfg.transfer = target_meta.transfer;
      dcfg.range_threshold_jnd = opts.lines_threshold_jnd;
      dcfg.auto_crop = opts.lines_auto_crop;
      dcfg.manual_crop = opts.lines_manual_crop;
      metrics::DirtyLinesScratch dsc;
      out.live_lines_info = metrics::analyze_single_frame_dirty_lines(target_rgb, dcfg, dsc);
      out.has_live_lines = true;
    }
    return;
  }

  if (opts.mode == InspectorViewMode::AbCompare && opts.ab_split_wipe) {
    linear_rgb_to_bgra(target_rgb, out.bgra);
    if (has_valid_ref) {
      std::vector<uint8_t> src_bgra;
      linear_rgb_to_bgra(ref_rgb, src_bgra);
      const int sx = std::clamp(static_cast<int>(std::lround(opts.ab_split_x * w)), 0, w - 1);
      for (int y = 0; y < h; ++y) {
        uint8_t* dst = out.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        const uint8_t* srow = src_bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        if (sx > 0) std::memcpy(dst, srow, static_cast<size_t>(sx) * 4u);
        dst[sx * 4 + 0] = 238;
        dst[sx * 4 + 1] = 211;
        dst[sx * 4 + 2] = 34;
        dst[sx * 4 + 3] = 255;
      }
    }
    return;
  }

  // PerceptualHeatmap: dimmed grayscale frame + thermal JND / structural error overlay.
  out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
  for (int y = 0; y < h; ++y) {
    const float* rr = target_rgb.row(0, y);
    const float* gg = target_rgb.row(1, y);
    const float* bb = target_rgb.row(2, y);
    const float* sr = has_valid_ref ? ref_rgb.row(0, y) : nullptr;
    const float* sg = has_valid_ref ? ref_rgb.row(1, y) : nullptr;
    const float* sb = has_valid_ref ? ref_rgb.row(2, y) : nullptr;
    uint8_t* dst = out.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
    const int ty = std::min(y / 16, std::max(0, out.tiles_y - 1));
    for (int x = 0; x < w; ++x) {
      const float lum = 0.2126f * rr[x] + 0.7152f * gg[x] + 0.0722f * bb[x];
      const uint8_t base = static_cast<uint8_t>(linear_to_srgb_u8(lum) * 0.55f);
      const int tx = std::min(x / 16, std::max(0, out.tiles_x - 1));
      float val = (!out.tile_jnd.empty()) ? out.tile_jnd[static_cast<size_t>(ty * out.tiles_x + tx)] : 0.0f;
      if (opts.check_diff_heatmap && has_valid_ref) {
        const float d = std::fabs(rr[x] - sr[x]) + std::fabs(gg[x] - sg[x]) + std::fabs(bb[x] - sb[x]);
        val = std::max(val, d * 18.0f);
      }
      uint8_t hr = 0, hg = 0, hb = 0;
      float alpha = 0.0f;
      thermal_color(val, hr, hg, hb, alpha);
      const float inv = 1.0f - alpha;
      dst[x * 4 + 0] = static_cast<uint8_t>(std::clamp(std::lround(base * inv + hb * alpha), 0L, 255L));
      dst[x * 4 + 1] = static_cast<uint8_t>(std::clamp(std::lround(base * inv + hg * alpha), 0L, 255L));
      dst[x * 4 + 2] = static_cast<uint8_t>(std::clamp(std::lround(base * inv + hr * alpha), 0L, 255L));
      dst[x * 4 + 3] = 255;
    }
  }
}

PixelProbeInfo probe_frame_pixel(
    const core::PlanarFrame& frame,
    const core::VideoMetadata& meta,
    const RenderedFrameBuffer& rendered,
    float sdr_white_nits,
    int x,
    int y) noexcept {
  PixelProbeInfo info;
  if (frame.width() <= 0 || frame.height() <= 0 || frame.data(0) == nullptr ||
      x < 0 || y < 0 || x >= frame.width() || y >= frame.height()) return info;
  info.valid = true;
  info.x = x;
  info.y = y;
  info.bit_depth = frame.bit_depth();
  info.is_rgb = (frame.format() == core::PixelFormat::PlanarRGB);

  const float c0 = read_plane_sample_norm(frame, 0, x, y, info.raw_c0);
  if (frame.num_planes() >= 3) {
    const int sx = (frame.format() == core::PixelFormat::YUV420 || frame.format() == core::PixelFormat::YUV422) ? 1 : 0;
    const int sy = (frame.format() == core::PixelFormat::YUV420) ? 1 : 0;
    (void)read_plane_sample_norm(frame, 1, x >> sx, y >> sy, info.raw_c1);
    (void)read_plane_sample_norm(frame, 2, x >> sx, y >> sy, info.raw_c2);
  }

  float v_luma = c0;
  if (!info.is_rgb && meta.range == core::ColorRange::Limited) {
    v_luma = std::clamp((c0 * 255.0f - 16.0f) / 219.0f, 0.0f, 1.0f);
  }
  info.display_nits = 0.05f + std::max(0.0f, sdr_white_nits - 0.05f) * color::eotf_bt1886(v_luma);

  if (rendered.tiles_x > 0 && rendered.tiles_y > 0 && !rendered.tile_jnd.empty()) {
    const int tx = std::min(x / 16, rendered.tiles_x - 1);
    const int ty = std::min(y / 16, rendered.tiles_y - 1);
    info.tile_jnd = rendered.tile_jnd[static_cast<size_t>(ty * rendered.tiles_x + tx)];
  }
  if (rendered.has_live_lines) {
    const auto& cr = rendered.live_lines_info.active_crop;
    if (x >= cr.x && x < cr.x + cr.width && y >= cr.y && y < cr.y + cr.height) {
      const int dl = x - cr.x;
      const int dt = y - cr.y;
      const int dr = (cr.x + cr.width - 1) - x;
      const int db = (cr.y + cr.height - 1) - y;
      const int ds[4] = {dl, dt, dr, db};
      int best_e = 0;
      for (int e = 1; e < 4; ++e) if (ds[e] < ds[best_e]) best_e = e;
      if (ds[best_e] < 12) {
        info.edge_side = best_e;
        info.edge_depth = ds[best_e];
        info.edge_delta_jnd = (ds[best_e] < 4) ? rendered.live_lines_info.edge_row_jnd[best_e][ds[best_e]] : 0.0f;
      }
    }
  }
  return info;
}

}  // namespace fidelis::gui
