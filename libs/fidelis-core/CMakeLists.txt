add_library(fidelis-core STATIC src/planar_frame.cpp)
target_include_directories(fidelis-core PUBLIC include)
target_link_libraries(fidelis-core PUBLIC fidelis_compile_opts)
