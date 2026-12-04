# The SDK-only GUI build can run locally without the CLI. A distribution
# includes both public interfaces and the manifest from runtime deployment.
if(NOT CPACK_INSTALL_CMAKE_PROJECTS)
  return()
endif()
set(suffix "${CPACK_NEVERD_EXECUTABLE_SUFFIX}")
foreach(entry "bin/neverd${suffix}" "bin/neverd-qt${suffix}" "share/neverd/dependency-audit.txt")
  if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/${entry}")
    message(FATAL_ERROR "Desktop archive is missing ${entry}. For an SDK build, set NEVERD_DESKTOP_CLI to the matching CLI.")
  endif()
endforeach()
