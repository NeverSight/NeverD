//===- MedFrameSuffix.cpp - Independent source frame suffixes -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Splitting a scalar off a borrowed buffer changes their relative addresses.
/// Prove the caller cannot observe that distance and the borrower can only
/// reach the suffix. Keeping a whole object permits a different, weaker
/// proof of alignment. Never partition or annotate the actual IR frame.
//===----------------------------------------------------------------------===//

#include "../abi/MedABIPassDetail.h"
#include "../abi/Win64WideFormat.h"
#include "MedFrameBorrow.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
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
    bool Read = false;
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
  bool index(const MedVar *Root = nullptr,
             const MedByteDemand *Demand = nullptr) {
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
      D.Read = true;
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
        // A narrow register view may be merged solely to keep the lifted
        // registers in sync. Only the whole-object proof supplies demand.
        if (Demand && Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.Size < TRI.PointerSize && !Demand->used(Phi.Output) &&
            !Demand->reads(Phi.Output) && !Demand->handsBack(Phi.Output))
          continue;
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
    visitReturnedRegisters(Func, TRI, [&](const MedVar &V) {
      if (V.isConst())
        return;
      if (auto It = Values.find(medValueKey(V)); It != Values.end()) {
        It->second.Read = true;
        Escapes |= It->second.Derived;
      }
    });
    return !Escapes && Work;
  }

  bool derived(const MedVar &V) const {
    const auto *D = definition(V);
    return D && D->Derived;
  }

  bool resultRead(const MedOp &Op) const {
    const auto *D = Op.Output.Size ? definition(Op.Output) : nullptr;
    return D && D->Read;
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
              unsigned Width, BufferAccess &Access,
              uint64_t *FixedOffset = nullptr) {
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
      if (FixedOffset)
        *FixedOffset = 0;
      Access.note(Width, 0);
      return true;
    }
    const auto *Add = pointerArithmetic(Ptr, NdOp::INT_ADD);
    if (!Add || !IsBase(lowWord(Add->Inputs[0], TRI.PointerSize)))
      return false;
    const auto &Offset = Add->Inputs[1];
    if (scalar(Offset)) {
      if (FixedOffset)
        *FixedOffset = Offset.ConstVal;
      Access.note(Width, Offset.ConstVal);
      return Offset.ConstVal <= Last;
    }
    if (FixedOffset)
      return false;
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

/// Match the recovered parameter, including stack arguments with no register.
bool boundParameter(const MedFunc &Body, unsigned Arg, const TargetRegInfo &TRI,
                    BinaryFormat Format) {
  const auto &Param = Body.Params[Arg];
  const auto Layout = TRI.integerArgumentLayout(Format);
  const auto Register =
      Arg < Layout.Registers.size() ? Layout.Registers[Arg] : kNoParamReg;
  return Param.Kind == MedVar::Param && Param.Id >= 0 &&
         Param.Size == TRI.PointerSize && Param.RegOff == Register &&
         (Register != kNoParamReg || unsigned(Param.Id) == Arg);
}

// A whole object can have several borrowers, and they need not be leaves.
// Keep this separate from the permission to move a suffix. We only follow
// one call edge, and only fixed accesses or a verified void byte operation
// can consume the borrowed pointer.
struct FixedAccess {
  BufferAccess Minimum;
  unsigned Element = 0;
  bool Seen = false;
  bool Transfer = false;
  bool WithinWord = true;
  // Starts are offsets in the original region. Each needs a full scalar
  // access of its own; a copy count or the distance to its neighbour
  // cannot supply a type.
  std::map<int64_t, bool> Words;

  void note(unsigned Width, int64_t Displacement) {
    Minimum.note(Width, Displacement);
    Element = Seen && Width != Element ? 0 : Width;
    Seen = true;
    if (Width == sizeof(uint64_t))
      if (auto It = Words.find(Displacement); It != Words.end())
        It->second = true;
  }
};

// A byte count bounds the access; it is not an alignment. Exclude routines
// returning a pointer (e.g. memcpy), which would introduce another alias.
uint64_t copyExtent(const MedOp &Op, unsigned I, const BinaryImage &Image,
                    const AddressUses &Uses) {
  if (Op.Opcode != NdOp::INDIR_CALL || !I || Op.NumInputs < 3 ||
      Op.IsTailCall || Op.SourceCallHint || !Op.Inputs[0].isConst() ||
      Uses.resultRead(Op))
    return 0;
  const auto Target = Op.Inputs[0].ConstVal;
  const auto &Length = Op.Inputs[Op.NumInputs - 1];
  if (!scalar(Length) || Length.Size != Image.getPointerSize() ||
      I > importBytePointerCount(Image, Target, Op.NumInputs - 1))
    return 0;
  const auto *Imp = Image.findImportAt(Target);
  return Imp && llvm::StringRef(Imp->Name).starts_with("Rtl") ? Length.ConstVal
                                                              : 0;
}

bool boundInputs(const MedOp &Op, llvm::ArrayRef<MedVar> Args) {
  if (Op.NumInputs != Args.size() + 1)
    return false;
  for (unsigned I = 1; I < Op.NumInputs; ++I)
    if (!detail::boundFrameInput(Args, Op, I))
      return false;
  return true;
}

const MedOp *borrowCall(const MedFunc &F, const MedCallInfo &Call) {
  if (Call.SourceCallHint || Call.ArgumentsInCalleeRegisterOrder ||
      Call.VarArgFixedCount >= 0 || Call.FloatingRegisterArgCount > 0 ||
      !Call.StackArgumentOffsets.empty() || Call.IndirectResultArgument ||
      size_t(Call.BlockId) >= F.Blocks.size())
    return nullptr;
  const auto &Ops = F.Blocks[Call.BlockId].Ops;
  if (size_t(Call.OpIdx) >= Ops.size())
    return nullptr;
  const auto &Op = Ops[Call.OpIdx];
  if (Op.Dead || Op.IsTailCall || Op.SourceCallHint || !Op.NumInputs ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Call.TargetAddr)
    return nullptr;
  if (Op.Opcode == NdOp::CALL && !Call.IsIndirect &&
      !Call.ArgumentsFromPrototype)
    return &Op;
  return Op.Opcode == NdOp::INDIR_CALL && boundInputs(Op, Call.Args) ? &Op
                                                                     : nullptr;
}

bool onlyByteCalls(const MedFunc &Body, const BinaryImage &Image,
                   const AddressUses &Uses) {
  // Some recovered arguments live only in call metadata. A nested call
  // cannot implicitly pass the pointer on to an unexamined borrower.
  for (const auto &Call : Body.CallInfos)
    for (unsigned I = 0; I < Call.Args.size(); ++I)
      if (Uses.derived(Call.Args[I])) {
        const auto *Op = borrowCall(Body, Call);
        if (!Op || !copyExtent(*Op, I + 1, Image, Uses))
          return false;
      }
  return true;
}

