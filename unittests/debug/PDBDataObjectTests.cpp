//===- PDBDataObjectTests.cpp - Data objects a PDB declares ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The data objects of PDBs written here record by record: the static ones,
/// which no public symbol names, and what the records of the variables say of
/// the type and the size of every object. A load of the whole program lists
/// them; one limited to some functions finds them when asked.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/debug/Limits.h"
#include "neverd/debug/PDBLoader.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/CodeView/AppendingTypeTableBuilder.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/GUID.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/MSF/MSFBuilder.h"
#include "llvm/DebugInfo/PDB/Native/DbiStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/GSIStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/InfoStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/PDBFileBuilder.h"
#include "llvm/DebugInfo/PDB/Native/RawConstants.h"
#include "llvm/DebugInfo/PDB/Native/TpiHashing.h"
#include "llvm/DebugInfo/PDB/Native/TpiStreamBuilder.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;
using namespace llvm::codeview;

namespace {

constexpr va_t ImageBase = 0x140000000;
constexpr va_t Text = ImageBase + 0x1000, Data = ImageBase + 0x2000;
constexpr uint32_t DataBytes = 0x100000;
constexpr uint16_t TextSection = 1, DataSection = 2;

const TypeIndex Int32 = TypeIndex::Int32();
const TypeIndex Float32 = TypeIndex::Float32();

using Place = std::optional<va_t>;
using Around = std::pair<Place, Place>;
using Extent = std::optional<std::pair<va_t, uint64_t>>;

/// A program with a code section, a data section and the symbols added to it.
class Program {
public:
  Program() : Types(Storage) {}

  template <typename Record> TypeIndex type(Record Of) {
    return Types.writeLeafType(Of);
  }
  TypeIndex array(TypeIndex Of, uint64_t Bytes) {
    return type(
        ArrayRecord(Of, TypeIndex(SimpleTypeKind::UInt64Quad), Bytes, ""));
  }
  /// The record \p Name, which without \p Bytes is only declared.
  TypeIndex record(llvm::StringRef Name, std::optional<uint64_t> Bytes) {
    const std::string Unique = (".?AU" + Name + "@@").str();
    const ClassOptions Options =
        Bytes ? ClassOptions::HasUniqueName
              : ClassOptions::HasUniqueName | ClassOptions::ForwardReference;
    return type(ClassRecord(TypeRecordKind::Struct, 0, Options, TypeIndex(),
                            TypeIndex(), TypeIndex(), Bytes.value_or(0), Name,
                            Unique));
  }

  /// Declares a variable \p Offset bytes into the section \p Section.
  void variable(llvm::StringRef Name, uint32_t Offset, TypeIndex Type,
                bool Static = true, uint16_t Section = DataSection) {
    DataSym Symbol(Static ? SymbolRecordKind::DataSym
                          : SymbolRecordKind::GlobalData);
    Symbol.Name = Name;
    Symbol.DataOffset = Offset;
    Symbol.Segment = Section;
    Symbol.Type = Type;
    Variables.push_back(Symbol);
  }
  /// Gives a place the public name \p Name.
  void publish(const char *Name, uint32_t Offset,
               uint16_t Section = DataSection) {
    llvm::pdb::BulkPublic Public;
    Public.Name = Name;
    Public.NameLen = static_cast<uint32_t>(std::strlen(Name));
    Public.Segment = Section;
    Public.Offset = Offset;
    if (Section == TextSection)
      Public.setFlags(PublicSymFlags::Function);
    Publics.push_back(Public);
  }

  /// Calls \p Use with what a load of the whole program and one limited to
  /// its code read from the file it makes.
  void read(llvm::function_ref<void(const PDBDebugContext &, bool Whole)> Use);

private:
  llvm::Error write(const std::filesystem::path &Path, const GUID &Guid);

