//===- DarwinThreadLocalCalls.cpp - Darwin thread-local accesses ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read the address of a Darwin thread-local variable where code calls the
/// thunk of its descriptor.
///
//===----------------------------------------------------------------------===//

#include "DarwinThreadLocalCalls.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/MachO/DarwinThreadLocal.h"

#include "llvm/BinaryFormat/MachO.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// Whether \p A and \p B name the same register or temporary.
bool sameVariable(const NdVar &A, const NdVar &B) {
  return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
}

/// Whether \p Out writes a byte of the register or temporary \p V.
bool overlaps(const NdVar &Out, const NdVar &V) {
  return Out.Space == V.Space && Out.Size && V.Size &&
         Out.Offset < V.Offset + V.Size && V.Offset < Out.Offset + Out.Size;
}

/// The last operation of \p Block before \p End that writes \p V, where it
/// writes all of it and nothing between changes a byte of it again.
std::optional<size_t> definitionBefore(const LowBlock &Block, size_t End,
                                       const NdVar &V) {
  if (!V.isReg() && !V.isTemp())
    return std::nullopt;
  for (size_t I = End; I-- > 0;) {
    const NdVar &Out = Block.Ops[I].Output;
    if (!overlaps(Out, V))
      continue;
    if (sameVariable(Out, V))
      return I;
    return std::nullopt;
  }
  return std::nullopt;
}

bool isCallLike(const LowOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
         Op.Opcode == NdOp::INTRINSIC;
}

/// The load of the word the call at \p Call of \p Block calls, threaded
/// through the copies that move it to the register the call names, with no
/// call between that may change that register.
std::optional<size_t> calledWordLoad(const LowBlock &Block, size_t Call) {
  NdVar Target = Block.Ops[Call].Inputs[0];
  size_t End = Call;
  for (int Depth = limits::ir::kDarwinThreadLocalCallsCopyDepthLimit; Depth > 0;
       --Depth) {
    const std::optional<size_t> At = definitionBefore(Block, End, Target);
    if (!At || std::any_of(Block.Ops.begin() + *At + 1,
                           Block.Ops.begin() + Call, isCallLike))
      return std::nullopt;
    const LowOp &Def = Block.Ops[*At];
    if (Def.Opcode == NdOp::LOAD)
      return At;
    if (Def.Opcode != NdOp::COPY || Def.NumInputs != 1)
      return std::nullopt;
    Target = Def.Inputs[0];
    End = *At;
  }
  return std::nullopt;
}

/// The instruction of \p Block whose operations hold operation \p Op.
LowInstructionBoundary *boundaryOf(LowBlock &Block, size_t Op) {
  for (LowInstructionBoundary &Boundary : Block.InstructionBoundaries)
    if (Op >= Boundary.FirstOp && Op - Boundary.FirstOp < Boundary.OpCount)
      return &Boundary;
  return nullptr;
}

/// The constants a function's pointer-sized registers hold at a point, by
/// register offset, and its block's temporaries by offset with their size.
/// A register or temporary absent holds a value no constant names.
struct Constants {
  std::map<uint64_t, uint64_t> Registers;
  std::map<uint64_t, std::pair<uint16_t, uint64_t>> Temporaries;
};

/// Each block's position in a function and the operations whose call a
/// thread-local descriptor's thunk is.
using CallSite = std::pair<size_t, size_t>;

/// The constant registers of a function, propagated forward through its
/// blocks: a copy, an extension and a sum of constants give one; a call
/// changes the registers its convention does not keep, the thunk of a
/// thread-local descriptor only its result, and any other intrinsic is taken
/// for a call.  A block's entry holds what all its predecessors agree on; the
/// function's entry and a handler's start hold no constant.
class RegisterConstants {
public:
  RegisterConstants(const BinaryImage &Img, const LowFunc &Func,
                    const std::set<CallSite> &ThreadLocal)
      : Img(Img), Func(Func), ThreadLocal(ThreadLocal),
        TRI(getTargetRegInfo(Img.Arch)) {
    for (size_t B = 0; B < Func.Blocks.size(); ++B)
      Index.emplace(Func.Blocks[B].Id, B);
    solve();
  }

