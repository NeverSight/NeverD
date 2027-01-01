//===- MedCallingConv.cpp - Calling convention detection for MedIR ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Architecture-generic calling convention detection framework.
/// Detects calling conventions (SysV AMD64, Win64, CDECL, ARM AAPCS)
/// from live-in registers and stack patterns, recovers parameter lists
/// and stack frame layout.
///
/// Architecture-specific detection logic is split into separate files
/// following LLVM's target-dispatch pattern:
///   - MedCallingConvX86.cpp: XMM params, i386 CDECL stack params
///   - MedVariadic.cpp: per-ABI variadic (...) prologue detection
///
//===----------------------------------------------------------------------===//

#include "../../../safety/StackSlotFlow.h"
#include "../MedMemoryGuard.h"
#include "../pass/MedEntryStackOffsets.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/X86/X64HandlerArguments.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallReturnReads.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace neverd {

// ---- Shared FP/vector parameters (MedCallingConvFP.cpp) ----
void detectFPParams(
    MedFunc &Func, const MedBlock &Entry, const TargetRegInfo &TRI,
    const std::map<std::pair<uint64_t, uint16_t>, int> &RegVarMap,
    Arch TargetArch, BinaryFormat TargetFormat);
void detectFPParams(
    MedFunc &Func, const MedBlock &Entry, const TargetRegInfo &TRI,
    const std::map<std::pair<uint64_t, uint16_t>, int> &RegVarMap,
    Arch TargetArch, BinaryFormat TargetFormat,
    llvm::ArrayRef<uint64_t> OwnRegisters, bool Exact,
    llvm::function_ref<std::optional<uint8_t>(uint64_t)> ListedBytes);

// ---- MIPS fixed hard-float parameter order (MIPS/MedCallConventionMIPS.cpp)
// ----
void orderMIPSO32FloatingParameters(MedFunc &Func, const TargetRegInfo &TRI,
                                    BinaryFormat Fmt);

// ---- x86-specific helpers (MedCallingConvX86.cpp) ----
void detectSummaryVectorParams(MedFunc &Func, const TargetRegInfo &TRI,
                               const GPRReadWidths &Summary, Arch TargetArch,
                               BinaryFormat Fmt);

// ---- variadic (...) prologue detection (MedVariadic.cpp) ----
void detectVariadic(MedFunc &Func, const TargetRegInfo &TRI, Arch TargetArch,
                    BinaryFormat Fmt, const BinaryImage *Image);
void bindX64VariadicVectorCount(MedFunc &Func, const TargetRegInfo &TRI,
                                uint8_t VectorRegisters);

using med_calling_conv_detail::isEntryLiveInCopy;
using med_calling_conv_detail::isRenamedEntryLiveInCopy;

namespace med_calling_conv_detail {
ValueKey valueKey(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

static bool containsCall(const MedFunc &Func) {
  return llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
    return llvm::any_of(Block.Ops, [](const MedOp &Op) {
      return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
    });
  });
}

void preserveCallStackHomes(
    const MedFunc &Func, Arch Architecture, BinaryFormat Format,
    const BinaryImage *Image, int64_t Base, unsigned Slot,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Trace,
    std::set<int64_t> &MutableSlots) {
  const auto &TRI = getTargetRegInfo(Architecture);
  if (!TRI.CallPushesReturnAddress || !containsCall(Func))
    return;
  // A converter without original bytes cannot authenticate a synthetic tail
  // jump. Its calls remain possible writes in the same authoritative proof.
  BinaryImage Unencoded;
  if (!Image) {
    Unencoded.Arch = Architecture;
    Unencoded.Format = Format;
    Unencoded.Bits = TRI.PointerSize == 8 ? Bitness::Bits64 : Bitness::Bits32;
    Image = &Unencoded;
  }
  std::vector<MedCallReturnRead> Written;
  std::string Diagnostic;
  const bool Complete = validateSourceCallReturnReads(
      Func, *Image, Diagnostic, sourceCallReturnReadWork(Func), nullptr,
      nullptr, &Written);
  if (Complete && Written.empty())
    return;
  std::set<std::pair<va_t, int>> Sites;
  for (const auto &Read : Written)
    Sites.emplace(Read.Load, Read.OriginSeq);
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Complete && !Sites.count({Op.Addr, Op.OriginSeq}))
        continue;
      const auto Read = stackMemoryRead(Op);
      if (!Read)
        continue;
      const auto Offset = Trace(Op.Inputs[Read->AddressInput]);
      if (!Offset)
        continue;
      const int64_t First = Base + ((*Offset - Base) / Slot) * Slot;
      const int64_t Last =
          Base + ((*Offset - Base + Read->Bytes - 1) / Slot) * Slot;
      for (int64_t Home = First; Home <= Last; Home += Slot)
        MutableSlots.insert(Home);
    }
}

/// True for an entry-block self-copy of \p RegOff, which declares the
/// register's incoming value.  The copy takes a new version (`COPY R8.1 =
/// R8`) when the register is also live into another root, such as an SEH
/// handler, and copy propagation then leaves later reads on the incoming
/// value; both name the parameter.
bool isEntryLiveInCopy(const MedOp &Op, uint64_t RegOff) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
         Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
         Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id &&
         Op.Inputs[0].SSAVer == 0;
}

/// True for an entry live-in copy whose output is a new version, so the
/// incoming value it reads is a separate SSA value with uses of its own.
bool isRenamedEntryLiveInCopy(const MedOp &Op, uint64_t RegOff) {
  return isEntryLiveInCopy(Op, RegOff) && Op.Output.SSAVer != 0;
}

bool containsValue(const ValueSet &Values, const MedVar &V) {
  return !V.isConst() && Values.contains(valueKey(V));
}

ValueSet computeForwardValueClosure(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Seeds,
    llvm::function_ref<bool(const MedOp &, unsigned)> ForwardsInput) {
  llvm::DenseMap<ValueKey, llvm::SmallVector<ValueKey, 2>> Successors;
  auto AddEdge = [&](const MedVar &From, const MedVar &To) {
    if (!From.isConst() && !To.isConst())
      Successors[valueKey(From)].push_back(valueKey(To));
  };

  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        AddEdge(Arg, Phi.Output);
      }

    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Output.isConst() && ForwardsInput(Op, I))
          AddEdge(Op.Inputs[I], Op.Output);
  }

  ValueSet Reached;
  llvm::SmallVector<ValueKey, 32> Worklist;
  for (const MedVar &Seed : Seeds)
    if (!Seed.isConst() && Reached.insert(valueKey(Seed)).second)
      Worklist.push_back(valueKey(Seed));

  while (!Worklist.empty()) {
    ValueKey From = Worklist.pop_back_val();
    auto It = Successors.find(From);
    if (It == Successors.end())
      continue;
    for (const ValueKey &To : It->second)
      if (Reached.insert(To).second)
        Worklist.push_back(To);
  }
  return Reached;
}

/// The widest data widths at which the entry live-in values of a function's
/// parameter registers are actually consumed (findFirstUseSize).  The value
/// flow they follow is the function's, the same for every register: it is
/// read once, where a register first needs it.
class FirstUseSizes {
public:
  FirstUseSizes(const MedFunc &Func, const TargetRegInfo &TRI)
      : Func(Func), TRI(TRI) {}
  uint16_t of(uint64_t ParamRegOff);

private:
  struct ValueEdge {
    ValueKey To;
    uint16_t WidthLimit = 0;
  };
  static bool isValue(const MedVar &V) { return V.Kind != MedVar::Const; }
  static uint16_t limitWidth(uint16_t Width, uint16_t Limit) {
    if (Width == 0)
      return Limit;
    if (Limit == 0)
      return Width;
    return std::min(Width, Limit);
  }
  void index();

  const MedFunc &Func;
  const TargetRegInfo &TRI;
  bool Indexed = false;
  /// The copies, extensions, low-part extractions and PHIs that carry each
  /// value on, with the width each passes.
  llvm::DenseMap<ValueKey, std::vector<ValueEdge>> Edges;
};

void FirstUseSizes::index() {
  if (Indexed)
    return;
  Indexed = true;
  auto AddEdge = [&](const MedVar &From, const MedVar &To,
                     uint16_t WidthLimit = 0) {
    if (isValue(From) && isValue(To))
      Edges[valueKey(From)].push_back({valueKey(To), WidthLimit});
  };
  for (const MedBlock &Blk : Func.Blocks) {
    for (const PhiNode &Phi : Blk.Phis)
      for (const auto &Arg : Phi.Args)
        AddEdge(Arg.second, Phi.Output);

    for (const MedOp &Op : Blk.Ops) {
      if (Op.NumInputs < 1)
        continue;
      switch (Op.Opcode) {
      case NdOp::COPY:
        if (Op.NumInputs == 1)
          AddEdge(Op.Inputs[0], Op.Output,
                  limitWidth(Op.Inputs[0].Size, Op.Output.Size));
        break;
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        if (Op.NumInputs == 1)
          AddEdge(Op.Inputs[0], Op.Output, Op.Inputs[0].Size);
        break;
      case NdOp::SUBBYTES:
        if (Op.NumInputs >= 2 && Op.Inputs[1].Kind == MedVar::Const &&
            Op.Inputs[1].ConstVal == 0)
          AddEdge(Op.Inputs[0], Op.Output, Op.Output.Size);
        break;
      default:
        break;
      }
    }
  }
}

uint16_t FirstUseSizes::of(uint64_t ParamRegOff) {
  if (Func.Blocks.empty())
    return 0;

  std::map<ValueKey, uint16_t> LiveInWidths;
  std::deque<ValueKey> Worklist;
  auto Seed = [&](const MedVar &V) {
    uint16_t Width = TRI.FullRegWidth;
    auto [It, Inserted] = LiveInWidths.emplace(valueKey(V), Width);
    if (Inserted || It->second < Width) {
      It->second = Width;
      Worklist.push_back(It->first);
    }
  };
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (!isEntryLiveInCopy(Op, ParamRegOff))
      continue;
    Seed(Op.Output);
    if (isRenamedEntryLiveInCopy(Op, ParamRegOff))
      Seed(Op.Inputs[0]);
  }
  if (LiveInWidths.empty())
    return 0;

  index();
  while (!Worklist.empty()) {
    ValueKey From = Worklist.front();
    Worklist.pop_front();
    uint16_t FromWidth = LiveInWidths[From];
    auto EdgeIt = Edges.find(From);
    if (EdgeIt == Edges.end())
      continue;
    for (const ValueEdge &Edge : EdgeIt->second) {
      uint16_t Width = limitWidth(FromWidth, Edge.WidthLimit);
      auto [It, Inserted] = LiveInWidths.emplace(Edge.To, Width);
      if (Inserted || It->second < Width) {
        It->second = Width;
        Worklist.push_back(It->first);
      }
    }
  }

  auto ConsumedWidth = [&](const MedVar &V) -> uint16_t {
    if (!isValue(V) || V.Size == 0)
      return 0;
    auto It = LiveInWidths.find(valueKey(V));
    if (It == LiveInWidths.end())
      return 0;
    return limitWidth(V.Size, It->second);
  };
  auto IsTransparent = [](const MedOp &Op) {
    if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
         Op.Opcode == NdOp::INT_SEXT) &&
        Op.NumInputs == 1)
      return true;
    return Op.Opcode == NdOp::SUBBYTES && Op.NumInputs >= 2 &&
           Op.Inputs[1].Kind == MedVar::Const && Op.Inputs[1].ConstVal == 0;
  };

  uint16_t MaxSz = 0;
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Op : Blk.Ops) {
      if (IsTransparent(Op))
        continue;
      if (Op.Opcode == NdOp::STORE) {
        for (uint8_t K = 0; K < Op.NumInputs; ++K) {
          uint16_t Sz = ConsumedWidth(Op.Inputs[K]);
          if (Sz > MaxSz)
            MaxSz = Sz;
        }
        continue;
      }
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        uint16_t Sz = ConsumedWidth(Op.Inputs[K]);
        if (Sz > MaxSz)
          MaxSz = Sz;
      }
    }
  }
  // ABI recovery can publish the arguments after the initial parameter
  // scan. Those reads consume the same entry values as operation operands;
  // an earlier narrow spill does not narrow a subsequently forwarded value.
  for (const auto &Call : Func.CallInfos)
    for (size_t I = 0; I < Call.Args.size(); ++I) {
      uint16_t Width = ConsumedWidth(Call.Args[I]);
      if (Width && I < Call.ArgReadBytes.size())
        Width = limitWidth(Width, Call.ArgReadBytes[I]);
      MaxSz = std::max(MaxSz, Width);
    }
  return MaxSz;
}

/// Scan all blocks to determine the widest data width at which the entry
/// live-in value of a parameter register is actually consumed. Returns 0 if
/// no use found. Later SSA values in the same physical register are clobbers,
/// not uses of the incoming parameter.
uint16_t findFirstUseSize(const MedFunc &Func, uint64_t ParamRegOff,
                          const TargetRegInfo &TRI) {
  return FirstUseSizes(Func, TRI).of(ParamRegOff);
}

int nextValueId(const MedFunc &Func) {
  int Next = 0;
  const auto Observe = [&](const MedVar &V) {
    if (!V.isConst())
      Next = std::max(Next, V.Id + 1);
  };
  for (const auto &Parameter : Func.Params)
    Observe(Parameter);
  // CALL has implicit SSA definitions even when no ordinary operand
  // reads them. They share the id space (and LLVM slots) of temporaries.
  for (const auto &Clobber : Func.CallClobbers) {
    Observe(Clobber.Value);
    if (Clobber.PreservedPrefixSize)
      Observe(Clobber.PreservedInput);
  }
  for (const auto &Block : Func.Blocks) {
    for (const auto &Phi : Block.Phis) {
      Observe(Phi.Output);
      for (const auto &[Pred, Input] : Phi.Args)
        Observe(Input);
    }
    for (const auto &Op : Block.Ops) {
      Observe(Op.Output);
      for (const auto &V : Op.Inputs)
        Observe(V);
      for (const auto &V : Op.IntrinsicOutputs)
        Observe(V);
    }
  }
  return Next;
}

void composeStackSlots(MedOp &Read, MedVar First, unsigned Slot, unsigned Bytes,
                       int &NextValueId, std::vector<MedOp> &Prefix) {
  const unsigned Slots = (Bytes + Slot - 1) / Slot;
  First.Size = static_cast<uint16_t>(Slot);
  const auto slotParam = [&](unsigned K) {
    MedVar Parameter = First;
    Parameter.Id += static_cast<int>(K);
    return Parameter;
  };
  const auto compose = [&](NdOp Opcode, unsigned Size, const MedVar &Left,
                           const MedVar &Right) {
    MedOp Compose;
    Compose.Opcode = Opcode;
    Compose.Addr = Read.Addr;
    Compose.OriginSeq = Read.OriginSeq;
    Compose.Output = First;
    Compose.Output.Kind = MedVar::Temp;
    Compose.Output.Id = NextValueId++;
    Compose.Output.Size = static_cast<uint16_t>(Size);
    Compose.addInput(Left);
    Compose.addInput(Right);
    Prefix.push_back(Compose);
    return Compose.Output;
  };
  const bool Little = archLittleEndian(First.TheArch);
  MedVar Prior = slotParam(0);
  for (unsigned K = 1; K + 1 < Slots; ++K) {
    const MedVar Next = slotParam(K);
    Prior = compose(NdOp::CONCAT, Slot * (K + 1), Little ? Next : Prior,
                    Little ? Prior : Next);
  }
  MedVar Last = slotParam(Slots - 1);
  if (const unsigned Tail = Bytes - Slot * (Slots - 1); Tail < Slot)
    Last = compose(NdOp::SUBBYTES, Tail, Last,
                   MedVar::makeConst(Little ? 0 : Slot - Tail, 4));
  Read.Opcode = NdOp::CONCAT;
  Read.Inputs[0] = Little ? Last : Prior;
  Read.Inputs[1] = Little ? Prior : Last;
  Read.NumInputs = 2;
}

} // namespace med_calling_conv_detail

