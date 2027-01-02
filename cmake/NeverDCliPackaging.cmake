# Standalone CLI archives include the Harness terminal workspace and its runtime.
# They omit the GUI applications and the signature tree.
function(_neverd_cli_msvc_runtime_args output arch)
  # Use the same runtime libraries as the desktop installer, without adding
  # install rules or changing the desktop installation settings.
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
  set(CMAKE_INSTALL_OPENMP_LIBRARIES TRUE)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_NO_WARNINGS TRUE)
  include(InstallRequiredSystemLibraries)
  set(_dirs)
  foreach(_lib IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    get_filename_component(_name "${_lib}" NAME)
    string(TOLOWER "${_name}" _name)
    if(_name MATCHES "^(msvcp|vcruntime|msvcr|concrt|vcomp|vcamp)[0-9]+.*[.]dll$")
      get_filename_component(_dir "${_lib}" DIRECTORY)
      list(APPEND _dirs "${_dir}")
    endif()
  endforeach()

  # Newer MSVC toolsets may not be recognized by older CMake releases.
  # Locate the selected compiler's redistributables for the target architecture.
  set(_versions)
  if(NOT "$ENV{VCToolsRedistDir}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}" _env_redist)
    list(APPEND _versions "${_env_redist}")
  endif()
  set(_roots)
  foreach(_path IN ITEMS "${CMAKE_CXX_COMPILER}" "${CMAKE_C_COMPILER}"
                         ${CMAKE_CXX_IMPLICIT_LINK_DIRECTORIES})
    file(TO_CMAKE_PATH "${_path}" _path)
    string(TOLOWER "${_path}" _lower)
    string(FIND "${_lower}" "/vc/tools/msvc/" _index)
    if(NOT _index EQUAL -1)
      string(SUBSTRING "${_path}" 0 ${_index} _prefix)
      list(APPEND _roots "${_prefix}/VC/Redist/MSVC")
    endif()
  endforeach()
  if(CMAKE_GENERATOR_INSTANCE)
    file(TO_CMAKE_PATH "${CMAKE_GENERATOR_INSTANCE}" _instance)
    list(APPEND _roots "${_instance}/VC/Redist/MSVC")
  endif()
  if(_roots)
    list(REMOVE_DUPLICATES _roots)
  endif()
  foreach(_root IN LISTS _roots)
    file(GLOB _found "${_root}/*")
    set(_numeric)
    foreach(_version IN LISTS _found)
      get_filename_component(_name "${_version}" NAME)
      if(_name MATCHES "^[0-9]+([.][0-9]+)*$")
        list(APPEND _numeric "${_name}")
      endif()
    endforeach()
    if(_numeric)
      list(SORT _numeric COMPARE NATURAL ORDER DESCENDING)
      foreach(_name IN LISTS _numeric)
        list(APPEND _versions "${_root}/${_name}")
      endforeach()
    endif()
  endforeach()
  foreach(_version IN LISTS _versions)
    file(GLOB _found "${_version}/${arch}/Microsoft.VC*")
    foreach(_dir IN LISTS _found)
      get_filename_component(_name "${_dir}" NAME)
      string(TOLOWER "${_name}" _name)
      if(_name MATCHES "[.](crt|openmp)$" AND IS_DIRECTORY "${_dir}")
        list(APPEND _dirs "${_dir}")
      endif()
    endforeach()
  endforeach()
  if(_dirs)
    list(REMOVE_DUPLICATES _dirs)
  endif()
  set(_args)
  foreach(_dir IN LISTS _dirs)
    list(APPEND _args --msvc-runtime-dir "${_dir}")
  endforeach()
  set(${output} "${_args}" PARENT_SCOPE)
endfunction()

if(TARGET neverd)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  set(_neverd_cli_arch "${CMAKE_SYSTEM_PROCESSOR}")
  # Match desktop archives: the compiler identifies the Windows target even
  # when cross-compiling on a host with a different processor architecture.
  if(WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(_neverd_cli_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
  endif()
  string(TOLOWER "${_neverd_cli_arch}" _neverd_cli_arch)
  if(_neverd_cli_arch MATCHES "^(amd64|x64|x86_64)$")
    set(_neverd_cli_arch x86_64)
  elseif(_neverd_cli_arch MATCHES "^(arm64|aarch64)$")
    set(_neverd_cli_arch arm64)
  endif()
  if(WIN32)
    if(_neverd_cli_arch STREQUAL "x86_64")
      set(_neverd_cli_platform windows-x64)
    else()
      set(_neverd_cli_platform windows-arm64)
    endif()
  elseif(APPLE)
    set(_neverd_cli_platform macos-arm64)
  else()
    set(_neverd_cli_platform "linux-${_neverd_cli_arch}")
  endif()
  set(_neverd_cli_runtime_args)
  if(WIN32 AND MSVC)
    if(_neverd_cli_arch STREQUAL "arm64")
      set(_neverd_cli_redist_arch arm64)
    else()
      set(_neverd_cli_redist_arch x64)
    endif()
    _neverd_cli_msvc_runtime_args(_neverd_cli_runtime_args "${_neverd_cli_redist_arch}")
  endif()
  # CLI packaging reads the build directory directly and may run before the
  # desktop installer, so stage the target libpython for it as well.
  set(_neverd_cli_stage_commands)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CROSSCOMPILING
     AND NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
    set(_neverd_cli_stage_python "")
    if(TARGET Python3::Python)
      get_target_property(_neverd_cli_stage_python Python3::Python IMPORTED_LOCATION)
      if(NOT _neverd_cli_stage_python)
        get_target_property(_neverd_cli_stage_python Python3::Python IMPORTED_LOCATION_RELEASE)
      endif()
    endif()
    if(NOT _neverd_cli_stage_python)
      set(_neverd_cli_stage_python "${Python3_LIBRARY}")
    endif()
    set(_neverd_cli_stage_script "${CMAKE_BINARY_DIR}/neverd-stage-cli-linux-python.cmake")
    file(WRITE "${_neverd_cli_stage_script}"
      "set(CMAKE_SYSTEM_NAME \"Linux\")\n"
      "set(CMAKE_CROSSCOMPILING ON)\n"
      "set(NEVERD_STAGE_PYTHON_FOR_CLI ON)\n"
      "set(NEVERD_PYTHON_PLUGIN_HOST_ENABLED ON)\n"
      "set(Python3_LIBRARY \"${_neverd_cli_stage_python}\")\n"
      "set(CMAKE_BINARY_DIR \"${CMAKE_BINARY_DIR}\")\n"
      "include(\"${CMAKE_CURRENT_LIST_DIR}/NeverDStageLinuxPythonLibrary.cmake\")\n")
    set(_neverd_cli_stage_commands COMMAND "${CMAKE_COMMAND}" -P "${_neverd_cli_stage_script}")
  endif()

  set(_neverd_cli_terminal_targets)
  set(_neverd_cli_terminal_args)
  if(TARGET neverd-harness-tui)
    set(_neverd_cli_terminal_targets neverd-harness-tui neverd-harness)
    set(_neverd_cli_terminal_args --require-tui)
  endif()
  add_custom_target(neverd-cli-archive
    ${_neverd_cli_stage_commands}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/package_cli.py"
      --source "${CMAKE_BINARY_DIR}"
      --release-id "${NEVERD_RELEASE_ID}"
      --platform "${_neverd_cli_platform}"
      --output "${CMAKE_BINARY_DIR}/dist"
      ${_neverd_cli_runtime_args}
      ${_neverd_cli_terminal_args}
    DEPENDS neverd ${_neverd_cli_terminal_targets}
    USES_TERMINAL
    VERBATIM)
endif()
