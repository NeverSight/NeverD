//===- MedFrameSuffix.cpp - Independent source frame suffixes -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Splitting a scalar off a borrowed buffer changes their relative addresses.
/// Prove the caller cannot observe that distance and the borrower can only
/// reach the suffix. Never partition or annotate the actual IR frame.
//===----------------------------------------------------------------------===//

#include "../abi/MedABIPassDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace neverd {
namespace {

bool supportedABI(const MedFunc &F, const BinaryImage &Image) {
  return Image.Arch == Arch::X64 && !Image.ExceptionMetadata.GoModule &&
         F.CC == (Image.abiFormat() == BinaryFormat::COFF
                      ? CallingConv::Win64
                      : CallingConv::SysV_AMD64);
}

bool ordinaryBody(const MedFunc &F) {
  return !F.Blocks.empty() && !F.SkippedSSA && !F.AnalystStackFrame &&
         !F.SourceParametersBound && !F.IsVariadic && F.MultiReturn.empty() &&
         F.FPParamScalarBytes.empty() && F.EntryKind == StackEntryKind::Call &&
         F.MutableStackParamHomes.empty() && !F.HasUnresolvedSEHFrame &&
         F.UnsafeIndirectBranchAddresses.empty() &&
         (!F.ExceptionMetadata ||
          F.ExceptionMetadata->Personality == ExceptionPersonality::None);
}

bool scalar(const MedVar &V) {
  return V.isConst() && !isAddressProvenance(V.Provenance);
}

bool transfersAddress(const MedOp &Op) {
  return (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ADD ||
          Op.Opcode == NdOp::INT_SUB) &&
         (Op.Output.Kind == MedVar::Reg || Op.Output.Kind == MedVar::Temp);
}

// A base alignment can satisfy a scalar access only when both the constant
// displacement and every index step preserve that alignment. A zero result
// leaves the original guarantee alone, independently of the bounds proof.
struct BufferAccess {
  unsigned Alignment = 1;
  bool Indexed = false;

  // A fixed-width borrow can keep its ordinary C spelling. Only change an
  // indexed borrower whose stride and all other accesses were understood.
  bool needsByteCopies() const { return Indexed && Alignment; }

  void note(unsigned Width, uint64_t Multiple) {
    if (!llvm::isPowerOf2_64(Width) || Width > sizeof(uint64_t) ||
        Multiple % Width)
      Alignment = 0;
    else if (Alignment)
      Alignment = std::max(Alignment, Width);
  }
};

/// Follow a pointer even through arithmetic for which its displacement is
/// unknown. A missing displacement is not evidence of a non-frame access.
class AddressUses {
  struct Definition {
    const MedBlock *Block = nullptr;
    const MedOp *Op = nullptr;
    const PhiNode *Phi = nullptr;
    llvm::SmallVector<const MedVar *, 2> Next;
    bool Derived = false;
    bool Partial = false;
  };
  MedValueMap<Definition> Values;
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  size_t &Work;

  const Definition *definition(const MedVar &V) const {
    if (V.isConst())
      return nullptr;
    const auto It = Values.find(medValueKey(V));
    return It == Values.end() ? nullptr : &It->second;
  }

  const MedOp *operation(const MedVar &V, NdOp Code) const {
    const auto *D = definition(V);
    return D && D->Op && D->Op->Opcode == Code && D->Op->Output.Size == V.Size
               ? D->Op
               : nullptr;
  }

  // An SSA identity can also name a narrower register view. Cancellation
  // and displacement bounds require the same pointer-width arithmetic.
  const MedOp *pointerArithmetic(const MedVar &V, NdOp Code) const {
    const auto *Op = operation(V, Code);
    return Op && V.Size == TRI.PointerSize && Op->Inputs[0].Size == V.Size &&
                   Op->Inputs[1].Size == V.Size
               ? Op
               : nullptr;
  }

