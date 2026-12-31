# The SDK-only GUI build can run locally without the CLI. A distribution
# includes both public interfaces and the manifest from runtime deployment.
if(NOT CPACK_INSTALL_CMAKE_PROJECTS)
  return()
endif()
set(suffix "${CPACK_NEVERD_EXECUTABLE_SUFFIX}")
set(resources "${CMAKE_CURRENT_LIST_DIR}/../resources")
set(skill "skills/neverd-cli")
file(GLOB_RECURSE references RELATIVE "${resources}" "${resources}/${skill}/references/*.md")
foreach(document "${skill}/SKILL.md" ${references})
  if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/bin/${document}")
    message(FATAL_ERROR "Desktop archive is missing bin/${document}")
  endif()
  file(SHA256 "${resources}/${document}" expected)
  file(SHA256 "${CPACK_TEMPORARY_DIRECTORY}/bin/${document}" packaged)
  if(NOT packaged STREQUAL expected)
    message(FATAL_ERROR "Desktop archive has a different version of bin/${document}")
  endif()
endforeach()
if(CPACK_NEVERD_PYTHON_RESOURCES)
  set(root "${CPACK_NEVERD_PYTHON_RESOURCES}")
  set(plugin "${root}/plugins/architectures/zenella")
  set(required "${plugin}/zenella.py" "${plugin}/architecture_demo.py" "${plugin}/LICENSE"
    "${plugin}/NOTICE" "${plugin}/decoder/zenella_core.py" "${plugin}/decoder/prezen_core.py"
    "${plugin}/decoder/__init__.py" "${plugin}/decoder/opcodes.py" "${plugin}/decoder/reports.py"
    "${plugin}/decoder/cpuid_descriptions.json" "${root}/sdk/python/neverd_plugin/__init__.py"
    "${root}/sdk/python/neverd_plugin/architecture.py" "share/neverd/licenses/CPython/LICENSE.txt")
  if(CPACK_NEVERD_SYSTEM STREQUAL "Windows")
    string(REPLACE "." "" version "${CPACK_NEVERD_PYTHON_VERSION}")
    list(APPEND required "bin/python${version}.dll" "bin/python${version}._pth"
      "bin/python${version}.zip" "bin/_ctypes.pyd")
  else()
    list(APPEND required "${root}/python/lib/python${CPACK_NEVERD_PYTHON_VERSION}/encodings/__init__.py")
  endif()
  foreach(entry IN LISTS required)
    if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/${entry}")
      message(FATAL_ERROR "Desktop archive is missing ${entry}")
    endif()
  endforeach()
endif()
set(cli "bin/neverd${suffix}")
if(CPACK_NEVERD_SYSTEM STREQUAL "Linux")
  # The program that `neverd` becomes for most commands.
  list(APPEND cli "bin/neverd-cli")
endif()
foreach(entry ${cli} "bin/neverd-gui${suffix}" "share/neverd/dependency-audit.txt"
              "bin/signature/features/rules" "bin/signature/pe" "bin/signature/elf" "bin/signature/macho"
              "bin/signature/linux-kernel/arm/64" "bin/signature/linux-kernel/x86/64"
              "bin/signature/linux-kernel/x86/32")
  if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/${entry}")
    message(FATAL_ERROR "Desktop archive is missing ${entry}. For an SDK build, set NEVERD_DESKTOP_CLI to the matching CLI.")
  endif()
endforeach()
execute_process(COMMAND "${CPACK_NEVERD_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../tools/neverd-gui/check_release_paths.py"
  "${CPACK_TEMPORARY_DIRECTORY}" "${CPACK_NEVERD_SOURCE}" "${CPACK_NEVERD_BUILD}" COMMAND_ERROR_IS_FATAL ANY)
