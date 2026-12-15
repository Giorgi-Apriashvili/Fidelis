add_library(fidelis-core STATIC
  src/planar_frame.cpp
  src/thread_pool.cpp
  src/update_parse.cpp
  src/update_runtime.cpp)
target_include_directories(fidelis-core PUBLIC include)
target_link_libraries(fidelis-core PUBLIC fidelis_compile_opts
  $<$<PLATFORM_ID:Windows>:bcrypt>
  $<$<PLATFORM_ID:Windows>:advapi32>)