// An incoming stack parameter can also be read through its original slot.
// Require all explicit SP accesses in this borrower to stay in private
// storage; AddressUses already rejects bare Stack variables.
bool privateStack(const MedFunc &Body, const BinaryImage &Image,
                  const TargetRegInfo &TRI, size_t &Work) {
  AddressUses Stack(Body, TRI, Work);
  if (!Stack.index() || !onlyByteCalls(Body, Image, Stack))
    return false;
  EntryStackOffsetProof Entry(Body, Image.Arch, Image.abiFormat());
  return Stack.check([&](const MedBlock &, const MedOp &Op, unsigned I) {
    const auto Width = I ? copyExtent(Op, I, Image, Stack) : memoryBytes(Op);
    const auto At = Entry.offset(Op.Inputs[I]);
    return Width && At && *At < 0 && Width <= 0 - uint64_t(*At);
  });
}

bool fixedBorrow(const MedFunc &Body, unsigned Arg, uint64_t Bytes,
                 int64_t Displacement, const BinaryImage &Image,
                 const TargetRegInfo &TRI, size_t &Work, FixedAccess &Access,
                 std::optional<MedByteDemand> &Demand) {
  if (!ordinaryBody(Body) || !boundParameter(Body, Arg, TRI, Image.abiFormat()))
    return false;
  const auto &Param = Body.Params[Arg];
  // A narrow integer result can leave unrelated pointer bytes in a
  // register. Consult byte demand once for all arguments at this call.
  // Count the edges as well as the definitions before following them.
  if (!Demand && Body.DefinedReturnBytes &&
      Body.DefinedReturnBytes < TRI.PointerSize &&
      !medLeavesOtherRegisters(Body)) {
    size_t Count = 0;
    for (const auto &Block : Body.Blocks) {
      Count += Block.Ops.size() + Block.Phis.size();
      for (const auto &Phi : Block.Phis)
        Count += Phi.Args.size();
    }
    for (const auto &Call : Body.CallInfos)
      Count += Call.Args.size();
    if (Count >= Work)
      return false;
    Work -= Count;
    Demand.emplace(TRI, false);
    Demand->settle(Body, Count);
  }
  AddressUses Uses(Body, TRI, Work);
  if (!Uses.index(&Param, Demand ? &*Demand : nullptr) ||
      (Param.RegOff == kNoParamReg && !privateStack(Body, Image, TRI, Work)))
    return false;
  if (!onlyByteCalls(Body, Image, Uses))
    return false;
  bool Seen = false;
  const bool Safe = Uses.check([&](const MedBlock &, const MedOp &Op,
                                   unsigned I) {
    if (!I && Demand && Op.Opcode == NdOp::SUBBYTES &&
        Op.Output.Kind == MedVar::Temp && scalar(Op.Inputs[1]) &&
        Op.Inputs[1].ConstVal && !Op.SourceObserved && !medReadsInputsWhole(Op))
      return !Demand->reads(Op.Output) && !Demand->handsBack(Op.Output);
    const unsigned Width = I ? 0 : memoryBytes(Op);
    const uint64_t Size = I ? copyExtent(Op, I, Image, Uses) : Width;
    BufferAccess Local;
    uint64_t Offset;
    if (!Size || Size > Bytes ||
        !Uses.within(Op.Inputs[I], Param, Bytes - Size, Width ? Width : 1,
                     Local, &Offset) ||
        !Local.Alignment)
      return false;
    Access.WithinWord &= Offset + Size <= TRI.PointerSize;
    if (Width)
      Access.note(Width, Displacement);
    else
      Access.Transfer = true;
    Seen = true;
    return true;
  });
  return Safe && Seen && Work;
}

