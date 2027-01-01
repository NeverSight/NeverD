# Stage the target CPython shared library into the build tree's bin/ before Qt
# and the desktop runtime audit resolve dependencies of a cross-built Linux
# engine. libneverd links libpython, and the distribution libpython has no
# RPATH, so its libz/libexpat would resolve to the system copies while the
# packaged libraries resolve to the bundled copies, which the runtime audit
# reports as conflicts. A private copy whose RUNPATH is the install lib
# directory resolves those dependencies to the bundled libraries instead.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CROSSCOMPILING)
  return()
endif()
if(NOT NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  return()
endif()
set(_neverd_python_library "")
foreach(_candidate "${Python3_LIBRARY_RELEASE}" "${Python3_LIBRARY}" "${_Python3_LIBRARY_RELEASE}")
  if(_candidate AND EXISTS "${_candidate}")
    set(_neverd_python_library "${_candidate}")
    break()
  endif()
endforeach()
if(NOT _neverd_python_library)
  message(FATAL_ERROR "Cannot stage the target libpython: Python3 library is unknown")
endif()
get_filename_component(_neverd_python_real "${_neverd_python_library}" REALPATH)
get_filename_component(_neverd_python_name "${_neverd_python_real}" NAME)
set(_neverd_python_bin "${CMAKE_BINARY_DIR}/bin")
file(MAKE_DIRECTORY "${_neverd_python_bin}")
# Always refresh so a stale RUNPATH from an earlier staging directory cannot survive.
configure_file("${_neverd_python_real}" "${_neverd_python_bin}/${_neverd_python_name}" COPYONLY)
file(CHMOD "${_neverd_python_bin}/${_neverd_python_name}"
  PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
find_program(_neverd_patchelf patchelf)
if(NOT _neverd_patchelf)
  message(FATAL_ERROR "patchelf is required to stage libpython for a cross-built Linux package")
endif()
set(_neverd_python_libdir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}")
execute_process(
  COMMAND "${_neverd_patchelf}" --set-rpath "${_neverd_python_libdir}"
          "${_neverd_python_bin}/${_neverd_python_name}"
  RESULT_VARIABLE _neverd_patchelf_result ERROR_VARIABLE _neverd_patchelf_error)
if(NOT _neverd_patchelf_result EQUAL 0)
  message(FATAL_ERROR "Cannot set the libpython RUNPATH: ${_neverd_patchelf_error}")
endif()
# Recreate the SONAME link so the loader finds the staged copy by its NEEDED name.
execute_process(COMMAND "${_neverd_patchelf}" --print-soname
  "${_neverd_python_bin}/${_neverd_python_name}"
  OUTPUT_VARIABLE _neverd_python_soname OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(_neverd_python_soname AND NOT _neverd_python_soname STREQUAL _neverd_python_name)
  file(REMOVE "${_neverd_python_bin}/${_neverd_python_soname}")
  file(CREATE_LINK "${_neverd_python_name}" "${_neverd_python_bin}/${_neverd_python_soname}" SYMBOLIC)
endif()
message(STATUS "Staged ${_neverd_python_name} in ${_neverd_python_bin} with RUNPATH ${_neverd_python_libdir}")
