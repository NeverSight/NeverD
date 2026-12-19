# The SDK-only GUI build can run locally without the CLI. A distribution
# includes both public interfaces and the manifest from runtime deployment.
if(NOT CPACK_INSTALL_CMAKE_PROJECTS)
  return()
endif()
set(suffix "${CPACK_NEVERD_EXECUTABLE_SUFFIX}")
foreach(entry "bin/neverd${suffix}" "bin/neverd-gui${suffix}" "share/neverd/dependency-audit.txt"
              "bin/signature/features/rules" "bin/signature/pe" "bin/signature/elf" "bin/signature/macho"
              "bin/signature/linux-kernel/arm/64" "bin/signature/linux-kernel/x86/64"
              "bin/signature/linux-kernel/x86/32")
  if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/${entry}")
    message(FATAL_ERROR "Desktop archive is missing ${entry}. For an SDK build, set NEVERD_DESKTOP_CLI to the matching CLI.")
  endif()
endforeach()
execute_process(COMMAND "${CPACK_NEVERD_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../tools/neverd-gui/check_release_paths.py"
  "${CPACK_TEMPORARY_DIRECTORY}" "${CPACK_NEVERD_SOURCE}" "${CPACK_NEVERD_BUILD}" COMMAND_ERROR_IS_FATAL ANY)
