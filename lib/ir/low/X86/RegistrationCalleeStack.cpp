//===- RegistrationCalleeStack.cpp - PE32 returning stack facts -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prove returning stack effects with separate parent and standalone entries.

#include "../../../loader/ReadOnlyBytesIndex.h"
#include "RegistrationABIPrivate.h"
#include "RegistrationAddress.h"
#include "RegistrationCRTData.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationFrame.h"
#include "RegistrationFrameBranch.h"
#include "RegistrationFrameEffects.h"
#include "RegistrationImportLoad.h"
#include "RegistrationMemoryPermissions.h"
#include "RegistrationOpaqueStack.h"
#include "RegistrationOrdinaryGraph.h"
#include "RegistrationPrecisionArguments.h"
#include "RegistrationSourceCall.h"
#include "RegistrationStackOwner.h"

#include "neverd/Limits.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/RegistrationCallEffects.h"
#include "neverd/ir/low/RegistrationSharedCall.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/RegistrationScopeGraph.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <deque>
#include <functional>
#include <map>
#include <new>
#include <set>
#include <utility>
#include <vector>

namespace neverd::registration_abi {
thread_local StackProofOwnerScope *StackProofOwnerScope::Current = nullptr;

StackProofOwnerScope::StackProofOwnerScope(RegistrationCallCalleeIndex &Index,
                                           size_t &Work)
    : Index(Index), Work(Work), Level(x86SEHStateAnalysisLevel()),
      Previous(Current) {
  Current = this;
}

StackProofOwnerScope::~StackProofOwnerScope() { Current = Previous; }

const detail::AbsoluteRelocationRootIndex *
StackProofOwnerScope::relocationRoots(const BinaryImage &Image) {
  return Current && Current->Index.ownsImage(Image)
             ? &Current->Index.absoluteRelocationRoots()
             : nullptr;
}

RegistrationCallCalleeIndex *
StackProofOwnerScope::find(const BinaryImage &Image, size_t *CumulativeWork) {
  if (!Current || !CumulativeWork || !Current->Index.ownsImage(Image) ||
      CumulativeWork != &Current->Work ||
      Current->Level != x86SEHStateAnalysisLevel() || hasActiveCxxCalleeProof())
    return nullptr;
  return &Current->Index;
}

bool hasImmutableCalleeInstruction(const BinaryImage &Image,
                                   const LowInstructionBoundary &Boundary,
                                   Decoder &Decoder) {
  if (readImmutableCodeBytes(Image, Boundary.Address, Boundary.Size))
    return true;
  const auto *Bytes = Image.readVA(Boundary.Address, Boundary.Size);
  DecodedInsn Insn;
  if (!Bytes ||
      !Decoder.decodeOne(Bytes, Boundary.Size, Boundary.Address, Insn) ||
      Insn.Size != Boundary.Size || !Insn.Raw || !Insn.Raw->detail)
    return false;
  const auto &X86 = Insn.Raw->detail->x86;
  std::vector<va_t> AbsoluteOperands;
  for (unsigned I = 0; I != X86.op_count; ++I) {
    const auto &Operand = X86.operands[I];
    // In a 32-bit flat address, a register can index a relocated image base.
    // Only the displacement is fixed up. The lifter adds the live register.
    if (Operand.type == X86_OP_MEM && X86.encoding.disp_size == 4 &&
        (Operand.mem.base == X86_REG_INVALID ||
         (X86.addr_size == 4 && Operand.mem.segment == X86_REG_INVALID)))
      AbsoluteOperands.push_back(Boundary.Address + X86.encoding.disp_offset);
    if (Operand.type == X86_OP_IMM && X86.encoding.imm_size == 4 &&
        (Insn.Id == X86_INS_MOV || Insn.Id == X86_INS_PUSH ||
         Insn.Id == X86_INS_ADD || Insn.Id == X86_INS_SUB))
      AbsoluteOperands.push_back(Boundary.Address + X86.encoding.imm_offset);
  }
  if (!readImmutablePE32CodeBytes(Image, Boundary.Address, Boundary.Size,
                                  AbsoluteOperands))
    return false;
  // The stronger frame/memory proof consumes LowIR address identities. A
  // checked opcode alone does not authorize freezing an unclassified fixup's
  // preferred bits. The stack-only proof below may instead forget those bits.
  // Relocated ADD/SUB immediates retain the lifter's exact address identity;
  // accepting their encoding never turns an image-address difference into a
  // constant displacement or a private-frame address.
  const auto Relocations = instructionRelocations(Image, Insn);
  for (va_t Field : AbsoluteOperands)
    if (!readImmutableCodeBytes(Image, Field, 4) &&
        llvm::count_if(Relocations.Addresses, [&](const auto &Operand) {
          return Operand.FieldVA == Field && Operand.Width == 4 &&
                 !Operand.PCRelativeFromInstructionEnd &&
                 Operand.EncodedValue ==
                     readLE<uint32_t>(Bytes + Field - Boundary.Address) &&
                 isExactAddressProvenance(Operand.Provenance);
        }) != 1)
      return false;
  return true;
}

std::optional<uint32_t> checkedNearReturnStackPop(const BinaryImage &Image,
                                                  va_t Address) {
  const auto Byte = readImmutableCodeBytes(Image, Address, 1);
  if (!Byte || ((*Byte)[0] != 0xc3 && (*Byte)[0] != 0xc2))
    return std::nullopt;
  if ((*Byte)[0] == 0xc3)
    return 0;
  const auto Encoding = readImmutableCodeBytes(Image, Address, 3);
  if (!Encoding)
    return std::nullopt;
  return readLE<uint16_t>(Encoding->data() + 1);
}

// At this particular return PC, ADD ESP, n bounds the argument prefix we
// supply to the source proof. Every access still has to pass its frame check.
// Authenticate the whole CALL and cleanup, including PE fixup overlaps.
uint32_t checkedCallerRelease(const BinaryImage &Image, va_t Call,
                              size_t &Work) {
  auto Bytes = readImmutablePE32CodeBytes(Image, Call, 8, {}, Work,
                                          limits::kMaxRegistrationEHStateWork);
  if (!Bytes || (*Bytes)[0] != 0xe8 || (*Bytes)[6] != 0xc4)
    return 0;
  uint32_t Size = 0;
  if ((*Bytes)[5] == 0x83 && (*Bytes)[7] < 0x80)
    Size = (*Bytes)[7];
  else if ((*Bytes)[5] == 0x81) {
    Bytes = readImmutablePE32CodeBytes(Image, Call, 11, {}, Work,
                                       limits::kMaxRegistrationEHStateWork);
    if (Bytes)
      Size = readLE<uint32_t>(Bytes->data() + 7);
  }
  if (Size % 4 ||
      Size >
          limits::ir::kRegistrationConditionalCalleeProveBoundSEHCalleeArgLimit)
    return 0;
  return Size;
}

} // namespace neverd::registration_abi

namespace neverd {
namespace {
using registration_abi::chargeCalleeWork;
using registration_abi::checkedNearReturnStackPop;
using registration_state::FrameState;
using registration_state::FrameTransfer;
using registration_state::FrameValue;
constexpr uint32_t CallerWordBytes = sizeof(uint32_t);
using NestedStackProof =
    std::function<std::optional<RegistrationCalleeStackContract>(va_t,
                                                                 uint32_t)>;

// Each CRT initializer receives no caller words and returns with cdecl cleanup.
// The walk may stop at any callback, so every possible prefix must preserve
// the bindings it inherited.
template <typename Prove>
std::optional<std::set<va_t>> initializerImports(llvm::ArrayRef<va_t> Targets,
                                                 Prove &&Check, size_t &Work) {
  std::set<va_t> Required;
  for (va_t Target : Targets) {
    const auto Callback = Check(Target);
    if (!Callback || Callback->ImportVeneer || Callback->StackPopBytes != 0 ||
        !Callback->PreservesImportBindings ||
        !chargeCalleeWork(Work, Callback->RequiredImports.size() + 1))
      return std::nullopt;
    Required.insert(Callback->RequiredImports.begin(),
                    Callback->RequiredImports.end());
  }
  return Required;
}

bool endsInReturn(const LowBlock &Block) {
  return !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::RETURN;
}

/// On ordinary continuation CPUID and XGETBV write only their result GPRs.
/// The caller has checked this block's instruction boundaries and bytes.
bool isReturningCPUQuery(const BinaryImage &Image, const LowBlock &Block,
                         const LowOp &Op, const FrameValue &SP, size_t &Work) {
  if (Op.NumInputs < 2 || Op.Output != NdVar::reg(x86reg::RAX, 8))
    return false;
  const bool Cpuid = Op.Inputs[0] == NdVar::cst(uint64_t(Intrinsic::Cpuid), 2);
  if (Cpuid) {
    if (Op.NumInputs != 3 || Op.Inputs[1] != NdVar::reg(x86reg::RAX, 4))
      return false;
  } else if (Op.NumInputs != 2 ||
             Op.Inputs[0] != NdVar::cst(uint64_t(Intrinsic::Xgetbv), 2)) {
    return false;
  }
  if (Op.Inputs[Op.NumInputs - 1] != NdVar::reg(x86reg::RCX, 4))
    return false;
  static constexpr uint64_t CpuOutputs[] = {x86reg::RAX, x86reg::RBX,
                                            x86reg::RCX, x86reg::RDX};
  static constexpr uint64_t XcrOutputs[] = {x86reg::RAX, x86reg::RDX};
  const auto Outputs =
      Cpuid ? llvm::ArrayRef(CpuOutputs) : llvm::ArrayRef(XcrOutputs);
  const auto &Bounds = Block.InstructionBoundaries;
  if (!chargeCalleeWork(Work,
                        std::bit_width(Bounds.size()) + Outputs.size() + 4))
    return false;
  const auto It = llvm::lower_bound(
      Bounds, Op.Addr, [](const auto &B, va_t A) { return B.Address < A; });
  const unsigned Size = Cpuid ? 2 : 3;
  if (It == Bounds.end() || It->Address != Op.Addr || It->Size != Size ||
      It->OpCount != 1 + Outputs.size() || &Block.Ops[It->FirstOp] != &Op)
    return false;
  const auto *Bytes = Image.readVA(Op.Addr, Size);
  if (!Bytes || Bytes[0] != 0x0f ||
      (Cpuid ? Bytes[1] != 0xa2 : Bytes[1] != 0x01 || Bytes[2] != 0xd0))
    return false;
  if (Cpuid) {
    // CPUID also writes the nonvolatile EBX. MSVC pushes it in the private
    // frame and pops it after optionally moving the CPU result to a GPR.
    if (!SP.Offset || *SP.Offset > -4 || SP != FrameValue::frame(*SP.Offset) ||
        It == Bounds.begin() || It[-1].Size != 1 || It + 1 == Bounds.end())
      return false;
    auto Pop = It + 1;
    const bool HasMove = Pop->Size == 2;
    if (HasMove)
      ++Pop;
    if (Pop == Bounds.end() || Pop->Size != 1)
      return false;
    const auto *Save = Image.readVA(It[-1].Address, HasMove ? 6 : 4);
    if (!Save || Save[0] != 0x53 || Save[HasMove ? 5 : 3] != 0x5b)
      return false;
    if (HasMove) {
      // MOV r32,EBX in either encoding. A write to ESP moves the pop.
      const uint8_t ModRM = Save[4];
      const bool FromEBX =
          (Save[3] == 0x8b && (ModRM & 0xc7) == 0xc3 && ModRM != 0xe3) ||
          (Save[3] == 0x89 && (ModRM & 0xf8) == 0xd8 && ModRM != 0xdc);
      if (!FromEBX)
        return false;
    }
  }
  // Each copy reads a fresh, undefined LowIR temporary in this instruction.
  // The ordinary transfer below therefore drops every earlier result-GPR fact.
  for (size_t N = 0; N != Outputs.size(); ++N) {
    const auto &Copy = Block.Ops[It->FirstOp + 1 + N];
    if (Copy.Opcode != NdOp::COPY || Copy.Output != NdVar::reg(Outputs[N], 4) ||
        Copy.NumInputs != 1 || !Copy.Inputs[0].isTemp() ||
        Copy.Inputs[0].Size != 4)
      return false;
  }
  return true;
}

// A contiguous range of fully written words in this block's current stack
// allocation. Only accessibility crosses the nested call, never contents.
struct WrittenStackWords {
  int32_t Begin = 0;
  int32_t End = 0;

