//===- PipelineCallAbi.cpp - Module call-ABI recovery --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recovery of every call's arguments and every forwarder's passed-through
/// parameters from the setup each caller writes, bounded by its callee's
/// recovered signature (recoverCallAbi). Source routes share this owner where
/// their call convention requires setup recovery or a positional stack prefix.
///
//===----------------------------------------------------------------------===//

#include "AArch64LinuxCallProbes.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineIncomingStack.h"
#include "PipelineReturnModelingDetail.h"

#include "neverd/Limits.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/RegistrationLeafPrefixMemo.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSEntryRegisters.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/WindowsStartup.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/HostMemory.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

bool needsCallSignatureRecovery(const CallArgumentConvention *Convention) {
  return Convention && (Convention->ArgumentsFromCallSetup ||
                        Convention->StackArgumentSummary);
}

void copyCallSignatureFacts(const PipelineResult &Source,
                            PipelineResult &Destination) {
#define COPY_SIGNATURE_FACT(Field) Destination.Field = Source.Field
  COPY_SIGNATURE_FACT(CallArgumentSources);
  COPY_SIGNATURE_FACT(CallMayWriteGPRs);
  COPY_SIGNATURE_FACT(CallBodyMayWriteGPRs);
  COPY_SIGNATURE_FACT(CallExitConstants);
  COPY_SIGNATURE_FACT(CallEntryReadGPRs);
  COPY_SIGNATURE_FACT(CallVariadicFrom);
  COPY_SIGNATURE_FACT(CallUnreadGPRs);
  COPY_SIGNATURE_FACT(CallUnreadStackWords);
  COPY_SIGNATURE_FACT(CallEntryStackArgs);
  COPY_SIGNATURE_FACT(CallEntryStackArgImports);
  COPY_SIGNATURE_FACT(CallEntryStackSlots);
  COPY_SIGNATURE_FACT(CallEntryArgumentCounts);
  COPY_SIGNATURE_FACT(CallEntryIntegerArguments);
  COPY_SIGNATURE_FACT(CallEntryFloatingArguments);
  COPY_SIGNATURE_FACT(CallEntryVariadicArguments);
  COPY_SIGNATURE_FACT(OmittedCalleeArgumentCounts);
  COPY_SIGNATURE_FACT(OmittedCalleeIntegerArguments);
  COPY_SIGNATURE_FACT(OmittedCalleeFloatingArguments);
  COPY_SIGNATURE_FACT(OmittedCalleeVariadicArguments);
  COPY_SIGNATURE_FACT(OmittedCalleeStackArgs);
  COPY_SIGNATURE_FACT(OmittedCalleeStackSlots);
  COPY_SIGNATURE_FACT(CallPrototypeArguments);
  COPY_SIGNATURE_FACT(CallUserPrototypes);
  COPY_SIGNATURE_FACT(KnownFunctionEntries);
#undef COPY_SIGNATURE_FACT
}

const std::map<va_t, FixedIntegerCallArguments> &
imageIntegerCallArguments(const PipelineResult &Result) {
  return Result.OmittedCalleeIntegerArguments
             ? *Result.OmittedCalleeIntegerArguments
             : Result.CallEntryIntegerArguments.get();
}

namespace {
/// The entries callee lifts know: the function symbols of \p Img that are
/// not boundary guesses, and the entries \p Result was told of.
std::set<va_t> calleeLiftEntries(const BinaryImage &Img,
                                 const PipelineResult &Result) {
  std::set<va_t> Entries;
  for (const auto &Symbol : Img.Symbols)
    if (Symbol.IsFunc && !Symbol.IsBoundaryGuess)
      Entries.insert(Symbol.Addr);
  if (Result.KnownFunctionEntries)
    Entries.insert(Result.KnownFunctionEntries->begin(),
                   Result.KnownFunctionEntries->end());
  return Entries;
}

/// The argument counts of prototyped imports that the conversion of an
/// omitted callee reads (PipelineResult::OmittedCalleeArgumentCounts).
const std::map<va_t, int> &
omittedCalleeArgumentCounts(const PipelineResult &Result) {
  return Result.OmittedCalleeArgumentCounts
             ? *Result.OmittedCalleeArgumentCounts
             : Result.CallEntryArgumentCounts;
}

const std::map<va_t, FloatingCallArguments> &
omittedCalleeFloatingArguments(const PipelineResult &Result) {
  return Result.OmittedCalleeFloatingArguments
             ? *Result.OmittedCalleeFloatingArguments
             : Result.CallEntryFloatingArguments.get();
}

const std::map<va_t, std::vector<uint16_t>> &
omittedCalleeVariadicArguments(const PipelineResult &Result) {
  return Result.OmittedCalleeVariadicArguments
             ? *Result.OmittedCalleeVariadicArguments
             : Result.CallEntryVariadicArguments.get();
}

const std::map<va_t, int> &
omittedCalleeStackArgs(const PipelineResult &Result) {
  return Result.OmittedCalleeStackArgs ? *Result.OmittedCalleeStackArgs
                                       : Result.CallEntryStackArgs.get();
}

const std::set<va_t> &omittedCalleeStackSlots(const PipelineResult &Result) {
  return Result.OmittedCalleeStackSlots ? *Result.OmittedCalleeStackSlots
                                        : Result.CallEntryStackSlots;
}
} // namespace

OmittedCalleeMemo::SummaryRead
OmittedCalleeMemo::readAt(const PipelineResult &Result, va_t Key,
                          bool EntryReads) {
  SummaryRead Read;
  Read.Key = Key;
  if (const auto It = Result.CallMayWriteGPRs.find(Key);
      It != Result.CallMayWriteGPRs.end())
    Read.MayWrite = It->second;
  if (const auto It = Result.CallExitConstants.find(Key);
      It != Result.CallExitConstants.end())
    Read.ExitConstants = It->second;
  if (const auto It = Result.CallEntryReadGPRs.find(Key);
      EntryReads && It != Result.CallEntryReadGPRs.end())
    Read.EntryReads = It->second;
  if (const auto It = Result.CallUnreadGPRs.find(Key);
      It != Result.CallUnreadGPRs.end())
    Read.Unread = It->second;
  const auto &StackArgs = omittedCalleeStackArgs(Result);
  if (const auto It = StackArgs.find(Key); It != StackArgs.end())
    Read.StackArgs = It->second;
  Read.StackSlot = omittedCalleeStackSlots(Result).count(Key) != 0;
  const std::map<va_t, int> &Counts = omittedCalleeArgumentCounts(Result);
  if (const auto It = Counts.find(Key); It != Counts.end())
    Read.ArgumentCount = It->second;
  const auto &Integer = imageIntegerCallArguments(Result);
  if (const auto It = Integer.find(Key); It != Integer.end())
    Read.IntegerArguments = It->second;
  const auto &Floating = omittedCalleeFloatingArguments(Result);
  if (const auto It = Floating.find(Key); It != Floating.end())
    Read.FloatingArguments = It->second;
  const auto &Variadic = omittedCalleeVariadicArguments(Result);
  if (const auto It = Variadic.find(Key); It != Variadic.end())
    Read.VariadicArguments = It->second;
  if (const auto It = Result.CallVariadicFrom.find(Key);
      It != Result.CallVariadicFrom.end())
    Read.VariadicFrom = It->second;
  return Read;
}

bool OmittedCalleeMemo::Conversion::readsHold(const PipelineResult &Result,
                                              bool UseKernelServices) const {
  if (KernelServiceInputs != UseKernelServices)
    return false;
  // readAt(Result, Read.Key) == Read, compared where the summaries hold
  // them rather than on a copy of each.
  const auto &StackArgs = omittedCalleeStackArgs(Result);
  const auto &StackSlots = omittedCalleeStackSlots(Result);
  const auto &Counts = omittedCalleeArgumentCounts(Result);
  const auto &Integer = imageIntegerCallArguments(Result);
  const auto &Floating = omittedCalleeFloatingArguments(Result);
  const auto &Variadic = omittedCalleeVariadicArguments(Result);
  return std::all_of(Reads.begin(), Reads.end(), [&](const SummaryRead &Read) {
    const va_t Key = Read.Key;
    const auto Same = [Key](const auto &Map, const auto &Value) {
      const auto Found = Map.find(Key);
      return Found == Map.end() ? !Value : Value && *Value == Found->second;
    };
    return Same(Result.CallMayWriteGPRs, Read.MayWrite) &&
           Same(Result.CallExitConstants, Read.ExitConstants) &&
           (!EntryReads || Same(Result.CallEntryReadGPRs, Read.EntryReads)) &&
           Same(Result.CallUnreadGPRs, Read.Unread) &&
           Same(StackArgs, Read.StackArgs) &&
           (StackSlots.count(Key) != 0) == Read.StackSlot &&
           Same(Counts, Read.ArgumentCount) &&
           Same(Result.CallVariadicFrom, Read.VariadicFrom) &&
           Same(Integer, Read.IntegerArguments) &&
           Same(Floating, Read.FloatingArguments) &&
           Same(Variadic, Read.VariadicArguments);
  });
}

const OmittedCalleeMemo::Conversion *
OmittedCalleeMemo::Callee::conversionFor(const PipelineResult &Result,
                                         bool UseKernelServices) {
  const auto Holds = std::find_if(
      Conversions.begin(), Conversions.end(), [&](const Conversion &C) {
        return C.readsHold(Result, UseKernelServices);
      });
  if (Holds == Conversions.end())
    return nullptr;
  std::rotate(Conversions.begin(), Holds, std::next(Holds));
  return &Conversions.front();
}

ImageCallIndexes::ImageCallIndexes(const BinaryImage &Img)
    : Image(Img), SymbolData(Img.Symbols.data()),
      SymbolCount(Img.Symbols.size()), ExportData(Img.Exports.data()),
      ExportCount(Img.Exports.size()) {}

bool ImageCallIndexes::readFrom(const BinaryImage &Img) const {
  return &Image == &Img && SymbolData == Img.Symbols.data() &&
         SymbolCount == Img.Symbols.size() &&
         ExportData == Img.Exports.data() && ExportCount == Img.Exports.size();
}

const std::map<va_t, std::string> &ImageCallIndexes::functionNames() const {
  if (!FunctionNames)
    FunctionNames = imageFunctionNames(Image);
  return *FunctionNames;
}

const std::map<va_t, PointerVariableCallee> &
ImageCallIndexes::pointerCallees() const {
  if (!PointerCallees)
    PointerCallees = collectPointerVariableCallees(Image);
  return *PointerCallees;
}

std::shared_ptr<const ImageCallIndexes>
OmittedCalleeMemo::callIndexes(const BinaryImage &Img) const {
  if (auto Shared = InventoryCalls.lock(); Shared && Shared->readFrom(Img))
    return Shared;
  if (Calls && Calls->readFrom(Img))
    return Calls;
  return std::make_shared<const ImageCallIndexes>(Img);
}

void OmittedCalleeMemo::adopt(
    const BinaryImage &Img, const PipelineResult &Result,
    std::shared_ptr<const ExecutableCodeOwnerIndex> Owners) {
  if (Image == &Img && Calls->readFrom(Img) &&
      SymbolData == Img.Symbols.data() && SymbolCount == Img.Symbols.size() &&
      // 融合双方条件：上游按 SharedValue 比较来源表（指针或内容相等），
      // fork 追加已知入口集合的指针比较；全部一致时才可早退复用。
      CallArgumentSources == Result.CallArgumentSources &&
      KnownEntries == Result.KnownFunctionEntries) {
    // The same sources, perhaps another instance of them: share the run's,
    // so that the next run holding it compares one pointer, not every entry.
    CallArgumentSources = Result.CallArgumentSources;
    return;
  }
  Image = &Img;
  SymbolData = Img.Symbols.data();
  SymbolCount = Img.Symbols.size();
  CallArgumentSources = Result.CallArgumentSources;
  KnownEntries = Result.KnownFunctionEntries;
  FunctionEntries = calleeLiftEntries(Img, Result);
  // Only an inventory guarantees the image is unchanged across adoptions.
  // A standalone memo must reread its pointer variables and names.
  Calls.reset();
  Calls = callIndexes(Img);
  (void)Calls->pointerCallees();
  CodeOwners = std::move(Owners);
  AbsoluteRelocationRoots.reset();
  NoReturnTargets.reset();
  RuntimeRoutineCalls.reset();
  CodePointerTargets.reset();
  NoReturnCallees.reset();
  Callees.clear();
  Bytes = 0;
  ++Adoptions;
  Globals.reset();
  Solve.reset();
}

const libc::NoReturnTargetIndex &OmittedCalleeMemo::noReturnTargets() {
  if (!NoReturnTargets)
    NoReturnTargets = std::make_shared<const libc::NoReturnTargetIndex>(*Image);
  return *NoReturnTargets;
}

const InternalNoReturnIndex &OmittedCalleeMemo::noReturnCallees() {
  if (!NoReturnCallees)
    NoReturnCallees = std::make_shared<const InternalNoReturnIndex>(
        *Image, &FunctionEntries, &noReturnTargets(),
        &absoluteRelocationRoots(), &codeOwners());
  return *NoReturnCallees;
}

const ExecutableCodeOwnerIndex &OmittedCalleeMemo::codeOwners() {
  if (!CodeOwners)
    CodeOwners = std::make_shared<const ExecutableCodeOwnerIndex>(*Image);
  return *CodeOwners;
}

const std::map<va_t, std::string> &OmittedCalleeMemo::functionNames() {
  if (!Calls->readFrom(*Image))
    Calls = callIndexes(*Image);
  return Calls->functionNames();
}

const detail::AbsoluteRelocationRootIndex &
OmittedCalleeMemo::absoluteRelocationRoots() {
  if (!AbsoluteRelocationRoots)
    AbsoluteRelocationRoots =
        std::make_shared<const detail::AbsoluteRelocationRootIndex>(*Image);
  return *AbsoluteRelocationRoots;
}

const std::map<va_t, Intrinsic> &OmittedCalleeMemo::runtimeRoutineCalls() {
  if (!RuntimeRoutineCalls)
    RuntimeRoutineCalls = runtimeRoutineCallsOf(*Image, Image->Arch);
  return *RuntimeRoutineCalls;
}

const std::vector<va_t> &OmittedCalleeMemo::codePointerTargets() {
  if (!CodePointerTargets)
    CodePointerTargets = codePointerTargetsOf(*Image);
  return *CodePointerTargets;
}

OmittedCalleeMemo::Conversion *
OmittedCalleeMemo::conversionOf(const MedFunc &Body) {
  const auto Found = Callees.find(Body.Entry);
  if (Found == Callees.end())
    return nullptr;
  for (Conversion &Each : Found->second.Conversions)
    if (Each.Body.get() == &Body)
      return &Each;
  return nullptr;
}

namespace {
/// What \p Body's blocks, operations and external operands count against the
/// memo's bound (keep).
size_t bodyBytes(const MedFunc &Body) {
  size_t Bytes = sizeof(MedFunc);
  for (const MedBlock &Block : Body.Blocks) {
    Bytes += sizeof(MedBlock) + Block.Ops.size() * sizeof(MedOp) +
             Block.Phis.size() * sizeof(PhiNode);
    // Expanded operand storage remains allocated when an operation shrinks.
    for (const MedOp &Op : Block.Ops) {
      if (Op.Inputs.capacity() > MedOp::InlineInputs)
        Bytes += Op.Inputs.capacity() * sizeof(MedVar);
      if (Op.IntegerCallSignature)
        Bytes += sizeof(FixedIntegerCallArguments) +
                 Op.IntegerCallSignature->Parameters.capacity() *
                     sizeof(FixedIntegerCallArguments::Parameter);
    }
  }
  return Bytes;
}

/// What \p Reads count against the memo's bound.
size_t readBytes(llvm::ArrayRef<OmittedCalleeMemo::ProbeRead> Reads) {
  size_t Bytes = Reads.size() * sizeof(OmittedCalleeMemo::ProbeRead);
  for (const OmittedCalleeMemo::ProbeRead &Read : Reads)
    Bytes += (Read.Name ? Read.Name->size() : 0) +
             ((Read.FPRegs ? Read.FPRegs->size() : 0) +
              (Read.IntRegs ? Read.IntRegs->size() : 0)) *
                 sizeof(uint64_t) +
             (Read.FPScalarBytes ? Read.FPScalarBytes->size() : 0) *
                 sizeof(std::pair<uint64_t, uint16_t>);
  return Bytes;
}
} // namespace

void OmittedCalleeMemo::keepProbe(Conversion &Holder, Probe Kept) {
  Kept.Bytes =
      sizeof(Probe) + readBytes(Kept.Reads) +
      (Kept.Gives.FPRegs.size() + Kept.Gives.IntegerArgumentRegisters.size()) *
          sizeof(uint64_t) +
      Kept.Gives.FPScalarBytes.size() * sizeof(std::pair<uint64_t, uint16_t>);
  if (Holder.Probes.size() == MaxProbes) {
    Holder.Bytes -= Holder.Probes.back().Bytes;
    Bytes -= Holder.Probes.back().Bytes;
    Holder.Probes.pop_back();
  }
  Holder.Bytes += Kept.Bytes;
  Bytes += Kept.Bytes;
  Holder.Probes.insert(Holder.Probes.begin(), std::move(Kept));
}

OmittedCalleeMemo::Recovery &OmittedCalleeMemo::keepRecovery(Conversion &Holder,
                                                             Recovery Kept) {
  Kept.Seconds.clear();
  Kept.Bytes = sizeof(Recovery) + readBytes(Kept.Reads) +
               Kept.IntegerArgumentRegisters.size() * sizeof(uint64_t);
  if (Holder.Recoveries.size() == MaxProbes) {
    Holder.Bytes -= Holder.Recoveries.back().Bytes;
    Bytes -= Holder.Recoveries.back().Bytes;
    Holder.Recoveries.pop_back();
  }
  Holder.Bytes += Kept.Bytes;
  Bytes += Kept.Bytes;
  return *Holder.Recoveries.insert(Holder.Recoveries.begin(), std::move(Kept));
}

void OmittedCalleeMemo::keepSecondPass(Conversion &Holder, Recovery &Into,
                                       SecondPass Kept) {
  Kept.Bytes = sizeof(SecondPass) + readBytes(Kept.Reads);
  if (Into.Seconds.size() == MaxProbes) {
    Into.Bytes -= Into.Seconds.back().Bytes;
    Holder.Bytes -= Into.Seconds.back().Bytes;
    Bytes -= Into.Seconds.back().Bytes;
    Into.Seconds.pop_back();
  }
  Into.Bytes += Kept.Bytes;
  Holder.Bytes += Kept.Bytes;
  Bytes += Kept.Bytes;
  Into.Seconds.insert(Into.Seconds.begin(), std::move(Kept));
}

OmittedCalleeMemo::Callee *OmittedCalleeMemo::find(va_t Entry) {
  Callee &Found = Callees[Entry];
  Found.LastUsed = ++Clock;
  return &Found;
}

size_t OmittedCalleeMemo::maxBytes() const {
  namespace L = ::neverd::limits::pipeline;
  static const size_t Bound = [] {
    const auto Host = hostPhysicalMemoryBytes();
    const uint64_t Share =
        Host ? *Host / L::kPipelineCallAbiDetailMemoryShare : 0;
    return static_cast<size_t>(std::min<uint64_t>(
        std::clamp<uint64_t>(Share, L::kPipelineCallAbiDetailMaxBytes,
                             L::kPipelineCallAbiDetailMaxBytesCeiling),
        std::numeric_limits<size_t>::max()));
  }();
  return std::min(Bound, Limit);
}

const OmittedCalleeMemo::Conversion &
OmittedCalleeMemo::keep(Callee &Holder, Conversion Converted) {
  if (Converted.Body) {
    Converted.Bytes = bodyBytes(*Converted.Body);
    if (const auto &Summary = Converted.Summary)
      Converted.Bytes +=
          sizeof(CalleeSummary) +
          (Summary->IntegerArgumentRegisters.size() + Summary->FPRegs.size()) *
              sizeof(uint64_t) +
          Summary->FPScalarBytes.size() * sizeof(std::pair<uint64_t, uint16_t>);
    Converted.Bytes +=
        (Converted.CalleesRead.size() + Converted.DirectCallTargets.size() +
         Converted.SourcePrefixCallees.size()) *
        sizeof(va_t);
    if (Converted.SourceStack)
      Converted.Bytes += sizeof(SourceStackScan) +
                         Converted.SourceStack->Calls.size() * sizeof(va_t);
  }
  if (Converted.SourceOriginalBlocks) {
    Converted.Bytes +=
        sizeof(std::vector<LowBlock>) +
        Converted.SourceOriginalBlocks->capacity() * sizeof(LowBlock);
    for (const LowBlock &Block : *Converted.SourceOriginalBlocks)
      Converted.Bytes +=
          Block.Ops.capacity() * sizeof(LowOp) +
          (Block.Succs.capacity() + Block.Preds.capacity()) * sizeof(int) +
          (Block.ExceptionalSuccs.capacity() +
           Block.ExceptionalPreds.capacity()) *
              sizeof(ExceptionalEdge);
  }
  Converted.Bytes += Converted.SourceStackInputs.capacity() *
                     sizeof(std::pair<int64_t, uint16_t>);
  if (Holder.Conversions.size() == MaxConversions) {
    Bytes -= Holder.Conversions.back().Bytes;
    Holder.Conversions.pop_back();
  }
  for (const SummaryRead &Read : Converted.Reads) {
    if (Read.ExitConstants)
      Converted.Bytes +=
          Read.ExitConstants->capacity() * sizeof(GPRExitConstants::value_type);
    if (Read.IntegerArguments)
      Converted.Bytes += Read.IntegerArguments->Parameters.capacity() *
                         sizeof(FixedIntegerCallArguments::Parameter);
  }
  Bytes += Converted.Bytes;
  Holder.Conversions.insert(Holder.Conversions.begin(), std::move(Converted));
  const size_t Max = maxBytes();
  if (Bytes > Max) {
    // A callee's lift stays: it holds no body.
    std::vector<std::pair<uint64_t, va_t>> Order;
    for (const auto &[Entry, Read] : Callees)
      if (&Read != &Holder && !Read.Conversions.empty())
        Order.emplace_back(Read.LastUsed, Entry);
    std::sort(Order.begin(), Order.end());
    for (const auto &[Used, Entry] : Order) {
      if (Bytes <= Max / 4 * 3)
        break;
      Callee &Gone = Callees.at(Entry);
      for (const Conversion &Each : Gone.Conversions)
        Bytes -= Each.Bytes;
      Gone.Conversions.clear();
    }
  }
  return Holder.Conversions.front();
}

void OmittedCalleeMemo::keepPrepared(
    Conversion &Holder,
    std::shared_ptr<const Conversion::PreparedSource> Kept) {
  const size_t Added =
      bodyBytes(Kept->Body) +
      Kept->OverwrittenSpills.size() *
          (sizeof(const MedOp *) + 4 * sizeof(void *)) +
      (Kept->ValueReads ? valueReadsBytes(*Kept->ValueReads) : 0);
  Holder.Bytes += Added;
  Bytes += Added;
  Holder.Prepared = std::move(Kept);
}

void OmittedCalleeMemo::keepGlobal(
    Conversion &Holder, std::shared_ptr<const GlobalSignature> Kept) {
  const auto bytesOf = [](const GlobalSignature &Signature) {
    return sizeof(GlobalSignature) +
           ((Signature.IntRegs ? Signature.IntRegs->size() : 0) +
            Signature.FPRegs.size()) *
               sizeof(uint64_t) +
           Signature.FPScalarBytes.size() *
               (sizeof(std::pair<uint64_t, uint16_t>) + 4 * sizeof(void *));
  };
  if (Holder.Global) {
    // A later solve replaces an earlier one's signature.
    const size_t Gone = bytesOf(*Holder.Global);
    Holder.Bytes -= std::min(Holder.Bytes, Gone);
    Bytes -= std::min(Bytes, Gone);
  }
  const size_t Added = bytesOf(*Kept);
  Holder.Bytes += Added;
  Bytes += Added;
  Holder.Global = std::move(Kept);
}

namespace {

/// What \p MF's own parameters say of the calls to it before recovery.
OmittedCalleeMemo::CalleeSummary summarizeCallee(const MedFunc &MF,
                                                 const BinaryImage &Img);

/// The callees a run reads the signature bodies of for \p F, in order: its
/// direct callees and the routines the function-pointer variables it calls
/// through start at (omittedDirectCalleeSignatures).
std::vector<va_t> calleesToRead(const MedFunc &F, const BinaryImage &Img,
                                const PipelineResult &Result,
                                std::set<va_t> *Borrowers = nullptr) {
  std::vector<va_t> Callees;
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  // A scalar-register summary bounds arity but says nothing about pointed-to
  // bytes. Borrowed private-frame arguments need the same bounded body reader
  // even when that summary already proves that there are no stack arguments.
  std::set<const MedOp *> FrameBorrows;
  if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
      F.CC == CallingConv::Win64 && F.EntryKind == StackEntryKind::Call) {
    std::vector<MedVar> Arguments;
    std::vector<const MedOp *> Calls;
    for (const MedBlock &Block : F.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            !Op.SourceCallHint && Op.CalleeStackArgs == 0 &&
            Op.CalleeVectorArgs <= 0 && !Op.CalleeVectorSlots)
          for (unsigned I = 1; I < Op.NumInputs; ++I) {
            Arguments.push_back(Op.Inputs[I]);
            Calls.push_back(&Op);
          }
    const auto Offsets =
        entryStackOffsets(F, Arguments, Img.Arch, Img.abiFormat(), F.EntryKind);
    for (size_t I = 0; I < Offsets.size(); ++I)
      if (Offsets[I] && isSourcePrivateFrameAccess(F, Img.Arch, Img.abiFormat(),
                                                   *Offsets[I], 1)) {
        FrameBorrows.insert(Calls[I]);
        if (Borrowers && Calls[I]->CalleeRegisterArgs > 0 &&
            !Calls[I]->IsTailCall && !Calls[I]->ExactArguments)
          Borrowers->insert(Calls[I]->Inputs[0].ConstVal);
      }
  }
  // A call through a function-pointer variable passes the arguments of the
  // routine of this image the variable starts at (CallArgumentSources).
  MedDefinitionIndex Definitions(F);
  auto lookupDefinition = [&](const MedVar &V) { return Definitions.find(V); };
  // A call to the stub of an import the loader starts at this image's own
  // routine passes that routine's arguments.
  for (const MedBlock &B : F.Blocks)
    for (const MedOp &Op : B.Ops) {
      // Summary-driven conventions need a body only when the stack bound is
      // missing. A complete read summary already includes zero stack demand;
      // traversing all of its descendants cannot strengthen that contract.
      // A frame borrow has a separate pointer-use proof to establish.
      // Before Go's internal ABI, whether a Go callee takes every argument on
      // the stack is its own recovery's to say (MedFunc::StackArgumentsOnly):
      // a summary counts its stack words after the platform's register
      // positions.
      const bool GoStackCallee =
          Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
          goTakesStackArguments(Img, Op.Inputs[0].ConstVal);
      if (Convention && !Convention->ArgumentsFromCallSetup &&
          Convention->StackArgumentSummary && Op.CalleeStackArgs >= 0 &&
          !FrameBorrows.count(&Op) && !GoStackCallee)
        continue;
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
        Callees.push_back(importOwnRoutine(Img,
                                           &Result.CallArgumentSources.get(),
                                           Op.Inputs[0].ConstVal)
                              .value_or(Op.Inputs[0].ConstVal));
      else if (Op.Opcode == NdOp::INDIR_CALL &&
               !Result.callArgumentSources().empty())
        if (const std::optional<va_t> Slot =
                indirectCallSlot(F, Op, lookupDefinition))
          if (const auto Source = Result.callArgumentSources().find(*Slot);
              Source != Result.callArgumentSources().end() &&
              Source->second != *Slot)
            Callees.push_back(Source->second);
    }
  return Callees;
}

/// Cheap source-query candidates, not an observation proof. Register spills,
/// narrow entry views, forwarded entry registers, assembled partial arguments
/// and positional stack holes may need a body even when native arity is known.
std::vector<va_t> sourcePrefixCallees(const MedFunc &Func,
                                      const BinaryImage &Image) {
  std::vector<va_t> Result;
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      Func.CC != CallingConv::Win64 || Func.Blocks.empty() ||
      Func.SourceTypeHint || Func.SourceParametersBound)
    return Result;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.integerArgumentLayout(Image.abiFormat());
  std::map<uint64_t, uint16_t> Narrow;
  for (const auto &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.NumInputs == 1 && Op.Inputs[0].Kind == MedVar::Reg &&
        Op.Inputs[0].SSAVer == 0 && Op.Inputs[0].Size < TRI.PointerSize &&
        Layout.registerIndex(Op.Inputs[0].RegOff) >= 0)
      Narrow.emplace(Op.Inputs[0].RegOff, Op.Inputs[0].Size);
  }
  using Key = std::tuple<MedVar::VarKind, int, int>;
  const auto KeyOf = [](const MedVar &V) -> Key {
    return {V.Kind, V.Id, V.SSAVer};
  };
  std::set<Key> Assembled;
  std::vector<const MedOp *> Calls;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
          Op.Inputs[1].Kind == MedVar::Reg && Op.Inputs[1].SSAVer == 0 &&
          Layout.registerIndex(Op.Inputs[1].RegOff) >= 0)
        Narrow.try_emplace(Op.Inputs[1].RegOff, 0);
      if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
          Op.Output.Size == TRI.PointerSize &&
          Op.Inputs[1].Size < TRI.PointerSize)
        Assembled.insert(KeyOf(Op.Output));
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
          !Op.SourceCallHint) {
        Calls.push_back(&Op);
        if (Op.CalleeStackArgs > int(Layout.Registers.size()) ||
            forwardsSourceEntryRegister(Op, Layout))
          Result.push_back(Op.Inputs[0].ConstVal);
      }
    }
  if (Narrow.empty() && Assembled.empty())
    return Result;
  for (const auto *Op : Calls)
    for (unsigned K = 1; K < Op->NumInputs; ++K) {
      const auto &Argument = Op->Inputs[K];
      const auto At = Narrow.find(Argument.RegOff);
      if ((Argument.Kind == MedVar::Reg && At != Narrow.end() &&
           At->second < Argument.Size) ||
          Assembled.count(KeyOf(Argument))) {
        Result.push_back(Op->Inputs[0].ConstVal);
        break;
      }
    }
  return Result;
}

