//===- X64ContinuationExport.cpp - Explicit x64 state source -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Export the shared instruction-state semantics without guessing a C ABI.
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/X64ContinuationExport.h"

#include "X64ContinuationEnvironment.h"
#include "X64ContinuationPagedDriver.h"
#include "X64ContinuationSchedule.h"
#include "X64FunctionCallSites.h"
#include "X64FunctionCalls.h"
#include "X64FunctionContext.h"
#include "X64PagedDispatchFrames.h"
#include "X64RtmAbortRegions.h"
#include "X64RtmCapture.h"
#include "X64RtmRegions.h"
#include "X64SpecialRegions.h"
#include "X64StateObjectPointers.h"

#include "neverd/Limits.h"
#include "neverd/analysis/arch/x86_64/X64ContinuationEvent.h"
#include "neverd/analysis/arch/x86_64/X64ContinuationSource.h"
#include "neverd/analysis/arch/x86_64/X64PagedSource.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/decode/X86/X86TransactionEncoding.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using namespace analysis;

llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}

std::string hex(uint64_t Value) { return "0x" + llvm::utohexstr(Value); }

llvm::Expected<uint64_t> integer(const llvm::json::Value &Value) {
  if (const auto Text = Value.getAsString()) {
    uint64_t Result;
    if (!Text->empty() && !Text->starts_with('-') &&
        !Text->getAsInteger(0, Result))
      return Result;
  } else if (auto Number = Value.getAsInteger(); Number && *Number >= 0) {
    return uint64_t(*Number);
  }
  return invalid("expected an unsigned integer or hexadecimal string");
}

struct Request {
  X64ContinuationSourceOptions Options;
  std::vector<va_t> Addresses;
  bool Entries = false;
  bool FollowInternalCalls = false;
  bool FollowDirectJumps = false;
  bool DispatchFrames = false;
  bool NativeRtmAbortRegions = false;
  X64RtmAbortSelection RtmSteps;
  std::optional<llvm::json::Object> XbeginFaultReceipt;
  bool NativeRtmRegions = false;
  unsigned CalleeDepth = 0;
  bool DirectDispatch = false;
  bool FunctionContext = false;
  bool PauseCallSites = false;
  std::vector<X64FunctionCallInterface> FunctionCalls;
};