  void trim(const FrameValue &SP) {
    if (Begin == End)
      return;
    if (!SP.Offset || SP != FrameValue::frame(*SP.Offset) || *SP.Offset >= End)
      *this = {};
    else
      Begin = std::max(Begin, *SP.Offset);
  }

  void observe(const LowOp &Op, const FrameTransfer &Transfer,
               const FrameValue &SP, bool Closed) {
    if (!Closed) {
      *this = {};
      return;
    }
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.Inputs[1].Size != CallerWordBytes || !SP.Offset ||
        *SP.Offset > -int32_t(CallerWordBytes) ||
        SP != FrameValue::frame(*SP.Offset) ||
        Transfer.read(Op.Inputs[0]) != SP)
      return;
    const int32_t Top = *SP.Offset + int32_t(CallerWordBytes);
    if (Begin == End || Top < Begin || *SP.Offset > End)
      End = Top;
    else
      End = std::max(End, Top);
    Begin = *SP.Offset;
  }

  bool covers(int32_t SP, uint32_t Bytes) const {
    return Begin <= SP && int64_t(SP) + Bytes <= End;
  }
};

struct StackBody {
  const BinaryImage &Image;
  const LowFunc &Source;
  va_t FunctionEntry;
  size_t &Work;
  const ExceptionAddressRange *Preserved = nullptr;
  Decoder Dec;
  std::map<int, const LowBlock *> Blocks;
  std::map<va_t, int> Entries;
  std::map<int, bool> Immutable;
  std::map<va_t, std::set<uint32_t>> VariantConstants;
  std::map<std::pair<va_t, int>, va_t> ImportLoads;
  std::map<std::pair<va_t, int>, va_t> ImportDataLoads;
  std::set<va_t> ImportSlots;
  llvm::SmallVector<std::pair<int, va_t>, 4> OrdinaryBlockImports;
  llvm::SmallPtrSet<const LowOp *, 2> BindingPreservingInitializers;
  llvm::DenseMap<const LowOp *, uint32_t> DataAddressReturns;
  struct BoundCall {
    uint32_t ReadableBytes;
    RegistrationCalleeStackContract Contract;
  };
  llvm::DenseMap<const LowOp *, BoundCall> BoundCalls;
  llvm::SmallPtrSet<const LowBlock *, 2> MultiwordCallBlocks;
  uint32_t ArgumentReadBytes = 0;
  uint32_t ReadableArgumentBytes = 0;
  bool CheckedArgumentReadBytes = false;
  bool PreservesImportBindings = false;
  bool PreservesImportBindingsWithCallerWord = false;
  std::optional<RegistrationStandardStream> StandardStreamReturn;
  bool BindingLostOnCallerRead = false;
  bool Valid = false;

  StackBody(const BinaryImage &Image, const LowFunc &Function, size_t &Work,
            va_t OrdinaryEntry = InvalidVA,
            const ExceptionAddressRange *Preserved = nullptr)
      : Image(Image), Source(Function), FunctionEntry(Function.Entry),
        Work(Work), Preserved(Preserved) {
    if (!Function.hasCompleteLiftCoverage() || !Dec.init(Image))
      return;
    if (auto Error = validateLowInstructionBoundaries(
            Function, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      return;
    }
    for (const auto &Block : Function.Blocks) {
      if (!chargeCalleeWork(Work, Block.Ops.size() + 1) ||
          !Blocks.emplace(Block.Id, &Block).second ||
          !Entries.emplace(Block.StartAddr, Block.Id).second)
        return;
    }
    if (OrdinaryEntry != InvalidVA) {
      const auto Root = Entries.find(OrdinaryEntry);
      if (Root == Entries.end())
        return;
      std::vector<int> Pending{Root->second};
      std::set<int> Reached;
      while (!Pending.empty()) {
        const int Id = Pending.back();
        Pending.pop_back();
        if (!chargeCalleeWork(Work, 1) || !Blocks.count(Id))
          return;
        if (!Reached.insert(Id).second)
          continue;
        const auto &Successors = Blocks.at(Id)->Succs;
        if (!chargeCalleeWork(Work, Successors.size()))
          return;
        Pending.insert(Pending.end(), Successors.begin(), Successors.end());
      }
      // Other address-taken entries remain in the source CFG. This ordinary
      // invocation cannot execute their calls or depend on their IAT slots.
      // A separately called interior gets its own view rooted at that entry.
      if (!chargeCalleeWork(Work, Blocks.size() + Entries.size()))
        return;
      std::erase_if(Blocks,
                    [&](const auto &B) { return !Reached.count(B.first); });
      std::erase_if(Entries,
                    [&](const auto &E) { return !Reached.count(E.second); });
    }
    collectImports(OrdinaryEntry);
  }

  StackBody(const StackBody &Parent, va_t Entry)
      : Image(Parent.Image), Source(Parent.Source),
        FunctionEntry(Parent.FunctionEntry), Work(Parent.Work) {
    // The parent already validated the immutable source's complete instruction
    // boundaries and block identities. Build only this entry's reachable view;
    // do not copy and prune the entire parent for every local call.
    if (!Parent.Valid || !Dec.init(Image))
      return;
    const auto Root = Parent.Entries.find(Entry);
    if (Root == Parent.Entries.end())
      return;
    std::vector<int> Pending{Root->second};
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (!chargeCalleeWork(Work, 1))
        return;
      const auto Found = Parent.Blocks.find(Id);
      if (Found == Parent.Blocks.end())
        return;
      const LowBlock &Block = *Found->second;
      if (!Blocks.emplace(Id, &Block).second)
        continue;
      if (!chargeCalleeWork(Work, Block.Succs.size() + 1) ||
          !Entries.emplace(Block.StartAddr, Id).second)
        return;
      Pending.insert(Pending.end(), Block.Succs.begin(), Block.Succs.end());
    }
    collectImports(Entry);
  }

  void addBlockImport(const LowBlock &Block, va_t Slot) {
    ImportSlots.insert(Slot);
    if (!Source.ExceptionMetadata && Blocks.size() > 1)
      OrdinaryBlockImports.emplace_back(Block.Id, Slot);
  }

  void collectImports(va_t OrdinaryEntry) {
    bool HasCachedCall = false;
    bool HasCRTData = false;
    for (const auto &[Id, Block] : Blocks) {
      if (!chargeCalleeWork(Work, Block->Ops.size() + 1))
        return;
      for (const auto &Op : Block->Ops) {
        HasCachedCall |= Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
                         Op.Inputs[0].Size == 4 && !Op.Inputs[0].isConst();
        // A possible absolute MOV requests the complete shared instruction
        // receipt below. A literal matching an IAT address proves nothing.
        if (!HasCRTData && OrdinaryEntry != InvalidVA &&
            !Source.ExceptionMetadata && Op.Opcode == NdOp::COPY &&
            Op.NumInputs == 1)
          if (const auto Address =
                  registration_state::imageAddressConstant(Op.Inputs[0]))
            HasCRTData = registration_abi::isCheckedRegistrationCRTDataSlot(
                Image, *Address);
      }
    }
    if (HasCachedCall || HasCRTData)
      for (const auto &[Id, Block] : Blocks)
        for (const auto &Boundary : Block->InstructionBoundaries) {
          if (auto Load = registration_abi::checkedRegistrationImportLoad(
                  Image, *Block, Boundary, Work,
                  HasCRTData ? registration_abi::RegistrationImportLoadPolicy::
                                   IncludeCRTData
                             : registration_abi::RegistrationImportLoadPolicy::
                                   CallableOnly)) {
            auto &Loads =
                Load->Storage ==
                        registration_abi::RegistrationImportLoad::Kind::CRTData
                    ? ImportDataLoads
                    : ImportLoads;
            if (!Loads
                     .emplace(std::make_pair(Boundary.Address, Load->OpSeq),
                              Load->Slot)
                     .second)
              return;
            addBlockImport(*Block, Load->Slot);
          }
          // An absent match must not hide exhaustion inside the query.
          if (!chargeCalleeWork(Work, 1))
            return;
        }
    for (const auto &[Id, Block] : Blocks) {
      if (!chargeCalleeWork(Work, Block->Ops.size() + 1))
        return;
      // Both stack cleanup and cached targets depend on the live binding.
      for (const auto &Op : Block->Ops)
        if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() && Op.Inputs[0].Size == 4 &&
            Op.Inputs[0].Offset <= UINT32_MAX)
          addBlockImport(*Block, Op.Inputs[0].Offset);
    }
    Valid = true;
  }