/// A leaf's formal must be the actual recovered argument. In particular a
/// missing Param or an unbound read of its incoming slot proves nothing.
bool borrowsSuffix(const MedFunc &Body, unsigned Arg, int64_t Bytes,
                   const TargetRegInfo &TRI, BinaryFormat Format, size_t &Work,
                   BufferAccess &Access) {
  if (!ordinaryBody(Body) || !Body.CallInfos.empty() ||
      !boundParameter(Body, Arg, TRI, Format))
    return false;
  const auto &Param = Body.Params[Arg];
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

const FrameRegion *readingRegion(const MedFunc &Func,
                                 const BinaryImage &Image) {
  if (!Func.ObjectRegions || Func.ObjectRegions->Regions.size() != 1 ||
      Func.ObjectRegions->ByNumber || Func.ObjectRegions->ReturnsAgain ||
      Func.ObjectRegions->Indexed || !ordinaryBody(Func) ||
      !supportedABI(Func, Image))
    return nullptr;
  const auto &R = Func.ObjectRegions->Regions.front();
  if (R.End > 0 || R.Begin >= R.End || Func.FrameSize <= 0 ||
      R.Begin < -Func.FrameSize)
    return nullptr;
  return &R;
}

// Require an exact imported function, not a recovered display name. Direct
// transfers need a real executable import veneer, never an address in its
// neighbourhood. Omitted stack operands still require their actual stores.
using RegisterWrites = std::array<const MedOp *, 4>;

bool kernelBorrowCall(const MedOp &Op, const MedCallInfo &Call,
                      const RegisterWrites &Writes, const BinaryImage &Image,
                      const std::set<va_t> &UserPrototypes,
                      const win64::FrameConsumer *Contract) {
  const size_t Regs = std::min(Writes.size(), Call.Args.size());
  if (Op.Dead || Op.IsTailCall || Op.SourceCallHint || Call.SourceCallHint ||
      Call.ArgumentsInCalleeRegisterOrder ||
      Call.FloatingRegisterArgCount > 0 ||
      (Call.IntegerRegisterArgCount >= 0 &&
       size_t(Call.IntegerRegisterArgCount) != Regs) ||
      Call.IndirectResultArgument || Call.Args.empty() || !Op.NumInputs ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Call.TargetAddr ||
      Op.Opcode != (Call.IsIndirect ? NdOp::INDIR_CALL : NdOp::CALL))
    return false;
  const auto *Import = Call.IsIndirect
                           ? Image.findImportAt(Call.TargetAddr)
                           : Image.findImportStubAt(Call.TargetAddr);
  const bool Format = Call.TargetName == "_snwprintf";
  const bool Vector = Call.TargetName == "HalGetInterruptVector";
  const llvm::StringRef Module = Contract ? llvm::StringRef(Contract->Module)
                                 : Vector ? "hal.dll"
                                          : "ntoskrnl.exe";
  if (!Import || (Call.IsIndirect && Import->IATAddr != Call.TargetAddr) ||
      Import->IsDelayImport || Import->Name != Call.TargetName ||
      !llvm::StringRef(Import->Module).equals_insensitive(Module) ||
      importCalleeName(Image, Call.TargetAddr) != Import->Name ||
      Call.VarArgFixedCount != (Format ? 3 : -1))
    return false;
  // A manually declared borrower supersedes the built-in contract even
  // when its arity and carrier widths happen to be unchanged.
  if (Contract && (UserPrototypes.count(Call.TargetAddr) ||
                   UserPrototypes.count(Import->IATAddr)))
    return false;
  if (Format &&
      (Call.Args.size() < 3 || Call.Args.size() > 4 ||
       llvm::any_of(Call.Args, [](const MedVar &V) { return V.Size != 8; })))
    return false;
  if (boundInputs(Op, Call.Args))
    return true;
  if (Contract && Call.ArgumentsFromPrototype && Call.StackArgumentsCounted &&
      Contract->Arity == Call.Args.size() && Regs < Call.Args.size())
    return boundInputs(Op, llvm::ArrayRef(Call.Args).take_front(Regs));
  if (Op.NumInputs != 1 || (!Format && !Vector))
    return false;
  // An implicit register argument must be the last full-width definition
  // since the previous call in this block. A prototype alone isn't a binding.
  for (size_t I = 0; I < Regs; ++I) {
    const auto &Arg = Call.Args[I];
    const auto *Def = Writes[I];
    if (Arg.Size != 8 || !Def || Def->Output.Size != Arg.Size ||
        (Def->Output != Arg &&
         (Def->Opcode != NdOp::COPY || Def->Inputs[0] != Arg ||
          Def->Inputs[0].Size != Arg.Size)))
      return false;
  }
  return true;
}

// The carrier of an outgoing address isn't a second object. Account for
// the exact hidden store, including its value, width and position relative
// to the actual SP at this call. An intervening overwrite kills the proof.
bool fixedStackInputs(const MedBlock &Block, const MedCallInfo &Call,
                      const IntegerArgumentLayout &Layout, int64_t SP,
                      int64_t Begin, EntryStackOffsetProof &Entry,
                      std::set<const MedOp *> *Carriers, size_t &Work) {
  const size_t Regs = Layout.Registers.size();
  const size_t Count = Call.Args.size() - Regs;
  const bool Implicit = !Call.IsIndirect && Call.StackArgumentOffsets.empty();
  if (Call.StackArgumentOffsets.size() != (Implicit ? 0 : Count) ||
      SP > Begin - Layout.CallStackBase - int64_t(Count) * Layout.SlotBytes)
    return false;
  for (size_t I = 0; I < Count; ++I) {
    const auto &Arg = Call.Args[Regs + I];
    const int64_t Offset = int64_t(I) * Layout.SlotBytes;
    if (!Implicit && Call.StackArgumentOffsets[I] != Offset)
      return false;
    const int64_t Slot = SP + Layout.CallStackBase + Offset;
    bool Bound = false;
    for (int K = Call.OpIdx; K > 0;) {
      if (!Work)
        return false;
      --Work;
      const auto &Op = Block.Ops[--K];
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        break;
      if (Op.Opcode != NdOp::STORE)
        continue;
      const auto At = Entry.offset(Op.Inputs[0]);
      const auto Width = memoryBytes(Op);
      if (!At || !Width)
        return false;
      if (*At >= Slot + Layout.SlotBytes || *At <= Slot - Width)
        continue;
      if (!Op.PrologueSave || *At != Slot || Width != Arg.Size ||
          Width > Layout.SlotBytes || Op.Inputs[1] != Arg)
        return false;
      if (Carriers)
        Carriers->insert(&Op);
      Bound = true;
      break;
    }
    if (!Bound)
      return false;
  }
  return true;
}

// A stack slot can have *two* lifetimes without being two independent
// objects. Index the actual borrows first, then check every direct access.
// A later in/out size may subsume an earlier ULONG only along a proved edge.
// No addresses, names or variable order from the C view enter this proof.
class FrameLifetimes {
  using Kind = SourceFrameObject::Kind;
  struct Site {
    const MedBlock *Block = nullptr;
    const MedOp *Op = nullptr;
  };
  struct Slot {
    Kind Type;
    Site Borrow;
    Site Write{};
    Site Read{};
    unsigned Members = 0;
  };

  const MedFunc &Func;
  int64_t Begin;
  int64_t End;
  size_t &Work;
  std::map<int64_t, Slot> Slots;

  // The caller has checked a forward CFG. Only claim dominance along a
  // single incoming chain, or from the entry. A sibling on a join is not
  // a reaching definition. Charge repeated walks to the same proof budget.
  bool before(Site A, Site B) const {
    if (!A.Op || !B.Op)
      return false;
    if (A.Block == B.Block)
      return A.Op < B.Op;
    if (!A.Block->Id)
      return true;
    while (B.Block->Id > A.Block->Id && B.Block->Preds.size() == 1 && Work) {
      --Work;
      B.Block = &Func.Blocks[B.Block->Preds.front()];
    }
    return A.Block == B.Block;
  }

  // The only observation of both halves must be on the zero successor
  // of a comparison of the *reloaded*, not the incoming, high half. The
  // low store dominates that successor. Thus the 64-bit input on Win64
  // is precisely (uint64_t)(uint32_t)low; the call can replace all 8 bytes.
  bool guarded(const Slot &Low, const Slot &High) const {
    if (High.Type != Kind::ULong || !High.Write.Op ||
        !before(High.Borrow, High.Read) || !before(Low.Write, High.Read))
      return false;
    const auto &From = *High.Read.Block;
    const auto &To = *Low.Borrow.Block;
    if (From.Role != MedBlockRole::Machine ||
        To.Role != MedBlockRole::Machine || From.Succs.size() != 2 ||
        From.Ops.size() < 3 || To.Preds.size() != 1 ||
        To.Preds.front() != From.Id || !llvm::is_contained(From.Succs, To.Id))
      return false;
    const auto &Test = From.Ops[From.Ops.size() - 2];
    const auto &Branch = From.Ops.back();
    const auto &Loaded = High.Read.Op->Output;
    if (Test.Dead || Branch.Dead || Branch.Opcode != NdOp::COND_BR ||
        Branch.NumInputs != 2 || !Branch.Inputs[0].isConst() ||
        (Test.Opcode != NdOp::INT_EQUAL && Test.Opcode != NdOp::INT_NOTEQUAL) ||
        Test.NumInputs != 2 || Test.Output != Branch.Inputs[1] ||
        Test.Output.Size != 1 || Branch.Inputs[1].Size != 1 || Loaded.Id < 0 ||
        Loaded != Test.Inputs[0] || Test.Inputs[0].Size != 4 ||
        !scalar(Test.Inputs[1]) || Test.Inputs[1].Size != 4 ||
        Test.Inputs[1].ConstVal)
      return false;
    const auto &Other =
        Func.Blocks[From.Succs.front() == To.Id ? From.Succs.back()
                                                : From.Succs.front()];
    return Other.Role == MedBlockRole::Machine &&
           Other.StartAddr != To.StartAddr &&
           Branch.Inputs[0].ConstVal == (Test.Opcode == NdOp::INT_EQUAL
                                             ? To.StartAddr
                                             : Other.StartAddr);
  }

  bool attribute(Slot &S, Site Here, int64_t Offset, unsigned Width,
                 EntryStackOffsetProof &Entry,
                 std::set<const MedOp *> &Carriers) {
    using Field = win64::AttributeField;
    if (Here.Op->Opcode != NdOp::STORE || !before(Here, S.Borrow))
      return false;
    const auto &Value = Here.Op->Inputs[1];
    for (const auto &F : win64::kAttributeFields) {
      if (Offset != F.Offset)
        continue;
      const unsigned Bit = 1u << (F.Offset / 8);
      if ((S.Members & Bit) || Width != F.bytes())
        return false;
      S.Members |= Bit;
      if (F.Type == Field::Descriptor) {
        const auto At = Entry.offset(Value);
        const auto Target = At ? Slots.find(*At) : Slots.end();
        if (Target == Slots.end() ||
            Target->second.Type != Kind::UnicodeString ||
            !before(Target->second.Borrow, Here))
          return false;
        // The record retains this link; no other member can hold an alias.
        Carriers.insert(Here.Op);
        return true;
      }
      return scalar(Value) &&
             (F.Type == Field::Pointer
                  ? !Value.ConstVal
                  : Offset || Value.ConstVal == win64::kAttributeBytes);
    }
    return false;
  }

public:
  FrameLifetimes(const MedFunc &F, int64_t Begin, int64_t End, size_t &Work)
      : Func(F), Begin(Begin), End(End), Work(Work) {}

  bool borrow(const MedBlock &Block, const MedOp &Op, const MedCallInfo &Call,
              const AddressUses &Uses, EntryStackOffsetProof &Entry) {
    const auto *C = win64::frameConsumer(Call.TargetName);
    if (!C || !Call.ArgumentsFromPrototype || Call.Args.size() != C->Arity)
      return false;
    for (unsigned I = 0; I < C->Arity; ++I) {
      const auto &Arg = Call.Args[I];
      const auto *Role = C->argument(I);
      if (!Role) {
        if (Uses.derived(Arg) || (I == C->LargeValue && Arg.Size != 8))
          return false;
        continue;
      }
      const auto At = Entry.offset(Arg);
      if (!At || Arg.Size != 8 || !Uses.derived(Arg) || *At < Begin ||
          *At > End - win64::borrowBytes(Role->Type) ||
          !Slots.emplace(*At, Slot{Role->Type, {&Block, &Op}}).second)
        return false;
      if (Role->Type == Kind::UnicodeString &&
          (Uses.resultRead(Op) || !Call.Args[1].isConst() ||
           !isExactAddressProvenance(Call.Args[1].Provenance)))
        return false;
    }
    return true;
  }

  bool access(const MedBlock &Block, const MedOp &Op, int64_t At,
              unsigned Width, EntryStackOffsetProof &Entry,
              std::set<const MedOp *> &Carriers) {
    if (At < Begin || (Width != 4 && Width != 8) || At > End - Width)
      return false;
    const Site Here{&Block, &Op};
    const bool Store = Op.Opcode == NdOp::STORE;
    const auto After = Slots.upper_bound(At);
    const auto It = After == Slots.begin() ? Slots.end() : std::prev(After);
    if (It == Slots.end() ||
        At - It->first >= win64::borrowBytes(It->second.Type)) {
      // An otherwise independent, directly accessed word. Coverage and
      // alignment of all the starts are checked together at the end.
      return Width == 8 && Store &&
             Slots.emplace(At, Slot{Kind::Word, {}, Here}).second;
    }
    auto &S = It->second;
    if (S.Type == Kind::ObjectAttributes)
      return attribute(S, Here, At - It->first, Width, Entry, Carriers);
    if (At != It->first)
      return false;
    switch (S.Type) {
    case Kind::ULong:
      if (Width != 4 || (Store ? S.Write.Op || !before(Here, S.Borrow)
                               : S.Read.Op || !before(S.Borrow, Here)))
        return false;
      (Store ? S.Write : S.Read) = Here;
      return true;
    case Kind::GuardedSize:
      if (Width != 4 || !before(Here, S.Borrow))
        return false;
      if (!Store)
        return before(S.Write, Here);
      S.Write = Here;
      return true;
    case Kind::LargeInteger:
    case Kind::Pointer:
      return !Store || Width == 8;
    default:
      return false;
    }
  }

  std::vector<SourceFrameObject> finish() const {
    std::vector<SourceFrameObject> Result;
    int64_t Next = Begin;
    bool Split = false;
    for (auto It = Slots.begin(); It != Slots.end(); ++It) {
      const auto &[At, S] = *It;
      const auto Width = win64::borrowBytes(S.Type);
      // A normal Win64 entry SP is eight-byte aligned. Verify the
      // original address as well as the emitted record displacement.
      const auto Alignment = std::min(Width, 8u);
      if (At < Next || At % Alignment || (At - Begin) % Alignment)
        return {};
      if (At != Next)
        Result.push_back({Kind::Unobserved, Next - Begin});
      Next = At + Width;
      Result.push_back({S.Type, At - Begin});
      if (S.Type == Kind::GuardedSize) {
        const auto High = std::next(It);
        if (High == Slots.end() || High->first != At + 4 ||
            !guarded(S, High->second))
          return {};
        It = High;
        Split = true;
      } else if (S.Type == Kind::ULong) {
        if (!S.Write.Op)
          return {};
        // Neither a widened carrier nor natural trailing padding authorizes
        // a wide access. Keep its unused four bytes inside this extent.
        const auto After = std::next(It);
        if ((After == Slots.end() ? End : After->first) == At + 8)
          Next += 4;
      } else if (S.Type == Kind::ObjectAttributes &&
                 S.Members != (1u << win64::kAttributeFields.size()) - 1) {
        return {};
      }
    }
    if (Next < End)
      Result.push_back({Kind::Unobserved, Next - Begin});
    if (!Split || !Work)
      return {};
    return Result;
  }
};

// Only literal units, %% and one promoted signed decimal are supported.
// Never assume a load retains a value observed in a different function
// (or at an earlier call). The count alone does not guarantee termination.
std::optional<size_t> maximumWideOutput(const MedCallInfo &Call,
                                        const BinaryImage &Image,
                                        size_t &Work) {
  const auto &Format = Call.Args[2];
  if (!Format.isConst() || !isExactAddressProvenance(Format.Provenance))
    return std::nullopt;
  const auto Text = win64WideFormat(Image, Format.ConstVal);
  if (!Text || Text->size() >= Work)
    return std::nullopt;
  Work -= Text->size();
  bool Decimal = false;
  size_t Units = 0;
  for (size_t I = 0; I < Text->size(); ++I) {
    if ((*Text)[I] != '%') {
      ++Units;
      continue;
    }
    if (++I == Text->size())
      return std::nullopt;
    if ((*Text)[I] == '%') {
      ++Units;
      continue;
    }
    if (Decimal || Call.Args.size() != 4 ||
        ((*Text)[I] != 'd' && (*Text)[I] != 'i'))
      return std::nullopt;
    Decimal = true;
    const auto &Value = Call.Args.back();
    if (Value.isConst() && !scalar(Value))
      return std::nullopt;
    Units += Value.isConst() ? std::to_string(int32_t(Value.ConstVal)).size()
                             : std::numeric_limits<int32_t>::digits10 + 2;
  }
  if (Decimal != (Call.Args.size() == 4))
    return std::nullopt;
  return Units;
}

} // namespace

