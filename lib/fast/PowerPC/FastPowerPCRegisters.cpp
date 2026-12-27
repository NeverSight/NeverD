//===- FastPowerPCRegisters.cpp - PowerPC register cells ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the PowerPC register file into, and what
/// the route needs to know of the machine beside its convention.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/PowerPCABI.h"
#include "neverd/loader/Go/GoRuntimeEH.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

namespace {

// The register the convention gives to the thread, and how far below what
// it points to the value lies that functions guard their frames with:
// with registers of eight bytes, then with registers of four.
constexpr unsigned ThreadRegister64 = 13, ThreadRegister32 = 2;
constexpr int64_t GuardBelowThread64 = 0x7010, GuardBelowThread32 = 0x7008;

} // namespace

RegisterModel neverd::fast::powerPCRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // The integer registers, the program counter, the link and count
  // registers and the exception register lie eight bytes apart whatever
  // their width, a register of four bytes the first cell of its slot; the
  // bits of the condition register follow, one byte each.
  const unsigned Width = Model.Target->PointerSize;
  const uint64_t IntegerEnd = integerreg::ppc::XER + 8;
  // The register file leaves its first eight bytes to no register. The
  // 64-bit model takes them for a cell of its own: what the slot of the
  // frame holds that the convention keeps r2 in across calls.
  const uint64_t IntegerBegin = Width == 8 ? 0 : integerreg::gpr(0);
  Model.Ranges.push_back(
      {IntegerBegin, IntegerEnd, 0, static_cast<uint8_t>(Width)});
  const uint32_t Integers =
      static_cast<uint32_t>((IntegerEnd - IntegerBegin) / Width);
  if (Width == 8)
    Model.ModuleSave = 0;
  Model.Ranges.push_back(
      {integerreg::ppc::crBit(0), integerreg::ppc::crBit(32), Integers, 1});
  // The PPC64 ABI passes and returns a complete VMX register. Keep it in
  // one cell so the function signature and return retain all 128 bits.
  // Classic scalar FPRs occupy eight bytes in either ABI.
  const auto VectorBytes = static_cast<uint8_t>(Model.Target->FPABIRegWidth);
  const uint32_t FirstVector = Integers + 32;
  const uint32_t FirstFPR =
      FirstVector + ppc::VectorCount * ppc::VectorBytes / VectorBytes;
  static_assert(ppc::fpr(0) == ppc::vr(ppc::VectorCount),
                "the floating registers follow the vector registers");
  Model.Ranges.push_back({ppc::vr(0), ppc::fpr(0), FirstVector, VectorBytes});
  Model.Ranges.push_back({ppc::fpr(0), ppc::fpr(32), FirstFPR, 8});
  Model.MatchJumpTable = matchPowerPCJumpTable;
  // A return or a call under a condition is lifted as a jump over it, and
  // the branch that always goes, which code takes its own address with,
  // as a jump under a condition written with constants.
  Model.GuardsInstructions = true;
  // A word of zeros is promised to be no instruction; code is padded with
  // it, also after a call that does not come back.
  Model.IllegalInstruction = [](const uint8_t *Bytes,
                                size_t Available) -> unsigned {
    return Available >= ppc_elf::InstructionAlignment &&
                   !(Bytes[0] | Bytes[1] | Bytes[2] | Bytes[3])
               ? ppc_elf::InstructionAlignment
               : 0;
  };
  // A jump through the link or the count register goes to the address
  // without its two lowest bits.
  Model.JumpClears = 3;
  // With registers of four bytes an argument of 64 bits is two of them
  // and starts at an even one, named or not.
  Model.PadsArgumentPairs = Width == 4;
  Model.PadsNamedArgumentPairs = Width == 4;
  // It passes the floating arguments of a variable argument list in the
  // floating registers, and says so in a bit of the condition register; the
  // 64-bit conventions pass them in the integer ones.
  Model.ListsUseFloatRegisters = Width == 4;
  // Position-independent code of the 32-bit convention keeps the address
  // of its table of addresses in r30, made from its own address and a
  // word among the code, and calls imports through linkage code that
  // reads a slot of that table by the caller's r30.
  if (Width == 4) {
    Model.ReadsLiteralsAmongCode = true;
    Model.LinkageSlot = [](const BinaryImage &Image, va_t Target,
                           uint64_t &Register, uint64_t &Displacement) {
      const auto Stub = Image.PPC32PLTGOTDisplacements.find(Target);
      if (Stub == Image.PPC32PLTGOTDisplacements.end())
        return false;
      Register = integerreg::gpr(ppc_elf::PPC32GOTRegister);
      Displacement = Stub->second;
      return true;
    };
  }
  Model.bindConvention();
  // The 32-bit convention passes the arguments past r3 to r10 in words of
  // four bytes from 8 bytes above where the call leaves the stack pointer,
  // past the back chain and the word a callee saves the link register in,
  // an argument of two words from an even one: a function's shape leaves
  // out the words below its last that it does not take. ELFv2 passes words
  // of eight bytes past a header and the words that mirror the registers,
  // numbering floating arguments as integers; on a machine that keeps the
  // high byte first a narrower argument lies at the high end of its word,
  // so of the 64-bit conventions only little-endian ELFv2 is listed. Go's
  // convention keeps a caller's saved return address where the first word
  // would be: an image that carries Go's function table, whose module the
  // loader does not read for this target, lists none.
  if (Image.abiFormat() == BinaryFormat::ELF &&
      (Width == 4 || Image.Arch == Arch::PPC64LE) &&
      !go_loader::hasGoRuntimeMetadata(Image)) {
    Model.listStackArgumentsByLayout();
    Model.LeavesOutUntakenStackWords = Width == 4;
    Model.FloatsTakeArgumentPositions = Width == 8;
  }
  // Each bit of the condition register holds a truth value, as a flag does,
  // though the register file sets no range of flags apart for them.
  for (unsigned Bit = 0; Bit < 32; ++Bit) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Model.locate(integerreg::ppc::crBit(Bit), Cell, Within))
      Model.TruthValued[Cell] = 1;
  }
  // The convention gives one register to the thread, r13 with 64-bit
  // registers and r2 with 32-bit ones: no function changes it. The value
  // a function guards its frame with lies at a fixed place below what it
  // points to.
  {
    unsigned Within = 0;
    Model.locate(
        integerreg::gpr(Width == 8 ? ThreadRegister64 : ThreadRegister32),
        Model.ProtectorRegister, Within);
    Model.CallPreserved[Model.ProtectorRegister] = 1;
    Model.ProtectorAddress = Width == 8
                                 ? uint64_t(-GuardBelowThread64)
                                 : uint64_t(uint32_t(-GuardBelowThread32));
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  // A frame starts with the address of the caller's.
  Model.LinksFrames = true;
  // The vector registers are named v0 to v31.
  Model.TemporaryPrefix = "u";
  if (Width == ppc_elf::WordSize) {
    unsigned Within = 0;
    const bool Descriptors = isPowerPC64ELFv1(Image.Arch);
    Model.locate(integerreg::gpr(Descriptors ? ppc_elf::EnvironmentRegister
                                             : ppc_elf::GlobalEntryRegister),
                 Model.EntryAddress, Within);
    Model.locate(integerreg::gpr(ppc_elf::TOCRegister), Model.ModuleRegister,
                 Within);
    // A call that may change r2 goes through linkage code that stores it
    // in a slot of the caller's frame, or follows such a store of the
    // function's own, and comes back to an instruction that loads it
    // from there; no callee writes that slot.
    Model.CallPreserved[Model.ModuleSave] = 1;
    Model.ModuleSaveOffset =
        Descriptors ? ppc_elf::TOCSaveOffset : ppc_elf::ELFv2TOCSaveOffset;
    Model.ModuleRegisterAt = integerreg::gpr(ppc_elf::TOCRegister);
    Model.StackRegisterAt = Model.Target->StackPointer;
    Model.ModuleAddress = [](const BinaryImage &Image,
                             va_t Entry) -> std::optional<va_t> {
      if (const auto Known = Image.PPC64EntryContexts.find(Entry);
          Known != Image.PPC64EntryContexts.end())
        return Known->second.TOC;
      // A veneer records the TOC required for a particular binding. That
      // condition does not establish its incoming r2 when explored alone.
      if (isPowerPC64ELFv1(Image.Arch))
        return std::nullopt;
      if (const auto Stub = Image.PPC64LinkageStubs.find(Entry);
          Stub != Image.PPC64LinkageStubs.end() &&
          Stub->second.IncomingTOC != InvalidVA)
        return Stub->second.IncomingTOC;
      return std::nullopt;
    };
    if (Descriptors) {
      Model.EntryRegisterAddress = [](const BinaryImage &Image,
                                      va_t Entry) -> std::optional<va_t> {
        const auto It = Image.PPC64EntryContexts.find(Entry);
        if (It != Image.PPC64EntryContexts.end())
          return It->second.Environment;
        return std::nullopt;
      };
      Model.ResolveTarget = [](const BinaryImage &Image, va_t Target,
                               bool &SavesModule, bool &) {
        // The frame store precedes the descriptor loads for every incoming r2.
        if (const auto Stub = Image.PPC64LinkageStubs.find(Target);
            Stub != Image.PPC64LinkageStubs.end())
          SavesModule = Stub->second.SavesTOC;
        return Target;
      };
      return Model;
    }
    Model.SharedModuleAddress =
        [](const BinaryImage &Image) -> std::optional<va_t> {
      std::optional<va_t> Shared;
      for (const auto &[Entry, Context] : Image.PPC64EntryContexts) {
        if (!Context.TOC)
          continue;
        if (Shared && *Shared != *Context.TOC)
          return std::nullopt;
        Shared = Context.TOC;
      }
      return Shared;
    };
    Model.ResolveTarget = [](const BinaryImage &Image, va_t Target,
                             bool &SavesModule, bool &KeepsModule) {
      if (const auto Stub = Image.PPC64LinkageStubs.find(Target);
          Stub != Image.PPC64LinkageStubs.end()) {
        SavesModule = Stub->second.SavesTOC;
        return Stub->second.Target != InvalidVA ? Stub->second.Target : Target;
      }
      // A function entered past the code that makes r2 from its own
      // address uses the caller's r2 and leaves it so; one with a single
      // way in may promise the same.
      const va_t Global = Image.ppc64GlobalEntry(Target);
      if (const auto Known = Image.PPC64EntryContexts.find(Global);
          Known != Image.PPC64EntryContexts.end())
        KeepsModule = Global != Target ? Known->second.LocalEntryOffset != 0
                                       : Known->second.LocalEntryOffset == 0 &&
                                             Known->second.PreservesTOC;
      return Global;
    };
  }
  return Model;
}
