//===- FastRISCVRegisters.cpp - RISC-V register cells ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the 64-bit RISC-V register file into, and
/// what the route needs to know of the machine beside its convention.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/BinaryImage.h"

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::riscvRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // The integer registers, the program counter and the floating registers
  // lie one after another, eight bytes each, from the slot of x0 on. The
  // lifter writes x0 as the number zero, never as a register.
  Model.Ranges.push_back(
      {integerreg::gpr(0), integerreg::riscv::fpr(32), 0, 8});
  Model.MatchJumpTable = matchRISCVJumpTable;
  // A jump through a register goes to the address without its lowest bit.
  Model.JumpClears = 1;
  // The C library keeps the stack protector's value in a variable.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  return Model;
}