/// The target of each direct call of \p F, in order.
std::vector<va_t> directCallTargets(const MedFunc &F) {
  std::vector<va_t> Targets;
  for (const auto &Blk : F.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst())
        Targets.push_back(Op.Inputs[0].ConstVal);
  return Targets;
}

/// A selected caller can reach a local printf through another function.
/// Keep only the forwarding chain already admitted by the callee reader.
/// This selects candidates. The ABI pass checks the actual transfers,
/// import, format and every other use before accepting any optional word.
std::set<size_t>
omittedPrintSupport(const BinaryImage &Image, const PipelineResult &Result,
                    llvm::ArrayRef<std::shared_ptr<const MedFunc>> Bodies) {
  std::set<size_t> Support;
  if ((Image.Arch != Arch::ARM && Image.Arch != Arch::X64) ||
      Image.abiFormat() != BinaryFormat::COFF || Bodies.empty() ||
      !llvm::any_of(Image.Imports, [](const Import &I) {
        return I.Name == "__stdio_common_vfprintf";
      }))
    return Support;

  std::map<va_t, size_t> ByEntry;
  for (const auto &[I, Body] : llvm::enumerate(Bodies))
    if (Body->CompleteLiftCoverage && !Body->AnalysisOnly &&
        !Body->SkippedSSA && !Body->Blocks.empty() &&
        Body->UnsafeIndirectBranchAddresses.empty() &&
        !Result.CallPrototypeArguments.count(Body->Entry) &&
        !Result.CallUserPrototypes.count(Body->Entry) &&
        !Image.functionHasBytePatch(Body->Entry))
      ByEntry.emplace(Body->Entry, I);

  std::set<size_t> Called;
  for (const auto &F : Result.MedFuncs)
    if (!F.CallClobbers.empty())
      for (const auto &Call : F.CallInfos)
        if (!Call.IsIndirect && !Call.SourceCallHint && Call.Args.size() > 1)
          if (const auto It = ByEntry.find(Call.TargetAddr);
              It != ByEntry.end())
            Called.insert(It->second);

  for (size_t I : Called) {
    const auto &Ops = Bodies[I]->Blocks.front().Ops;
    const auto First = llvm::find_if(Ops, [](const MedOp &Op) {
      return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
    });
    if (First == Ops.end() || First->Opcode != NdOp::CALL ||
        !First->NumInputs || !First->Inputs[0].isConst())
      continue;
    if (Image.Arch == Arch::X64) {
      // The Win64 proof reads the wrapper and helper directly from the
      // image. Only the forwarding caller needs recovered register uses.
      const auto Target = First->Inputs[0].ConstVal;
      if (!Result.CallPrototypeArguments.count(Target) &&
          !Result.CallUserPrototypes.count(Target) &&
          med_calling_conv_detail::win64PrintForwarder(Image, Target))
        Support.insert(I);
      continue;
    }
    const auto Wrapper = ByEntry.find(First->Inputs[0].ConstVal);
    if (Wrapper == ByEntry.end())
      continue;
    const auto &W = *Bodies[Wrapper->second];
    if (W.Blocks.size() != 1 || !W.IsVariadic)
      continue;
    const auto Targets = directCallTargets(W);
    if (Targets.empty())
      continue;
    const auto Helper = ByEntry.find(Targets.back());
    if (Helper == ByEntry.end() || Bodies[Helper->second]->Blocks.size() != 1)
      continue;
    Support.insert(I);
    Support.insert(Wrapper->second);
    // The helper can obtain the CRT option word from a local leaf. Its
    // signature bounds that call before the register transfer is checked.
    if (Support.insert(Helper->second).second)
      for (va_t Target : directCallTargets(*Bodies[Helper->second]))
        if (const auto It = ByEntry.find(Target); It != ByEntry.end())
          Support.insert(It->second);
  }
  return Support;
}

/// Releases the spare capacity of \p Med's containers, which grew by
/// doubling while it was built.  Its contents do not change.
void shrinkToFit(MedFunc &Med) {
  for (MedBlock &Block : Med.Blocks) {
    for (MedOp &Op : Block.Ops)
      Op.IntrinsicOutputs.shrink_to_fit();
    for (PhiNode &Phi : Block.Phis)
      Phi.Args.shrink_to_fit();
    Block.Ops.shrink_to_fit();
    Block.Phis.shrink_to_fit();
    Block.Succs.shrink_to_fit();
    Block.Preds.shrink_to_fit();
  }
  Med.Blocks.shrink_to_fit();
}

/// A selected function still calls the image's other native functions. Use
/// the normal parameter detector for their bodies instead of assigning the
/// default register order merely because the user omitted their output.
/// These bounded support bodies never become emitted definitions.
/// Reads callees' signature bodies for a run under \p Result's call
/// summaries: their lifts with the image's function symbols as the known
/// entries, and their conversions, into \p Result's memo where it has room.
class CalleeReader {
public:
  /// What a read-ahead (readAhead) computed of one callee a run reads next:
  /// the block sizes readLift records of its lift and the conversion of that
  /// lift, or what either threw.
  struct Ahead {
    /// The lift ran; BlockOps then holds what readLift would record.
    bool Lifted = false;
    std::optional<std::vector<size_t>> BlockOps;
    std::optional<OmittedCalleeMemo::Conversion> Converted;
    std::exception_ptr Error;
  };

  /// \p Result's memo, where it has one, has adopted \p Img.
  CalleeReader(const BinaryImage &Img, const PipelineResult &Result,
               bool UseKernelServices = false)
      : Img(Img), Result(Result), Memo(Result.CalleeSignatureMemo.get()),
        UseKernelServices(UseKernelServices), ReadScope(Img), StackPops(Img),
        StackPopScope(StackPops), LeafPrefixes(Img),
        LeafPrefixScope(LeafPrefixes) {
    if (!Memo)
      OwnEntries = calleeLiftEntries(Img, Result);
    Entries = Memo ? &Memo->functionEntries() : &OwnEntries;
    Names = Memo ? &Memo->functionNames() : nullptr;
    Builder.setKnownFuncEntries(Entries);
    // The callees' builds prove each x87 call effect from the same callee
    // graphs: build each once.  A 32-bit printf engine in a call cycle with
    // the heap reaches every build here, and its jump tables take seconds.
    // Read-ahead builders share them as well (readAhead).
    X87Graphs = createX87CallGraphCache();
    Builder.setX87CallGraphCache(X87Graphs);
  }
  bool init() { return Dec.init(Img); }
  /// Whether this reader's reads are the memo's: their conversions are kept.
  bool keeps() const { return Memo != nullptr; }
  bool incomingStackCandidate(va_t Target) {
    // The candidate gate should not build a new index before any lift needs
    // it. Reuse the image metadata index across candidates when it exists.
    return mayReadIncomingStackLeaf(Img, Target, Dec, existingCodeOwners());
  }
  /// Whether \p Target is a callee the read takes: a function of this image.
  bool
  reads(va_t Target,
        OmittedCalleeOrigin Origin = OmittedCalleeOrigin::KnownEntry) const {
    // The raw arm64 EFI stub omits private function symbols. Its call
    // graph already supplied a register summary for this entry. Admit
    // the same bounded body read as for a symbol, not an arity inferred
    // from the summary and not a new boundary for ordinary fallthrough.
    const auto *Kernel = Img.AArch64LinuxKernel.get();
    const bool PrivateEFI = Kernel && !Img.isELF() &&
                            Kernel->EFIStubGap.first <= Target &&
                            Target < Kernel->EFIStubGap.second &&
                            Result.CallEntryReadGPRs.contains(Target) &&
                            !Kernel->isReplacementStorage(Target);
    // The Image may also omit a local assembly leaf entirely. A verified
    // direct BL permits reading its body, not publishing an entry or a
    // signature. Its physical ABI is still proved from the complete lift.
    const bool PrivateBL = Origin == OmittedCalleeOrigin::PrivateBL &&
                           Img.Format == BinaryFormat::Raw && Kernel &&
                           !Kernel->isReplacementStorage(Target);
    // Only actual calls enqueue these targets. Like CFGBuilder's explicit
    // transfers, they may enter a symbol initially found after padding.
    // Such guesses still never delimit ordinary fallthrough or become roots
    // merely because they occur in the symbol inventory.
    return entersOwnCode(Target) &&
           (Entries->count(Target) ||
            Img.hasKnownFunctionEntryAt(Target, existingCodeOwners()) ||
            PrivateEFI || PrivateBL ||
            (Kernel && Kernel->hasEmbeddedTextStart(Target)) ||
            Img.hasFunctionSymbolAt(Target, Memo ? &Memo->codeOwners()
                                                 : existingCodeOwners()));
  }
  /// Whether a call of \p Target enters code of this image.  The call itself
  /// makes that a function: a run that loads the functions it shows alone
  /// lists no leaf without an unwind record.
  bool entersOwnCode(va_t Target) const {
    return Img.isFunctionEntryCandidateAt(Target, existingCodeOwners()) &&
           !Img.findImportAt(Target) && !Img.isImportStubAt(Target);
  }
  va_t metadataEnd(va_t Target) {
    lendIndexes();
    return Img.getFunctionMetadataEnd(Target,
                                      Memo ? &Memo->codeOwners() : &*Owners);
  }
  /// Where \p Target's reading is kept: the memo's, or \p Local where the
  /// run keeps none.
  OmittedCalleeMemo::Callee &callee(va_t Target,
                                    OmittedCalleeMemo::Callee &Local) {
    return Memo ? *Memo->find(Target) : Local;
  }
  /// The name \p Target's lift takes, as getFunctionNameAt gives it: from
  /// the memo's index where the read keeps one, which read-ahead workers
  /// share.
  std::string nameOf(va_t Target) const {
    if (!Names)
      return Img.getFunctionNameAt(Target);
    if (const auto Found = Names->find(Target); Found != Names->end())
      return Found->second;
    return (kAutoFuncPrefix + llvm::utohexstr(Target)).str();
  }
  /// Lifts \p Target into \p Low, once.
  const LowFunc &lift(va_t Target, std::optional<LowFunc> &Low) {
    if (!Low) {
      // The lifts look the image's code owners and absolute relocations up
      // in one index each: the memo's, or ones built for the first lift of
      // this read.
      lendIndexes();
      Low.emplace(
          Builder.buildCallSignatureProof(Img, Dec, Target, nameOf(Target)));
    }
    return *Low;
  }
  /// Reads \p Target's lift into \p Read: the operations of its blocks.
  /// \p Computed, a read-ahead of \p Target, supplies the lift it ran.
  void readLift(va_t Target, OmittedCalleeMemo::Callee &Read,
                std::optional<LowFunc> &Low, Ahead *Computed = nullptr) {
    if (Read.Lifted)
      return;
    if (Computed && Computed->Lifted) {
      Read.BlockOps = std::move(Computed->BlockOps);
      Read.Lifted = true;
      return;
    }
    if (Computed && Computed->Error)
      std::rethrow_exception(Computed->Error);
    if (auto Ops = blockOps(lift(Target, Low)))
      Read.BlockOps = std::move(Ops);
    Read.Lifted = true;
  }
  /// The conversion of \p Target's lift the run's summaries hold for,
  /// converting it where none does.  \p Kept says \p Read is the memo's.
  /// \p Computed, a read-ahead of \p Target, supplies the conversion it ran.
  const OmittedCalleeMemo::Conversion &
  conversion(va_t Target, OmittedCalleeMemo::Callee &Read, bool Kept,
             std::optional<LowFunc> &Low, Ahead *Computed = nullptr) {
    // A conversion that read summaries this run states otherwise serves
    // none of its reads: the callee is converted again.
    if (const auto *Held = Read.conversionFor(Result, UseKernelServices))
      return *Held;
    if (Computed && Computed->Converted)
      return keep(Read, Kept, std::move(*Computed->Converted));
    if (Computed && Computed->Error)
      std::rethrow_exception(Computed->Error);
    return keep(Read, Kept, convert(Target, lift(Target, Low), Kept));
  }
  /// A return proof can visit many different bodies. Charge each block
  /// against the shared operation allowance, including on a memo hit.
  std::shared_ptr<const MedFunc> returnBody(va_t Entry, size_t &Operations) {
    OmittedCalleeMemo::Callee Local;
    auto &Read = callee(Entry, Local);
    std::optional<LowFunc> Low;
    readLift(Entry, Read, Low);
    if (!Read.BlockOps)
      return {};
    for (size_t Count : *Read.BlockOps) {
      if (Count > limits::kMaxSSAFunctionOps - Operations)
        return {};
      Operations += Count;
    }
    return conversion(Entry, Read, &Read != &Local, Low).Body;
  }
  /// Lifts and converts, on the pipeline's workers, those of \p Next (the
  /// callees a run reads next, in its order) that the memo holds no answer
  /// for, as readLift and conversion would.  The run still takes each in
  /// turn, so its order, budgets and memo updates are those of reading them
  /// one by one; a callee whose kept conversion goes before its turn is read
  /// then.  Empty where the workers would gain nothing.
  std::vector<Ahead> readAhead(llvm::ArrayRef<va_t> Next, bool Kept) {
    std::vector<Ahead> Computed;
    if (workerThreadCount() < 2)
      return Computed;
    struct Need {
      size_t Position;
      /// The memo holds the lift: the read converts it again.
      bool HeldLift;
      /// The memo holds a conversion the run's summaries hold for.
      bool HeldConversion;
    };
    std::vector<Need> Needs;
    // Heaviest first keeps one large callee from holding the batch's tail:
    // a held lift's operations, else the code its unwind entry covers.
    std::vector<uint64_t> Weight;
    for (size_t Position = 0; Position < Next.size(); ++Position) {
      const OmittedCalleeMemo::Callee *Held = nullptr;
      if (Memo)
        if (const auto Found = Memo->Callees.find(Next[Position]);
            Found != Memo->Callees.end())
          Held = &Found->second;
      const bool HeldConversion =
          Held &&
          llvm::any_of(Held->Conversions,
                       [&](const OmittedCalleeMemo::Conversion &Each) {
                         return Each.readsHold(Result, UseKernelServices);
                       });
      if (Held && Held->Lifted && (!Held->BlockOps || HeldConversion))
        continue;
      Needs.push_back({Position, Held && Held->Lifted, HeldConversion});
      uint64_t Cost = 1;
      if (Held && Held->Lifted)
        Cost += std::accumulate(Held->BlockOps->begin(), Held->BlockOps->end(),
                                uint64_t{0});
      else if (const ExceptionFunction *Unwind =
                   Img.ExceptionMetadata.findFunction(Next[Position]);
               Unwind && Unwind->CodeRange.Begin == Next[Position])
        Cost += Unwind->CodeRange.size();
      Weight.push_back(Cost);
    }
    if (Needs.size() < limits::pipeline::kPipelineCallAbiMinParallelCalleeReads)
      return Computed;
    // What lifts and conversions otherwise build on first use, built before
    // the workers share it.
    lendIndexes();
    (void)runtimeRoutineCalls();
    (void)codePointerTargets();
    (void)linuxCalls();
    Computed.resize(Next.size());
    parallelForEachWeighted(
        Weight,
        [&](auto Claim, size_t N) {
          // As the LowIR workers build: this thread's readers and proof
          // memos, and builders over the same immutable indexes and graphs.
          ReadOnlyBytesScope WorkerReads(Img);
          RegistrationStackPopMemoScope WorkerStackPops(StackPops);
          RegistrationLeafPrefixMemoScope WorkerLeafPrefixes(LeafPrefixes);
          Decoder WorkerDec;
          // A callee no worker computed is read in its turn.
          if (!WorkerDec.init(Img))
            return;
          CFGBuilder WorkerBuilder;
          WorkerBuilder.setKnownFuncEntries(Entries);
          WorkerBuilder.setX87CallGraphCache(X87Graphs);
          lendIndexes(WorkerBuilder);
          for (size_t Index; (Index = Claim()) < N;) {
            const Need &Item = Needs[Index];
            const va_t Target = Next[Item.Position];
            Ahead &Out = Computed[Item.Position];
            try {
              const LowFunc Lifted = WorkerBuilder.buildCallSignatureProof(
                  Img, WorkerDec, Target, nameOf(Target));
              auto Ops = blockOps(Lifted);
              // A held lift has block sizes; a needed one has them here.
              const bool Converts =
                  !Item.HeldConversion && (Item.HeldLift || Ops.has_value());
              if (!Item.HeldLift)
                Out.BlockOps = std::move(Ops);
              Out.Lifted = true;
              if (Converts)
                Out.Converted = convert(Target, Lifted, Kept);
            } catch (...) {
              Out.Error = std::current_exception();
            }
          }
        },
        limits::pipeline::kPipelineCallAbiMinParallelCalleeReads);
    return Computed;
  }

private:
  const ExecutableCodeOwnerIndex *existingCodeOwners() const {
    return Memo ? Memo->existingCodeOwners() : (Owners ? &*Owners : nullptr);
  }

  /// The operations of each block of \p Lifted, where the lift is complete
  /// and has no unsafe indirect branch.
  static std::optional<std::vector<size_t>> blockOps(const LowFunc &Lifted) {
    if (!Lifted.hasCompleteLiftCoverage() ||
        !Lifted.UnsafeIndirectBranchAddresses.empty())
      return std::nullopt;
    std::vector<size_t> Ops;
    for (const auto &Block : Lifted.Blocks)
      Ops.push_back(Block.Ops.size());
    return Ops;
  }
  /// Lends the run's code-owner, relocation-root and no-return indexes to
  /// the reader's builder, building its own where it has no memo, once.
  void lendIndexes() {
    if (OwnersLent)
      return;
    if (!Memo) {
      Owners.emplace(Img);
      RelocationRoots.emplace(Img);
    }
    lendIndexes(Builder);
    OwnersLent = true;
  }
  void lendIndexes(CFGBuilder &Into) {
    // Reuse the image's exact names across supplemental signature reads.
    // A callee's path ends at a call that never returns, as the run's own
    // lifts end it: the code after one is another function. A reader
    // without a retained memo builds one-off no-return indexes; emplace
    // has to keep the first one, or a later worker rebuilds them.
    if (Memo) {
      Memo->noReturnCallees().configureCalleeBuilder(Into);
    } else {
      if (!OwnNoReturnTargets)
        OwnNoReturnTargets.emplace(Img);
      if (!OwnNoReturnCallees)
        OwnNoReturnCallees.emplace(Img, Entries, &*OwnNoReturnTargets,
                                   &*RelocationRoots, &*Owners);
      OwnNoReturnCallees->configureCalleeBuilder(Into);
    }
  }
  /// Keeps \p Converted as \p Read's conversion used last: in the memo where
  /// \p Kept, else in \p Read alone.
  const OmittedCalleeMemo::Conversion &
  keep(OmittedCalleeMemo::Callee &Read, bool Kept,
       OmittedCalleeMemo::Conversion Converted) {
    if (Memo && Kept)
      return Memo->keep(Read, std::move(Converted));
    Read.Conversions.insert(Read.Conversions.begin(), std::move(Converted));
    return Read.Conversions.front();
  }
  /// The conversion of \p Lifted, \p Target's lift, under the run's
  /// summaries, with what a kept body is read for where \p Kept.  It reads
  /// only the image, the run's summaries and the indexes and tables built
  /// before (readAhead), so read-ahead workers run it concurrently.
  OmittedCalleeMemo::Conversion convert(va_t Target, const LowFunc &Lifted,
                                        bool Kept) {
    std::shared_ptr<const MedFunc> Body;
    // The callee's parameters read the entry-read summary of its own entry.
    std::set<va_t> Keys{Target};
    try {
      LowToMedConverter Converter;
      Converter.setBinaryImage(&Img, nullptr, existingCodeOwners());
      Converter.setX86LinuxCalls(linuxCalls());
      // No site or prototype hints are bound here. A source-only arm64
      // kernel probe still needs the same service proof as a selected
      // body: a split HVC selector otherwise invents reads up to X7.
      Converter.setSourceCallHintsEnabled(UseKernelServices);
      Converter.setCallMayWriteGPRs(&Result.CallMayWriteGPRs.get());
      Converter.setCallExitConstants(&Result.CallExitConstants.get());
      Converter.setCallEntryReadGPRs(&Result.CallEntryReadGPRs.get());
      Converter.setCallUnreadGPRs(&Result.CallUnreadGPRs.get());
      Converter.setCallArgumentSources(&Result.CallArgumentSources.get());
      Converter.setCallEntryStackArgs(&omittedCalleeStackArgs(Result));
      Converter.setCallEntryStackSlots(&omittedCalleeStackSlots(Result));
      Converter.setCallEntryArgumentCounts(
          &omittedCalleeArgumentCounts(Result));
      Converter.setCallEntryIntegerArguments(
          &imageIntegerCallArguments(Result));
      Converter.setCallEntryFloatingArguments(
          &omittedCalleeFloatingArguments(Result));
      Converter.setCallEntryVariadicArguments(
          &omittedCalleeVariadicArguments(Result));
      // A variadic callee takes its parameters, and its calls of others pass
      // their arguments, as the whole module's recovery reads them.
      Converter.setCallVariadicFrom(&Result.CallVariadicFrom.get());
      Converter.setHandlerArguments(&Result.HandlerArguments.get());
      Converter.setCallArgumentForwarders(&Result.CallArgumentForwarders.get());
      Converter.setCallSummaryKeysRead(&Keys);
      Converter.setRuntimeRoutineCalls(&runtimeRoutineCalls());
      Converter.setCodePointerTargets(&codePointerTargets());
      Converter.setStackProbeIndex(Result.StackProbeIndex.get());
      MedFunc Med =
          Converter.convertCallSignature(Lifted, Img.Arch, Img.abiFormat());
      size_t MedOperations = 0;
      for (const auto &Block : Med.Blocks)
        MedOperations += Block.Ops.size();
      if (!Med.SkippedSSA && MedOperations <= limits::kMaxSSAFunctionOps) {
        // A signature needs complete SSA, not a structured HighIR body. Keep
        // the ordinary function-work bound while type inference retains its
        // own smaller admission, exactly as for selected definitions.
        if (Med.Blocks.size() <= limits::kMaxStructurableMedBlocks &&
            MedOperations <= static_cast<size_t>(limits::kMaxSSANodes))
          inferMedTypes(Med, Img.Arch);
        // The memo keeps the body: drop the spare capacity its vectors grew
        // by while it was built.
        if (Memo && Kept)
          shrinkToFit(Med);
        Body = std::make_shared<const MedFunc>(std::move(Med));
      }
    } catch (const LowToMedConversionError &) {
      // An unsupported callee's body supplies no signature evidence.
    }
    OmittedCalleeMemo::Conversion Converted{std::move(Body), {}};
    Converted.KernelServiceInputs = UseKernelServices;
    if (Converted.Body) {
      if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
          Lifted.hasCompleteLiftCoverage() &&
          Lifted.UnsafeIndirectBranchAddresses.empty() &&
          !Lifted.Blocks.empty() && Lifted.Blocks.front().StartAddr == Target &&
          Lifted.Blocks.front().Preds.empty()) {
        const auto Layout =
            getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
        if (Converted.Body->Params.size() > Layout.Registers.size() ||
            llvm::any_of(Converted.Body->Params,
                         [&](const MedVar &Parameter) {
                           return Parameter.Size <
                                      getTargetRegInfo(Img.Arch).PointerSize &&
                                  Layout.registerIndex(Parameter.RegOff) >= 0;
                         }) ||
            llvm::any_of(Lifted.Blocks.front().Ops,
                         [&](const LowOp &Op) {
                           return Op.Opcode == NdOp::STORE &&
                                  Op.NumInputs == 2 && Op.Inputs[1].isReg() &&
                                  Layout.registerIndex(Op.Inputs[1].Offset) >=
                                      0;
                         }) ||
            llvm::any_of(Converted.Body->Blocks, [&](const MedBlock &Block) {
              return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
                return forwardsSourceEntryRegister(Op, Layout);
              });
            })) {
          // Keep the original operations and edges under this conversion's
          // existing memory budget. Instruction boundaries are not read by
          // the source input proof and need not be duplicated in the cache.
          auto Blocks = std::make_shared<std::vector<LowBlock>>();
          Blocks->reserve(Lifted.Blocks.size());
          for (const LowBlock &Original : Lifted.Blocks) {
            auto &Block = Blocks->emplace_back();
            Block.Id = Original.Id;
            Block.StartAddr = Original.StartAddr;
            Block.EndAddr = Original.EndAddr;
            Block.Ops = Original.Ops;
            Block.Succs = Original.Succs;
            Block.Preds = Original.Preds;
            Block.ExceptionalSuccs = Original.ExceptionalSuccs;
            Block.ExceptionalPreds = Original.ExceptionalPreds;
          }
          Converted.SourceOriginalBlocks = std::move(Blocks);
        }
      }
      if (auto Hint = inferIncomingStackLeaf(Img, Lifted, *Converted.Body)) {
        MedFunc Bound = *Converted.Body;
        Bound.SourceTypeHint = *Hint;
        inferMedTypes(Bound, Img.Arch);
        if (Bound.SourceParametersBound && Bound.SourceTypeHint)
          for (const auto &Parameter : Hint->Parameters)
            Converted.SourceStackInputs.emplace_back(
                Parameter.Location.EntryStackOffset,
                Parameter.Location.ValueBytes);
      }
    }
    // AArch64's entry reads, published for record proofs, shape no
    // conversion: no convention there binds from them.
    const CallArgumentConvention *Convention =
        callArgumentConvention(Img.Arch, Img.abiFormat());
    Converted.EntryReads =
        Img.ExceptionMetadata.GoModule ||
        (Convention && (Convention->RegisterArgumentsFromCalleeSummary ||
                        Convention->ParametersFromIncomingReads));
    for (const va_t Key : Keys)
      Converted.Reads.push_back(
          OmittedCalleeMemo::readAt(Result, Key, Converted.EntryReads));
    // Every run that reads a kept body reads these of it.
    if (Memo && Kept && Converted.Body) {
      Converted.Summary = summarizeCallee(*Converted.Body, Img);
      Converted.CalleesRead = calleesToRead(*Converted.Body, Img, Result);
      Converted.DirectCallTargets = directCallTargets(*Converted.Body);
      Converted.SourcePrefixCallees = sourcePrefixCallees(*Converted.Body, Img);
      if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF)
        Converted.SourceStack = sourceStackScanOf(*Converted.Body, Img);
    }
    return Converted;
  }

  /// The runtime routines every conversion reads: the memo's, or the
  /// reader's own, read once.
  const std::map<va_t, Intrinsic> &runtimeRoutineCalls() {
    if (Memo)
      return Memo->runtimeRoutineCalls();
    if (!OwnRuntimeRoutineCalls)
      OwnRuntimeRoutineCalls = runtimeRoutineCallsOf(Img, Img.Arch);
    return *OwnRuntimeRoutineCalls;
  }
  /// The code pointer targets every conversion reads, likewise.
  const std::vector<va_t> &codePointerTargets() {
    if (Memo)
      return Memo->codePointerTargets();
    if (!OwnCodePointerTargets)
      OwnCodePointerTargets = codePointerTargetsOf(Img);
    return *OwnCodePointerTargets;
  }
  const std::shared_ptr<const X86LinuxCalls> &linuxCalls() {
    // A null result is final too. No read-ahead worker may build or
    // replace the shared index, even on a non-kernel image.
    if (!LinuxCalls)
      LinuxCalls.emplace(x86LinuxCalls(Img));
    return *LinuxCalls;
  }

  const BinaryImage &Img;
  const PipelineResult &Result;
  OmittedCalleeMemo *Memo;
  const bool UseKernelServices;
  // Every supplemental lift reads this unchanged image. Keep the same
  // immutable fixup inventory and independently charged stack answers across
  // its callees, as the ordinary LowIR worker does across its functions.
  ReadOnlyBytesScope ReadScope;
  RegistrationStackPopMemo StackPops;
  RegistrationStackPopMemoScope StackPopScope;
  RegistrationLeafPrefixMemo LeafPrefixes;
  RegistrationLeafPrefixMemoScope LeafPrefixScope;
  std::set<va_t> OwnEntries;
  const std::set<va_t> *Entries = nullptr;
  /// The memo's function names (OmittedCalleeMemo::functionNames), or null.
  const std::map<va_t, std::string> *Names = nullptr;
  Decoder Dec;
  std::optional<ExecutableCodeOwnerIndex> Owners;
  std::optional<detail::AbsoluteRelocationRootIndex> RelocationRoots;
  std::optional<libc::NoReturnTargetIndex> OwnNoReturnTargets;
  std::optional<InternalNoReturnIndex> OwnNoReturnCallees;
  bool OwnersLent = false;
  std::optional<std::shared_ptr<const X86LinuxCalls>> LinuxCalls;
  std::optional<std::map<va_t, Intrinsic>> OwnRuntimeRoutineCalls;
  std::optional<std::vector<va_t>> OwnCodePointerTargets;
  std::shared_ptr<X87CallGraphCache> X87Graphs;
  CFGBuilder Builder;
};

bool hasRegparmPrefix(const MedFunc &F, llvm::ArrayRef<uint64_t> Order,
                      size_t Words) {
  if (F.SkippedSSA || F.IsVariadic || F.StackArgumentsOnly ||
      F.SourceParametersBound || F.ExactRegisterParameters ||
      F.Params.size() < Words || Words > Order.size() ||
      !llvm::equal(F.IntegerArgumentRegisters, Order))
    return false;
  for (size_t I = 0; I < Words; ++I)
    if (F.Params[I].RegOff != Order[I])
      return false;
  return true;
}

