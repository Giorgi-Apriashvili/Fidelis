#include "fidelis/core/update.hpp"

#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef FIDELIS_VERSION
#define FIDELIS_VERSION "1.1.0"
#endif

namespace fidelis::core::update {

namespace {

std::string_view trim_sv(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

std::string to_lower_ascii(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}

std::string path_to_utf8(const std::filesystem::path& p) { return wide_to_utf8(p.native()); }
std::filesystem::path path_from_utf8(std::string_view s) { return std::filesystem::path(utf8_to_wide(s)); }

std::wstring quote_win_arg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(arg);
  std::wstring out = L"\"";
  size_t bs = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') { ++bs; }
    else if (c == L'"') { out.append(bs * 2 + 1, L'\\'); out.push_back(L'"'); bs = 0; }
    else { out.append(bs, L'\\'); out.push_back(c); bs = 0; }
  }
  out.append(bs * 2, L'\\');
  out.push_back(L'"');
  return out;
}

struct ProcResult { int exit_code = -1; std::string out; };

std::expected<ProcResult, std::string> run_process(const std::vector<std::string>& argv,
                                                   bool capture_stdout,
                                                   bool hide_window = false,
                                                   const std::function<void()>& on_wait_tick = {}) {
  if (argv.empty()) return std::unexpected("empty command");
  std::wstring cmdline;
  for (size_t i = 0; i < argv.size(); ++i) {
    if (i) cmdline.push_back(L' ');
    cmdline += quote_win_arg(utf8_to_wide(argv[i]));
  }
  HANDLE rd = nullptr, wr = nullptr;
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  if (capture_stdout) {
    if (!CreatePipe(&rd, &wr, &sa, 0)) return std::unexpected("CreatePipe failed");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  }
  if (hide_window) {
    si.dwFlags |= STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
  }
  PROCESS_INFORMATION pi{};
  const DWORD flags = hide_window ? CREATE_NO_WINDOW : 0;
  const BOOL ok = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, capture_stdout ? TRUE : FALSE,
                                 flags, nullptr, nullptr, &si, &pi);
  if (wr) CloseHandle(wr);
  if (!ok) {
    const DWORD err = GetLastError();
    if (rd) CloseHandle(rd);
    return std::unexpected(std::format("failed to launch {} (Win32 error {})", argv[0], err));
  }
  ProcResult res;
  if (on_wait_tick) {
    while (WaitForSingleObject(pi.hProcess, 80) == WAIT_TIMEOUT) {
      on_wait_tick();
    }
    on_wait_tick();
    if (rd) {
      char buf[4096];
      DWORD got = 0;
      while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) res.out.append(buf, got);
      CloseHandle(rd);
    }
  } else {
    if (rd) {
      char buf[4096];
      DWORD got = 0;
      while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) res.out.append(buf, got);
      CloseHandle(rd);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
  }
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  res.exit_code = static_cast<int>(code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return res;
}

std::optional<std::string> installer_location() {
  const std::wstring key = utf8_to_wide(installer_uninstall_key);
  DWORD sz = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"InstallLocation", RRF_RT_REG_SZ, nullptr, nullptr, &sz) !=
          ERROR_SUCCESS || sz == 0) {
    return std::nullopt;
  }
  std::wstring val(sz / sizeof(wchar_t), L'\0');
  if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"InstallLocation", RRF_RT_REG_SZ, nullptr, val.data(), &sz) !=
      ERROR_SUCCESS) {
    return std::nullopt;
  }
  val.resize(wcsnlen(val.c_str(), val.size()));
  return wide_to_utf8(val);
}

int parse_http_status(std::string_view s) noexcept {
  s = trim_sv(s);
  const auto sp = s.find(' ');
  const auto tok = s.substr(0, sp);
  int st = 0;
  const auto [p, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), st);
  return (ec == std::errc{} && p == tok.data() + tok.size()) ? st : 0;
}

bool transient_curl(int code) noexcept {
  switch (code) {
    case 5: case 6: case 7: case 16: case 18: case 28: case 35: case 52: case 55: case 56: case 92: return true;
    default: return false;
  }
}

