# Baseline x86-64 CPUID guard compiled strictly WITHOUT AVX2/FMA so pre-2013 CPUs
# report a clear diagnostic instead of crashing with STATUS_ILLEGAL_INSTRUCTION.
add_library(fidelis-cpu-guard OBJECT src/hardware_check.cpp)
target_include_directories(fidelis-cpu-guard PUBLIC include)
if(WIN32)
  target_compile_definitions(fidelis-cpu-guard PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(fidelis-cpu-guard PRIVATE /W4 /permissive- /utf-8 /EHsc)
  else()
    target_compile_options(fidelis-cpu-guard PRIVATE -fmsc-version=1950 -mno-avx -mno-avx2 -mno-fma -Wall -Wextra)
    if(WIN32 AND DEFINED ENV{INCLUDE})
      set(_cg_incs "$ENV{INCLUDE}")
      foreach(_inc_dir IN LISTS _cg_incs)
        if(EXISTS "${_inc_dir}")
          file(TO_CMAKE_PATH "${_inc_dir}" _inc_cmake)
          target_compile_options(fidelis-cpu-guard PRIVATE "-idirafter${_inc_cmake}")
        endif()
      endforeach()
    endif()
  endif()
elseif(MSVC)
  target_compile_options(fidelis-cpu-guard PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_library(fidelis-core STATIC
  src/planar_frame.cpp
  src/thread_pool.cpp
  src/update_parse.cpp
  src/update_runtime.cpp
  $<TARGET_OBJECTS:fidelis-cpu-guard>)
target_include_directories(fidelis-core PUBLIC include)
target_link_libraries(fidelis-core PUBLIC fidelis_compile_opts
  $<$<PLATFORM_ID:Windows>:bcrypt>
  $<$<PLATFORM_ID:Windows>:advapi32>
  $<$<PLATFORM_ID:Windows>:user32>)
