add_library(fidelis-grading STATIC
  src/transparency_grader.cpp
  src/banding_analyzer.cpp
  src/dirty_lines_analyzer.cpp)
target_include_directories(fidelis-grading PUBLIC include)
target_link_libraries(fidelis-grading PUBLIC fidelis-io fidelis-metrics fidelis-compute)
