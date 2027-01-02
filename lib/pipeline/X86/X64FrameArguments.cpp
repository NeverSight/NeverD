//===- X64FrameArguments.cpp - Source types from caller frames ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Confirm an argument role against the original instructions at each direct
/// call. Callee uses are checked separately. Do not publish frame layouts,
/// rewrite machine-level inputs or introduce a callee into the selection.
//===----------------------------------------------------------------------===//

#include "X64FrameArguments.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/CallRegisterContract.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::pipeline_detail {
namespace {
constexpr uint64_t StatusBytes = 144;

bool preserved(const BinaryImage &Img, uint64_t Reg) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  return TRI.isCallPreserved(Reg, TRI.PointerSize, Img.abiFormat());
}

// Keep the frame coordinate system fixed from the final entry allocation
// through the inspected call. A saved register may cross blocks only if
// every intervening definition and call on every incoming path preserves it.
struct CallerFrame {
  const LowOp *Allocation = nullptr;
  uint64_t Bytes = 0;
  std::vector<const LowBlock *> Blocks;
  std::set<unsigned> Changed;

  bool collect(const BinaryImage &Img, const LowFunc &F, const LowBlock &Site,
               const LowOp &Use, size_t &Work) {
    if (!F.UnsafeIndirectBranchAddresses.empty() || F.Blocks.empty() ||
        F.Blocks.front().StartAddr != F.Entry ||
        !F.Blocks.front().Preds.empty() || &Site == &F.Blocks.front())
      return false;
    std::set<int> Seen{Site.Id};
    Blocks.push_back(&Site);
    for (size_t I = 0; I < Blocks.size(); ++I) {
      const auto &B = *Blocks[I];
      if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
          (&B != &F.Blocks.front() && B.Preds.empty()) || B.Ops.size() >= Work)
        return false;
      Work -= B.Ops.size() + 1;
      for (int Id : B.Preds) {
        if (static_cast<size_t>(Id) >= F.Blocks.size() || Id == Site.Id)
          return false;
        if (Seen.insert(Id).second)
          Blocks.push_back(&F.Blocks[Id]);
      }
      bool Called = false;
      for (const LowOp &Op : B.Ops) {
        if (&Op == &Use)
          break;
        if (Op.Opcode == NdOp::INDIR_CALL)
          return false;
        if (Op.Opcode == NdOp::CALL) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              callRegisterContractOf(Img, F.Entry, Op.Inputs[0].Offset) !=
                  CallRegisterContract::Platform)
            return false;
          Called = true;
        }
        if (!Op.Output.isReg())
          continue;
        auto Family = gprFamilyOf(Arch::X64, Op.Output.Offset);
        if (!Family)
          continue;
        if (*Family == x86reg::RSP / 8) {
          if (&B != &F.Blocks.front() || Called || Op.Opcode != NdOp::INT_SUB ||
              Op.Output.Size != 8 || Op.Inputs[0] != Op.Output ||
              !Op.Inputs[1].isConst())
            return false;
          Allocation = &Op;
          Bytes = Op.Inputs[1].Offset;
        } else if (&B != &F.Blocks.front())
          Changed.insert(*Family);
      }
    }
    return Allocation && Bytes > 8 && Bytes <= INT32_MAX;
  }
};

// Observe a private byte set through its address. The reader is bounded
// independently of the caller search and never schedules another entry for
// decompilation. Only original, fully lifted, local ELF bodies qualify.
struct FlagWriter {
  const BinaryImage &Img;
  const PipelineResult &Result;
  size_t &Work;
  size_t Bytes = ::neverd::limits::pipeline::kSourceCallerFrameBytes;
  size_t Frames = ::neverd::limits::pipeline::kSourceCallerFrames;

