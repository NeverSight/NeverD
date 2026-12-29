//===- FastMIPSRegisters.cpp - MIPS register cells ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the MIPS register file into, and what the
/// route needs to know of the machine beside its convention.
///
//===----------------------------------------------------------------------===//

#include "../FastExplore.h"
#include "../FastGraph.h"
#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/MIPS/MIPSTimingCheck.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/MIPSImageMetadata.h"
#include "neverd/loader/Go/GoRuntimeEH.h"

#include "llvm/BinaryFormat/ELF.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// Whether \p Function uses nothing that a MIPS I to III processor has not
/// delivered yet, so that its text needs to say nothing of the pipeline.
bool keepsToPipeline(ExploredFunction &Function, const FunctionGraph &Graph,
                     const BinaryImage &Image, std::string &Why) {
  std::vector<mips::TimedRun> Runs(Graph.Blocks.size());
  for (uint32_t I = 0; I != Runs.size(); ++I) {
    mips::TimedRun &Run = Runs[I];
    const Block &B = Graph.Blocks[I];
    for (const ExploredInstruction &Insn :
         llvm::ArrayRef(Function.Instructions).slice(B.First, B.Count)) {
      // What runs of an instruction only under its condition comes behind
      // the part that tests it, at an address of its own.
      if (Insn.Address % 4 == 0) {
        Run.Instructions.push_back(Insn.Address);
        if (Insn.SlotAt)
          Run.Instructions.push_back(Insn.Address + Insn.SlotAt);
      }
      if (Insn.Calls || Insn.LeavesFunction)
        Run.Calls.push_back(
            {static_cast<uint32_t>(Run.Instructions.size()), Insn.Target});
    }
    Graph.forEachSuccessor(B, [&](uint32_t To) { Run.Next.push_back(To); });
  }
  const std::optional<va_t> Hazard =
      mips::findTimingHazard(Image, Runs, Graph.Entry);
  if (Hazard)
    Why = mips::timingHazardText(*Hazard);
  return !Hazard;
}

} // namespace

