//===- RegistrationCalleeABI.cpp - PE32 callee contracts ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../Windows/SEHScalarFormat.h"
#include "RegistrationABIPrivate.h"
#include "RegistrationCRTData.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationImportLoad.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/RegistrationLeafPrefixMemo.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringSwitch.h"

#include <algorithm>
#include <deque>
#include <set>

namespace neverd::registration_abi {
namespace {

bool isCallerCleanupCRTImport(const Import &Imported) {
  enum class Family {
    Unknown,
    Legacy,
    Memory,
    Math,
    MathHandler,
    Locale,
    Stdio,
    Runtime,
    Heap,
    StandardHeap,
    Initializers
  };
  const auto Provider = llvm::StringSwitch<Family>(Imported.Name)
#define NEVERD_REGISTRATION_CRT_CLEANUP(Name, Kind) .Case(Name, Family::Kind)
#include "RegistrationRuntimeImports.def"
                            .Default(Family::Unknown);
  if (Provider == Family::Legacy)
    return coff_loader::isX86LegacyCRTProvider(Imported.Module);
  if (Provider == Family::Memory)
    return coff_loader::isX86MemoryCleanupProvider(Imported.Module);
  if (Provider == Family::Math)
    return coff_loader::isX86MathCleanupProvider(Imported.Module);
  if (Provider == Family::MathHandler)
    return coff_loader::isX86LegacyCRTProvider(Imported.Module) ||
           coff_loader::isX86MathCleanupProvider(Imported.Module);
  if (Provider == Family::Locale)
    return coff_loader::isX86LegacyCRTProvider(Imported.Module) ||
           coff_loader::isUCRTLocaleProvider(Imported.Module);
  if (Provider == Family::Stdio)
    return coff_loader::isUCRTStdioProvider(Imported.Module);
  if (Provider == Family::Runtime)
    return coff_loader::isUCRTRuntimeProvider(Imported.Module);
  if (Provider == Family::Heap)
    return coff_loader::isUCRTHeapProvider(Imported.Module);
  if (Provider == Family::StandardHeap)
    return coff_loader::isX86LegacyCRTProvider(Imported.Module) ||
           coff_loader::isUCRTHeapProvider(Imported.Module);
  if (Provider == Family::Initializers)
    return coff_loader::isX86LegacyCRTProvider(Imported.Module) ||
           coff_loader::isUCRTRuntimeProvider(Imported.Module);
  return registrationCRTAccessorAccess(Imported).has_value();
}

} // namespace

bool isPlainRegistrationCalleeEntry(const BinaryImage &Image, va_t Target) {
  return Image.Arch == Arch::X86 && Image.Bits == Bitness::Bits32 &&
         Image.Format == BinaryFormat::COFF && Target <= UINT32_MAX &&
         Image.isCodeAddress(Target) &&
         !Image.ExceptionMetadata.findFunction(Target);
}

namespace {
const Import *checkedProviderImportSlot(const BinaryImage &Image, va_t Target,
                                        bool (*Provider)(const Import &)) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF)
    return nullptr;
  const auto *Import = Image.findImportAt(Target);
  // Rule out unrelated routines before walking the slot's storage evidence.
  if (!Import || Import->IATAddr != Target ||
      (Provider && !Provider(*Import)) ||
      !Image.isValidImportStorageSlot(Import->IATAddr, Import->Name))
    return nullptr;
  for (const auto &Other : Image.Imports)
    if (Other.IATAddr == Import->IATAddr &&
        (Other.Name != Import->Name ||
         !llvm::StringRef(Other.Module).equals_insensitive(Import->Module)))
      return nullptr;
  const auto Storage = Image.collectImportStorageSlot(Import->IATAddr);
  const auto Slot = Storage.Slots.find(Import->IATAddr);
  if (Storage.Conflicts.count(Import->IATAddr) || Slot == Storage.Slots.end() ||
      Slot->second.Name != Import->Name || Slot->second.Addend)
    return nullptr;
  return Import;
}

const Import *
checkedRuntimeImportSlot(const BinaryImage &Image, va_t Target,
                         bool (*Provider)(const Import &) = nullptr) {
  const auto *Import = checkedProviderImportSlot(Image, Target, Provider);
  return Import && isFileBackedPEImportSlot(Image, Target) ? Import : nullptr;
}