struct ForwardedConsumer {
  va_t Target;
  size_t RequiredWords;
  size_t SetupWords = 0;
};

/// An omitted regparm callee may forward words it never reads locally.
/// Its initial register prefix (possibly empty) then gives only a lower
/// bound. Request the first consumer's body, not an extra argument: normal
/// call recovery must still prove both register demand and reaching value.
std::optional<ForwardedConsumer>
regparmForwardingTarget(const MedFunc &F, llvm::ArrayRef<uint64_t> Order) {
  if (F.Params.size() >= Order.size() ||
      !hasRegparmPrefix(F, Order, F.Params.size()))
    return std::nullopt;
  const uint64_t Next = Order[F.Params.size()];
  size_t Words = F.Params.size() + 1;
  for (const MedBlock &B : F.Blocks)
    for (const MedOp &Op : B.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (Op.PreservesCallerSaved)
          continue;
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
          return ForwardedConsumer{Op.Inputs[0].ConstVal, Words};
        return std::nullopt;
      }
      if (Op.Output.Kind != MedVar::Reg || !Op.Output.Size ||
          med_calling_conv_detail::isEntryLiveInCopy(Op, Op.Output.RegOff))
        continue;
      if (Op.Output.RegOff == Next)
        return std::nullopt;
      // A wrapper can forward EAX while moving EDX to ECX. Accepting a
      // two-word consumer there would discard the moved argument, even
      // for other callers of the same target.
      for (size_t I = Words; I < Order.size(); ++I)
        if (Op.Output.RegOff == Order[I])
          Words = I + 1;
    }
  return std::nullopt;
}

bool hasKernelIntegerPrefix(const MedFunc &F, llvm::ArrayRef<uint64_t> Order) {
  if (!F.CompleteLiftCoverage || F.SkippedSSA || F.AnalysisOnly ||
      F.IsVariadic || F.StackArgumentsOnly || F.SourceParametersBound ||
      F.SourceTypeHint || F.ExactRegisterParameters ||
      !F.IntegerArgumentRegisters.empty() || F.Params.size() > Order.size())
    return false;
  for (size_t I = 0; I < F.Params.size(); ++I)
    if (F.Params[I].RegOff != Order[I])
      return false;
  return true;
}

bool hasPaddedParameter(const MedFunc &F) {
  return llvm::any_of(F.Params, [](const MedVar &P) { return P.Id < 0; });
}

/// A one-branch veneer (including a Linux CFI jump slot) forwards the
/// entire register bank. The return of a void target may still account
/// for an entry X0 copy. No setup, selector or other transfer is allowed.
std::optional<va_t> kernelVeneerTarget(const MedFunc &F,
                                       llvm::ArrayRef<uint64_t> Order) {
  if (F.Blocks.size() != 1 || !hasKernelIntegerPrefix(F, Order))
    return std::nullopt;
  const auto &B = F.Blocks.front();
  if (!B.Succs.empty() || !B.ExceptionalSuccs.empty() || !B.Phis.empty() ||
      B.Ops.size() < 2 || B.Ops.back().Opcode != NdOp::RETURN)
    return std::nullopt;
  const MedOp &Call = B.Ops[B.Ops.size() - 2];
  if (Call.Opcode != NdOp::CALL || !Call.IsTailCall || Call.SourceCallHint ||
      Call.PreservesCallerSaved || Call.NumInputs != 1 ||
      !Call.Inputs[0].isConst())
    return std::nullopt;
  auto Prefix = llvm::ArrayRef<MedOp>(B.Ops).drop_back(2);
  if (!Prefix.empty() && Prefix.back().Opcode == NdOp::NOP)
    Prefix = Prefix.drop_back();
  for (const auto &Op : Prefix)
    if (Op.Output.Kind != MedVar::Reg ||
        !med_calling_conv_detail::isEntryLiveInCopy(Op, Op.Output.RegOff))
      return std::nullopt;
  return Call.Inputs[0].ConstVal;
}

/// A linear wrapper can forward an unread suffix, and a branch can
/// inspect one flag without reading registers on either side. Ask for
/// the single consumer only if the wrapper could not have supplied the
/// missing word. This requests evidence, not an argument.
std::optional<ForwardedConsumer>
kernelForwardingTarget(const MedFunc &F, llvm::ArrayRef<uint64_t> Order) {
  const bool Linear = F.Blocks.size() == 1 && F.Blocks.front().Succs.empty();
  if (F.Params.size() >= Order.size() || (!Linear && !hasPaddedParameter(F)) ||
      !hasKernelIntegerPrefix(F, Order))
    return std::nullopt;
  std::optional<ForwardedConsumer> Consumer;
  const auto Missing = Order.drop_front(F.Params.size());
  size_t SetupWords = 0;
  for (const auto &B : F.Blocks) {
    if (!B.ExceptionalSuccs.empty())
      return std::nullopt;
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INDIR_BR)
        return std::nullopt;
      if (Op.Opcode == NdOp::CALL) {
        if (Consumer || Op.SourceCallHint || Op.PreservesCallerSaved ||
            Op.NumInputs != 1 || !Op.Inputs[0].isConst())
          return std::nullopt;
        Consumer = ForwardedConsumer{Op.Inputs[0].ConstVal, F.Params.size() + 1,
                                     SetupWords};
        continue;
      }
      if ((Linear && Consumer) || Op.Output.Kind != MedVar::Reg ||
          !Op.Output.Size ||
          med_calling_conv_detail::isEntryLiveInCopy(Op, Op.Output.RegOff))
        continue;
      const auto Written = llvm::find(Missing, Op.Output.RegOff);
      if (Written == Missing.end())
        continue;
      if (!Linear || Written == Missing.begin())
        return std::nullopt;
      // A linear wrapper can set X1 while passing through X0. Require the
      // consumer to read all the way through the explicit setup too.
      SetupWords = std::max(SetupWords,
                            static_cast<size_t>(Written - Order.begin()) + 1);
    }
  }
  return Consumer;
}

// A Thumb caller can form &out in r3, copy that address to r1 and
// then set r0. Filling the gap up to r3 would invent a use of r2 as
// well. Ask the callee rather than discarding either register here.
static bool copiedFrameArgument(llvm::ArrayRef<MedOp> Before,
                                const IntegerArgumentLayout &Layout) {
  if (Before.size() < 5)
    return false;
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  auto Word = [&](const MedVar &V, unsigned Index) {
    return V.Kind == MedVar::Reg && V.Size == TRI.integerRegisterWordBytes() &&
           V.RegOff == Layout.Registers[Index];
  };
  auto FrameAddress = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].Kind == MedVar::Reg &&
           TRI.isStackPointer(Op.Inputs[0].RegOff) && Op.Inputs[1].isConst();
  };
  const auto Setup = Before.take_back(5);
  const auto &Address = Setup[0], &Move = Setup[1], &Slot = Setup[2],
             &Load = Setup[3], &First = Setup[4];
  // The reload computes the slot address, reads it and assigns r0
  // at one instruction. Never look past another use of the scratch.
  return First.Opcode == NdOp::COPY && Word(First.Output, 0) &&
         Load.Opcode == NdOp::LOAD && Load.Addr == First.Addr &&
         Slot.Addr == First.Addr && Load.Output.Kind == MedVar::Temp &&
         Slot.Output.Kind == MedVar::Temp && Load.Output == First.Inputs[0] &&
         Load.Output.Size == TRI.integerRegisterWordBytes() &&
         FrameAddress(Slot) && Load.Inputs[0] == Slot.Output &&
         Move.Opcode == NdOp::COPY && Word(Move.Output, 1) &&
         FrameAddress(Address) && Word(Address.Output, 3) &&
         Move.Inputs[0] == Address.Output &&
         Slot.Inputs[0] == Address.Inputs[0];
}

// A join can carry the last trip's result in r0, or the loop's state in
// another argument register. This only selects calls for a callee read;
// no join by itself says anything about arity. Preserve an explicitly
// prepared first argument as a lower bound for the extra query.
static llvm::DenseMap<const MedOp *, unsigned>
thumbArgumentQueries(const MedFunc &F, const IntegerArgumentLayout &Layout) {
  const auto ResultReg = Layout.Registers.front();
  llvm::DenseMap<const MedOp *, unsigned> Calls;
  // An input to the join can be the *clobber* of a previous iteration's
  // call. A loop test may separate that join from the setup of r0. Only
  // follow the second argument, the first slot this query can disprove.
  llvm::DenseSet<MedValueKey, MedValueKeyInfo> Clobbers;
  for (const auto &C : F.CallClobbers)
    if (C.Value.Kind == MedVar::Reg && !C.PreservedPrefixSize &&
        Layout.registerIndex(C.Value.RegOff) == 1)
      Clobbers.insert(medValueKey(C.Value));
  auto SetsFirst = [&](const MedBlock &B) {
    return B.Ops.size() >= 2 && B.Ops[0].Opcode == NdOp::COPY &&
           B.Ops[0].Output.Kind == MedVar::Reg &&
           B.Ops[0].Output.RegOff == ResultReg &&
           B.Ops[0].Inputs[0].isConst() && B.Ops[1].Opcode == NdOp::CALL;
  };
  // With a proved r1 clobber, also recognize a single register
  // transfer or literal-pool load into r0. The latter lifts to a
  // load and a copy at the same instruction. Do not skip other work.
  auto PreparesFirst = [&](const MedBlock &B, const MedOp &Call) {
    const size_t I = &Call - B.Ops.data();
    if (I != 1 && I != 2)
      return false;
    const auto &Set = B.Ops[I - 1];
    if (Set.Opcode != NdOp::COPY || Set.Output.Kind != MedVar::Reg ||
        Set.Output.RegOff != ResultReg || Set.Output.Size != Layout.SlotBytes)
      return false;
    const auto &Word = Set.Inputs[0];
    if (I == 1)
      return Word.isConst() ||
             (Word.Kind == MedVar::Reg && Word.RegOff != ResultReg);
    const auto &Load = B.Ops.front();
    return Load.Opcode == NdOp::LOAD && Load.Addr == Set.Addr &&
           Load.Inputs[0].isConst() && Load.Output == Word &&
           Load.Output.Size == Layout.SlotBytes;
  };
  // Two literal arguments do not consume arbitrary values left in r2,
  // r3 or the caller's private frame. A literal pool access keeps its
  // load. The setup only requests the same exact leaf check as a copy.
  auto LiteralPair = [&](llvm::ArrayRef<MedOp> Before) {
    if (Before.size() < 2)
      return false;
    auto Word = [&](const MedOp &Op, size_t I) {
      return Op.Opcode == NdOp::COPY && Op.Output.Kind == MedVar::Reg &&
             Op.Output.RegOff == Layout.Registers[I] &&
             Op.Output.Size == Layout.SlotBytes;
    };
    const auto &Set = Before.back();
    if (!Word(Set, 0))
      return false;
    Before = Before.drop_back();
    if (!Set.Inputs[0].isConst()) {
      const auto &Load = Before.back();
      if (Before.size() < 2 || Load.Opcode != NdOp::LOAD ||
          Load.Addr != Set.Addr || !Load.Inputs[0].isConst() ||
          Load.Output.Kind != MedVar::Temp || Load.Output != Set.Inputs[0] ||
          Load.Output.Size != Layout.SlotBytes)
        return false;
      Before = Before.drop_back();
    }
    return Word(Before.back(), 1) && Before.back().Inputs[0].isConst();
  };
  llvm::SmallVector<int, 8> Pending, Clobbered;
  for (const auto &B : F.Blocks) {
    // A store in this setup may be a private save or an outgoing
    // stack word. Literal arguments alone are common; do not probe
    // every Thumb call in the image.
    bool Stored = false;
    for (const auto &[I, Op] : llvm::enumerate(B.Ops)) {
      if (Op.Opcode == NdOp::STORE)
        Stored = true;
      else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        const auto Before = llvm::ArrayRef(B.Ops).take_front(I);
        if (Op.Opcode == NdOp::CALL && ((Stored && LiteralPair(Before)) ||
                                        copiedFrameArgument(Before, Layout)))
          Calls.try_emplace(&Op, 2);
        Stored = false;
      }
    }
    if (B.Phis.empty())
      continue;
    // A join followed immediately by "set r0 to a literal; bl" can
    // leave a secondary argument register holding either predecessor's
    // scratch data. Only an actual clobber warrants looking further.
    for (const auto &Phi : B.Phis) {
      if (Phi.ExceptionalEntry || Phi.Args.size() < 2 ||
          Phi.Output.Kind != MedVar::Reg)
        continue;
      if (Phi.Output.RegOff == ResultReg)
        Pending.push_back(B.Id);
      else if (SetsFirst(B) && Layout.registerIndex(Phi.Output.RegOff) > 0)
        Calls.try_emplace(&B.Ops[1], 1);
      else if (!Clobbers.empty() &&
               Layout.registerIndex(Phi.Output.RegOff) == 1 &&
               llvm::any_of(Phi.Args, [&](const auto &Arg) {
                 return Clobbers.count(medValueKey(Arg.second));
               }))
        Clobbered.push_back(B.Id);
    }
  }
  auto Trace = [&](llvm::SmallVectorImpl<int> &Work, unsigned Slot) {
    if (Work.empty())
      return;
    llvm::DenseMap<int, const MedBlock *> Unseen;
    for (const auto &B : F.Blocks)
      Unseen.try_emplace(B.Id, &B);
    while (!Work.empty()) {
      auto It = Unseen.find(Work.pop_back_val());
      if (It == Unseen.end())
        continue;
      const MedBlock &B = *It->second;
      Unseen.erase(It);
      auto First = llvm::find_if(B.Ops, [&](const MedOp &Op) {
        return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
               (Op.Output.Kind == MedVar::Reg &&
                Op.Output.RegOff == Layout.Registers[Slot]);
      });
      if (First == B.Ops.end())
        llvm::append_range(Work, B.Succs);
      else if (First->Opcode == NdOp::CALL &&
               (!Slot || PreparesFirst(B, *First)))
        Calls.try_emplace(&*First, Slot);
    }
  };
  Trace(Clobbered, 1);
  Trace(Pending, 0);
  return Calls;
}

std::vector<std::shared_ptr<const MedFunc>> omittedDirectCalleeSignatures(
    const BinaryImage &Img, const PipelineResult &Result,
    bool SourceDeclarations, bool SourceParameterReads,
    OmittedCalleeBodies &Omitted) {
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  if (!needsCallSignatureRecovery(Convention) || Img.IsRelocatable)
    return {};
  std::set<va_t> Present, Queued;
  std::deque<va_t> Pending;
  // Each callee is read as an earlier run of the image read it, where the
  // run shares what those read.
  if (OmittedCalleeMemo *Memo = Result.CalleeSignatureMemo.get())
    Memo->adopt(Img, Result);
  const bool Kernel = SourceParameterReads && Img.Arch == Arch::AArch64 &&
                      Img.AArch64LinuxKernel;
  CalleeReader Reader(Img, Result, Kernel);
  for (const MedFunc &F : Result.MedFuncs)
    Present.insert(F.Entry);
  auto enqueue = [&](va_t Target) {
    if (!Present.count(Target) && Reader.reads(Target) &&
        Queued.insert(Target).second)
      Pending.push_back(Target);
  };
  auto enqueueCallees = [&](llvm::ArrayRef<va_t> Callees) {
    for (const va_t Callee : Callees)
      enqueue(Callee);
  };
  std::set<va_t> BorrowOnly;
  for (const MedFunc &F : Result.MedFuncs)
    enqueueCallees(calleesToRead(F, Img, Result,
                                 SourceParameterReads ? &BorrowOnly : nullptr));
  // A maximum stack index proves no individual hole. Only selected calls
  // need the extra body read, not all of a summarized callee's descendants.
  // A COFF leaf need not have a runtime-function record. An export alone
  // could be data, but an actual direct call to that exact exported code
  // entry also supplies an edge for this bounded source-only read. Do not
  // add exports as CFG boundaries or as authenticated function entries.
  if (SourceParameterReads &&
      (Convention->StackArgumentSummary ||
       (Img.Format == BinaryFormat::COFF && !Img.Exports.empty()))) {
    const auto Layout =
        getTargetRegInfo(Img.Arch).sourceIntegerArgumentLayout(Img.abiFormat());
    std::set<va_t> ExportCandidates;
    for (const MedFunc &F : Result.MedFuncs)
      for (const MedBlock &Block : F.Blocks)
        for (const MedOp &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
              !Op.Inputs[0].isConst() || Op.SourceCallHint ||
              Op.ExactArguments || Op.CalleeVariadicFrom >= 0 ||
              Op.CalleeVectorArgs > 0)
            continue;
          if (Op.CalleeStackArgs >= 0 &&
              Op.CalleeStackArgs <=
                  static_cast<int>(Layout.Registers.size()) + 1)
            continue;
          const va_t Target = Op.Inputs[0].ConstVal;
          if (Present.count(Target) || Queued.count(Target) ||
              Result.CallPrototypeArguments.count(Target) ||
              Result.CallUserPrototypes.count(Target))
            continue;
          if (Op.CalleeStackArgs >= 0)
            enqueue(Target);
          if (Img.Format == BinaryFormat::COFF && !Img.Exports.empty() &&
              !Op.IsTailCall && !Queued.count(Target))
            ExportCandidates.insert(Target);
        }
    if (!ExportCandidates.empty())
      for (const Export &E : Img.Exports)
        if (ExportCandidates.contains(E.Addr) &&
            Img.isFunctionEntryCandidateAt(E.Addr) &&
            Img.getSectionFor(E.Addr) && Img.isCodeAddress(E.Addr) &&
            !Img.findImportAt(E.Addr) && !Img.isImportStubAt(E.Addr) &&
            Queued.insert(E.Addr).second)
          Pending.push_back(E.Addr);
  }
  // A kept body's are read where it was kept.
  const auto enqueueSourcePrefixes =
      [&](const OmittedCalleeMemo::Conversion &Conversion) {
        if (!SourceParameterReads)
          return;
        std::vector<va_t> Own;
        if (!Conversion.Summary)
          Own = sourcePrefixCallees(*Conversion.Body, Img);
        for (va_t Target :
             Conversion.Summary ? Conversion.SourcePrefixCallees : Own)
          if (!Result.CallPrototypeArguments.count(Target) &&
              !Result.CallUserPrototypes.count(Target))
            enqueue(Target);
      };
  if (SourceParameterReads) {
    std::vector<uint64_t> Weights;
    for (const auto &Func : Result.MedFuncs) {
      uint64_t Weight = 1;
      for (const auto &Block : Func.Blocks)
        Weight += Block.Ops.size();
      Weights.push_back(Weight);
    }
    std::vector<std::vector<va_t>> Prefixes(Result.MedFuncs.size());
    parallelForEachWeighted(Weights, [&](auto Claim, size_t N) {
      for (size_t I; (I = Claim()) < N;)
        Prefixes[I] = sourcePrefixCallees(Result.MedFuncs[I], Img);
    });
    for (const auto &Targets : Prefixes)
      for (va_t Target : Targets)
        if (!Result.CallPrototypeArguments.count(Target) &&
            !Result.CallUserPrototypes.count(Target))
          enqueue(Target);
  }
  // A stripped M-profile image can have neither a symbol nor an unwind
  // record at the destination of BL. The original direct call and its
  // executable Thumb target suffice for a bounded argument read, not for
  // adding a new function to the image or following an indirect call.
  llvm::DenseMap<va_t, unsigned> ThumbArgumentReads;
  if (SourceParameterReads && Img.Arch == Arch::ARM &&
      Img.ARMMicrocontrollerProfile) {
    const size_t Width = getDirectBranchLength(Arch::ARM);
    const auto Layout =
        getTargetRegInfo(Img.Arch).sourceIntegerArgumentLayout(Img.abiFormat());
    for (const auto &F : Result.MedFuncs) {
      if (Img.functionHasBytePatch(F.Entry))
        continue;
      auto Queries = thumbArgumentQueries(F, Layout);
      if (Queries.empty())
        continue;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
              !Op.Inputs[0].isConst() || Op.SourceCallHint || Op.IsTailCall ||
              Op.ExactArguments)
            continue;
          const auto Request = Queries.find(&Op);
          if (Request == Queries.end())
            continue;
          const auto Target = Op.Inputs[0].ConstVal;
          if (auto Prior = ThumbArgumentReads.find(Target);
              Prior != ThumbArgumentReads.end()) {
            Prior->second = std::max(Prior->second, Request->second);
            continue;
          }
          if (Present.count(Target) || Queued.count(Target) ||
              Result.CallPrototypeArguments.count(Target) ||
              Result.CallUserPrototypes.count(Target) ||
              !Reader.entersOwnCode(Target) ||
              Img.functionHasBytePatch(Target) ||
              Img.instructionModeAt(Op.Addr) != InstructionMode::Thumb ||
              Img.instructionModeAt(Target) != InstructionMode::Thumb ||
              !Img.hasExecutableCodeOwnerRange(Op.Addr, Width))
            continue;
          const auto *Code = Img.readVA(Op.Addr, Width);
          if (!Code)
            continue;
          const auto Branch =
              decodeDirectBranch(Arch::ARM, InstructionMode::Thumb, Code, Width,
                                 Op.Addr, {.Calls = true});
          if (Branch && Branch->TargetIsThumb && Branch->target() == Target &&
              Queued.insert(Target).second) {
            Pending.push_back(Target);
            ThumbArgumentReads.try_emplace(Target, Request->second);
          }
        }
    }
  }
  // For a caller-only EH4 startup selection, the image's inventory may
  // lack the local functions behind the startup calls. An original E8
  // and its executable target prove these direct entries independently.
  if (SourceParameterReads && Img.Arch == Arch::X86 &&
      Img.Format == BinaryFormat::COFF) {
    for (const auto &F : Result.MedFuncs) {
      const auto Plan = windowsStartup(Img, F);
      if (Plan.Inputs.empty())
        continue;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Opcode != NdOp::CALL || Op.SourceCallHint || !Op.NumInputs ||
              !Op.Inputs[0].isConst())
            continue;
          const auto Target = Op.Inputs[0].ConstVal;
          if (Present.count(Target) || Queued.count(Target) ||
              Result.CallPrototypeArguments.count(Target) ||
              Result.CallUserPrototypes.count(Target))
            continue;
          if (Plan.readsCallee(Img, Op.Addr, Target) &&
              Queued.insert(Target).second)
            Pending.push_back(Target);
        }
    }
  }
  // A complete entry-read summary proves argument count, not pointer types.
  // Source LLVM also needs the typed declarations of these direct callees.
  // Share the existing read budget and memo; descendants still follow only
  // the signature demands above, never this extra source-type demand.
  const bool ReadDeclarations =
      SourceDeclarations &&
      (Img.Arch == Arch::X64 || Img.Arch == Arch::AArch64);
  if (ReadDeclarations || Kernel)
    for (const MedFunc &F : Result.MedFuncs)
      for (const MedBlock &Block : F.Blocks)
        for (const MedOp &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
              !Op.Inputs[0].isConst() || Op.SourceCallHint)
            continue;
          const va_t Target = Op.Inputs[0].ConstVal;
          if (Present.count(Target) || Queued.count(Target) ||
              Result.CallPrototypeArguments.count(Target) ||
              Result.CallUserPrototypes.count(Target))
            continue;
          // scalarCalleeDeclaration cannot publish an exception-bearing
          // body. Do not lift one solely to rediscover that fact.
          if (ReadDeclarations && !Img.ExceptionMetadata.findFunction(Target))
            enqueue(Target);
          // A caller-only kernel selection can omit an assembly leaf
          // entirely. A direct BL admits a bounded read, not a prototype:
          // only the complete body can prove forwarded register inputs.
          if (Kernel && !Queued.count(Target) && !Op.IsTailCall &&
              !Op.ExactArguments && Reader.entersOwnCode(Target) &&
              pipeline_detail::canProbeKernelCall(Img, Op.Addr, Target)) {
            Queued.insert(Target);
            Pending.push_back(Target);
          }
        }
  // A call can pass a frame address and use a floating result. Queue
  // every signature demand before deciding which reads are borrow-only.
  for (const auto &[Target, Bytes] : Omitted.FloatResults)
    if (!Present.count(Target) && Reader.entersOwnCode(Target) &&
        Queued.insert(Target).second)
      Pending.push_back(Target);
  // A Win64 leaf need not have a symbol or unwind entry. For a bound
  // direct call that hands on a private address, the native reader may
  // already have lifted that target. Reuse the bounded reader to check
  // what it does with the address, without adding a signature demand or
  // following any of the leaf's own calls.
  std::erase_if(BorrowOnly, [&](va_t Target) {
    return Present.count(Target) || Queued.count(Target) ||
           Result.CallPrototypeArguments.count(Target) ||
           Result.CallUserPrototypes.count(Target) ||
           !Result.CallEntryReadGPRs.get().count(Target) ||
           !Result.CallBodyMayWriteGPRs.get().count(Target) ||
           !Reader.entersOwnCode(Target);
  });
  for (va_t Target : BorrowOnly) {
    Queued.insert(Target);
    Pending.push_back(Target);
  }
  std::vector<std::shared_ptr<const MedFunc>> Signatures;
  if (Pending.empty())
    return Signatures;
  if (!Reader.init())
    return Signatures;
  size_t Inspected = 0;
  size_t Operations = 0;
  const size_t DirectReads = Pending.size();
  // Visit the selected functions' direct callees before their descendants.
  // A deep lower-address chain must not consume the bounded support budget
  // before another direct callee can supply its signature.  The callees next
  // in line are lifted and converted together first (readAhead); the loop
  // still takes each in queue order. Every direct target belongs to this
  // selection; the support budget bounds only transitive expansion. A large
  // caller must not lose its later callees' argument bounds.
  size_t DirectBodies = DirectReads;
  llvm::DenseSet<va_t> VeneerTargets;
  size_t DirectSignatures = 0;
  struct PrefixDemand {
    size_t Words = 0;
    size_t Setup = 0;
  };
  llvm::DenseMap<va_t, PrefixDemand> RequiredPrefix;
  const auto KernelOrder =
      Kernel ? getTargetRegInfo(Img.Arch).integerParamRegs(Img.abiFormat())
             : llvm::ArrayRef<uint64_t>();
  while (!Pending.empty()) {
    if (Inspected == DirectReads && !VeneerTargets.empty()) {
      // Admit only queued targets of the selected callers' direct veneers.
      // The body pays the aggregate operation budget, but its place in the
      // direct set must not depend on unrelated calls in the batch. Keep
      // queue order within each group and never promote a second hop.
      const auto End =
          std::stable_partition(Pending.begin(), Pending.end(), [&](va_t T) {
            return VeneerTargets.contains(T);
          });
      DirectBodies += static_cast<size_t>(End - Pending.begin());
    }
    const size_t MaxReads =
        DirectBodies +
        limits::pipeline::kPipelineCallAbiMaxTransitiveCalleeReads;
    // Preserve the ordinary breadth-first selection. At its boundary keep
    // only queued dependencies of direct forwarding callees (at most one per
    // body). They still pay the aggregate operation budget and never expand.
    if (Inspected == MaxReads) {
      if (!Convention || (!Kernel && !Convention->RegparmOnlyForInternalCalls))
        break;
      for (size_t I = 0; I < DirectSignatures; ++I) {
        const MedFunc &F = *Signatures[I];
        auto T = Kernel ? kernelForwardingTarget(F, KernelOrder)
                        : regparmForwardingTarget(
                              F, Convention->AlternateRegisterOrder);
        if (T) {
          auto &Demand = RequiredPrefix[T->Target];
          // If one kernel wrapper forwards X0 and another adjusts X0
          // before the same call, demanding X1 would lose the first
          // wrapper's evidence. Explicit higher setup is a lower bound
          // across all users, as is the existing regparm requirement.
          Demand.Words = Kernel && Demand.Words
                             ? std::min(Demand.Words, T->RequiredWords)
                             : std::max(Demand.Words, T->RequiredWords);
          Demand.Setup = std::max(Demand.Setup, T->SetupWords);
        }
      }
      std::erase_if(Pending,
                    [&](va_t T) { return !RequiredPrefix.contains(T); });
      if (Pending.empty())
        break;
    }
    size_t Wave = std::min(Pending.size(),
                           limits::pipeline::kPipelineCallAbiCalleeReadAhead);
    if (Kernel && Inspected < DirectReads)
      Wave = std::min(Wave, DirectReads - Inspected);
    else if (Inspected < MaxReads)
      Wave = std::min(Wave, MaxReads - Inspected);
    const std::vector<va_t> Next(
        Pending.begin(), Pending.begin() + static_cast<std::ptrdiff_t>(Wave));
    std::vector<CalleeReader::Ahead> Computed =
        Reader.readAhead(Next, Reader.keeps());
    for (size_t Position = 0; Position < Wave; ++Position) {
      ++Inspected;
      const va_t Target = Pending.front();
      Pending.pop_front();
      CalleeReader::Ahead *Ahead =
          Computed.empty() ? nullptr : &Computed[Position];
      Present.insert(Target);
      OmittedCalleeMemo::Callee Local;
      OmittedCalleeMemo::Callee &Read = Reader.callee(Target, Local);
      std::optional<LowFunc> Low;
      Reader.readLift(Target, Read, Low, Ahead);
      if (!Read.BlockOps)
        continue;
      if (Inspected > DirectReads)
        for (const size_t BlockOps : *Read.BlockOps) {
          if (BlockOps > limits::kMaxSSAFunctionOps - Operations)
            return Signatures;
          Operations += BlockOps;
        }
      const OmittedCalleeMemo::Conversion &Conversion =
          Reader.conversion(Target, Read, &Read != &Local, Low, Ahead);
      if (!Conversion.Body)
        continue;
      if (BorrowOnly.count(Target)) {
        if (!Conversion.Body->AnalysisOnly &&
            !Conversion.Body->takesVectorArgumentRegisters())
          Omitted.FrameBorrowers.push_back(Conversion.Body);
        continue;
      }
      // A join queries zero or one argument. A prepared pair queries
      // exactly two contiguous words. In the latter case decline any
      // callee which could itself forward an unobserved register.
      if (auto Request = ThumbArgumentReads.find(Target);
          Request != ThumbArgumentReads.end()) {
        const auto &Callee = *Conversion.Body;
        const auto Required = Request->second;
        const auto &TRI = getTargetRegInfo(Img.Arch);
        const auto Layout = TRI.sourceIntegerArgumentLayout(Img.abiFormat());
        if (Callee.IsVariadic || Callee.SkippedSSA ||
            Callee.Params.size() < Required ||
            Callee.Params.size() > std::max(1u, Required) ||
            (!Callee.Params.empty() &&
             Callee.Params.front().RegOff != Layout.Registers.front()))
          continue;
        if (Required == 2 &&
            (Callee.Params[1].RegOff != Layout.Registers[1] ||
             // A narrow read still occupies one AAPCS register slot.
             // Bound the count, not the width of the caller's value.
             llvm::any_of(Callee.Params,
                          [&](const MedVar &V) {
                            return V.Size != 1 && V.Size != 2 &&
                                   V.Size != Layout.SlotBytes;
                          }) ||
             Callee.AnalysisOnly || !Callee.TruncatedPathAddresses.empty() ||
             llvm::any_of(Callee.Blocks, [](const MedBlock &B) {
               if (B.isRuntimeEntry() || !B.ExceptionalSuccs.empty() ||
                   (B.Succs.empty() &&
                    (B.Ops.empty() || B.Ops.back().Opcode != NdOp::RETURN)))
                 return true;
               return llvm::any_of(B.Ops, [](const MedOp &Op) {
                 return Op.Opcode == NdOp::INTRINSIC ||
                        Op.Opcode == NdOp::INDIR_BR ||
                        Op.Opcode == NdOp::CALL ||
                        Op.Opcode == NdOp::INDIR_CALL;
               });
             })))
          continue;
      }
      if (Inspected <= MaxReads) {
        if (Conversion.Summary)
          enqueueCallees(Conversion.CalleesRead);
        else
          enqueueCallees(calleesToRead(*Conversion.Body, Img, Result));
        enqueueSourcePrefixes(Conversion);
      } else {
        // Additional evidence must establish the missing word locally.
        // Another wrapper's partial (possibly empty) parameter list is
        // not an upper bound: publishing it could shrink unrelated calls
        // to that wrapper in the same batch.
        const MedFunc &Body = *Conversion.Body;
        const PrefixDemand Demand = RequiredPrefix.lookup(Target);
        const size_t Words = std::max(Demand.Words, Demand.Setup);
        const auto Order = Convention->AlternateRegisterOrder;
        if (Kernel) {
          // With no higher setup, a read of X2 proves a forwarded
          // suffix even if X0 is only padding. Otherwise a gap could
          // be the forwarded word itself; require a real prefix.
          if (Body.Params.size() < Words ||
              !hasKernelIntegerPrefix(Body, KernelOrder) ||
              (Demand.Setup ? hasPaddedParameter(Body)
                            : Body.Params.back().Id < 0))
            continue;
        } else if (!hasRegparmPrefix(Body, Order, Words) ||
                   regparmForwardingTarget(Body, Order))
          continue;
      }
      // System V's model takes every register a variadic prologue saves: as
      // an omitted callee's signature it would make its callers pass
      // registers they never set. The entry can prove the saves even
      // when the body has no va_start (e.g. a terminating error path).
      if (Conversion.Body->takesVectorArgumentRegisters() ||
          (Convention && !Conversion.Body->SourceParametersBound &&
           hasVariadicRegisterSaveArea(
               *Convention, &Result.CallVariadicFrom.get(), Target) &&
           !Result.CallPrototypeArguments.count(Target)))
        continue;
      if (Kernel && Inspected <= DirectReads)
        if (auto Destination =
                kernelVeneerTarget(*Conversion.Body, KernelOrder))
          VeneerTargets.insert(*Destination);
      Signatures.push_back(Conversion.Body);
      if (Inspected <= DirectBodies)
        ++DirectSignatures;
      if (SourceParameterReads && Conversion.SourceOriginalBlocks)
        Omitted.SourceOriginalBlocks.emplace(Target,
                                             Conversion.SourceOriginalBlocks);
    }
  }
  return Signatures;
}

