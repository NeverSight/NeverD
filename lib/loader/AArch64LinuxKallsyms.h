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

namespace neverd::linux_arm64 {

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
  std::optional<va_t> BugTable;
  std::optional<va_t> BugTableEnd;
  std::optional<va_t> JumpTable;
  std::optional<va_t> JumpTableEnd;
  std::optional<va_t> VersionBanner;
  std::optional<va_t> RodataStart, RodataEnd;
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
  /// These validated views borrow the file bytes only during loading.
  /// A local inner label must also be the only symbol at that address.
  std::optional<Symbol> textSymbolAtOrBefore(va_t Address,
                                             bool LocalLabel = false) const;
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
  /// The spelling includes the kallsyms type byte. Its storage is valid
  /// during the callback only. Stop at the first accepted spelling.
  bool anyTextName(size_t Index,
                   llvm::function_ref<bool(llvm::StringRef)> Accept) const;
  bool supports(size_t Index, va_t Address, uint64_t Length,
                llvm::StringRef Name) const;

private:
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