std::expected<void, std::string> curl_download(const Asset& asset,
                                               const std::filesystem::path& dst,
                                               bool progress,
                                               const DownloadProgressFn& on_progress = {}) {
  const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
  struct Leg { std::string url; bool api; std::vector<int> waits; };
  std::vector<Leg> legs{{asset.url, false, {0, 1, 3}}};
  if (!asset.api.empty()) legs.push_back({asset.api, true, {0, 2}});

  int attempt_n = 0;
  std::string last_err = "download failed";
  for (const auto& leg : legs) {
    for (int wait_s : leg.waits) {
      if (wait_s > 0) std::this_thread::sleep_for(std::chrono::seconds(wait_s));
      ++attempt_n;
      std::error_code ec;
      std::filesystem::remove(dst, ec);
      const std::string url = (attempt_n == 1) ? leg.url : fresh_url(leg.url, stamp, attempt_n);
      std::vector<std::string> argv{"curl", "-L", progress ? "--progress-bar" : "-sS",
                                    "--connect-timeout", "30", "--speed-limit", "1024", "--speed-time", "60",
                                    "-w", "%{http_code}", "-o", path_to_utf8(dst)};
      if (leg.api) { argv.emplace_back("-H"); argv.emplace_back("Accept: application/octet-stream"); }
      argv.push_back(url);
      if (progress) std::cout << std::flush;
      std::function<void()> tick;
      if (on_progress) {
        tick = [&]() {
          std::error_code sz_ec;
          const uint64_t cur = std::filesystem::exists(dst, sz_ec) ? std::filesystem::file_size(dst, sz_ec) : 0;
          if (!sz_ec) on_progress(cur, asset.size_bytes);
        };
      }
      auto ran = run_process(argv, true, !progress, tick);
      if (!ran) return std::unexpected(ran.error() + " (curl ships with Windows 10 1803+)");
      const int status = parse_http_status(ran->out);
      if (ran->exit_code == 0 && (status == 0 || (status >= 200 && status < 300))) return {};
      last_err = (ran->exit_code != 0) ? std::format("curl failed (exit {})", ran->exit_code)
                                       : std::format("server answered HTTP {}", status);
      const bool retryable = (ran->exit_code != 0) ? transient_curl(ran->exit_code)
                                                   : (status >= 500 || status == 408 || status == 429);
      if (!retryable) break;
    }
  }
  std::error_code ec;
  std::filesystem::remove(dst, ec);
  return std::unexpected(std::format("could not download {}: {}", asset.name, last_err));
}

#endif

}  // namespace

std::filesystem::path self_exe_path() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size()) return {};
  buf.resize(n);
  return std::filesystem::path(buf);
#else
  return {};
#endif
}

void remove_replaced_programs(const std::filesystem::path& dir) {
  std::error_code ec;
  for (const char* name : {"fidelis.exe.old", "fidelis-gui.exe.old"}) {
    const auto old = dir / name;
    if (std::filesystem::is_regular_file(old, ec)) std::filesystem::remove(old, ec);
  }
}

void clean_up_at_start() {
  const auto exe = self_exe_path();
  if (!exe.empty()) remove_replaced_programs(exe.parent_path());
}

std::string api_url() {
  if (const char* env = std::getenv("FIDELIS_UPDATE_API"); env && env[0] != '\0') return std::string(env);
  return std::string(default_api_url);
}

std::expected<Check, std::string> check() {
#ifndef _WIN32
  return std::unexpected("updates are only available on Windows");
#else
  const std::string api = api_url();
  constexpr std::string_view kMark = "\nfidelis-status:";
  const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
  std::string body;
  std::string last_err = "could not read latest release";
  bool ok = false;
  const int waits[3] = {0, 2, 4};
  for (int i = 0; i < 3; ++i) {
    if (waits[i] > 0) std::this_thread::sleep_for(std::chrono::seconds(waits[i]));
    const std::string url = (i == 0) ? api : fresh_url(api, stamp, i + 1);
    auto ran = run_process({"curl", "-sSL", "--connect-timeout", "15", "--max-time", "60",
                            "-H", "Accept: application/vnd.github+json",
                            "-w", "\nfidelis-status:%{http_code}", url}, true, true);
    if (!ran) return std::unexpected(ran.error() + " (curl ships with Windows 10 1803+)");
    const size_t at = ran->out.rfind(kMark);
    body = (at == std::string::npos) ? ran->out : ran->out.substr(0, at);
    const int status = (at == std::string::npos) ? 0 : parse_http_status(std::string_view(ran->out).substr(at + kMark.size()));
    if (ran->exit_code == 0 && (status == 0 || (status >= 200 && status < 300))) { ok = true; break; }
    if ((status == 403 || status == 429) && to_lower_ascii(body).find("rate limit") != std::string::npos) {
      return std::unexpected("GitHub API hourly rate limit reached; try again later");
    }
    if (status == 404) {
      if (auto parsed_err = parse_release(body, api); !parsed_err) return std::unexpected(parsed_err.error());
      return std::unexpected(std::format("no published release found yet at {}", releases_page));
    }
    last_err = (ran->exit_code != 0) ? std::format("curl failed (exit {})", ran->exit_code)
                                     : std::format("GitHub answered HTTP {}", status);
    const bool retryable = (ran->exit_code != 0) ? transient_curl(ran->exit_code)
                                                 : (status >= 500 || status == 408 || status == 429);
    if (!retryable) break;
  }
  if (!ok) return std::unexpected(std::format("could not read latest release: {} (get Fidelis from {})", last_err, releases_page));

  auto rel = parse_release(body, api);
  if (!rel) return std::unexpected(rel.error());
  const auto exe = self_exe_path();
  if (exe.empty()) return std::unexpected("cannot determine running executable path");
  const auto loc = installer_location();
  const bool by_inst = loc.has_value() && same_dir(*loc + "\\bin", path_to_utf8(exe.parent_path()));
  return Check{parse_version(FIDELIS_VERSION).value_or(Version{}), std::move(*rel),
               by_inst ? InstallMode::installer : InstallMode::portable};
#endif
}

