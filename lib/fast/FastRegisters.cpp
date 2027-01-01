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
#include "neverd/loader/Go/GoRuntimeEH.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/bit.h"

#include <algorithm>
#include <cassert>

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

bool RegisterModel::readsProtectorGuard(
    const ValueGraph &Values, Value V,
    llvm::function_ref<const std::string *(va_t)> ImportAt) const {
  // The guard is as wide as an address.
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Load || N.Size != AddressBytes)
    return false;
  if (ProtectorRegister != UINT32_MAX) {
    // At a fixed place past what the thread's register holds, which is
    // what it held where the block started, in every block.
    const ValueNode &At = Values.node(N.A);
    if (N.Aux != 0 || At.Kind != ValueKind::Operation ||
        At.Opcode != NdOp::INT_ADD)
      return false;
    const ValueNode &Base = Values.node(At.A);
    return Base.Kind == ValueKind::Entry && Base.A == ProtectorRegister &&
           Values.asConstant(At.B) == std::optional<uint64_t>(ProtectorAddress);
  }
  if (ProtectorVariable) {
    // The variable's address, read from the slot the loader binds to it.
    if (N.Aux != 0)
      return false;
    const ValueNode &Address = Values.node(N.A);
    if (Address.Kind != ValueKind::Load || Address.Size != AddressBytes ||
        Address.Aux != 0)
      return false;
    const std::optional<uint64_t> Slot = Values.asConstant(Address.A);
    if (!Slot)
      return false;
    const std::string *Name = ImportAt(*Slot);
    return Name && *Name == ProtectorVariable;
  }
  return N.Aux == ProtectorSpace &&
         Values.asConstant(N.A) == std::optional<uint64_t>(ProtectorAddress);
}

bool RegisterModel::isProtectorCheck(
    const ValueGraph &Values, Value V,
    llvm::function_ref<const std::string *(va_t)> ImportAt) const {
  if (!ProtectorFailure)
    return false;
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Operation ||
      (N.Opcode != NdOp::INT_SUB && N.Opcode != NdOp::INT_XOR) ||
      N.Size != AddressBytes || N.B == NoValue)
    return false;
  const auto IsFrameWord = [&](Value X) {
    const ValueNode &Word = Values.node(X);
    return Word.Kind == ValueKind::Load && Word.Size == AddressBytes &&
           Word.Aux == 0 && Values.isStack(Word.A);
  };
  return (IsFrameWord(N.A) && readsProtectorGuard(Values, N.B, ImportAt)) ||
         (IsFrameWord(N.B) && readsProtectorGuard(Values, N.A, ImportAt));
}

// A restricted read can omit the module. In that case the header check
// scans the image, so share its answer with the target's stack convention.
static bool goRuntimeImage(const BinaryImage &Image) {
  if (Image.ExceptionMetadata.GoModule)
    return true;
  return !Image.LoadOnlyFunctionEntries.empty() &&
         go_loader::hasGoRuntimeMetadata(Image);
}

