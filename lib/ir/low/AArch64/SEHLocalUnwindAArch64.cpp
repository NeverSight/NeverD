//===- SEHLocalUnwindAArch64.cpp - ARM64 local unwind convention ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Windows ARM64 `_local_unwind(TargetFrame, TargetIp)`.  The unwinder's
/// EstablisherFrame is the stack pointer the function was entered with: MSVC
/// saves it (`add x16, sp, #frame; str x16, [x29, #slot]`) and passes it as
/// TargetFrame, and the GS data places the cookie from it.  The C-specific
/// handler starts a filter or termination handler with the function's
/// callee-saved registers as they were where the runtime left its body, and
/// passes the function's frame pointer, not that EstablisherFrame, in x1.
/// The unwind codes fix the prologue's allocation and where it points the
/// frame pointer.  A scope matches by the `bl` into the runtime itself: the
/// handler steps an unwound frame's return address back by an instruction,
/// so MSVC ends a `__try` right after such a call at /O2.  The routine resumes
/// through `RtlUnwind` with no return value, as on x64.  A GS prologue's
/// `__security_push_cookie` allocates its slot in that callee: where the
/// prologue calls one, the frame the code names sits that much above the entry
/// stack pointer the body's own arithmetic gives.  The runtime routine is
/// reached through an import veneer, `adrp xN, page; ldr xN, [xN, #slot]; br
/// xN`.
///
//===----------------------------------------------------------------------===//

#include "../SEHArmCookieDetail.h"
#include "../SEHLocalUnwindProtocolDetail.h"
#include "WindowsProcedure.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHArm64Cookie.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/ExceptionFunction.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>

namespace neverd::seh_local_unwind {

namespace {

/// The routine a Windows ARM64 local unwind calls, `_local_unwind`.
constexpr llvm::StringLiteral kRoutine("local_unwind");

llvm::Error refuse(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::errc::not_supported,
                                 "local unwind protocol: " + Why);
}

/// The frame the unwind codes fix, in bytes below the entry stack pointer.
struct CodedFrame {
  /// What the prologue allocates: the stack pointer it leaves.
  uint64_t Allocation = 0;
  /// Where it points the frame pointer.
  uint64_t FramePointer = 0;
};

/// The frame \p EH's unwind codes fix, or nullopt when they fix no constant
/// allocation and frame pointer.  The codes run from the prologue's last
/// instruction back to its first.
std::optional<CodedFrame> codedFrame(const ExceptionFunction &EH) {
  using K = UnwindOperationKind;
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.Kind != RuntimeFunctionKind::Primary ||
      (EH.Encoding != ExceptionEncoding::ARM64Unpacked &&
       EH.Encoding != ExceptionEncoding::ARM64Packed))
    return std::nullopt;
  const auto End =
      llvm::find_if(EH.UnwindOperations, [](const UnwindOperation &Op) {
        return Op.Kind == K::End;
      });
  if (End == EH.UnwindOperations.end())
    return std::nullopt;
  CodedFrame Frame;
  std::optional<uint64_t> FramePointer;
  for (const UnwindOperation &Op :
       llvm::reverse(llvm::make_range(EH.UnwindOperations.begin(), End))) {
    switch (Op.Kind) {
    case K::AllocateStack:
    case K::SaveRegisterPreIndexed:
    case K::SaveRegisterPairPreIndexed:
      if (Op.StackOffset > std::numeric_limits<uint32_t>::max())
        return std::nullopt;
      Frame.Allocation += Op.StackOffset;
      break;
    case K::SetFramePointer:
    case K::AddFramePointer:
      if (FramePointer || Op.StackOffset > Frame.Allocation)
        return std::nullopt;
      FramePointer = Frame.Allocation -
                     (Op.Kind == K::AddFramePointer ? Op.StackOffset : 0);
      break;
    case K::SaveRegister:
    case K::SaveRegisterPair:
    case K::SaveNextPair:
    case K::SignReturnAddress:
    case K::Nop:
      break;
    default:
      // A chained scope, an SVE-sized allocation, a stack pointer restored
      // from a register, or a custom frame: the size is not this sum.
      return std::nullopt;
    }
  }
  if (!FramePointer)
    return std::nullopt;
  Frame.FramePointer = *FramePointer;
  return Frame;
}