llvm::Expected<Request> readRequest(llvm::json::Value &Binding, va_t ImageBase,
                                    llvm::StringRef XbeginObservationJSON) {
  auto *Object = Binding.getAsObject();
  if (!Object)
    return invalid("x64 continuation request must be an object");
  static const std::set<llvm::StringRef> Keys{"profile",
                                              "instructions",
                                              "entries",
                                              "mxcsr_mask",
                                              "paging_address_bits",
                                              "null_segment_base_policy",
                                              "segment_base_msr_address_bits",
                                              "sysenter_msr_address_bits",
                                              "uiret_restores_uif",
                                              "native_timestamp_reads",
                                              "native_write_prefetch",
                                              "native_speculation_control_msrs",
                                              "native_descriptor_queries",
                                              "native_page_table_access",
                                              "native_debug_register_access",
                                              "native_page_global_access",
                                              "native_rtm_abort_regions",
                                              "native_rtm_abort_steps",
                                              X64RtmFaultCapture::Key,
                                              "native_rtm_regions",
                                              "native_kvm_hypercalls",
                                              "native_hle_steps",
                                              "native_snp_instructions",
                                              "native_sev_guest_exit",
                                              "event_delivery",
                                              "paged_memory",
                                              "paged_debug",
                                              "scheduled_events",
                                              "notify_cr8_writes",
                                              "native_hyperv_hypercall_entry",
                                              "follow_internal_calls",
                                              "function_context",
                                              kX64ReturnStackEvents,
                                              kX64PagedDispatchFrames,
                                              "function_calls",
                                              "pause_call_sites",
                                              "follow_direct_jumps",
                                              "callee_depth",
                                              "dispatch",
                                              "max_instructions",
                                              "max_operations"};
  for (const auto &[Key, Value] : *Object)
    if (!Keys.count(Key))
      return invalid("unknown x64 continuation option: " +
                     llvm::StringRef(Key));
  const auto Profile = Object->getString("profile");
  if (Profile != "kernel-events-v6" && Profile != "intel-fast-system-v7" &&
      Profile != "intel-user-interrupt-v8" &&
      Profile != "intel-fred-return-v9" && Profile != "amd-svm-v10" &&
      Profile != "intel-mpx-v11" && Profile != "native-smm-v12" &&
      Profile != "native-sgx-v13")
    return invalid(
        "an explicit kernel-events-v6, intel-fast-system-v7 or "
        "intel-user-interrupt-v8, intel-fred-return-v9, amd-svm-v10 or "
        "intel-mpx-v11, native-smm-v12 or native-sgx-v13 profile "
        "is required");
  Request Result;
  auto &Options = Result.Options;
  Options.Profile =
      Profile == "native-sgx-v13"  ? X64ContinuationProfile::NativeSgxNoFaultV13
      : Profile == "intel-mpx-v11" ? X64ContinuationProfile::MpxNoFaultV11
      : Profile == "native-smm-v12"
          ? X64ContinuationProfile::NativeSmmNoFaultV12
      : Profile == "amd-svm-v10" ? X64ContinuationProfile::NativeSvmNoFaultV10
      : Profile == "intel-fred-return-v9"
          ? X64ContinuationProfile::FredReturnNoFaultV9
      : Profile == "intel-user-interrupt-v8"
          ? X64ContinuationProfile::UserInterruptNoFaultV8
      : Profile == "intel-fast-system-v7"
          ? X64ContinuationProfile::KernelFastSystemNoFaultV7
          : X64ContinuationProfile::KernelEventsNoFaultV6;
  const auto RequiredInteger =
      [&](llvm::StringRef Key) -> llvm::Expected<uint64_t> {
    const auto *Value = Object->get(Key);
    if (!Value)
      return invalid("missing x64 continuation option: " + Key);
    return integer(*Value);
  };
  auto Mask = RequiredInteger("mxcsr_mask");
  if (!Mask)
    return Mask.takeError();
  if (*Mask > std::numeric_limits<uint32_t>::max())
    return invalid("mxcsr_mask must fit in 32 bits");
  Options.MXCSRMask = uint32_t(*Mask);
  if ((Profile != "amd-svm-v10" && Profile != "intel-mpx-v11" &&
       Profile != "native-smm-v12" && Profile != "native-sgx-v13") ||
      Object->get("paging_address_bits")) {
    auto Paging = RequiredInteger("paging_address_bits");
    if (!Paging)
      return Paging.takeError();
    if (*Paging != 48 && *Paging != 57)
      return invalid("paging_address_bits must be 48 or 57");
    Options.PagingAddressBits = unsigned(*Paging);
  }
  if (const auto *Value = Object->get("null_segment_base_policy")) {
    const auto Policy = Value->getAsString();
    if (Policy == "clear")
      Options.NullSegmentBasePolicy = X64NullSegmentBasePolicy::Clear;
    else if (Policy == "preserve")
      Options.NullSegmentBasePolicy = X64NullSegmentBasePolicy::Preserve;
    else
      return invalid("null_segment_base_policy must be clear or preserve");
  }
  if (const auto *Value = Object->get("segment_base_msr_address_bits")) {
    auto Bits = integer(*Value);
    if (!Bits)
      return Bits.takeError();
    if (*Bits != 48 && *Bits != 57)
      return invalid("segment_base_msr_address_bits must be 48 or 57");
    Options.SegmentBaseMSRAddressBits = unsigned(*Bits);
  }
  if (const auto *Value = Object->get("sysenter_msr_address_bits")) {
    auto Bits = integer(*Value);
    if (!Bits)
      return Bits.takeError();
    if (*Bits != 48 && *Bits != 57)
      return invalid("sysenter_msr_address_bits must be 48 or 57");
    Options.SysenterMSRAddressBits = unsigned(*Bits);
  }
  const std::pair<llvm::StringRef, bool *> Bindings[] = {
      {"native_timestamp_reads", &Options.NativeTimestampReads},
      {"native_write_prefetch", &Options.NativeWritePrefetch},
      {"native_speculation_control_msrs",
       &Options.NativeSpeculationControlMsrs},
      {"native_descriptor_queries", &Options.NativeDescriptorQueries},
      {"native_page_table_access", &Options.NativePageTableAccess},
      {"native_debug_register_access", &Options.NativeDebugRegisterAccess},
      {"native_page_global_access", &Options.NativePageGlobalAccess},
      {"native_rtm_abort_regions", &Result.NativeRtmAbortRegions},
      {"native_rtm_regions", &Result.NativeRtmRegions},
      {"native_kvm_hypercalls", &Options.NativeKvmHypercalls},
      {"native_hle_steps", &Options.NativeHleSteps},
      {"native_snp_instructions", &Options.NativeSnpInstructions},
      {"native_sev_guest_exit", &Options.NativeSevGuestExit},
      {"event_delivery", &Options.EventDelivery},
      {"paged_memory", &Options.PagedMemory},
      {"paged_debug", &Options.PagedDebug},
      {"scheduled_events", &Options.ScheduledEvents},
      {"notify_cr8_writes", &Options.NotifyCr8Writes},
      {"follow_internal_calls", &Result.FollowInternalCalls},
      {"function_context", &Result.FunctionContext},
      {kX64ReturnStackEvents, &Options.PagedReturnStackEvents},
      {kX64PagedDispatchFrames, &Result.DispatchFrames},
      {"pause_call_sites", &Result.PauseCallSites},
      {"follow_direct_jumps", &Result.FollowDirectJumps}};
  if (const auto *Value = Object->get("uiret_restores_uif")) {
    const auto Flag = Value->getAsBoolean();
    if (!Flag)
      return invalid("uiret_restores_uif must be a boolean");
    Options.UiretRestoresUIF = *Flag;
  }
  for (const auto &[Key, Destination] : Bindings)
    if (const auto *Value = Object->get(Key)) {
      auto Flag = Value->getAsBoolean();
      if (!Flag)
        return invalid(Key + " must be a boolean");
      *Destination = *Flag;
    }
  if (const auto *V = Object->get("native_rtm_abort_steps")) {
    auto Selection = X64RtmAbortSelection::read(*V, ImageBase);
    if (!Selection)
      return Selection.takeError();
    Result.RtmSteps = *Selection;
  }
  if (Result.RtmSteps.Kind != X64RtmAbortSelection::Off &&
      (Options.Profile != X64ContinuationProfile::KernelEventsNoFaultV6 ||
       Options.PagedMemory || Options.ScheduledEvents ||
       Result.NativeRtmRegions || Result.NativeRtmAbortRegions))
    return invalid(
        "native RTM abort steps require successful-RAM kernel-events-v6 "
        "with a single RTM binding and no event scheduler");
  if (const auto *Inline = Object->get(X64RtmFaultCapture::Key);
      Inline || !XbeginObservationJSON.empty()) {
    // Automatic admission makes no CPU assertion. Only remaining native
    // pairs can reach it after the observed instruction is lowered.
    if (Options.Profile != X64ContinuationProfile::KernelEventsNoFaultV6 ||
        (Options.PagedMemory && !Options.PagedReturnStackEvents) ||
        Options.ScheduledEvents || Result.NativeRtmRegions ||
        Result.NativeRtmAbortRegions ||
        (Result.RtmSteps.Kind != X64RtmAbortSelection::Off &&
         Result.RtmSteps.Kind != X64RtmAbortSelection::Probe))
      return invalid("observed XBEGIN fault requires successful-RAM or "
                     "return-stack V6 with a "
                     "single CPU binding and no event scheduler");
    auto Capture =
        XbeginObservationJSON.empty()
            ? X64RtmFaultCapture::read(*Inline, ImageBase,
                                       *Options.PagingAddressBits)
            : X64RtmFaultCapture::bind(*Object, XbeginObservationJSON,
                                       ImageBase, *Options.PagingAddressBits);
    if (!Capture)
      return Capture.takeError();
    Options.ObservedXbeginFault = Capture->Site;
    Result.XbeginFaultReceipt = std::move(Capture->Receipt);
  }
  if (Result.NativeRtmAbortRegions &&
      Options.Profile != X64ContinuationProfile::KernelEventsNoFaultV6)
    return invalid("native RTM abort regions require kernel-events-v6");
  if (Result.NativeRtmRegions &&
      Options.Profile != X64ContinuationProfile::KernelEventsNoFaultV6)
    return invalid("native RTM regions require kernel-events-v6");
  if (Result.NativeRtmRegions && Result.NativeRtmAbortRegions)
    return invalid("select one native RTM environment binding");
  if (Options.ScheduledEvents &&
      (Result.NativeRtmRegions || Result.NativeRtmAbortRegions))
    return invalid("scheduled events require instruction boundaries outside "
                   "native RTM regions");
  if (const auto *Value = Object->get("native_hyperv_hypercall_entry")) {
    auto Entry = integer(*Value);
    if (!Entry)
      return Entry.takeError();
    if (!*Entry)
      return invalid("native_hyperv_hypercall_entry must be nonzero");
    Options.NativeHyperVHypercallEntry = *Entry;
  }
  if (const auto *Value = Object->get("dispatch")) {
    const auto Dispatch = Value->getAsString();
    if (Dispatch != "switch" && Dispatch != "direct")
      return invalid("dispatch must be switch or direct");
    Result.DirectDispatch = Dispatch == "direct";
  }
  if (const auto *Value = Object->get("callee_depth")) {
    auto Depth = integer(*Value);
    if (!Depth)
      return Depth.takeError();
    if (*Depth > limits::pipeline::kX64ContinuationCalleeDepth)
      return invalid("callee_depth exceeds the bounded discovery limit");
    if (!Object->get("entries") || !Result.FollowInternalCalls)
      return invalid("callee_depth requires entries and follow_internal_calls");
    Result.CalleeDepth = unsigned(*Depth);
  }
  const std::pair<llvm::StringRef, uint64_t *> Budgets[] = {
      {"max_instructions", &Options.MaxInstructions},
      {"max_operations", &Options.MaxOperations}};
  for (const auto &[Key, Destination] : Budgets)
    if (const auto *Value = Object->get(Key)) {
      auto Budget = integer(*Value);
      if (!Budget)
        return Budget.takeError();
      if (!*Budget || *Budget > *Destination)
        return invalid(Key + " must be between 1 and " +
                       llvm::Twine(*Destination));
      *Destination = *Budget;
    }
  if (bool(Object->get("entries")) == bool(Object->get("instructions")))
    return invalid("select exactly one of entries or instructions");
  Result.Entries = Object->get("entries") != nullptr;
  if (Object->get("follow_direct_jumps") && !Result.Entries)
    return invalid("follow_direct_jumps requires entries");
  if (Result.DispatchFrames && !Options.PagedReturnStackEvents)
    return invalid("dispatch_frames requires return_stack_events");
  if (Options.PagedReturnStackEvents &&
      (!Result.Entries || !Options.PagedMemory || Options.ScheduledEvents ||
       Result.FunctionContext))
    return invalid("return_stack_events requires paged entries with the "
                   "instruction exit protocol; function_context and "
                   "scheduled_events use separate completion protocols");
  if (Result.FunctionContext &&
      (!Result.Entries || !Result.FollowInternalCalls ||
       Options.Profile != X64ContinuationProfile::KernelEventsNoFaultV6 ||
       Result.NativeRtmRegions || Result.NativeRtmAbortRegions))
    return invalid("function_context requires kernel-events-v6 entries with "
                   "follow_internal_calls, without native RTM regions");
  const auto *Addresses =
      Object->getArray(Result.Entries ? "entries" : "instructions");
  if (!Addresses || Addresses->empty() ||
      Addresses->size() > Options.MaxInstructions)
    return invalid("address selection must be a nonempty bounded array");
  std::set<va_t> Unique;
  for (const auto &Value : *Addresses) {
    auto Address = integer(Value);
    if (!Address)
      return Address.takeError();
    if (!Unique.insert(*Address).second)
      return invalid("duplicate selected address: " + hex(*Address));
    Result.Addresses.push_back(*Address);
  }
  if (const auto *Value = Object->get("function_calls")) {
    const auto *Calls = Value->getAsArray();
    if (!Result.FunctionContext || !Calls || Calls->empty() ||
        Calls->size() > Result.Addresses.size())
      return invalid("function_calls requires function_context and a nonempty "
                     "array of explicit entry interfaces");
    std::set<va_t> Seen, SeenSites;
    const auto Width =
        [](const llvm::json::Value *Value) -> llvm::Expected<unsigned> {
      if (Value)
        if (const auto Bytes = Value->getAsInteger();
            Bytes && (*Bytes == 1 || *Bytes == 2 || *Bytes == 4 || *Bytes == 8))
          return unsigned(*Bytes);
      return invalid("function call widths must be 1, 2, 4 or 8 bytes");
    };
    for (const auto &Value : *Calls) {
      const auto *Call = Value.getAsObject();
      if (!Call)
        return invalid("function call interface must be an object");
      for (const auto &[Key, Unused] : *Call)
        if (Key != "entry" && Key != "abi" && Key != "argument_bytes" &&
            Key != "result_bytes" && Key != "call_sites")
          return invalid("unknown function call interface field: " +
                         llvm::StringRef(Key));
      const auto *EntryValue = Call->get("entry");
      const auto *Arguments = Call->getArray("argument_bytes");
      if (!EntryValue || Call->getString("abi") != "win64" || !Arguments ||
          Arguments->size() > limits::kMaxCallArgs)
        return invalid("function call interface requires entry, abi win64 "
                       "and at most " +
                       llvm::Twine(limits::kMaxCallArgs) +
                       " scalar argument widths");
      auto Entry = integer(*EntryValue);
      if (!Entry)
        return Entry.takeError();
      if (!Unique.count(*Entry) || !Seen.insert(*Entry).second)
        return invalid("function call interface must name a unique explicit "
                       "entry: " +
                       hex(*Entry));
      auto ResultBytes = Width(Call->get("result_bytes"));
      if (!ResultBytes)
        return ResultBytes.takeError();
      X64FunctionCallInterface Interface;
      Interface.Entry = *Entry;
      Interface.ResultBytes = *ResultBytes;
      if (const auto *Value = Call->get("call_sites")) {
        const auto *Sites = Value->getAsArray();
        if (!Sites || Sites->empty() ||
            Sites->size() > Options.MaxInstructions - SeenSites.size())
          return invalid("call_sites must be a nonempty array within the "
                         "selected instruction budget");
        for (const auto &SiteValue : *Sites) {
          auto Site = integer(SiteValue);
          if (!Site)
            return Site.takeError();
          if (!SeenSites.insert(*Site).second)
            return invalid("duplicate function call site: " + hex(*Site));
          Interface.CallSites.push_back(*Site);
        }
      }
      for (const auto &Argument : *Arguments) {
        if (Argument.getAsNull()) {
          Interface.ArgumentBytes.push_back(std::nullopt);
          continue;
        }
        auto Bytes = Width(&Argument);
        if (!Bytes)
          return Bytes.takeError();
        Interface.ArgumentBytes.push_back(*Bytes);
      }
      if (Options.PagedMemory) {
        // Register checks need no guest observation. Stack validation would
        // add faults or page-table effects absent from the original stream;
        // keep every such slot solely in the existing paged state.
        const auto Layout = getTargetRegInfo(Arch::X64).integerArgumentLayout(
            BinaryFormat::COFF);
        for (size_t P = Layout.Registers.size();
             P < Interface.ArgumentBytes.size(); ++P)
          if (Interface.ArgumentBytes[P])
            return invalid("paged function_calls requires context-only stack "
                           "slots (null argument widths)");
      }
      Result.FunctionCalls.push_back(std::move(Interface));
    }
  }
  if (Result.PauseCallSites &&
      llvm::none_of(Result.FunctionCalls,
                    [](const auto &Call) { return !Call.CallSites.empty(); }))
    return invalid("pause_call_sites requires a bound function call site");
  return Result;
}