  // Strip only transfers preserving every low byte the guard compares.
  MedVar lowWord(MedVar V, unsigned Width) {
    while (Work && !V.isConst()) {
      --Work;
      const auto *D = definition(V);
      if (!D || !D->Op)
        break;
      const auto &Op = *D->Op;
      if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
           (Op.Opcode == NdOp::SUBBYTES && scalar(Op.Inputs[1]) &&
            !Op.Inputs[1].ConstVal)) &&
          Op.Inputs[0].Size >= Width && Op.Inputs[0] != V)
        V = Op.Inputs[0];
      else
        break;
    }
    return V;
  }

  // Each incoming value of a bounded index is either a constant or the
  // actual word checked on the edge entering this PHI. No trip-count guess.
  bool boundedIndex(const MedVar &V, uint64_t Max) {
    if (V.isConst())
      return scalar(V) && V.ConstVal <= Max;
    const auto *D = definition(V);
    if (!D || !D->Phi || D->Phi->Args.empty() ||
        D->Phi->Args.size() != D->Block->Preds.size())
      return false;
    for (const auto &[Pred, In] : D->Phi->Args) {
      if (!Work || In.Size != V.Size || size_t(Pred) >= Func.Blocks.size())
        return false;
      --Work;
      if (scalar(In) && In.ConstVal <= Max)
        continue;
      const auto &From = Func.Blocks[Pred];
      if (From.Succs.size() != 2 || From.Ops.empty() ||
          !llvm::is_contained(From.Succs, D->Block->Id))
        return false;
      const auto &Branch = From.Ops.back();
      if (Branch.Dead || Branch.Opcode != NdOp::COND_BR ||
          !Branch.Inputs[0].isConst() ||
          Branch.Inputs[0].ConstVal != D->Block->StartAddr ||
          Func.Blocks[From.Succs[0]].StartAddr ==
              Func.Blocks[From.Succs[1]].StartAddr)
        return false;
      const auto *Guard = operation(Branch.Inputs[1], NdOp::INT_LESS);
      if (!Guard || !scalar(Guard->Inputs[1]) || !Guard->Inputs[1].ConstVal ||
          Guard->Inputs[1].ConstVal - 1 > Max ||
          Guard->Inputs[0].Size != V.Size ||
          lowWord(Guard->Inputs[0], V.Size) != lowWord(In, V.Size))
        return false;
    }
    return Work != 0;
  }

