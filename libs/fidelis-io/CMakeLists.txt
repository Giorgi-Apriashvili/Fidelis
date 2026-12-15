add_library(fidelis-io STATIC src/avs_video_source.cpp)
target_include_directories(fidelis-io PUBLIC include)
target_link_libraries(fidelis-io PUBLIC fidelis-core)
