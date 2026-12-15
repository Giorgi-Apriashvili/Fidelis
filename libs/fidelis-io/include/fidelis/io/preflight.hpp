#pragma once

#include "fidelis/core/types.hpp"
#include "fidelis/io/video_source.hpp"

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace fidelis::io {

struct AlignmentResult {
  core::CropRect source_crop{};
  core::CropRect encode_crop{};
  int encode_frame_offset = 0;
  int comparable_frames = 0;
  std::vector<std::string> warnings;
};

[[nodiscard]] std::expected<AlignmentResult, std::string> run_preflight_alignment(
    IVideoSource& source, IVideoSource& encode,
    std::optional<core::CropRect> manual_source_crop = std::nullopt);

}  // namespace fidelis::io