bool isRaiseExceptionProvider(const Import &Import) {
  return Import.Name == "RaiseException" &&
         coff_loader::isRaiseExceptionProvider(Import.Module);
}

bool isStartupInfoProvider(const Import &Import) {
  return Import.Name == "GetStartupInfoW" &&
         llvm::StringRef(Import.Module).equals_insensitive("kernel32.dll");
}

bool isHeapTerminationProvider(const Import &Import) {
  return Import.Name == "HeapSetInformation" &&
         llvm::StringRef(Import.Module).equals_insensitive("kernel32.dll");
}

bool isInterlockedProvider(const Import &Import) {
  return Import.Name == "InterlockedCompareExchange" &&
         llvm::StringRef(Import.Module).equals_insensitive("kernel32.dll");
}

bool isSleepProvider(const Import &Import) {
  return Import.Name == "Sleep" &&
         llvm::StringRef(Import.Module).equals_insensitive("kernel32.dll");
}

bool checkedDirectRuntimeCall(const BinaryImage &Image, const LowOp &Op,
                              size_t &Work, bool (*Provider)(const Import &)) {
  if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 || Op.Seq < 0 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 4 ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None || Op.Addr > UINT32_MAX - 6 ||
      !chargeCalleeWork(Work, 10))
    return false;
  if (!checkedRuntimeImportSlot(Image, Op.Inputs[0].Offset, Provider))
    return false;
  const auto Bytes =
      readImmutablePE32CodeBytes(Image, Op.Addr, 6, {Op.Addr + 2});
  return Bytes && (*Bytes)[0] == 0xff && (*Bytes)[1] == 0x15 &&
         readLE<uint32_t>(Bytes->data() + 2) == Op.Inputs[0].Offset;
}
} // namespace

const Import *checkedImportSlot(const BinaryImage &Image, va_t Target) {
  return checkedProviderImportSlot(Image, Target, nullptr);
}

bool isCheckedRegistrationPrint(const BinaryImage &Image, const LowOp &Call,
                                const LowOp &Format, size_t Words,
                                size_t &Work) {
  constexpr uint16_t Word = sizeof(uint32_t);
  if (!Words || Words > limits::kMaxCallArgs || Call.Opcode != NdOp::CALL ||
      Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
      Call.Inputs[0].Size != Word || Call.Addr > UINT32_MAX - 5 ||
      Call.Inputs[0].Offset > UINT32_MAX - 6 || Format.Opcode != NdOp::STORE ||
      Format.NumInputs != 2 || !Format.Inputs[1].isConst() ||
      Format.Inputs[1].Size != Word || Format.Addr >= Call.Addr ||
      (Call.Addr - Format.Addr != 5 && Call.Addr - Format.Addr != 6) ||
      !chargeCalleeWork(Work, Image.Imports.size() + 1))
    return false;
  const auto Target = Call.Inputs[0].Offset;
  const auto *Callee = Image.findImportStubAt(Target);
  if (!Callee || Callee->Name != "printf" || Callee->IsDelayImport ||
      !coff_loader::isX86LegacyCRTProvider(Callee->Module) ||
      checkedRuntimeImportSlot(Image, Callee->IATAddr) != Callee)
    return false;

  // Require PUSH imm32 or MOV [EAX],imm32 followed by CALL rel32 and
  // a jump through precisely the import slot checked above.
  const auto Bytes = readImmutablePE32CodeBytes(
      Image, Format.Addr, Call.Addr + 5 - Format.Addr, {Call.Addr - Word}, Work,
      limits::kMaxRegistrationEHStateWork);
  const auto Thunk =
      readImmutablePE32CodeBytes(Image, Target, 6, {Target + 2}, Work,
                                 limits::kMaxRegistrationEHStateWork);
  const size_t At = Call.Addr - Format.Addr;
  const auto Address = Format.Inputs[1].Offset;
  if (!Bytes || !Thunk || (*Thunk)[0] != 0xff || (*Thunk)[1] != 0x25 ||
      readLE<uint32_t>(Thunk->data() + 2) != Callee->IATAddr ||
      (At == 5 ? (*Bytes)[0] != 0x68
               : ((*Bytes)[0] != 0xc7 || (*Bytes)[1] != 0)) ||
      readLE<uint32_t>(Bytes->data() + At - Word) != Address ||
      (*Bytes)[At] != 0xe8 ||
      uint32_t(Call.Addr + 5 + readLE<uint32_t>(Bytes->data() + At + 1)) !=
          Target ||
      !chargeCalleeWork(Work, Image.Segments.size() + 1))
    return false;

  // Use the segment only to locate a candidate terminator. Check the
  // complete range including the NUL with the immutable storage owner.
  const auto *Segment = Image.getSegmentFor(Address);
  if (!Segment || Address - Segment->VA >= Segment->Data.size())
    return false;
  const size_t Begin = Address - Segment->VA;
  const size_t Limit =
      std::min(kMaxWindowsSEHFormatBytes, Segment->Data.size() - Begin);
  if (!chargeCalleeWork(Work, Limit))
    return false;
  const auto *Start = Segment->Data.data() + Begin;
  const size_t Size = std::find(Start, Start + Limit, 0) - Start;
  if (Size == Limit || Size >= UINT16_MAX)
    return false;
  const auto Text =
      readImmutableRegistrationImageBytes(Image, Address, Size + 1, Work);
  if (!Text || Text->back())
    return false;
  const auto Count = seh_frame::x86IntegerArgumentWords(
      llvm::StringRef(reinterpret_cast<const char *>(Text->data()), Size));
  return Count && *Count + 1 == Words;
}

