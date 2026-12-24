//===- ImportCallee.cpp - Cached import pointer evidence ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reuse exact private-frame byte evidence when a caller caches an import.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/ImportCallee.h"

#include "LowStackOffsets.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowScalarConstant.h"

#include <utility>
#include <vector>

namespace neverd {
namespace {

std::optional<SourceFunctionTypeHint>
frameSignature(Arch A, BinaryFormat F, const FloatingCallArguments &Signature) {
  const auto Types = floatingCallTypes(A, F, Signature);
  if (!Types)
    return std::nullopt;
  const auto Placement =
      placeSourceParameters(A, F, Types->Result, Types->Parameters);
  if (!Placement || Placement->ResultPointer)
    return std::nullopt;
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  Hint.Architecture = A;
  Hint.HasExplicitABI = true;
  Hint.ReturnType = Types->Result;
  const auto &TRI = getTargetRegInfo(A);
  if (Signature.ReturnElements) {
    const unsigned Bytes = Signature.ReturnBytes / Signature.ReturnElements;
    if (Signature.ReturnElements > TRI.FPReturnRegs.size())
      return std::nullopt;
    for (unsigned I = 0; I < Signature.ReturnElements; ++I)
      Hint.ReturnComponents.push_back({SourceABICarrierKind::FloatingRegister,
                                       TRI.FPReturnRegs[I], 0,
                                       uint16_t(Bytes)});
  } else if (Signature.ReturnBytes) {
    Hint.ReturnLocation = {SourceABICarrierKind::FloatingRegister,
                           TRI.FPReturnReg, 0, Signature.ReturnBytes};
  }
  size_t Scalar = 0;
  for (size_t I = 0; I < Types->Parameters.size(); ++I) {
    SourceParameterTypeHint Parameter;
    Parameter.Type = Types->Parameters[I];
    if (!Signature.ParameterElements.empty() &&
        Signature.ParameterElements[I]) {
      for (unsigned J = 0; J < Signature.ParameterElements[I]; ++J) {
        const auto &Part = Signature.Scalars[Scalar++];
        Parameter.Components.push_back(
            {Part.Kind, Part.Register, Part.StackOffset, Part.Bytes});
      }
    } else {
      if (Placement->Parameters[I].size() != 1 ||
          Placement->Parameters[I][0].Indirect)
        return std::nullopt;
      Parameter.Location = Placement->Parameters[I][0].Location;
      ++Scalar;
    }
    Hint.Parameters.push_back(std::move(Parameter));
  }
  std::string Error;
  return validateSourceABI(Hint, Error) ? std::optional(std::move(Hint))
                                        : std::nullopt;
}
// Track complete words in one straight-line segment, relative to the SP at
// its start (possibly realigned). A transfer owns the outgoing area and
// its destination bytes, not the unchanged words above the returned SP.
// A register-only call can leave both its target and its count in spills.
// Only loadedCallSlot interprets a surviving producer as an import.
std::optional<SourceFrameDefinition>
stackTransferReload(const BinaryImage &Image, const LowFunc &Function,
                    const LowBlock &Block, size_t LoadIndex,
                    const ImportedCallSlotFacts &Known,
                    llvm::function_ref<unsigned(va_t)> TransferArgumentBytes,
                    size_t &Remaining) {
  const auto &Load = Block.Ops[LoadIndex];
  StackFrameModel Model(Image, Function.Entry);
  const int64_t Word = Model.Width;
  if (Load.Output.Size != Word ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
    return std::nullopt;
  Model.CallsKeepStackPointer = true;
  const auto Layout = Model.TRI->sourceIntegerArgumentLayout(Model.Format);
  const bool InRegisters = !Layout.Registers.empty();
  StackOffsetState State{{Model.StackPointer, {}}};
  auto Offset = [&](const NdVar &V) -> std::optional<int64_t> {
    auto It = State.find({V.Space, V.Offset, V.Size});
    if (It == State.end() || It->second.Base ||
        It->second.Lo != It->second.Hi ||
        It->second.Lo < -limits::ir::kSourceFrameAnalysisMaxFrame ||
        It->second.Hi > limits::ir::kSourceFrameAnalysisMaxFrame)
      return std::nullopt;
    return It->second.Lo;
  };
  struct SavedWord {
    size_t Index;
    std::optional<int64_t> Pointer;
    std::optional<uint64_t> Count;
  };
  // Scalar facts are for the length only. Keep a complete definition or
  // nothing: even a one-byte change invalidates its wider register.
  std::map<StackOffsetKey, uint64_t> Counts;
  const auto Count = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (!V.Size || V.Size > Word || isAddressProvenance(V.Provenance))
      return std::nullopt;
    if (V.isConst())
      return V.Offset;
    auto It = Counts.lower_bound({V.Space, V.Offset, V.Size});
    if (It == Counts.end() || It->first.Space != V.Space ||
        It->first.Offset != V.Offset ||
        (It->first.Size != V.Size && !V.isReg()))
      return std::nullopt;
    return It->second & (UINT64_MAX >> (8 * (8 - V.Size)));
  };
  std::map<int64_t, SavedWord> Words;
  auto Forget = [&](int64_t At, int64_t Bytes) {
    Words.erase(Words.upper_bound(At - Word), Words.lower_bound(At + Bytes));
  };
  size_t LastTransfer = 0;
  for (size_t I = 0; I <= LoadIndex; ++I) {
    if (!Remaining)
      return std::nullopt;
    --Remaining;
    const LowOp &Op = Block.Ops[I];
    if (I && Block.Ops[I - 1].Addr != Op.Addr) {
      const auto Scratch = [](const auto &Entry) {
        return Entry.first.Space != VnodeSpace::REG;
      };
      std::erase_if(State, Scratch);
      std::erase_if(Counts, Scratch);
    }
    if (I == LoadIndex)
      break;
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::ATOMIC_ADD ||
        Op.Opcode == NdOp::ATOMIC_CMPXCHG || Op.Opcode == NdOp::ATOMIC_XCHG)
      return std::nullopt;
    unsigned Pop = 0;
    std::optional<uint64_t> Value;
    if (Op.Opcode == NdOp::STORE) {
      const auto At = Offset(Op.Inputs[0]);
      if (!At || !Op.Inputs[1].Size)
        return std::nullopt;
      Forget(*At, Op.Inputs[1].Size);
      if (Op.Inputs[1].Size == Word)
        Words.emplace(*At,
                      SavedWord{I, Offset(Op.Inputs[1]), Count(Op.Inputs[1])});
    } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      auto It = Known.Calls.find({Block.Id, I});
      if (It == Known.Calls.end())
        return std::nullopt;
      const unsigned Args = TransferArgumentBytes(It->second);
      if (Args != 3 * Word && Args != 2 * Word)
        return std::nullopt;
      std::optional<int64_t> Dest;
      std::optional<uint64_t> Bytes;
      const auto SP = State.at(Model.StackPointer).Lo;
      if (InRegisters) {
        const unsigned N = Args / Word;
        if (N > Layout.Registers.size())
          return std::nullopt;
        Dest = Offset(NdVar::reg(Layout.Registers[0], Word));
        Bytes = Count(NdVar::reg(Layout.Registers[N - 1], Word));
      } else {
        Pop = Args;
        const auto D = Words.find(SP), L = Words.find(SP + Pop - Word);
        if (D == Words.end() || L == Words.end())
          return std::nullopt;
        Dest = D->second.Pointer;
        Bytes = L->second.Count;
      }
      if (!Dest || !Bytes || !*Bytes ||
          *Bytes > limits::ir::kSourceFrameAnalysisMaxFrame)
        return std::nullopt;
      Forget(*Dest, static_cast<int64_t>(*Bytes));
      Counts.clear();
      LastTransfer = I;
    } else if (InRegisters && Op.Opcode == NdOp::LOAD &&
               Op.Output.Size == Word) {
      if (auto At = Offset(Op.Inputs[0]))
        if (auto It = Words.find(*At); It != Words.end())
          Value = It->second.Count;
    } else if (InRegisters) {
      Value = lowScalarConstantResult(Op, Count);
    }
    const auto &Out = Op.Output;
    if (InRegisters && Out.Size && (Out.isReg() || Out.isTemp())) {
      std::erase_if(Counts, [&](const auto &Entry) {
        const auto &Key = Entry.first;
        return Out.Space == Key.Space && Out.Offset < Key.Offset + Key.Size &&
               Key.Offset < Out.Offset + Out.Size;
      });
      if (Value && Out.Size <= Word)
        Counts.emplace(StackOffsetKey{Out.Space, Out.Offset, Out.Size}, *Value);
    }
    transferStackOffsets(Model, Op, State);
    auto SP = State.find(Model.StackPointer);
    // An unknown write establishes a fresh base, not offset zero in
    // the outgoing area whose words were collected above.
    if (SP == State.end() || SP->second.Base)
      return std::nullopt;
    SP->second = SP->second.shifted(Pop);
    if (SP->second.Lo < -limits::ir::kSourceFrameAnalysisMaxFrame ||
        SP->second.Hi > limits::ir::kSourceFrameAnalysisMaxFrame)
      return std::nullopt;
    Words.erase(Words.begin(), Words.lower_bound(SP->second.Lo));
  }
  const auto At = Offset(Load.Inputs[0]);
  const auto Slot = At ? Words.find(*At) : Words.end();
  if (Slot == Words.end() || Slot->second.Index >= LastTransfer)
    return std::nullopt;
  const size_t Store = Slot->second.Index;
  const NdVar &Value = Block.Ops[Store].Inputs[1];
  if (!Value.isReg())
    return std::nullopt;
  // Capture the stored register's definition, not a new read of the
  // mutable slot. An intervening call or partial write breaks identity.
  for (size_t I = Store; I--;) {
    if (!Remaining)
      return std::nullopt;
    --Remaining;
    const auto &Op = Block.Ops[I];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    const NdVar &Out = Op.Output;
    if (!Out.isReg() || !Out.Size || Out.Offset >= Value.Offset + Value.Size ||
        Out.Offset + Out.Size <= Value.Offset)
      continue;
    if (Out == Value)
      return SourceFrameDefinition{Block.Id, I, Op.Addr, Op.Seq, Out};
    break;
  }
  return std::nullopt;
}
} // namespace