// Variadic overflow parameters are finalized only after call recovery.  Keep
// their interim arity open so neither recovery pass truncates the caller's
// recovered stack tail to the currently known fixed prefix.
int callRecoveryTotalArity(const MedFunc &Func, int MaxParamIndex) {
  return Func.IsVariadic ? limits::kMaxCallArgs : MaxParamIndex + 1;
}

int integerParameterIndex(const MedVar &Param,
                          const IntegerArgumentLayout &Layout) {
  if (Param.RegOff != kNoParamReg)
    return Layout.registerIndex(Param.RegOff);
  return Param.Kind == MedVar::Param ? Param.Id : -1;
}

using ArgumentSlots = std::bitset<limits::kMaxCallArgs>;

/// Is this a platform integer signature extending onto the stack? An i386
/// cdecl argument starts on the stack, not after the fastcall registers.
/// An amended register order or a promoted prefix does not prove this layout.
ArgumentSlots platformStackWords(const MedFunc &F, const BinaryImage &Img) {
  const auto Layout =
      getTargetRegInfo(Img.Arch).sourceIntegerArgumentLayout(Img.abiFormat());
  const size_t First = Layout.Registers.size();
  if (F.Params.size() <= First || F.Params.size() > limits::kMaxCallArgs ||
      F.SkippedSSA || F.AnalysisOnly || F.IsVariadic || F.SourceTypeHint ||
      F.SourceParametersBound || F.EntryKind != StackEntryKind::Call ||
      (F.ReturnType && F.ReturnType->Kind == NdTypeKind::Float) ||
      F.RegistrationStates || F.StackArgumentsOnly || F.CalleePopBytes ||
      !F.IntegerArgumentRegisters.empty() || !F.MultiReturn.empty() ||
      F.ConsumesX87Argument || !F.FPParamScalarBytes.empty())
    return {};
  // An inline compact EHABI descriptor names a standard personality,
  // but has no space for handler data. It only describes a frame step.
  if (const auto &EH = F.ExceptionMetadata;
      EH && !EH->describesUnwindOnly() &&
      !(EH->ParseStatus == ExceptionParseStatus::Complete && EH->ARMEHABI &&
        EH->ARMEHABI->Kind == ARMEHABIEntryKind::InlineCompact &&
        !EH->hasLanguageTable() && !EH->HandlerDataVA && !EH->Rust &&
        !EH->ObjC && !EH->Dwarf))
    return {};
  ArgumentSlots Words;
  for (size_t I = 0; I < F.Params.size(); ++I) {
    const auto &P = F.Params[I];
    if (I < First) {
      if (P.RegOff != Layout.Registers[I])
        return {};
    } else if (P.Kind != MedVar::Param || P.RegOff != kNoParamReg ||
               P.Id != static_cast<int>(I) || P.Size != Layout.SlotBytes) {
      return {};
    } else {
      Words.set(I);
    }
  }
  return Words;
}

/// In a selection the C writers cannot see the omitted definition. A
/// straight-line leaf with all incoming reads rewritten to parameters gives
/// the same evidence as an emitted body. Require no residual reads, escapes
/// through shared stores or implicit calls. A frame-pointer save to private
/// memory does not read an incoming word.
ArgumentSlots unreadLeafStackWords(const MedFunc &F, const BinaryImage &Img,
                                   ArgumentSlots Unread) {
  if (Unread.count() < 2 || F.Blocks.size() != 1 ||
      !F.Blocks.front().Phis.empty() || F.Blocks.front().Ops.empty() ||
      F.Blocks.front().Ops.back().Opcode != NdOp::RETURN ||
      !F.MutableStackParamHomes.empty())
    return {};
  EntryStackOffsetProof Stack(F, Img.Arch, Img.abiFormat());
  for (const auto &Op : F.Blocks.front().Ops) {
    if (Op.Opcode == NdOp::STORE) {
      const auto Off = Stack.offset(Op.Inputs[0]);
      if (!Off || !isSourcePrivateFrameAccess(F, Img.Arch, Img.abiFormat(),
                                              *Off, Op.Inputs[1].Size))
        return {};
    } else if (opcodeSupportsMemoryAddressSpace(Op.Opcode) ||
               Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
               Op.Opcode == NdOp::INDIR_BR)
      return {};
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const auto &V = Op.Inputs[I];
      if (V.Kind == MedVar::Stack)
        return {};
      if (V.Kind == MedVar::Param && V.RegOff == kNoParamReg) {
        if (V.Id < 0 || static_cast<size_t>(V.Id) >= F.Params.size())
          return {};
        Unread.reset(V.Id);
      }
    }
  }
  // An actual last read anchors the positions, not a padded declaration.
  return Unread.test(F.Params.size() - 1) ? ArgumentSlots{} : Unread;
}

/// An ordinary cached recovery needs only its final arity. A binary80
/// consumer also needs its parameter carriers to preserve the last argument
/// and materialize explicit unknowns for a missing ordinary prefix.
struct RecoveredArgumentBound {
  size_t Parameters = 0;
  llvm::ArrayRef<MedVar> X87Parameters;
};

std::optional<RecoveredArgumentBound> argumentBoundOf(const MedFunc &Callee) {
  if (Callee.IsVariadic || Callee.SourceParametersBound)
    return std::nullopt;
  return RecoveredArgumentBound{Callee.Params.size(),
                                Callee.ConsumesX87Argument
                                    ? llvm::ArrayRef<MedVar>(Callee.Params)
                                    : llvm::ArrayRef<MedVar>{}};
}

/// Recovery may collect local spills beyond a callee's final ordinary
/// signature. A checked x87 argument follows that entire recovered prefix:
/// remove surplus ordinary arguments before it, never the argument itself.
void boundRecoveredArguments(MedCallInfo &Call, RecoveredArgumentBound Bound) {
  // A validated source ABI owns its operands. A variadic callee's physical
  // signature can still describe only the register-save area at this point,
  // whether selected or omitted. It cannot bound the caller's stack tail.
  if (Call.SourceCallHint || Call.ArgumentsFromPrototype ||
      Call.VarArgFixedCount >= 0)
    return;
  if (Call.Args.size() == Bound.Parameters)
    return;
  if (Call.Args.size() < Bound.Parameters) {
    if (Bound.X87Parameters.empty() || Call.Args.empty())
      return;
    // A missing ordinary value cannot move the x87 argument into its slot.
    // Keep the missing value explicit for source views and native refusal.
    while (Call.Args.size() < Bound.Parameters) {
      const MedVar &Param = Bound.X87Parameters[Call.Args.size() - 1];
      Call.Args.insert(Call.Args.end() - 1,
                       MedVar::makeUnspecified(Param.Size, Param.TheArch));
    }
    return;
  }

  // The x87 input sits outside the integer, floating and stack runs.
  // Bound those runs in argument order too: a scratch register removed
  // from Args cannot count as an input during later ABI binding.
  const size_t Tail = Bound.X87Parameters.empty() ? 0 : 1;
  size_t Remaining = Bound.Parameters - Tail;
  Call.Args.erase(Call.Args.begin() + Remaining, Call.Args.end() - Tail);
  if (Call.ArgReadBytes.size() > Remaining)
    Call.ArgReadBytes.resize(Remaining);
  if (Call.IntegerRegisterArgCount < 0 || Call.FloatingRegisterArgCount < 0)
    return;
  for (int *Count :
       {&Call.IntegerRegisterArgCount, &Call.FloatingRegisterArgCount}) {
    *Count = std::min<size_t>(*Count, Remaining);
    Remaining -= *Count;
  }
  if (Call.StackArgumentOffsets.size() > Remaining)
    Call.StackArgumentOffsets.resize(Remaining);
}

void boundRecoveredArguments(MedCallInfo &Call, const MedFunc &Callee) {
  if (const auto Bound = argumentBoundOf(Callee))
    boundRecoveredArguments(Call, *Bound);
}

/// An ARM64 caller can carry a W argument through a full X-register PHI.
/// Ask the callee's entry reads for the width only after argument recovery
/// has identified the positions. A read of Xn on any path rules out Wn.
void bindArm64WordReads(const BinaryImage &Image, PipelineResult &Result,
                        llvm::ArrayRef<const MedFunc *> Bodies) {
  const auto &EntryReads = Result.CallEntryReadGPRs.get();
  const bool Kernel =
      Image.AArch64LinuxKernel && Image.abiFormat() == BinaryFormat::ELF;
  if (Image.Arch != Arch::AArch64 ||
      (!Kernel && Image.abiFormat() != BinaryFormat::COFF) ||
      EntryReads.empty() || Image.ExceptionMetadata.GoModule)
    return;
  const auto Registers =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.abiFormat());
  // Entry reads describe argument use, not every possible observation.
  // A nested call may leave Xn live even when it sometimes writes Xn.
  // Limit the kernel proof to complete leaves with an ordinary return.
  llvm::SmallDenseSet<va_t, 8> Leaves;
  if (Kernel) {
    for (const auto *Body : Bodies) {
      if (!Body->CompleteLiftCoverage || Body->AnalysisOnly ||
          Body->Blocks.size() != 1 || Body->IsVariadic ||
          !Body->CallInfos.empty())
        continue;
      const auto &Ops = Body->Blocks.front().Ops;
      if (!Ops.empty() && Ops.back().Opcode == NdOp::RETURN &&
          llvm::none_of(Ops, [](const MedOp &Op) {
            return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INTRINSIC;
          }))
        Leaves.insert(Body->Entry);
    }
    if (Leaves.empty())
      return;
  }
  for (auto &F : Result.MedFuncs) {
    if (F.SkippedSSA || F.CallInfos.empty())
      continue;
    // A kernel slow path can save and restore Wn across a call while
    // another edge carries the unmodified incoming Xn. Different callees
    // downstream of that join need not read the same number of bytes.
    llvm::SmallDenseMap<std::pair<int, int>, const PhiNode *, 8> Incoming;
    if (Kernel) {
      for (const auto &B : F.Blocks)
        for (const auto &Phi : B.Phis) {
          const auto &Out = Phi.Output;
          if (Out.Kind != MedVar::Reg || Out.Size != sizeof(uint64_t) ||
              Phi.ExceptionalEntry || Phi.Args.size() != B.Preds.size())
            continue;
          if (llvm::any_of(Phi.Args, [&](const auto &Edge) {
                const auto &V = Edge.second;
                return V.Kind == MedVar::Reg && V.RegOff == Out.RegOff &&
                       V.Size == Out.Size && V.SSAVer < 0;
              }))
            Incoming.try_emplace(std::make_pair(Out.Id, Out.SSAVer), &Phi);
        }
      if (Incoming.empty())
        continue;
    }
    for (auto &Call : F.CallInfos) {
      if (Call.IsIndirect || Call.SourceCallHint || Call.SourceCalleeType ||
          Call.ArgumentsFromPrototype || Call.ArgumentsInCalleeRegisterOrder ||
          Call.VarArgFixedCount >= 0 || Call.FloatingRegisterArgCount > 0 ||
          Call.IndirectResultArgument || Call.Args.empty() ||
          Call.BlockId < 0 || size_t(Call.BlockId) >= F.Blocks.size() ||
          Result.CallPrototypeArguments.count(Call.TargetAddr) ||
          Result.CallEntryFloatingArguments.count(Call.TargetAddr))
        continue;
      const auto &Block = F.Blocks[Call.BlockId];
      if (Block.Id != Call.BlockId ||
          (Kernel ? !Leaves.contains(Call.TargetAddr) : Block.Phis.empty()))
        continue;
      const auto Reads = EntryReads.find(Call.TargetAddr);
      if (Reads == EntryReads.end() || Image.findImportAt(Call.TargetAddr))
        continue;
      for (size_t I = 0; I < std::min(Registers.size(), Call.Args.size());
           ++I) {
        auto &Arg = Call.Args[I];
        if (Arg.Kind != MedVar::Reg || Arg.Size != sizeof(uint64_t) ||
            Arg.RegOff != Registers[I] || Arg.SSAVer < 0)
          continue;
        const auto Family = gprFamilyOf(Image.Arch, Arg.RegOff);
        if (!Family || Reads->second[*Family] != sizeof(uint32_t))
          continue;
        if (Kernel) {
          const auto *Phi = Incoming.lookup({Arg.Id, Arg.SSAVer});
          // X0 and X1 may also carry an unchanged return value.
          if (I < 2 || !Phi || Phi->Output.RegOff != Arg.RegOff ||
              Call.IntegerRegisterArgCount <= static_cast<int>(I) ||
              (I < Call.ArgReadBytes.size() && Call.ArgReadBytes[I]))
            continue;
          // Keep the X definition for other observers. This call alone
          // reads its low word, even with a pointer-sized C declaration.
          if (Call.ArgReadBytes.size() < Call.Args.size())
            Call.ArgReadBytes.resize(Call.Args.size());
          Call.ArgReadBytes[I] = sizeof(uint32_t);
        } else if (llvm::any_of(Block.Phis, [&](const PhiNode &Phi) {
                     return Phi.Output == Arg && !Phi.ExceptionalEntry &&
                            Phi.Args.size() == Block.Preds.size();
                   }))
          Arg.Size = sizeof(uint32_t);
      }
    }
  }
}

/// Keep the typed spelling of an unchanged scalar C projection. FP inputs
/// require the callee's complete low-lane proof. This is not a native source
/// ABI: the hidden result buffer stays an explicit trailing C parameter.
/// \p FloatResult, where the calls to the callee settled it, is the bytes of
/// the scalar float it returns, 0 for an integer or nothing.
std::optional<MedFunc>
scalarCalleeDeclaration(const BinaryImage &Image, const MedFunc &Body,
                        bool StackWords, std::optional<uint16_t> FloatResult) {
  const size_t ParameterCount = Body.Params.size();
  if ((Image.Arch != Arch::X64 && Image.Arch != Arch::AArch64 &&
       !(StackWords && (Image.Arch == Arch::ARM || Image.Arch == Arch::X86))) ||
      Body.SourceTypeHint || Body.SourceParametersBound || Body.IsVariadic ||
      Body.TypedParams.size() != ParameterCount ||
      !Body.IntegerArgumentRegisters.empty() || !Body.MultiReturn.empty() ||
      Body.ReturnsNoValue || Body.ReturnsVectorRegister ||
      Body.FPReturnViaX87 || Body.ConsumesX87Argument || Body.Name.empty() ||
      Body.RegistrationStates)
    return std::nullopt;
  const auto &Registers = getTargetRegInfo(Image.Arch);
  const auto Word = [&](const TypeRef &Type) {
    return Type && Type->Size == Registers.PointerSize &&
           (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr);
  };
  TypeRef ReturnType = Body.ReturnType;
  // What the callers of one that returns no float read of the return register,
  // they read of a word.
  if (FloatResult && !(*FloatResult == 0 && Word(ReturnType)))
    ReturnType = *FloatResult ? NdType::makeFloat(*FloatResult)
                              : NdType::makeInt(Registers.PointerSize, true);
  const bool FloatingResult = ReturnType &&
                              ReturnType->Kind == NdTypeKind::Float &&
                              (ReturnType->Size == 4 || ReturnType->Size == 8);
  if (!Word(ReturnType) && !FloatingResult)
    return std::nullopt;
  const bool FloatingInterface =
      FloatingResult || !Body.FPParamScalarBytes.empty();
  bool HasFloating = false;
  for (size_t I = 0; I < ParameterCount; ++I) {
    const auto &Parameter = Body.Params[I];
    const auto &Type = Body.TypedParams[I].Type;
    if (Registers.isFPArgReg(Parameter.RegOff, Image.abiFormat())) {
      const auto Lane = Body.FPParamScalarBytes.find(Parameter.RegOff);
      if (!Type || Type->Kind != NdTypeKind::Float ||
          (Type->Size != 4 && Type->Size != 8) ||
          Lane == Body.FPParamScalarBytes.end() || Lane->second != Type->Size ||
          Parameter.Size < Type->Size)
        return std::nullopt;
      HasFloating = true;
    } else if (Parameter.Size != Registers.PointerSize || !Word(Type)) {
      // Recovered C retains a scalar input's actual read width. Its machine
      // carrier can be wider, but cannot supply fewer bytes than that type.
      if (!FloatingInterface || !Type || Type->Kind != NdTypeKind::Int ||
          (Type->Size != 1 && Type->Size != 2 && Type->Size != 4) ||
          Parameter.Size < Type->Size || Parameter.Size > Registers.PointerSize)
        return std::nullopt;
    }
  }
  // An ordinary stack-word projection has already excluded language handlers.
  // A declaration of floating values needs no such bound: C passes them as
  // words without one. This declaration supplies neither a body nor EH
  // semantics.
  if (Body.ExceptionMetadata && !StackWords &&
      (!(HasFloating || FloatingResult) ||
       (Image.Arch != Arch::AArch64 && Image.Arch != Arch::X64)))
    return std::nullopt;
  MedFunc Declaration;
  Declaration.Entry = Body.Entry;
  Declaration.Name = Body.Name;
  Declaration.CC = Body.CC;
  Declaration.Params = Body.Params;
  Declaration.TypedParams = Body.TypedParams;
  Declaration.ReturnType = ReturnType;
  Declaration.FPParamScalarBytes = Body.FPParamScalarBytes;
  return Declaration;
}

/// A leaf's first stack word may follow unused register positions.
/// detectStackParams gives these positions placeholders to keep the
/// physical layout. Do not promote them to live-ins of its callers.
/// A forwarding function can have real parameters without an entry
/// definition; neither its placeholders nor a declared ABI are padding
/// on that evidence alone.
int incomingRegisterArity(const MedFunc &Func, int MaxRegisterIndex,
                          const BinaryImage &Img) {
  const int Count = MaxRegisterIndex + 1;
  if (Count <= 0 || static_cast<size_t>(Count) >= Func.Params.size() ||
      Func.Params[Count - 1].Id >= 0 || Func.IsVariadic ||
      Func.SourceParametersBound || Func.SourceTypeHint ||
      Func.ExactRegisterParameters || !Func.IntegerArgumentRegisters.empty() ||
      Func.SkippedSSA || Func.Blocks.empty() || !Func.MultiReturn.empty() ||
      !Func.CallInfos.empty())
    return Count;
  // A separate floating-point bank sits between the padded integer
  // registers and the stack. A double passed on the stack does not make
  // any of those padding positions live in the caller.
  if (Func.Params[Count].RegOff != kNoParamReg) {
    const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
    if (!Convention || Convention->PositionalArgumentSlots)
      return Count;
    const auto &TRI = getTargetRegInfo(Img.Arch);
    size_t I = Count;
    while (I < Func.Params.size() &&
           TRI.isFPArgReg(Func.Params[I].RegOff, Img.abiFormat()))
      ++I;
    if (I == Func.Params.size() || Func.Params[I].RegOff != kNoParamReg)
      return Count;
  }
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return Count;
  int Read = Count;
  while (Read > 0 && Func.Params[Read - 1].Kind == MedVar::Param &&
         Func.Params[Read - 1].RegOff != kNoParamReg &&
         Func.Params[Read - 1].Id < 0)
    --Read;
  return Read;
}

/// The integer register arguments a call to \p Func passes through: its
/// register parameters through \p MaxRegisterIndex, but only the named ones
/// of a variadic function whose save area spills the rest, as AAPCS's save
/// area (VariadicFirstRegister) or System V's va_start (VaStartNamedGPRs)
/// counts them.  Past them a call passes what its caller sets.
int callRegisterArity(const MedFunc &Func, int MaxRegisterIndex,
                      const BinaryImage &Img) {
  const int Arity = incomingRegisterArity(Func, MaxRegisterIndex, Img);
  const int Named = Func.VariadicFirstRegister >= 0 ? Func.VariadicFirstRegister
                                                    : Func.VaStartNamedGPRs;
  return Func.IsVariadic && Named >= 0 ? std::min(Arity, Named) : Arity;
}

/// Count FP arguments a callee takes from its entry-block live-in self-copies
/// (`COPY D0,D0; COPY D1,D1; ...` before any real body).  Used to prime
/// CalleeFPArity for intra-module callees (e.g. `mkD2`) before recoverCallAbi
/// runs, so a tail-call struct-return forwarder (`fwdD2`) can recover its
/// forwarded d0/d1 live-ins (KnownFPCallee gate in recoverCallAbi).
int countEntryLiveInFPArgs(const MedFunc &MF, const TargetRegInfo &TRI,
                           BinaryFormat Format) {
  if (MF.Blocks.empty())
    return 0;
  int Count = 0;
  for (const auto &O : MF.Blocks.front().Ops) {
    if (O.Opcode == NdOp::COPY && O.NumInputs >= 1 &&
        O.Inputs[0].Kind == MedVar::Reg &&
        O.Inputs[0].RegOff == O.Output.RegOff &&
        TRI.isFPArgReg(O.Output.RegOff, Format))
      ++Count;
    else if (O.Opcode == NdOp::COPY && TRI.isLinkRegister(O.Output.RegOff))
      continue;
    else
      break;
  }
  return Count;
}

OmittedCalleeMemo::CalleeSummary summarizeCallee(const MedFunc &MF,
                                                 const BinaryImage &Img) {
  OmittedCalleeMemo::CalleeSummary Summary;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto FPParamRegs = TRI.floatingParamRegs(Img.abiFormat());
  // Internal x86/x86-64 scalar float/double, AArch64, and ARM hard-float
  // calls return through XMM0/V0/D0.  External i386 cdecl calls are excluded
  // by recoverCallAbi's relocation/import gates; x86 long double uses x87.
  auto modelsScalarFPReturnInVectorReg = [&](uint16_t Size) {
    if (TRI.WideFloatsReturnInX87 && Size > 8)
      return false;
    return TRI.isVectorReg(TRI.fpReturnModelReg());
  };
  int MaxRegIdx = -1, MaxIdx = -1;
  const IntegerArgumentLayout IntegerLayout = integerArgumentLayoutOf(MF, TRI);
  Summary.IntegerArgumentRegisters = MF.IntegerArgumentRegisters;
  // The exact FP-argument register offsets, in ABI order.  ARM `float` args
  // land in the single-width S registers (s0,s1,..) and `double` args in
  // the D registers (d0,d1,..); recording the layout lets the caller
  // recover FP arguments at the registers the callee actually reads (s1 !=
  // d1).
  std::vector<uint64_t> &FPRegs = Summary.FPRegs;
  const uint64_t IRR = TRI.indirectResultReg();
  for (const auto &P : MF.Params) {
    if (IRR != 0 && P.RegOff == IRR) {
      // Hidden indirect-result (sret) pointer (AArch64 x8): not an ordinary
      // integer/FP/stack argument; recorded separately.
      Summary.HasSret = true;
    } else if (P.RegOff != kNoParamReg &&
               TRI.isFPArgReg(P.RegOff, Img.abiFormat())) {
      // Floating-point/vector argument register: counted separately.
      FPRegs.push_back(P.RegOff);
    } else {
      const int Index = integerParameterIndex(P, IntegerLayout);
      if (P.RegOff != kNoParamReg)
        MaxRegIdx = std::max(MaxRegIdx, Index);
      MaxIdx = std::max(MaxIdx, Index);
    }
  }
  for (const auto &Blk : MF.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst()) {
        if (const Import *Imp = Img.findImportAt(Op.Inputs[0].ConstVal)) {
          if (libc::isVaListConsumer(stripLeadingUnderscores(Imp->Name)))
            Summary.ConsumesVaList = true;
        }
      }
  // A struct return field the function passes through unchanged is an
  // argument its callers pass in that register, and so is each argument
  // register of the field's class before it.
  unsigned ReturnedFPArgs = 0;
  for (const MedReturnReg &Field : MF.MultiReturn) {
    if (!returnsArgumentUnchanged(MF, Field, TRI, Img.abiFormat()))
      continue;
    if (Field.IsFP) {
      ReturnedFPArgs = std::max(
          ReturnedFPArgs,
          *argumentRegisterIndex(TRI, Img.abiFormat(), Field.RegOff, true) + 1);
    } else if (const int Idx = IntegerLayout.registerIndex(Field.RegOff);
               Idx >= 0) {
      MaxRegIdx = std::max(MaxRegIdx, Idx);
      MaxIdx = std::max(MaxIdx, Idx);
    }
  }
  std::sort(FPRegs.begin(), FPRegs.end());
  Summary.RegArity = callRegisterArity(MF, MaxRegIdx, Img);
  Summary.TotalArity = callRecoveryTotalArity(MF, MaxIdx);
  Summary.IsVariadic = MF.IsVariadic;
  Summary.VectorArguments = MF.takesVectorArgumentRegisters();
  int FpArity = static_cast<int>(FPRegs.size());
  // Params are not recovered yet (recoverCallAbi runs later), so fall back
  // to entry live-in self-copies for intra-module FP callees like `mkD2`.
  // Without this, tail-call struct-return forwarders (`fwdD2`) miss the
  // KnownFPCallee gate and pass 0.0 for forwarded d0/d1.
  if (FpArity == 0) {
    FpArity = countEntryLiveInFPArgs(MF, TRI, Img.abiFormat());
    if (FpArity > 0)
      FPRegs.assign(FPParamRegs.begin(), FPParamRegs.begin() + FpArity);
  }
  if (ReturnedFPArgs > 0) {
    for (unsigned K = 0; K < ReturnedFPArgs && K < FPParamRegs.size(); ++K)
      if (std::find(FPRegs.begin(), FPRegs.end(), FPParamRegs[K]) ==
          FPRegs.end())
        FPRegs.push_back(FPParamRegs[K]);
    std::sort(FPRegs.begin(), FPRegs.end());
    FpArity = std::max(FpArity, static_cast<int>(FPRegs.size()));
  }
  Summary.FPArity = FpArity;
  Summary.FPScalarBytes = MF.FPParamScalarBytes;
  const uint16_t ReturnSize =
      MF.ReturnType && MF.ReturnType->Size ? MF.ReturnType->Size : 8;
  const bool ReturnsScalarFP = MF.ReturnType &&
                               MF.ReturnType->Kind == NdTypeKind::Float &&
                               MF.MultiReturn.empty() && !MF.FPReturnViaX87 &&
                               modelsScalarFPReturnInVectorReg(ReturnSize);
  Summary.FPReturnSize = ReturnsScalarFP ? ReturnSize : 0;
  return Summary;
}

