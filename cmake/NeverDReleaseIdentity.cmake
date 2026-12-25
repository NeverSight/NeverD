# Stamp the product release identity used by the updater, About dialog and
# packaged Info.plist. Local builds default to a development channel so they
# do not auto-check for updates.
include_guard(GLOBAL)

if(NOT DEFINED NEVERD_RELEASE_ID OR NEVERD_RELEASE_ID STREQUAL "")
  set(_neverd_default_release_id "${PROJECT_VERSION}")
  if(_neverd_default_release_id STREQUAL "")
    set(_neverd_default_release_id "3389.0.1")
  endif()
  set(NEVERD_RELEASE_ID "${_neverd_default_release_id}" CACHE STRING
      "Release identity such as 3389.0.1 or 3389.0.1-nightly.20261224")
endif()
if(NOT DEFINED NEVERD_RELEASE_CHANNEL OR NEVERD_RELEASE_CHANNEL STREQUAL "")
  set(NEVERD_RELEASE_CHANNEL "dev" CACHE STRING
      "Release channel: stable, nightly, or dev")
endif()
if(NOT NEVERD_RELEASE_CHANNEL MATCHES "^(stable|nightly|dev)$")
  message(FATAL_ERROR
          "NEVERD_RELEASE_CHANNEL must be stable, nightly, or dev")
endif()

if(NOT DEFINED NEVERD_MAC_TEAM_ID)
  set(NEVERD_MAC_TEAM_ID "" CACHE STRING
      "Apple Developer Team ID pinned for signed macOS packages; empty skips Team ID matching")
endif()

if(NOT DEFINED NEVERD_GIT_COMMIT)
  set(_neverd_git_commit "")
  find_package(Git QUIET)
  if(GIT_FOUND)
    get_filename_component(_neverd_identity_root
                           "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
      WORKING_DIRECTORY "${_neverd_identity_root}"
      OUTPUT_VARIABLE _neverd_git_commit
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
  endif()
  if(_neverd_git_commit STREQUAL "")
    set(_neverd_git_commit "unknown")
  endif()
  set(NEVERD_GIT_COMMIT "${_neverd_git_commit}" CACHE STRING
      "Full git commit SHA stamped into the build, or unknown")
endif()

add_compile_definitions(
  "NEVERD_RELEASE_ID=\"${NEVERD_RELEASE_ID}\""
  "NEVERD_RELEASE_CHANNEL=\"${NEVERD_RELEASE_CHANNEL}\""
  "NEVERD_GIT_COMMIT=\"${NEVERD_GIT_COMMIT}\""
  "NEVERD_MAC_TEAM_ID=\"${NEVERD_MAC_TEAM_ID}\"")

message(STATUS
        "NeverD release identity ${NEVERD_RELEASE_ID} (${NEVERD_RELEASE_CHANNEL}, ${NEVERD_GIT_COMMIT})")
if(NEVERD_MAC_TEAM_ID STREQUAL "")
  message(STATUS "NeverD macOS Team ID is unset; signed packages skip Team ID pinning")
else()
  message(STATUS "NeverD macOS Team ID ${NEVERD_MAC_TEAM_ID}")
endif()
