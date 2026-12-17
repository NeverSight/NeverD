//===- IDADatabase.h - The records of an IDA database ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read an IDA 9 database (.i64, header version 910) without IDA: the
/// records of its ID0 B-tree in key order, what they state about addresses
/// (names, comments, functions and segments), and the hashes of the input
/// file the database describes, which tell whether it describes an image.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_IDA_IDADATABASE_H
#define NEVERD_LOADER_IDA_IDADATABASE_H

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::ida {

struct NamedAddress {
  uint64_t Address = 0;
  std::string Name;
};

struct AddressComment {
  uint64_t Address = 0;
  bool Repeatable = false;
  std::string Text;
};

struct AddressRange {
  uint64_t Start = 0;
  uint64_t End = 0;
};

/// What the database states of one kind, and why any record of that kind
/// could not be read; a list with reasons is partial.
template <typename T> struct Inventory {
  std::vector<T> Items;
  std::vector<std::string> Unread;
};

class Database {
public:
  /// The database \p Buffer holds. Fails clearly for any other file,
  /// another header version, a compressed database or a malformed tree.
  static llvm::Expected<Database>
  parse(std::unique_ptr<llvm::MemoryBuffer> Buffer);
  /// The database at \p Path, mapped, at most
  /// limits::loader::kMaxIDADatabaseBytes.
  static llvm::Expected<Database> read(llvm::StringRef Path);

  uint16_t version() const { return Version; }
  /// The record count the tree's header states.
  uint32_t statedRecords() const { return Records; }

  /// Every record in key order; \p Visit returns false to stop. Fails for a
  /// tree whose pages, entries or keys do not fit where they are.
  llvm::Error forEachRecord(
      llvm::function_ref<bool(llvm::StringRef Key, llvm::StringRef Value)>
          Visit) const;

  /// The names of addresses, by address.
  llvm::Expected<Inventory<NamedAddress>> names() const;
  /// Regular and repeatable comments, by address.
  llvm::Expected<Inventory<AddressComment>> comments() const;
  /// The functions' main ranges, by start.
  llvm::Expected<Inventory<AddressRange>> functions() const;
  /// The tail chunks of functions (IDA's FUNC_TAIL), by start: code of a
  /// function whose main range lies elsewhere.
  llvm::Expected<Inventory<AddressRange>> functionTails() const;
  /// The segments, by start.
  llvm::Expected<Inventory<AddressRange>> segments() const;
  /// The MD5 and SHA-256 of the input file, as raw bytes, from the root
  /// node; empty where the database keeps none.
  llvm::Expected<std::string> inputMD5() const;
  llvm::Expected<std::string> inputSHA256() const;

private:
  std::unique_ptr<llvm::MemoryBuffer> Buffer;
  size_t Tree = 0;
  uint32_t PageSize = 0;
  uint32_t Root = 0;
  uint32_t Records = 0;
  uint16_t Version = 0;

  /// The value of the record \p Key, if there is one.
  llvm::Expected<std::optional<std::string>> value(llvm::StringRef Key) const;
  /// The node a name ('N' record) gives, if the database names one.
  llvm::Expected<std::optional<uint64_t>> nodeNamed(llvm::StringRef Name) const;
  /// The ranges \p Node's records state; for functions (\p Tails set),
  /// those whose tail flag is \p Tails.
  llvm::Expected<Inventory<AddressRange>>
  rangesOf(llvm::StringRef Node, llvm::StringRef What,
           std::optional<bool> Tails) const;
  /// Root node supval \p Index when it holds \p Bytes bytes, else empty.
  llvm::Expected<std::string> rootSupval(uint64_t Index, size_t Bytes) const;
};

} // namespace neverd::ida

#endif // NEVERD_LOADER_IDA_IDADATABASE_H
