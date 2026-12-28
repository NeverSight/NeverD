# Links the light entry of the command line (tools/neverd/entry) with the C
# library inside it, where the system has that as an archive. No dynamic
# linker runs then: the program relocates itself, and entry/StaticEntry.cpp
# has the pages for that made at once and its file mapped by large pages.
include_guard(GLOBAL)

option(NEVERD_STATIC_ENTRY
  "Link the C library into the neverd entry (Linux x86-64 with glibc)" ON)

# Sets `out` to the shared libraries among the given libraries. DEEP asks for
# those that the libraries' own libraries name as well, and SYSTEM names a
# variable for the libraries that the linker finds by itself, such as `dl`. Of
# an imported library that only another directory of the build sees, its name
# has to tell: it counts as shared unless it says that it is static.
function(neverd_shared_libraries_of out)
  cmake_parse_arguments(ARG "DEEP" "SYSTEM" "" ${ARGN})
  set(_rest ${ARG_UNPARSED_ARGUMENTS})
  set(_seen)
  set(_shared)
  set(_system)
  while(_rest)
    list(POP_FRONT _rest _item)
    string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" _item "${_item}")
    if(_item IN_LIST _seen)
      continue()
    endif()
    list(APPEND _seen "${_item}")
    set(_file "${_item}")
    if(TARGET "${_item}")
      get_target_property(_type "${_item}" TYPE)
      if(_type STREQUAL "UNKNOWN_LIBRARY")
        get_target_property(_file "${_item}" LOCATION)
      elseif(_type STREQUAL "SHARED_LIBRARY")
        set(_file ".so")
      endif()
    elseif(_item MATCHES "^[A-Za-z0-9_-]+::[A-Za-z]" AND
           NOT _item MATCHES "[Ss][Tt][Aa][Tt][Ii][Cc]")
      set(_file ".so")
    elseif(_item MATCHES "^(-l)?[A-Za-z0-9_+.]+$" AND
           NOT _item MATCHES "\\.(a|o|so)$")
      list(APPEND _system "${_item}")
    endif()
    if(_file MATCHES "\\.so(\\.[0-9.]+)?$")
      list(APPEND _shared "${_item}")
    elseif(ARG_DEEP AND TARGET "${_item}")
      foreach(_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_next "${_item}" ${_property})
        if(_next)
          list(APPEND _rest ${_next})
        endif()
      endforeach()
    endif()
  endwhile()
  set(${out} ${_shared} PARENT_SCOPE)
  if(ARG_SYSTEM)
    set(${ARG_SYSTEM} ${_system} PARENT_SCOPE)
  endif()
endfunction()

# Sets `out` to the given components but for those that take something from a
# shared library themselves.
function(neverd_components_without_shared_libraries out)
  set(_kept)
  foreach(_component IN LISTS ARGN)
    get_target_property(_libraries ${_component} LINK_LIBRARIES)
    neverd_shared_libraries_of(_shared ${_libraries})
    if(NOT _shared)
      list(APPEND _kept ${_component})
    endif()
  endforeach()
  set(${out} ${_kept} PARENT_SCOPE)
endfunction()

# Links `target`, all of whose libraries are named by now, as a static
# position-independent program and sets `out`, or clears `out` where that
# cannot be done.
function(neverd_link_static_entry target out)
  set(${out} OFF PARENT_SCOPE)
  # The C library's own allocator would be the other one in the program.
  if(NOT NEVERD_STATIC_ENTRY OR NOT NEVERD_MIMALLOC_ENABLED OR
     CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$" OR
     CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    return()
  endif()
  get_target_property(_libraries ${target} LINK_LIBRARIES)
  neverd_shared_libraries_of(_shared DEEP SYSTEM _system ${_libraries})
  if(_shared)
    message(STATUS "NeverD entry: dynamic, for it names ${_shared}")
    return()
  endif()

  set(_options -static-pie)
  if(NEVERD_LINKER_PACKS_RELATIVE_RELOCATIONS)
    list(APPEND _options "LINKER:-z,pack-relative-relocs")
  endif()
  # A program with the same system libraries tells whether each has an archive.
  if(NOT DEFINED CACHE{NEVERD_STATIC_GLIBC_VERSION})
    set(_probe "${CMAKE_BINARY_DIR}/CMakeFiles/NeverDStaticEntry")
    file(WRITE "${_probe}/probe.cpp" "
      #include <cstdio>
      #include <gnu/libc-version.h>
      #include <stdexcept>
      #include <thread>
      static int Value;
      static int *volatile Pointer = &Value;
      int main() {
        bool Caught = false;
        std::thread([&] {
          try { throw std::runtime_error(\"\"); }
          catch (const std::exception &) { Caught = true; }
        }).join();
        if (!Caught || Pointer != &Value)
          return 1;
        std::fputs(gnu_get_libc_version(), stdout);
        return 0;
      }")
    try_run(NEVERD_STATIC_ENTRY_RUNS NEVERD_STATIC_ENTRY_LINKS
      "${_probe}" "${_probe}/probe.cpp"
      LINK_OPTIONS ${_options}
      LINK_LIBRARIES ${_system}
      RUN_OUTPUT_VARIABLE _version)
    if(NOT NEVERD_STATIC_ENTRY_LINKS OR NOT NEVERD_STATIC_ENTRY_RUNS EQUAL 0)
      set(_version "")
    endif()
    set(NEVERD_STATIC_GLIBC_VERSION "${_version}" CACHE INTERNAL
      "The C library that static position-independent programs contain")
  endif()
  if(NOT NEVERD_STATIC_GLIBC_VERSION)
    message(STATUS "NeverD entry: dynamic, for the system links no static one")
    return()
  endif()

  # Many archives hold copies of the C++ runtime's inline functions, and the
  # linker takes the first it meets with all that its object file needs: for a
  # string's destructor that was the whole C backend. The runtime comes first.
  if("stdc++" IN_LIST CMAKE_CXX_IMPLICIT_LINK_LIBRARIES)
    set_property(TARGET ${target} PROPERTY LINK_LIBRARIES stdc++ ${_libraries})
  endif()

  get_filename_component(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
  set(_start "${_root}/tools/neverd/entry/StaticEntry.cpp")
  target_sources(${target} PRIVATE "${_start}")
  # It runs before the C library has made what a stack guard is read from.
  set_source_files_properties("${_start}" PROPERTIES
    COMPILE_OPTIONS "-fno-stack-protector")
  # Code and constant data begin at the boundaries of x86-64's large pages, so
  # that these can map them. The first code asks for that.
  target_link_options(${target} PRIVATE -static-pie
    "LINKER:-e,neverdStart" "LINKER:-z,max-page-size=2097152")

  set(_glibc_version "${NEVERD_STATIC_GLIBC_VERSION}")
  set(_notices "${CMAKE_BINARY_DIR}/notices/glibc")
  configure_file("${_root}/LICENSES/glibc/SOURCE.md.in"
    "${_notices}/SOURCE.md" @ONLY)
  foreach(_file COPYING.LIB LICENSES)
    configure_file("${_root}/LICENSES/glibc/${_file}" "${_notices}/${_file}"
      COPYONLY)
  endforeach()
  neverd_stage_notices(${target} glibc "${_notices}")
  install(DIRECTORY "${_notices}/" DESTINATION share/neverd/licenses/glibc)
  message(STATUS "NeverD entry: static, with glibc ${_glibc_version}")
  set(${out} ON PARENT_SCOPE)
endfunction()