using windows_arm64::adrpPage;
using windows_arm64::codeWords;
using windows_arm64::InsnBytes;
using windows_arm64::procedure;

/// What `__security_push_cookie` allocates.
constexpr uint64_t kCookieSlotBytes = 16;

/// The address `adrp xN, page; ldr xT, [xN, #imm]` loads from, with the
/// `adrp` at \p At, or nullopt.
std::optional<va_t> pageLoad(uint32_t Adrp, uint32_t Ldr, va_t At,
                             uint32_t Loaded) {
  const auto Page = adrpPage(Adrp, At);
  if (!Page || (Ldr & 0xffc00000u) != 0xf9400000u ||
      ((Ldr >> 5) & 0x1f) != Page->second || (Ldr & 0x1f) != Loaded)
    return std::nullopt;
  return Page->first + ((Ldr >> 10) & 0xfff) * 8;
}

std::optional<va_t> directBL(uint32_t Word, va_t At) {
  if ((Word >> 26) != 0x25)
    return std::nullopt;
  return At + llvm::SignExtend64<28>((Word & 0x03ffffffu) << 2);
}

std::optional<va_t> pageAdd(uint32_t Adrp, uint32_t Add, va_t PC,
                            unsigned Reg) {
  auto Page = adrpPage(Adrp, PC);
  if (!Page || Page->second != Reg ||
      (Add & 0xffc003ffu) != (0x91000000u | Reg << 5 | Reg))
    return std::nullopt;
  return Page->first + ((Add >> 10) & 0xfff);
}

bool cookieStorage(const BinaryImage &Image, va_t VA) {
  const auto *S = Image.getSegmentFor(VA);
  return VA % 8 == 0 && S && S->isReadable() && S->isWritable() &&
         !S->isExecutable() && S->contains(VA + 7);
}

/// Verify the SP-relative encode and decode, both comparisons and the
/// reporting path. The two runtime versions use different FP/LR spills.
std::optional<va_t> cookieVerifier(const BinaryImage &Image, va_t Save,
                                   va_t Check, va_t Cookie) {
  auto S = procedure(Image, Save, 6);
  auto C = procedure(Image, Check, 11);
  if (!S || !C || (*S)[0] != 0xd10043ff || ((*S)[1] & 31) != 17 ||
      pageLoad((*S)[1], (*S)[2], Save + 4, 17) != Cookie ||
      (*S)[3] != 0xcb3163f1 || (*S)[4] != 0xf90007f1 || (*S)[5] != 0xd65f03c0 ||
      ((*C)[0] & 31) != 17 || (*C)[1] != 0xf94007f0 ||
      pageLoad((*C)[0], (*C)[2], Check, 17) != Cookie ||
      (*C)[3] != 0xcb3063f0 || (*C)[4] != 0xeb11021f || (*C)[5] != 0x54000081 ||
      (*C)[6] != 0x910043ff || (*C)[7] != 0xd65f03c0 || (*C)[8] != 0xd503201f ||
      (*C)[9] != 0xaa1003e0 ||
      ((*C)[10] != 0x14000002 && (*C)[10] != 0x14000006))
    return std::nullopt;
  const va_t Thunk = Check + 40 + ((*C)[10] & 0x03ffffffu) * 4;
  const auto T = procedure(Image, Thunk, 5);
  constexpr uint32_t Push[] = {0xa9bf7bfd, 0x910003fd, 0x94000006, 0xa8c17bfd,
                               0xd65f03c0};
  constexpr uint32_t Spill[] = {0xa9017bfd, 0x910043fd, 0x94000006, 0xa9417bfd,
                                0xd65f03c0};
  if (!T || (llvm::ArrayRef(*T) != llvm::ArrayRef(Push) &&
             llvm::ArrayRef(*T) != llvm::ArrayRef(Spill)))
    return std::nullopt;
  const va_t Verify = Thunk + 32, Report = Verify + 24;
  auto V = procedure(Image, Verify, 6);
  auto R = procedure(Image, Report, 11);
  if (!V || pageAdd((*V)[0], (*V)[1], Verify, 16) != Cookie ||
      (*V)[2] != 0xf9400210 || (*V)[3] != 0xeb10001f || (*V)[4] != 0x54000041 ||
      (*V)[5] != 0xd65f03c0 || !R || (*R)[0] != 0xa9be7bfd ||
      (*R)[1] != 0x910003fd ||
      pageAdd((*R)[2], (*R)[3], Report + 8, 16) != Cookie ||
      (*R)[6] != 0xf9400210 || (*R)[7] != 0xf9400231 || (*R)[8] != 0xa90147f0 ||
      (*R)[10] != 0xd43e0000)
    return std::nullopt;
  auto Other = pageAdd((*R)[4], (*R)[5], Report + 16, 17);
  auto Target = directBL((*R)[9], Report + 36);
  if (!Other || *Other == Cookie || !cookieStorage(Image, *Other) || !Target ||
      !isArm64CookieFailure(Image, *Target))
    return std::nullopt;
  return Verify;
}

