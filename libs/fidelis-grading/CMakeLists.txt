add_library(fidelis-grading STATIC src/transparency_grader.cpp)
target_include_directories(fidelis-grading PUBLIC include)
target_link_libraries(fidelis-grading PUBLIC fidelis-io fidelis-metrics fidelis-compute)