llvm::json::Array effects(const X64ContinuationInstructionSource &Unit) {
  llvm::json::Array Result;
  for (size_t I = 0; I < Unit.UndefinedEffects.size(); ++I) {
    const auto &Effect = Unit.UndefinedEffects[I];
    Result.push_back(
        llvm::json::Object{{"slot", uint64_t(I)},
                           {"after_operation", uint64_t(Effect.AfterOp)},
                           {"output_space", int64_t(Effect.Output.Space)},
                           {"output_offset", hex(Effect.Output.Offset)},
                           {"output_bytes", int64_t(Effect.Output.Size)},
                           {"bit_offset", int64_t(Effect.BitOffset)},
                           {"bit_count", int64_t(Effect.BitCount)},
                           {"conditional", bool(Effect.When)}});
  }
  for (const auto &Choice : Unit.CompatibilityChoices)
    Result.push_back(llvm::json::Object{
        {"slot", int64_t(Choice.Slot)},
        {"after_profile_transition", "successful_compatibility_return"},
        {"output_space", int64_t(Choice.Output.Space)},
        {"output_offset", hex(Choice.Output.Offset)},
        {"output_bytes", int64_t(Choice.Output.Size)},
        {"bit_offset", 32},
        {"bit_count", 32},
        {"conditional", true}});
  return Result;
}

// This flattened C view is checked field-by-field against the semantic owner's
// versioned layouts. It adds no storage or initialization assumptions.
llvm::json::Array stateDeclaration(llvm::raw_ostream &OS, unsigned Version,
                                   uint64_t Bytes) {
  const auto Type = "neverd_x64_state_v" + std::to_string(Version);
  OS << R"C(
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint64_t Base; uint32_t Limit; uint16_t Selector, Attributes; } neverd_x64_segment;
typedef struct { uint64_t Base; uint16_t Limit, Reserved; uint32_t ReservedTail; } neverd_x64_descriptor_table;
typedef struct { uint32_t Limit; uint16_t Selector, Attributes; } neverd_x64_segment_metadata;
typedef struct {
    _Alignas(16) uint64_t GPR[16];
    uint64_t RFlags, PC, FSBase, GSBase;
    uint8_t ZMM[32][64];
    uint64_t Undefined[8], CR8, KernelGSBase;
    uint32_t MXCSR, ReservedV2;
    uint64_t ReservedTailV2, CR2, ReservedV4;
)C";
  if (Version == 13)
    OS << "    struct { uint64_t GPR[16], RFlags, XState; } SGX;\n";
  else if (Version == 12)
    OS << "    struct { uint64_t XState, XStateMask, CR2, CR8, KernelGSBase; } "
          "SMM;\n";
  else if (Version == 11)
    OS << R"C(
    uint64_t Bounds[4][2], BNDCFGS, BNDSTATUS, XCR0;
    uint8_t MPXSupported, OSXSAVE, InTransaction, ReservedV11[5];
)C";
  else if (Version == 10)
    OS << R"C(
    struct { uint64_t VMCB, GuestXState, HostXState, XStateMask, GPR[14]; } SVM;
)C";
  else
    OS << R"C(
    uint64_t STAR;
    neverd_x64_segment CS, SS;
    uint64_t ReservedV5;
    neverd_x64_descriptor_table GDTR, IDTR;
    neverd_x64_segment LDTR, TR, DS, ES;
    neverd_x64_segment_metadata FS, GS;
    uint8_t Unusable, NMIBlocked, ReservedV6[14];
)C";
  if (Version >= 7 && Version <= 9)
    OS << "    uint64_t SysenterCS, SysenterESP, SysenterEIP, ReservedV7;\n";
  if (Version >= 8 && Version <= 9)
    OS << "    uint8_t UIF, MonitorActive, ReservedV8[14];\n";
  if (Version == 9)
    OS << "    uint64_t FredConfig; uint8_t STIBlocked, PendingDebug, "
          "ReservedV9[6];\n";
  OS << "} " << Type << ";\n";
  llvm::json::Array Fields;
  const auto Field = [&](llvm::StringRef Name, size_t Offset, size_t Bytes) {
    OS << "_Static_assert(offsetof(" << Type << ", " << Name
       << ") == " << Offset << ", \"x64 state offset\");\n";
    OS << "_Static_assert(sizeof(((" << Type << " *)0)->" << Name
       << ") == " << Bytes << ", \"x64 state field size\");\n";
    Fields.push_back(llvm::json::Object{{"name", Name},
                                        {"offset", uint64_t(Offset)},
                                        {"bytes", uint64_t(Bytes)}});
  };
#define FIELD(Type, CName, Member)                                             \
  Field(#CName, offsetof(Type, Member), sizeof(((Type *)nullptr)->Member))
  FIELD(X64ContinuationStateV1, GPR, GPR);
  FIELD(X64ContinuationStateV1, RFlags, RFlags);
  FIELD(X64ContinuationStateV1, PC, PC);
  FIELD(X64ContinuationStateV1, FSBase, FSBase);
  FIELD(X64ContinuationStateV1, GSBase, GSBase);
  FIELD(X64ContinuationStateV1, ZMM, ZMM);
  FIELD(X64ContinuationStateV1, Undefined, Undefined);
  FIELD(X64ContinuationStateV2, CR8, CR8);
  FIELD(X64ContinuationStateV2, KernelGSBase, KernelGSBase);
  FIELD(X64ContinuationStateV2, MXCSR, MXCSR);
  FIELD(X64ContinuationStateV2, ReservedV2, Reserved);
  FIELD(X64ContinuationStateV2, ReservedTailV2, ReservedTail);
  FIELD(X64ContinuationStateV4, CR2, CR2);
  FIELD(X64ContinuationStateV4, ReservedV4, Reserved);
  if (Version == 13) {
    FIELD(X64ContinuationStateV13, SGX, SGX);
  } else if (Version == 12) {
    FIELD(X64ContinuationStateV12, SMM, SMM);
  } else if (Version == 11) {
    FIELD(X64ContinuationStateV11, Bounds, Bounds);
    FIELD(X64ContinuationStateV11, BNDCFGS, BNDCFGS);
    FIELD(X64ContinuationStateV11, BNDSTATUS, BNDSTATUS);
    FIELD(X64ContinuationStateV11, XCR0, XCR0);
    FIELD(X64ContinuationStateV11, MPXSupported, MPXSupported);
    FIELD(X64ContinuationStateV11, OSXSAVE, OSXSAVE);
    FIELD(X64ContinuationStateV11, InTransaction, InTransaction);
    FIELD(X64ContinuationStateV11, ReservedV11, Reserved);
  } else if (Version == 10) {
    FIELD(X64ContinuationStateV10, SVM, SVM);
  } else {
    FIELD(X64ContinuationStateV5, STAR, STAR);
    FIELD(X64ContinuationStateV5, CS, CS);
    FIELD(X64ContinuationStateV5, SS, SS);
    FIELD(X64ContinuationStateV5, ReservedV5, Reserved);
    FIELD(X64ContinuationStateV6, GDTR, GDTR);
    FIELD(X64ContinuationStateV6, IDTR, IDTR);
    FIELD(X64ContinuationStateV6, LDTR, LDTR);
    FIELD(X64ContinuationStateV6, TR, TR);
    FIELD(X64ContinuationStateV6, DS, DS);
    FIELD(X64ContinuationStateV6, ES, ES);
    FIELD(X64ContinuationStateV6, FS, FS);
    FIELD(X64ContinuationStateV6, GS, GS);
    FIELD(X64ContinuationStateV6, Unusable, Unusable);
    FIELD(X64ContinuationStateV6, NMIBlocked, NMIBlocked);
    FIELD(X64ContinuationStateV6, ReservedV6, Reserved);
  }
  if (Version >= 7 && Version <= 9) {
    FIELD(X64ContinuationStateV7, SysenterCS, SysenterCS);
    FIELD(X64ContinuationStateV7, SysenterESP, SysenterESP);
    FIELD(X64ContinuationStateV7, SysenterEIP, SysenterEIP);
    FIELD(X64ContinuationStateV7, ReservedV7, Reserved);
  }
  if (Version >= 8 && Version <= 9) {
    FIELD(X64ContinuationStateV8, UIF, UIF);
    FIELD(X64ContinuationStateV8, MonitorActive, MonitorActive);
    FIELD(X64ContinuationStateV8, ReservedV8, Reserved);
  }
  if (Version == 9) {
    FIELD(X64ContinuationStateV9, FredConfig, FredConfig);
    FIELD(X64ContinuationStateV9, STIBlocked, STIBlocked);
    FIELD(X64ContinuationStateV9, PendingDebug, PendingDebug);
    FIELD(X64ContinuationStateV9, ReservedV9, Reserved);
  }
#undef FIELD
  OS << "_Static_assert(sizeof(" << Type << ") == " << Bytes
     << ", \"x64 state size\");\n";
  OS << "_Static_assert(_Alignof(" << Type
     << ") == " << alignof(X64ContinuationStateV6)
     << ", \"x64 state alignment\");\n";
  return Fields;
}

