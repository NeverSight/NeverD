//===- FastOpenTables.h - Jump tables with an unchecked index --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where a jump table ends whose index no code checks, as a compiler leaves
/// one that knows the index to be one of the cases.
///
/// The image shows it in what follows the table's last entry: the table of
/// another jump, whose start the function that jumps through it names; or
/// something that leads to no code at all; or the end of the section. An
/// entry that leads anywhere else outside the function may be a case the
/// compiler put apart from it, and then the end is not known.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTOPENTABLES_H
#define NEVERD_LIB_FAST_FASTOPENTABLES_H

#include "FastJumps.h"
#include "FastRegisters.h"

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd {

struct BinaryImage;

namespace fast {

/// A table read to its end.
struct OpenTable {
  uint64_t Entries = 0;
  /// Whether something else follows the last case: otherwise the table has an
  /// entry for every value of the index.
  bool Ends = false;
};

/// What the text says of the values a table has no case for: those behind
/// \p Last, where the table ends though its index does not, and \p Unused,
/// ascending. Empty where there are none.
std::string describeTable(std::optional<uint64_t> Last,
                          llvm::ArrayRef<uint32_t> Unused);

/// Finds where the tables of one function end.
class OpenTableReader {
public:
  OpenTableReader(const BinaryImage &Image, const RegisterModel &Registers,
                  va_t FunctionEntry);

  /// The destination an entry names, by the entry's address, or nothing
  /// where the image does not keep it for good.
  using EntryReader = llvm::function_ref<std::optional<va_t>(va_t)>;

  /// \p Shape's table, whose index is less than \p Limit: read to what
  /// follows it, or to an entry for each value below the limit. Nothing where
  /// one of its entries may be a case or what follows the table.
  std::optional<OpenTable> read(const JumpTableShape &Shape, uint64_t Limit,
                                EntryReader DestinationOf);

  /// Where the function's own code ends, or nothing where no record says. An
  /// entry that names it stands for a value the compiler knew the index never
  /// to have: it wrote no code for that one.
  std::optional<va_t> codeEnd() const {
    return End ? std::optional<va_t>(End) : std::nullopt;
  }

private:
  using Addresses = llvm::SmallVector<va_t, 4>;

  /// Whether the function whose code holds \p Case, or ends there, makes the
  /// address \p Table.
  bool namesTable(va_t Case, va_t Table);
  /// The addresses in Holder that the code from \p Begin to \p End makes,
  /// ascending.
  Addresses namedBy(va_t Begin, va_t End) const;

  const BinaryImage &Image;
  const RegisterModel &Registers;
  /// The function's own code, as its unwind record has it; empty without
  /// one that starts where the function does.
  va_t Begin = 0;
  va_t End = 0;
  /// The section that holds the table read last, and the addresses in it
  /// that the function makes, and other functions by where their code starts.
  const Section *Holder = nullptr;
  Addresses Own;
  llvm::DenseMap<va_t, Addresses> Others;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTOPENTABLES_H
