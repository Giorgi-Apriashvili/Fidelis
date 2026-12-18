cmake_minimum_required(VERSION 3.25)
project(Fidelis VERSION 1.1.1 LANGUAGES CXX)
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  if(WIN32)
    set(CMAKE_INSTALL_PREFIX "$ENV{USERPROFILE}/programs/fidelis" CACHE PATH "Install prefix" FORCE)
  else()
    set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local" CACHE PATH "Install prefix" FORCE)
  endif()
endif()
file(TO_CMAKE_PATH "${CMAKE_INSTALL_PREFIX}" CMAKE_INSTALL_PREFIX)

find_package(Vulkan REQUIRED)

add_library(fidelis_compile_opts INTERFACE)
target_compile_definitions(fidelis_compile_opts INTERFACE FIDELIS_VERSION="${PROJECT_VERSION}")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(fidelis_compile_opts INTERFACE
      /arch:AVX2 /W4 /permissive- /utf-8 /EHsc -Wno-unused-parameter)
  else()
    target_compile_options(fidelis_compile_opts INTERFACE
      -fmsc-version=1950 -mavx2 -mfma -Wall -Wextra -Wno-unused-parameter)
    target_link_options(fidelis_compile_opts INTERFACE -fuse-ld=lld)
    if(WIN32 AND DEFINED ENV{INCLUDE})
      set(_sys_incs "$ENV{INCLUDE}")
      foreach(_inc_dir IN LISTS _sys_incs)
        if(EXISTS "${_inc_dir}")
          file(TO_CMAKE_PATH "${_inc_dir}" _inc_cmake)
          target_compile_options(fidelis_compile_opts INTERFACE "-idirafter${_inc_cmake}")
        endif()
      endforeach()
    endif()
  endif()
elseif(MSVC)
  target_compile_options(fidelis_compile_opts INTERFACE /arch:AVX2 /W4 /permissive- /utf-8 /EHsc)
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
if(WIN32)
  add_subdirectory(apps/fidelis-gui)
endif()
add_subdirectory(tests)

install(FILES README.md LICENSE THIRD_PARTY_NOTICES.txt DESTINATION .)
install(FILES assets/fidelis-icon.png DESTINATION assets)

if(WIN32)
  option(FIDELIS_INSTALL_ADD_TO_PATH "On install, add <prefix>/bin to the user PATH" ON)
  if(FIDELIS_INSTALL_ADD_TO_PATH)
    install(CODE "
      execute_process(
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
                -File \"${CMAKE_CURRENT_SOURCE_DIR}/cmake/add_to_user_path.ps1\"
                -Directory \"\${CMAKE_INSTALL_PREFIX}/bin\"
        RESULT_VARIABLE fidelis_path_rc
        OUTPUT_VARIABLE fidelis_path_out
        ERROR_VARIABLE fidelis_path_err)
      string(STRIP \"\${fidelis_path_out}\${fidelis_path_err}\" fidelis_path_msg)
      if(NOT fidelis_path_rc EQUAL 0)
        message(WARNING \"could not update the user PATH: \${fidelis_path_msg}\")
      else()
        message(STATUS \"\${fidelis_path_msg}\")
      endif()
    ")
  endif()

  set(FIDELIS_DIST_DIR "${CMAKE_BINARY_DIR}/dist")
  set(FIDELIS_STAGE_DIR "${FIDELIS_DIST_DIR}/stage")
  set(FIDELIS_ZIP "${FIDELIS_DIST_DIR}/fidelis-${PROJECT_VERSION}-windows-x64.zip")
  set(FIDELIS_FULL_ZIP "${FIDELIS_DIST_DIR}/fidelis-${PROJECT_VERSION}-windows-x64-full.zip")
  set(FIDELIS_VENDOR_DIR "${CMAKE_BINARY_DIR}/vendor" CACHE PATH
      "Optional vendor fallback runtime directory (avisynth/ffms2/ffmpeg) bundled into installer and -full.zip")

  file(TO_NATIVE_PATH "${FIDELIS_DIST_DIR}" FIDELIS_DIST_DIR_NATIVE)
  file(TO_NATIVE_PATH "${FIDELIS_STAGE_DIR}" FIDELIS_STAGE_DIR_NATIVE)
  file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/fidelis.ico" FIDELIS_ICON_NATIVE)
  configure_file(installer/fidelis.iss.in "${CMAKE_BINARY_DIR}/installer/fidelis.iss" @ONLY)

  find_program(FIDELIS_ISCC NAMES iscc ISCC
    PATHS "C:/Program Files (x86)/Inno Setup 6"
          "$ENV{ProgramFiles}/Inno Setup 6"
          "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
    DOC "Inno Setup compiler (ISCC.exe); enables the installer half of the dist target")

  set(FIDELIS_STAGED
    "${FIDELIS_STAGE_DIR}/fidelis.exe"
    "${FIDELIS_STAGE_DIR}/fidelis-gui.exe"
    "${FIDELIS_STAGE_DIR}/README.md"
    "${FIDELIS_STAGE_DIR}/LICENSE"
    "${FIDELIS_STAGE_DIR}/THIRD_PARTY_NOTICES.txt"
    "${FIDELIS_STAGE_DIR}/assets/fidelis-icon.png")
  add_custom_command(OUTPUT ${FIDELIS_STAGED}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${FIDELIS_STAGE_DIR}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:fidelis>" "$<TARGET_FILE:fidelis-gui>"
            "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt"
            "${FIDELIS_STAGE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/assets/fidelis-icon.png"
            "${FIDELIS_STAGE_DIR}/assets"
    DEPENDS fidelis fidelis-gui "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/fidelis-icon.png"
    COMMENT "Staging Fidelis release files"
    VERBATIM)
  add_custom_command(OUTPUT "${FIDELIS_ZIP}"
    COMMAND ${CMAKE_COMMAND} -E tar cf "${FIDELIS_ZIP}" --format=zip --
            fidelis.exe fidelis-gui.exe README.md LICENSE THIRD_PARTY_NOTICES.txt assets/fidelis-icon.png
    WORKING_DIRECTORY "${FIDELIS_STAGE_DIR}"
    DEPENDS ${FIDELIS_STAGED}
    COMMENT "Packing ${FIDELIS_ZIP}"
    VERBATIM)
  add_custom_target(dist DEPENDS "${FIDELIS_ZIP}")
  add_custom_command(TARGET dist POST_BUILD
    COMMAND ${CMAKE_COMMAND}
            "-DVENDOR_DIR=${FIDELIS_VENDOR_DIR}"
            "-DSTAGE_DIR=${FIDELIS_STAGE_DIR}"
            "-DFULL_ZIP=${FIDELIS_FULL_ZIP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/stage_vendor_dist.cmake"
    VERBATIM)

  if(FIDELIS_ISCC)
    add_custom_command(TARGET dist POST_BUILD
      COMMAND "${FIDELIS_ISCC}" /Q "${CMAKE_BINARY_DIR}/installer/fidelis.iss"
      COMMENT "Building Inno Setup installer into ${FIDELIS_DIST_DIR}"
      VERBATIM)
  else()
    add_custom_command(TARGET dist POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E echo
              "dist: Inno Setup (ISCC.exe) not found, installer skipped; zip written to ${FIDELIS_DIST_DIR}"
      VERBATIM)
  endif()
endif()