  /// The constants at the start of block \p B, which none of its
  /// predecessors gives yet where the block is no entry and no predecessor
  /// has been reached.
  std::optional<Constants> entry(size_t B) const {
    Constants State;
    const LowBlock &Block = Func.Blocks[B];
    if (Block.StartAddr == Func.Entry || Block.Preds.empty() ||
        !Block.ExceptionalPreds.empty())
      return State;
    bool First = true;
    for (const int Pred : Block.Preds) {
      const auto It = Index.find(Pred);
      if (It == Index.end())
        return Constants{};
      const std::optional<std::map<uint64_t, uint64_t>> &From =
          Exit[It->second];
      if (!From)
        continue;
      if (First) {
        State.Registers = *From;
        First = false;
        continue;
      }
      for (auto R = State.Registers.begin(); R != State.Registers.end();) {
        const auto Other = From->find(R->first);
        R = Other != From->end() && Other->second == R->second
                ? std::next(R)
                : State.Registers.erase(R);
      }
    }
    if (First)
      return std::nullopt;
    return State;
  }

  std::optional<uint64_t> valueOf(const Constants &State,
                                  const NdVar &V) const {
    if (V.isConst())
      return V.Offset;
    if (V.isReg() && V.Size == TRI.PointerSize) {
      const auto It = State.Registers.find(V.Offset);
      if (It != State.Registers.end())
        return It->second;
    }
    if (V.isTemp()) {
      const auto It = State.Temporaries.find(V.Offset);
      if (It != State.Temporaries.end() && It->second.first == V.Size)
        return It->second.second;
    }
    return std::nullopt;
  }

  /// Apply operation \p I of block \p B to \p State.
  void apply(Constants &State, size_t B, size_t I) const {
    const LowOp &Op = Func.Blocks[B].Ops[I];
    const bool Thunk = ThreadLocal.count({B, I}) != 0;
    std::optional<uint64_t> Value;
    if (!Thunk && (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   Op.Opcode == NdOp::INTRINSIC)) {
      for (auto R = State.Registers.begin(); R != State.Registers.end();)
        R = TRI.isCallPreserved(R->first, TRI.PointerSize, Img.abiFormat())
                ? std::next(R)
                : State.Registers.erase(R);
    } else if (!Thunk) {
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
        if (Op.NumInputs == 1)
          Value = valueOf(State, Op.Inputs[0]);
        break;
      case NdOp::INT_ADD:
        if (Op.NumInputs == 2)
          if (const auto A = valueOf(State, Op.Inputs[0]))
            if (const auto C = valueOf(State, Op.Inputs[1]))
              Value = *A + *C;
        break;
      default:
        break;
      }
    }
    const NdVar &Out = Op.Output;
    if (Value && Out.Size < 8)
      *Value &= (uint64_t{1} << (8 * Out.Size)) - 1;
    if (Out.isReg() && Out.Size) {
      for (auto R = State.Registers.begin(); R != State.Registers.end();)
        R = overlaps(Out, NdVar::reg(R->first, TRI.PointerSize))
                ? State.Registers.erase(R)
                : std::next(R);
      if (Value && Out.Size == TRI.PointerSize)
        State.Registers[Out.Offset] = *Value;
    } else if (Out.isTemp() && Out.Size) {
      if (Value)
        State.Temporaries[Out.Offset] = {Out.Size, *Value};
      else
        State.Temporaries.erase(Out.Offset);
    }
  }

private:
  void solve() {
    Exit.assign(Func.Blocks.size(), std::nullopt);
    std::deque<size_t> Work;
    for (size_t B = 0; B < Func.Blocks.size(); ++B)
      Work.push_back(B);
    std::vector<bool> Queued(Func.Blocks.size(), true);
    while (!Work.empty()) {
      const size_t B = Work.front();
      Work.pop_front();
      Queued[B] = false;
      std::optional<Constants> Entry = entry(B);
      if (!Entry)
        continue;
      Constants State = std::move(*Entry);
      for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I)
        apply(State, B, I);
      if (Exit[B] && *Exit[B] == State.Registers)
        continue;
      Exit[B] = std::move(State.Registers);
      for (const int Succ : Func.Blocks[B].Succs)
        if (const auto It = Index.find(Succ);
            It != Index.end() && !Queued[It->second]) {
          Queued[It->second] = true;
          Work.push_back(It->second);
        }
    }
  }

  const BinaryImage &Img;
  const LowFunc &Func;
  const std::set<CallSite> &ThreadLocal;
  const TargetRegInfo &TRI;
  std::map<int, size_t> Index;
  std::vector<std::optional<std::map<uint64_t, uint64_t>>> Exit;
};

