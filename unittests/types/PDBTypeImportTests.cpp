//===- PDBTypeImportTests.cpp - Local types from PDB type records ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "TypeShape.h"

#include "neverd/types/CodeViewCallingConvention.h"
#include "neverd/types/PDBTypeImport.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/DebugInfo/CodeView/AppendingTypeTableBuilder.h"
#include "llvm/DebugInfo/CodeView/ContinuationRecordBuilder.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/MSF/MSFBuilder.h"
#include "llvm/DebugInfo/PDB/Native/DbiStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/InfoStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/PDBFileBuilder.h"
#include "llvm/DebugInfo/PDB/Native/TpiHashing.h"
#include "llvm/DebugInfo/PDB/Native/TpiStreamBuilder.h"
#include "llvm/Support/FileSystem.h"

#include <cstdlib>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace neverd::types;
using neverd::types::test::shapeOf;

namespace {

std::unique_ptr<TypeLibrary> load(llvm::StringRef Path,
                                  PDBTypeImportStats &Stats) {
  auto Library = importPDBTypes(Path, &Stats);
  if (!Library) {
    ADD_FAILURE() << llvm::toString(Library.takeError());
    return nullptr;
  }
  return std::move(*Library);
}

const RecordDef &recordOf(const TypeLibrary &Library, llvm::StringRef Name) {
  const LocalType *Type = Library.find(Name);
  EXPECT_NE(Type, nullptr) << Name.str();
  static const RecordDef Empty;
  return Type && Type->Record ? *Type->Record : Empty;
}

/// The member \p Name of \p Record, searched through anonymous records,
/// with its offset from \p Record in bits.
const Member *memberNamed(const RecordDef &Record, llvm::StringRef Name,
                          uint64_t &Bits, uint64_t Base = 0) {
  for (const Member &Field : Record.Members) {
    if (Field.Name == Name) {
      Bits = Base + Field.BitOffset;
      return &Field;
    }
    if (Field.isAnonymous())
      if (const Member *Found = memberNamed(*Field.Type->Record, Name, Bits,
                                            Base + Field.BitOffset))
        return Found;
  }
  return nullptr;
}

class PDBTypeImportFixture : public ::testing::Test {
protected:
  void SetUp() override {
    Library = load(NEVERD_TYPES_FIXTURES "/local_types.pdb", Stats);
    ASSERT_NE(Library, nullptr);
  }

  PDBTypeImportStats Stats;
  std::unique_ptr<TypeLibrary> Library;
};

namespace cv = llvm::codeview;

/// The type records of a PDB, written here one by one.
class TypeStream {
public:
  /// What a class lists: a base, the pointer to its functions, or data.
  struct Field {
    enum { Base, Functions, Data } Kind;
    std::string Name;
    cv::TypeIndex Type;
    uint64_t Offset = 0;
  };
  static Field base(cv::TypeIndex Type, uint64_t Offset) {
    return {Field::Base, "", Type, Offset};
  }
  static Field functions() {
    return {Field::Functions, "", cv::TypeIndex::VoidPointer64()};
  }
  static Field data(const char *Name, cv::TypeIndex Type, uint64_t Offset) {
    return {Field::Data, Name, Type, Offset};
  }

  TypeStream() : Types(Storage) {}