void driver(llvm::raw_ostream &OS,
            llvm::ArrayRef<X64ContinuationInstructionSource> Units,
            bool FollowInternalCalls, bool FunctionContext,
            const X64FunctionCallSitePauses &CallSitePauses,
            const X64RtmAbortDispatch &Rtm) {
  OS << R"C(
/* State and budget are accessible and disjoint from each other and guest RAM.
 * Every successful instruction consumes one step, including exiting transfers.
 * Native requests and invalid-state rejection consume none. The environment
 * may change all state at a stopping boundary before resuming.
 * Arbitrary-value slots are caller-selected per dynamic instruction;
 * leaving them unchanged selects a subset of permitted executions.
 * 0..7,10..14: instruction exits; 8: outside selection; 9: budget exhausted.
 * MPX #BR counts one attempt and stops at the original faulting PC. */
)C";
  OS << (FollowInternalCalls
             ? "/* CALL/RET continue only when their actual target is "
               "selected.\n"
               " * The physical stack owns return PCs; no host call stack is "
               "used. */\n"
             : "/* CALL/RET stop even when their target is selected. */\n");
  const auto Version = Units.front().StateVersion;
  OS << "uint64_t neverd_x64_continue" << (FunctionContext ? "_function" : "")
     << "_v" << Version << "(neverd_x64_state_v" << Version
     << " *state, uint64_t *budget"
     << (FunctionContext ? ", neverd_x64_function_context_v1 *function" : "")
     << ") {\n";
  if (FunctionContext)
    emitX64FunctionContextGuard(OS);
  Rtm.declare(OS, Units);
  OS << R"C(
    uint64_t last = 8;
    while (*budget) {
        uint64_t status;
        switch (state->PC) {
)C";
  for (const auto &Unit : Units) {
    OS << "        case " << hex(Unit.Address) << "ULL: ";
    if (CallSitePauses.emit(OS, Unit.Address, ""))
      continue;
    if (Rtm.contains(Unit.Address)) {
      Rtm.emit(OS, Unit.Function.Name);
      OS << " break;\n";
    } else if (FunctionContext) {
      OS << "\n";
      emitX64FunctionContextStep(OS, Unit, "            ");
      OS << "            break;\n";
    } else {
      OS << "status = " << Unit.Function.Name << "((uint8_t *)state); break;\n";
    }
  }
  OS << "        default: return last == "
     << uint64_t(X64ContinuationExitV1::Jump) << " ? "
     << uint64_t(X64ContinuationExitV1::Jump) << " : 8;\n"
     << "        }\n        if (status == "
     << uint64_t(X64ContinuationExitV1::NativeInstruction)
     << " || status == " << uint64_t(X64ContinuationExitV1::InvalidState)
     << ") return status;\n        --*budget;\n";
  if (FollowInternalCalls) {
    // Test the actual post-transfer PC, including a RET through changed guest
    // memory. An external transfer still reports its boundary when it consumes
    // the last budget unit; an internal transfer leaves execution budget-bound.
    OS << "        if (status == " << uint64_t(X64ContinuationExitV1::Call)
       << " || status == " << uint64_t(X64ContinuationExitV1::Return)
       << ") {\n            switch (state->PC) {\n";
    for (const auto &Unit : Units)
      OS << "            case " << hex(Unit.Address) << "ULL:\n";
    OS << "                break;\n            default: return status;\n"
          "            }\n            last = status;\n            continue;\n"
          "        }\n";
  }
  OS << "        if (status != " << uint64_t(X64ContinuationExitV1::Continue)
     << " && status != " << uint64_t(X64ContinuationExitV1::Jump)
     << ") return status;\n        last = status;\n    }\n    return 9;\n}\n";
}
} // namespace

llvm::Expected<X64ContinuationExport>
exportX64Continuation(const BinaryImage &Image, llvm::StringRef RequestJSON,
                      bool UseLLVM, DebugContext *Debug) {
  return exportX64ContinuationWithObservation(Image, RequestJSON, UseLLVM,
                                              Debug, {});
}