std::expected<VerifiedPayload, std::string> download_and_verify(
    const Check& chk,
    const DownloadProgressFn& on_progress,
    bool console_progress,
    bool already_locked) {
#ifndef _WIN32
  (void)chk; (void)on_progress; (void)console_progress; (void)already_locked;
  return std::unexpected("updates are only available on Windows");
#else
  const auto exe = self_exe_path();
  if (exe.empty()) return std::unexpected("cannot determine running executable path");

  HANDLE mtx = nullptr;
  struct MtxGuard { HANDLE& h; ~MtxGuard() { if (h) CloseHandle(h); } } mtx_guard{mtx};
  if (!already_locked) {
    const std::wstring mname = L"Local\\fidelis.update." + utf8_to_wide(folder_key(path_to_utf8(exe.parent_path())));
    mtx = CreateMutexW(nullptr, FALSE, mname.c_str());
    if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
      return std::unexpected("another Fidelis update is already running for this installation");
    }
  }

  const auto& rel = chk.release;
  const std::string name = asset_name(rel.version, chk.mode);
  const Asset* asset = find_asset(rel, name);
  const Asset* sums = find_asset(rel, sums_asset_name);
  if (!asset) return std::unexpected(std::format("release {} has no {}", rel.tag, name));
  if (!sums) {
    return std::unexpected(std::format("release {} has no {}; refusing to install an unverified download",
                                       rel.tag, sums_asset_name));
  }

  std::error_code ec;
  const auto tmp = std::filesystem::temp_directory_path(ec) /
                   std::format("fidelis-update-{}", folder_key(path_to_utf8(exe.parent_path())).substr(0, 16));
  std::filesystem::remove_all(tmp, ec);
  std::filesystem::create_directories(tmp, ec);
  if (ec) return std::unexpected("cannot create temp directory: " + ec.message());
  bool keep_tmp = false;
  struct TmpCleanup {
    std::filesystem::path d;
    bool& keep;
    ~TmpCleanup() { if (!keep) { std::error_code e; std::filesystem::remove_all(d, e); } }
  } cleanup{tmp, keep_tmp};

  if (console_progress) {
    std::cout << std::format("downloading {} ({} install)\n", name,
                             chk.mode == InstallMode::installer ? "installer" : "portable") << std::flush;
  }
  const auto sums_file = tmp / std::string(sums_asset_name);
  const auto payload = tmp / path_from_utf8(name);
  if (auto r = curl_download(*sums, sums_file, false); !r) return std::unexpected(r.error());
  if (auto r = curl_download(*asset, payload, console_progress, on_progress); !r) return std::unexpected(r.error());

  std::ifstream sfs(sums_file, std::ios::binary);
  const std::string sums_txt((std::istreambuf_iterator<char>(sfs)), std::istreambuf_iterator<char>());
  const auto expected = find_sha256(sums_txt, name);
  if (!expected) return std::unexpected(std::format("{} has no entry for {}", sums_asset_name, name));
  auto actual = sha256_file(payload);
  if (!actual) return std::unexpected(actual.error());
  if (*actual != *expected) {
    return std::unexpected(std::format("checksum mismatch for {}: expected {}, got {}; nothing was changed",
                                       name, *expected, *actual));
  }
  if (console_progress) {
    std::cout << std::format("verified SHA-256 {}\n", *actual) << std::flush;
  }

  keep_tmp = true;
  return VerifiedPayload{tmp, payload, *actual, rel, chk.mode};
