//===- PDBTypeRecords.cpp - The type records of a PDB, by index -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PDBTypeRecords.h"

#include "neverd/types/Limits.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/RecordSerialization.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/PDB/Native/TpiStream.h"
#include "llvm/Support/BinaryStreamRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace neverd::types {
namespace {

namespace cv = llvm::codeview;

/// Reads what a record holds, in its order.  Where the record ends too early
/// or a number has no kind it knows, that and all after it read as nothing,
/// and ok() tells.
class Cursor {
public:
  explicit Cursor(llvm::ArrayRef<uint8_t> Rest) : Rest(Rest) {}

  bool ok() const { return Ok; }
  bool done() const { return Rest.empty(); }

  void fail() {
    Ok = false;
    Rest = {};
  }
  void skip(size_t Size) {
    if (Size > Rest.size())
      fail();
    else
      Rest = Rest.drop_front(Size);
  }
  template <typename T> T integer() {
    if (sizeof(T) > Rest.size()) {
      fail();
      return 0;
    }
    const T Value =
        llvm::support::endian::read<T, llvm::endianness::little>(Rest.data());
    Rest = Rest.drop_front(sizeof(T));
    return Value;
  }
  cv::TypeIndex type() { return cv::TypeIndex(integer<uint32_t>()); }
  /// A number in as many bytes as its kind takes.  One of a signed kind reads
  /// as the bits it has there, or with its sign carried on where \p Signed
  /// asks.
  uint64_t number(bool Signed = false) {
    const uint16_t Leaf = integer<uint16_t>();
    if (Leaf < cv::LF_NUMERIC)
      return Leaf;
    const auto extended = [&](auto Value) {
      return Signed ? static_cast<uint64_t>(int64_t{Value})
                    : uint64_t{std::make_unsigned_t<decltype(Value)>(Value)};
    };
    switch (Leaf) {
    case cv::LF_CHAR:
      return extended(integer<int8_t>());
    case cv::LF_SHORT:
      return extended(integer<int16_t>());
    case cv::LF_USHORT:
      return integer<uint16_t>();
    case cv::LF_LONG:
      return extended(integer<int32_t>());
    case cv::LF_ULONG:
      return integer<uint32_t>();
    case cv::LF_QUADWORD:
      return extended(integer<int64_t>());
    case cv::LF_UQUADWORD:
      return integer<uint64_t>();
    default:
      fail();
      return 0;
    }
  }
  llvm::StringRef text() {
    const void *End =
        Rest.empty() ? nullptr : std::memchr(Rest.data(), 0, Rest.size());
    if (!End) {
      fail();
      return {};
    }
    const llvm::StringRef Text(reinterpret_cast<const char *>(Rest.data()),
                               static_cast<const uint8_t *>(End) - Rest.data());
    Rest = Rest.drop_front(Text.size() + 1);
    return Text;
  }
  /// The bytes up to where the next member of a list is aligned: the first
  /// says how many.
  void skipPadding() {
    if (!Rest.empty() && Rest.front() >= cv::LF_PAD0)
      skip(Rest.front() & 0xf);
  }

private:
  llvm::ArrayRef<uint8_t> Rest;
  bool Ok = true;
};

/// The bytes of \p Record, which says how many follow that number.
uint32_t recordSize(const uint8_t *Record) {
  return llvm::support::endian::read16le(Record) + sizeof(uint16_t);
}

} // namespace

PDBTypeRecords::PDBTypeRecords(const llvm::pdb::TpiStream &Tpi)
    : First(Tpi.TypeIndexBegin()) {
  const uint32_t Count = Tpi.getNumTypeRecords();
  const llvm::BinaryStreamRef Stream = Tpi.typeArray().getUnderlyingStream();
  // The file scatters the stream over its blocks.  A record that lies in one
  // piece is read where it is, and the stream puts the others together and
  // keeps them.
  uint64_t At = 0;
  llvm::ArrayRef<uint8_t> Piece;
  const auto bytes = [&](uint32_t Size) -> const uint8_t * {
    llvm::Error Failure = llvm::Error::success();
    if (Piece.size() < Size)
      Failure = Stream.readLongestContiguousChunk(At, Piece);
    llvm::ArrayRef<uint8_t> Whole = Piece;
    if (!Failure && Piece.size() < Size)
      Failure = Stream.readBytes(At, Size, Whole);
    if (!Failure)
      return Whole.data();
    llvm::consumeError(std::move(Failure));
    return nullptr;
  };
  const uint64_t End = Stream.getLength();
  Records.reserve(std::min<uint64_t>(Count, End / sizeof(cv::RecordPrefix)));
  while (Records.size() < Count && End - At >= sizeof(cv::RecordPrefix)) {
    const uint8_t *Prefix = bytes(sizeof(cv::RecordPrefix));
    if (!Prefix)
      break;
    const uint32_t Size = recordSize(Prefix);
    if (Size < sizeof(cv::RecordPrefix) || Size > End - At)
      break;
    const uint8_t *Record = bytes(Size);
    if (!Record)
      break;
    Records.push_back(Record);
    At += Size;
    Piece = Piece.drop_front(std::min<size_t>(Size, Piece.size()));
  }
  readNamed();
}