static llvm::Expected<X64ContinuationExport>
exportContinuation(const BinaryImage &Image, llvm::StringRef RequestJSON,
                   bool UseLLVM, DebugContext *Debug,
                   llvm::StringRef XbeginObservationJSON,
                   std::optional<va_t> ReturnStackEntry) {
  constexpr auto Limit = limits::pipeline::kX64ContinuationRequestBytes;
  if (RequestJSON.empty() || RequestJSON.size() > Limit ||
      XbeginObservationJSON.size() > Limit)
    return invalid(
        "x64 continuation request size is outside its allowed limit");
  auto Binding = llvm::json::parse(RequestJSON);
  if (!Binding)
    return Binding.takeError();
  if (ReturnStackEntry) {
    auto *Object = Binding->getAsObject();
    if (!Object)
      return invalid("expected a paged return entry request object");
    Object->try_emplace("paged_memory", true);
    Object->try_emplace(kX64ReturnStackEvents, true);
    Object->try_emplace("entries", llvm::json::Array{hex(*ReturnStackEntry)});
  }
  auto Request = readRequest(*Binding, Image.Base, XbeginObservationJSON);
  if (!Request)
    return Request.takeError();
  if (RequestJSON.size() + XbeginObservationJSON.size() > Limit &&
      llvm::formatv("{0}", *Binding).str().size() > Limit)
    return invalid("bound x64 continuation request exceeds the request limit");
  if (Image.Arch != Arch::X64)
    return invalid("x64 continuation source requires an x86-64 image");
  if (ReturnStackEntry) {
    if (!Request->Options.PagedReturnStackEvents ||
        !llvm::is_contained(Request->Addresses, *ReturnStackEntry))
      return invalid("the requested return stack entry must be enabled and "
                     "included in the selected entries");
    Request->Addresses = {*ReturnStackEntry};
    (*Binding->getAsObject())["entries"] =
        llvm::json::Array{hex(*ReturnStackEntry)};
  }
  llvm::json::Array Regions;
  std::set<va_t> TransferJumps;
  std::vector<va_t> Addresses = Request->Addresses;
  llvm::json::Array DispatchFrames;
  if (Request->DispatchFrames ||
      (ReturnStackEntry &&
       !Binding->getAsObject()->get(kX64PagedDispatchFrames))) {
    auto Frames = selectX64PagedDispatchFrames(
        Image, Request->Addresses, Addresses, Request->DispatchFrames);
    if (!Frames)
      return Frames.takeError();
    DispatchFrames = std::move(*Frames);
  }
  if (Request->Entries) {
    auto Selection = selectX64SpecialRegions(
        Image, Addresses, Request->Options, Request->CalleeDepth,
        Request->FollowDirectJumps, Request->NativeRtmAbortRegions,
        Request->RtmSteps, Request->NativeRtmRegions, Debug,
        Request->Options.PagedReturnStackEvents);
    if (!Selection)
      return Selection.takeError();
    Addresses = std::move(Selection->Addresses);
    Regions = std::move(Selection->Regions);
    TransferJumps = std::move(Selection->UnprovedJumps);
  }
  auto Units =
      Request->Options.PagedReturnStackEvents
          ? buildX64PagedReturnEntryBodies(Image, Addresses, Request->Options)
          : buildX64ContinuationSource(Image, Addresses, Request->Options);
  if (!Units)
    return Units.takeError();
  auto CallSites =
      bindX64FunctionCallSites(Image, Request->FunctionCalls, *Units);
  if (!CallSites)
    return CallSites.takeError();
  const X64FunctionCallSitePauses CallSitePauses(
      Request->PauseCallSites ? llvm::ArrayRef(*CallSites)
                              : llvm::ArrayRef<X64FunctionCallSite>());
  if (Request->Options.PagedMemory &&
      (Request->NativeRtmAbortRegions || Request->NativeRtmRegions ||
       Request->DirectDispatch))
    return invalid("paged memory requires its bounded paged dispatcher");
  std::vector<MedFunc> Functions;
  const std::map<va_t, SourceFunctionTypeHint> PagedCallees{
      {kX64PagedAccessAddress, x64PagedAccessSourceABI()}};
  const char *PagedAccessName = Request->Options.PagedDebug
                                    ? kX64PagedDebugAccessName
                                    : kX64PagedAccessName;
  const std::map<va_t, std::string> PagedNames{
      {kX64PagedAccessAddress, PagedAccessName}};
  llvm::json::Array Manifest;
  std::vector<X64RtmAbortStep> RtmSteps;
  std::optional<std::string> FaultStep;
  size_t Native = 0;
  uint64_t Work = Units->size();
  const auto AddFunction = [&](const LowFunc &Low,
                               const SourceFunctionTypeHint &ABI,
                               bool ObservedFault = false) -> llvm::Error {
    for (const auto &Block : Low.Blocks) {
      if (Block.Ops.size() > Request->Options.MaxOperations - Work)
        return invalid("continuation source operation budget exhausted");
      Work += Block.Ops.size();
    }
    if (ObservedFault) {
      FaultStep = renderX64RtmFaultStep(Low);
      if (FaultStep)
        return llvm::Error::success();
    }
    LowToMedConverter Converter;
    std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, ABI}};
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    if (Request->Options.PagedMemory)
      Converter.setSourceCalleeTypeHints(&PagedCallees);
    auto Function = Converter.convert(Low, Arch::X64);
    if (Request->Options.PagedMemory)
      for (auto &Block : Function.Blocks)
        for (auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.SourceCallHint) {
            auto Hint =
                std::make_shared<SourceCallTypeHint>(*Op.SourceCallHint);
            Hint->TargetName = PagedNames.at(Hint->TargetAddress);
            Op.SourceCallHint = std::move(Hint);
          }
    Function.SourceTypeHint = ABI;
    inferMedTypes(Function, Arch::X64);
    if (Request->Options.PagedMemory)
      recoverCallAbi(Function, Arch::X64, PagedNames);
    if (!verifyMedFunc(Function, "x64-continuation-export"))
      return invalid("x64 continuation source failed MedIR verification");
    Functions.push_back(std::move(Function));
    return llvm::Error::success();
  };
  if (Request->Options.EventDelivery) {
    auto Event = buildX64ContinuationEventSource(Request->Options);
    if (!Event)
      return Event.takeError();
    if (auto Error = AddFunction(Event->Function, Event->SourceABI))
      return std::move(Error);
  }
  for (const auto &Unit : *Units) {
    if (Unit.EntryValidation)
      if (auto Error = AddFunction(*Unit.EntryValidation, Unit.SourceABI))
        return std::move(Error);
    if (auto Error = AddFunction(
            Unit.Function, Unit.SourceABI,
            !Request->Options.PagedReturnStackEvents &&
                Request->Options.observedXbeginFaultAt(Unit.Address)))
      return std::move(Error);
    if (Request->Options.PagedReturnStackEvents)
      Functions.back().Name += "_after_fetch";
    bool NativeBoundary = Unit.RequiresNativeExecution;
    if (NativeBoundary && Request->RtmSteps.Kind != X64RtmAbortSelection::Off &&
        Request->RtmSteps.covers(Unit.Address) &&
        x86TransactionBeginEncoding(Unit.Bytes, Unit.Address, true)) {
      if (auto Pair = readX64RtmAbortRegion(
              Image, Unit.Address, *Request->Options.PagingAddressBits)) {
        if (Request->RtmSteps.Qemu && !Request->RtmSteps.Qemu->admitsAddresses(
                                          Unit.Bytes, Pair->Bytes.size(),
                                          *Request->Options.PagingAddressBits))
          return invalid(
              "captured RTM instruction or fallback address is invalid");
        // The existing instruction function validates all V6 state before
        // returning NativeInstruction. Keep it as the guard for the bound step.
        if (Request->RtmSteps.Kind != X64RtmAbortSelection::Unadvertised)
          Functions.back().Name += "_guard";
        RtmSteps.push_back({Unit.Function.Name, std::move(*Pair)});
        NativeBoundary = Request->RtmSteps.canDecline();
      }
    }
    Native += NativeBoundary;
    llvm::json::Object Site{
        {"pc", hex(Unit.Address)},
        {"bytes", llvm::toHex(Unit.Bytes)},
        {"native_boundary", NativeBoundary},
        {"rtm_body", Unit.SupportsRtmBody},
        {"diagnostic", Unit.RequiresNativeExecution && !NativeBoundary
                           ? std::string()
                           : Unit.Diagnostic},
        {"name", Unit.Function.Name},
        {"arbitrary_effects", effects(Unit)}};
    if (Unit.PagedEntryDomain)
      Site["paged_entry_domain"] = Unit.PagedEntryDomain;
    Manifest.push_back(std::move(Site));
  }
  if (Request->RtmSteps.Qemu && RtmSteps.empty())
    return invalid(
        "captured RIP does not select an immediate XBEGIN/XABORT pair");
  X64ContinuationExport Result;
  llvm::raw_string_ostream OS(Result.Source);
  const auto Version = Units->front().StateVersion;
  const auto Profile = Version == 13   ? "native-sgx-v13"
                       : Version == 11 ? "intel-mpx-v11"
                       : Version == 12 ? "native-smm-v12"
                       : Version == 10 ? "amd-svm-v10"
                       : Version == 9  ? "intel-fred-return-v9"
                       : Version == 8  ? "intel-user-interrupt-v8"
                       : Version == 7  ? "intel-fast-system-v7"
                                       : "kernel-events-v6";
  OS << "/* Explicit x64 " << Profile
     << " state source. See the paired "
        "manifest\n"
        " * for original bytes, native bindings and invocation domain. This "
        "is\n"
        " * a selected instruction region; it does not declare an ordinary "
        "ABI. */\n";
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.UseUnalignedPointers = false;
  Options.PreserveLLVMFunctionTypes = Request->Options.PagedMemory;
  if (UseLLVM && !Functions.empty()) {
    llvm::LLVMContext Context;
    std::vector<char> Bodies(Functions.size(), 1);
    if (Request->Options.PagedMemory) {
      const auto &ABI = PagedCallees.begin()->second;
      MedFunc Import;
      Import.Entry = kX64PagedAccessAddress;
      Import.Name = PagedAccessName;
      Import.ReturnType = ABI.ReturnType;
      Import.SourceTypeHint = ABI;
      for (const auto &P : ABI.Parameters) {
        MedVar V;
        V.Kind = MedVar::Param;
        V.TheArch = Arch::X64;
        V.Id = Import.Params.size();
        V.Size = P.Location.ValueBytes;
        V.RegOff = P.Location.RegisterOffset;
        Import.Params.push_back(V);
        Import.TypedParams.push_back({P.Name, P.Type});
      }
      Functions.push_back(std::move(Import));
      Bodies.push_back(0);
    }
    auto Module =
        Request->Options.PagedMemory
            ? MedLLVMEmitter().emit(Functions, Context, "paged", Arch::X64, {},
                                    nullptr, BinaryFormat::ELF, false, &Bodies)
            : MedLLVMEmitter().emit(Functions, Context);
    if (Module)
      // The event producer is first. Borrow its name only after vector growth
      // and only on the LLVM route that consumes the declared object contract.
      preserveX64StateObjectPointers(
          *Module, Units->front().StateBytes,
          Request->Options.EventDelivery
              ? llvm::StringRef(Functions.front().Name)
              : llvm::StringRef());
    if (!Module || llvm::verifyModule(*Module, &llvm::errs()) ||
        !LLVMCEmitter().emit(*Module, OS, Options))
      return invalid("x64 continuation LLVM C emission failed");
  } else if (!Functions.empty()) {
    std::vector<HighFunc> High(Functions.size());
    const auto Convert = [&](auto Claim, size_t Total) {
      MedToHighConverter Converter;
      if (Request->Options.PagedMemory)
        Converter.setFuncNames(&PagedNames);
      for (size_t I = Claim(); I < Total; I = Claim())
        High[I] = Converter.convert(Functions[I], Arch::X64);
    };
    if (Functions.size() < limits::kMinParallelIRWorkItems ||
        workerThreadCount() <= 1) {
      size_t Next = 0;
      Convert([&] { return Next++; }, Functions.size());
    } else {
      // Event delivery and instruction guards vary in cost. Each worker owns
      // its converter and result slots; emission keeps the original order.
      std::vector<uint64_t> Weight(Functions.size(), 1);
      for (size_t I = 0; I < Functions.size(); ++I)
        for (const auto &Block : Functions[I].Blocks)
          Weight[I] += Block.Ops.size() + Block.Phis.size();
      parallelForEachWeighted(Weight, Convert);
    }
    if (!HighCEmitter().emit(High, OS, Options))
      return invalid("x64 continuation HighC emission failed");
  }
  // The emitter owns feature-test macros and system-header ordering. State
  // declarations need not precede byte-pointer steps; inserting their headers
  // first would freeze libc feature selection before the emitter's macros.
  auto Fields = stateDeclaration(OS, Version, Units->front().StateBytes);
  if (FaultStep)
    OS << *FaultStep;
  llvm::json::Array RtmStepReceipts;
  if (!RtmSteps.empty())
    RtmStepReceipts =
        emitX64RtmAbortSteps(OS, RtmSteps, Request->RtmSteps.Kind);
  if (Request->Options.EventDelivery || Request->Options.ScheduledEvents) {
    OS << R"C(
/* The producer selects the event and supplies architectural restart state.
 * Delivery stops at handler entry: 7=delivered, 15=blocked, 5=invalid.
)C";
    OS << (Request->Options.PagedMemory
               ? " * Paged entry retains faults, partial frames and event "
                 "acceptance. */\n"
               : " * No host exceptions are caught; all delivery RAM must be "
                 "accessible. */\n");
    OS << R"C(enum neverd_x64_event_kind_v1 {
    NEVERD_X64_EVENT_FAULT=0, NEVERD_X64_EVENT_TRAP=1,
    NEVERD_X64_EVENT_INTERRUPT=2, NEVERD_X64_EVENT_NMI=3,
    NEVERD_X64_EVENT_SOFTWARE=4, NEVERD_X64_EVENT_INSTRUCTION_BREAKPOINT=5,
    NEVERD_X64_EVENT_ABORT=6
};
typedef struct neverd_x64_event_v1 {
    uint64_t SavedPC, ErrorCode, FaultAddress;
    uint8_t Vector, Kind, STIBlocked, SSBlocked, NMIBlockedBySTI,
            RepeatedString, Reserved[2];
} neverd_x64_event_v1;
)C";
    if (!Request->Options.PagedMemory)
      OS << R"C(uint64_t neverd_x64_deliver_event_v6(neverd_x64_state_v6 *state,
                                    const neverd_x64_event_v1 *event) {
    return neverd_x64_deliver_event_body_v6((void *)state, (void *)event);
}
)C";
    OS << "_Static_assert(sizeof(neverd_x64_event_v1) == "
       << sizeof(X64ContinuationEventV1) << ", \"event input size\");\n";
#define EVENT_FIELD(Member)                                                    \
  OS << "_Static_assert(offsetof(neverd_x64_event_v1, " #Member ") == "        \
     << offsetof(X64ContinuationEventV1, Member)                               \
     << ", \"event input offset\");\n"
    EVENT_FIELD(SavedPC);
    EVENT_FIELD(ErrorCode);
    EVENT_FIELD(FaultAddress);
    EVENT_FIELD(Vector);
    EVENT_FIELD(Kind);
    EVENT_FIELD(STIBlocked);
    EVENT_FIELD(SSBlocked);
    EVENT_FIELD(NMIBlockedBySTI);
    EVENT_FIELD(RepeatedString);
    EVENT_FIELD(Reserved);