#endif
}

std::string build_gui_update_script() {
  return
      "param(\n"
      "  [string]$Mode,\n"
      "  [int]$PidToWait,\n"
      "  [string]$PayloadPath,\n"
      "  [string]$StageDir,\n"
      "  [string]$DestDir,\n"
      "  [string]$RelaunchExe\n"
      ")\n"
      "$ErrorActionPreference = 'Stop'\n"
      "if ($PidToWait -gt 0) {\n"
      "  try { Wait-Process -Id $PidToWait -Timeout 30 -ErrorAction SilentlyContinue } catch {}\n"
      "}\n"
      "Start-Sleep -Milliseconds 300\n"
      "$ok = $false\n"
      "if ($Mode -eq 'installer') {\n"
      "  $logPath = Join-Path ([System.IO.Path]::GetTempPath()) 'fidelis-gui-setup.log'\n"
      "  for ($attempt = 0; $attempt -lt 5 -and -not $ok; $attempt++) {\n"
      "    $p = Start-Process -FilePath $PayloadPath -ArgumentList @(\n"
      "      '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',\n"
      "      '/CLOSEAPPLICATIONS', '/NORESTARTAPPLICATIONS',\n"
      "      \"/LOG=$logPath\"\n"
      "    ) -Wait -PassThru\n"
      "    if ($p -and $p.ExitCode -eq 0) {\n"
      "      $ok = $true\n"
      "      Remove-Item -LiteralPath $logPath -Force -ErrorAction SilentlyContinue\n"
      "    } else {\n"
      "      Start-Sleep -Milliseconds 500\n"
      "    }\n"
      "  }\n"
      "} else {\n"
      "  Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
      "  $destRoot = [System.IO.Path]::GetFullPath($DestDir)\n"
      "  if (-not $destRoot.EndsWith([System.IO.Path]::DirectorySeparatorChar)) {\n"
      "    $destRoot += [System.IO.Path]::DirectorySeparatorChar\n"
      "  }\n"
      "  for ($attempt = 0; $attempt -lt 10 -and -not $ok; $attempt++) {\n"
      "    try {\n"
      "      foreach ($exeName in @('fidelis.exe', 'fidelis-gui.exe')) {\n"
      "        $cur = Join-Path $destRoot $exeName\n"
      "        $old = \"$cur.old\"\n"
      "        if (Test-Path -LiteralPath $cur) {\n"
      "          Remove-Item -LiteralPath $old -Force -ErrorAction SilentlyContinue\n"
      "          Move-Item -LiteralPath $cur -Destination $old -Force\n"
      "        }\n"
      "      }\n"
      "      $zip = [System.IO.Compression.ZipFile]::OpenRead($PayloadPath)\n"
      "      try {\n"
      "        foreach ($entry in $zip.Entries) {\n"
      "          if ([string]::IsNullOrEmpty($entry.Name)) { continue }\n"
      "          $target = [System.IO.Path]::GetFullPath((Join-Path $destRoot $entry.FullName))\n"
      "          if (-not $target.StartsWith($destRoot, [System.StringComparison]::OrdinalIgnoreCase)) { continue }\n"
      "          $parent = Split-Path -Parent $target\n"
      "          if ($parent -and -not (Test-Path -LiteralPath $parent)) {\n"
      "            New-Item -ItemType Directory -Force -Path $parent | Out-Null\n"
      "          }\n"
      "          [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)\n"
      "        }\n"
      "      } finally {\n"
      "        $zip.Dispose()\n"
      "      }\n"
      "      $ok = $true\n"
      "    } catch {\n"
      "      foreach ($exeName in @('fidelis.exe', 'fidelis-gui.exe')) {\n"
      "        $cur = Join-Path $destRoot $exeName\n"
      "        $old = \"$cur.old\"\n"
      "        if ((-not (Test-Path -LiteralPath $cur)) -and (Test-Path -LiteralPath $old)) {\n"
      "          Move-Item -LiteralPath $old -Destination $cur -Force -ErrorAction SilentlyContinue\n"
      "        }\n"
      "      }\n"
      "      Start-Sleep -Milliseconds 400\n"
      "    }\n"
      "  }\n"
      "}\n"
      "if ($StageDir -and (Test-Path -LiteralPath $StageDir)) {\n"
      "  Remove-Item -LiteralPath $PayloadPath -Force -ErrorAction SilentlyContinue\n"
      "  Remove-Item -LiteralPath $StageDir -Recurse -Force -ErrorAction SilentlyContinue\n"
      "}\n"
      "if ($RelaunchExe -and (Test-Path -LiteralPath $RelaunchExe)) {\n"
      "  Start-Process -FilePath $RelaunchExe -WorkingDirectory $DestDir\n"
      "}\n";
}

