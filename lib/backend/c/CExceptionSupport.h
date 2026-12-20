//===- CExceptionSupport.h - Targets of the C exception support -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Where the C exception support library (resources/c-support) implements
/// neverd_eh_invoke, which C that enters landing pads calls.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CEXCEPTIONSUPPORT_H
#define NEVERD_LIB_BACKEND_C_CEXCEPTIONSUPPORT_H

#include "neverd/Common.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/loader/ExceptionPersonality.h"

#include "llvm/ADT/StringRef.h"

#include <set>
#include <string>

namespace neverd {

/// Whether the support library implements neverd_eh_invoke for C built for
/// \p Target in \p Format: with the DWARF unwinder on ELF and Mach-O for the
/// x86-64 System V and AArch64 ABIs and on ELF for the i386 System V ABI,
/// with ARM's EHABI unwinder for 32-bit ARM ELF, and for x64 Windows with
/// GCC's SEH-based unwinder (MinGW-w64). C for another target cannot enter a
/// landing pad (cExceptionSupportGap).
inline bool hasCExceptionSupport(Arch Target, BinaryFormat Format) {
  switch (Format) {
  case BinaryFormat::ELF:
    return Target == Arch::X64 || Target == Arch::AArch64 ||
           Target == Arch::X86 || Target == Arch::ARM;
  case BinaryFormat::MachO:
    return Target == Arch::X64 || Target == Arch::AArch64;
  case BinaryFormat::COFF:
    return Target == Arch::X64;
  default:
    return false;
  }
}

/// A separate native frame calls __dmd_personality_v0 directly.
inline constexpr int kDmdNativeProfile = 4;

/// How C built for \p Target in \p Format enters a \p Personality pad.
/// Profiles 1-3 name neverd_eh_pad.personality values for neverd_eh_invoke
/// (GXX, GCC and Rust). DMD uses kDmdNativeProfile.
/// Zero where the C views have no way to enter the pad. On x64
/// Windows MinGW-w64's routines reach those rules through SEH
/// (`__gxx_personality_seh0`, `__gcc_personality_seh0`), as Rust's
/// windows-gnu std does through rust_eh_personality.
inline int cExceptionPersonalityProfile(ExceptionPersonality Personality,
                                        Arch Target, BinaryFormat Format) {
  if (!hasCExceptionSupport(Target, Format))
    return 0;
  const bool Windows = Format == BinaryFormat::COFF;
  switch (Personality) {
  case ExceptionPersonality::GxxPersonalityV0:
    return Windows ? 0 : 1;
  case ExceptionPersonality::GccPersonalityV0:
    return Windows ? 0 : 2;
  case ExceptionPersonality::GxxPersonalitySEH0:
    return Windows ? 1 : 0;
  case ExceptionPersonality::GccPersonalitySEH0:
    return Windows ? 2 : 0;
  case ExceptionPersonality::RustEhPersonality:
    return 3;
  case ExceptionPersonality::DmdPersonalityV0:
    return Target == Arch::X64 && Format == BinaryFormat::ELF
               ? kDmdNativeProfile
               : 0;
  default:
    return 0;
  }
}

/// Why the C views cannot enter the landing pads of a function whose
/// personality is \p Personality, built for \p Target in \p Format, where
/// that personality requires neverd_eh_invoke or a native DMD frame that is
/// unavailable on the target. Such a function keeps its readable form, marked
/// analysis-only with this reason, as no pad of its C could run. Empty where
/// the pads lower, and for any other personality.
inline std::string cExceptionSupportGap(ExceptionPersonality Personality,
                                        Arch Target, BinaryFormat Format) {
  switch (Personality) {
  case ExceptionPersonality::GxxPersonalityV0:
  case ExceptionPersonality::GccPersonalityV0:
  case ExceptionPersonality::GxxPersonalitySEH0:
  case ExceptionPersonality::GccPersonalitySEH0:
  case ExceptionPersonality::GxxPersonalitySJ0:
  case ExceptionPersonality::GccPersonalitySJ0:
  case ExceptionPersonality::RustEhPersonality:
    break;
  case ExceptionPersonality::DmdPersonalityV0:
    if (!cExceptionPersonalityProfile(Personality, Target, Format))
      return "DMD exception flow has no C form: its native call frame "
             "requires x86-64 ELF";
    return {};
  default:
    return {};
  }
  if (cExceptionPersonalityProfile(Personality, Target, Format))
    return {};
  std::string Why = "C++ exception flow has no C form: the support library "
                    "implements no neverd_eh_invoke for ";
  if (Personality == ExceptionPersonality::GxxPersonalitySJ0 ||
      Personality == ExceptionPersonality::GccPersonalitySJ0)
    return Why + "setjmp/longjmp unwinding";
  const char *Container = Format == BinaryFormat::ELF     ? "ELF"
                          : Format == BinaryFormat::COFF  ? "PE"
                          : Format == BinaryFormat::MachO ? "Mach-O"
                                                          : "this format";
  if (Personality == ExceptionPersonality::GxxPersonalitySEH0 ||
      Personality == ExceptionPersonality::GccPersonalitySEH0)
    return Why + "Windows SEH-based unwinding on " + getArchName(Target) + " " +
           Container;
  return Why + getArchName(Target) + " " + Container;
}

/// The support library's trampoline that implements neverd_eh_invoke for C
/// built for \p Target in \p Format, where hasCExceptionSupport holds.
inline const char *cExceptionTrampoline(Arch Target, BinaryFormat Format) {
  if (Format == BinaryFormat::COFF)
    return "neverd_eh_mingw_x86_64.S";
  switch (Target) {
  case Arch::AArch64:
    return "neverd_eh_aarch64.S";
  case Arch::X86:
    return "neverd_eh_i386.S";
  case Arch::ARM:
    return "neverd_eh_arm.S";
  default:
    return "neverd_eh_x86_64.S";
  }
}

/// The support routine C built for \p Target in \p Format calls in place of
/// \p Callee, a call that resumes an unwind at a cleanup's end, or null for
/// the call as it is. ARM's EHABI resumes from the frame the unwinder entered
/// the landing pad in, by what it kept of it, with the registers of the frame
/// that calls it; translated C runs a pad in its function's own frame, so
/// there `_Unwind_Resume` and a C++ cleanup's `__cxa_end_cleanup` become
/// neverd_eh_resume and neverd_eh_end_cleanup, which call them from a frame
/// laid out as neverd_eh_invoke's (neverd_eh_arm.S). Elsewhere the unwinder
/// finds the frames from the call itself.
inline const char *cExceptionResumeRoutine(Arch Target, BinaryFormat Format,
                                           llvm::StringRef Callee) {
  if (Target != Arch::ARM || Format != BinaryFormat::ELF)
    return nullptr;
  if (Callee == "_Unwind_Resume")
    return "neverd_eh_resume";
  if (Callee == "__cxa_end_cleanup")
    return "neverd_eh_end_cleanup";
  return nullptr;
}

/// Whether the support library implements neverd_eh_msvc_invoke and
/// neverd_eh_msvc_throw_info for C built for \p Target in \p Format: x64 or
/// ARM64 Windows, whose Microsoft C++ runtime (vcruntime) the C links with.
inline bool hasMsvcCExceptionSupport(Arch Target, BinaryFormat Format) {
  return (Target == Arch::X64 || Target == Arch::AArch64) &&
         Format == BinaryFormat::COFF;
}

/// The files of the support library's Itanium bridge that C calling
/// neverd_eh_invoke, built for \p Target in \p Format, links with: the
/// interface, the personality built against the program's C++ runtime, and
/// the target's trampoline.
inline std::set<std::string>
itaniumCExceptionSupportFiles(Arch Target, BinaryFormat Format) {
  return {"neverd_eh.h", "neverd_eh_itanium.cpp",
          cExceptionTrampoline(Target, Format)};
}

/// The files of the support library's Microsoft bridge that C calling
/// neverd_eh_msvc_invoke, built for \p Target Windows, links with.
inline std::set<std::string> msvcCExceptionSupportFiles(Arch Target) {
  return {"neverd_eh_msvc.h", "neverd_eh_msvc.c",
          Target == Arch::AArch64 ? "neverd_eh_msvc_aarch64.S"
                                  : "neverd_eh_msvc_x86_64.S"};
}

/// The support library's files that C translated from Go functions calls
/// in place of the runtime's panic, defer and recover entries: the interface
/// and the goroutine state, built with C11, and with POSIX threads where the
/// system has them.
inline std::set<std::string> goExceptionSupportFiles() {
  return {"neverd_go.h", "neverd_go.c"};
}

/// Records in \p Opts that the unit calls the support library's Go routines.
inline void noteGoExceptionSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File : goExceptionSupportFiles())
      Opts.SupportFiles->insert(File);
}

/// Records in \p Opts that the unit calls neverd_eh_invoke.
inline void noteItaniumCExceptionSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File :
         itaniumCExceptionSupportFiles(Opts.TheArch, Opts.Format))
      Opts.SupportFiles->insert(File);
}

/// Records in \p Opts that the unit calls the Microsoft bridge's routines.
inline void noteMsvcCExceptionSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File : msvcCExceptionSupportFiles(Opts.TheArch))
      Opts.SupportFiles->insert(File);
}

/// The support library's files that C translated for AArch64 links with
/// where a call hands its callee result storage in X8, or a function takes
/// it there (neverd_aarch64_call_with_result, resources/c-support/
/// neverd_abi.h).
inline std::set<std::string> aarch64ResultSupportFiles() {
  return {"neverd_abi.h", "neverd_abi_aarch64.S"};
}

/// Records in \p Opts that the unit calls neverd_aarch64_call_with_result.
inline void noteAArch64ResultSupport(const CEmitterOptions &Opts) {
  if (Opts.SupportFiles)
    for (const std::string &File : aarch64ResultSupportFiles())
      Opts.SupportFiles->insert(File);
}

} // namespace neverd

#endif