  cv::TypeIndex record(llvm::StringRef Name, uint64_t Bytes,
                       const std::vector<Field> &Fields,
                       cv::ClassOptions Options = cv::ClassOptions::None) {
    cv::ContinuationRecordBuilder List;
    List.begin(cv::ContinuationRecordKind::FieldList);
    for (const Field &Each : Fields) {
      if (Each.Kind == Field::Base) {
        cv::BaseClassRecord Base(cv::MemberAccess::Public, Each.Type,
                                 Each.Offset);
        List.writeMemberType(Base);
      } else if (Each.Kind == Field::Functions) {
        cv::VFPtrRecord Functions(Each.Type);
        List.writeMemberType(Functions);
      } else {
        cv::DataMemberRecord Data(cv::MemberAccess::Public, Each.Type,
                                  Each.Offset, Each.Name);
        List.writeMemberType(Data);
      }
    }
    return record(Name, Bytes, Types.insertRecord(List), Options);
  }
  cv::TypeIndex forward(llvm::StringRef Name) {
    return record(Name, 0, cv::TypeIndex(), cv::ClassOptions::ForwardReference);
  }
  cv::TypeIndex constant(cv::TypeIndex Of) {
    cv::ModifierRecord Modifier(Of, cv::ModifierOptions::Const);
    return Types.writeLeafType(Modifier);
  }
  cv::TypeIndex constantOfItself() { return constant(Types.nextTypeIndex()); }
  cv::TypeIndex pointerToItself() {
    cv::PointerRecord Pointer(Types.nextTypeIndex(), cv::PointerKind::Near64,
                              cv::PointerMode::Pointer,
                              cv::PointerOptions::None, 8);
    return Types.writeLeafType(Pointer);
  }
  cv::TypeIndex toMember(cv::TypeIndex Class, cv::PointerMode Mode,
                         cv::PointerToMemberRepresentation Model,
                         uint8_t Bytes) {
    cv::TypeIndex Target = cv::TypeIndex::Int32();
    if (Mode == cv::PointerMode::PointerToMemberFunction) {
      cv::ArgListRecord None(cv::TypeRecordKind::ArgList, {});
      cv::MemberFunctionRecord Method(
          Target, Class, cv::TypeIndex(), cv::CallingConvention::NearC,
          cv::FunctionOptions::None, 0, Types.writeLeafType(None), 0);
      Target = Types.writeLeafType(Method);
    }
    cv::PointerRecord Pointer(Target, cv::PointerKind::Near64, Mode,
                              cv::PointerOptions::None, Bytes,
                              cv::MemberPointerInfo(Class, Model));
    return Types.writeLeafType(Pointer);
  }

  std::unique_ptr<TypeLibrary> read(llvm::pdb::PDB_Machine Machine,
                                    PDBTypeImportStats &Stats) {
    llvm::SmallString<128> Path;
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-types", "pdb", Path));
    llvm::Error Written = write(Machine, Path);
    std::unique_ptr<TypeLibrary> Library;
    if (Written)
      ADD_FAILURE() << llvm::toString(std::move(Written));
    else
      Library = load(Path, Stats);
    EXPECT_FALSE(llvm::sys::fs::remove(Path));
    return Library;
  }

private:
  cv::TypeIndex record(llvm::StringRef Name, uint64_t Bytes, cv::TypeIndex List,
                       cv::ClassOptions Options) {
    const std::string Unique = (".?AU" + Name + "@@").str();
    cv::ClassRecord Record(cv::TypeRecordKind::Struct, 0,
                           Options | cv::ClassOptions::HasUniqueName, List,
                           cv::TypeIndex(), cv::TypeIndex(), Bytes, Name,
                           Unique);
    return Types.writeLeafType(Record);
  }

  llvm::Error write(llvm::pdb::PDB_Machine Machine, llvm::StringRef Path) {
    llvm::BumpPtrAllocator Allocator;
    llvm::pdb::PDBFileBuilder Builder(Allocator);
    if (auto Error = Builder.initialize(4096))
      return Error;
    for (unsigned I = 0; I < llvm::pdb::kSpecialStreamCount; ++I)
      if (auto Stream = Builder.getMsfBuilder().addStream(0); !Stream)
        return Stream.takeError();
    cv::GUID Guid{};
    Builder.getInfoBuilder().setVersion(llvm::pdb::PdbImplVC70);
    Builder.getInfoBuilder().setGuid(Guid);
    Builder.getInfoBuilder().setAge(1);
    Builder.getDbiBuilder().setVersionHeader(llvm::pdb::PdbDbiV70);
    Builder.getDbiBuilder().setMachineType(Machine);
    Builder.getDbiBuilder().setAge(1);
    auto &Tpi = Builder.getTpiBuilder();
    Tpi.setVersionHeader(llvm::pdb::PdbTpiV80);
    for (const llvm::ArrayRef<uint8_t> Record : Types.records()) {
      auto Hash = llvm::pdb::hashTypeRecord(cv::CVType(Record));
      if (!Hash)
        return Hash.takeError();
      Tpi.addTypeRecord(Record, *Hash);
    }
    return Builder.commit(Path, &Guid);
  }

