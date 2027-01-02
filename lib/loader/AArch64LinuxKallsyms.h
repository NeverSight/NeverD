//===- AArch64LinuxKallsyms.h - Embedded arm64 kernel symbols --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the embedded kernel symbols used to locate alternatives and cache
/// routines.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_AARCH64LINUXKALLSYMS_H
#define NEVERD_LIB_LOADER_AARCH64LINUXKALLSYMS_H

#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace neverd {
struct LinuxKernelExport;
}

namespace neverd::linux_arm64 {

bool hasImageHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Constant bytes available from an address in the kernel's RO_DATA.
/// A flat Image can include boot-writable .data..ro_after_init between
/// constants. Keep the entire mapping for function and BTF discovery.
inline uint64_t constantDataBytes(const AArch64LinuxKernelMetadata &Kernel,
                                  va_t Address) {
  const auto [Begin, End] = Kernel.ReadOnlyData;
  if (Address < Begin || Address >= End)
    return 0;
  const auto [Mutable, After] = Kernel.ReadOnlyAfterInit;
  if (Address < After && Mutable < End)
    return Address < Mutable ? Mutable - Address : 0;
  return End - Address;
}

/// The linked base of data pointers in a read-only table. Every slot must
/// have explicit relocation evidence, including in a flat kernel Image.
std::optional<va_t> pointerTableLinkBase(const BinaryImage &Image, va_t Table,
                                         uint64_t Bytes);

/// Length of the following function prefix proving a 32-bit exclusive
/// access to the adjacent word, or zero when the address is not proved.
unsigned exclusiveWordUse(const BinaryImage &Image, va_t Addr);

/// File offset of the branch target in a little-endian non-EFI Image.
std::optional<uint64_t> flatBootEntry(llvm::ArrayRef<uint8_t> Bytes);

/// Resolve the adjacent ADRP/ADD pair used by head.S, in file coordinates.
std::optional<uint64_t> bootDataAddress(uint32_t Page, uint32_t Add,
                                        uint64_t PC, unsigned Reg);

inline bool isKPTIEntry(llvm::StringRef Name) {
  return Name == "idmap_kpti_install_ng_mappings" ||
         Name == "wait_linear_map_split_to_ptes";
}

struct KernelRoutine {
  std::string Name;
  va_t Entry;
  uint64_t Size;
  // A known runtime symbol can establish termination without prescribing
  // a C calling convention for its arguments.
  std::optional<AArch64LinuxRoutineABI> ABI;
};

enum class KernelAddressKind { Other, Text, LocalText, Data };

// File offsets. Older kernels have a single mixed init mapping instead of
// a separate init-data page range.
struct FlatRegions {
  uint64_t Rodata, Init, Data;
  std::optional<uint64_t> InitData;