bool isCheckedRegistrationRaiseSlot(const BinaryImage &Image, va_t Target) {
  return checkedRuntimeImportSlot(Image, Target, isRaiseExceptionProvider);
}

bool isCheckedRegistrationStartupInfoSlot(const BinaryImage &Image,
                                          va_t Target) {
  return checkedRuntimeImportSlot(Image, Target, isStartupInfoProvider);
}

bool isCheckedRegistrationStartupInfoCall(const BinaryImage &Image,
                                          const LowOp &Op, size_t &Work) {
  return checkedDirectRuntimeCall(Image, Op, Work, isStartupInfoProvider);
}

bool isCheckedRegistrationHeapTerminationSlot(const BinaryImage &Image,
                                              va_t Target) {
  return checkedRuntimeImportSlot(Image, Target, isHeapTerminationProvider);
}

bool isCheckedRegistrationHeapTerminationCall(const BinaryImage &Image,
                                              const LowOp &Op, size_t &Work) {
  return checkedDirectRuntimeCall(Image, Op, Work, isHeapTerminationProvider);
}

bool isCheckedRegistrationInterlockedSlot(const BinaryImage &Image,
                                          va_t Target) {
  return checkedRuntimeImportSlot(Image, Target, isInterlockedProvider);
}

bool isCheckedRegistrationInterlockedCall(const BinaryImage &Image,
                                          const LowOp &Op, size_t &Work) {
  return checkedDirectRuntimeCall(Image, Op, Work, isInterlockedProvider);
}

bool isCheckedRegistrationSleepSlot(const BinaryImage &Image, va_t Target) {
  return checkedRuntimeImportSlot(Image, Target, isSleepProvider);
}

bool isCheckedRegistrationSleepCall(const BinaryImage &Image, const LowOp &Op,
                                    size_t &Work) {
  return checkedDirectRuntimeCall(Image, Op, Work, isSleepProvider);
}

std::optional<uint32_t>
checkedRegistrationImportStackPop(const BinaryImage &Image, va_t Target) {
  // This owner proves an actual IAT slot. A registered veneer name cannot
  // replace the separate current-instruction proof for a direct call.
  const auto *Import = checkedRuntimeImportSlot(Image, Target);
  // Cleanup is independent of the callee's memory, callback and FP effects.
  if (Import && !Import->IsDelayImport && isCallerCleanupCRTImport(*Import))
    return 0;
  if (!Import)
    return std::nullopt;
  // These are returning ESP facts only. Dispatch, allocation, memory writes,
  // pointer results, callbacks and FP state need separate effect contracts.
  if (const auto Call = registration_state::kernelStartupCall(*Import))
    return *Call == registration_state::KernelStartupCall::Identifier ? 0 : 4;
  if (isRaiseExceptionProvider(*Import))
    return 16;
  if (isStartupInfoProvider(*Import))
    return 4;
  if (registration_state::isCheckedControlFPSlot(Image, Target))
    return 0;
  const llvm::StringRef Module = Import->Module;
  const llvm::StringRef Name = Import->Name;
  if (Module.equals_insensitive("kernel32.dll")) {
    // The SDK's PE32 WINAPI declarations use 32-bit stack carriers. Exact
    // exports matter: neither similarly named APIs nor other DLLs inherit it.
    if (Name == "IsDebuggerPresent")
      return 0;
    if (Name == "DecodePointer" || Name == "EncodePointer" || Name == "Sleep" ||
        Name == "UnhandledExceptionFilter")
      return 4;
    if (Name == "InterlockedExchange")
      return 8;
    if (Name == "InterlockedCompareExchange")
      return 12;
    if (Name == "HeapSetInformation")
      return 16;
  }
  return std::nullopt;
}