RegisterModel neverd::fast::mipsRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // The integer registers, the multiply registers and the program counter
  // lie eight bytes apart whatever their width, a register of four bytes
  // the first cell of its slot; the floating registers are the low halves
  // of vector registers of sixteen bytes. The lifter writes the register
  // that is always zero as the number.
  const uint8_t Width = Model.Target->FullRegWidth;
  if (isMIPSN32(Image.Arch))
    Model.SignedPointerBytes = Model.Target->PointerSize;
  const unsigned ABIWord = Model.Target->integerReturnWordBytes();
  // The R5900 adds its second HI and LO, its shift amount and its
  // floating-point accumulator and condition after them.
  const bool R5900 = Image.MIPS && Image.MIPS->R5900;
  const uint64_t IntegerEnd =
      (R5900 ? mipsreg::FPCondition : mipsreg::AC0Pending) + mipsreg::SlotBytes;
  // Wide-GPR o32 passes and returns words in the low halves of its argument
  // and result registers, and preserves only the low halves of s0 through s7.
  // Read a full-width operation on those registers across the two cells.
  const uint64_t SplitEnd = ABIWord < Width ? mipsreg::r(24) : 0;
  const uint32_t SplitCells = SplitEnd / ABIWord;
  if (SplitEnd)
    Model.Ranges.push_back({0, SplitEnd, 0, static_cast<uint8_t>(ABIWord)});
  Model.Ranges.push_back({SplitEnd, IntegerEnd, SplitCells, Width});
  const uint32_t IntegerCells = SplitCells + (IntegerEnd - SplitEnd) / Width;
  // The R5900's floating registers hold single precision only: a cell of
  // four bytes each.
  const uint8_t FloatBytes = R5900 ? 4 : 8;
  Model.Ranges.push_back({mipsreg::VectorBase, mipsreg::w(mipsreg::VectorCount),
                          IntegerCells, FloatBytes});
  // COP1's condition codes, which the lifter keeps inside its comparisons
  // and its reads of FCCR: the reader writes and reads them here.
  static_assert(mipsreg::w(mipsreg::VectorCount) <= MIPSConditionCodes,
                "the condition codes follow the vector registers");
  const uint32_t FirstCode = static_cast<uint32_t>(
      IntegerCells +
      (mipsreg::w(mipsreg::VectorCount) - mipsreg::VectorBase) / FloatBytes);
  Model.Ranges.push_back({MIPSConditionCodes,
                          MIPSConditionCodes + MIPSConditionCodeCount,
                          FirstCode, 1});
  // The high halves of the R5900's 128-bit registers, after the codes.
  static_assert(MIPSConditionCodes + MIPSConditionCodeCount <=
                    mipsreg::UpperBase,
                "the R5900's high halves follow the condition codes");
  if (R5900)
    Model.Ranges.push_back({mipsreg::UpperBase, mipsreg::upper(32),
                            FirstCode + MIPSConditionCodeCount, 8});
  Model.MatchJumpTable = matchMIPSJumpTable;
  Model.ModeByAddress = Image.Mode == InstructionMode::MixedMIPS;
  // Release 6 code uses the 2008 NaN encoding, and so does code whose
  // image says so, which the kernel runs with FCSR's NAN2008 set.
  Model.ReadIntrinsic =
      Image.MIPS && (Image.MIPS->ISARevision == 6 ||
                     (Image.MIPS->ELFFlags & llvm::ELF::EF_MIPS_NAN2008))
          ? readMIPSIntrinsicNaN2008
          : readMIPSIntrinsic;
  Model.TouchesFloatingEnvironment = touchesMIPSFloatingEnvironment;
  // With registers of four bytes an argument of 64 bits is two of them
  // and starts at an even one, named or not.
  Model.PadsArgumentPairs = ABIWord == 4;
  Model.PadsNamedArgumentPairs = ABIWord == 4;
  // A call under a condition is lifted as a jump over the call.
  Model.GuardsInstructions = true;
  if (mips::deliversLate(Image))
    Model.SettleGraph = keepsToPipeline;
  // Every memory access traps on an address that is not aligned, and
  // every 32-bit operation of a 64-bit machine wants operands that are
  // words widened with their sign.
  Model.LeavesOutCheck = [](uint64_t Which) {
    const auto Id = static_cast<Intrinsic>(Which);
    return Id == Intrinsic::RequireAligned || Id == Intrinsic::MIPSRequireWord;
  };
  Model.LeftOutNote =
      "The trap of a memory access whose address is not aligned is left "
      "out, and so is\n// the check that the operands of a 32-bit operation "
      "are words widened with their\n// sign.";
  // An unpredictable half of a floating register or the companion of
  // a HI/LO write matters only when the function reads that value.
  Model.OnlyGivesValue = [](uint64_t Which) {
    const auto Id = static_cast<Intrinsic>(Which);
    return Id == Intrinsic::MIPSUnpredictable ||
           Id == Intrinsic::MIPSAccumulatorAfterWrite;
  };
  // The result registers are v0 and v1.
  Model.TemporaryPrefix = "u";
  // Code that may be loaded anywhere takes every address it needs from
  // the global offset table.
  Model.OwnAddressTable = ".got";
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  // O32 passes the arguments past a0 to a3 in words of four bytes from 16
  // bytes above where the call leaves the stack pointer, past the room the
  // caller keeps for those four, an argument of two words from an even
  // one: a function's shape leaves out the words below its last that it
  // does not take. N64 passes the arguments past its eight positions, which
  // floating arguments take as integers do, in words of eight bytes from
  // where the call leaves the stack pointer; on a machine that keeps the
  // high byte first a narrower argument lies at the high end of its word,
  // and N32's words are wider than its addresses, so only little-endian N64
  // is listed. Go's convention keeps a caller's saved return address where
  // the first word would be: an image that carries Go's function table,
  // whose module the loader does not read for this target, lists none.
  const bool O32 = Image.Arch == Arch::MIPS32 || Image.Arch == Arch::MIPS32EL;
  if (Image.abiFormat() == BinaryFormat::ELF &&
      (O32 || Image.Arch == Arch::MIPS64EL) &&
      !go_loader::hasGoRuntimeMetadata(Image)) {
    Model.listStackArgumentsByLayout();
    Model.LeavesOutUntakenStackWords = O32;
    Model.FloatsTakeArgumentPositions = !O32;
  }
  // Each condition code is a truth value of its own, named as the manuals
  // name it.
  for (unsigned Code = 0; Code < MIPSConditionCodeCount; ++Code) {
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Model.locate(MIPSConditionCodes + Code, Cell, Within)) {
      Model.TruthValued[Cell] = 1;
      Model.CellNames.emplace_back(Cell, "fcc" + std::to_string(Code));
    }
  }
  // A function is called with its own address in t9, from which code that
  // may be loaded anywhere makes the addresses of its data.
  unsigned Within = 0;
  Model.locate(mipsreg::T9, Model.EntryAddress, Within);
  return Model;
}