/// The four supported prologues save a contiguous prefix of X19..X27
/// above the frame pointer. Require the exact inverse after the check.
std::optional<size_t> savedRegisters(llvm::ArrayRef<uint32_t> Words) {
  constexpr uint32_t One[] = {0xa9be7bfd, 0xf9000bf3, 0x910003fd};
  constexpr uint32_t Two[] = {0xa9be7bfd, 0xa90153f3, 0x910003fd};
  constexpr uint32_t Seven[] = {0xa9bb7bfd, 0xa90153f3, 0xa9025bf5,
                                0xa90363f7, 0xf90023f9, 0x910003fd};
  constexpr uint32_t Nine[] = {0xa9ba7bfd, 0xa90153f3, 0xa9025bf5, 0xa90363f7,
                               0xa9046bf9, 0xf9002bfb, 0x910003fd};
  for (auto Shape : {llvm::ArrayRef(One), llvm::ArrayRef(Two),
                     llvm::ArrayRef(Seven), llvm::ArrayRef(Nine)})
    if (Words.take_front(Shape.size()) == Shape)
      return Shape.size();
  return std::nullopt;
}

bool matchesBL(const LowBlock &B, const LowInstructionBoundary &A,
               va_t Target) {
  if (A.Size != 4 || A.OpCount != 2 || A.FirstOp >= B.Ops.size() ||
      B.Ops.size() - A.FirstOp < 2 ||
      A.Control != LowInstructionControl::Call ||
      (A.Immediate && *A.Immediate != Target))
    return false;
  const auto &Link = B.Ops[A.FirstOp], &Call = B.Ops[A.FirstOp + 1];
  return Link.Addr == A.Address && Link.Opcode == NdOp::COPY &&
         Link.Output == NdVar::reg(a64reg::X30, 8) && Link.NumInputs == 1 &&
         Link.Inputs[0].isConst() && Link.Inputs[0].Offset == A.Address + 4 &&
         Call.Addr == A.Address && Call.Opcode == NdOp::CALL &&
         Call.NumInputs == 1 && Call.Inputs[0].isConst() &&
         Call.Inputs[0].Offset == Target &&
         Call.Output == NdVar::reg(a64reg::X0, 8);
}

