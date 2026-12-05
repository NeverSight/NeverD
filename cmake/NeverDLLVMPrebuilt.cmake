# NeverDLLVMPrebuilt.cmake — fetch a prebuilt NeverD LLVM package.
#
# Downloads the host package produced by the NeverSight/llvm-project
# "NeverD LLVM Release" workflow (.github/workflows/neverd-release.yml),
# verifies its SHA256, extracts it into a user cache, and points LLVM_DIR at
# the extracted lib/cmake/llvm. The root CMakeLists then proceeds with the
# normal find_package(LLVM CONFIG) path — no local LLVM compile needed.
#
# Published hosts:
#   macOS arm64   -> neverd-llvm-macos-arm64.tar.xz
#   Linux x86_64 -> neverd-llvm-linux-x86_64.tar.xz
#   Windows x64  -> neverd-llvm-windows-x64.zip
#
# Enable with -DNEVERD_LLVM_PREBUILT=ON. Tunable cache variables:
#   NEVERD_LLVM_PREBUILT_REPO      owner/repo hosting the releases
#   NEVERD_LLVM_PREBUILT_TAG       release tag to pull
#   NEVERD_LLVM_PREBUILT_BASE_URL  override base URL (mirror); empty = GitHub
#   NEVERD_LLVM_PREBUILT_SHA256    override the archive hash; empty = use the
#                                  digests pinned below, or the published
#                                  .sha256 for a tag they do not cover
#   NEVERD_LLVM_PREBUILT_CACHE_DIR where packages are cached/extracted

set(NEVERD_LLVM_PREBUILT_REPO "NeverSight/llvm-project"
    CACHE STRING "GitHub owner/repo that hosts the prebuilt LLVM releases")
set(NEVERD_LLVM_PREBUILT_TAG "neverd-llvm-v23.0.0-r26"
    CACHE STRING "Release tag of the prebuilt LLVM package to download")
set(NEVERD_LLVM_PREBUILT_BASE_URL ""
    CACHE STRING "Override the release base URL (advanced/mirror). Empty = GitHub releases")
set(NEVERD_LLVM_PREBUILT_SHA256 ""
    CACHE STRING "Override the expected SHA256 of the archive. Empty = use the pinned digest")

# The revisioned tag, exact fork commit, and these three digests together name
# one package set. Pinning all of them here ties a NeverD revision to the LLVM
# build it was written against instead of trusting a mutable release name.
#
# Publish a new -rN tag and refresh the commit plus all three digests together.
# A stale entry stops configure at the source boundary instead of resurfacing
# later as a header or behavior the older package happened not to contain.
set(NEVERD_LLVM_PREBUILT_PINNED_TAG "neverd-llvm-v23.0.0-r26")
set(NEVERD_LLVM_PREBUILT_PINNED_COMMIT
    "65dfb048a7a42ff153d13800f8ce8448113b4a2a")
set(_NEVERD_LLVM_PIN_LINUX_X86_64
    "0f9d2676c70b976e03ff5e60e84dd0277fcdb1b69c26d4d47e5cfc1e9a7859a1")
set(_NEVERD_LLVM_PIN_MACOS_ARM64
    "2fbc533d0cca99e4170341bad532f86723cfe4e7961ba5b19f3aaa69dfaeb890")
set(_NEVERD_LLVM_PIN_WINDOWS_X64
    "979d5c11f316c730d4e76c89d5f5c54cdc3f76974f5f7bab30f7fb096a63381c")

# CMake preserves cache values across source upgrades. Move old default build
# trees to the current qualified package unless
# the caller supplied an explicit digest. Other custom tags remain caller-owned.
if((NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r1" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r2" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r3" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r4" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r5" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r6" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r7" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r8" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r9" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r10" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r11" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r12" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r13" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r14" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r15" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r16" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r17" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r18" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r19" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r20" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r21" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r22" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r23" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r24" OR
    NEVERD_LLVM_PREBUILT_TAG STREQUAL "neverd-llvm-v23.0.0-r25") AND
   NOT NEVERD_LLVM_PREBUILT_SHA256)
  message(STATUS
    "NeverD prebuilt LLVM: migrating previous default package to "
    "${NEVERD_LLVM_PREBUILT_PINNED_TAG}")
  set(NEVERD_LLVM_PREBUILT_TAG "${NEVERD_LLVM_PREBUILT_PINNED_TAG}"
      CACHE STRING "Release tag of the prebuilt LLVM package to download" FORCE)
endif()
if(DEFINED ENV{HOME} AND NOT "$ENV{HOME}" STREQUAL "")
  set(_neverd_llvm_default_cache "$ENV{HOME}/.cache/neverd-llvm")