std::expected<void, std::string> launch_verified_gui_update(
    const VerifiedPayload& verified,
    uint32_t pid_to_wait,
    const std::filesystem::path& relaunch_exe) {
#ifndef _WIN32
  (void)verified; (void)pid_to_wait; (void)relaunch_exe;
  return std::unexpected("GUI update launch requires Windows");
#else
  if (relaunch_exe.empty()) return std::unexpected("cannot determine GUI executable path for relaunch");
  const auto ps_script = verified.temp_dir / "apply_gui_update.ps1";
  {
    std::ofstream ps(ps_script, std::ios::binary | std::ios::trunc);
    if (!ps) return std::unexpected("cannot write GUI update helper script");
    ps << build_gui_update_script();
  }
  const std::vector<std::wstring> args = {
      L"powershell.exe", L"-NoProfile", L"-WindowStyle", L"Hidden",
      L"-ExecutionPolicy", L"Bypass", L"-File", ps_script.native(),
      L"-Mode", (verified.mode == InstallMode::installer ? L"installer" : L"portable"),
      L"-PidToWait", std::to_wstring(pid_to_wait),
      L"-PayloadPath", verified.payload_path.native(),
      L"-StageDir", verified.temp_dir.native(),
      L"-DestDir", relaunch_exe.parent_path().native(),
      L"-RelaunchExe", relaunch_exe.native()};
  std::wstring cmdline;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i) cmdline.push_back(L' ');
    cmdline += quote_win_arg(args[i]);
  }
  std::error_code ec;
  const auto tmp_root = std::filesystem::temp_directory_path(ec);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(
      nullptr, cmdline.data(), nullptr, nullptr, FALSE,
      CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr,
      tmp_root.empty() ? nullptr : tmp_root.native().c_str(), &si, &pi);
  if (!ok) {
    return std::unexpected(std::format("failed to launch GUI update helper (Win32 error {})", GetLastError()));
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return {};
#endif
}