  bool hasOnlyReturnTerminals(va_t Entry) {
    std::vector<int> Pending{Entries.at(Entry)};
    std::set<int> Visited;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (!chargeCalleeWork(Work, 1) || !Blocks.count(Id))
        return false;
      if (!Visited.insert(Id).second)
        continue;
      const auto &Block = *Blocks.at(Id);
      if (Block.Succs.empty() && !endsInReturn(Block))
        return false;
      if (!chargeCalleeWork(Work, Block.Succs.size()))
        return false;
      Pending.insert(Pending.end(), Block.Succs.begin(), Block.Succs.end());
    }
    return true;
  }

  bool hasBoundResultCandidate() {
    // This is an admission to bounded path checking, not a result fact.
    // Actual arguments, current bindings and branch feasibility are proved
    // during transfer. Other unsupported terminals retain the fast refusal
    // before recursive callee discovery consumes a sibling's work allowance.
    for (const auto &[Id, Block] : Blocks) {
      if (!chargeCalleeWork(Work, Block->Ops.size() + 1))
        return false;
      for (const auto &Op : Block->Ops) {
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
          continue;
        const auto Slot =
            registration_state::checkedCRTCallSlot(Image, Op, Work);
        if (!Slot)
          continue;
        if (registration_state::isCheckedControlFPSlot(Image, *Slot))
          return true;
        const auto *Imported = Image.findImportAt(*Slot);
        if (Imported &&
            registration_abi::registrationCRTAccessorAccess(*Imported) ==
                registration_abi::CRTDataAccess::WriteInt)
          return true;
      }
    }
    return false;
  }

  bool collectInitializerImports(const LowBlock &Block, const LowOp &Op,
                                 va_t Slot, const NestedStackProof &Nested) {
    const auto Table = registration_state::checkedCRTInitializerTable(
        Image, Block, Op, Slot, Work);
    if (!Table)
      return true;
    const auto Required = initializerImports(
        Table->Targets, [&](va_t Target) { return Nested(Target, 0); }, Work);
    if (!Required)
      return Work < limits::kMaxRegistrationEHStateWork;
    for (va_t Dependency : *Required)
      addBlockImport(Block, Dependency);
    BindingPreservingInitializers.insert(&Op);
    return true;
  }

  bool hasPushedWord(const LowBlock &Block, const LowOp &Op) {
    if (&Op == Block.Ops.data() || (&Op)[-1].Opcode != NdOp::STORE)
      return false;
    const auto *Call = registration_state::checkedRegistrationDirectCall(
        Image, Source, Op, Work);
    if (!Call || Call == Block.InstructionBoundaries.data())
      return false;
    const auto &Previous = Call[-1];
    if (Previous.Address + Previous.Size != Op.Addr ||
        !chargeCalleeWork(Work, Previous.Size + 1))
      return false;
    const auto *Bytes = Image.readVA(Previous.Address, Previous.Size);
    DecodedInsn Push;
    if (!Bytes ||
        !Dec.decodeOne(Bytes, Previous.Size, Previous.Address, Push) ||
        Push.Size != Previous.Size || Push.Id != X86_INS_PUSH || !Push.Raw ||
        !Push.Raw->detail)
      return false;
    const auto &Operands = Push.Raw->detail->x86;
    return Operands.op_count == 1 && Operands.operands[0].size == 4 &&
           llvm::all_of(Operands.prefix,
                        [](uint8_t Prefix) { return !Prefix; });
  }

  bool collectCalleeImports(const NestedStackProof &Nested, bool Ordinary) {
    // Collect before transfer: a store can invalidate a dependency of a
    // later direct helper, including a veneer hidden behind another helper.
    const bool CheckGetters = Ordinary && Image.Format == BinaryFormat::COFF &&
                              !Image.DataAddressRelocOperands.empty();
    for (const auto &[Id, Block] : Blocks) {
      if (!chargeCalleeWork(Work, Block->Ops.size() + 1))
        return false;
      for (const auto &Op : Block->Ops) {
        if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
            Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
            Op.Inputs[0].Size != 4)
          continue;
        std::optional<va_t> Slot;
        if (Op.Opcode == NdOp::CALL) {
          if (CheckGetters) {
            if (auto Address =
                    registration_state::checkedRegistrationDataAddressReturn(
                        Image, Source, Op, Work)) {
              DataAddressReturns.try_emplace(&Op, *Address);
              continue;
            }
          }
          const va_t Target = Op.Inputs[0].Offset;
          auto Callee = Nested(Target, 0);
          const bool Bound =
              Ordinary &&
              (!Callee || Callee->PreservesImportBindingsWithCallerWord) &&
              hasPushedWord(*Block, Op);
          uint32_t BoundBytes = CallerWordBytes;
          if (Bound) {
            if (!Callee) {
              Callee = Nested(Target, CallerWordBytes);
              if (!Callee) {
                BoundBytes = registration_abi::checkedCallerRelease(
                    Image, Op.Addr, Work);
                if (BoundBytes > CallerWordBytes) {
                  Callee = Nested(Target, BoundBytes);
                  if (Callee)
                    MultiwordCallBlocks.insert(Block);
                }
              }
            } else {
              // The independent stack proof already visited every return.
              // Only this particular call may discharge its read condition.
              Callee->PreservesImportBindings = true;
              Callee->PreservesImportBindingsWithCallerWord = false;
            }
          }
          if (Callee) {
            if (!chargeCalleeWork(Work, Callee->RequiredImports.size() + 1))
              return false;
            for (va_t Binding : Callee->RequiredImports)
              addBlockImport(*Block, Binding);
            if (Callee->ImportVeneer)
              Slot = Callee->RequiredImports.front();
            if (Bound)
              BoundCalls.try_emplace(&Op,
                                     BoundCall{BoundBytes, std::move(*Callee)});
          }
          if (!chargeCalleeWork(Work, 1))
            return false;
        } else {
          Slot = Op.Inputs[0].Offset;
        }
        if (Ordinary && Slot &&
            !collectInitializerImports(*Block, Op, *Slot, Nested))
          return false;
      }
    }
    return true;
  }

  std::optional<RegistrationCalleeStackContract>
  calleeAt(const LowOp &Op, const FrameValue &SP,
           const WrittenStackWords &Words, const NestedStackProof &Nested) {
    const auto It = BoundCalls.find(&Op);
    if (It == BoundCalls.end() || !SP.Offset ||
        SP != FrameValue::frame(*SP.Offset) ||
        *SP.Offset > -int32_t(CallerWordBytes))
      return Nested(Op.Inputs[0].Offset, 0);
    // The last word has a checked adjacent PUSH. A wider borrow must also
    // cover every byte at this occurrence, after any intervening cleanup.
    const auto &[Bytes, Contract] = It->second;
    if (Bytes > CallerWordBytes && !Words.covers(*SP.Offset, Bytes))
      return Nested(Op.Inputs[0].Offset, 0);
    if (!chargeCalleeWork(Work, Contract.RequiredImports.size() + 1))
      return std::nullopt;
    return Contract;
  }

  bool immutableInstruction(const LowInstructionBoundary &Boundary) {
    if (readImmutableCodeBytes(Image, Boundary.Address, Boundary.Size))
      return true;
    const auto *Bytes = Image.readVA(Boundary.Address, Boundary.Size);
    DecodedInsn Insn;
    if (!Bytes ||
        !Dec.decodeOne(Bytes, Boundary.Size, Boundary.Address, Insn) ||
        Insn.Size != Boundary.Size || !Insn.Raw || !Insn.Raw->detail)
      return false;
    const auto &X86 = Insn.Raw->detail->x86;
    std::vector<va_t> Operands;
    bool Memory = false, Immediate = false;
    for (unsigned I = 0; I != X86.op_count; ++I) {
      const auto &Operand = X86.operands[I];
      Memory |= Operand.type == X86_OP_MEM && Operand.mem.base != X86_REG_EIP &&
                Operand.mem.base != X86_REG_RIP;
      Immediate |= Operand.type == X86_OP_IMM;
    }
    if (Memory && X86.encoding.disp_size == 4)
      Operands.push_back(Boundary.Address + X86.encoding.disp_offset);
    // HIGHLOW is an absolute field, never a relative branch/call encoding.
    if (Immediate && X86.encoding.imm_size == 4 &&
        Boundary.Control == LowInstructionControl::None)
      Operands.push_back(Boundary.Address + X86.encoding.imm_offset);
    if (!readImmutablePE32CodeBytes(Image, Boundary.Address, Boundary.Size,
                                    Operands))
      return false;
    // The opcode is immutable, but these operand values may change with the
    // load address. The stack-only query below forgets unclassified values;
    // exact addresses retain their separate identity in the frame domain.
    // This grants no callee memory, return-value or native-EH authority.
    auto &Constants = VariantConstants[Boundary.Address];
    for (va_t Operand : Operands)
      Constants.insert(readLE<uint32_t>(Bytes + Operand - Boundary.Address));
    return true;
  }

  uint32_t uniformReturnPop() {
    if (CheckedArgumentReadBytes)
      return ArgumentReadBytes;
    CheckedArgumentReadBytes = true;
    std::optional<uint32_t> Pop;
    for (const auto &[Id, Block] : Blocks) {
      if (!chargeCalleeWork(Work, Block->InstructionBoundaries.size() + 1))
        return 0;
      for (const auto &Boundary : Block->InstructionBoundaries)
        if (Boundary.Control == LowInstructionControl::Return) {
          const auto Current =
              checkedNearReturnStackPop(Image, Boundary.Address);
          if (!Current || (Pop && *Pop != *Current))
            return 0;
          Pop = Current;
        }
    }
    ArgumentReadBytes = Pop.value_or(0);
    return ArgumentReadBytes;
  }

  uint32_t callerArgumentBytes(NdOp Opcode) {
    const uint32_t Pop = uniformReturnPop();
    return Opcode == NdOp::LOAD ? std::max(Pop, ReadableArgumentBytes) : Pop;
  }

  LowOp stackOperation(const LowOp &Op) const {
    LowOp Abstract = Op;
    const auto Constants = VariantConstants.find(Op.Addr);
    for (unsigned I = 0; I != Abstract.NumInputs; ++I) {
      auto &Input = Abstract.Inputs[I];
      if (Input.isConst() && !isExactAddressProvenance(Input.Provenance) &&
          (isAddressProvenance(Input.Provenance) ||
           (Constants != VariantConstants.end() &&
            Constants->second.count(uint32_t(Input.Offset)))))
        // RAM is an unknown abstract value to FrameTransfer. This temporary
        // view is never emitted, and cannot turn a relocated literal (or a
        // numerically equal internal operand) into a fixed frame offset.
        Input = NdVar::ram(0, Input.Size);
    }
    return Abstract;
  }

  bool immutableBlock(int Id) {
    if (!chargeCalleeWork(Work, 1))
      return false;
    auto [It, New] = Immutable.emplace(Id, false);
    if (!New)
      return It->second;
    for (const auto &Boundary : Blocks.at(Id)->InstructionBoundaries)
      if (!chargeCalleeWork(Work, 1 + Boundary.Size) ||
          !immutableInstruction(Boundary))
        return false;
    return It->second = true;
  }

  bool losesEntryStackBeforeCall(va_t Entry) {
    FrameState State;
    State.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(0);
    FrameTransfer Transfer(State, 0);
    std::set<int> Seen;
    int Id = Entries.at(Entry);
    while (Seen.insert(Id).second) {
      if (!chargeCalleeWork(Work, 1) || !Blocks.count(Id) ||
          !immutableBlock(Id))
        return false;
      const auto &Block = *Blocks.at(Id);
      for (const auto &Op : Block.Ops) {
        size_t Width = Op.Output.Size;
        for (unsigned I = 0; I != Op.NumInputs; ++I)
          Width += Op.Inputs[I].Size;
        if (!chargeCalleeWork(Work, 1 + Width) || Op.Opcode == NdOp::CALL ||
            Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::RETURN ||
            (Op.Opcode == NdOp::INTRINSIC &&
             !registration_state::isFramePreservingIntrinsic(Op)))
          return false;
        Transfer.beginInstruction(Op.Addr);
        const auto Abstract = stackOperation(Op);
        Transfer.write(Abstract, Transfer.evaluate(Abstract, false), 0);
      }
      // This register-only proof never stores frame coordinates in memory.
      // Once every GPR has lost the entry coordinate, a later CALL's stack
      // pop cannot recreate it. Instruction temporaries do not cross blocks.
      if (llvm::none_of(State.Registers,
                        [](const auto &Value) { return Value.Offset; }))
        return true;
      if (Block.Succs.size() != 1)
        return false;
      Id = Block.Succs.front();
    }
    return false;
  }
};

struct CxxStackPaths {
  std::optional<coff_loader::X86CxxPrologueCall> Entry;
  std::map<int, coff_loader::X86CxxEpilogueCall> Exits;
  std::set<std::pair<va_t, int>> NoReturnCalls;
};

std::optional<CxxStackPaths> cleanupCxxStackPaths(StackBody &Body,
                                                  const LowFunc &Function) {
  const auto &EH = *Function.ExceptionMetadata;
  const auto &States = *Function.RegistrationStates;
  if (!EH.Cxx || EH.CodeRange.Begin != Function.Entry ||
      !EH.Cxx->TryBlocks.empty() || !EH.Registration->Scopes.empty() ||
      States.Blocks.size() != Function.Blocks.size() ||
      !States.CallFrameEffectsComplete || !States.CleanupFrameEffectsComplete ||
      !States.CxxContinuationsComplete)
    return std::nullopt;
  CxxStackPaths Paths;
  if (!chargeCalleeWork(Body.Work, Function.Blocks.size() +
                                       States.ChainAccesses.size() + 1))
    return std::nullopt;
  Paths.Entry = getCheckedX86RegistrationCxxPrologueCall(Body.Image, Function);
  if (States.CxxPrologue && !Paths.Entry)
    return std::nullopt;
  const auto Handler = coff_loader::getCheckedX86CxxHandlerABI(Body.Image, EH);
  if (!Handler)
    return std::nullopt;
  Body.ImportSlots.insert(Handler->Dispatch.IATVA);
  for (const auto &Block : Function.Blocks) {
    if (!chargeCalleeWork(Body.Work,
                          Block.Ops.size() + States.ChainAccesses.size() + 1))
      return std::nullopt;
    if (Paths.Entry)
      if (auto Exit = getCheckedX86RegistrationCxxEpilogueCall(Body.Image,
                                                               Function, Block))
        Paths.Exits.emplace(Block.Id, *Exit);
    for (const auto &Op : Block.Ops) {
      const auto *Effect = States.callFrameEffect(Op.Addr, Op.Seq);
      if (!Effect || !Effect->DoesNotReturn)
        continue;
      if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 4 ||
          Effect->Target != Op.Inputs[0].Offset ||
          Effect->CalleeIndex >= States.CalleeContracts.size())
        return std::nullopt;
      const auto &Contract = States.CalleeContracts[Effect->CalleeIndex];
      if (Contract.isCxxParent()) {
        const auto Current = getCheckedX86RegistrationCxxCalleeABI(
            Body.Image, Effect->Target, &Body.Work);
        if (!Current || !Current->DoesNotReturn ||
            !hasSameX86RegistrationCxxEffects(Contract, *Current, Body.Work) ||
            Current->RequiredImports.empty() ||
            !chargeCalleeWork(Body.Work, Current->RequiredImports.size() + 1))
          return std::nullopt;
        Body.ImportSlots.insert(Current->RequiredImports.begin(),
                                Current->RequiredImports.end());
        Paths.NoReturnCalls.emplace(Op.Addr, Op.Seq);
        continue;
      }
      std::optional<va_t> Slot;
      if (Contract.isRuntimeThrow()) {
        if (const auto Import = getCheckedX86RegistrationThrowImportABI(
                Body.Image, Effect->Target, &Body.Work))
          Slot = Import->IATVA;
      } else if (const auto Throw = getCheckedX86RegistrationThrowCalleeABI(
                     Body.Image, Effect->Target, &Body.Work))
        Slot = Throw->ImportIATVA;
      if (!Slot || !chargeCalleeWork(Body.Work, 1))
        return std::nullopt;
      // Omitting a nonreturning path is itself a live import dependency.
      // A caller that replaced this slot cannot borrow the normal RET proof.
      Paths.NoReturnCalls.emplace(Op.Addr, Op.Seq);
      Body.ImportSlots.insert(*Slot);
    }
  }
  return Paths;
}

