#include "fidelis/core/update.hpp"
#include "fidelis_test.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace fs = std::filesystem;
using namespace fidelis::core::update;

namespace {

#ifdef _WIN32
std::pair<int, std::string> run_cmd_capture(const std::string& cmd) {
  std::string out;
  std::string wrapped = "\"" + cmd + " 2>&1\"";
  FILE* fp = _popen(wrapped.c_str(), "r");
  if (!fp) return {-1, ""};
  char buf[512];
  while (std::fgets(buf, sizeof(buf), fp)) out += buf;
  int rc = _pclose(fp);
  return {rc, out};
}

std::string to_file_url(const fs::path& p) {
  std::string s = fs::absolute(p).generic_string();
  std::string enc;
  enc.reserve(s.size() + 16);
  for (char c : s) {
    if (c == ' ') enc += "%20";
    else enc.push_back(c);
  }
  return "file:///" + enc;
}

struct EnvGuard {
  std::string key;
  bool had = false;
  std::string prev;
  explicit EnvGuard(std::string k, const std::string& val) : key(std::move(k)) {
    if (const char* old = std::getenv(key.c_str())) {
      had = true;
      prev = old;
    }
    _putenv_s(key.c_str(), val.c_str());
  }
  ~EnvGuard() { _putenv_s(key.c_str(), had ? prev.c_str() : ""); }
};
#endif

}  // namespace

FIDELIS_TEST(version_parsing_and_numeric_ordering) {
  auto v1 = parse_version("0.1.0");
  auto v2 = parse_version("v0.10.0");
  auto v3 = parse_version(" V1.2.10 ");
  REQUIRE(v1.has_value() && v2.has_value() && v3.has_value());
  REQUIRE(to_string(*v1) == "0.1.0");
  REQUIRE(to_string(*v2) == "0.10.0");
  REQUIRE(*v1 < *v2);
  REQUIRE(*parse_version("0.9.9") < *v2);
  REQUIRE(*parse_version("1.2.9") < *v3);

  REQUIRE(!parse_version("").has_value());
  REQUIRE(!parse_version("1.2").has_value());
  REQUIRE(!parse_version("1.2.3.4").has_value());
  REQUIRE(!parse_version("v1.2.3-rc1").has_value());
  REQUIRE(!parse_version("1..3").has_value());
  REQUIRE(!parse_version("-1.0.0").has_value());
  REQUIRE(!parse_version("abc").has_value());
}

FIDELIS_TEST(release_json_parsing_and_error_diagnostics) {
  const std::string json = R"({
    "tag_name": "v0.2.0",
    "html_url": "https://github.com/Giorgi-Apriashvili/Fidelis/releases/tag/v0.2.0",
    "assets": [
      {
        "name": "fidelis-0.2.0-windows-x64.zip",
        "browser_download_url": "https://github.com/Giorgi-Apriashvili/Fidelis/releases/download/v0.2.0/fidelis-0.2.0-windows-x64.zip",
        "url": "https://api.github.com/repos/Giorgi-Apriashvili/Fidelis/releases/assets/123456"
      },
      {
        "name": "SHA256SUMS.txt",
        "browser_download_url": "https://github.com/Giorgi-Apriashvili/Fidelis/releases/download/v0.2.0/SHA256SUMS.txt",
        "url": "https://evil.example.com/repos/a/b/releases/assets/999"
      }
    ]
  })";

  auto rel = parse_release(json);
  REQUIRE(rel.has_value());
  REQUIRE(rel->tag == "v0.2.0");
  REQUIRE(rel->version == (Version{0, 2, 0}));
  REQUIRE(rel->page == "https://github.com/Giorgi-Apriashvili/Fidelis/releases/tag/v0.2.0");

  const Asset* zip = find_asset(*rel, asset_name(rel->version, InstallMode::portable));
  const Asset* sums = find_asset(*rel, sums_asset_name);
  REQUIRE(zip != nullptr && sums != nullptr);
  REQUIRE(zip->api == "https://api.github.com/repos/Giorgi-Apriashvili/Fidelis/releases/assets/123456");
  REQUIRE(sums->api.empty());  // Cross-origin API URL must be discarded

  REQUIRE(asset_name(Version{1, 4, 2}, InstallMode::installer) == "fidelis-1.4.2-windows-x64-setup.exe");
  REQUIRE(!is_release_page("https://evil.example.com/release"));
  REQUIRE(!is_api_asset_url("https://api.github.com/repos/a/../b/releases/assets/1", default_api_url));
  REQUIRE(fresh_url("file:///C:/tmp/latest.json", 123, 2) == "file:///C:/tmp/latest.json");
  REQUIRE(fresh_url("https://api.github.com/x", 123, 2) == "https://api.github.com/x?fidelis=123-2");

  auto not_found = parse_release(R"({"message": "Not Found"})");
  REQUIRE(!not_found.has_value());
  REQUIRE(not_found.error().find("releases") != std::string::npos);

  auto bad_tag = parse_release(R"({"tag_name": "nightly"})");
  REQUIRE(!bad_tag.has_value());
  REQUIRE(bad_tag.error().find("v1.2.3") != std::string::npos);
}

