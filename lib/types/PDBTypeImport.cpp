//===- PDBTypeImport.cpp - Local types from a PDB's type records ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/types/PDBTypeImport.h"

#include "neverd/types/CodeViewCallingConvention.h"
#include "neverd/types/CodeViewFunctionParameters.h"
#include "neverd/types/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/DebugInfo/CodeView/CVTypeVisitor.h"
#include "llvm/DebugInfo/CodeView/LazyRandomTypeCollection.h"
#include "llvm/DebugInfo/CodeView/TypeDeserializer.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/CodeView/TypeVisitorCallbacks.h"
#include "llvm/DebugInfo/PDB/IPDBSession.h"
#include "llvm/DebugInfo/PDB/Native/DbiStream.h"
#include "llvm/DebugInfo/PDB/Native/NativeSession.h"
#include "llvm/DebugInfo/PDB/Native/PDBFile.h"
#include "llvm/DebugInfo/PDB/Native/TpiStream.h"
#include "llvm/DebugInfo/PDB/PDB.h"
#include "llvm/DebugInfo/PDB/PDBTypes.h"

#include <algorithm>
#include <optional>
#include <string>

namespace neverd::types {
namespace {

namespace cv = llvm::codeview;

std::optional<Builtin> builtinOf(cv::SimpleTypeKind Kind) {
  switch (Kind) {
#define NEVERD_PDB_SIMPLE_TYPE(CodeViewKind, BuiltinName)                      \
  case cv::SimpleTypeKind::CodeViewKind:                                       \
    return Builtin::BuiltinName;
#include "PDBSimpleTypes.def"
  default:
    return std::nullopt;
  }
}

/// The size of a pointer a simple type mode makes; zero for a direct type.
unsigned simplePointerBytes(cv::SimpleTypeMode Mode) {
  switch (Mode) {
  case cv::SimpleTypeMode::Direct:
    return 0;
  case cv::SimpleTypeMode::NearPointer:
    return 2;
  case cv::SimpleTypeMode::FarPointer:
  case cv::SimpleTypeMode::HugePointer:
  case cv::SimpleTypeMode::NearPointer32:
  case cv::SimpleTypeMode::FarPointer32:
    return 4;
  case cv::SimpleTypeMode::NearPointer64:
    return 8;
  case cv::SimpleTypeMode::NearPointer128:
    return 16;
  }
  return 8;
}

DataModel dataModelOf(llvm::pdb::PDB_Machine Machine) {
  switch (Machine) {
  case llvm::pdb::PDB_Machine::x86:
  case llvm::pdb::PDB_Machine::ArmNT:
  case llvm::pdb::PDB_Machine::Arm:
  case llvm::pdb::PDB_Machine::Thumb:
    return DataModel::ILP32;
  default:
    return DataModel::LLP64;
  }
}

template <typename RecordT>
std::optional<RecordT> deserialize(const cv::CVType &Type) {
  RecordT Record(static_cast<cv::TypeRecordKind>(Type.kind()));
  if (auto Err = cv::TypeDeserializer::deserializeAs<RecordT>(
          const_cast<cv::CVType &>(Type), Record)) {
    llvm::consumeError(std::move(Err));
    return std::nullopt;
  }
  return Record;
}

bool isClassKind(cv::TypeLeafKind Kind) {
  return Kind == cv::LF_STRUCTURE || Kind == cv::LF_CLASS ||
         Kind == cv::LF_INTERFACE;
}

/// What one field list holds, in order.
class FieldCollector final : public cv::TypeVisitorCallbacks {
public:
  struct Data {
    std::string Name;
    cv::TypeIndex Type;
    uint64_t Offset = 0;
    /// A base class, or the pointer to the class's virtual functions: the
    /// list names them before the members, whatever their offsets.
    bool Base = false;
  };

