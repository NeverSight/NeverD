//===- SEHStackCookie.cpp - Windows Thumb stack checks --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MSVC's Thumb push routine allocates four bytes in its caller. The pop
/// routine and the final verifier have fragment unwind records. Neither can
/// be treated as an ordinary C call just because a BL can reach it. Prove
/// the entire convention from the image before projecting either caller.
///
//===----------------------------------------------------------------------===//

#include "../SEHArmCookieDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/low/ThumbCxxFrame.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/loader/COFF/COFFUnwindARM.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/object/COFFThumbMove.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>

namespace neverd::seh_local_unwind {

namespace {

using llvm::support::endian::read16le;
using llvm::support::endian::read32le;
using Kind = RuntimeFunctionKind;

constexpr unsigned Word = 4;
constexpr unsigned BLBytes = branch::ThumbWideInstructionBytes;

/// Distances in the runtime from the start of the push routine. Each
/// procedure is independently bounded by its own .pdata record.
constexpr unsigned Pop = 24;
constexpr unsigned Wrapper = 52;
constexpr unsigned Verify = 76;
constexpr unsigned Report = 96;

bool linkedThumbPE(const BinaryImage &I) {
  return I.Arch == Arch::ARM && I.Format == BinaryFormat::COFF &&
         !I.IsRelocatable && I.Bits == Bitness::Bits32 &&
         I.BytePatchRanges.empty();
}

bool storage(const BinaryImage &I, va_t Addr) {
  const auto *S = I.getSegmentFor(Addr);
  return Addr % Word == 0 && S && S->isReadable() && S->isWritable() &&
         !S->isExecutable() && S->contains(Addr + Word - 1);
}

const uint8_t *procedure(const BinaryImage &I, va_t At, size_t Size, Kind K) {
  const auto *EH = I.ExceptionMetadata.findFunctionEntry(At);
  if (!EH || At % 2 || EH->ParseStatus != ExceptionParseStatus::Complete ||
      EH->Encoding != ExceptionEncoding::ARM32Unpacked || EH->Kind != K ||
      EH->CodeRange.size() != Size || !EH->FragmentRanges.empty() ||
      I.instructionModeAt(At) != InstructionMode::Thumb ||
      !I.hasExecutableCodeOwnerRange(At, Size))
    return nullptr;
  return I.readVA(At, Size);
}

bool matches(const uint8_t *Code, std::initializer_list<uint16_t> Halfwords) {
  for (const auto H : Halfwords) {
    if (read16le(Code) != H)
      return false;
    Code += 2;
  }
  return true;
}

std::optional<va_t> directBL(const BinaryImage &I, va_t At) {
  const auto *Code = I.readVA(At, BLBytes);
  if (!Code || !I.hasExecutableCodeOwnerRange(At, BLBytes))
    return {};
  auto B = decodeDirectBranch(Arch::ARM, InstructionMode::Thumb, Code, BLBytes,
                              At, {.Calls = true});
  return B && B->TargetIsThumb ? B->target() : std::nullopt;
}

/// Check both constant-building pairs, both comparisons, and every transfer
/// through the stack-aligning wrapper to the terminal failure routine.
bool runtime(const BinaryImage &I, va_t Save, va_t Cookie) {
  if (Save % Word || Save > UINT32_MAX - Report - 44)
    return false;
  const auto *S = procedure(I, Save, Pop, Kind::Primary);
  const auto *P = procedure(I, Save + Pop, Wrapper - Pop, Kind::Fragment);
  const auto *W = procedure(I, Save + Wrapper, Verify - Wrapper, Kind::Primary);
  const auto *V = procedure(I, Save + Verify, 14, Kind::Fragment);
  const auto *R = procedure(I, Save + Report, 34, Kind::Primary);
  if (!S || !P || !W || !V || !R)
    return false;
  const auto LoadsCookie = [&](const uint8_t *Code) {
    const auto Pair = COFFThumbMove::read(Code);
    return Pair && Pair->Register == 12 && Pair->Value == Cookie;
  };
  // sub sp, #4; mov32t ip, cookie; ldr ip, [ip]; sub ip, sp, ip; str ip, [sp]
  if (read16le(S) != 0xb081 || !LoadsCookie(S + 2) ||
      !matches(S + 10,
               {0xf8dc, 0xc000, 0xebad, 0x0c0c, 0xf8cd, 0xc000, 0x4770}))
    return false;
  // On mismatch, MOV R0,R3 falls through to the wrapper. Success leaves R0
  // unchanged, restores SP and returns directly.
  if (!LoadsCookie(P) ||
      !matches(P + 8, {0x9b00, 0xf8dc, 0xc000, 0xebad, 0x0303, 0x4563, 0xd101,
                       0xb001, 0x4770, 0x4618}) ||
      !matches(W, {0xb510, 0x466c, 0x46ec, 0xf02c, 0x0c07, 0x46e5}) ||
      directBL(I, Save + Wrapper + 12) != Save + Verify ||
      !matches(W + 16, {0x46a5, 0xe8bd, 0x4010, 0x4770}))
    return false;
  // Both pointers come from literal pools outside the procedure ranges.
  // A writable pool could retarget a load after the image was inspected.
  const auto *Text = I.getSegmentFor(Save);
  if (!Text || Text->isWritable() || !Text->isReadable() ||
      !Text->contains(Save + Report + 43))
    return false;
  const auto *Literal = I.readVA(Save + Verify + 16, Word);
  const auto *Literals = I.readVA(Save + Report + 36, 2 * Word);
  if (!Literal || !Literals || read32le(Literal) != Cookie ||
      read32le(Literals + Word) != Cookie || read32le(Literals) == Cookie ||
      !storage(I, read32le(Literals)) ||
      !matches(V, {0xf8df, 0xc00c, 0xf8dc, 0xc000, 0x4560, 0xd103, 0x4770}) ||
      !matches(R, {0xb508, 0xb082, 0xf8df, 0xc01c, 0xf8dc, 0xc000, 0xf8cd,
                   0xc004, 0xf8df, 0xc014, 0xf8dc, 0xc000, 0xf8cd, 0xc000}) ||
      read16le(R + 32) != 0xdefe)
    return false;
  auto Target = directBL(I, Save + Report + 28);
  return Target && isArm32CookieFailure(I, *Target);
}

bool matchesBL(const BinaryImage &I, const LowBlock &B,
               const LowInstructionBoundary &A, va_t Target) {
  if (A.Size != BLBytes || A.OpCount != 3 || A.FirstOp >= B.Ops.size() ||
      B.Ops.size() - A.FirstOp < A.OpCount ||
      A.Control != LowInstructionControl::Call ||
      (A.Immediate && *A.Immediate != Target) ||
      directBL(I, A.Address) != Target)
    return false;
  const auto Copy = [&](const LowOp &O, uint64_t Reg) {
    return O.Addr == A.Address && O.Opcode == NdOp::COPY &&
           O.Output == NdVar::reg(Reg, Word) && O.NumInputs == 1 &&
           O.Inputs[0].isConst() && O.Inputs[0].Offset == A.Address + BLBytes;
  };
  const auto &Call = B.Ops[A.FirstOp + 2];
  return Copy(B.Ops[A.FirstOp], armreg::PC) &&
         Copy(B.Ops[A.FirstOp + 1], armreg::LR) && Call.Addr == A.Address &&
         Call.Opcode == NdOp::CALL && Call.NumInputs == 1 &&
         Call.Inputs[0].isConst() && Call.Inputs[0].Offset == Target &&
         Call.Output == NdVar::reg(armreg::R0, Word);
}

struct GuardFrame {
  va_t Open;
  va_t End;
  unsigned StackBytes;
};

/// Match the register saves, the call of the push helper, the local
/// allocation and R7. Require the inverse sequence on return and the
/// same slot displacement in the unwind record.
std::optional<GuardFrame> guardFrame(const BinaryImage &I, const LowFunc &F) {
  const auto &EH = *F.ExceptionMetadata;
  const auto &GS = *EH.GSCookie;
  // ARM's one-word aligned form decodes the word by subtracting it
  // from the address of the slot. The unflagged form compares it raw.
  if (GS.ParseStatus != ExceptionParseStatus::Complete || !GS.HasAlignment ||
      GS.Alignment || GS.AlignmentBaseOffset || GS.Payload.size() != Word ||
      read32le(GS.Payload.data()) != (uint32_t(GS.CookieOffset) | 1u) ||
      EH.Encoding != ExceptionEncoding::ARM32Unpacked ||
      EH.CodeRange.size() < 18 || !EH.PrologueSize)
    return {};
  if (EH.Personality == ExceptionPersonality::GSHandlerCheckEH) {
    const auto Frame = coff_loader::thumbFH3Frame(I, EH);
    if (!Frame || !Frame->SaveGuard || !Frame->CheckGuard ||
        F.Blocks.front().EndAddr < Frame->SaveGuard + BLBytes)
      return {};
    return GuardFrame{Frame->SaveGuard, Frame->CheckGuard, Frame->StackBytes};
  }
  if (EH.Personality != ExceptionPersonality::GSHandlerCheckSEH)
    return {};
  const auto *Pro = I.readVA(F.Entry, 18);
  if (!Pro)
    return {};
  const bool Homes = read16le(Pro) == 0xb403;
  auto Pair =
      [&](uint16_t Mask, unsigned Prefix,
          std::initializer_list<uint16_t> Pops) -> std::optional<GuardFrame> {
    const unsigned Suffix = Pops.size() * sizeof(uint16_t);
    if (EH.CodeRange.size() < Prefix + BLBytes + 4 + 2 + BLBytes + Suffix)
      return {};
    const va_t Open = F.Entry + Prefix;
    const va_t End = EH.CodeRange.End - Suffix - BLBytes;
    const auto *Epi = I.readVA(End - 2, 2 + BLBytes + Suffix);
    const auto Sub = read16le(Pro + Prefix + BLBytes);
    if (F.Blocks.front().EndAddr < Open + BLBytes || (Sub & 0xff80) != 0xb080 ||
        !(Sub & 0x7f) || read16le(Pro + Prefix + BLBytes + 2) != 0x466f ||
        !Epi || read16le(Epi) != (Sub ^ 0x80) ||
        !matches(Epi + 2 + BLBytes, Pops))
      return {};
    const unsigned Locals = (Sub & 0x7f) * Word;
    const auto Stack = coff_loader::thumbR7FrameBytes(EH, Locals, Mask, Homes);
    if (!Stack || GS.CookieOffset != -int(*Stack - Locals))
      return {};
    return GuardFrame{Open, End, *Stack};
  };
  // With homes for R0-R1, the final LDR consumes both homes after LR.
  if (matches(Pro, {0xb403, 0xe92d, 0x4890, 0xf10d, 0x0b08}))
    return Pair(0x4890, 10, {0xe8bd, 0x0890, 0xf85d, 0xfb0c});
  if (matches(Pro, {0xb403, 0xb590}))
    return Pair(0x4090, 4, {0xbc90, 0xf85d, 0xfb0c});
  // With no homes, the pop restores R4-R8 or R4-R7 and returns directly.
  if (matches(Pro, {0xe92d, 0x41f0}))
    return Pair(0x41f0, 4, {0xe8bd, 0x81f0});
  if (read16le(Pro) == 0xb5f0)
    return Pair(0x40f0, 2, {0xbdf0});
  return {};
}

std::optional<CookiePair> owner(const BinaryImage &I, const LowFunc &F,
                                va_t Cookie) {
  const auto Layout = guardFrame(I, F);
  if (!Layout)
    return {};
  const auto [Open, End, StackBytes] = *Layout;
  size_t Work = limits::kMaxSEHEstablisherFrameWork;
  auto Frame = sehLocalUnwindConvention(F, getTargetRegInfo(Arch::ARM), Work);
  if (!Frame) {
    llvm::consumeError(Frame.takeError());
    return {};
  }
  if (!Frame->CookieInCallee || Frame->BodySP != -int(StackBytes - Word))
    return {};
  auto Save = directBL(I, Open);
  if (!Save || directBL(I, End) != *Save + Pop || !runtime(I, *Save, Cookie))
    return {};
  const auto &First = F.Blocks.front();
  if (llvm::none_of(First.InstructionBoundaries, [&](const auto &A) {
        return A.Address == Open && matchesBL(I, First, A, *Save);
      }))
    return {};
  return CookiePair{
      Open,   End, *Save + Wrapper - 2, *Save + Wrapper, *Save + Wrapper,
      Cookie, 0};
}

/// The wrapper restores its incoming stack after the call. A language
/// handler instead returns ExceptionContinueSearch. In either case no
/// subsequent instruction consumes the verifier's condition flags.
std::optional<CookiePair> verifier(const BinaryImage &I, const LowFunc &F,
                                   va_t Cookie) {
  const auto &EH = *F.ExceptionMetadata;
  const auto Limit = EH.CodeRange.End;
  if (EH.CodeRange.size() < 12)
    return {};
  const auto *Tail = I.readVA(Limit - 8, 8);
  if (!Tail)
    return {};
  const bool Wrap = matches(Tail, {0x46a5, 0xe8bd, 0x4010, 0x4770});
  if (!Wrap && !matches(Tail + 2, {0x2001, 0xe8bd, 0x8800}))
    return {};
  const auto End = Limit - (Wrap ? 8 : 6) - BLBytes;
  auto Target = directBL(I, End);
  if (!Target || *Target < Verify)
    return {};
  const auto Save = *Target - Verify;
  if ((Wrap && Save + Wrapper != F.Entry) || !runtime(I, Save, Cookie))
    return {};
  return CookiePair{0,      End, *Target + 10, *Target + 12, Save + Report,
                    Cookie, 0};
}

std::optional<CookiePair> prove(const BinaryImage &I, const LowFunc &F) {
  if (!linkedThumbPE(I) || !F.ExceptionMetadata ||
      !I.DynInfo.SecurityCookieRVA || I.Base > UINT32_MAX ||
      I.DynInfo.SecurityCookieRVA > UINT32_MAX - I.Base ||
      !F.hasCompleteLiftCoverage() ||
      !F.UnsafeIndirectBranchAddresses.empty() ||
      !F.UnprovenReturnAddresses.empty() || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() ||
      !F.Blocks.front().ExceptionalPreds.empty() ||
      F.Blocks.size() >= size_t(std::numeric_limits<int>::max() - 1))
    return {};
  const auto &EH = *F.ExceptionMetadata;
  const auto Cookie = I.Base + I.DynInfo.SecurityCookieRVA;
  if (EH.Kind != Kind::Primary || EH.CodeRange.End > UINT32_MAX ||
      (EH.Encoding != ExceptionEncoding::ARM32Unpacked &&
       EH.Encoding != ExceptionEncoding::ARM32Packed) ||
      EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.CodeRange.Begin != F.Entry || !EH.CodeRange.isValid() ||
      !EH.FragmentRanges.empty() || !storage(I, Cookie))
    return {};
  auto Pair = EH.GSCookie ? owner(I, F, Cookie) : verifier(I, F, Cookie);
  if (!Pair)
    return {};
  const va_t Save = Pair->OnMismatch - (Pair->Open ? Wrapper : Report);
  const va_t Target = Save + (Pair->Open ? Pop : Verify);
  unsigned Entries = 0, Exits = 0, Returns = 0;
  bool Terminal = false;
  for (size_t Id = 0; Id < F.Blocks.size(); ++Id) {
    const auto &B = F.Blocks[Id];
    if (B.Id != int(Id) || B.InstructionBoundaries.empty() ||
        (B.StartAddr < Pair->FailureEnd && B.EndAddr > Pair->FailureBegin))
      return {};
    for (const auto &O : B.Ops) {
      if (!reserveCookieTemps(O, Pair->Fresh))
        return {};
      if (O.Opcode == NdOp::RETURN && (++Returns > 1 || &O != &B.Ops.back() ||
                                       B.EndAddr != EH.CodeRange.End))
        return {};
      if (O.Opcode == NdOp::CALL && O.NumInputs && O.Inputs[0].isConst()) {
        const auto T = O.Inputs[0].Offset;
        if (T == Save && (!Pair->Open || O.Addr != Pair->Open || ++Entries > 1))
          return {};
        if (T == Target && (O.Addr != Pair->End || ++Exits > 1))
          return {};
      }
      if (Pair->Open && O.Output == NdVar::reg(armreg::SP, Word) &&
          O.Addr != F.Entry && O.Addr != F.Entry + 2 &&
          O.Addr != Pair->Open + BLBytes && O.Addr != Pair->End - 2 &&
          O.Addr != Pair->End + BLBytes && O.Addr != EH.CodeRange.End - 4)
        return {};
    }
    for (const auto &A : B.InstructionBoundaries) {
      if (A.Control == LowInstructionControl::TailCall ||
          A.Control == LowInstructionControl::ConditionalReturn)
        return {};
      if (A.Address != Pair->End)
        continue;
      if (Terminal || (Pair->Open && B.StartAddr > Pair->End - 2) ||
          !B.Succs.empty() || !B.ExceptionalSuccs.empty() || B.Ops.empty() ||
          B.Ops.back().Opcode != NdOp::RETURN || !matchesBL(I, B, A, Target))
        return {};
      Terminal = true;
    }
  }
  if (Entries != unsigned(Pair->Open != 0) || Exits != 1 || Returns != 1 ||
      !Terminal)
    return {};
  return Pair;
}

} // namespace

bool isArm32CookieFailure(const BinaryImage &Image, va_t Entry) {
  if (!linkedThumbPE(Image) || !Image.isFunctionEntryCandidateAt(Entry))
    return false;
  const auto *Code = procedure(Image, Entry, 12, Kind::Primary);
  return Code &&
         matches(Code, {0xb403, 0xe92d, 0x4800, 0x46eb, 0x2002, 0xdefb});
}

std::optional<Arm32CookieSites> arm32CookieSites(const BinaryImage &Image,
                                                 const LowFunc &Function) {
  const auto Pair = prove(Image, Function);
  if (!Pair || !Pair->Open)
    return {};
  return Arm32CookieSites{
      Pair->Open,       Pair->End,
      Pair->Cookie,     Pair->FailureBegin,
      Pair->OnMismatch, Function.ExceptionMetadata->GSCookie->CookieOffset};
}

std::optional<LowFunc> projectArm32StackCookie(const BinaryImage &Image,
                                               const LowFunc &Function) {
  auto Pair = prove(Image, Function);
  if (!Pair)
    return {};
  LowFunc Projection = Function;
  expandCookiePair(Projection, *Pair, Arch::ARM);
  if (Function.ExceptionMetadata->Cxx && Pair->Open &&
      !Function.CxxContinuationEntries.empty()) {
    const auto Frame =
        coff_loader::thumbFH3SourceFrame(Image, *Function.ExceptionMetadata);
    if (!Frame)
      return {};
    projectThumbCxxFrame(
        Projection, {ThumbCxxFrame::Role::Parent, Frame->StackBytes, true});
  }
  return Projection;
}

} // namespace neverd::seh_local_unwind