FIDELIS_TEST(sha256_cng_vectors_and_sha256sums_lookup) {
#ifdef _WIN32
  auto h_empty = sha256_bytes("");
  auto h_abc = sha256_bytes("abc");
  REQUIRE(h_empty.has_value() && h_abc.has_value());
  REQUIRE(*h_empty == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  REQUIRE(*h_abc == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const fs::path tmp = fs::temp_directory_path() / "fidelis_sha256_vec.bin";
  {
    std::ofstream ofs(tmp, std::ios::binary);
    ofs << "abc";
  }
  auto h_file = sha256_file(tmp);
  fs::remove(tmp);
  REQUIRE(h_file.has_value());
  REQUIRE(*h_file == *h_abc);
#endif

  const std::string sums =
      "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD  fidelis-0.2.0-windows-x64.zip\r\n"
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 *fidelis-0.2.0-windows-x64-setup.exe\n"
      "deadbeef  broken.zip\n";
  auto s1 = find_sha256(sums, "fidelis-0.2.0-windows-x64.zip");
  auto s2 = find_sha256(sums, "fidelis-0.2.0-windows-x64-setup.exe");
  REQUIRE(s1.has_value() && *s1 == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  REQUIRE(s2.has_value() && *s2 == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  REQUIRE(!find_sha256(sums, "broken.zip").has_value());
  REQUIRE(!find_sha256(sums, "missing.zip").has_value());
}

FIDELIS_TEST(same_dir_normalization_and_replaced_program_cleanup) {
  REQUIRE(same_dir("C:/Users/Test/programs/fidelis/bin/", "c:\\users\\test\\programs\\fidelis\\bin"));
  REQUIRE(!same_dir("C:\\Users\\Test\\bin", "C:\\Users\\Test\\other"));
  REQUIRE(folder_key("C:/Foo/Bar/") == folder_key("c:\\foo\\bar"));

  const fs::path dir = fs::temp_directory_path() / "fidelis_cleanup_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  {
    std::ofstream(dir / "fidelis.exe.old") << "old";
    std::ofstream(dir / "fidelis-gui.exe.old") << "old_gui";
    std::ofstream(dir / "keep_me.exe.old") << "other";
  }
  remove_replaced_programs(dir);
  REQUIRE(!fs::exists(dir / "fidelis.exe.old"));
  REQUIRE(!fs::exists(dir / "fidelis-gui.exe.old"));
  REQUIRE(fs::exists(dir / "keep_me.exe.old"));
  fs::remove_all(dir);
}

FIDELIS_TEST(cli_e2e_portable_update_check_tamper_refusal_and_self_swap) {
#ifdef _WIN32
  const fs::path cli_src = FIDELIS_CLI_PATH;
  const fs::path cmake_bin = FIDELIS_CMAKE_PATH;
  REQUIRE(fs::exists(cli_src));

  const fs::path root = fs::temp_directory_path() / "fidelis_update_e2e_test";
  fs::remove_all(root);
  const fs::path inst_dir = root / "install";
  const fs::path stage_dir = root / "stage";
  const fs::path srv_dir = root / "server";
  fs::create_directories(inst_dir);
  fs::create_directories(stage_dir);
  fs::create_directories(srv_dir);

  const fs::path inst_exe = inst_dir / "fidelis.exe";
  const fs::path inst_gui = inst_dir / "fidelis-gui.exe";
  const fs::path new_exe = stage_dir / "fidelis.exe";
  const fs::path new_gui = stage_dir / "fidelis-gui.exe";
  fs::copy_file(cli_src, inst_exe);
  fs::copy_file(cli_src, new_exe);
  {
    std::ofstream(inst_gui, std::ios::binary) << "OLD_GUI_BIN";
    std::ofstream(new_gui, std::ios::binary) << "NEW_GUI_BIN_9900";
  }
  // Append harmless PE overlay bytes so the replacement exe runs normally while having a new SHA-256.
  {
    std::ofstream ofs(new_exe, std::ios::binary | std::ios::app);
    ofs.write("FIDELIS_UPD_9900", 16);
  }
  auto orig_hash = sha256_file(inst_exe);
  auto new_hash = sha256_file(new_exe);
  auto new_gui_hash = sha256_file(new_gui);
  REQUIRE(orig_hash.has_value() && new_hash.has_value() && new_gui_hash.has_value());
  REQUIRE(*orig_hash != *new_hash);

  const fs::path zip_path = srv_dir / "fidelis-99.0.0-windows-x64.zip";
  const std::string pack_cmd = "cd /d \"" + stage_dir.string() + "\" && \"" + cmake_bin.string() +
                               "\" -E tar cf \"" + zip_path.string() + "\" --format=zip -- fidelis.exe fidelis-gui.exe";
  auto [rc_pack, out_pack] = run_cmd_capture(pack_cmd);
  REQUIRE(rc_pack == 0);
  REQUIRE(fs::exists(zip_path));

  auto zip_hash = sha256_file(zip_path);
  REQUIRE(zip_hash.has_value());

  const fs::path sums_path = srv_dir / "SHA256SUMS.txt";
  auto write_sums = [&](const std::string& hash) {
    std::ofstream ofs(sums_path, std::ios::binary | std::ios::trunc);
    ofs << hash << "  fidelis-99.0.0-windows-x64.zip\n";
  };
  write_sums(*zip_hash);

  const fs::path latest_path = srv_dir / "latest.json";
  {
    std::ofstream ofs(latest_path, std::ios::binary);
    ofs << "{\n"
        << "  \"tag_name\": \"v99.0.0\",\n"
        << "  \"html_url\": \"https://github.com/Giorgi-Apriashvili/Fidelis/releases/tag/v99.0.0\",\n"
        << "  \"assets\": [\n"
        << "    {\"name\": \"fidelis-99.0.0-windows-x64.zip\", \"browser_download_url\": \"" << to_file_url(zip_path) << "\"},\n"
        << "    {\"name\": \"SHA256SUMS.txt\", \"browser_download_url\": \"" << to_file_url(sums_path) << "\"}\n"
        << "  ]\n"
        << "}\n";
  }

  EnvGuard env("FIDELIS_UPDATE_API", to_file_url(latest_path));

  // 1. --check reports available update without touching install dir
  auto [rc_chk, out_chk] = run_cmd_capture("\"" + inst_exe.string() + "\" update --check");
  REQUIRE(rc_chk == 0);
  REQUIRE(out_chk.find("99.0.0 is available") != std::string::npos);
  REQUIRE(!fs::exists(inst_dir / "fidelis.exe.old"));
  REQUIRE(*sha256_file(inst_exe) == *orig_hash);

  // 2. Unknown flag rejected with exit code 2
  auto [rc_bad_arg, out_bad_arg] = run_cmd_capture("\"" + inst_exe.string() + "\" update --bogus");
  REQUIRE(rc_bad_arg == 2);

  // 3. Tampered SHA256SUMS.txt must fail with exit code 5 and leave fidelis.exe untouched
  write_sums(std::string(64, '0'));
  auto [rc_tamp, out_tamp] = run_cmd_capture("\"" + inst_exe.string() + "\" update");
  REQUIRE(rc_tamp == exit_update_failed);
  REQUIRE(out_tamp.find("checksum mismatch") != std::string::npos);
  REQUIRE(*sha256_file(inst_exe) == *orig_hash);

  // 4. Valid SHA256SUMS.txt replaces fidelis.exe, and next launch deletes fidelis.exe.old
  write_sums(*zip_hash);
  auto [rc_upd, out_upd] = run_cmd_capture("\"" + inst_exe.string() + "\" update");
  REQUIRE(rc_upd == 0);
  REQUIRE(out_upd.find("verified SHA-256") != std::string::npos);
  REQUIRE(out_upd.find("updated fidelis") != std::string::npos);
  REQUIRE(*sha256_file(inst_exe) == *new_hash);
  REQUIRE(*sha256_file(inst_gui) == *new_gui_hash);
  REQUIRE(fs::exists(inst_dir / "fidelis.exe.old"));
  REQUIRE(fs::exists(inst_dir / "fidelis-gui.exe.old"));

  auto [rc_ver, out_ver] = run_cmd_capture("\"" + inst_exe.string() + "\" --version");
  REQUIRE(rc_ver == 0);
  REQUIRE(out_ver.find("Fidelis ") != std::string::npos);
  REQUIRE(!fs::exists(inst_dir / "fidelis.exe.old"));
  REQUIRE(!fs::exists(inst_dir / "fidelis-gui.exe.old"));

  fs::remove_all(root);
#endif
}
