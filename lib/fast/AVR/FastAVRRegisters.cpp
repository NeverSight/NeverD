//===- FastAVRRegisters.cpp - AVR register cells --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the AVR register file into: the sixteen
/// register pairs, two bytes each, whose bytes are the registers; the stack
/// pointer's image address; RAMPZ, EIND and the flags a byte each. r1, the
/// high byte of the first pair, is zero where a function starts. Code does
/// a pair's 16-bit work a byte at a time: the instructions of one block
/// that are one such operation lift again as it, as the default route
/// lifts them (avr::liftRun).
///
//===----------------------------------------------------------------------===//

#include "../FastExplore.h"
#include "../FastGraph.h"
#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/AVR/AVRInstruction.h"
#include "neverd/lift/AVR/AVRLifter.h"
#include "neverd/lift/AVR/AVRRegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// The longest run of instructions liftRun takes.
constexpr size_t LongestRun = 3;

std::optional<avr::Instruction> decodeAt(const BinaryImage &Image,
                                         const avr::Profile &Core,
                                         const ExploredInstruction &Insn) {
  const uint8_t *Bytes = Image.readVA(Insn.Address, Insn.Size);
  if (!Bytes)
    return std::nullopt;
  std::optional<avr::Instruction> Decoded =
      avr::decode(llvm::ArrayRef<uint8_t>(Bytes, Insn.Size), Core);
  if (!Decoded || Decoded->Bytes != Insn.Size)
    return std::nullopt;
  return Decoded;
}

/// Whether \p Insn only computes: it transfers nothing and calls nothing.
bool computes(const ExploredInstruction &Insn) {
  return Insn.Leaves == Transfer::None && !Insn.Calls && !Insn.Template &&
         !Insn.Gap;
}

bool fuseAVRRuns(ExploredFunction &Function, const FunctionGraph &Graph,
                 const BinaryImage &Image, std::string &Why) {
  std::vector<ExploredInstruction> &Instructions = Function.Instructions;
  // A run fused in an earlier round stays fused: no jump a later round
  // finds may enter it.
  std::vector<uint8_t> Starts(Instructions.size(), 0);
  for (const auto &Block : Graph.Blocks)
    if (Block.First < Starts.size())
      Starts[Block.First] = 1;
  for (const ExploredFunction::FusedRun &Run : Function.FusedRuns) {
    const uint32_t Head = Function.indexOf(Run.Head);
    for (unsigned K = 1; K < Run.Taken; ++K)
      if (Head == UINT32_MAX || Head + K >= Starts.size() || Starts[Head + K]) {
        Why = "a jump enters the instructions at 0x" +
              llvm::utohexstr(Run.Head) +
              ", which are one operation on register pairs";
        return false;
      }
  }
  const auto Fused = [&](va_t Address) {
    return llvm::any_of(Function.FusedRuns,
                        [&](const ExploredFunction::FusedRun &Run) {
                          return Run.Head == Address;
                        });
  };
  const avr::Profile Core = Image.AVR ? *Image.AVR : *avr::profileOf(6);
  std::vector<avr::Instruction> Run;
  std::vector<LowOp> Lifted;
  for (const auto &Block : Graph.Blocks) {
    const uint32_t End = Block.First + Block.Count;
    for (uint32_t I = Block.First; I < End; ++I) {
      if (Fused(Instructions[I].Address)) {
        // Its run's other instructions hold nothing.
        while (I + 1 < End && !Instructions[I + 1].Count &&
               computes(Instructions[I + 1]))
          ++I;
        continue;
      }
      Run.clear();
      for (uint32_t J = I; J < End && Run.size() < LongestRun; ++J) {
        if (!computes(Instructions[J]))
          break;
        std::optional<avr::Instruction> Decoded =
            decodeAt(Image, Core, Instructions[J]);
        if (!Decoded)
          break;
        Run.push_back(*Decoded);
      }
      Lifted.clear();
      const unsigned Taken =
          avr::liftRun(Core, Instructions[I].Address, Run, Lifted);
      if (!Taken ||
          !Function.Ops.fuse(
              llvm::MutableArrayRef(Instructions).slice(I, Taken), Lifted))
        continue;
      Function.FusedRuns.push_back(
          {Instructions[I].Address, static_cast<uint8_t>(Taken)});
      I += Taken - 1;
    }
  }
  return true;
}

} // namespace

RegisterModel neverd::fast::avrRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // A pair is the first two bytes of its eight-byte slot.
  constexpr uint32_t PairCells = (avr::reg::SP - avr::reg::pair(0)) / 2;
  Model.Ranges.push_back({avr::reg::pair(0), avr::reg::SP, 0, 2});
  Model.Ranges.push_back({avr::reg::SP, avr::reg::RAMPZ, PairCells, 4});
  Model.Ranges.push_back({avr::reg::RAMPZ, avr::reg::FlagsEnd,
                          PairCells + (avr::reg::RAMPZ - avr::reg::SP) / 4, 1});
  Model.bindConvention();
  // avr-gcc's convention keeps r1 zero; an interrupt handler clears it
  // itself before it reads it.
  uint32_t Cell = 0;
  unsigned Within = 0;
  if (Model.locate(avr::reg::r(1), Cell, Within))
    Model.EntryBytes.push_back({Cell, static_cast<uint8_t>(Within), 0});
  Model.FuseRuns = fuseAVRRuns;
  if (Image.abiFormat() == BinaryFormat::ELF)
    Model.listStackArgumentsByLayout();
  return Model;
}
