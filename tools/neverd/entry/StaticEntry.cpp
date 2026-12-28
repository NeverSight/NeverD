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
/// table of pointers it was linked with, more than a hundred pages, each of
/// which the kernel makes when it is first written to. The first code asks for
/// all of them at once, which takes the kernel little more than half as long. A
/// kernel that cannot (before Linux 5.14) makes them one by one as before. Then
/// it applies the linker's packed table of these words, word by word where the
/// C library would look at every bit, and goes on to the C library's start-up
/// code, for which it leaves that table empty.
///
/// The program's code and constant data are linked at the boundaries of large
/// pages. The first code asks for them there too: where the file system keeps a
/// file in pages of that size, a page that is not in memory yet is then read
/// as part of a large one, and this and every later run map it by one entry
/// in place of up to five hundred. Elsewhere nothing changes.
///
/// No thread is set up when that runs, and nothing is relocated: it reads no
/// table of its own, calls no library and guards no stack frame.
///
//===----------------------------------------------------------------------===//

#include <elf.h>
#include <malloc.h>
#include <sys/syscall.h>

extern "C" {

/// The program's own file header, where the linker placed it.
extern const char __ehdr_start[] __attribute__((visibility("hidden")));

/// Asks for the pages of the program loaded at \p Base: those written to while
/// it starts at once, code and constant data in large ones. Returns its table
/// of the dynamic linker's facts, or null.
static inline Elf64_Dyn *advisePages(unsigned long Base) {
  constexpr unsigned long PageBytes = 4096;
  constexpr unsigned long LargePageBytes = 512 * PageBytes;
  constexpr long HugePage = 14; // MADV_HUGEPAGE
  // MADV_POPULATE_WRITE, which the C library's headers may not know yet.
  constexpr long PopulateWrite = 23;
  Elf64_Dyn *Dynamic = nullptr;
  const auto *Header = reinterpret_cast<const Elf64_Ehdr *>(Base);
  const auto *Segment =
      reinterpret_cast<const Elf64_Phdr *>(Base + Header->e_phoff);
  for (unsigned I = 0; I != Header->e_phnum; ++I, ++Segment) {
    if (Segment->p_type == PT_DYNAMIC)
      Dynamic = reinterpret_cast<Elf64_Dyn *>(Base + Segment->p_vaddr);
    if (Segment->p_type != PT_LOAD)
      continue;
    long Advice = PopulateWrite;
    if (!(Segment->p_flags & PF_W)) {
      if (Segment->p_filesz < LargePageBytes)
        continue;
      Advice = HugePage;
    }
    // Of what is written to only what the file holds: most of the rest is for
    // larger programs than the usual one.
    const unsigned long Begin = Base + Segment->p_vaddr;
    const unsigned long First = Begin & -PageBytes;
    const unsigned long End =
        (Begin + Segment->p_filesz + PageBytes - 1) & -PageBytes;
    long Result = SYS_madvise;
    __asm__ volatile("syscall"
                     : "+a"(Result)
                     : "D"(First), "S"(End - First), "d"(Advice)
                     : "rcx", "r11", "memory");
  }
  return Dynamic;
}

/// Adds \p Base to every word that the packed table of relative relocations
/// in \p Dynamic names, and leaves that table empty.
static inline void relocate(unsigned long Base, Elf64_Dyn *Dynamic) {
  // DT_RELR and DT_RELRSZ, which the C library's headers may not know yet.
  constexpr long RelativeTable = 36, RelativeTableBytes = 35;
  const unsigned long *Entry = nullptr;
  Elf64_Dyn *Bytes = nullptr;
  for (; Dynamic && Dynamic->d_tag != DT_NULL; ++Dynamic)
    if (Dynamic->d_tag == RelativeTable)
      Entry =
          reinterpret_cast<const unsigned long *>(Base + Dynamic->d_un.d_ptr);
    else if (Dynamic->d_tag == RelativeTableBytes)
      Bytes = Dynamic;
  if (!Entry || !Bytes)
    return;
  const unsigned long *const End = Entry + Bytes->d_un.d_val / sizeof(*Entry);
  unsigned long *Word = nullptr;
  for (; Entry != End; ++Entry) {
    unsigned long Bits = *Entry;
    if (!(Bits & 1)) {
      Word = reinterpret_cast<unsigned long *>(Base + Bits);
      *Word++ += Base;
      continue;
    }
    // A bit for each of the 63 words that follow the last one.
    for (Bits >>= 1; Bits; Bits &= Bits - 1)
      Word[__builtin_ctzl(Bits)] += Base;
    Word += 63;
  }
  Bytes->d_un.d_val = 0;
}

__attribute__((used, visibility("hidden"))) void neverdPrepareStart() {
  const auto Base = reinterpret_cast<unsigned long>(__ehdr_start);
  relocate(Base, advisePages(Base));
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
        "  call neverdPrepareStart\n"
        "  popq %rdx\n"
        "  popq %rdx\n"
        "  jmp _start\n"
        ".size neverdStart, . - neverdStart\n");
