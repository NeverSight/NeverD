//===- FastX86Registers.cpp - x86-64 register cells -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells of the x86 register file: as wide as a general register for
/// those, one byte for each flag, the ten bytes of each register of the x87
/// stack, two for its status and control words, eight bytes for the rest.
/// The tile registers and their configuration have none.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FloatingEnvironment.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFGNUProperty.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::x86RegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  const bool Wide = Image.Arch == Arch::X64;
  Model.CallerHomesArguments = Wide && Model.Convention == BinaryFormat::COFF;
  Model.SharesArgumentPositions = Model.CallerHomesArguments;
  // Win64 leaves the bytes past an argument unspecified. System V does by
  // its text, but compilers widen one narrower than four bytes to that.
  Model.ExtendedArgumentBytes = Model.CallerHomesArguments ? 0 : 4;
  // A truth value is set, moved and passed in a register's low byte.
  Model.WritesArgumentBytes = true;
  // The 64-bit conventions pass the arguments past their registers in
  // words on the stack: Win64 above the room the caller keeps there for
  // its four registers, System V from where the call leaves the stack
  // pointer.
  if (Wide) {
    Model.listStackArgumentsByLayout();
    Model.PushesUnreadArguments = !Model.CallerHomesArguments;
    Model.PopsRoom = Model.PushesUnreadArguments;
    // Linux helpers may preserve caller-saved registers for inline callers.
    Model.PreservesArgumentWords = bool(Image.X86LinuxSites);
    // A Windows program's imports take what the Windows user-mode headers
    // declare.
    if (Model.CallerHomesArguments && windowsUserImage(Image))
      Model.DeclaredImportPositions = x64WindowsUserImportPositions;
    if (Image.Format == BinaryFormat::COFF) {
      Model.DispatchedAddress = x86reg::RAX;
      for (const RuntimeCallablePointerSlot &Slot :
           Image.RuntimeCallablePointerSlots)
        if (Slot.Kind == RuntimeCallablePointerSlotKind::GuardCFDispatch ||
            Slot.Kind == RuntimeCallablePointerSlotKind::GuardXFGDispatch)
          Model.CallDispatchers.push_back(Slot.SlotVA);
      llvm::sort(Model.CallDispatchers);
    }
  }
  // The general registers lie eight bytes apart whatever their width, a
  // register of four bytes the first cell of its slot. The flags are one
  // byte each, in the eight bytes from CF on; everything else aligns to
  // eight bytes, up to the tiles, and so does the x87 context handle past
  // them.
  const unsigned Width = Model.Target->PointerSize;
  const uint64_t FlagsEnd = x86reg::CF + 8;
  const uint32_t General = static_cast<uint32_t>(x86reg::CF / Width);
  Model.Ranges.push_back({0, x86reg::CF, 0, static_cast<uint8_t>(Width)});
  Model.Ranges.push_back({x86reg::CF, FlagsEnd, General, 1});
  // The x87 stack's registers, sixteen bytes apart, ten of each used; its
  // status and control words; and eight bytes for the rest.
  const uint64_t StackEnd = x86reg::ST0 + 8 * x86reg::FPURegStride;
  const uint64_t WordsEnd = x86reg::ExtendedGPRBase;
  static_assert((x86reg::ST0 - (x86reg::CF + 8)) % 8 == 0 &&
                    x86reg::FPU_SW == StackEnd &&
                    x86reg::FPU_CW == x86reg::FPU_SW + 2 &&
                    (WordsEnd - StackEnd) % 2 == 0 &&
                    (x86reg::TileBase - WordsEnd) % 8 == 0,
                "the x87 registers lie where the cells cut the file");
  const uint32_t StackCell =
      General + 8 + static_cast<uint32_t>((x86reg::ST0 - FlagsEnd) / 8);
  const uint32_t WordsCell = StackCell + 8;
  Model.Ranges.push_back({FlagsEnd, x86reg::ST0, General + 8, 8});
  // Each register of the stack is a cell of the ten bytes it holds; the
  // rest of its slot holds nothing.
  for (int Slot = 0; Slot < 8; ++Slot) {
    Model.Ranges.push_back({x86reg::stReg(Slot),
                            x86reg::stReg(Slot) + x86reg::FPURegSize,
                            StackCell + static_cast<uint32_t>(Slot),
                            static_cast<uint8_t>(x86reg::FPURegSize)});
    Model.CellNames.emplace_back(StackCell + static_cast<uint32_t>(Slot),
                                 x87StackName(static_cast<unsigned>(Slot)));
  }
  Model.Ranges.push_back({StackEnd, WordsEnd, WordsCell, 2});
  // The lifter gives the tiles an AMX instruction works on by their numbers
  // in what its operation says of it, and never as an operand. Eight
  // kilobytes of cells that nothing reads or writes would be most of all
  // there are, in every table that has a place for each.
  const uint32_t RestCell =
      WordsCell + static_cast<uint32_t>((WordsEnd - StackEnd) / 2);
  Model.Ranges.push_back({WordsEnd, x86reg::TileBase, RestCell, 8});
  Model.Ranges.push_back(
      {x86reg::X87ContextHandle, x86reg::X87ContextHandle + 8,
       RestCell + static_cast<uint32_t>((x86reg::TileBase - WordsEnd) / 8), 8});
  Model.MatchJumpTable = matchX86JumpTable;
  if (Wide)
    Model.FindNamedAddresses = findX64NamedAddresses;
  Model.ReadIntrinsic = readX86Intrinsic;
  Model.NameOf = nameOfX86Operation;
  Model.NamesElements = true;
  Model.NameRepeated = nameOfX86Repeated;
  Model.ReadsMasked = readsX86Masked;
  Model.NameMasked = nameOfX86Masked;
  // VEX and EVEX instructions write a whole register, with zeros above what
  // they compute.
  if (Wide) {
    Model.Vectors.Begin = x86reg::VectorBase;
    Model.Vectors.Stride = x86reg::VectorRegStride;
    Model.Vectors.Count = x86reg::VectorRegCount;
  }
  Model.GivesOneNumber = [](uint64_t Which) {
    switch (static_cast<Intrinsic>(Which)) {
    case Intrinsic::Rdtsc:
    case Intrinsic::Rdtscp:
    case Intrinsic::Xgetbv:
      return true;
    default:
      return false;
    }
  };
  static_assert(static_cast<unsigned>(X86DivKind::Unsigned) == 0);
  Model.ChecksDivision = [](uint64_t Which) {
    return static_cast<Intrinsic>(Which) ==
           Intrinsic::X86RequireDivPrecondition;
  };
  Model.LeavesProgress = [](uint64_t Which) {
    return isX86RepStateIntrinsic(static_cast<Intrinsic>(Which));
  };
  Model.ChangesAsWide = [](uint64_t Which) {
    switch (x86SystemStateContract(static_cast<Intrinsic>(Which)).Kind) {
    case X86SystemStateKind::LockedLogic:
    case X86SystemStateKind::LockedBit:
    case X86SystemStateKind::ShadowWrite:
    case X86SystemStateKind::DirectStore:
      return true;
    default:
      return false;
    }
  };
  Model.FollowsInferredEnds = true;
  Model.MarksBranchTargets =
      elfX86FeatureAnd(Image) & llvm::ELF::GNU_PROPERTY_X86_FEATURE_1_IBT;
  Model.TouchesFloatingEnvironment = touchesX86FloatingEnvironment;
  // A function that uses the x87 stack has its registers named in the
  // order control reaches them; one that reads a register of it where it
  // pushed nothing is left out. The control word starts as C's
  // environment has it: rounding to the nearest, every exception masked.
  Model.UnfollowedBegin = x86reg::ST0;
  Model.UnfollowedEnd = StackEnd;
  Model.Unfollowed = "the x87 register stack";
  Model.RebaseStack = rebaseX87Stack;
  Model.StackCellBegin = StackCell;
  Model.StackCellEnd = StackCell + 8;
  Model.EntryConstants.push_back({WordsCell + 1, 0x037F, X87Environment});
  // _except_handler3 and _except_handler4 enter an __except body with the
  // frame pointer 16 bytes above the registration record: past its link,
  // handler, scope table and try level.
  if (!Wide)
    Model.FrameAboveRegistration = 0x10;
  Model.StackResultsReturned = !Wide;
  Model.CatalogReturnsOnStack =
      Wide ? +[](const libc::LibCArity &Arity) { return Arity.FpRetLongDouble; }
           : +[](const libc::LibCArity &Arity) {
               return Arity.FpRetLongDouble ||
                      libc::floatReturnBytes(Arity) != 0;
             };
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
  // System V's x86-64 passes a variable argument list's further arguments
  // as named ones of their kind, and counts in AL the vector registers it
  // passes them in.
  if (Wide && !Model.CallerHomesArguments) {
    Model.FormatArguments = true;
    Model.ListsUseFloatRegisters = true;
    Model.FloatArgumentCount = Model.IntegerResult;
  }
  // A callee gives back the control word as it found it.
  Model.CallPreserved[WordsCell + 1] = 1;
  // The 32-bit conventions return a floating value on the x87 stack,
  // pushed on it empty: in ST0's slot, as its registers are named.
  if (!Wide)
    Model.FloatResult = StackCell;
  // The 32-bit conventions pass arguments on the stack, and a callee may
  // take them off it as it returns: the stack pointer after a call is
  // where the call found it, plus what the callee is known to take off.
  if (!Wide) {
    Model.CallPreserved[Model.StackPointer] = 1;
    Model.ArgumentsOnStack = true;
    Model.listStackArgumentsByLayout();
    // A Windows routine may take its arguments off the stack as it
    // returns, as stdcall, fastcall and thiscall have it: a call of one
    // nothing is known of may have taken off any of them.
    if (Model.Convention == BinaryFormat::COFF) {
      // A local floating conversion may consume ST0. Like the integer
      // argument registers, it is passed only to a proven reader.
      Model.FloatArguments.push_back(StackCell);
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
