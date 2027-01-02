//===- LinuxRoutineSignature.cpp - arm64 kernel source ABI ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared ABI placement for normal and fast arm64 kernel source views.
//===----------------------------------------------------------------------===//

#include "neverd/ir/AArch64/LinuxRoutineSignature.h"

#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/med/AArch64/AArch64LinuxCallbacks.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <string>
#include <utility>

namespace neverd {

std::optional<SourceFunctionTypeHint>
linuxKernelScalarSignature(const BinaryImage &Image, va_t Entry) {
  if (!Image.AArch64LinuxKernel || !Image.BytePatchRanges.empty())
    return std::nullopt;
  const auto &Forwarders = Image.AArch64LinuxKernel->ScalarForwarders;
  const auto Alias = llvm::lower_bound(
      Forwarders, Entry, [](const auto &F, va_t At) { return F.first < At; });
  if (Alias != Forwarders.end() && Alias->first == Entry)
    Entry = Alias->second;
  const auto &Defs = Image.AArch64LinuxKernel->ScalarDefinitions;
  const auto It = llvm::lower_bound(
      Defs, Entry, [](const auto &D, va_t At) { return D.first < At; });
  if (It == Defs.end() || It->first != Entry)
    return std::nullopt;
  const auto Scalar = [](types::BTFScalar S) {
    if (!S.Bytes)
      return NdType::makeVoid();
    if (S.Pointer)
      return NdType::makePtr(NdType::makeVoid());
    return NdType::makeInt(S.Bytes, S.Signed);
  };
  SourceCallTypeHint Call;
  Call.Signature.ReturnType = Scalar(It->second.Result);
  for (const auto &Arg : It->second.Parameters)
    Call.Signature.Parameters.push_back({Arg.Name, Scalar(Arg.Type)});
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Call.Signature);
}

bool linuxKernelSignatureIsCurrent(const BinaryImage &Image, va_t Entry,
                                   AArch64LinuxRoutineABI ABI) {
  if (ABI == AArch64LinuxRoutineABI::SyscallWrapper)
    return Image.BytePatchRanges.empty();
  return !Image.functionHasBytePatch(Entry);
}