  bool hasCodeAt(uint64_t Offset) const {
    return Offset < Rodata ||
           (Offset >= Init && Offset < InitData.value_or(Data));
  }
};

struct KernelSymbols {
  std::optional<FlatRegions> Regions;
  std::optional<va_t> Alternatives;
  std::optional<va_t> AlternativesEnd;
  std::pair<va_t, uint64_t> NopCallback{};
  std::pair<va_t, uint64_t> PhysvirtCallback{};
  std::pair<va_t, uint64_t> MaskCallback{}, CtrCallback{};
  std::optional<va_t> BugTable;
  std::optional<va_t> BugTableEnd;
  std::pair<va_t, va_t> SplitText{};
  std::pair<va_t, va_t> InitData{};
  std::pair<va_t, va_t> EHFrame{};
  std::pair<va_t, va_t> ExceptionTable{};
  std::pair<va_t, va_t> FixupText{};
  bool HasCFIFailureHandler = false;
  std::optional<va_t> JumpTable;
  std::optional<va_t> JumpTableEnd;
  std::optional<va_t> VersionBanner;
  std::optional<va_t> RodataStart, RodataEnd;
  /// Half-open, file-backed linker ranges. Empty on missing or ambiguous
  /// bounds. The CFI jump table may include alignment padding.
  std::pair<va_t, va_t> BTF{}, CFIJumpTable{};
  bool HasBTFLabel = false;
  /// Address and upper bound on the length of a unique __cfi_check.
  std::pair<va_t, uint64_t> CFICheck{};
  /// Native and compat syscall tables. The second field is a maximum
  /// byte length up to the next distinct symbol, possibly with padding.
  std::array<std::pair<va_t, uint64_t>, 2> SyscallTables{};
  bool TextOnly = false;
  std::optional<va_t> BSSStart, BSSStop, EData;
  std::optional<va_t> HoldingPenRelease;
  std::optional<va_t> ReadOnlyStart, ReadOnlyEnd;
  std::optional<va_t> HypPhysvirtOffset;
  AArch64LinuxHypAlias HypAlias;
  std::pair<va_t, va_t> UnnamedHypROData{};
  std::vector<std::pair<va_t, std::string>> LinkerAddresses;
  bool InferredBootTables = false;
  std::vector<KernelRoutine> Routines;
  std::vector<Symbol> ColdParts;
  std::optional<va_t> KVMExStart, KVMExEnd;
  std::optional<Symbol> KVMHostTable;
  std::vector<Symbol> KVMHostHandlers;
  std::optional<va_t> RelaStart, RelaEnd;
  std::optional<size_t> RelativeBaseField;
  std::optional<AArch64LinuxLegacyBoot> LegacyBoot;

  /// The candidate text symbol containing an alternatives site or target.
  /// Local inner labels must be the sole symbol at their address.
  /// With a spelling, require an exact label at the address even if
  /// another alias was emitted first.
  std::optional<Symbol> textSymbolAtOrBefore(va_t Address,
                                             bool LocalLabel = false,
                                             llvm::StringRef Exact = {}) const;
  bool soleTextLabel(va_t Address, llvm::StringRef Name,
                     bool RequireGlobal = false) const;
  /// Visit distinct rebased addresses in order, using the next symbol as the
  /// upper bound. The last address has no bound.
  void forEachAddress(llvm::function_ref<void(va_t, va_t, KernelAddressKind,
                                              llvm::ArrayRef<uint8_t>)>
                          Visit) const;
  /// Prefer the callable spelling over linker bounds and type-id markers.
  std::string entryName(llvm::ArrayRef<uint8_t> Group,
                        bool PublicOnly = false) const;
  bool piMappingPair(llvm::ArrayRef<uint8_t> Group) const;
  /// Check a named data label only inside a proven linker interval.
  bool hasDataPrefix(llvm::ArrayRef<uint8_t> Group, llvm::StringRef Prefix,
                     bool LocalOnly = false) const;
  va_t linkedAddress(size_t Index) const;
  size_t count() const;
  size_t marker(size_t Group) const;
  llvm::ArrayRef<uint8_t> Offsets, Names, Markers;
  // Only pre-base-relative PIEs need materialized RELA addends.
  std::vector<va_t> RelocatedAddresses;
  std::array<llvm::StringRef, 256> Tokens;
  va_t ImageBase = 0, LinkText = 0, RelativeBase = 0;
  enum class Encoding { Relative, AbsolutePerCPU, Absolute, PCRelative };
  Encoding Addresses = Encoding::Relative;
  unsigned MarkerWidth = 4;
  bool ExtendedNameLengths = false;
};

/// Retain the encoded groups, not a string per symbol or pointers into
/// a transient input buffer. Entry order follows EmbeddedTextStarts.
struct KernelTextNames {
  explicit KernelTextNames(const KernelSymbols &Symbols);
  std::optional<AArch64LinuxLegacyBoot> LegacyBoot;
  void append(va_t Limit, va_t Bound, llvm::ArrayRef<uint8_t> Group);
  void visit(llvm::ArrayRef<va_t> Starts,
             llvm::function_ref<void(va_t, llvm::StringRef)> Visit) const;
  va_t limit(size_t Index) const { return Ends[Index].Limit; }
  bool fits(size_t Index, va_t Address, uint64_t Length) const;
  /// The spelling is borrowed for the callback. The second argument is
  /// true for a strong global T, by default only if it is the sole label.
  bool anyName(size_t Index,
               llvm::function_ref<bool(llvm::StringRef, bool)> Match,
               bool RequireUniqueGlobal = true) const;
  /// The spelling includes the kallsyms type byte. Its storage is valid
  /// during the callback only. Stop at the first accepted spelling.
  bool anyTextName(size_t Index,
                   llvm::function_ref<bool(llvm::StringRef)> Accept) const;
  bool supports(size_t Index, va_t Address, uint64_t Length,
                llvm::StringRef Name, bool Discovered = false) const;
  std::string textLabel(size_t Index, va_t Address, uint64_t Length,
                        bool AllowLocal) const;