std::optional<CookiePair>
provePair(const BinaryImage &I, const LowFunc &F,
          std::optional<va_t> ProspectiveResume = std::nullopt) {
  if (!F.ExceptionMetadata || !F.ExceptionMetadata->GSCookie ||
      !I.DynInfo.SecurityCookieRVA ||
      I.DynInfo.SecurityCookieRVA > std::numeric_limits<va_t>::max() - I.Base ||
      I.Arch != Arch::AArch64 || I.Format != BinaryFormat::COFF ||
      I.IsRelocatable || I.Bits != Bitness::Bits64 ||
      !I.BytePatchRanges.empty() || !F.hasCompleteLiftCoverage() ||
      !F.UnsafeIndirectBranchAddresses.empty() ||
      !F.UnprovenReturnAddresses.empty() || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() ||
      !F.Blocks.front().ExceptionalPreds.empty() ||
      F.Blocks.size() >= size_t(std::numeric_limits<int>::max() - 1))
    return std::nullopt;
  const auto &EH = *F.ExceptionMetadata;
  const auto Frame = codedFrame(EH);
  auto Pro = codeWords(I, F.Entry, 9);
  if (!Frame || !Pro || EH.CodeRange.Begin != F.Entry ||
      !EH.FragmentRanges.empty())
    return std::nullopt;
  auto N = savedRegisters(*Pro);
  if (!N || (((*Pro)[*N + 1] & 0xffc003ffu) != 0xd10003ff))
    return std::nullopt;
  const uint32_t Saved = -llvm::SignExtend32<7>(((*Pro)[0] >> 15) & 127) * 8;
  const uint32_t Local = ((*Pro)[*N + 1] >> 10) & 0xfff;
  // Newer unwind tables account for the helper allocation explicitly.
  if (Frame->FramePointer != Saved ||
      EH.GSCookie->CookieOffset != -int(Saved + 8) || !Local || Local % 16 ||
      (Frame->Allocation != Saved &&
       Frame->Allocation != Saved + kCookieSlotBytes))
    return std::nullopt;
  const va_t Open = F.Entry + *N * InsnBytes;
  auto Save = directBL((*Pro)[*N], Open);
  if (!Save || F.Blocks.front().EndAddr < Open + 8)
    return std::nullopt;
  const va_t Check = *Save + 32, Cookie = I.Base + I.DynInfo.SecurityCookieRVA;
  if (!cookieStorage(I, Cookie))
    return std::nullopt;
  auto Verify = cookieVerifier(I, *Save, Check, Cookie);
  if (!Verify)
    return std::nullopt;
  uint64_t Fresh = 0;
  va_t End = 0, Ret = 0;
  unsigned Entries = 0, Exits = 0;
  for (size_t Id = 0; Id < F.Blocks.size(); ++Id) {
    const auto &B = F.Blocks[Id];
    if (B.Id != int(Id) || B.InstructionBoundaries.empty() ||
        (B.StartAddr < Check + 44 && B.EndAddr > Check + 36))
      return std::nullopt;
    for (const auto &O : B.Ops) {
      if (!reserveCookieTemps(O, Fresh))
        return std::nullopt;
      if (O.Opcode == NdOp::RETURN) {
        if (Ret || &O != &B.Ops.back())
          return std::nullopt;
        Ret = O.Addr;
      }
      if (O.Opcode == NdOp::CALL && O.NumInputs && O.Inputs[0].isConst()) {
        auto T = O.Inputs[0].Offset;
        if (T == *Save && (O.Addr != Open || ++Entries > 1))
          return std::nullopt;
        if (T == Check && (++Exits > 1 || !O.Addr))
          return std::nullopt;
      }
    }
    for (const auto &A : B.InstructionBoundaries) {
      if (A.Control == LowInstructionControl::TailCall ||
          A.Control == LowInstructionControl::ConditionalReturn)
        return std::nullopt;
      if (A.Address == Open && (Id || !matchesBL(B, A, *Save)))
        return std::nullopt;
      if (A.Control != LowInstructionControl::Return)
        continue;
      if (End || A.Address != Ret || B.EndAddr != Ret + 4 || !B.Succs.empty() ||
          Ret < Open + 12 + *N * 4 || Ret + 4 > EH.CodeRange.End)
        return std::nullopt;
      End = Ret - *N * 4;
      // A sparse synchronous map can extend the last throw state over
      // pop_cookie. Its verified body only checks the saved cookie and
      // either returns or fails fast. No other call or local exceptional
      // entry may be discarded when that helper is expanded.
      for (const auto &Edge : B.ExceptionalSuccs)
        if (!EH.Cxx || !EH.Cxx->IsSynchronous || EH.Cxx->TryBlocks.empty() ||
            Edge.SourceVA != End || Edge.BlockId != -1 ||
            (Edge.Kind != ExceptionalEdgeKind::CxxCatch &&
             Edge.Kind != ExceptionalEdgeKind::CxxCleanup))
          return std::nullopt;
      if (B.StartAddr > End - 4 ||
          llvm::none_of(B.InstructionBoundaries, [&](const auto &Q) {
            return Q.Address == End && matchesBL(B, Q, Check);
          }))
        return std::nullopt;
    }
  }
  if (ProspectiveResume && !End) {
    // Recovery of the root precedes decoding the disconnected result load.
    // The same prologue, guard and complete epilogue checks apply below.
    // No already decoded block may cover part of the prospective suffix.
    if (Ret || Exits || llvm::any_of(F.Blocks, [&](const LowBlock &B) {
          return B.EndAddr > *ProspectiveResume;
        }))
      return std::nullopt;
    End = *ProspectiveResume + 2 * InsnBytes;
  } else if (Exits != 1 || !End) {
    return std::nullopt;
  }
  if (Entries != 1 ||
      llvm::none_of(F.Blocks.front().InstructionBoundaries,
                    [&](const auto &A) { return A.Address == Open; }))
    return std::nullopt;
  auto Epi = codeWords(I, End - 4, *N + 2);
  if (!Epi || (*Epi)[0] != (0x910003ffu | (Local << 10)) ||
      directBL((*Epi)[1], End) != Check ||
      (*Epi)[*N] != (0xa8c07bfdu | (Saved << 12)) ||
      (*Epi)[*N + 1] != 0xd65f03c0)
    return std::nullopt;
  for (size_t J = 1; J + 1 < *N; ++J)
    if ((*Epi)[*N - J] != ((*Pro)[J] | 0x00400000u))
      return std::nullopt;
  for (const auto &B : F.Blocks)
    for (const auto &O : B.Ops)
      if (O.Output == NdVar::reg(a64reg::SP, 8) && O.Addr != F.Entry &&
          O.Addr != Open + 4 && O.Addr != End - 4 && O.Addr != Ret - 4)
        return std::nullopt;
  return CookiePair{Open, End, Check + 36, Check + 44, *Verify, Cookie, Fresh};
}

} // namespace