public:
  AddressUses(const MedFunc &Func, const TargetRegInfo &TRI, size_t &Work)
      : Func(Func), TRI(TRI), Work(Work) {}

  // A null root denotes the caller's stack pointer. For a register parameter
  // include the entry register as well as its bound Param occurrences.
  bool index(const MedVar *Root = nullptr) {
    std::vector<MedValueKey> Pending;
    const auto note = [&](const MedVar &V, const MedVar *Next) {
      // A direct stack variable can reload a pointer without using SP,
      // including from the outgoing or incoming argument slot.
      if (V.Kind == MedVar::Stack)
        return false;
      if (V.isConst() || V.Id < 0)
        return true;
      const auto Key = medValueKey(V);
      auto &D = Values[Key];
      D.Partial |= V.Size != TRI.PointerSize;
      if (Next)
        D.Next.push_back(Next);
      const bool Seed =
          Root ? V == *Root || (Root->RegOff != kNoParamReg &&
                                V.Kind == MedVar::Reg && V.SSAVer == 0 &&
                                V.RegOff / TRI.PointerSize ==
                                    Root->RegOff / TRI.PointerSize)
               : V.Kind == MedVar::Reg && TRI.isStackPointer(V.RegOff);
      if (Seed && !D.Derived) {
        D.Derived = true;
        Pending.push_back(Key);
      }
      return true;
    };
    for (const auto &Block : Func.Blocks) {
      if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
          Block.Ops.size() + Block.Phis.size() >= Work)
        return false;
      Work -= Block.Ops.size() + Block.Phis.size();
      for (const auto &Phi : Block.Phis) {
        if (Phi.ExceptionalEntry || Phi.Args.size() >= Work ||
            Phi.Output.Kind == MedVar::Stack)
          return false;
        Work -= Phi.Args.size();
        auto &D = Values[medValueKey(Phi.Output)];
        D.Phi = &Phi;
        D.Block = &Block;
        for (const auto &[Pred, In] : Phi.Args)
          if (!note(In, &Phi.Output))
            return false;
      }
      for (const auto &Op : Block.Ops) {
        if (Op.Dead)
          continue;
        if (Op.Output.Size) {
          if (Op.Output.Kind == MedVar::Stack)
            return false;
          auto &D = Values[medValueKey(Op.Output)];
          D.Op = &Op;
          D.Block = &Block;
        }
        const auto *Next = transfersAddress(Op) ? &Op.Output : nullptr;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (!note(Op.Inputs[I], Next))
            return false;
      }
    }
    for (const auto &Call : Func.CallInfos) {
      if (Call.Args.size() >= Work)
        return false;
      Work -= Call.Args.size();
      for (const auto &Arg : Call.Args)
        if (!note(Arg, nullptr))
          return false;
    }
    while (!Pending.empty()) {
      const auto Key = Pending.back();
      Pending.pop_back();
      const auto &Source = Values.find(Key)->second;
      if (Source.Partial)
        return false;
      for (const auto *Out : Source.Next) {
        if (Out->Size != TRI.PointerSize || !Work)
          return false;
        --Work;
        auto &D = Values.find(medValueKey(*Out))->second;
        if (!D.Derived) {
          D.Derived = true;
          Pending.push_back(medValueKey(*Out));
        }
      }
    }
    bool Escapes = false;
    visitReturnedRegisters(Func, TRI,
                           [&](const MedVar &V) { Escapes |= derived(V); });
    return !Escapes && Work;
  }

  bool derived(const MedVar &V) const {
    const auto *D = definition(V);
    return D && D->Derived;
  }

  // All arithmetic users must ultimately lead only to accounted-for
  // accesses. A comparison, truncation, return or capture observes an address.
  bool check(llvm::function_ref<bool(const MedBlock &, const MedOp &, unsigned)>
                 Accept) const {
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Dead || transfersAddress(Op))
          continue;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (derived(Op.Inputs[I]) && !Accept(Block, Op, I))
            return false;
      }
    return true;
  }

  bool within(const MedVar &Address, const MedVar &Base, uint64_t Last,
              unsigned Width, BufferAccess &Access) {
    // A register-backed parameter may be consumed as the incoming register.
    // Version zero alone is not proof: a first real write can use it too.
    const auto IsBase = [&](const MedVar &V) {
      if (V.Size != TRI.PointerSize)
        return false;
      if (V == Base)
        return true;
      if (Base.RegOff == kNoParamReg || V.Kind != MedVar::Reg ||
          V.RegOff != Base.RegOff || V.SSAVer != 0 || V.Id != Base.Id)
        return false;
      const auto *D = definition(V);
      return !D || !D->Block ||
             (D->Block == &Func.Blocks.front() && D->Op &&
              D->Op->Opcode == NdOp::COPY && D->Op->Inputs[0] == V);
    };
    const auto Ptr = lowWord(Address, TRI.PointerSize);
    if (IsBase(Ptr)) {
      Access.note(Width, 0);
      return true;
    }
    const auto *Add = pointerArithmetic(Ptr, NdOp::INT_ADD);
    if (!Add || !IsBase(lowWord(Add->Inputs[0], TRI.PointerSize)))
      return false;
    const auto &Offset = Add->Inputs[1];
    if (scalar(Offset)) {
      Access.note(Width, Offset.ConstVal);
      return Offset.ConstVal <= Last;
    }
    const auto *Mul = operation(Offset, NdOp::INT_MULT);
    if (Mul) {
      if (!scalar(Mul->Inputs[1]) || !Mul->Inputs[1].ConstVal)
        return false;
      Last /= Mul->Inputs[1].ConstVal;
    }
    const auto *Extend =
        operation(Mul ? Mul->Inputs[0] : Offset, NdOp::INT_ZEXT);
    if (!Extend || !boundedIndex(Extend->Inputs[0], Last))
      return false;
    const auto &Index = Extend->Inputs[0];
    const uint64_t Step = Mul ? Mul->Inputs[1].ConstVal : 1;
    Access.note(Width, scalar(Index) ? Step * Index.ConstVal : Step);
    Access.Indexed |= Width > 1 && !scalar(Index);
    return true;
  }

  // (B - p) + cursor, where cursor starts at p + zext(i) and advances
  // in this very block. The common p cancels in pointer-width arithmetic.
  // Every defined iteration accesses the retained suffix before advancing:
  // neither the first offset nor one step can wrap around to the prefix.
  bool forwardRead(const MedBlock &Block, const MedVar &Address,
                   EntryStackOffsetProof &Entry, int64_t Base,
                   int64_t Bytes) const {
    const auto *Sum = pointerArithmetic(Address, NdOp::INT_ADD);
    if (!Sum)
      return false;
    const auto *Diff = pointerArithmetic(Sum->Inputs[0], NdOp::INT_SUB);
    const auto *Cursor = definition(Sum->Inputs[1]);
    if (!Diff || Entry.offset(Diff->Inputs[0]) != Base || !Cursor ||
        !Cursor->Phi || Cursor->Block != &Block ||
        Cursor->Phi->Args.size() != 2 || Block.Preds.size() != 2 ||
        !llvm::is_contained(Block.Preds, Block.Id))
      return false;
    const auto *Common = definition(Diff->Inputs[1]);
    if (Common && Common->Block == &Block)
      return false;
    for (const auto &[From, V] : Cursor->Phi->Args) {
      const auto *Add = pointerArithmetic(V, NdOp::INT_ADD);
      if (!Add)
        return false;
      if (From == Block.Id) {
        const auto &Step = Add->Inputs[1];
        if (Add->Inputs[0] != Cursor->Phi->Output || !scalar(Step) ||
            !Step.ConstVal || Step.ConstVal > uint64_t(Bytes))
          return false;
      } else {
        const auto *Start = operation(Add->Inputs[0], NdOp::INT_ZEXT);
        if (!Start || Start->Inputs[0].Size > sizeof(uint32_t) ||
            Add->Inputs[1] != Diff->Inputs[1])
          return false;
      }
    }
    return true;
  }
};

