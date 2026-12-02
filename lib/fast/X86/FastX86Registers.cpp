//===- FastX86Registers.cpp - x86-64 register cells -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells of the x86 register file: as wide as a general register for
/// those, one byte for each flag, eight bytes for the rest.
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
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  const bool Wide = Image.Arch == Arch::X64;
  Model.CallerHomesArguments = Wide && Model.Convention == BinaryFormat::COFF;
  // The general registers lie eight bytes apart whatever their width, a
  // register of four bytes the first cell of its slot. The flags are one
  // byte each, in the eight bytes from CF on; everything else aligns to
  // eight bytes, up to the x87 context handle.
  const unsigned Width = Model.Target->PointerSize;
  const uint64_t FlagsEnd = x86reg::CF + 8;
  const uint64_t End = x86reg::X87ContextHandle + 8;
  const uint32_t General = static_cast<uint32_t>(x86reg::CF / Width);
  Model.Ranges.push_back({0, x86reg::CF, 0, static_cast<uint8_t>(Width)});
  Model.Ranges.push_back({x86reg::CF, FlagsEnd, General, 1});
  Model.Ranges.push_back({FlagsEnd, End, General + 8, 8});
  Model.MatchJumpTable = matchX86JumpTable;
  Model.ReadIntrinsic = readX86Intrinsic;
  Model.TouchesFloatingEnvironment = touchesX86FloatingEnvironment;
  Model.UnfollowedBegin = x86reg::ST0;
  Model.UnfollowedEnd = x86reg::FPU_SW;
  Model.Unfollowed = "the x87 register stack";
  // The System V thread control block keeps the stack protector's value
  // at fs:0x28, with 32-bit registers at gs:0x14.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorSpace = static_cast<uint8_t>(
        Wide ? NdMemoryAddressSpace::X86FS : NdMemoryAddressSpace::X86GS);
    Model.ProtectorAddress = Wide ? 0x28 : 0x14;
    Model.ProtectorFailure = "__stack_chk_fail";
    // Position-independent 32-bit code calls a routine linked into the
    // image, which sets up its own table register for the call.
    if (!Wide)
      Model.ProtectorFailureOwn = "__stack_chk_fail_local";
  }
  Model.bindConvention();
  // The 32-bit conventions pass arguments on the stack, and a callee may
  // take them off it as it returns: the stack pointer after a call is
  // where the call found it, plus what the callee is known to take off.
  if (!Wide) {
    Model.CallPreserved[Model.StackPointer] = 1;
    Model.ArgumentsOnStack = true;
    // A Windows routine may take its arguments off the stack as it
    // returns, as stdcall, fastcall and thiscall have it: a call of one
    // nothing is known of may have taken off any of them.
    if (Model.Convention == BinaryFormat::COFF) {
      Model.CalleesMayTakeArguments = true;
      Model.ImportPops = x86WindowsImportPops;
    }
    // A function of the image that a compiler sees every call of is
    // passed arguments in eax, edx and ecx, in that order by one
    // compiler and ecx first by another: whichever of them its code
    // reads. A register pushed only for the room is no read of it.
    Model.IntegerArguments.clear();
    for (uint64_t Register : {x86reg::RAX, x86reg::RDX, x86reg::RCX}) {
      uint32_t Cell = 0;
      unsigned Within = 0;
      Model.locate(Register, Cell, Within);
      Model.IntegerArguments.push_back(Cell);
    }
    Model.TakesAnyArgumentRegister = true;
    Model.PushesUnreadArguments = true;
    // mov (%esp), %reg; ret: 8B, a byte that names the register beside
    // the form of the address, 24 for the stack pointer, and C3.
    Model.ReturnsCallAddress = [](const BinaryImage &Image, va_t Target,
                                  uint64_t &Register) {
      const uint8_t *Bytes = Image.readVA(Target, 4);
      if (!Bytes || !Image.isCodeRange(Target, 4) || Bytes[0] != 0x8B ||
          (Bytes[1] & 0xC7) != 0x04 || Bytes[2] != 0x24 || Bytes[3] != 0xC3)
        return false;
      // The registers in the order the instruction numbers them; the
      // stack pointer is not one a compiler asks for.
      static constexpr uint64_t Numbered[8] = {
          x86reg::RAX, x86reg::RCX, x86reg::RDX, x86reg::RBX,
          x86reg::RSP, x86reg::RBP, x86reg::RSI, x86reg::RDI};
      const unsigned Number = (Bytes[1] >> 3) & 7;
      if (Numbered[Number] == x86reg::RSP)
        return false;
      Register = Numbered[Number];
      return true;
    };
    // A call of the next instruction: E8 and a displacement of zero.
    Model.TakesNextAddress = [](const uint8_t *Bytes, unsigned Size) {
      return Size == 5 && Bytes[0] == 0xE8 &&
             !(Bytes[1] | Bytes[2] | Bytes[3] | Bytes[4]);
    };
    // A near return with a count: C2 and the count in two bytes, after
    // any prefixes.
    Model.ReturnPops = [](const uint8_t *Bytes, unsigned Size) -> unsigned {
      unsigned At = 0;
      while (At < Size &&
             (Bytes[At] == 0xF2 || Bytes[At] == 0xF3 || Bytes[At] == 0x66 ||
              Bytes[At] == 0x2E || Bytes[At] == 0x3E))
        ++At;
      return At + 3 <= Size && Bytes[At] == 0xC2
                 ? Bytes[At + 1] | unsigned(Bytes[At + 2]) << 8
                 : 0;
    };
  }
  return Model;
}