  llvm::BumpPtrAllocator Storage;
  AppendingTypeTableBuilder Types;
  std::vector<DataSym> Variables;
  std::vector<llvm::pdb::BulkPublic> Publics;
};

llvm::Error Program::write(const std::filesystem::path &Path,
                           const GUID &Guid) {
  llvm::BumpPtrAllocator Allocator;
  llvm::pdb::PDBFileBuilder Builder(Allocator);
  if (auto Error = Builder.initialize(4096))
    return Error;
  for (unsigned I = 0; I < llvm::pdb::kSpecialStreamCount; ++I)
    if (auto Stream = Builder.getMsfBuilder().addStream(0); !Stream)
      return Stream.takeError();
  auto &Info = Builder.getInfoBuilder();
  Info.setVersion(llvm::pdb::PdbImplVC70);
  Info.setGuid(Guid);
  Info.setAge(1);
  auto &Dbi = Builder.getDbiBuilder();
  Dbi.setVersionHeader(llvm::pdb::PdbDbiV70);
  Dbi.setMachineType(llvm::pdb::PDB_Machine::Amd64);
  Dbi.setAge(1);
  llvm::object::coff_section Sections[2]{};
  std::memcpy(Sections[0].Name, ".text", 5);
  Sections[0].VirtualSize = Data - Text;
  Sections[0].VirtualAddress = Text - ImageBase;
  Sections[0].SizeOfRawData = Data - Text;
  Sections[0].PointerToRawData = 0x400;
  Sections[0].Characteristics = llvm::COFF::IMAGE_SCN_CNT_CODE |
                                llvm::COFF::IMAGE_SCN_MEM_EXECUTE |
                                llvm::COFF::IMAGE_SCN_MEM_READ;
  std::memcpy(Sections[1].Name, ".data", 5);
  Sections[1].VirtualSize = DataBytes;
  Sections[1].VirtualAddress = Data - ImageBase;
  Sections[1].Characteristics = llvm::COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                                llvm::COFF::IMAGE_SCN_MEM_READ |
                                llvm::COFF::IMAGE_SCN_MEM_WRITE;
  if (auto Error = Dbi.addDbgStream(
          llvm::pdb::DbgHeaderType::SectionHdr,
          llvm::ArrayRef(reinterpret_cast<const uint8_t *>(Sections),
                         sizeof(Sections))))
    return Error;
  for (const DataSym &Variable : Variables)
    Builder.getGsiBuilder().addGlobalSymbol(Variable);
  Builder.getGsiBuilder().addPublicSymbols(std::vector(Publics));
  auto &Tpi = Builder.getTpiBuilder();
  Tpi.setVersionHeader(llvm::pdb::PdbTpiV80);
  for (const llvm::ArrayRef<uint8_t> Record : Types.records()) {
    auto Hash = llvm::pdb::hashTypeRecord(CVType(Record));
    if (!Hash)
      return Hash.takeError();
    Tpi.addTypeRecord(Record, *Hash);
  }
  GUID Written = Guid;
  return Builder.commit(Path.string(), &Written);
}

void Program::read(
    llvm::function_ref<void(const PDBDebugContext &, bool Whole)> Use) {
  llvm::SmallString<128> Folder;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-data-objects", Folder));
  const std::filesystem::path Path =
      std::filesystem::path(Folder.str().str()) / "program.pdb";
  // LLVM refuses the empty table it writes for a program without one.
  publish("?run@@YAXXZ", 0, TextSection);
  PDBBuildIdentity Identity;
  GUID Guid;
  for (size_t I = 0; I < Identity.Guid.size(); ++I)
    Guid.Guid[I] = Identity.Guid[I] = static_cast<uint8_t>(I + 1);
  Identity.Age = 1;
  if (llvm::Error Failure = write(Path, Guid)) {
    ADD_FAILURE() << llvm::toString(std::move(Failure));
    return;
  }

  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = ImageBase;
  Image.IsRelocatable = false;
  Image.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Unique;
  Image.DynInfo.CodeViewPDBIdentity = Identity;
  Section Code;
  Code.Name = ".text";
  Code.VA = Text;
  Code.Size = Data - Text;
  Code.FileOff = 0x400;
  Code.FileSz = Data - Text;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Type = llvm::COFF::IMAGE_SCN_CNT_CODE |
              llvm::COFF::IMAGE_SCN_MEM_EXECUTE |
              llvm::COFF::IMAGE_SCN_MEM_READ;
  Image.Sections.push_back(Code);
  Section Objects;
  Objects.Name = ".data";
  Objects.VA = Data;
  Objects.Size = DataBytes;
  Objects.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Objects.Type = llvm::COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                 llvm::COFF::IMAGE_SCN_MEM_READ |
                 llvm::COFF::IMAGE_SCN_MEM_WRITE;
  Image.Sections.push_back(Objects);
  for (const bool Whole : {true, false}) {
    SCOPED_TRACE(Whole ? "the whole program" : "one function");
    if (!Whole)
      Image.LoadOnlyFunctionEntries.insert(Text);
    if (auto Context = PDBDebugContext::load(Path, Image))
      Use(**Context, Whole);
    else
      ADD_FAILURE() << llvm::toString(Context.takeError());
  }
  llvm::sys::fs::remove_directories(Folder);
}

/// What \p Context says of the object at \p Address: its name, how many bytes
/// it takes and its type.
std::tuple<std::string, uint64_t, std::string>
objectAt(const PDBDebugContext &Context, va_t Address) {
  const std::optional<DataObjectSym> Object =
      Context.resolveDataObject(Address);
  if (!Object)
    return {};
  EXPECT_EQ(Object->Addr, Address);
  return {Object->Name, Object->Size, Object->Type ? Object->Type->str() : ""};
}

// The linker's public symbols leave out what only one module sees. Its record
// says where it begins, so the public object before it ends there.
TEST(PDBDataObjects, AStaticObjectHasItsOwnName) {
  Program P;
  P.publish("?Shown@@3HA", 0x10);
  P.publish("?Next@@3HA", 0x40);
  P.variable("Shown", 0x10, Int32, /*Static=*/false);
  P.variable("Held", 0x20, P.array(Int32, 24));
  P.read([](const PDBDebugContext &Context, bool Whole) {
    EXPECT_EQ(objectAt(Context, Data + 0x20),
              std::tuple("Held", 24,
                         NdType::makeArray(NdType::makeInt(4), 6, 24)->str()));
    EXPECT_TRUE(Context.resolveDataObject(Data + 0x20)->IsBuffer);
    EXPECT_EQ(Context.dataSymbolsAround(Data + 0x18),
              Around(Data + 0x10, Data + 0x20));
    EXPECT_EQ(Context.dataSymbolsAround(Data + 0x20),
              Around(Data + 0x20, Data + 0x40));
    EXPECT_EQ(Context.dataSymbolsAround(Data + 0x50),
              Around(Data + 0x40, std::nullopt));
    EXPECT_EQ(Context.precedingDataSymbol(Data + 0x24), Place(Data + 0x20));
    EXPECT_EQ(Context.precedingDataSymbol(Data + 0x1c), Place(Data + 0x10));
    EXPECT_EQ(Context.precedingDataSymbol(Text + 0x10), Place());

    std::vector<std::pair<va_t, std::string>> Listed;
    for (const DataObjectSym &Object : Context.allDataObjects())
      Listed.emplace_back(Object.Addr, Object.Name);
    if (Whole) {
      EXPECT_EQ(Listed, (std::vector<std::pair<va_t, std::string>>{
                            {Data + 0x10, "?Shown@@3HA"},
                            {Data + 0x20, "Held"},
                            {Data + 0x40, "?Next@@3HA"}}));
    }
  });
}

// The linker knows a public object by its decorated name, which stays; its
// size and its type come from its record. One without a record has neither.
TEST(PDBDataObjects, APublicObjectTakesTheTypeOfItsRecord) {
  Program P;
  P.publish("?Shown@@3MA", 0x10);
  P.publish("?Bare@@3HA", 0x20);
  P.variable("Shown", 0x10, Float32, /*Static=*/false);
  P.read([](const PDBDebugContext &Context, bool) {
    EXPECT_EQ(objectAt(Context, Data + 0x10),
              std::tuple("?Shown@@3MA", 4, NdType::makeFloat(4)->str()));
    EXPECT_FALSE(Context.resolveDataObject(Data + 0x10)->IsBuffer);
    EXPECT_EQ(objectAt(Context, Data + 0x20), std::tuple("?Bare@@3HA", 0, ""));
    EXPECT_FALSE(Context.resolveDataObject(Data + 0x14));
    EXPECT_FALSE(Context.resolveDataObject(Data + 0x30));
  });
}

// The last object that begins at or before an address, if its size is known:
// the caller compares it with the address.
TEST(PDBDataObjects, AnAddressFollowsTheSizedObjectBeforeIt) {
  Program P;
  P.publish("?Bare@@3HA", 0x40);
  P.variable("First", 0x10, Int32);
  P.variable("Second", 0x20, P.array(Int32, 16));
  P.variable("Unknown", 0x80, P.record("Never", std::nullopt));
  P.variable("Code", 0x20, Int32, /*Static=*/true, TextSection);
  P.read([](const PDBDebugContext &Context, bool) {
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x0f), Extent());
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x10),
              Extent(std::pair(Data + 0x10, 4)));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x1f),
              Extent(std::pair(Data + 0x10, 4)));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x20),
              Extent(std::pair(Data + 0x20, 16)));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x48),
              Extent(std::pair(Data + 0x20, 16)));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x80), Extent());
    EXPECT_EQ(Context.sizedObjectBefore(Text + 0x1f), Extent());
    EXPECT_EQ(Context.sizedObjectBefore(Text + 0x20),
              Extent(std::pair(Text + 0x20, 4)));
    EXPECT_EQ(Context.sizedObjectBefore(ImageBase), Extent());
  });
}

