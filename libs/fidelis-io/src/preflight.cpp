#include "fidelis/io/preflight.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace fidelis::io {

namespace {

inline double norm_luma_sample(const core::PlanarFrame& f, int x, int y) noexcept {
  const uint8_t* row = f.data(0) + static_cast<size_t>(y) * f.stride(0);
  if (f.sample_type() == core::SampleType::UInt8) return row[x] / 255.0;
  if (f.sample_type() == core::SampleType::UInt16) {
    const double maxv = static_cast<double>((1u << f.bit_depth()) - 1u);
    return reinterpret_cast<const uint16_t*>(row)[x] / maxv;
  }
  return std::clamp(static_cast<double>(reinterpret_cast<const float*>(row)[x]), 0.0, 1.0);
}

double luma_mad(const core::PlanarFrame& src, int ox, int oy, const core::PlanarFrame& enc) {
  const int w = enc.width();
  const int h = enc.height();
  const int step = std::max(1, std::min(w, h) / 64);
  double sum = 0.0;
  int count = 0;
  for (int y = 0; y < h; y += step) {
    for (int x = 0; x < w; x += step) {
      sum += std::fabs(norm_luma_sample(src, ox + x, oy + y) - norm_luma_sample(enc, x, y));
      ++count;
    }
  }
  return count > 0 ? sum / count : 1.0;
}

void detect_active_bounds(const core::PlanarFrame& f, const core::VideoMetadata& meta,
                          int& top, int& bottom, int& left, int& right) {
  const double black_floor = (meta.range == core::ColorRange::Limited) ? (16.0 / 255.0) : 0.0;
  const double thresh = black_floor + 6.0 / 255.0;
  const int w = f.width(), h = f.height();
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; x += 2) {
      if (norm_luma_sample(f, x, y) > thresh) { top = std::min(top, y); break; }
    }
  }
  for (int y = h - 1; y >= 0; --y) {
    for (int x = 0; x < w; x += 2) {
      if (norm_luma_sample(f, x, y) > thresh) { bottom = std::max(bottom, y); break; }
    }
  }
  for (int x = 0; x < w; ++x) {
    for (int y = 0; y < h; y += 2) {
      if (norm_luma_sample(f, x, y) > thresh) { left = std::min(left, x); break; }
    }
  }
  for (int x = w - 1; x >= 0; --x) {
    for (int y = 0; y < h; y += 2) {
      if (norm_luma_sample(f, x, y) > thresh) { right = std::max(right, x); break; }
    }
  }
}

}  // namespace