namespace {

/// True when some byte of \p RegOff's incoming value reaches a use other than
/// the byte moves (COPY, SUBBYTES, CONCAT, ZEXT, PHI) that carry it.  A byte
/// or word write keeps the rest of an x86 register, and the lifter rebuilds
/// the full register from its old value; when the rebuilt register only
/// feeds an extraction of the new low bytes, no incoming byte is used and the
/// register is not a parameter.
bool incomingBytesReachUse(const MedFunc &Func, uint64_t RegOff,
                           const TargetRegInfo &TRI) {
  using med_calling_conv_detail::ValueKey;
  using med_calling_conv_detail::valueKey;
  const bool Windowed = isSPARC(TRI.TheArch);
  bool Used = false;
  llvm::DenseMap<ValueKey, uint64_t> Masks; // byte masks, bit I = byte I
  llvm::SmallVector<ValueKey, 16> Work;
  auto Add = [&](const MedVar &V, uint64_t Mask) {
    if (V.isConst() || V.Size == 0)
      return;
    if (V.Size < 8)
      Mask &= (uint64_t{1} << V.Size) - 1;
    if (!Mask)
      return;
    // RESTORE writes the caller's outgoing registers. A value carried to
    // a result register (even by a plain mov) may be the return, before
    // return recovery publishes it as an explicit operand.
    if (Windowed && V.Kind == MedVar::Reg && V.SSAVer > 0 &&
        TRI.isReturnReg(V.RegOff))
      Used = true;
    uint64_t &Known = Masks[valueKey(V)];
    if ((Mask & ~Known) == 0)
      return;
    Known |= Mask;
    Work.push_back(valueKey(V));
  };
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
        Op.NumInputs >= 1 && Op.Inputs[0].Id == Op.Output.Id) {
      Add(Op.Output, ~uint64_t{0});
      if (isRenamedEntryLiveInCopy(Op, RegOff))
        Add(Op.Inputs[0], ~uint64_t{0});
    }
  }
  if (Work.empty())
    return true; // no identifiable live-in: keep it
  // A call whose register arguments are not explicit inputs (an unsummarized
  // or indirect callee, a tail call) may read the register implicitly.
  // On windowed targets setup-based argument recovery runs later.
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          (Windowed || Op.CalleeRegisterArgs < 0))
        return true;
  // An incoming value with no reads at all is kept: an explicit entry
  // self-copy declares a live-in, and a later rewrite (a wide call return)
  // can carry the value without a MedIR read.  Only a value whose reads are
  // all byte rebuilds is dropped.
  {
    bool AnyRead = false;
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args) {
          (void)Pred;
          AnyRead |= !Arg.isConst() && Masks.count(valueKey(Arg));
        }
      for (const MedOp &Op : Block.Ops) {
        const bool IsSeed =
            &Block == &Func.Blocks.front() && Op.Opcode == NdOp::COPY &&
            Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
            Op.NumInputs >= 1 && Op.Inputs[0].Id == Op.Output.Id;
        if (IsSeed)
          continue;
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          AnyRead |=
              !Op.Inputs[I].isConst() && Masks.count(valueKey(Op.Inputs[I]));
      }
    }
    if (!AnyRead)
      return true;
  }
  auto MaskOf = [&](const MedVar &V) -> uint64_t {
    if (V.isConst())
      return 0;
    auto It = Masks.find(valueKey(V));
    return It == Masks.end() ? 0 : It->second;
  };
  auto Visit = [&](const MedOp &Op) {
    uint64_t Any = 0;
    for (uint8_t I = 0; I < Op.NumInputs; ++I)
      Any |= MaskOf(Op.Inputs[I]);
    if (!Any)
      return;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      if (Op.NumInputs == 1 && Op.Output.Kind != MedVar::Const &&
          Op.Output.Size) {
        Add(Op.Output, MaskOf(Op.Inputs[0]));
        return;
      }
      break;
    case NdOp::SUBBYTES:
      if (Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
          Op.Inputs[1].ConstVal < 8 && MaskOf(Op.Inputs[1]) == 0) {
        Add(Op.Output, MaskOf(Op.Inputs[0]) >> Op.Inputs[1].ConstVal);
        return;
      }
      break;
    case NdOp::CONCAT:
      if (Op.NumInputs == 2 && Op.Inputs[1].Size < 8) {
        Add(Op.Output,
            MaskOf(Op.Inputs[1]) | (MaskOf(Op.Inputs[0]) << Op.Inputs[1].Size));
        return;
      }
      break;
    default:
      break;
    }
    Used = true;
  };
  for (unsigned Round = 0; !Used && !Work.empty(); ++Round) {
    Work.clear();
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis) {
        uint64_t Mask = 0;
        for (const auto &[Pred, Arg] : Phi.Args) {
          (void)Pred;
          Mask |= MaskOf(Arg);
        }
        Add(Phi.Output, Mask);
      }
      for (const MedOp &Op : Block.Ops) {
        Visit(Op);
        if (Used)
          return true;
      }
    }
    if (Round > ::neverd::limits::ir::kMaxCallingConventionUseRounds)
      return true; // did not settle: keep the parameter
  }
  return Used;
}

/// Find the set of self-copy parameter registers in the entry block.
/// In the LowIR->MedIR translation, self-copies (COPY reg, reg) at the
/// entry denote live-in registers from the caller.
/// The argument registers after the first, and the indirect result register,
/// that \p Func, an AArch64 routine, saves into the context its first argument
/// points at, among the registers it saves there whole and in order through
/// X15, with no other use of their incoming values: a capture of its caller's
/// registers (`__unw_getcontext`, `stp x0, x1, [x0]; stp x2, x3, [x0, #16];
/// ...`), which reads no argument but the context.  A function storing its
/// arguments into a record stores no X8 there.
std::vector<uint64_t> capturedContextRegisters(const MedFunc &Func) {
  constexpr unsigned LastPassed = 8, CapturedThrough = 15;
  if (Func.Blocks.empty())
    return {};
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  const MedBlock &Entry = Func.Blocks.front();
  // The register whose incoming value a variable holds: its first version,
  // or an entry copy of it.
  std::map<Key, unsigned> Copies;
  for (const MedOp &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    for (unsigned N = 0; N <= CapturedThrough; ++N)
      if (isEntryLiveInCopy(Op, a64reg::X0 + 8 * N) && Op.Output.Size == 8)
        Copies[KeyOf(Op.Output)] = N;
  }
  const auto IncomingOf = [&](const MedVar &V) -> std::optional<unsigned> {
    if (V.Kind != MedVar::Reg || V.Size != 8)
      return std::nullopt;
    if (const auto It = Copies.find(KeyOf(V)); It != Copies.end())
      return It->second;
    if (V.SSAVer == 0 && V.RegOff % 8 == 0 &&
        V.RegOff <= a64reg::X0 + 8 * CapturedThrough)
      return static_cast<unsigned>(V.RegOff / 8);
    return std::nullopt;
  };
  // Addresses the incoming context pointer plus a constant forms.
  std::map<Key, int64_t> ContextOffsets;
  const auto ContextOffset = [&](const MedVar &V) -> std::optional<int64_t> {
    if (IncomingOf(V) == 0u)
      return 0;
    if (const auto It = ContextOffsets.find(KeyOf(V));
        It != ContextOffsets.end())
      return It->second;
    return std::nullopt;
  };
  std::map<unsigned, std::pair<const MedOp *, int64_t>> Saved;
  for (const MedOp &Op : Entry.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Output.Size == 8 &&
        !Op.Output.isConst())
      if (const auto Offset = ContextOffset(Op.Inputs[0]))
        ContextOffsets[KeyOf(Op.Output)] = *Offset;
    if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst() && Op.Output.Size == 8)
      if (const auto Offset = ContextOffset(Op.Inputs[0]))
        ContextOffsets[KeyOf(Op.Output)] =
            *Offset + static_cast<int64_t>(Op.Inputs[1].ConstVal);
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2)
      if (const auto Offset = ContextOffset(Op.Inputs[0]))
        if (const auto N = IncomingOf(Op.Inputs[1]);
            N && *N && !Saved.count(*N))
          Saved[*N] = {&Op, *Offset};
  }
  if (Saved.size() != CapturedThrough)
    return {};
  const int64_t Base = Saved.at(1).second - 8;
  for (const auto &[N, Store] : Saved)
    if (Store.second != Base + 8 * static_cast<int64_t>(N))
      return {};
  // The argument registers' incoming values go nowhere else.
  const auto Captured = [&](const MedVar &V) {
    const auto N = IncomingOf(V);
    return N && *N && *N <= LastPassed;
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Incoming] : Phi.Args)
        if (Captured(Incoming))
          return {};
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Captured(Op.Inputs[I]) &&
            !isEntryLiveInCopy(Op, Op.Inputs[I].RegOff) &&
            !(I == 1 && Saved.at(*IncomingOf(Op.Inputs[I])).first == &Op))
          return {};
  }
  std::vector<uint64_t> Registers;
  for (unsigned N = 1; N <= LastPassed; ++N)
    Registers.push_back(a64reg::X0 + 8 * N);
  return Registers;
}

std::set<uint64_t> findLiveInParamRegs(const MedBlock &Entry,
                                       llvm::ArrayRef<uint64_t> ParamRegs) {
  std::set<uint64_t> Used;
  for (const auto &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.Output.Kind != MedVar::Reg)
      continue;
    if (Op.NumInputs < 1 || Op.Inputs[0].Id != Op.Output.Id)
      continue;
    for (uint64_t PR : ParamRegs) {
      if (Op.Output.RegOff == PR) {
        Used.insert(PR);
        break;
      }
    }
  }
  return Used;
}

//===----------------------------------------------------------------------===//
// Architecture-generic register-passed parameter detection
//===----------------------------------------------------------------------===//

/// A phi input SSA left at -1 because this edge never defined \p Register.
/// On AArch64 that register is X0, which is both the return register and the
/// first argument, so the value the edge returns is the incoming argument
/// even when the body has no other read of it.
static bool phiHoldsUnwrittenRegister(const MedFunc &Func, uint64_t Register) {
  for (const MedBlock &Block : Func.Blocks)
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        if (Arg.Kind == MedVar::Reg && Arg.SSAVer < 0 && Arg.RegOff == Register)
          return true;
      }
  return false;
}

/// A tracepoint can leave an unwritten X0 input on a join even though the
/// common continuation replaces X0 before its first use.  Visit only paths
/// still carrying the incoming value. A call's synthetic result is not a
/// write: a known void(void) helper can preserve the register, and any
/// other callee might take it as an implicit argument.
static bool overwritesIncomingX0(const MedFunc &Func, const TargetRegInfo &TRI,
                                 const AArch64LinuxKernelMetadata &Kernel) {
  if (!Func.CompleteLiftCoverage || Func.SkippedSSA)
    return false;
  const auto IsX0 = [](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == a64reg::X0;
  };
  llvm::SmallBitVector Seen(Func.Blocks.size());
  llvm::SmallVector<int, 8> Pending{0};
  Seen.set(0);
  bool FoundWrite = false;
  while (!Pending.empty()) {
    const MedBlock &Block = Func.Blocks[Pending.pop_back_val()];
    if (!Block.ExceptionalSuccs.empty() || Block.isRuntimeEntry())
      return false;
    bool Written = false;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::INDIR_BR ||
          Op.Opcode == NdOp::INDIR_CALL || Op.IsTailCall)
        return false;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (IsX0(Op.Inputs[I]))
          return false;
      if (Op.Opcode == NdOp::CALL) {
        if (Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
            Op.PreservesCallerSaved ||
            (Op.SourceCallHint &&
             !Op.SourceCallHint->Signature.Parameters.empty()))
          return false;
        const auto It = Kernel.RoutineABIs.find(Op.Inputs[0].ConstVal);
        if (It == Kernel.RoutineABIs.end() ||
            It->second != AArch64LinuxRoutineABI::VoidFunction)
          return false;
        continue;
      }
      // The ZEXT after a W0 write reads the new word, not incoming X0.
      if (!Op.Dead && IsX0(Op.Output) &&
          (Op.Output.Size == TRI.FullRegWidth ||
           TRI.writeZeroExtends(Op.Output.RegOff, Op.Output.Size))) {
        Written = true;
        break;
      }
    }
    if (Written) {
      FoundWrite = true;
      continue;
    }
    if (Block.Succs.empty())
      return false;
    for (int Succ : Block.Succs) {
      if (Succ < 0 || static_cast<size_t>(Succ) >= Func.Blocks.size() ||
          Func.Blocks[Succ].Id != Succ)
        return false;
      if (!Seen.test(Succ)) {
        Seen.set(Succ);
        Pending.push_back(Succ);
      }
    }
  }
  return FoundWrite;
}

/// Whether \p Reads lists a read of \p Register.  The table has a row for
/// each register a summary tracks; one past them, as arm64's X24 and up,
/// is listed by none.
static bool summaryReads(const GPRReadWidths &Reads, uint64_t Register) {
  const uint64_t Row = Register / 8;
  return Row < Reads.size() && Reads[Row];
}