void RegisterModel::listStackArgumentsByLayout() {
  const IntegerArgumentLayout Layout =
      Target->integerArgumentLayout(Convention);
  ListsStackArguments = true;
  StackArgumentsFrom = static_cast<unsigned>(Layout.CallStackBase);
  StackArgumentsAtEntry = static_cast<unsigned>(Layout.EntryStackBase);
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
  // ranges say of each byte and cell, read once here. A byte or a cell is of
  // the first range that has it, which is written last.
  uint64_t TableBytes = 0;
  for (const CellRange &Range : Ranges)
    if (Range.Begin < limits::kMaxRegisterTableBytes)
      TableBytes = std::max(
          TableBytes, std::min(Range.End, limits::kMaxRegisterTableBytes));
  ByteCells.assign(TableBytes, NoByteCell);
  CellWidths.assign(CellCount, 0);
  CellOffsets.assign(CellCount, 0);
  for (const CellRange &Range : llvm::reverse(Ranges)) {
    uint32_t Cell = Range.FirstCell;
    for (uint64_t Offset = Range.Begin; Offset < Range.End;
         Offset += Range.CellBytes, ++Cell) {
      const uint64_t Bytes =
          std::min<uint64_t>(Range.CellBytes, Range.End - Offset);
      if (Bytes == Range.CellBytes && Cell < CellCount) {
        CellWidths[Cell] = Range.CellBytes;
        CellOffsets[Cell] = static_cast<uint32_t>(Offset);
      }
      if (Offset >= TableBytes)
        continue;
      uint32_t *const To = &ByteCells[Offset];
      const auto Found =
          static_cast<uint32_t>(std::min(Bytes, TableBytes - Offset));
      for (uint32_t Within = 0; Within < Found; ++Within)
        To[Within] = Cell << 8 | Within;
    }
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
  ProgramCounterRegister =
      Target->ProgramCounter ? Target->ProgramCounter : UINT64_MAX;
  ReturnAddressRegister =
      Target->LinkRegister ? Target->LinkRegister : UINT64_MAX;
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
  ResultHighHalfFirst = Target->IntegerReturnPairHighFirst;
  FloatResult = Target->FPReturnReg ? CellOf(Target->FPReturnReg) : UINT32_MAX;
  const std::pair<uint64_t, uint64_t> Pad = landingPadRegisters(*Target);
  ExceptionObject = CellOf(Pad.first);
  ExceptionSelector = Pad.second ? CellOf(Pad.second) : UINT32_MAX;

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

  Held = 0;
  Vectors.Passed = Vectors.Returned = Vectors.Preserved = 0;
  if (!Vectors.Count)
    return;
  assert(Vectors.Count <= limits::kMaxVectorRegisters &&
         Vectors.Stride <= limits::kMaxVectorBytes &&
         Vectors.Begin + uint64_t(Vectors.Count) * Vectors.Stride <=
             ByteCells.size() &&
         "the view of a vector register has two bits, and its bytes a cell");
  Vectors.FirstCell = CellOf(Vectors.Begin);
  for (unsigned R = 0; R < Vectors.Count; ++R) {
    const uint32_t First = CellOf(Vectors.Begin + uint64_t(R) * Vectors.Stride);
    assert(cellBytes(First) == VectorFile::PartBytes);
    const uint32_t Bit = uint32_t(1) << R;
    if (First == FloatResult)
      Vectors.Returned |= Bit;
    if (First == FloatResult || llvm::is_contained(FloatArguments, First))
      Vectors.Passed |= Bit;
    if (CallPreserved[First])
      Vectors.Preserved |= Bit;
  }
}

void RegisterModel::holdVectors(VectorView View) {
  constexpr unsigned Part = VectorFile::PartBytes;
  for (VectorView Changes = View ^ Held; Changes;) {
    const unsigned R = llvm::countr_zero(Changes) / 2;
    Changes &= ~(VectorView(3) << (2 * R));
    const unsigned Width = Part << ((View >> (2 * R)) & 3);
    const uint32_t First = Vectors.FirstCell + R * (Vectors.Stride / Part);
    uint32_t *Bytes = &ByteCells[Vectors.Begin + uint64_t(R) * Vectors.Stride];
    for (unsigned At = 0; At < Vectors.Stride; ++At)
      Bytes[At] =
          At < Width ? First << 8 | At : (First + At / Part) << 8 | At % Part;
    CellWidths[First] = static_cast<uint8_t>(Width);
  }
  Held = View;
}

namespace {

/// The model of the image's machine, as each machine's file makes it.
RegisterModel machineModel(const BinaryImage &Image, bool Go) {
  const auto Build = [&](auto Make) {
    if constexpr (requires { Make(Image, Go); })
      return Make(Image, Go);
    else
      return Make(Image);
  };
  switch (Image.Arch) {
#define NEVERD_FAST_TARGET(Id, Model)                                          \
  case Arch::Id:                                                               \
    return Build(Model);
#include "FastTargets.def"
  default:
    break;
  }
  // fastDecompileRefusal() turns every other image away first.
  return RegisterModel();
}

} // namespace

RegisterModel neverd::fast::registerModel(const BinaryImage &Image) {
  const bool Go = goRuntimeImage(Image);
  RegisterModel Model = machineModel(Image, Go);
  Model.LittleEndian = archLittleEndian(Image.Arch);
  Model.KeepsPreservedRegisters = !Go;
  Model.DedicatedIntegerResult =
      !Go && Model.IntegerResult != UINT32_MAX &&
      Model.IntegerResult != Model.ResultAddress &&
      std::ranges::find(Model.IntegerArguments, Model.IntegerResult) ==
          Model.IntegerArguments.end();
  return Model;
}
