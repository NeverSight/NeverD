//===- BTFTable.h - Checked Linux BTF byte ranges ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_BTFTABLE_H
#define NEVERD_SUPPORT_BTFTABLE_H

#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/BTF/BTF.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::btf {

using Bytes = llvm::ArrayRef<uint8_t>;

struct Table {
  Bytes Types;
  llvm::StringRef Strings;
};

// The LLVM object reader requires an ObjectFile. A linked Image has lost
// the ELF framing. Use the same checked byte reader for both containers;
// never cast a potentially unaligned type stream to native structs.
inline std::optional<Table> tableAt(Bytes Data, bool Split = false) {
  if (Data.size() < llvm::BTF::HeaderSize ||
      readLE<uint16_t>(Data.data()) != llvm::BTF::MAGIC ||
      Data[2] != llvm::BTF::VERSION || Data[3])
    return std::nullopt;
  const auto Word = [&](size_t I) { return readLE<uint32_t>(Data.data() + I); };
  const uint32_t H = Word(4), T = Word(8), N = Word(12), S = Word(16),
                 L = Word(20);
  if (H < llvm::BTF::HeaderSize || H % 4 || T % 4 || N % 4 || !N ||
      (!L && !Split) || uint64_t(T) + N > S ||
      uint64_t(H) + S + L > Data.size())
    return std::nullopt;
  Data = Data.drop_front(H);
  // Split BTF inherits the empty string at offset zero. It may use only
  // base strings, in which case S points just past the end of the module.
  if ((Split && uint64_t(S) + L != Data.size()) ||
      (L && (bool(Data[S]) != Split || Data[size_t(S) + L - 1])))
    return std::nullopt;
  return Table{
      Data.slice(T, N),
      llvm::StringRef(reinterpret_cast<const char *>(Data.data() + S), L)};
}

// If the known subranges already occupy the entire object, no extended
// header, padding or trailing code is possible.
inline bool isPackedTable(Bytes Data) {
  const auto Table = tableAt(Data);
  return Table &&
         llvm::BTF::HeaderSize + Table->Types.size() + Table->Strings.size() ==
             Data.size();
}

} // namespace neverd::btf

#endif // NEVERD_SUPPORT_BTFTABLE_H