/// \p FixedOperands: \p IntegerRegs are the operands a contract fixes, each
/// of which the function takes whether or not \p EntryReadSummary has a row
/// for its register (a Go write barrier's shared body takes arm64's X25).
void detectRegisterParams(
    MedFunc &Func, const TargetRegInfo &TRI, llvm::ArrayRef<uint64_t> ParamRegs,
    llvm::ArrayRef<uint64_t> IntegerRegs, std::set<uint64_t> UsedParamRegs,
    Arch TargetArch, const CallArgumentConvention *Convention,
    const GPRReadWidths *EntryReadSummary, bool GoRegisterArguments,
    std::optional<size_t> ProtoArgs, bool FixedOperands, bool KernelRegparm,
    const AArch64LinuxKernelMetadata *Kernel) {
  // A routine with a platform prototype (a documented WDK routine) takes
  // exactly its declared parameters, however its body forwards registers to
  // other calls.
  if (!ProtoArgs && Convention && Convention->PrototypeArgCount)
    ProtoArgs = Convention->PrototypeArgCount(Func.Name);
  const bool FromIncomingReads =
      Convention && Convention->ParametersFromIncomingReads;
  // Every caller passes the register arguments this function's call-graph
  // summary says it reads (LowToMed), so its own parameter list follows the
  // same summary: a recursive call then matches the definition.  The summary
  // covers the integer registers only.  A summary the convention says lists
  // no parameters (a variadic prologue's vector count) is none the callers
  // use either.
  // A Go function's summary is its stack-growth path's spills, exact on
  // every target (goMorestackSpills).
  const bool FromSummary =
      !ProtoArgs && EntryReadSummary &&
      (FromIncomingReads || GoRegisterArguments) &&
      !summaryListsNoParameters(*Convention, *EntryReadSummary,
                                GoRegisterArguments);
  if (ProtoArgs) {
    UsedParamRegs.clear();
    for (size_t I = 0; I < ParamRegs.size() && I < *ProtoArgs; ++I)
      UsedParamRegs.insert(ParamRegs[I]);
  } else if (FromSummary) {
    UsedParamRegs.clear();
    for (size_t I = 0; I < ParamRegs.size() && I < IntegerRegs.size(); ++I)
      if (FixedOperands || summaryReads(*EntryReadSummary, ParamRegs[I]))
        UsedParamRegs.insert(ParamRegs[I]);
    // A positional convention's slot may carry a floating argument in its
    // vector register instead.
    if (Convention->VectorArgumentsFromCalleeSummary &&
        Convention->PositionalArgumentSlots)
      for (size_t I = 0; I < IntegerRegs.size() && I < TRI.FPParamRegs.size() &&
                         I < kX64VectorArgumentFamilies;
           ++I)
        if ((*EntryReadSummary)[kX64VectorFamilyBase + I])
          UsedParamRegs.insert(TRI.FPParamRegs[I]);
  } else if (FromIncomingReads ||
             (isSPARC(TargetArch) && !Func.SkippedSSA &&
              !Func.ExactRegisterParameters && !Func.SourceTypeHint &&
              !Func.IsVariadic && !FixedOperands)) {
    // Calls to summarized callees publish their register arguments as
    // inputs here, so a register only passed on is still a read; a live-in
    // whose incoming bytes reach no use is not a parameter. SAVE copies
    // all outgoing registers to the next window, not six arguments.
    for (auto It = UsedParamRegs.begin(); It != UsedParamRegs.end();)
      It = incomingBytesReachUse(Func, *It, TRI) ? std::next(It)
                                                 : UsedParamRegs.erase(It);
  }
  // AArch64 returns X0, which is also argument 0. An edge that never writes
  // it still holds the value the function was entered with. That edge is a
  // parameter even when no other instruction reads X0, so the argument list
  // is not left empty and the return has nothing to name.
  uint64_t IncomingReturnReg = 0;
  // Exact parameters (a Go function's spills) name every argument already.
  const bool IncomingReturn =
      !ProtoArgs && TargetArch == Arch::AArch64 &&
      !(FromSummary && GoRegisterArguments) && !ParamRegs.empty() &&
      phiHoldsUnwrittenRegister(Func, ParamRegs[0]) &&
      !(Kernel && UsedParamRegs.empty() && ParamRegs[0] == a64reg::X0 &&
        overwritesIncomingX0(Func, TRI, *Kernel));
  if (IncomingReturn) {
    IncomingReturnReg = ParamRegs[0];
    UsedParamRegs.insert(IncomingReturnReg);
  }
  // No parameter register is live-in: the function takes no register arguments
  // (a leaf with stack-only or no arguments).  Returning keeps Func.Params
  // empty so the cdecl/stack detector numbers arguments from arg0 rather than
  // past a spurious placeholder for the first parameter register.
  if (UsedParamRegs.empty())
    return;

  // A positional convention passes each argument in its slot's integer or
  // vector register: the slot's parameter is the register the body reads,
  // the integer one where it reads both (a variadic prologue spills both).
  std::vector<uint64_t> SlotRegs;
  if (Convention && Convention->PositionalArgumentSlots) {
    for (size_t I = 0; I < IntegerRegs.size(); ++I)
      SlotRegs.push_back(I < TRI.FPParamRegs.size() &&
                                 UsedParamRegs.count(TRI.FPParamRegs[I]) &&
                                 !UsedParamRegs.count(IntegerRegs[I])
                             ? TRI.FPParamRegs[I]
                             : IntegerRegs[I]);
    ParamRegs = SlotRegs;
  }

  // Find the highest-index used parameter register so we can insert
  // placeholder params for gaps (e.g., if RDI and RDX are used but RSI
  // is not, we need a dummy RSI param to keep the ABI register mapping
  // correct after recompilation).
  size_t LastUsedIdx = 0;
  for (size_t I = 0; I < ParamRegs.size(); ++I)
    if (UsedParamRegs.count(ParamRegs[I]))
      LastUsedIdx = I;

  // A regparm convention (i386: ECX then EDX) fills its registers with no
  // gaps, so the used register arguments must be consecutive from arg0.  A
  // parameter register that is "live-in" only because a partial sub-register
  // write merges its old bits (e.g. `sete %dl` keeps EDX[31:8]) is not a real
  // argument; requiring an unbroken run from arg0 rejects that false positive
  // — an unused ECX proves a live EDX is not a regparm argument, so the
  // function is plain cdecl.
  if (Convention && Convention->RegisterArgumentsFillInOrder &&
      !KernelRegparm) {
    size_t Consec = 0;
    while (Consec < ParamRegs.size() &&
           UsedParamRegs.count(ParamRegs[Consec]) &&
           !med_calling_conv_detail::liveInOnlyFeedsScratch(Func,
                                                            ParamRegs[Consec]))
      ++Consec;
    if (Consec == 0)
      return;
    LastUsedIdx = Consec - 1;
  }

  // Every register reads the function's value flow, which recording the
  // parameters leaves as it is.
  med_calling_conv_detail::FirstUseSizes FirstUses(Func, TRI);
  for (size_t Idx = 0; Idx < ParamRegs.size() && Idx <= LastUsedIdx; ++Idx) {
    uint64_t PR = ParamRegs[Idx];
    if (!UsedParamRegs.count(PR)) {
      // Insert a placeholder parameter to maintain correct ABI positioning.
      MedVar Placeholder;
      Placeholder.Kind = MedVar::Param;
      Placeholder.Id = -1;
      Placeholder.Size = TRI.FullRegWidth;
      Placeholder.RegOff = PR;
      Placeholder.TheArch = TargetArch;
      Func.Params.push_back(Placeholder);
      continue;
    }

    uint16_t FirstUse = FirstUses.of(PR);
    uint16_t BestSize = FirstUse > 0 ? FirstUse : TRI.FullRegWidth;
    if (Convention && Convention->IntegerParametersUseFullRegisters)
      BestSize = std::max(BestSize, TRI.FullRegWidth);

    const MedVar *Marker = nullptr;
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (!isEntryLiveInCopy(Op, PR))
        continue;
      if (!Marker || Op.Output.Size == BestSize)
        Marker = &Op.Output;
      if (Op.Output.Size == BestSize)
        break;
    }
    if (!Marker) {
      // A declared parameter the body never reads still holds its position.
      // The unwritten X0 edge has no entry copy either: the return is the
      // only use, and that use is the phi input recorded above.
      if (ProtoArgs || FromSummary ||
          (IncomingReturn && PR == IncomingReturnReg)) {
        MedVar Placeholder;
        Placeholder.Kind = MedVar::Param;
        Placeholder.Id = -1;
        Placeholder.Size = TRI.FullRegWidth;
        Placeholder.RegOff = PR;
        Placeholder.TheArch = TargetArch;
        Func.Params.push_back(Placeholder);
      }
      continue;
    }

    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = Marker->Id;
    Param.Size = BestSize;
    Param.RegOff = PR;
    Param.TheArch = TargetArch;
    Func.Params.push_back(Param);
  }
}

// A Win64 summary can leave an integer gap in a declared scalar position,
// including when a downstream call lists both banks. A real vector found
// after the positional prefix belongs in that gap. An untouched scalar
// forwarded by the wrapper needs only its declared register and width.
void restorePositionalScalars(MedFunc &Func, const FloatingCallArguments &Args,
                              llvm::ArrayRef<uint64_t> Integers,
                              llvm::ArrayRef<uint64_t> Vectors,
                              const std::set<uint64_t> &Used, size_t Prefix) {
  if (Args.FixedCount || !Args.ParameterElements.empty())
    return;
  const size_t Count =
      std::min({Args.Scalars.size(), Prefix, Integers.size(), Vectors.size()});
  for (size_t I = 0; I < Count; ++I) {
    const auto &S = Args.Scalars[I];
    auto &P = Func.Params[I];
    if (!S.Floating || S.Kind != SourceABICarrierKind::FloatingRegister ||
        S.Register != Vectors[I] ||
        (S.Bytes != sizeof(float) && S.Bytes != sizeof(double)) ||
        P.Kind != MedVar::Param || P.Id != -1 ||
        (P.RegOff != Integers[I] && P.RegOff != Vectors[I]) ||
        Used.count(Integers[I]))
      continue;
    const auto Live =
        std::find_if(Func.Params.begin() + Prefix, Func.Params.end(),
                     [&](const MedVar &V) { return V.RegOff == S.Register; });
    if (Live != Func.Params.end()) {
      const auto Width = Func.FPParamScalarBytes.find(S.Register);
      if (Live->Id < 0 || Width == Func.FPParamScalarBytes.end() ||
          Width->second != S.Bytes)
        continue;
      P = *Live;
      Func.Params.erase(Live);
      continue;
    }
    if (Used.count(Vectors[I]))
      continue;
    P.RegOff = S.Register;
    P.Size = S.Bytes;
    Func.FPParamScalarBytes[P.RegOff] = P.Size;
  }
}

//===----------------------------------------------------------------------===//
// Common: stack locals and frame size computation
//===----------------------------------------------------------------------===//

void collectStackLocals(
    MedFunc &Func, const std::vector<LowToMedConverter::StackSlot> &Slots) {
  for (const auto &Slot : Slots) {
    MedVar Local;
    Local.Kind = MedVar::Stack;
    Local.Id = Slot.VarId;
    Local.Size = Slot.Size;
    Local.StackOff = Slot.Offset;
    Func.Locals.push_back(Local);
  }
}

void computeFrameBounds(MedFunc &Func,
                        const std::vector<LowToMedConverter::StackSlot> &Slots,
                        int64_t FrameBound, Arch Architecture,
                        BinaryFormat Format) {
  Func.FrameSize = 0;
  Func.FrameHeadroom = 0;
  const uint64_t MaxFrame = static_cast<uint64_t>(FrameBound);
  const auto Reserve = [&](int64_t Offset, uint16_t Bytes) {
    if (Offset >= 0) {
      uint64_t Start = static_cast<uint64_t>(Offset);
      if (Start > MaxFrame || Bytes > MaxFrame - Start) {
        syncWarning()
            << "low_to_med: ignoring bogus incoming stack slot offset="
            << Offset << " size=" << Bytes
            << " (would exceed frame headroom limit)\n";
        return;
      }
      uint64_t Extent = Start + Bytes;
      Func.FrameHeadroom =
          std::max(Func.FrameHeadroom, static_cast<int64_t>(Extent));
      return;
    }

    // A slot describes the half-open interval [offset, offset + size).  Its
    // negative and positive portions reserve storage independently; adding
    // size to abs(offset) over-allocates ordinary spills and misses a slot
    // that straddles the synthetic entry SP.
    uint64_t Distance = static_cast<uint64_t>(-(Offset + 1)) + 1;
    uint64_t UpperExtent = Bytes > Distance ? Bytes - Distance : 0;
    if (Distance > MaxFrame || UpperExtent > MaxFrame) {
      syncWarning() << "low_to_med: ignoring bogus stack slot offset=" << Offset
                    << " size=" << Bytes
                    << " (would exceed frame bounds limit)\n";
      return;
    }
    Func.FrameSize = std::max(Func.FrameSize, static_cast<int64_t>(Distance));
    Func.FrameHeadroom =
        std::max(Func.FrameHeadroom, static_cast<int64_t>(UpperExtent));
  };
  for (const auto &Slot : Slots)
    Reserve(Slot.Offset, Slot.Size);

  // A personality can enter a handler without an ordinary predecessor.
  // SSA gives these roots their checked coordinates (including restored
  // SP). Reserve the actual accesses, not the preceding block's exit SP.
  // A callback's private stack has no parent coordinate and adds nothing.
  if (Func.ExceptionMetadata && llvm::any_of(Func.Blocks, [&](const auto &B) {
        return !B.ExceptionalPreds.empty() ||
               (B.Preds.empty() && !B.isFunctionEntry(Func.Entry));
      })) {
    EntryStackOffsetProof Proof(Func, Architecture, Format, Func.EntryKind);
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Dead || Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          continue;
        const bool Store = Op.Opcode == NdOp::STORE && Op.NumInputs == 2;
        if (!Store && (Op.Opcode != NdOp::LOAD || Op.NumInputs != 1))
          continue;
        if (auto At = Proof.offset(Op.Inputs[0]))
          Reserve(*At, Store ? Op.Inputs[1].Size : Op.Output.Size);
      }
  }

  if (Func.FrameSize > FrameBound) {
    syncWarning() << "low_to_med: clamping oversized FrameSize "
                  << Func.FrameSize << " to " << FrameBound << "\n";
    Func.FrameSize = FrameBound;
  }
}

//===----------------------------------------------------------------------===//
// Register-ABI stack-passed parameter detection (x86-64 SysV, AArch64/ARM
// AAPCS)
//===----------------------------------------------------------------------===//

// Recover arguments passed on the stack (those beyond the parameter registers)
// for the register-based ABIs.  i386 CDECL — where *every* argument is on the
// stack — is handled separately by detectCdeclStackParams.  An incoming stack
// argument is read from [entry_sp + k]; recover those loads as parameters
// appended after the register parameters and rewrite each load to read its
// parameter, so a callee with more than 8/6/4 arguments gains the full arity
// instead of dereferencing uninitialised stack.
//
// \p MaxStackOff (0 = unbounded) restricts recovery to incoming stack offsets
// strictly below it.  A Darwin AArch64 variadic function with more than 8 named
// integer arguments uses this to recover only the NAMED stack prefix
// (offsets [0, overflow_base)); the trailing variadic arguments live at and
// above the overflow base and are read through the va_arg walk (not direct
// [entry_sp+k] loads), so they must not be mistaken for fixed stack parameters.
} // namespace

namespace {
/// Whether \p Func loads a word of its caller's frame, \p Base bytes or more
/// past its entry stack pointer: an incoming stack argument.
bool loadsIncomingStackWord(const MedFunc &Func, Arch A, BinaryFormat F,
                            int64_t Base) {
  MedEntryStackOffsets EntryOffsets(Func, A, F);
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs)
        if (const std::optional<int64_t> Offset =
                EntryOffsets.query(Op.Inputs[0]);
            Offset && *Offset >= Base)
          return true;
  return false;
}
} // namespace

