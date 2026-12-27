# What an ELF program costs every process that starts it: the libraries the
# dynamic linker loads for it and the relocations it applies to them.

include_guard(GLOBAL)

# Relative relocations, nearly all of libneverd's and of the CLI's, are packed
# into a bitmap (DT_RELR) that the dynamic linker applies without reading 24
# bytes for each: the table shrinks from megabytes to kilobytes, and so does
# what every process maps of it. glibc applies the packed form from 2.36, and
# the binary then needs GLIBC_ABI_DT_RELR by name; the linkers that write it
# are GNU ld 2.38 and lld 15. The probe runs a program whose pointer only a
# packed relocation sets, so a C library that would leave it unset keeps the
# old table.
if(UNIX AND NOT APPLE AND NOT CMAKE_CROSSCOMPILING)
  include(CheckCXXSourceRuns)
  set(CMAKE_REQUIRED_FLAGS "-fPIE")
  set(CMAKE_REQUIRED_LINK_OPTIONS "-pie" "LINKER:-z,pack-relative-relocs")
  check_cxx_source_runs("
      static int Value;
      static int *Pointer = &Value;
      int main() { return Pointer == &Value ? 0 : 1; }"
    NEVERD_LINKER_PACKS_RELATIVE_RELOCATIONS)
  unset(CMAKE_REQUIRED_FLAGS)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
endif()

# Links `target` so that a process that starts it loads only the libraries it
# calls and applies packed relocations. A component names a library for one of
# its objects, and a program that takes other objects of the component would
# otherwise load the library all the same.
function(neverd_shorten_elf_start target)
  if(UNIX AND NOT APPLE)
    target_link_options(${target} PRIVATE "LINKER:--as-needed")
    if(NEVERD_LINKER_PACKS_RELATIVE_RELOCATIONS)
      target_link_options(${target} PRIVATE "LINKER:-z,pack-relative-relocs")
    endif()
  endif()
endfunction()