bool isArm64CookieFailure(const BinaryImage &Image, va_t Entry) {
  if (Image.Arch != Arch::AArch64 || Image.Format != BinaryFormat::COFF ||
      Image.IsRelocatable || Image.Bits != Bitness::Bits64 ||
      !Image.BytePatchRanges.empty() ||
      !Image.isFunctionEntryCandidateAt(Entry))
    return false;
  constexpr uint32_t Spill[] = {0xd10043ff, 0xf90003e0, 0x52800040,
                                0xd43e0060, 0x910043ff, 0xd65f03c0};
  constexpr uint32_t Leaf[] = {0x52800040, 0xd43e0060, 0xd65f03c0};
  if (Image.ExceptionMetadata.findFunctionEntry(Entry)) {
    const auto Code = procedure(Image, Entry, std::size(Spill));
    return Code && llvm::ArrayRef(*Code) == llvm::ArrayRef(Spill);
  }
  const auto Code = codeWords(Image, Entry, std::size(Leaf));
  return Code && Image.hasExecutableCodeOwnerRange(Entry, sizeof(Leaf)) &&
         llvm::ArrayRef(*Code) == llvm::ArrayRef(Leaf);
}

namespace {
std::optional<va_t> guardedResumeAddress(const LowFunc &Function) {
  if (!Function.ExceptionMetadata || !Function.ExceptionMetadata->GSCookie ||
      !Function.ExceptionMetadata->Cxx ||
      Function.ExceptionMetadata->Cxx->TryBlocks.size() != 1 ||
      Function.ExceptionMetadata->Cxx->TryBlocks.front().Handlers.size() != 1)
    return {};
  const auto &Range = Function.ExceptionMetadata->CodeRange;
  // Load the result, deallocate locals, check the cookie, restore X19,
  // restore FP/LR and return.
  constexpr auto Tail = 6 * InsnBytes;
  if (Range.End <= Range.Begin || Range.End - Range.Begin <= Tail)
    return {};
  return Range.End - Tail;
}

std::optional<uint32_t> guardedLocalBytes(const BinaryImage &Image,
                                          const LowFunc &Function,
                                          const CookiePair &Pair) {
  const auto &EH = *Function.ExceptionMetadata;
  if (!EH.Cxx)
    return {};
  // The fixed prologue saves X19 next to FP and LR, calls push_cookie,
  // subtracts its local allocation and keeps the resulting SP in X19.
  // Its unwind codes can stop before the BL or include its allocation.
  auto Pro = codeWords(Image, Function.Entry, 6);
  if (!Pro || (*Pro)[0] != 0xa9be7bfd || (*Pro)[1] != 0xf9000bf3 ||
      (*Pro)[2] != 0x910003fd || Pair.Open != Function.Entry + 12 ||
      (*Pro)[5] != 0x910003f3 ||
      Function.Blocks.front().EndAddr < Function.Entry + 24)
    return {};
  const auto Init = Pair.Open + 8;
  const auto Restore = Pair.End + 4;
  // Every active cleanup needs the same base at the point of unwind.
  for (const auto &IP : EH.Cxx->IPMap)
    if (IP.State >= 0 && IP.IP <= Init)
      return {};
  bool Initialized = false;
  for (const auto &B : Function.Blocks)
    for (const auto &O : B.Ops) {
      if (!O.Output.isReg() || O.Output.Offset != a64reg::X19)
        continue;
      if (O.Addr == Restore)
        continue;
      if (Initialized || &B != &Function.Blocks.front() || O.Addr != Init ||
          O.Output.Size != 8)
        return {};
      Initialized = true;
    }
  if (!Initialized)
    return {};
  const uint32_t Local = ((*Pro)[4] >> 10) & 0xfff;
  const auto Extent =
      uint32_t(-int64_t(EH.GSCookie->CookieOffset)) + sizeof(uint64_t) + Local;
  if (!EH.Cxx->TryBlocks.empty()) {
    // LDR W0, [X19, #offset] must read local storage separate from the
    // reference the dispatcher writes when constructing the catch object.
    const auto Resume = guardedResumeAddress(Function);
    if (!Resume || Pair.End != *Resume + 2 * InsnBytes)
      return {};
    const auto Load = codeWords(Image, *Resume, 1);
    if (!Load || ((*Load)[0] & 0xffc003ffU) != 0xb9400260U)
      return {};
    const auto Offset = (((*Load)[0] >> 10) & 0xfff) * sizeof(uint32_t);
    const auto &H = EH.Cxx->TryBlocks.front().Handlers.front();
    const int64_t Result = int64_t(Offset) - int64_t(Extent);
    const int64_t Object = H.CatchObjectOffset;
    if (Offset >= Local || (Result < Object + int64_t(sizeof(uint64_t)) &&
                            Object < Result + int64_t(sizeof(uint32_t))))
      return {};
  }
  return Extent;
}

std::optional<uint32_t> decodedGuardFrame(const BinaryImage &Image,
                                          const LowFunc &Function,
                                          const CookiePair &Pair) {
  const auto Local = guardedLocalBytes(Image, Function, Pair);
  if (!Local || Function.ExceptionMetadata->Cxx->TryBlocks.empty())
    return Local;
  // A real catch must publish this exact disconnected root. Discovery
  // alone cannot establish that the caller ever resumes at the epilogue.
  if (Function.CxxContinuationEntries.size() != 1)
    return {};
  const auto &Entry = Function.CxxContinuationEntries.front();
  const auto &EH = *Function.ExceptionMetadata;
  const auto &H = EH.Cxx->TryBlocks.front().Handlers.front();
  if (Entry.Target != Pair.End - 2 * InsnBytes ||
      Entry.SourceEntry != H.HandlerVA || Entry.ReturnSeq < 0)
    return {};
  const auto *Child = coff_loader::arm64CatchRecord(Image, EH, H.HandlerVA);
  if (!Child || Entry.ReturnAddr < Child->CodeRange.Begin ||
      Entry.ReturnAddr >= Child->CodeRange.End ||
      Child->CodeRange.End - Entry.ReturnAddr < InsnBytes ||
      Entry.ReturnAddr % InsnBytes)
    return {};
  const auto Ret = codeWords(Image, Entry.ReturnAddr, 1);
  if (!Ret || Ret->front() != 0xd65f03c0)
    return {};
  const auto B = llvm::find_if(Function.Blocks, [&](const LowBlock &Block) {
    return Block.StartAddr == Entry.Target;
  });
  if (B == Function.Blocks.end() || !B->Preds.empty() ||
      !B->ExceptionalPreds.empty() || B->EndAddr != EH.CodeRange.End)
    return {};
  return Local;
}

} // namespace

