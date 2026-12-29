//===- FuncDetectorMIPS.cpp - Classic MIPS entry evidence ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Admit direct calls only when their complete execution unit can be lifted.
/// Each aligned word is a candidate, since a delay slot may also be entered
/// independently by another edge.
/// Distinguish local GOT pages from complete function pointers.
//===----------------------------------------------------------------------===//

#include "FuncDetectorDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/ELF/ELFProgramMetadata.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace neverd::func_detect_detail {

namespace {

/// Only the local prefix has anonymous page entries. The global suffix
/// names symbols, even when one of them happens to start on a page boundary.
std::map<va_t, va_t> localGOTPages(const BinaryImage &Img) {
  auto Dynamic = readELFProgramDynamicTable(Img);
  if (!Dynamic) {
    llvm::consumeError(Dynamic.takeError());
    return {};
  }
  std::optional<va_t> GOT, Count;
  for (const auto &D : *Dynamic) {
    if (D.Tag == llvm::ELF::DT_PLTGOT) {
      if (GOT)
        return {};
      GOT = D.Value;
    }
    if (D.Tag == llvm::ELF::DT_MIPS_LOCAL_GOTNO) {
      if (Count)
        return {};
      Count = D.Value;
    }
  }
  const auto Width = Img.getPointerSize();
  if (!GOT || !Count || *Count <= 2 || !Width ||
      *Count > (InvalidVA - *GOT) / Width)
    return {};
  std::map<va_t, va_t> Pages;
  const va_t End = *GOT + Width * *Count;
  auto It = Img.CodePtrRelocSlots.lower_bound(*GOT + 2 * Width);
  for (; It != Img.CodePtrRelocSlots.end() && *It < End; ++It) {
    if ((*It - *GOT) % Width)
      continue;
    if (const auto *Bytes = Img.readVA(*It, Width)) {
      const va_t Address =
          readPtr(Bytes, Width == 8, archLittleEndian(Img.Arch));
      if (!(Address & 0xffff) && Img.isFunctionEntryCandidateAt(Address))
        Pages.emplace(*It, Address);
    }
  }
  return Pages;
}

/// Admit one ordinary instruction or the expected direct call with its
/// delay slot. Neither may overwrite the loaded t9 value.
bool preservesT9(const BinaryImage &Img, Decoder &Dec, va_t At,
                 std::optional<va_t> Call = std::nullopt) {
  if (!Dec.selectMode(Img, At))
    return false;
  const int Size = Call ? 8 : 4;
  const auto *Bytes = Img.readVA(At, Size);
  DecodedExecutionUnit Unit;
  if (!Bytes || Dec.decodeUnitForLift(Bytes, Size, At, Unit) != Size ||
      Unit.HasDelaySlot != Call.has_value() ||
      (!Call && Dec.isFunctionTerminator(Unit.Head)))
    return false;
  std::vector<LowOp> Ops;
  try {
    Dec.liftUnitToLow(Unit, Ops);
  } catch (const UnliftedInstruction &) {
    return false;
  }
  if (Call && (Ops.empty() || Ops.back().Opcode != NdOp::CALL ||
               !Ops.back().NumInputs || !Ops.back().Inputs[0].isConst() ||
               Ops.back().Inputs[0].Offset != *Call))
    return false;
  return llvm::none_of(Ops, [](const LowOp &Op) {
    return Op.Output.isReg() && Op.Output.Offset == mipsreg::T9;
  });
}

} // namespace

