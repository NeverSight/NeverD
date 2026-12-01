//===- FastX86Registers.cpp - x86-64 register cells -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells of the x86-64 register file: eight bytes each, but one byte for
/// each flag.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::x86RegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Arch::X64);
  Model.Convention = Image.abiFormat();
  Model.CallerHomesArguments = Model.Convention == BinaryFormat::COFF;
  // The flags are one byte each, in the eight bytes from CF on; everything
  // else aligns to eight bytes, up to the x87 context handle.
  const uint64_t FlagsEnd = x86reg::CF + 8;
  const uint64_t End = x86reg::X87ContextHandle + 8;
  const uint32_t General = static_cast<uint32_t>(x86reg::CF / 8);
  Model.Ranges.push_back({0, x86reg::CF, 0, 8});
  Model.Ranges.push_back({x86reg::CF, FlagsEnd, General, 1});
  Model.Ranges.push_back({FlagsEnd, End, General + 8, 8});
  Model.MatchJumpTable = matchX86JumpTable;
  Model.UnfollowedBegin = x86reg::ST0;
  Model.UnfollowedEnd = x86reg::FPU_SW;
  Model.Unfollowed = "the x87 register stack";
  // The System V thread control block keeps the stack protector's value
  // at fs:0x28.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorSpace = static_cast<uint8_t>(NdMemoryAddressSpace::X86FS);
    Model.ProtectorAddress = 0x28;
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  return Model;
}