unsigned memoryBytes(const MedOp &Op) {
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None || Op.SourceObserved ||
      Op.ReturnAddressRead)
    return 0;
  if (Op.Opcode == NdOp::LOAD)
    return Op.Output.Size;
  if (Op.Opcode == NdOp::STORE)
    return Op.Inputs[1].Size;
  return 0;
}

/// A leaf's formal must be the actual recovered argument. In particular a
/// missing Param or an unbound read of its incoming slot proves nothing.
bool borrowsSuffix(const MedFunc &Body, unsigned Arg, int64_t Bytes,
                   const TargetRegInfo &TRI, BinaryFormat Format, size_t &Work,
                   BufferAccess &Access) {
  if (!ordinaryBody(Body) || !Body.CallInfos.empty())
    return false;
  const auto &Param = Body.Params[Arg];
  const auto Layout = TRI.integerArgumentLayout(Format);
  const auto Register =
      Arg < Layout.Registers.size() ? Layout.Registers[Arg] : kNoParamReg;
  if (Param.Kind != MedVar::Param || Param.Id < 0 ||
      Param.Size != TRI.PointerSize || Param.RegOff != Register ||
      (Register == kNoParamReg && unsigned(Param.Id) != Arg))
    return false;

  AddressUses Uses(Body, TRI, Work);
  if (!Uses.index(&Param))
    return false;
  EntryStackOffsetProof Entry(Body, Arch::X64, Format);
  for (const auto &Block : Body.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          !Uses.derived(Op.Inputs[0]) && !Op.Inputs[0].isConst()) {
        // Only private frame words can be ignored. An unclassified reload
        // could give a second pointer not rooted at the formal.
        const auto At = Entry.offset(Op.Inputs[0]);
        const auto Width = memoryBytes(Op);
        if (!At || !Width || *At > -int64_t(Width))
          return false;
      }
    }
  bool Seen = false;
  const bool Safe =
      Uses.check([&](const MedBlock &, const MedOp &Op, unsigned I) {
        const auto Width = memoryBytes(Op);
        if (I || !Width || Width > Bytes)
          return false;
        Seen = true;
        return Uses.within(Op.Inputs[0], Param, Bytes - Width, Width, Access);
      });
  return Safe && Seen && Work;
}