std::optional<uint32_t>
stackPopForPreparedBody(StackBody &Body, va_t Entry,
                        const NestedStackProof &NestedPop,
                        const LowFunc *Registration = nullptr,
                        const std::set<int> *RegistrationParents = nullptr,
                        const CxxStackPaths *CxxPaths = nullptr) {
  const auto &Image = Body.Image;
  size_t &Work = Body.Work;
  const auto &Blocks = Body.Blocks;
  const LowBlock *First = Blocks.at(Body.Entries.at(Entry));
  FrameState Initial;
  Initial.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
      FrameValue::frame(Registration ? 4 : 0);
  std::map<int, FrameState> Incoming{{First->Id, Initial}};
  std::deque<int> Pending{First->Id};
  std::set<int> Queued{First->Id};
  std::set<int> ParentBlocks;
  if (Registration) {
    if (!RegistrationParents)
      return std::nullopt;
    ParentBlocks = *RegistrationParents;
    for (const auto &Scope :
         Registration->ExceptionMetadata->Registration->Scopes) {
      if (Scope.IsFinally)
        continue;
      const auto It = Body.Entries.find(Scope.HandlerVA);
      if (It == Body.Entries.end() || !ParentBlocks.count(It->second))
        continue;
      // The SEH dispatcher restores established EBP for an except body.
      // Its stack and memory values require independent evidence. In
      // particular, a saved-SP reload cannot inherit an opaque call's
      // unproved memory preservation through registration-state facts.
      FrameState Handler;
      Handler.ImportBindingsIntact = false;
      Handler.Registers[x86reg::RBP / x86reg::GeneralRegStride] =
          FrameValue::frame(0);
      auto [Root, New] = Incoming.emplace(It->second, Handler);
      if ((New || Root->second.merge(Handler)) &&
          Queued.insert(It->second).second)
        Pending.push_back(It->second);
    }
  }
  std::optional<uint32_t> Pop;
  bool PreservesEntryImports = !Registration && !CxxPaths;
  bool PreservesWithCallerWord = PreservesEntryImports;
  bool ReturnsSameStream = PreservesEntryImports;
  std::optional<RegistrationStandardStream> ReturnedStream;
  while (!Pending.empty()) {
    const int Id = Pending.front();
    Pending.pop_front();
    Queued.erase(Id);
    FrameState State = Incoming.at(Id);
    const auto &Block = *Blocks.at(Id);
    if (!Body.immutableBlock(Id) || (Registration && !ParentBlocks.count(Id)))
      return std::nullopt;
    FrameTransfer Transfer(State, 0);
    registration_abi::PrecisionArguments Arguments;
    registration_abi::CRTDataProof CRTData;
    const bool TrackWrittenWords = Body.MultiwordCallBlocks.contains(&Block);
    WrittenStackWords Written;
    std::optional<uint32_t> FollowingCRTArgument;
    bool DoesNotReturn = false;
    for (const auto &Op : Block.Ops) {
      size_t Width = Op.Output.Size;
      for (unsigned I = 0; I != Op.NumInputs; ++I)
        Width += Op.Inputs[I].Size;
      if (!chargeCalleeWork(Work, 1 + Width))
        return std::nullopt;
      Transfer.beginInstruction(Op.Addr);
      const auto Abstract = Body.stackOperation(Op);
      const bool IsCall =
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
      const bool CheckEntryBindings = PreservesWithCallerWord && !IsCall;
      const bool TrackCRTData =
          !Registration && !CxxPaths &&
          (CRTData.active() || !Body.ImportDataLoads.empty());
      const bool CheckCRTMemory =
          TrackCRTData && (Op.Opcode == NdOp::LOAD ||
                           (CRTData.active() && Op.Opcode == NdOp::STORE));
      bool NeedsCallerWord = false;
      const bool Closed =
          (CheckEntryBindings || CheckCRTMemory ||
           (TrackWrittenWords && !IsCall)) &&
          registration_abi::preservesOrdinaryRegistrationBindings(
              Image, Abstract, Transfer, Body.callerArgumentBytes(Op.Opcode),
              Work, &NeedsCallerWord, Body.Preserved);
      const auto &SP = State.Registers[x86reg::RSP / x86reg::GeneralRegStride];
      if (TrackWrittenWords) {
        Written.trim(SP);
        if (!IsCall)
          Written.observe(Abstract, Transfer, SP, Closed);
      }
      const auto BoundArgument =
          std::exchange(FollowingCRTArgument, std::nullopt);
      const bool StoreWithDataEAX = Op.Opcode == NdOp::STORE && TrackCRTData &&
                                    CRTData.eaxHoldsDataAddress();
      std::optional<registration_abi::CRTDataAccess> CRTAccess;
      if (TrackCRTData &&
          !CRTData.transfer(
              Abstract, Body.ImportDataLoads.contains({Op.Addr, Op.Seq}),
              State.ImportBindingsIntact, Closed, Work, CRTAccess))
        return std::nullopt;
      if (StoreWithDataEAX &&
          CRTAccess == registration_abi::CRTDataAccess::WriteInt)
        // A checked store to CRT-owned storage preserves both its source EAX
        // and the private word at SP for the immediately following call.
        FollowingCRTArgument = Arguments.firstPrivateWord(Transfer, Work);
      if (CheckEntryBindings && !Closed && !CRTAccess) {
        PreservesEntryImports = false;
        PreservesWithCallerWord = NeedsCallerWord;
      }
      if (!Registration && !CxxPaths && State.ImportBindingsIntact &&
          !Body.ImportSlots.empty() && !CRTAccess &&
          (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE ||
           Op.MemoryOrdering != NdMemoryOrdering::None)) {
        const bool CurrentImportRead =
            Op.Opcode == NdOp::LOAD &&
            (Body.ImportLoads.count({Op.Addr, Op.Seq}) ||
             Body.ImportDataLoads.count({Op.Addr, Op.Seq}));
        if (!CurrentImportRead && !Closed &&
            !registration_abi::hasClosedOrdinaryRegistrationMemoryAccess(
                Image, Abstract, Transfer, Body.callerArgumentBytes(Op.Opcode),
                Work, nullptr, Body.Preserved)) {
          // A continuing read/write-fault handler can replace an IAT without
          // changing the physical GPR context. Spatial disjointness alone
          // supplies no access permission; earlier resident targets stay
          // separate from fresh loads and direct slot calls.
          Body.BindingLostOnCallerRead |= NeedsCallerWord;
          State.ImportBindingsIntact = false;
        }
      }
      if (!Registration && !CxxPaths && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL &&
          !Arguments.observe(Abstract, Transfer, Work))
        return std::nullopt;
      if (Op.Opcode == NdOp::INTRINSIC) {
        if (!Registration && !CxxPaths &&
            isReturningCPUQuery(
                Image, Block, Op,
                State.Registers[x86reg::RSP / x86reg::GeneralRegStride],
                Work)) {
          // A resumed feature fault can change process memory. The stack
          // summary grants neither a feature value nor a fresh import binding.
          State.ImportBindingsIntact = false;
          PreservesWithCallerWord = PreservesEntryImports = false;
          continue;
        }
        if (Op.NumInputs &&
            Op.Inputs[0] ==
                NdVar::cst(
                    static_cast<uint64_t>(Intrinsic::X86RequireDivPrecondition),
                    2) &&
            intrinsicX86DivPreconditionShapeIsValid(
                Intrinsic::X86RequireDivPrecondition,
                x86DivPreconditionLowShape(Op, Arch::X86))) {
          // Normal continuation preserves the physical integer coordinates.
          // A continuing divide-fault handler can still replace an IAT by
          // repairing memory alone. Keep earlier resident callable identities,
          // but no fresh binding; the source guard and EH policy stay intact.
          State.ImportBindingsIntact = false;
          continue;
        }
        if (!registration_state::isFramePreservingIntrinsic(Op))
          return std::nullopt;
      }
      if (State.ImportBindingsIntact && !CRTAccess &&
          !Body.ImportSlots.empty() && lowMemoryOperands(Op).StoredValue) {
        if (!chargeCalleeWork(Work, Body.ImportSlots.size() + 1))
          return std::nullopt;
        Transfer.invalidateImportBindings(Op, Body.ImportSlots);
      }
      if (CxxPaths && Op.Opcode == NdOp::CALL) {
        if (CxxPaths->Entry && Op.Addr == CxxPaths->Entry->CallVA) {
          if (State.Registers[x86reg::RSP / x86reg::GeneralRegStride].Offset !=
              0)
            return std::nullopt;
          State.Registers[x86reg::RBP / x86reg::GeneralRegStride] =
              FrameValue::frame(0);
          State.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
              FrameValue::frame(CxxPaths->Entry->PostCallStackOffset);
          State.Registers[x86reg::RAX / x86reg::GeneralRegStride] =
              FrameValue::frame(CxxPaths->Entry->RegistrationOffset);
          State.OtherRegisterBytes.clear();
          continue;
        }
        if (const auto Exit = CxxPaths->Exits.find(Id);
            Exit != CxxPaths->Exits.end() &&
            Op.Addr == Exit->second.Caller.Begin) {
          if (State.Registers[x86reg::RBP / x86reg::GeneralRegStride].Offset !=
              0)
            return std::nullopt;
          // Saved-register words and PC need a separate source receipt.
          // Keep only the helper's physical returning ESP here.
          for (unsigned Register : {3, 5, 6, 7})
            State.Registers[Register] = {};
          State.Registers[x86reg::RCX / x86reg::GeneralRegStride] = {};
          State.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
              FrameValue::frame(4);
          if (Exit->second.CookieCheck)
            State.OtherRegisterBytes.clear();
          continue;
        }
        if (CxxPaths->NoReturnCalls.count({Op.Addr, Op.Seq})) {
          if (!State.ImportBindingsIntact)
            return std::nullopt;
          DoesNotReturn = true;
          break;
        }
      }
      if (Op.Opcode == NdOp::RETURN) {
        if (State.Registers[x86reg::RSP / x86reg::GeneralRegStride].Offset !=
            (Registration ? 4 : 0))
          return std::nullopt;
        // Authenticate each near return, including zero versus nonzero pop.
        // LowFunc::CalleePopBytes is only a maximum and cannot prove agreement.
        const auto Bytes = checkedNearReturnStackPop(Image, Op.Addr);
        if (!Bytes || (Pop && *Pop != *Bytes))
          return std::nullopt;
        if (ReturnsSameStream) {
          const auto &EAX =
              State.Registers[x86reg::RAX / x86reg::GeneralRegStride];
          ReturnsSameStream =
              State.ImportBindingsIntact && EAX.StandardStream &&
              EAX == FrameValue::standardStream(*EAX.StandardStream) &&
              (!ReturnedStream || ReturnedStream == EAX.StandardStream);
          ReturnedStream = EAX.StandardStream;
        }
        Pop = Bytes;
      }
      // Deliberately do not store memory facts: an alias, nested call or a
      // saved-SP reload cannot supply an unproved restoration. Register-only
      // affine transfers share the registration state's authoritative rules.
      std::optional<uint32_t> CalleePop;
      bool ImportedCall = false;
      bool PreserveImportBindings = false;
      std::optional<va_t> ImportedSlot;
      std::optional<uint32_t> DataAddress;
      std::optional<uint8_t> ResultByte;
      std::optional<RegistrationStandardStream> Stream;
      bool StreamGetter = false;
      if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].Size == 4 && SP.Offset) {
        if (BoundArgument) {
          const auto Bound = registration_abi::checkedBoundIntegerCall(
              Image, Body.Source, Op,
              {{8, FrameValue::constant(*BoundArgument)}},
              {{x86reg::RAX / x86reg::GeneralRegStride, {}}},
              registration_abi::BoundFrameCalls::ReadOnlyLeaves, Work);
          if (Bound) {
            CalleePop = 0;
            PreserveImportBindings =
                !Body.Preserved ||
                (chargeCalleeWork(Work, Bound->Memory.Writes.size() + 1) &&
                 llvm::none_of(Bound->Memory.Writes, [&](const auto &Write) {
                   return Body.Preserved->overlaps({Write.first, Write.second});
                 }));
            ResultByte = Bound->Result.numericLowByte();
          }
        }
        if (!CalleePop) {
          if (const auto It = Body.DataAddressReturns.find(&Op);
              It != Body.DataAddressReturns.end()) {
            CalleePop = 0;
            PreserveImportBindings = true;
            DataAddress = It->second;
          } else if (const auto Callee =
                         Body.calleeAt(Op, SP, Written, NestedPop);
                     Callee && (Callee->RequiredImports.empty() ||
                                State.ImportBindingsIntact)) {
            CalleePop = Callee->StackPopBytes;
            ImportedCall = Callee->ImportVeneer;
            if (ImportedCall)
              ImportedSlot = Callee->RequiredImports.front();
            PreserveImportBindings = Callee->PreservesImportBindings;
            if (PreserveImportBindings && State.ImportBindingsIntact)
              Stream = Callee->StandardStreamReturn;
          }
        }
      }
      if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == 4 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          Op.MemoryOrdering == NdMemoryOrdering::None) {
        const auto Slot =
            Op.Inputs[0].isConst()
                ? std::optional<va_t>{Op.Inputs[0].Offset}
                : std::optional<va_t>{Transfer.read(Op.Inputs[0]).ImportTarget};
        if (Slot && (!Op.Inputs[0].isConst() || State.ImportBindingsIntact))
          CalleePop =
              registration_abi::checkedRegistrationImportStackPop(Image, *Slot);
        ImportedCall = CalleePop.has_value() &&
                       (!Op.Inputs[0].isConst() || State.ImportBindingsIntact);
        if (ImportedCall)
          ImportedSlot = Slot;
        PreserveImportBindings =
            ImportedCall &&
            registration_abi::preservesRegistrationImportBindings(Image, *Slot);
      }
      if (ImportedSlot && !PreserveImportBindings &&
          State.ImportBindingsIntact && !Registration && !CxxPaths) {
        if (SP.Offset && *SP.Offset <= -4 &&
            SP == FrameValue::frame(*SP.Offset)) {
          PreserveImportBindings =
              registration_state::hasBindingPreservingCRTArgument(
                  Image, Block, Op, *ImportedSlot, Work, &Stream,
                  Body.Preserved) ||
              registration_state::hasBindingPreservingKernelArgument(
                  Image, Block, Op, *ImportedSlot, State, Work,
                  Body.Preserved) ||
              (*SP.Offset <= -8 &&
               Body.BindingPreservingInitializers.contains(&Op));
          StreamGetter = Stream.has_value();
        }
      }
      std::optional<FrameValue> CallSP;
      if (CalleePop) {
        LowOp Adjust;
        Adjust.Opcode = NdOp::INT_ADD;
        Adjust.Output = NdVar::reg(x86reg::RSP, 4);
        Adjust.addInput(Adjust.Output);
        Adjust.addInput(NdVar::cst(*CalleePop, 4));
        CallSP = Transfer.evaluate(Adjust, false);
      }
      const bool PrecisionSuccess =
          !Registration && !CxxPaths && ImportedCall && CalleePop == 0 &&
          Arguments.provesSuccessfulCall(Image, Op, State, Work);
      if (IsCall) {
        // The checked standard stream lookup only reads its scalar index.
        // Other calls can invalidate the caller's earlier writes.
        if (TrackWrittenWords && !StreamGetter)
          Written = {};
        PreservesEntryImports &= PreserveImportBindings;
        PreservesWithCallerWord &= PreserveImportBindings;
      }
      const auto Load = Body.ImportLoads.find({Op.Addr, Op.Seq});
      Transfer.write(Abstract,
                     Transfer.evaluate(Abstract, false,
                                       Load == Body.ImportLoads.end()
                                           ? std::nullopt
                                           : std::optional<va_t>{Load->second}),
                     0, ImportedCall, PreserveImportBindings);
      if (CallSP)
        State.Registers[x86reg::RSP / x86reg::GeneralRegStride] = *CallSP;
      if (DataAddress || ResultByte ||
          (Stream && Op.Output.Size == 4 &&
           (Op.Output.isTemp() || Op.Output == NdVar::reg(x86reg::RAX, 4)))) {
        auto Value = State.Registers[x86reg::RAX / x86reg::GeneralRegStride];
        if (DataAddress)
          Value = FrameValue::imageAddress(*DataAddress);
        else if (Stream)
          Value = FrameValue::standardStream(*Stream);
        else
          Value.PartialLowByte = ResultByte;
        State.Registers[x86reg::RAX / x86reg::GeneralRegStride] = Value;
        LowOp Result;
        Result.Opcode = NdOp::COPY;
        Result.Output = Op.Output;
        Transfer.write(Result, Value, 0);
      }
      if (ImportedSlot && PreserveImportBindings && !Registration &&
          !CxxPaths && Op.Output.Size == 4 &&
          (Op.Output == NdVar::reg(x86reg::RAX, 4) || Op.Output.isTemp())) {
        const auto *Imported = Image.findImportAt(*ImportedSlot);
        if (Imported && State.ImportBindingsIntact)
          if (const auto Access =
                  registration_abi::registrationCRTAccessorAccess(*Imported);
              Access && registration_state::checkedCRTCallSlot(
                            Image, Op, Work) == ImportedSlot)
            CRTData.recordAccessorReturn(*Access, Op.Output);
      }
      if (PrecisionSuccess)
        // The source CALL and its FP effects remain. This exact invocation's
        // zero ordinary result supplies only the following stack-proof branch.
        State.Registers[x86reg::RAX / x86reg::GeneralRegStride] =
            FrameValue::constant(0);
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Arguments.clear();
    }
    if (DoesNotReturn)
      continue;
    if (Block.Succs.empty() && !endsInReturn(Block))
      return std::nullopt;
    std::optional<va_t> KnownSuccessor;
    if (!Registration && !CxxPaths) {
      if (!chargeCalleeWork(Work, Block.Succs.size() + 1))
        return std::nullopt;
      KnownSuccessor = registration_state::knownFrameBranchTarget(
          Block, Transfer, [&](va_t Address) -> std::optional<int> {
            const auto Found = Body.Entries.find(Address);
            return Found == Body.Entries.end()
                       ? std::nullopt
                       : std::optional<int>{Found->second};
          });
    }
    for (int Successor : Block.Succs) {
      if (!Blocks.count(Successor) ||
          !chargeCalleeWork(Work, State.OtherRegisterBytes.size() + 9))
        return std::nullopt;
      // Both physical edges were checked by the shared frame-branch owner.
      // An unknown condition still visits both. Dispatcher-entered paths keep
      // their separate complete-parent graph obligation above.
      if (KnownSuccessor && *KnownSuccessor != Blocks.at(Successor)->StartAddr)
        continue;
      auto [It, New] = Incoming.emplace(Successor, State);
      if ((New || It->second.merge(State)) && Queued.insert(Successor).second)
        Pending.push_back(Successor);
    }
  }
  if (Registration)
    for (int Id : ParentBlocks)
      if (!Incoming.count(Id))
        return std::nullopt;
  // A single reached effect withdraws this summary for the entire invocation.
  // Revisited joins can only weaken it; no partial traversal publishes it.
  Body.PreservesImportBindings = Pop && PreservesEntryImports;
  Body.PreservesImportBindingsWithCallerWord =
      Pop && PreservesWithCallerWord && !PreservesEntryImports;
  Body.StandardStreamReturn = Body.PreservesImportBindings && ReturnsSameStream
                                  ? ReturnedStream
                                  : std::nullopt;
  // Transfer checked stores against every candidate slot. Once an ordinary
  // binding-preserving proof converges, its caller needs only the imports of
  // blocks that can execute. A backedge that widened a condition is included
  // in Incoming. Dispatcher-entered paths have independent dependencies.
  if (Body.PreservesImportBindings && !Body.Source.ExceptionMetadata &&
      !Registration && !CxxPaths && Incoming.size() < Blocks.size() &&
      !Body.OrdinaryBlockImports.empty()) {
    if (!chargeCalleeWork(Work, Body.OrdinaryBlockImports.size() + 1))
      return std::nullopt;
    Body.ImportSlots.clear();
    for (auto [Id, Slot] : Body.OrdinaryBlockImports)
      if (Incoming.contains(Id))
        Body.ImportSlots.insert(Slot);
  }
  return Pop;
}

