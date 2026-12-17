if(WIN32)
  add_library(fidelis-gui-core STATIC
    src/frame_renderer.cpp
    src/gui_state.cpp
    src/gui_inspector_state.cpp
    src/d2d_left_rail.cpp
    src/d2d_workspace.cpp
    src/d2d_edge_strips.cpp
    src/gui_app.cpp
    src/gui_win32_shell.cpp)
  target_include_directories(fidelis-gui-core PUBLIC src)
  target_link_libraries(fidelis-gui-core PUBLIC
    fidelis-grading
    d2d1 dwrite windowscodecs dwmapi ole32 uuid shell32 user32 gdi32)

  add_executable(fidelis-gui WIN32 src/win_main.cpp fidelis_gui.rc)
  target_link_libraries(fidelis-gui PRIVATE fidelis-gui-core)

  configure_file("${CMAKE_SOURCE_DIR}/cmake/gui_version.rc.in" "${CMAKE_BINARY_DIR}/gui_version.rc" @ONLY)
  target_include_directories(fidelis-gui PRIVATE "${CMAKE_BINARY_DIR}")
  set_source_files_properties(fidelis_gui.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/gui_version.rc;${CMAKE_SOURCE_DIR}/assets/fidelis.ico")

  install(TARGETS fidelis-gui RUNTIME DESTINATION bin)
endif()
