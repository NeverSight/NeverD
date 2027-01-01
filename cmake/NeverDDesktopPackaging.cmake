# The workbench and its worker use the matching engine from the same prefix.
option(NEVERD_BUNDLE_DESKTOP_RUNTIME "Install the desktop's private runtime dependencies" ON)
if(NOT NEVERD_BUNDLE_DESKTOP_RUNTIME OR (APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
  return()
endif()
include(GNUInstallDirs)
include("${CMAKE_CURRENT_LIST_DIR}/NeverDCommandAliases.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/NeverDCliSkill.cmake")
option(NEVERD_BUNDLE_MACOS_SIGNATURES
  "Install the signature tree inside the macOS application bundle" OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NEVERD_BUNDLE_MACOS_SIGNATURES)
  install(CODE "
    set(signature_bundle \"\${CMAKE_INSTALL_PREFIX}/NeverD.app\")
    set(signature_bundle_macos ON)
    file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin\")
    file(CREATE_LINK \"../NeverD.app/Contents/Resources/signature\"
      \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/signature\" SYMBOLIC)
  ")
  install(SCRIPT "${CMAKE_CURRENT_LIST_DIR}/NeverDStageSignatures.cmake")
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  install(SCRIPT "${CMAKE_CURRENT_LIST_DIR}/NeverDStageSignatures.cmake")
endif()
if(MSVC)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
  # Collect the redistributable list without installing it yet. CMake 3.28
  # misses the VS 2026 v145 CRT, and an ARM64 redist folder can contain an
  # x64 vcruntime140_1.dll.
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_NO_WARNINGS TRUE)
  include(InstallRequiredSystemLibraries)
  include("${CMAKE_CURRENT_LIST_DIR}/NeverDMsvcRuntime.cmake")
  neverd_install_msvc_runtime()
  foreach(program neverd neverd-gui neverd-harness neverd-harness-gui neverd-harness-tui neverd-worker neverd-mcp
                  neverd-plugin-host neverd-harness-ui neverd_shared)
    if(TARGET ${program})
      get_target_property(imported ${program} IMPORTED)
      if(NOT imported)
        target_link_options(${program} PRIVATE "LINKER:/PDBALTPATH:%_PDB%")
      endif()
    endif()
  endforeach()
endif()
get_target_property(_neverd_engine_imported neverd_shared IMPORTED)
if(NOT TARGET neverd)
  set(NEVERD_DESKTOP_CLI "" CACHE FILEPATH "Matching CLI executable to include in the desktop package")
endif()
# On Linux the CLI is two programs: `neverd` becomes `neverd-cli`, beside it,
# for most commands.
set(_neverd_desktop_whole_cli)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT TARGET neverd AND NEVERD_DESKTOP_CLI)
  get_filename_component(_neverd_desktop_whole_cli "${NEVERD_DESKTOP_CLI}" DIRECTORY)
  string(APPEND _neverd_desktop_whole_cli "/neverd-cli")
endif()
set(_neverd_engine_libdir "${CMAKE_INSTALL_LIBDIR}")
if(APPLE)
  set(_neverd_engine_libdir "NeverD.app/Contents/Frameworks")
  # Both build executables and packaged commands resolve the matching engine locally.
  set_target_properties(neverd-worker neverd-mcp PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "@loader_path;@loader_path/../NeverD.app/Contents/Frameworks")
  if(_neverd_engine_imported)
    add_custom_target(neverd-desktop-build-engine
      COMMAND "${CMAKE_COMMAND}" "-Dengine=$<TARGET_FILE:neverd_shared>" "-Dcli=${NEVERD_DESKTOP_CLI}"
        "-Ddestination=$<TARGET_FILE_DIR:neverd-worker>"
        -P "${CMAKE_CURRENT_LIST_DIR}/NeverDStageMacEngine.cmake"
      VERBATIM)
    if(NEVERD_DESKTOP_CLI)
      neverd_stage_cli_skill(neverd-desktop-build-engine "$<TARGET_FILE_DIR:neverd-worker>")
    endif()
    if(NEVERD_DESKTOP_CLI AND NEVERD_COMMAND_ALIASES)
      add_custom_command(TARGET neverd-desktop-build-engine POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E create_symlink neverd "$<TARGET_FILE_DIR:neverd-worker>/nd"
        VERBATIM)
    endif()
    add_dependencies(neverd-worker neverd-desktop-build-engine)
    add_dependencies(neverd-mcp neverd-desktop-build-engine)
  endif()
endif()
if(_neverd_engine_imported)
  install(IMPORTED_RUNTIME_ARTIFACTS neverd_shared
    RUNTIME DESTINATION bin LIBRARY DESTINATION "${_neverd_engine_libdir}")
else()
  install(TARGETS neverd_shared RUNTIME DESTINATION bin LIBRARY DESTINATION "${_neverd_engine_libdir}")
endif()
if(WIN32)
  set(_neverd_sdk_dir bin/sdk)
elseif(APPLE)
  set(_neverd_sdk_dir "NeverD.app/Contents/Resources/sdk")
else()
  set(_neverd_sdk_dir "${_neverd_engine_libdir}/sdk")
endif()
cmake_path(GET _neverd_sdk_dir PARENT_PATH _neverd_resource_dir)
if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED OR _neverd_engine_imported)
  # A standalone GUI can consume an SDK built without CPython.
  set(_neverd_sdk_optional)
  if(_neverd_engine_imported AND NOT NEVERD_DESKTOP_PYTHON_RUNTIME)
    set(_neverd_sdk_optional OPTIONAL)
  endif()
  install(DIRECTORY "$<TARGET_FILE_DIR:neverd_shared>/sdk/python/" DESTINATION "${_neverd_sdk_dir}/python"
    ${_neverd_sdk_optional} PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
  install(DIRECTORY "$<TARGET_FILE_DIR:neverd_shared>/plugins/architectures/zenella"
    DESTINATION "${_neverd_resource_dir}/plugins/architectures"
    ${_neverd_sdk_optional} PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
endif()
if(TARGET neverd)
  install(TARGETS neverd RUNTIME DESTINATION bin)
  if(TARGET neverd-cli)
    install(TARGETS neverd-cli RUNTIME DESTINATION bin)
  endif()
else()
  if(NEVERD_DESKTOP_CLI)
    if(NOT EXISTS "${NEVERD_DESKTOP_CLI}")
      message(FATAL_ERROR "NEVERD_DESKTOP_CLI does not exist")
    endif()
    install(PROGRAMS "${NEVERD_DESKTOP_CLI}" DESTINATION bin RENAME "neverd${CMAKE_EXECUTABLE_SUFFIX}")
    if(_neverd_desktop_whole_cli)
      if(NOT EXISTS "${_neverd_desktop_whole_cli}")
        message(FATAL_ERROR "NEVERD_DESKTOP_CLI has no neverd-cli beside it")
      endif()
      install(PROGRAMS "${_neverd_desktop_whole_cli}" DESTINATION bin)
    endif()
  endif()
endif()
if(TARGET neverd OR NEVERD_DESKTOP_CLI)
  neverd_install_alias(neverd nd)
  neverd_install_cli_skill()
endif()
set(NEVERD_DESKTOP_PYTHON_RUNTIME "" CACHE PATH
  "Matching Windows CPython embeddable runtime for a Python-enabled engine")
if(NEVERD_DESKTOP_PYTHON_RUNTIME)
  if(NOT WIN32 OR NOT IS_DIRECTORY "${NEVERD_DESKTOP_PYTHON_RUNTIME}")
    message(FATAL_ERROR "NEVERD_DESKTOP_PYTHON_RUNTIME requires a Windows embeddable runtime directory")
  endif()
  if(NOT EXISTS "${NEVERD_DESKTOP_PYTHON_RUNTIME}/LICENSE.txt")
    message(FATAL_ERROR "The CPython runtime must include its LICENSE.txt")
  endif()
  # Reject an embeddable runtime built for another architecture, such as the
  # x64 package supplied to an ARM64 build.
  set(_neverd_python_target "${CMAKE_SYSTEM_PROCESSOR}")
  if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(_neverd_python_target "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
  endif()
  execute_process(COMMAND "${Python3_EXECUTABLE}" -I
    "${CMAKE_CURRENT_LIST_DIR}/../scripts/stage_windows_python_dll.py"
    --target "${_neverd_python_target}" --verify-dir "${NEVERD_DESKTOP_PYTHON_RUNTIME}"
    RESULT_VARIABLE _neverd_python_runtime_result)
  if(NOT _neverd_python_runtime_result EQUAL 0)
    message(FATAL_ERROR "NEVERD_DESKTOP_PYTHON_RUNTIME does not match the ${_neverd_python_target} target")
  endif()
  # Supply the embedded C API and its stdlib without replacing the separately
  # configured Python interpreter used by process plugins.
  install(DIRECTORY "${NEVERD_DESKTOP_PYTHON_RUNTIME}/" DESTINATION bin
    FILES_MATCHING PATTERN "*.dll" PATTERN "*.pyd" PATTERN "*.zip" PATTERN "*._pth"
    PATTERN "vcruntime*.dll" EXCLUDE)
  install(FILES "${NEVERD_DESKTOP_PYTHON_RUNTIME}/LICENSE.txt"
    DESTINATION share/neverd/licenses/CPython)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  set(_neverd_python_version "${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}")
  install(CODE "
    execute_process(COMMAND \"${Python3_EXECUTABLE}\" -I -S
      \"${CMAKE_CURRENT_LIST_DIR}/../tools/neverd-gui/stage_linux_python.py\"
      \"${_neverd_python_version}\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\"
      \"${_neverd_resource_dir}\" \"${CMAKE_SYSTEM_PROCESSOR}\" COMMAND_ERROR_IS_FATAL ANY)
  ")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_property(TARGET neverd-gui PROPERTY INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
get_filename_component(_neverd_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
install(FILES "${_neverd_root}/LICENSE" "${_neverd_root}/NOTICE"
  "${_neverd_root}/ATTRIBUTION.md" "${_neverd_root}/THIRD_PARTY_NOTICES.md"
  DESTINATION share/neverd)
install(DIRECTORY "$<TARGET_FILE_DIR:neverd_shared>/licenses/"
  DESTINATION share/neverd/licenses OPTIONAL)
install(DIRECTORY "${neverd_docking_SOURCE_DIR}/LICENSES/"
  DESTINATION share/neverd/licenses/KDDockWidgets)
install(FILES "${neverd_docking_SOURCE_DIR}/LICENSE.txt"
  "${neverd_docking_SOURCE_DIR}/3RDPARTY.md"
  DESTINATION share/neverd/licenses/KDDockWidgets)
set(_qt_notices "${_neverd_root}/tools/neverd-gui/licenses/Qt-${Qt6_VERSION}")
if(NOT IS_DIRECTORY "${_qt_notices}")
  set(_qt_notices "")
endif()
set(NEVERD_DESKTOP_QT_LICENSES "${_qt_notices}" CACHE PATH
  "License and attribution catalog matching the selected Qt kit")
set(NEVERD_DESKTOP_EXTRA_LICENSES "" CACHE PATH
  "Additional runtime dependency notices to include in the desktop package")
foreach(_kind QT EXTRA)
  if(NEVERD_DESKTOP_${_kind}_LICENSES)
    if(NOT IS_DIRECTORY "${NEVERD_DESKTOP_${_kind}_LICENSES}")
      message(FATAL_ERROR "NEVERD_DESKTOP_${_kind}_LICENSES must be a directory")
    endif()
    install(DIRECTORY "${NEVERD_DESKTOP_${_kind}_LICENSES}/"
      DESTINATION "share/neverd/licenses/${_kind}")
  endif()
endforeach()
if(APPLE)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  install(CODE "
    execute_process(COMMAND \"${Python3_EXECUTABLE}\" \"${_neverd_root}/tools/neverd-gui/deploy_macos_prefix.py\"
      \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\" \"${QT6_INSTALL_PREFIX}\" \"${_neverd_root}\" \"${CMAKE_BINARY_DIR}\"
      COMMAND_ERROR_IS_FATAL ANY)
  ")
  return()
endif()
# These libraries can be opened by name instead of appearing in ELF imports:
# FreeType loads HarfBuzz for auto-hinting; Qt's TLS backend loads OpenSSL.
set(_runtime_libraries)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_library(_neverd_desktop_harfbuzz NAMES harfbuzz libharfbuzz.so.0)
  find_library(_neverd_desktop_ssl NAMES ssl libssl.so.3)
  find_library(_neverd_desktop_crypto NAMES crypto libcrypto.so.3)
  foreach(_name harfbuzz ssl crypto)
    if(_neverd_desktop_${_name})
      list(APPEND _runtime_libraries "${_neverd_desktop_${_name}}")
    endif()
  endforeach()
endif()
set(NEVERD_DESKTOP_RUNTIME_LIBRARIES "${_runtime_libraries}" CACHE STRING
  "Additional libraries opened at runtime, including their dependencies")
set(_source_files "$<TARGET_FILE:neverd-gui>;$<TARGET_FILE:neverd-worker>;$<TARGET_FILE:neverd-mcp>;$<TARGET_FILE:neverd_shared>")
set(_neverd_deploy_agent OFF)
if(TARGET neverd-harness-gui)
  set(_neverd_deploy_agent ON)
  list(APPEND _source_files "$<TARGET_FILE:neverd-harness-gui>" "$<TARGET_FILE:neverd-harness>"
    "$<TARGET_FILE_DIR:neverd-harness>/neverd-harness-python${CMAKE_EXECUTABLE_SUFFIX}")
endif()
set(_neverd_deploy_harness_ui "")
if(TARGET neverd-harness-tui)
  list(APPEND _source_files "$<TARGET_FILE:neverd-harness-tui>")
endif()
if(TARGET neverd-harness-ui)
  get_target_property(_harness_ui_dir neverd-harness-ui NEVERD_PLUGIN_PACKAGE_DIR)
  set(_neverd_deploy_harness_ui "bin/${_harness_ui_dir}/$<TARGET_FILE_NAME:neverd-harness-ui>")
  list(APPEND _source_files "$<TARGET_FILE:neverd-harness-ui>")
endif()
if(TARGET neverd)
  list(APPEND _source_files "$<TARGET_FILE:neverd>")
  if(TARGET neverd-cli)
    list(APPEND _source_files "$<TARGET_FILE:neverd-cli>")
  endif()
elseif(NEVERD_DESKTOP_CLI)
  list(APPEND _source_files "${NEVERD_DESKTOP_CLI}" ${_neverd_desktop_whole_cli})
endif()
qt6_generate_deploy_script(TARGET neverd-gui OUTPUT_SCRIPT _neverd_runtime_script
  CONTENT "
set(NEVERD_DEPLOY_SYSTEM \"${CMAKE_SYSTEM_NAME}\")
set(NEVERD_DEPLOY_CONFIG \"$<CONFIG>\")
set(NEVERD_DEPLOY_EXECUTABLE_SUFFIX \"${CMAKE_EXECUTABLE_SUFFIX}\")
set(NEVERD_DEPLOY_HARNESS \"${_neverd_deploy_agent}\")
set(NEVERD_DEPLOY_HARNESS_UI \"${_neverd_deploy_harness_ui}\")
set(NEVERD_DEPLOY_SEARCH_DIRS \"$<TARGET_FILE_DIR:Qt6::Core>\" \"$<TARGET_FILE_DIR:neverd_shared>\")
set(NEVERD_DEPLOY_RUNTIME_LIBRARIES \"${NEVERD_DESKTOP_RUNTIME_LIBRARIES}\")
set(NEVERD_DEPLOY_SOURCE_FILES \"${_source_files}\")
include(\"${CMAKE_CURRENT_LIST_DIR}/NeverDDesktopRuntime.cmake\")
")
install(SCRIPT "${_neverd_runtime_script}")
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  include("${CMAKE_CURRENT_LIST_DIR}/NeverDDesktopArchives.cmake")
endif()