std::optional<Arm64GuardedResume> arm64GuardedResume(const BinaryImage &Image,
                                                     const LowFunc &Function) {
  const auto Resume = guardedResumeAddress(Function);
  if (!Resume)
    return {};
  const auto Pair = provePair(Image, Function, Resume);
  if (!Pair)
    return {};
  const auto Local = guardedLocalBytes(Image, Function, *Pair);
  if (!Local)
    return {};
  return Arm64GuardedResume{*Resume, *Local};
}

std::optional<uint32_t> arm64CxxGuardFrame(const BinaryImage &Image,
                                           const LowFunc &Function) {
  if (!Function.ExceptionMetadata || !Function.ExceptionMetadata->Cxx ||
      !Function.ExceptionMetadata->GSCookie)
    return {};
  const auto Pair = provePair(Image, Function);
  if (!Pair)
    return {};
  return decodedGuardFrame(Image, Function, *Pair);
}

void prependArm64FrameRegister(LowBlock &Block, uint64_t Reg, uint64_t Base,
                               uint64_t Bytes, int Seq) {
  constexpr uint16_t Width = sizeof(uint64_t);
  LowOp Init;
  Init.Addr = Block.StartAddr;
  Init.Seq = Seq;
  Init.Opcode = NdOp::INT_SUB;
  Init.Output = NdVar::reg(Reg, Width);
  Init.addInput(NdVar::reg(Base, Width));
  Init.addInput(NdVar::scalar(Bytes, Width));
  Block.Ops.insert(Block.Ops.begin(), Init);
  for (auto &Boundary : Block.InstructionBoundaries)
    ++Boundary.FirstOp;
}