  /// A single weak definition, without a strong or local alias.
  bool weakDefinition(size_t Index, llvm::StringRef Expected) const;
  /// One plain local text name, optionally paired with its local LTO
  /// spelling. Reject weak, global and non-text aliases.
  bool localDefinition(size_t Index, llvm::StringRef Expected) const;
  /// An unaliased local t with this exact spelling.
  bool soleLocal(size_t Index, llvm::StringRef Expected) const;
  /// Exactly two local text labels of the same spelling at one address.
  bool repeatedLocal(size_t Index, llvm::StringRef Expected) const;
  /// Exactly the strong host label and its KVM_NVHE_ALIAS spelling.
  bool nvhePair(size_t Index, llvm::StringRef Host) const;
  /// A local jump-table slot and the local type label at the same address.
  bool labelledSlot(size_t Index, llvm::StringRef Slot) const;

private:
  auto tokenReader() const;
  llvm::ArrayRef<uint8_t> boundedGroup(size_t Index, va_t Address,
                                       uint64_t Length, bool Discovered) const;

  template <typename Predicate>
  bool visitNames(size_t Index, Predicate Match) const;
  struct GroupEnd {
    va_t Limit, Bound;
    size_t End;
  };
  // Length chooses the active member. Short tokens include the
  // padding read by expandPaddedName, long ones index owned storage.
  union Token {
    char Bytes[sizeof(uint64_t)]{};
    size_t Offset;
  };
  std::vector<GroupEnd> Ends;
  std::vector<uint8_t> Encoded;
  std::array<uint16_t, 256> Lengths;
  std::array<Token, 256> Dictionary;
  std::string LongTokens;
  bool Extended;
};

// Some runtime replacements change data flow only. These can invalidate
// a parameter proof without changing a control-flow edge. An unmodelled
// transfer must invalidate both proofs.
struct AlternativeExclusions {
  std::vector<std::pair<va_t, va_t>> Data;
  std::vector<std::pair<va_t, va_t>> Control;
  // Interior thread-pointer reads and checked linear callbacks leave
  // the extent intact. Only the former can be used for an argument.
  std::vector<std::pair<va_t, va_t>> GapData, ArgumentData;
  // Track every replacement other than an equivalent acquire load
  // independently so an overlap still blocks the iterator proof.
  std::optional<std::vector<std::pair<va_t, va_t>>> TraceData;
};

/// The guest save and restore entry points need a release-specific
/// declaration. Some releases supply only the restore operation.
enum class GuestSVE { Unknown, RestoreOnly, SaveAndRestore, WithFFR };

/// Only these image symbol indices originate from alternative branches.
/// Validated frame and exception owners can be appended afterwards.
struct AlternativeSymbolRange {
  size_t Begin = 0, End = 0;

