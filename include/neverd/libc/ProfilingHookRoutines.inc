//===- ProfilingHookRoutines.inc - Compiler -pg profiling hooks -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// PROFILING_HOOK(Format, Arch, Symbol, PoppedBytes)
//
// The routine gcc and clang call under -pg where each function starts, past
// its frame setup (mcount), or as its first instruction (-mfentry's
// __fentry__), by binary format, architecture and symbol name.  The hook
// counts the call arc for gprof from the return addresses it finds in the
// frame, and returns with every register an argument or a result can be in
// as it found them: glibc's saves and restores them around its C body.  The
// program observes nothing of it, and compiling the C with -pg calls it
// again.
//
// PoppedBytes is what the hook pops off its caller's stack before it
// returns: ARM's __gnu_mcount_nc pops the word its caller pushed (`push
// {lr}; bl __gnu_mcount_nc`) back into LR, and returns through IP.
//
// AArch64's _mcount is an ordinary C function, which takes the caller's
// return address in X0 and changes what the convention lets it.
//
//===----------------------------------------------------------------------===//

#ifndef PROFILING_HOOK
#error "define PROFILING_HOOK(Format, Arch, Symbol, PoppedBytes) first"
#endif

PROFILING_HOOK(ELF, X64, "mcount", 0)
PROFILING_HOOK(ELF, X64, "_mcount", 0)
PROFILING_HOOK(ELF, X64, "__fentry__", 0)
PROFILING_HOOK(ELF, X86, "mcount", 0)
PROFILING_HOOK(ELF, X86, "_mcount", 0)
PROFILING_HOOK(ELF, X86, "__fentry__", 0)
PROFILING_HOOK(ELF, ARM, "__gnu_mcount_nc", 4)

#undef PROFILING_HOOK