std::map<uint64_t, uint64_t> sourceFrameZeroRuns(const MedFunc &Func,
                                                 const BinaryImage &Image,
                                                 uint64_t RecordBytes) {
  const auto *Region = readingRegion(Func, Image);
  if (!Region || uint64_t(Region->End - Region->Begin) != RecordBytes)
    return {};
  // Do not infer the input operation from the pretty-printed call. Only a
  // run of stores, separated at most by address calculations in one block,
  // can corroborate a fill introduced by the optimizer.
  EntryStackOffsetProof Entry(Func, Image.Arch, Image.abiFormat());
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  std::map<uint64_t, uint64_t> Runs;
  for (const auto &Block : Func.Blocks) {
    if (Block.Ops.size() >= Work || !Block.ExceptionalPreds.empty() ||
        !Block.ExceptionalSuccs.empty())
      return {};
    Work -= Block.Ops.size();
    int64_t Start = 0, End = 0;
    unsigned Stores = 0;
    const auto Finish = [&] {
      if (Stores > 1) {
        // Ambiguous starts are not a unique correspondence.
        auto [It, Added] = Runs.emplace(Start - Region->Begin, End - Start);
        if (!Added)
          It->second = 0;
      }
      Stores = 0;
    };
    for (const auto &Op : Block.Ops) {
      if (Op.Dead || (transfersAddress(Op) && !Op.SourceObserved))
        continue;
      if (Op.Opcode != NdOp::STORE || Op.PrologueSave ||
          !scalar(Op.Inputs[1]) || Op.Inputs[1].ConstVal) {
        Finish();
        continue;
      }
      const auto Size = memoryBytes(Op);
      const auto At = Entry.offset(Op.Inputs[0]);
      if (!Size || Size > 8 || !llvm::isPowerOf2_32(Size) || !At ||
          *At < Region->Begin || *At >= Region->End ||
          uint64_t(Region->End - *At) < Size) {
        Finish();
        continue;
      }
      if (Stores && *At != End)
        Finish();
      if (!Stores)
        Start = *At;
      End = *At + Size;
      ++Stores;
    }
    Finish();
  }
  return Runs;
}