  llvm::BumpPtrAllocator Storage;
  cv::AppendingTypeTableBuilder Types;
};

const cv::TypeIndex Int32 = cv::TypeIndex::Int32();
const cv::TypeIndex Int64 = cv::TypeIndex::Int64();

} // namespace

TEST(PDBTypeImport, CodeViewCallbackConventionsFollowTheTargetWidth) {
  using CC = llvm::codeview::CallingConvention;
  EXPECT_EQ(codeViewCallingConvention(CC::NearStdCall, 4),
            CallingConvention::Stdcall);
  EXPECT_EQ(codeViewCallingConvention(CC::NearFast, 4),
            CallingConvention::Fastcall);
  EXPECT_EQ(codeViewCallingConvention(CC::ThisCall, 4),
            CallingConvention::Thiscall);
  for (auto Convention :
       {CC::NearC, CC::NearStdCall, CC::NearFast, CC::ThisCall})
    EXPECT_EQ(codeViewCallingConvention(Convention, 8),
              CallingConvention::Unspecified);
  for (unsigned Width : {4u, 8u}) {
    EXPECT_EQ(codeViewCallingConvention(CC::NearVector, Width),
              CallingConvention::Vectorcall);
    EXPECT_FALSE(codeViewCallingConvention(CC::NearPascal, Width));
  }
}

TEST_F(PDBTypeImportFixture, ReadsEveryNamedType) {
  EXPECT_EQ(Library->dataModel(), DataModel::LLP64);
  EXPECT_TRUE(Stats.NestingMismatches.empty());
  EXPECT_EQ(Stats.UnsupportedFunctionTypes, 0u);
  for (const char *Name :
       {"_LIST_ENTRY", "_LARGE_INTEGER", "_PUSH_LOCK", "_THREAD_LIKE",
        "_DEVICE", "_PACKED", "_USES_FORWARD", "_POOL_KIND", "_SIGNED_KIND"})
    EXPECT_NE(Library->find(Name), nullptr) << Name;
  // Records named only by their place are defined where they are used.
  for (const LocalType *Type : Library->types())
    EXPECT_EQ(Type->Name.find("<unnamed"), std::string::npos) << Type->Name;
  EXPECT_EQ(Library->find("_LARGE_INTEGER")->Kind, TypeKind::Union);
}

TEST_F(PDBTypeImportFixture, RebuildsAnonymousUnionsAndStructures) {
  EXPECT_EQ(shapeOf(recordOf(*Library, "_LARGE_INTEGER")),
            "union{struct@0{LowPart@0 HighPart@4} "
            "u@0:struct{LowPart@0 HighPart@4} QuadPart@0}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "_PUSH_LOCK")),
            "struct{union@0{struct@0{Locked@0b:1 Waiting@1b:1 Waking@2b:1 "
            "MultipleShared@3b:1 Shared@4b:60} Value@0 Ptr@0}}");
}

TEST_F(PDBTypeImportFixture, KeepsSiblingFlagUnionsApart) {
  EXPECT_EQ(shapeOf(recordOf(*Library, "_THREAD_LIKE")),
            "struct{Header@0 "
            "union@8{struct@0{AutoBoostActive@0b:1 ReadyTransition@1b:1 "
            "MiscSpare@2b:30} MiscFlags@0} "
            "union@12{struct@0{ThreadFlagsSpare@0b:2 AutoAlignment@2b:1 "
            "DisableBoost@3b:1 ThreadReserved@4b:28} ThreadFlags@0} Tail@16}");
  EXPECT_EQ(recordOf(*Library, "_THREAD_LIKE").Size, 24u);
}

