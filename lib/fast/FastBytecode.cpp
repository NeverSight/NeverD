//===- FastBytecode.cpp - Fast pseudocode of VM instructions --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the EVM and SBF decoders and C emitters at their instruction boundary.
/// Keep the VM's control flow and the address of each emitted instruction.
//===----------------------------------------------------------------------===//

#include "FastBytecode.h"

#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/evm/emit/EVMCEmitter.h"
#include "neverd/fast/FastBytecode.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/analysis/SBFFunctionBody.h"
#include "neverd/sbf/emit/SBFCEmitter.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

class FunctionWriter {
public:
  FunctionWriter(FastFunctionText &F, llvm::StringRef Heading) : Function(F) {
    append(Heading);
  }

  void append(llvm::StringRef Text) {
    Function.Text.append(Text.data(), Text.size());
    Line += Text.count('\n');
  }

  void instruction(va_t Address, llvm::StringRef Text) {
    // Each C instruction opens with its dispatch label, followed by its
    // first statement on the next line.
    const uint32_t Statement = Text.trim().contains('\n') ? Line + 1 : Line;
    Function.Instructions.emplace_back(Address, Statement);
    Function.Lines.emplace_back(Statement, Address);
    append(Text);
  }

private:
  FastFunctionText &Function;
  uint32_t Line = 0;
};

using Entries = std::map<va_t, std::string>;

void leaveOut(FastFunctionText &F, llvm::StringRef Reason) {
  F.LeftOut = Reason.str();
  F.Text = "// Function at 0x" + llvm::utohexstr(F.Entry) +
           " is left out: " + F.LeftOut + "\n";
}

llvm::Error renderEVM(const BinaryImage &Image, const Entries &Selected,
                      const evm::AnalyzeOptions &Options,
                      FastDecompileOutput &Output) {
  auto Loaded = evm::loadImageBytecode(
      Image.Raw, Image.EVM ? &*Image.EVM : nullptr, Options.Fork);
  if (!Loaded)
    return Loaded.takeError();
  auto Low = evm::decodeLowIR(Loaded->Code, Options);
  if (!Low)
    return Low.takeError();

  // One block of C per instruction, in the decoder's instruction order.
  std::vector<std::string> Code(Low->Instructions.size());
  size_t Next = 0;
  std::optional<llvm::raw_string_ostream> Stream;
  evm::emitCInstructionBodies(
      *Low,
      [&](uint64_t) -> llvm::raw_ostream & {
        return Stream.emplace(Code[Next++]);
      },
      /*EmitTraceHooks=*/false, evm::CJumpDispatch::Shared);
  for (const auto &[Entry, Name] : Selected) {
    auto &F = Output.Functions.emplace_back();
    F.Entry = Entry;
    const bool Module = Entry == evm::kEntryPC;
    llvm::DenseSet<const evm::LowBlock *> Visited;
    if (!Module) {
      const evm::LowBlock *Start = Low->findBlock(Entry);
      if (!Start) {
        leaveOut(F, "the entry does not start a decoded EVM block");
        continue;
      }
      std::vector<const evm::LowBlock *> Pending{Start};
      while (!Pending.empty()) {
        const auto *Block = Pending.back();
        Pending.pop_back();
        if (!Visited.insert(Block).second)
          continue;
        for (const auto &Edge : Block->Successors)
          if (Edge.Target)
            if (const auto *Target = Low->findBlock(*Edge.Target))
              Pending.push_back(Target);
      }
    }
    FunctionWriter Writer(
        F, Name + (Module ? "(struct neverd_evm_env *environment) {\n"
                          : "(struct neverd_evm_env *environment, evm_word "
                            "*evm_stack, size_t evm_sp) {\n"));
    if (Module)
      Writer.append("  evm_word evm_stack[NEVERD_EVM_STACK_LIMIT];\n  size_t "
                    "evm_sp = 0;\n");
    const bool HasJump = llvm::any_of(Low->Blocks, [&](const auto &Block) {
      return (Module || Visited.contains(&Block)) && Block.InstructionCount &&
             Low->Instructions[Block.FirstInstruction + Block.InstructionCount -
                               1]
                 .isJump();
    });
    if (HasJump)
      Writer.append("  evm_word destination;\n");
    if (!Low->Instructions.empty())
      Writer.append("  goto pc_" + std::to_string(Entry) + ";\n");
    for (const auto &Block : Low->Blocks)
      if (Module || Visited.contains(&Block))
        for (size_t I = Block.FirstInstruction;
             I < Block.FirstInstruction + Block.InstructionCount; ++I)
          Writer.instruction(Low->Instructions[I].PC, Code[I]);
    if (HasJump) {
      llvm::SmallVector<uint64_t> Destinations;
      for (uint64_t PC : Low->JumpDestinations)
        if (Module || Visited.contains(Low->findBlock(PC)))
          Destinations.push_back(PC);
      std::string Dispatch;
      llvm::raw_string_ostream OS(Dispatch);
      evm::emitCJumpDispatch(OS, Destinations);
      Writer.append("evm_jump:\n");
      Writer.append(Dispatch);
    }
    if (Low->Instructions.empty())
      Writer.append("  return NEVERD_EVM_STOPPED;\n");
    Writer.append("}\n");
  }
  return llvm::Error::success();
}

