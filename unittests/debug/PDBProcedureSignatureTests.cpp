//===- PDBProcedureSignatureTests.cpp - Signatures a PDB states -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// PDBDebugContext::procedureSignatures() on PDBs written here type by type
/// and symbol by symbol: what a procedure's record, its class's and its
/// module's compiler together say it takes and returns. What the context
/// says of one function follows the same records.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/ProcedureSignature.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/CodeView/AppendingTypeTableBuilder.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/GUID.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/DebugInfo/CodeView/SymbolSerializer.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/MSF/MSFBuilder.h"
#include "llvm/DebugInfo/PDB/Native/DbiModuleDescriptorBuilder.h"
#include "llvm/DebugInfo/PDB/Native/DbiStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/InfoStreamBuilder.h"
#include "llvm/DebugInfo/PDB/Native/NativeSession.h"
#include "llvm/DebugInfo/PDB/Native/PDBFile.h"
#include "llvm/DebugInfo/PDB/Native/PDBFileBuilder.h"
#include "llvm/DebugInfo/PDB/Native/RawConstants.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/DebugInfo/PDB/Native/TpiHashing.h"
#include "llvm/DebugInfo/PDB/Native/TpiStreamBuilder.h"
#include "llvm/DebugInfo/PDB/PDB.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace llvm::codeview;

namespace {

constexpr va_t ImageBase = 0x140000000;
constexpr uint32_t TextRVA = 0x1000, TextBytes = 0x10000;

const TypeIndex Void = TypeIndex::Void();
const TypeIndex Int32 = TypeIndex::Int32();
const TypeIndex Int64 = TypeIndex::Int64();
const TypeIndex Bool8(SimpleTypeKind::Boolean8);
const TypeIndex Float32 = TypeIndex::Float32();
const TypeIndex Float64 = TypeIndex::Float64();

/// A program of one code section with the types and modules added to it.
class Program {
public:
  Program() : Types(Storage) {}

  TypeIndex list(llvm::ArrayRef<TypeIndex> Arguments) {
    ArgListRecord List(TypeRecordKind::ArgList, Arguments);
    return Types.writeLeafType(List);
  }
  TypeIndex function(TypeIndex Result, llvm::ArrayRef<TypeIndex> Arguments,
                     FunctionOptions Options = FunctionOptions::None,
                     CallingConvention Convention = CallingConvention::NearC) {
    ProcedureRecord Procedure(Result, Convention, Options,
                              static_cast<uint16_t>(Arguments.size()),
                              list(Arguments));
    return Types.writeLeafType(Procedure);
  }
  /// What C declares with an empty list.
  TypeIndex unlisted(TypeIndex Result) {
    ProcedureRecord Procedure(Result, CallingConvention::NearC,
                              FunctionOptions::None, 0, list({TypeIndex()}));
    return Types.writeLeafType(Procedure);
  }
  /// A member of a class, without an object if \p This is no type.
  TypeIndex method(TypeIndex Result, TypeIndex This,
                   llvm::ArrayRef<TypeIndex> Arguments,
                   FunctionOptions Options = FunctionOptions::None) {
    MemberFunctionRecord Method(
        Result, Int32, This, CallingConvention::NearC, Options,
        static_cast<uint16_t>(Arguments.size()), list(Arguments), 0);
    return Types.writeLeafType(Method);
  }
  TypeIndex pointer(TypeIndex To, PointerMode Mode = PointerMode::Pointer,
                    uint8_t Bytes = 8) {
    if (Mode == PointerMode::Pointer) {
      PointerRecord Pointer(To, PointerKind::Near64, Mode, PointerOptions::None,
                            Bytes);
      return Types.writeLeafType(Pointer);
    }
    PointerRecord Pointer(
        To, PointerKind::Near64, Mode, PointerOptions::None, Bytes,
        MemberPointerInfo(To, PointerToMemberRepresentation::Unknown));
    return Types.writeLeafType(Pointer);
  }
  TypeIndex constant(TypeIndex Of) {
    ModifierRecord Modifier(Of, ModifierOptions::Const);
    return Types.writeLeafType(Modifier);
  }
  TypeIndex record(llvm::StringRef Name, uint64_t Bytes,
                   ClassOptions Options = ClassOptions::None) {
    const std::string Unique = (".?AU" + Name + "@@").str();
    ClassRecord Record(TypeRecordKind::Struct, 0,
                       Options | ClassOptions::HasUniqueName, TypeIndex(),
                       TypeIndex(), TypeIndex(), Bytes, Name, Unique);
    return Types.writeLeafType(Record);
  }
  TypeIndex forward(llvm::StringRef Name,
                    ClassOptions Options = ClassOptions::None) {
    return record(Name, 0, Options | ClassOptions::ForwardReference);
  }
  /// A record without a unique name.
  TypeIndex named(TypeRecordKind Kind, llvm::StringRef Name, uint64_t Bytes,
                  ClassOptions Options = ClassOptions::None) {
    ClassRecord Record(Kind, 0, Options, TypeIndex(), TypeIndex(), TypeIndex(),
                       Bytes, Name, {});
    return Types.writeLeafType(Record);
  }
  TypeIndex enumeration(llvm::StringRef Name, TypeIndex Underlying,
                        ClassOptions Options = ClassOptions::None) {
    const std::string Unique = (".?AW4" + Name + "@@").str();
    EnumRecord Record(0, Options | ClassOptions::HasUniqueName, TypeIndex(),
                      Name, Unique, Underlying);
    return Types.writeLeafType(Record);
  }

