# SHA-256 hex helpers and SHA256SUMS lookup for the workbench and update core.
# Hashing reuses NeverDDigest, the support SHA-256 owner.
include_guard(GLOBAL)

function(neverd_add_digest)
  if(TARGET NeverDDigest)
    return()
  endif()
  set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
  if(NOT LLVM_INCLUDE_DIRS)
    find_package(LLVM REQUIRED CONFIG)
  endif()
  add_library(NeverDDigest STATIC
    "${_root}/lib/support/SHA256.cpp"
    "${_root}/lib/support/SHA512.cpp")
  target_include_directories(NeverDDigest PUBLIC
    "${_root}/include"
    ${LLVM_INCLUDE_DIRS})
  target_compile_features(NeverDDigest PUBLIC cxx_std_20)
  llvm_map_components_to_libnames(_neverd_digest_llvm Support TargetParser)
  target_link_libraries(NeverDDigest PUBLIC ${_neverd_digest_llvm})
  set_target_properties(NeverDDigest PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    FOLDER "NeverD/Libraries")
endfunction()

function(neverd_add_checksum)
  if(TARGET NeverDChecksum)
    return()
  endif()
  neverd_add_digest()
  set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
  add_library(NeverDChecksum STATIC "${_root}/lib/support/Checksum.cpp")
  target_include_directories(NeverDChecksum PUBLIC
    "${_root}/include"
    ${LLVM_INCLUDE_DIRS})
  target_compile_features(NeverDChecksum PUBLIC cxx_std_20)
  target_link_libraries(NeverDChecksum PUBLIC NeverDDigest)
  set_target_properties(NeverDChecksum PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    FOLDER "NeverD/Libraries")
endfunction()