  bool inspect(va_t Target, llvm::function_ref<bool(const LowFunc &)> Check) {
    const auto *Owner = Img.ExceptionMetadata.findFunction(Target);
    if (!Frames || !Owner || Owner->Encoding != ExceptionEncoding::DwarfFDE ||
        Owner->ParseStatus != ExceptionParseStatus::Complete ||
        Owner->CodeRange.Begin != Target || Owner->CodeRange.End <= Target ||
        (Owner->FunctionEntry && Owner->FunctionEntry != Target) ||
        Img.findImportAt(Target) || Img.findExportAt(Target) ||
        Result.CallUserPrototypes.count(Target))
      return false;
    const auto Size = Owner->CodeRange.End - Target;
    if (Size > Bytes || Img.hasBytePatchIn(Target, Size))
      return false;
    --Frames;
    Bytes -= Size;
    Decoder Dec;
    if (!Dec.init(Img))
      return false;
    Dec.readsWholeFunctions();
    CFGBuilder Builder;
    auto F = Builder.buildIntegerFrameProof(Img, Dec, Target, "");
    if (F.AnalysisOnly || !F.hasCompleteInstructionLift() || F.Blocks.empty() ||
        F.Blocks.front().StartAddr != Target ||
        !F.Blocks.front().Preds.empty() ||
        !F.UnsafeIndirectBranchAddresses.empty())
      return false;
    for (const LowBlock &B : F.Blocks) {
      if (B.StartAddr < Target || B.EndAddr > Owner->CodeRange.End ||
          B.Ops.size() >= Work || !B.ExceptionalPreds.empty() ||
          !B.ExceptionalSuccs.empty())
        return false;
      Work -= B.Ops.size() + 1;
    }
    return Check(F);
  }

  // A spill does not, by itself, exclude forwarding the pointer to the
  // next callee in its original register. Require a definite overwrite.
  bool replaced(const LowFunc &F, llvm::ArrayRef<LowOp> Ops, uint64_t Reg,
                bool FollowCall) {
    const auto Same = [&](const NdVar &V) {
      return V.isReg() && gprFamilyOf(Arch::X64, V.Offset) == Reg / 8;
    };
    for (const auto &Op : Ops) {
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Same(Op.Inputs[I]))
          return false;
      if (Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if (Op.Opcode == NdOp::CALL)
        return FollowCall && Op.NumInputs && Op.Inputs[0].isConst() &&
               callRegisterContractOf(Img, F.Entry, Op.Inputs[0].Offset) ==
                   CallRegisterContract::Platform &&
               inspect(Op.Inputs[0].Offset, [&](const LowFunc &Callee) {
                 return replaced(Callee, Callee.Blocks.front().Ops, Reg, false);
               });
      if (Same(Op.Output))
        return Op.Output.Offset == Reg &&
               (Op.Output.Size == 8 || Op.Output.Size == 4);
    }
    return false;
  }

  static bool setsByte(const LowOp &Base, const LowOp &Store, uint64_t Reg) {
    return Base.Opcode == NdOp::COPY && Base.Inputs[0].isReg() &&
           Base.Inputs[0].Offset == Reg && Base.Inputs[0].Size == 8 &&
           Base.Output.isTemp() && Base.Output.Size == 8 &&
           Store.Opcode == NdOp::STORE && Store.Addr == Base.Addr &&
           Store.Inputs[0] == Base.Output && Store.Inputs[1].isConst() &&
           Store.Inputs[1].Size == 1 && Store.Inputs[1].Offset == 1;
  }