namespace med_calling_conv_detail {
void detectStackParams(MedFunc &Func, Arch TargetArch, BinaryFormat Fmt,
                       int64_t MaxStackOff, const BinaryImage *Image,
                       const SourceFunctionTypeHint *RecordABI,
                       bool InterruptFrame, const X86LinuxCalls *LinuxCalls,
                       unsigned BoundStackWords,
                       const X64HandlerArguments *Handlers) {
  // Stack parameters that follow the used registers (i386) are recovered by
  // detectCdeclStackParams instead.
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, Fmt);
  if ((Convention && Convention->StackArgumentsFollowUsedRegisters) ||
      Func.Blocks.empty())
    return;
  const auto &TRI = getTargetRegInfo(TargetArch);
  const uint64_t SpOff = TRI.StackPointer;
  // A Go stack-ABI function's arguments are all on the stack, and one that
  // takes Go's registers takes the rest where that ABI puts them
  // (goRegisterArgumentLayout).
  const std::optional<IntegerArgumentLayout> GoRegisters =
      goRegisterArgumentLayout(TargetArch, Func.IntegerArgumentRegisters);
  auto Layout = Func.StackArgumentsOnly ? goStackArgumentLayout(TargetArch)
                : GoRegisters           ? *GoRegisters
                                        : TRI.integerArgumentLayout(Fmt);
  // A private Linux continuation may have a leading register before
  // the ABI arguments. Don't synthesize a second SysV prefix when it
  // also reads a stack slot. The physical stack base hasn't changed.
  if (LinuxCalls && TargetArch == Arch::X64 && !GoRegisters &&
      !Func.StackArgumentsOnly && !Func.IntegerArgumentRegisters.empty())
    Layout.Registers = Func.IntegerArgumentRegisters;
  // A declared MEMORY argument need not exhaust the integer registers.
  // Its first word follows the declared prefix, just as at the call site.
  const auto ParamRegs = BoundStackWords
                             ? Layout.Registers.take_front(Func.Params.size())
                             : Layout.Registers;
  const int MaxRegArgs = static_cast<int>(ParamRegs.size());
  const int Slot = Layout.SlotBytes;
  // The 68000 System V ABI starts directly at the first stack word
  // after the return PC. There is no register prefix to exhaust.
  if ((MaxRegArgs <= 0 && TargetArch != Arch::M68K &&
       !Func.StackArgumentsOnly && !BoundStackWords) ||
      Slot <= 0)
    return;
  // The bound is exact there, and an empty frame reads none (MaxStackOff
  // equals the base).
  if (Func.StackArgumentsOnly && MaxStackOff > 0 &&
      MaxStackOff <= Layout.EntryStackBase)
    return;

  // Entry coordinates include the hardware return address and, for Win64,
  // the four home slots. Home bytes are not additional incoming arguments.
  // Hardware exception delivery and a verified Xen jump push no CALL PC.
  int64_t Base = InterruptFrame ? 0 : Layout.EntryStackBase;
  // An AVR core with a 22-bit program counter pushes a three-byte return
  // address, a byte past the two the target's layout takes.
  if (!InterruptFrame && isAVR(TargetArch) && Image && Image->AVR)
    Base += int64_t(Image->AVR->returnAddressBytes()) - 2;
  if (BoundStackWords)
    MaxStackOff = Base + int64_t(BoundStackWords) * Slot;

  // Count the leading integer parameter registers already recovered. The
  // position of a stack word accounts for the preceding register slots,
  // but does not by itself prove that the function reads those registers.
  // A positional convention's slot can hold a floating argument in its vector
  // register instead. O32 numbers those registers by argument, not by slot.
  const bool Positional = Convention && Convention->PositionalArgumentSlots &&
                          !isMIPSO32(TargetArch) && !GoRegisters &&
                          !Func.StackArgumentsOnly;
  const auto HoldsSlot = [&](const MedVar &P, int I) {
    return P.RegOff == ParamRegs[I] ||
           (Positional && static_cast<size_t>(I) < TRI.FPParamRegs.size() &&
            P.RegOff == TRI.FPParamRegs[I]);
  };
  int Leading = 0;
  for (int I = 0; I < MaxRegArgs && I < static_cast<int>(Func.Params.size());
       ++I) {
    if (!HoldsSlot(Func.Params[I], I))
      break;
    ++Leading;
  }