bool preservesRegistrationImportBindings(const BinaryImage &Image,
                                         va_t Target) {
  const auto *Import = checkedRuntimeImportSlot(Image, Target);
  if (!Import)
    return false;
  const llvm::StringRef Module = Import->Module;
  // The legacy MSVCR100 setters retain an int or encoded callback pointer in
  // CRT state without replacing the caller image's IAT. __setusermatherr does
  // not invoke that callback while setting it. Keep the write and runtime
  // values opaque: this is no frame, callback, result or no-throw contract.
  // Other CRT providers and the modern _set_app_type have separate contracts.
  if (Module.equals_insensitive("msvcr100.dll") &&
      (Import->Name == "__set_app_type" || Import->Name == "__setusermatherr"))
    return true;
  // The no-argument argc and argv accessors return addresses of CRT globals.
  // Loading through those pointers reads live process inputs.
  if (registrationCRTAccessorAccess(*Import) ||
      registration_state::kernelStartupCall(*Import) ==
          registration_state::KernelStartupCall::Identifier)
    return true;
  // These APIs transform pointer bits with a process-specific secret, without
  // replacing the caller image's import slots. Keep the runtime result opaque;
  // in particular, decoding does not establish frame-independent provenance.
  return Module.equals_insensitive("kernel32.dll") &&
         (Import->Name == "DecodePointer" || Import->Name == "EncodePointer");
}

std::optional<RegistrationImportLoad>
checkedRegistrationImportLoad(const BinaryImage &Image, const LowBlock &Block,
                              const LowInstructionBoundary &Boundary,
                              size_t &Work,
                              RegistrationImportLoadPolicy Policy) {
  if (!chargeCalleeWork(Work, 1) ||
      (Boundary.OpCount != 3 && Boundary.OpCount != 4) ||
      !chargeCalleeWork(Work, 16))
    return std::nullopt;
  auto Load = registrationImportLoad(Block, Boundary);
  if (!Load || (Boundary.Size != 5 && Boundary.Size != 6) ||
      Boundary.Address > UINT32_MAX - Boundary.Size)
    return std::nullopt;
  if (!checkedRegistrationImportStackPop(Image, Load->Slot)) {
    if (Policy != RegistrationImportLoadPolicy::IncludeCRTData ||
        !isCheckedRegistrationCRTDataSlot(Image, Load->Slot))
      return std::nullopt;
    Load->Storage = RegistrationImportLoad::Kind::CRTData;
  }
  const unsigned Field = Boundary.Size - 4;
  const auto Bytes = readImmutablePE32CodeBytes(
      Image, Boundary.Address, Boundary.Size, {Boundary.Address + Field});
  if (!Bytes || readLE<uint32_t>(Bytes->data() + Field) != Load->Slot)
    return std::nullopt;
  const unsigned Register = Load->Register / x86reg::GeneralRegStride;
  if (Boundary.Size == 5
          ? (*Bytes)[0] != 0xa1 || Register != 0
          : (*Bytes)[0] != 0x8b || (*Bytes)[1] != uint8_t(0x05 + Register * 8))
    return std::nullopt;
  return Load;
}

bool callerPCIsNotReadBack(const ImageFrameEffects &Effects) {
  auto Read = Effects.Reads.begin();
  for (const auto &[Begin, End] : Effects.CallerPCWrites) {
    while (Read != Effects.Reads.end() && Read->second <= Begin)
      ++Read;
    if (Read != Effects.Reads.end() && Read->first < End)
      return false;
  }
  return true;
}

bool chargeDecodedCallee(size_t &Work, const LowFunc &Function) {
  for (const auto &Block : Function.Blocks)
    if (!chargeCalleeWork(Work, Block.Ops.size() +
                                    Block.InstructionBoundaries.size() + 1))
      return false;
  return true;
}

