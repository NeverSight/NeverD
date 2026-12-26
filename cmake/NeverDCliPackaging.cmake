# Standalone CLI archives omit Qt, Harness GUI and the signature tree.
if(TARGET neverd)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  set(_neverd_cli_arch "${CMAKE_SYSTEM_PROCESSOR}")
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
  add_custom_target(neverd-cli-archive
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/package_cli.py"
      --source "${CMAKE_BINARY_DIR}"
      --release-id "${NEVERD_RELEASE_ID}"
      --platform "${_neverd_cli_platform}"
      --output "${CMAKE_BINARY_DIR}/dist"
    DEPENDS neverd
    USES_TERMINAL
    VERBATIM)
endif()
