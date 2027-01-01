add_subdirectory(common/transport)
add_subdirectory(common/reading)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../lib/plugin" plugin-host)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../lib/tools" tools-layer)
add_subdirectory(neverd-plugin-host)
add_subdirectory(neverd)
# These companion tools are development/qualification entrypoints rather than
# installed CLI commands. Keep explicit targets available and preserve the
# full test build. Product builds need not compile them unless a target
# explicitly depends on them.
set(_neverd_developer_exclusion EXCLUDE_FROM_ALL)
if(BUILD_TESTING OR NEVERD_BUILD_TESTS)
  set(_neverd_developer_exclusion)
endif()
foreach(_tool IN ITEMS neverd-bench neverd-sbf-corpus)
  add_subdirectory(${_tool} ${_neverd_developer_exclusion})
endforeach()
unset(_neverd_developer_exclusion)
unset(_tool)

if(NEVERD_BUILD_GUI OR NEVERD_BUILD_WORKER OR NEVERD_BUILD_WEB_MCP)
  if(NOT NEVERD_BUILD_SHARED)
    message(FATAL_ERROR "The GUI/worker/web MCP requires NEVERD_BUILD_SHARED=ON")
  endif()
  add_subdirectory(common)
endif()
if(NEVERD_BUILD_GUI OR NEVERD_BUILD_WORKER)
  add_subdirectory(neverd-worker)
  add_subdirectory(neverd-mcp)
endif()
if(NEVERD_BUILD_WEB_MCP)
  add_subdirectory(neverd-web-mcp)
endif()
# Cross-built Linux engines need the target libpython staged with a RUNPATH
# into the package before any dependency scan resolves the system copy.
if(NEVERD_BUILD_GUI AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CROSSCOMPILING
   AND NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  set(_neverd_stage_python "")
  if(TARGET Python3::Python)
    get_target_property(_neverd_stage_python Python3::Python IMPORTED_LOCATION)
    if(NOT _neverd_stage_python)
      get_target_property(_neverd_stage_python Python3::Python IMPORTED_LOCATION_RELEASE)
    endif()
  endif()
  if(NOT _neverd_stage_python)
    set(_neverd_stage_python "${Python3_LIBRARY}")
  endif()
  include(GNUInstallDirs)
  set(_neverd_stage_script "${CMAKE_CURRENT_BINARY_DIR}/neverd-stage-linux-python.cmake")
  file(WRITE "${_neverd_stage_script}"
    "set(CMAKE_SYSTEM_NAME \"Linux\")\n"
    "set(CMAKE_CROSSCOMPILING ON)\n"
    "set(NEVERD_PYTHON_PLUGIN_HOST_ENABLED ON)\n"
    "set(Python3_LIBRARY \"${_neverd_stage_python}\")\n"
    "set(CMAKE_BINARY_DIR \"${CMAKE_BINARY_DIR}\")\n"
    "set(CMAKE_INSTALL_LIBDIR \"${CMAKE_INSTALL_LIBDIR}\")\n"
    "include(\"${CMAKE_CURRENT_SOURCE_DIR}/../cmake/NeverDStageLinuxPythonLibrary.cmake\")\n")
  install(SCRIPT "${_neverd_stage_script}" COMPONENT NeverDDesktop)
endif()

if(NEVERD_HARNESS_ENABLED)
  # Find Qt6 Core and Qml in this parent scope so QtDeploySupport.cmake sees
  # Qt6QmlDeploySupport.cmake from the shared Qt6::Core target instead of
  # inheriting only neverd-harness's sibling-scoped Qt6::Core.
  find_package(Qt6 6.12 REQUIRED COMPONENTS Core Qml)
  add_subdirectory(neverd-harness)
  add_subdirectory(neverd-harness-gui)
  add_subdirectory(neverd-harness-tui)
endif()
if(NEVERD_BUILD_GUI)
  add_subdirectory(neverd-gui)
endif()
