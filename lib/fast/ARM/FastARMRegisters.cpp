//===- FastARMRegisters.cpp - ARM register cells --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the 32-bit ARM register file into, and what
/// the route needs to know of the machine beside its convention.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Raw/CortexM.h"

#include "llvm/ADT/bit.h"

using namespace neverd;
using namespace neverd::fast;

unsigned neverd::fast::armInstructionFollowers(InstructionMode Mode,
                                               const uint8_t *Bytes,
                                               unsigned Size) {
  // The IT instruction of Thumb code, 1011 1111 cccc mmmm with a mask that
  // is not zero, makes up to four instructions after it conditional: as
  // many as the mask has bits from its lowest set one up.
  if (Mode != InstructionMode::Thumb || Size != 2 || Bytes[1] != 0xBF ||
      (Bytes[0] & 0xF) == 0)
    return 0;
  return 4 - static_cast<unsigned>(llvm::countr_zero(Bytes[0] & 0xFu));
}

RegisterModel neverd::fast::armRegisterModel(const BinaryImage &Image,
                                             bool Go) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Arch::ARM);
  Model.Convention = Image.abiFormat();
  if (Image.ARMGameBoyAdvance)
    Model.OnlyGivesValue = [](uint64_t Which) {
      return Which == unsigned(Intrinsic::ArmGBASqrt) ||
             Which == unsigned(Intrinsic::ArmGBAUnspecified);
    };
  // The sixteen integer registers, four bytes each; the thirty-two
  // floating registers of eight bytes, of which a single-precision one is
  // a half; and the flags, one byte each.
  const uint32_t Integers = static_cast<uint32_t>((armreg::PC + 4) / 4);
  const uint32_t Floats = 32;
  Model.Ranges.push_back({armreg::R0, armreg::PC + 4, 0, 4});
  Model.Ranges.push_back({armreg::D0, armreg::D(Floats), Integers, 8});
  Model.Ranges.push_back(
      {armreg::NFLAG, armreg::RegSpaceEnd, Integers + Floats, 1});
  Model.MatchJumpTable = matchARMJumpTable;
  Model.ModeByAddress = true;
  Model.GuardsInstructions = true;
  Model.InstructionFollowers = armInstructionFollowers;
  Model.GuardFlags = armreg::NFLAG;
  Model.GuardFlagsEnd = armreg::VFLAG + 1;
  // A jump through a register goes to the address without its lowest bit,
  // which says what kind of instruction is there.
  Model.JumpClears = 1;
  // Addresses and wide constants lie in pools between the functions.
  Model.ReadsLiteralsAmongCode = true;
  Model.FollowsInferredEnds = true;
  // An M-profile processor leaves reset for the image's entry with a
  // return address that faults: no one reads what the entry hands back.
  Model.EntryResultUnread = Image.ARMMicrocontrollerProfile;
  // Leaving a handler restores r0 to r3 from the frame it was entered with.
  Model.HandlerTables = cortexMVectorTables(Image);
  // A push of one register more than is saved keeps the stack aligned.
  Model.PushesUnreadArguments = true;
  // An argument of 64 bits starts at an even register, named or not.
  Model.PadsArgumentPairs = true;
  Model.PadsNamedArgumentPairs = true;
  // The stack protector's value is a variable another image defines.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  // AAPCS passes the arguments past r0 to r3 in words of four bytes from
  // where the call leaves the stack pointer, an argument of two words from
  // an even one, and Windows passes a function's named arguments so too:
  // the word that leaves before it no one passes, and a function's shape
  // leaves out the words below its last that it does not take. Go's
  // convention keeps a caller's saved link register where the first word
  // would be: an image whose Go module the loader read lists none.
  if ((Image.Format == BinaryFormat::ELF ||
       Image.Format == BinaryFormat::COFF) &&
      !Go) {
    Model.listStackArgumentsByLayout();
    Model.LeavesOutUntakenStackWords = true;
  }
  return Model;
}
