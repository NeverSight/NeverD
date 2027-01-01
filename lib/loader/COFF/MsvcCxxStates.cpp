//===- MsvcCxxStates.cpp - Microsoft C++ exception states -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/MsvcCxxStates.h"

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/ARM64UnwindFrame.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <map>

using namespace neverd;
using namespace neverd::coff_loader;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// Synchronous FH3 can omit the initial -1 and the states of call-free
/// catches. For a chain with no local cleanup the only state a catch can
/// throw from is its own floor. Start the lookup anew in each record so a
/// sparse map cannot lend a state to a different funclet.
bool arm64CallStates(const BinaryImage &Image, const ExceptionFunction &Part,
                     const CxxTryBlock *Handler, size_t &Remaining) {
  const auto Begin = Part.CodeRange.Begin, End = Part.CodeRange.End;
  if (!Part.Cxx || !Part.Cxx->IsSynchronous || Part.Cxx->IsNoExcept ||
      !Part.FragmentRanges.empty() || End <= Begin || ((Begin | End) & 3) ||
      (End - Begin) / sizeof(uint32_t) > Remaining ||
      !Image.isCodeRange(Begin, End - Begin))
    return false;
  const auto *Bytes = Image.readVA(Begin, End - Begin);
  if (!Bytes)
    return false;
  Remaining -= (End - Begin) / sizeof(uint32_t);
  const auto &Info = *Part.Cxx;
  auto Next = llvm::lower_bound(
      Info.IPMap, Begin,
      [](const CxxIPState &I, va_t Address) { return I.IP < Address; });
  int32_t State = -1;
  bool Protected = false;
  for (auto IP = Begin; IP != End; IP += sizeof(uint32_t)) {
    if (Next != Info.IPMap.end() && Next->IP == IP)
      State = (Next++)->State;
    if (!isAArch64CallWord(readLE<uint32_t>(Bytes + (IP - Begin))))
      continue;
    if (Handler) {
      if (State != Handler->TryHigh + 1)
        return false;
    } else {
      Protected |= State >= Info.TryBlocks.front().TryLow;
    }
  }
  return Handler || Protected;
}

