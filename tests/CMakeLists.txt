add_executable(test_core test_core.cpp)
target_link_libraries(test_core PRIVATE fidelis-core)
add_test(NAME test_core COMMAND test_core)

add_executable(test_color test_color.cpp)
target_link_libraries(test_color PRIVATE fidelis-color)
add_test(NAME test_color COMMAND test_color)

add_executable(test_io_avs test_io_avs.cpp)
target_link_libraries(test_io_avs PRIVATE fidelis-io)
add_test(NAME test_io_avs COMMAND test_io_avs)

add_executable(test_preflight test_preflight_and_containers.cpp)
target_link_libraries(test_preflight PRIVATE fidelis-io)
add_test(NAME test_preflight COMMAND test_preflight)

add_executable(test_ssimulacra2 test_ssimulacra2.cpp)
target_link_libraries(test_ssimulacra2 PRIVATE fidelis-metrics)
add_test(NAME test_ssimulacra2 COMMAND test_ssimulacra2)

add_executable(test_grain_texture test_grain_texture.cpp)
target_link_libraries(test_grain_texture PRIVATE fidelis-metrics)
add_test(NAME test_grain_texture COMMAND test_grain_texture)

add_executable(test_cvvdp_butteraugli test_cvvdp_and_butteraugli.cpp)
target_link_libraries(test_cvvdp_butteraugli PRIVATE fidelis-metrics)
add_test(NAME test_cvvdp_butteraugli COMMAND test_cvvdp_butteraugli)

add_executable(test_banding test_banding.cpp)
target_link_libraries(test_banding PRIVATE fidelis-metrics)
add_test(NAME test_banding COMMAND test_banding)

add_executable(test_dirty_lines test_dirty_lines.cpp)
target_link_libraries(test_dirty_lines PRIVATE fidelis-metrics)
add_test(NAME test_dirty_lines COMMAND test_dirty_lines)

add_executable(test_vulkan_compute test_vulkan_compute.cpp)
target_link_libraries(test_vulkan_compute PRIVATE fidelis-compute fidelis-metrics)
add_test(NAME test_vulkan_compute COMMAND test_vulkan_compute)

add_executable(test_grading test_grading.cpp)
target_link_libraries(test_grading PRIVATE fidelis-grading)
add_test(NAME test_grading COMMAND test_grading)

add_executable(test_cli_e2e test_cli_e2e.cpp)
target_link_libraries(test_cli_e2e PRIVATE fidelis-core)
target_compile_definitions(test_cli_e2e PRIVATE FIDELIS_CLI_PATH="$<TARGET_FILE:fidelis>")
add_dependencies(test_cli_e2e fidelis)
add_test(NAME test_cli_e2e COMMAND test_cli_e2e)

add_executable(test_cli_band_e2e test_cli_band_e2e.cpp)
target_link_libraries(test_cli_band_e2e PRIVATE fidelis-core fidelis-io)
target_compile_definitions(test_cli_band_e2e PRIVATE FIDELIS_CLI_PATH="$<TARGET_FILE:fidelis>")
add_dependencies(test_cli_band_e2e fidelis)
add_test(NAME test_cli_band_e2e COMMAND test_cli_band_e2e)

add_executable(test_cli_lines_e2e test_cli_lines_e2e.cpp)
target_link_libraries(test_cli_lines_e2e PRIVATE fidelis-core)
target_compile_definitions(test_cli_lines_e2e PRIVATE FIDELIS_CLI_PATH="$<TARGET_FILE:fidelis>")
add_dependencies(test_cli_lines_e2e fidelis)
add_test(NAME test_cli_lines_e2e COMMAND test_cli_lines_e2e)

add_executable(test_update test_update.cpp)
target_link_libraries(test_update PRIVATE fidelis-core)
target_compile_definitions(test_update PRIVATE
  FIDELIS_CLI_PATH="$<TARGET_FILE:fidelis>"
  FIDELIS_CMAKE_PATH="${CMAKE_COMMAND}")
add_dependencies(test_update fidelis)
add_test(NAME test_update COMMAND test_update)

if(WIN32)
  add_executable(test_gui_model test_gui_model.cpp)
  target_link_libraries(test_gui_model PRIVATE fidelis-gui-core)
  target_compile_definitions(test_gui_model PRIVATE FIDELIS_CMAKE_PATH="${CMAKE_COMMAND}")
  add_test(NAME test_gui_model COMMAND test_gui_model)

  add_executable(test_gui_render test_gui_render.cpp)
  target_link_libraries(test_gui_render PRIVATE fidelis-gui-core)
  add_test(NAME test_gui_render COMMAND test_gui_render)
endif()