// The GNU x86-64 stat family borrows a 144-byte, naturally eight-aligned
// record. Prove the actual pointer, the complete extent and all independent
// accesses before the reading view may give that record its own declaration.
static std::optional<SourceFrameObject>
fileStatusOutput(const MedFunc &F, const BinaryImage &Image,
                 const std::set<va_t> &UserPrototypes) {
  if (!F.CallInfos.empty() || !F.ObjectRegions ||
      F.ObjectRegions->Regions.empty() || F.ObjectRegions->Regions.size() > 2 ||
      F.ObjectRegions->ByNumber || F.ObjectRegions->ReturnsAgain ||
      F.ObjectRegions->Indexed || !ordinaryBody(F) || !supportedABI(F, Image) ||
      UserPrototypes.count(F.Entry) || Image.getPointerSize() != 8 ||
      !Image.ELFMetadata || linuxLibC(Image) != LinuxLibC::GNU ||
      elfInterpreterLibC(Image.ELFMetadata->Interpreter) != LinuxLibC::GNU)
    return std::nullopt;
  const auto &Regions = F.ObjectRegions->Regions;
  // An unclassified import can set BorrowAlignment. Recheck the actual
  // output binding and every address use below for this reading view only.
  const int64_t Start = Regions.front().Begin, End = Regions.front().End;
  constexpr int64_t Bytes = 144;
  if (F.FrameSize <= 0 || End > 0 || End <= Start || Start < -F.FrameSize ||
      Start % 8 != 0 || End - Start < Bytes || End - Start >= Bytes + 16 ||
      (Regions.size() == 2 && (Regions.back().Begin != End || End > -8 ||
                               Regions.back().End != End + 8)))
    return std::nullopt;
  const auto &Regs = getTargetRegInfo(Image.Arch);
  const auto Layout = Regs.integerArgumentLayout(Image.abiFormat());
  const MedOp *Output = nullptr;
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  for (const auto &B : F.Blocks) {
    if (B.Ops.size() >= Work || !B.ExceptionalPreds.empty() ||
        !B.ExceptionalSuccs.empty())
      return std::nullopt;
    Work -= B.Ops.size();
    for (const auto &Op : B.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      if (Op.Opcode != NdOp::CALL)
        continue;
      if (!Op.NumInputs || !Op.Inputs[0].isConst() || Op.SourceCallHint ||
          Op.IsTailCall)
        return std::nullopt;
      const auto Target = Op.Inputs[0].ConstVal;
      const auto *Import = Image.findImportStubAt(Target);
      if (!Import || Import->IsDelayImport ||
          importCalleeName(Image, Target) != Import->Name ||
          UserPrototypes.count(Target))
        return std::nullopt;
      const auto &Name = Import->Name;
      if (Op.NumInputs == 1) {
        if ((Op.DoesNotReturn && Name == "__stack_chk_fail") ||
            (Name == "__errno_location" && Op.IntegerCallSignature &&
             Op.IntegerCallSignature->Parameters.empty()))
          continue;
        return std::nullopt;
      }
      if (Output || (Name != "stat" && Name != "lstat" && Name != "fstat") ||
          Op.NumInputs != 3 || !Op.IntegerCallSignature ||
          Op.IntegerCallSignature->Parameters.size() != 2 || Op.DoesNotReturn ||
          &B != &F.Blocks.front() || Layout.Registers.size() < 2)
        return std::nullopt;
      for (unsigned I = 0; I < 2; ++I) {
        const auto &Arg = Op.IntegerCallSignature->Parameters[I];
        const unsigned Width = !I && Name == "fstat" ? 4 : 8;
        if (Arg.Kind != SourceABICarrierKind::IntegerRegister ||
            Arg.Register != Layout.Registers[I] || Arg.Bytes != Width ||
            Op.Inputs[I + 1].Size != Width)
          return std::nullopt;
      }
      Output = &Op;
    }
  }
  if (!Output)
    return std::nullopt;
  AddressUses Uses(F, Regs, Work);
  if (!Uses.index())
    return std::nullopt;
  EntryStackOffsetProof Entry(F, Image.Arch, Image.abiFormat());
  if (!Uses.derived(Output->Inputs[2]) ||
      Entry.offset(Output->Inputs[2]) != Start)
    return std::nullopt;
  bool Read = false;
  if (!Uses.check([&](const MedBlock &B, const MedOp &Op, unsigned I) {
        if (&Op == Output)
          return I == 2;
        if (I || (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE))
          return false;
        const auto At = Entry.offset(Op.Inputs[0]);
        const auto Width = memoryBytes(Op);
        if (!Width || !At || *At < Start || *At >= 0)
          return false;
        // Independent save/restore slots beyond the settled record are
        // not members, and neither is an adjacent guard.
        if (*At >= End)
          return Width == 8 && !(*At % 8) &&
                 (*At >= Regions.back().End ||
                  (Regions.size() == 2 && *At == End));
        if (Op.Opcode != NdOp::LOAD || Width != 4 || *At % Width ||
            *At + Width > Start + Bytes ||
            (&B == &F.Blocks.front() && &Op < Output))
          return false;
        Read = true;
        return true;
      }) ||
      !Read)
    return std::nullopt;
  SourceFrameObject Object{SourceFrameObject::Kind::LinuxX64Stat, 0};
  if (Regions.size() == 2) {
    const auto Guards = stackGuardWords(
        F, Image, [&](const MedVar &V) { return Entry.offset(V); });
    if (Guards.size() != 1 || !Guards.contains(End))
      return std::nullopt;
    Object.FollowingGuard = End;
  }
  return Object;
}

