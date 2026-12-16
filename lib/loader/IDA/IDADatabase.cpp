//===- IDADatabase.cpp - The records of an IDA database -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An IDA 9 database starts "IDA2", keeps 0xAABBCCDD at offset 0x1A and its
/// header version, 910, at 0x1E, and the 64-bit offset of its ID0 B-tree at
/// 0x0E. The tree's header page begins with the next free page, the page
/// size (16 bits), the root page, the record count and the page count (32
/// bits each), a zero byte and "B-tree v2"; page N lies N page sizes past
/// it. Every page begins with a 32-bit page number and a 16-bit entry count.
/// A leaf, whose page number is 0, has 6-byte entries: the length of the key
/// prefix it shares with the previous key, an unused word and the record's
/// offset in the page. An index page's number is its leftmost child, and its
/// entries name each later child and the offset of the record that comes
/// before that child's. A record is a 16-bit key length, the key (a leaf's
/// without its shared prefix), a 16-bit value length and the value.
///
/// A netnode's records are keyed '.', its 64-bit node number big-endian, a
/// tag byte and, for a supval or altval, a 64-bit index big-endian. A node
/// number below 0xFF00000000000000 is an address. An 'N' record keyed by a
/// name holds the 64-bit node that name gives, little-endian.
//===----------------------------------------------------------------------===//

#include "neverd/loader/IDA/IDADatabase.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"

#include <cstring>
#include <set>

namespace neverd::ida {
namespace {

constexpr uint16_t kVersion = 910;
constexpr uint64_t kSpecialNodes = 0xFF00000000000000ULL;
constexpr llvm::StringLiteral kTreeSignature = "B-tree v2";
/// A function record's flag that it holds a tail chunk of a function whose
/// main range lies elsewhere (IDA's FUNC_TAIL).
constexpr uint16_t kFunctionTail = 0x8000;

llvm::Error fail(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "IDA database: " + Why);
}

uint16_t le16(const uint8_t *P) { return llvm::support::endian::read16le(P); }
uint32_t le32(const uint8_t *P) { return llvm::support::endian::read32le(P); }
uint64_t be64(llvm::StringRef Key, size_t At) {
  return llvm::support::endian::read64be(Key.data() + At);
}

/// A 32-bit number IDA packs in one, two, four or five bytes.
std::optional<uint32_t> unpackDword(llvm::StringRef &Data) {
  if (Data.empty())
    return std::nullopt;
  const auto B = [&](size_t I) { return uint32_t(uint8_t(Data[I])); };
  const uint8_t First = uint8_t(Data[0]);
  size_t Size = 0;
  uint32_t Value = 0;
  if (First < 0x80) {
    Size = 1;
    Value = First;
  } else if ((First & 0xC0) == 0x80) {
    Size = 2;
    if (Data.size() >= Size)
      Value = ((First & 0x3Fu) << 8) | B(1);
  } else if ((First & 0xE0) == 0xC0) {
    Size = 4;
    if (Data.size() >= Size)
      Value = ((First & 0x1Fu) << 24) | (B(1) << 16) | (B(2) << 8) | B(3);
  } else if (First == 0xFF) {
    Size = 5;
    if (Data.size() >= Size)
      Value = (B(1) << 24) | (B(2) << 16) | (B(3) << 8) | B(4);
  } else {
    return std::nullopt;
  }
  if (Data.size() < Size)
    return std::nullopt;
  Data = Data.drop_front(Size);
  return Value;
}

/// A 16-bit number IDA packs in one, two or three bytes.
std::optional<uint16_t> unpackWord(llvm::StringRef &Data) {
  if (Data.empty())
    return std::nullopt;
  const auto B = [&](size_t I) { return uint16_t(uint8_t(Data[I])); };
  const uint8_t First = uint8_t(Data[0]);
  size_t Size = 0;
  uint16_t Value = 0;
  if (First < 0x80) {
    Size = 1;
    Value = First;
  } else if ((First & 0xC0) == 0x80) {
    Size = 2;
    if (Data.size() >= Size)
      Value = uint16_t(((First & 0x3Fu) << 8) | B(1));
  } else if (First == 0xFF) {
    Size = 3;
    if (Data.size() >= Size)
      Value = uint16_t((B(1) << 8) | B(2));
  } else {
    return std::nullopt;
  }
  if (Data.size() < Size)
    return std::nullopt;
  Data = Data.drop_front(Size);
  return Value;
}

/// A 64-bit address: its low and then its high 32 bits, each packed.
std::optional<uint64_t> unpackAddress(llvm::StringRef &Data) {
  const auto Low = unpackDword(Data);
  const auto High = Low ? unpackDword(Data) : std::nullopt;
  if (!High)
    return std::nullopt;
  return (uint64_t(*High) << 32) | *Low;
}

std::string withoutTerminator(llvm::StringRef Value) {
  return Value.take_until([](char C) { return C == '\0'; }).str();
}

/// The key of \p Tag record \p Index of \p Node.
std::string netnodeKey(uint64_t Node, char Tag, uint64_t Index) {
  std::string Key = ".";
  for (int Shift = 56; Shift >= 0; Shift -= 8)
    Key += char(uint8_t(Node >> Shift));
  Key += Tag;
  for (int Shift = 56; Shift >= 0; Shift -= 8)
    Key += char(uint8_t(Index >> Shift));
  return Key;
}

} // namespace

