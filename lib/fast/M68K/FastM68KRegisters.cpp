//===- FastM68KRegisters.cpp - Motorola 68000 register cells
//---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Integer registers and the condition code register on the fast route.
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::m68kRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  Model.Target = &TRI;
  Model.Convention = Image.abiFormat();
  // D0-D7 and A0-A7 share one general register range. Each occupies
  // the first cell of its eight-byte slot, as on RV32.
  const auto Width = static_cast<uint8_t>(TRI.FullRegWidth);
  const uint64_t First = TRI.GeneralRegs.front();
  const uint64_t End = TRI.GeneralRegs.back() + Width;
  const auto Count = static_cast<uint32_t>((End - First) / Width);
  Model.Ranges.push_back({First, End, 0, Width});
  Model.Ranges.push_back(
      {TRI.ProgramCounter, TRI.ProgramCounter + Width, Count, Width});
  // X is independent of C after a comparison or a move.
  Model.Ranges.push_back(
      {TRI.FlagRangeStart, TRI.FlagRangeEnd + 1, Count + 1, 1});
  Model.bindConvention();

  // BSR and JSR push the return PC. At an ordinary return the caller
  // still owns the arguments it placed above it.
  Model.CallPreserved[Model.StackPointer] = 1;
  if (Model.Convention == BinaryFormat::ELF)
    Model.listStackArgumentsByLayout();
  return Model;
}