/// The value \p Map holds under \p Key, where it holds one.
template <typename Value>
std::optional<Value> valueAt(const std::map<va_t, Value> &Map, va_t Key) {
  const auto Found = Map.find(Key);
  if (Found == Map.end())
    return std::nullopt;
  return Found->second;
}

/// The callee summaries, user prototypes and names a run's recovery reads
/// (recoverCallAbi) under the keys it notes.
struct SummaryView {
  const std::map<va_t, std::string> &Names;
  const std::map<va_t, int> &RegArity;
  const std::map<va_t, int> &TotalArity;
  const std::map<va_t, int> &FPArity;
  const std::map<va_t, uint16_t> &FPReturnSize;
  const std::map<va_t, std::vector<uint64_t>> &FPRegs;
  const std::map<va_t, std::map<uint64_t, uint16_t>> &FPScalarBytes;
  const std::map<va_t, bool> &HasSret;
  const std::map<va_t, bool> &IsVariadic;
  const std::map<va_t, bool> &ConsumesVaList;
  const std::map<va_t, std::vector<uint64_t>> &IntRegs;
  const std::set<va_t> &VectorArguments;
  const std::set<va_t> &PrototypeArguments;

  /// Everything the view holds under \p Key.
  OmittedCalleeMemo::ProbeRead read(va_t Key) const {
    OmittedCalleeMemo::ProbeRead Read;
    Read.Key = Key;
    Read.Name = valueAt(Names, Key);
    Read.RegArity = valueAt(RegArity, Key);
    Read.TotalArity = valueAt(TotalArity, Key);
    Read.FPArity = valueAt(FPArity, Key);
    Read.FPReturnSize = valueAt(FPReturnSize, Key);
    Read.FPRegs = valueAt(FPRegs, Key);
    Read.FPScalarBytes = valueAt(FPScalarBytes, Key);
    Read.HasSret = valueAt(HasSret, Key);
    Read.IsVariadic = valueAt(IsVariadic, Key);
    Read.ConsumesVaList = valueAt(ConsumesVaList, Key);
    Read.IntRegs = valueAt(IntRegs, Key);
    Read.VectorArguments = VectorArguments.count(Key) != 0;
    Read.PrototypeArguments = PrototypeArguments.count(Key) != 0;
    return Read;
  }
  /// Whether the view holds what \p Read read under its key: read(Key) ==
  /// Read, without copying what the view holds.
  bool holds(const OmittedCalleeMemo::ProbeRead &Read) const {
    const va_t Key = Read.Key;
    auto same = [Key](const auto &Map, const auto &Value) {
      const auto Found = Map.find(Key);
      return Found == Map.end() ? !Value : Value && *Value == Found->second;
    };
    return same(RegArity, Read.RegArity) && same(TotalArity, Read.TotalArity) &&
           same(IsVariadic, Read.IsVariadic) && same(FPArity, Read.FPArity) &&
           same(FPReturnSize, Read.FPReturnSize) &&
           same(HasSret, Read.HasSret) &&
           same(ConsumesVaList, Read.ConsumesVaList) &&
           same(FPRegs, Read.FPRegs) &&
           same(FPScalarBytes, Read.FPScalarBytes) &&
           same(IntRegs, Read.IntRegs) &&
           (VectorArguments.count(Key) != 0) == Read.VectorArguments &&
           (PrototypeArguments.count(Key) != 0) == Read.PrototypeArguments &&
           same(Names, Read.Name);
  }
  /// Whether the view holds what each of \p Reads read.
  bool holds(llvm::ArrayRef<OmittedCalleeMemo::ProbeRead> Reads) const {
    return llvm::all_of(Reads,
                        [this](const auto &Read) { return holds(Read); });
  }
  /// What a recovery that noted \p Keys and \p Entry, which it read before it
  /// ran, read: the entry first.  The recovery wrote summaries only at the
  /// entry, so the view holds what it read under the others.
  std::vector<OmittedCalleeMemo::ProbeRead>
  reads(OmittedCalleeMemo::ProbeRead Entry, std::vector<va_t> Keys) const {
    std::vector<OmittedCalleeMemo::ProbeRead> Reads{std::move(Entry)};
    llvm::sort(Keys);
    Keys.erase(std::unique(Keys.begin(), Keys.end()), Keys.end());
    for (const va_t Key : Keys)
      if (Key != Reads.front().Key)
        Reads.push_back(read(Key));
    return Reads;
  }
};

/// The summaries a recovery read, held on their own: a recovery under them
/// reads what it read, since it reads only under the keys it notes.
struct ReadSummaries {
  std::map<va_t, std::string> Names;
  std::map<va_t, int> RegArity, TotalArity, FPArity;
  std::map<va_t, uint16_t> FPReturnSize;
  std::map<va_t, std::vector<uint64_t>> FPRegs, IntRegs;
  std::map<va_t, std::map<uint64_t, uint16_t>> FPScalarBytes;
  std::map<va_t, bool> HasSret, IsVariadic, ConsumesVaList;
  std::set<va_t> VectorArguments, PrototypeArguments;

  explicit ReadSummaries(llvm::ArrayRef<OmittedCalleeMemo::ProbeRead> Reads) {
    for (const OmittedCalleeMemo::ProbeRead &Read : Reads) {
      const va_t Key = Read.Key;
      auto put = [Key](auto &Map, const auto &Value) {
        if (Value)
          Map.emplace(Key, *Value);
      };
      put(Names, Read.Name);
      put(RegArity, Read.RegArity);
      put(TotalArity, Read.TotalArity);
      put(FPArity, Read.FPArity);
      put(FPReturnSize, Read.FPReturnSize);
      put(FPRegs, Read.FPRegs);
      put(FPScalarBytes, Read.FPScalarBytes);
      put(IntRegs, Read.IntRegs);
      put(HasSret, Read.HasSret);
      put(IsVariadic, Read.IsVariadic);
      put(ConsumesVaList, Read.ConsumesVaList);
      if (Read.VectorArguments)
        VectorArguments.insert(Key);
      if (Read.PrototypeArguments)
        PrototypeArguments.insert(Key);
    }
  }
};

/// What recovering a copy of \p Body under the summaries the maps hold
/// gives its callers: a forwarder probe.  The recovery writes summaries only
/// at the body's entry.  Where \p Reads is given it receives what the
/// recovery read under each key it noted, the entry first, as the summaries
/// stood before it ran.
OmittedCalleeMemo::ProbeSignature probeSignature(
    const MedFunc &Body, const BinaryImage &Img, Arch TheArch,
    const std::map<va_t, std::string> &FuncNames, const SummaryView &View,
    std::map<va_t, int> &CalleeRegArity, std::map<va_t, int> &CalleeTotalArity,
    const std::map<va_t, int> &CalleeFPArity,
    const std::map<va_t, uint16_t> &CalleeFPReturnSize,
    const std::map<va_t, std::vector<uint64_t>> &CalleeFPRegs,
    const std::map<va_t, std::map<uint64_t, uint16_t>> &CalleeFPScalarBytes,
    const std::map<va_t, bool> &CalleeHasSret,
    std::map<va_t, bool> &CalleeIsVariadic,
    const std::map<va_t, bool> &CalleeConsumesVaList,
    const std::map<va_t, std::vector<uint64_t>> &CalleeIntRegs,
    const std::set<va_t> &VectorArgumentCallees,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArgumentCallees,
    const RelocationSymbolIndex &RelocationSymbols,
    std::vector<OmittedCalleeMemo::ProbeRead> *Reads,
    const std::map<va_t, CalleeEntryRegisters> *EntryRegisterReads = nullptr) {
  const auto &TRI = getTargetRegInfo(TheArch);
  // The recovery writes summaries at the entry: read them before it runs.
  std::optional<OmittedCalleeMemo::ProbeRead> EntryRead;
  if (Reads)
    EntryRead = View.read(Body.Entry);
  MedFunc Probe = Body;
  std::vector<va_t> Keys;
  recoverCallAbi(Probe, TheArch, FuncNames, &Img, &CalleeRegArity,
                 &CalleeTotalArity, &CalleeFPArity, &CalleeFPReturnSize,
                 &CalleeFPRegs, &CalleeHasSret, &CalleeIsVariadic,
                 &CalleeConsumesVaList, /*FrameLocalLeafCallees=*/nullptr,
                 &CalleeIntRegs, &VectorArgumentCallees, &PointerCallees,
                 &PrototypeArgumentCallees, &RelocationSymbols,
                 Reads ? &Keys : nullptr, &CalleeFPScalarBytes, nullptr,
                 nullptr, EntryRegisterReads);
  int MaxRegIdx = -1;
  int MaxIdx = -1;
  OmittedCalleeMemo::ProbeSignature Gives;
  const uint64_t IRR = TRI.indirectResultReg();
  const IntegerArgumentLayout ProbeLayout = integerArgumentLayoutOf(Probe, TRI);
  for (const auto &P : Probe.Params) {
    if (IRR != 0 && P.RegOff == IRR)
      continue;
    if (P.RegOff != kNoParamReg && TRI.isFPArgReg(P.RegOff, Img.abiFormat())) {
      Gives.FPRegs.push_back(P.RegOff);
    } else {
      const int Index = integerParameterIndex(P, ProbeLayout);
      if (P.RegOff != kNoParamReg)
        MaxRegIdx = std::max(MaxRegIdx, Index);
      MaxIdx = std::max(MaxIdx, Index);
    }
  }
  std::sort(Gives.FPRegs.begin(), Gives.FPRegs.end());
  Gives.RegisterArity = callRegisterArity(Probe, MaxRegIdx, Img);
  Gives.MaxArgumentIndex = MaxIdx;
  Gives.RecoveryTotalArity = callRecoveryTotalArity(Probe, MaxIdx);
  Gives.IsVariadic = Probe.IsVariadic;
  Gives.FPScalarBytes = Probe.FPParamScalarBytes;
  const auto Summary = summarizeCallee(Probe, Img);
  Gives.FPReturnSize = Summary.FPReturnSize;
  Gives.HasSret = Summary.HasSret;
  Gives.IntegerArgumentRegisters = Probe.IntegerArgumentRegisters;
  Gives.ExactRegisterParameters = Body.ExactRegisterParameters;
  Gives.MaxRegisterArguments = Body.MaxRegisterArguments;
  Gives.EntryRegArity = valueAt(CalleeRegArity, Body.Entry);
  Gives.EntryTotalArity = valueAt(CalleeTotalArity, Body.Entry);
  Gives.EntryIsVariadic = valueAt(CalleeIsVariadic, Body.Entry);
  if (Reads)
    *Reads = View.reads(std::move(*EntryRead), std::move(Keys));
  return Gives;
}

/// What forwarder propagation (propagateForwardedCallArities) makes of
/// \p Probe, a probe of the body at \p Entry whose entry summaries read
/// \p PreviousRegArity, \p PreviousTotalArity and \p PreviousVariadic
/// before the probe ran: the summaries it raises at the entry, and whether
/// any grew.
bool raiseForwarderSummaries(
    va_t Entry, int PreviousRegArity, int PreviousTotalArity,
    bool PreviousVariadic, const OmittedCalleeMemo::ProbeSignature &Probe,
    std::map<va_t, int> &CalleeRegArity, std::map<va_t, int> &CalleeTotalArity,
    std::map<va_t, int> &CalleeFPArity,
    std::map<va_t, uint16_t> &CalleeFPReturnSize,
    std::map<va_t, std::vector<uint64_t>> &CalleeFPRegs,
    std::map<va_t, std::map<uint64_t, uint16_t>> &CalleeFPScalarBytes,
    std::map<va_t, bool> &CalleeHasSret, std::map<va_t, bool> &CalleeIsVariadic,
    std::map<va_t, std::vector<uint64_t>> &CalleeIntRegs) {
  const bool IsVariadicPublic =
      Probe.IsVariadic ||
      (CalleeIsVariadic.count(Entry) != 0 && CalleeIsVariadic.at(Entry));
  const int TotalArity =
      IsVariadicPublic ? Probe.MaxArgumentIndex + 1 : Probe.RecoveryTotalArity;
  const int FPArity = static_cast<int>(Probe.FPRegs.size());
  if (IsVariadicPublic)
    CalleeIsVariadic[Entry] = true;
  // A routine found variadic only here, a va_list wrapper, keeps its arity
  // open for the overflow its callers pass, as one whose prologue says so
  // does (callRecoveryTotalArity).
  if (IsVariadicPublic && !PreviousVariadic)
    CalleeTotalArity[Entry] =
        std::max(CalleeTotalArity[Entry], limits::kMaxCallArgs);
  bool Grew = CalleeRegArity[Entry] > PreviousRegArity ||
              CalleeTotalArity[Entry] > PreviousTotalArity ||
              (CalleeIsVariadic.count(Entry) != 0 &&
               CalleeIsVariadic.at(Entry) != PreviousVariadic);
  // An indirect-result register is independent of the arity. Revisit
  // callers even when forwarding it did not increase either argument bank.
  if (Probe.HasSret && !CalleeHasSret[Entry]) {
    CalleeHasSret[Entry] = true;
    Grew = true;
  }
  // A forwarder takes its parameters in the order of the function it passes
  // them to, and its callers pass them so.  A function whose register
  // parameters a contract proves forwards none beyond them.
  if (!Probe.ExactRegisterParameters &&
      !Probe.IntegerArgumentRegisters.empty() &&
      CalleeIntRegs[Entry] != Probe.IntegerArgumentRegisters) {
    CalleeIntRegs[Entry] = Probe.IntegerArgumentRegisters;
    Grew = true;
  }
  const int RegisterArity =
      Probe.MaxRegisterArguments >= 0
          ? std::min(Probe.RegisterArity, Probe.MaxRegisterArguments)
          : Probe.RegisterArity;
  if (!Probe.ExactRegisterParameters && RegisterArity > CalleeRegArity[Entry]) {
    CalleeRegArity[Entry] = RegisterArity;
    Grew = true;
  }
  if (!IsVariadicPublic) {
    if (TotalArity > CalleeTotalArity[Entry]) {
      CalleeTotalArity[Entry] = TotalArity;
      Grew = true;
    }
    if (FPArity > CalleeFPArity[Entry]) {
      CalleeFPArity[Entry] = FPArity;
      CalleeFPRegs[Entry] = Probe.FPRegs;
      Grew = true;
    }
  }
  if (!IsVariadicPublic) {
    for (const auto &[Register, Bytes] : Probe.FPScalarBytes) {
      auto &Width = CalleeFPScalarBytes[Entry][Register];
      if (Bytes > Width) {
        Width = Bytes;
        Grew = true;
      }
    }
    if (Probe.FPReturnSize && !CalleeFPReturnSize[Entry]) {
      CalleeFPReturnSize[Entry] = Probe.FPReturnSize;
      Grew = true;
    }
  }
  return Grew;
}

using SignatureChange = OmittedCalleeMemo::SignatureChange;

/// What the recovery of a kept body, leaving \p Body, changed of the
/// signature \p KeptBody had. Recovery can recreate equal types; allocation
/// identity is not a declaration change. SSA identity alone does not compare a
/// parameter carrier's width or physical register.
SignatureChange signatureChange(const MedFunc &Body, const MedFunc &KeptBody) {
  const bool SameParameters =
      Body.Params == KeptBody.Params && Body.CC == KeptBody.CC &&
      Body.IntegerArgumentRegisters == KeptBody.IntegerArgumentRegisters &&
      llvm::all_of(llvm::zip(Body.Params, KeptBody.Params),
                   [](const auto &Pair) {
                     const auto &[Left, Right] = Pair;
                     return Left.Size == Right.Size &&
                            Left.RegOff == Right.RegOff &&
                            Left.TheArch == Right.TheArch;
                   }) &&
      Body.TypedParams.size() == KeptBody.TypedParams.size() &&
      llvm::all_of(llvm::zip(Body.TypedParams, KeptBody.TypedParams),
                   [](const auto &Pair) {
                     return equalSourceTypes(std::get<0>(Pair).Type,
                                             std::get<1>(Pair).Type);
                   });
  if (!SameParameters)
    return SignatureChange::Parameters;
  return equalSourceTypes(Body.ReturnType, KeptBody.ReturnType)
             ? SignatureChange::None
             : SignatureChange::Result;
}

/// Reach a fixed point for parameters forwarded only through direct calls.
///
/// Optimized wrappers can consume an incoming argument solely by passing the
/// register on to another function.  Their initial parameter scan therefore
/// reports arity zero; recoverCallAbi surfaces the live-in only after the
/// callee's arity is known.  A single global pass is order-dependent for a
/// chain such as `outer -> middle -> leaf`: leaf seeds x0, then middle and
/// outer each need a later visit.  Probe copies let us propagate those arities
/// without repeatedly mutating real CallInfos or inserting call-lane helper
/// ops.  The worklist revisits only direct callers of a function whose
/// signature grew.  A body \p Kept holds the memo's conversion of takes the
/// probe the conversion keeps whose reads the summaries hold: one of an
/// earlier run, around another selection, gives what a probe would.
void propagateForwardedCallArities(
    const std::vector<const MedFunc *> &Funcs,
    llvm::ArrayRef<OmittedCalleeMemo::Conversion *> Kept,
    OmittedCalleeMemo *Memo, Arch TheArch,
    const std::map<va_t, std::string> &FuncNames, const BinaryImage &Img,
    std::map<va_t, int> &CalleeRegArity, std::map<va_t, int> &CalleeTotalArity,
    std::map<va_t, int> &CalleeFPArity,
    std::map<va_t, uint16_t> &CalleeFPReturnSize,
    std::map<va_t, std::vector<uint64_t>> &CalleeFPRegs,
    std::map<va_t, std::map<uint64_t, uint16_t>> &CalleeFPScalarBytes,
    std::map<va_t, bool> &CalleeHasSret, std::map<va_t, bool> &CalleeIsVariadic,
    const std::map<va_t, bool> &CalleeConsumesVaList,
    std::map<va_t, std::vector<uint64_t>> &CalleeIntRegs,
    const std::set<va_t> &VectorArgumentCallees,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArgumentCallees,
    const RelocationSymbolIndex &RelocationSymbols,
    const std::map<va_t, CalleeEntryRegisters> *EntryRegisterReads) {
  if (Funcs.empty())
    return;

  std::map<va_t, std::vector<size_t>> DirectCallers;
  std::set<va_t> Entries;
  for (const MedFunc *MF : Funcs)
    Entries.insert(MF->Entry);
  for (size_t I = 0; I < Funcs.size(); ++I) {
    const OmittedCalleeMemo::Conversion *Held =
        I < Kept.size() ? Kept[I] : nullptr;
    std::vector<va_t> Own;
    if (!Held || !Held->Summary)
      Own = directCallTargets(*Funcs[I]);
    for (const va_t Target :
         Held && Held->Summary ? Held->DirectCallTargets : Own)
      if (Entries.count(Target) != 0)
        DirectCallers[Target].push_back(I);
  }

  std::queue<size_t> Work;
  std::vector<bool> Queued(Funcs.size(), true);
  for (size_t I = 0; I < Funcs.size(); ++I)
    Work.push(I);

  // Every summary, user prototype and name the run holds.
  const SummaryView View{FuncNames,
                         CalleeRegArity,
                         CalleeTotalArity,
                         CalleeFPArity,
                         CalleeFPReturnSize,
                         CalleeFPRegs,
                         CalleeFPScalarBytes,
                         CalleeHasSret,
                         CalleeIsVariadic,
                         CalleeConsumesVaList,
                         CalleeIntRegs,
                         VectorArgumentCallees,
                         PrototypeArgumentCallees};
  // The probes of the run's own bodies the workers made before the fixed
  // point, which no memo keeps.
  std::vector<std::optional<OmittedCalleeMemo::Probe>> OwnProbes(Funcs.size());
  // What a probe that read what the summaries now hold gives, with the
  // summaries it wrote at its body's entry.
  const auto Take = [&](const MedFunc &Body,
                        const OmittedCalleeMemo::ProbeSignature &Gives) {
    if (Gives.EntryRegArity)
      CalleeRegArity[Body.Entry] = *Gives.EntryRegArity;
    if (Gives.EntryTotalArity)
      CalleeTotalArity[Body.Entry] = *Gives.EntryTotalArity;
    if (Gives.EntryIsVariadic)
      CalleeIsVariadic[Body.Entry] = *Gives.EntryIsVariadic;
    return Gives;
  };
  // What recovering a copy of Funcs[I] under the summaries gives, and the
  // summaries the recovery leaves at its entry, or a kept or speculative
  // probe's where they read the same.
  auto probe = [&](size_t I) {
    const MedFunc &Body = *Funcs[I];
    OmittedCalleeMemo::Conversion *Holder = I < Kept.size() ? Kept[I] : nullptr;
    if (Holder)
      for (auto It = Holder->Probes.begin(); It != Holder->Probes.end(); ++It) {
        if (!View.holds(It->Reads))
          continue;
        std::rotate(Holder->Probes.begin(), It, std::next(It));
        return Take(Body, Holder->Probes.front().Gives);
      }
    if (!Holder && OwnProbes[I] && View.holds(OwnProbes[I]->Reads))
      return Take(Body, OwnProbes[I]->Gives);
    std::vector<OmittedCalleeMemo::ProbeRead> Reads;
    OmittedCalleeMemo::ProbeSignature Gives = probeSignature(
        Body, Img, TheArch, FuncNames, View, CalleeRegArity, CalleeTotalArity,
        CalleeFPArity, CalleeFPReturnSize, CalleeFPRegs, CalleeFPScalarBytes,
        CalleeHasSret, CalleeIsVariadic, CalleeConsumesVaList, CalleeIntRegs,
        VectorArgumentCallees, PointerCallees, PrototypeArgumentCallees,
        RelocationSymbols, Holder ? &Reads : nullptr, EntryRegisterReads);
    if (Holder)
      Memo->keepProbe(*Holder, {std::move(Reads), Gives});
    return Gives;
  };
  // The probes of kept bodies the summaries hold none for yet, computed
  // together on the pipeline's workers under the summaries as they stand
  // before the fixed point, and kept as probes of their bodies.  The fixed
  // point below takes one only where the summaries then read as it read
  // them, as it takes a probe an earlier run kept, and probes the body again
  // where they do not: a recovery gives what it gives from what it reads.
  // Few such bodies gain less than the workers cost to start.
  // The run's own bodies, which no memo keeps, are probed the same way.
  std::vector<size_t> Missing;
  std::vector<uint64_t> Weights;
  if (workerThreadCount() > 1)
    for (size_t I = 0; I < Funcs.size(); ++I) {
      const OmittedCalleeMemo::Conversion *Holder =
          I < Kept.size() ? Kept[I] : nullptr;
      if (Holder &&
          (!Memo ||
           llvm::any_of(Holder->Probes, [&](const OmittedCalleeMemo::Probe &P) {
             return View.holds(P.Reads);
           })))
        continue;
      Missing.push_back(I);
      uint64_t Weight = 1;
      for (const MedBlock &Block : Funcs[I]->Blocks)
        Weight += Block.Ops.size();
      Weights.push_back(Weight);
    }
  if (Missing.size() >=
      limits::pipeline::kPipelineCallAbiMinSpeculativeProbes) {
    std::vector<std::optional<OmittedCalleeMemo::Probe>> Speculative(
        Missing.size());
    parallelForEachWeighted(
        Weights,
        [&](auto Claim, size_t N) {
          // A recovery writes the summaries at its body's entry: each worker
          // probes over its own copies of those, restored after each probe.
          std::map<va_t, int> RegArity = CalleeRegArity;
          std::map<va_t, int> TotalArity = CalleeTotalArity;
          std::map<va_t, bool> IsVariadic = CalleeIsVariadic;
          const SummaryView Local{FuncNames,
                                  RegArity,
                                  TotalArity,
                                  CalleeFPArity,
                                  CalleeFPReturnSize,
                                  CalleeFPRegs,
                                  CalleeFPScalarBytes,
                                  CalleeHasSret,
                                  IsVariadic,
                                  CalleeConsumesVaList,
                                  CalleeIntRegs,
                                  VectorArgumentCallees,
                                  PrototypeArgumentCallees};
          // The index reads relocations on its first query, for one thread.
          const RelocationSymbolIndex LocalRelocations(Img);
          const auto Restore = [](auto &Map, va_t Key, const auto &Was) {
            if (Was)
              Map[Key] = *Was;
            else
              Map.erase(Key);
          };
          for (size_t W; (W = Claim()) < N;) {
            const MedFunc &Body = *Funcs[Missing[W]];
            const auto Reg = valueAt(RegArity, Body.Entry);
            const auto Total = valueAt(TotalArity, Body.Entry);
            const auto Variadic = valueAt(IsVariadic, Body.Entry);
            try {
              std::vector<OmittedCalleeMemo::ProbeRead> Reads;
              OmittedCalleeMemo::ProbeSignature Gives = probeSignature(
                  Body, Img, TheArch, FuncNames, Local, RegArity, TotalArity,
                  CalleeFPArity, CalleeFPReturnSize, CalleeFPRegs,
                  CalleeFPScalarBytes, CalleeHasSret, IsVariadic,
                  CalleeConsumesVaList, CalleeIntRegs, VectorArgumentCallees,
                  PointerCallees, PrototypeArgumentCallees, LocalRelocations,
                  &Reads, EntryRegisterReads);
              Speculative[W] =
                  OmittedCalleeMemo::Probe{std::move(Reads), std::move(Gives)};
            } catch (...) {
              // The fixed point probes the body in its turn and meets
              // whatever this did.
            }
            Restore(RegArity, Body.Entry, Reg);
            Restore(TotalArity, Body.Entry, Total);
            Restore(IsVariadic, Body.Entry, Variadic);
          }
        },
        /*MinWorkItems=*/2);
    for (size_t W = 0; W < Missing.size(); ++W) {
      if (!Speculative[W])
        continue;
      const size_t I = Missing[W];
      if (OmittedCalleeMemo::Conversion *Holder =
              I < Kept.size() ? Kept[I] : nullptr)
        Memo->keepProbe(*Holder, std::move(*Speculative[W]));
      else
        OwnProbes[I] = std::move(*Speculative[W]);
    }
  }
  while (!Work.empty()) {
    const size_t I = Work.front();
    Work.pop();
    Queued[I] = false;

    const va_t Entry = Funcs[I]->Entry;
    const int PreviousRegArity = CalleeRegArity[Entry];
    const int PreviousTotalArity = CalleeTotalArity[Entry];
    const bool PreviousVariadic =
        CalleeIsVariadic.count(Entry) != 0 && CalleeIsVariadic.at(Entry);
    const OmittedCalleeMemo::ProbeSignature Probe = probe(I);
    if (!raiseForwarderSummaries(
            Entry, PreviousRegArity, PreviousTotalArity, PreviousVariadic,
            Probe, CalleeRegArity, CalleeTotalArity, CalleeFPArity,
            CalleeFPReturnSize, CalleeFPRegs, CalleeFPScalarBytes,
            CalleeHasSret, CalleeIsVariadic, CalleeIntRegs))
      continue;

    auto CallerIt = DirectCallers.find(Entry);
    if (CallerIt == DirectCallers.end())
      continue;
    for (size_t Caller : CallerIt->second)
      if (!Queued[Caller]) {
        Queued[Caller] = true;
        Work.push(Caller);
      }
  }
}

} // namespace

std::map<va_t, SourceFunctionTypeHint>
readIncomingStackCallees(const BinaryImage &Image, PipelineResult &Result,
                         const std::set<va_t> &Targets) {
  std::map<va_t, SourceFunctionTypeHint> Hints;
  if (Targets.empty() || !supportsIncomingStackSources(Image))
    return Hints;
  auto *Memo = Result.CalleeSignatureMemo.get();
  if (Memo)
    Memo->adopt(Image, Result);
  CalleeReader Reader(Image, Result);
  if (!Reader.init())
    return Hints;
  size_t Remaining = limits::pipeline::kIncomingStackLeafCallees;
  for (va_t Target : Targets) {
    if (!Remaining)
      break;
    if (!Reader.reads(Target))
      continue;
    --Remaining;
    OmittedCalleeMemo::Callee Local;
    auto &Read = Reader.callee(Target, Local);
    const auto *Converted = Read.conversionFor(Result);
    if (!Converted) {
      if (!Read.IncomingStackCandidate)
        Read.IncomingStackCandidate = Reader.incomingStackCandidate(Target);
      if (!*Read.IncomingStackCandidate)
        continue;
      std::optional<LowFunc> Low;
      Converted = &Reader.conversion(Target, Read, Memo != nullptr, Low);
    }
    if (auto Hint =
            incomingStackSourceHint(Image.Arch, Converted->SourceStackInputs))
      Hints.emplace(Target, std::move(*Hint));
  }
  return Hints;
}

