# A desktop archive contains its selected install component, including the
# audited private runtime. SDKs and unrelated tools have their own installs.
string(TOLOWER "${CMAKE_SYSTEM_NAME}" platform)
set(arch "${CMAKE_SYSTEM_PROCESSOR}")
if(WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
  set(arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
endif()
string(TOLOWER "${arch}" arch)
if(arch MATCHES "^(amd64|x64)$")
  set(arch x86_64)
elseif(arch STREQUAL "arm64")
  set(arch aarch64)
elseif(arch MATCHES "^(x86|win32|i[3-6]86)$")
  set(arch i686)
endif()
if(WIN32)
  set(CPACK_GENERATOR ZIP)
  # Legacy Windows updaters need bin/ at the ZIP root to swap staging in place.
  set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
else()
  set(CPACK_GENERATOR TXZ)
  set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
endif()
set(CPACK_PACKAGE_NAME NeverD)
set(CPACK_PACKAGE_VENDOR NeverSight)
set(CPACK_PACKAGE_VERSION "${CMAKE_PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "neverd-${CPACK_PACKAGE_VERSION}-${platform}-${arch}")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/dist")
set(CPACK_PACKAGING_INSTALL_PREFIX "/")
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};${CMAKE_PROJECT_NAME};NeverDDesktop;/")
set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_CURRENT_LIST_DIR}/NeverDCheckDesktopArchive.cmake")
set(CPACK_NEVERD_EXECUTABLE_SUFFIX "${CMAKE_EXECUTABLE_SUFFIX}")
set(CPACK_NEVERD_SYSTEM "${CMAKE_SYSTEM_NAME}")
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(CPACK_NEVERD_PYTHON "${Python3_EXECUTABLE}")
set(CPACK_NEVERD_SOURCE "${CMAKE_SOURCE_DIR}")
set(CPACK_NEVERD_BUILD "${CMAKE_BINARY_DIR}")
set(CPACK_VERBATIM_VARIABLES ON)
set(_neverd_linux_archive "${CPACK_PACKAGE_DIRECTORY}/${CPACK_PACKAGE_FILE_NAME}.tar.xz")
include(CPack)

add_custom_target(neverd-desktop-archive
  COMMAND "${CMAKE_CPACK_COMMAND}" --config "${CPACK_OUTPUT_CONFIG_FILE}" -C "$<CONFIG>"
  DEPENDS neverd-desktop USES_TERMINAL VERBATIM)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
  foreach(format deb arch)
    add_custom_target(neverd-desktop-${format}
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tools/neverd-gui/package_linux.py"
        "${format}" "${_neverd_linux_archive}"
        --version "${CPACK_PACKAGE_VERSION}" --arch "${arch}"
      DEPENDS neverd-desktop-archive USES_TERMINAL VERBATIM)
  endforeach()
endif()