std::optional<LowFunc> projectArm64StackCookie(const BinaryImage &Image,
                                               const LowFunc &Function) {
  auto Pair = provePair(Image, Function);
  if (!Pair)
    return std::nullopt;
  LowFunc Projection = Function;
  expandCookiePair(Projection, *Pair, Arch::AArch64);
  if (Function.ExceptionMetadata->Cxx &&
      !Function.ExceptionMetadata->Cxx->TryBlocks.empty()) {
    const auto Local = decodedGuardFrame(Image, Function, *Pair);
    if (!Local)
      return std::nullopt;
    // Verify the unmodified caller before seeding the disconnected entry.
    // FP is above the pair pushed by the cookie helper, X19 and SP below.
    const auto Target = Function.CxxContinuationEntries.front().Target;
    const auto Frame = codedFrame(*Function.ExceptionMetadata);
    for (auto &Block : Projection.Blocks) {
      if (Block.StartAddr != Target)
        continue;
      // provePair admitted only external edges from the now expanded BL.
      Block.ExceptionalSuccs.clear();
      prependArm64FrameRegister(Block, a64reg::SP, a64reg::SP, *Local, -1);
      prependArm64FrameRegister(Block, a64reg::X19, a64reg::SP, *Local, -2);
      prependArm64FrameRegister(Block, a64reg::X29, a64reg::SP,
                                Frame->FramePointer, -3);
    }
  }
  return Projection;
}

llvm::Expected<SEHLocalUnwindConvention>
aarch64Convention(const LowFunc &Function, const TargetRegInfo &TRI,
                  size_t &WorkRemaining) {
  if (!WorkRemaining)
    return refuse("work budget exhausted in the convention");
  --WorkRemaining;
  if (!Function.ExceptionMetadata || TRI.PointerSize != 8)
    return refuse("no ARM64 exception metadata");
  const std::optional<CodedFrame> Frame =
      codedFrame(*Function.ExceptionMetadata);
  if (!Frame || !Frame->Allocation || Frame->Allocation % 16)
    return refuse("the unwind codes fix no frame and frame pointer");
  // The cookie slot, allocated by the one helper the prologue calls, is what
  // the body's own arithmetic does not show.
  const std::optional<DecodedPrologue> Decoded =
      decodedPrologue(Function, TRI, WorkRemaining);
  const uint64_t Unseen =
      Function.ExceptionMetadata->GSCookie && Decoded && Decoded->Calls == 1
          ? kCookieSlotBytes
          : 0;
  SEHLocalUnwindConvention Convention;
  Convention.Routine = kRoutine;
  // Where a frame pointer restores the stack pointer for the unwinder, the
  // codes need not record what the body allocates below it.
  Convention.BodySP = -static_cast<int64_t>(
      Decoded && Decoded->BodyAllocation + Unseen >= Frame->Allocation
          ? Decoded->BodyAllocation
          : Frame->Allocation);
  // The EstablisherFrame the unwinder computes, and so the frame a local
  // unwind names, is the stack pointer the function was entered with; the
  // runtime hands the handlers the frame pointer.
  Convention.TargetFrame = static_cast<int64_t>(Unseen);
  Convention.CookieInCallee = Unseen != 0;
  Convention.HandlerFrame = -static_cast<int64_t>(Frame->FramePointer);
  // The GS data places the cookie from the EstablisherFrame.
  Convention.GSCookieFrame = Convention.TargetFrame;
  Convention.CalleeHomeBytes = 0;
  // The C-specific handler steps an unwound frame's control PC back by one
  // instruction, to the `bl` itself.
  Convention.ControlPcIsReturnAddress = false;
  Convention.ResumeReturnValue = 0;
  Convention.HandlersSeeParentRegisters = true;
  Convention.FramePointerIsHandlerFrame = true;
  return Convention;
}

