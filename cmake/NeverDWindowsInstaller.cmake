# Build the installer from the same audited staging tree as the desktop ZIP.
if(NOT CPACK_GENERATOR STREQUAL "ZIP")
  return()
endif()
set(_neverd_installer_args
  "${CPACK_TEMPORARY_DIRECTORY}"
  --version "${CPACK_NEVERD_RELEASE_ID}"
  --arch "${CPACK_NEVERD_WINDOWS_ARCH}"
  --output "${CPACK_PACKAGE_DIRECTORY}")
if(CPACK_NEVERD_MAKENSIS)
  list(APPEND _neverd_installer_args --makensis "${CPACK_NEVERD_MAKENSIS}")
endif()
if(CMAKE_HOST_WIN32)
  list(APPEND _neverd_installer_args --nsis-cache "${CPACK_NEVERD_BUILD}/neverd-nsis")
endif()
execute_process(
  COMMAND "${CPACK_NEVERD_PYTHON}"
    "${CMAKE_CURRENT_LIST_DIR}/../tools/neverd-gui/package_windows_installer.py"
    ${_neverd_installer_args}
  COMMAND_ERROR_IS_FATAL ANY)
