#pragma once

#include <compare>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fidelis::core::update {

inline constexpr int exit_update_failed = 5;

inline constexpr std::string_view default_api_url =
    "https://api.github.com/repos/Giorgi-Apriashvili/Fidelis/releases/latest";
inline constexpr std::string_view repository_page =
    "https://github.com/Giorgi-Apriashvili/Fidelis";
inline constexpr std::string_view releases_page =
    "https://github.com/Giorgi-Apriashvili/Fidelis/releases";

// Registry key written by installer/fidelis.iss.in (matches AppId GUID).
inline constexpr std::string_view installer_uninstall_key =
    "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
    "{8F4C2E91-7A3D-4B6E-9C15-3E8A4D2F6B90}_is1";

inline constexpr std::string_view sums_asset_name = "SHA256SUMS.txt";

struct Version {
  int major = 0;
  int minor = 0;
  int patch = 0;
  auto operator<=>(const Version&) const = default;
};

// Parses "X.Y.Z" or "vX.Y.Z" / "VX.Y.Z"; rejects pre-release suffixes or malformed input.
[[nodiscard]] std::optional<Version> parse_version(std::string_view text);
[[nodiscard]] std::string to_string(const Version& v);

struct Asset {
  std::string name;
  std::string url;  // browser_download_url
  std::string api;  // GitHub API asset URL (only kept when matching metadata origin)
  uint64_t size_bytes = 0;
};

struct Release {
  std::string tag;
  Version version;
  std::vector<Asset> assets;
  std::string page;  // html_url when on github.com
};

[[nodiscard]] std::expected<Release, std::string> parse_release(
    std::string_view json_text, std::string_view api = default_api_url);
[[nodiscard]] bool is_release_page(std::string_view url);
[[nodiscard]] bool is_api_asset_url(std::string_view url, std::string_view api);
[[nodiscard]] const Asset* find_asset(const Release& release, std::string_view name);

enum class InstallMode : uint8_t {
  installer,  // Installed by Inno Setup: upgrade by running the new setup exe silently
  portable    // Zip or local build: verify and swap fidelis.exe in place
};

// fidelis-<v>-windows-x64-setup.exe or fidelis-<v>-windows-x64.zip
[[nodiscard]] std::string asset_name(const Version& v, InstallMode mode);

// Looks up 64-hex lowercase SHA-256 for file_name in sha256sum text ("<hex>  <name>" or "<hex> *<name>").
[[nodiscard]] std::optional<std::string> find_sha256(std::string_view sums_text,
                                                     std::string_view file_name);

// Case-insensitive Windows directory comparison normalizing '/' vs '\' and trailing slashes.
[[nodiscard]] bool same_dir(std::string_view a, std::string_view b);
[[nodiscard]] std::string folder_key(std::string_view dir);

// Cryptographic SHA-256 via Windows CNG (bcrypt.lib), lowercase 64-hex.
[[nodiscard]] std::expected<std::string, std::string> sha256_bytes(std::string_view data);
[[nodiscard]] std::expected<std::string, std::string> sha256_file(const std::filesystem::path& path);

// Deletes leftover fidelis.exe.old replaced by a previous update (never touches other .old files).
void remove_replaced_programs(const std::filesystem::path& dir);
void clean_up_at_start();
[[nodiscard]] std::filesystem::path self_exe_path();

// FIDELIS_UPDATE_API override (supports file:/// for offline E2E tests), else default_api_url.
[[nodiscard]] std::string api_url();
[[nodiscard]] std::string fresh_url(std::string_view url, int64_t stamp, int n);

struct Check {
  Version current;
  Release release;
  InstallMode mode = InstallMode::portable;
  [[nodiscard]] bool available() const noexcept { return release.version > current; }
};

[[nodiscard]] std::expected<Check, std::string> check();

struct VerifiedPayload {
  std::filesystem::path temp_dir;
  std::filesystem::path payload_path;
  std::string sha256_hex;
  Release release;
  InstallMode mode = InstallMode::portable;
};

using DownloadProgressFn = std::function<void(uint64_t downloaded_bytes, uint64_t total_bytes)>;

// Downloads SHA256SUMS.txt and the matching release asset into a staging directory and verifies
// its Windows CNG SHA-256 digest before returning. Removes temp files on any error or mismatch.
[[nodiscard]] std::expected<VerifiedPayload, std::string> download_and_verify(
    const Check& chk,
    const DownloadProgressFn& on_progress = {},
    bool console_progress = false,
    bool already_locked = false);

// Builds the PowerShell helper that waits for the caller PID to exit, applies the verified
// installer or portable archive update, cleans up staging files, and relaunches the GUI.
[[nodiscard]] std::string build_gui_update_script();

// Spawns a detached windowless helper running build_gui_update_script() so the GUI can exit,
// install cleanly without locked files, and reopen automatically.
[[nodiscard]] std::expected<void, std::string> launch_verified_gui_update(
    const VerifiedPayload& verified,
    uint32_t pid_to_wait,
    const std::filesystem::path& relaunch_exe);

// Executes `fidelis update [--check]`, printing progress and returning exit code (0 or 5).
[[nodiscard]] int run(bool check_only);

}  // namespace fidelis::core::update
