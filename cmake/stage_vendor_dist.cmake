# Invoked during `dist` to optionally stage `<vendor>` fallback binaries and pack `-full.zip`.
# Variables passed via -D:
#   VENDOR_DIR, STAGE_DIR, FULL_ZIP

if(EXISTS "${STAGE_DIR}/vendor")
  file(REMOVE_RECURSE "${STAGE_DIR}/vendor")
endif()

if(EXISTS "${VENDOR_DIR}")
  file(GLOB_RECURSE _vendor_files "${VENDOR_DIR}/*")
  list(LENGTH _vendor_files _nfiles)
  if(_nfiles GREATER 0)
    message(STATUS "Staging bundled fallback runtime from ${VENDOR_DIR} (${_nfiles} files)")
    file(COPY "${VENDOR_DIR}/" DESTINATION "${STAGE_DIR}/vendor")
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E tar cf "${FULL_ZIP}" --format=zip --
              fidelis.exe fidelis-gui.exe README.md LICENSE THIRD_PARTY_NOTICES.txt
              assets/fidelis-icon.png vendor
      WORKING_DIRECTORY "${STAGE_DIR}"
      RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "Failed to pack ${FULL_ZIP} (rc=${_rc})")
    endif()
    message(STATUS "Packed full bundle archive: ${FULL_ZIP}")
  endif()
endif()