std::optional<uint32_t>
stackPopForBody(StackBody &Body, va_t Entry, const NestedStackProof &NestedPop,
                const LowFunc *Registration = nullptr,
                const std::set<int> *RegistrationParents = nullptr,
                const CxxStackPaths *CxxPaths = nullptr) {
  // Keep the cheap ordinary terminal refusal unless an authenticated CRT
  // call can supply a result for the bounded path proof. Only the reaching
  // invocation may prove that result; every reached terminal below still
  // requires its own return proof. Dispatcher paths retain their own rules.
  if (!Body.Valid || !Body.Entries.count(Entry) ||
      (!Registration && !CxxPaths && !Body.hasOnlyReturnTerminals(Entry) &&
       !Body.hasBoundResultCandidate()) ||
      (!Registration && !CxxPaths && Entry != Body.FunctionEntry &&
       Body.losesEntryStackBeforeCall(Entry)) ||
      !Body.collectCalleeImports(NestedPop, !Registration && !CxxPaths))
    return std::nullopt;
  return stackPopForPreparedBody(Body, Entry, NestedPop, Registration,
                                 RegistrationParents, CxxPaths);
}

bool preservesImportsWithReadableWord(StackBody &Body, va_t Target,
                                      uint32_t Pop,
                                      const NestedStackProof &Nested) {
  if (!Body.BindingLostOnCallerRead || Body.ImportSlots.empty() ||
      !registration_abi::isPlainRegistrationCalleeEntry(Body.Image, Target))
    return false;
  // A read of the incoming word can hide a later checked import even when
  // the epilogue restores ESP independently. Replay the ordinary graph with
  // that word readable. The original cleanup and its dependencies still apply.
  // All callees and their import dependencies were collected before the first
  // transfer. Replay the same immutable graph with a fresh entry frame.
  Body.ReadableArgumentBytes = CallerWordBytes;
  return stackPopForPreparedBody(Body, Target, Nested) == Pop &&
         Body.PreservesImportBindings;
}

bool isPE32(const BinaryImage &Image) {
  return Image.Arch == Arch::X86 && Image.Bits == Bitness::Bits32 &&
         Image.Format == BinaryFormat::COFF;
}

// What a body does to ESP can be read from the body in either format. The SEH,
// import and callback contracts built on top of it stay PE32's.
bool hasStackProvableBodies(const BinaryImage &Image) {
  return isPE32(Image) ||
         (Image.Arch == Arch::X86 && Image.Bits == Bitness::Bits32 &&
          Image.Format == BinaryFormat::ELF);
}

bool preservesFinallyFrame(StackBody &Body, va_t Entry) {
  if (!Body.Valid || !Body.Entries.count(Entry))
    return false;
  std::vector<int> Pending{Body.Entries.at(Entry)};
  std::set<int> Seen;
  while (!Pending.empty()) {
    const int Id = Pending.back();
    Pending.pop_back();
    if (!chargeCalleeWork(Body.Work, 1) || !Body.Blocks.count(Id))
      return false;
    if (!Seen.insert(Id).second)
      continue;
    const auto &Block = *Body.Blocks.at(Id);
    for (const auto &Op : Block.Ops) {
      if (!chargeCalleeWork(Body.Work, 1) || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL ||
          (Op.Opcode == NdOp::INTRINSIC &&
           !registration_state::isFramePreservingIntrinsic(Op)) ||
          Op.Opcode == NdOp::INDIR_BR ||
          (Op.Output.isReg() && Op.Output.Size &&
           Op.Output.Offset < x86reg::RBP + 4 &&
           x86reg::RBP < Op.Output.Offset + Op.Output.Size))
        return false;
    }
    if (!chargeCalleeWork(Body.Work, Block.Succs.size()))
      return false;
    Pending.insert(Pending.end(), Block.Succs.begin(), Block.Succs.end());
  }
  return true;
}

bool hasCanonicalEH3StackEntry(const BinaryImage &Image,
                               const LowFunc &Function) {
  const auto &EH = *Function.ExceptionMetadata;
  const auto &Chain = *EH.Registration;
  if (EH.Personality != ExceptionPersonality::ExceptHandler3 ||
      EH.Encoding != ExceptionEncoding::X86ScopeTableEH3 ||
      EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.CodeRange.Begin != Function.Entry || Chain.RegistrationOffset != -16 ||
      Chain.TryLevelOffset != -4 || Chain.SeededTryLevel != -1 ||
      Function.Entry > UINT32_MAX - 29 ||
      Chain.ChainInstallVA != Function.Entry + 22 ||
      !hasValidRegistrationScopeGraph(Chain, false))
    return false;
  const auto Bytes = readImmutablePE32CodeBytes(
      Image, Function.Entry, 29, {Function.Entry + 6, Function.Entry + 11});
  if (!Bytes)
    return false;
  const auto *P = Bytes->data();
  return P[0] == 0x55 &&
         ((P[1] == 0x8b && P[2] == 0xec) || (P[1] == 0x89 && P[2] == 0xe5)) &&
         P[3] == 0x6a && P[4] == 0xff && P[5] == 0x68 &&
         readLE<uint32_t>(P + 6) == Chain.ScopeTableVA && P[10] == 0x68 &&
         readLE<uint32_t>(P + 11) == Chain.HandlerVA && P[15] == 0x64 &&
         P[16] == 0xa1 && readLE<uint32_t>(P + 17) == 0 && P[21] == 0x50 &&
         P[22] == 0x64 && P[23] == 0x89 && P[24] == 0x25 &&
         readLE<uint32_t>(P + 25) == 0;
}

