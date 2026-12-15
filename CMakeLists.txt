cmake_minimum_required(VERSION 3.25)
project(Fidelis VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Vulkan REQUIRED)

add_library(fidelis_compile_opts INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(fidelis_compile_opts INTERFACE
    -fmsc-version=1950 -mavx2 -mfma -Wall -Wextra -Wno-unused-parameter)
  target_link_options(fidelis_compile_opts INTERFACE -fuse-ld=lld)
elseif(MSVC)
  target_compile_options(fidelis_compile_opts INTERFACE /arch:AVX2 /W4)
endif()
if(WIN32)
  target_compile_definitions(fidelis_compile_opts INTERFACE
    NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

enable_testing()
add_subdirectory(libs/fidelis-core)
add_subdirectory(libs/fidelis-color)
add_subdirectory(libs/fidelis-io)
add_subdirectory(libs/fidelis-metrics)
add_subdirectory(libs/fidelis-compute)
add_subdirectory(libs/fidelis-grading)
add_subdirectory(apps/fidelis-cli)
add_subdirectory(tests)
