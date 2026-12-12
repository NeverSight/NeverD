//===- MsvcCxxStates.cpp - Microsoft C++ exception states -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/MsvcCxxStates.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RTTI.h"

#include "llvm/ADT/StringExtras.h"

using namespace neverd;
using namespace neverd::coff_loader;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

} // namespace

std::string
coff_loader::msvcThrowInfoRefusal(va_t Address,
                                  const std::optional<X64ThrowInfo> &Info,
                                  llvm::function_ref<bool(va_t)> Nameable) {
  if (!Info)
    return "the ThrowInfo at " + hex(Address) +
           " has no supported image record";
  for (va_t Callback : Info->callbacks())
    if (!Nameable(Callback))
      return "the ThrowInfo at " + hex(Address) + " names a callback at " +
             hex(Callback) + " with no recovered body or symbol";
  return {};
}

std::string
coff_loader::msvcCxxBridgeRefusal(Arch Target,
                                  ExceptionPersonality Personality) {
  if (!msvcSourceCxxPersonality(Personality))
    return {};
  if (Target == Arch::AArch64)
    return "Microsoft C++ exception dispatch requires an ARM64 funclet bridge";
  if (Target != Arch::X64 || !isGSWrappedPersonality(Personality))
    return {};
  return std::string(getExceptionPersonalityName(Personality)) +
         " requires GS cookie validation before C++ exception dispatch";
}

std::string coff_loader::msvcCxxTablesRefusal(const ExceptionFunction &EH,
                                              const BinaryImage &Image) {
  if (auto Why = msvcCxxBridgeRefusal(Image.Arch, EH.Personality); !Why.empty())
    return Why;
  if (!EH.Cxx)
    return "it has no C++ tables";
  const CxxExceptionInfo &Cxx = *EH.Cxx;
  if (EH.ParseStatus != ExceptionParseStatus::Complete)
    return "its tables are incomplete";
  if (!Cxx.hasValidStateGraph())
    return "its states do not form one unwind graph";
  if (Cxx.hasExceptionSpecification())
    return "it declares an exception specification";
  if (Cxx.HasDynamicStackAlignment)
    return "its frame is aligned at run time";
  for (const CxxTryBlock &Try : Cxx.TryBlocks) {
    if (Try.Handlers.empty())
      return "a try block has no catch";
    for (const CxxCatchHandler &Handler : Try.Handlers) {
      if (Handler.TypeDescriptorVA) {
        if (!readTypeDescriptorName(Image, Handler.TypeDescriptorVA))
          return "the catch at " + hex(Handler.HandlerVA) +
                 " names a type descriptor the image does not hold";
        if (Handler.Adjectives & ~MsvcHandlerQualifiers)
          return "the catch at " + hex(Handler.HandlerVA) +
                 " has adjectives 0x" + llvm::utohexstr(Handler.Adjectives);
      } else if (Handler.Adjectives &
                 ~(MsvcHandlerQualifiers | MsvcCatchAllAdjective)) {
        return "the catch at " + hex(Handler.HandlerVA) + " has adjectives 0x" +
               llvm::utohexstr(Handler.Adjectives);
      }
    }
  }
  return {};
}

uint32_t coff_loader::msvcSourceHandlerFlags(const BinaryImage &Image,
                                             const CxxExceptionInfo &Parent,
                                             const CxxCatchHandler &Handler) {
  const uint32_t Qualifiers = Handler.Adjectives & MsvcHandlerQualifiers;
  const ExceptionFunction *Child =
      Image.ExceptionMetadata.findFunction(Handler.HandlerVA);
  if (!Child || Child->CodeRange.Begin != Handler.HandlerVA ||
      Child->ParseStatus != ExceptionParseStatus::Complete || !Child->Cxx ||
      !Child->Cxx->IsCatchFunclet || !Parent.NativeFuncInfoVA ||
      !Child->Cxx->NativeFuncInfoVA ||
      Child->Cxx->NativeFuncInfoVA == Parent.NativeFuncInfoVA)
    return Qualifiers;
  // The source descriptor ABI in neverd_eh_msvc.h.
  constexpr uint32_t IndependentCatchStates = 0x10;
  return Qualifiers | IndependentCatchStates;
}

MsvcCxxPart coff_loader::msvcCxxPart(const CxxExceptionInfo &Cxx, va_t Entry) {
  MsvcCxxPart Part;
  for (const CxxUnwindAction &Action : Cxx.UnwindMap)
    if (Action.Kind == CxxUnwindAction::ActionKind::Direct &&
        Action.ActionVA == Entry) {
      Part.Role = MsvcCxxRole::UnwindAction;
      return Part;
    }
  for (const CxxTryBlock &Try : Cxx.TryBlocks)
    for (const CxxCatchHandler &Handler : Try.Handlers)
      if (Handler.HandlerVA == Entry) {
        Part.Role = MsvcCxxRole::CatchBlock;
        Part.Floor = Try.TryHigh + 1;
      }
  // An FH4 catch funclet with a FuncInfo of its own, whose tries do not list
  // it, numbers its own states; the invoke it runs in unwinds its parent's.
  if (Cxx.IsCatchFunclet && Part.Role != MsvcCxxRole::CatchBlock) {
    Part.Role = MsvcCxxRole::CatchBlock;
    Part.Floor = -1;
  }
  return Part;
}

int32_t coff_loader::msvcCxxStateAt(const CxxExceptionInfo &Cxx, va_t Address) {
  int32_t State = -1;
  for (const CxxIPState &Entry : Cxx.IPMap) {
    if (Entry.IP > Address)
      break;
    State = Entry.State;
  }
  return State;
}

bool coff_loader::msvcCxxTryMeets(const CxxTryBlock &Try, int32_t State,
                                  int32_t Floor) {
  return State >= Try.TryLow && State <= Try.TryHigh && Try.TryLow >= Floor;
}