elseif(DEFINED ENV{USERPROFILE} AND NOT "$ENV{USERPROFILE}" STREQUAL "")
  set(_neverd_llvm_default_cache "$ENV{USERPROFILE}/.cache/neverd-llvm")
else()
  set(_neverd_llvm_default_cache "${CMAKE_BINARY_DIR}/.cache/neverd-llvm")
endif()
set(NEVERD_LLVM_PREBUILT_CACHE_DIR "${_neverd_llvm_default_cache}"
    CACHE PATH "Where downloaded/extracted prebuilt LLVM packages are cached")
unset(_neverd_llvm_default_cache)

function(_neverd_resolve_prebuilt_llvm_package
         out_platform out_arch out_pkg out_archive)
  set(_host_os "${CMAKE_HOST_SYSTEM_NAME}")

  if(_host_os STREQUAL "Darwin")
    if(CMAKE_OSX_ARCHITECTURES)
      list(LENGTH CMAKE_OSX_ARCHITECTURES _arch_count)
      if(_arch_count GREATER 1)
        message(FATAL_ERROR
          "NEVERD_LLVM_PREBUILT does not support universal builds "
          "(CMAKE_OSX_ARCHITECTURES='${CMAKE_OSX_ARCHITECTURES}'). Pick a "
          "single architecture or build the LLVM fork locally.")
      endif()
      list(GET CMAKE_OSX_ARCHITECTURES 0 _processor)
    else()
      set(_processor "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()
    string(TOLOWER "${_processor}" _processor)

    if(_processor MATCHES "^(arm64|aarch64)$")
      set(_platform "macos")
      set(_arch "arm64")
      set(_pkg "neverd-llvm-macos-arm64")
      set(_archive "tar.xz")
    else()
      message(FATAL_ERROR
        "NEVERD_LLVM_PREBUILT only publishes arm64 macOS packages; host "
        "architecture is '${_processor}'. Build the LLVM fork locally instead.")
    endif()
  elseif(_host_os STREQUAL "Linux")
    string(TOLOWER "${CMAKE_HOST_SYSTEM_PROCESSOR}" _processor)
    if(_processor MATCHES "^(x86_64|amd64|x64)$")
      set(_platform "linux")
      set(_arch "x86_64")
      set(_pkg "neverd-llvm-linux-x86_64")
      set(_archive "tar.xz")
    else()
      message(FATAL_ERROR
        "NEVERD_LLVM_PREBUILT only publishes x86_64 Linux packages; host "
        "architecture is '${_processor}'. Build the LLVM fork locally instead.")
    endif()
  elseif(_host_os STREQUAL "Windows")
    string(TOLOWER "${CMAKE_HOST_SYSTEM_PROCESSOR}" _processor)
    if(_processor MATCHES "^(x86_64|amd64|x64)$")
      set(_platform "windows")
      set(_arch "x64")
      set(_pkg "neverd-llvm-windows-x64")
      set(_archive "zip")
    else()
      message(FATAL_ERROR
        "NEVERD_LLVM_PREBUILT only publishes x64 Windows packages; host "
        "architecture is '${_processor}'. Build the LLVM fork locally instead.")
    endif()
  else()
    message(FATAL_ERROR
      "NEVERD_LLVM_PREBUILT does not publish packages for host OS "
      "'${_host_os}'. Build the LLVM fork locally instead.")
  endif()

  set(${out_platform} "${_platform}" PARENT_SCOPE)
  set(${out_arch} "${_arch}" PARENT_SCOPE)
  set(${out_pkg} "${_pkg}" PARENT_SCOPE)
  set(${out_archive} "${_archive}" PARENT_SCOPE)
endfunction()

# The pinned digest for a package, or empty when the requested tag is not the
# one the pins describe.  A caller that overrode the tag is asking for a build
# this file makes no claim about, so its archive is verified against the
# checksum published beside it instead.
function(_neverd_pinned_llvm_sha256 out_sha pkg)
  set(_sha "")
  if(NEVERD_LLVM_PREBUILT_TAG STREQUAL NEVERD_LLVM_PREBUILT_PINNED_TAG)
    if(pkg STREQUAL "neverd-llvm-linux-x86_64")
      set(_sha "${_NEVERD_LLVM_PIN_LINUX_X86_64}")
    elseif(pkg STREQUAL "neverd-llvm-macos-arm64")
      set(_sha "${_NEVERD_LLVM_PIN_MACOS_ARM64}")
    elseif(pkg STREQUAL "neverd-llvm-windows-x64")
      set(_sha "${_NEVERD_LLVM_PIN_WINDOWS_X64}")
    endif()
  endif()
  string(TOLOWER "${_sha}" _sha)
  set(${out_sha} "${_sha}" PARENT_SCOPE)
endfunction()

# The digest of the archive an extracted tree came from.  Caches written before
# the stamp existed fall back to hashing that archive, so an install that is
# already current is not made to download the same bytes again to prove it.
function(_neverd_cached_llvm_sha256 out_sha stamp_path archive_path)
  set(_sha "")
  if(EXISTS "${stamp_path}")
    file(READ "${stamp_path}" _sha)
    string(STRIP "${_sha}" _sha)
  elseif(EXISTS "${archive_path}")
    file(SHA256 "${archive_path}" _sha)
  endif()
  string(TOLOWER "${_sha}" _sha)
  set(${out_sha} "${_sha}" PARENT_SCOPE)
endfunction()

function(_neverd_validate_prebuilt_llvm_buildinfo prefix expected_commit)
  if(NOT expected_commit)
    return()
  endif()

  set(_buildinfo "${prefix}/BUILDINFO.txt")
  if(NOT EXISTS "${_buildinfo}")
    message(FATAL_ERROR
      "NeverD prebuilt LLVM package is missing BUILDINFO.txt: ${prefix}")
  endif()

  file(STRINGS "${_buildinfo}" _commit_lines REGEX "^llvm_commit: ")
  list(LENGTH _commit_lines _commit_line_count)
  if(NOT _commit_line_count EQUAL 1)
    message(FATAL_ERROR
      "NeverD prebuilt LLVM BUILDINFO.txt must contain exactly one "
      "llvm_commit entry: ${_buildinfo}")
  endif()
  list(GET _commit_lines 0 _commit_line)
  string(REGEX REPLACE "^llvm_commit: " "" _actual_commit "${_commit_line}")
  string(TOLOWER "${_actual_commit}" _actual_commit)
  string(LENGTH "${_actual_commit}" _actual_commit_length)
  if(NOT _actual_commit_length EQUAL 40 OR
     NOT _actual_commit MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR
      "NeverD prebuilt LLVM BUILDINFO.txt has an invalid llvm_commit: "
      "'${_actual_commit}'")
  endif()
  if(NOT _actual_commit STREQUAL expected_commit)
    message(FATAL_ERROR
      "NeverD prebuilt LLVM BUILDINFO LLVM commit mismatch\n"
      "  expected: ${expected_commit}\n  actual:   ${_actual_commit}")
  endif()
endfunction()

function(neverd_fetch_prebuilt_llvm)
  _neverd_resolve_prebuilt_llvm_package(
    _platform _arch _pkg _archive_extension)

  set(_tag "${NEVERD_LLVM_PREBUILT_TAG}")
  set(_root "${NEVERD_LLVM_PREBUILT_CACHE_DIR}/${_tag}/${_arch}")
  set(_prefix "${_root}/${_pkg}")
  set(_cfg "${_prefix}/lib/cmake/llvm/LLVMConfig.cmake")
  set(_archive_name "${_pkg}.${_archive_extension}")
  set(_archive_path "${_root}/${_archive_name}")
  set(_stamp_path "${_root}/${_archive_name}.stamp")
  set(_expected_commit "")
  if(_tag STREQUAL NEVERD_LLVM_PREBUILT_PINNED_TAG)
    set(_expected_commit "${NEVERD_LLVM_PREBUILT_PINNED_COMMIT}")
  endif()

  # Knowing the digest before reaching the network is what lets a cache hit be
  # checked without one, and what turns a republished tag into a mismatch the
  # configure reports rather than a stale package it silently keeps using.
  if(NEVERD_LLVM_PREBUILT_SHA256)
    string(STRIP "${NEVERD_LLVM_PREBUILT_SHA256}" _expected)
    string(TOLOWER "${_expected}" _expected)
    set(_expected_source "NEVERD_LLVM_PREBUILT_SHA256")
  else()
    _neverd_pinned_llvm_sha256(_expected "${_pkg}")
    set(_expected_source "the digest pinned in cmake/NeverDLLVMPrebuilt.cmake")
  endif()

  set(_reuse_cache OFF)
  if(EXISTS "${_cfg}")
    if(_expected)
      _neverd_cached_llvm_sha256(_cached "${_stamp_path}" "${_archive_path}")
      if(_cached STREQUAL "${_expected}")
        set(_reuse_cache ON)
      elseif(_cached)
        message(STATUS
          "NeverD prebuilt LLVM: cached ${_archive_name} is ${_cached} but "
          "${_expected} is expected; refetching")
      else()
        message(STATUS
          "NeverD prebuilt LLVM: cached ${_archive_name} records no digest; "
          "refetching")
      endif()
    else()
      set(_reuse_cache ON)
    endif()
  endif()

  if(_reuse_cache)
    message(STATUS "NeverD prebuilt LLVM: reusing cached ${_prefix}")
  else()
    if(NEVERD_LLVM_PREBUILT_BASE_URL)
      set(_base "${NEVERD_LLVM_PREBUILT_BASE_URL}")
    else()
      set(_base "https://github.com/${NEVERD_LLVM_PREBUILT_REPO}/releases/download/${_tag}")
    endif()

    set(_archive_url "${_base}/${_archive_name}")
    set(_sha_url "${_archive_url}.sha256")

    file(MAKE_DIRECTORY "${_root}")

    message(STATUS "NeverD prebuilt LLVM: downloading ${_archive_url}")
    file(DOWNLOAD "${_archive_url}" "${_archive_path}"
      SHOW_PROGRESS STATUS _download_status TLS_VERIFY ON)
    list(GET _download_status 0 _download_code)
    if(NOT _download_code EQUAL 0)
      list(GET _download_status 1 _download_message)
      file(REMOVE "${_archive_path}")
      message(FATAL_ERROR
        "Failed to download ${_archive_url}: ${_download_message}\n"
        "Check NEVERD_LLVM_PREBUILT_TAG (='${_tag}') and that the asset exists.")
    endif()

    if(NOT _expected)
      set(_sha_file "${_root}/${_archive_name}.sha256")
      file(DOWNLOAD "${_sha_url}" "${_sha_file}"
        STATUS _checksum_download_status TLS_VERIFY ON)
      list(GET _checksum_download_status 0 _checksum_download_code)
      if(NOT _checksum_download_code EQUAL 0)
        file(REMOVE "${_archive_path}")
        message(FATAL_ERROR
          "Downloaded the archive but failed to fetch its checksum ${_sha_url}. "
          "Pin it manually with -DNEVERD_LLVM_PREBUILT_SHA256=<hash>.")
      endif()
      file(READ "${_sha_file}" _sha_contents)
      string(STRIP "${_sha_contents}" _sha_contents)
      string(REGEX MATCH "^[0-9a-fA-F]+" _expected "${_sha_contents}")
      set(_expected_source "the checksum published beside the archive")
    endif()

    string(TOLOWER "${_expected}" _expected)
    string(LENGTH "${_expected}" _expected_length)
    if(NOT _expected_length EQUAL 64 OR NOT _expected MATCHES "^[0-9a-f]+$")
      file(REMOVE "${_archive_path}")
      message(FATAL_ERROR
        "Invalid SHA256 for ${_archive_name}: expected 64 hexadecimal "
        "characters, got '${_expected}'.")
    endif()

    file(SHA256 "${_archive_path}" _actual)
    string(TOLOWER "${_actual}" _actual)
    if(NOT _actual STREQUAL _expected)
      file(REMOVE "${_archive_path}")
      message(FATAL_ERROR
        "SHA256 mismatch for ${_archive_name}\n"
        "  expected: ${_expected}\n  actual:   ${_actual}\n"
        "The expectation came from ${_expected_source}. Do not trust or "
        "repin unexpected bytes. If this is an intentional LLVM rebuild, "
        "publish a new -rN tag and update its commit plus all three archive "
        "pins in cmake/NeverDLLVMPrebuilt.cmake together.")
    endif()
    message(STATUS "NeverD prebuilt LLVM: checksum OK (${_actual})")

    file(REMOVE_RECURSE "${_prefix}")
    message(STATUS "NeverD prebuilt LLVM: extracting into ${_root}")
    file(ARCHIVE_EXTRACT INPUT "${_archive_path}" DESTINATION "${_root}")

    if(NOT EXISTS "${_cfg}")
      message(FATAL_ERROR
        "Extraction did not produce ${_cfg}; the package layout may have changed.")
    endif()
  endif()

  _neverd_validate_prebuilt_llvm_buildinfo("${_prefix}" "${_expected_commit}")
  if(_reuse_cache AND _expected AND NOT EXISTS "${_stamp_path}")
    # Identify a verified cache even after its archive is removed to reclaim
    # space. A tag without a source pin remains an assumption and gets no stamp.
    file(WRITE "${_stamp_path}" "${_expected}\n")
  elseif(NOT _reuse_cache)
    file(WRITE "${_stamp_path}" "${_actual}\n")
  endif()

  set(LLVM_DIR "${_prefix}/lib/cmake/llvm"
      CACHE PATH "Set by NEVERD_LLVM_PREBUILT" FORCE)
  set(LLVM_DIR "${_prefix}/lib/cmake/llvm" PARENT_SCOPE)
  message(STATUS "NeverD prebuilt LLVM: LLVM_DIR=${_prefix}/lib/cmake/llvm")
endfunction()