// A linked-away weak definition has no direct callers of its own. Its KCFI
// word cannot establish a signature by itself. Take one local witness only:
// the immediately following framed function calls a second definition of
// the same type, reads both X0 and X1, and both definitions supply the pair.
bool observedTypedKernelPair(const BinaryImage &Image,
                             const PipelineResult &Result, const LowFunc &Leaf,
                             llvm::ArrayRef<MedReturnReg> Pair) {
  const auto Entry = Leaf.Entry;
  const auto End = Entry + Leaf.OriginalSize;
  if (Entry < 4 || End > InvalidVA - 4 || Image.IsRelocatable)
    return false;
  const auto *Type = Image.readVA(Entry - 4, 4);
  if (!Type || !readLE<uint32_t>(Type))
    return false;
  const auto Typed = [&](va_t Start) {
    if (!Image.isELF())
      return Image.DataInCode.contains(Start - 4);
    // In vmlinux the unwind tables and the linker-delimited replacement
    // storage prove the four-byte gap before a framed definition.
    va_t Prior = Start - 4;
    const auto &Ranges = Image.AArch64LinuxKernel->ReplacementRanges;
    const auto It =
        llvm::lower_bound(Ranges, Prior, [](const auto &Range, va_t PC) {
          return Range.second < PC;
        });
    if (It != Ranges.end() && It->second == Prior)
      Prior = It->first;
    if (Prior < 4)
      return false;
    const auto *Prev = Image.ExceptionMetadata.findFunction(Prior - 4);
    return Prev && Prev->CodeRange.End == Prior &&
           Prev->Encoding == ExceptionEncoding::DwarfFDE &&
           Prev->ParseStatus == ExceptionParseStatus::Complete;
  };
  if (!Typed(Entry))
    return false;
  auto *Memo = Result.CalleeSignatureMemo.get();
  if (Memo)
    Memo->adopt(Image, Result);
  CalleeReader Reader(Image, Result);
  if (!Reader.init())
    return false;
  const auto FrameEnd = [&](va_t Start) {
    if (Image.isELF()) {
      const auto *F = Image.ExceptionMetadata.findFunction(Start);
      if (!F || F->CodeRange.Begin != Start ||
          F->Encoding != ExceptionEncoding::DwarfFDE ||
          F->ParseStatus != ExceptionParseStatus::Complete)
        return InvalidVA;
      return F->CodeRange.End;
    }
    return Reader.metadataEnd(Start);
  };
  if (FrameEnd(Entry) != End ||
      Image.hasBytePatchIn(Entry - 4, End - Entry + 4))
    return false;
  const va_t Caller = End + 4;
  const va_t CallerEnd = FrameEnd(Caller);
  if (CallerEnd == InvalidVA || CallerEnd <= Caller ||
      Image.hasBytePatchIn(End, CallerEnd - End))
    return false;
  const auto Body = [&](va_t PC, va_t Limit) -> std::shared_ptr<const MedFunc> {
    if (!Reader.reads(PC))
      return {};
    std::optional<LowFunc> Low;
    const LowFunc &Lift = Reader.lift(PC, Low);
    if (!Lift.hasCompleteLiftCoverage() || Lift.AnalysisOnly ||
        !Lift.UnsafeIndirectBranchAddresses.empty() ||
        llvm::any_of(Lift.Blocks, [&](const LowBlock &B) {
          return B.StartAddr < PC || B.EndAddr > Limit;
        }))
      return {};
    OmittedCalleeMemo::Callee Local;
    auto &Read = Reader.callee(PC, Local);
    return Reader.conversion(PC, Read, &Read != &Local, Low).Body;
  };
  const auto Witness = Body(Caller, CallerEnd);
  if (!Witness)
    return false;
  for (const auto &Candidate : Witness->StructReturnCandidates) {
    if (Candidate.HasUnobservedFields ||
        Candidate.Fields.size() != Pair.size() ||
        !llvm::all_of(
            llvm::zip(Candidate.Fields, Pair), [](const auto &Fields) {
              const auto &[Read, Reg] = Fields;
              return Read.RegOff == Reg.RegOff && Read.Size == Reg.Size;
            }))
      continue;
    for (const auto &Block : Witness->Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.CallSiteId != Candidate.CallSiteId || Op.Opcode != NdOp::CALL ||
            !Op.NumInputs || !Op.Inputs[0].isConst() || Op.SourceCallHint)
          continue;
        const auto Target = Op.Inputs[0].ConstVal;
        if (Target < 4 || Target == Entry || Target == Caller || !Typed(Target))
          continue;
        const auto *Other = Image.readVA(Target - 4, 4);
        if (!Other || readLE<uint32_t>(Type) != readLE<uint32_t>(Other))
          continue;
        const auto Stop = FrameEnd(Target);
        if (Stop == InvalidVA || Stop <= Target ||
            Image.hasBytePatchIn(Target - 4, Stop - Target + 4))
          continue;
        const auto Selected = Body(Target, Stop);
        return Selected && !Selected->SourceParametersBound &&
               returnsStructFields(*Selected, Pair, Image.Arch,
                                   Image.abiFormat(), false);
      }
  }
  return false;
}

void confirmOmittedStructReturns(
    const BinaryImage &Image, const PipelineResult &Result,
    std::map<va_t, std::vector<MedReturnReg>> &Candidates,
    const std::set<va_t> &FirstWordObserved) {
  if (Candidates.empty())
    return;
  if (auto *Memo = Result.CalleeSignatureMemo.get())
    Memo->adopt(Image, Result);
  CalleeReader Reader(Image, Result);
  if (!Reader.init()) {
    Candidates.clear();
    return;
  }
  size_t Inspected = 0, Operations = 0;
  // Whether the routine at \p Entry returns \p Shape: from its own body, or,
  // up to \p Depth forwarders deep, as a routine that passes on what calls
  // of routines returning it gave (forwardedRecordCallees).
  // Settled proofs, by routine and the registers of the shape asked.
  using ProofKey = std::pair<va_t, std::vector<uint64_t>>;
  const auto KeyOf = [](va_t Entry, const std::vector<MedReturnReg> &Shape) {
    ProofKey Key{Entry, {}};
    for (const MedReturnReg &Field : Shape)
      Key.second.push_back(Field.RegOff << 8 | Field.Size);
    return Key;
  };
  std::map<ProofKey, bool> Settled;
  std::set<va_t> Proving;
  const std::function<bool(va_t, const std::vector<MedReturnReg> &, bool, int)>
      Prove = [&](va_t Entry, const std::vector<MedReturnReg> &Shape,
                  bool PreservedArguments, int Depth) -> bool {
    const ProofKey Key = KeyOf(Entry, Shape);
    if (const auto Known = Settled.find(Key); Known != Settled.end())
      return Known->second;
    if (Inspected >= limits::kMaxStructReturnCalleeLifts ||
        !Reader.reads(Entry) || !Proving.insert(Entry).second)
      return false;
    ++Inspected;
    bool Proven = false;
    if (auto Body = Reader.returnBody(Entry, Operations);
        Body && !Body->SourceParametersBound) {
      Proven = returnsStructFields(*Body, Shape, Image.Arch, Image.abiFormat(),
                                   PreservedArguments);
      if (!Proven && Depth > 0) {
        const std::set<va_t> Forwarded = forwardedRecordCallees(
            *Body, Shape, limits::pipeline::kStructReturnForwarderScanOps);
        Proven =
            !Forwarded.empty() &&
            llvm::all_of(Forwarded,
                         [&](va_t Callee) {
                           return Prove(Callee, Shape, PreservedArguments,
                                        Depth - 1);
                         }) &&
            returnsStructFields(*Body, Shape, Image.Arch, Image.abiFormat(),
                                PreservedArguments, &Forwarded);
      }
    }
    Proving.erase(Entry);
    Settled[Key] = Proven;
    return Proven;
  };
  for (auto It = Candidates.begin(); It != Candidates.end();) {
    if (Prove(It->first, It->second, FirstWordObserved.count(It->first) != 0,
              limits::pipeline::kStructReturnForwarderDepth))
      ++It;
    else
      It = Candidates.erase(It);
  }
}

OmittedCalleeMemo::ProbeSignature probeCalleeSignature(
    const MedFunc &Body, const BinaryImage &Img,
    const std::map<va_t, std::string> &Names, const CalleeSummaryMaps &Shared,
    std::map<va_t, int> &RegArity, std::map<va_t, int> &TotalArity,
    std::map<va_t, bool> &IsVariadic,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArguments,
    const RelocationSymbolIndex &Relocations) {
  const SummaryView View{Names,
                         RegArity,
                         TotalArity,
                         Shared.FPArity,
                         Shared.FPReturnSize,
                         Shared.FPRegs,
                         Shared.FPScalarBytes,
                         Shared.HasSret,
                         IsVariadic,
                         Shared.ConsumesVaList,
                         Shared.IntRegs,
                         Shared.VectorArguments,
                         PrototypeArguments};
  return probeSignature(
      Body, Img, Img.Arch, Names, View, RegArity, TotalArity, Shared.FPArity,
      Shared.FPReturnSize, Shared.FPRegs, Shared.FPScalarBytes, Shared.HasSret,
      IsVariadic, Shared.ConsumesVaList, Shared.IntRegs, Shared.VectorArguments,
      PointerCallees, PrototypeArguments, Relocations, /*Reads=*/nullptr);
}

bool applyCalleeProbe(va_t Entry,
                      const OmittedCalleeMemo::ProbeSignature &Probe,
                      CalleeSummaryMaps &Maps) {
  // As the fixed point reads the entry before a probe, and as a kept probe
  // leaves it (propagateForwardedCallArities).
  const int PreviousRegArity = Maps.RegArity[Entry];
  const int PreviousTotalArity = Maps.TotalArity[Entry];
  const bool PreviousVariadic =
      Maps.IsVariadic.count(Entry) != 0 && Maps.IsVariadic.at(Entry);
  if (Probe.EntryRegArity)
    Maps.RegArity[Entry] = *Probe.EntryRegArity;
  if (Probe.EntryTotalArity)
    Maps.TotalArity[Entry] = *Probe.EntryTotalArity;
  if (Probe.EntryIsVariadic)
    Maps.IsVariadic[Entry] = *Probe.EntryIsVariadic;
  return raiseForwarderSummaries(
      Entry, PreviousRegArity, PreviousTotalArity, PreviousVariadic, Probe,
      Maps.RegArity, Maps.TotalArity, Maps.FPArity, Maps.FPReturnSize,
      Maps.FPRegs, Maps.FPScalarBytes, Maps.HasSret, Maps.IsVariadic,
      Maps.IntRegs);
}

void recoverOmittedCallee(
    const MedFunc &Body, const BinaryImage &Img,
    const std::map<va_t, std::string> &Names, const CalleeSummaryMaps &Shared,
    std::map<va_t, int> &RegArity, std::map<va_t, int> &TotalArity,
    std::map<va_t, bool> &IsVariadic,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArguments,
    const RelocationSymbolIndex &Relocations,
    OmittedCalleeMemo::GlobalSignature &Into) {
  // As recoverModuleCallAbi recovers an omitted body where the target keeps
  // no frame-local leaf callees.
  static const std::set<va_t> NoLeafCallees;
  MedFunc Recovered = Body;
  recoverCallAbi(Recovered, Img.Arch, Names, &Img, &RegArity, &TotalArity,
                 &Shared.FPArity, &Shared.FPReturnSize, &Shared.FPRegs,
                 &Shared.HasSret, &IsVariadic, &Shared.ConsumesVaList,
                 &NoLeafCallees, &Shared.IntRegs, &Shared.VectorArguments,
                 &PointerCallees, &PrototypeArguments, &Relocations,
                 /*Keys=*/nullptr, &Shared.FPScalarBytes);
  Into.Parameters = Recovered.Params.size();
  Into.RecoveredVariadic = Recovered.IsVariadic;
  Into.SourceParametersBound = Recovered.SourceParametersBound;
  Into.Changed = signatureChange(Recovered, Body);
  Into.EntryRegArity = valueAt(RegArity, Body.Entry);
  Into.EntryTotalArity = valueAt(TotalArity, Body.Entry);
  Into.EntryIsVariadic = valueAt(IsVariadic, Body.Entry);
}

void visitOmittedReturnBodies(const BinaryImage &Img,
                              const PipelineResult &Result,
                              std::set<va_t> Targets,
                              llvm::function_ref<void(const MedFunc &)> Visit) {
  if (Targets.empty() || Img.IsRelocatable)
    return;
  if (Result.OmittedCallees)
    for (const auto &Body : Result.OmittedCallees->Bodies)
      if (Targets.erase(Body->Entry))
        Visit(*Body);
  if (Targets.empty())
    return;
  if (auto *Memo = Result.CalleeSignatureMemo.get())
    Memo->adopt(Img, Result);
  CalleeReader Reader(Img, Result);
  if (!Reader.init())
    return;
  size_t Operations = 0, Remaining = limits::pipeline::kOmittedTailResultReads;
  for (va_t Target : Targets) {
    if (!Remaining)
      break;
    if (!Reader.reads(Target))
      continue;
    --Remaining;
    if (auto Body = Reader.returnBody(Target, Operations))
      Visit(*Body);
  }
}

void visitOmittedCallSignatureBodies(
    const BinaryImage &Img, const PipelineResult &Result,
    llvm::ArrayRef<va_t> Entries,
    llvm::function_ref<void(const LowFunc &)> Visit,
    OmittedCalleeOrigin Origin) {
  if (Img.IsRelocatable)
    return;
  if (OmittedCalleeMemo *Memo = Result.CalleeSignatureMemo.get())
    Memo->adopt(Img, Result);
  CalleeReader Reader(Img, Result);
  if (!Reader.init())
    return;
  for (va_t Entry : Entries) {
    if (!Reader.reads(Entry, Origin))
      continue;
    std::optional<LowFunc> Storage;
    const LowFunc &Body = Reader.lift(Entry, Storage);
    if (Body.hasCompleteLiftCoverage() &&
        Body.UnsafeIndirectBranchAddresses.empty() && !Body.AnalysisOnly)
      Visit(Body);
  }
}

AnalysisCacheWarmup warmOmittedCallees(const BinaryImage &Img,
                                       const PipelineResult &Summaries,
                                       llvm::ArrayRef<va_t> Functions) {
  AnalysisCacheWarmup Warmup;
  OmittedCalleeMemo *Memo = Summaries.CalleeSignatureMemo.get();
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  if (!Memo || !needsCallSignatureRecovery(Convention) || Img.IsRelocatable)
    return Warmup;
  Memo->adopt(Img, Summaries);
  CalleeReader Reader(Img, Summaries);
  if (!Reader.init())
    return Warmup;
  // Warming fills three quarters of the memo, and leaves the rest to the
  // callees selections read: bodies past it would only push those out.
  const size_t WarmedBytes = Memo->maxBytes() / 4 * 3;
  // Optional warming converts small bodies. A selected caller can demand a
  // larger signature under the ordinary function-work bound (conversion).
  constexpr size_t MaxWarmedOperations =
      static_cast<size_t>(limits::kMaxSSANodes);
  for (const va_t Target : Functions) {
    if (!Reader.reads(Target))
      continue;
    if (Memo->bytes() >= WarmedBytes) {
      Warmup.Full = true;
      break;
    }
    OmittedCalleeMemo::Callee &Read = *Memo->find(Target);
    std::optional<LowFunc> Low;
    Reader.readLift(Target, Read, Low);
    if (Read.BlockOps &&
        std::accumulate(Read.BlockOps->begin(), Read.BlockOps->end(),
                        size_t{0}) <= MaxWarmedOperations)
      (void)Reader.conversion(Target, Read, /*Kept=*/true, Low);
    ++Warmup.Prepared;
  }
  return Warmup;
}

AnalysisCacheWarmup prefillOmittedCallees(const BinaryImage &Img,
                                          const PipelineResult &Summaries,
                                          llvm::ArrayRef<va_t> Functions) {
  AnalysisCacheWarmup Warmup;
  OmittedCalleeMemo *Memo = Summaries.CalleeSignatureMemo.get();
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  if (!Memo || !needsCallSignatureRecovery(Convention) || Img.IsRelocatable)
    return Warmup;
  Memo->adopt(Img, Summaries);
  CalleeReader Reader(Img, Summaries);
  if (!Reader.init())
    return Warmup;
  // As warming: three quarters of the memo, the rest left to the callees
  // runs read.
  const size_t WarmedBytes = Memo->maxBytes() / 4 * 3;
  std::vector<va_t> Next;
  for (size_t At = 0; At < Functions.size();) {
    if (Memo->bytes() >= WarmedBytes) {
      Warmup.Full = true;
      break;
    }
    Next.clear();
    for (; At < Functions.size() &&
           Next.size() < limits::pipeline::kPipelineCallAbiCalleeReadAhead;
         ++At)
      if (Reader.reads(Functions[At]))
        Next.push_back(Functions[At]);
    std::vector<CalleeReader::Ahead> Computed =
        Reader.readAhead(Next, Reader.keeps());
    for (size_t Position = 0; Position < Next.size(); ++Position) {
      const va_t Target = Next[Position];
      CalleeReader::Ahead *Ahead =
          Computed.empty() ? nullptr : &Computed[Position];
      OmittedCalleeMemo::Callee Local;
      OmittedCalleeMemo::Callee &Read = Reader.callee(Target, Local);
      std::optional<LowFunc> Low;
      Reader.readLift(Target, Read, Low, Ahead);
      if (!Read.BlockOps)
        continue;
      const OmittedCalleeMemo::Conversion &Converted =
          Reader.conversion(Target, Read, &Read != &Local, Low, Ahead);
      ++Warmup.Prepared;
      // A kept body that source stack preparation may follow is prepared as
      // the first run following it would prepare it, which reads only the
      // body and the image: runs then start from the prepared body.
      if (&Read != &Local && Converted.Body && Converted.SourceStack &&
          Converted.SourceStack->Candidate && !Converted.Prepared)
        if (OmittedCalleeMemo::Conversion *Held =
                Memo->conversionOf(*Converted.Body))
          Memo->keepPrepared(
              *Held, prepareSourceStackBody(*Converted.Body, Img,
                                            /*KeepPrologueSaves=*/false));
    }
  }
  return Warmup;
}

const OmittedCalleeBodies &omittedCalleeBodies(const BinaryImage &Img,
                                               PipelineResult &Result,
                                               bool SourceDeclarations,
                                               bool SourceParameterReads,
                                               llvm::ArrayRef<va_t> Floating) {
  std::vector<va_t> Functions;
  for (const MedFunc &F : Result.MedFuncs)
    Functions.push_back(F.Entry);
  const OmittedCalleeBodies *Held = Result.OmittedCallees.get();
  if (!Held || Held->Functions != Functions ||
      Held->IncludesSourceDeclarations != SourceDeclarations ||
      Held->IncludesSourceParameterReads != SourceParameterReads ||
      !llvm::all_of(Floating, [&](va_t Callee) {
        return Held->FloatResults.count(Callee);
      })) {
    OmittedCalleeBodies Omitted;
    // What the functions' calls settled of a callee's result holds however
    // its body is read again.
    if (Held && Held->Functions == Functions)
      Omitted.FloatResults = Held->FloatResults;
    for (const va_t Callee : Floating)
      Omitted.FloatResults.emplace(Callee, 0);
    Omitted.Functions = std::move(Functions);
    Omitted.IncludesSourceDeclarations = SourceDeclarations;
    Omitted.IncludesSourceParameterReads = SourceParameterReads;
    Omitted.Bodies = omittedDirectCalleeSignatures(
        Img, Result, SourceDeclarations, SourceParameterReads, Omitted);
    Result.OmittedCallees =
        std::make_shared<const OmittedCalleeBodies>(std::move(Omitted));
  }
  return *Result.OmittedCallees;
}

static MedBlock *callBlock(MedFunc &F, int Id) {
  if (size_t(Id) < F.Blocks.size() && F.Blocks[Id].Id == Id)
    return &F.Blocks[Id];
  auto I =
      llvm::find_if(F.Blocks, [&](const MedBlock &B) { return B.Id == Id; });
  return I == F.Blocks.end() ? nullptr : &*I;
}

// A pointer formal proves the constant coming into the join, not every
// occurrence of that number. To bind a second occurrence in a cache store,
// require that the other edge supplies the word read from the same slot.
static MedVar *cachedPointerStore(const BinaryImage &Img, MedFunc &F,
                                  const MedBlock &Join, const PhiNode &Phi,
                                  unsigned I) {
  const auto &[InitId, Default] = Phi.Args[I];
  const auto &[ReadId, Value] = Phi.Args[1 - I];
  auto *Init = callBlock(F, InitId);
  if (!Init || Init->Preds.size() != 1 || Init->Preds.front() != ReadId ||
      Init->Succs.size() != 1 || Init->Succs.front() != Join.Id)
    return nullptr;
  // A RIP-relative memory operand can still have the instruction's
  // address COPY. Match the full operand, not the temporary number.
  auto SlotAddress = [](const MedBlock &B, const MedOp &Mem) -> const MedVar & {
    const auto &Addr = Mem.Inputs[0];
    if (Addr.isConst() || &Mem == B.Ops.data())
      return Addr;
    const auto &Copy = *(&Mem - 1);
    if (!Copy.Dead && Copy.Addr == Mem.Addr && Copy.Opcode == NdOp::COPY &&
        Copy.Output == Addr && Copy.Inputs[0].Size == Addr.Size)
      return Copy.Inputs[0];
    return Addr;
  };
  MedVar *Stored = nullptr;
  const MedVar *Slot = nullptr;
  for (auto &Op : Init->Ops) {
    if (Op.Dead || Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::BRANCH)
      continue;
    if (Stored || Op.Opcode != NdOp::STORE || Op.Inputs[1] != Default)
      return nullptr;
    Slot = &SlotAddress(*Init, Op);
    if (!Slot->isConst() || !isExactAddressProvenance(Slot->Provenance) ||
        isCodeAddressProvenance(Slot->Provenance))
      return nullptr;
    const auto *Segment = Img.getSegmentFor(Slot->ConstVal);
    if (!Segment || !Segment->isWritable() ||
        !Segment->contains(Slot->ConstVal + Default.Size - 1))
      return nullptr;
    Stored = &Op.Inputs[1];
  }
  const auto *Read = callBlock(F, ReadId);
  if (!Stored || !Read)
    return nullptr;
  auto Source = Value;
  for (const auto &Op : llvm::reverse(Read->Ops)) {
    if (Op.Dead || Op.Output != Source)
      continue;
    if (Op.Opcode == NdOp::COPY && Op.Inputs[0].Size == Default.Size) {
      Source = Op.Inputs[0];
      continue;
    }
    if (Op.Opcode == NdOp::LOAD && Op.Output.Size == Default.Size &&
        SlotAddress(*Read, Op) == *Slot)
      return Stored;
    break;
  }
  return nullptr;
}

// Search the argument setup once, rather than rescanning a block for
// every formal. Register allocation can schedule unrelated instructions
// between a conditional move and the consuming call.
static void collectPointerDefaults(MedBlock &B, size_t Index, unsigned Word,
                                   llvm::SmallVectorImpl<MedOp *> &Selects) {
  for (auto &Op :
       llvm::reverse(llvm::MutableArrayRef<MedOp>(B.Ops).take_front(Index))) {
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode == NdOp::SELECT && Op.Output.Size == Word &&
        Op.Inputs[1].Size == Word && Op.Inputs[2].Size == Word &&
        Op.Inputs[1].isConst() != Op.Inputs[2].isConst())
      Selects.push_back(&Op);
  }
}

// A linked kernel can encode a pointer to static data as a plain
// immediate. Relocate that occurrence only: the same number in an integer
// argument is not a pointer. Query the CU index once for the whole selection.
void bindKernelPointerArguments(const BinaryImage &Img, PipelineResult &Result,
                                const CalleeSummaryMaps *Maps) {
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || !Img.X86LinuxSites ||
      !Img.LoadsAtLinkAddress || Img.IsRelocatable)
    return;

  const bool Debug = Img.hasSection(".debug_aranges");
  const bool Cursors =
      !Img.X86LinuxSites->CodeRelocations.empty() &&
      (!Maps || (Result.OmittedCallees &&
                 Result.OmittedCallees->IncludesSourceParameterReads));
  if (!Debug && !Cursors)
    return;

  // A complete SysV register summary can omit the callee altogether.
  // Read only the signature body of a verified endpoint pair, never a
  // second batch of call recovery or an inferred function boundary.
  std::unique_ptr<CalleeReader> Reader;
  std::map<va_t, std::shared_ptr<const MedFunc>> ReadBodies;
  const auto CursorBody = [&](va_t Target) -> const MedFunc * {
    auto [It, Inserted] = ReadBodies.try_emplace(Target);
    if (!Inserted)
      return It->second.get();
    if (Result.OmittedCallees)
      for (const auto &B : Result.OmittedCallees->Bodies)
        if (B->Entry == Target) {
          It->second = B;
          return B.get();
        }
    if (!Reader) {
      if (auto *Memo = Result.CalleeSignatureMemo.get())
        Memo->adopt(Img, Result);
      Reader = std::make_unique<CalleeReader>(Img, Result);
      if (!Reader->init()) {
        Reader.reset();
        return nullptr;
      }
    }
    if (!Reader->reads(Target))
      return nullptr;
    OmittedCalleeMemo::Callee Local;
    auto &Read = Reader->callee(Target, Local);
    std::optional<LowFunc> Low;
    Reader->readLift(Target, Read, Low);
    if (Read.BlockOps)
      It->second = Reader->conversion(Target, Read, &Read != &Local, Low).Body;
    return It->second.get();
  };
  struct Site {
    va_t Target;
    size_t Arity, Index;
    MedVar *Arg, *Operand;
    bool IndirectValue;
  };
  llvm::SmallVector<Site, 8> Sites;
  llvm::SmallVector<va_t, 8> Entries;
  const auto Word = Img.getPointerSize();
  auto Collect = [&](MedFunc &F, MedBlock &B, size_t Index, MedCallInfo *CI) {
    auto &Op = B.Ops[Index];
    if (Op.Opcode != NdOp::CALL || Op.Dead || Op.SourceCallHint ||
        !Op.NumInputs || !Op.Inputs[0].isConst())
      return;
    const auto Target = Op.Inputs[0].ConstVal;
    auto Inputs = llvm::MutableArrayRef<MedVar>(Op.Inputs)
                      .take_front(Op.NumInputs)
                      .drop_front();
    auto Args = CI ? llvm::MutableArrayRef<MedVar>(CI->Args) : Inputs;
    if (CI && CI->TargetAddr != Target)
      return;
    // A summarized call can publish just the register prefix. CallInfo
    // appends its recovered stack arguments. Admit that split only when
    // both the prefix and the full positional arity agree with the summary.
    if (CI && !Inputs.empty() && Inputs.size() != Args.size() &&
        (Inputs.size() > Args.size() ||
         CI->IntegerRegisterArgCount != int(Inputs.size()) ||
         Op.CalleeRegisterArgs != CI->IntegerRegisterArgCount ||
         Op.CalleeStackArgs != int(Args.size()) ||
         !llvm::equal(Inputs, Args.take_front(Inputs.size()))))
      return;

    if (Cursors && F.Blocks.size() == 1 && !F.SkippedSSA && Args.size() >= 2 &&
        !Result.CallUserPrototypes.count(Target)) {
      const size_t Pos = &F - Result.MedFuncs.data();
      if (Pos < Result.LowFuncs.size()) {
        const auto &Low = Result.LowFuncs[Pos];
        if (Low.Entry == F.Entry && Low.Blocks.size() == 1 &&
            Low.hasCompleteLiftCoverage() &&
            Low.UnsafeIndirectBranchAddresses.empty())
          bindX86LinuxCursorArguments(Img, Low.Blocks.front(), Op, CI, Args,
                                      CursorBody);
      }
    }
    if (!Debug)
      return;
    llvm::SmallVector<MedOp *, 2> Selects;
    if (!F.SkippedSSA && llvm::any_of(Args, [&](const MedVar &V) {
          return !V.isConst() && V.Size == Word;
        }))
      collectPointerDefaults(B, Index, Word, Selects);
    auto Record = [&](size_t I, MedVar &Arg, MedVar *Operand = nullptr) {
      if (!Arg.ConstVal ||
          Arg.Provenance != ConstantAddressProvenance::Unknown ||
          Arg.AddressOwnerVA != InvalidVA || !Img.isDataAddress(Arg.ConstVal) ||
          Result.CallUserPrototypes.count(Target))
        return;
      // A pointer formal can be __percpu. Its zero-based template symbol
      // denotes an offset for this_cpu_ptr, not a flat image address.
      // Lock-class keys in ordinary writable storage, on the other hand,
      // are addresses. Require an exact object rather than a field guess.
      if (!isX86LinuxLogData(Img, Arg.ConstVal, 1)) {
        if (isLinkedPerCpuOffset(Img, Arg.ConstVal))
          return;
        const auto *S = Img.findSymbolAt(Arg.ConstVal);
        if (!S || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
            S->Origin != NameOrigin::Stated)
          return;
      }
      Sites.push_back(
          {Target, Args.size(), I, &Arg, Operand, !Args[I].isConst()});
      Entries.push_back(Target);
    };
    auto Selected = [&](size_t I, const MedVar &Value,
                        llvm::ArrayRef<MedOp *> Choices) {
      for (auto *Choice : Choices)
        if (Choice->Output == Value) {
          auto &Arms = Choice->Inputs;
          Record(I, Arms[1].isConst() ? Arms[1] : Arms[2]);
          return true;
        }
      return false;
    };
    llvm::SmallVector<MedOp *, 2> Incoming;
    bool VisitedEdges = false;
    for (size_t I = 0; I < Args.size(); ++I) {
      auto &Arg = Args[I];
      auto *Input = I < Inputs.size() ? &Inputs[I] : nullptr;
      if (Arg.Size != Word || (Input && *Input != Arg))
        continue;
      if (Arg.isConst()) {
        Record(I, Arg, CI ? Input : nullptr);
        continue;
      }
      if (F.SkippedSSA || Selected(I, Arg, Selects) || B.Preds.size() < 2)
        continue;
      auto Phi = llvm::find_if(B.Phis, [&](const PhiNode &P) {
        return P.Output == Arg && P.Output.Size == Word;
      });
      if (Phi == B.Phis.end() || Phi->ExceptionalEntry ||
          Phi->Args.size() != B.Preds.size() ||
          !llvm::all_of(Phi->Args,
                        [&](const auto &A) { return A.second.Size == Word; }) ||
          llvm::all_of(Phi->Args,
                       [](const auto &A) { return A.second.isConst(); }))
        continue;
      // A null fallback can be selected independently on several edges.
      // Only follow the SSA inputs of the consumed PHI. Scan predecessor
      // tails once per call; don't walk the whole graph for each argument.
      if (!VisitedEdges) {
        for (int Id : B.Preds)
          if (auto *Pred = callBlock(F, Id))
            collectPointerDefaults(*Pred, Pred->Ops.size(), Word, Incoming);
        VisitedEdges = true;
      }
      for (auto [K, Edge] : llvm::enumerate(Phi->Args)) {
        auto &Value = Edge.second;
        if (!Value.isConst()) {
          Selected(I, Value, Incoming);
          continue;
        }
        auto *Slot = Phi->Args.size() == 2
                         ? cachedPointerStore(Img, F, B, *Phi, K)
                         : nullptr;
        Record(I, Value, Slot);
      }
    }
  };
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  for (auto &F : Result.MedFuncs) {
    if (!Maps) {
      // The direct HighC path already has the final SysV arguments and
      // doesn't construct CallInfos. Don't trigger a second ABI recovery.
      for (auto &B : F.Blocks)
        for (auto [Index, Op] : llvm::enumerate(B.Ops))
          if (Op.Opcode == NdOp::CALL && Op.NumInputs > 1 &&
              !Op.ExactArguments && !Op.ScalarCallSignature &&
              Op.CalleeVectorArgs <= 0 && !Op.X87ArgumentInput &&
              Op.CalleeVariadicFrom < 0 && Op.CalleeVariadicRegisterFrom < 0)
            Collect(F, B, Index, nullptr);
      continue;
    }
    // A local regparm call may have only a target in MedIR. Its arguments
    // arrive here, after SSA. Bind literal slices before Collect saves any
    // pointers into the operation vectors that the new offsets can grow.
    const LowFunc *Original = nullptr;
    if (Img.Arch == Arch::X86 && F.CallInfos.size() >= 2 && !F.SkippedSSA &&
        !Img.X86LinuxSites->CodeRelocations.empty()) {
      const auto Pos = size_t(&F - Result.MedFuncs.data());
      if (Pos < Result.LowFuncs.size() &&
          Result.LowFuncs[Pos].Entry == F.Entry &&
          Result.LowFuncs[Pos].hasCompleteLiftCoverage() &&
          Result.LowFuncs[Pos].UnsafeIndirectBranchAddresses.empty())
        Original = &Result.LowFuncs[Pos];
    }
    llvm::SmallVector<std::pair<MedBlock *, MedCallInfo *>, 4> Pending;
    for (auto &CI : F.CallInfos) {
      if (CI.IsIndirect || CI.SourceCallHint || CI.VarArgFixedCount >= 0 ||
          CI.FloatingRegisterArgCount > 0)
        continue;
      auto *B = callBlock(F, CI.BlockId);
      if (!B || size_t(CI.OpIdx) >= B->Ops.size())
        continue;
      // Local i386 calls use the alternate (regparm) bank even when
      // the callee wasn't selected. Don't assume a custom order.
      if (CI.ArgumentsInCalleeRegisterOrder) {
        if (Img.Arch != Arch::X86 || !Convention)
          continue;
        const auto &Bank = Convention->AlternateRegisterOrder;
        if (size_t(CI.IntegerRegisterArgCount) !=
            std::min(Bank.size(), CI.Args.size()))
          continue;
        if (auto R = Maps->IntRegs.find(CI.TargetAddr);
            R != Maps->IntRegs.end() && !R->second.empty() &&
            !llvm::equal(R->second, Bank))
          continue;
      }
      if (!Original)
        Collect(F, *B, CI.OpIdx, &CI);
      else if (!Result.CallUserPrototypes.count(CI.TargetAddr))
        Pending.emplace_back(B, &CI);
    }
    if (Original) {
      bindI386LinuxLiteralSlices(Img, *Original, F, Pending);
      for (const auto &[B, CI] : Pending)
        Collect(F, *B, CI->OpIdx, CI);
    }
  }
  if (Sites.empty())
    return;
  llvm::sort(Entries);
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());
  const auto Positions =
      DWARFDebugContext::embeddedWordPointerParameters(Img, Entries);
  for (auto [Target, Arity, Index, Arg, Operand, IndirectValue] : Sites) {
    const auto It = Positions.find(Target);
    if (It == Positions.end() || It->second.size() != Arity)
      continue;
    if (It->second[Index]) {
      Arg->Provenance = ConstantAddressProvenance::DataAddress;
      Arg->AddressOwnerVA = Arg->ConstVal;
    } else if (IndirectValue) {
      continue;
    } else {
      // Do not let value-based image heuristics turn an integer with
      // the same bits into a second pointer in the LLVM projection.
      Arg->Provenance = ConstantAddressProvenance::Scalar;
    }
    if (Operand)
      *Operand = *Arg;
  }
}

