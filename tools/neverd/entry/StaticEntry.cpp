//===- StaticEntry.cpp - What only a static light entry has ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The first code of a light entry linked as a static position-independent
/// program (cmake/NeverDStaticEntry.cmake), and what keeps the C library's
/// allocator out of it.
///
/// Such a program relocates itself before anything else: it writes to every
/// table of pointers it was linked with, hundreds of pages, each of which the
/// kernel makes when it is first written to. The first code asks for all of
/// them at once, which takes the kernel little more than half as long, and
/// goes on to the C library's start-up code. A kernel that cannot (before
/// Linux 5.14) makes them one by one as before.
///
/// The program's code and constant data are linked at the boundaries of large
/// pages. The first code asks for them there too: where the file system keeps a
/// file in pages of that size, a page that is not in memory yet is then read
/// as part of a large one, and this and every later run map it by one entry
/// in place of up to five hundred. Elsewhere nothing changes.
///
/// Nothing is relocated and no thread is set up when that runs: it reads no
/// table of its own, calls no library and guards no stack frame.
///
//===----------------------------------------------------------------------===//

#include <elf.h>
#include <malloc.h>
#include <sys/syscall.h>

extern "C" {

/// The program's own file header, where the linker placed it.
extern const char __ehdr_start[] __attribute__((visibility("hidden")));

__attribute__((used, visibility("hidden"))) void neverdAdvisePages() {
  constexpr unsigned long PageBytes = 4096;
  constexpr unsigned long LargePageBytes = 512 * PageBytes;
  constexpr long HugePage = 14; // MADV_HUGEPAGE
  // MADV_POPULATE_WRITE, which the C library's headers may not know yet.
  constexpr long PopulateWrite = 23;
  const auto *Header = reinterpret_cast<const Elf64_Ehdr *>(__ehdr_start);
  const auto *Segment =
      reinterpret_cast<const Elf64_Phdr *>(__ehdr_start + Header->e_phoff);
  for (unsigned I = 0; I != Header->e_phnum; ++I, ++Segment) {
    long Advice;
    if (Segment->p_type == PT_GNU_RELRO)
      // What is written to while the program starts, and only read afterwards.
      Advice = PopulateWrite;
    else if (Segment->p_type == PT_LOAD && !(Segment->p_flags & PF_W) &&
             Segment->p_memsz >= LargePageBytes)
      Advice = HugePage;
    else
      continue;
    const auto Begin =
        reinterpret_cast<unsigned long>(__ehdr_start) + Segment->p_vaddr;
    const unsigned long First = Begin & -PageBytes;
    const unsigned long End =
        (Begin + Segment->p_memsz + PageBytes - 1) & -PageBytes;
    long Result = SYS_madvise;
    __asm__ volatile("syscall"
                     : "+a"(Result)
                     : "D"(First), "S"(End - First), "d"(Advice)
                     : "rcx", "r11", "memory");
  }
}

/// How much the C library's allocator holds, which LLVM can print: nothing,
/// for the program uses another. The library's own answer to it is the one
/// thing that would link that allocator beside the one in use.
#if __GLIBC_PREREQ(2, 33)
struct mallinfo2 mallinfo2() noexcept { return {}; }
#else
struct mallinfo mallinfo() noexcept { return {}; }
#endif
}

// The kernel's stack pointer is aligned to sixteen bytes, and what it leaves
// in RDX is the start-up code's to read.
__asm__(".text\n"
        ".globl neverdStart\n"
        ".hidden neverdStart\n"
        ".type neverdStart, @function\n"
        "neverdStart:\n"
        "  xorl %ebp, %ebp\n"
        "  pushq %rdx\n"
        "  pushq %rdx\n"
        "  call neverdAdvisePages\n"
        "  popq %rdx\n"
        "  popq %rdx\n"
        "  jmp _start\n"
        ".size neverdStart, . - neverdStart\n");