// Choose the same formal when the borrower is opened on its own. Do not
// depend on a previously displayed caller or guess between possible inputs.
std::optional<unsigned> solePointerInput(const MedFunc &Func,
                                         const TargetRegInfo &TRI) {
  std::optional<unsigned> Arg;
  for (unsigned I = 0; I < Func.Params.size(); ++I) {
    const auto &P = Func.Params[I];
    if (P.Id < 0 || P.Size != TRI.PointerSize)
      continue;
    if (Arg)
      return std::nullopt;
    Arg = I;
  }
  return Arg;
}

} // namespace

bool sourceBufferByteCopies(const MedFunc &Func, const BinaryImage &Image) {
  // The bounded nonconstant index below requires a PHI. Most functions
  // need no def-use index at all, particularly callers with their own frames.
  if (!supportedABI(Func, Image) || !Func.CallInfos.empty() ||
      Func.Params.empty() || llvm::none_of(Func.Blocks, [](const MedBlock &B) {
        return !B.Phis.empty();
      }))
    return false;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Arg = solePointerInput(Func, TRI);
  if (!Arg)
    return false;
  // This selection is about the spelling of raw memory operations only.
  // The caller separately checks the *actual* extent on the same accesses.
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  BufferAccess Access;
  return borrowsSuffix(Func, *Arg, std::numeric_limits<int64_t>::max(), TRI,
                       Image.abiFormat(), Work, Access) &&
         Access.needsByteCopies();
}

