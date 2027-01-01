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

/// Bytes in a single file-backed mapping of the loaded Image.
const uint8_t *fileBytes(const BinaryImage &Image, va_t Address, uint64_t Size,
                         bool Code = false);

bool hasImageHeader(llvm::ArrayRef<uint8_t> Bytes);

/// File offset of the branch target in a little-endian non-EFI Image.
std::optional<uint64_t> flatBootEntry(llvm::ArrayRef<uint8_t> Bytes);

/// Resolve the adjacent ADRP/ADD pair used by head.S, in file coordinates.
std::optional<uint64_t> bootDataAddress(uint32_t Page, uint32_t Add,
                                        uint64_t PC, unsigned Reg);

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
  std::pair<va_t, uint64_t> MaskCallback{}, CtrCallback{};
  std::optional<va_t> BugTable;
  std::optional<va_t> BugTableEnd;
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
  std::optional<va_t> ReadOnlyStart, ReadOnlyEnd;
  std::optional<va_t> HypPhysvirtOffset;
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

  /// The candidate text symbol containing an alternatives site or target.
  /// Local inner labels must be the sole symbol at their address.
  /// With a spelling, require an exact label at the address even if
  /// another alias was emitted first.
  std::optional<Symbol> textSymbolAtOrBefore(va_t Address,
                                             bool LocalLabel = false,
                                             llvm::StringRef Exact = {}) const;
  /// Visit distinct rebased addresses in order, using the next symbol as the
  /// upper bound. The last address has no bound.
  void forEachAddress(llvm::function_ref<void(va_t, va_t, KernelAddressKind,
                                              llvm::ArrayRef<uint8_t>)>
                          Visit) const;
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
  void append(va_t Limit, llvm::ArrayRef<uint8_t> Group);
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
                llvm::StringRef Name) const;

  /// A single weak definition, without a strong or local alias.
  bool weakDefinition(size_t Index, llvm::StringRef Expected) const;
  /// One plain local text name, optionally paired with its local LTO
  /// spelling. Reject weak, global and non-text aliases.
  bool localDefinition(size_t Index, llvm::StringRef Expected) const;
  /// An unaliased local t with this exact spelling.
  bool soleLocal(size_t Index, llvm::StringRef Expected) const;
  /// A local jump-table slot and the local type label at the same address.
  bool labelledSlot(size_t Index, llvm::StringRef Slot) const;

private:
  template <typename Predicate>
  bool visitNames(size_t Index, Predicate Match) const;
  struct GroupEnd {
    va_t Limit;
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

/// Publish corroborated entries after alternatives and special ABI routines.
void publishEmbeddedFunctions(BinaryImage &Image, const KernelSymbols &Symbols,
                              AArch64LinuxKernelMetadata &Kernel,
                              const AlternativeExclusions &Excluded,
                              GuestSVE GuestABI, llvm::StringRef ReleaseName,
                              std::optional<size_t> FirstAlternativeSymbol);

/// Read the linked tables while building the image's kernel metadata.
std::vector<LinuxKernelExport>
flatKernelExports(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Kernel);

/// Strip only a complete 32-hex-digit Clang local-name suffix.
llvm::StringRef unhashedName(llvm::StringRef Name, char Separator);

inline bool isVectorTable(llvm::StringRef Name) {
  return Name == "vectors" || Name == "__bp_harden_el1_vectors" ||
         Name == "__hyp_stub_vectors";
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
         Name == "init_idmap_pg_dir" || Name == "init_pg_dir" ||
         Name == "init_pg_end" || Name == "_end" || Name == "_text" ||
         Name == "_stext" || Name == "_etext" || Name == "_sinittext" ||
         Name == "_einittext" || Name == "__hibernate_exit_text_start" ||
         Name == "__hibernate_exit_text_end" || Name == "kallsyms_names" ||
         Name == "__hyp_text_start" || Name == "__hyp_text_end" ||
         Name == "__hyp_rodata_start" || Name == "__hyp_rodata_end" ||
         Name == "__hyp_bss_start" || Name == "__hyp_bss_end" ||
         Name == "__hyp_data_start" || Name == "__hyp_data_end" ||
         Name == "__kvm_nvhe___per_cpu_start" ||
         Name == "__kvm_nvhe___per_cpu_end" || Name == "__end_rodata" ||
         Name == "__bss_stop" || isExportBoundary(Name);
}

std::optional<AArch64LinuxRoutineABI> routineABI(llvm::StringRef Name);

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