std::optional<std::set<int>> registrationParentBlocks(StackBody &Body,
                                                      const LowFunc &Function) {
  std::vector<va_t> Roots{Function.Entry};
  for (const auto &Scope : Function.ExceptionMetadata->Registration->Scopes)
    if (!Scope.IsFinally)
      Roots.push_back(Scope.HandlerVA);
  std::vector<int> Pending;
  for (va_t Root : Roots) {
    if (!chargeCalleeWork(Body.Work, 1) || !Body.Entries.count(Root))
      return std::nullopt;
    Pending.push_back(Body.Entries.at(Root));
  }
  std::set<int> Result;
  while (!Pending.empty()) {
    const int Id = Pending.back();
    Pending.pop_back();
    if (!chargeCalleeWork(Body.Work, 1) || !Body.Blocks.count(Id))
      return std::nullopt;
    if (!Result.insert(Id).second)
      continue;
    const auto &Successors = Body.Blocks.at(Id)->Succs;
    if (!chargeCalleeWork(Body.Work, Successors.size()))
      return std::nullopt;
    Pending.insert(Pending.end(), Successors.begin(), Successors.end());
  }
  return Result;
}

std::optional<uint32_t>
stackPopForOrdinaryCxxRegistration(StackBody &Body, const LowFunc &Function,
                                   const NestedStackProof &NestedPop) {
  const auto &EH = Function.ExceptionMetadata;
  // Cleanup-only C++ has no dispatcher-entered parent continuation. Exact
  // physical helper calls can prove returning ESP independently of native
  // frame ownership, object effects and registration-chain lifetime.
  if (!Body.Valid || !EH || !EH->Registration || !EH->Cxx ||
      EH->ParseStatus != ExceptionParseStatus::Complete ||
      EH->CodeRange.Begin != Function.Entry ||
      EH->Registration->RealignedFrame || !EH->Cxx->TryBlocks.empty() ||
      !EH->Registration->Scopes.empty() ||
      !Body.hasOnlyReturnTerminals(Function.Entry))
    return std::nullopt;
  CxxStackPaths Paths;
  Paths.Entry =
      getCheckedX86RegistrationCxxProloguePrefix(Body.Image, Function);
  const auto Handler = coff_loader::getCheckedX86CxxHandlerABI(Body.Image, *EH);
  if (!Paths.Entry || !Handler)
    return std::nullopt;
  std::set<int> Parents;
  for (const auto &[Id, Block] : Body.Blocks) {
    if (!chargeCalleeWork(Body.Work, 1))
      return std::nullopt;
    Parents.insert(Id);
    if (const auto Exit = getCheckedX86RegistrationCxxEpilogueSuffix(
            Body.Image, Function, *Block)) {
      // An ordinary cookie-failure path still needs the complete source
      // proof. Handler guards belong to exception dispatch; neither kind is
      // omitted or authorized by this conditional normal-return fact.
      if (Exit->CookieCheck)
        return std::nullopt;
      Paths.Exits.emplace(Id, *Exit);
    }
  }
  if (Paths.Exits.empty())
    return std::nullopt;
  Body.ImportSlots.insert(Handler->Dispatch.IATVA);
  return stackPopForBody(Body, Function.Entry, NestedPop, &Function, &Parents,
                         &Paths);
}

enum class SEHStackPaths { NativeStates, FinallyOnly, DirectEH3 };

SEHStackPaths selectSEHStackPaths(const BinaryImage &Image,
                                  const LowFunc &Function, size_t &Work) {
  const auto &EH = Function.ExceptionMetadata;
  if (!EH || !EH->Registration || EH->Cxx || EH->Registration->RealignedFrame ||
      EH->ParseStatus != ExceptionParseStatus::Complete ||
      !chargeCalleeWork(Work, EH->Registration->Scopes.size() + 1))
    return SEHStackPaths::NativeStates;
  if (!EH->Registration->Scopes.empty() &&
      llvm::all_of(EH->Registration->Scopes,
                   [](const auto &Scope) { return Scope.IsFinally; }))
    return SEHStackPaths::FinallyOnly;
  if (chargeCalleeWork(Work, 29) && hasCanonicalEH3StackEntry(Image, Function))
    return SEHStackPaths::DirectEH3;
  return SEHStackPaths::NativeStates;
}

std::optional<uint32_t>
stackPopForRegistration(StackBody &Body, const LowFunc &Function,
                        const NestedStackProof &NestedPop,
                        std::optional<SEHStackPaths> PhysicalPaths) {
  const auto &EH = Function.ExceptionMetadata;
  const auto &States = Function.RegistrationStates;
  if (!Body.Valid)
    return std::nullopt;
  const auto Paths = PhysicalPaths
                         ? *PhysicalPaths
                         : selectSEHStackPaths(Body.Image, Function, Body.Work);
  // A termination-only frame has no dispatcher-entered parent body. Its
  // ordinary entry and near returns can therefore use the register-only
  // proof directly, even when an incoming object prevents a memory proof.
  // Each separately called finally still needs its own checked returning
  // stack proof. A nonlocal finally cannot obtain one by this route.
  if (Paths == SEHStackPaths::FinallyOnly) {
    for (const auto &Scope : EH->Registration->Scopes) {
      if (!chargeCalleeWork(Body.Work, 1) || Scope.FilterVA ||
          !EH->CodeRange.contains(Scope.HandlerVA) ||
          !preservesFinallyFrame(Body, Scope.HandlerVA))
        return std::nullopt;
      const auto Pop = NestedPop(Scope.HandlerVA, 0);
      if (!Pop || Pop->StackPopBytes != 0)
        return std::nullopt;
    }
    return stackPopForBody(Body, Function.Entry, NestedPop);
  }
  if (Paths == SEHStackPaths::DirectEH3) {
    // A language-state or incoming-memory proof is not needed to establish
    // a register-only returning ESP fact. The checked direct prologue owns
    // EBP, and EH3 establishes it independently at each except entry. Follow
    // every parent path, including handlers, without importing any saved
    // memory facts or mistaking filter/finally returns for parent returns.
    const auto Parents = registrationParentBlocks(Body, Function);
    if (!Parents)
      return std::nullopt;
    return stackPopForBody(Body, Function.Entry, NestedPop, &Function,
                           &*Parents);
  }
  if (!EH || !EH->Registration || EH->Registration->RealignedFrame || !States ||
      !States->Complete || !States->CallbackStatesComplete ||
      !States->RegistrationLifetimeComplete || !States->ChainOperationsComplete)
    return std::nullopt;
  std::optional<CxxStackPaths> CxxPaths;
  if (EH->Cxx) {
    CxxPaths = cleanupCxxStackPaths(Body, Function);
    if (!CxxPaths)
      return std::nullopt;
  }
  std::set<int> Parents;
  for (const auto &State : States->Blocks) {
    if (!State.Reached)
      continue;
    if (!Body.Blocks.count(State.BlockId) || State.Unknown ||
        !Body.immutableBlock(State.BlockId))
      return std::nullopt;
    const auto &Block = *Body.Blocks.at(State.BlockId);
    if (State.Range.Begin != Block.StartAddr ||
        State.Range.End != Block.EndAddr)
      return std::nullopt;
    if (!State.CallbackOnly)
      Parents.insert(State.BlockId);
  }
  // Runtime filter/finally returns pop a dispatcher invocation, not this
  // function's caller. The complete state proof separates those paths; the
  // independent register-only proof still owns every parent return's ESP.
  return stackPopForBody(Body, Function.Entry, NestedPop, &Function, &Parents,
                         CxxPaths ? &*CxxPaths : nullptr);
}

// A subsidiary object/initializer query can start a new public index. Keep
// the complete active body path across that boundary, including its limit.
using StackQuery = std::pair<const BinaryImage *, va_t>;
thread_local std::set<StackQuery> ActiveStackProofs;

LowFunc readStackGraph(CFGBuilder &Builder, const BinaryImage &Image,
                       Decoder &Dec, va_t Target);

class ReturningStackProof {
  const BinaryImage &Image;
  size_t &Work;
  std::map<va_t, std::optional<RegistrationCalleeStackContract>> &Cache;
  RegistrationCallCalleeIndex &Owner;
  unsigned &Depth;
  StackBody *Parent;
  const ExceptionAddressRange *Preserved;
  // These witnesses belong only to this immutable parent graph. They cannot
  // answer a standalone query or a query in another parent's entry domain.
  std::map<va_t, std::optional<RegistrationCalleeStackContract>> LocalCache;

public:
  ReturningStackProof(
      const BinaryImage &Image, size_t &Work,
      std::map<va_t, std::optional<RegistrationCalleeStackContract>> &Cache,
      RegistrationCallCalleeIndex &Owner, unsigned &Depth,
      StackBody *Parent = nullptr,
      const ExceptionAddressRange *Preserved = nullptr)
      : Image(Image), Work(Work), Cache(Cache), Owner(Owner), Depth(Depth),
        Parent(Parent), Preserved(Preserved) {}

