//===- PDBDataDeclarations.cpp - The objects a PDB declares ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PDBDataDeclarations.h"

#include "PDBProcedureSignatures.h"

#include "neverd/debug/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/TypeDeserializer.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <tuple>

using namespace neverd;
using namespace neverd::pdb_loader_detail;
using namespace llvm::codeview;
using llvm::support::endian::read16le;
using llvm::support::endian::read32le;

namespace {

/// The record of a variable from its prefix on: its type, its place and its
/// name, which a zero ends.
constexpr uint32_t TypeAt = sizeof(RecordPrefix);
constexpr uint32_t OffsetAt = TypeAt + sizeof(uint32_t);
constexpr uint32_t SectionAt = OffsetAt + sizeof(uint32_t);
constexpr uint32_t NameAt = SectionAt + sizeof(uint16_t);

auto placeOf(const DataDeclaration &Object) {
  return std::pair(Object.Section, Object.Offset);
}

} // namespace

DataDeclarations::DataDeclarations(const llvm::pdb::PDBFile &File,
                                   uint32_t SymbolRecords)
    : Records(File, SymbolRecords) {
  PDBStreamBytes::Room Copy;
  for (uint32_t At = 0; At < Records.size();) {
    const auto Prefix = Records.read(At, sizeof(RecordPrefix), Copy);
    if (Prefix.empty())
      break;
    const uint32_t Bytes = read16le(Prefix.data()) + sizeof(uint16_t);
    if (Bytes < sizeof(RecordPrefix) || Bytes > Records.size() - At)
      break;
    const auto Kind =
        static_cast<SymbolKind>(read16le(Prefix.data() + sizeof(uint16_t)));
    if ((Kind == SymbolKind::S_GDATA32 || Kind == SymbolKind::S_LDATA32) &&
        Bytes > NameAt) {
      const uint8_t *const Fixed = Records.read(At, NameAt, Copy).data();
      Objects.push_back({read16le(Fixed + SectionAt),
                         read32le(Fixed + OffsetAt), At,
                         TypeIndex(read32le(Fixed + TypeAt))});
    }
    At += Bytes;
  }
  // The stream keeps the records in the order of a hash of their names.
  llvm::sort(Objects, [](const DataDeclaration &A, const DataDeclaration &B) {
    return std::tuple(A.Section, A.Offset, A.Record) <
           std::tuple(B.Section, B.Offset, B.Record);
  });
  size_t Kept = 0;
  PDBStreamBytes::Room Other;
  for (const DataDeclaration &Object : Objects) {
    if (Kept == 0 || placeOf(Objects[Kept - 1]) != placeOf(Object)) {
      Objects[Kept++] = Object;
      continue;
    }
    DataDeclaration &Shared = Objects[Kept - 1];
    if (Shared.Type != Object.Type)
      Shared.Type = TypeIndex::None();
    if (nameIn(Object.Record, Copy) < nameIn(Shared.Record, Other))
      Shared.Record = Object.Record;
  }
  Objects.resize(Kept);
  Objects.shrink_to_fit();
}

size_t DataDeclarations::countThrough(uint16_t Section, uint32_t Offset) const {
  return llvm::partition_point(Objects,
                               [&](const DataDeclaration &Object) {
                                 return placeOf(Object) <=
                                        std::pair(Section, Offset);
                               }) -
         Objects.begin();
}

llvm::StringRef DataDeclarations::nameIn(uint32_t Record,
                                         PDBStreamBytes::Room &Copy) const {
  const auto Prefix = Records.read(Record, sizeof(RecordPrefix), Copy);
  if (Prefix.empty())
    return {};
  const uint32_t Bytes = read16le(Prefix.data()) + sizeof(uint16_t);
  const auto Whole = Records.read(Record, Bytes, Copy);
  if (Whole.size() <= NameAt)
    return {};
  return llvm::StringRef(reinterpret_cast<const char *>(Whole.data()) + NameAt,
                         Whole.size() - NameAt)
      .take_until([](char C) { return C == '\0'; });
}

std::string DataDeclarations::name(const DataDeclaration &Object) const {
  PDBStreamBytes::Room Copy;
  return nameIn(Object.Record, Copy).str();
}

ObjectExtent pdb_loader_detail::objectExtent(PDBTypeStream::Reader &Types,
                                             TypeIndex Type,
                                             uint16_t PointerBytes) {
  ObjectExtent Result;
  // The size of a record \p Tag declares, unless it only names one.
  const auto Declared = [&](auto Tag, const CVType &Record,
                            auto Size) -> uint64_t {
    if (llvm::Error Failure = TypeDeserializer::deserializeAs(
            const_cast<CVType &>(Record), Tag)) {
      llvm::consumeError(std::move(Failure));
      return 0;
    }
    if (!Tag.isForwardRef())
      return Size(Tag);
    Result.Named = Type;
    return 0;
  };
  for (int Depth = 0; Depth < limits::debug::kMaxPDBUnwrapDepth; ++Depth) {
    if (Type.isNoneType())
      return Result;
    if (Type.isSimple()) {
      if (const TypeRef Primitive = primitiveType(Type, PointerBytes))
        Result.Bytes = Primitive->Size;
      return Result;
    }
    const std::optional<CVType> Record = Types.find(Type);
    if (!Record)
      return Result;
    switch (Record->kind()) {
    case LF_MODIFIER: {
      ModifierRecord Modifier;
      if (llvm::Error Failure = TypeDeserializer::deserializeAs(
              const_cast<CVType &>(*Record), Modifier)) {
        llvm::consumeError(std::move(Failure));
        return Result;
      }
      Type = Modifier.getModifiedType();
      continue;
    }
    case LF_POINTER: {
      PointerRecord Pointer;
      if (llvm::Error Failure = TypeDeserializer::deserializeAs(
              const_cast<CVType &>(*Record), Pointer)) {
        llvm::consumeError(std::move(Failure));
        return Result;
      }
      // What points to a member of a class not defined there has no size.
      Result.Bytes = Pointer.getSize();
      return Result;
    }
    case LF_ARRAY: {
      ArrayRecord Array;
      if (llvm::Error Failure = TypeDeserializer::deserializeAs(
              const_cast<CVType &>(*Record), Array)) {
        llvm::consumeError(std::move(Failure));
        return Result;
      }
      Result.Bytes = Array.getSize();
      return Result;
    }
    case LF_CLASS:
    case LF_STRUCTURE:
    case LF_INTERFACE:
      Result.Bytes = Declared(ClassRecord(), *Record, [](const auto &Class) {
        return Class.getSize();
      });
      return Result;
    case LF_CLASS2:
    case LF_STRUCTURE2:
    case LF_INTERFACE2:
      Result.Bytes = Declared(Class2Record(), *Record, [](const auto &Class) {
        return Class.getSize();
      });
      return Result;
    case LF_UNION:
      Result.Bytes = Declared(UnionRecord(), *Record, [](const auto &Union) {
        return Union.getSize();
      });
      return Result;
    case LF_ENUM: {
      TypeIndex Underlying;
      Declared(EnumRecord(), *Record, [&](const auto &Enum) -> uint64_t {
        Underlying = Enum.getUnderlyingType();
        return 0;
      });
      if (Underlying.isNoneType())
        return Result;
      Type = Underlying;
      continue;
    }
    default:
      return Result;
    }
  }
  return Result;
}
