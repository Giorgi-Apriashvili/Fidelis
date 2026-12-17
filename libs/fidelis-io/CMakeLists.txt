add_library(fidelis-io STATIC
  src/avs_video_source.cpp
  src/y4m_and_ffmpeg_source.cpp
  src/preview_video_source.cpp
  src/runtime_paths.cpp
  src/preflight.cpp)
target_include_directories(fidelis-io PUBLIC include)
target_link_libraries(fidelis-io PUBLIC fidelis-core)