llvm::Expected<Database>
Database::parse(std::unique_ptr<llvm::MemoryBuffer> Buffer) {
  if (!Buffer)
    return fail("no data");
  const auto Bytes = llvm::ArrayRef<uint8_t>(
      reinterpret_cast<const uint8_t *>(Buffer->getBufferStart()),
      Buffer->getBufferSize());
  if (Bytes.size() < 0x20 || std::memcmp(Bytes.data(), "IDA2", 4))
    return fail("not a 64-bit IDA database (no IDA2 signature)");
  if (le32(Bytes.data() + 0x1A) != 0xAABBCCDDu)
    return fail("not an IDA database (no header signature)");
  Database D;
  D.Version = le16(Bytes.data() + 0x1E);
  if (D.Version != kVersion)
    return fail("header version " + llvm::Twine(D.Version) +
                " is not supported; IDA 9 databases are version 910");
  const uint64_t Tree = llvm::support::endian::read64le(Bytes.data() + 0x0E);
  // next free page (4), page size (2), root (4), records (4), pages (4), 0.
  constexpr size_t TreeHeader = 19;
  if (Tree > Bytes.size() ||
      Bytes.size() - Tree < TreeHeader + kTreeSignature.size() ||
      llvm::StringRef(reinterpret_cast<const char *>(Bytes.data() + Tree) +
                          TreeHeader,
                      kTreeSignature.size()) != kTreeSignature)
    return fail("no B-tree v2 where the header places ID0: its sections are "
                "compressed, as IDA saves a database with PACK_DATABASE = 2 "
                "(IDA saves it readable with PACK_DATABASE = 1)");
  D.PageSize = le16(Bytes.data() + Tree + 4);
  D.Root = le32(Bytes.data() + Tree + 6);
  D.Records = le32(Bytes.data() + Tree + 10);
  if (D.PageSize < 64 || D.PageSize > limits::loader::kMaxIDAPageBytes)
    return fail("page size " + llvm::Twine(D.PageSize) + " is not supported");
  D.Tree = Tree;
  D.Buffer = std::move(Buffer);
  return D;
}