  llvm::Error visitKnownMember(cv::CVMemberRecord &,
                               cv::DataMemberRecord &Record) override {
    Fields.push_back(
        {Record.getName().str(), Record.getType(), Record.getFieldOffset()});
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(cv::CVMemberRecord &,
                               cv::BaseClassRecord &Record) override {
    Fields.push_back({"baseclass_" + std::to_string(Record.getBaseOffset()),
                      Record.getBaseType(), Record.getBaseOffset(), true});
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(cv::CVMemberRecord &,
                               cv::VFPtrRecord &Record) override {
    Fields.push_back({"__vftable", Record.getType(), 0, true});
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(cv::CVMemberRecord &,
                               cv::EnumeratorRecord &Record) override {
    const llvm::APSInt &Value = Record.getValue();
    Enumerators.push_back({Record.getName().str(),
                           Value.isSigned()
                               ? static_cast<uint64_t>(Value.getSExtValue())
                               : Value.getZExtValue(),
                           std::string()});
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(cv::CVMemberRecord &,
                               cv::ListContinuationRecord &Record) override {
    Continuation = Record.getContinuationIndex();
    return llvm::Error::success();
  }

  std::vector<Data> Fields;
  std::vector<Enumerator> Enumerators;
  std::optional<cv::TypeIndex> Continuation;
};

class Importer {
public:
  Importer(llvm::pdb::TpiStream &Tpi, TypeLibrary &Library)
      : Tpi(Tpi), Types(Tpi.typeCollection()), Library(Library) {}

  PDBTypeImportStats run();

private:
  /// The type index of the definition a record names: itself when it is
  /// one, the definition of its unique name or name otherwise.
  std::optional<cv::TypeIndex> definition(cv::TypeIndex Index);
  /// Another definition the stream gives the class or union \p Index names,
  /// the largest of at most \p Room bytes; none where every one is larger.
  std::optional<cv::TypeIndex> smallerDefinition(cv::TypeIndex Index,
                                                 uint64_t Room);
  /// Whether the library's record \p Name is \p Definition: a stream may
  /// define a name several times, as each function's own closure class.
  bool ownsName(llvm::StringRef Name, cv::TypeIndex Definition);
  /// The type \p Index is.  Where a member holds it (\p Held), a class or
  /// union whose name the library gives another definition is written out in
  /// place, as an unnamed one is: its layout is part of the member's record.
  TypeExprRef expr(cv::TypeIndex Index, bool Held = false);
  TypeExprRef exprUncached(cv::TypeIndex Index, bool Held);
  uint64_t sizeOf(cv::TypeIndex Index);
  /// How MSVC aligns a value of \p Index: naturally, but no further than
  /// the #pragma pack of the record it is.
  uint32_t alignOf(cv::TypeIndex Index);
  /// How a record was laid out, found from the offsets and size the
  /// compiler chose.
  struct RecordLayout {
    /// The #pragma pack: zero when its members sit where they would unpacked,
    /// else the largest pack that puts them where they are.
    uint32_t Pack = 0;
    /// The __declspec(align) a size past its members' alignment asks for:
    /// the smallest that pads them to that size; zero for none.
    uint32_t Declared = 0;
    /// How the record aligns.
    uint32_t Alignment = 1;
  };
  const RecordLayout &layoutOf(cv::TypeIndex Definition);
  /// The words a pointer to a member holds under the inheritance model its
  /// record states; null for one that is an ordinary function pointer, whose
  /// first argument is the object.
  TypeExprRef memberPointer(const cv::PointerRecord &Pointer);
  /// Whether \p Index is a class of no data, which takes no room as a base.
  bool holdsNothing(cv::TypeIndex Index);
  /// The bytes of the member \p Fields[\p I] of a record of \p Size bytes.
  /// One of a type the stream only declares has those up to the next member,
  /// and one of a type that goes past the record those the record has left.
  uint64_t extentOf(llvm::ArrayRef<FieldCollector::Data> Fields, size_t I,
                    uint64_t Size);
  std::shared_ptr<const RecordDef> record(cv::TypeIndex Definition);
  std::shared_ptr<const EnumDef> enumeration(cv::TypeIndex Definition);
  std::shared_ptr<const FunctionDef> function(cv::TypeIndex Return,
                                              cv::CallingConvention Convention,
                                              cv::TypeIndex Arguments,
                                              unsigned ParameterCount);
  /// The members of the field list \p List, its continuations included, of a
  /// record of \p Size bytes: the bases that hold data first, in the order
  /// they lie.
  FieldCollector fields(cv::TypeIndex List, uint64_t Size = 0);

  /// One more type read for another. A malformed stream may nest them without
  /// end, or in themselves.
  class Nested {
  public:
    explicit Nested(unsigned &Depth) : Depth(Depth) { ++Depth; }
    ~Nested() { --Depth; }
    Nested(const Nested &) = delete;
    Nested &operator=(const Nested &) = delete;
    bool tooDeep() const {
      return Depth > limits::types::kPDBTypeImportMaxDepth;
    }

  private:
    unsigned &Depth;
  };

  llvm::pdb::TpiStream &Tpi;
  cv::LazyRandomTypeCollection &Types;
  TypeLibrary &Library;
  llvm::StringMap<cv::TypeIndex> ByUniqueName;
  llvm::StringMap<cv::TypeIndex> ByName;
  /// The definitions of a unique name, or of the name of a record without
  /// one, that the stream defines more than once.
  llvm::StringMap<llvm::SmallVector<cv::TypeIndex, 2>> Variants;
  /// What each type is; null while it is read, as the sizes and alignments
  /// below are those of no data.
  llvm::DenseMap<uint32_t, TypeExprRef> Exprs;
  llvm::DenseMap<uint32_t, TypeExprRef> HeldExprs;
  /// The definitions being written out in place, which a malformed stream
  /// may nest in themselves.
  llvm::DenseSet<uint32_t> Placing;
  llvm::DenseMap<uint32_t, uint64_t> Sizes;
  llvm::DenseMap<uint32_t, uint32_t> Alignments;
  llvm::DenseMap<uint32_t, RecordLayout> Layouts;
  /// The classes asked for data, and whether they hold none; one being asked
  /// holds some, which ends a malformed stream's circle of bases.
  llvm::DenseMap<uint32_t, bool> Empty;
  unsigned Depth = 0;
  /// Records, named or in place, whose nesting did not flatten back.
  unsigned Mismatches = 0;
  unsigned UnsupportedFunctionTypes = 0;
};

std::optional<cv::TypeIndex> Importer::definition(cv::TypeIndex Index) {
  const cv::CVType Type = Types.getType(Index);
  llvm::StringRef Name, Unique;
  bool Forward = false;
  if (isClassKind(Type.kind())) {
    auto Record = deserialize<cv::ClassRecord>(Type);
    if (!Record)
      return std::nullopt;
    Forward = Record->isForwardRef();
    Name = Record->getName();
    Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
  } else if (Type.kind() == cv::LF_UNION) {
    auto Record = deserialize<cv::UnionRecord>(Type);
    if (!Record)
      return std::nullopt;
    Forward = Record->isForwardRef();
    Name = Record->getName();
    Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
  } else if (Type.kind() == cv::LF_ENUM) {
    auto Record = deserialize<cv::EnumRecord>(Type);
    if (!Record)
      return std::nullopt;
    Forward = Record->isForwardRef();
    Name = Record->getName();
    Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
  } else {
    return std::nullopt;
  }
  if (!Forward)
    return Index;
  if (!Unique.empty())
    if (auto Found = ByUniqueName.find(Unique); Found != ByUniqueName.end())
      return Found->second;
  if (auto Found = ByName.find(Name); Found != ByName.end())
    return Found->second;
  return std::nullopt;
}

std::optional<cv::TypeIndex> Importer::smallerDefinition(cv::TypeIndex Index,
                                                         uint64_t Room) {
  const cv::CVType Type = Types.getType(Index);
  llvm::StringRef Key;
  if (isClassKind(Type.kind())) {
    if (auto Record = deserialize<cv::ClassRecord>(Type))
      Key =
          Record->hasUniqueName() ? Record->getUniqueName() : Record->getName();
  } else if (Type.kind() == cv::LF_UNION) {
    if (auto Record = deserialize<cv::UnionRecord>(Type))
      Key =
          Record->hasUniqueName() ? Record->getUniqueName() : Record->getName();
  }
  if (Key.empty())
    return std::nullopt;
  std::optional<cv::TypeIndex> Best;
  if (const auto Found = Variants.find(Key); Found != Variants.end())
    for (const cv::TypeIndex Other : Found->second)
      if (const uint64_t Size = sizeOf(Other);
          Size && Size <= Room && (!Best || Size > sizeOf(*Best)))
        Best = Other;
  return Best;
}

bool Importer::ownsName(llvm::StringRef Name, cv::TypeIndex Definition) {
  const auto Chosen = ByName.find(Name);
  if (Chosen == ByName.end() || Chosen->second == Definition)
    return true;
  const auto members =
      [&](cv::TypeIndex Index) -> std::optional<cv::TypeIndex> {
    const cv::CVType Type = Types.getType(Index);
    if (Type.kind() == cv::LF_UNION) {
      if (auto Record = deserialize<cv::UnionRecord>(Type))
        return Record->getFieldList();
    } else if (isClassKind(Type.kind())) {
      if (auto Record = deserialize<cv::ClassRecord>(Type))
        return Record->getFieldList();
    }
    return std::nullopt;
  };
  const auto List = members(Definition);
  return List && List == members(Chosen->second) &&
         sizeOf(Definition) == sizeOf(Chosen->second);
}

uint64_t Importer::sizeOf(cv::TypeIndex Index) {
  if (Index.isNoneType())
    return 0;
  if (Index.isSimple()) {
    if (unsigned Bytes = simplePointerBytes(Index.getSimpleMode()))
      return Bytes;
    auto Kind = builtinOf(Index.getSimpleKind());
    return Kind ? Library.builtinBytes(*Kind) : 0;
  }
  if (auto Found = Sizes.find(Index.getIndex()); Found != Sizes.end())
    return Found->second;
  uint64_t Size = 0;
  const Nested Inside(Depth);
  if (Inside.tooDeep())
    return Size;
  Sizes[Index.getIndex()] = Size;
  const cv::CVType Type = Types.getType(Index);
  switch (Type.kind()) {
  case cv::LF_POINTER:
    if (auto Record = deserialize<cv::PointerRecord>(Type))
      Size = Record->getSize();
    break;
  case cv::LF_MODIFIER:
    if (auto Record = deserialize<cv::ModifierRecord>(Type))
      Size = sizeOf(Record->getModifiedType());
    break;
  case cv::LF_ARRAY:
    if (auto Record = deserialize<cv::ArrayRecord>(Type))
      Size = Record->getSize();
    break;
  case cv::LF_BITFIELD:
    if (auto Record = deserialize<cv::BitFieldRecord>(Type))
      Size = sizeOf(Record->getType());
    break;
  case cv::LF_STRUCTURE:
  case cv::LF_CLASS:
  case cv::LF_INTERFACE:
    if (auto Definition = definition(Index))
      if (auto Record =
              deserialize<cv::ClassRecord>(Types.getType(*Definition)))
        Size = Record->getSize();
    break;
  case cv::LF_UNION:
    if (auto Definition = definition(Index))
      if (auto Record =
              deserialize<cv::UnionRecord>(Types.getType(*Definition)))
        Size = Record->getSize();
    break;
  case cv::LF_ENUM:
    if (auto Record = deserialize<cv::EnumRecord>(Type))
      Size = sizeOf(Record->getUnderlyingType());
    break;
  default:
    break;
  }
  Sizes[Index.getIndex()] = Size;
  return Size;
}

uint32_t Importer::alignOf(cv::TypeIndex Index) {
  if (Index.isNoneType())
    return 1;
  if (Index.isSimple())
    return Library.alignOf(*expr(Index));
  if (auto Found = Alignments.find(Index.getIndex()); Found != Alignments.end())
    return Found->second;
  uint32_t Alignment = 1;
  const Nested Inside(Depth);
  if (Inside.tooDeep())
    return Alignment;
  Alignments[Index.getIndex()] = Alignment;
  const cv::CVType Type = Types.getType(Index);
  switch (Type.kind()) {
  case cv::LF_POINTER:
    Alignment = static_cast<uint32_t>(std::max<uint64_t>(sizeOf(Index), 1));
    if (auto Record = deserialize<cv::PointerRecord>(Type))
      if (Record->isPointerToMember())
        if (const TypeExprRef Words = memberPointer(*Record))
          Alignment = Library.alignOf(*Words);
    break;
  case cv::LF_MODIFIER:
    if (auto Record = deserialize<cv::ModifierRecord>(Type))
      Alignment = alignOf(Record->getModifiedType());
    break;
  case cv::LF_ARRAY:
    if (auto Record = deserialize<cv::ArrayRecord>(Type))
      Alignment = alignOf(Record->getElementType());
    break;
  case cv::LF_BITFIELD:
    if (auto Record = deserialize<cv::BitFieldRecord>(Type))
      Alignment = alignOf(Record->getType());
    break;
  case cv::LF_ENUM:
    if (auto Record = deserialize<cv::EnumRecord>(Type))
      Alignment = alignOf(Record->getUnderlyingType());
    break;
  case cv::LF_STRUCTURE:
  case cv::LF_CLASS:
  case cv::LF_INTERFACE:
  case cv::LF_UNION:
    if (auto Definition = definition(Index))
      Alignment = layoutOf(*Definition).Alignment;
    break;
  default:
    break;
  }
  Alignments[Index.getIndex()] = Alignment;
  return Alignment;
}

const Importer::RecordLayout &Importer::layoutOf(cv::TypeIndex Definition) {
  if (auto Found = Layouts.find(Definition.getIndex()); Found != Layouts.end())
    return Found->second;
  const cv::CVType Type = Types.getType(Definition);
  cv::TypeIndex List;
  uint64_t Size = 0;
  if (Type.kind() == cv::LF_UNION) {
    if (auto Record = deserialize<cv::UnionRecord>(Type)) {
      List = Record->getFieldList();
      Size = Record->getSize();
    }
  } else if (auto Record = deserialize<cv::ClassRecord>(Type)) {
    List = Record->getFieldList();
    Size = Record->getSize();
  }
  // The largest power of two that divides a value.
  const auto divisor = [](uint64_t Value) {
    return static_cast<uint32_t>(std::min<uint64_t>(Value & (~Value + 1), 16));
  };
  const auto alignUp = [](uint64_t Value, uint64_t Alignment) {
    return (Value + Alignment - 1) / Alignment * Alignment;
  };
  RecordLayout Layout;
  uint32_t Natural = 1;
  uint64_t End = 0;
  const std::vector<FieldCollector::Data> Fields = fields(List, Size).Fields;
  for (size_t I = 0; I < Fields.size(); ++I) {
    const FieldCollector::Data &Field = Fields[I];
    const uint32_t Alignment = alignOf(Field.Type);
    Natural = std::max(Natural, Alignment);
    End = std::max(End, Field.Offset + extentOf(Fields, I, Size));
    // A member, or a bitfield's storage unit, below its alignment.
    if (Alignment > 1 && Field.Offset % Alignment) {
      const uint32_t Allowed = divisor(Field.Offset);
      if (!Layout.Pack || Allowed < Layout.Pack)
        Layout.Pack = Allowed;
    }
  }
  // A size the record's alignment does not divide was packed too.
  uint32_t Aligned = Layout.Pack ? std::min(Natural, Layout.Pack) : Natural;
  if (Size && Size % Aligned) {
    const uint32_t Allowed = divisor(Size);
    if (!Layout.Pack || Allowed < Layout.Pack)
      Layout.Pack = Allowed;
    Aligned = std::min(Natural, Layout.Pack);
  }
  // A size past the members' alignment was declared aligned further.
  if (Size > alignUp(End, Aligned))
    for (uint64_t Candidate = uint64_t(Aligned) * 2;
         Candidate <= ::neverd::limits::types::kMaxInferredRecordAlignment;
         Candidate *= 2)
      if (alignUp(End, Candidate) == Size) {
        Layout.Declared = static_cast<uint32_t>(Candidate);
        break;
      }
  Layout.Alignment = Layout.Declared ? Layout.Declared : Aligned;
  return Layouts[Definition.getIndex()] = Layout;
}

TypeExprRef Importer::expr(cv::TypeIndex Index, bool Held) {
  if (Index.isSimple() || Index.isNoneType())
    return exprUncached(Index, Held);
  auto &Known = Held ? HeldExprs : Exprs;
  if (auto Found = Known.find(Index.getIndex()); Found != Known.end())
    return Found->second ? Found->second : makeBuiltin(Builtin::Void);
  const Nested Inside(Depth);
  if (Inside.tooDeep())
    return makeBuiltin(Builtin::Void);
  Known[Index.getIndex()] = nullptr;
  TypeExprRef Result = exprUncached(Index, Held);
  Known[Index.getIndex()] = Result;
  return Result;
}

TypeExprRef Importer::exprUncached(cv::TypeIndex Index, bool Held) {
  if (Index.isNoneType())
    return makeBuiltin(Builtin::Void);
  if (Index.isSimple()) {
    auto Kind = builtinOf(Index.getSimpleKind());
    TypeExprRef Base = makeBuiltin(Kind ? *Kind : Builtin::UChar);
    if (unsigned Bytes = simplePointerBytes(Index.getSimpleMode()))
      return makePointer(std::move(Base), Bytes);
    return Base;
  }
  const cv::CVType Type = Types.getType(Index);
  switch (Type.kind()) {
  case cv::LF_POINTER: {
    auto Record = deserialize<cv::PointerRecord>(Type);
    if (!Record)
      break;
    const cv::PointerMode Mode = Record->getMode();
    if (Record->isPointerToMember())
      if (TypeExprRef Words = memberPointer(*Record))
        return qualified(std::move(Words), Record->isConst(),
                         Record->isVolatile());
    TypeExprRef Pointer =
        makePointer(expr(Record->getReferentType()), Record->getSize(),
                    Mode == cv::PointerMode::LValueReference ||
                        Mode == cv::PointerMode::RValueReference);
    return qualified(std::move(Pointer), Record->isConst(),
                     Record->isVolatile());
  }
  case cv::LF_MODIFIER: {
    auto Record = deserialize<cv::ModifierRecord>(Type);
    if (!Record)
      break;
    const auto Options = static_cast<uint16_t>(Record->getModifiers());
    return qualified(
        expr(Record->getModifiedType(), Held),
        Options & static_cast<uint16_t>(cv::ModifierOptions::Const),
        Options & static_cast<uint16_t>(cv::ModifierOptions::Volatile));
  }
  case cv::LF_ARRAY: {
    auto Record = deserialize<cv::ArrayRecord>(Type);
    if (!Record)
      break;
    const uint64_t Element = sizeOf(Record->getElementType());
    std::optional<uint64_t> Count;
    if (Element)
      Count = Record->getSize() / Element;
    else if (Record->getSize())
      return makeArray(makeBuiltin(Builtin::UChar), Record->getSize());
    return makeArray(expr(Record->getElementType(), Held), Count);
  }
  case cv::LF_BITFIELD: {
    auto Record = deserialize<cv::BitFieldRecord>(Type);
    if (!Record)
      break;
    return expr(Record->getType());
  }
  case cv::LF_STRUCTURE:
  case cv::LF_CLASS:
  case cv::LF_INTERFACE:
  case cv::LF_UNION: {
    const bool Union = Type.kind() == cv::LF_UNION;
    llvm::StringRef Name;
    if (Union) {
      if (auto Record = deserialize<cv::UnionRecord>(Type))
        Name = Record->getName();
    } else if (auto Record = deserialize<cv::ClassRecord>(Type)) {
      Name = Record->getName();
    }
    const bool Unnamed = isUnnamedPDBRecord(Name);
    if (Unnamed || Held)
      if (const auto Definition = definition(Index);
          Definition && (Unnamed || !ownsName(Name, *Definition)) &&
          Placing.insert(Definition->getIndex()).second) {
        TypeExprRef Placed = makeRecord(record(*Definition));
        Placing.erase(Definition->getIndex());
        return Placed;
      }
    // What has no name inside itself has only its size.
    if (Unnamed)
      break;
    return makeNamed(Name.str(), Union ? TypeKind::Union : TypeKind::Struct);
  }
  case cv::LF_ENUM: {
    auto Record = deserialize<cv::EnumRecord>(Type);
    if (!Record)
      break;
    if (isUnnamedPDBRecord(Record->getName()))
      if (auto Definition = definition(Index))
        return makeEnum(enumeration(*Definition));
    return makeNamed(Record->getName().str(), TypeKind::Enum);
  }
  case cv::LF_PROCEDURE: {
    auto Record = deserialize<cv::ProcedureRecord>(Type);
    if (!Record)
      break;
    if (auto Function =
            function(Record->getReturnType(), Record->getCallConv(),
                     Record->getArgumentList(), Record->getParameterCount()))
      return makeFunction(std::move(Function));
    break;
  }
  case cv::LF_MFUNCTION: {
    auto Record = deserialize<cv::MemberFunctionRecord>(Type);
    if (!Record)
      break;
    if (auto Function =
            function(Record->getReturnType(), Record->getCallConv(),
                     Record->getArgumentList(), Record->getParameterCount()))
      return makeFunction(std::move(Function));
    break;
  }
  default:
    break;
  }
  // A record kind local types do not model reads as bytes of its size.
  const uint64_t Size = sizeOf(Index);
  return Size ? makeArray(makeBuiltin(Builtin::UChar), Size)
              : makeBuiltin(Builtin::Void);
}

FieldCollector Importer::fields(cv::TypeIndex List, uint64_t Size) {
  FieldCollector Collector;
  std::optional<cv::TypeIndex> Next = List;
  // A long field list continues in another, which a well-formed stream never
  // loops back from; the bound guards a malformed one.
  for (unsigned Lists = 0;
       Next && !Next->isNoneType() &&
       Lists < ::neverd::limits::types::kPDBTypeImportImporterFieldsListsLimit;
       ++Lists) {
    const cv::CVType Type = Types.getType(*Next);
    Collector.Continuation.reset();
    if (Type.kind() != cv::LF_FIELDLIST)
      break;
    auto Record = deserialize<cv::FieldListRecord>(Type);
    if (!Record)
      break;
    if (auto Err = cv::visitMemberRecordStream(Record->Data, Collector)) {
      llvm::consumeError(std::move(Err));
      break;
    }
    Next = Collector.Continuation;
  }
  // The compiler lays the bases that have virtual functions out before the
  // others, and the class's own pointer to its functions before both.
  std::vector<FieldCollector::Data> &Fields = Collector.Fields;
  const auto Members =
      llvm::find_if_not(Fields, [](const auto &Field) { return Field.Base; });
  const auto Bases = std::stable_partition(
      Fields.begin(), Members, [&](const FieldCollector::Data &Field) {
        return !holdsNothing(Field.Type);
      });
  std::stable_sort(Fields.begin(), Bases, [](const auto &A, const auto &B) {
    return A.Offset < B.Offset;
  });
  Fields.erase(Bases, Members);
  // A name defined more than once takes its largest definition, which a
  // member that holds another of them has no room for.
  for (FieldCollector::Data &Field : Fields)
    if (Field.Offset < Size && !Field.Type.isSimple() &&
        !Field.Type.isNoneType() && sizeOf(Field.Type) > Size - Field.Offset)
      if (const auto Smaller =
              smallerDefinition(Field.Type, Size - Field.Offset))
        Field.Type = *Smaller;
  return Collector;
}

bool Importer::holdsNothing(cv::TypeIndex Index) {
  if (Index.isSimple() || Index.isNoneType() || sizeOf(Index) != 1)
    return false;
  const auto Definition = definition(Index);
  if (!Definition)
    return false;
  const cv::CVType Type = Types.getType(*Definition);
  if (!isClassKind(Type.kind()))
    return false;
  if (const auto [Known, New] =
          Empty.try_emplace(Definition->getIndex(), false);
      !New)
    return Known->second;
  const auto Record = deserialize<cv::ClassRecord>(Type);
  return Empty[Definition->getIndex()] =
             Record &&
             fields(Record->getFieldList(), Record->getSize()).Fields.empty();
}

uint64_t Importer::extentOf(llvm::ArrayRef<FieldCollector::Data> Fields,
                            size_t I, uint64_t Size) {
  const FieldCollector::Data &Field = Fields[I];
  const uint64_t Bytes = sizeOf(Field.Type);
  if (Field.Type.isSimple() || Field.Type.isNoneType())
    return Bytes;
  const cv::TypeLeafKind Kind = Types.getType(Field.Type).kind();
  if (!isClassKind(Kind) && Kind != cv::LF_UNION)
    return Bytes;
  if (Bytes)
    return Field.Offset < Size ? std::min(Bytes, Size - Field.Offset) : Bytes;
  uint64_t End = Size;
  for (const FieldCollector::Data &Other : Fields)
    if (Other.Offset > Field.Offset)
      End = std::min(End, Other.Offset);
  return End > Field.Offset ? End - Field.Offset : 0;
}

TypeExprRef Importer::memberPointer(const cv::PointerRecord &Pointer) {
  using Model = cv::PointerToMemberRepresentation;
  const bool Function =
      Pointer.getMode() == cv::PointerMode::PointerToMemberFunction;
  const unsigned Word = pointerBytes(Library.dataModel());
  if (Function && Pointer.getSize() == Word)
    return nullptr;
  const cv::MemberPointerInfo Info = Pointer.getMemberInfo();
  auto Identity = std::make_shared<MemberPointerDef>();
  Identity->Owner = expr(Info.getContainingType());
  Identity->Target = expr(Pointer.getReferentType());
  Identity->Function = Function;
  auto Storage = std::make_shared<RecordDef>();
  Storage->Size = Pointer.getSize();
  uint64_t At = 0;
  const auto word = [&](llvm::StringRef Name, TypeExprRef Type,
                        unsigned Bytes) {
    if (At + Bytes <= Storage->Size)
      Storage->Members.push_back({Name.str(), std::move(Type), At * 8});
    At += Bytes;
  };
  const auto offset = [&](llvm::StringRef Name) {
    word(Name, makeBuiltin(Builtin::Int), Library.builtinBytes(Builtin::Int));
  };
  if (Function) {
    word("function", makePointer(Identity->Target, Word), Word);
    offset("adjustment");
  } else {
    offset("offset");
  }
  const Model Inheritance = Info.getRepresentation();
  const bool General = Inheritance == Model::GeneralData ||
                       Inheritance == Model::GeneralFunction;
  if (General)
    offset("vbptr_offset");
  if (General || Inheritance == Model::VirtualInheritanceData ||
      Inheritance == Model::VirtualInheritanceFunction)
    offset("vbtable_index");
  Storage->MemberPointer = std::move(Identity);
  return makeRecord(std::move(Storage));
}

std::shared_ptr<const RecordDef> Importer::record(cv::TypeIndex Definition) {
  const cv::CVType Type = Types.getType(Definition);
  auto Result = std::make_shared<RecordDef>();
  cv::TypeIndex List;
  if (Type.kind() == cv::LF_UNION) {
    auto Record = deserialize<cv::UnionRecord>(Type);
    if (!Record)
      return Result;
    Result->Union = true;
    Result->Size = Record->getSize();
    List = Record->getFieldList();
  } else {
    auto Record = deserialize<cv::ClassRecord>(Type);
    if (!Record)
      return Result;
    Result->Size = Record->getSize();
    List = Record->getFieldList();
  }
  const RecordLayout &Layout = layoutOf(Definition);
  Result->Pack = Layout.Pack;
  Result->Alignment = Layout.Declared;
  FieldCollector Collector = fields(List, Result->Size);
  std::vector<FlatMember> Flat;
  Flat.reserve(Collector.Fields.size());
  for (size_t I = 0; I < Collector.Fields.size(); ++I) {
    const FieldCollector::Data &Field = Collector.Fields[I];
    FlatMember Member;
    Member.Name = Field.Name;
    Member.BitOffset = Field.Offset * 8;
    Member.StorageBitOffset = Member.BitOffset;
    if (!Field.Type.isSimple() &&
        Types.getType(Field.Type).kind() == cv::LF_BITFIELD) {
      if (auto Bits =
              deserialize<cv::BitFieldRecord>(Types.getType(Field.Type))) {
        Member.Type = expr(Bits->getType());
        Member.BitWidth = Bits->getBitSize();
        Member.BitOffset += Bits->getBitOffset();
        Member.StorageBits = sizeOf(Bits->getType()) * 8;
        Member.Alignment = alignOf(Bits->getType());
      }
    }
    if (!Member.BitWidth) {
      const uint64_t Bytes = extentOf(Collector.Fields, I, Result->Size);
      Member.Type = Bytes == sizeOf(Field.Type)
                        ? expr(Field.Type, /*Held=*/true)
                        : makeArray(makeBuiltin(Builtin::UChar), Bytes);
      Member.StorageBits = Bytes * 8;
      Member.Alignment = alignOf(Field.Type);
    }
    if (Result->Pack)
      Member.Alignment = std::min(Member.Alignment, Result->Pack);
    Flat.push_back(std::move(Member));
  }
  Result->Members = nestFlatMembers(Flat, Result->Union, Result->Pack);
  // The nesting must lay the members out exactly as MSVC listed them.
  const std::vector<FlatMember> Back = flattenMembers(*Result);
  bool Holds = Back.size() == Flat.size();
  for (size_t I = 0; Holds && I < Back.size(); ++I)
    Holds = Back[I].Name == Flat[I].Name &&
            Back[I].BitOffset == Flat[I].BitOffset &&
            Back[I].BitWidth == Flat[I].BitWidth;
  if (!Holds)
    ++Mismatches;
  return Result;
}

std::shared_ptr<const EnumDef> Importer::enumeration(cv::TypeIndex Definition) {
  auto Result = std::make_shared<EnumDef>();
  auto Record = deserialize<cv::EnumRecord>(Types.getType(Definition));
  if (!Record)
    return Result;
  const cv::TypeIndex Underlying = Record->getUnderlyingType();
  if (Underlying.isSimple())
    if (auto Kind = builtinOf(Underlying.getSimpleKind()))
      Result->Underlying = *Kind;
  Result->Values = fields(Record->getFieldList()).Enumerators;
  // CodeView may spell -1 as 0xFFFFFFFF; a value takes the underlying
  // type's width and, when that type is signed, its sign.
  const unsigned Bits = Library.builtinBytes(Result->Underlying) * 8;
  if (Bits && Bits < 64)
    for (Enumerator &Value : Result->Values) {
      const uint64_t Mask = (uint64_t(1) << Bits) - 1;
      uint64_t Truncated = Value.Value & Mask;
      if (builtinInfo(Result->Underlying).Signed &&
          (Truncated >> (Bits - 1)) & 1)
        Truncated |= ~Mask;
      Value.Value = Truncated;
    }
  return Result;
}

std::shared_ptr<const FunctionDef>
Importer::function(cv::TypeIndex Return, cv::CallingConvention Convention,
                   cv::TypeIndex Arguments, unsigned ParameterCount) {
  const auto SourceConvention =
      codeViewCallingConvention(Convention, pointerBytes(Library.dataModel()));
  if (!SourceConvention) {
    ++UnsupportedFunctionTypes;
    return nullptr;
  }
  auto Result = std::make_shared<FunctionDef>();
  Result->Convention = *SourceConvention;
  Result->Return = expr(Return);
  if (Arguments.isNoneType() && ParameterCount == 0)
    return Result;
  if (Arguments.isSimple())
    return nullptr;
  auto List = deserialize<cv::ArgListRecord>(Types.getType(Arguments));
  if (!List)
    return nullptr;
  const auto Parameters = codeViewFunctionParameters(
      ParameterCount, List->getIndices().size(),
      [&](size_t I) { return List->getIndices()[I].isNoneType(); });
  if (!Parameters)
    return nullptr;
  Result->Variadic = Parameters->Variadic;
  for (size_t I = 0; I < Parameters->FixedCount; ++I)
    Result->Params.push_back({std::string(), expr(List->getIndices()[I])});
  return Result;
}

PDBTypeImportStats Importer::run() {
  PDBTypeImportStats Stats;
  const uint32_t First = Tpi.TypeIndexBegin();
  const uint32_t Count = Tpi.getNumTypeRecords();
  // Where each union, structure and enumeration is defined.  A name the
  // stream defines more than once, as the kernel defines the architectural
  // part of _KPRCB apart from the whole, takes its largest definition.
  llvm::DenseMap<uint32_t, uint64_t> DefinedSizes;
  const auto choose = [&](llvm::StringMap<cv::TypeIndex> &Map,
                          llvm::StringRef Key, cv::TypeIndex Index,
                          uint64_t Size, bool Identifies) {
    auto [It, Inserted] = Map.try_emplace(Key, Index);
    if (Inserted)
      return;
    if (Identifies) {
      auto &Definitions = Variants[Key];
      if (Definitions.empty())
        Definitions.push_back(It->second);
      Definitions.push_back(Index);
    }
    if (Size > DefinedSizes.lookup(It->second.getIndex()))
      It->second = Index;
  };
  for (uint32_t I = 0; I < Count; ++I) {
    const cv::TypeIndex Index(First + I);
    const cv::CVType Type = Types.getType(Index);
    llvm::StringRef Name, Unique;
    bool Forward = true;
    uint64_t Size = 0;
    if (isClassKind(Type.kind())) {
      if (auto Record = deserialize<cv::ClassRecord>(Type)) {
        Forward = Record->isForwardRef();
        Name = Record->getName();
        Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
        Size = Record->getSize();
      }
    } else if (Type.kind() == cv::LF_UNION) {
      if (auto Record = deserialize<cv::UnionRecord>(Type)) {
        Forward = Record->isForwardRef();
        Name = Record->getName();
        Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
        Size = Record->getSize();
      }
    } else if (Type.kind() == cv::LF_ENUM) {
      if (auto Record = deserialize<cv::EnumRecord>(Type)) {
        Forward = Record->isForwardRef();
        Name = Record->getName();
        Unique = Record->hasUniqueName() ? Record->getUniqueName() : "";
      }
    }
    if (Forward)
      continue;
    DefinedSizes[Index.getIndex()] = Size;
    if (!Unique.empty())
      choose(ByUniqueName, Unique, Index, Size, /*Identifies=*/true);
    choose(ByName, Name, Index, Size, /*Identifies=*/Unique.empty());
  }

  // Every named type, in the order of its first record, defined once.
  for (uint32_t I = 0; I < Count; ++I) {
    const cv::TypeIndex Index(First + I);
    const cv::CVType Type = Types.getType(Index);
    const bool Class = isClassKind(Type.kind());
    if (!Class && Type.kind() != cv::LF_UNION && Type.kind() != cv::LF_ENUM)
      continue;
    llvm::StringRef Name;
    if (Class) {
      if (auto Record = deserialize<cv::ClassRecord>(Type))
        Name = Record->getName();
    } else if (Type.kind() == cv::LF_UNION) {
      if (auto Record = deserialize<cv::UnionRecord>(Type))
        Name = Record->getName();
    } else if (auto Record = deserialize<cv::EnumRecord>(Type)) {
      Name = Record->getName();
    }
    if (isUnnamedPDBRecord(Name) || Library.find(Name))
      continue;
    LocalType Local;
    Local.Name = Name.str();
    Local.Origin = TypeOrigin::PDB;
    // The definition the name takes, wherever its first record is.
    std::optional<cv::TypeIndex> Definition = definition(Index);
    if (auto Chosen = ByName.find(Name); Chosen != ByName.end())
      Definition = Chosen->second;
    if (Type.kind() == cv::LF_ENUM) {
      Local.Kind = TypeKind::Enum;
      if (!Definition) {
        ++Stats.DeclaredOnly;
        Local.Enum = std::make_shared<EnumDef>();
      } else {
        Local.Enum = enumeration(*Definition);
        ++Stats.Enums;
      }
      Library.define(std::move(Local));
      continue;
    }
    Local.Kind = Class ? TypeKind::Struct : TypeKind::Union;
    if (!Definition) {
      auto Declared = std::make_shared<RecordDef>();
      Declared->Union = !Class;
      Declared->Defined = false;
      Local.Record = std::move(Declared);
      ++Stats.DeclaredOnly;
    } else {
      const unsigned Before = Mismatches;
      Local.Record = record(*Definition);
      if (Mismatches != Before)
        Stats.NestingMismatches.push_back(Local.Name);
      ++(Class ? Stats.Structs : Stats.Unions);
    }
    Library.define(std::move(Local));
  }
  Stats.UnsupportedFunctionTypes = UnsupportedFunctionTypes;
  return Stats;
}

} // namespace

llvm::Expected<PDBTypeImportStats> importPDBTypes(llvm::pdb::PDBFile &File,
                                                  TypeLibrary &Into) {
  if (!File.hasPDBTpiStream())
    return PDBTypeImportStats();
  auto Tpi = File.getPDBTpiStream();
  if (!Tpi)
    return Tpi.takeError();
  PDBTypeImportStats Stats = Importer(*Tpi, Into).run();
  // Layout needs every type's size, so it waits for the whole stream.
  for (const LocalType *Type : Into.types())
    if (Type->Record && Type->Record->Defined &&
        !layoutProblem(Into, *Type->Record).empty() &&
        !llvm::is_contained(Stats.NestingMismatches, Type->Name))
      Stats.NestingMismatches.push_back(Type->Name);
  return Stats;
}

llvm::Expected<std::unique_ptr<TypeLibrary>>
importPDBTypes(llvm::pdb::PDBFile &File, PDBTypeImportStats *Stats) {
  DataModel Model = DataModel::LLP64;
  if (File.hasPDBDbiStream()) {
    auto Dbi = File.getPDBDbiStream();
    if (!Dbi)
      return Dbi.takeError();
    Model = dataModelOf(Dbi->getMachineType());
  }
  auto Library = std::make_unique<TypeLibrary>(Model);
  auto Read = importPDBTypes(File, *Library);
  if (!Read)
    return Read.takeError();
  if (Stats)
    *Stats = *Read;
  return std::move(Library);
}

llvm::Expected<std::unique_ptr<TypeLibrary>>
importPDBTypes(llvm::StringRef Path, PDBTypeImportStats *Stats) {
  std::unique_ptr<llvm::pdb::IPDBSession> Session;
  if (auto Err = llvm::pdb::loadDataForPDB(llvm::pdb::PDB_ReaderType::Native,
                                           Path, Session))
    return std::move(Err);
  return importPDBTypes(
      static_cast<llvm::pdb::NativeSession &>(*Session).getPDBFile(), Stats);
}

} // namespace neverd::types
