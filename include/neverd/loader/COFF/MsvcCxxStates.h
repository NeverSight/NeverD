//===- MsvcCxxStates.h - Microsoft C++ exception states ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// What translated C follows of a function's Microsoft C++ exception tables
/// (__CxxFrameHandler3, __CxxFrameHandler4): whether they have a C form,
/// which part of the frame the function is, the state the runtime finds each
/// of its calls in and which try blocks an exception there meets. HighC and
/// LLVM C both state the tables through neverd_eh_msvc_invoke
/// (resources/c-support/neverd_eh_msvc.h) by these rules.

#ifndef NEVERD_LOADER_COFF_MSVCCXXSTATES_H
#define NEVERD_LOADER_COFF_MSVCCXXSTATES_H

#include "neverd/Common.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
namespace coff_loader {

/// The handler adjectives neverd_eh_msvc.h gives meaning to: HT_IsConst,
/// HT_IsVolatile, HT_IsUnaligned and HT_IsReference, with the values the
/// runtime gives them.
inline constexpr uint32_t MsvcHandlerQualifiers = 0xF;
/// HT_IsStdDotDot: catch (...), which names no type.
inline constexpr uint32_t MsvcCatchAllAdjective = 0x40;

/// Targets using image-relative Microsoft C++ tables for the C bridge.
inline bool msvcSourceCxxTarget(Arch Target, BinaryFormat Format) {
  return Format == BinaryFormat::COFF &&
         (Target == Arch::X64 || Target == Arch::AArch64 ||
          Target == Arch::ARM);
}

/// The plain-C bridge owns x64 FH3/FH4 and fixed Windows ARM FH3 tables. Their
/// /GS-wrapped personalities also require a cookie check before C++ dispatch.
inline bool msvcSourceCxxPersonality(ExceptionPersonality Personality) {
  return isCxxPersonality(Personality) &&
         Personality != ExceptionPersonality::CxxFrameHandlerX86;
}

/// Whether the x64 GS wrapper's record is one aligned slot and the phases it
/// enters the language handler in, with nothing else in its payload.
inline bool hasExactX64GSCookieSlot(const ExceptionFunction &EH) {
  if (!EH.GSCookie)
    return false;
  const GSCookieInfo &Cookie = *EH.GSCookie;
  if (Cookie.ParseStatus != ExceptionParseStatus::Complete ||
      Cookie.CookieOffset <= 0 ||
      (static_cast<uint32_t>(Cookie.CookieOffset) & 7u) != 0 ||
      Cookie.HasAlignment || Cookie.AlignmentBaseOffset != 0 ||
      Cookie.Alignment != 0 || Cookie.Payload.size() != sizeof(uint32_t))
    return false;
  const uint32_t Expected = static_cast<uint32_t>(Cookie.CookieOffset) |
                            (Cookie.HasExceptionHandler ? 1u : 0u) |
                            (Cookie.HasUnwindHandler ? 2u : 0u);
  return readLE<uint32_t>(Cookie.Payload.data()) == Expected;
}

/// The x64 GS wrapper has one aligned slot, an exact payload and both
/// phases of the language handler enabled. Shared with native validation.
inline bool hasExactBoundedX64GSCookie(const ExceptionFunction &EH) {
  return hasExactX64GSCookieSlot(EH) && EH.GSCookie->HasExceptionHandler &&
         EH.GSCookie->HasUnwindHandler;
}

/// A missing dispatch or frame-protection requirement that must still
/// prevent compiling the plain-C projection after stripping its comments.
/// Thumb and guarded ARM64 parents also need the source projection's
/// proof of the callback base and any cookie storage.
std::string msvcCxxBridgeRefusal(Arch Target, const ExceptionFunction &EH,
                                 const BinaryImage *Image,
                                 uint32_t ArmCxxLocalBytes = 0);

/// Adjustment from the bridge's frame to the base passed to a direct
/// unwind action. Restore the parent's R7 or X29, including when
/// unwinding through a catch that uses the parent's state table.
std::optional<int64_t> msvcCxxFuncletOffset(const ExceptionFunction &EH,
                                            const BinaryImage *Image);

/// Why translated C cannot state the tables of \p EH, or empty when it can:
/// tables the loader did not read whole, states that form no one unwind
/// graph, an exception specification (which calls `unexpected` rather than
/// select a catch), a frame aligned at run time, a try block without a catch,
/// a catch that names a type descriptor \p Image does not hold, or a catch
/// with adjectives other than the qualifiers, a reference and catch-all.
std::string msvcCxxTablesRefusal(const ExceptionFunction &EH,
                                 const BinaryImage &Image,
                                 uint32_t ArmCxxLocalBytes = 0);

/// Why translated C cannot rebuild a throw descriptor in the new image, or
/// empty when its type record and every referenced callback are available.
std::string msvcThrowInfoRefusal(va_t Address,
                                 const std::optional<X64ThrowInfo> &Info,
                                 llvm::function_ref<bool(va_t)> Nameable);

/// The continuations an FH4 handler lists at most: its header's two-bit
/// count, whose fourth value is reserved.
inline constexpr size_t kMsvcFH4Continuations = 2;

/// What a function is to the tables it shares with its funclets.
enum class MsvcCxxRole : uint8_t {
  /// The function whose body the tries hold.
  Parent,
  /// A catch block, which the runtime calls with its parent's establisher
  /// frame and which returns where its parent goes on.
  CatchBlock,
  /// An unwind action, which runs while an exception unwinds: an exception
  /// that leaves it ends the program (__FrameUnwindToState), so its calls
  /// meet no try.
  UnwindAction,
};

struct MsvcCxxPart {
  MsvcCxxRole Role = MsvcCxxRole::Parent;
  /// The lowest state whose try blocks an exception raised by the part's
  /// calls meets, and down to which the part unwinds before the exception
  /// leaves it: -1 for the parent, and for an FH4 catch funclet that numbers
  /// its own states; for a catch block the tables list, the state after its
  /// try's, which the catch block runs in. The invoke the catch block runs in
  /// answers for the states below.
  int32_t Floor = -1;
};

/// Flags for the C support handler descriptor. The low bits retain the type
/// matching qualifiers. An FH4 catch with its own state table unwinds its
/// own locals before the parent resumes unwinding at the try's low state.
uint32_t msvcSourceHandlerFlags(const BinaryImage &Image,
                                const CxxExceptionInfo &Parent,
                                const CxxCatchHandler &Handler);

/// What the function at \p Entry is to the tables \p Cxx.
MsvcCxxPart msvcCxxPart(const CxxExceptionInfo &Cxx, va_t Entry);

/// Whether the runtime enters code of its own with the frame of the function
/// \p EH describes: an SEH filter or termination handler, or a Microsoft C++
/// catch block or unwind action.  Such code reads and writes the function's
/// frame, and the arguments the caller left above it, at fixed offsets.  A
/// funclet's own frame goes to none: what it raises enters code with the frame
/// it was given itself.
bool callbacksReceiveFrame(const ExceptionFunction &EH);

/// The IP in the C++ state map for a decoded call. Windows ARM unwinding
/// adjusts the saved PC back to the call instruction. x64 uses the PC
/// following the call.
inline va_t msvcCxxCallIP(Arch Target, va_t Call, uint64_t Size) {
  return Target == Arch::AArch64 || Target == Arch::ARM ? Call : Call + Size;
}

/// The state the IP map of \p Cxx gives \p Address.
int32_t msvcCxxStateAt(const CxxExceptionInfo &Cxx, va_t Address);

/// Whether an exception a call of a part with \p Floor raises in \p State
/// meets \p Try: the try holds the state and begins at the floor or above. A
/// try around a catch block is its parent's, whose continuation the catch
/// block cannot reach.
bool msvcCxxTryMeets(const CxxTryBlock &Try, int32_t State, int32_t Floor);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_MSVCCXXSTATES_H
