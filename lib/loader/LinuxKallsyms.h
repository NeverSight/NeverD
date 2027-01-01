//===- LinuxKallsyms.h - Embedded Linux symbol encoding ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_LOADER_LINUXKALLSYMS_H
#define NEVERD_LIB_LOADER_LINUXKALLSYMS_H

#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <optional>

namespace neverd::linux_kallsyms {
using Tokens = std::array<llvm::StringRef, 256>;
constexpr size_t MarkerStride = 256;
// KSYM_NAME_LEN in the extended kallsyms layout. The name stream
// prefixes the symbol type in place of the output buffer's trailing NUL.
constexpr size_t KernelNameLength = 512;
using KernelName = llvm::SmallString<128>;

llvm::ArrayRef<uint8_t> nextEncodedName(llvm::ArrayRef<uint8_t> Bytes,
                                        size_t &Position, bool Extended);

inline bool expandName(llvm::ArrayRef<uint8_t> Encoded, const auto &Dictionary,
                       KernelName &Name) {
  for (uint8_t Token : Encoded) {
    if (Name.size() + Dictionary[Token].size() > KernelNameLength)
      return false;
    Name += Dictionary[Token];
  }
  return Name.size() > 1;
}

// On arm64 the original assembler directive .align 8 aligned each label
// to 256 bytes. Later writers use .balign 8 and then .balign 4.
struct Layout {
  unsigned Alignment;
  unsigned MarkerWidth;
};
constexpr Layout Wide{256, 8}, Standard{8, 4}, Compact{4, 4};

inline bool possibleTokenIndex(const uint8_t *Data) {
  const auto First = readLE<uint32_t>(Data);
  return !(First & 0xffff) && First && (First >> 16) <= KernelNameLength + 1;
}

std::optional<size_t> readTokens(llvm::StringRef File, size_t Index,
                                 Tokens &Dictionary);
bool validNameIndex(llvm::ArrayRef<uint8_t> Bytes, size_t Count);

bool validPaddedIndex(llvm::ArrayRef<uint8_t> Bytes, size_t Count);
/// Visit possible name indices ending at TokenTable until one is accepted.
void visitNameIndices(
    llvm::ArrayRef<uint8_t> Bytes, size_t TokenTable, unsigned Alignment,
    llvm::function_ref<bool(size_t Start, size_t Size)> Visit);

struct NameTable {
  size_t CountOffset, Markers, BeforeFinalGroup;
};
using NameTables = llvm::SmallVector<NameTable, 2>;
/// Locate candidates from marker count and alignment. The architecture
/// reader still checks every encoded name, marker and address.
NameTables nameTables(llvm::ArrayRef<uint8_t> Bytes, size_t Limit,
                      Layout Format, size_t SequenceBytes = 0);
} // namespace neverd::linux_kallsyms
#endif
