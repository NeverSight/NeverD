# NeverD Harness ships with the desktop workbench. NEVERD_BUILD_HARNESS is AUTO,
# ON or OFF: AUTO builds the Harness with the workbench when the Harness's own
# dependencies are present and says why it does not otherwise; ON requires
# them. The decision is NEVERD_HARNESS_ENABLED.
include_guard(GLOBAL)

set(NEVERD_BUILD_HARNESS AUTO CACHE STRING
  "Build NeverD Harness with the workbench: AUTO (when its dependencies are present), ON or OFF")
set_property(CACHE NEVERD_BUILD_HARNESS PROPERTY STRINGS AUTO ON OFF)

set(NEVERD_HARNESS_ENABLED OFF)
set(_neverd_harness_auto OFF)
if(NEVERD_BUILD_HARNESS STREQUAL "AUTO")
  set(_neverd_harness_auto ON)
endif()
# AUTO in a whole-repository build follows the workbench.
if(_neverd_harness_auto AND DEFINED NEVERD_BUILD_GUI AND NOT NEVERD_BUILD_GUI)
  set(_neverd_harness_auto OFF)
elseif(_neverd_harness_auto OR NEVERD_BUILD_HARNESS)
  set(_neverd_harness_missing "")
  if(NOT WIN32 AND NOT APPLE)
    # Model credentials live in the desktop's keyring through libsecret.
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(NEVERD_HARNESS_LIBSECRET QUIET libsecret-1)
    endif()
    if(NOT NEVERD_HARNESS_LIBSECRET_FOUND)
      set(_neverd_harness_missing
        "the libsecret-1 development files (libsecret-1-dev) are not installed")
    endif()
  endif()
  # Calculations run in the Monty interpreter, built from its submodule
  # unless a trusted build is supplied.
  if(_neverd_harness_missing STREQUAL "" AND NOT NEVERD_HARNESS_MONTY_PREBUILT_DIR)
    set(_neverd_harness_monty "${NEVERD_HARNESS_MONTY_SOURCE_DIR}")
    if(NOT _neverd_harness_monty)
      set(_neverd_harness_monty "${CMAKE_CURRENT_LIST_DIR}/../third_party/monty")
    endif()
    if(NOT EXISTS "${_neverd_harness_monty}/Cargo.toml")
      set(_neverd_harness_missing
        "the Monty source is not checked out (git submodule update --init third_party/monty)")
    endif()
  endif()
  if(_neverd_harness_missing STREQUAL "" AND
     NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../third_party/FTXUI/CMakeLists.txt")
    set(_neverd_harness_missing
      "the FTXUI source is not checked out (git submodule update --init third_party/FTXUI)")
  endif()
  if(_neverd_harness_missing STREQUAL "")
    set(NEVERD_HARNESS_ENABLED ON)
  elseif(_neverd_harness_auto)
    message(STATUS "NeverD Harness omitted: ${_neverd_harness_missing}. "
                   "Provide it, or set NEVERD_BUILD_HARNESS=OFF.")
  else()
    message(FATAL_ERROR "NEVERD_BUILD_HARNESS=ON, but ${_neverd_harness_missing}.")
  endif()
endif()
# Packaging scripts read the decision from the cache.
set(NEVERD_HARNESS_ENABLED "${NEVERD_HARNESS_ENABLED}" CACHE INTERNAL
  "Whether NeverD Harness is part of this build")