int run(bool check_only) {
#ifndef _WIN32
  (void)check_only;
  std::cerr << "[ERROR] `fidelis update` is only available on Windows\n";
  return 1;
#else
  const auto current = parse_version(FIDELIS_VERSION).value_or(Version{});
  std::cout << std::format("fidelis {}: checking for updates...\n", to_string(current)) << std::flush;
  const auto exe = self_exe_path();
  if (exe.empty()) { std::cerr << "[ERROR] cannot determine running executable path\n"; return exit_update_failed; }

  HANDLE mtx = nullptr;
  struct MtxGuard { HANDLE& h; ~MtxGuard() { if (h) CloseHandle(h); } } mtx_guard{mtx};
  if (!check_only) {
    const std::wstring mname = L"Local\\fidelis.update." + utf8_to_wide(folder_key(path_to_utf8(exe.parent_path())));
    mtx = CreateMutexW(nullptr, FALSE, mname.c_str());
    if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
      std::cerr << "[ERROR] another `fidelis update` is already running for this installation\n";
      return exit_update_failed;
    }
  }

  auto chk = check();
  if (!chk) { std::cerr << "[ERROR] " << chk.error() << "\n"; return exit_update_failed; }
  const auto& rel = chk->release;
  if (!chk->available()) {
    std::cout << std::format("fidelis {} is up to date (latest release: {})\n", to_string(current), rel.tag);
    return 0;
  }
  if (check_only) {
    std::cout << std::format("fidelis {} is installed, {} is available; run `fidelis update` to install it\n",
                             to_string(current), to_string(rel.version));
    return 0;
  }

  auto verified = download_and_verify(*chk, {}, true, true);
  if (!verified) { std::cerr << "[ERROR] " << verified.error() << "\n"; return exit_update_failed; }
  struct TmpClean { std::filesystem::path d; ~TmpClean() { std::error_code e; std::filesystem::remove_all(d, e); } } clean{verified->temp_dir};
  const auto& tmp = verified->temp_dir;
  const auto& payload = verified->payload_path;
  const std::string name = asset_name(rel.version, chk->mode);
  std::error_code ec;

  auto move_aside = [](const std::filesystem::path& target) -> std::expected<std::filesystem::path, std::string> {
    auto old = target; old += ".old";
    std::error_code e;
    std::filesystem::remove(old, e);
    std::filesystem::rename(target, old, e);
    if (e) return std::unexpected(std::format("cannot move {} aside: {}", path_to_utf8(target), e.message()));
    return old;
  };
  auto restore = [](const std::filesystem::path& old, const std::filesystem::path& target) {
    std::error_code e;
    if (!std::filesystem::exists(target, e)) std::filesystem::rename(old, target, e);
  };

  if (chk->mode == InstallMode::portable) {
    const auto unpacked = tmp / "unpacked";
    std::filesystem::create_directories(unpacked, ec);
    auto untar = run_process({"tar", "-xf", path_to_utf8(payload), "-C", path_to_utf8(unpacked)}, true, true);
    if (!untar || untar->exit_code != 0 || !std::filesystem::exists(unpacked / "fidelis.exe", ec)) {
      std::cerr << std::format("[ERROR] cannot extract {}\n", name);
      return exit_update_failed;
    }
    const auto dir = exe.parent_path();
    const auto cli_dst = dir / "fidelis.exe";
    auto old = move_aside(cli_dst);
    if (!old) { std::cerr << "[ERROR] " << old.error() << "; nothing was changed\n"; return exit_update_failed; }
    std::filesystem::copy_file(unpacked / "fidelis.exe", cli_dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
      restore(*old, cli_dst);
      std::cerr << std::format("[ERROR] cannot write {}: {}; previous version restored\n", path_to_utf8(cli_dst), ec.message());
      return exit_update_failed;
    }
    const auto gui_src = unpacked / "fidelis-gui.exe";
    bool updated_gui = false;
    if (std::filesystem::exists(gui_src, ec)) {
      const auto gui_dst = dir / "fidelis-gui.exe";
      std::optional<std::filesystem::path> old_gui;
      if (std::filesystem::exists(gui_dst, ec)) {
        auto mg = move_aside(gui_dst);
        if (!mg) {
          restore(*old, cli_dst);
          std::cerr << "[ERROR] " << mg.error() << "; previous version restored\n";
          return exit_update_failed;
        }
        old_gui = *mg;
      }
      std::filesystem::copy_file(gui_src, gui_dst, std::filesystem::copy_options::overwrite_existing, ec);
      if (ec) {
        if (old_gui) restore(*old_gui, gui_dst);
        std::error_code e2;
        std::filesystem::remove(cli_dst, e2);
        restore(*old, cli_dst);
        std::cerr << std::format("[ERROR] cannot write {}: {}; previous version restored\n", path_to_utf8(gui_dst), ec.message());
        return exit_update_failed;
      }
      updated_gui = true;
    }
    std::cout << std::format("updated fidelis {} -> {} in {} ({})\n",
                             to_string(current), to_string(rel.version), path_to_utf8(dir),
                             updated_gui ? "fidelis.exe, fidelis-gui.exe" : "fidelis.exe");
    return 0;
  }

  auto old = move_aside(exe);
  if (!old) { std::cerr << "[ERROR] " << old.error() << "\n"; return exit_update_failed; }
  std::cout << "running the installer silently...\n" << std::flush;
  const auto setup_log = std::filesystem::temp_directory_path(ec) / std::format("fidelis-setup-{}.log", to_string(rel.version));
  auto inst = run_process({path_to_utf8(payload), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART",
                           "/NOCLOSEAPPLICATIONS", "/NORESTARTAPPLICATIONS", "/LOG=" + path_to_utf8(setup_log)}, false);
  if (!inst || inst->exit_code != 0 || !std::filesystem::exists(exe, ec)) {
    restore(*old, exe);
    std::cerr << std::format("[ERROR] installer failed (setup log: {}); previous version restored\n", path_to_utf8(setup_log));
    return exit_update_failed;
  }
  std::filesystem::remove(setup_log, ec);
  std::cout << std::format("updated fidelis {} -> {}\n", to_string(current), to_string(rel.version));
  return 0;
#endif
}

}  // namespace fidelis::core::update