/// The runtime searches from the first try and invokes a catch with a floor
/// one above its protected interval. In this layout only the parent runs
/// protected code. Each catch therefore returns to that parent, including
/// one whose own exception reaches the enclosing try.
bool parentTryChain(const BinaryImage &Image, const ExceptionFunction &EH) {
  const auto &Info = *EH.Cxx;
  if (Image.IsRelocatable ||
      EH.Personality != ExceptionPersonality::CxxFrameHandler3 ||
      Info.IsCatchFunclet || Info.TryBlocks.empty() || Info.IPMap.empty() ||
      !EH.CodeRange.contains(Info.IPMap.front().IP) ||
      EH.CodeRange.End <= EH.CodeRange.Begin ||
      Image.hasBytePatchIn(EH.CodeRange.Begin,
                           EH.CodeRange.End - EH.CodeRange.Begin) ||
      Info.TryBlocks.back().TryLow != 0 ||
      static_cast<uint32_t>(Info.TryBlocks.back().CatchHigh) + 1 !=
          Info.MaxState)
    return false;
  // hasValidStateGraph has already bounded all state indexes and proved
  // that each edge strictly decreases. Check each interval just once.
  using Action = CxxUnwindAction::ActionKind;
  auto Exits = [&](int32_t State) {
    const auto &A = Info.UnwindMap[State];
    return A.Kind == Action::None && !A.ActionVA;
  };
  auto Reaches = [&](int32_t Base, int32_t Last) {
    for (int32_t State = Base + 1; State <= Last; ++State)
      if (Info.UnwindMap[State].ToState < Base)
        return false;
    return true;
  };
  for (const auto &A : Info.UnwindMap) {
    if (A.Kind == Action::None && !A.ActionVA)
      continue;
    if (A.Kind != Action::Direct || !A.ActionVA || (A.ActionVA & 3) ||
        !Image.isCodeRange(A.ActionVA, 4) ||
        Image.functionHasBytePatch(A.ActionVA) ||
        Image.hasBytePatchIn(A.ActionVA, 4))
      return false;
  }
  size_t Records =
      Info.TryBlocks.size() + Info.UnwindMap.size() + Info.IPMap.size();
  for (const auto &Try : Info.TryBlocks)
    Records += Try.Handlers.size();
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  std::map<va_t, const CxxTryBlock *> Handlers;
  const CxxTryBlock *Inner = nullptr;
  for (const auto &Try : Info.TryBlocks) {
    const int32_t Floor = Try.TryHigh + 1;
    if (Try.Handlers.empty() || !Exits(Try.TryLow) || !Exits(Floor) ||
        Info.UnwindMap[Try.TryLow].ToState != Info.UnwindMap[Floor].ToState ||
        (Inner &&
         (Try.TryLow >= Inner->TryLow || Inner->CatchHigh != Try.TryHigh ||
          Info.UnwindMap[Inner->TryLow].ToState < Try.TryLow)) ||
        !Reaches(Try.TryLow, Inner ? Inner->TryLow - 1 : Try.TryHigh) ||
        !Reaches(Floor, Try.CatchHigh))
      return false;
    for (const auto &Catch : Try.Handlers) {
      if (Records > Remaining)
        return false;
      Remaining -= Records;
      const va_t Entry = Catch.HandlerVA;
      const auto *Child = arm64CatchRecord(Image, EH, Entry);
      if (!Child || (Entry & 3) || !Image.isCodeRange(Entry, 4) ||
          !decodeARM64UnwindFrame(*Child) ||
          !Handlers.emplace(Entry, &Try).second)
        return false;
    }
    Inner = &Try;
  }
  const int32_t ParentHigh = Info.TryBlocks.front().TryHigh;
  bool EntryStates = Info.IPMap.front().IP == EH.CodeRange.Begin &&
                     Info.IPMap.front().State == -1;
  bool Protected = false;
  size_t Starts = 0;
  for (const auto &[IP, State] : Info.IPMap) {
    if ((IP & 3) || !Image.isCodeRange(IP, 4))
      return false;
    if (IP >= EH.CodeRange.Begin && IP < EH.CodeRange.End) {
      if (State > ParentHigh)
        return false;
      Protected |= State >= Info.TryBlocks.front().TryLow;
      continue;
    }
    const auto *Child = Image.ExceptionMetadata.findFunction(IP);
    if (!Child || IP < Child->CodeRange.Begin || IP >= Child->CodeRange.End)
      return false;
    const auto Handler = Handlers.find(Child->CodeRange.Begin);
    if (Handler == Handlers.end())
      return false;
    const auto &Try = *Handler->second;
    if (State <= Try.TryHigh || State > Try.CatchHigh) {
      // MSVC can mark the prologue or epilogue with the outermost state.
      // This is only safe when no call runs in that interval.
      if (State != -1 && State != Info.TryBlocks.back().TryLow)
        return false;
      EntryStates = false;
      continue;
    }
    if (IP == Child->CodeRange.Begin) {
      if (State != Try.TryHigh + 1)
        return false;
      ++Starts;
    }
  }
  if (EntryStates && Starts == Handlers.size())
    return Protected;
  if (!Protected || !Info.IsSynchronous ||
      llvm::any_of(Info.UnwindMap,
                   [](const CxxUnwindAction &A) {
                     return A.Kind != Action::None || A.ActionVA;
                   }) ||
      !arm64CallStates(Image, EH, nullptr, Remaining))
    return false;
  for (const auto &[Entry, Try] : Handlers) {
    const auto *Child = Image.ExceptionMetadata.findFunction(Entry);
    if (!Child || Child->CodeRange.Begin != Entry ||
        Try->CatchHigh != Try->TryHigh + 1 ||
        !arm64CallStates(Image, *Child, Try, Remaining))
      return false;
  }
  return true;
}

constexpr uint32_t IsReference = 0x8;
constexpr int64_t ARM64Word = sizeof(uint64_t);