llvm::Error renderSBF(const BinaryImage &Image, const Entries &Selected,
                      sbf::AnalyzeOptions Options,
                      FastDecompileOutput &Output) {
  // HighIR owns function boundaries. Solana account/IDL recovery is
  // independent of the semantics of these instructions.
  Options.StopAfter = sbf::AnalysisStage::HighIR;
  auto Program = sbf::analyze(Image, Options);
  if (!Program)
    return Program.takeError();
  const sbf::FunctionBodyIndex Bodies(*Program);
  const sbf::MedInstructionIndex Instructions(Program->Med,
                                              Program->Low.Instructions.size());
  llvm::DenseMap<va_t, const sbf::Function *> ByEntry;
  for (const auto &Function : Program->High.Functions)
    ByEntry.try_emplace(Function.Address, &Function);
  for (const auto &[Entry, Name] : Selected) {
    auto &F = Output.Functions.emplace_back();
    F.Entry = Entry;
    const auto *Function = ByEntry.lookup(Entry);
    if (!Function) {
      leaveOut(F, "the entry does not start a decoded SBF function");
      continue;
    }
    FunctionWriter Writer(F, Name + "() {\n");
    Writer.append("  size_t pc = " + std::to_string(Function->EntrySlot) +
                  ";\n");
    Writer.append("  for (;;) {\n    switch (pc) {\n");
    for (size_t ID : Bodies.blocks(*Function)) {
      const auto &Block = Program->Low.Blocks[ID];
      for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
        if (const auto *Instruction = Instructions.find(Slot)) {
          std::string Text;
          llvm::raw_string_ostream OS(Text);
          sbf::emitCInstructionBody(OS, *Instruction, *Program);
          Writer.instruction(Instruction->Address, Text);
        }
      }
    }
    Writer.append("    }\n  }\n}\n");
  }
  return llvm::Error::success();
}

} // namespace

llvm::Error neverd::fast::renderBytecode(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    std::optional<va_t> Only, const FastBytecodeOptions *Options,
    FastDecompileOutput &Output) {
  Entries Selected;
  for (const auto &[Entry, Name] : Functions)
    if (!Only || *Only == Entry)
      Selected.try_emplace(Entry, Name);
  if (Only && Selected.empty())
    return llvm::createStringError("no listed function starts at this address");
  if (Image.Arch == Arch::EVM)
    return renderEVM(Image, Selected,
                     Options ? Options->EVM : evm::AnalyzeOptions{}, Output);
  return renderSBF(Image, Selected,
                   Options ? Options->SBF : sbf::AnalyzeOptions{}, Output);
}