// The linker folds equal constants into one, which keeps every name. What the
// records disagree about, none of them says.
TEST(PDBDataObjects, ObjectsOfOnePlaceSayWhatTheyAgreeOn) {
  Program P;
  P.variable("Second", 0x10, Int32);
  P.variable("First", 0x10, Int32);
  P.variable("Number", 0x20, Int32);
  P.variable("Ratio", 0x20, Float32);
  P.read([](const PDBDebugContext &Context, bool) {
    EXPECT_EQ(objectAt(Context, Data + 0x10),
              std::tuple("First", 4, NdType::makeInt(4)->str()));
    EXPECT_EQ(objectAt(Context, Data + 0x20), std::tuple("Number", 0, ""));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x20), Extent());
  });
}

// A variable's record names its class by the declaration its module saw first.
TEST(PDBDataObjects, ADeclaredTypeIsTheOneTheProgramDefines) {
  Program P;
  const TypeIndex Declared = P.record("Node", std::nullopt);
  P.record("Node", 24);
  P.variable("Head", 0x10, Declared);
  P.variable("Fixed", 0x40,
             P.type(ModifierRecord(Declared, ModifierOptions::Const)));
  P.read([](const PDBDebugContext &Context, bool) {
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x10),
              Extent(std::pair(Data + 0x10, 24)));
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x40),
              Extent(std::pair(Data + 0x40, 24)));
    const auto Head = Context.resolveDataObject(Data + 0x10);
    ASSERT_TRUE(Head && Head->Type);
    EXPECT_EQ(Head->Size, 24u);
    EXPECT_EQ(Head->Type->Kind, NdTypeKind::Struct);
    EXPECT_EQ(Head->Type->SourceName, "Node");
    EXPECT_EQ(Head->Type->Size, 24u);
  });
}