unsigned importBytePointerCount(const BinaryImage &Image, va_t Address,
                                size_t Arity) {
  if (!Address || (Arity != 2 && Arity != 3))
    return 0;
  const std::string Name = importCalleeCName(Image, Address);
  if (Arity == 3) {
    if (Name == "memcpy" || Name == "memmove")
      return 2;
    if (Name == "memset")
      return 1;
  }
  if (Image.Format != BinaryFormat::COFF ||
      !llvm::StringRef(Name).starts_with("Rtl"))
    return 0;
  const Import *Imp = Image.findImportAt(Address);
  if (!Imp ||
      (!llvm::StringRef(Imp->Module).equals_insensitive("ntoskrnl.exe") &&
       !llvm::StringRef(Imp->Module).equals_insensitive("ntdll.dll")))
    return 0;
  if (Arity == 3 && (Name == "RtlMoveMemory" ||
                     (Name == "RtlCopyMemory" && Image.getPointerSize() == 8)))
    return 2;
  return Arity == 2 && Name == "RtlZeroMemory" ? 1 : 0;
}

ImportedCallSlotFacts importedCallSlotFacts(
    const LowFunc &Function, const BinaryImage &Image,
    const std::map<va_t, FloatingCallArguments> &Signatures,
    const std::map<va_t, va_t> *ArgumentSources,
    llvm::function_ref<bool(va_t)> HasIntegerABI,
    llvm::function_ref<unsigned(va_t)> TransferArgumentBytes) {
  ImportedCallSlotFacts Result;
  const bool FrameContracts =
      Image.Arch == Arch::AArch64 && !Signatures.empty();
  if (!FrameContracts && !HasIntegerABI)
    return Result;
  const auto Format = Image.abiFormat();
  if (Format != BinaryFormat::COFF && Format != BinaryFormat::ELF &&
      Format != BinaryFormat::MachO)
    return Result;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.sourceIntegerArgumentLayout(Format);
  const bool Transfers =
      TransferArgumentBytes && !Function.RegistrationStates &&
      ((Image.Arch == Arch::X86 && Format == BinaryFormat::COFF) ||
       (!Layout.CallStackBase && Layout.Registers.size() >= 2 &&
        Layout.SlotBytes == TRI.PointerSize &&
        TRI.addressRegisterBytes() == TRI.PointerSize));
  size_t Remaining = limits::ir::kSourceFrameAnalysisRemaining;
  const auto Preserved =
      getTargetRegInfo(Image.Arch).callPreservedRanges(Format);
  const auto Preserves = [&](const NdVar &Value) {
    if (!Value.isReg() || Value.Offset > UINT64_MAX - Value.Size)
      return false;
    for (const auto &Range : Preserved)
      if (Value.Offset >= Range.Offset &&
          Value.Offset + Value.Size <= Range.Offset + Range.Bytes)
        return true;
    return false;
  };
  std::map<va_t, std::optional<SourceFunctionTypeHint>> Declarations;
  NativeSourceCalls Calls;
  std::vector<std::pair<const LowBlock *, size_t>> Candidates;
  std::set<NativeSourceCallKey> Occurrences;
  for (const auto &Block : Function.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      if (!Remaining)
        return {};
      --Remaining;
      if (const auto Site = nativeSourceCallKey(Block.Ops[I])) {
        if (!Occurrences.insert(*Site).second)
          return {};
        Candidates.emplace_back(&Block, I);
      }
    }
  // Only the register-only walk may cross a call for which no complete
  // memory contract was built. In particular, a reload after such a call
  // must not be mistaken for the captured register.
  std::set<const LowOp *> RegisterContracts;
  std::set<int> TransferBlocks;
  LoadedCallSlotProof Proof;
  Proof.WorkRemaining = &Remaining;
  Proof.Preserves = [&](const LowOp &Call, const NdVar &Value) {
    const auto Site = nativeSourceCallKey(Call);
    return Site && Calls.count(*Site) && Preserves(Value);
  };
  LoadedCallSlotProof RegistersOnly;
  RegistersOnly.WorkRemaining = &Remaining;
  RegistersOnly.Preserves = [&](const LowOp &Call, const NdVar &Value) {
    return RegisterContracts.count(&Call) && Preserves(Value);
  };
  bool Changed = true;
  while (Changed && Remaining) {
    Changed = false;
    for (const auto &[BlockPointer, I] : Candidates) {
      const auto &Block = *BlockPointer;
      if (!Remaining)
        return Result;
      --Remaining;
      const auto &Op = Block.Ops[I];
      const auto Site = nativeSourceCallKey(Op);
      if (!Site || RegisterContracts.count(&Op))
        continue;
      std::map<ImportedCallSlotFacts::Operation, SourceFrameDefinition> Reloads;
      bool NeedsFrameContract = false;
      Proof.Reload = [&](int BlockId,
                         size_t Index) -> std::optional<SourceFrameDefinition> {
        if (BlockId == Block.Id && TransferBlocks.count(BlockId)) {
          auto Def = stackTransferReload(Image, Function, Block, Index, Result,
                                         TransferArgumentBytes, Remaining);
          if (Def) {
            Reloads[{BlockId, Index}] = *Def;
            return Def;
          }
        }
        if (!FrameContracts)
          return std::nullopt;
        const auto Source = sourceFrameLoadedDefinition(
            Function, Image.Arch, Calls, BlockId, Index, Format, &Remaining);
        if (!Source)
          return std::nullopt;
        NeedsFrameContract = true;
        Reloads[{BlockId, Index}] = Source->Definition;
        return Source->Definition;
      };
      auto Slot = Op.Inputs[0].isConst()
                      ? std::optional<va_t>(Op.Inputs[0].Offset)
                      : loadedCallSlot(Function, Block, I, Op.Inputs[0],
                                       &RegistersOnly);
      if (!Slot && (FrameContracts || TransferBlocks.count(Block.Id)) &&
          !Op.Inputs[0].isConst())
        Slot = loadedCallSlot(Function, Block, I, Op.Inputs[0], &Proof);
      if (!Slot)
        continue;
      const bool Fixed =
          !NeedsFrameContract && HasIntegerABI && HasIntegerABI(*Slot);
      if ((!Fixed && (!FrameContracts || !Signatures.count(*Slot))) ||
          importCalleeName(Image, *Slot).empty() ||
          importOwnRoutine(Image, ArgumentSources, *Slot))
        continue;
      if (Fixed) {
        RegisterContracts.insert(&Op);
        if (Transfers && TransferArgumentBytes(*Slot))
          TransferBlocks.insert(Block.Id);
        Result.Calls[{Block.Id, I}] = *Slot;
        Result.Reloads.insert(Reloads.begin(), Reloads.end());
        Changed = true;
      }
      if (!FrameContracts)
        continue;
      const auto Signature = Signatures.find(*Slot);
      if (Signature == Signatures.end())
        continue;
      auto [Declaration, Inserted] = Declarations.try_emplace(*Slot);
      if (Inserted)
        Declaration->second =
            frameSignature(Image.Arch, Format, Signature->second);
      if (!Declaration->second)
        continue;
      NativeSourceCallContract Contract;
      Contract.Signature = &*Declaration->second;
      Calls.emplace(*Site, Contract);
      RegisterContracts.insert(&Op);
      Result.Calls[{Block.Id, I}] = *Slot;
      Result.Reloads.insert(Reloads.begin(), Reloads.end());
      Changed = true;
    }
  }
  return Result;
}
} // namespace neverd