llvm::Expected<Database> Database::read(llvm::StringRef Path) {
  uint64_t Size = 0;
  if (const auto EC = llvm::sys::fs::file_size(Path, Size))
    return fail("cannot read " + Path + ": " + EC.message());
  if (Size > limits::loader::kMaxIDADatabaseBytes)
    return fail(Path + " is larger than " +
                llvm::Twine(limits::loader::kMaxIDADatabaseBytes) + " bytes");
  auto Buffer = llvm::MemoryBuffer::getFile(Path, /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return fail("cannot read " + Path + ": " + Buffer.getError().message());
  return parse(std::move(*Buffer));
}

llvm::Error Database::forEachRecord(
    llvm::function_ref<bool(llvm::StringRef Key, llvm::StringRef Value)> Visit)
    const {
  const auto *Data =
      reinterpret_cast<const uint8_t *>(Buffer->getBufferStart());
  const size_t Size = Buffer->getBufferSize();
  const size_t Pages = (Size - Tree) / PageSize;
  // A record at Offset of Page: its key bytes and its value.
  struct Record {
    llvm::StringRef Key, Value;
  };
  const auto RecordAt = [&](const uint8_t *Page,
                            uint32_t Offset) -> std::optional<Record> {
    if (Offset + 2u > PageSize)
      return std::nullopt;
    const uint16_t KeyBytes = le16(Page + Offset);
    if (Offset + 4u + KeyBytes > PageSize)
      return std::nullopt;
    const uint16_t ValueBytes = le16(Page + Offset + 2 + KeyBytes);
    if (Offset + 4u + KeyBytes + ValueBytes > PageSize)
      return std::nullopt;
    const auto *Chars = reinterpret_cast<const char *>(Page);
    return Record{llvm::StringRef(Chars + Offset + 2, KeyBytes),
                  llvm::StringRef(Chars + Offset + 4 + KeyBytes, ValueBytes)};
  };
  // Depth-first, in key order: an index page's leftmost child, then each
  // entry's record and its child.
  struct Frame {
    uint32_t Page;
    uint32_t Next; // the entry to visit next; 0 before the leftmost child
  };
  llvm::SmallVector<Frame, 16> Stack{{Root, 0}};
  std::set<uint32_t> Entered{Root};
  std::string Previous;
  uint64_t Seen = 0;
  while (!Stack.empty()) {
    Frame &F = Stack.back();
    if (F.Page == 0 || F.Page >= Pages)
      return fail("page " + llvm::Twine(F.Page) + " lies outside the tree");
    const uint8_t *Page = Data + Tree + size_t(F.Page) * PageSize;
    const uint32_t Child = le32(Page);
    const uint16_t Count = le16(Page + 4);
    if (6u + 6u * Count > PageSize)
      return fail("page " + llvm::Twine(F.Page) + " states too many entries");
    if (Child == 0) {
      // A leaf: every record, its key completed by the previous key of the
      // same page.
      Previous.clear();
      for (uint32_t I = 0; I < Count; ++I) {
        const uint8_t *Entry = Page + 6 + 6 * I;
        const uint16_t Shared = le16(Entry);
        const auto R = RecordAt(Page, le16(Entry + 4));
        if (!R || Shared > Previous.size())
          return fail("a record of page " + llvm::Twine(F.Page) +
                      " does not fit its page");
        Previous.resize(Shared);
        Previous += R->Key;
        if (++Seen > Records)
          return fail("the tree holds more records than its header states");
        if (!Visit(Previous, R->Value))
          return llvm::Error::success();
      }
      Stack.pop_back();
      continue;
    }
    // An index page: the leftmost child first, then entry by entry.
    if (F.Next > Count) {
      Stack.pop_back();
      continue;
    }
    uint32_t Into = Child;
    if (F.Next > 0) {
      const uint8_t *Entry = Page + 6 + 6 * (F.Next - 1);
      const auto R = RecordAt(Page, le16(Entry + 4));
      if (!R)
        return fail("a record of page " + llvm::Twine(F.Page) +
                    " does not fit its page");
      Previous = R->Key.str();
      if (++Seen > Records)
        return fail("the tree holds more records than its header states");
      if (!Visit(Previous, R->Value))
        return llvm::Error::success();
      Into = le32(Entry);
    }
    ++F.Next;
    if (Stack.size() >= limits::loader::kMaxIDATreeDepth)
      return fail("the tree is deeper than " +
                  llvm::Twine(limits::loader::kMaxIDATreeDepth) + " pages");
    if (!Entered.insert(Into).second)
      return fail("page " + llvm::Twine(Into) + " is reached twice");
    Stack.push_back({Into, 0});
  }
  if (Seen != Records)
    return fail("the tree holds " + llvm::Twine(Seen) +
                " records where its header states " + llvm::Twine(Records));
  return llvm::Error::success();
}

llvm::Expected<std::optional<std::string>>
Database::value(llvm::StringRef Key) const {
  std::optional<std::string> Found;
  if (auto E = forEachRecord([&](llvm::StringRef K, llvm::StringRef V) {
        if (K != Key)
          return K < Key;
        Found = V.str();
        return false;
      }))
    return std::move(E);
  return Found;
}

llvm::Expected<std::optional<uint64_t>>
Database::nodeNamed(llvm::StringRef Name) const {
  auto Value = value(("N" + Name).str());
  if (!Value)
    return Value.takeError();
  if (!*Value || (*Value)->size() != 8)
    return std::optional<uint64_t>();
  return std::optional<uint64_t>(
      llvm::support::endian::read64le((*Value)->data()));
}

llvm::Expected<Inventory<NamedAddress>> Database::names() const {
  Inventory<NamedAddress> Names;
  if (auto E = forEachRecord([&](llvm::StringRef Key, llvm::StringRef Value) {
        if (Key.size() == 10 && Key[0] == '.' && Key[9] == 'N' &&
            be64(Key, 1) < kSpecialNodes)
          Names.Items.push_back({be64(Key, 1), withoutTerminator(Value)});
        return true;
      }))
    return std::move(E);
  return Names;
}

llvm::Expected<Inventory<AddressComment>> Database::comments() const {
  Inventory<AddressComment> Comments;
  if (auto E = forEachRecord([&](llvm::StringRef Key, llvm::StringRef Value) {
        if (Key.size() == 18 && Key[0] == '.' && Key[9] == 'S' &&
            be64(Key, 1) < kSpecialNodes && be64(Key, 10) <= 1)
          Comments.Items.push_back(
              {be64(Key, 1), be64(Key, 10) == 1, withoutTerminator(Value)});
        return true;
      }))
    return std::move(E);
  return Comments;
}

llvm::Expected<Inventory<AddressRange>>
Database::rangesOf(llvm::StringRef Node, llvm::StringRef What,
                   std::optional<bool> Tails) const {
  Inventory<AddressRange> Ranges;
  auto Id = nodeNamed(Node);
  if (!Id)
    return Id.takeError();
  if (!*Id) {
    Ranges.Unread.push_back("the database names no " + Node.str() + " node");
    return Ranges;
  }
  const std::string Prefix = netnodeKey(**Id, 'S', 0).substr(0, 10);
  if (auto E = forEachRecord([&](llvm::StringRef Key, llvm::StringRef Value) {
        if (!Key.starts_with(Prefix))
          return Key < Prefix;
        if (Key.size() != 18)
          return true;
        llvm::StringRef Packed = Value;
        const auto Start = unpackAddress(Packed);
        const auto Size = Start ? unpackAddress(Packed) : std::nullopt;
        // A function record's flags follow its range.
        const auto Flags =
            Size && Tails ? unpackWord(Packed) : std::optional<uint16_t>(0);
        if (!Size || !Flags || *Start != be64(Key, 10) ||
            *Size > UINT64_MAX - *Start) {
          if (Ranges.Unread.size() < limits::loader::kMaxIDAUnreadReasons)
            Ranges.Unread.push_back("the " + What.str() + " at 0x" +
                                    llvm::utohexstr(be64(Key, 10)) +
                                    " does not unpack");
          return true;
        }
        if (!Tails || bool(*Flags & kFunctionTail) == *Tails)
          Ranges.Items.push_back({*Start, *Start + *Size});
        return true;
      }))
    return std::move(E);
  return Ranges;
}

llvm::Expected<Inventory<AddressRange>> Database::functions() const {
  return rangesOf("$ funcs", "function", /*Tails=*/false);
}

llvm::Expected<Inventory<AddressRange>> Database::functionTails() const {
  return rangesOf("$ funcs", "function", /*Tails=*/true);
}

llvm::Expected<Inventory<AddressRange>> Database::segments() const {
  return rangesOf("$ segs", "segment", std::nullopt);
}

llvm::Expected<std::string> Database::rootSupval(uint64_t Index,
                                                 size_t Bytes) const {
  auto Root = nodeNamed("Root Node");
  if (!Root)
    return Root.takeError();
  if (!*Root)
    return std::string();
  auto Value = value(netnodeKey(**Root, 'S', Index));
  if (!Value)
    return Value.takeError();
  return *Value && (*Value)->size() == Bytes ? **Value : std::string();
}

// The root node keeps the input file's MD5 as supval 0x516 and its SHA-256
// as 0x545.
llvm::Expected<std::string> Database::inputMD5() const {
  return rootSupval(0x516, 16);
}

llvm::Expected<std::string> Database::inputSHA256() const {
  return rootSupval(0x545, 32);
}

} // namespace neverd::ida