std::vector<SourceFrameObject>
sourceFrameObjects(const MedFunc &Func, const BinaryImage &Image,
                   const std::set<va_t> &UserPrototypes) {
  if (Image.Arch == Arch::X64 && Image.isELF()) {
    if (auto Status = fileStatusOutput(Func, Image, UserPrototypes))
      return {*Status};
    return {};
  }
  if (Func.CC != CallingConv::Win64 || Image.Format != BinaryFormat::COFF ||
      llvm::none_of(Func.CallInfos, [](const MedCallInfo &C) {
        return C.TargetName == "RtlInitUnicodeString" ||
               C.TargetName == "HalGetInterruptVector" ||
               win64::hasWholeBorrow(C.TargetName);
      }))
    return {};
  const auto *Region = readingRegion(Func, Image);
  if (!Region)
    return {};
  // The generic import analysis cannot rule out a numeric use of a
  // pointer. Recheck every consumer against the concrete contracts below
  // before separating objects. This grants no general alignment proof.
  const int64_t Begin = Region->Begin, End = Region->End;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.integerArgumentLayout(Image.abiFormat());
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  AddressUses Uses(Func, TRI, Work);
  if (!Uses.index())
    return {};
  EntryStackOffsetProof Entry(Func, Image.Arch, Image.abiFormat());
  const auto Position = [&](const MedVar &Arg) -> std::optional<int64_t> {
    if (Arg.Size != TRI.PointerSize || !Uses.derived(Arg))
      return std::nullopt;
    const auto At = Entry.offset(Arg);
    if (!At || *At < Begin || *At >= End)
      return std::nullopt;
    return *At;
  };

  using Kind = SourceFrameObject::Kind;
  struct Object {
    Kind Type;
    int64_t Required;
    const MedCallInfo &Origin;
    bool Terminated = true;
    bool Scanned = false;

    // In a forward CFG, an earlier call here or in the entry block
    // dominates this use. A sibling's initialization does not.
    bool ready(const MedBlock &Block, const MedOp &Op) const {
      return Origin.BlockId == Block.Id ? &Block.Ops[Origin.OpIdx] < &Op
                                        : Origin.BlockId == 0;
    }
  };
  std::map<int64_t, Object> Objects;
  std::optional<FrameLifetimes> Lifetimes;
  for (const auto &Call : Func.CallInfos) {
    const auto *Consumer = win64::frameConsumer(Call.TargetName);
    if (Consumer && llvm::any_of(Consumer->Arguments, [&](const auto &A) {
          return A.Type == Kind::GuardedSize && A.Position < Call.Args.size() &&
                 Uses.derived(Call.Args[A.Position]);
        })) {
      if (UserPrototypes.count(Func.Entry))
        return {};
      Lifetimes.emplace(Func, Begin, End, Work);
      break;
    }
  }
  const auto Observe = [&](const MedBlock &Block, const MedOp &Op,
                           const MedCallInfo &Call) {
    const auto &Args = Call.Args;
    const auto &Name = Call.TargetName;
    const auto External = [&](const MedVar &V) { return !Uses.derived(V); };
    if (llvm::all_of(Args, External))
      return Call.ArgumentsFromPrototype && Op.NumInputs == Args.size() + 1;
    if (Lifetimes)
      return Lifetimes->borrow(Block, Op, Call, Uses, Entry);
    const auto Known = [&](std::optional<int64_t> At, Kind Type) -> Object * {
      if (!At)
        return nullptr;
      const auto It = Objects.find(*At);
      if (It == Objects.end() || It->second.Type != Type ||
          !It->second.ready(Block, Op))
        return nullptr;
      return &It->second;
    };
    const auto Output = [&](unsigned Index, Kind Type, int64_t Width) {
      const auto At = Position(Args[Index]);
      return At && Objects.emplace(*At, Object{Type, Width, Call}).second;
    };
    if (Name == "HalGetInterruptVector")
      return Args.size() == 6 &&
             std::all_of(Args.begin(), Args.begin() + 4, External) &&
             Output(4, Kind::ByteOutput, 1) && Output(5, Kind::Word, 8);
    if (Name == "IoCreateDevice")
      return Args.size() == 7 && External(Args[0]) && External(Args[1]) &&
             Known(Position(Args[2]), Kind::UnicodeString) &&
             std::all_of(Args.begin() + 3, Args.begin() + 6, External) &&
             Output(6, Kind::PointerOutput, 8);

    const auto First = Position(Args[0]);
    if (!First)
      return false;
    if (Name == "_snwprintf") {
      const auto &Count = Args[1];
      const auto Max = maximumWideOutput(Call, Image, Work);
      return Max && scalar(Count) && Count.ConstVal &&
             Count.ConstVal <= uint64_t(End - *First) / 2 &&
             (Args.size() == 3 || External(Args[3])) &&
             Objects
                 .emplace(*First,
                          Object{Kind::WideBuffer, int64_t(Count.ConstVal * 2),
                                 Call, *Max < Count.ConstVal})
                 .second;
    }
    if (Name == "IoDeleteSymbolicLink")
      return Args.size() == 1 && Known(First, Kind::UnicodeString);
    if (Args.size() != 2)
      return false;
    if (Name == "RtlInitUnicodeString") {
      // Buffer retains the same address for the life of the descriptor.
      auto *Buffer = Known(Position(Args[1]), Kind::WideBuffer);
      if (!Buffer || Uses.resultRead(Op))
        return false;
      Buffer->Scanned = true;
      return Output(0, Kind::UnicodeString, 16);
    }
    if (!Known(First, Kind::UnicodeString))
      return false;
    if (Name == "IoCreateSymbolicLink")
      return Known(Position(Args[1]), Kind::UnicodeString) != nullptr;
    return (Name == "IoCreateNotificationEvent" ||
            Name == "IoCreateSynchronizationEvent") &&
           Output(1, Kind::Handle, 8);
  };

  std::map<const MedOp *, const MedCallInfo *> Calls;
  for (const auto &Call : Func.CallInfos) {
    if (size_t(Call.BlockId) >= Func.Blocks.size())
      return {};
    const auto &Ops = Func.Blocks[Call.BlockId].Ops;
    if (size_t(Call.OpIdx) >= Ops.size() ||
        !Calls.emplace(&Ops[Call.OpIdx], &Call).second)
      return {};
  }
  std::set<const MedOp *> Carriers;
  std::optional<std::map<const MedOp *, MedVar>> Stacks;
  for (const auto &Block : Func.Blocks) {
    if (Block.Ops.empty() || Block.Preds.empty() != (Block.Id == 0) ||
        llvm::any_of(Block.Preds,
                     [&](int Id) { return Id < 0 || Id >= Block.Id; }) ||
        llvm::any_of(Block.Succs, [&](int Id) {
          return Id <= Block.Id || size_t(Id) >= Func.Blocks.size();
        }))
      return {};
    RegisterWrites Writes{};
    for (const auto &Op : Block.Ops) {
      const auto It = Calls.find(&Op);
      if (It == Calls.end()) {
        if (Op.Dead)
          continue;
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR ||
            (Op.Opcode == NdOp::BRANCH && Block.Succs.size() != 1) ||
            (Op.Opcode == NdOp::COND_BR && Block.Succs.size() != 2))
          return {};
        if (Op.Output.Kind == MedVar::Reg && Op.Output.Size)
          for (size_t R = 0; R < Writes.size(); ++R)
            if (Op.Output.RegOff / TRI.PointerSize ==
                Layout.Registers[R] / TRI.PointerSize)
              Writes[R] =
                  Op.Output.RegOff == Layout.Registers[R] ? &Op : nullptr;
        continue;
      }
      const auto &Call = *It->second;
      const auto *Contract =
          Lifetimes ? win64::frameConsumer(Call.TargetName) : nullptr;
      if (!kernelBorrowCall(Op, Call, Writes, Image, UserPrototypes, Contract))
        return {};
      if (Call.Args.size() > Layout.Registers.size()) {
        // The verified HAL veneer has a fixed six-argument contract
        // even when no prototype supplied a stack count.
        if (!Call.StackArgumentsCounted &&
            (Call.IsIndirect || !Call.StackArgumentOffsets.empty() ||
             Call.TargetName != "HalGetInterruptVector"))
          return {};
        if (!Stacks)
          Stacks = sourceCallStackPointers(Func, Image.Arch, Work);
        const auto SP = Stacks->find(&Op);
        if (SP == Stacks->end())
          return {};
        const auto At = Entry.offset(SP->second);
        if (!At || !fixedStackInputs(Block, Call, Layout, *At, Begin, Entry,
                                     &Carriers, Work))
          return {};
      } else if (!Call.StackArgumentOffsets.empty()) {
        return {};
      }
      if (!Observe(Block, Op, Call))
        return {};
      Writes = {};
    }
  }

  // All other stack accesses must be accounted for, including hidden
  // stores of outgoing addresses and full-width reads of proved outputs.
  std::set<int64_t> Saved;
  if (!Uses.check([&](const MedBlock &Block, const MedOp &Op, unsigned I) {
        if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::CALL)
          return I != 0; // All live bindings were checked above.
        if (I)
          return Carriers.contains(&Op);
        // Lifting can maintain the low register view of a pointer passed
        // in a full argument register. A genuinely dead mirror observes
        // no address. Even one use (including a phi, call or live return)
        // makes this an ordinary truncation and blocks projection.
        if (Lifetimes && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
            Op.Inputs[0].Size == TRI.PointerSize && scalar(Op.Inputs[1]) &&
            !Op.Inputs[1].ConstVal && Op.Output.Kind == MedVar::Reg &&
            Op.Output.Id >= 0 && Op.Output.Size == 4 &&
            llvm::is_contained(Layout.Registers, Op.Output.RegOff) &&
            !Op.SourceObserved && !medReadsInputsWhole(Op))
          return !Uses.resultRead(Op);
        const auto Width = memoryBytes(Op);
        const auto At = Entry.offset(Op.Inputs[0]);
        if (!Width || !At)
          return false;
        if (*At >= End && *At <= -int64_t(Width) && Width == TRI.PointerSize) {
          if (Op.Opcode == NdOp::LOAD)
            return Saved.contains(*At);
          if (!Block.Id && Op.PrologueSave &&
              Op.Inputs[1].Kind == MedVar::Reg && !Op.Inputs[1].SSAVer &&
              !Uses.derived(Op.Inputs[1]))
            Saved.insert(*At);
        }
        if (Op.PrologueSave)
          return *At >= End ||
                 (Op.Opcode == NdOp::STORE && *At <= Begin - Width);
        if (Lifetimes)
          return Lifetimes->access(Block, Op, *At, Width, Entry, Carriers);
        const auto Slot = Objects.find(*At);
        if (Slot == Objects.end() || Width != Slot->second.Required)
          return false;
        const auto &O = Slot->second;
        if (Op.Opcode == NdOp::LOAD)
          return (O.Type == Kind::PointerOutput || O.Type == Kind::ByteOutput ||
                  O.Type == Kind::Word) &&
                 O.ready(Block, Op);
        return O.Type == Kind::Handle && scalar(Op.Inputs[1]) &&
               Op.Inputs[1].ConstVal == 0;
      }) ||
      !Work)
    return {};
  if (Lifetimes)
    return Lifetimes->finish();
  if (Objects.size() < 2)
    return {};

  // A region can start before the first borrowed object. No use in that
  // prefix passed the checks above. Keep offsets relative to the original
  // region; only the reader can verify it is declared as unused padding.
  // The next independently justified start bounds the storage, not the
  // formatter's count. A scan that may exceed this count must keep all
  // following wide storage contiguous. Never cut it at the next writer.
  std::vector<SourceFrameObject> Result;
  bool SharedTail = false;
  for (auto It = Objects.begin(); It != Objects.end(); ++It) {
    const auto &[Start, O] = *It;
    const auto Next = std::next(It);
    const auto Size = (Next == Objects.end() ? End : Next->first) - Start;
    const bool Wide = O.Type == Kind::WideBuffer;
    const bool Byte = O.Type == Kind::ByteOutput;
    if (Size < O.Required ||
        (Wide ? Size % 2 != 0 : Size != O.Required && !(Byte && Size == 8)) ||
        (Start - Begin) % (Wide   ? 2
                           : Byte ? 1
                                  : 8) ||
        (SharedTail && !Wide))
      return {};
    Result.push_back({SharedTail ? Kind::WideView : O.Type, Start - Begin});
    SharedTail |= O.Scanned && !O.Terminated;
  }
  return Result;
}

