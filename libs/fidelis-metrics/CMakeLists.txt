add_library(fidelis-metrics STATIC
  src/gaussian_pyramid.cpp
  src/ssimulacra2.cpp
  src/grain_texture.cpp
  src/cvvdp.cpp
  src/butteraugli.cpp
  src/banding.cpp
  src/banding_reduce.cpp
  src/dirty_lines.cpp
  src/dirty_lines_reduce.cpp)
target_include_directories(fidelis-metrics PUBLIC include)
target_link_libraries(fidelis-metrics PUBLIC fidelis-color)