#undef EVENT_FIELD
  }
  llvm::json::Array FunctionCalls;
  llvm::json::Array FunctionCallSites;
  std::optional<llvm::json::Object> ReturnStackContract;
  const auto FunctionNames =
      x64FunctionContextNames(Request->Options.PagedDebug);
  CallSitePauses.declare(OS);
  if (Request->Options.PagedMemory) {
    if (Request->FunctionContext)
      emitX64FunctionContext(OS, Version, Request->Addresses,
                             Request->Options.PagedDebug);
    emitX64PagedDriver(
        OS, *Units, Request->Options, Request->FollowInternalCalls,
        Request->FunctionContext, CallSitePauses,
        Request->Options.PagedReturnStackEvents ? &TransferJumps : nullptr,
        UseLLVM);
    if (Request->Options.PagedReturnStackEvents) {
      ReturnStackContract =
          emitX64ReturnStackEntries(OS, Image, Request->Addresses,
                                    TransferJumps, Request->Options.PagedDebug);
      if (!DispatchFrames.empty()) {
        OS << "\nextern uint64_t neverd_x64_paged_transfer_v1("
              "uint8_t *context, uint64_t *instruction, uint64_t *target, "
              "uint64_t *sp, uint64_t *rax);\n";
        (*ReturnStackContract)[kX64PagedDispatchFrames] =
            std::move(DispatchFrames);
        (*ReturnStackContract)["transfer_receipt"] =
            "neverd_x64_paged_transfer_v1";
      }
    }
  } else {
    if (Request->FunctionContext)
      emitX64FunctionContext(OS, Version, Request->Addresses);
    const X64RtmAbortDispatch Rtm(Request->RtmSteps.Kind, RtmSteps);
    if (Request->DirectDispatch) {
      emitX64SpecialRegionDriver(OS, *Units, Request->FollowInternalCalls,
                                 Request->FunctionContext, CallSitePauses, Rtm);
    } else {
      driver(OS, *Units, Request->FollowInternalCalls, Request->FunctionContext,
             CallSitePauses, Rtm);
    }
    if (Request->FunctionContext)
      emitX64FunctionContextAdapter(OS, Version);
    emitX64ContinuationEnvironment(OS, Version, false);
    if (Request->FunctionContext)
      emitX64ContinuationEnvironment(OS, Version, true);
  }
  if (Request->Options.ScheduledEvents)
    emitX64ContinuationSchedule(
        OS, *Units, Request->FollowInternalCalls, Request->FunctionContext,
        Request->Options, *CallSites,
        Request->PauseCallSites ? &CallSitePauses : nullptr);
  FunctionCalls = emitX64FunctionCalls(
      OS, Request->FunctionCalls, Request->Options.PagedMemory,
      Request->Options.ScheduledEvents, Request->Options.PagedDebug);
  FunctionCallSites = emitX64FunctionCallSites(
      OS, *CallSites, Request->Options.PagedMemory,
      Request->Options.ScheduledEvents, Request->PauseCallSites,
      Request->Options.PagedDebug);
  llvm::json::Array RtmAborts;
  if (Request->NativeRtmAbortRegions)
    RtmAborts = emitX64RtmAbortEnvironment(OS, Image, *Units,
                                           *Request->Options.PagingAddressBits);
  llvm::json::Object Rtm;
  if (Request->NativeRtmRegions) {
    auto Environment =
        emitX64RtmEnvironment(OS, *Units, *Request->Options.PagingAddressBits,
                              Request->FollowInternalCalls);
    if (!Environment)
      return Environment.takeError();
    Rtm = std::move(*Environment);
  }
  if (Result.Source.size() > limits::pipeline::kX64ContinuationSourceBytes)
    return invalid("x64 continuation source exceeds the output size limit");
  llvm::json::Object Report{
      {"schema_version", 2},
      {"profile", Profile},
      {"interface", "explicit-machine-state"},
      {"environment_driver",
       Request->Options.PagedReturnStackEvents ? kX64ReturnStackResume
       : Request->Options.PagedMemory
           ? "neverd_x64_run_paged_v6"
           : "neverd_x64_run_v" + std::to_string(Version)},
      {"event_delivery", Request->Options.EventDelivery},
      {"paged_memory", Request->Options.PagedMemory},
      {"paged_debug", Request->Options.PagedDebug},
      {"scheduled_events", Request->Options.ScheduledEvents},
      {"scheduled_event_driver",
       Request->Options.ScheduledEvents
           ? (Request->Options.PagedMemory
                  ? "neverd_x64_continue_paged_events_v6"
                  : "neverd_x64_continue_events_v6")
           : "disabled"},
      {"scheduled_event_domain",
       Request->Options.ScheduledEvents
           ? (Request->Options.PagedMemory
                  ? "instruction/REP-element IRQ/NMI over paged RAM; "
                    "acknowledge after acceptance even on secondary "
                    "faults; persistent inhibition; bounded polls; "
                    "producer-owned arrival and controller priority"
                  : "instruction-boundary IRQ/NMI; bounded "
                    "producer polls; acknowledge only after "
                    "delivery; persistent STI/MOV-SS "
                    "shadows; controller selection and "
                    "priority remain producer-owned")
           : "disabled"},
      {"event_delivery_domain",
       Request->Options.EventDelivery
           ? "separate IA-32e event entry: CPL0..3, 64-bit or compatibility "
             "source; explicit selected event, saved PC, error code, CR2 and "
             "shadows; successful descriptor/TSS/stack RAM; no nested delivery "
             "faults, CET, FRED, SMM or enclave transitions; canonical UD2 "
             "and register or successful-RAM DIV/IDIV at 8/16/32/64 bits "
             "produce #UD/#DE"
           : "disabled"},
      {"environment_binding",
       Request->Options.PagedMemory
           ? "owned paged RAM; scalar/legacy SSE instruction and REP-element "
             "commit; SSE/SSE2 target, explicit unaligned SSE #AC profile "
             "when active; recursive fault delivery"
           : "explicit full-state callback; separately bounded"},
      {"call_return_policy",
       Request->FollowInternalCalls && !Request->Options.PagedReturnStackEvents
           ? "follow-selected-targets"
           : "stop"},
      {"coverage",
       "selected instruction regions; external transfers and native or context "
       "boundaries require the environment"},
      {"source_route", UseLLVM ? "llvm" : "high"},
      {"source_sha256",
       llvm::toHex(
           llvm::SHA256::hash(llvm::arrayRefFromStringRef(Result.Source)),
           true)},
      {"state_version", Version},
      {"state_bytes", Units->front().StateBytes},
      {"state_alignment", uint64_t(alignof(X64ContinuationStateV6))},
      {"state_fields", std::move(Fields)},
      {"request", std::move(*Binding)},
      {"total", uint64_t(Units->size())},
      {"lowered_operations", Work},
      {"modeled", uint64_t(Units->size() - Native)},
      {"native_requests", uint64_t(Native)},
      {"regions", std::move(Regions)},
      {"units", std::move(Manifest)},
      {"domain",
       (Version == 11
            ? "CPL0 64-bit MPX with explicit bounds, BNDCFGS, BNDSTATUS, "
              "CPUID MPX, CR4.OSXSAVE and XCR0; no RTM/HLE; original near "
              "branches own conditional bounds initialization; #BR publishes "
              "BNDSTATUS and stops at the faulting PC with status 14 before "
              "exception delivery; host MPX disabled or BNDPRESERVE set; "
              "no host MPX instruction execution; CET/FRED disabled; "
        : Version == 13
            ? "native CPL3 code64 SGX, XCR0=7, IF=1, IOPL=0, CET disabled; "
              "ENCLU leaves 2/3/4 with optional segment, address-size and "
              "final "
              "REX prefixes; explicit GPR, flags and "
              "x87/SSE/AVX transported to immutable original executable "
              "ENCLU; original next-PC and native AEP/continuations retained; "
              "compiler frame abandoned; native EPC/TCS/SSA, FS/GS caches "
              "and other untransported state already match the original "
              "environment; accessible disjoint state/image/compiler storage; "
              "no faults or asynchronous delivery during input transport; "
              "subsequent enclave execution and AEX/ERESUME belong to native "
              "SGX hardware and the original runtime; "
        : Version == 12
            ? "native active SMM, code64, XCR0=7; canonical RSM only; "
              "software CR2/CR8/KernelGSBase and x87/SSE/AVX restored; "
              "hardware SMRAM owns remaining RSM banks; terminal transfer "
              "abandons the compiler frame; no SMI entry emulation, CET, "
              "VMX/SVM, enclave, asynchronous delivery or faults; "
        : Version == 10
            ? "native CPL0 AMD SVM; unchanged XCR0=7; explicit GPR, x87, "
              "XMM/YMM, MXCSR and CR2; native VMM owns VMCB, VM_HSAVE_PA, GIF, "
              "intercepts, debug/supervisor banks and mappings; FS/GS, "
              "KernelGSBase and CR8 agree with state and are guest-preserved; "
              "guest system changes preserve the compiler ABI; distinct "
              "64-byte-aligned standard 832-byte XSAVE images; code, state, "
              "buffers and compiler stack stay mapped and disjoint from "
              "guest writes and hardware-written VMCB/VM_HSAVE_PA pages; "
              "no nested SVM, SEV-ES, SMM or CET; VMEXIT stops "
              "with status 13, including invalid VMCBs; "
        : Version == 9
            ? "Intel FRED enabled; canonical ERETS/ERETU at CPL0; "
              "64-bit entry; ERETU permits compatibility return with explicit "
              "conditional GPR choices; explicit stack-level and event "
              "outputs; "
              "CET and RTM disabled; outside VMX non-root execution; "
              "no pending debug exception at entry; "
        : Version == 8
            ? "Intel UINTR enabled; CET/FRED disabled; outside enclaves/RTM; "
              "UIRET/CLUI/STUI/TESTUI "
              "accept CPL0..3 with declared UIRET_UIF; live UIF and monitor "
              "validity; "
              "SYSENTER accepts CPL0..3, other steps CPL0; live SYSENTER MSRs; "
              "64-bit entry; pending delivery belongs to the environment; "
        : Version == 7
            ? "Intel SEP; CET/FRED disabled; SYSENTER accepts CPL0..3, other "
              "steps CPL0; "
              "64-bit entry; live SYSENTER MSRs with declared processor width; "
            : "CPL0 64-bit entry; CET/FRED disabled; ") +
           std::string(
               Version >= 9
                   ? ""
                   : "16/32/64-bit IRET/RETF require canonical raw frame RIP; "
                     "compatibility targets own eight conditional "
                     "GPR high-half choices; ") +
           std::string(Version >= 10
                           ? "declared MXCSR mask; "
                           : "valid caches; declared active paging and "
                             "MXCSR mask; ") +
           std::string(Request->Options.NativeHyperVHypercallEntry
                           ? "returning x64 Hyper-V TLFS page ABI; inputs "
                             "RCX/RDX/R8/XMM0..5 and guest RAM; outputs "
                             "RAX/RCX/RDX/R8/XMM0..5; other represented state "
                             "and compiler environment preserved; "
                             "SetVpRegisters refused; service writes exclude "
                             "state, budget, code and compiler stack; "
                           : "") +
           std::string(
               Request->Options.NativeHleSteps
                   ? "native HLE operations with PAUSE before state "
                     "publication; "
                     "entry outside external HLE/RTM; long-mode LAHF; "
                     "nonfaulting original RAM excludes state, budget, code "
                     "and compiler frame; no transaction or fault "
                     "serialization; "
                   : "") +
           std::string(Request->Options.NativeSnpInstructions
                           ? "native SNP supervisor RMP/paging environment; "
                             "nonfaulting completion; instruction memory, RMP "
                             "and changed mappings exclude state, budget, "
                             "generated code and compiler frame; "
                           : "") +
           std::string(Request->Options.NativeSevGuestExit
                           ? "returning SEV-ES GHCB/MSR service and optional "
                             "RAX VMGEXITParameter; private CPU state and "
                             "compiler environment preserved; service memory "
                             "excludes state, budget, code and compiler stack; "
                             "non-SEV-ES VMMCALL fallback excluded; "
                           : "") +
           std::string(Request->Options.NativeKvmHypercalls
                           ? "returning KVM ABI with RAX number/result and "
                             "RBX/RCX/RDX/RSI arguments; service depends only "
                             "on those inputs and mapped guest RAM; other "
                             "represented state and compiler environment "
                             "preserved; service writes exclude state, "
                             "budget, generated code and compiler stack; "
                           : "") +
           std::string(Request->Options.NativeDebugRegisterAccess
                           ? "native supervisor DR0..3/DR6/DR7; valid values; "
                             "GD and breakpoints do not trap generated code, "
                             "state or compiler stack; "
                           : "") +
           std::string(Request->Options.NativePageGlobalAccess
                           ? "native CR4 with PGE-only writes and actual TLB "
                             "invalidation; stable compiler mappings; "
                           : "") +
           std::string(Version == 13 ? "during input transport: " : "") +
           std::string("successful sequential RAM; no MMIO, "
                       "concurrent writes or memory faults; ") +
           std::string(Request->Options.ScheduledEvents
                           ? "explicit IRQ/NMI polling at instruction "
                             "boundaries; no intra-instruction events; "
                           : "no asynchronous events; ") +
           std::string(
               "exact "
               "immutable "
               "instruction bytes; accessible disjoint state and budget; "
               "native "
               "bindings require the declared executing environment")},
      {"ordinary_source_abi", false},
      {"ordinary_source_validation", "not-run"},
      {"whole_function_coverage", false}};
  if (Request->Options.PagedMemory) {
    Report["domain"] =
        "CPL0..3 64-bit scalar GPR/flags steps and canonical INT/INT3; "
        "owned ordinary physical RAM, "
        "one CPU and fresh page walks; declared paging width and MXCSR mask; "
        "original-byte fetch verification, staged instruction/REP-element "
        "state and operand data, retained paging/progress effects and "
        "recursive "
        "IDT faults; explicit MOVS/STOS/LODS/CMPS/SCAS progress profile; "
        "no native providers, gather/XSAVE partial completion, "
        "LOCK, intra-element asynchronous events, MMIO, CET/FRED, SMM or "
        "enclave "
        "execution; "
        "state, context and budgets are disjoint from guest RAM";
    Report["instruction_debug"] =
        Request->Options.PagedDebug
            ? "explicit nontransactional runtime debug profile: TF/ICEBP, "
              "execution comparators, MOV-DR/GD, or data/I/O watchpoints; "
              "optional BTF through the v2 branch-aware bridge; entry TF, "
              "explicit REP data-debug groups and MOV-SS "
              "inhibition; DR6 published before #DB IDT entry; completed near "
              "transfers retain their pre-event state"
            : "TF excluded; no instruction-debug producer";
    Report["event_delivery_domain"] =
        "automatic synchronous #PF/#GP/#SS/#AC/#DE/#UD and software "
        "interrupts; shared paged IA-32e IDT entry, recursive faults, #DF and "
        "shutdown; software entry faults restart INT/INT3; stop at handler "
        "entry; runtime event-work exhaustion returns status 23 with a "
        "resumable pending event";
    Report["interrupt_flags"] =
        "CLI/STI CPL/IOPL checks; CPL3 PVI targets VIF and virtual STI checks "
        "VIP; pre-instruction CPL3/PVI/VIF/VIP #GP precedes fetch; only an "
        "actual IF 0-to-1 transition starts scheduled STI inhibition";
    Report["event_acceptance"] =
        "original acceptance recorded before IDT RAM; secondary faults do "
        "not restore a consumed event; architectural instruction attempts "
        "remain charged if subsequent exception entry hits backing failure";
    Report["return_continuation"] = llvm::json::Object{
        {"pending_bridge", "neverd_x64_paged_pending_v1"},
        {"domain",
         "immutable IRET/RETF progress across physical backing stops; "
         "retain CPU/debug state, paging controls, profiles and completed "
         "RAM effects; resume without refetch, replay or event polling; "
         "charge an attempt once; preserve STI/SS inhibition until "
         "completion or architectural fault; context reconstruction "
         "requires its retained continuation"}};
    Report["alignment_fault_priority"] =
        "explicit runtime CPU binding when CPL3 AC and CR0.AM are set; "
        "canonical checks first; no host-policy inference";
    Report["repeat_progress"] =
        "explicit elementwise runtime profile; destination-first CMPS; "
        "addr32 LODS count-high policy is bound, never host-inferred; "
        "completed elements and zero-count/fault attempts consume budget; "
        "unfinished CMPS/SCAS retain entry flags; prior elements survive "
        "later backing stops; IRQ/NMI eligibility is producer-owned and "
        "does not predict physical fast-string interruption grouping";
  }
  if (Request->Options.NotifyCr8Writes) {
    llvm::json::Array Writes;
    for (const auto &Unit : *Units)
      if (Unit.WritesCr8)
        Writes.push_back(hex(Unit.Address));
    Report["cr8_write_notification"] = llvm::json::Object{
        {"symbol", "neverd_x64_cr8_written_v1"},
        {"instructions", std::move(Writes)},
        {"domain",
         Request->Options.PagedMemory
             ? "paged scheduled drivers and their call views notify once "
               "on InstructionCompleted before the next poll or return, "
               "including same-value writes and post-commit debug stops. "
               "Privilege or reserved-bit faults precede completion."
             : "successful-RAM scheduled drivers and their call views; "
               "once after each completed MOV to CR8, including "
               "same-value writes, before the next poll or return"},
        {"effects", "cannot fail; update only the existing producer context; "
                    "no state, shadows, budgets, code or RAM access; "
                    "initial CPU/controller coherence is caller-owned; "
                    "raw steps and unscheduled drivers do not notify"}};
  }
  if (Request->XbeginFaultReceipt)
    Report[X64RtmFaultCapture::Key] = std::move(*Request->XbeginFaultReceipt);
  if (Request->RtmSteps.Kind != X64RtmAbortSelection::Off)
    Report["native_rtm_abort_steps"] =
        Request->RtmSteps.report(std::move(RtmStepReceipts));
  if (Request->NativeRtmAbortRegions)
    Report["native_rtm_abort_environment"] = llvm::json::Object{
        {"provider", "neverd_x64_rtm_abort_environment_v6"},
        {"native_intrinsic", "llvm.x86.rtm.abort.pair"},
        {"regions", std::move(RtmAborts)},
        {"domain", "CPUID RTM or RTM_ALWAYS_ABORT; outside RTM/HLE; "
                   "no debug traps or faults; "
                   "exact immutable pair; actual native abort status; one "
                   "environment invocation per pair"}};
  if (Request->NativeRtmRegions)
    Report["native_rtm_environment"] = std::move(Rtm);
  if (ReturnStackContract)
    Report[kX64ReturnStackEvents] = std::move(*ReturnStackContract);
  if (Request->FunctionContext)
    Report["function_context"] = llvm::json::Object{
        {"context_type", FunctionNames.Context},
        {"begin", FunctionNames.Begin},
        {"driver", Request->Options.PagedMemory
                       ? FunctionNames.PagedDriver
                       : "neverd_x64_continue_function_v6"},
        {"environment_driver", Request->Options.PagedMemory
                                   ? FunctionNames.PagedDriver
                                   : "neverd_x64_run_function_v6"},
        {"completion",
         "successful selected near RET consuming entry RSP; "
         "stop before following its target or invoking a provider"},
        {"frame_ownership_proven", false},
        {"domain",
         "producer declares entry return cell as completion boundary; "
         "original full state and RAM, including incoming stack "
         "bytes; retain context across pauses; provider completion "
         "and arbitrary frame reuse are not inferred"}};
  if (Request->FunctionContext && Request->Options.PagedMemory)
    Report["function_context"].getAsObject()->insert(
        {"paged_domain",
         "entry RSP names a guest virtual return cell; retain the same paged "
         "execution context and its declared cell lifetime across pauses; "
         "only an attempted successful selected near RET completes; faults, "
         "backing stops and changed code retain the activation; no initial "
         "state capture, mapping-identity inference or scalar argument reads"});
  if (Request->FunctionContext && Request->Options.ScheduledEvents) {
    auto &Contract = *Report["function_context"].getAsObject();
    Contract["scheduled_driver"] =
        Request->Options.PagedMemory ? FunctionNames.ScheduledDriver
                                     : "neverd_x64_continue_events_function_v6";
    Contract["scheduled_domain"] =
        "successful selected near RET charges its instruction and expires "
        "STI/SS inhibition before completing; paged completion requires "
        "instruction-attempt progress; event entry, faults and backing stops "
        "retain the activation; the producer owns handler state, return-cell "
        "lifetime and resumption; no implicit event polling by other drivers";
  }
  if (!FunctionCalls.empty())
    Report["function_calls"] = llvm::json::Object{
        {"context_type", FunctionNames.CallContext},
        {"result_type", "neverd_x64_call_result_v1"},
        {"interfaces", std::move(FunctionCalls)},
        {"domain", "producer-declared Win64 scalar views; entry arguments "
                   "must match original state and accessible stack RAM; "
                   "no argument or padding initialization; resume retains "
                   "activation; Value is valid only when Completed is 1; "
                   "same native-state and environment obligations"}};
  if (Request->Options.PagedMemory && !Request->FunctionCalls.empty()) {
    auto &Contract = *Report["function_calls"].getAsObject();
    Contract["paged_memory"] = true;
    Contract["entry_guest_memory_reads"] = false;
    Contract["domain"] =
        "producer-declared Win64 register views; all stack slots retained in "
        "original paged state; no entry guest-memory reads, argument or "
        "padding initialization; resume retains the activation and the same "
        "paged execution context; Value is valid only when Completed is 1; "
        "initial state, mapping lifetime and environment effects remain "
        "producer obligations";
  }
  if (!FunctionCallSites.empty())
    Report["function_call_sites"] = llvm::json::Object{
        {"context_type", FunctionNames.SiteContext},
        {"result_type", "neverd_x64_call_result_v1"},
        {"interfaces", std::move(FunctionCallSites)},
        {"domain", "original pre-CALL state and accessible stack RAM; scalar "
                   "checks precede any instruction effect; the original CALL "
                   "owns the return cell; retain context across pauses; "
                   "same function-boundary and environment obligations; "
                   "ordinary caller state capture is not inferred"}};
  if (Request->PauseCallSites) {
    auto &Sites = *Report["function_call_sites"].getAsObject();
    Sites["handler_context_type"] = "neverd_x64_call_site_handler_context_v1";
    Sites["begin_handler"] = FunctionNames.HandlerBegin;
    Sites["handler_domain"] =
        "call-site pauses enabled; explicitly declared delivered handler "
        "context; selected instructions retain original state and RAM; only a "
        "successful privilege return to the pending CALL PC/SP permits retry, "
        "with instruction-completed progress in paged mode; budgets and "
        "external stops "
        "retain the handler; no implicit provider, restored frame or initial "
        "capture";
  }
  if (Request->Options.PagedMemory && !CallSites->empty()) {
    auto &Contract = *Report["function_call_sites"].getAsObject();
    Contract["paged_memory"] = true;
    Contract["entry_guest_memory_reads"] = false;
    Contract["domain"] =
        "original pre-CALL state and retained paged binding; register checks "
        "add no guest-memory access; every attempted CALL spends one step; "
        "only attempted success starts the callee; faults and backing stops "
        "retain the pending CALL and runtime effects; producer handles the "
        "boundary and restores original CALL PC/SP before pending retry; "
        "active resumes never replay CALL; initial state, address-space "
        "lifetime and external effects remain producer obligations";
  }
  if (Request->Options.ScheduledEvents && !Request->FunctionCalls.empty()) {
    auto &Contract = *Report["function_calls"].getAsObject();
    Contract["scheduled_events"] = true;
    Contract["scheduled_domain"] =
        "checked call/resume interfaces use the scheduled function driver; "
        "retain interruptibility, instruction and poll budgets, producer and "
        "memory contexts across pauses; cached completion accesses none of "
        "them; no environment callback or handler resumption is implicit";
    if (!CallSites->empty()) {
      auto &Sites = *Report["function_call_sites"].getAsObject();
      Sites["scheduled_events"] = true;
      Sites["scheduled_domain"] =
          "the shared scheduler validates and polls before the original CALL; "
          "only attempted CALL success begins the callee; event entry and "
          "faults retain the pending site and their actual state effects; "
          "restore the original CALL PC/SP before retrying a pending site; "
          "active resumes never replay CALL; the scheduler owns budgets and "
          "shadow expiry";
    }
  }
  if (Request->FunctionContext && Request->Options.PagedDebug) {
    auto &Function = *Report["function_context"].getAsObject();
    Function["transfer_receipt"] = "neverd_x64_paged_transfer_v1";
    Function["completion"] =
        "completed selected near RET consuming entry RSP, authenticated by "
        "the runtime transfer receipt before post-instruction debug entry; "
        "cache its actual stop and pre-event RAX; later event or handler "
        "execution cannot replay RET or replace the completed result";
    Function["paged_domain"] =
        "entry RSP names a producer-declared guest virtual return cell; "
        "retain the same paged context and declared cell lifetime; faults or "
        "backing stops before RET completion retain the activation; debug "
        "entry stops after completion consume it, including backing failure, "
        "event-work exhaustion and shutdown; no initial state capture or "
        "mapping-identity inference";
    if (Request->Options.ScheduledEvents)
      Function["scheduled_domain"] =
          "use the actual scheduler SS inhibition for each RET; completed "
          "root RET charges once and expires STI/SS inhibition before "
          "returning its actual stop; cached completion does not poll events "
          "or spend budgets; producer owns handler/event resumption";
    if (!Request->FunctionCalls.empty())
      (*Report["function_calls"].getAsObject())["debug_completion"] =
          "Completed reports consumed root RET independently of Status; "
          "Value is the declared-width view of RAX before post-RET debug "
          "entry; cached resumes preserve both the original stop and value";
    if (!CallSites->empty()) {
      auto &Sites = *Report["function_call_sites"].getAsObject();
      Sites["domain"] =
          "original pre-CALL state and retained paged binding; register "
          "checks add no guest-memory access; every attempted CALL spends "
          "one step; a completed CALL receipt starts the callee from its "
          "actual pre-debug PC/SP before returning the actual event stop; "
          "only an uncompleted CALL remains pending and requires restoration "
          "of its original PC/SP before retry; active resumes never replay "
          "CALL; producer owns state, address-space and return-cell lifetime";
      if (Request->Options.ScheduledEvents)
        Sites["scheduled_domain"] =
            "shared scheduler validates and polls before the original CALL; "
            "completed CALL starts its callee even if subsequent debug entry "
            "stops; pre-CALL events and uncompleted faults retain a pending "
            "site; scheduler owns budgets and shadow expiry; active resumes "
            "never replay CALL";
    }
  }
  if (Request->PauseCallSites)
    Report["call_site_pause"] = llvm::json::Object{
        {"status", uint64_t(X64ContinuationExitV1::CallSiteReady)},
        {"interfaces", "function_call_sites"},
        {"domain", "stop before each bound original CALL without instruction "
                   "effects, state validation or budget consumption; zero "
                   "instruction budget still returns 9; retain the caller "
                   "activation and resume through its call-site bridge; "
                   "environment callbacks do not handle this stop"}};
  if (Request->PauseCallSites && Request->Options.ScheduledEvents) {
    auto &Contract = *Report["call_site_pause"].getAsObject();
    Contract["scheduled_events"] = true;
    Contract["domain"] =
        "scheduler entry validates its producer and shadow fields; a selected "
        "CALL pause precedes instruction validation, event polling and all "
        "budget charges; zero instruction budget still returns 9; retain the "
        "caller activation and resume through its call-site bridge, which "
        "performs that original boundary once";
  }
  llvm::raw_string_ostream(Result.Manifest)
      << llvm::formatv("{0:2}\n", llvm::json::Value(std::move(Report)));
  return Result;
}
llvm::Expected<X64ContinuationExport> exportX64ContinuationWithObservation(
    const BinaryImage &Image, llvm::StringRef RequestJSON, bool UseLLVM,
    DebugContext *Debug, llvm::StringRef XbeginObservationJSON) {
  return exportContinuation(Image, RequestJSON, UseLLVM, Debug,
                            XbeginObservationJSON, std::nullopt);
}

llvm::Expected<X64ContinuationExport>
exportX64PagedReturnEntry(const BinaryImage &Image, uint64_t Entry,
                          llvm::StringRef RequestJSON, bool UseLLVM,
                          DebugContext *Debug) {
  return exportContinuation(Image, RequestJSON, UseLLVM, Debug, {}, Entry);
}
} // namespace neverd
