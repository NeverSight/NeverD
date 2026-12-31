//===- ArchSupport.h - ISA target support helpers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ISA target support predicates and triple helpers for lift, codegen, and
/// patch.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ARCHSUPPORT_H
#define NEVERD_ARCHSUPPORT_H

#include "neverd/Common.h"

namespace neverd {

inline bool archLiftSupported(Arch A) {
  return A == Arch::X64 || A == Arch::AArch64 || A == Arch::X86 ||
         A == Arch::ARM || isMIPS(A) || isELFIntegerTarget(A);
}

/// Installing code in an existing image needs its fixups and layout writer.
inline bool archFileRewriteSupported(Arch A) {
  return A == Arch::X64 || A == Arch::AArch64 || A == Arch::X86 ||
         A == Arch::ARM;
}

/// Whether the linked backends can emit object code for this architecture.
bool archCodegenSupported(Arch A);

/// Whether every instruction of an \p A image decodes in the one mode the
/// image's bitness gives it.  AArch32 interworks ARM and Thumb code, whose
/// mode each address takes from the image's metadata, so code placed at a new
/// address has no mode until something states one.
constexpr bool archHasSingleInstructionMode(Arch A) { return A != Arch::ARM; }

/// Whether \p A stores a multi-byte value least significant byte first.  The
/// MIPS admits both byte orders; EVM memory is big-endian.
constexpr bool archLittleEndian(Arch A) {
  return A == Arch::X64 || A == Arch::AArch64 || A == Arch::X86 ||
         A == Arch::ARM || A == Arch::SBF || A == Arch::MIPS32EL ||
         A == Arch::MIPS64EL || A == Arch::MIPS64N32EL ||
         A == Arch::MIPS64O32EL || A == Arch::MIPS64EABIEL || isRISCV(A) ||
         A == Arch::PPC32LE || A == Arch::PPC64LE || A == Arch::PPC64LEELFv1 ||
         isXtensa(A) || isAVR(A);
}

inline bool archMachOPatchSupported(Arch A) {
  return archFileRewriteSupported(A);
}

inline bool archCOFFPatchSupported(Arch A) {
  return archFileRewriteSupported(A);
}

inline bool archELFPatchSupported(Arch A) {
  return archFileRewriteSupported(A);
}

constexpr uint64_t kPageSize4K = 0x1000;
constexpr uint64_t kPageSize16K = 0x4000;
constexpr uint64_t kSyntheticStackAlignment = 16;
/// m68k System V stack, 32-bit integer and pointer alignment in bytes.
constexpr uint64_t kM68KABIAlignment = 2;
/// The widest atomic access a target performs, a 16-byte compare-and-swap:
/// the most alignment an atomically accessed image object needs in C.
constexpr uint64_t kMaxAtomicAccessBytes = 16;

/// The stack register plus this bias names the ABI's aligned stack top.
/// Machine offsets, including incoming arguments, remain register-relative.
constexpr int64_t stackPointerBias(Arch A) {
  return A == Arch::SPARC64 ? 2047 : 0;
}

/// Residue of the ABI entry stack pointer modulo the synthetic stack alignment.
/// x86-64 includes the pushed return address.  i386 enters at 12 mod 16 under
/// the System V psABI, which aligns the stack to sixteen at a call, and on
/// Darwin: code its compilers build keeps a vector there with movaps.  Windows
/// aligns it to four, which any residue keeps. At a process entry the stack
/// top is aligned, not necessarily its register representation.
constexpr uint64_t
syntheticEntryStackResidue(Arch A, BinaryFormat Fmt = BinaryFormat::Unknown,
                           StackEntryKind Kind = StackEntryKind::Call) {
  if (const auto Bias = stackPointerBias(A))
    return static_cast<uint64_t>(-Bias) & (kSyntheticStackAlignment - 1);
  if (Kind == StackEntryKind::ProcessEntry)
    return 0;
  if (A == Arch::X64)
    return 8;
  return A == Arch::X86 &&
                 (Fmt == BinaryFormat::MachO || Fmt == BinaryFormat::ELF)
             ? 12
             : 0;
}

/// The alignment the ABI guarantees the entry stack pointer.  ARM AAPCS
/// promises eight bytes at a public interface.  i386 promises sixteen on
/// Darwin and at a System V process entry, and only four to a function
/// Windows or Linux code calls.  The synthetic buffer's larger alignment is
/// no such guarantee.
constexpr uint64_t
guaranteedEntryStackAlignment(Arch A, BinaryFormat Fmt,
                              StackEntryKind Kind = StackEntryKind::Call) {
  if (A == Arch::M68K)
    return kM68KABIAlignment;
  // EABI keeps the stack aligned to eight bytes, as o32 does.
  if (A == Arch::ARM || isMIPSO32(A) || isMIPSEABI(A))
    return 8;
  if (isMIPS64(A) || isRISCV(A) || isPowerPC(A) || A == Arch::SPARC64 ||
      A == Arch::SPU || isXtensa(A))
    return 16;
  if (A == Arch::SPARC32)
    return 8;
  if (A == Arch::AArch64 || A == Arch::X64)
    return 16;
  if (A == Arch::X86 &&
      (Fmt == BinaryFormat::MachO || Kind == StackEntryKind::ProcessEntry))
    return 16;
  return 4;
}

inline uint64_t elfPageSize(Arch A) {
  return (A == Arch::AArch64) ? kPageSize16K : kPageSize4K;
}

inline uint64_t machoPageSize(Arch A) {
  return (A == Arch::AArch64) ? kPageSize16K : kPageSize4K;
}

inline uint64_t defaultPageSize(Arch A, BinaryFormat Fmt) {
  if (Fmt == BinaryFormat::MachO)
    return machoPageSize(A);
  if (Fmt == BinaryFormat::ELF)
    return elfPageSize(A);
  return kPageSize4K;
}

/// Resolve the LLVM target triple for a given architecture and binary format.
inline const char *getTriple(Arch A, BinaryFormat Fmt) {
  if (Fmt == BinaryFormat::COFF) {
    switch (A) {
    case Arch::X64:
      return "x86_64-pc-windows-msvc";
    case Arch::X86:
      return "i686-pc-windows-msvc";
    case Arch::AArch64:
      return "aarch64-pc-windows-msvc";
    case Arch::ARM:
      return "thumbv7-pc-windows-msvc";
    default:
      return nullptr;
    }
  }
  if (Fmt == BinaryFormat::MachO) {
    switch (A) {
    case Arch::X64:
      return "x86_64-apple-macos14.0";
    case Arch::X86:
      return "i386-apple-darwin";
    case Arch::AArch64:
      return "arm64-apple-macos14.0";
    case Arch::ARM:
      return "arm-apple-darwin";
    default:
      return nullptr;
    }
  }
  switch (A) {
  case Arch::X64:
    return "x86_64-unknown-linux-gnu";
  case Arch::X86:
    return "i386-unknown-linux-gnu";
  case Arch::AArch64:
    return "aarch64-unknown-linux-gnu";
  case Arch::ARM:
    return "arm-unknown-linux-gnueabihf";
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple)                             \
  case Arch::Name:                                                             \
    return Triple;
#include "neverd/MIPSTargets.def"
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)                    \
  case Arch::Name:                                                             \
    return Spelling "-unknown-linux-gnu";
#define NEVERD_ELF_INTEGER_BUILTIN_TARGET(Name, Spelling)                      \
  case Arch::Name:                                                             \
    return nullptr;
#include "neverd/ELFIntegerTargets.def"
  default:
    return nullptr;
  }
}

inline const char *llvmEmitTriple(Arch A,
                                  BinaryFormat Fmt = BinaryFormat::ELF) {
  return getTriple(A, Fmt);
}

inline const char *llvmCodegenTriple(Arch A,
                                     BinaryFormat Fmt = BinaryFormat::MachO) {
  return getTriple(A, Fmt);
}

} // namespace neverd

#endif // NEVERD_ARCHSUPPORT_H