std::set<va_t> aarch64UnwindTargets(const LowFunc &Function,
                                    const BinaryImage &Image,
                                    const TargetRegInfo &TRI) {
  return surveyUnwindTargets(Function, Image, TRI, kRoutine);
}

const Import *aarch64VeneerImport(const BinaryImage &Image, va_t Address) {
  if (Image.Arch != Arch::AArch64)
    return nullptr;
  // adrp xN, page; ldr xN, [xN, #slot]; br xN, with xN x16 or x17
  const auto W = codeWords(Image, Address, 3);
  if (!W)
    return nullptr;
  const uint32_t Reg = (*W)[0] & 0x1f;
  const std::optional<va_t> Slot = pageLoad((*W)[0], (*W)[1], Address, Reg);
  if (!Slot || (Reg != 16 && Reg != 17) ||
      ((*W)[2] & 0xfffffc1fu) != 0xd61f0000u || (((*W)[2] >> 5) & 0x1f) != Reg)
    return nullptr;
  return importInSlot(Image, *Slot);
}

llvm::StringRef aarch64OwnUnwindRoutine(const BinaryImage &Image,
                                        va_t Address) {
  if (Image.Arch != Arch::AArch64)
    return {};
  // The frame record, RtlUnwind's address when it comes from an import slot,
  // the two zero arguments, and the call: ten instructions at most.
  constexpr size_t MaxInstructions = 10;
  constexpr llvm::StringLiteral Unwinder("RtlUnwind");
  const auto IsScratch = [](uint32_t Reg) { return Reg >= 8 && Reg <= 17; };
  // What an address computation left in a scratch register.
  std::map<uint32_t, va_t> Known;
  std::optional<uint32_t> Loaded;
  bool NoRecord = false, NoValue = false;
  for (size_t I = 0; I < MaxInstructions; ++I) {
    const va_t At = Address + I * InsnBytes;
    const auto Word = codeWords(Image, At, 1);
    if (!Word)
      return {};
    const uint32_t W = Word->front();
    const uint32_t Written = W & 0x1f, Base = (W >> 5) & 0x1f;
    switch (W) {
    case 0xd503237f: // pacibsp
    case 0xa9bf7bfd: // stp x29, x30, [sp, #-16]!
    case 0x910003fd: // mov x29, sp
      continue;
    case 0xd2800002: // mov x2, #0
      NoRecord = true;
      continue;
    case 0xd2800003: // mov x3, #0
      NoValue = true;
      continue;
    default:
      break;
    }
    if (const std::optional<va_t> Target = directBL(W, At))
      return NoRecord && NoValue &&
                     entersSystemUnwinder(Image, *Target, Unwinder)
                 ? llvm::StringRef(kRoutine)
                 : llvm::StringRef();
    if ((W & 0xfffffc1fu) == 0xd63f0000u) // blr xN
      return NoRecord && NoValue && Loaded == Base ? llvm::StringRef(kRoutine)
                                                   : llvm::StringRef();
    if (!IsScratch(Written))
      return {};
    if (const auto Page = adrpPage(W, At)) {
      Known[Written] = Page->first;
      continue;
    }
    const auto From = Known.find(Base);
    if (From == Known.end())
      return {};
    if ((W & 0xffc00000u) == 0x91000000u) { // add xD, xN, #imm
      Known[Written] = From->second + ((W >> 10) & 0xfff);
      continue;
    }
    // ldr xT, [xN, #imm], or the ldar xT, [xN] of a guarded import slot
    va_t Slot = From->second;
    if ((W & 0xffc00000u) == 0xf9400000u)
      Slot += ((W >> 10) & 0xfff) * 8;
    else if ((W & 0xfffffc00u) != 0xc8dffc00u)
      return {};
    if (!isSystemUnwinder(importInSlot(Image, Slot), Unwinder))
      return {};
    Known.erase(Written);
    Loaded = Written;
  }
  return {};
}

} // namespace neverd::seh_local_unwind