bool arm64GuardActions(const BinaryImage &Image, const ExceptionFunction &EH) {
  using Action = CxxUnwindAction::ActionKind;
  const auto &Info = *EH.Cxx;
  const auto &U = Info.UnwindMap;
  if (Info.TryBlocks.empty())
    return llvm::all_of(U, [](const CxxUnwindAction &A) {
      return A.Kind == Action::Direct && A.ActionVA;
    });

  // A single reference catch at floor 2. The cleanup is live only in
  // state 1, and the target unwind leaves the parent at state 0.
  const auto &T = Info.TryBlocks.front();
  if (Info.TryBlocks.size() != 1 || T.TryLow != 0 || T.TryHigh != 1 ||
      T.CatchHigh != 2 || T.Handlers.size() != 1 || U.size() != 3 ||
      U[0].Kind != Action::None || U[0].ActionVA || U[0].ToState != -1 ||
      U[1].Kind != Action::Direct || !U[1].ActionVA || U[1].ToState != 0 ||
      U[2].Kind != Action::None || U[2].ActionVA || U[2].ToState != -1 ||
      (U[1].ActionVA & 3) || !Image.isCodeRange(U[1].ActionVA, 4))
    return false;
  const auto &H = T.Handlers.front();
  const auto *Child = arm64CatchRecord(Image, EH, H.HandlerVA);
  size_t Remaining = limits::kMaxSEHEstablisherFrameWork;
  return Child && H.TypeDescriptorVA && (H.Adjectives & IsReference) &&
         H.CatchObjectOffset && decodeARM64UnwindFrame(*Child) &&
         arm64CallStates(Image, EH, nullptr, Remaining) &&
         arm64CallStates(Image, *Child, &T, Remaining);
}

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

std::optional<int64_t>
coff_loader::msvcCxxFuncletOffset(const ExceptionFunction &EH,
                                  const BinaryImage *Image) {
  if (EH.Encoding == ExceptionEncoding::ARM32Unpacked && EH.Cxx && Image) {
    const auto *Parent =
        EH.Cxx->IsCatchFunclet ? armFH3Parent(*Image, EH) : &EH;
    if (!Parent)
      return {};
    if (const auto Frame = thumbFH3Frame(*Image, *Parent))
      return -int64_t(Frame->StackBytes);
    return {};
  }
  if (EH.Encoding != ExceptionEncoding::ARM64Unpacked || !EH.Cxx ||
      llvm::none_of(EH.Cxx->UnwindMap, [](const CxxUnwindAction &Action) {
        return Action.Kind == CxxUnwindAction::ActionKind::Direct &&
               Action.ActionVA;
      }))
    return 0;
  const auto *Owner = EH.Cxx->IsCatchFunclet
                          ? (Image ? arm64CatchParent(*Image, EH) : nullptr)
                          : &EH;
  if (!Owner || msvcCxxPart(*Owner->Cxx, Owner->CodeRange.Begin).Role !=
                    MsvcCxxRole::Parent)
    return {};
  const auto Frame = decodeARM64UnwindFrame(*Owner);
  if (!Frame || !Frame->FramePointerBytes || !Frame->StackBytes ||
      Frame->StackBytes > limits::kMaxFrameSize ||
      *Frame->FramePointerBytes > Frame->StackBytes)
    return {};
  return -int64_t(*Frame->FramePointerBytes);
}