bool detail::fixedTransferBorrow(const MedFunc &Caller, const MedCallInfo &Call,
                                 const MedFunc &Body, const BinaryImage &Image,
                                 llvm::ArrayRef<unsigned> Positions,
                                 EntryStackOffsetProof &Offsets, size_t &Work) {
  if (!Work || Call.IsIndirect || Body.CC != Caller.CC ||
      Body.Entry != Call.TargetAddr || Body.Params.size() != Call.Args.size())
    return false;
  const auto *Op = borrowCall(Caller, Call);
  if (!Op)
    return false;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.integerArgumentLayout(Image.abiFormat());
  FixedAccess Access;
  std::optional<MedByteDemand> Demand;
  for (unsigned I : Positions) {
    const auto &Arg = Call.Args[I];
    if (I < Layout.Registers.size()) {
      if (!boundFrameInput(Call.Args, *Op, I + 1))
        return false;
    } else if (!Call.StackArgumentsCounted) {
      return false;
    }
    // Regions are not settled yet. Bound the walk by the caller's frame,
    // not a guessed object size. Presentation rechecks the final interval.
    const auto At = Offsets.offset(Arg);
    if (!At || *At >= 0 || *At < -Caller.FrameSize ||
        !fixedBorrow(Body, I, -*At, 0, Image, TRI, Work, Access, Demand))
      return false;
  }
  return Access.Transfer;
}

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