  using ValueKey = med_calling_conv_detail::ValueKey;
  // Apple Clang aligns an incoming 128-bit argument with a pointer mask.
  // Capture these proofs before rewriting loads or moving operations.
  MedEntryStackOffsets EntryOffsets(Func, TargetArch, Fmt);
  llvm::DenseMap<ValueKey, int64_t> AlignedSlots;
  llvm::DenseMap<ValueKey, const MedOp *> UniqueDefs;
  llvm::DenseSet<ValueKey> AmbiguousDefs;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Output.isConst())
        continue;
      const ValueKey Key = med_calling_conv_detail::valueKey(Op.Output);
      if (TargetArch == Arch::AArch64 && Fmt == BinaryFormat::MachO &&
          Op.Opcode == NdOp::INT_AND)
        if (auto Offset = EntryOffsets.query(Op.Output))
          AlignedSlots.try_emplace(Key, *Offset);
      auto [It, Inserted] = UniqueDefs.try_emplace(Key, &Op);
      if (!Inserted && It->second != &Op)
        AmbiguousDefs.insert(Key);
    }

  auto findDef = [&](const MedVar &V) -> const MedOp * {
    const ValueKey Key = med_calling_conv_detail::valueKey(V);
    if (AmbiguousDefs.count(Key))
      return nullptr;
    auto It = UniqueDefs.find(Key);
    return It == UniqueDefs.end() ? nullptr : It->second;
  };
  llvm::DenseMap<ValueKey, const PhiNode *> UniquePhis;
  llvm::DenseSet<ValueKey> AmbiguousPhis;
  bool HasStackJoin = false;
  for (const auto &Block : Func.Blocks)
    for (const auto &Phi : Block.Phis) {
      HasStackJoin |=
          Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == SpOff;
      const ValueKey Key = med_calling_conv_detail::valueKey(Phi.Output);
      auto [It, Inserted] = UniquePhis.try_emplace(Key, &Phi);
      if (!Inserted && It->second != &Phi)
        AmbiguousPhis.insert(Key);
    }

  // Offset of \p V relative to the entry stack pointer (folding the COPY /
  // zext / subpiece / push-sub chain detectCc sees before copy propagation),
  // or nullopt when V is not entry-SP-derived.
  //
  // PHI webs share their inputs, as SEH handler roots joining the protected
  // range's SP with the normal path do, and a walk revisits them along every
  // path. Below a value no cycle was cut, its offset at one depth depends on
  // its definitions alone and is computed once; a cut only ever yields
  // nullopt, so the memo changes no result.
  llvm::DenseSet<ValueKey> ActiveTrace;
  llvm::DenseMap<std::pair<ValueKey, int>, std::optional<int64_t>> TraceMemo;
  unsigned CycleCuts = 0;
  // The offset of each join found in a cycle, asked for once, and the values a
  // frame address reaches: no other join has one.
  llvm::DenseMap<ValueKey, std::optional<int64_t>> CyclicJoins;
  std::optional<llvm::DenseSet<ValueKey>> FrameAddresses;
  const auto holdsFrameAddress = [&](const MedVar &Value) {
    const auto Holds = [&](const MedVar &V) {
      return (V.Kind == MedVar::Reg && V.RegOff == SpOff) ||
             FrameAddresses->contains(med_calling_conv_detail::valueKey(V));
    };
    if (FrameAddresses)
      return Holds(Value);
    FrameAddresses.emplace();
    for (bool Changed = true; Changed;) {
      Changed = false;
      const auto Reach = [&](const MedVar &V) {
        if (!V.isConst() && !Holds(V))
          Changed |=
              FrameAddresses->insert(med_calling_conv_detail::valueKey(V))
                  .second;
      };
      for (const MedBlock &Block : Func.Blocks) {
        for (const PhiNode &Phi : Block.Phis)
          if (llvm::any_of(Phi.Args,
                           [&](const auto &Arg) { return Holds(Arg.second); }))
            Reach(Phi.Output);
        for (const MedOp &Op : Block.Ops)
          if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ADD ||
              Op.Opcode == NdOp::INT_SUB)
            for (uint8_t K = 0; K < Op.NumInputs; ++K)
              if (Holds(Op.Inputs[K]))
                Reach(Op.Output);
      }
    }
    return Holds(Value);
  };
  std::function<std::optional<int64_t>(const MedVar &, int)> traceOff;
  auto traceDef = [&](const MedVar &V, const ValueKey &Key,
                      int Depth) -> std::optional<int64_t> {
    if (AmbiguousPhis.count(Key))
      return std::nullopt;
    if (auto It = UniquePhis.find(Key); It != UniquePhis.end()) {
      std::optional<int64_t> Merged;
      for (const auto &[Pred, Arg] : It->second->Args) {
        (void)Pred;
        auto Offset = traceOff(Arg, Depth + 1);
        if (!Offset || (Merged && *Merged != *Offset))
          return std::nullopt;
        Merged = Offset;
      }
      return Merged;
    }

    const MedOp *Def = findDef(V);
    if (!Def)
      return (V.Kind == MedVar::Reg && V.RegOff == SpOff)
                 ? std::optional<int64_t>(0)
                 : std::nullopt;
    switch (Def->Opcode) {
    case NdOp::INT_AND:
      if (auto It = AlignedSlots.find(Key); It != AlignedSlots.end())
        return It->second;
      return std::nullopt;
    case NdOp::COPY:
      if (Def->NumInputs >= 1) {
        const MedVar &In = Def->Inputs[0];
        if (In.Kind == MedVar::Reg && In.RegOff == SpOff && In.Id == V.Id &&
            In.SSAVer == V.SSAVer)
          return 0; // entry stack-pointer self-copy
        return traceOff(In, Depth + 1);
      }
      return std::nullopt;
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Def->NumInputs == 1 ? traceOff(Def->Inputs[0], Depth + 1)
                                 : std::nullopt;
    case NdOp::SUBBYTES:
      return Def->NumInputs >= 2 && Def->Inputs[1].Kind == MedVar::Const &&
                     Def->Inputs[1].ConstVal == 0
                 ? traceOff(Def->Inputs[0], Depth + 1)
                 : std::nullopt;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB: {
      if (Def->NumInputs != 2)
        return std::nullopt;
      // Follow the entry-stack proof's displacement rules. On a 32-bit
      // target ADD sp, -48 can carry 0xffffffd0, not a 4 GiB increment.
      const bool Subtract = Def->Opcode == NdOp::INT_SUB;
      const unsigned I = !Subtract && Def->Inputs[0].isConst() ? 1 : 0;
      const MedVar &Delta = Def->Inputs[1 - I];
      const auto Signed = safety::detail::signedStackConstant(Delta);
      if (!Signed || Delta.Size > Def->Output.Size ||
          (Delta.Size < Def->Output.Size && *Signed < 0))
        return std::nullopt;
      const auto From = traceOff(Def->Inputs[I], Depth + 1);
      if (!From)
        return std::nullopt;
      const auto Offset =
          safety::detail::checkedStackOffset(*From, *Signed, Subtract);
      if (Offset && TRI.PointerSize == 4 &&
          *Offset != static_cast<int32_t>(*Offset))
        return std::nullopt;
      return Offset;
    }
    default:
      return std::nullopt;
    }
  };
  traceOff = [&](const MedVar &V, int Depth) -> std::optional<int64_t> {
    if (Depth > ::neverd::limits::ir::
                    kMedCallingConvDetectStackParamsTraceOffDepthLimit)
      return std::nullopt;
    const ValueKey Key = med_calling_conv_detail::valueKey(V);
    if (ActiveTrace.count(Key)) {
      ++CycleCuts;
      return std::nullopt;
    }
    if (auto It = TraceMemo.find({Key, Depth}); It != TraceMemo.end())
      return It->second;
    ActiveTrace.insert(Key);
    struct PopActive {
      llvm::DenseSet<ValueKey> &Set;
      ValueKey Key;
      ~PopActive() { Set.erase(Key); }
    } Guard{ActiveTrace, Key};
    const unsigned CutsBefore = CycleCuts;
    auto Offset = traceDef(V, Key, Depth);
    // The active node may be a push *after* the SP join. Ask for the
    // join itself when unwinding a cycle. Solve interlocking SP updates
    // together; a path-local backedge assumption cannot prove those joins.
    // One is in every loop whose body an exception handler rejoins: the
    // handler starts with the frame's stack pointer, or its frame pointer.
    if (!Offset && CycleCuts != CutsBefore && V.Size == TRI.PointerSize &&
        UniquePhis.count(Key) && holdsFrameAddress(V)) {
      const auto [Join, New] = CyclicJoins.try_emplace(Key);
      if (New) {
        Join->second = EntryOffsets.queryCyclicSP(V);
        if (!Join->second && TargetArch == Arch::X64 &&
            Fmt == BinaryFormat::ELF && V.RegOff == SpOff && Image &&
            isLinuxKernelTypeImage(*Image))
          Join->second = EntryOffsets.query(V);
      }
      Offset = Join->second;
    }
    if (CycleCuts == CutsBefore || Offset)
      TraceMemo.try_emplace({Key, Depth}, Offset);
    return Offset;
  };

  // A direct hot-to-cold transfer does not push a new return PC. Only
  // consult the owner when a read actually needs that first word.
  // Keep physical offsets (including escaped homes) unchanged: the slot
  // extraction below handles byte lanes and wider continuation inputs.
  if (TargetArch == Arch::X64 && Fmt == BinaryFormat::ELF && Image &&
      Image->X86LinuxSites &&
      Image->X86LinuxSites->ColdParts.contains(Func.Entry) &&
      !Func.SourceTypeHint && !Func.SourceParametersBound &&
      !Func.StackArgumentsOnly && !GoRegisters && Base == Slot) {
    auto FirstWordRead = [&](const MedOp &Op) {
      const auto Read = med_calling_conv_detail::stackMemoryRead(Op);
      if (!Read || !Read->Bytes || Read->Bytes > unsigned(Slot))
        return false;
      auto Off = traceOff(Op.Inputs[Read->AddressInput], 0);
      return Off && *Off >= 0 && *Off <= Slot - int64_t(Read->Bytes);
    };
    if (llvm::any_of(Func.Blocks,
                     [&](const MedBlock &Block) {
                       return llvm::any_of(Block.Ops, FirstWordRead);
                     }) &&
        x86LinuxColdFrame(*Image, Func, LinuxCalls).value_or(0) >= Slot)
      Base = 0;
  }

  // Offset of a stack read relative to the entry stack pointer, bounded to the
  // incoming-argument window.  Unlike a slot-aligned check it keeps sub-slot
  // byte offsets: a read at a non-slot offset is a field of a by-value
  // aggregate that spans several argument slots, or the high half of a wide
  // scalar argument, recovered below as a SUBBYTES of the slot it falls in.
  auto rawStackOff = [&](const MedVar &AddrVar) -> std::optional<int64_t> {
    if (AddrVar.Kind != MedVar::Temp && AddrVar.Kind != MedVar::Reg)
      return std::nullopt;
    auto Off = traceOff(AddrVar, 0);
    // Base and the physical slot offsets include any register bias. Apply
    // the argument window to bytes above the stack top, not the raw SP.
    if (!Off || *Off < Base ||
        *Off >
            stackPointerBias(TargetArch) + limits::ir::kMaxIncomingStackOffset)
      return std::nullopt;
    if (MaxStackOff > 0 && *Off >= MaxStackOff)
      return std::nullopt; // beyond the named prefix (variadic overflow area)
    return *Off;
  };
  // The slot-aligned base at or below \p Off and the byte offset of \p Off
  // within that slot.
  auto slotOf = [&](int64_t Off) -> std::pair<int64_t, int64_t> {
    int64_t SlotBase = Base + ((Off - Base) / Slot) * Slot;
    return {SlotBase, Off - SlotBase};
  };
  auto offToIdx = [&](int64_t Off) {
    return MaxRegArgs + static_cast<int>((Off - Base) / Slot);
  };

  // A push in a loop arm laid out after an epilogue can be deeper than
  // the linear slot scan observed. Reserve down to each proven store,
  // never to a call-relative slot or an assumed loop delta. This must
  // happen before rewriting the loads used by the offset analysis.
  const bool CheckPushes = HasStackJoin && TargetArch == Arch::X64 &&
                           Fmt == BinaryFormat::ELF && Image &&
                           isLinuxKernelTypeImage(*Image);
  std::set<int64_t> Offsets;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      if (CheckPushes && Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
          Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].RegOff == SpOff &&
          Op.Inputs[0].Size == Slot && Op.Inputs[1].Size == Slot) {
        if (auto Off = traceOff(Op.Inputs[0], 0);
            Off && *Off < -Func.FrameSize && *Off >= -limits::kMaxFrameSize)
          Func.FrameSize = -*Off;
        continue;
      }
      if (auto Read = med_calling_conv_detail::stackMemoryRead(Op))
        if (auto Off = rawStackOff(Op.Inputs[Read->AddressInput])) {
          auto [SlotBase, ByteOff] = slotOf(*Off);
          Offsets.insert(SlotBase);
          // Record the slot of the last byte even for an unaligned read, so
          // every physical home it needs has an incoming parameter below.
          const unsigned LoadSz = Read->Bytes;
          if (ByteOff + LoadSz > Slot)
            Offsets.insert(slotOf(*Off + LoadSz - 1).first);
        }
    }
  const size_t ReadSlots = Offsets.size();
  // A tail call at the entry stack pointer hands its callee this function's
  // incoming stack arguments: the slots of the positions the callee is known
  // to read (MedOp::CalleeStackArgs, counting the registers' too) are
  // parameters passed through, though the body never loads them, as in a
  // thunk `jmp [__imp___getmainargs]`.
  for (const auto &Blk : Func.Blocks)
    for (size_t I = 0; I + 1 < Blk.Ops.size(); ++I) {
      const MedOp &Call = Blk.Ops[I];
      if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
          Call.CalleeStackArgs <= 0 || Blk.Ops[I + 1].Opcode != NdOp::RETURN ||
          Blk.Ops[I + 1].Addr != Call.Addr)
        continue;
      // The stack pointer at the call: the block's last write before it, else
      // the entry block's incoming one.
      std::optional<int64_t> CallOff;
      bool Written = false;
      for (size_t J = I; J-- > 0 && !Written;)
        if (const MedVar &Out = Blk.Ops[J].Output;
            Out.Kind == MedVar::Reg && Out.RegOff == SpOff && Out.Size > 0) {
          CallOff = traceOff(Out, 0);
          Written = true;
        }
      if (!Written && Blk.Preds.empty())
        CallOff = 0;
      if (CallOff != 0)
        continue;
      for (int K = MaxRegArgs; K < Call.CalleeStackArgs; ++K)
        if (const int64_t Off = Base + (K - MaxRegArgs) * Slot;
            MaxStackOff <= 0 || Off < MaxStackOff)
          Offsets.insert(Off);
    }
  // The runtime enters the function's SEH filters and termination handlers and
  // its Microsoft C++ catch blocks and unwind actions with its frame, by which
  // they read its stack arguments and write them for the code that goes on.
  const bool HandlersGetFrame =
      Func.ExceptionMetadata &&
      coff_loader::callbacksReceiveFrame(*Func.ExceptionMetadata);
  std::set<int64_t> HandlerSlots;
  if (HandlersGetFrame && Handlers)
    for (const std::set<int64_t> *Words : {&Handlers->Read, &Handlers->Written})
      for (const int64_t Word : *Words)
        if (Word >= Base && (MaxStackOff <= 0 || Word < MaxStackOff))
          HandlerSlots.insert(slotOf(Word).first);
  Offsets.insert(HandlerSlots.begin(), HandlerSlots.end());
  if (!HandlerSlots.empty())
    Func.FrameHeadroom =
        std::max(Func.FrameHeadroom, *HandlerSlots.rbegin() + Slot);
  // The last declared word fixes the full extent even if only an
  // interior field of the record is read.
  if (BoundStackWords)
    Offsets.insert(MaxStackOff - Slot);
  if (Offsets.empty() && !RecordABI)
    return;

  // A stack-argument slot whose home is a mutable local — the function WRITES
  // it directly, or its ADDRESS ESCAPES (passed to a call / stored, so a callee
  // may write it through the escaped pointer) — keeps its loads as memory reads
  // rather than folding them to the incoming value (which would drop the
  // write). The home slot already holds the argument (the caller places it at
  // exactly [entry_sp + Base + k*Slot], which is what a memory load reads) and
  // the emitter re-seeds it at entry, so memory access is correct.
  std::set<int64_t> MutableSlots;
  // The cold entry receives a snapshot of the parent's saved guard.
  // Preserve the physical home so the exit can check that same word,
  // without reconstructing a displacement from a C parameter number.
  if (auto Guard = Func.InheritedGuard;
      Guard && !Guard->FramePointer && Offsets.contains(Guard->Offset))
    MutableSlots.insert(Guard->Offset);
  std::set<int64_t> PassedHomes;
  const bool CheckPassedHomes = LinuxCalls && TargetArch == Arch::X64 &&
                                !Func.IsVariadic && !BoundStackWords &&
                                !Func.StackArgumentsOnly && Base == Slot &&
                                ReadSlots == Offsets.size();
  if (LinuxCalls && Func.Entry == LinuxCalls->ExceptionSave &&
      BoundStackWords) {
    // The saved frame can escape to sync_regs. Seed even orig_ax, which
    // the save routine itself need not read before exposing the frame.
    for (unsigned I = 0; I < BoundStackWords; ++I) {
      Offsets.insert(Base + I * Slot);
      MutableSlots.insert(Base + I * Slot);
    }
  }
  if (InterruptFrame && HasStackJoin && LinuxCalls) {
    const auto It = LinuxCalls->ExceptionFrames.find(Func.Entry);
    if (It != LinuxCalls->ExceptionFrames.end() && It->second.Words == 5) {
      // INT3's two RSP values differ by the six-word gap. Reads through
      // the join cannot use one SP displacement. Materialize the original
      // hardware words too, so the no-gap path reads initialized storage.
      // A joined Xen shim pops RCX and R11 first.
      const int64_t First = It->second.Tail ? 2 * Slot : 0;
      for (unsigned I = 0; I < It->second.Words; ++I)
        MutableSlots.insert(First + I * Slot);
    }
  }
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      // SP and any stack-slot address thread through copies, extends and
      // address arithmetic to reach their real use; those propagation ops are
      // not escapes. On AArch64/ARM the first stack argument sits at [sp+0], so
      // the bare SP base flowing through the block-entry `COPY SP SP` (or an
      // address copy) would otherwise be mis-read as slot 0 escaping and
      // corrupt every read-only stack argument there.  A genuine escape (the
      // address used as a call argument, a stored value, or returned) is a
      // non-propagation op and is still caught here, where rawStackOff threads
      // back through the chain to the slot.  Kept in sync with the ops traceOff
      // walks through.
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::SUBBYTES:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        continue;
      default:
        break;
      }
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        // An alignment precondition inspects the address without exposing
        // it. Keep the check itself and recover immutable sub-slot loads
        // from the parameter in the guest's byte order.
        if (K == 1 && TargetArch == Arch::M68K &&
            isMemoryPreservingGuard(Op, TargetArch) &&
            Op.Inputs[0].ConstVal == uint64_t(Intrinsic::RequireAligned))
          continue;
        if (((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) && K == 0) ||
            (med_calling_conv_detail::stackMemoryRead(Op) &&
             K == med_calling_conv_detail::stackMemoryRead(Op)->AddressInput))
          continue;
        if (auto Off = rawStackOff(Op.Inputs[K])) {
          // PACIASP and AUTIASP consume the numerical value of entry SP,
          // not a pointer to the first stacked argument. This also applies
          // to the modifier of a register form. A pointer being signed
          // (input 1), a real store, or an escaping use still needs a home.
          if (K >= 2 && TargetArch == Arch::AArch64 &&
              aarch64PAuthMedShapeIsValid(Op))
            continue;
          const auto [Home, Byte] = slotOf(*Off);
          MutableSlots.insert(Home);
          if (CheckPassedHomes && !Byte && K && !Op.Dead &&
              (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
              Op.Inputs[K].Size == Slot && Offsets.contains(Home + Slot) &&
              EntryOffsets.query(Op.Inputs[K]) == Home)
            PassedHomes.insert(Home);
        }
      }
    }

  // A SysV MEMORY argument can reach a callee by its first word's
  // address. Keep the following independently read parameters in their
  // physical homes, without inferring a record type, crossing a gap or
  // adding parameters. Overlapping calls need only one pass.
  if (!PassedHomes.empty()) {
    std::optional<int64_t> Next;
    for (int64_t Off : Offsets)
      if (Off == Next || PassedHomes.contains(Off - Slot)) {
        MutableSlots.insert(Off);
        Next = Off + Slot;
      }
  }

  // Where a handler is out of sight, it may write any of them.
  if (HandlersGetFrame) {
    if (!Handlers)
      MutableSlots.insert(Offsets.begin(), Offsets.end());
    else
      for (const int64_t Word : Handlers->Written)
        if (HandlerSlots.count(slotOf(Word).first))
          MutableSlots.insert(slotOf(Word).first);
  }

  // An address into a stack-passed record can also reach the other words of
  // that same object. A byte walk need not form a separate entry-SP address
  // for its last word. Keep each declared stack piece in the shared frame,
  // including pieces read only through the escaped pointer.
  if (RecordABI && !MutableSlots.empty()) {
    for (const auto &Param : RecordABI->Parameters) {
      if (Param.Type->Kind != NdTypeKind::Struct ||
          !llvm::any_of(Param.Components, [&](const auto &Piece) {
            return Piece.Kind == SourceABICarrierKind::Stack &&
                   MutableSlots.contains(Piece.EntryStackOffset);
          }))
        continue;
      for (const auto &Piece : Param.Components)
        if (Piece.Kind == SourceABICarrierKind::Stack) {
          Offsets.insert(Piece.EntryStackOffset);
          MutableSlots.insert(Piece.EntryStackOffset);
        }
    }
  }
  if (Offsets.empty())
    return;

  // A stack argument was found, so the function takes more than the register
  // arguments.  The stack-argument indices must align with a full parameter-
  // register prefix on the caller, so ensure all MaxRegArgs leading register
  // slots are present.  Go assigns an argument the stack past its registers
  // or where those left cannot take it whole, whatever the arguments around
  // it take: there a stack argument implies no register one.
  if (Leading != MaxRegArgs && !GoRegisters) {
    bool HasRegParam = false;
    for (const auto &P : Func.Params)
      if (P.RegOff != kNoParamReg && Layout.registerIndex(P.RegOff) >= 0) {
        HasRegParam = true;
        break;
      }
    // A pure forwarder can pass registers through without reading them.
    // Keep its real parameters. Otherwise pad after the recovered integer
    // prefix, before any FP parameters. This also covers a leaf that reads
    // just a stack word and a MEMORY-class aggregate passed on the stack
    // while some integer registers are still free.
    const bool MayForward = !HasRegParam && containsCall(Func);
    for (int I = Leading, At = Leading; I < MaxRegArgs; ++I, ++At) {
      // A slot whose vector register brings the argument has its parameter.
      const auto Held =
          Positional
              ? std::find_if(Func.Params.begin() + At, Func.Params.end(),
                             [&](const MedVar &P) { return HoldsSlot(P, I); })
              : Func.Params.end();
      if (Held != Func.Params.end()) {
        std::rotate(Func.Params.begin() + At, Held, Held + 1);
        continue;
      }
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = MayForward ? I : -1;
      P.RegOff = ParamRegs[I];
      P.Size = TRI.FullRegWidth;
      P.TheArch = TargetArch;
      Func.Params.insert(Func.Params.begin() + At, P);
    }
  }

  const int StackParamBegin = static_cast<int>(Func.Params.size());
  int MaxIdx = MaxRegArgs - 1;
  for (int64_t Off : Offsets)
    MaxIdx = std::max(MaxIdx, offToIdx(Off));
  for (int I = MaxRegArgs; I <= MaxIdx; ++I) {
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = I;
    Param.Size = static_cast<uint16_t>(Slot);
    Param.RegOff = kNoParamReg;
    Param.TheArch = TargetArch;
    Func.Params.push_back(Param);
  }

  med_calling_conv_detail::preserveCallStackHomes(
      Func, TargetArch, Fmt, Image, Base, Slot, rawStackOff, MutableSlots);
  med_calling_conv_detail::preserveStackReadHomes(Func, Base, Slot, rawStackOff,
                                                  MutableSlots);

  // The home slot of each mutable stack argument is [frame_end + SlotBase].
  // Record it so the emitter seeds that headroom slot with the parameter at
  // entry; the memory loads/stores left below then read the argument and
  // observe later writes.  A handler reads the slot of one nothing writes too.
  HandlerSlots.insert(MutableSlots.begin(), MutableSlots.end());
  for (int64_t SlotBase : HandlerSlots) {
    int Idx = offToIdx(SlotBase);
    if (Idx >= MaxRegArgs && Idx <= MaxIdx)
      // Homes name positions in Params, whose register prefix includes FP
      // parameters. Stack value ids retain the integer ABI slot numbering.
      Func.MutableStackParamHomes.emplace_back(
          StackParamBegin + Idx - MaxRegArgs, SlotBase);
  }

  // The compositions to insert before an op, by its block and index.
  std::map<std::pair<size_t, size_t>, std::vector<MedOp>> Compositions;
  int NextValueId = med_calling_conv_detail::nextValueId(Func);
  for (size_t BI = 0; BI < Func.Blocks.size(); ++BI)
    for (size_t OI = 0; OI < Func.Blocks[BI].Ops.size(); ++OI) {
      MedOp &Op = Func.Blocks[BI].Ops[OI];
      if (Op.Opcode != NdOp::LOAD || Op.NumInputs < 1)
        continue;
      if (Op.MemoryOrdering != NdMemoryOrdering::None)
        continue;
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      auto Off = rawStackOff(Op.Inputs[0]);
      if (!Off)
        continue;
      auto [SlotBase, ByteOff] = slotOf(*Off);
      uint16_t ReadSz =
          Op.Output.Size > 0 ? Op.Output.Size : static_cast<uint16_t>(Slot);
      // A wide load can copy several scalar arguments, as an AArch64 LDR Q
      // forwarding two eight-byte slots. Rebuild all of its bytes from the
      // incoming parameters, including a partial final slot (x87 long double).
      const unsigned Spanned =
          ByteOff == 0 && ReadSz > Slot
              ? (ReadSz + static_cast<unsigned>(Slot) - 1) /
                    static_cast<unsigned>(Slot)
              : 1;
      // Mutable stack-argument home (written or address-escaped): keep the load
      // as a memory read so a later write through it is observed.
      bool Mutable = MutableSlots.count(SlotBase) != 0;
      for (unsigned K = 1; K < Spanned; ++K)
        Mutable |= MutableSlots.count(SlotBase + K * Slot) != 0;
      if (Mutable)
        continue;
      if (Spanned > 1) {
        MedVar First;
        First.Kind = MedVar::Param;
        First.Id = offToIdx(SlotBase);
        First.RegOff = kNoParamReg;
        First.TheArch = TargetArch;
        std::vector<MedOp> Prefix;
        med_calling_conv_detail::composeStackSlots(Op, First,
                                                   static_cast<unsigned>(Slot),
                                                   ReadSz, NextValueId, Prefix);
        Compositions[{BI, OI}] = std::move(Prefix);
        continue;
      }
      // An unaligned read crossing a slot end retains its physical homes.
      if (ByteOff + static_cast<int64_t>(ReadSz) > Slot)
        continue;
      // SUBBYTES counts from the least significant end of a value. A load
      // at the lowest address reads the high bytes of a big-endian slot.
      const int64_t LowByte =
          archLittleEndian(TargetArch) ? ByteOff : Slot - ReadSz - ByteOff;
      if (LowByte == 0) {
        MedVar Param;
        Param.Kind = MedVar::Param;
        Param.Id = offToIdx(SlotBase);
        Param.Size = ReadSz;
        Param.RegOff = kNoParamReg;
        Param.TheArch = TargetArch;
        Op.Opcode = NdOp::COPY;
        Op.Inputs[0] = Param;
        Op.NumInputs = 1;
      } else {
        // Sub-slot field of a by-value aggregate (or wide-scalar high half):
        // extract the lane from the full-width slot parameter.
        MedVar Param;
        Param.Kind = MedVar::Param;
        Param.Id = offToIdx(SlotBase);
        Param.Size = static_cast<uint16_t>(Slot);
        Param.RegOff = kNoParamReg;
        Param.TheArch = TargetArch;
        Op.Opcode = NdOp::SUBBYTES;
        Op.Inputs[0] = Param;
        Op.Inputs[1] = MedVar::makeConst(static_cast<uint64_t>(LowByte), 4);
        Op.NumInputs = 2;
      }
    }
  // Insert each composition before its load, latest first so earlier indices
  // stay valid.
  for (auto It = Compositions.rbegin(); It != Compositions.rend(); ++It) {
    auto &Ops = Func.Blocks[It->first.first].Ops;
    Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(It->first.second),
               It->second.begin(), It->second.end());
  }
  med_calling_conv_detail::recoverFPStackReads(
      Func, TargetArch, Base, Slot, MaxRegArgs, rawStackOff, MutableSlots);
}

} // namespace med_calling_conv_detail

