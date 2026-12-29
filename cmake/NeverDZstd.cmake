# Take Zstandard from the system as an archive where it has one that a shared
# library may contain. LLVM takes the shared library otherwise: every program
# that starts then loads it, and one without a dynamic linker
# (NeverDStaticEntry.cmake) cannot use it. Include this before LLVM, whose own
# option keeps a value given to it.
include_guard(GLOBAL)

if(NOT UNIX OR APPLE OR DEFINED CACHE{LLVM_USE_STATIC_ZSTD})
  return()
endif()
find_library(NEVERD_ZSTD_ARCHIVE NAMES zstd_static libzstd.a)
mark_as_advanced(NEVERD_ZSTD_ARCHIVE)
if(NEVERD_ZSTD_ARCHIVE)
  include(CheckCXXSourceCompiles)
  set(CMAKE_REQUIRED_FLAGS -fPIC)
  set(CMAKE_REQUIRED_LINK_OPTIONS -shared)
  set(CMAKE_REQUIRED_LIBRARIES "${NEVERD_ZSTD_ARCHIVE}")
  check_cxx_source_compiles("
      #include <cstddef>
      extern \"C\" std::size_t ZSTD_compress(void *, std::size_t, const void *,
                                             std::size_t, int);
      extern \"C\" std::size_t ZSTD_decompress(void *, std::size_t,
                                               const void *, std::size_t);
      std::size_t both(void *To, const void *From, std::size_t Size) {
        return ZSTD_compress(To, Size, From, Size, 1) +
               ZSTD_decompress(To, Size, From, Size);
      }"
    NEVERD_ZSTD_ARCHIVE_IN_SHARED_LIBRARY)
  unset(CMAKE_REQUIRED_FLAGS)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  unset(CMAKE_REQUIRED_LIBRARIES)
  if(NEVERD_ZSTD_ARCHIVE_IN_SHARED_LIBRARY)
    set(LLVM_USE_STATIC_ZSTD ON CACHE BOOL "Use static version of zstd. Can be TRUE, FALSE")
    message(STATUS "NeverD zstd: ${NEVERD_ZSTD_ARCHIVE}")
  endif()
endif()