// A missing return proof leaves a native body out of both C projections.
// Its original entry can still read register arguments before it writes
// them. Keep this lower bound independent of the complete signatures. It
// cannot close a variadic call or prove an outgoing stack area private.
std::map<va_t, CalleeEntryRegisters>
mipsEntryRegisterReads(const BinaryImage &Image, const PipelineResult &Result,
                       std::set<va_t> Missing, const DebugContext *Debug,
                       llvm::function_ref<bool(const LowFunc &)> Accept) {
  std::map<va_t, CalleeEntryRegisters> Reads;
  if ((!isMIPSN32(Image.Arch) && !isMIPSN64(Image.Arch)) ||
      !mips::hasClassicProcedureMode(Image))
    return Reads;
  const auto Excluded = [&](va_t Entry) {
    return Result.CallPrototypeArguments.count(Entry) ||
           Result.CallUserPrototypes.count(Entry) ||
           Image.findImportAt(Entry) || Image.isImportStubAt(Entry) ||
           Image.functionHasBytePatch(Entry);
  };
  std::erase_if(Missing, Excluded);
  if (Missing.empty())
    return Reads;
  std::optional<MIPSImportBindings> Imports;
  std::map<va_t, MIPSForwardedRegisters> Forwarded;
  std::set<va_t> Extra;
  const auto Note = [&](const LowFunc &Low, bool Omitted, bool Follow) {
    if (Accept && !Accept(Low))
      return;
    const auto OriginalSignature =
        [&](va_t Slot) -> const FloatingCallArguments * {
      if (Result.CallUserPrototypes.count(Slot) ||
          importOwnRoutine(Image, &Result.CallArgumentSources.get(), Slot))
        return nullptr;
      const auto &Known = Result.CallEntryFloatingArguments.get();
      if (auto It = Known.find(Slot); It != Known.end())
        return &It->second;
      if (!Omitted)
        return nullptr;
      // A selection with only local calls may lack the omitted body's
      // imports. Keep those declarations local to this scan.
      if (!Imports)
        Imports = omittedMIPSImports(Image, Result, Debug);
      auto It = Imports->Signatures.find(Slot);
      if (It == Imports->Signatures.end() ||
          Imports->UserPrototypes.contains(Slot))
        return nullptr;
      return &It->second;
    };
    MIPSForwardedRegisters Direct;
    auto Evidence = mipsCalleeEntryRegisters(Image, Low, OriginalSignature,
                                             Follow ? &Direct : nullptr);
    if (Direct.Slots.any()) {
      Forwarded.emplace(Low.Entry, Direct);
      // Only an omitted wrapper can introduce a second omitted target
      // that the selected callers did not already request.
      if (Omitted && !Missing.contains(Direct.Target) &&
          !Reads.contains(Direct.Target) && !Excluded(Direct.Target))
        Extra.insert(Direct.Target);
    }
    if (Evidence.ReadPrefix || Evidence.Unread.any())
      Reads.emplace(Low.Entry, Evidence);
  };
  for (const auto &Body : Result.LowFuncs)
    if (Missing.erase(Body.Entry))
      Note(Body, /*Omitted=*/false, /*Follow=*/true);
  const auto VisitOmitted = [&](const std::set<va_t> &Pending, bool Follow) {
    if (Pending.empty())
      return;
    const std::vector<va_t> Entries(Pending.begin(), Pending.end());
    visitOmittedCallSignatureBodies(
        Image, Result, Entries,
        [&](const LowFunc &Low) { Note(Low, /*Omitted=*/true, Follow); });
  };
  VisitOmitted(Missing, /*Follow=*/true);
  if (!Extra.empty()) {
    for (const auto &Body : Result.LowFuncs)
      Extra.erase(Body.Entry);
    VisitOmitted(Extra, /*Follow=*/false);
  }

  // Intersect with independent facts before publishing any refinements.
  // A recursive edge must never prove itself, even through another body.
  for (auto &[Entry, Direct] : Forwarded) {
    auto It = Reads.find(Direct.Target);
    if (It == Reads.end())
      Direct.Slots.reset();
    else
      Direct.Slots &= It->second.Unread;
  }
  for (va_t Entry : Extra)
    Reads.erase(Entry);
  for (const auto &[Entry, Direct] : Forwarded)
    if (Direct.Slots.any())
      Reads[Entry].Unread |= Direct.Slots;
  return Reads;
}