  // The one store is evidence only if the reloaded pointer then dies.
  // Walk every successor until the return register is replaced. In the
  // ordinary SysV contract it is a result, not a pointer argument.
  bool deadAddress(const LowFunc &F, const LowBlock &Block, size_t Start,
                   uint64_t Register) {
    std::vector<std::pair<const LowBlock *, size_t>> Pending{{&Block, Start}};
    std::set<int> Seen;
    for (size_t I = 0; I < Pending.size(); ++I) {
      const auto [B, From] = Pending[I];
      bool Killed = false;
      for (const auto &Op : llvm::ArrayRef(B->Ops).drop_front(From)) {
        if (!Work)
          return false;
        --Work;
        for (unsigned J = 0; J < Op.NumInputs; ++J)
          if (Op.Inputs[J].isReg() &&
              gprFamilyOf(Arch::X64, Op.Inputs[J].Offset) == Register / 8)
            return false;
        if (Op.Opcode == NdOp::INDIR_CALL ||
            (Op.Opcode == NdOp::CALL &&
             (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              callRegisterContractOf(Img, F.Entry, Op.Inputs[0].Offset) !=
                  CallRegisterContract::Platform)))
          return false;
        if (Op.Output.isReg() && Op.Output.Offset == Register &&
            (Op.Output.Size == 8 || Op.Output.Size == 4)) {
          Killed = true;
          break;
        }
      }
      if (Killed)
        continue;
      if (B->Succs.empty())
        return false;
      for (int Id : B->Succs) {
        if (static_cast<size_t>(Id) >= F.Blocks.size())
          return false;
        if (Seen.insert(Id).second)
          Pending.emplace_back(&F.Blocks[Id], 0);
      }
    }
    return true;
  }

  bool writes(const LowFunc &F, uint64_t Reg) {
    const auto Entry = llvm::ArrayRef(F.Blocks.front().Ops);
    if (F.Blocks.size() == 1 && Entry.size() == 3 &&
        Entry.back().Opcode == NdOp::RETURN)
      return setsByte(Entry[0], Entry[1], Reg);
    // A single private SP-relative spill, reloaded solely for the byte
    // store. Any overlapping write, second load or address use is ambiguous.
    const LowOp *Saved = nullptr;
    for (const auto &Op : Entry) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if (Op.Opcode == NdOp::STORE && Op.Inputs[1].isReg() &&
          Op.Inputs[1].Offset == Reg && Op.Inputs[1].Size == 8) {
        Saved = &Op;
        break;
      }
      for (unsigned J = 0; J < Op.NumInputs; ++J)
        if (Op.Inputs[J].isReg() &&
            gprFamilyOf(Arch::X64, Op.Inputs[J].Offset) == Reg / 8)
          return false;
      if (Op.Output.isReg() &&
          gprFamilyOf(Arch::X64, Op.Output.Offset) == Reg / 8)
        return false;
    }
    if (!Saved ||
        !replaced(F, Entry.drop_front(Saved - Entry.data() + 1), Reg, true))
      return false;
    std::optional<uint64_t> Slot;
    const LowBlock *Block = nullptr;
    const LowOp *Load = nullptr;
    for (const auto &B : F.Blocks) {
      const auto Ops = llvm::ArrayRef(B.Ops);
      for (size_t I = 0; I < Ops.size(); ++I) {
        const auto &Base = Ops[I];
        if (Base.Opcode != NdOp::COPY || !Base.Inputs[0].isReg() ||
            Base.Inputs[0].Offset != x86reg::RSP || !Base.Output.isTemp())
          continue;
        if (I + 1 == Ops.size() || Ops[I + 1].Addr != Base.Addr ||
            Ops[I + 1].Opcode != NdOp::INT_ADD ||
            Ops[I + 1].Inputs[0] != Base.Output ||
            !Ops[I + 1].Inputs[1].isConst())
          continue;
        const auto &Add = Ops[I + 1];
        if (I + 2 >= Ops.size() || Ops[I + 2].Addr != Base.Addr)
          return false;
        const auto &Access = Ops[I + 2];
        const bool Read = Access.Opcode == NdOp::LOAD;
        if ((!Read && Access.Opcode != NdOp::STORE) ||
            Access.Inputs[0] != Add.Output)
          return false;
        const auto Offset = Add.Inputs[1].Offset;
        if (Offset > INT32_MAX || Base.Inputs[0].Size != 8 ||
            Base.Output.Size != 8 || !Add.Output.isTemp() ||
            Add.Output.Size != 8)
          return false;
        if (&Access == Saved) {
          Slot = Offset;
          continue;
        }
        const unsigned Width =
            Read ? Access.Output.Size : Access.Inputs[1].Size;
        if (!Slot || Offset >= *Slot + 8 || Offset + Width <= *Slot)
          continue;
        if (!Read || Load || Offset != *Slot || Width != 8 ||
            I + 5 >= Ops.size())
          return false;
        const auto &Copy = Ops[I + 3];
        if (Copy.Addr != Access.Addr || Copy.Opcode != NdOp::COPY ||
            Copy.Inputs[0] != Access.Output || !Copy.Output.isReg() ||
            Copy.Output.Size != 8 || Copy.Output.Offset != x86reg::RAX ||
            !setsByte(Ops[I + 4], Ops[I + 5], Copy.Output.Offset) ||
            !deadAddress(F, B, I + 6, Copy.Output.Offset))
          return false;
        Load = &Access;
        Block = &B;
      }
    }
    CallerFrame Frame;
    return Slot && *Slot && Load && *Slot % 8 == 0 &&
           Frame.collect(Img, F, *Block, *Load, Work) &&
           *Slot + 8 <= Frame.Bytes && Saved->Addr > Frame.Allocation->Addr;
  }
};

