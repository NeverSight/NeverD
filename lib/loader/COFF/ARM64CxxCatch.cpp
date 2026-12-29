//===- ARM64CxxCatch.cpp - Nested ARM64 FH3 catch frames -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A reference catch may throw a second object, handle it locally and
/// resume inside the first catch. Require the FH3 graph and the instructions
/// to agree on the object slots, unwind actions and all three returns.
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/ARM64CxxCatch.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64UnwindFrame.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::coff_loader {
namespace {
struct Code {
  const BinaryImage &Image;

  bool available(va_t Start, unsigned Size) const {
    return Start && !(Start & 3) && Start <= UINT64_MAX - Size &&
           Image.isCodeRange(Start, Size) && Image.readVA(Start, Size) &&
           !Image.hasBytePatchIn(Start, Size) &&
           !Image.functionHasBytePatch(Start);
  }

  uint32_t word(va_t Address) const {
    return llvm::support::endian::read32le(Image.readVA(Address, 4));
  }

  va_t call(va_t Address) const {
    const auto Insn = word(Address);
    if ((Insn >> 26) != 0x25)
      return 0;
    return Address + llvm::SignExtend64<26>(Insn) * 4;
  }

  // ADRP followed by ADD, or the scaled LDR in a PE import thunk.
  va_t address(va_t At, unsigned R, bool Load = false) const {
    const auto Page = word(At);
    const auto Offset = word(At + 4);
    if ((Page & 0x9f00001fU) != (0x90000000U | R) ||
        (Offset & 0xffc003ffU) !=
            ((Load ? 0xf9400000U : 0x91000000U) | (R << 5) | R))
      return 0;
    const auto Imm = ((Page >> 3) & 0x1ffffcU) | ((Page >> 29) & 3);
    return (At & ~va_t(0xfff)) + llvm::SignExtend64<21>(Imm) * 4096 +
           ((Offset >> 10) & 0xfff) * (Load ? 8 : 1);
  }

  bool throwThunk(va_t At) const {
    if (!available(At, 12) || word(At + 8) != 0xd61f0200)
      return false;
    const auto Slot = address(At, 16, true);
    const auto *I = Slot ? Image.findImportAt(Slot) : nullptr;
    return I && !I->IsDelayImport && I->IATAddr == Slot &&
           I->Name == "_CxxThrowException" &&
           isX86CxxExceptionProvider(I->Module) &&
           Image.isValidImportStorageSlot(Slot, I->Name) &&
           !Image.ConflictingImportStorageSlots.count(Slot) &&
           !Image.hasBytePatchIn(Slot, 8);
  }

  // The derived constructor saves only LR, calls the base constructor,
  // writes its vptr through X0 and returns. Every instruction of the base
  // constructor leaves X0 untouched too. A void prototype alone says
  // nothing about the physical register after either call.
  bool preservesObject(va_t Ctor) const {
    if (!available(Ctor, 28) || word(Ctor) != 0xf81f0ffe ||
        word(Ctor + 16) != 0xf9000008 || word(Ctor + 20) != 0xf84107fe ||
        word(Ctor + 24) != 0xd65f03c0)
      return false;
    const auto Base = call(Ctor + 4);
    if (!available(Base, 24) || word(Base + 8) != 0xf9000008 ||
        (word(Base + 12) & 0xffe0001f) != 0x52800008 ||
        word(Base + 16) != 0xb9000808 || word(Base + 20) != 0xd65f03c0)
      return false;
    for (va_t Table : {address(Ctor + 8, 8), address(Base, 8)}) {
      const auto *S = Image.getSegmentFor(Table);
      if (!Table || !S || !S->isReadable() || S->isWritable() ||
          S->isExecutable() || !Image.readVA(Table, 8) ||
          Image.hasBytePatchIn(Table, 8))
        return false;
    }
    return true;
  }
};

bool nestedStates(const CxxExceptionInfo &Cxx) {
  if (Cxx.NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Cxx.NativeFuncInfoVA || Cxx.HasDynamicStackAlignment ||
      Cxx.TryBlocks.size() != 3 || Cxx.IPMap.size() != 8 ||
      Cxx.UnwindMap.size() != 8 || !Cxx.hasValidStateGraph())
    return false;
  // The first catch runs at floor 4. Only the try at state 5 may take
  // its exception locally. An escaping exception reaches the parent
  // with the first catch active and is handled by the enclosing catch.
  auto Level = [&](unsigned I, int Lo, int Hi, int Top, int Offset) {
    const auto &T = Cxx.TryBlocks[I];
    if (T.TryLow != Lo || T.TryHigh != Hi || T.CatchHigh != Top ||
        T.Handlers.size() != 1)
      return false;
    const auto &H = T.Handlers.front();
    return H.HandlerVA && H.CatchObjectOffset == Offset &&
           !H.ParentFrameOffset && H.ContinuationVAs.empty() &&
           (Offset ? H.Adjectives == 8 && H.TypeDescriptorVA
                   : H.Adjectives == 0x40 && !H.TypeDescriptorVA);
  };
  if (!Level(0, 2, 3, 6, -56) || !Level(1, 5, 5, 6, -80) ||
      !Level(2, 0, 6, 7, 0))
    return false;
  constexpr std::array<int, 8> Next{-1, 0, 1, 2, 1, 4, 4, -1};
  using Kind = CxxUnwindAction::ActionKind;
  for (unsigned I = 0; I < Next.size(); ++I) {
    const auto &A = Cxx.UnwindMap[I];
    const bool Cleanup = I == 1 || I == 3;
    if (A.ToState != Next[I] ||
        A.Kind != (Cleanup ? Kind::Direct : Kind::None) ||
        (A.ActionVA != 0) != Cleanup || A.ObjectOffset)
      return false;
  }
  return true;
}

// A lookup by containing range may pick the smaller of two records at
// the same address. Neither is authoritative for a direct catch return.
const ExceptionFunction *uniqueEntry(const ExceptionInfo &Table, va_t Entry) {
  const auto &Index = Table.FunctionIndex;
  const auto &Functions = Table.Functions;
  if (Index.size() != Functions.size())
    return nullptr;
  auto It = std::partition_point(Index.begin(), Index.end(), [&](size_t I) {
    return I < Functions.size() && Functions[I].CodeRange.Begin < Entry;
  });
  if (It == Index.end() || *It >= Functions.size())
    return nullptr;
  const auto &Found = Functions[*It++];
  if (Found.CodeRange.Begin != Entry ||
      (It != Index.end() &&
       (*It >= Functions.size() || Functions[*It].CodeRange.Begin == Entry)))
    return nullptr;
  return &Found;
}

} // namespace

const ExceptionFunction *arm64CatchRecord(const BinaryImage &Image,
                                          const ExceptionFunction &Parent,
                                          va_t Entry) {
  const auto *Handler = uniqueEntry(Image.ExceptionMetadata, Entry);
  if (!Parent.Cxx || !Parent.Cxx->NativeFuncInfoVA ||
      Parent.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Handler || Handler->CodeRange.End <= Entry ||
      Handler->Kind != RuntimeFunctionKind::Primary ||
      Handler->Personality != ExceptionPersonality::CxxFrameHandler3 ||
      Handler->Encoding != ExceptionEncoding::ARM64Unpacked ||
      Handler->GSCookie ||
      Handler->ParseStatus != ExceptionParseStatus::Complete || !Handler->Cxx ||
      Handler->Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
      !Handler->Cxx->IsCatchFunclet || Handler->Cxx->HasDynamicStackAlignment ||
      Handler->Cxx->NativeFuncInfoVA != Parent.Cxx->NativeFuncInfoVA ||
      Handler->Cxx->MaxState != Parent.Cxx->MaxState ||
      Handler->Cxx->TryBlocks != Parent.Cxx->TryBlocks ||
      Handler->Cxx->UnwindMap != Parent.Cxx->UnwindMap ||
      Handler->Cxx->IPMap != Parent.Cxx->IPMap ||
      msvcCxxPart(*Parent.Cxx, Entry).Role != MsvcCxxRole::CatchBlock ||
      Image.functionHasBytePatch(Entry) ||
      Image.hasBytePatchIn(Entry, Handler->CodeRange.End - Entry))
    return nullptr;
  return Handler;
}

std::optional<ARM64NestedCatch> arm64NestedCatch(const BinaryImage &Image,
                                                 const ExceptionFunction &EH) {
  if (Image.Arch != Arch::AArch64 || !Image.isCOFF() || Image.IsRelocatable ||
      !Image.Base || !EH.Cxx || !nestedStates(*EH.Cxx))
    return std::nullopt;
  const auto &C = *EH.Cxx;
  const Code B{Image};
  const auto &First = C.TryBlocks[0].Handlers.front();
  const auto &Second = C.TryBlocks[1].Handlers.front();
  const va_t P = C.IPMap.front().IP;
  const va_t H = First.HandlerVA;
  const va_t I = Second.HandlerVA;
  const va_t F = C.TryBlocks[2].Handlers.front().HandlerVA;
  const auto Record = [&](va_t A, unsigned Length) {
    const auto *E = Image.ExceptionMetadata.findFunction(A);
    if (!E || E->Kind != RuntimeFunctionKind::Primary ||
        E->Encoding != ExceptionEncoding::ARM64Unpacked ||
        E->Personality != ExceptionPersonality::CxxFrameHandler3 ||
        E->ParseStatus != ExceptionParseStatus::Complete || E->GSCookie ||
        !B.available(A, Length) || E->CodeRange.Begin != A ||
        E->CodeRange.End != A + Length || !E->Cxx ||
        E->Cxx->NativeFuncInfoVA != C.NativeFuncInfoVA ||
        E->Cxx->IPMap != C.IPMap || E->Cxx->TryBlocks != C.TryBlocks ||
        E->Cxx->UnwindMap != C.UnwindMap)
      return false;
    const auto Frame = decodeARM64UnwindFrame(*E);
    return Frame &&
           (A == P ? Frame->StackBytes == 96 && Frame->FramePointerBytes == 32
                   : Frame->StackBytes == 16);
  };
  if (!Record(P, 108) || !Record(H, 68) || !Record(I, 44) || !Record(F, 28))
    return std::nullopt;
  const std::array<CxxIPState, 8> Map{{{P, -1},
                                       {P + 64, 3},
                                       {P + 76, -1},
                                       {H, 4},
                                       {H + 52, 5},
                                       {H + 64, 4},
                                       {F, 7},
                                       {I, 6}}};
  if (!std::equal(Map.begin(), Map.end(), C.IPMap.begin()))
    return std::nullopt;

  // The first throw uses the freshly initialized word. No intervening
  // call may move the establisher or replace that word. The two cleanup
  // entries and the continuation all call the same nonthrowing leaf.
  const auto Init = B.call(P + 36);
  const auto Cleanup = B.call(P + 84);
  if (!B.available(Init, 8) || B.word(Init) != 0xb9000001 ||
      B.word(Init + 4) != 0xd65f03c0 || B.call(P + 48) != Init ||
      B.call(P + 60) != Init || B.word(P + 12) != 0x92800020 ||
      (B.word(P + 16) & 0x9f00001fU) != 0x90000008 ||
      (B.word(P + 20) & 0xffe0001fU) != 0x52800001 ||
      B.word(P + 24) != 0xf80103a0 || B.word(P + 28) != 0xd10013a0 ||
      (B.word(P + 32) & 0xffc003ffU) != 0xb900011f ||
      B.word(P + 40) != 0xd10023a0 ||
      (B.word(P + 44) & 0xffe0001fU) != 0x52800001 ||
      B.word(P + 52) != 0xd10033a0 ||
      (B.word(P + 56) & 0xffe0001fU) != 0x52800001 ||
      !B.available(Cleanup, 24) ||
      (B.word(Cleanup) & 0x9f00001fU) != 0x90000008 ||
      B.word(Cleanup + 4) != 0xb9400009 ||
      (B.word(Cleanup + 8) & 0xffc003ffU) != 0xb940010a ||
      B.word(Cleanup + 12) != 0x0b090149 ||
      B.word(Cleanup + 16) != (B.word(Cleanup + 8) ^ 0x00400003U) ||
      B.word(Cleanup + 20) != 0xd65f03c0)
    return std::nullopt;

  // The shared epilogue has just two entries: a direct continuation and
  // a branch from the other continuation after an AAPCS64 call. That
  // call must preserve the frame pointer used by the final result load.
  if (B.word(P) != 0xd10183ff || B.word(P + 4) != 0xa9047bfd ||
      B.word(P + 8) != 0x910103fd || B.word(P + 76) != 0xd4200020 ||
      B.word(P + 80) != 0xd10013a0 || B.word(P + 88) != 0x14000001 ||
      B.word(P + 92) != 0xb85cc3a0 || B.word(P + 96) != 0xa9447bfd ||
      B.word(P + 100) != 0x910183ff || B.word(P + 104) != 0xd65f03c0)
    return std::nullopt;
  for (unsigned K : {1u, 3u}) {
    const auto A = C.UnwindMap[K].ActionVA;
    if (!B.available(A, 20) || B.word(A) != 0xa9bf7bfd ||
        B.word(A + 4) != (K == 1 ? 0xd10013a0 : 0xd10023a0) ||
        B.call(A + 8) != Cleanup || B.word(A + 12) != 0xa8c17bfd ||
        B.word(A + 16) != 0xd65f03c0)
      return std::nullopt;
  }
  // Catch slots are relative to incoming SP. The projected frame pointer
  // is 32 bytes below it. The second object occupies [FP-40, FP-24).
  if (B.word(H) != 0xa9bf7bfd || B.word(H + 4) != 0xf85e83a8 ||
      B.word(H + 8) != 0xb9400108 ||
      (B.word(H + 12) & 0xffc003ffU) != 0x7100011f ||
      B.word(H + 16) != 0x540000e0 ||
      (B.word(H + 20) & 0xffe0001fU) != 0x12800008 ||
      B.word(H + 24) != 0xb81cc3a8 || B.address(H + 28, 0) != P + 80 ||
      B.word(H + 36) != 0xa8c17bfd || B.word(H + 40) != 0xd65f03c0 ||
      B.word(H + 44) != 0xd100a3a0 || !B.preservesObject(B.call(H + 48)) ||
      B.word(H + 64) != 0xd4200020 || B.word(I) != 0xa9bf7bfd ||
      B.word(I + 4) != 0xf85d03a8 || B.word(I + 8) != 0xf85e83a9 ||
      B.address(I + 12, 0) != H + 28 || B.word(I + 20) != 0xb9400908 ||
      B.word(I + 24) != 0xb9400129 || B.word(I + 28) != 0x0b080128 ||
      B.word(I + 32) != 0xb81cc3a8 || B.word(I + 36) != 0xa8c17bfd ||
      B.word(I + 40) != 0xd65f03c0 || B.word(F) != 0xa9bf7bfd ||
      (B.word(F + 4) & 0xffe0001fU) != 0x12800008 ||
      B.address(F + 8, 0) != P + 92 || B.word(F + 16) != 0xb81cc3a8 ||
      B.word(F + 20) != 0xa8c17bfd || B.word(F + 24) != 0xd65f03c0)
    return std::nullopt;

  const auto Thunk = B.call(H + 60);
  if (!B.throwThunk(Thunk) || Thunk != B.call(P + 72))
    return std::nullopt;
  const auto OuterInfo = B.address(P + 64, 1), InnerInfo = B.address(H + 52, 1);
  if (!OuterInfo || !InnerInfo || Image.hasBytePatchIn(OuterInfo, 16) ||
      Image.hasBytePatchIn(InnerInfo, 16))
    return std::nullopt;
  const auto Outer = readX64ThrowInfo(Image, OuterInfo);
  const auto Inner = readX64ThrowInfo(Image, InnerInfo);
  if (!Outer || Outer->Destructor || Outer->CatchableTypes.size() != 1 ||
      Outer->Attributes ||
      Outer->CatchableTypes[0].TypeDescriptor != First.TypeDescriptorVA ||
      Outer->CatchableTypes[0].Size != 4 || !Inner || Inner->Attributes ||
      Inner->CatchableTypes.size() != 2 ||
      Inner->CatchableTypes[1].TypeDescriptor != Second.TypeDescriptorVA ||
      !B.available(Inner->Destructor, 4) ||
      B.word(Inner->Destructor) != 0xd65f03c0 ||
      !Image.isFunctionEntryCandidateAt(Inner->Destructor))
    return std::nullopt;
  for (const auto &T : Inner->CatchableTypes)
    if (T.Size != 16 || T.Properties || T.MemberDisplacement ||
        T.VBTableDisplacement != -1 || T.VBEntryDisplacement ||
        !T.CopyFunction || !Image.isFunctionEntryCandidateAt(T.CopyFunction))
      return std::nullopt;
  return ARM64NestedCatch{P,  H, I, H + 28, P + 92, H + 52, Inner->Destructor,
                          40, 32};
}
} // namespace neverd::coff_loader