std::set<va_t> adjustedMIPSGOTPages(const BinaryImage &Img, Decoder &Dec,
                                    const Cancellation *Control) {
  if (!mips::hasClassicProcedureMode(Img) || !Img.MIPS->PICGP ||
      !mips::isPreR6Release(Img.MIPS->ISARevision) ||
      Img.CodePtrRelocSlots.empty())
    return {};
  const auto Pages = localGOTPages(Img);
  if (Pages.empty())
    return {};
  const bool Little = archLittleEndian(Img.Arch);
  const bool Wide = Img.getPointerSize() == 8;
  const unsigned Load = Wide ? 0xdf99 : 0x8f99; // ld/lw t9,disp(gp)
  const unsigned Add = Wide ? 0x6739 : 0x2739;  // daddiu/addiu t9,t9,lo
  const auto Address = [Wide](uint64_t V) -> va_t {
    return Wide ? V : uint32_t(V);
  };
  std::set<va_t> Adjusted, Whole;
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    const uint64_t Size = std::min<uint64_t>(Seg.Data.size(), Seg.FileSz);
    if (Size > InvalidVA - Seg.VA)
      return {};
    for (uint64_t I = -Seg.VA & 3; I + 12 <= Size; I += 4) {
      checkCancellation(Control);
      const auto Word = [&](uint64_t Offset) {
        return readTargetEndian<uint32_t>(Seg.Data.data() + Offset, Little);
      };
      const uint32_t First = Word(I);
      if (First >> 16 != Load)
        continue;
      const va_t Slot = Address(*Img.MIPS->PICGP + int16_t(First));
      const auto P = Pages.find(Slot);
      if (P == Pages.end() || Whole.count(Slot))
        continue;
      const va_t At = Seg.VA + I;
      // A load in the delay slot of an unconditional branch supplies
      // its destination, not the instruction following the slot.
      if (I >= 4 && Word(I - 4) >> 16 == 0x1000 && int16_t(Word(I - 4)) != 1)
        continue;
      const uint32_t Next = Word(I + 4);
      if (Next >> 16 != Add || !int16_t(Next)) {
        // Another use can name the page itself. Walk across argument
        // setup until a transfer or the next definition (including any
        // other candidate load, so these walks do not overlap).
        for (uint64_t J = I + 4; J + 8 <= Size; J += 4) {
          checkCancellation(Control);
          const uint32_t W = Word(J);
          if (W == 0x0320f809 || W == 0x03200008) { // jalr t9 / jr t9
            if (Img.hasExecutableCodeOwnerRange(At, J + 8 - I))
              Whole.insert(Slot);
            break;
          }
          if (!preservesT9(Img, Dec, Seg.VA + J))
            break;
        }
        continue;
      }
      if (I + 16 > Size || Word(I + 8) >> 16 != 0x0411 ||
          Adjusted.count(Slot) || !Img.hasExecutableCodeOwnerRange(At, 16))
        continue;
      // The linked BAL independently names the same destination as the
      // GOT load plus its signed low part. The page alone names neither
      // the function nor an extra entry in the middle of another one.
      const va_t Target = Address(P->second + int16_t(Next));
      if (Target != At + 16 && Img.isFunctionEntryCandidateAt(Target) &&
          preservesT9(Img, Dec, At + 8, Target))
        Adjusted.insert(Slot);
    }
  }
  for (va_t Slot : Whole)
    Adjusted.erase(Slot);
  return Adjusted;
}

void scanSegmentCallsMIPS(const BinaryImage &Img, Decoder &Dec,
                          const Segment *Seg, va_t Start, va_t End,
                          std::set<va_t> &Out, const Cancellation *Control) {
  const bool Mixed = hasCompressedMIPSCode(Img.Mode);
  const unsigned Align = Mixed ? 2 : 4;
  unsigned Step = Align;
  for (va_t At = (Start + Align - 1) & ~va_t(Align - 1);
       At < End && End - At >= Align; At += Step) {
    checkCancellation(Control);
    Step = Align;
    const auto *Bytes = Seg->Data.data() + (At - Seg->VA);
    if (!Mixed &&
        readTargetEndian<uint32_t>(Bytes, archLittleEndian(Img.Arch)) >> 26 !=
            3)
      continue;
    if (!Dec.selectMode(Img, At))
      continue;
    DecodedExecutionUnit Unit;
    const int Size =
        Dec.decodeUnitForLift(Seg->Data.data() + (At - Seg->VA),
                              static_cast<size_t>(End - At), At, Unit);
    if (Size <= 0)
      continue;
    Step = Unit.Head.Size;
    const va_t Target = Dec.directCallTarget(Unit.Head);
    if (Target == InvalidVA || !Img.isFunctionEntryCandidateAt(Target) ||
        !Img.hasExecutableCodeOwnerRange(At, Size) ||
        !mips::codeModeRangeMatches(Img, At, Size, Dec.currentMode()))
      continue;
    auto Destination = canonicalizeLowControlTarget(
        Target, Dec.currentMode(),
        Dec.controlTargetMode(Unit.Head, Dec.currentMode()),
        Img.getPointerSize());
    if (!Destination) {
      llvm::consumeError(Destination.takeError());
      continue;
    }
    if (!Img.instructionModeAt(Destination->Address, Destination->Mode))
      continue;
    std::vector<LowOp> Ops;
    try {
      Dec.liftUnitToLow(Unit, Ops);
    } catch (const UnliftedInstruction &) {
      continue;
    }
    Out.insert(Target);
  }
}

} // namespace neverd::func_detect_detail