  std::optional<RegistrationCalleeStackContract>
  prove(va_t Target, uint32_t ReadableArgumentBytes = 0,
        bool *Reusable = nullptr) {
    if (Reusable)
      *Reusable = false;
    const registration_abi::StackProofOwnerScope OwnerScope(Owner, Work);
    if (!chargeCalleeWork(Work, 1))
      return std::nullopt;
    if (Preserved && (Parent || Image.ExceptionMetadata.findFunction(Target)))
      return std::nullopt;
    if (ReadableArgumentBytes &&
        (Parent ||
         !registration_abi::isPlainRegistrationCalleeEntry(Image, Target)))
      return std::nullopt;
    // The parent may have dispatcher-entered returns. Its ordinary entry
    // cannot borrow the proof intended only for separately called interiors.
    if (Parent && Target == Parent->FunctionEntry) {
      if (Reusable)
        *Reusable = true;
      return std::nullopt;
    }
    const bool LocalEntry = Parent && Parent->Entries.count(Target);
    const bool Standalone = !LocalEntry && ReadableArgumentBytes == 0;
    if (LocalEntry)
      if (auto It = LocalCache.find(Target); It != LocalCache.end()) {
        if (!chargeCalleeWork(
                Work, It->second ? It->second->RequiredImports.size() + 1 : 1))
          return std::nullopt;
        if (Reusable)
          *Reusable = true;
        return It->second;
      }
    // Local witnesses belong to this source graph. Neither a cached standalone
    // refusal nor a local success may answer the other entry's proof domain.
    if (Standalone)
      if (auto It = Cache.find(Target); It != Cache.end()) {
        if (It->second &&
            !chargeCalleeWork(Work, It->second->RequiredImports.size() + 1))
          return std::nullopt;
        // A finished standalone refusal stays in this index. An in-progress
        // entry can still acquire a contract, so it cannot close a local miss.
        if (Reusable)
          *Reusable = It->second ||
                      !ActiveStackProofs.count(StackQuery{&Image, Target});
        return It->second;
      }
    const StackQuery Identity{&Image, Target};
    if (Target > UINT32_MAX || !Image.isCodeAddress(Target)) {
      if (Reusable)
        *Reusable = true;
      return std::nullopt;
    }
    if (Depth == ::neverd::limits::ir::kMaxReturningStackProofDepth ||
        ActiveStackProofs.size() >=
            ::neverd::limits::ir::kMaxReturningStackProofDepth ||
        ActiveStackProofs.count(Identity) ||
        Cache.size() ==
            ::neverd::limits::ir::kRegistrationCalleeStackProveCacheSizeLimit)
      return std::nullopt;
    if (Target <= UINT32_MAX - 6 && chargeCalleeWork(Work, 6)) {
      const auto Bytes =
          readImmutablePE32CodeBytes(Image, Target, 6, {Target + 2});
      if (Bytes && (*Bytes)[0] == 0xff && (*Bytes)[1] == 0x25)
        if (const auto Pop =
                registration_abi::checkedRegistrationImportStackPop(
                    Image, readLE<uint32_t>(Bytes->data() + 2))) {
          if (!chargeCalleeWork(Work, 2))
            return std::nullopt;
          RegistrationCalleeStackContract Result{
              Target, *Pop, false, {}, {readLE<uint32_t>(Bytes->data() + 2)}};
          Result.ImportVeneer = true;
          Result.PreservesImportBindings =
              registration_abi::preservesRegistrationImportBindings(
                  Image, Result.RequiredImports.front());
          if (Standalone)
            Cache.emplace(Target, Result);
          if (Reusable)
            *Reusable = true;
          return Result;
        }
    }
    if (!LocalEntry)
      if (const auto *EH = Image.ExceptionMetadata.findFunction(Target);
          EH && (!EH->Registration || EH->Registration->RealignedFrame ||
                 (EH->Cxx && !EH->Cxx->TryBlocks.empty()))) {
        if (Reusable)
          *Reusable = true;
        return std::nullopt;
      }
    // In-progress entries carry no fact: recursion cannot certify itself.
    // Even failed nested bodies consume the same cumulative work allowance.
    std::optional<RegistrationCalleeStackContract> LocalResult;
    auto &Result = Standalone
                       ? Cache.emplace(Target, std::nullopt).first->second
                       : LocalResult;
    ActiveStackProofs.insert(Identity);
    ++Depth;
    const llvm::scope_exit Leave([&] {
      --Depth;
      ActiveStackProofs.erase(Identity);
    });
    bool DependenciesReusable = true;
    const auto Nested = [&](va_t Callee, uint32_t Incoming) {
      // An independently built callee cannot export a local witness through
      // its transitive dependencies either. Its children use the same entry
      // admission as a fresh standalone query.
      bool NestedReusable = false;
      auto Contract = LocalEntry && Incoming == 0
                          ? prove(Callee, Incoming, &NestedReusable)
                          : ReturningStackProof(Image, Work, Cache, Owner,
                                                Depth, nullptr, Preserved)
                                .prove(Callee, Incoming, &NestedReusable);
      DependenciesReusable &= NestedReusable;
      return Contract;
    };
    const auto Record = [&](StackBody &Body, std::optional<uint32_t> Pop) {
      if (Pop && chargeCalleeWork(Work, Body.ImportSlots.size() + 1)) {
        Result = RegistrationCalleeStackContract{
            Target,
            *Pop,
            false,
            {},
            {Body.ImportSlots.begin(), Body.ImportSlots.end()}};
        Result->PreservesImportBindings = Body.PreservesImportBindings;
        Result->PreservesImportBindingsWithCallerWord =
            Body.PreservesImportBindingsWithCallerWord;
        Result->StandardStreamReturn = Body.StandardStreamReturn;
      }
    };
    if (LocalEntry) {
      if (Parent->Valid) {
        StackBody EntryBody(*Parent, Target);
        Record(EntryBody, stackPopForBody(EntryBody, Target, Nested));
      } else {
        StackBody EntryBody(Image, Parent->Source, Work, Target);
        Record(EntryBody, stackPopForBody(EntryBody, Target, Nested));
      }
    } else {
      Decoder Dec;
      if (Dec.init(Image)) {
        CFGBuilder Builder;
        Builder.setRegistrationCalleeIndex(&Owner);
        const auto *EH = Image.ExceptionMetadata.findFunction(Target);
        if (EH && EH->Registration && EH->Cxx &&
            EH->CodeRange.Begin == Target &&
            EH->ParseStatus == ExceptionParseStatus::Complete &&
            EH->Cxx->TryBlocks.empty() && EH->Registration->Scopes.empty() &&
            !EH->Registration->RealignedFrame) {
          const LowFunc Ordinary = registration_abi::buildOrdinaryCxxFrameGraph(
              Image, Dec, Target, Owner);
          StackBody Body(Image, Ordinary, Work, Target);
          Record(Body,
                 stackPopForOrdinaryCxxRegistration(Body, Ordinary, Nested));
        }
        if (!Result && Work < limits::kMaxRegistrationEHStateWork) {
          std::optional<SEHStackPaths> PhysicalPaths;
          const auto UsePhysicalPaths = [&](const LowFunc &Graph) {
            PhysicalPaths = selectSEHStackPaths(Image, Graph, Work);
            return *PhysicalPaths != SEHStackPaths::NativeStates;
          };
          // The builder has already decoded the physical handler entries.
          // Only native-state rules need the recursive language-state proof.
          const LowFunc Callee =
              EH && EH->Registration && !EH->Cxx &&
                      EH->CodeRange.Begin == Target
                  ? registration_abi::buildPhysicalRegistrationGraph(
                        Image, Dec, Target, Owner, UsePhysicalPaths)
                  : readStackGraph(Builder, Image, Dec, Target);
          StackBody Body(Image, Callee, Work,
                         Callee.ExceptionMetadata ? InvalidVA : Target,
                         Preserved);
          Body.ReadableArgumentBytes = ReadableArgumentBytes;
          Record(Body, Callee.ExceptionMetadata
                           ? stackPopForRegistration(Body, Callee, Nested,
                                                     PhysicalPaths)
                           : stackPopForBody(Body, Target, Nested));
          if (Result && ReadableArgumentBytes == 0 &&
              !Result->PreservesImportBindings &&
              !Result->PreservesImportBindingsWithCallerWord)
            Result->PreservesImportBindingsWithCallerWord =
                preservesImportsWithReadableWord(Body, Target,
                                                 Result->StackPopBytes, Nested);
        }
      }
    }
    if (Result && !chargeCalleeWork(Work, Result->RequiredImports.size() + 1))
      return std::nullopt;
    // A local refusal is stable only after every dependency has finished.
    // Depth, cycle and budget refusals must be tried again in a later context.
    // A standalone result already stays in this index's separate cache.
    const bool Finished =
        Result || (Work < limits::kMaxRegistrationEHStateWork &&
                   (!LocalEntry || DependenciesReusable));
    if (Reusable)
      *Reusable = Finished;
    if (LocalEntry && Finished &&
        LocalCache.size() <
            ::neverd::limits::ir::kRegistrationCalleeStackProveCacheSizeLimit)
      LocalCache.emplace(Target, Result);
    return Result;
  }
};
} // namespace

namespace {
thread_local RegistrationStackPopMemo *CurrentStackPopMemo = nullptr;

std::optional<size_t> rawStackGraphBytes(const LowFunc &F, size_t Limit) {
  if (F.ExceptionMetadata || F.RegistrationStates)
    return std::nullopt;
  constexpr size_t Overhead =
      limits::ir::kRegistrationStackGraphAllocationOverhead;
  // Include the shared allocation and map node, as well as nested storage.
  size_t Bytes = sizeof(LowFunc) + 2 * Overhead;
  if (Bytes > Limit)
    return std::nullopt;
  const auto Allocation = [&](size_t Count, size_t Width) {
    if (!Count)
      return true;
    if (Overhead > Limit - Bytes)
      return false;
    Bytes += Overhead;
    if (Count > (Limit - Bytes) / Width)
      return false;
    Bytes += Count * Width;
    return true;
  };
  const auto Vector = [&](const auto &V) {
    return Allocation(V.capacity(), sizeof(V.front()));
  };
  const auto String = [&](const std::string &V) {
    return V.capacity() < Limit && Allocation(V.capacity() + 1, 1);
  };
  const auto Set = [&](const std::set<va_t> &V) {
    return Allocation(V.size(), sizeof(va_t) + Overhead);
  };
  if (!Vector(F.Blocks) || !String(F.Name) || !String(F.DebugName) ||
      !String(F.SourceFile) || !Vector(F.JumpTables) ||
      !Vector(F.FunctionTemporaries) || !Set(F.ModuleAnalysisRoots) ||
      !Set(F.OrdinaryModuleAnalysisRoots) || !Vector(F.CxxContinuationExits) ||
      !Vector(F.CxxContinuationEntries) ||
      !Vector(F.SEHLocalUnwindContinuations) ||
      !Vector(F.RelocatedInstructionAddressOccurrences) ||
      !Vector(F.I386GetPcOccurrences) ||
      !Vector(F.RelocatedInstructionScalarModelOccurrences) ||
      !Set(F.EverPublishedJumpTableBranchAddresses) ||
      !Set(F.UnsafeIndirectBranchAddresses) ||
      !Vector(F.DecodeFailureAddresses) ||
      !Vector(F.UnsupportedInstructionAddresses) ||
      !Vector(F.UnprovenReturnAddresses) || !Vector(F.TruncatedPathAddresses) ||
      !Vector(F.CodeRefTargets))
    return std::nullopt;
  for (const auto &B : F.Blocks)
    if (!B.ExceptionalSuccs.empty() || !B.ExceptionalPreds.empty() ||
        !Vector(B.Ops) || !Vector(B.InstructionBoundaries) ||
        !Vector(B.Succs) || !Vector(B.Preds) || !Vector(B.ExceptionalSuccs) ||
        !Vector(B.ExceptionalPreds))
      return std::nullopt;
  for (const auto &T : F.JumpTables)
    if (!Vector(T.StorageRanges) || !Vector(T.SuppressibleRelocationSlots) ||
        !Vector(T.AuthenticatedTableLoads) || !Vector(T.SelectorUseRefs) ||
        !Vector(T.Targets) || !Vector(T.SlotIndices) || !Vector(T.CaseLabels))
      return std::nullopt;
  for (const auto &E : F.CxxContinuationExits)
    if (!Vector(E.Targets))
      return std::nullopt;
  for (const auto &U : F.SEHLocalUnwindContinuations)
    if (!String(U.OperationDigest) || !Vector(U.CalleeDependencies))
      return std::nullopt;
  for (const auto &O : F.RelocatedInstructionAddressOccurrences)
    if (!Vector(O.ArithmeticProof))
      return std::nullopt;
  return Bytes;
}

LowFunc readStackGraph(CFGBuilder &Builder, const BinaryImage &Image,
                       Decoder &Dec, va_t Target) {
  RegistrationStackPopMemo *Memo = CurrentStackPopMemo;
  if (Memo)
    if (const auto Graph = Memo->findGraph(Image, Target))
      return *Graph;
  LowFunc Graph =
      Builder.buildIntegerFrameProof(Image, Dec, Target, "abi-stack");
  if (Memo)
    Memo->recordGraph(Image, Target, Graph);
  return Graph;
}
} // namespace

RegistrationStackPopMemoScope::RegistrationStackPopMemoScope(
    RegistrationStackPopMemo &Memo)
    : Previous(CurrentStackPopMemo) {
  CurrentStackPopMemo = &Memo;
}

RegistrationStackPopMemoScope::~RegistrationStackPopMemoScope() {
  CurrentStackPopMemo = Previous;
}

RegistrationStackPopMemo::RegistrationStackPopMemo(const BinaryImage &Image,
                                                   size_t MaxGraphBytes)
    : Image(Image),
      MaxGraphBytes(std::min(MaxGraphBytes,
                             limits::ir::kMaxRegistrationStackGraphBytes)) {}

std::shared_ptr<const LowFunc>
RegistrationStackPopMemo::findGraph(const BinaryImage &Other, va_t Target) {
  if (&Other != &Image)
    return nullptr;
  std::lock_guard<std::mutex> Lock(Mutex);
  const auto It = Graphs.find(Target);
  return It == Graphs.end() ? nullptr : It->second;
}

void RegistrationStackPopMemo::recordGraph(const BinaryImage &Other,
                                           va_t Target, const LowFunc &Graph) {
  if (&Other != &Image || !MaxGraphBytes || Graph.Entry != Target ||
      Graph.Blocks.empty() ||
      !registration_abi::isPlainRegistrationCalleeEntry(Image, Target))
    return;
  const auto Bytes = rawStackGraphBytes(Graph, MaxGraphBytes);
  if (!Bytes)
    return;
  std::lock_guard<std::mutex> Lock(Mutex);
  if (*Bytes <= MaxGraphBytes - GraphBytes && !Graphs.count(Target)) {
    try {
      Graphs.emplace(Target, std::make_shared<const LowFunc>(Graph));
      GraphBytes += *Bytes;
    } catch (const std::bad_alloc &) {
      // Retention is optional; the freshly built graph still owns this query.
    }
  }
}

std::optional<RegistrationStackPopMemo::Answer>
RegistrationStackPopMemo::find(const BinaryImage &Other, va_t Target,
                               unsigned Level, QueryKind Kind) {
  if (&Other != &Image)
    return std::nullopt;
  std::lock_guard<std::mutex> Lock(Mutex);
  const auto It = Answers.find({Target, Level, Kind});
  if (It == Answers.end())
    return std::nullopt;
  return It->second;
}

