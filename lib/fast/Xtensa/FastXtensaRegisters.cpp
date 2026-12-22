//===- FastXtensaRegisters.cpp - Xtensa register cells --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the Xtensa register file into, and what
/// the route needs to know of the machine beside its convention. A table
/// jump reads an address from its table.
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"
#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/BinaryImage.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

namespace {
bool matchXtensaJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                          Value Destination, JumpTableShape &Shape) {
  return matchGeneralJumpTable(Values, AddressBytes, Destination, Shape) &&
         Shape.Entries == JumpTableShape::Entry::Address;
}
} // namespace

RegisterModel neverd::fast::xtensaRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // a0-a15, the program counter, SAR, the loop's registers, the caller's
  // a0-a7 a windowed callee cannot name, SCOMPARE1 and f0-f15 lie one after
  // another from the slot of a0 on, eight bytes apart; each is the first
  // cell of its slot.
  Model.Ranges.push_back({integerreg::gpr(0), integerreg::xtensa::BR, 0, 4});
  // The Boolean registers, a byte each, after SCOMPARE1 and the floating
  // registers.
  Model.Ranges.push_back(
      {integerreg::xtensa::BR, integerreg::xtensa::BREnd,
       uint32_t((integerreg::xtensa::BR - integerreg::gpr(0)) / 4), 1});
  Model.MatchJumpTable = matchXtensaJumpTable;
  // L32R reads addresses and wide constants from pools among the code.
  Model.ReadsLiteralsAmongCode = true;
  // An argument of eight bytes starts at an even register of the argument
  // registers.
  Model.PadsArgumentPairs = true;
  Model.PadsNamedArgumentPairs = true;
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  // A call returns with the caller's window, and what its callee set aside
  // as it found it; that holds the caller's stack pointer.
  for (unsigned K = 0; K < 8; ++K) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Model.locate(integerreg::xtensa::caller(K), Cell, Within))
      Model.CallPreserved[Cell] = 1;
    if (K == 1 && Image.Arch == Arch::XTENSA)
      Model.CallerStackPointer = Cell;
  }
  if (Image.abiFormat() == BinaryFormat::ELF)
    Model.listStackArgumentsByLayout();
  return Model;
}
