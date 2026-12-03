//===- FastRegisters.cpp - Register cells of the fast route ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Binds the calling convention's register roles to cells.
///
//===----------------------------------------------------------------------===//

#include "FastRegisters.h"

#include "neverd/ArchSupport.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

bool RegisterModel::locateInRanges(uint64_t Offset, uint32_t &Cell,
                                   unsigned &Within) const {
  for (const CellRange &Range : Ranges)
    if (Offset < Range.End) {
      if (Offset < Range.Begin)
        return false;
      const uint64_t Distance = Offset - Range.Begin;
      Cell =
          Range.FirstCell + static_cast<uint32_t>(Distance / Range.CellBytes);
      Within = static_cast<unsigned>(Distance % Range.CellBytes);
      return true;
    }
  return false;
}

void RegisterModel::bindConvention() {
  CellCount = 0;
  for (const CellRange &Range : Ranges)
    CellCount =
        Range.FirstCell +
        static_cast<uint32_t>((Range.End - Range.Begin) / Range.CellBytes);
  CallPreserved.assign(CellCount, 0);
  TruthValued.assign(CellCount, 0);
  // Each operand the evaluator reads or writes is found by these: what the
  // ranges say of each byte and cell, read once here.
  ByteCells.clear();
  const uint64_t TableBytes =
      std::min(Ranges.empty() ? uint64_t{0} : Ranges.back().End,
               limits::kMaxRegisterTableBytes);
  ByteCells.assign(TableBytes, NoByteCell);
  for (uint64_t Offset = 0; Offset < TableBytes; ++Offset) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (locateInRanges(Offset, Cell, Within))
      ByteCells[Offset] = Cell << 8 | Within;
  }
  CellWidths.assign(CellCount, 0);
  CellOffsets.assign(CellCount, 0);
  for (uint32_t Cell = 0; Cell < CellCount; ++Cell)
    for (const CellRange &Range : Ranges)
      if (Cell <
          Range.FirstCell + (Range.End - Range.Begin) / Range.CellBytes) {
        CellWidths[Cell] = Range.CellBytes;
        CellOffsets[Cell] =
            Range.Begin + uint64_t(Cell - Range.FirstCell) * Range.CellBytes;
        break;
      }

  const auto CellOf = [&](uint64_t Offset) {
    uint32_t Cell = UINT32_MAX;
    unsigned Within = 0;
    return locate(Offset, Cell, Within) && Within == 0 ? Cell : UINT32_MAX;
  };
  AddressBytes = Target->addressRegisterBytes();
  StackPointer = CellOf(Target->StackPointer);
  FramePointer = CellOf(Target->FramePointer);
  LinkRegister =
      Target->LinkRegister ? CellOf(Target->LinkRegister) : UINT32_MAX;
  // The registers that carry arguments, as far as the cells hold them: a
  // register the cells leave out carries nothing the route reads, since a
  // function that reads or writes it is left out for that.
  const auto Arguments = [&](llvm::ArrayRef<uint64_t> Registers,
                             llvm::SmallVectorImpl<uint32_t> &Cells) {
    Cells.clear();
    for (uint64_t Register : Registers) {
      const uint32_t Cell = CellOf(Register);
      if (Cell == UINT32_MAX)
        break;
      Cells.push_back(Cell);
    }
  };
  Arguments(Target->integerParamRegs(Convention), IntegerArguments);
  Arguments(Target->floatingParamRegs(Convention), FloatArguments);
  ResultAddress = Target->indirectResultReg()
                      ? CellOf(Target->indirectResultReg())
                      : UINT32_MAX;
  IntegerResult = CellOf(Target->IntReturnReg);
  IntegerResultHigh =
      Target->IntReturnReg2 ? CellOf(Target->IntReturnReg2) : UINT32_MAX;
  FloatResult = Target->FPReturnReg ? CellOf(Target->FPReturnReg) : UINT32_MAX;

  // A cell is preserved when the convention preserves every byte of it.
  for (const TargetRegisterRange &Kept :
       Target->callPreservedRanges(Convention))
    for (uint64_t Offset = Kept.Offset; Offset < Kept.Offset + Kept.Bytes;) {
      uint32_t Cell = 0;
      unsigned Within = 0;
      if (!locate(Offset, Cell, Within))
        break;
      const unsigned Width = cellBytes(Cell);
      if (Within == 0 && Offset + Width <= Kept.Offset + Kept.Bytes)
        CallPreserved[Cell] = 1;
      Offset += Width - Within;
    }
  for (uint64_t Flag = Target->FlagRangeStart; Flag <= Target->FlagRangeEnd;
       ++Flag)
    if (const uint32_t Cell = CellOf(Flag);
        Cell != UINT32_MAX && cellBytes(Cell) == 1)
      TruthValued[Cell] = 1;
}

namespace {

/// The model of the image's machine, as each machine's file makes it.
RegisterModel machineModel(const BinaryImage &Image) {
  switch (Image.Arch) {
  case Arch::X64:
  case Arch::X86:
    return x86RegisterModel(Image);
  case Arch::AArch64:
    return aarch64RegisterModel(Image);
  case Arch::ARM:
    return armRegisterModel(Image);
  case Arch::MIPS32:
  case Arch::MIPS64:
  case Arch::MIPS32EL:
  case Arch::MIPS64EL:
    return mipsRegisterModel(Image);
  case Arch::PPC32:
  case Arch::PPC32LE:
  case Arch::PPC64:
  case Arch::PPC64LE:
    return powerPCRegisterModel(Image);
  case Arch::RISCV32:
  case Arch::RISCV32D:
  case Arch::RISCV64:
  case Arch::RISCV64D:
    return riscvRegisterModel(Image);
  default:
    break;
  }
  // fastDecompileRefusal() turns every other image away first.
  return RegisterModel();
}

} // namespace

RegisterModel neverd::fast::registerModel(const BinaryImage &Image) {
  RegisterModel Model = machineModel(Image);
  Model.LittleEndian = archLittleEndian(Image.Arch);
  return Model;
}