/// Whether \p Img has a thread-local variable section.
bool hasThreadLocalVariables(const BinaryImage &Img) {
  return std::any_of(Img.Sections.begin(), Img.Sections.end(),
                     [](const Section &Sec) {
                       return (Sec.Type & llvm::MachO::SECTION_TYPE) ==
                              llvm::MachO::S_THREAD_LOCAL_VARIABLES;
                     });
}

} // namespace

void liftDarwinThreadLocalCalls(const BinaryImage &Img, LowFunc &Func) {
  if (Img.Format != BinaryFormat::MachO ||
      (Img.Arch != Arch::X64 && Img.Arch != Arch::AArch64) ||
      !hasThreadLocalVariables(Img))
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  if (TRI.IntParamRegs.empty())
    return;
  const uint16_t PointerBytes = TRI.PointerSize;
  const NdVar Descriptor = NdVar::reg(TRI.IntParamRegs.front(), PointerBytes);
  // The calls of a word loaded in the call's block, each a candidate.
  std::map<CallSite, size_t> Candidates;
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    LowBlock &Block = Func.Blocks[B];
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const LowOp &Call = Block.Ops[I];
      if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
          !Call.Output.isReg() || Call.Output.Offset != TRI.IntReturnReg ||
          Call.Output.Size != PointerBytes)
        continue;
      const LowInstructionBoundary *Boundary = boundaryOf(Block, I);
      if (Block.hasInstructionBoundaries() &&
          (!Boundary || Boundary->Control != LowInstructionControl::Call))
        continue;
      const std::optional<size_t> LoadAt = calledWordLoad(Block, I);
      if (!LoadAt)
        continue;
      const LowOp &Load = Block.Ops[*LoadAt];
      if (Load.NumInputs == 1 && Load.Output.Size == PointerBytes &&
          Load.MemoryOrdering == NdMemoryOrdering::None &&
          Load.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        Candidates.emplace(CallSite{B, I}, *LoadAt);
    }
  }
  if (Candidates.empty())
    return;
  // A call is a thunk's where the word it calls comes from a descriptor's
  // thunk and the first argument register holds that descriptor.  Each thunk
  // found keeps the registers its call would have changed, which may show
  // another call's descriptor, so the search repeats until it finds none.
  std::set<CallSite> ThreadLocal;
  for (int Round = 0; Round < limits::ir::kDarwinThreadLocalCallsRoundLimit;
       ++Round) {
    const RegisterConstants Facts(Img, Func, ThreadLocal);
    bool Found = false;
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      auto Next = Candidates.lower_bound({B, 0});
      if (Next == Candidates.end() || Next->first.first != B)
        continue;
      Constants State = Facts.entry(B).value_or(Constants{});
      std::map<size_t, uint64_t> Loaded;
      for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
        const LowOp &Op = Func.Blocks[B].Ops[I];
        if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1)
          if (const auto Address = Facts.valueOf(State, Op.Inputs[0]))
            Loaded.emplace(I, *Address);
        if (const auto It = Candidates.find({B, I});
            It != Candidates.end() && !ThreadLocal.count(It->first)) {
          const auto Thunk = Loaded.find(It->second);
          if (Thunk != Loaded.end() &&
              Facts.valueOf(State, Descriptor) == Thunk->second &&
              isDarwinThreadLocalThunkSlot(Img, Thunk->second)) {
            ThreadLocal.insert(It->first);
            Found = true;
          }
        }
        Facts.apply(State, B, I);
      }
    }
    if (!Found)
      break;
  }
  for (const auto &[B, I] : ThreadLocal) {
    LowBlock &Block = Func.Blocks[B];
    LowOp &Call = Block.Ops[I];
    LowOp Read;
    Read.Opcode = NdOp::INTRINSIC;
    Read.Addr = Call.Addr;
    Read.Seq = Call.Seq;
    Read.Output = Call.Output;
    Read.addInput(NdVar::cst(
        static_cast<uint64_t>(Intrinsic::DarwinThreadLocalAddress), 2));
    Read.addInput(Descriptor);
    Call = Read;
    // The instruction no longer transfers control: its thunk returns.
    if (LowInstructionBoundary *Boundary = boundaryOf(Block, I)) {
      Boundary->Control = LowInstructionControl::None;
      Boundary->ControlFlags = LowInstructionControlFlag::None;
    }
  }
}

} // namespace neverd