std::optional<SourceFrameAlignment>
sourceFrameAlignment(const MedFunc &Func, const BinaryImage &Image,
                     llvm::function_ref<const MedFunc *(va_t)> Lookup,
                     std::vector<SourceFrameObject> *Words) {
  if (Words)
    Words->clear();
  if (Func.CallInfos.empty() || Func.CC != CallingConv::Win64)
    return std::nullopt;
  const auto *Region = readingRegion(Func, Image);
  if (!Region || Region->BorrowAlignment)
    return std::nullopt;
  const int64_t Begin = Region->Begin, End = Region->End;
  const auto Format = Image.abiFormat();
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.integerArgumentLayout(Format);
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  AddressUses Uses(Func, TRI, Work);
  if (!Uses.index())
    return std::nullopt;
  EntryStackOffsetProof Entry(Func, Image.Arch, Format);
  FixedAccess Access;
  int64_t DirectEnd = Begin;
  std::map<const MedOp *, const MedCallInfo *> Calls;
  struct Transport {
    const MedBlock *Block;
    const MedOp *Call;
    const MedVar *Argument;
  };
  std::map<int64_t, Transport> Slots;
  std::optional<std::map<const MedOp *, MedVar>> Stacks;
  for (const auto &Call : Func.CallInfos) {
    const MedOp *Op = nullptr;
    const MedFunc *Body = nullptr;
    std::optional<MedByteDemand> Demand;
    for (unsigned I = 0; I < Call.Args.size(); ++I) {
      const auto &Arg = Call.Args[I];
      if (!Uses.derived(Arg))
        continue;
      if (!Op) {
        Op = borrowCall(Func, Call);
        if (!Op || !Calls.emplace(Op, &Call).second)
          return std::nullopt;
      }
      const auto At = Entry.offset(Arg);
      if (!At || *At < Begin || *At >= End || Arg.Size != TRI.PointerSize)
        return std::nullopt;
      const uint64_t Bytes = End - *At;
      if (Words)
        Access.Words.try_emplace(*At - Begin, false);
      if (Op->Opcode == NdOp::INDIR_CALL) {
        const auto Size = copyExtent(*Op, I + 1, Image, Uses);
        if (!Size || Size > Bytes)
          return std::nullopt;
        Access.WithinWord &= Size <= TRI.PointerSize;
        continue;
      }
      if (I < Layout.Registers.size()) {
        if (!detail::boundFrameInput(Call.Args, *Op, I + 1))
          return std::nullopt;
      } else {
        if (!Call.StackArgumentsCounted)
          return std::nullopt;
        if (!Stacks)
          Stacks = sourceCallStackPointers(Func, Image.Arch, Work);
        const auto SP = Stacks->find(Op);
        if (SP == Stacks->end())
          return std::nullopt;
        const auto Stack = Entry.offset(SP->second);
        const int64_t Offset =
            Layout.CallStackBase +
            int64_t(I - Layout.Registers.size()) * Layout.SlotBytes;
        if (!Stack || *Stack > Begin - TRI.PointerSize - Offset ||
            !Slots
                 .emplace(*Stack + Offset,
                          Transport{&Func.Blocks[Call.BlockId], Op, &Arg})
                 .second)
          return std::nullopt;
      }
      if (!Body)
        Body = Lookup(Call.TargetAddr);
      if (!Body || Body->CC != Func.CC || Body->Entry != Call.TargetAddr ||
          Body->Params.size() != Call.Args.size() ||
          !fixedBorrow(*Body, I, Bytes, *At - Begin, Image, TRI, Work, Access,
                       Demand))
        return std::nullopt;
    }
  }
  if (Calls.empty())
    return std::nullopt;
  // Require the same operands at the instruction and at its recovered call.
  // Each hidden transport store must name exactly one preceding ABI slot.
  const bool Safe =
      Uses.check([&](const MedBlock &Block, const MedOp &Op, unsigned I) {
        if (I) {
          if (const auto It = Calls.find(&Op); It != Calls.end())
            return detail::boundFrameInput(It->second->Args, Op, I);
          if (Op.Opcode != NdOp::STORE || !Op.PrologueSave)
            return false;
          const auto At = Entry.offset(Op.Inputs[0]);
          if (!At)
            return false;
          const auto It = Slots.find(*At);
          if (It == Slots.end() || &Block != It->second.Block ||
              &Op >= It->second.Call || Op.Inputs[I] != *It->second.Argument)
            return false;
          Slots.erase(It);
          return true;
        }
        const unsigned Width = memoryBytes(Op);
        const auto At = Entry.offset(Op.Inputs[0]);
        if (!Width || !At)
          return false;
        if (Op.PrologueSave)
          return *At <= Begin - Width || *At >= End;
        if (*At < Begin || *At > End - Width)
          return false;
        Access.note(Width, *At - Begin);
        DirectEnd = std::max(DirectEnd, *At + Width);
        return true;
      });
  if (!Safe || !Slots.empty() || !Work || !Access.Minimum.Alignment)
    return std::nullopt;
  const SourceFrameAlignment Whole{End - Begin, Access.Minimum.Alignment,
                                   Access.Element};
  // A separate partition needs more than naturally aligned scalar accesses.
  // Every consumer must stay in its own word, and every outgoing address
  // must still be in its actual argument slot. Keep the full unused suffix.
  if (!Words || !Access.WithinWord || Access.Words.size() < 2 ||
      Whole.Bytes % TRI.PointerSize)
    return Whole;
  int64_t Next = 0;
  for (const auto &[Offset, Full] : Access.Words) {
    if (!Full || Offset != Next || Whole.Bytes - Offset < TRI.PointerSize)
      return Whole;
    Next += TRI.PointerSize;
  }
  if (DirectEnd - Begin > Next)
    return Whole;
  for (const auto &[Op, Call] : Calls) {
    if (Op->Opcode != NdOp::CALL)
      continue;
    const auto Args = llvm::ArrayRef(Call->Args);
    const auto Regs = Layout.Registers.size();
    if (!boundInputs(*Op, Args.take_front(std::min(Regs, Args.size()))))
      return Whole;
    if (Args.size() <= Regs)
      continue;
    if (!Call->StackArgumentsCounted || !Stacks || !Stacks->contains(Op))
      return Whole;
    const auto SP = Entry.offset(Stacks->at(Op));
    if (!SP || !fixedStackInputs(Func.Blocks[Call->BlockId], *Call, Layout, *SP,
                                 Begin, Entry, nullptr, Work))
      return Whole;
  }
  for (const auto &Entry : Access.Words)
    Words->push_back({SourceFrameObject::Kind::Word, Entry.first});
  return Whole;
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
  const auto &[Begin, End, BorrowAlignment] =
      Func.ObjectRegions->Regions.front();
  if (BorrowAlignment || End > 0 || Begin >= End)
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
