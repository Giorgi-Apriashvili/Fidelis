set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_spv")
file(MAKE_DIRECTORY "${SHADER_OUT_DIR}")

function(fidelis_compile_shader SHADER_SRC OUT_INC)
  add_custom_command(
    OUTPUT "${OUT_INC}"
    COMMAND "${Vulkan_GLSLC_EXECUTABLE}" -mfmt=num -O "${SHADER_SRC}" -o "${OUT_INC}"
    DEPENDS "${SHADER_SRC}"
    COMMENT "Compiling SPIR-V shader ${SHADER_SRC}"
    VERBATIM)
endfunction()

set(XYB_SPV_INC "${SHADER_OUT_DIR}/xyb_transform_spv.inc")
set(TILE_SPV_INC "${SHADER_OUT_DIR}/tile_metrics_spv.inc")
set(DOWN2X_SPV_INC "${SHADER_OUT_DIR}/downsample_2x_spv.inc")
set(SSIMU2_SPV_INC "${SHADER_OUT_DIR}/ssimu2_scale_spv.inc")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/xyb_transform.comp" "${XYB_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/tile_metrics.comp" "${TILE_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/downsample_2x.comp" "${DOWN2X_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssimu2_scale.comp" "${SSIMU2_SPV_INC}")

add_library(fidelis-compute STATIC
  src/vulkan_engine.cpp
  "${XYB_SPV_INC}"
  "${TILE_SPV_INC}"
  "${DOWN2X_SPV_INC}"
  "${SSIMU2_SPV_INC}")
target_include_directories(fidelis-compute PUBLIC include PRIVATE "${SHADER_OUT_DIR}")
target_link_libraries(fidelis-compute PUBLIC fidelis-color Vulkan::Vulkan)
if(WIN32)
  target_link_libraries(fidelis-compute PUBLIC delayimp)
  if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_link_options(fidelis-compute PUBLIC "/DELAYLOAD:vulkan-1.dll")
  else()
    target_link_options(fidelis-compute PUBLIC "-Wl,/DELAYLOAD:vulkan-1.dll")
  endif()
endif()