void RegistrationStackPopMemo::record(const BinaryImage &Other, va_t Target,
                                      unsigned Level, const Answer &Value,
                                      QueryKind Kind) {
  if (&Other != &Image)
    return;
  std::lock_guard<std::mutex> Lock(Mutex);
  Answers.emplace(std::make_tuple(Target, Level, Kind), Value);
}

namespace {
template <typename Compute>
RegistrationStackPopMemo::Answer
memoizedStackPopAnswer(const BinaryImage &Image, va_t Target, size_t &Work,
                       RegistrationStackPopMemo::QueryKind Kind,
                       Compute &&Build) {
  // A fresh index answers from the unchanged image and the SEH analysis
  // level alone, charging the same work every time; only the caller's
  // remaining budget decides whether that work fits. Every charge counts
  // toward that total, so it fits exactly when the recorded work does.
  RegistrationStackPopMemo *Memo =
      !ActiveStackProofs.empty() || registration_abi::hasActiveCxxCalleeProof()
          ? nullptr
          : CurrentStackPopMemo;
  const unsigned Level = x86SEHStateAnalysisLevel();
  if (Memo)
    if (const auto Known = Memo->find(Image, Target, Level, Kind)) {
      // A full-budget refusal is replayed only from the identical starting
      // allowance. A smaller allowance still runs its own bounded query.
      if (Known->Work < limits::kMaxRegistrationEHStateWork || Work == 0) {
        if (!registration_abi::chargeCalleeWork(Work, Known->Work))
          return {};
        return *Known;
      }
    }
  const size_t Before = Work;
  RegistrationStackPopMemo::Answer Answer = Build();
  Answer.Work = Work - Before;
  // A failed charge leaves Work at the limit, so a smaller total proves the
  // computation never ran out. A full-allowance refusal can also be kept:
  // replay supplies no stack fact and still consumes that entire allowance.
  // Never retain a partial-allowance failure for a later full query.
  if (Memo && (Work < limits::kMaxRegistrationEHStateWork ||
               (Before == 0 && Work == limits::kMaxRegistrationEHStateWork &&
                !Answer.Pop)))
    Memo->record(Image, Target, Level, Answer, Kind);
  return Answer;
}

RegistrationStackPopMemo::Answer
freshStackPopAnswer(const BinaryImage &Image, va_t Target, size_t &Work,
                    const detail::AbsoluteRelocationRootIndex *Roots) {
  return memoizedStackPopAnswer(
      Image, Target, Work, RegistrationStackPopMemo::QueryKind::Ordinary, [&] {
        const auto Proof = RegistrationCallCalleeIndex(Image, &Work, Roots)
                               .stackContract(Target);
        return RegistrationStackPopMemo::Answer{
            Proof ? std::optional<uint32_t>{Proof->StackPopBytes}
                  : std::nullopt,
            0, Proof && !Proof->RequiredImports.empty()};
      });
}

} // namespace

std::optional<uint32_t>
registration_abi::projectOpaqueCallReturnStack(const BinaryImage &Image,
                                               va_t Target, size_t &Work) {
  if (!isPlainRegistrationCalleeEntry(Image, Target))
    return std::nullopt;
  return memoizedStackPopAnswer(
             Image, Target, Work,
             RegistrationStackPopMemo::QueryKind::OpaqueProjection,
             [&] {
               Decoder Dec;
               if (!Dec.init(Image))
                 return RegistrationStackPopMemo::Answer{};
               CFGBuilder Builder;
               const LowFunc Callee =
                   readStackGraph(Builder, Image, Dec, Target);
               return RegistrationStackPopMemo::Answer{
                   registration_abi::projectOpaqueCallReturnStack(Image, Callee,
                                                                  Work)};
             })
      .Pop;
}

std::optional<uint32_t> getCheckedX86CalleeStackPop(const BinaryImage &Image,
                                                    va_t Target,
                                                    size_t *CumulativeWork) {
  if (!isPE32(Image))
    return std::nullopt;
  // Reuse only independently admitted entries from this invocation closure.
  // stackPop() retains the same recursion guards and import dependencies;
  // source-graph witnesses never enter its cache.
  if (auto *Owner =
          registration_abi::StackProofOwnerScope::find(Image, CumulativeWork))
    return Owner->stackPop(Target);
  size_t LocalWork = 0;
  size_t &Work = CumulativeWork ? *CumulativeWork : LocalWork;
  // A different work account, SEH level or C++ ancestry still requires a
  // fresh proof. Those boundaries do not change image-only relocation roles.
  return freshStackPopAnswer(
             Image, Target, Work,
             registration_abi::StackProofOwnerScope::relocationRoots(Image))
      .Pop;
}

std::optional<uint32_t> RegistrationCallCalleeIndex::stackPop(va_t Target) {
  const auto Proof = stackContract(Target);
  return Proof ? std::optional<uint32_t>{Proof->StackPopBytes} : std::nullopt;
}

std::optional<RegistrationCalleeStackContract>
RegistrationCallCalleeIndex::stackContract(va_t Target) {
  if (!hasStackProvableBodies(Image))
    return std::nullopt;
  return ReturningStackProof(Image, Work, StackCache, *this, StackDepth)
      .prove(Target);
}

std::optional<std::set<va_t>> registration_abi::importsToPreserveImageBytes(
    const BinaryImage &Image, llvm::ArrayRef<va_t> Entries,
    const ExceptionAddressRange &Range, size_t &Work) {
  if (!Range.isValid() || Range.size() > UINT16_MAX ||
      Range.Begin > UINT32_MAX ||
      !hasResidentRegistrationData(Image, FrameValue::imageAddress(Range.Begin),
                                   false, Work) ||
      !hasSEHCallbackImageMemory(Image, Range.Begin, Range.size(), false, Work))
    return std::nullopt;
  // Results are conditional on this particular protected range. The normal
  // returning-stack index cannot answer a question about these writable bytes.
  std::map<va_t, std::optional<RegistrationCalleeStackContract>> Cache;
  RegistrationCallCalleeIndex Owner(Image, &Work);
  unsigned Depth = 0;
  ReturningStackProof Proof(Image, Work, Cache, Owner, Depth, nullptr, &Range);
  return initializerImports(
      Entries, [&](va_t Target) { return Proof.prove(Target); }, Work);
}

std::optional<uint32_t> getCheckedX86IndependentCalleeStackPop(
    const BinaryImage &Image, va_t Target, size_t &Work, size_t Limit,
    const detail::AbsoluteRelocationRootIndex *Roots) {
  if (!hasStackProvableBodies(Image) || Work >= Limit ||
      !ActiveStackProofs.empty() ||
      registration_abi::StackProofOwnerScope::active() ||
      registration_abi::hasActiveCxxCalleeProof() || x86SEHStateAnalysisLevel())
    return std::nullopt;
  // Embed the caller's remaining allowance in the existing cumulative work
  // account. Nested bodies share this exact counter and owner; they never
  // acquire a new allowance. A short outer budget stops the proof itself,
  // rather than merely rejecting an answer after unbounded work was done.
  const size_t Allowance =
      std::min(Limit - Work, limits::kMaxRegistrationEHStateWork);
  const size_t Before = limits::kMaxRegistrationEHStateWork - Allowance;
  size_t CalleeWork = Before;
  const auto Answer = freshStackPopAnswer(Image, Target, CalleeWork, Roots);
  std::optional<uint32_t> Pop =
      Answer.HasImportDependencies ? std::nullopt : Answer.Pop;
  if (Answer.HasImportDependencies && Answer.Pop &&
      CalleeWork < limits::kMaxRegistrationEHStateWork) {
    // This projection grants only returning ESP. Its separate memo key keeps
    // ordinary contracts and their IAT-preservation premises intact.
    const auto Independent = registration_abi::projectOpaqueCallReturnStack(
        Image, Target, CalleeWork);
    if (Independent == Answer.Pop)
      Pop = Independent;
  }
  Work += CalleeWork - Before;
  return Pop;
}

std::optional<std::vector<RegistrationCalleeStackContract>>
RegistrationCallCalleeIndex::stackContracts(const LowFunc &Function) {
  std::vector<RegistrationCalleeStackContract> Result;
  if (!isPE32(Image))
    return Result;
  const auto FrameCalls =
      registration_abi::checkedRegistrationFrameCalls(Image, Function, Work);
  if (!FrameCalls)
    return std::nullopt;
  std::set<std::pair<va_t, bool>> Targets;
  using CallSite = std::pair<const LowBlock *, const LowOp *>;
  std::map<va_t, llvm::SmallVector<CallSite, 1>> AfterStore;
  const bool RegisteredSEH = Function.ExceptionMetadata &&
                             Function.ExceptionMetadata->Registration &&
                             !Function.ExceptionMetadata->Cxx;
  for (const auto &Block : Function.Blocks)
    for (const auto &Op : Block.Ops) {
      if (!chargeCalleeWork(Work, 1))
        return std::nullopt;
      if (!FrameCalls->count(&Op) &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
          Op.Inputs[0].Size == 4) {
        Targets.emplace(Op.Inputs[0].Offset, Op.Opcode == NdOp::INDIR_CALL);
        if (RegisteredSEH && Op.Opcode == NdOp::CALL &&
            &Op != Block.Ops.data() && (&Op)[-1].Opcode == NdOp::STORE)
          AfterStore[Op.Inputs[0].Offset].emplace_back(&Block, &Op);
      }
      if (Targets.size() >
          ::neverd::limits::ir::
              kRegistrationCalleeStackRegistrationCallCalleeIndexStackContractsTargetsSizeLimit)
        return std::nullopt;
    }
  // Retain one source graph for all interior callback entries. Each queried
  // entry gets its own reachable instructions, import dependencies and
  // reaching-register proof.
  StackBody Parent(Image, Function, Work);
  if (!chargeCalleeWork(Work, 1))
    return std::nullopt;
  std::map<va_t, std::vector<std::pair<va_t, int>>> ImportLoads;
  if (Parent.Valid)
    for (const auto &[Occurrence, Slot] : Parent.ImportLoads) {
      if (!chargeCalleeWork(Work, 1))
        return std::nullopt;
      Targets.emplace(Slot, true);
      ImportLoads[Slot].push_back(Occurrence);
    }
  if (Targets.size() >
      ::neverd::limits::ir::
          kRegistrationCalleeStackRegistrationCallCalleeIndexStackContractsTargetsSizeLimit)
    return std::nullopt;
  ReturningStackProof Proof(Image, Work, StackCache, *this, StackDepth,
                            &Parent);
  for (const auto &[Target, Indirect] : Targets) {
    if (Indirect) {
      // Stack cleanup and normal binding preservation are separate facts;
      // neither permits rewriting exception dispatch or borrowing a frame.
      const auto *Import = Image.findImportAt(Target);
      if (Import && Import->IATAddr == Target)
        if (auto Pop = registration_abi::checkedRegistrationImportStackPop(
                Image, Target)) {
          RegistrationCalleeStackContract Contract{Target, *Pop, true,
                                                   ImportLoads[Target]};
          Contract.PreservesImportBindings =
              registration_abi::preservesRegistrationImportBindings(Image,
                                                                    Target);
          Result.push_back(std::move(Contract));
        }
      continue;
    }
    if (Target == Function.Entry)
      continue;
    if (auto Callee = Proof.prove(Target)) {
      Result.push_back(std::move(*Callee));
      continue;
    }
    const auto Sites = AfterStore.find(Target);
    if (Sites == AfterStore.end() || !Parent.Valid ||
        Parent.Entries.count(Target) ||
        !registration_abi::isPlainRegistrationCalleeEntry(Image, Target) ||
        !llvm::any_of(Sites->second, [&](const CallSite &Site) {
          return Parent.hasPushedWord(*Site.first, *Site.second);
        }))
      continue;
    // One genuine PUSH/CALL warrants the extra query. A different occurrence
    // of the same target must still establish a readable word at transfer.
    ReturningStackProof WithWord(Image, Work, StackCache, *this, StackDepth);
    if (auto Callee = WithWord.prove(Target, CallerWordBytes)) {
      Callee->StackPopRequiresCallerWord = true;
      Callee->PreservesImportBindings = false;
      Callee->PreservesImportBindingsWithCallerWord = false;
      Callee->StandardStreamReturn.reset();
      Result.push_back(std::move(*Callee));
    }
  }
  return Result;
}
} // namespace neverd
