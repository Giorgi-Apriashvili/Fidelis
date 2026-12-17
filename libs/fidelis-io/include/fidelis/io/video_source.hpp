#pragma once

#include "fidelis/core/types.hpp"

#include <expected>
#include <filesystem>
#include <memory>
#include <string>

namespace fidelis::io {

enum class DecoderBackend : uint8_t { Auto, AviSynth, Ffmpeg, Y4m };

class IVideoSource {
 public:
  virtual ~IVideoSource() = default;
  [[nodiscard]] virtual const core::VideoMetadata& metadata() const noexcept = 0;
  [[nodiscard]] virtual std::expected<void, std::string> read_frame(
      int frame_index, core::PlanarFrame& out) = 0;
  [[nodiscard]] virtual bool is_random_access() const noexcept = 0;
  [[nodiscard]] virtual std::string backend_description() const = 0;
};

[[nodiscard]] bool is_avisynth_available() noexcept;

[[nodiscard]] std::expected<std::unique_ptr<IVideoSource>, std::string> open_avs_script(
    const std::filesystem::path& path);

[[nodiscard]] std::expected<std::unique_ptr<IVideoSource>, std::string> open_container_via_avs(
    const std::filesystem::path& path);

[[nodiscard]] std::expected<std::unique_ptr<IVideoSource>, std::string> open_video_source(
    const std::filesystem::path& path, DecoderBackend backend = DecoderBackend::Auto);

[[nodiscard]] std::expected<core::VideoMetadata, std::string> probe_video_metadata_fast(
    const std::filesystem::path& path, DecoderBackend backend = DecoderBackend::Auto);

[[nodiscard]] std::expected<std::unique_ptr<IVideoSource>, std::string> open_preview_video_source(
    const std::filesystem::path& path, DecoderBackend backend = DecoderBackend::Auto);

}  // namespace fidelis::io