std::expected<AlignmentResult, std::string> run_preflight_alignment(
    IVideoSource& source, IVideoSource& encode,
    std::optional<core::CropRect> manual_source_crop) {
  const auto& sm = source.metadata();
  const auto& em = encode.metadata();
  AlignmentResult res;
  res.encode_crop = {0, 0, em.width, em.height};
  res.source_crop = {0, 0, sm.width, sm.height};

  if (sm.fps() > 0.0 && em.fps() > 0.0 && std::fabs(sm.fps() - em.fps()) > 0.15) {
    return std::unexpected(std::format(
        "Frame rate mismatch: source is {:.3f} fps vs encode is {:.3f} fps", sm.fps(), em.fps()));
  }
  if (std::abs(sm.num_frames - em.num_frames) > 2) {
    const double s_sec = sm.num_frames / std::max(1e-3, sm.fps());
    const double e_sec = em.num_frames / std::max(1e-3, em.fps());
    return std::unexpected(std::format(
        "Clip duration mismatch: source has {} frames ({:.1f}s) vs encode has {} frames ({:.1f}s); cannot compare clips of different lengths",
        sm.num_frames, s_sec, em.num_frames, e_sec));
  }
  if (sm.num_frames != em.num_frames) {
    res.warnings.push_back(std::format(
        "Minor frame count difference: source={} vs encode={} (within +/-2 frame alignment tolerance)",
        sm.num_frames, em.num_frames));
  }
  res.comparable_frames = std::min(sm.num_frames, em.num_frames);
  if (res.comparable_frames <= 0) return std::unexpected("No comparable frames available");

  if (manual_source_crop.has_value()) {
    res.source_crop = *manual_source_crop;
    if (res.source_crop.width != em.width || res.source_crop.height != em.height) {
      return std::unexpected("Manual --crop dimensions do not match encode dimensions");
    }
  } else if (sm.width != em.width || sm.height != em.height) {
    if (sm.width < em.width || sm.height < em.height) {
      return std::unexpected(std::format(
          "Encode ({}x{}) is larger than source ({}x{}); upscaling mismatch",
          em.width, em.height, sm.width, sm.height));
    }
    // Sample up to 5 distributed frames to locate active picture box & refine against encode
    const int n_samples = source.is_random_access() ? std::min(5, res.comparable_frames) : 1;
    int top = sm.height, bottom = 0, left = sm.width, right = 0;
    core::PlanarFrame sf, ef;
    int mid_idx = (source.is_random_access() && encode.is_random_access())
                      ? (res.comparable_frames / 2)
                      : 0;
    for (int i = 0; i < n_samples; ++i) {
      int idx = (n_samples == 1) ? 0 : (i * (res.comparable_frames - 1)) / (n_samples - 1);
      if (auto r = source.read_frame(idx, sf); !r.has_value()) return std::unexpected(r.error());
      detect_active_bounds(sf, sm, top, bottom, left, right);
    }
    if (auto r = source.read_frame(mid_idx, sf); !r.has_value()) return std::unexpected(r.error());
    if (auto r = encode.read_frame(mid_idx, ef); !r.has_value()) return std::unexpected(r.error());

    const int max_x = sm.width - em.width;
    const int max_y = sm.height - em.height;
    const int align_x = sm.subsampling_x() ? 2 : 1;
    const int align_y = sm.subsampling_y() ? 2 : 1;
    auto snap = [](int v, int a, int hi) { return std::clamp((v / a) * a, 0, hi); };

    std::vector<std::pair<int, int>> cands;
    cands.push_back({snap(max_x / 2, align_x, max_x), snap(max_y / 2, align_y, max_y)});
    if (top <= bottom && left <= right) {
      const int bx = snap(left, align_x, max_x);
      const int by = snap(top, align_y, max_y);
      for (int dy = -8; dy <= 8; dy += align_y) {
        for (int dx = -8; dx <= 8; dx += align_x) {
          cands.push_back({snap(bx + dx, align_x, max_x), snap(by + dy, align_y, max_y)});
        }
      }
    }
    // Also scan coarse grid for asymmetric crops
    for (int cy = 0; cy <= max_y; cy += std::max(align_y, max_y / 16)) {
      for (int cx = 0; cx <= max_x; cx += std::max(align_x, max_x / 16)) {
        cands.push_back({snap(cx, align_x, max_x), snap(cy, align_y, max_y)});
      }
    }

    double best_mad = std::numeric_limits<double>::max();
    int best_x = 0, best_y = 0;
    for (auto [cx, cy] : cands) {
      double m = luma_mad(sf, cx, cy, ef);
      if (m < best_mad) { best_mad = m; best_x = cx; best_y = cy; }
    }
    if (best_mad > 0.14) {
      return std::unexpected(std::format(
          "Resolution mismatch (scaling detected, not a crop): source {}x{} vs encode {}x{} (best MAD={:.3f})",
          sm.width, sm.height, em.width, em.height, best_mad));
    }
    res.source_crop = {best_x, best_y, em.width, em.height};
    res.warnings.push_back(std::format(
        "Source ({}x{}) auto-cropped to (x={}, y={}, {}x{}) to match encode geometry",
        sm.width, sm.height, best_x, best_y, em.width, em.height));
  }

  // Frame-sync offset check on random-access sources
  if (source.is_random_access() && encode.is_random_access() && res.comparable_frames >= 6) {
    const int anchor = res.comparable_frames / 2;
    core::PlanarFrame sf, ef;
    if (source.read_frame(anchor, sf).has_value()) {
      double mad0 = 1.0;
      double best_mad = 1.0;
      int best_delta = 0;
      for (int d = -2; d <= 2; ++d) {
        int ei = anchor + d;
        if (ei < 0 || ei >= em.num_frames) continue;
        if (!encode.read_frame(ei, ef).has_value()) continue;
        double m = luma_mad(sf, res.source_crop.x, res.source_crop.y, ef);
        if (d == 0) mad0 = m;
        if (m < best_mad) { best_mad = m; best_delta = d; }
      }
      if (best_delta != 0 && mad0 > 0.02 && best_mad < 0.30 * mad0) {
        res.encode_frame_offset = best_delta;
        res.warnings.push_back(std::format(
            "Detected frame sync offset of {:+d} frame(s) between source and encode (auto-aligned)",
            best_delta));
      }
    }
  }
  return res;
}

}  // namespace fidelis::io