namespace {

/// MSVC counts each else-if as another nested block. Handle the initial
/// fixed cases before considering the forwarding rules below.
bool setFixedRoutineHint(AArch64LinuxRoutineABI ABI, const TypeRef &Word,
                         const TypeRef &U32, SourceFunctionTypeHint &Hint) {
  if (aarch64LinuxIRQDispatch(ABI)) {
    Hint = aarch64LinuxIRQSignature(ABI, /*Callback=*/false);
  } else if (ABI == AArch64LinuxRoutineABI::Poly1305Init ||
             ABI == AArch64LinuxRoutineABI::Poly1305Blocks ||
             ABI == AArch64LinuxRoutineABI::Poly1305BlocksNeon ||
             ABI == AArch64LinuxRoutineABI::Poly1305Emit) {
    // arch/arm64/crypto/poly1305-glue.c, later lib/crypto/arm64/poly1305.h.
    const auto Bytes = NdType::makePtr(NdType::makeInt(1, false));
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"state", NdType::makePtr(NdType::makeVoid())}};
    if (ABI == AArch64LinuxRoutineABI::Poly1305Init)
      Hint.Parameters.push_back({"key", Bytes});
    else if (ABI == AArch64LinuxRoutineABI::Poly1305Emit) {
      Hint.Parameters.push_back({"digest", Bytes});
      Hint.Parameters.push_back({"nonce", NdType::makePtr(U32)});
    } else {
      // The public wrappers take u32. The assembly siblings test X2
      // before dispatch and consume X2 and X3 without first writing W2
      // or W3. Preserve both full incoming carriers across the tail.
      Hint.Parameters.push_back({"src", Bytes});
      Hint.Parameters.push_back({"len", Word});
      Hint.Parameters.push_back({"hibit", Word});
    }
  } else if (ABI == AArch64LinuxRoutineABI::CRC32) {
    Hint.ReturnType = U32;
    Hint.Parameters = {{"crc", U32},
                       {"buf", NdType::makePtr(NdType::makeInt(1, false))},
                       {"len", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::CheckClassChanging) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"runqueue", NdType::makePtr(NdType::makeNamedRecord("rq"))},
        {"p", NdType::makePtr(NdType::makeNamedRecord("task_struct"))},
        {"prev_class",
         NdType::makePtr(NdType::makeNamedRecord("sched_class"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KillFAsync ||
             ABI == AArch64LinuxRoutineABI::KillFAsyncRCU) {
    const auto FA = NdType::makePtr(NdType::makeNamedRecord("fasync_struct"));
    const auto Int = NdType::makeInt(4, true);
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"fp", ABI == AArch64LinuxRoutineABI::KillFAsync
                                  ? NdType::makePtr(FA)
                                  : FA},
                       {"sig", Int},
                       {"band", Int}};
  } else if (ABI == AArch64LinuxRoutineABI::FileIoctl) {
    // The command occupies W1, even when an unchanged compat command
    // merges with a path that rewrote W1 and thereby cleared X1[63:32].
    Hint.ReturnType = NdType::makeInt(8, true);
    Hint.Parameters = {
        {"file", NdType::makePtr(NdType::makeNamedRecord("file"))},
        {"cmd", U32},
        {"arg", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::PageTableEntry) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"pte", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KASANAccess ||
             ABI == AArch64LinuxRoutineABI::KASANRange) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", Word}};
    if (ABI == AArch64LinuxRoutineABI::KASANRange)
      Hint.Parameters.push_back({"size", Word});
  } else if (ABI == AArch64LinuxRoutineABI::RawSpinLock ||
             ABI == AArch64LinuxRoutineABI::RawSpinLockIRQSave ||
             ABI == AArch64LinuxRoutineABI::RawSpinUnlockIRQRestore) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::RawSpinLockIRQSave
                          ? Word
                          : NdType::makeVoid();
    Hint.Parameters = {
        {"lock", NdType::makePtr(NdType::makeNamedRecord("raw_spinlock"))}};
    if (ABI == AArch64LinuxRoutineABI::RawSpinUnlockIRQRestore)
      Hint.Parameters.push_back({"flags", Word});
  } else if (ABI == AArch64LinuxRoutineABI::PendingWakeups) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"arg", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::WarnSlowpathNull) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"file", NdType::makePtr(NdType::makeInt(1, true))},
                       {"line", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::WorkerWakingUp) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"task", NdType::makePtr(NdType::makeNamedRecord("task_struct"))},
        {"cpu", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::WordFunction ||
             ABI == AArch64LinuxRoutineABI::EFISaveFlags ||
             ABI == AArch64LinuxRoutineABI::WALTClock ||
             ABI == AArch64LinuxRoutineABI::EFIPrimaryOffset) {
    Hint.ReturnType = Word;
  } else if (ABI == AArch64LinuxRoutineABI::KernelTime) {
    Hint.ReturnType = NdType::makeInt(8, true);
  } else if (ABI == AArch64LinuxRoutineABI::BootTimeTimespec ||
             ABI == AArch64LinuxRoutineABI::TimekeepingRead ||
             ABI == AArch64LinuxRoutineABI::TimekeepingClockRead) {
    Hint.ReturnType = NdType::makeVoid();
    if (ABI == AArch64LinuxRoutineABI::TimekeepingClockRead)
      Hint.Parameters.push_back({"clock", NdType::makeInt(4, true)});
    Hint.Parameters.push_back(
        {"tp", NdType::makePtr(NdType::makeNamedRecord("timespec64"))});
  } else if (ABI == AArch64LinuxRoutineABI::FreeUnrefPage ||
             ABI == AArch64LinuxRoutineABI::FreePageOrder ||
             ABI == AArch64LinuxRoutineABI::FreePagesOK ||
             ABI == AArch64LinuxRoutineABI::FreePagesCore) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"page", NdType::makePtr(NdType::makeNamedRecord("page"))}};
    if (ABI != AArch64LinuxRoutineABI::FreeUnrefPage)
      Hint.Parameters.push_back({"order", U32});
    if (ABI == AArch64LinuxRoutineABI::FreePagesOK)
      Hint.Parameters.push_back({"fpi_flags", NdType::makeInt(4, true)});
    else if (ABI == AArch64LinuxRoutineABI::FreePagesCore)
      Hint.Parameters.push_back({"context", U32});
  } else if (ABI == AArch64LinuxRoutineABI::StaticKeyUpdate) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"key", NdType::makePtr(NdType::makeNamedRecord("static_key"))}};
  } else if (ABI == AArch64LinuxRoutineABI::PerfClockEvent ||
             ABI == AArch64LinuxRoutineABI::PerfClockEventAdd) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::PerfClockEventAdd
                          ? NdType::makeInt(4, true)
                          : NdType::makeVoid();
    Hint.Parameters = {
        {"event", NdType::makePtr(NdType::makeNamedRecord("perf_event"))},
        {"flags", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::TCPTasklet) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"t", NdType::makePtr(NdType::makeNamedRecord("tasklet_struct"))}};
  } else if (ABI == AArch64LinuxRoutineABI::TCPTaskletData) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"data", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SocketFree) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"sk", NdType::makePtr(NdType::makeNamedRecord("sock"))}};
  } else if (aarch64LinuxTProxy(ABI)) {
    // net/netfilter/nf_tproxy.h: thoff and an IPv4 address are forwarded
    // as words even on paths where no instruction writes W2 or W3. The
    // enum occupies just the low word of the last stack slot.
    using Kind = AArch64LinuxRoutineABI;
    const auto Net = NdType::makePtr(NdType::makeNamedRecord("net"));
    const auto SKB = NdType::makePtr(NdType::makeNamedRecord("sk_buff"));
    const auto Sock = NdType::makePtr(NdType::makeNamedRecord("sock"));
    const auto Inet6 = NdType::makePtr(NdType::makeNamedRecord("in6_addr"));
    const auto Int = NdType::makeInt(4, true);
    // The logical port is __be16. Keep the incoming W carrier intact:
    // MOV, STP and REV16 can forward the high half before a consumer
    // selects the low half. Do not assume the caller zero-extended it.
    const auto Port = U32;
    Hint.ReturnType = Sock;
    if (ABI == Kind::TProxyTimeWait4)
      Hint.Parameters = {{"net", Net},
                         {"skb", SKB},
                         {"laddr", U32},
                         {"lport", Port},
                         {"sk", Sock}};
    else if (ABI == Kind::TProxyTimeWait6)
      Hint.Parameters = {{"skb", SKB}, {"tproto", Int},  {"thoff", Int},
                         {"net", Net}, {"laddr", Inet6}, {"lport", Port},
                         {"sk", Sock}};
    else {
      const bool IPv6 = ABI == Kind::TProxyGetSock6;
      const auto Address = IPv6 ? Inet6 : U32;
      Hint.Parameters = {{"net", Net}, {"skb", SKB}};
      if (IPv6)
        Hint.Parameters.push_back({"thoff", Int});
      Hint.Parameters.insert(
          Hint.Parameters.end(),
          {{"protocol", NdType::makeInt(1, false)},
           {"saddr", Address},
           {"daddr", Address},
           {"sport", Port},
           {"dport", Port},
           {"in", NdType::makePtr(NdType::makeNamedRecord("net_device"))},
           {"lookup_type", U32}});
    }
  } else if (ABI == AArch64LinuxRoutineABI::WorkCallback ||
             ABI == AArch64LinuxRoutineABI::EFIRuntimeWork) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"work", NdType::makePtr(NdType::makeNamedRecord("work_struct"))}};
  } else if (ABI == AArch64LinuxRoutineABI::DRMPrivateObjectInit) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"dev", NdType::makePtr()},
                       {"obj", NdType::makePtr()},
                       {"state", NdType::makePtr()},
                       {"funcs", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::DRMGTFModeComplex) {
    // drm_modes.h: GTF_K and GTF_2J each occupy the low word of an
    // AAPCS64 stack slot. The padding between them is not an input.
    const auto Int = NdType::makeInt(4, true);
    Hint.ReturnType =
        NdType::makePtr(NdType::makeNamedRecord("drm_display_mode"));
    Hint.Parameters = {
        {"dev", NdType::makePtr(NdType::makeNamedRecord("drm_device"))},
        {"hdisplay", Int},
        {"vdisplay", Int},
        {"vrefresh", Int},
        {"interlaced", NdType::makeInt(1, false)},
        {"margins", Int},
        {"GTF_M", Int},
        {"GTF_2C", Int},
        {"GTF_K", Int},
        {"GTF_2J", Int}};
  } else if (ABI == AArch64LinuxRoutineABI::DRMModeSetInit ||
             ABI == AArch64LinuxRoutineABI::DRMModeSetContext) {
    // Even an empty acquire_fini in this configuration accepts the
    // caller's acquisition context. The caller does not return its address.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"ctx", NdType::makePtr(NdType::makeNamedRecord(
                                   "drm_modeset_acquire_ctx"))}};
    if (ABI == AArch64LinuxRoutineABI::DRMModeSetInit)
      Hint.Parameters.push_back({"flags", U32});
  } else if (ABI == AArch64LinuxRoutineABI::FilemapRemoveFolio) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"folio", NdType::makePtr(NdType::makeNamedRecord("folio"))},
        {"shadow", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::F2FSDecompressStep) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"ctx", NdType::makePtr(NdType::makeNamedRecord("bio_post_read_ctx"))},
        {"in_task", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::FindVirtZone) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"occupied", Word}, {"zone_pfn", NdType::makePtr(Word)}};
  } else if (ABI == AArch64LinuxRoutineABI::GF128TableMultiply) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"a", NdType::makePtr(NdType::makeNamedRecord("be128"))},
        {"t", NdType::makePtr(NdType::makeNamedRecord("gf128mul_4k"))}};
  } else if (ABI == AArch64LinuxRoutineABI::PolyvalMultiply) {
    Hint.ReturnType = NdType::makeVoid();
    const auto Bytes = NdType::makePtr(NdType::makeInt(1, false));
    Hint.Parameters = {{"op1", Bytes}, {"op2", Bytes}};
  } else if (ABI == AArch64LinuxRoutineABI::GHashUpdate) {
    Hint.ReturnType = NdType::makeVoid();
    auto Character = NdType::makeInt(1, false);
    Character->SourceName = "char";
    Hint.Parameters = {
        {"blocks", NdType::makeInt(4, true)},
        {"dg", NdType::makePtr(Word)},
        {"src", NdType::makePtr(Character)},
        {"key", NdType::makePtr(NdType::makeNamedRecord("ghash_key"))},
        {"head", NdType::makePtr(Character)}};
  } else if (ABI == AArch64LinuxRoutineABI::DummyKeyIdentifier ||
             ABI == AArch64LinuxRoutineABI::DummyKeyIdentifierStatus) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::DummyKeyIdentifierStatus
                          ? NdType::makeInt(4, true)
                          : NdType::makeVoid();
    Hint.Parameters = {
        {"key_identifier", NdType::makePtr(NdType::makeInt(1, false))}};
  } else if (ABI == AArch64LinuxRoutineABI::PIParseCommandLine) {
    Hint.ReturnType = NdType::makeVoid();
    auto Character = NdType::makeInt(1, false);
    Character->SourceName = "char";
    Hint.Parameters = {{"cmdline", NdType::makePtr(Character)},
                       {"parse_aliases", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::AtomicFetch ||
             ABI == AArch64LinuxRoutineABI::AtomicFetch64) {
    Hint.ReturnType = NdType::makeInt(
        ABI == AArch64LinuxRoutineABI::AtomicFetch64 ? 8 : 4, true);
    Hint.Parameters = {{"value", Hint.ReturnType}, {"ptr", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::ClearUser) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"dest", NdType::makePtr()}, {"count", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::CopyUserString ||
             ABI == AArch64LinuxRoutineABI::UserStringLength) {
    // The public uaccess routines, including the nofault wrappers, take
    // a signed long count and can return a negative error.
    Hint.ReturnType = NdType::makeInt(8, true);
    if (ABI == AArch64LinuxRoutineABI::CopyUserString)
      Hint.Parameters.push_back({"dest", NdType::makePtr()});
    Hint.Parameters.push_back({"src", NdType::makePtr()});
    Hint.Parameters.push_back({"count", Hint.ReturnType});
  } else if (ABI == AArch64LinuxRoutineABI::IOMAPFinishIOEnds) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"ioend", NdType::makePtr(NdType::makeNamedRecord("iomap_ioend"))},
        {"error", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::MemoryCopy ||
             ABI == AArch64LinuxRoutineABI::CopyUser ||
             ABI == AArch64LinuxRoutineABI::StringWrite ||
             ABI == AArch64LinuxRoutineABI::BoundedStringWrite) {
    Hint.ReturnType =
        ABI == AArch64LinuxRoutineABI::CopyUser ? Word : NdType::makePtr();
    Hint.Parameters = {{"dest", NdType::makePtr()}, {"src", NdType::makePtr()}};
    if (ABI != AArch64LinuxRoutineABI::StringWrite)
      Hint.Parameters.push_back({"count", Word});
  } else if (ABI == AArch64LinuxRoutineABI::MemorySet ||
             ABI == AArch64LinuxRoutineABI::MemorySet16 ||
             ABI == AArch64LinuxRoutineABI::MemorySet32 ||
             ABI == AArch64LinuxRoutineABI::MemorySet64) {
    const auto Value =
        ABI == AArch64LinuxRoutineABI::MemorySet16   ? NdType::makeInt(2, false)
        : ABI == AArch64LinuxRoutineABI::MemorySet32 ? U32
        : ABI == AArch64LinuxRoutineABI::MemorySet64 ? Word
                                                     : NdType::makeInt(4, true);
    Hint.ReturnType = NdType::makePtr();
    Hint.Parameters = {
        {"dest", NdType::makePtr()}, {"value", Value}, {"count", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::MTEPageStorage) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"page_addr", NdType::makePtr()},
                       {"tag_storage", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::ClearPage ||
             ABI == AArch64LinuxRoutineABI::MTEPageClear) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"to", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::CopyPage ||
             ABI == AArch64LinuxRoutineABI::MTEPageCopy ||
             ABI == AArch64LinuxRoutineABI::CopyHighPage ||
             ABI == AArch64LinuxRoutineABI::CopyUserHighPage) {
    Hint.ReturnType = NdType::makeVoid();
    const bool HighPage = ABI == AArch64LinuxRoutineABI::CopyHighPage ||
                          ABI == AArch64LinuxRoutineABI::CopyUserHighPage;
    const auto Page = HighPage
                          ? NdType::makePtr(NdType::makeNamedRecord("page"))
                          : NdType::makePtr();
    Hint.Parameters = {{"to", Page}, {"from", Page}};
    if (ABI == AArch64LinuxRoutineABI::CopyUserHighPage) {
      Hint.Parameters.push_back({"vaddr", Word});
      Hint.Parameters.push_back(
          {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))});
    }
  } else if (ABI == AArch64LinuxRoutineABI::KPTIRemap ||
             ABI == AArch64LinuxRoutineABI::KPTIRemapWithPTE) {
    const auto Int = NdType::makeInt(4, true);
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"cpu", Int}, {"num_secondaries", Int}, {"temp_pgd", Word}};
    if (ABI == AArch64LinuxRoutineABI::KPTIRemapWithPTE)
      Hint.Parameters.push_back({"temp_pte_va", Word});
  } else if (ABI == AArch64LinuxRoutineABI::SwitchMemoryContext ||
             ABI == AArch64LinuxRoutineABI::SwitchMemoryContextCPU) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"mm", NdType::makePtr(NdType::makeNamedRecord("mm_struct"))}};
    if (ABI == AArch64LinuxRoutineABI::SwitchMemoryContextCPU)
      Hint.Parameters.push_back({"cpu", U32});
  } else if (ABI == AArch64LinuxRoutineABI::ApplyAlternatives) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"region", NdType::makePtr()},
                       {"is_module", NdType::makeInt(1, false)},
                       {"feature_mask", NdType::makePtr(Word)}};
  } else if (ABI == AArch64LinuxRoutineABI::TaskContextSwitch) {
    const auto Task = NdType::makePtr(NdType::makeNamedRecord("task_struct"));
    Hint.ReturnType = Task;
    Hint.Parameters = {{"prev", Task}, {"next", Task}};
  } else if (ABI == AArch64LinuxRoutineABI::SuspendEnter) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"state", NdType::makePtr(NdType::makeNamedRecord(
                                     "sleep_stack_data"))}};
  } else if (aarch64LinuxBootModeRoutine(ABI)) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::BootModeInit ? U32 : Word;
    if (ABI == AArch64LinuxRoutineABI::BootModeInitMMU)
      Hint.Parameters = {{"mmu_on", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHostEnter ||
             ABI == AArch64LinuxRoutineABI::KVMHostPanic ||
             ABI == AArch64LinuxRoutineABI::KVMForwardSMC ||
             ABI == AArch64LinuxRoutineABI::KVMHostAbort ||
             ABI == AArch64LinuxRoutineABI::KVMIOMMUHostDABT) {
    const bool DABT = ABI == AArch64LinuxRoutineABI::KVMIOMMUHostDABT;
    Hint.ReturnType = DABT ? NdType::makeInt(1, false) : NdType::makeVoid();
    Hint.Parameters = {{"host_ctxt", NdType::makePtr(NdType::makeNamedRecord(
                                         "kvm_cpu_context"))}};
    if (DABT) {
      Hint.Parameters.push_back({"esr", U32});
      Hint.Parameters.push_back({"pa", Word});
    } else if (ABI == AArch64LinuxRoutineABI::KVMHostPanic) {
      Hint.Parameters.push_back({"spsr", Word});
      Hint.Parameters.push_back({"elr", Word});
      Hint.Parameters.push_back({"par", Word});
    }
  } else if (ABI == AArch64LinuxRoutineABI::FinishTaskSwitch ||
             ABI == AArch64LinuxRoutineABI::FinishTaskSwitchWithRQ) {
    const auto RQ = NdType::makePtr(NdType::makeNamedRecord("rq"));
    Hint.ReturnType = RQ;
    if (ABI == AArch64LinuxRoutineABI::FinishTaskSwitchWithRQ) {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters.push_back({"rq", RQ});
    }
    Hint.Parameters.push_back(
        {"prev", NdType::makePtr(NdType::makeNamedRecord("task_struct"))});
  } else if (ABI == AArch64LinuxRoutineABI::CPUIdleSelect ||
             ABI == AArch64LinuxRoutineABI::CPUIdleSelectLegacy) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"drv", NdType::makePtr(NdType::makeNamedRecord("cpuidle_driver"))},
        {"dev", NdType::makePtr(NdType::makeNamedRecord("cpuidle_device"))}};
    // From 4.17 the governor can update the caller's stop_tick byte via x2.
    if (ABI == AArch64LinuxRoutineABI::CPUIdleSelect)
      Hint.Parameters.push_back(
          {"stop_tick", NdType::makePtr(NdType::makeInt(1, false))});
  } else if (ABI == AArch64LinuxRoutineABI::HRTimerCancel) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"timer", NdType::makePtr(NdType::makeNamedRecord("hrtimer"))}};
  } else if (ABI == AArch64LinuxRoutineABI::AuditSyscallEntry) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"major", NdType::makeInt(4, true)},
                       {"a0", Word},
                       {"a1", Word},
                       {"a2", Word},
                       {"a3", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::AuditSyscallExit) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"success", NdType::makeInt(4, true)},
                       {"return_code", NdType::makeInt(8, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::CollectSignal) {
    // The output changed from bool * to struct sigqueue **. Both versions
    // pass an address; don't infer the pointed-to representation by name.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"sig", NdType::makeInt(4, true)},
        {"list", NdType::makePtr(NdType::makeNamedRecord("sigpending"))},
        {"info", NdType::makePtr(NdType::makeNamedRecord("kernel_siginfo"))},
        {"timer_out", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::AddSITEntry) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"segno", U32},
        {"head", NdType::makePtr(NdType::makeNamedRecord("list_head"))}};
  } else if (ABI == AArch64LinuxRoutineABI::TimerCheckWorkaround) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"type", U32}, {"arg", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::CheckUsemapSection) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"nid", NdType::makeInt(4, true)},
                       {"usage", NdType::makePtr(NdType::makeNamedRecord(
                                     "mem_section_usage"))}};
  } else if (ABI == AArch64LinuxRoutineABI::DebugRegisterRead ||
             ABI == AArch64LinuxRoutineABI::DebugRegisterWrite) {
    // arch/arm64/kernel/hw_breakpoint.c: both switches take two ints.
    // The writer's ISB does not turn the selector or a log into a result.
    const bool Write = ABI == AArch64LinuxRoutineABI::DebugRegisterWrite;
    const auto Int = NdType::makeInt(4, true);
    Hint.ReturnType = Write ? NdType::makeVoid() : Word;
    Hint.Parameters = {{"reg", Int}, {"n", Int}};
    if (Write)
      Hint.Parameters.push_back({"val", Word});
  } else if (ABI == AArch64LinuxRoutineABI::EFICheckFlags) {
    // The diagnostic context changed from a name to a caller address.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"flags", Word}, {"caller", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::EFIReboot) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"mode", NdType::makeInt(4, true)},
                       {"unused", NdType::makePtr(NdType::makeInt(1, true))}};
  } else if (ABI == AArch64LinuxRoutineABI::EFIResetSystem) {
    Hint = aarch64LinuxEFIResetSignature();
  } else if (ABI == AArch64LinuxRoutineABI::CPUIdleReflect) {
    Hint = aarch64LinuxIdleReflectSignature();
  } else if (ABI == AArch64LinuxRoutineABI::RateLimit) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"rs", NdType::makePtr(NdType::makeNamedRecord("ratelimit_state"))},
        {"func", NdType::makePtr(NdType::makeInt(1, true))}};
  } else if (ABI == AArch64LinuxRoutineABI::TickUserMode ||
             ABI == AArch64LinuxRoutineABI::AccountProcessTick) {
    Hint.ReturnType = NdType::makeVoid();
    if (ABI == AArch64LinuxRoutineABI::AccountProcessTick)
      Hint.Parameters.push_back(
          {"p", NdType::makePtr(NdType::makeNamedRecord("task_struct"))});
    Hint.Parameters.push_back({"user_tick", NdType::makeInt(4, true)});
  } else if (ABI == AArch64LinuxRoutineABI::RaiseSoftIRQ) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"nr", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::TimerMigrationCheck) {
    Hint.ReturnType = NdType::makeInt(1, false);
  } else if (ABI == AArch64LinuxRoutineABI::PCIFixupDevice) {
    // drivers/pci/quirks.c: a skipped pass can leave the selector in W0.
    // The dispatch loop does not return it or the last hook's X0.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"pass", U32},
        {"dev", NdType::makePtr(NdType::makeNamedRecord("pci_dev"))}};
  } else if (ABI == AArch64LinuxRoutineABI::PCIFixupDebugStart ||
             ABI == AArch64LinuxRoutineABI::PCIFixupDebugReport) {
    const auto Device = NdType::makePtr(NdType::makeNamedRecord("pci_dev"));
    const auto Hook =
        NdType::makePtr(NdType::makeFunc(NdType::makeVoid(), {Device}));
    const auto Time = NdType::makeInt(8, true);
    if (ABI == AArch64LinuxRoutineABI::PCIFixupDebugStart) {
      Hint.ReturnType = Time;
      Hint.Parameters = {{"dev", Device}, {"fn", Hook}};
    } else {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters = {{"dev", Device}, {"calltime", Time}, {"fn", Hook}};
    }
  } else if (ABI == AArch64LinuxRoutineABI::GetResourceUsage) {
    // kernel/sys.c, not the two-argument userspace API.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"task", NdType::makePtr(NdType::makeNamedRecord("task_struct"))},
        {"who", NdType::makeInt(4, true)},
        {"usage", NdType::makePtr(NdType::makeNamedRecord("rusage"))}};
  } else if (ABI == AArch64LinuxRoutineABI::AllocateExactPages) {
    Hint.ReturnType = NdType::makePtr();
    Hint.Parameters = {{"size", Word}, {"gfp_mask", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::FreeExactPages) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"virt", NdType::makePtr()}, {"size", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::FreeAllocation) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::SparseInitNode) {
    // mm/sparse.c: the loop and allocation failure paths share a
    // buffer cleanup. Neither the residual nid nor its size is a result.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"nid", NdType::makeInt(4, true)},
                       {"pnum_begin", Word},
                       {"pnum_end", Word},
                       {"map_count", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SparseBufferInit) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"size", Word}, {"nid", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::SparseBufferFree ||
             ABI == AArch64LinuxRoutineABI::SparseBufferAlloc) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::SparseBufferFree
                          ? NdType::makeVoid()
                          : NdType::makePtr();
    Hint.Parameters = {{"size", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::LockClassInit) {
    // A non-lockdep build can ignore the last two arguments in the
    // callee. The caller still passes the name and the lock class key.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"lock", NdType::makePtr()},
        {"name", NdType::makePtr(NdType::makeInt(1, true))},
        {"key", NdType::makePtr(NdType::makeNamedRecord("lock_class_key"))}};
  } else if (ABI == AArch64LinuxRoutineABI::FrequencyConstraintsInit) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"qos", NdType::makePtr(NdType::makeNamedRecord("freq_constraints"))}};
  } else if (ABI == AArch64LinuxRoutineABI::DeviceQoSAllocate) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"dev", NdType::makePtr(NdType::makeNamedRecord("device"))}};
  } else if (ABI == AArch64LinuxRoutineABI::WakeIRQInsert) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"irq", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::UFSHPBDestroyLU) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"hba", NdType::makePtr(NdType::makeNamedRecord("ufs_hba"))},
        {"sdev", NdType::makePtr(NdType::makeNamedRecord("scsi_device"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KeyLink) {
    const auto Key = NdType::makePtr(NdType::makeNamedRecord("key"));
    const auto Edit =
        NdType::makePtr(NdType::makeNamedRecord("assoc_array_edit"));
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"keyring", Key}, {"key", Key}, {"_edit", NdType::makePtr(Edit)}};
  } else if (ABI == AArch64LinuxRoutineABI::IRQModifyStatus) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"irq", U32}, {"clr", Word}, {"set", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::MgmtDeviceFound ||
             ABI == AArch64LinuxRoutineABI::MgmtDeviceFoundWithInstant) {
    // hci_core.h: the stack suffix is u16, pointer, u8 and (on newer
    // kernels) a timestamp. No padding in the two narrow slots is live.
    const auto Byte = NdType::makeInt(1, false);
    const auto Bytes = NdType::makePtr(Byte);
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"hdev", NdType::makePtr(NdType::makeNamedRecord("hci_dev"))},
        {"bdaddr", NdType::makePtr(NdType::makeNamedRecord("bdaddr_t"))},
        {"link_type", Byte},
        {"addr_type", Byte},
        {"dev_class", Bytes},
        {"rssi", NdType::makeInt(1, true)},
        {"flags", U32},
        {"eir", Bytes},
        {"eir_len", NdType::makeInt(2, false)},
        {"scan_rsp", Bytes},
        {"scan_rsp_len", Byte}};
    if (ABI == AArch64LinuxRoutineABI::MgmtDeviceFoundWithInstant)
      Hint.Parameters.push_back({"instant", Word});
  } else if (ABI == AArch64LinuxRoutineABI::SetSMPIpiRange) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"ipi_base", NdType::makeInt(4, true)},
                       {"n", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::OptionalTracePointer) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"payload", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::KernelNEON) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"state", NdType::makePtr(NdType::makeNamedRecord(
                                     "user_fpsimd_state"))}};
  } else if (ABI == AArch64LinuxRoutineABI::ArmPMUFreeIRQ ||
             ABI == AArch64LinuxRoutineABI::ArmPMUFreeIRQWithBank) {
    Hint.ReturnType = NdType::makeVoid();
    if (ABI == AArch64LinuxRoutineABI::ArmPMUFreeIRQWithBank)
      Hint.Parameters.push_back(
          {"armpmu", NdType::makePtr(
                         NdType::makePtr(NdType::makeNamedRecord("arm_pmu")))});
    Hint.Parameters.push_back({"irq", NdType::makeInt(4, true)});
    Hint.Parameters.push_back({"cpu", NdType::makeInt(4, true)});
  } else if (ABI == AArch64LinuxRoutineABI::NAPIDisable) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"n", NdType::makePtr(NdType::makeNamedRecord("napi_struct"))}};
  } else if (ABI == AArch64LinuxRoutineABI::RCUNoteContextSwitch ||
             ABI == AArch64LinuxRoutineABI::SchedulePreempt) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"preempt", NdType::makeInt(1, false)}};
  } else if (ABI == AArch64LinuxRoutineABI::FtraceDump) {
    // ftrace_dump_mode carries only nonnegative enumerators on arm64.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"oops_dump_mode", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::Schedule ||
             ABI == AArch64LinuxRoutineABI::ScheduleSignedMode) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"sched_mode", ABI == AArch64LinuxRoutineABI::Schedule
                                          ? U32
                                          : NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::ContextTrackingState) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"offset", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::RCUContextSwitchCPU ||
             ABI == AArch64LinuxRoutineABI::OptionalCPU ||
             ABI == AArch64LinuxRoutineABI::TickCancelSchedTimer) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"cpu", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::FlushSMPCallQueuePrivate) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"warn_cpu_offline", NdType::makeInt(1, false)}};
  } else {
    return false;
  }
  return true;
}