void recoverModuleCallAbi(const BinaryImage &Img, PipelineResult &Result,
                          const std::map<va_t, std::string> &AllFuncNames,
                          bool SourceDeclarations, bool SourceParameterReads,
                          const DebugContext *Dbg,
                          llvm::ArrayRef<DeferredPairTail> PairTails) {
  Result.OmittedCalleeDeclarations.clear();
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  CalleeSummaryMaps Maps;
  auto &CalleeRegArity = Maps.RegArity;
  auto &CalleeTotalArity = Maps.TotalArity;
  auto &CalleeFPArity = Maps.FPArity;
  auto &CalleeFPRegs = Maps.FPRegs;
  auto &CalleeFPScalarBytes = Maps.FPScalarBytes;
  auto &CalleeFPReturnSize = Maps.FPReturnSize;
  auto &CalleeHasSret = Maps.HasSret;
  auto &CalleeIsVariadic = Maps.IsVariadic;
  auto &VectorArgumentCallees = Maps.VectorArguments;
  auto &CalleeConsumesVaList = Maps.ConsumesVaList;
  auto &CalleeIntRegs = Maps.IntRegs;
  // The memo of the image's callees, where the run shares one, keeps the
  // image's function-pointer variables and the probes of its bodies.
  OmittedCalleeMemo *Memo = Result.CalleeSignatureMemo.get();
  if (Memo)
    Memo->adopt(Img, Result);
  // The passes before recovery read the kept bodies in place.
  const OmittedCalleeBodies &OmittedBodies = omittedCalleeBodies(
      Img, Result, SourceDeclarations, SourceParameterReads);
  const std::vector<std::shared_ptr<const MedFunc>> &OmittedCallees =
      OmittedBodies.Bodies;
  // What a call through each function-pointer variable passes on.
  std::map<va_t, PointerVariableCallee> OwnPointerCallees;
  if (!Memo)
    OwnPointerCallees = collectPointerVariableCallees(Img);
  const std::map<va_t, PointerVariableCallee> &PointerCallees =
      Memo ? Memo->pointerCallees() : OwnPointerCallees;
  // The relocation that names each call's callee, where one does.
  const RelocationSymbolIndex RelocationSymbols(Img);
  std::vector<const MedFunc *> SignatureBodies;
  for (const MedFunc &F : Result.MedFuncs)
    SignatureBodies.push_back(&F);
  for (const auto &F : OmittedCallees)
    SignatureBodies.push_back(F.get());
  // The callees whose own recovery found every argument on the stack (Go
  // before its internal ABI): their calls pass them there, and no word of
  // the results of one the run leaves out
  // (PipelineResult::GoStackArgumentWords).
  std::map<va_t, int> StackArgumentCallees;
  for (const MedFunc *MF : SignatureBodies)
    if (MF->StackArgumentsOnly) {
      const auto Arguments = Result.GoStackArgumentWords.find(MF->Entry);
      StackArgumentCallees.emplace(
          MF->Entry, Arguments == Result.GoStackArgumentWords.end()
                         ? -1
                         : Arguments->second);
    }
  // The memo's conversions of the omitted bodies, which keep their forwarder
  // probes.
  std::vector<OmittedCalleeMemo::Conversion *> KeptBodies(
      Result.MedFuncs.size());
  for (const auto &F : OmittedCallees)
    KeptBodies.push_back(Memo ? Memo->conversionOf(*F) : nullptr);
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const int RegisterWords =
      static_cast<int>(TRI.integerParamRegs(Img.abiFormat()).size());
  bool KernelStackTail = false;
  for (size_t I = 0; I < SignatureBodies.size(); ++I) {
    const MedFunc &MF = *SignatureBodies[I];
    std::optional<OmittedCalleeMemo::CalleeSummary> Own;
    const OmittedCalleeMemo::CalleeSummary &Summary =
        KeptBodies[I] && KeptBodies[I]->Summary
            ? *KeptBodies[I]->Summary
            : Own.emplace(summarizeCallee(MF, Img));
    Maps.note(MF.Entry, Summary);
    KernelStackTail |=
        Img.AArch64LinuxKernel && Summary.TotalArity > RegisterWords;
  }
  std::set<va_t> NativeTargets;
  if (isMIPSN32(Img.Arch) || isMIPSN64(Img.Arch))
    for (const auto *Body : SignatureBodies)
      for (const auto Entry : directCallTargets(*Body))
        if (!CalleeRegArity.contains(Entry))
          NativeTargets.insert(Entry);
  const auto EntryReads =
      mipsEntryRegisterReads(Img, Result, std::move(NativeTargets), Dbg);
  const auto *EntryEvidence = EntryReads.empty() ? nullptr : &EntryReads;
  // A body whose call reads this run's entry evidence needs a fresh probe.
  if (EntryEvidence)
    for (size_t I = Result.MedFuncs.size(); I < SignatureBodies.size(); ++I)
      if (KeptBodies[I] &&
          llvm::any_of(directCallTargets(*SignatureBodies[I]),
                       [&](va_t K) { return EntryReads.contains(K); }))
        KeptBodies[I] = nullptr;
  // What the calls to a callee showed of its result outranks what its body
  // shows alone, or passes on.
  const auto FloatResults = omittedFloatResults(Img, Result, OmittedBodies);
  const auto SettleFloatResults = [&] {
    for (const auto &[Entry, Bytes] : FloatResults)
      CalleeFPReturnSize[Entry] = Bytes;
  };
  SettleFloatResults();

  // A pure tail-call forwarder `T f(args){return g(args);}` lowers at -O2 to a
  // lone `b g`.  It carries its incoming arguments straight into the call, so
  // it has no parameters of its own here and the per-function FP arity above is
  // 0. Inherit the callee g's scalar-FP return type and FP argument arity for
  // such a forwarder so (a) the function's return type is floating-point
  // (recoverCallAbi rewires the tail call's result register to the FP return
  // register) and (b) a CALLER of it recovers the forwarded FP arguments
  // instead of padding 0.0.  The callee g is a libc import (signature from
  // libcArity) or an intra-module function (signature from its recovered
  // MedFunc).  Gated to a genuine forwarder whose FP argument registers are
  // live-in (never written), so a function that locally computes the callee's
  // FP arguments is left untouched.
  // The callees whose entry summaries the forwarder rule below writes.
  std::set<va_t> ForwardedCallees, KernelFrameLeaves;
  {
    const auto FPParamRegs = TRI.floatingParamRegs(Img.abiFormat());
    std::map<va_t, const MedFunc *> ByEntry;
    std::set<va_t> Ambiguous;
    for (const MedFunc *MF : SignatureBodies)
      if (!ByEntry.insert_or_assign(MF->Entry, MF).second && KernelStackTail)
        Ambiguous.insert(MF->Entry);
    // A narrow write after a call can still leave bytes from the word
    // set on the incoming edges. Check only those intervening callees,
    // including omitted bodies already in this run's signature index.
    if (KernelStackTail) {
      std::set<va_t> Checked;
      for (const auto &F : Result.MedFuncs)
        for (const auto &B : F.Blocks) {
          if (B.Preds.empty())
            continue;
          va_t Prior = InvalidVA;
          bool Partial = false;
          for (const auto &Op : B.Ops) {
            if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
                Op.Inputs[1].Size < TRI.PointerSize)
              Partial = true;
            if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                !Op.Inputs[0].isConst())
              continue;
            const auto Target = Op.Inputs[0].ConstVal;
            if (Partial && Prior != InvalidVA) {
              const auto Tail = CalleeTotalArity.find(Target);
              if (Tail != CalleeTotalArity.end() &&
                  Tail->second > RegisterWords &&
                  Checked.insert(Prior).second && !Ambiguous.contains(Prior)) {
                const auto Body = ByEntry.find(Prior);
                if (Body != ByEntry.end() &&
                    Body->second->CompleteLiftCoverage &&
                    !Body->second->SkippedSSA && !Body->second->AnalysisOnly &&
                    !Img.functionHasBytePatch(Prior) &&
                    med_calling_conv_detail::frameLocalLeaf(*Body->second, TRI))
                  KernelFrameLeaves.insert(Prior);
              }
            }
            Prior = Target;
            Partial = false;
          }
        }
    }
    if (!FPParamRegs.empty())
      for (auto &MF : Result.MedFuncs) {
        // Only a pure forwarder, which has no parameters of its own recovered
        // yet (its incoming arguments flow straight into the tail call).
        if (!MF.Params.empty())
          continue;
        const MedOp *CallOp = nullptr;
        for (const auto &Blk : MF.Blocks) {
          for (size_t I = 0; I + 1 < Blk.Ops.size(); ++I) {
            const auto &Op = Blk.Ops[I];
            if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
                !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Reg)
              continue;
            const auto &Ret = Blk.Ops[I + 1];
            if (Ret.Opcode == NdOp::RETURN && Ret.NumInputs >= 1 &&
                Ret.Inputs[0].Kind == MedVar::Reg &&
                Ret.Inputs[0].RegOff == Op.Output.RegOff) {
              CallOp = &Op;
              break;
            }
          }
          if (CallOp)
            break;
        }
        if (!CallOp)
          continue;
        va_t Target = CallOp->Inputs[0].ConstVal;
        // Resolve the callee's integer + FP argument counts and scalar-FP
        // return width (libc import via libcArity, intra-module via its
        // recovered MedFunc).  All three must reach the forwarder's signature,
        // or a caller misassembles the forwarded arguments (a mixed `double
        // f(int n,double x) {return g(n,x);}` with only the FP arity propagated
        // would disagree with its own declared int+FP signature).
        int IntArgs = 0, FpArgs = 0;
        uint16_t FpRetSize = 0; // 0 = callee does not return a scalar FP value
        if (const Import *Imp = Img.findImportAt(Target)) {
          if (auto Sig = libc::libcArityForSymbol(
                  Imp->Name, libc::libcVariantOf(Img),
                  getTargetRegInfo(Img.Arch).PointerSize)) {
            if (!Sig->FpRetComplex) {
              IntArgs = Sig->IntArgs;
              FpArgs = Sig->FpArgs;
              FpRetSize = Sig->FpRetLongDouble ? sizeof(double)
                                               : libc::floatReturnBytes(*Sig);
            }
          }
        } else if (auto It = ByEntry.find(Target); It != ByEntry.end()) {
          const MedFunc *G = It->second;
          IntArgs = CalleeRegArity[Target]; // g's integer-argument count
          FpArgs = CalleeFPArity[Target];   // g's FP-argument count
          if (FpArgs == 0) {
            FpArgs = countEntryLiveInFPArgs(*G, TRI, Img.abiFormat());
            if (FpArgs > 0) {
              CalleeFPArity[Target] = FpArgs;
              CalleeFPRegs[Target] = std::vector<uint64_t>(
                  FPParamRegs.begin(), FPParamRegs.begin() + FpArgs);
              ForwardedCallees.insert(Target);
            }
          }
          if (G->ReturnType && G->ReturnType->Kind == NdTypeKind::Float &&
              G->MultiReturn.empty() && !G->FPReturnViaX87)
            FpRetSize = G->ReturnType->Size ? G->ReturnType->Size : 8;
        }
        if (IntArgs <= 0 && FpArgs <= 0 && FpRetSize == 0)
          continue; // nothing to inherit
        int NFp = std::min<int>(FpArgs, static_cast<int>(FPParamRegs.size()));
        const auto IntegerRegs =
            TRI.integerArgumentLayout(MF.CC == CallingConv::Win64).Registers;
        int NInt = std::min<int>(IntArgs, static_cast<int>(IntegerRegs.size()));
        // Every forwarded argument register must be live-in (genuine forwarder,
        // not a function that computes the callee's arguments locally).  The
        // forwarding CALL itself is excluded: its output is the integer return
        // register, which on AArch64/x86-64 aliases the first integer argument
        // register (x0 / rax-vs-rdi differ, but x0==arg0==ret on AArch64), so
        // the call's result write must not be mistaken for an argument write.
        auto regWrittenInF = [&](uint64_t Reg) {
          for (const auto &B : MF.Blocks) {
            for (const auto &O : B.Ops)
              if (&O != CallOp && O.Output.Kind == MedVar::Reg &&
                  O.Output.Size > 0 && O.Output.RegOff == Reg)
                return true;
            for (const auto &Ph : B.Phis)
              if (Ph.Output.Kind == MedVar::Reg && Ph.Output.RegOff == Reg)
                return true;
          }
          return false;
        };
        bool AllLiveIn = true;
        for (int K = 0; K < NFp && AllLiveIn; ++K)
          if (regWrittenInF(FPParamRegs[K]))
            AllLiveIn = false;
        for (int K = 0; K < NInt && AllLiveIn; ++K)
          if (regWrittenInF(IntegerRegs[K]))
            AllLiveIn = false;
        if (!AllLiveIn)
          continue;
        if (NFp > 0) {
          CalleeFPArity[MF.Entry] = NFp;
          CalleeFPRegs[MF.Entry] = std::vector<uint64_t>(
              FPParamRegs.begin(), FPParamRegs.begin() + NFp);
        }
        if (NInt > 0) {
          CalleeRegArity[MF.Entry] = NInt;
          if (CalleeTotalArity[MF.Entry] < NInt)
            CalleeTotalArity[MF.Entry] = NInt;
        }
        // Inherit a scalar FP return so the function and its callers treat the
        // result as floating-point; recoverCallAbi rewires the tail call's
        // result register to the FP return register.
        if (FpRetSize && !MF.FPReturnViaX87) {
          MF.ReturnType = NdType::makeFloat(FpRetSize);
          CalleeFPReturnSize[MF.Entry] =
              !(TRI.WideFloatsReturnInX87 && FpRetSize > 8) &&
                      TRI.isVectorReg(TRI.fpReturnModelReg())
                  ? FpRetSize
                  : 0;
        }
      }
  }

  // What the image-wide solve gives the omitted bodies
  // (stepGlobalCalleeSignatures), where it gives it: the summaries forwarder
  // propagation leaves at their entries, and their recoveries below.  Those
  // the run selects, those the forwarder rule above wrote, and those whose
  // recovery binds binary80 carriers keep the run's own; regparm and
  // frame-local leaf callees read summaries the solve does not.
  std::vector<std::shared_ptr<const OmittedCalleeMemo::GlobalSignature>>
      Globals(OmittedCallees.size());
  if (Memo && Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
      !(Convention && (Convention->RegparmOnlyForInternalCalls ||
                       Convention->TargetSpillsSurviveLeafCalls))) {
    std::set<va_t> Skip = ForwardedCallees;
    for (const MedFunc &F : Result.MedFuncs)
      Skip.insert(F.Entry);
    for (const auto &F : OmittedCallees)
      if (F->ConsumesX87Argument)
        Skip.insert(F->Entry);
    Globals = installGlobalCalleeSignatures(
        *Memo, Result, OmittedCallees,
        llvm::ArrayRef<OmittedCalleeMemo::Conversion *>(KeptBodies)
            .drop_front(Result.MedFuncs.size()),
        Skip, Maps);
  }
  // The bodies the solve gave nothing to reach their fixed point here.
  std::vector<const MedFunc *> Propagated;
  std::vector<OmittedCalleeMemo::Conversion *> PropagatedKept;
  for (size_t I = 0; I < SignatureBodies.size(); ++I)
    if (I < Result.MedFuncs.size() || !Globals[I - Result.MedFuncs.size()]) {
      Propagated.push_back(SignatureBodies[I]);
      PropagatedKept.push_back(KeptBodies[I]);
    }
  propagateForwardedCallArities(
      Propagated, PropagatedKept, Memo, Img.Arch, AllFuncNames, Img,
      CalleeRegArity, CalleeTotalArity, CalleeFPArity, CalleeFPReturnSize,
      CalleeFPRegs, CalleeFPScalarBytes, CalleeHasSret, CalleeIsVariadic,
      CalleeConsumesVaList, CalleeIntRegs, VectorArgumentCallees,
      PointerCallees, Result.CallPrototypeArguments, RelocationSymbols,
      EntryEvidence);
  SettleFloatResults();

  // Unused incoming registers still precede the stack suffix. The
  // locations proved at entry outrank a partial body in both passes.
  const bool KernelRegparm = Img.Arch == Arch::X86 &&
                             !Result.CallEntryArgumentCounts.empty() &&
                             isLinuxKernelTypeImage(Img);
  const auto ApplyRegparm = [&](auto &Registers, auto &Words) {
    if (!KernelRegparm)
      return;
    for (auto [Entry, Count] : Result.CallEntryArgumentCounts) {
      int Prefix =
          std::min<int>(Count, Convention->AlternateRegisterOrder.size());
      if (Count > Prefix) {
        const auto &Bound = Result.CallEntryIntegerArguments.get();
        if (const auto I = Bound.find(Entry); I != Bound.end())
          Prefix = llvm::count_if(I->second.Parameters, [](const auto &P) {
            return P.Kind == SourceABICarrierKind::IntegerRegister;
          });
      }
      Registers[Entry] = Prefix;
      Words[Entry] = Count;
    }
  };
  ApplyRegparm(CalleeRegArity, CalleeTotalArity);

  const auto FrameLocalLeafCallees =
      Convention && Convention->TargetSpillsSurviveLeafCalls
          ? findFrameLocalLeafCallees(Result.MedFuncs, Img.Arch)
          : std::set<va_t>{};
  // What each callee of fixed arity nothing describes takes at most, as the
  // run's calls and the bodies they reach show it.
  const FixedArityBounds ArityBounds =
      fixedArityBounds(SignatureBodies, Img.Arch, Img, AllFuncNames,
                       &RelocationSymbols, CalleeRegArity);
  auto recover = [&](MedFunc &MF, std::vector<va_t> *Keys = nullptr,
                     const std::set<va_t> *KernelLeaves = nullptr) {
    recoverCallAbi(MF, Img.Arch, AllFuncNames, &Img, &CalleeRegArity,
                   &CalleeTotalArity, &CalleeFPArity, &CalleeFPReturnSize,
                   &CalleeFPRegs, &CalleeHasSret, &CalleeIsVariadic,
                   &CalleeConsumesVaList,
                   KernelLeaves ? KernelLeaves : &FrameLocalLeafCallees,
                   &CalleeIntRegs, &VectorArgumentCallees, &PointerCallees,
                   &Result.CallPrototypeArguments.get(), &RelocationSymbols,
                   Keys, &CalleeFPScalarBytes, &StackArgumentCallees,
                   &ArityBounds, EntryEvidence);
  };
  // Only selected bodies can use these run-specific Linux witnesses.
  // Omitted recoveries keep their original memo inputs.
  for (MedFunc &F : Result.MedFuncs)
    recover(F, nullptr, KernelStackTail ? &KernelFrameLeaves : nullptr);
  const bool Regparm = Convention && Convention->RegparmOnlyForInternalCalls;
  // An omitted body's recovery gives the bound below on the run's direct
  // calls to it, and the bodies after it read the arities and variadic
  // marks it leaves.  Past the last body those calls reach, only the second
  // regparm pass, which reads every body, reads what recovery gives.
  size_t Recovered = OmittedCallees.size();
  if (!Regparm) {
    std::set<va_t> Called;
    for (const MedFunc &F : Result.MedFuncs)
      for (const MedCallInfo &CI : F.CallInfos)
        if (!CI.IsIndirect)
          Called.insert(CI.TargetAddr);
    while (Recovered && !Called.count(OmittedCallees[Recovered - 1]->Entry))
      --Recovered;
  }
  // Regparm two-pass call recovery (i386): the first pass promotes forwarder
  // register params (PromoteParams).  Recompute CalleeRegArity from the
  // now-promoted params and re-run: forwarders now have CalleeRegArgs > 0, so
  // the cdecl clearing (CalleeRegArgs == 0) no longer fires for them, while
  // true cdecl callees remain at 0 and get their stack arguments correctly
  // indexed.
  const auto &TRI2 = getTargetRegInfo(Img.Arch);
  auto secondPassArities = [&](const MedFunc &MF) {
    int MaxRI = -1, MaxI = -1, IntegerWords = 0;
    const IntegerArgumentLayout Layout = integerArgumentLayoutOf(MF, TRI2);
    for (const auto &P : MF.Params) {
      const int Index = integerParameterIndex(P, Layout);
      if (P.RegOff != kNoParamReg)
        MaxRI = std::max(MaxRI, Index);
      MaxI = std::max(MaxI, Index);
      if (Index >= 0)
        ++IntegerWords;
    }
    // i386 stack slots receive their IDs before register forwarding is
    // known. Promoting a register inserts a new word before those slots,
    // without renaming the stack values already in the body. Bound the
    // signature by both the highest position and the distinct words.
    MaxI = std::max(MaxI, IntegerWords - 1);
    return std::make_pair(incomingRegisterArity(MF, MaxRI, Img),
                          callRecoveryTotalArity(MF, MaxI));
  };
  // Recovery changes the bodies it recovers: copies of the kept ones.  The
  // memo keeps what each recovery of a kept body read and gave, which one
  // that reads the same takes instead; a run's leaf callees, which only
  // Darwin's recovery reads, are not among what it keeps.
  const bool Remembers = Memo && FrameLocalLeafCallees.empty();
  const SummaryView FirstSummaries{AllFuncNames,
                                   CalleeRegArity,
                                   CalleeTotalArity,
                                   CalleeFPArity,
                                   CalleeFPReturnSize,
                                   CalleeFPRegs,
                                   CalleeFPScalarBytes,
                                   CalleeHasSret,
                                   CalleeIsVariadic,
                                   CalleeConsumesVaList,
                                   CalleeIntRegs,
                                   VectorArgumentCallees,
                                   Result.CallPrototypeArguments};
  struct OmittedRecovery {
    /// The memo's conversion of the body and its record of the recovery,
    /// where the memo keeps them.
    OmittedCalleeMemo::Conversion *Holder = nullptr;
    OmittedCalleeMemo::Recovery *Kept = nullptr;
    /// The body as the recovery left it, where this run recovered a copy.
    std::optional<MedFunc> Body;
    /// What bounds the run's calls to the body.
    size_t Parameters = 0;
    bool Bounds = false;
    SignatureChange Changed = SignatureChange::Parameters;
  };
  // The recoveries of kept bodies that hold no recovery these summaries read
  // the same as, computed together on the pipeline workers under the
  // summaries as they stand now and kept with their bodies, as the forwarder
  // probes are.  The loop below takes one only where the summaries then read
  // as it read them, as it takes a recovery an earlier run kept, and recovers
  // the body again where they do not.
  if (Remembers && workerThreadCount() > 1) {
    std::vector<size_t> Missing;
    std::vector<uint64_t> Weights;
    for (size_t I = 0; I < Recovered; ++I) {
      const MedFunc &KeptBody = *OmittedCallees[I];
      const OmittedCalleeMemo::Conversion *Holder =
          KeptBodies[Result.MedFuncs.size() + I];
      if (KeptBody.ConsumesX87Argument || !Holder || Globals[I] ||
          llvm::any_of(Holder->Recoveries,
                       [&](const OmittedCalleeMemo::Recovery &Kept) {
                         return FirstSummaries.holds(Kept.Reads);
                       }))
        continue;
      Missing.push_back(I);
      uint64_t Weight = 1;
      for (const MedBlock &Block : KeptBody.Blocks)
        Weight += Block.Ops.size();
      Weights.push_back(Weight);
    }
    if (Missing.size() >=
        limits::pipeline::kPipelineCallAbiMinSpeculativeProbes) {
      std::vector<std::optional<OmittedCalleeMemo::Recovery>> Speculative(
          Missing.size());
      parallelForEachWeighted(
          Weights,
          [&](auto Claim, size_t N) {
            // A recovery writes the summaries at its body's entry: each
            // worker recovers over its own copies of those, restored after
            // each recovery.
            std::map<va_t, int> RegArity = CalleeRegArity;
            std::map<va_t, int> TotalArity = CalleeTotalArity;
            std::map<va_t, bool> IsVariadic = CalleeIsVariadic;
            const SummaryView Local{AllFuncNames,
                                    RegArity,
                                    TotalArity,
                                    CalleeFPArity,
                                    CalleeFPReturnSize,
                                    CalleeFPRegs,
                                    CalleeFPScalarBytes,
                                    CalleeHasSret,
                                    IsVariadic,
                                    CalleeConsumesVaList,
                                    CalleeIntRegs,
                                    VectorArgumentCallees,
                                    Result.CallPrototypeArguments};
            // The index reads relocations on its first query, for one
            // thread.
            const RelocationSymbolIndex LocalRelocations(Img);
            const auto Restore = [](auto &Map, va_t Key, const auto &Was) {
              if (Was)
                Map[Key] = *Was;
              else
                Map.erase(Key);
            };
            for (size_t W; (W = Claim()) < N;) {
              const MedFunc &KeptBody = *OmittedCallees[Missing[W]];
              const va_t Entry = KeptBody.Entry;
              const auto Reg = valueAt(RegArity, Entry);
              const auto Total = valueAt(TotalArity, Entry);
              const auto Variadic = valueAt(IsVariadic, Entry);
              try {
                // The recovery writes summaries at the entry: read them
                // before it runs.
                OmittedCalleeMemo::ProbeRead EntryRead = Local.read(Entry);
                std::vector<va_t> Keys;
                MedFunc Body = KeptBody;
                recoverCallAbi(
                    Body, Img.Arch, AllFuncNames, &Img, &RegArity, &TotalArity,
                    &CalleeFPArity, &CalleeFPReturnSize, &CalleeFPRegs,
                    &CalleeHasSret, &IsVariadic, &CalleeConsumesVaList,
                    &FrameLocalLeafCallees, &CalleeIntRegs,
                    &VectorArgumentCallees, &PointerCallees,
                    &Result.CallPrototypeArguments.get(), &LocalRelocations,
                    &Keys, &CalleeFPScalarBytes, &StackArgumentCallees);
                OmittedCalleeMemo::Recovery Kept;
                Kept.Reads = Local.reads(std::move(EntryRead), std::move(Keys));
                Kept.EntryRegArity = valueAt(RegArity, Entry);
                Kept.EntryTotalArity = valueAt(TotalArity, Entry);
                Kept.EntryIsVariadic = valueAt(IsVariadic, Entry);
                Kept.Parameters = Body.Params.size();
                Kept.IsVariadic = Body.IsVariadic;
                Kept.SourceParametersBound = Body.SourceParametersBound;
                Kept.Changed = signatureChange(Body, KeptBody);
                if (Regparm) {
                  std::tie(Kept.RegisterArity, Kept.TotalArity) =
                      secondPassArities(Body);
                  Kept.IntegerArgumentRegisters = Body.IntegerArgumentRegisters;
                }
                Speculative[W] = std::move(Kept);
              } catch (...) {
                // The loop recovers the body in its turn and meets whatever
                // this did.
              }
              Restore(RegArity, Entry, Reg);
              Restore(TotalArity, Entry, Total);
              Restore(IsVariadic, Entry, Variadic);
            }
          },
          /*MinWorkItems=*/2);
      for (size_t W = 0; W < Missing.size(); ++W)
        if (Speculative[W])
          Memo->keepRecovery(*KeptBodies[Result.MedFuncs.size() + Missing[W]],
                             std::move(*Speculative[W]));
    }
  }
  std::vector<OmittedRecovery> Omitted(Recovered);
  for (size_t I = 0; I < Recovered; ++I) {
    const MedFunc &KeptBody = *OmittedCallees[I];
    const va_t Entry = KeptBody.Entry;
    OmittedRecovery &Callee = Omitted[I];
    // The solve's recovery, as a kept one gives its arity and bound.
    if (const OmittedCalleeMemo::GlobalSignature *Global = Globals[I].get()) {
      if (Global->EntryRegArity)
        CalleeRegArity[Entry] = *Global->EntryRegArity;
      if (Global->EntryTotalArity)
        CalleeTotalArity[Entry] = *Global->EntryTotalArity;
      if (Global->EntryIsVariadic)
        CalleeIsVariadic[Entry] = *Global->EntryIsVariadic;
      Callee.Parameters = Global->Parameters;
      Callee.Bounds =
          !Global->RecoveredVariadic && !Global->SourceParametersBound;
      Callee.Changed = Global->Changed;
      continue;
    }
    // The cached recovery retains ordinary arity, not the final binary80
    // parameter carriers and types needed by the argument-binding boundary.
    // Preserve the complete recovery for these consumers.
    Callee.Holder = Remembers && !KeptBody.ConsumesX87Argument
                        ? KeptBodies[Result.MedFuncs.size() + I]
                        : nullptr;
    if (OmittedCalleeMemo::Conversion *Holder = Callee.Holder)
      for (auto It = Holder->Recoveries.begin(); It != Holder->Recoveries.end();
           ++It) {
        if (!FirstSummaries.holds(It->Reads))
          continue;
        std::rotate(Holder->Recoveries.begin(), It, std::next(It));
        Callee.Kept = &Holder->Recoveries.front();
        if (Callee.Kept->EntryRegArity)
          CalleeRegArity[Entry] = *Callee.Kept->EntryRegArity;
        if (Callee.Kept->EntryTotalArity)
          CalleeTotalArity[Entry] = *Callee.Kept->EntryTotalArity;
        if (Callee.Kept->EntryIsVariadic)
          CalleeIsVariadic[Entry] = *Callee.Kept->EntryIsVariadic;
        Callee.Parameters = Callee.Kept->Parameters;
        Callee.Bounds =
            !Callee.Kept->IsVariadic && !Callee.Kept->SourceParametersBound;
        Callee.Changed = Callee.Kept->Changed;
        break;
      }
    if (Callee.Kept)
      continue;
    // The recovery writes summaries at the entry: read them before it runs.
    OmittedCalleeMemo::ProbeRead EntryRead;
    if (Callee.Holder)
      EntryRead = FirstSummaries.read(Entry);
    std::vector<va_t> Keys;
    MedFunc &Body = Callee.Body.emplace(KeptBody);
    recover(Body, Callee.Holder ? &Keys : nullptr);
    Callee.Parameters = Body.Params.size();
    Callee.Bounds = !Body.IsVariadic && !Body.SourceParametersBound;
    Callee.Changed = signatureChange(Body, KeptBody);
    if (!Callee.Holder)
      continue;
    OmittedCalleeMemo::Recovery Kept;
    Kept.Reads = FirstSummaries.reads(std::move(EntryRead), std::move(Keys));
    Kept.EntryRegArity = valueAt(CalleeRegArity, Entry);
    Kept.EntryTotalArity = valueAt(CalleeTotalArity, Entry);
    Kept.EntryIsVariadic = valueAt(CalleeIsVariadic, Entry);
    Kept.Parameters = Body.Params.size();
    Kept.IsVariadic = Body.IsVariadic;
    Kept.SourceParametersBound = Body.SourceParametersBound;
    Kept.Changed = Callee.Changed;
    if (Regparm) {
      std::tie(Kept.RegisterArity, Kept.TotalArity) = secondPassArities(Body);
      Kept.IntegerArgumentRegisters = Body.IntegerArgumentRegisters;
    }
    Callee.Kept = &Memo->keepRecovery(*Callee.Holder, std::move(Kept));
  }

  if (Regparm) {
    // Omitted support bodies retain the same contract in both passes.
    auto CRA2 = CalleeRegArity, CTA2 = CalleeTotalArity;
    auto CalleeIntRegs2 = CalleeIntRegs;
    for (const MedFunc &MF : Result.MedFuncs) {
      std::tie(CRA2[MF.Entry], CTA2[MF.Entry]) = secondPassArities(MF);
      if (!MF.IntegerArgumentRegisters.empty())
        CalleeIntRegs2[MF.Entry] = MF.IntegerArgumentRegisters;
    }
    for (size_t I = 0; I < Recovered; ++I) {
      const OmittedRecovery &Callee = Omitted[I];
      const va_t Entry = OmittedCallees[I]->Entry;
      if (Callee.Body) {
        std::tie(CRA2[Entry], CTA2[Entry]) = secondPassArities(*Callee.Body);
        if (!Callee.Body->IntegerArgumentRegisters.empty())
          CalleeIntRegs2[Entry] = Callee.Body->IntegerArgumentRegisters;
      } else {
        CRA2[Entry] = Callee.Kept->RegisterArity;
        CTA2[Entry] = Callee.Kept->TotalArity;
        if (!Callee.Kept->IntegerArgumentRegisters.empty())
          CalleeIntRegs2[Entry] = Callee.Kept->IntegerArgumentRegisters;
      }
    }
    ApplyRegparm(CRA2, CTA2);
    auto recoverAgain = [&](MedFunc &MF, std::vector<va_t> *Keys) {
      recoverCallAbi(MF, Img.Arch, AllFuncNames, &Img, &CRA2, &CTA2,
                     &CalleeFPArity, &CalleeFPReturnSize, &CalleeFPRegs,
                     &CalleeHasSret, &CalleeIsVariadic, &CalleeConsumesVaList,
                     /*FrameLocalLeafCallees=*/nullptr, &CalleeIntRegs2,
                     &VectorArgumentCallees, &PointerCallees,
                     &Result.CallPrototypeArguments.get(), &RelocationSymbols,
                     Keys, &CalleeFPScalarBytes);
    };
    for (MedFunc &F : Result.MedFuncs)
      recoverAgain(F, nullptr);
    const SummaryView SecondSummaries{AllFuncNames,
                                      CRA2,
                                      CTA2,
                                      CalleeFPArity,
                                      CalleeFPReturnSize,
                                      CalleeFPRegs,
                                      CalleeFPScalarBytes,
                                      CalleeHasSret,
                                      CalleeIsVariadic,
                                      CalleeConsumesVaList,
                                      CalleeIntRegs2,
                                      VectorArgumentCallees,
                                      Result.CallPrototypeArguments};
    for (size_t I = 0; I < Recovered; ++I) {
      OmittedRecovery &Callee = Omitted[I];
      const MedFunc &KeptBody = *OmittedCallees[I];
      const va_t Entry = KeptBody.Entry;
      if (Callee.Kept) {
        auto &Seconds = Callee.Kept->Seconds;
        const auto Found =
            std::find_if(Seconds.begin(), Seconds.end(), [&](const auto &Pass) {
              return SecondSummaries.holds(Pass.Reads);
            });
        if (Found != Seconds.end()) {
          std::rotate(Seconds.begin(), Found, std::next(Found));
          const OmittedCalleeMemo::SecondPass &Gives = Seconds.front();
          if (Gives.EntryRegArity)
            CRA2[Entry] = *Gives.EntryRegArity;
          if (Gives.EntryTotalArity)
            CTA2[Entry] = *Gives.EntryTotalArity;
          if (Gives.EntryIsVariadic)
            CalleeIsVariadic[Entry] = *Gives.EntryIsVariadic;
          Callee.Parameters = Gives.Parameters;
          Callee.Bounds = !Gives.IsVariadic && !Gives.SourceParametersBound;
          continue;
        }
      }
      // The body as the first pass left it: this run's copy, else what a
      // first pass over the kept body gives under the summaries the kept
      // one read, since a recovery reads only under the keys it notes.
      if (!Callee.Body) {
        ReadSummaries Read(Callee.Kept->Reads);
        recoverCallAbi(
            Callee.Body.emplace(KeptBody), Img.Arch, Read.Names, &Img,
            &Read.RegArity, &Read.TotalArity, &Read.FPArity, &Read.FPReturnSize,
            &Read.FPRegs, &Read.HasSret, &Read.IsVariadic, &Read.ConsumesVaList,
            &FrameLocalLeafCallees, &Read.IntRegs, &Read.VectorArguments,
            &PointerCallees, &Read.PrototypeArguments, &RelocationSymbols,
            nullptr, &Read.FPScalarBytes);
      }
      MedFunc &Body = *Callee.Body;
      OmittedCalleeMemo::ProbeRead EntryRead;
      if (Callee.Kept)
        EntryRead = SecondSummaries.read(Entry);
      std::vector<va_t> Keys;
      recoverAgain(Body, Callee.Kept ? &Keys : nullptr);
      Callee.Parameters = Body.Params.size();
      Callee.Bounds = !Body.IsVariadic && !Body.SourceParametersBound;
      if (!Callee.Kept)
        continue;
      OmittedCalleeMemo::SecondPass Gives;
      Gives.Reads =
          SecondSummaries.reads(std::move(EntryRead), std::move(Keys));
      Gives.EntryRegArity = valueAt(CRA2, Entry);
      Gives.EntryTotalArity = valueAt(CTA2, Entry);
      Gives.EntryIsVariadic = valueAt(CalleeIsVariadic, Entry);
      Gives.Parameters = Body.Params.size();
      Gives.IsVariadic = Body.IsVariadic;
      Gives.SourceParametersBound = Body.SourceParametersBound;
      Memo->keepSecondPass(*Callee.Holder, *Callee.Kept, std::move(Gives));
    }
    // The second pass can itself promote a forwarded register. A wrapper
    // pushing incoming ECX for a downstream call then has three incoming
    // registers, not two followed by the first stack word. Revisit the
    // callers of such a wrapper, not every function for a third time.
    if (Img.Arch == Arch::X86 && isLinuxKernelTypeImage(Img)) {
      const llvm::ArrayRef<uint64_t> Order = Convention->AlternateRegisterOrder;
      std::vector<va_t> Changed;
      const auto Update = [&](const MedFunc &F) {
        if (!F.CompleteLiftCoverage || F.Params.size() <= Order.size() ||
            !hasRegparmPrefix(F, Order, Order.size()))
          return;
        auto &Registers = CRA2.at(F.Entry);
        if (Registers >= static_cast<int>(Order.size()))
          return;
        const auto [Reg, Total] = secondPassArities(F);
        auto &Words = CTA2.at(F.Entry);
        if (Reg == static_cast<int>(Order.size()) && Words > Registers &&
            Total - Reg == Words - Registers) {
          Registers = Reg;
          Words = Total;
          Changed.push_back(F.Entry);
        }
      };
      for (const auto &F : Result.MedFuncs)
        Update(F);
      if (!Changed.empty()) {
        llvm::DenseMap<va_t, llvm::SmallVector<MedFunc *, 1>> Callers;
        for (auto &F : Result.MedFuncs)
          for (const auto &Call : F.CallInfos) {
            if (Call.IsIndirect ||
                Call.IntegerRegisterArgCount >= int(Order.size()))
              continue;
            auto &Readers = Callers[Call.TargetAddr];
            if (Readers.empty() || Readers.back() != &F)
              Readers.push_back(&F);
          }
        // Each callee can reach the full register bank at most once.
        for (size_t I = 0; I < Changed.size(); ++I) {
          const auto Found = Callers.find(Changed[I]);
          if (Found == Callers.end())
            continue;
          for (auto *F : Found->second) {
            recoverAgain(*F, nullptr);
            Update(*F);
          }
        }
      }
    }
  }
  // Forwarder promotion can insert ordinary parameters before the explicit
  // binary80 parameter. Refresh the typed signature after its order settles;
  // otherwise an emitter falls back to an integer type for the i80 payload.
  std::vector<MedFunc *> RecoveredBodies;
  for (MedFunc &Body : Result.MedFuncs)
    RecoveredBodies.push_back(&Body);
  for (OmittedRecovery &Callee : Omitted)
    if (Callee.Body)
      RecoveredBodies.push_back(&*Callee.Body);
  for (MedFunc *Body : RecoveredBodies)
    if (Body->ConsumesX87Argument &&
        Body->TypedParams.size() != Body->Params.size())
      inferMedTypes(*Body, Img.Arch);
  // An omitted definition cannot give the emitter its parameter count.
  // Apply the same final signature bound used for an emitted callee after
  // forwarder promotion, so incidental live registers do not become extra
  // arguments merely because output was restricted to its caller.
  std::map<va_t, RecoveredArgumentBound> SignatureBounds;
  // The body probe can only see a shorter live prefix. Bound the setup
  // scan by the complete proven layout, not that prefix or local spills.
  if (KernelRegparm)
    for (auto [Entry, Count] : Result.CallEntryArgumentCounts)
      SignatureBounds.emplace(Entry, RecoveredArgumentBound{size_t(Count), {}});
  std::map<va_t, ArgumentSlots> UnreadStack;
  std::map<va_t, TypeRef> SourceCalleeTypes;
  std::set<va_t> DirectTargets, DeclaredTargets;
  std::map<va_t, uint16_t> ReturnBytes;
  // A tail still writes X0 until argument recovery finishes. Its callee
  // already proved the pair, so do not publish a scalar declaration now.
  for (const auto &Tail : PairTails)
    ReturnBytes[Tail.Target] = 2 * TRI.PointerSize;
  std::set<va_t> NonFloatingResults;
  for (const MedFunc &Function : Result.MedFuncs)
    for (const MedBlock &Block : Function.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()) {
          auto &Bytes = ReturnBytes[Op.Inputs[0].ConstVal];
          // A scalar floating result can use a complete vector carrier. Its
          // ABI owner has already established the returned low lane; that
          // carrier is not an integer register pair.
          Bytes = std::max(Bytes, Op.CalleeFloatReturnBytes
                                      ? Op.CalleeFloatReturnBytes
                                      : Op.Output.Size);
          if (!Op.CalleeFloatReturnBytes)
            NonFloatingResults.insert(Op.Inputs[0].ConstVal);
        }
  for (const MedFunc &Function : Result.MedFuncs)
    for (const MedCallInfo &Call : Function.CallInfos)
      if (!Call.IsIndirect) {
        DirectTargets.insert(Call.TargetAddr);
        if (SourceParameterReads &&
            llvm::any_of(Call.Args, [](const MedVar &A) {
              return A.Kind == MedVar::Unspecified;
            }))
          UnreadStack.try_emplace(Call.TargetAddr);
        // A register save area in an omitted variadic callee is not a
        // fixed scalar prototype. Publishing one pads shorter calls with
        // zeroes, overriding the argument list recovered from the format.
        // Likewise a static-call trampoline may be entered with an
        // explicit register contract different from the default C ABI.
        if (Call.SourceCallHint || Call.ArgumentsFromPrototype ||
            Call.VarArgFixedCount >= 0)
          DeclaredTargets.insert(Call.TargetAddr);
      }
  for (size_t I = 0; I < OmittedCallees.size(); ++I) {
    const MedFunc &F = *OmittedCallees[I];
    std::optional<uint16_t> FloatResult;
    if (const auto Settled = FloatResults.find(F.Entry);
        Settled != FloatResults.end())
      FloatResult = Settled->second;
    // A memo hit retains the final arity. Only publish types when recovery
    // kept the original complete carrier list; inserted forwarder operands
    // or a changed order cannot borrow the conversion's old typed prefix.
    const bool Stable =
        (SourceDeclarations || SourceParameterReads) && I < Recovered &&
        Omitted[I].Bounds &&
        (Omitted[I].Changed == SignatureChange::None ||
         (FloatResult && Omitted[I].Changed == SignatureChange::Result)) &&
        Omitted[I].Parameters == F.Params.size() &&
        DirectTargets.count(F.Entry) && !DeclaredTargets.count(F.Entry) &&
        !(KernelRegparm && Result.CallEntryArgumentCounts.contains(F.Entry)) &&
        !Result.CallPrototypeArguments.count(F.Entry) &&
        !Result.CallUserPrototypes.count(F.Entry);
    const auto Words = Stable ? platformStackWords(F, Img) : ArgumentSlots{};
    if (Words.any())
      if (auto It = UnreadStack.find(F.Entry); It != UnreadStack.end())
        It->second = unreadLeafStackWords(F, Img, Words);
    if (Stable && (!Regparm || Words.any()))
      if (auto Declaration =
              scalarCalleeDeclaration(Img, F, Words.any(), FloatResult))
        // A cached scalar body cannot narrow a caller-proven register pair.
        // Leave the wider declaration to the ordinary call-result emitter.
        if (ReturnBytes[F.Entry] <= Declaration->ReturnType->Size &&
            (Declaration->ReturnType->Kind != NdTypeKind::Float ||
             !NonFloatingResults.contains(F.Entry))) {
          // Empty parentheses declare zero arguments in C23. Carry the
          // actual fixed stack signature, not a variadic substitute: unnamed
          // words can use a different location (notably on Darwin AArch64).
          if (Words.any() || !Declaration->FPParamScalarBytes.empty() ||
              Declaration->ReturnType->Kind == NdTypeKind::Float) {
            std::vector<TypeRef> Parameters;
            for (const auto &Parameter : Declaration->TypedParams)
              Parameters.push_back(Parameter.Type);
            SourceCalleeTypes.emplace(F.Entry,
                                      NdType::makeFunc(Declaration->ReturnType,
                                                       std::move(Parameters)));
          }
          if (SourceDeclarations)
            Result.OmittedCalleeDeclarations.push_back(std::move(*Declaration));
        }
    if (I < Recovered) {
      const OmittedRecovery &Callee = Omitted[I];
      if (Callee.Body) {
        if (const auto Bound = argumentBoundOf(*Callee.Body))
          SignatureBounds.emplace(F.Entry, *Bound);
      } else if (Callee.Bounds) {
        SignatureBounds.emplace(F.Entry,
                                RecoveredArgumentBound{Callee.Parameters, {}});
      }
    } else if (const auto Bound = argumentBoundOf(F)) {
      SignatureBounds.emplace(F.Entry, *Bound);
    }
  }
  // Consumers have an explicit final argument outside the ordinary ABI
  // scan. Bind it after forwarder promotion has settled ordinary parameters,
  // before either the LLVM or HighIR emitter sees a truncated prefix.
  for (const MedFunc &F : Result.MedFuncs)
    if (F.ConsumesX87Argument)
      if (const auto Bound = argumentBoundOf(F))
        SignatureBounds.emplace(F.Entry, *Bound);
  for (MedFunc &F : Result.MedFuncs)
    for (MedCallInfo &CI : F.CallInfos) {
      // Entry summaries already include declared inputs that a service gate
      // need not read in its own body.
      if (Result.CallPrototypeArguments.count(CI.TargetAddr) ||
          (!CI.IsIndirect &&
           Result.CallEntryFloatingArguments.count(CI.TargetAddr)))
        continue;
      auto It = CI.IsIndirect ? SignatureBounds.end()
                              : SignatureBounds.find(CI.TargetAddr);
      if (It != SignatureBounds.end()) {
        boundRecoveredArguments(CI, It->second);
        if (const auto Holes = UnreadStack.find(CI.TargetAddr);
            CI.VarArgFixedCount < 0 && Holes != UnreadStack.end() &&
            Holes->second.any() && CI.FloatingRegisterArgCount <= 0 &&
            CI.Args.size() == It->second.Parameters &&
            CI.Args.size() <= Holes->second.size())
          for (size_t I = 0; I < CI.Args.size(); ++I)
            if (CI.Args[I].Kind == MedVar::Unspecified && Holes->second.test(I))
              CI.Args[I] = MedVar::makeConst(0, CI.Args[I].Size);
      }
      if (auto Type = SourceCalleeTypes.find(CI.TargetAddr);
          !CI.IsIndirect && !CI.SourceCallHint &&
          Type != SourceCalleeTypes.end() &&
          CI.Args.size() == Type->second->ParamTypes.size())
        CI.SourceCalleeType = Type->second;
    }
  // A co-selected cdecl forwarding body is not an upper bound on the
  // anonymous stack tail that its callers proved from the format.
  if (SourceParameterReads && Img.Arch == Arch::X86 && Img.X86LinuxSites)
    for (auto &F : Result.MedFuncs)
      recoverI386LinuxVaList(F, Img);
  // Selected and omitted callees obey the same final argument boundary.
  // Leaving selected calls open until an emitter runs makes local frame
  // spills look like observing operands to source preparation.
  matchCallsToCalleeSignatures(Img, Result);
  bindX86LinuxCallContracts(Img, Result.LowFuncs, Result.MedFuncs);

  if (!SourceParameterReads)
    return;
  bindArm64WordReads(Img, Result, SignatureBodies);
  readReturnedArguments(Img, Result, AllFuncNames,
                        Memo ? &Memo->functionNames() : nullptr, Dbg);
  if ((Img.Arch == Arch::X86 || Img.Arch == Arch::X64) &&
      isLinuxKernelTypeImage(Img))
    for (auto &F : Result.MedFuncs)
      foldX86LinuxUnreadMerges(F, Img.Arch);

  const auto Support = omittedPrintSupport(Img, Result, OmittedCallees);
  if (!Support.empty()) {
    // An arity-only memo cannot establish where a register went. Reuse the
    // recovered bodies when present and rebuild only the missing transfers.
    PipelineResult Proof;
    copyCallSignatureFacts(Result, Proof);
    Proof.MedFuncs.reserve(Support.size());
    for (size_t I : Support) {
      if (I < Recovered && Omitted[I].Body)
        Proof.MedFuncs.push_back(std::move(*Omitted[I].Body));
      else
        recover(Proof.MedFuncs.emplace_back(*OmittedCallees[I]));
    }
    matchCallsToCalleeSignatures(Img, Proof);
    med_calling_conv_detail::bindOmittedPrintWords(Img, Result.MedFuncs,
                                                   Proof.MedFuncs);
  }
  // Single-function LLVM views and source inlining also rebuild CallInfos.
  // Keep their bounds here, before a consumer sizes overflow or observes
  // the outgoing stack, not just in the two module pipelines.
  med_calling_conv_detail::boundSourcePrintCalls(Img, Result.MedFuncs);
  bindKernelPointerArguments(Img, Result, &Maps);
}

void matchCallsToCalleeSignatures(const BinaryImage &Img,
                                  PipelineResult &Result) {
  std::map<va_t, const MedFunc *> ByEntry;
  for (const MedFunc &MF : Result.MedFuncs)
    ByEntry.emplace(MF.Entry, &MF);
  for (MedFunc &MF : Result.MedFuncs)
    for (MedCallInfo &CI : MF.CallInfos) {
      // An exact floating call retains each operand's proven width. After
      // SSA forwarding its register names the caller's value, not the
      // physical register the callee reads at entry.
      if (Result.CallPrototypeArguments.count(CI.TargetAddr) ||
          (!CI.IsIndirect &&
           Result.CallEntryFloatingArguments.count(CI.TargetAddr)))
        continue;
      const auto It =
          CI.IsIndirect ? ByEntry.end() : ByEntry.find(CI.TargetAddr);
      if (It == ByEntry.end())
        continue;
      const MedFunc &Callee = *It->second;
      if (Callee.IsVariadic || Callee.SourceParametersBound ||
          CI.ArgumentsFromPrototype || Img.findImportAt(Callee.Entry))
        continue;
      boundRecoveredArguments(CI, Callee);
      // The callee reads the scalar in an argument register's low lane: an
      // SSE register's other bytes, which a scalar instruction leaves as they
      // were, pass nothing.
      CI.ArgReadBytes.assign(CI.Args.size(), 0);
      for (size_t K = 0; K < CI.Args.size(); ++K)
        if (const MedVar &Arg = CI.Args[K];
            Arg.Kind == MedVar::Reg || Arg.Kind == MedVar::Param)
          if (const auto Scalar = Callee.FPParamScalarBytes.find(Arg.RegOff);
              Scalar != Callee.FPParamScalarBytes.end() &&
              Scalar->second <= Arg.Size)
            CI.ArgReadBytes[K] = Scalar->second;
    }
}

} // namespace neverd
