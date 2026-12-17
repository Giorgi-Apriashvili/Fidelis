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
set(COLOR_SPV_INC "${SHADER_OUT_DIR}/color_to_rgb_dkl_spv.inc")
set(BLUR_SPV_INC "${SHADER_OUT_DIR}/blur_1d_spv.inc")
set(GLUMA_SPV_INC "${SHADER_OUT_DIR}/grain_luma_spv.inc")
set(GTILES_SPV_INC "${SHADER_OUT_DIR}/grain_tiles_spv.inc")
set(CVTEMP_SPV_INC "${SHADER_OUT_DIR}/cvvdp_temporal_spv.inc")
set(CVDIFF_SPV_INC "${SHADER_OUT_DIR}/cvvdp_band_diff_spv.inc")
set(CVEVAL_SPV_INC "${SHADER_OUT_DIR}/cvvdp_band_eval_spv.inc")
set(BUMASK_SPV_INC "${SHADER_OUT_DIR}/butteraugli_mask_spv.inc")
set(BUEVAL_SPV_INC "${SHADER_OUT_DIR}/butteraugli_eval_spv.inc")
set(BJND_SPV_INC "${SHADER_OUT_DIR}/banding_jnd_spv.inc")
set(BEVAL_SPV_INC "${SHADER_OUT_DIR}/banding_eval_spv.inc")
set(DLINES_SPV_INC "${SHADER_OUT_DIR}/dirty_lines_spv.inc")

fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/xyb_transform.comp" "${XYB_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/tile_metrics.comp" "${TILE_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/downsample_2x.comp" "${DOWN2X_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssimu2_scale.comp" "${SSIMU2_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/color_to_rgb_dkl.comp" "${COLOR_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/blur_1d.comp" "${BLUR_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/grain_luma.comp" "${GLUMA_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/grain_tiles.comp" "${GTILES_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/cvvdp_temporal.comp" "${CVTEMP_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/cvvdp_band_diff.comp" "${CVDIFF_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/cvvdp_band_eval.comp" "${CVEVAL_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/butteraugli_mask.comp" "${BUMASK_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/butteraugli_eval.comp" "${BUEVAL_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/banding_jnd.comp" "${BJND_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/banding_eval.comp" "${BEVAL_SPV_INC}")
fidelis_compile_shader("${CMAKE_CURRENT_SOURCE_DIR}/shaders/dirty_lines.comp" "${DLINES_SPV_INC}")

add_library(fidelis-compute STATIC
  src/vulkan_engine.cpp
  src/vulkan_full_helpers.cpp
  src/vulkan_full_init.cpp
  src/vulkan_full_banding.cpp
  src/vulkan_full_pipeline.cpp
  src/vulkan_banding_pipeline.cpp
  src/vulkan_dirty_lines_pipeline.cpp
  "${XYB_SPV_INC}"
  "${TILE_SPV_INC}"
  "${DOWN2X_SPV_INC}"
  "${SSIMU2_SPV_INC}"
  "${COLOR_SPV_INC}"
  "${BLUR_SPV_INC}"
  "${GLUMA_SPV_INC}"
  "${GTILES_SPV_INC}"
  "${CVTEMP_SPV_INC}"
  "${CVDIFF_SPV_INC}"
  "${CVEVAL_SPV_INC}"
  "${BUMASK_SPV_INC}"
  "${BUEVAL_SPV_INC}"
  "${BJND_SPV_INC}"
  "${BEVAL_SPV_INC}"
  "${DLINES_SPV_INC}")
target_include_directories(fidelis-compute PUBLIC include PRIVATE "${SHADER_OUT_DIR}")
target_link_libraries(fidelis-compute PUBLIC fidelis-metrics Vulkan::Vulkan)
if(WIN32)
  target_link_libraries(fidelis-compute PUBLIC delayimp)
  if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_link_options(fidelis-compute PUBLIC "/DELAYLOAD:vulkan-1.dll")
  else()
    target_link_options(fidelis-compute PUBLIC "-Wl,/DELAYLOAD:vulkan-1.dll")
  endif()
endif()