// Several definitions share a display name and a hash bucket. A class with
// a unique name needs that exact name. A union without one still needs the
// right kind of record. Look up both sides of a run of unrelated types.
TEST(PDBDataObjects, ResolvesOnlyTheMatchingDeclarationInATypeBucket) {
  Program P;
  const auto Record = [&](llvm::StringRef Unique, unsigned Bytes) {
    const ClassOptions Options =
        Bytes ? ClassOptions::HasUniqueName
              : ClassOptions::HasUniqueName | ClassOptions::ForwardReference;
    return P.type(ClassRecord(TypeRecordKind::Struct, 0, Options, TypeIndex(),
                              TypeIndex(), TypeIndex(), Bytes, "Parcel",
                              Unique));
  };
  const TypeIndex Small = Record(".?AUParcel@East@@", 0);
  const TypeIndex Large = Record(".?AUParcel@West@@", 0);
  const TypeIndex Unknown = Record(".?AUParcel@North@@", 0);
  const TypeIndex Choice = P.type(UnionRecord(0, ClassOptions::ForwardReference,
                                              TypeIndex(), 0, "Parcel", ""));
  Record(".?AUParcel@East@@", 8);
  for (size_t I = 0; I < limits::debug::kPDBSignatureRunRecords; ++I)
    P.array(Int32, (I + 1) * 4);
  Record(".?AUParcel@West@@", 24);
  P.type(UnionRecord(0, ClassOptions::None, TypeIndex(), 12, "Parcel", ""));
  P.variable("Small", 0x10, Small);
  P.variable("Large", 0x30, Large);
  P.variable("Choice", 0x60, Choice);
  P.variable("Unknown", 0x80, Unknown);
  P.read([](const PDBDebugContext &Context, bool) {
    for (const auto &[Offset, Size] :
         {std::pair{0x30u, 24u}, {0x10u, 8u}, {0x60u, 12u}}) {
      const va_t Address = Data + Offset;
      EXPECT_EQ(Context.sizedObjectBefore(Address),
                Extent(std::pair(Address, Size)));
      const auto Object = Context.resolveDataObject(Address);
      ASSERT_TRUE(Object && Object->Type);
      EXPECT_EQ(Object->Type->Size, Size);
    }
    EXPECT_EQ(Context.sizedObjectBefore(Data + 0x80), Extent());
  });
}