  bool contains(size_t Index) const { return Begin <= Index && Index < End; }
};

/// Only an exact match can corroborate an existing span. A matched
/// debug exchange does not supply an unwind record or patch semantics.
struct KernelExtentProofs {
  llvm::ArrayRef<std::pair<va_t, va_t>> Frames;
  std::array<std::pair<va_t, va_t>, 2> DebugSwitches{};
};

/// Publish corroborated entries after alternatives and special ABI routines.
void publishEmbeddedFunctions(BinaryImage &Image, const KernelSymbols &Symbols,
                              AArch64LinuxKernelMetadata &Kernel,
                              const AlternativeExclusions &Excluded,
                              GuestSVE GuestABI, llvm::StringRef ReleaseName,
                              AlternativeSymbolRange AlternativeSymbols,
                              const KernelExtentProofs &Proofs);

/// Read the linked tables while building the image's kernel metadata.
std::vector<LinuxKernelExport>
flatKernelExports(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Kernel);

/// Strip only a complete 32-hex-digit Clang local-name suffix.
llvm::StringRef unhashedName(llvm::StringRef Name, char Separator);

inline bool isFirmwareEntryCandidate(llvm::StringRef Name) {
  return Name == "swsusp_arch_suspend_exit" ||
         (Name.consume_front("__sdei_") &&
          (Name == "handler_abort" || Name == "asm_handler" ||
           Name == "asm_entry_trampoline" || Name == "asm_exit_trampoline"));
}

inline std::optional<AArch64LinuxRoutineABI>
smcccBankABI(llvm::StringRef Name) {
  if (Name.consume_front("__kvm_nvhe_") && Name == "__kvm_hyp_host_forward_smc")
    return AArch64LinuxRoutineABI::KVMForwardSMC;
  if (Name == "arm_smccc_1_2_hvc" || Name == "arm_smccc_1_2_smc")
    return AArch64LinuxRoutineABI::SmcccRegisterPair;
  return std::nullopt;
}

inline bool isEL2VectorTable(llvm::StringRef Name) {
  if (Name == "__hyp_stub_vectors" || Name == "hibernate_el2_vectors" ||
      Name == "trans_pgd_stub_vectors")
    return true;
  const bool NVHE = Name.consume_front("__kvm_nvhe_");
  return Name == "__kvm_hyp_vector" || Name == "__bp_harden_hyp_vecs" ||
         (NVHE && Name == "__kvm_hyp_host_vector");
}

inline bool isEL1VectorTable(llvm::StringRef Name) {
  return Name == "vectors" || Name == "__bp_harden_el1_vectors" ||
         Name == "tramp_vectors";
}

inline bool isVectorTable(llvm::StringRef Name) {
  return isEL1VectorTable(Name) || isEL2VectorTable(Name);
}

inline bool isStubContinuation(llvm::StringRef Name) {
  return Name == "elx_sync" || Name == "__finalise_el2";
}

inline bool isEL2InvalidVector(llvm::StringRef Name) {
  Name.consume_front("__kvm_nvhe_");
  return Name.starts_with("el2") && Name.ends_with("_invalid");
}

// Pairs emitted by the arm64 and generic vmlinux linker scripts. Both
// ends must be corroborated before they can name an address in source.
inline constexpr llvm::StringLiteral LinkedRegions[] = {
    "__entry_text",
    "__irqentry_text",
    "__softirqentry_text",
    "__kprobes_text",
    "__lock_text",
    "__sched_text",
    "__cpuidle_text",
    "__noinstr_text",
    "__idmap_text",
    "__per_cpu",
    "__aarch32_sigret_code",
    "__kuser_helper",
    "__eh_frame",
    "__pi___eh_frame",
    "pci_fixups_early",
    "pci_fixups_header",
    "pci_fixups_final",
    "pci_fixups_enable",
    "pci_fixups_resume",
    "pci_fixups_suspend",
    "pci_fixups_resume_early",
    "pci_fixups_suspend_late"};

struct LinkedRegionBoundary {
  size_t Index;
  bool Start;
};

inline std::optional<LinkedRegionBoundary>
linkedRegionBoundary(llvm::StringRef Name) {
  if (!Name.starts_with("__"))
    return std::nullopt;
  bool Start = Name.consume_back("_start");
  if (!Start && !Name.consume_back("_end")) {
    // PCI's linker script puts the marker before the pass instead.
    Start = Name.consume_front("__start_");
    if ((!Start && !Name.consume_front("__end_")) ||
        !Name.starts_with("pci_fixups_"))
      return std::nullopt;
  }
  for (size_t I = 0; I != std::size(LinkedRegions); ++I)
    if (Name == LinkedRegions[I])
      return LinkedRegionBoundary{I, Start};
  return std::nullopt;
}

// The position-independent boot code can be the only user of these
// linker reservations. In that case only the local __pi_ name remains.
inline bool isInitPageTable(llvm::StringRef Name) {
  Name.consume_front("__pi_");
  return Name == "init_idmap_pg_dir" || Name == "init_idmap_pg_end" ||
         Name == "init_pg_dir" || Name == "init_pg_end";
}

inline bool isExportBoundary(llvm::StringRef Name) {
  if (!Name.consume_front("__start___") && !Name.consume_front("__stop___"))
    return false;
  return Name == "ksymtab" || Name == "ksymtab_gpl" || Name == "kcrctab" ||
         Name == "kcrctab_gpl";
}

inline bool isLinkerAddress(llvm::StringRef Name) {
  return Name == "idmap_pg_dir" || Name == "tramp_pg_dir" ||
         Name == "reserved_pg_dir" || Name == "swapper_pg_dir" ||
         isInitPageTable(Name) || Name == "_edata" || Name == "_end" ||
         Name == "_text" || Name == "_stext" || Name == "_etext" ||
         Name == "_sinittext" || Name == "_einittext" ||
         Name == "__hibernate_exit_text_start" ||
         Name == "__hibernate_exit_text_end" || Name == "kallsyms_names" ||
         Name == "__hyp_text_start" || Name == "__hyp_text_end" ||
         Name == "__kvm_nvhe___hyp_section_.hyp.text" ||
         Name == "__hyp_reloc_begin" || Name == "__hyp_reloc_end" ||
         Name == "__hyp_rodata_start" || Name == "__hyp_rodata_end" ||
         Name == "__hyp_bss_start" || Name == "__hyp_bss_end" ||
         Name == "__hyp_data_start" || Name == "__hyp_data_end" ||
         Name == "__entry_tramp_text_end" ||
         Name == "__entry_tramp_data_start" ||
         Name == "__start___kvm_ex_table" || Name == "__stop___kvm_ex_table" ||
         Name == "__kvm_nvhe___per_cpu_start" ||
         Name == "__kvm_nvhe___per_cpu_end" || Name == "__end_rodata" ||
         Name == "__bss_stop" || linkedRegionBoundary(Name).has_value() ||
         isExportBoundary(Name);
}

std::optional<AArch64LinuxRoutineABI> routineABI(llvm::StringRef Name);

/// ABI candidates shared by real routines and validated CFI jump slots.
std::optional<AArch64LinuxRoutineABI> cfiCallbackABI(llvm::StringRef Name);

/// Verify the early arm64 literal-based RELA loop against embedded symbols.
/// PC and Length delimit the entry in file coordinates. Does not patch bytes.
bool readLegacyBootRelocations(KernelSymbols &Symbols,
                               llvm::ArrayRef<uint8_t> Bytes, uint64_t PC,
                               uint64_t Length);

/// Locate the embedded kallsyms layout in a linked arm64 boot Image.
/// Returned addresses use the Image load base, including for an EFI stub.
std::optional<KernelSymbols> readKallsyms(llvm::ArrayRef<uint8_t> Bytes,
                                          va_t ImageBase);

/// For text-only kallsyms on recent kernels, require one complete pair of
/// sorted PREL32 tables with a parallel CRC array and covered string pool.
void recoverTextOnlyExportTables(const BinaryImage &Image,
                                 AArch64LinuxKernelMetadata &Metadata);

/// The raw loader needs the same symbol proof before copying any segments.
/// Reuse that read when publishing metadata; linked ELFs use their own symbols.
void populateKernelMetadata(BinaryImage &Image, llvm::ArrayRef<uint8_t> Bytes,
                            const KernelSymbols *Symbols);

} // namespace neverd::linux_arm64

#endif // NEVERD_LIB_LOADER_AARCH64LINUXKALLSYMS_H
