add_executable(fidelis src/main.cpp $<$<PLATFORM_ID:Windows>:fidelis.rc>)
target_link_libraries(fidelis PRIVATE fidelis-grading)

if(WIN32)
  configure_file("${CMAKE_SOURCE_DIR}/cmake/version.rc.in" "${CMAKE_BINARY_DIR}/version.rc" @ONLY)
  target_include_directories(fidelis PRIVATE "${CMAKE_BINARY_DIR}")
  set_source_files_properties(fidelis.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/version.rc;${CMAKE_SOURCE_DIR}/assets/fidelis.ico")
endif()

install(TARGETS fidelis RUNTIME DESTINATION bin)