namespace {
// A split continuation can enter with its parent's EBP, unlike an
// ordinary prologue which first copies ESP into EBP. A push of the old
// frame pointer does not prove an input. Require a load from below the
// *incoming* value; never identify that address with an entry ESP slot.
enum class FrameUse { None, Restore, Data };
FrameUse inheritedFrameUse(const MedFunc &Func) {
  if (Func.SkippedSSA || Func.Blocks.empty() || Func.StackArgumentsOnly ||
      Func.ExactRegisterParameters || Func.SourceParametersBound)
    return FrameUse::None;
  const MedBlock &Entry = Func.Blocks.front();
  if (!Entry.isFunctionEntry(Func.Entry) || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty())
    return FrameUse::None;
  const auto It = llvm::find_if(Entry.Ops, [](const MedOp &Op) {
    return isEntryLiveInCopy(Op, x86reg::RBP) && Op.Output.Size == 4;
  });
  if (It == Entry.Ops.end())
    return FrameUse::None;
  // The common case is an ordinary save, followed by a definition.
  // Only collect load addresses if the incoming value forms an address.
  if (llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
          return Op.Output.Kind == MedVar::Temp && Op.NumInputs &&
                 Op.Inputs[0] == It->Output;
        });
      }))
    return FrameUse::None;
  llvm::SmallVector<MedVar, 16> Addresses;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && Op.Opcode == NdOp::LOAD && Op.NumInputs == 1)
        Addresses.push_back(Op.Inputs[0]);
  if (Addresses.empty())
    return FrameUse::None;
  const auto Offsets = stackOffsetsRelativeToDefinition(
      Func, Addresses, *It, Arch::X86, BinaryFormat::ELF);
  FrameUse Use = FrameUse::None;
  for (size_t I = 0; I < Offsets.size(); ++I) {
    if (!Offsets[I] || *Offsets[I] >= 0)
      continue;
    // Pops after restoring ESP prove a continuation of the parent's
    // frame, but not a data operand passed in EBP.
    if (Addresses[I].Kind != MedVar::Reg || Addresses[I].RegOff != x86reg::RSP)
      return FrameUse::Data;
    Use = FrameUse::Restore;
  }
  return Use;
}

// Recover the hidden indirect-result (sret) pointer parameter: a function that
// returns a by-value aggregate too large for the return registers receives the
// caller-allocated result buffer in the indirect-result register (AArch64 x8)
// and writes the aggregate through it.  x8 is caller-saved scratch, so a
// live-in x8 (an entry self-copy) used as a memory base is the result-buffer
// pointer. Append it as a trailing pointer parameter so the through-x8 stores
// reference the parameter (instead of an uninitialised register the emitter
// folds to 0, storing the fields to absolute addresses).
void detectIndirectResultParam(MedFunc &Func, const MedBlock &Entry,
                               const TargetRegInfo &TRI, Arch TargetArch) {
  const uint64_t IRR = TRI.indirectResultReg();
  if (IRR == 0 || Func.Blocks.empty())
    return;
  for (const auto &P : Func.Params)
    if (P.RegOff == IRR)
      return;

  int LiveInId = -1;
  uint16_t LiveInSz = 0;
  const MedOp *SelfCopy = nullptr;
  for (const auto &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == IRR &&
        Op.NumInputs >= 1 && Op.Inputs[0].RegOff == IRR &&
        Op.Inputs[0].Id == Op.Output.Id) {
      LiveInId = Op.Output.Id;
      LiveInSz = Op.Output.Size;
      SelfCopy = &Op;
      break;
    }
  }
  if (LiveInId < 0)
    return;

  auto findDef = [&](const MedVar &V) -> const MedOp * {
    for (const auto &Blk : Func.Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Output.Kind == V.Kind && Op.Output.Id == V.Id &&
            Op.Output.SSAVer == V.SSAVer && Op.Output.RegOff == V.RegOff)
          return &Op;
    return nullptr;
  };
  std::function<bool(const MedVar &, int)> derivesFromIRR =
      [&](const MedVar &V, int Depth) -> bool {
    if (Depth >
        ::neverd::limits::ir::
            kMedCallingConvDetectIndirectResultParamDerivesFromIRRDepthLimit)
      return false;
    if (V.Kind == MedVar::Reg && V.RegOff == IRR)
      return true;
    const MedOp *Def = findDef(V);
    if (!Def)
      return false;
    switch (Def->Opcode) {
    case NdOp::COPY:
    case NdOp::SUBBYTES:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Def->NumInputs >= 1 && derivesFromIRR(Def->Inputs[0], Depth + 1);
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      for (uint8_t I = 0; I < Def->NumInputs; ++I)
        if (!Def->Inputs[I].isConst() &&
            derivesFromIRR(Def->Inputs[I], Depth + 1))
          return true;
      return false;
    default:
      return false;
    }
  };

  bool UsedAsBase = false;
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Op : Blk.Ops) {
      // x8 (or a value derived from it) used as a memory base: the buffer
      // pointer is dereferenced to write the aggregate fields directly -- the
      // explicit- field return form (`struct R r={..}; return r;`).
      if ((Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) &&
          Op.NumInputs >= 1 && derivesFromIRR(Op.Inputs[0], 0)) {
        UsedAsBase = true;
        break;
      }
      // x8 spilled to a frame slot as a STORE value: at -O0 clang saves the
      // incoming indirect-result pointer to the stack and reloads it inside the
      // body (the loop / memcpy return form, e.g. `for(i) r.a[i]=..; return
      // r;`), so x8 itself is only ever a store value, never a direct base.
      // Paired with the entry self-copy live-in established above (on AArch64
      // x8 is an incoming value only for sret -- otherwise caller-saved scratch
      // written before read, so no live-in), this is the result buffer being
      // preserved. Without recognizing it the spilled pointer is lost (x8 folds
      // to 0) and the reloaded base dereferences null -> the callee SIGSEGVs.
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          derivesFromIRR(Op.Inputs[1], 0)) {
        UsedAsBase = true;
        break;
      }
      // x8's entry value read anywhere else: copied into an argument
      // register, as a closure hands its result buffer to the function that
      // fills it (`mov x0, x8; b fill`), or computed with. x8 holds a value
      // of the caller's at entry only as that buffer. A call or return that
      // reads x8 as a register it binds is not such a read: whether a call
      // takes its caller's buffer along is decided where calls are bound.
      if (&Op != SelfCopy && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::INTRINSIC &&
          Op.Opcode != NdOp::RETURN &&
          llvm::any_of(llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
                       [&](const MedVar &Input) {
                         return Input.Kind == MedVar::Reg &&
                                Input.RegOff == IRR &&
                                Input.Id == SelfCopy->Output.Id &&
                                Input.SSAVer == SelfCopy->Output.SSAVer;
                       })) {
        UsedAsBase = true;
        break;
      }
    }
    if (UsedAsBase)
      break;
  }
  if (!UsedAsBase)
    return;

  MedVar Param;
  Param.Kind = MedVar::Param;
  Param.Id = LiveInId;
  Param.Size = LiveInSz > 0 ? LiveInSz : static_cast<uint16_t>(TRI.PointerSize);
  Param.RegOff = IRR;
  Param.TheArch = TargetArch;
  Func.Params.push_back(Param);
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// detectCc -- main dispatcher
//===----------------------------------------------------------------------===//