std::string coff_loader::msvcCxxBridgeRefusal(Arch Target,
                                              const ExceptionFunction &EH,
                                              const BinaryImage *Image,
                                              uint32_t ArmCxxLocalBytes) {
  const auto Personality = EH.Personality;
  if (!msvcSourceCxxPersonality(Personality))
    return {};
  if (Target == Arch::ARM) {
    // A catch inherits its parent's stack base in R7. Keep the refusal
    // until source conversion has also proved the return paths and guards.
    constexpr auto Refusal =
        "Microsoft C++ exception dispatch requires an ARM32 funclet bridge";
    if (!Image || !ArmCxxLocalBytes || !EH.Cxx ||
        EH.Encoding != ExceptionEncoding::ARM32Unpacked)
      return Refusal;
    const auto *Parent =
        EH.Cxx->IsCatchFunclet ? armFH3Parent(*Image, EH) : &EH;
    if (!Parent)
      return Refusal;
    const auto Frame = thumbFH3SourceFrame(*Image, *Parent);
    if (!Frame || ArmCxxLocalBytes != Frame->StackBytes)
      return Refusal;
    return {};
  }
  if (Target == Arch::AArch64) {
    constexpr auto Refusal =
        "Microsoft C++ exception dispatch requires an ARM64 funclet bridge";
    if (!Image || Image->Arch != Target || !Image->isCOFF() || !EH.Cxx ||
        EH.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
        !EH.Cxx->NativeFuncInfoVA || EH.Cxx->HasDynamicStackAlignment ||
        EH.Encoding != ExceptionEncoding::ARM64Unpacked ||
        EH.ParseStatus != ExceptionParseStatus::Complete ||
        !EH.Cxx->hasValidStateGraph())
      return Refusal;
    const auto Role = msvcCxxPart(*EH.Cxx, EH.CodeRange.Begin).Role;
    if (Role != MsvcCxxRole::UnwindAction && !msvcCxxFuncletOffset(EH, Image))
      return Refusal;
    if (EH.GSCookie || isGSWrappedPersonality(Personality)) {
      // Both phases check the cookie. The dispatch bit enables the
      // language handler for catches, the unwind bit for destruction.
      const bool Catches = !EH.Cxx->TryBlocks.empty();
      if (!ArmCxxLocalBytes || !EH.GSCookie ||
          Personality != ExceptionPersonality::GSHandlerCheckEH ||
          Role != MsvcCxxRole::Parent || EH.Cxx->IPMap.empty() ||
          EH.Cxx->IsNoExcept || EH.Cxx->UnwindMap.empty() ||
          !Image->BytePatchRanges.empty())
        return Refusal;
      if (!arm64GuardActions(*Image, EH))
        return Refusal;
      const auto &Guard = *EH.GSCookie;
      if (Guard.ParseStatus != ExceptionParseStatus::Complete ||
          Guard.HasExceptionHandler != Catches || !Guard.HasUnwindHandler ||
          Guard.HasAlignment || Guard.AlignmentBaseOffset || Guard.Alignment ||
          Guard.CookieOffset >= 0 || (Guard.CookieOffset & 7) ||
          Guard.Payload.size() != sizeof(uint32_t) ||
          readLE<uint32_t>(Guard.Payload.data()) !=
              (static_cast<uint32_t>(Guard.CookieOffset) | (Catches ? 3u : 2u)))
        return Refusal;
    }
    if (Role != MsvcCxxRole::Parent)
      return {};
    const auto Frame = decodeARM64UnwindFrame(EH);
    if (!Frame || !Frame->FramePointerBytes || !Frame->StackBytes)
      return Refusal;
    if (EH.GSCookie) {
      const auto Slot = uint64_t(-int64_t(EH.GSCookie->CookieOffset));
      if (Slot != *Frame->FramePointerBytes + sizeof(uint64_t) ||
          ArmCxxLocalBytes <= Slot + sizeof(uint64_t) || ArmCxxLocalBytes % 16)
        return Refusal;
    }
    // Disjoint protected ranges need no search order proof.
    const auto Extent = EH.GSCookie ? ArmCxxLocalBytes : Frame->StackBytes;
    std::map<int32_t, int32_t> Ranges;
    for (const auto &Try : EH.Cxx->TryBlocks) {
      if (!Ranges.emplace(Try.TryLow, Try.TryHigh).second)
        return Refusal;
      for (const auto &Handler : Try.Handlers) {
        const int64_t Slot = Handler.CatchObjectOffset;
        if (Handler.ParentFrameOffset || !Handler.ContinuationVAs.empty() ||
            Slot > 0 || static_cast<uint64_t>(-Slot) > Extent ||
            // The guard helper reserves one word below the cookie as well.
            (EH.GSCookie &&
             (Slot % ARM64Word ||
              Slot + 2 * ARM64Word > EH.GSCookie->CookieOffset)) ||
            ((Handler.Adjectives & IsReference) && Slot &&
             -Slot < static_cast<int64_t>(sizeof(uint64_t))))
          return Refusal;
      }
    }
    int32_t Previous = -1;
    for (const auto &[Low, High] : Ranges) {
      if (Low <= Previous) {
        // A strict chain of tries in one parent can share its frame.
        // Returning into a catch requires its own continuation proof.
        if (parentTryChain(*Image, EH) || arm64NestedCatch(*Image, EH) ||
            arm64ExplicitNestedCatch(*Image, EH))
          return {};
        return Refusal;
      }
      Previous = High;
    }
    return {};
  }
  if (Target != Arch::X64 ||
      (!isGSWrappedPersonality(Personality) && !EH.GSCookie))
    return {};
  const auto Reject = [&] {
    return std::string(getExceptionPersonalityName(Personality)) +
           " requires GS cookie validation before C++ exception dispatch";
  };
  // The handler needs the live image word, not a snapshot of its value
  // taken when the call starts. A funclet's own frame is not its parent.
  if (!Image || Image->Arch != Target || !isGSWrappedPersonality(Personality) ||
      !EH.Cxx || EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.Cxx->HasDynamicStackAlignment || EH.Cxx->IPMap.empty() ||
      msvcCxxPart(*EH.Cxx, EH.CodeRange.Begin).Role != MsvcCxxRole::Parent ||
      !hasExactX64GSCookieSlot(EH) || !EH.GSCookie->HasUnwindHandler)
    return Reject();
  // A frame with destructors alone leaves the C++ handler out of the search
  // phase, in which that handler would do nothing.
  if (!EH.GSCookie->HasExceptionHandler &&
      (!EH.Cxx->TryBlocks.empty() || EH.Cxx->IsNoExcept))
    return Reject();
  const uint64_t RVA = Image->DynInfo.SecurityCookieRVA;
  if (!RVA || RVA > UINT64_MAX - Image->Base)
    return Reject();
  const va_t Cookie = Image->Base + RVA;
  const Segment *Data = Image->getSegmentFor(Cookie);
  if (!Data || !Data->isReadable() || !Data->isWritable() ||
      Cookie % sizeof(uint64_t) || !Data->contains(Cookie) ||
      Data->Size - (Cookie - Data->VA) < sizeof(uint64_t))
    return Reject();
  auto Frame = decodeX64UnwindFrame(EH, /*AllowFrameRegister=*/true);
  if (!Frame) {
    llvm::consumeError(Frame.takeError());
    return Reject();
  }
  const auto Slot = static_cast<uint64_t>(EH.GSCookie->CookieOffset);
  if (Slot + sizeof(uint64_t) > Frame->EstablisherBytes ||
      EH.FrameOffset > Frame->EstablisherBytes ||
      (!Frame->FrameRegister && EH.FrameOffset))
    return Reject();
  const int64_t Begin = static_cast<int64_t>(Slot) -
                        static_cast<int64_t>(Frame->EstablisherBytes);
  const int64_t End = Begin + static_cast<int64_t>(sizeof(uint64_t));
  for (const auto &[Low, High] : Frame->SavedRegisterSlots)
    if (Begin < High && Low < End)
      return Reject();
  return {};
}

std::string coff_loader::msvcCxxTablesRefusal(const ExceptionFunction &EH,
                                              const BinaryImage &Image,
                                              uint32_t ArmCxxLocalBytes) {
  if (auto Why = msvcCxxBridgeRefusal(Image.Arch, EH, &Image, ArmCxxLocalBytes);
      !Why.empty())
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

bool coff_loader::callbacksReceiveFrame(const ExceptionFunction &EH) {
  if (EH.SEH && sehCallbacksReceiveFrame(*EH.SEH))
    return true;
  if (!EH.Cxx ||
      msvcCxxPart(*EH.Cxx, EH.CodeRange.Begin).Role != MsvcCxxRole::Parent)
    return false;
  return llvm::any_of(EH.Cxx->UnwindMap,
                      [](const CxxUnwindAction &Action) {
                        return Action.ActionVA &&
                               Action.Kind != CxxUnwindAction::ActionKind::None;
                      }) ||
         llvm::any_of(EH.Cxx->TryBlocks, [](const CxxTryBlock &Try) {
           return llvm::any_of(Try.Handlers, [](const CxxCatchHandler &Catch) {
             return Catch.HandlerVA != 0;
           });
         });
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