std::optional<SourceFrameSuffix>
sourceFrameSuffix(const MedFunc &Func, const BinaryImage &Image,
                  llvm::function_ref<const MedFunc *(va_t)> Lookup) {
  const auto Format = Image.abiFormat();
  if (!Func.ObjectRegions || Func.ObjectRegions->Regions.size() != 1 ||
      Func.ObjectRegions->ByNumber || Func.ObjectRegions->ReturnsAgain ||
      Func.CallInfos.empty() || !ordinaryBody(Func) ||
      !supportedABI(Func, Image))
    return std::nullopt;

  // A separate array would no longer inherit the original stack residue.
  const auto &[Begin, End, KeepsLowBits] = Func.ObjectRegions->Regions.front();
  if (KeepsLowBits || End > 0 || Begin >= End)
    return std::nullopt;
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  AddressUses Uses(Func, TRI, Work);
  if (!Uses.index())
    return std::nullopt;
  EntryStackOffsetProof Entry(Func, Image.Arch, Format);
  const auto Layout = TRI.integerArgumentLayout(Format);
  const MedOp *Borrow = nullptr;
  const MedBlock *Passing = nullptr;
  const MedVar *Buffer = nullptr;
  std::optional<int64_t> Slot;
  BufferAccess Access;
  int64_t Base = 0;
  for (const auto &Call : Func.CallInfos) {
    for (unsigned I = 0; I < Call.Args.size(); ++I) {
      const auto &Arg = Call.Args[I];
      if (!Uses.derived(Arg))
        continue;
      const auto At = Entry.offset(Arg);
      if (Borrow || !At || *At <= Begin || *At >= End ||
          Arg.Size != TRI.PointerSize || Call.IsIndirect ||
          Call.SourceCallHint || Call.ArgumentsFromPrototype ||
          Call.ArgumentsInCalleeRegisterOrder || Call.VarArgFixedCount >= 0 ||
          Call.FloatingRegisterArgCount > 0 ||
          !Call.StackArgumentOffsets.empty() ||
          size_t(Call.BlockId) >= Func.Blocks.size())
        return std::nullopt;
      Passing = &Func.Blocks[Call.BlockId];
      if (size_t(Call.OpIdx) >= Passing->Ops.size())
        return std::nullopt;
      Borrow = &Passing->Ops[Call.OpIdx];
      if (Borrow->Dead || Borrow->Opcode != NdOp::CALL ||
          Borrow->SourceCallHint || Borrow->IsTailCall || !Borrow->NumInputs ||
          !Borrow->Inputs[0].isConst() ||
          Borrow->Inputs[0].ConstVal != Call.TargetAddr)
        return std::nullopt;
      Base = *At;
      Buffer = &Arg;
      if (I >= Layout.Registers.size()) {
        if (!Call.StackArgumentsCounted)
          return std::nullopt;
        const auto Stacks = sourceCallStackPointers(Func, Image.Arch, Work);
        const auto SP = Stacks.find(Borrow);
        if (SP == Stacks.end())
          return std::nullopt;
        const auto Stack = Entry.offset(SP->second);
        if (!Stack)
          return std::nullopt;
        const int64_t Offset =
            Layout.CallStackBase +
            int64_t(I - Layout.Registers.size()) * Layout.SlotBytes;
        if (*Stack > Begin - TRI.PointerSize - Offset)
          return std::nullopt;
        Slot = *Stack + Offset;
      }
      const auto *Body = Lookup(Call.TargetAddr);
      if (!Body || Body->CC != Func.CC || Body->Entry != Call.TargetAddr ||
          Body->Params.size() != Call.Args.size() ||
          !borrowsSuffix(*Body, I, End - Base, TRI, Format, Work, Access))
        return std::nullopt;
      // Both full C routes emit exact byte copies for this indexed leaf.
      // A plain typed dereference, in contrast, still needs its alignment.
      if (Access.needsByteCopies() && solePointerInput(*Body, TRI) == I)
        Access.Alignment = 1;
    }
  }
  if (!Borrow)
    return std::nullopt;

  int64_t Scalar = 0;
  bool Read = false, Written = false;
  const bool Safe =
      Uses.check([&](const MedBlock &Block, const MedOp &Op, unsigned I) {
        if (&Op == Borrow)
          return I && Op.Inputs[I] == *Buffer;
        if (I) {
          // A hidden outgoing store transports the same argument. A second
          // copy anywhere else could escape or be reloaded under another name.
          if (!Slot || &Block != Passing || &Op >= Borrow ||
              Op.Opcode != NdOp::STORE || !Op.PrologueSave ||
              Op.Inputs[I] != *Buffer || Entry.offset(Op.Inputs[0]) != Slot)
            return false;
          Slot.reset();
          return true;
        }
        const auto Width = memoryBytes(Op);
        if (!Width)
          return false;
        const auto At = Entry.offset(Op.Inputs[0]);
        if (!At) {
          // The forward cursor proves direction, not a multiple of its width.
          Access.note(Width, 1);
          return Op.Opcode == NdOp::LOAD &&
                 Uses.forwardRead(Block, Op.Inputs[0], Entry, Base, End - Base);
        }
        if (Op.PrologueSave)
          return *At <= Begin - Width || *At >= End;
        if (*At != Begin) {
          if (*At < Base || *At > End - Width)
            return false;
          Access.note(Width, *At - Base);
          return true;
        }
        if (Scalar && Width != Scalar)
          return false;
        Scalar = Width;
        Read |= Op.Opcode == NdOp::LOAD;
        Written |= Op.Opcode == NdOp::STORE;
        return true;
      });
  if (!Safe || !Work || !Read || !Written || Base - Begin <= Scalar ||
      (Base - Begin) % Scalar || (End - Base) % Scalar)
    return std::nullopt;
  return SourceFrameSuffix{End - Begin, Scalar, Base - Begin, Access.Alignment};
}

} // namespace neverd