struct FrameValue {
  enum Kind { Address, FileStatus, Byte, ExtendedByte } Origin;
  uint64_t Offset;
  unsigned Width;
};
using FrameRegisters = std::map<uint64_t, FrameValue>;

// An extended byte alone is not Boolean. Require an initialized zero,
// exactly one address binding and positive evidence that this borrower
// writes a one. Do not infer this role from a callee's truth test alone.
struct ByteHistory {
  struct Store {
    uint64_t At;
    unsigned Width;
    bool InitialZero;
  };
  struct Use {
    unsigned Addresses = 0;
    std::vector<std::pair<va_t, uint64_t>> Borrowers;
  };
  std::vector<Store> Stores;
  std::map<uint64_t, Use> Addresses;
  bool Unknown = false;

  void write(const BinaryImage &Img, const LowBlock &B, const LowOp &Op,
             const std::optional<FrameValue> &Dest, bool Init) {
    const auto &V = Op.Inputs[1];
    if (Dest && (Dest->Origin == FrameValue::Address ||
                 Dest->Origin == FrameValue::FileStatus)) {
      Stores.push_back({Dest->Offset, static_cast<unsigned>(V.Size),
                        Init && V.isConst() && V.Size == 1 && !V.Offset});
      return;
    }
    // An independent image-relative store cannot overlap the frame.
    const auto I = &Op - B.Ops.data();
    if (I >= 2) {
      const auto &Base = B.Ops[I - 2], &Add = B.Ops[I - 1];
      if (Base.Addr == Op.Addr && Add.Addr == Op.Addr &&
          Base.Opcode == NdOp::COPY && Base.Inputs[0].isConst() &&
          Base.Output.isTemp() && Base.Output.Size == 8 &&
          Add.Opcode == NdOp::INT_ADD && Add.Inputs[0] == Base.Output &&
          Add.Inputs[1].isConst() && Add.Output == Op.Inputs[0] &&
          Img.containsVA(Base.Inputs[0].Offset + Add.Inputs[1].Offset))
        return;
    }
    Unknown = true;
  }

  bool flag(FlagWriter &Proof, uint64_t Slot) const {
    if (Unknown)
      return false;
    bool Initialized = false;
    for (const auto &S : Stores) {
      if (Slot < S.At || Slot - S.At >= S.Width)
        continue;
      if (Initialized || !S.InitialZero)
        return false;
      Initialized = true;
    }
    const auto At = Addresses.find(Slot);
    if (!Initialized || At == Addresses.end() || At->second.Addresses != 1 ||
        At->second.Borrowers.size() != 1)
      return false;
    const auto [Target, Reg] = At->second.Borrowers.front();
    return Proof.inspect(
        Target, [&](const LowFunc &F) { return Proof.writes(F, Reg); });
  }
};

// Follow exact address copies and zero extensions. Temporaries are local
// to one machine instruction; any partial register assignment kills the
// full word. The frame size is not a license to change a load or a store.
struct FrameInputs {
  const BinaryImage &Img;
  const PipelineResult &Result;
  const CallerFrame &Frame;
  FrameRegisters Saved;
  bool StatusABI;
  ByteHistory History;