  struct Module {
    SourceLanguage Language = SourceLanguage::Cpp;
    std::string Compiler = "Microsoft (R) Optimizing Compiler";
    /// The offset in the section and the type of each procedure.
    std::vector<std::pair<uint32_t, TypeIndex>> Procedures;
  };
  /// Adds a module that the Microsoft C++ compiler wrote.
  void add(std::initializer_list<std::pair<uint32_t, TypeIndex>> Procedures) {
    Modules.push_back({});
    Modules.back().Procedures = Procedures;
  }
  std::vector<Module> Modules;

  /// Its signatures, read from the file it makes. \p Unindexed takes the
  /// file's index of its type records away first.
  ProcedureSignatures signatures(bool Unindexed = false);
  /// Calls \p Use with what is read from the file it makes.
  void read(llvm::function_ref<void(const PDBDebugContext &)> Use,
            bool Unindexed = false);

private:
  llvm::Error write(const std::filesystem::path &Path, const GUID &Guid);

  llvm::BumpPtrAllocator Storage;
  AppendingTypeTableBuilder Types;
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
  llvm::object::coff_section Text{};
  std::memcpy(Text.Name, ".text", 5);
  Text.VirtualSize = TextBytes;
  Text.VirtualAddress = TextRVA;
  Text.SizeOfRawData = TextBytes;
  Text.PointerToRawData = 0x400;
  Text.Characteristics = 0x60000020;
  if (auto Error = Dbi.addDbgStream(
          llvm::pdb::DbgHeaderType::SectionHdr,
          llvm::ArrayRef(reinterpret_cast<const uint8_t *>(&Text),
                         sizeof(Text))))
    return Error;
  std::vector<llvm::pdb::SectionContrib> Contributions;
  std::set<uint32_t> Kept;
  for (const Module &M : Modules) {
    auto Added = Dbi.addModuleInfo("unit.obj");
    if (!Added)
      return Added.takeError();
    Added->setObjFileName("unit.obj");
    const auto Add = [&](auto Symbol) {
      Added->addSymbol(SymbolSerializer::writeOneSymbol(
          Symbol, Allocator, CodeViewContainer::Pdb));
    };
    if (!M.Compiler.empty()) {
      Compile3Sym Compile(SymbolRecordKind::Compile3Sym);
      Compile.Flags = CompileSym3Flags(uint32_t(M.Language));
      Compile.Machine = CPUType::X64;
      Compile.Version = M.Compiler;
      Add(Compile);
    }
    for (const auto &[Offset, Type] : M.Procedures) {
      ProcSym Procedure(SymbolRecordKind::ProcSym);
      Procedure.Segment = 1;
      Procedure.CodeOffset = Offset;
      Procedure.CodeSize = 0x10;
      Procedure.FunctionType = Type;
      Procedure.Name = "procedure";
      Procedure.End = Added->getNextSymbolOffset() +
                      SymbolSerializer::writeOneSymbol(Procedure, Allocator,
                                                       CodeViewContainer::Pdb)
                          .length();
      Add(Procedure);
      Add(ScopeEndSym(SymbolRecordKind::ScopeEndSym));
      // The linker kept the first module's copy of what several share.
      if (!Kept.insert(Offset).second)
        continue;
      llvm::pdb::SectionContrib Contribution{};
      Contribution.ISect = 1;
      Contribution.Off = static_cast<int32_t>(Offset);
      Contribution.Size = 0x10;
      Contribution.Characteristics = Text.Characteristics;
      Contribution.Imod = Added->getModuleIndex();
      Contributions.push_back(Contribution);
    }
  }
  // The file lists them by address.
  llvm::sort(Contributions,
             [](const auto &A, const auto &B) { return A.Off < B.Off; });
  for (const auto &Contribution : Contributions)
    Dbi.addSectionContrib(Contribution);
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

/// Points the type stream of the PDB at \p Path to no stream of hashes,
/// which also lists where runs of its records begin.
void dropTypeIndex(const std::filesystem::path &Path) {
  std::unique_ptr<llvm::pdb::IPDBSession> Session;
  ASSERT_FALSE(llvm::errorToBool(llvm::pdb::loadDataForPDB(
      llvm::pdb::PDB_ReaderType::Native, Path.string(), Session)));
  const auto &File =
      static_cast<llvm::pdb::NativeSession &>(*Session).getPDBFile();
  const uint64_t Header =
      uint64_t(File.getStreamBlockList(llvm::pdb::StreamTPI)[0]) *
      File.getBlockSize();
  Session.reset();
  std::fstream Out(Path, std::ios::binary | std::ios::in | std::ios::out);
  Out.seekp(static_cast<std::streamoff>(
      Header + offsetof(llvm::pdb::TpiStreamHeader, HashStreamIndex)));
  Out.write("\xff\xff", 2);
  ASSERT_TRUE(Out.good());
}

ProcedureSignatures Program::signatures(bool Unindexed) {
  ProcedureSignatures Result;
  read(
      [&](const PDBDebugContext &Context) {
        Result = Context.procedureSignatures();
      },
      Unindexed);
  return Result;
}

void Program::read(llvm::function_ref<void(const PDBDebugContext &)> Use,
                   bool Unindexed) {
  llvm::SmallString<128> Folder;
  EXPECT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-signatures", Folder));
  const std::filesystem::path Root(Folder.str().str());
  const std::filesystem::path Path = Root / "program.pdb";
  PDBBuildIdentity Identity;
  GUID Guid;
  for (size_t I = 0; I < Identity.Guid.size(); ++I)
    Guid.Guid[I] = Identity.Guid[I] = static_cast<uint8_t>(I + 1);
  Identity.Age = 1;
  llvm::Error Written = write(Path, Guid);
  EXPECT_FALSE(static_cast<bool>(Written));
  if (Written) {
    ADD_FAILURE() << llvm::toString(std::move(Written));
    return;
  }
  if (Unindexed)
    dropTypeIndex(Path);

  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = ImageBase;
  Image.IsRelocatable = false;
  Image.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Unique;
  Image.DynInfo.CodeViewPDBIdentity = Identity;
  Section Text;
  Text.Name = ".text";
  Text.VA = ImageBase + TextRVA;
  Text.Size = TextBytes;
  Text.FileOff = 0x400;
  Text.FileSz = TextBytes;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Type = 0x60000020;
  Image.Sections.push_back(Text);
  if (auto Context = PDBDebugContext::load(Path, Image))
    Use(**Context);
  else
    ADD_FAILURE() << llvm::toString(Context.takeError());
  llvm::sys::fs::remove_directories(Folder);
}

/// A type as `i32`, `u8`, `p64`, `f32`, `void`, `v128`, or a record as its
/// bytes and how it passes: `12`, `8 by address`, `4 perhaps by address`.
std::string spelled(const TypeRef &Type) {
  if (!Type)
    return "?";
  const std::string Bits = std::to_string(Type->Size * 8);
  switch (Type->Kind) {
  case NdTypeKind::Void:
    return "void";
  case NdTypeKind::Int:
    return (Type->IsSigned ? "i" : "u") + Bits;
  case NdTypeKind::Ptr:
    return "p" + Bits;
  case NdTypeKind::Float:
    return "f" + Bits;
  case NdTypeKind::Vector:
    return "v" + Bits;
  case NdTypeKind::Struct: {
    const std::string Bytes = std::to_string(Type->Size);
    switch (Type->Passing) {
    case NdRecordPassing::ByValue:
      return Bytes;
    case NdRecordPassing::ByReference:
      return Bytes + " by address";
    case NdRecordPassing::Microsoft:
      return Bytes + " perhaps by address";
    default:
      return Bytes + " somehow";
    }
  }
  default:
    return "other";
  }
}

std::string spelled(const ProcedureSignature &Signature) {
  std::string Text = spelled(Signature.Result);
  if (Signature.ResultByAddress)
    Text += " into room";
  if (Signature.Constructor)
    Text += " constructs";
  Text += Signature.InstanceMethod ? " object(" : " (";
  for (size_t I = 0; I < Signature.Parameters.size(); ++I)
    Text += (I ? ", " : "") + spelled(Signature.Parameters[I]);
  if (Signature.Variadic)
    Text += Signature.Parameters.empty() ? "..." : ", ...";
  if (Signature.ConstructsVirtualBases)
    Text += " with bases";
  return Text + ")";
}

/// What is stated at \p Offset of the section, each signature once.
std::vector<std::string> at(const ProcedureSignatures &Signatures,
                            uint32_t Offset) {
  std::vector<std::string> Found;
  for (const auto &[Entry, Index] : Signatures.Procedures)
    if (Entry == ImageBase + TextRVA + Offset)
      Found.push_back(spelled(Signatures.Distinct[Index]));
  llvm::sort(Found);
  return Found;
}

using Stated = std::vector<std::string>;

TEST(PDBProcedureSignatures, ScalarsKeepTheirClassAndSize) {
  Program P;
  const TypeIndex Enum =
      P.enumeration("Shade", TypeIndex(SimpleTypeKind::Byte));
  P.add({{0x000, P.function(Int32, {Int64, Float32, Bool8})},
         {0x010, P.function(Void, {})},
         {0x020, P.function(Float64, {P.pointer(Int32), P.constant(Int32)})},
         {0x030, P.function(P.constant(Enum), {TypeIndex::NullptrT()})},
         {0x040, P.function(P.pointer(Void), {TypeIndex::VoidPointer64()})}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"i32 (i64, f32, u8)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"void ()"});
  EXPECT_EQ(at(Read, 0x020), Stated{"f64 (p64, i32)"});
  EXPECT_EQ(at(Read, 0x030), Stated{"u8 (p64)"});
  EXPECT_EQ(at(Read, 0x040), Stated{"p64 (p64)"});
  EXPECT_EQ(Read.Undescribed, 0u);
}

TEST(PDBProcedureSignatures, MethodsTakeTheirObject) {
  Program P;
  const TypeIndex This = P.pointer(P.forward("Widget"));
  P.add({{0x000, P.method(Int32, This, {Int32})},
         {0x010, P.method(Int32, TypeIndex(), {Int32})},
         {0x020, P.method(Void, This, {}, FunctionOptions::Constructor)},
         {0x030, P.method(Void, This, {Int64},
                          FunctionOptions::Constructor |
                              FunctionOptions::ConstructorWithVirtualBases)}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"i32 object(i32)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"i32 (i32)"});
  EXPECT_EQ(at(Read, 0x020), Stated{"void constructs object()"});
  EXPECT_EQ(at(Read, 0x030), Stated{"void constructs object(i64 with bases)"});
}

// A class with a constructor may have a copy constructor, and then a call
// passes the address of a copy: its record does not say.
TEST(PDBProcedureSignatures, RecordsPassByWhatTheirTypesSay) {
  Program P;
  const TypeIndex Plain = P.record("Plain", 8);
  const TypeIndex Wide = P.record("Wide", 12);
  const TypeIndex Built =
      P.record("Built", 4, ClassOptions::HasConstructorOrDestructor);
  const TypeIndex Lanes = P.record("Lanes", 16, ClassOptions::Intrinsic);
  const TypeIndex Class = P.forward("Widget");
  const TypeIndex Method =
      P.pointer(Class, PointerMode::PointerToMemberFunction, 24);
  const TypeIndex Offset =
      P.pointer(Class, PointerMode::PointerToDataMember, 4);
  const TypeIndex Unsized =
      P.pointer(Class, PointerMode::PointerToMemberFunction, 0);
  P.add({{0x000, P.function(Void, {Plain, Wide, Built})},
         {0x010, P.function(Lanes, {Lanes})},
         {0x020, P.function(Void, {Method, Offset, Unsized})},
         {0x030, P.function(Unsized, {})}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"void (8, 12, 4 perhaps by address)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"v128 (16 by address)"});
  EXPECT_EQ(at(Read, 0x020), Stated{"void (24, p32, 8 perhaps by address)"});
  EXPECT_EQ(at(Read, 0x030), Stated{});
  EXPECT_EQ(Read.Undescribed, 1u);
}

// Whether a small record comes back in a register is not in its type but in
// the option of the procedure, which only some compilers set by that rule.
TEST(PDBProcedureSignatures, SmallRecordResultsFollowTheirCompiler) {
  Program P;
  const TypeIndex Small = P.record("Small", 8);
  const TypeIndex Large = P.record("Large", 24);
  const TypeIndex This = P.pointer(P.forward("Widget"));
  const TypeIndex Plain = P.function(Small, {Int32});
  const TypeIndex InMemory =
      P.function(Small, {Int32}, FunctionOptions::CxxReturnUdt);
  const TypeIndex Method =
      P.method(Small, This, {}, FunctionOptions::CxxReturnUdt);
  const TypeIndex Whole = P.function(Large, {});
  P.add({{0x000, Plain}, {0x010, InMemory}, {0x020, Method}, {0x030, Whole}});
  P.Modules.push_back(
      {SourceLanguage::Cpp,
       "clang version 23.0.0",
       {{0x100, Plain}, {0x110, InMemory}, {0x120, Method}, {0x130, Whole}}});
  P.Modules.push_back(
      {SourceLanguage::C, "clang version 23.0.0", {{0x200, Plain}}});
  P.Modules.push_back({SourceLanguage::Cpp, "", {{0x300, Plain}}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"8 (i32)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"8 by address into room (i32)"});
  EXPECT_EQ(at(Read, 0x020), Stated{"8 by address into room object()"});
  EXPECT_EQ(at(Read, 0x030), Stated{"24 ()"});
  EXPECT_EQ(at(Read, 0x100), Stated{"8 perhaps by address (i32)"});
  EXPECT_EQ(at(Read, 0x110), Stated{"8 perhaps by address (i32)"});
  EXPECT_EQ(at(Read, 0x120), Stated{"8 by address into room object()"});
  EXPECT_EQ(at(Read, 0x130), Stated{"24 ()"});
  EXPECT_EQ(at(Read, 0x200), Stated{"8 (i32)"});
  EXPECT_EQ(at(Read, 0x300), Stated{"8 perhaps by address (i32)"});
}

// Rust passes some records in two registers, Swift and others have calling
// conventions of their own, and an assembler states nothing.
TEST(PDBProcedureSignatures, LanguagesWithTheirOwnRulesAreLeftOut) {
  Program P;
  const TypeIndex Numbers = P.function(Int32, {Int64});
  const TypeIndex Pair = P.function(Int32, {P.record("Pair", 16)});
  P.Modules.push_back({SourceLanguage::Rust,
                       "clang LLVM (rustc version 1.80.0)",
                       {{0x000, Numbers}, {0x010, Pair}}});
  P.Modules.push_back(
      {SourceLanguage::Swift, "Swift version 6.0", {{0x020, Numbers}}});
  // An assembler's procedures all have one type, whatever they take.
  P.Modules.push_back({SourceLanguage::Masm,
                       "Microsoft (R) Macro Assembler",
                       {{0x030, P.function(Void, {})}}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"i32 (i64)"});
  EXPECT_EQ(at(Read, 0x010), Stated{});
  EXPECT_EQ(at(Read, 0x020), Stated{});
  EXPECT_EQ(at(Read, 0x030), Stated{});
  EXPECT_EQ(Read.Undescribed, 1u);
}

// What one function is said to take and return follows the same records: an
// assembler's type says neither, and callers use what its functions return.
TEST(PDBFunctionType, AnAssemblersTypeStatesNothing) {
  Program P;
  const TypeIndex Nothing = P.function(Void, {});
  P.Modules.push_back({SourceLanguage::Masm,
                       "Microsoft (R) Macro Assembler",
                       {{0x000, Nothing}, {0x010, Nothing}}});
  P.add({{0x100, Nothing}});
  P.Modules.push_back({SourceLanguage::Swift,
                       "Swift version 6.0",
                       {{0x200, P.function(Int32, {Int64})}}});
  P.read([](const PDBDebugContext &Context) {
    const auto Function = [&](uint32_t Offset) {
      return Context.resolveFunction(ImageBase + TextRVA + Offset);
    };
    // The second is read after a walk that stopped at the first.
    for (const uint32_t Offset : {0x000, 0x010}) {
      SCOPED_TRACE(Offset);
      const auto Assembled = Function(Offset);
      ASSERT_TRUE(Assembled.has_value());
      EXPECT_EQ(Assembled->Name, "procedure");
      EXPECT_EQ(Assembled->ReturnType, nullptr);
      EXPECT_TRUE(Assembled->Params.empty());
      EXPECT_TRUE(Assembled->PlatformConvention);
      EXPECT_EQ(Context
                    .resolveAuthenticatedReturnValueState(ImageBase + TextRVA +
                                                          Offset)
                    .Kind,
                AuthenticatedReturnKind::Unknown);
    }
    const auto Compiled = Function(0x100);
    ASSERT_TRUE(Compiled && Compiled->ReturnType);
    EXPECT_EQ(Compiled->ReturnType->Kind, NdTypeKind::Void);
    EXPECT_TRUE(Compiled->PlatformConvention);
    EXPECT_EQ(
        Context
            .resolveAuthenticatedReturnValueState(ImageBase + TextRVA + 0x100)
            .Kind,
        AuthenticatedReturnKind::NoValue);
    // Its types are known, and not where the language passes them.
    const auto Other = Function(0x200);
    ASSERT_TRUE(Other && Other->ReturnType);
    EXPECT_EQ(Other->ReturnType->Size, 4);
    EXPECT_FALSE(Other->PlatformConvention);
  });
}

TEST(PDBFunctionType, OptionsTellHowASmallRecordComesBack) {
  Program P;
  const TypeIndex Small = P.record("Small", 8);
  const TypeIndex Large = P.record("Large", 24);
  const TypeIndex This = P.pointer(P.forward("Widget"));
  const TypeIndex Plain = P.function(Small, {Int32});
  const TypeIndex InMemory =
      P.function(Small, {Int32}, FunctionOptions::CxxReturnUdt);
  P.add({{0x000, Plain},
         {0x010, InMemory},
         {0x020, P.method(Small, This, {}, FunctionOptions::CxxReturnUdt)},
         {0x030, P.function(Large, {})},
         {0x040, P.function(P.pointer(Small), {})}});
  P.Modules.push_back(
      {SourceLanguage::Cpp, "clang version 23.0.0", {{0x100, Plain}}});
  P.Modules.push_back(
      {SourceLanguage::C, "clang version 23.0.0", {{0x200, Plain}}});
  P.read([](const PDBDebugContext &Context) {
    const auto Result = [&](uint32_t Offset) {
      const auto Function =
          Context.resolveFunction(ImageBase + TextRVA + Offset);
      return Function ? spelled(Function->ReturnType) : "no function";
    };
    EXPECT_EQ(Result(0x000), "8");
    EXPECT_EQ(Result(0x010), "8 by address");
    // Its class or its size already says how the rest come back.
    EXPECT_EQ(Result(0x020), "8 perhaps by address");
    EXPECT_EQ(Result(0x030), "24 perhaps by address");
    EXPECT_EQ(Result(0x040), "p64");
    EXPECT_EQ(Result(0x100), "8 perhaps by address");
    EXPECT_EQ(Result(0x200), "8");
    // Both spell the record the types describe, whose members they share.
    EXPECT_EQ(
        Context.resolveFunction(ImageBase + TextRVA)->ReturnType->SourceName,
        "Small");
  });
}

TEST(PDBProcedureSignatures, ForwardNamesFindTheirDefinitions) {
  Program P;
  const TypeIndex Later = P.forward("Later");
  const TypeIndex Never = P.forward("Never");
  const TypeIndex Twice = P.forward("Twice");
  const TypeIndex Changed = P.forward("Changed");
  const TypeIndex Shade =
      P.enumeration("Shade", TypeIndex(), ClassOptions::ForwardReference);
  P.add({{0x000, P.function(Void, {P.constant(Later)})},
         {0x010, P.function(Void, {Never})},
         {0x020, P.function(Void, {Twice})},
         {0x030, P.function(Void, {Changed})},
         {0x040, P.function(Shade, {})},
         {0x050, P.function(Void, {P.pointer(Never)})}});
  P.record("Later", 2);
  P.record("Twice", 4);
  P.record("Twice", 4);
  P.record("Changed", 4);
  P.record("Changed", 40);
  P.enumeration("Shade", TypeIndex(SimpleTypeKind::UInt16Short));
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"void (2)"});
  EXPECT_EQ(at(Read, 0x010), Stated{});
  EXPECT_EQ(at(Read, 0x020), Stated{"void (4)"});
  EXPECT_EQ(at(Read, 0x030), Stated{});
  EXPECT_EQ(at(Read, 0x040), Stated{"u16 ()"});
  EXPECT_EQ(at(Read, 0x050), Stated{"void (p64)"});
  EXPECT_EQ(Read.Undescribed, 2u);
}

// A name can be declared more than once, and by some records without a
// unique name, which the kind of record then tells apart.
TEST(PDBProcedureSignatures, EveryDeclarationOfANameFindsTheDefinition) {
  Program P;
  const TypeIndex First = P.forward("Shared");
  const TypeIndex Again = P.constant(P.forward("Shared"));
  const TypeIndex Other = P.forward("Shared", ClassOptions::Packed);
  const TypeIndex Plain =
      P.named(TypeRecordKind::Struct, "Tag", 0, ClassOptions::ForwardReference);
  const TypeIndex Class =
      P.named(TypeRecordKind::Class, "Tag", 0, ClassOptions::ForwardReference);
  P.add({{0x000, P.function(Void, {First, Again, Other})},
         {0x010, P.function(Void, {Plain, Class})}});
  P.record("Shared", 2);
  P.named(TypeRecordKind::Struct, "Tag", 4);
  P.named(TypeRecordKind::Class, "Tag", 8);
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"void (2, 2, 2)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"void (4, 8)"});
}

TEST(PDBProcedureSignatures, VariableAndMalformedListsStayApart) {
  Program P;
  const TypeIndex None;
  P.add({{0x000, P.function(Int32, {P.pointer(Int32), None})},
         {0x010, P.function(Int32, {None})},
         {0x020, P.function(Int32, {None, Int32})},
         {0x060, P.unlisted(Int32)},
         {0x030, P.function(TypeIndex(0x7fffff), {})},
         {0x040, TypeIndex(0x7fffff)},
         {0x050, P.list({})}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"i32 (p64, ...)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"i32 (...)"});
  EXPECT_EQ(at(Read, 0x060), Stated{"i32 ()"});
  for (const uint32_t Offset : {0x020, 0x030, 0x040, 0x050})
    EXPECT_EQ(at(Read, Offset), Stated{}) << Offset;
  EXPECT_EQ(Read.Undescribed, 4u);
}

// A linker gives procedures with the same code one entry.
TEST(PDBProcedureSignatures, AFoldedEntryHasEverySignatureOnce) {
  Program P;
  const TypeIndex First = P.function(Void, {Int32});
  const TypeIndex Same = P.function(Void, {P.constant(Int32)});
  const TypeIndex Other = P.function(Int32, {});
  P.add({{0x100, First}, {0x000, First}});
  P.add({{0x000, Same}, {0x000, Other}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), (Stated{"i32 ()", "void (i32)"}));
  EXPECT_EQ(at(Read, 0x100), Stated{"void (i32)"});
  EXPECT_EQ(Read.Distinct.size(), 2u);
  EXPECT_EQ(Read.Procedures.size(), 3u);
}

// Enough types to fill many blocks of the file, so that records and reads
// cross them, with and without the index the file has of its records.
TEST(PDBProcedureSignatures, ManyTypesReadAlikeWithoutTheirIndex) {
  Program P;
  constexpr uint32_t Count = 0x800;
  const TypeIndex Scalars[] = {Int32, Int64, Bool8, Float32, Float64};
  const char *const Spelled[] = {"i32", "i64", "u8", "f32", "f64"};
  std::vector<std::string> Expected;
  P.add({});
  for (uint32_t I = 0; I < Count; ++I) {
    std::vector<TypeIndex> Arguments;
    std::string Text = "void (";
    for (uint32_t Rest = I, N = 0; Rest; Rest /= 5, ++N) {
      Arguments.push_back(Scalars[Rest % 5]);
      Text += std::string(N ? ", " : "") + Spelled[Rest % 5];
    }
    // A name long enough that records of all sizes lie across blocks.
    P.record(std::string(I % 200 + 1, 'n') + std::to_string(I), I + 1);
    P.Modules.back().Procedures.emplace_back(I * 0x10,
                                             P.function(Void, Arguments));
    Expected.push_back(Text + ")");
  }
  for (const bool Unindexed : {false, true}) {
    const auto Read = P.signatures(Unindexed);
    ASSERT_EQ(Read.Procedures.size(), Count);
    for (uint32_t I = 0; I < Count; ++I)
      EXPECT_EQ(spelled(Read.Distinct[Read.Procedures[I].second]), Expected[I]);
  }
}

TEST(MicrosoftCallSignature, AddsWhatTheCompilerPasses) {
  const auto Spelled = [](const CallSignature &Call) {
    std::string Text = spelled(Call.Result) + " (";
    for (size_t I = 0; I < Call.Parameters.size(); ++I)
      Text += (I ? ", " : "") + spelled(Call.Parameters[I]);
    return Text + ")";
  };
  ProcedureSignature Signature;
  Signature.Result = NdType::makeVoid();
  Signature.Parameters = {NdType::makeFloat(4)};
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "void (f32)");

  Signature.InstanceMethod = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "void (p64, f32)");
  Signature.Constructor = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "p64 (p64, f32)");
  Signature.ConstructsVirtualBases = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "p64 (p64, f32, i32)");

  ProcedureSignature Method;
  Method.Result = NdType::makeNamedRecord({}, 8);
  Method.Parameters = {NdType::makeInt(4)};
  Method.InstanceMethod = true;
  Method.ResultByAddress = true;
  const CallSignature Call = microsoftCallSignature(Method);
  EXPECT_EQ(Spelled(Call), "p64 (p64, p64, i32)");
  EXPECT_EQ(Call.ResultAddress, std::optional<size_t>(1));
  Method.InstanceMethod = false;
  EXPECT_EQ(Spelled(microsoftCallSignature(Method)), "p64 (p64, i32)");
  EXPECT_EQ(microsoftCallSignature(Method).ResultAddress,
            std::optional<size_t>(0));
}

} // namespace