TEST_F(PDBTypeImportFixture, KeepsOffsetsSizesAndMemberTypes) {
  const RecordDef &Device = recordOf(*Library, "_DEVICE");
  EXPECT_EQ(Device.Size, 88u);
  EXPECT_EQ(shapeOf(Device), "struct{Type@0 Size@2 Links@8 MajorFunction@24 "
                             "Next@56 Time@64 Lock@72 Pool@80}");
  uint64_t Bits = 0;
  const Member *Dispatch = memberNamed(Device, "MajorFunction", Bits);
  ASSERT_NE(Dispatch, nullptr);
  ASSERT_EQ(Dispatch->Type->Kind, TypeExprKind::Array);
  EXPECT_EQ(Dispatch->Type->Count, std::optional<uint64_t>(4));
  const TypeExpr &Pointer = *Dispatch->Type->Element;
  ASSERT_EQ(Pointer.Kind, TypeExprKind::Pointer);
  ASSERT_EQ(Pointer.Element->Kind, TypeExprKind::Function);
  const FunctionDef &Function = *Pointer.Element->Function;
  ASSERT_EQ(Function.Params.size(), 2u);
  EXPECT_EQ(Function.Params[0].Type->Kind, TypeExprKind::Pointer);
  EXPECT_EQ(Function.Params[0].Type->Element->Name, "_DEVICE");
  EXPECT_EQ(Function.Return->TheBuiltin, Builtin::Long);
  EXPECT_EQ(Function.Convention, CallingConvention::Unspecified);

  const Member *Pool = memberNamed(Device, "Pool", Bits);
  ASSERT_NE(Pool, nullptr);
  EXPECT_EQ(Pool->Type->Kind, TypeExprKind::Named);
  EXPECT_EQ(Pool->Type->NamedKind, TypeKind::Enum);
  EXPECT_EQ(Library->sizeOf(*Pool->Type), 4u);
}

TEST_F(PDBTypeImportFixture, ReadsEnumerations) {
  const LocalType *Pool = Library->find("_POOL_KIND");
  ASSERT_NE(Pool, nullptr);
  ASSERT_EQ(Pool->Enum->Values.size(), 3u);
  EXPECT_EQ(Pool->Enum->Values[2].Name, "MustSucceed");
  EXPECT_EQ(static_cast<uint32_t>(Pool->Enum->Values[2].Value), 0x80000000u);
  const LocalType *Signed = Library->find("_SIGNED_KIND");
  ASSERT_NE(Signed, nullptr);
  EXPECT_EQ(static_cast<int64_t>(Signed->Enum->Values[0].Value), -1);
  EXPECT_EQ(Signed->Enum->Values[2].Value, 1u);
}

TEST_F(PDBTypeImportFixture, InfersPackingAndKeepsDeclarations) {
  const RecordDef &Packed = recordOf(*Library, "_PACKED");
  EXPECT_EQ(Packed.Size, 7u);
  EXPECT_EQ(Packed.Pack, 1u);
  EXPECT_EQ(recordOf(*Library, "_DEVICE").Pack, 0u);
  const LocalType *Forward = Library->find("_FORWARD_ONLY");
  ASSERT_NE(Forward, nullptr);
  EXPECT_FALSE(Forward->Record->Defined);
  EXPECT_EQ(Stats.DeclaredOnly, 1u);
}

// A class lists its bases as the source declares them, before its pointer to
// its functions.  Those with functions lie first, and one of no data nowhere.
TEST(PDBTypeImport, BasesLieWhereTheCompilerPutsThem) {
  using T = TypeStream;
  TypeStream Types;
  const auto Empty = Types.record("Empty", 1, {});
  const auto Plain = Types.record("Plain", 4, {T::data("A", Int32, 0)});
  const auto Virtual =
      Types.record("Virtual", 16, {T::functions(), T::data("B", Int32, 8)});
  Types.record("Mixed", 24,
               {T::base(Plain, 16), T::base(Empty, 0), T::base(Virtual, 0),
                T::data("C", Int32, 20)});
  Types.record("Late", 16,
               {T::base(Plain, 8), T::functions(), T::data("D", Int32, 12)});
  Types.record("Tagged", 8,
               {T::base(Empty, 0), T::base(Plain, 0), T::data("E", Int32, 4)});
  // One that holds an empty class as a member holds a byte.
  const auto Wrapper = Types.record("Wrapper", 1, {T::data("F", Empty, 0)});
  Types.record("Wrapped", 8, {T::base(Wrapper, 0), T::data("G", Int32, 4)});
  PDBTypeImportStats Stats;
  const auto Library = Types.read(llvm::pdb::PDB_Machine::Amd64, Stats);
  ASSERT_NE(Library, nullptr);
  EXPECT_EQ(shapeOf(recordOf(*Library, "Mixed")),
            "struct{baseclass_0@0 baseclass_16@16 C@20}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Late")),
            "struct{__vftable@0 baseclass_8@8 D@12}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Tagged")), "struct{baseclass_0@0 E@4}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Wrapped")),
            "struct{baseclass_0@0 G@4}");
  EXPECT_TRUE(Stats.NestingMismatches.empty());
}

