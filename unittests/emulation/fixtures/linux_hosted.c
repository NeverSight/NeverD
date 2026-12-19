//===- linux_hosted.c - A C library program for the host's interpreter ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// An ordinary C library program, linked for lazy binding, that the host's
/// own dynamic linker and C library load inside the guest: stdio over the
/// declared pipes, a ptrace anti-debugging check and argv.
///
//===----------------------------------------------------------------------===//
#include <stdio.h>
#include <string.h>
#include <sys/ptrace.h>

int main(int argc, char **argv) {
  // Not traced yet, so the first request succeeds and the second fails.
  if (ptrace(PTRACE_TRACEME, 0, 0, 0) != 0 ||
      ptrace(PTRACE_TRACEME, 0, 0, 0) != -1)
    return 3;
  char Line[64];
  if (!fgets(Line, sizeof Line, stdin))
    return 2;
  Line[strcspn(Line, "\n")] = 0;
  unsigned Sum = 0;
  for (size_t I = 0; Line[I]; ++I)
    Sum = Sum * 31 + (unsigned char)Line[I];
  printf("%s %zu %08x %s\n", argv[0], strlen(Line), Sum,
         argc > 1 ? argv[1] : "-");
  return 0;
}
