# Stage the target CPython shared library into the build tree's bin/ before Qt
# and the desktop runtime audit resolve dependencies of a cross-built Linux
# engine. libneverd links libpython, and the distribution libpython has no
# RPATH, so its libz/libexpat would resolve to the system copies while the
# packaged libraries resolve to the bundled copies, which the runtime audit
# reports as conflicts. A private copy whose RUNPATH is the install lib
# directory resolves those dependencies to the bundled libraries instead.
function(neverd_stage_linux_python_library)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CROSSCOMPILING)
    return()
  endif()
  if(NOT NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
    return()
  endif()
  set(_library "")
  foreach(_candidate "${Python3_LIBRARY_RELEASE}" "${Python3_LIBRARY}" "${_Python3_LIBRARY_RELEASE}")
    if(_candidate AND EXISTS "${_candidate}")
      set(_library "${_candidate}")
      break()
    endif()
  endforeach()
  if(NOT _library)
    message(FATAL_ERROR "Cannot stage the target libpython: Python3 library is unknown")
  endif()
  get_filename_component(_real "${_library}" REALPATH)
  get_filename_component(_name "${_real}" NAME)
  set(_bin "${CMAKE_BINARY_DIR}/bin")
  file(MAKE_DIRECTORY "${_bin}")
  file(LOCK "${CMAKE_BINARY_DIR}/.neverd-python-stage.lock" GUARD FUNCTION
    TIMEOUT 120 RESULT_VARIABLE _lock)
  if(NOT _lock EQUAL 0)
    message(FATAL_ERROR "Cannot lock libpython staging: ${_lock}")
  endif()
  # The desktop installer may already have staged this library with the
  # RUNPATH of its install directory. Keep that copy for CLI packaging.
  if(NEVERD_STAGE_PYTHON_FOR_CLI AND EXISTS "${_bin}/${_name}")
    return()
  endif()
  find_program(_patchelf patchelf)
  if(NOT _patchelf)
    message(FATAL_ERROR "patchelf is required to stage libpython for a cross-built Linux package")
  endif()
  if(NEVERD_STAGE_PYTHON_FOR_CLI)
    set(_libdir "$ORIGIN")
  else()
    set(_libdir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}")
  endif()
  set(_tmp "${CMAKE_BINARY_DIR}/.neverd-python-stage")
  file(REMOVE_RECURSE "${_tmp}")
  file(MAKE_DIRECTORY "${_tmp}")
  configure_file("${_real}" "${_tmp}/${_name}" COPYONLY)
  file(CHMOD "${_tmp}/${_name}"
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
  execute_process(COMMAND "${_patchelf}" --set-rpath "${_libdir}" "${_tmp}/${_name}"
    RESULT_VARIABLE _result ERROR_VARIABLE _error)
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "Cannot set the libpython RUNPATH: ${_error}")
  endif()
  execute_process(COMMAND "${_patchelf}" --print-soname "${_tmp}/${_name}"
    OUTPUT_VARIABLE _soname OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  file(RENAME "${_tmp}/${_name}" "${_bin}/${_name}")
  file(REMOVE_RECURSE "${_tmp}")
  # Recreate the SONAME link so the loader finds the staged copy by its NEEDED name.
  if(_soname AND NOT _soname STREQUAL _name)
    file(REMOVE "${_bin}/${_soname}")
    file(CREATE_LINK "${_name}" "${_bin}/${_soname}" SYMBOLIC)
  endif()
  message(STATUS "Staged ${_name} in ${_bin} with RUNPATH ${_libdir}")
endfunction()
neverd_stage_linux_python_library()