TEST(PDBTypeImport, PublishesOwnedNamesInFirstRecordOrder) {
  const std::string First = "LongRecordNameBeforeItsDefinition";
  PDBTypeImportStats Stats;
  const auto Library = [&] {
    TypeStream Types;
    Types.forward(First);
    Types.constant(Int64);
    Types.record("Second", 4, {TypeStream::data("X", Int32, 0)});
    Types.record(First, 4, {TypeStream::data("Small", Int32, 0)});
    Types.forward("Third");
    Types.record(First, 8, {TypeStream::data("Large", Int64, 0)});
    Types.record(First, 8, {TypeStream::data("Other", Int64, 0)});
    return Types.read(llvm::pdb::PDB_Machine::Amd64, Stats);
  }();

  ASSERT_NE(Library, nullptr);
  const auto All = Library->types();
  ASSERT_EQ(All.size(), 3u);
  EXPECT_EQ(All[0]->Name, First);
  EXPECT_EQ(All[1]->Name, "Second");
  EXPECT_EQ(All[2]->Name, "Third");
  EXPECT_EQ(Library->find(First), All[0]);
  EXPECT_EQ(shapeOf(recordOf(*Library, First)), "struct{Large@0}");
  EXPECT_FALSE(recordOf(*Library, "Third").Defined);
  EXPECT_EQ(Stats.Structs, 2u);
  EXPECT_EQ(Stats.DeclaredOnly, 1u);
}

// Two functions may each have a class of one name.  The name stands for the
// largest; a record that holds another writes it out.
TEST(PDBTypeImport, AMemberKeepsItsOwnDefinitionOfASharedName) {
  using T = TypeStream;
  TypeStream Types;
  const auto Forward = Types.forward("Local");
  const auto Small = Types.record(
      "Local", 8, {T::data("A", Int32, 0), T::data("B", Int32, 4)});
  Types.record("Local", 16, {T::data("C", Int64, 0), T::data("D", Int64, 8)});
  // The definition is stated here, and there follows from the room.
  Types.record("States", 24,
               {T::data("Tag", Int32, 0), T::data("Held", Small, 4),
                T::data("Last", Int64, 16)});
  Types.record("Fits", 12,
               {T::data("Tag", Int32, 0), T::data("Held", Forward, 4)});
  Types.record("Large", 24,
               {T::data("Tag", Int64, 0), T::data("Held", Forward, 8)});
  // A type the stream only declares has the bytes up to what follows.
  Types.record("Unknown", 24,
               {T::data("Tag", Int64, 0),
                T::data("Held", Types.forward("Nowhere"), 8),
                T::data("Last", Int32, 20)});
  PDBTypeImportStats Stats;
  const auto Library = Types.read(llvm::pdb::PDB_Machine::Amd64, Stats);
  ASSERT_NE(Library, nullptr);
  EXPECT_EQ(shapeOf(recordOf(*Library, "Local")), "struct{C@0 D@8}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "States")),
            "struct{Tag@0 Held@4:struct{A@0 B@4} Last@16}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Fits")),
            "struct{Tag@0 Held@4:struct{A@0 B@4}}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Large")), "struct{Tag@0 Held@8}");
  EXPECT_EQ(shapeOf(recordOf(*Library, "Unknown")),
            "struct{Tag@0 Held@8 Last@20}");
  EXPECT_TRUE(Stats.NestingMismatches.empty());
}

