#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace fidelis::io {

// Resolves optional bundled runtime dependencies in `<exe_dir>/vendor/` strictly
// AFTER checking system installations and the user's PATH.
void set_vendor_root_override_for_test(const std::filesystem::path& vendor_dir);

[[nodiscard]] std::filesystem::path find_vendor_root();

// Loads AviSynth+ DLL: System32 -> PATH (excluding self exe dir) -> vendor/avisynth/AviSynth.dll.
// Returns HMODULE cast to void* on Windows (nullptr if unavailable).
[[nodiscard]] void* load_avisynth_dll(bool* out_used_bundled = nullptr);

// Returns `<vendor_root>/ffms2/ffms2.dll` if present, otherwise an empty path.
[[nodiscard]] std::filesystem::path find_bundled_ffms2_dll();

// Resolves an executable tool (e.g., "ffmpeg", "ffprobe"):
//   1. Searches user PATH directories first (excluding self exe dir)
//   2. Falls back to `<vendor_root>/ffmpeg/<stem>.exe`
//   3. Falls back to bare `<stem>` if neither exists
[[nodiscard]] std::string resolve_media_tool_utf8(std::string_view stem);
[[nodiscard]] std::wstring resolve_media_tool_wide(std::wstring_view stem);

}  // namespace fidelis::io
