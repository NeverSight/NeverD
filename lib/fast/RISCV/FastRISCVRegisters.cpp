//===- FastRISCVRegisters.cpp - RISC-V register cells ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the RISC-V register file into, and what
/// the route needs to know of the machine beside its convention.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Go/GoRuntimeEH.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::riscvRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // The integer registers and the program counter lie one after another
  // from the slot of x0 on, eight bytes apart whatever their width; the
  // floating registers follow, eight bytes each. A register of four bytes
  // is the first cell of its slot. The lifter writes x0 as the number
  // zero, never as a register.
  const unsigned Width = Model.Target->PointerSize;
  const uint64_t IntegerEnd = integerreg::PC + 8;
  Model.Ranges.push_back(
      {integerreg::gpr(0), IntegerEnd, 0, static_cast<uint8_t>(Width)});
  Model.Ranges.push_back(
      {integerreg::riscv::fpr(0), integerreg::riscv::fpr(32),
       static_cast<uint32_t>((IntegerEnd - integerreg::gpr(0)) / Width), 8});
  // A variable argument of two registers starts at an even one.
  Model.PadsArgumentPairs = Width == 4;
  Model.MatchJumpTable = matchRISCVJumpTable;
  Model.ReadIntrinsic =
      Width == 8 ? readRISCV64Intrinsic : readRISCV32Intrinsic;
  Model.TouchesFloatingEnvironment = touchesRISCVFloatingEnvironment;
  // A jump through a register goes to the address without its lowest bit.
  Model.JumpClears = 1;
  // The C library keeps the stack protector's value in a variable.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  // A floating argument past fa7 goes where an integer would. The
  // convention passes the arguments past its registers in words from where
  // the call leaves the stack pointer; RV32 aligns an argument of two
  // words on the stack, leaving words a call does not pass, and a
  // function's shape leaves out the words below its last that it does not
  // take. Go's convention keeps the return address a caller saved where
  // the first word would be: an image that carries Go's function table,
  // whose module the loader does not read for this target, lists none.
  Model.FloatsPastRegistersTakeIntegerRegisters = true;
  if (Image.abiFormat() == BinaryFormat::ELF &&
      !go_loader::hasGoRuntimeMetadata(Image)) {
    Model.listStackArgumentsByLayout();
    Model.LeavesOutUntakenStackWords = Width == 4;
  }
  return Model;
}