// A damaged stream can make a type part of itself, or nest types without end.
TEST(PDBTypeImport, ATypeInsideItselfEnds) {
  using T = TypeStream;
  TypeStream Types;
  const auto Loop = Types.forward("Loop");
  Types.record("Loop", 8, {T::data("Self", Loop, 0)});
  Types.record("Loop", 16,
               {T::data("Self", Loop, 0), T::data("Other", Loop, 8)});
  const auto Circle = Types.forward("Circle");
  Types.record("Circle", 1, {T::base(Circle, 0)});
  const auto One = Types.forward("One"), Two = Types.forward("Two");
  Types.record("One", 1, {T::base(Two, 0)});
  Types.record("Two", 1, {T::base(One, 0)});
  const auto Unnamed = Types.forward("<unnamed-tag>");
  Types.record("<unnamed-tag>", 16,
               {T::data("Self", Unnamed, 0), T::data("Other", Unnamed, 8)});
  std::vector<TypeStream::Field> Fields = {
      T::data("Unnamed", Unnamed, 0),
      T::data("Constant", Types.constantOfItself(), 16),
      T::data("Pointer", Types.pointerToItself(), 24)};
  cv::TypeIndex Deep = Int32;
  for (unsigned I = 0; I < 0x10000; ++I)
    Deep = Types.constant(Deep);
  Fields.push_back(T::data("Deep", Deep, 32));
  Types.record("Holder", 40, Fields);
  PDBTypeImportStats Stats;
  const auto Library = Types.read(llvm::pdb::PDB_Machine::Amd64, Stats);
  ASSERT_NE(Library, nullptr);
  for (const char *Name : {"Loop", "Circle", "One", "Two", "Holder"})
    EXPECT_NE(Library->find(Name), nullptr) << Name;
}

// The bases of a long tuple nest once for each of its parts.
TEST(PDBTypeImport, DeepBasesKeepTheirAlignment) {
  using T = TypeStream;
  TypeStream Types;
  constexpr unsigned Parts = 100;
  cv::TypeIndex Rest = Types.record("Tuple0", 8, {T::data("Held", Int64, 0)});
  for (unsigned I = 1; I < Parts; ++I)
    Rest = Types.record("Tuple" + std::to_string(I), 8 * (I + 1),
                        {T::base(Rest, 0), T::data("Held", Int32, 8 * I)});
  PDBTypeImportStats Stats;
  const auto Library = Types.read(llvm::pdb::PDB_Machine::Amd64, Stats);
  ASSERT_NE(Library, nullptr);
  const LocalType *Whole = Library->find("Tuple" + std::to_string(Parts - 1));
  ASSERT_NE(Whole, nullptr);
  EXPECT_EQ(Library->alignOf(*makeNamed(Whole->Name, TypeKind::Struct)), 8u);
  EXPECT_TRUE(Stats.NestingMismatches.empty());
}

// Microsoft's pointer to a member holds what the inheritance of its class
// needs to find it.
TEST(PDBTypeImport, PointersToMembersHoldTheirWords) {
  using T = TypeStream;
  using Model = cv::PointerToMemberRepresentation;
  constexpr auto Function = cv::PointerMode::PointerToMemberFunction;
  constexpr auto Data = cv::PointerMode::PointerToDataMember;
  struct Case {
    cv::PointerMode Mode;
    Model Inheritance;
    unsigned Bytes32, Bytes64;
    std::string Shape32, Shape64;
  };
  const Case Cases[] = {
      {Function, Model::SingleInheritanceFunction, 4, 8, "", ""},
      {Function, Model::MultipleInheritanceFunction, 8, 16,
       "{function@0 adjustment@4}", "{function@0 adjustment@8}"},
      {Function, Model::VirtualInheritanceFunction, 12, 16,
       "{function@0 adjustment@4 vbtable_index@8}",
       "{function@0 adjustment@8 vbtable_index@12}"},
      {Function, Model::GeneralFunction, 16, 24,
       "{function@0 adjustment@4 vbptr_offset@8 vbtable_index@12}",
       "{function@0 adjustment@8 vbptr_offset@12 vbtable_index@16}"},
      {Data, Model::SingleInheritanceData, 4, 4, "{offset@0}", "{offset@0}"},
      {Data, Model::VirtualInheritanceData, 8, 8, "{offset@0 vbtable_index@4}",
       "{offset@0 vbtable_index@4}"},
      {Data, Model::GeneralData, 12, 12,
       "{offset@0 vbptr_offset@4 vbtable_index@8}",
       "{offset@0 vbptr_offset@4 vbtable_index@8}"}};
  for (const bool Wide : {false, true}) {
    TypeStream Types;
    const auto Class = Types.forward("Class");
    for (size_t I = 0; I < std::size(Cases); ++I) {
      const unsigned Bytes = Wide ? Cases[I].Bytes64 : Cases[I].Bytes32;
      Types.record("Holder" + std::to_string(I), Bytes,
                   {T::data("Held",
                            Types.toMember(Class, Cases[I].Mode,
                                           Cases[I].Inheritance, Bytes),
                            0)});
    }
    PDBTypeImportStats Stats;
    const auto Library = Types.read(Wide ? llvm::pdb::PDB_Machine::Amd64
                                         : llvm::pdb::PDB_Machine::x86,
                                    Stats);
    ASSERT_NE(Library, nullptr);
    for (size_t I = 0; I < std::size(Cases); ++I) {
      SCOPED_TRACE(testing::Message() << I << (Wide ? " wide" : ""));
      const std::string &Shape = Wide ? Cases[I].Shape64 : Cases[I].Shape32;
      EXPECT_EQ(shapeOf(recordOf(*Library, "Holder" + std::to_string(I))),
                "struct{Held@0" + (Shape.empty() ? "" : ":struct" + Shape) +
                    "}");
    }
    EXPECT_TRUE(Stats.NestingMismatches.empty());
  }
}