cv::CVType PDBTypeRecords::get(cv::TypeIndex Index) const {
  const uint32_t At = Index.getIndex() - First;
  if (Index.getIndex() < First || At >= Records.size())
    return {};
  return llvm::ArrayRef(Records[At], recordSize(Records[At]));
}

void PDBTypeRecords::readNamed() {
  NamedPlaces.assign(Records.size(), 0);
  for (uint32_t I = 0; I < Records.size(); ++I) {
    const cv::CVType Type = get(cv::TypeIndex(First + I));
    Named Record;
    Record.Kind = Type.kind();
    const bool Class = Record.Kind == cv::LF_CLASS ||
                       Record.Kind == cv::LF_STRUCTURE ||
                       Record.Kind == cv::LF_INTERFACE;
    if (!Class && !Record.isUnion() && !Record.isEnum())
      continue;
    Cursor At(Type.content());
    // How many members it has.
    At.skip(sizeof(uint16_t));
    const auto Options = static_cast<cv::ClassOptions>(At.integer<uint16_t>());
    if (Record.isEnum())
      Record.Underlying = At.type();
    Record.Members = At.type();
    // The class it derives from, and the shape of its virtual functions.
    if (Class)
      At.skip(2 * sizeof(uint32_t));
    if (!Record.isEnum())
      Record.Size = At.number();
    Record.Name = At.text();
    const auto has = [&](cv::ClassOptions Option) {
      return (Options & Option) != cv::ClassOptions::None;
    };
    Record.Forward = has(cv::ClassOptions::ForwardReference);
    if (has(cv::ClassOptions::HasUniqueName))
      Record.UniqueName = At.text();
    if (!At.ok())
      continue;
    Record.Index = cv::TypeIndex(First + I);
    NamedRecords.push_back(Record);
    NamedPlaces[I] = static_cast<uint32_t>(NamedRecords.size());
  }
}

const PDBTypeRecords::Named *PDBTypeRecords::named(cv::TypeIndex Index) const {
  const uint32_t At = Index.getIndex() - First;
  if (Index.getIndex() < First || At >= NamedPlaces.size() || !NamedPlaces[At])
    return nullptr;
  return &NamedRecords[NamedPlaces[At] - 1];
}

PDBTypeRecords::MemberList PDBTypeRecords::members(cv::TypeIndex List) const {
  using Field = MemberList::Field;
  constexpr size_t Attributes = sizeof(uint16_t), Type = sizeof(uint32_t);
  MemberList Result;
  // A long list continues in another, which a well-formed stream never loops
  // back from; the bound guards a malformed one.
  for (unsigned Lists = 0;
       !List.isNoneType() &&
       Lists < ::neverd::limits::types::kPDBTypeImportImporterFieldsListsLimit;
       ++Lists) {
    const cv::CVType Record = get(List);
    if (Record.kind() != cv::LF_FIELDLIST)
      break;
    List = cv::TypeIndex::None();
    Cursor At(Record.content());
    while (!At.done()) {
      Field Member;
      switch (At.integer<uint16_t>()) {
      case cv::LF_MEMBER:
        At.skip(Attributes);
        Member.Type = At.type();
        Member.Offset = At.number();
        Member.Name = At.text();
        if (At.ok())
          Result.Fields.push_back(Member);
        break;
      case cv::LF_BCLASS:
      case cv::LF_BINTERFACE:
        At.skip(Attributes);
        Member.Is = Field::Kind::Base;
        Member.Type = At.type();
        Member.Offset = At.number();
        if (At.ok())
          Result.Fields.push_back(Member);
        break;
      case cv::LF_VFUNCTAB:
        At.skip(Attributes);
        Member.Is = Field::Kind::Functions;
        Member.Type = At.type();
        if (At.ok())
          Result.Fields.push_back(Member);
        break;
      case cv::LF_ENUMERATE: {
        At.skip(Attributes);
        const uint64_t Bits = At.number(/*Signed=*/true);
        const llvm::StringRef Name = At.text();
        if (At.ok())
          Result.Values.push_back({Name, Bits});
        break;
      }
      case cv::LF_INDEX:
        At.skip(Attributes);
        List = At.type();
        break;
      // The type of the base and of the pointer to its table, and where both
      // are found.
      case cv::LF_VBCLASS:
      case cv::LF_IVBCLASS:
        At.skip(Attributes + 2 * Type);
        At.number();
        At.number();
        break;
      case cv::LF_STMEMBER:
      case cv::LF_METHOD:
      case cv::LF_NESTTYPE:
        At.skip(Attributes + Type);
        At.text();
        break;
      case cv::LF_ONEMETHOD: {
        cv::MemberAttributes Method;
        Method.Attrs = At.integer<uint16_t>();
        At.skip(Type);
        // Its place in the table of the class that brings it in.
        if (Method.isIntroducedVirtual())
          At.skip(sizeof(uint32_t));
        At.text();
        break;
      }
      default:
        At.fail();
        break;
      }
      if (!At.ok())
        return Result;
      At.skipPadding();
    }
  }
  return Result;
}

} // namespace neverd::types