bool setRoutineHint(AArch64LinuxRoutineABI ABI, bool VariadicForwarder,
                    SourceFunctionTypeHint &Hint) {
  const auto Word = NdType::makeInt(8, false);
  const auto U32 = NdType::makeInt(4, false);
  if (setFixedRoutineHint(ABI, Word, U32, Hint))
    return true;
  if (VariadicForwarder && (ABI == AArch64LinuxRoutineABI::Printk ||
                            ABI == AArch64LinuxRoutineABI::Panic)) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::Printk
                          ? NdType::makeInt(4, true)
                          : NdType::makeVoid();
    Hint.Parameters = {{"fmt", NdType::makePtr(NdType::makeInt(1, true))}};
  } else if (aarch64LinuxFormatPrefix(ABI)) {
    // The format determines each call's variable tail, not the entry.
    return false;
  } else if (ABI == AArch64LinuxRoutineABI::TLBRemoveTable) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"tlb", NdType::makePtr(NdType::makeNamedRecord("mmu_gather"))},
        {"table", NdType::makePtr(NdType::makeVoid())}};
  } else if (ABI == AArch64LinuxRoutineABI::GetSafePage) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"gfp_mask", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::MoveHugePMD) {
    const auto PMD = NdType::makePtr(NdType::makeVoid());
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {
        {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))},
        {"old_addr", Word},
        {"new_addr", Word},
        {"old_pmd", PMD},
        {"new_pmd", PMD}};
  } else if (ABI == AArch64LinuxRoutineABI::ListAddCheck ||
             ABI == AArch64LinuxRoutineABI::ListDeleteCheck) {
    const auto Node = NdType::makePtr(NdType::makeNamedRecord("list_head"));
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {{"entry", Node}};
    if (ABI == AArch64LinuxRoutineABI::ListAddCheck) {
      Hint.Parameters.push_back({"prev", Node});
      Hint.Parameters.push_back({"next", Node});
    }
  } else if (ABI == AArch64LinuxRoutineABI::FortifyPanicSizes) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"reason", NdType::makeInt(1, false)}, {"avail", Word}, {"size", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::FortifyPanic) {
    auto Character = NdType::makeInt(1, false);
    Character->SourceName = "char";
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"name", NdType::makePtr(Character)}};
  } else if (ABI == AArch64LinuxRoutineABI::TraceCPUIdle) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"state", U32}, {"cpu_id", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::IntFunction ||
             ABI == AArch64LinuxRoutineABI::UnsignedFunction) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::IntFunction
                          ? NdType::makeInt(4, true)
                          : U32;
  } else if (ABI == AArch64LinuxRoutineABI::AllocatePages) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"gfp_mask", U32}, {"order", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::AllocateZeroedPage) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"gfp_mask", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::PageFragCacheRefill) {
    Hint.ReturnType = NdType::makePtr(NdType::makeNamedRecord("page"));
    Hint.Parameters = {
        {"nc", NdType::makePtr(NdType::makeNamedRecord("page_frag_cache"))},
        {"gfp_mask", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::GFPZone) {
    Hint.ReturnType = U32;
    Hint.Parameters = {{"flags", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::PSCICpuSuspendEnter) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"state", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHypInitProtection) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"hyp_va_bits", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmap ||
             ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmapStatus) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmapStatus
                          ? NdType::makeInt(4, true)
                          : NdType::makeVoid();
    // kvm_pgtable_prot includes software bits above bit 31.
    Hint.Parameters = {{"start", Word}, {"end", Word}, {"prot", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmapComplete) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"map", NdType::makeInt(1, false)}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMDestroyHypVM) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"host_kvm", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHostStage2Memattr) {
    // The source flag is bool, but the wrapper forwards a register to
    // HVC. Keep its carrier: a MOV Wd,W1 zero-extends at the move, not at
    // entry, and a full-width move must preserve X1. X2..X7 belong to
    // the nested transfer, not to the host C entry.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", Word}, {"force_nc", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHypMappings) {
    Hint.ReturnType = NdType::makeInt(4, true);
    const auto Pointer = NdType::makePtr();
    Hint.Parameters = {{"from", Pointer}, {"to", Pointer}, {"prot", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHypExecMappings ||
             ABI == AArch64LinuxRoutineABI::KVMHypIOMappings ||
             ABI == AArch64LinuxRoutineABI::KVMHypPrivateMapping) {
    // These take a physical base and size, not a virtual interval. The
    // I/O wrapper returns two VAs. The inner helper can save all of X3
    // or forward it unchanged to HVC. As with the stage-2 wrapper, retain
    // the carrier, even though the source protection enum fits in W3.
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"phys_addr", Word}, {"size", Word}};
    if (ABI == AArch64LinuxRoutineABI::KVMHypPrivateMapping) {
      Hint.Parameters.push_back({"haddr", NdType::makePtr(Word)});
      Hint.Parameters.push_back({"prot", Word});
    } else {
      const auto Out = NdType::makePtr(NdType::makePtr());
      if (ABI == AArch64LinuxRoutineABI::KVMHypIOMappings)
        Hint.Parameters.push_back({"kaddr", Out});
      Hint.Parameters.push_back({"haddr", Out});
    }
  } else if (ABI == AArch64LinuxRoutineABI::KVMTimerReadSysreg ||
             ABI == AArch64LinuxRoutineABI::KVMTimerWriteSysreg) {
    const auto VCPU = NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"));
    Hint.Parameters = {{"vcpu", VCPU}, {"tmr", U32}, {"treg", U32}};
    if (ABI == AArch64LinuxRoutineABI::KVMTimerWriteSysreg) {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters.push_back({"val", Word});
    } else {
      Hint.ReturnType = Word;
    }
  } else if (ABI == AArch64LinuxRoutineABI::SmcccRegisterPair) {
    Hint.ReturnType = NdType::makeVoid();
    const auto Registers =
        NdType::makePtr(NdType::makeNamedRecord("arm_smccc_1_2_regs"));
    Hint.Parameters = {{"args", Registers}, {"res", Registers}};
  } else if (ABI == AArch64LinuxRoutineABI::SmcccQuirk) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"a0", Word},
        {"a1", Word},
        {"a2", Word},
        {"a3", Word},
        {"a4", Word},
        {"a5", Word},
        {"a6", Word},
        {"a7", Word},
        {"res", NdType::makePtr(NdType::makeNamedRecord("arm_smccc_res"))},
        {"quirk", NdType::makePtr(NdType::makeNamedRecord("arm_smccc_quirk"))}};
  } else if (ABI == AArch64LinuxRoutineABI::NotifySegfault) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SyscallWrapper) {
    // Even zero-argument system calls receive the saved register frame.
    Hint.ReturnType = NdType::makeInt(8, true);
    Hint.Parameters = {
        {"regs", NdType::makePtr(NdType::makeNamedRecord("pt_regs"))}};
  } else if (ABI == AArch64LinuxRoutineABI::NotifyResume) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"regs", NdType::makePtr(NdType::makeNamedRecord("pt_regs"))},
        {"thread_flags", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::LogicalCPUMap) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"cpu", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::FeatureRegister) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"id", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::SpectreBHBLoops) {
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {{"scope", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::BoolFunction ||
             ABI == AArch64LinuxRoutineABI::SpectreBHBHasFirmwareMitigation) {
    Hint.ReturnType = NdType::makeInt(1, false);
  } else if (ABI == AArch64LinuxRoutineABI::SmcccSVECheck) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"function_id", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SCMIReadHeader) {
    Hint.ReturnType = U32;
    Hint.Parameters = {
        {"shmem", NdType::makePtr(NdType::makeNamedRecord("scmi_shared_mem"))}};
  } else if (ABI == AArch64LinuxRoutineABI::CFIFailureReport) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"ptr", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::CFICheckFail ||
             ABI == AArch64LinuxRoutineABI::CFIFailureHandler) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"data", NdType::makePtr()}, {"ptr", NdType::makePtr()}};
    if (ABI == AArch64LinuxRoutineABI::CFIFailureHandler)
      Hint.Parameters.push_back({"vtable", NdType::makePtr()});
  } else if (ABI == AArch64LinuxRoutineABI::CFICheck ||
             ABI == AArch64LinuxRoutineABI::CFISlowPath ||
             ABI == AArch64LinuxRoutineABI::CFISlowPathDiagnostic) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"type_id", Word}, {"target", NdType::makePtr()}};
    if (ABI != AArch64LinuxRoutineABI::CFISlowPath)
      Hint.Parameters.push_back({"diag", NdType::makePtr()});
  } else if (ABI == AArch64LinuxRoutineABI::KVMGuestFault ||
             ABI == AArch64LinuxRoutineABI::KVMAddressTranslation) {
    const bool Translate = ABI == AArch64LinuxRoutineABI::KVMAddressTranslation;
    Hint.ReturnType =
        Translate ? NdType::makeVoid() : NdType::makeInt(1, false);
    Hint.Parameters = {
        {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))}};
    if (Translate) {
      Hint.Parameters.push_back({"op", U32});
      Hint.Parameters.push_back({"vaddr", Word});
    } else
      Hint.Parameters.push_back({"exit_code", NdType::makePtr(Word)});
  } else if (ABI == AArch64LinuxRoutineABI::DelayCycles) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"cycles", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::PerCPUAllocationDump) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"lvl", NdType::makePtr(NdType::makeInt(1, true))},
        {"ai", NdType::makePtr(NdType::makeNamedRecord("pcpu_alloc_info"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMVGICv3SetLR) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"val", Word}, {"lr", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::FinishRCUWait) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"w", NdType::makePtr(NdType::makeNamedRecord("rcuwait"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMTimerState ||
             ABI == AArch64LinuxRoutineABI::KVMTimerShouldFire ||
             ABI == AArch64LinuxRoutineABI::KVMTimerUpdateIRQ ||
             ABI == AArch64LinuxRoutineABI::KVMVGICMapActive) {
    // arch_timer.c consumes the IRQ setter's status locally in WARN_ON.
    // Only the two predicates carry a result out of this call chain.
    const auto Flag = NdType::makeInt(1, false);
    const bool Update = ABI == AArch64LinuxRoutineABI::KVMTimerUpdateIRQ;
    const bool Active = ABI == AArch64LinuxRoutineABI::KVMVGICMapActive;
    Hint.ReturnType =
        Active || ABI == AArch64LinuxRoutineABI::KVMTimerShouldFire
            ? Flag
            : NdType::makeVoid();
    if (Update || Active)
      Hint.Parameters.push_back(
          {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))});
    if (Update)
      Hint.Parameters.push_back({"new_level", Flag});
    if (Active)
      Hint.Parameters.push_back({"vintid", U32});
    else
      Hint.Parameters.push_back({"ctx", NdType::makePtr(NdType::makeNamedRecord(
                                            "arch_timer_context"))});
  } else if (ABI == AArch64LinuxRoutineABI::KVMPSCIRelay ||
             ABI == AArch64LinuxRoutineABI::KVMPSCIRelayID) {
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {{"host_ctxt", NdType::makePtr()}};
    if (ABI == AArch64LinuxRoutineABI::KVMPSCIRelayID)
      Hint.Parameters.push_back({"func_id", U32});
  } else if (ABI == AArch64LinuxRoutineABI::KVMPSCIHandler ||
             ABI == AArch64LinuxRoutineABI::KVMPSCICPUOn) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::KVMPSCICPUOn
                          ? NdType::makeInt(4, true)
                          : Word;
    Hint.Parameters = {{"func_id", Word}, {"host_ctxt", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMPSCICall) {
    Hint.ReturnType = Word;
    Hint.Parameters = {
        {"fn", Word}, {"arg0", Word}, {"arg1", Word}, {"arg2", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMModuleLoad ||
             ABI == AArch64LinuxRoutineABI::KVMModuleLoadToken) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"mod", NdType::makePtr()}};
    if (ABI == AArch64LinuxRoutineABI::KVMModuleLoadToken)
      Hint.Parameters.push_back({"token", NdType::makePtr(Word)});
  } else if (ABI == AArch64LinuxRoutineABI::KVMModuleUnmap ||
             ABI == AArch64LinuxRoutineABI::KVMModuleUnmapFixed) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"secs_map", NdType::makePtr()},
                       {"hyp_va_base", NdType::makePtr()}};
    if (ABI == AArch64LinuxRoutineABI::KVMModuleUnmap)
      Hint.Parameters.push_back({"nr_secs", NdType::makeInt(4, true)});
  } else if (ABI == AArch64LinuxRoutineABI::KVMModuleAllocDirect) {
    Hint.ReturnType = NdType::makePtr();
    Hint.Parameters = {{"start", Word}, {"end", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::VmallocToPFN) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"vmalloc_addr", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::GunyahMsgSend ||
             ABI == AArch64LinuxRoutineABI::GunyahMsgRecv) {
    const bool Send = ABI == AArch64LinuxRoutineABI::GunyahMsgSend;
    const auto Ptr = NdType::makePtr();
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"capid", Word},
        {Send ? "size" : "buff", Send ? Word : Ptr},
        {Send ? "buff" : "size", Send ? Ptr : Word},
        {Send ? "tx_flags" : "recv_size", Send ? Word : NdType::makePtr(Word)},
        {"ready", NdType::makePtr(NdType::makeInt(1, false))}};
  } else if (ABI == AArch64LinuxRoutineABI::GunyahRMCall) {
    Hint.ReturnType = NdType::makeInt(4, true);
    const auto Ptr = NdType::makePtr();
    Hint.Parameters = {{"rm", Ptr},
                       {"message_id", U32},
                       {"req_buf", Ptr},
                       {"req_buf_size", Word},
                       {"resp_buf", NdType::makePtr(Ptr)},
                       {"resp_buf_size", NdType::makePtr(Word)}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMTraceReserveEntry) {
    Hint.ReturnType = NdType::makePtr(NdType::makeVoid());
    Hint.Parameters = {{"length", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMTraceHostHCall ||
             ABI == AArch64LinuxRoutineABI::KVMTraceHostHCallID) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"id", U32}};
    if (ABI == AArch64LinuxRoutineABI::KVMTraceHostHCall)
      Hint.Parameters.push_back({"invalid", NdType::makeInt(1, false)});
  } else if (ABI == AArch64LinuxRoutineABI::KVMVPEResident ||
             ABI == AArch64LinuxRoutineABI::KVMVPENonResident) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"vpe", NdType::makePtr(NdType::makeNamedRecord("its_vpe"))}};
    const auto Flag = NdType::makeInt(1, false);
    if (ABI == AArch64LinuxRoutineABI::KVMVPEResident) {
      Hint.Parameters.push_back({"g0en", Flag});
      Hint.Parameters.push_back({"g1en", Flag});
    } else
      Hint.Parameters.push_back({"db", Flag});
  } else if (ABI == AArch64LinuxRoutineABI::VGICSetPhysState ||
             ABI == AArch64LinuxRoutineABI::VGICGetPhysLineLevel) {
    // The setters consume irq_set_irqchip_state's W0 in WARN_ON. A
    // returning warning does not forward that status to the caller.
    const auto Flag = NdType::makeInt(1, false);
    Hint.Parameters = {
        {"irq", NdType::makePtr(NdType::makeNamedRecord("vgic_irq"))}};
    if (ABI == AArch64LinuxRoutineABI::VGICSetPhysState) {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters.push_back({"state", Flag});
    } else
      Hint.ReturnType = Flag;
  } else if (ABI == AArch64LinuxRoutineABI::KVMVGICv3State) {
    // The v3 helpers receive the embedded CPU interface, not the vCPU
    // itself or the stale X1 of a preceding hyp call.
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"cpu_if", NdType::makePtr(NdType::makeNamedRecord("vgic_v3_cpu_if"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMVCPUHandler) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"host_ctxt", NdType::makePtr(NdType::makeNamedRecord(
                                         "kvm_cpu_context"))}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMGuestEntry ||
             ABI == AArch64LinuxRoutineABI::KVMVCPURun ||
             ABI == AArch64LinuxRoutineABI::KVMVCPUCheckBlock ||
             ABI == AArch64LinuxRoutineABI::KVMDebugSwitch ||
             ABI == AArch64LinuxRoutineABI::KVMLoadFPSIMD ||
             ABI == AArch64LinuxRoutineABI::KVMSkipInstruction32 ||
             ABI == AArch64LinuxRoutineABI::KVMVCPUOperation ||
             ABI == AArch64LinuxRoutineABI::KVMArchVCPULoad ||
             ABI == AArch64LinuxRoutineABI::KVMVGICv4Load ||
             ABI == AArch64LinuxRoutineABI::KVMTimerMap) {
    // __guest_enter saves a u64 exit code; the C wrappers in hyp/*/switch.c
    // return an int even when the code has passed through a full X register.
    if (ABI == AArch64LinuxRoutineABI::KVMGuestEntry)
      Hint.ReturnType = Word;
    else if (ABI == AArch64LinuxRoutineABI::KVMVCPURun ||
             ABI == AArch64LinuxRoutineABI::KVMVCPUCheckBlock ||
             ABI == AArch64LinuxRoutineABI::KVMVGICv4Load)
      Hint.ReturnType = NdType::makeInt(4, true);
    else if (ABI == AArch64LinuxRoutineABI::KVMLoadFPSIMD)
      Hint.ReturnType = NdType::makeInt(1, false);
    else
      Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))}};
    if (ABI == AArch64LinuxRoutineABI::KVMTimerMap)
      Hint.Parameters.push_back(
          {"map", NdType::makePtr(NdType::makeNamedRecord("timer_map"))});
    if (ABI == AArch64LinuxRoutineABI::KVMArchVCPULoad)
      Hint.Parameters.push_back({"cpu", NdType::makeInt(4, true)});
  } else if (ABI == AArch64LinuxRoutineABI::RandomInitEarly) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"command_line", NdType::makePtr(NdType::makeInt(1, true))}};
  } else if (ABI == AArch64LinuxRoutineABI::EFIEnterKernel) {
    // The libstub handoff saves its inputs into callee-saved registers
    // and clears X0-X3 for the kernel entry: they are the machine-level
    // boot protocol, not arguments of a C prototype for this body.
    Hint.ReturnType = NdType::makeVoid();
  } else if (ABI == AArch64LinuxRoutineABI::EFIEnterKernelMMU) {
    // The efi-entry.S handoff is naked assembly: X0-X3 are explicitly
    // cleared on the way to the kernel entry, so they are not arguments
    // of a C prototype for this body.
    Hint.ReturnType = NdType::makeVoid();
  } else if (ABI == AArch64LinuxRoutineABI::EFIRuntimeWrapper) {
    // Only publish a variadic entry with a verified physical transfer.
    if (!VariadicForwarder)
      return false;
    Hint.ReturnType = Word;
    Hint.Parameters = {{"fn", NdType::makePtr()},
                       {"name", NdType::makePtr(NdType::makeInt(1, true))}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMArchInit ||
             ABI == AArch64LinuxRoutineABI::KVMInitStatus) {
    Hint.ReturnType = NdType::makeInt(4, true);
    if (ABI == AArch64LinuxRoutineABI::KVMArchInit)
      Hint.Parameters = {{"opaque", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMInit) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"phys", Word},
                       {"size", Word},
                       {"nr_cpus", Word},
                       {"per_cpu_base", NdType::makePtr(Word)},
                       {"hyp_va_bits", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMSwitchParams ||
             ABI == AArch64LinuxRoutineABI::KVMSwitchPGD) {
    // The first argument is a physical address, not a C pointer in
    // the still-current address space.
    Hint.ReturnType = NdType::makeVoid();
    if (ABI == AArch64LinuxRoutineABI::KVMSwitchParams)
      Hint.Parameters = {{"params_phys", Word}, {"continuation", Word}};
    else
      Hint.Parameters = {{"pgd", Word}, {"sp", Word}, {"continuation", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::TailBranchContinuation ||
             ABI == AArch64LinuxRoutineABI::MachineContinuation ||
             ABI == AArch64LinuxRoutineABI::SDEICompleteResume ||
             ABI == AArch64LinuxRoutineABI::KVMHostExit ||
             ABI == AArch64LinuxRoutineABI::UserReturnWork ||
             ABI == AArch64LinuxRoutineABI::ExceptionTrampoline ||
             ABI == AArch64LinuxRoutineABI::ExceptionFrame ||
             ABI == AArch64LinuxRoutineABI::ExceptionVectors ||
             ABI == AArch64LinuxRoutineABI::KVMCPUReinit ||
             ABI == AArch64LinuxRoutineABI::NoReturnVoidFunction ||
             ABI == AArch64LinuxRoutineABI::FlushSMPCallQueue ||
             ABI == AArch64LinuxRoutineABI::NullaryVoidHook ||
             ABI == AArch64LinuxRoutineABI::KVMGuestInitHook ||
             ABI == AArch64LinuxRoutineABI::VoidFunction) {
    Hint.ReturnType = NdType::makeVoid();
  } else if (ABI == AArch64LinuxRoutineABI::SVEStatePair ||
             ABI == AArch64LinuxRoutineABI::SVESaveFFR ||
             ABI == AArch64LinuxRoutineABI::SVELoadFFR ||
             ABI == AArch64LinuxRoutineABI::SVELoadQuads ||
             ABI == AArch64LinuxRoutineABI::SVEHypStatePair ||
             ABI == AArch64LinuxRoutineABI::SVEHypSaveFFR ||
             ABI == AArch64LinuxRoutineABI::SVEHypRestoreFFR) {
    using Kind = AArch64LinuxRoutineABI;
    const bool Hyp = ABI == Kind::SVEHypStatePair ||
                     ABI == Kind::SVEHypSaveFFR ||
                     ABI == Kind::SVEHypRestoreFFR;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {Hyp ? "sve_pffr" : "state", NdType::makePtr(NdType::makeVoid())},
        {Hyp ? "fpsr" : "pfpsr", NdType::makePtr(U32)}};
    if (ABI == Kind::SVELoadQuads)
      Hint.Parameters.push_back({"vq_minus_1", Word});
    else if (ABI != Kind::SVEStatePair && ABI != Kind::SVEHypStatePair) {
      const bool Save = ABI == Kind::SVESaveFFR || ABI == Kind::SVEHypSaveFFR;
      Hint.Parameters.push_back(
          {Save ? "save_ffr" : "restore_ffr", NdType::makeInt(4, true)});
    }
  } else if (ABI == AArch64LinuxRoutineABI::SVEFlushFFR) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"flush_ffr", NdType::makeInt(1, false)},
                       {"vq_minus_1", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SMEStateZT) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"state", NdType::makePtr(NdType::makeVoid())},
                       {"zt", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::SetVectorQuads) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"vq_minus_1", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::FPSIMDContext ||
             ABI == AArch64LinuxRoutineABI::SVELoadFromFPSIMD) {
    // FPSIMD restore uses X0 to compare FPCR, not to return the old value.
    Hint.ReturnType = NdType::makeVoid();
    const auto State = NdType::makeNamedRecord("user_fpsimd_state");
    Hint.Parameters = {{"state", NdType::makePtr(State)}};
    if (ABI == AArch64LinuxRoutineABI::SVELoadFromFPSIMD)
      Hint.Parameters.push_back({"vq_minus_1", Word});
  } else if (ABI == AArch64LinuxRoutineABI::SuspendRegisters ||
             ABI == AArch64LinuxRoutineABI::UserAccessOverride ||
             ABI == AArch64LinuxRoutineABI::EnableMTE ||
             ABI == AArch64LinuxRoutineABI::EnableSpectreV4) {
    Hint.ReturnType = NdType::makeVoid();
    const char *Record = ABI == AArch64LinuxRoutineABI::SuspendRegisters
                             ? "cpu_suspend_ctx"
                         : ABI == AArch64LinuxRoutineABI::UserAccessOverride
                             ? "task_struct"
                             : "arm64_cpu_capabilities";
    Hint.Parameters = {
        {"state", NdType::makePtr(NdType::makeNamedRecord(Record))}};
  } else if (ABI == AArch64LinuxRoutineABI::CopyToUserPage) {
    Hint.ReturnType = NdType::makeVoid();
    const auto ByteAddress = NdType::makePtr(NdType::makeVoid());
    Hint.Parameters = {
        {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))},
        {"page", NdType::makePtr(NdType::makeNamedRecord("page"))},
        {"uaddr", Word},
        {"dst", ByteAddress},
        {"src", ByteAddress},
        {"len", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::AddressAndSize ||
             ABI == AArch64LinuxRoutineABI::StartAndEnd ||
             ABI == AArch64LinuxRoutineABI::DMAWithDirection ||
             ABI == AArch64LinuxRoutineABI::RangeReturnsInt ||
             ABI == AArch64LinuxRoutineABI::RangeReturnsLong) {
    const bool Signed32 = ABI == AArch64LinuxRoutineABI::RangeReturnsInt;
    const bool Signed64 = ABI == AArch64LinuxRoutineABI::RangeReturnsLong;
    Hint.ReturnType = Signed32 || Signed64
                          ? NdType::makeInt(Signed32 ? 4 : 8, true)
                          : NdType::makeVoid();
    const bool Range =
        Signed32 || Signed64 || ABI == AArch64LinuxRoutineABI::StartAndEnd;
    Hint.Parameters = {{Range ? "start" : "addr",
                        Range ? Word : NdType::makePtr(NdType::makeVoid())},
                       {Range ? "end" : "size", Word}};
    if (ABI == AArch64LinuxRoutineABI::DMAWithDirection)
      Hint.Parameters.push_back({"direction", U32});
  } else {
    // A role without a fixed contract must not acquire an (addr, size)
    // signature when the body-dependent pipeline is not available.
    return false;
  }
  return true;
}

} // namespace

std::optional<SourceFunctionTypeHint>
linuxKernelRoutineSignature(AArch64LinuxRoutineABI ABI,
                            bool VariadicForwarder) {
  if (aarch64LinuxESRDispatch(ABI) || aarch64LinuxNeedsBTF(ABI) ||
      aarch64LinuxSVEContext(ABI) ||
      ABI == AArch64LinuxRoutineABI::CPUIdlePoll ||
      ABI == AArch64LinuxRoutineABI::LockRelease ||
      ABI == AArch64LinuxRoutineABI::RCUEnterCommon)
    return std::nullopt;
  SourceCallTypeHint Call;
  auto &Hint = Call.Signature;
  if (!setRoutineHint(ABI, VariadicForwarder, Hint))
    return std::nullopt;
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Hint);
}

} // namespace neverd