  FrameRegisters scan(const LowBlock &B, const LowOp *Stop, bool Entry) {
    FrameRegisters Values = Saved, Temps;
    va_t Inst = InvalidVA;
    bool Called = false;
    auto Get = [&](const NdVar &V) -> std::optional<FrameValue> {
      if (V.isReg() && V.Offset == x86reg::RSP && V.Size == 8)
        return FrameValue{FrameValue::Address, 0, 8};
      if (!V.isReg() && !V.isTemp())
        return std::nullopt;
      auto &Map = V.isReg() ? Values : Temps;
      auto I = Map.find(V.Offset);
      if (I == Map.end() || V.Size != I->second.Width)
        return std::nullopt;
      return I->second;
    };
    for (const auto &Op : B.Ops) {
      if (&Op == Stop)
        break;
      if (Entry && Op.Addr <= Frame.Allocation->Addr)
        continue;
      if (Inst != Op.Addr) {
        Temps.clear();
        Inst = Op.Addr;
      }
      if (Op.Opcode == NdOp::CALL) {
        auto Target = Op.Inputs[0].Offset;
        Called = true;
        for (uint64_t Reg : getTargetRegInfo(Arch::X64).IntParamRegs)
          if (auto I = Values.find(Reg);
              I != Values.end() && I->second.Origin == FrameValue::Address)
            History.Addresses[I->second.Offset].Borrowers.emplace_back(Target,
                                                                       Reg);
        if (Entry && StatusABI)
          bindStatus(Target, Values);
        std::erase_if(Values,
                      [&](const auto &V) { return !preserved(Img, V.first); });
        continue;
      }
      if (Op.Opcode == NdOp::STORE) {
        History.write(Img, B, Op, Get(Op.Inputs[0]), Entry && !Called);
        if (auto V = Get(Op.Inputs[1]); V && V->Origin == FrameValue::Address)
          History.Unknown = true;
      }
      if (Op.NumInputs >= 2 && Op.Opcode != NdOp::STORE)
        if (auto V = Get(Op.Inputs[1]);
            V && (V->Origin == FrameValue::Address ||
                  V->Origin == FrameValue::FileStatus))
          History.Unknown = true;
      if (!Op.Output.isReg() && !Op.Output.isTemp())
        continue;
      auto V = Op.NumInputs ? Get(Op.Inputs[0]) : std::nullopt;
      if (V) {
        if (Op.Opcode == NdOp::INT_ADD && V->Origin == FrameValue::Address &&
            Op.Output.Size == 8 && Op.Inputs[1].isConst() &&
            Op.Inputs[1].Offset < Frame.Bytes - V->Offset)
          V->Offset += Op.Inputs[1].Offset;
        else if (Op.Opcode == NdOp::LOAD && V->Origin == FrameValue::Address &&
                 Op.Output.Size == 1)
          V = FrameValue{FrameValue::Byte, V->Offset, 1};
        else if (Op.Opcode == NdOp::INT_ZEXT &&
                 (V->Origin == FrameValue::Byte ||
                  V->Origin == FrameValue::ExtendedByte))
          V = FrameValue{FrameValue::ExtendedByte, V->Offset,
                         static_cast<unsigned>(Op.Output.Size)};
        else if (Op.Opcode != NdOp::COPY || Op.Output.Size != V->Width) {
          if (V->Origin == FrameValue::Address ||
              V->Origin == FrameValue::FileStatus) {
            if (Op.Opcode != NdOp::LOAD)
              History.Unknown = true;
          }
          V.reset();
        }
      }
      auto &Map = Op.Output.isReg() ? Values : Temps;
      if (Op.Output.isReg()) {
        auto Family = gprFamilyOf(Arch::X64, Op.Output.Offset);
        if (!Family)
          continue;
        if (V && V->Origin == FrameValue::Address)
          ++History.Addresses[V->Offset].Addresses;
        Map.erase(*Family * 8);
        if (Op.Output.Offset != *Family * 8)
          continue;
      } else
        Map.erase(Op.Output.Offset);
      if (V)
        Map.emplace(Op.Output.Offset, *V);
    }
    return Values;
  }