/// The Windows kernel's own PDB, when NEVERD_TYPES_NTKRNLMP names a copy of
/// ntkrnlmp.pdb for 10.0.19041.6456; it is too large to keep in the tree.
TEST(PDBTypeImportKernel, RebuildsTheKernelTypes) {
  const char *Path = std::getenv("NEVERD_TYPES_NTKRNLMP");
  if (!Path)
    GTEST_SKIP() << "NEVERD_TYPES_NTKRNLMP names no ntkrnlmp.pdb";
  PDBTypeImportStats Stats;
  auto Library = load(Path, Stats);
  ASSERT_NE(Library, nullptr);
  EXPECT_TRUE(Stats.NestingMismatches.empty())
      << Stats.NestingMismatches.size() << " records, first "
      << Stats.NestingMismatches.front();
  ::testing::Test::RecordProperty("structs", Stats.Structs);
  ::testing::Test::RecordProperty("unions", Stats.Unions);
  ::testing::Test::RecordProperty("enums", Stats.Enums);
  ::testing::Test::RecordProperty("declared", Stats.DeclaredOnly);

  const RecordDef &Process = recordOf(*Library, "_EPROCESS");
  EXPECT_EQ(Process.Size, 0xA40u);
  uint64_t Bits = 0;
  ASSERT_NE(memberNamed(Process, "UniqueProcessId", Bits), nullptr);
  EXPECT_EQ(Bits / 8, 0x440u);
  ASSERT_NE(memberNamed(Process, "Flags2", Bits), nullptr);
  EXPECT_EQ(Bits / 8, 0x460u);
  ASSERT_NE(memberNamed(Process, "JobNotReallyActive", Bits), nullptr);
  EXPECT_EQ(Bits, 0x460u * 8);

  // _KTHREAD keeps MiscFlags and ThreadFlags in unions of their own.
  const RecordDef &Thread = recordOf(*Library, "_KTHREAD");
  const Member *Misc = nullptr;
  const Member *Flags = nullptr;
  for (const Member &Field : Thread.Members) {
    if (!Field.isAnonymous())
      continue;
    uint64_t Inner = 0;
    if (memberNamed(*Field.Type->Record, "MiscFlags", Inner))
      Misc = &Field;
    if (memberNamed(*Field.Type->Record, "ThreadFlags", Inner))
      Flags = &Field;
  }
  ASSERT_NE(Misc, nullptr);
  ASSERT_NE(Flags, nullptr);
  EXPECT_NE(Misc, Flags);
  EXPECT_EQ(Misc->BitOffset / 8, 0x74u);
  EXPECT_EQ(Flags->BitOffset / 8, 0x78u);
  uint64_t Spare = 0;
  EXPECT_NE(memberNamed(*Flags->Type->Record, "ThreadFlagsSpare", Spare),
            nullptr);
}