// What each kind of type takes. An object can be larger than a type of the IR
// can say.
TEST(PDBDataObjects, AnObjectTakesWhatItsTypeStates) {
  Program P;
  const TypeIndex Pointer =
      P.type(PointerRecord(Int32, PointerKind::Near64, PointerMode::Pointer,
                           PointerOptions::None, 8));
  const TypeIndex Colour = P.type(
      EnumRecord(0, ClassOptions::HasUniqueName, TypeIndex(), "Colour",
                 ".?AW4Colour@@", TypeIndex(SimpleTypeKind::UInt16Short)));
  const TypeIndex Choice =
      P.type(UnionRecord(0, ClassOptions::HasUniqueName, TypeIndex(), 12,
                         "Choice", ".?ATChoice@@"));
  P.variable("Pointer", 0x10, Pointer);
  P.variable("Colour", 0x20, Colour);
  P.variable("Choice", 0x30, Choice);
  P.variable("Missing", 0x50, TypeIndex(0x7000));
  P.variable("Large", 0x100, P.array(Int32, 0x30000));
  P.read([](const PDBDebugContext &Context, bool) {
    const auto BytesAt = [&](va_t Offset) -> uint64_t {
      const auto Object = Context.resolveDataObject(Data + Offset);
      const auto Before = Context.sizedObjectBefore(Data + Offset);
      EXPECT_TRUE(Object);
      EXPECT_EQ(Before ? Before->second : 0, Object ? Object->Size : 0);
      return Object ? Object->Size : 0;
    };
    EXPECT_EQ(BytesAt(0x10), 8u);
    EXPECT_EQ(BytesAt(0x20), 2u);
    EXPECT_EQ(BytesAt(0x30), 12u);
    EXPECT_EQ(BytesAt(0x50), 0u);
    EXPECT_EQ(BytesAt(0x100), 0x30000u);
  });
}

// A record can name a place that no section of the program holds.
TEST(PDBDataObjects, AnObjectOutsideTheProgramIsNone) {
  Program P;
  P.variable("Beyond", DataBytes, Int32);
  P.variable("Nowhere", 0x10, Int32, /*Static=*/true, /*Section=*/7);
  P.variable("Absolute", 0x10, Int32, /*Static=*/true, /*Section=*/0);
  P.variable("Held", 0x10, Int32);
  P.read([](const PDBDebugContext &Context, bool Whole) {
    EXPECT_EQ(objectAt(Context, Data + 0x10),
              std::tuple("Held", 4, NdType::makeInt(4)->str()));
    EXPECT_FALSE(Context.resolveDataObject(Data + DataBytes));
    EXPECT_FALSE(Context.resolveDataObject(0x10));
    EXPECT_EQ(Context.dataSymbolsAround(Data + DataBytes - 1),
              Around(Data + 0x10, std::nullopt));
    if (Whole) {
      EXPECT_EQ(Context.allDataObjects().size(), 1u);
    }
  });
}

} // namespace
