//===- IDADatabaseWriter.h - IDA 9 databases for tests --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lays out the IDA 9 databases the tests read: an ID0 B-tree of the records
/// a test states, in one leaf root or two leaves under an index root, behind
/// a version 910 header.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_IDADATABASEWRITER_H
#define NEVERD_UNITTESTS_LOADER_IDADATABASEWRITER_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ida_test {

constexpr uint32_t PageBytes = 0x400;
constexpr size_t TreeAt = 0xED;

inline std::string be64(uint64_t Value) {
  std::string Bytes(8, '\0');
  llvm::support::endian::write64be(Bytes.data(), Value);
  return Bytes;
}

inline std::string le64(uint64_t Value) {
  std::string Bytes(8, '\0');
  llvm::support::endian::write64le(Bytes.data(), Value);
  return Bytes;
}

/// A netnode record key.
inline std::string key(uint64_t Node, char Tag,
                       std::optional<uint64_t> Index = {}) {
  return "." + be64(Node) + Tag + (Index ? be64(*Index) : "");
}

using Records = std::map<std::string, std::string>;

/// One page: a 32-bit page number (0 for a leaf), a 16-bit count, 6-byte
/// entries, and the records from the page's end backward.
struct PageWriter {
  std::string Bytes = std::string(PageBytes, '\0');
  size_t End = PageBytes;
  uint16_t Count = 0;

  uint16_t record(llvm::StringRef Key, llvm::StringRef Value) {
    End -= 4 + Key.size() + Value.size();
    llvm::support::endian::write16le(&Bytes[End], uint16_t(Key.size()));
    std::copy(Key.begin(), Key.end(), &Bytes[End + 2]);
    llvm::support::endian::write16le(&Bytes[End + 2 + Key.size()],
                                     uint16_t(Value.size()));
    std::copy(Value.begin(), Value.end(), &Bytes[End + 4 + Key.size()]);
    return uint16_t(End);
  }
  void entry(uint16_t First, uint32_t Second, uint16_t Offset, bool Leaf) {
    char *E = &Bytes[6 + 6 * Count++];
    if (Leaf) {
      llvm::support::endian::write16le(E, First);
      llvm::support::endian::write16le(E + 2, 0);
    } else {
      llvm::support::endian::write32le(E, Second);
    }
    llvm::support::endian::write16le(E + 4, Offset);
  }
  std::string finish(uint32_t Number) {
    llvm::support::endian::write32le(&Bytes[0], Number);
    llvm::support::endian::write16le(&Bytes[4], Count);
    return Bytes;
  }
};

inline std::string leaf(Records::const_iterator Begin,
                        Records::const_iterator End) {
  PageWriter Page;
  std::string Previous;
  for (auto It = Begin; It != End; ++It) {
    size_t Shared = 0;
    while (Shared < Previous.size() && Shared < It->first.size() &&
           Previous[Shared] == It->first[Shared])
      ++Shared;
    const uint16_t At =
        Page.record(llvm::StringRef(It->first).drop_front(Shared), It->second);
    Page.entry(uint16_t(Shared), 0, At, true);
    Previous = It->first;
  }
  return Page.finish(0);
}

/// \p Contents in one leaf root, or, with \p Split, two leaves under an
/// index root whose one record lies between them.
inline std::unique_ptr<llvm::MemoryBuffer>
database(const Records &Contents, bool Split, uint16_t Version = 910) {
  std::vector<std::string> Pages{std::string(PageBytes, '\0')};
  uint32_t Root = 1;
  if (!Split) {
    Pages.push_back(leaf(Contents.begin(), Contents.end()));
  } else {
    auto Middle = std::next(Contents.begin(), Contents.size() / 2);
    PageWriter Index;
    Index.entry(0, 3, Index.record(Middle->first, Middle->second), false);
    Pages.push_back(Index.finish(2));
    Pages.push_back(leaf(Contents.begin(), Middle));
    Pages.push_back(leaf(std::next(Middle), Contents.end()));
  }
  std::string &Head = Pages[0];
  llvm::support::endian::write32le(&Head[0], uint32_t(Pages.size()));
  llvm::support::endian::write16le(&Head[4], uint16_t(PageBytes));
  llvm::support::endian::write32le(&Head[6], Root);
  llvm::support::endian::write32le(&Head[10], uint32_t(Contents.size()));
  llvm::support::endian::write32le(&Head[14], uint32_t(Pages.size()));
  Head.replace(19, 9, "B-tree v2");
  std::string File(TreeAt, '\0');
  File.replace(0, 4, "IDA2");
  llvm::support::endian::write64le(&File[0x0E], TreeAt);
  llvm::support::endian::write32le(&File[0x1A], 0xAABBCCDDu);
  llvm::support::endian::write16le(&File[0x1E], Version);
  for (const auto &Page : Pages)
    File += Page;
  return llvm::MemoryBuffer::getMemBufferCopy(File);
}

/// The node of the functions' ranges and the root node, as IDA numbers them.
constexpr uint64_t FunctionsNode = 0xFF00000000000027ULL;
constexpr uint64_t RootNode = 0xFF00000000000002ULL;

/// \p Value packed as IDA packs a 32-bit value.
inline std::string packed(uint32_t Value) {
  if (Value < 0x80)
    return std::string(1, char(Value));
  if (Value < 0x4000)
    return {char(0x80 | (Value >> 8)), char(Value & 0xFF)};
  if (Value < 0x20000000)
    return {char(0xC0 | (Value >> 24)), char((Value >> 16) & 0xFF),
            char((Value >> 8) & 0xFF), char(Value & 0xFF)};
  return {char(0xFF), char(Value >> 24), char((Value >> 16) & 0xFF),
          char((Value >> 8) & 0xFF), char(Value & 0xFF)};
}

/// \p Value packed as IDA packs a 16-bit value.
inline std::string packedWord(uint16_t Value) {
  if (Value < 0x80)
    return std::string(1, char(Value));
  if (Value < 0x4000)
    return {char(0x80 | (Value >> 8)), char(Value & 0xFF)};
  return {char(0xFF), char(Value >> 8), char(Value & 0xFF)};
}

/// IDA's flags of a function whose prologue and stack it analyzed, and of a
/// tail chunk (FUNC_TAIL).
constexpr uint16_t FunctionFlags = 0x5400, TailFlags = 0x8000;

/// The record of a function's main range \p Start, \p Size bytes long, or
/// of a tail chunk where \p Flags say so.
inline std::pair<std::string, std::string>
functionRange(uint64_t Start, uint64_t Size, uint16_t Flags = FunctionFlags) {
  return {key(FunctionsNode, 'S', Start),
          packed(uint32_t(Start)) + packed(uint32_t(Start >> 32)) +
              packed(uint32_t(Size)) + packed(uint32_t(Size >> 32)) +
              packedWord(Flags)};
}

} // namespace ida_test

#endif // NEVERD_UNITTESTS_LOADER_IDADATABASEWRITER_H
