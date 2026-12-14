// x86 intrinsics whose C name exists only in MSVC's <intrin.h>; included by
// both C renderers. For a GCC or Clang target, write the
// instruction as an inline asm statement instead.  Each takes no operand and
// produces no value.
G(Intrinsic::Hlt, "hlt")
G(Intrinsic::Cli, "cli")
G(Intrinsic::Sti, "sti")
G(Intrinsic::Swapgs, "swapgs")