bool collectCalleeCodeRanges(const LowFunc &Function, const BinaryImage &Image,
                             size_t &Work,
                             std::vector<ExceptionAddressRange> &Ranges) {
  if (auto Error = validateLowInstructionBoundaries(
          Function, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(Error));
    return false;
  }
  std::set<std::pair<va_t, va_t>> Instructions;
  for (const auto &Block : Function.Blocks)
    for (const auto &Boundary : Block.InstructionBoundaries) {
      if (!chargeCalleeWork(Work, 1) || !Boundary.Size ||
          Boundary.Address > UINT32_MAX ||
          Boundary.Size > uint64_t(UINT32_MAX) + 1 - Boundary.Address ||
          !Image.isCodeAddress(Boundary.Address) ||
          !Image.readVA(Boundary.Address, Boundary.Size))
        return false;
      Instructions.emplace(Boundary.Address, Boundary.Address + Boundary.Size);
    }
  copyExtents(Instructions, Ranges);
  return !Ranges.empty() && llvm::any_of(Ranges, [&](const auto &Range) {
    return Range.contains(Function.Entry);
  });
}

} // namespace neverd::registration_abi

namespace neverd {

namespace {
using registration_abi::callerPCIsNotReadBack;
using registration_abi::chargeCalleeWork;
using registration_abi::chargeDecodedCallee;
using registration_abi::collectCalleeCodeRanges;
using registration_abi::copyExtents;
using registration_abi::hasPrivateCallerFrame;
using registration_abi::ImageFrameEffects;

bool retainLeafEntryBlocks(LowFunc &Function, size_t &Work,
                           uint32_t ExpectedPop) {
  std::map<int, const LowBlock *> Blocks;
  std::deque<int> Pending;
  for (const auto &Block : Function.Blocks) {
    if (!chargeCalleeWork(Work, 1) || !Blocks.emplace(Block.Id, &Block).second)
      return false;
    if (Block.StartAddr == Function.Entry)
      Pending.push_back(Block.Id);
  }
  if (Pending.size() != 1)
    return false;
  std::set<int> Reached;
  while (!Pending.empty()) {
    const int Id = Pending.front();
    Pending.pop_front();
    if (!chargeCalleeWork(Work, 1) || !Blocks.count(Id))
      return false;
    if (!Reached.insert(Id).second)
      continue;
    const auto &Block = *Blocks.at(Id);
    if (!chargeCalleeWork(Work, Block.InstructionBoundaries.size() +
                                    Block.Succs.size()))
      return false;
    for (const auto &Boundary : Block.InstructionBoundaries)
      if (Boundary.Control == LowInstructionControl::Return &&
          Boundary.Immediate.value_or(0) != ExpectedPop)
        return false;
    Pending.insert(Pending.end(), Block.Succs.begin(), Block.Succs.end());
  }
  // Only this physical entry is called. Address-taken roots without an
  // ordinary path from it do not contribute calls, effects or return cleanup.
  // Every retained edge and machine return was checked above; this projection
  // grants no ownership or rewrite permission for the discarded roots.
  llvm::erase_if(Function.Blocks,
                 [&](const auto &Block) { return !Reached.count(Block.Id); });
  for (auto &Block : Function.Blocks)
    llvm::erase_if(Block.Preds, [&](int Predecessor) {
      return !Reached.count(Predecessor);
    });
  Function.CalleePopBytes = ExpectedPop;
  return true;
}

} // namespace

namespace {
thread_local RegistrationLeafPrefixMemo *CurrentLeafPrefixRefusals = nullptr;
} // namespace

RegistrationLeafPrefixMemoScope::RegistrationLeafPrefixMemoScope(
    RegistrationLeafPrefixMemo &Memo)
    : Previous(CurrentLeafPrefixRefusals) {
  CurrentLeafPrefixRefusals = &Memo;
}

RegistrationLeafPrefixMemoScope::~RegistrationLeafPrefixMemoScope() {
  CurrentLeafPrefixRefusals = Previous;
}

std::optional<size_t> RegistrationLeafPrefixMemo::find(const BinaryImage &Other,
                                                       va_t Target,
                                                       uint32_t Pop,
                                                       bool ClosedCalls,
                                                       unsigned Level) {
  if (&Other != &Image)
    return std::nullopt;
  std::lock_guard<std::mutex> Lock(Mutex);
  const auto It = Refusals.find({Target, Pop, ClosedCalls, Level});
  return It == Refusals.end() ? std::nullopt
                              : std::optional<size_t>{It->second};
}

void RegistrationLeafPrefixMemo::record(const BinaryImage &Other, va_t Target,
                                        uint32_t Pop, bool ClosedCalls,
                                        unsigned Level, size_t Work) {
  if (&Other != &Image || Work >= limits::kMaxRegistrationEHStateWork)
    return;
  std::lock_guard<std::mutex> Lock(Mutex);
  if (Refusals.size() < limits::ir::kMaxRegistrationLeafPrefixRefusals)
    Refusals.emplace(std::make_tuple(Target, Pop, ClosedCalls, Level), Work);
}

std::optional<RegistrationLeafCalleeABI> registration_abi::checkedLeafCalleeABI(
    const BinaryImage &Image, va_t Target, size_t &Work,
    RegistrationLeafResult ResultKind, uint32_t CopyObjectSize,
    std::vector<RegistrationObjectExtent> *CopySource,
    InitializerFrame *Initializer, InitializerContext *Context,
    ObjectCallbackContext *Callbacks, uint32_t CallbackStackPopBytes) {
  if ((Initializer && CopyObjectSize) || (bool(Initializer) != bool(Context)) ||
      (Callbacks && (Initializer || CopyObjectSize)) ||
      (!Callbacks && CallbackStackPopBytes))
    return std::nullopt;
  if (!registration_abi::isPlainRegistrationCalleeEntry(Image, Target))
    return std::nullopt;
  const uint32_t Pop = Initializer      ? Initializer->StackPopBytes
                       : CopyObjectSize ? 4
                       : Callbacks      ? CallbackStackPopBytes
                                        : 0;
  const bool ClosedCalls = Context || Callbacks;
  const unsigned Level = x86SEHStateAnalysisLevel();
  RegistrationLeafPrefixMemo *Memo = Work <= limits::kMaxRegistrationEHStateWork
                                         ? CurrentLeafPrefixRefusals
                                         : nullptr;
  if (Memo)
    if (const auto Known = Memo->find(Image, Target, Pop, ClosedCalls, Level)) {
      chargeCalleeWork(Work, *Known);
      return std::nullopt;
    }
  const size_t Before = Work;
  if (!chargeCalleeWork(Work, 1))
    return std::nullopt;
  // Object, member, initializer and relay proofs ask the same callee many
  // times in one state solve; its plain graph is built once per image scope.
  auto Graph =
      registration_abi::readPlainCalleeGraph(Image, Target, "abi-leaf");
  if (!Graph)
    return std::nullopt;
  LowFunc Callee = std::move(*Graph);
  bool ReadChildContext = false;
  auto RefusePrefix = [&]() -> std::optional<RegistrationLeafCalleeABI> {
    // The fresh raw integer graph reads no enclosing callee proof. Only its
    // image-only checks before the first child query can be shared. Every
    // caller still pays the same work, including a shorter-budget refusal.
    if (Memo && !ReadChildContext && !Callee.ExceptionMetadata &&
        Work < limits::kMaxRegistrationEHStateWork)
      Memo->record(Image, Target, Pop, ClosedCalls, Level, Work - Before);
    return std::nullopt;
  };
  if (!chargeDecodedCallee(Work, Callee) || !Callee.hasCompleteLiftCoverage() ||
      Callee.Blocks.empty() || Callee.ExceptionMetadata ||
      !retainLeafEntryBlocks(Callee, Work, Pop))
    return RefusePrefix();
  InitializerCalls Initializers;
  ObjectCallbackCalls ObjectCallbacks;
  for (const auto &Block : Callee.Blocks) {
    if (Block.Succs.empty() &&
        (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::RETURN))
      return RefusePrefix();
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      // The private-frame interpreter rejects every reached ordinary leaf
      // call. Do not reject a call on a proved infeasible edge before that
      // shared traversal. Object graphs retain their separate closure check.
      if (!Context && !Callbacks)
        continue;
      if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 4 || Op.Seq < 0 ||
          Initializers.size() + ObjectCallbacks.size() >=
              kMaxObjectCallbackNodes)
        return RefusePrefix();
      ReadChildContext = true;
      if (Context) {
        auto Nested = checkedInitializerCalleeABI(Image, Op.Inputs[0].Offset,
                                                  Work, *Context);
        if (!Nested ||
            !Initializers
                 .emplace(std::make_pair(Op.Addr, Op.Seq), std::move(*Nested))
                 .second)
          return std::nullopt;
      } else {
        auto Nested = checkedObjectCallbackCalleeABI(Image, Op.Inputs[0].Offset,
                                                     Work, *Callbacks);
        if (!Nested ||
            !ObjectCallbacks
                 .emplace(std::make_pair(Op.Addr, Op.Seq), std::move(*Nested))
                 .second)
          return std::nullopt;
      }
    }
  }
  ImageFrameEffects Effects;
  bool IndependentScalarReturn = false;
  bool ClosedIntegerEffects = false;
  const PrivateFrameOptions Frame{
      .BorrowECX = true,
      .IndependentScalarReturn = &IndependentScalarReturn,
      .DiscardReturnValue = ResultKind == RegistrationLeafResult::Discarded,
      .CopyObjectSize = CopyObjectSize,
      .Initializer = Initializer,
      .Initializers = Initializer ? &Initializers : nullptr,
      .ObjectCallbacks = Callbacks ? &ObjectCallbacks : nullptr,
      .CallbackStackPopBytes = CallbackStackPopBytes,
      .ClosedIntegerEffects = &ClosedIntegerEffects};
  if (!hasPrivateCallerFrame(Callee, Image, Work, Effects, Frame))
    return std::nullopt;
  if (!callerPCIsNotReadBack(Effects))
    return std::nullopt;
  RegistrationLeafCalleeABI Result;
  Result.Target = Target;
  Result.StackPopBytes = Pop;
  Result.HasIndependentScalarReturn = IndependentScalarReturn;
  Result.PreservesArgumentBoundDispatchBindings = ClosedIntegerEffects;
  Result.PreservesBoundDispatchBindings = ClosedIntegerEffects &&
                                          !Initializer && !CopyObjectSize &&
                                          !CallbackStackPopBytes;
  Result.PreservesDispatchBindings =
      !Callbacks && !Pop && Result.PreservesBoundDispatchBindings &&
      Effects.ECXReads.empty() && Effects.ECXWrites.empty();
  if (!collectCalleeCodeRanges(Callee, Image, Work, Result.CodeRanges))
    return std::nullopt;
  std::set<std::pair<va_t, va_t>> Code;
  for (const auto &Range : Result.CodeRanges)
    Code.emplace(Range.Begin, Range.End);
  for (const auto &[Site, Nested] : Initializers) {
    if (!chargeCalleeWork(Work, Nested.Object.CodeRanges.size()))
      return std::nullopt;
    for (const auto &Range : Nested.Object.CodeRanges)
      Code.emplace(Range.Begin, Range.End);
  }
  for (const auto &[Site, Nested] : ObjectCallbacks) {
    Result.PreservesBoundDispatchBindings &=
        Nested.PreservesBoundDispatchBindings;
    if (!chargeCalleeWork(Work, Nested.CodeRanges.size()))
      return std::nullopt;
    for (const auto &Range : Nested.CodeRanges)
      Code.emplace(Range.Begin, Range.End);
  }
  Result.CodeRanges.clear();
  copyExtents(Code, Result.CodeRanges);
  copyExtents(Effects.ECXReads, Result.ECXReads);
  copyExtents(Effects.ECXWrites, Result.ECXWrites);
  copyExtents(Effects.Reads, Result.ImageReads);
  copyExtents(Effects.Writes, Result.ImageWrites);
  copyExtents(Effects.CallerPCWrites, Result.CallerPCWrites);
  if (CopySource)
    copyExtents(Effects.CopySourceReads, *CopySource);
  return Result;
}

std::optional<RegistrationLeafCalleeABI>
getCheckedX86RegistrationLeafCalleeABI(const BinaryImage &Image, va_t Target,
                                       size_t *CumulativeWork,
                                       RegistrationLeafResult ResultKind) {
  size_t LocalWork = 0;
  size_t &Work = CumulativeWork ? *CumulativeWork : LocalWork;
  return registration_abi::checkedLeafCalleeABI(Image, Target, Work,
                                                ResultKind);
}

} // namespace neverd