  void bindStatus(va_t Target, FrameRegisters &Values) const {
    const auto *Import = Img.findImportStubAt(Target);
    if (!Import || Import->IsDelayImport ||
        (llvm::StringRef(Import->Module) != kExternModule &&
         Import->Module != "libc.so.6") ||
        (Import->Name != "fstat" && Import->Name != "lstat" &&
         Import->Name != "stat") ||
        importCalleeName(Img, Target) != Import->Name ||
        Result.CallUserPrototypes.count(Target) ||
        Img.functionHasBytePatch(Target) ||
        Img.hasBytePatchIn(Import->IATAddr, 8))
      return;
    auto At = Values.find(x86reg::RSI);
    if (At == Values.end() || At->second.Origin != FrameValue::Address ||
        At->second.Offset % 8 || Frame.Bytes - At->second.Offset < StatusBytes)
      return;
    for (auto &[Reg, V] : Values)
      if (V.Origin == FrameValue::Address && V.Offset == At->second.Offset)
        V.Origin = FrameValue::FileStatus;
  }
};
} // namespace

void verifyFrameArguments(const BinaryImage &Img, const PipelineResult &Result,
                          FrameArguments &Candidates) {
  if (Candidates.empty())
    return;
  const bool StatusABI =
      Img.ELFMetadata && linuxLibC(Img) == LinuxLibC::GNU &&
      elfInterpreterLibC(Img.ELFMetadata->Interpreter) == LinuxLibC::GNU;
  std::set<va_t> Targets;
  for (auto &[Target, Inputs] : Candidates)
    Targets.insert(Target);
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  FlagWriter Writer{Img, Result, Work};
  auto Complete = observeX64CallerFrames(
      Img, Result, Targets,
      [&](const LowFunc &F, const LowBlock &B, const LowOp &Call) {
        auto Target = Call.Inputs[0].Offset;
        auto &Inputs = Candidates.at(Target);
        CallerFrame Frame;
        if (Inputs.empty() || Result.CallUserPrototypes.count(F.Entry) ||
            callRegisterContractOf(Img, F.Entry, Target) !=
                CallRegisterContract::Platform ||
            !Frame.collect(Img, F, B, Call, Work))
          return false;
        FrameInputs Proof{Img, Result, Frame, {}, StatusABI, {}};
        Proof.Saved = Proof.scan(F.Blocks.front(), nullptr, true);
        std::erase_if(Proof.Saved, [&](const auto &Pair) {
          auto Family = gprFamilyOf(Arch::X64, Pair.first);
          return !Family || !preserved(Img, Pair.first) ||
                 Frame.Changed.count(*Family);
        });
        for (const auto *Prior : Frame.Blocks)
          if (Prior != &B && Prior != &F.Blocks.front())
            Proof.scan(*Prior, nullptr, false);
        const auto Values = Proof.scan(B, &Call, false);
        std::erase_if(Inputs, [&](const auto &Input) {
          const auto At = Values.find(Input.first);
          if (At == Values.end())
            return true;
          const auto &V = At->second;
          if (Input.second == FrameArgumentKind::FileStatus)
            return V.Origin != FrameValue::FileStatus ||
                   Proof.History.Unknown ||
                   llvm::any_of(Proof.History.Stores, [&](const auto &Store) {
                     return Store.At < V.Offset + StatusBytes &&
                            V.Offset < Store.At + Store.Width;
                   });
          return V.Origin != FrameValue::ExtendedByte || V.Width != 8 ||
                 !Proof.History.flag(Writer, V.Offset);
        });
        return !Inputs.empty();
      });
  std::erase_if(Candidates, [&](const auto &Pair) {
    return !Complete.contains(Pair.first);
  });
}

} // namespace neverd::pipeline_detail