void LowToMedConverter::detectCc(MedFunc &Func, Arch TheArch, BinaryFormat Fmt,
                                 const FixedIntegerCallArguments *BoundEntry,
                                 const X86LinuxCall *LinuxEntry,
                                 bool ForCallSignature) {
  const auto &TRI = getTargetRegInfo(TheArch);
  const CallArgumentConvention *Convention =
      callArgumentConvention(TheArch, Fmt);

  // --- Determine calling convention ---
  if (const std::optional<CallingConv> CC = callingConventionOf(TheArch, Fmt))
    Func.CC = *CC;

  if (TheArch == Arch::X86)
    med_calling_conv_detail::dropReservingPushes(Func, Image, ForCallSignature,
                                                 SourceCalleeFunctions);

  if (LinuxCalls && !ForCallSignature)
    bindX86LinuxColdGuard(*Image, Func, *LinuxCalls);

  // --- Build the ordered parameter register list ---
  std::vector<uint64_t> ParamRegs;
  llvm::ArrayRef<uint64_t> IntegerRegs =
      TRI.integerArgumentLayout(Fmt).Registers;
  // A proved hot-to-cold comparison can already have established a
  // private continuation order. Ordinary callees retain the ABI order.
  if (TheArch == Arch::X64 && LinuxCalls && SourceReturnProjectionEnabled &&
      !Func.IntegerArgumentRegisters.empty())
    IntegerRegs = Func.IntegerArgumentRegisters;
  // A function that reads at entry, as a value and not as scratch, a
  // register only the convention's alternate order has takes its arguments
  // in that order (GCC's i386 regparm EAX, EDX, ECX).  A push that only
  // reserves a stack slot (clang's `push eax`) stores the register without
  // reading it.
  // In a linked i386 kernel the register slots are positional. A function
  // may read EDX without using EAX; never slide that value into slot zero.
  const bool KernelRegparm = TheArch == Arch::X86 && Fmt == BinaryFormat::ELF &&
                             Image && isLinuxKernelTypeImage(*Image);
  if (Convention && !Convention->AlternateRegisterOrder.empty() &&
      !Func.Blocks.empty()) {
    const llvm::ArrayRef<uint64_t> Alternate =
        Convention->AlternateRegisterOrder;
    const std::set<uint64_t> Reads =
        findLiveInParamRegs(Func.Blocks.front(), Alternate);
    if (KernelRegparm || llvm::any_of(Reads, [&](uint64_t Register) {
          return !llvm::is_contained(IntegerRegs, Register) &&
                 !med_calling_conv_detail::liveInOnlyFeedsScratch(Func,
                                                                  Register) &&
                 med_calling_conv_detail::liveInReachesNonPushUse(Func,
                                                                  Register);
        })) {
      Func.IntegerArgumentRegisters.assign(Alternate.begin(), Alternate.end());
      IntegerRegs = Func.IntegerArgumentRegisters;
    }
  }
  // Go code the toolchain compiled takes its integer arguments in Go's
  // registers (usesGoRegisterArguments), and so does Go assembly whose
  // summary reads them so (goAssemblyTakesRegisterArguments).
  const GPRReadWidths *OwnReads = nullptr;
  if (CallEntryReadGPRs)
    if (const auto R = CallEntryReadGPRs->find(Func.Entry);
        R != CallEntryReadGPRs->end())
      OwnReads = &R->second;
  const bool GoRegisterArguments =
      Image && (usesGoRegisterArguments(*Image, Func.Entry) ||
                (OwnReads && goAssemblyTakesRegisterArguments(
                                 *Image, Func.Entry, *OwnReads)));
  if (GoRegisterArguments) {
    const llvm::ArrayRef<uint64_t> Go = goIntegerArgumentRegisters(TheArch);
    Func.IntegerArgumentRegisters.assign(Go.begin(), Go.end());
    IntegerRegs = Func.IntegerArgumentRegisters;
  }
  // A routine whose operands are fixed takes them so, and nothing else: a
  // stub that passes registers on as a stack-ABI routine's arguments
  // (goRegisterStubArguments), or a write barrier that performs the store
  // itself (goWriteBarrierArguments).
  const bool GoFixedOperands = !GoRegisterArguments && GoFixedArguments;
  if (GoFixedOperands) {
    Func.IntegerArgumentRegisters.clear();
    for (const FixedIntegerCallArguments::Parameter &Parameter :
         GoFixedArguments->Parameters)
      Func.IntegerArgumentRegisters.push_back(Parameter.Register);
    IntegerRegs = Func.IntegerArgumentRegisters;
  }
  // Before Go's internal ABI, Go code takes every argument on the stack
  // (goTakesStackArguments).  A routine that reads another register at its
  // entry takes arguments there and keeps them (goStackABIEntryRegister): a
  // stub such as Go 1.16's panicIndex (AX and CX), duffzero (DI and X0), or
  // a trampoline the platform's code enters, as the kernel enters a signal
  // handler.  Under the internal ABI, where a call takes its arguments from
  // the setup its caller writes (arm64), no operation reads the registers a
  // routine passes on in a call: assembly declared <ABIInternal> that
  // forwards X0-X2 in a tail call (`runtime.memhash` into `aeshashbody`)
  // reads no word of its caller's frame, as ABI0 assembly does
  // (`MOVD fn+0(FP), R3`).
  const bool CallsHideForwarding =
      Image && Image->ExceptionMetadata.GoModule &&
      Image->ExceptionMetadata.GoModule->RegisterArguments && Convention &&
      Convention->ArgumentsFromCallSetup;
  // A routine that jumps to code the Go toolchain did not build hands it
  // the registers it was entered with, where the platform passes that code
  // its arguments: `syscall.libc_mmap_trampoline` is `B libc_mmap(SB)`.  The
  // jump reads none of them either.
  const bool JumpsToPlatformCode =
      Convention && Convention->ArgumentsFromCallSetup &&
      llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [](const MedOp &Op) {
          return Op.Opcode == NdOp::CALL && Op.IsTailCall &&
                 Op.RegisterContract == CallRegisterContract::Platform;
        });
      });
  if (Image && !GoRegisterArguments && !GoFixedOperands &&
      !Func.Blocks.empty() && goTakesStackArguments(*Image, Func.Entry) &&
      (!(CallsHideForwarding || JumpsToPlatformCode) ||
       loadsIncomingStackWord(Func, TheArch, Fmt,
                              goStackArgumentLayout(TheArch).EntryStackBase))) {
    // The entry's leading self-copies name every register read before the
    // body writes it (findLiveInParamRegs).  One whose incoming value no
    // operation the function needs reads takes no argument: a dead flag
    // computation (Go's nil check `testb al, (reg)`), a return (the stack ABI
    // returns nothing in a register), or, on x86-64, a partial write's merge
    // of the bytes it keeps (`sete r9b` keeps R9's upper bytes, which Go never
    // reads).
    Func.StackArgumentsOnly = true;
    // A function that takes its record's words on the stack takes no
    // register beside them, whatever it reads of one as it was entered
    // (goRecordsStackArguments): what that holds is no argument.
    // `runtime.netpoll` calls `runtime.epollwait`, which hands the kernel
    // R9, the sixth operand of `epoll_pwait`, as it found it; the read made
    // R9 a parameter of `netpoll` and of every caller up to
    // `runtime.findrunnable`.  A stub that takes registers beside such a
    // record was told apart above (GoFixedOperands).
    const bool RecordsStackWords = goRecordsStackArguments(*Image, Func.Entry);
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (RecordsStackWords || Op.Opcode != NdOp::COPY)
        break;
      if (Op.Output.Kind == MedVar::Reg && Op.NumInputs >= 1 &&
          Op.Inputs[0].Id == Op.Output.Id &&
          !goStackABIEntryRegister(TRI, Op.Output.RegOff) &&
          med_calling_conv_detail::liveInReachesLiveUse(Func,
                                                        Op.Output.RegOff) &&
          !(TheArch == Arch::X64 &&
            med_calling_conv_detail::liveInOnlyFeedsScratchOrReturns(
                Func, Op.Output.RegOff))) {
        Func.StackArgumentsOnly = false;
        break;
      }
    }
  }
  // A tail transfer to error_return passes the interrupted pt_regs by
  // its stack words. In particular it does not supply a SysV prefix.
  const bool RestoreFrame = SourceReturnProjectionEnabled && !BoundEntry &&
                            !Func.SourceTypeHint && LinuxCalls &&
                            Func.Entry == LinuxCalls->ExceptionReturn;
  if (RestoreFrame)
    Func.StackArgumentsOnly = true;
  if (Func.StackArgumentsOnly) {
    Func.IntegerArgumentRegisters.clear();
    IntegerRegs = {};
  }
  // Only a declaration selected for this definition can replace the
  // platform register order. In particular a store through CX takes
  // AX and CX, not the first four SysV parameters up to CX.
  const bool BoundLinuxEntry = LinuxEntry != nullptr;
  // A fixed single ECX argument likewise does not consume EAX or EDX.
  if (LinuxEntry && (LinuxEntry->UserStore != X86LinuxCall::Store::None ||
                     (TheArch == Arch::X86 && LinuxEntry->BindDefinition &&
                      i386LinuxECXArgument(LinuxEntry->Arguments)))) {
    Func.IntegerArgumentRegisters.clear();
    for (const auto &P : LinuxEntry->Arguments.Parameters)
      Func.IntegerArgumentRegisters.push_back(P.Register);
    IntegerRegs = Func.IntegerArgumentRegisters;
  }
  const auto Frame =
      KernelRegparm && !BoundEntry ? inheritedFrameUse(Func) : FrameUse::None;
  // The selected Linux definition already fixes the register order.
  // Scratch high bytes left after SETcc cannot make it a private ABI.
  if (TheArch == Arch::X86 && !BoundLinuxEntry) {
    auto Additional = med_calling_conv_detail::additionalI386ParameterRegisters(
        Func, Frame == FrameUse::Data);
    if (Frame == FrameUse::Data)
      Additional.push_back(x86reg::RBP);
    // A split continuation consumes its physical register set, not
    // a positional C prefix. Do not fill gaps with unrelated clobbers.
    if (!Additional.empty() || Frame == FrameUse::Restore) {
      const auto Reads = findLiveInParamRegs(Func.Blocks.front(), IntegerRegs);
      std::vector<uint64_t> Registers;
      for (uint64_t Register : IntegerRegs)
        if (Reads.count(Register) &&
            !med_calling_conv_detail::liveInOnlyFeedsScratch(Func, Register))
          Registers.push_back(Register);
      Registers.insert(Registers.end(), Additional.begin(), Additional.end());
      Func.IntegerArgumentRegisters = std::move(Registers);
      IntegerRegs = Func.IntegerArgumentRegisters;
    }
  }
  if (Convention && Convention->PositionalArgumentSlots) {
    // The FP argument registers take the same positions as the integer ones.
    ParamRegs.assign(IntegerRegs.begin(), IntegerRegs.end());
    for (uint64_t R : TRI.floatingParamRegs(Fmt))
      ParamRegs.push_back(R);
  } else {
    // Floating-point arguments use a *separate* register class with its own
    // argument index (XMM0-7, V0-7, ARM D0-7), recovered by detectFPParams.
    // Folding them into the integer parameter list would make
    // detectRegisterParams synthesize bogus integer placeholders up to the FP
    // index (so a `double f(double,double)` would become N integer placeholders
    // + two FP params).  The FP registers are detected separately below.
    ParamRegs.assign(IntegerRegs.begin(), IntegerRegs.end());
  }

  // --- Detect register-passed parameters ---
  // The position of the first variadic argument register of a function whose
  // call summary names it (VariadicFromSummary), or -1.
  int SummaryVariadicFrom = -1;
  // Every argument of the function is a register one: its argument
  // components fit the integer registers (goRegisterArgumentBound).
  bool GoRegisterArgumentsOnly = false;
  std::optional<size_t> BoundRegisters;
  unsigned BoundStackWords = 0;
  bool InterruptFrame = RestoreFrame;
  // The selected error_entry takes the same six integer registers and
  // three stacked words as the verified call. PUSH R9 is not a prologue
  // save of an arbitrary scratch register: it becomes part of pt_regs.
  if (SourceReturnProjectionEnabled && !BoundEntry && !Func.SourceTypeHint &&
      LinuxCalls && Func.Entry == LinuxCalls->ExceptionSave) {
    BoundRegisters = IntegerRegs.size();
    BoundStackWords = 3;
    Func.ExactRegisterParameters = true;
  }
  if (SourceReturnProjectionEnabled && !BoundEntry && LinuxCalls &&
      !LinuxCalls->ExceptionFrames.empty() && !Func.Blocks.empty()) {
    if (LinuxCalls->ExceptionFrames.contains(Func.Entry) &&
        llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
          return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
            return Op.IntegerCallSignature &&
                   LinuxCalls->exceptionTransfer(Func.Entry, Op);
          });
        })) {
      BoundRegisters = IntegerRegs.size();
      Func.ExactRegisterParameters = true;
      InterruptFrame = true;
    }
  }
  if (BoundEntry && (BoundLinuxEntry ||
                     (SourceCallHintsEnabled && TargetArch == Arch::AArch64) ||
                     KernelRegparm)) {
    llvm::ArrayRef Parameters(BoundEntry->Parameters);
    if ((BoundLinuxEntry || KernelRegparm) && !Parameters.empty() &&
        Parameters.back().Kind == SourceABICarrierKind::Stack) {
      // The Linux contract is expressed in physical words. Only a
      // contiguous stack suffix can use the ordinary slot numbering.
      const auto Layout = TRI.integerArgumentLayout(Fmt);
      int64_t Next = Layout.EntryStackBase;
      const auto Prefix = Parameters.take_until(
          [](const auto &P) { return P.Kind == SourceABICarrierKind::Stack; });
      const auto Stack = Parameters.drop_front(Prefix.size());
      if (llvm::all_of(Stack, [&](const auto &P) {
            if (P.Kind != SourceABICarrierKind::Stack ||
                P.StackOffset != Next || P.Bytes != Layout.SlotBytes)
              return false;
            Next += Layout.SlotBytes;
            return true;
          }))
        Parameters = Prefix;
    }
    if (Parameters.size() <= IntegerRegs.size() &&
        llvm::all_of(llvm::enumerate(Parameters), [&](const auto &Item) {
          const auto &P = Item.value();
          return P.Kind == SourceABICarrierKind::IntegerRegister &&
                 P.Register == IntegerRegs[Item.index()] && P.Bytes &&
                 P.Bytes <= TRI.FullRegWidth;
        })) {
      BoundRegisters = Parameters.size();
      BoundStackWords = BoundEntry->Parameters.size() - Parameters.size();
      // A stacked pair can leave ECX unused. A larger verified record
      // can exhaust the register bank earlier, even before the first
      // register. Keep the same prefix when flattening the definition.
      if (KernelRegparm && BoundStackWords &&
          Parameters.size() < IntegerRegs.size())
        Func.I386Regparm = Parameters.size();
      Func.ExactRegisterParameters = true;
    }
  }
  if (!Func.Blocks.empty()) {
    const auto &Entry = Func.Blocks[0];
    auto UsedRegs = findLiveInParamRegs(Entry, ParamRegs);
    if (KernelRegparm)
      std::erase_if(UsedRegs, [&](uint64_t Reg) {
        if (Frame == FrameUse::Data &&
            llvm::is_contained(
                med_calling_conv_detail::i386NonstandardArgumentRegisters(),
                Reg))
          return false;
        const bool IncludeReturnedWord =
            SourceReturnProjectionEnabled && !Func.SkippedSSA &&
            (Reg == x86reg::RDX || Reg == x86reg::RCX);
        return med_calling_conv_detail::liveInOnlyFeedsScratch(Func, Reg) ||
               !med_calling_conv_detail::liveInReachesNonPushUse(
                   Func, Reg, IncludeReturnedWord);
      });
    // A register an ARM function only saves takes no argument.
    if (TargetArch == Arch::ARM)
      for (const uint64_t Register :
           med_calling_conv_detail::dropOnlySavedArgumentRegisters(
               Func, TargetArch, Fmt, IntegerRegs, Image, SEHFrameCallees))
        UsedRegs.erase(Register);
    if (TargetArch == Arch::AArch64)
      for (const uint64_t Register : capturedContextRegisters(Func))
        UsedRegs.erase(Register);
    const GPRReadWidths *Summary = nullptr;
    if (CallEntryReadGPRs && Convention &&
        Convention->ParametersFromIncomingReads)
      if (auto It = CallEntryReadGPRs->find(Func.Entry);
          It != CallEntryReadGPRs->end() &&
          !hasVariadicRegisterSaveArea(*Convention, CallVariadicFrom,
                                       Func.Entry))
        Summary = &It->second;
    // A Go function's stack-growth path names exactly the register arguments
    // it takes, without a summary (LowToMedConverter::GoArgumentSpillReads).
    if (GoRegisterArguments && GoArgumentSpillReads && Convention) {
      Summary = &*GoArgumentSpillReads;
      Func.ExactRegisterParameters = true;
    }
    // A Go 1.21+ write barrier takes no register argument: it returns buffer
    // space in R11 or X25 and keeps every other general-purpose register, so
    // the saves its body makes read no argument (GoWriteBarrierKind::Buffer).
    static const GPRReadWidths NoReads{};
    const GoWriteBarrier *Barrier =
        Image ? goWriteBarrierAt(*Image, Func.Entry) : nullptr;
    const bool BufferBarrier =
        Barrier && Barrier->Kind == GoWriteBarrierKind::Buffer && Convention;
    if (BufferBarrier) {
      Summary = &NoReads;
      Func.ExactRegisterParameters = true;
    }
    // runtime.panicBounds takes the index and the bound in its first two
    // argument registers, where each call's operands are bound
    // (goBoundsFailureAt).
    GPRReadWidths BoundsReads{};
    const GoModuleInfo *GoModule = Image && Image->ExceptionMetadata.GoModule
                                       ? &*Image->ExceptionMetadata.GoModule
                                       : nullptr;
    const bool BoundsRoutine =
        GoModule && GoModule->PanicBoundsEntry == Func.Entry && Convention &&
        (TargetArch == Arch::X64 || TargetArch == Arch::AArch64);
    if (BoundsRoutine) {
      for (unsigned I = 0; I < 2 && I < IntegerRegs.size(); ++I)
        BoundsReads[IntegerRegs[I] / 8] = 8;
      Summary = &BoundsReads;
      Func.ExactRegisterParameters = true;
    }
    // The stack-growth routines a prologue calls take no argument a caller
    // passes: arm64's growth path hands them its own return address in R3,
    // as any call does in LR, and amd64's on the stack (MorestackEntries).
    // Read as AAPCS64 positions, every arm64 growth call passed four or more
    // unknowns.
    const bool GrowthRoutine =
        GoModule && Convention &&
        std::binary_search(GoModule->MorestackEntries.begin(),
                           GoModule->MorestackEntries.end(), Func.Entry);
    if (GrowthRoutine) {
      Summary = &NoReads;
      Func.ExactRegisterParameters = true;
    }
    if (Func.StackArgumentsOnly) {
      Summary = &NoReads;
      Func.ExactRegisterParameters = true;
    }
    GPRReadWidths FixedReads{};
    if (GoFixedOperands) {
      // The table has no row for a register past those a summary tracks:
      // detectRegisterParams takes the operands from the list itself.
      for (uint64_t Register : IntegerRegs)
        if (Register / 8 < FixedReads.size())
          FixedReads[Register / 8] = 8;
      Summary = &FixedReads;
      Func.ExactRegisterParameters = true;
    }
    // A variadic function's summary (Win64's home-slot spills) lists only the
    // named registers, which every caller passes.  Its definition reads each
    // later argument register too: the prologue spills it whole to its home
    // slot, where va_arg reads what a caller put there.  It takes them as
    // parameters, as an AAPCS variadic function takes its register save
    // area's, and each call passes what it sets and zero for the rest
    // (finalizeVariadicCallees).
    GPRReadWidths VariadicReads{};
    if (Summary && Convention->VariadicFromSummary && CallVariadicFrom)
      if (const auto It = CallVariadicFrom->find(Func.Entry);
          It != CallVariadicFrom->end() && It->second > 0 &&
          static_cast<size_t>(It->second) < IntegerRegs.size() &&
          std::all_of(IntegerRegs.begin() + It->second, IntegerRegs.end(),
                      [&](uint64_t Register) {
                        return UsedRegs.count(Register) != 0;
                      })) {
        VariadicReads = *Summary;
        for (size_t K = static_cast<size_t>(It->second); K < IntegerRegs.size();
             ++K)
          VariadicReads[IntegerRegs[K] / 8] =
              static_cast<uint8_t>(TRI.FullRegWidth);
        Summary = &VariadicReads;
        SummaryVariadicFrom = It->second;
      }
    // Compiled Go code takes no more integer registers than its traceback
    // lists argument components (goRegisterArgumentBound): each takes one
    // register at most, the integer ones in order.  A read past them saves a
    // register or reads what a call left: `runtime.sigblock(exiting bool)`
    // took RBX too.  Assembly's table follows its Go declaration, which a
    // routine entered another way does not keep: `runtime.rt0_go()` takes
    // argc and argv.
    GPRReadWidths BoundedReads{};
    const std::optional<unsigned> Bound =
        Image && !Func.ExactRegisterParameters &&
                usesGoRegisterArguments(*Image, Func.Entry)
            ? goRegisterArgumentBound(*Image, Func.Entry)
            : std::nullopt;
    GoRegisterArgumentsOnly = Bound && *Bound <= IntegerRegs.size();
    if (Bound && *Bound < IntegerRegs.size()) {
      Func.MaxRegisterArguments = static_cast<int>(*Bound);
      for (size_t K = *Bound; K < IntegerRegs.size(); ++K)
        UsedRegs.erase(IntegerRegs[K]);
      if (Summary) {
        BoundedReads = *Summary;
        for (size_t K = *Bound; K < IntegerRegs.size(); ++K)
          if (IntegerRegs[K] / 8 < BoundedReads.size())
            BoundedReads[IntegerRegs[K] / 8] = 0;
        Summary = &BoundedReads;
      }
    }
    detectRegisterParams(Func, TRI, ParamRegs, IntegerRegs, UsedRegs,
                         TargetArch, Convention, Summary,
                         GoRegisterArguments || BufferBarrier ||
                             BoundsRoutine || GrowthRoutine ||
                             Func.StackArgumentsOnly || GoFixedOperands,
                         BoundRegisters, GoFixedOperands, KernelRegparm,
                         Image ? Image->AArch64LinuxKernel.get() : nullptr);
    // In the x86 kernel C ABI a subword argument still travels in a
    // word. Reading only AL or DI does not tell us whether the caller
    // sign- or zero-extended it. Keep the carrier in an inferred prototype;
    // the reads in the body retain their original widths.
    if (SourceReturnProjectionEnabled && LinuxCalls && !BoundEntry &&
        !Func.ExactRegisterParameters && !Func.SourceTypeHint &&
        !Func.SourceParametersBound)
      for (auto &P : Func.Params)
        if (P.Id >= 0 && (P.Size == 1 || P.Size == 2))
          P.Size = 4;

    // Detect a variadic prologue (register save area + va_start) so the FP save
    // area is not mistaken for FP parameters and the overflow area is recovered
    // specially once all call sites are known (Pipeline
    // finalizeVariadicCallees).
    // Go passes a variadic argument as a slice, so no Go function has the
    // platform's variadic prologue, though one that stores both argument
    // register files looks like one: arm64's `runtime.asyncPreempt` keeps
    // X0 to X7 and V0 to V7 for the code it interrupts.
    if (!BoundRegisters && !(Image && isGoCode(*Image, Func.Entry)))
      detectVariadic(Func, TRI, TargetArch, Fmt, Image);

    // Recover floating/vector parameters in their target's register bank.
    // A variadic function's FP register save area is not its parameter list,
    // except where it saves the vector registers (System V x86-64): past the
    // named ones, they carry the floating arguments a caller passes, each
    // promoted to double, and va_arg reads them from the area.
    // Go's stack ABI passes floating arguments on the stack too.
    if (!BoundRegisters && !Func.IsVariadic && !Func.StackArgumentsOnly &&
        !Func.AArch64SVEContextRestore) {
      // Code that takes Go's integer registers, or operands of its own in a
      // Go image that passes arguments in registers, takes floating ones in
      // Go's: `runtime.spillArgs` stores X0 to X14.  On arm64 the platform's
      // integer positions are Go's first eight, so only a read of one past
      // them tells Go's convention from the platform's: X9 to X15 carry Go's
      // tenth to sixteenth argument and nothing the platform passes, and code
      // the platform enters, which saves D8 to D15 for its caller
      // (`runtime.sigtramp`), reads none of them.
      bool GoArm64 = false;
      if (TheArch == Arch::AArch64 && Image &&
          Image->ExceptionMetadata.GoModule &&
          Image->ExceptionMetadata.GoModule->RegisterArguments &&
          isGoCode(*Image, Func.Entry))
        // The entry's leading self-copies name each register the body reads
        // before it writes it (findLiveInParamRegs).
        for (const MedOp &Op : Entry.Ops) {
          if (Op.Opcode != NdOp::COPY)
            break;
          GoArm64 |= Op.Output.Kind == MedVar::Reg && Op.NumInputs >= 1 &&
                     Op.Inputs[0].Id == Op.Output.Id &&
                     Op.Output.RegOff >= a64reg::X9 &&
                     Op.Output.RegOff <= a64reg::X15 &&
                     Op.Output.RegOff % 8 == 0;
        }
      // A Go function's stack-growth path names exactly the floating
      // arguments it takes, as it names the integer ones, and the scalar
      // each is (LowToMedConverter::GoArgumentSpillFloats).  A register the
      // path does not spill carries no argument, whatever lanes of it a
      // legacy SSE write keeps, and one it spills is a parameter though
      // the body never reads it, in its place among the others.
      const bool SpilledFloats = GoRegisterArguments && GoArgumentSpillReads;
      llvm::SmallVector<uint64_t, 4> Spilled;
      for (const auto &[Register, Bytes] : GoArgumentSpillFloats) {
        (void)Bytes;
        Spilled.push_back(Register);
      }
      const llvm::ArrayRef<uint64_t> GoFloats =
          SpilledFloats ? llvm::ArrayRef<uint64_t>(Spilled)
          : GoRegisterArguments || GoFixedOperands || GoArm64
              ? goFloatArgumentRegisters(TheArch)
              : llvm::ArrayRef<uint64_t>();
      // A summary that lists the vector registers the function reads lists
      // all of them, and how much it reads of each.
      const bool ListsVectors =
          Summary && Summary == OwnReads &&
          Convention->VectorArgumentsFromCalleeSummary &&
          !summaryListsNoParameters(*Convention, *Summary, GoRegisterArguments);
      const auto ListedBytes =
          [&](uint64_t Register) -> std::optional<uint8_t> {
        const auto Vectors =
            TRI.floatingParamRegs(Fmt).take_front(kX64VectorArgumentFamilies);
        const auto At = llvm::find(Vectors, Register);
        if (!ListsVectors || At == Vectors.end())
          return std::nullopt;
        return (*Summary)[kX64VectorFamilyBase + (At - Vectors.begin())];
      };
      const size_t Prefix = Func.Params.size();
      if (!SpilledFloats || !Spilled.empty())
        detectFPParams(Func, Entry, TRI, RegVarMap, TargetArch, TargetFormat,
                       GoFloats, /*Exact=*/SpilledFloats, ListedBytes);
      if (ListsVectors && Convention->PositionalArgumentSlots &&
          SummaryVariadicFrom < 0 && CallEntryFloatingArguments)
        if (const auto It = CallEntryFloatingArguments->find(Func.Entry);
            It != CallEntryFloatingArguments->end())
          restorePositionalScalars(Func, It->second, IntegerRegs,
                                   TRI.floatingParamRegs(Fmt), UsedRegs,
                                   Prefix);
      if (SpilledFloats)
        for (const auto &[Register, Bytes] : GoArgumentSpillFloats) {
          if (llvm::none_of(Func.Params, [&](const MedVar &Parameter) {
                return Parameter.RegOff == Register;
              })) {
            MedVar Parameter;
            Parameter.Kind = MedVar::Param;
            Parameter.Id = -1;
            Parameter.Size = TRI.FPABIRegWidth;
            Parameter.RegOff = Register;
            Parameter.TheArch = TargetArch;
            Func.Params.insert(llvm::find_if(Func.Params,
                                             [&](const MedVar &Other) {
                                               return llvm::is_contained(
                                                          Spilled,
                                                          Other.RegOff) &&
                                                      Other.RegOff > Register;
                                             }),
                               Parameter);
          }
          Func.FPParamScalarBytes[Register] = Bytes;
        }
      // Where a summary gives the floating arguments each in the next
      // vector register (System V x86-64), it lists those a variadic call
      // reads too, which no entry copy shows.
      if (Summary && Convention->VectorArgumentsFromCalleeSummary &&
          !Convention->PositionalArgumentSlots &&
          !(Convention->PrototypeArgCount &&
            Convention->PrototypeArgCount(Func.Name)) &&
          !summaryListsNoParameters(*Convention, *Summary, GoRegisterArguments))
        detectSummaryVectorParams(Func, TRI, *Summary, TargetArch,
                                  TargetFormat);
    } else if (Func.IsVariadic && Func.takesVectorArgumentRegisters()) {
      detectFPParams(Func, Entry, TRI, RegVarMap, TargetArch, TargetFormat);
      const auto VectorRegs = TRI.floatingParamRegs(TargetFormat);
      size_t Passed = 0;
      for (size_t K = 0; K < VectorRegs.size(); ++K)
        if (llvm::any_of(Func.Params, [&](const MedVar &P) {
              return P.RegOff == VectorRegs[K];
            })) {
          ++Passed;
          if (K >= static_cast<size_t>(Func.VariadicFirstVectorRegister))
            Func.FPParamScalarBytes[VectorRegs[K]] = sizeof(double);
        }
      if (Passed == VectorRegs.size())
        bindX64VariadicVectorCount(Func, TRI,
                                   static_cast<uint8_t>(VectorRegs.size()));
    }
  }

  if (isMIPSO32(TheArch) && !Func.IsVariadic)
    orderMIPSO32FloatingParameters(Func, TRI, Fmt);

  // Past its spilled argument registers, a variadic function whose summary
  // names its first variadic one reads every incoming stack argument through
  // va_arg: the overflow its callers pass starts at the first stack argument.
  if (SummaryVariadicFrom >= 0 && !Func.IsVariadic) {
    Func.IsVariadic = true;
    Func.VariadicFirstRegister = SummaryVariadicFrom;
    Func.VariadicOverflowBase = TRI.integerArgumentLayout(Fmt).EntryStackBase;
    // An AVR core with a 22-bit program counter pushes a three-byte return
    // address.
    if (isAVR(TheArch) && Image && Image->AVR)
      Func.VariadicOverflowBase +=
          int64_t(Image->AVR->returnAddressBytes()) - 2;
  }

  // Recover stack-passed arguments beyond the parameter registers (where they
  // follow the registers used, detectCdeclStackParams below does).  A
  // variadic function reads its overflow stack arguments through the va_arg
  // pointer walk (PHI-merged, vectorized), invisible to this load scan; those
  // are recovered from the call sites in finalizeVariadicCallees instead.
  // A Go function's spill area holds none of its stack arguments.  Where
  // every argument is a register one, the area its record gives is all
  // spill slots, which it fills itself before reading them across calls:
  // `runtime.badsignal(sig, c)` stores X0 and X1 there, which read as stack
  // arguments put eight AAPCS64 positions before them.  Go assigns an
  // argument the stack only past the registers or as an array of more than
  // one element.
  // Start with the physical slots. The SSA walk below can prove additional
  // stores through a joined stack pointer that were not visible in LowIR.
  computeFrameBounds(Func, StackSlots, FrameBound, TheArch, Fmt);

  // A Go stack-ABI function reads no slot past the arguments and results its
  // record gives (goFrameArgumentBytes).
  const std::optional<uint32_t> GoFrameBytes =
      Func.StackArgumentsOnly && Image
          ? goFrameArgumentBytes(*Image, Func.Entry)
          : std::nullopt;
  // A routine with fixed operands takes no stack word: a register stub writes
  // the slots it passes on itself, and a write barrier's frame is its own.
  // Nor does one a processor exception enters: those words are the machine
  // frame's (MedFunc::EntryFrameWords).
  if (!Func.IsVariadic && !GoFixedOperands && !Func.EntryMachineFrameBytes &&
      (!BoundRegisters || BoundStackWords || InterruptFrame)) {
    // A hidden-result wrapper still sees a physical entry body. Its callee
    // declaration gives the object boundaries even without typed parameters.
    const SourceFunctionTypeHint *RecordABI = nullptr;
    if (SourceCallHintsEnabled && isMIPS(TargetArch) && SourceCalleeTypeHints) {
      const auto It = SourceCalleeTypeHints->find(Func.Entry);
      std::string Error;
      if (It != SourceCalleeTypeHints->end() && It->second.MIPSRecords &&
          It->second.Architecture == TargetArch && Fmt == BinaryFormat::ELF &&
          validateSourceABI(It->second, Error))
        RecordABI = &It->second;
    }
    const X64HandlerArguments *Handled = nullptr;
    if (HandlerArguments)
      if (const auto It = HandlerArguments->find(Func.Entry);
          It != HandlerArguments->end())
        Handled = &It->second;
    med_calling_conv_detail::detectStackParams(
        Func, TargetArch, Fmt,
        GoFrameBytes
            ? goStackArgumentLayout(TargetArch).EntryStackBase + *GoFrameBytes
        : Image && goLargeStackResultBytes(*Image, Func.Entry)
            ? goStackArgumentLayout(TargetArch).EntryStackBase
            : GoArgumentSpillBegin.value_or(
                  GoRegisterArgumentsOnly
                      ? goStackArgumentLayout(TargetArch).EntryStackBase
                      : 0),
        Image, RecordABI, InterruptFrame, LinuxCalls.get(), BoundStackWords,
        Handled);
  } else if (Convention && Convention->VariadicArgumentsOnStack &&
             Func.VariadicOverflowBase > 0) {
    // A variadic function (Darwin AArch64) with more than the register count
    // of named integer args: args 9.. are stack-passed FIXED args sitting
    // below the overflow pointer.  Recover that
    // named prefix only (offsets [0, overflow_base)); the variadic args at and
    // above the overflow base are read through the va_arg walk (invisible to
    // the load scan) and finalized from the call sites.  Record how many named
    // stack params were recovered so finalizeVariadicCallees sizes the fixed
    // prefix as register params + these (the overflow count is everything past
    // them).
    const size_t Before = Func.Params.size();
    med_calling_conv_detail::detectStackParams(
        Func, TargetArch, Fmt, Func.VariadicOverflowBase, Image);
    Func.VariadicFixedStackArgs = static_cast<int>(Func.Params.size() - Before);
  }

  // Stack parameters that follow the registers used (i386 cdecl and regparm).
  if (Convention && Convention->StackArgumentsFollowUsedRegisters)
    med_calling_conv_detail::detectCdeclStackParams(Func, TargetArch, Fmt,
                                                    Image, BoundStackWords);

  if (Func.ConsumesX87Argument && TheArch == Arch::X86) {
    const auto It = RegVarMap.find({x86reg::ST0, x86reg::FPURegSize});
    if (It != RegVarMap.end()) {
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = It->second;
      Param.Size = x86reg::FPURegSize;
      Param.RegOff = x86reg::ST0;
      Param.TheArch = TheArch;
      Func.Params.push_back(Param);
      Func.FPParamScalarBytes[Param.RegOff] = Param.Size;
    }
  }

  // AArch64: recover the hidden indirect-result (sret) pointer in x8 for a
  // by-value aggregate return (no-op on targets without a dedicated x8).  A
  // captured register context holds x8 as one more of its caller's registers.
  // Exact parameters already name it where it is one: Go's R8 is its ninth
  // integer argument, and Go returns no aggregate through it.
  if (!Func.Blocks.empty() && !Func.ExactRegisterParameters &&
      !(TheArch == Arch::AArch64 &&
        llvm::is_contained(capturedContextRegisters(Func),
                           TRI.indirectResultReg())))
    detectIndirectResultParam(Func, Func.Blocks[0], TRI, TheArch);

  collectStackLocals(Func, StackSlots);
}

} // namespace neverd
