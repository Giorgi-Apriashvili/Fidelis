#pragma once

#include "fidelis/grading/report_format.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace fidelis::cli {

inline std::string format_timestamp(double sec) {
  return grading::format_hms_timestamp(sec);
}

inline std::string json_escape(const std::string& in) {
  return grading::report_json_escape(in);
}

inline std::string serialize_session_json(const std::string& source_path,
                                          const grading::GradeSessionResult& res) {
  return grading::serialize_check_json(source_path, res);
}

inline bool write_session_json(const std::filesystem::path& path, const std::string& source_path,
                               const grading::GradeSessionResult& res) {
  std::ofstream ofs(path);
  if (!ofs) return false;
  ofs << grading::serialize_check_json(source_path, res);
  return static_cast<bool>(ofs);
}

}  // namespace fidelis::cli
