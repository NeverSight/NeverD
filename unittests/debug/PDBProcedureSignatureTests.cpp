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

#include "../../lib/debug/PDBTypeStream.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/ProcedureSignature.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/CodeView/AppendingTypeTableBuilder.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/ContinuationRecordBuilder.h"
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
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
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
  TypeIndex reference(TypeIndex To, PointerMode Mode) {
    PointerRecord Reference(To, PointerKind::Near64, Mode, PointerOptions::None,
                            8);
    return Types.writeLeafType(Reference);
  }
  TypeIndex array(TypeIndex Of, uint64_t Bytes) {
    ArrayRecord Array(Of, TypeIndex(SimpleTypeKind::UInt64Quad), Bytes, "");
    return Types.writeLeafType(Array);
  }
  TypeIndex constant(TypeIndex Of) {
    ModifierRecord Modifier(Of, ModifierOptions::Const);
    return Types.writeLeafType(Modifier);
  }
  TypeIndex record(llvm::StringRef Name, uint64_t Bytes,
                   ClassOptions Options = ClassOptions::None,
                   TypeIndex Members = TypeIndex()) {
    const std::string Unique = (".?AU" + Name + "@@").str();
    ClassRecord Record(TypeRecordKind::Struct, 0,
                       Options | ClassOptions::HasUniqueName, Members,
                       TypeIndex(), TypeIndex(), Bytes, Name, Unique);
    return Types.writeLeafType(Record);
  }
  /// What a class lists of itself.
  struct Members {
    std::vector<TypeIndex> Bases, Data;
    /// Each name with the types of its overloads.
    std::vector<std::pair<std::string, std::vector<TypeIndex>>> Methods;
  };
  TypeIndex members(const Members &Listed) {
    ContinuationRecordBuilder List;
    List.begin(ContinuationRecordKind::FieldList);
    for (const TypeIndex Type : Listed.Bases) {
      BaseClassRecord Base(MemberAccess::Public, Type, 0);
      List.writeMemberType(Base);
    }
    for (const TypeIndex Type : Listed.Data) {
      DataMemberRecord Data(MemberAccess::Private, Type, 0, "held");
      List.writeMemberType(Data);
    }
    for (const auto &[Name, Overloads] : Listed.Methods) {
      std::vector<OneMethodRecord> Each;
      for (const TypeIndex Type : Overloads)
        Each.emplace_back(Type, MemberAccess::Public, MethodKind::Vanilla,
                          MethodOptions::None, -1, Name);
      if (Each.size() == 1) {
        List.writeMemberType(Each.front());
        continue;
      }
      MethodOverloadListRecord All(Each);
      OverloadedMethodRecord Method(static_cast<uint16_t>(Each.size()),
                                    Types.writeLeafType(All), Name);
      List.writeMemberType(Method);
    }
    return Types.insertRecord(List);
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

  /// A parameter's records inside its procedure.
  struct Parameter {
    enum class Place {
      Entry,   ///< In the register from the entry on.
      Later,   ///< In it from some later instruction on.
      Split,   ///< Its second half in it later, its first half in another.
      Memory,  ///< On the stack throughout.
      Address, ///< The register points to it at the entry.
      None,
    };
    std::string Name;
    TypeIndex Type;
    RegisterId Register = RegisterId::NONE;
    Place Where = Place::Entry;
  };
  struct Module {
    SourceLanguage Language = SourceLanguage::Cpp;
    std::string Compiler = "Microsoft (R) Optimizing Compiler";
    /// The offset in the section and the type of each procedure.
    std::vector<std::pair<uint32_t, TypeIndex>> Procedures;
    /// Only the module itself calls them.
    bool Local = false;
    /// The parameters recorded inside each procedure.
    std::vector<Parameter> Parameters;
    /// What its procedures are called.
    std::string Name = "procedure";
    /// The offset in the section of each call through a pointer and the type
    /// recorded of what it calls, in the procedure with its code.
    std::vector<std::pair<uint32_t, TypeIndex>> Calls;
    /// The same of each call that allocates an object of the type.
    std::vector<std::pair<uint32_t, TypeIndex>> Allocations;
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

  llvm::Error write(const std::filesystem::path &Path, const GUID &Guid);
  TypeIndex insert(llvm::ArrayRef<uint8_t> Record) {
    return Types.insertRecordBytes(Record);
  }
  llvm::ArrayRef<uint8_t> bytes(TypeIndex T) const {
    return Types.records()[T.toArrayIndex()];
  }

private:
  llvm::BumpPtrAllocator Storage;
  AppendingTypeTableBuilder Types;
};

/// The records of \p Parameters inside the procedure at \p Entry.
std::vector<CVSymbol>
parameterRecords(llvm::ArrayRef<Program::Parameter> Parameters, uint32_t Entry,
                 llvm::BumpPtrAllocator &Allocator) {
  using Place = Program::Parameter::Place;
  std::vector<CVSymbol> Records;
  const auto Add = [&](auto Symbol) {
    Records.push_back(SymbolSerializer::writeOneSymbol(Symbol, Allocator,
                                                       CodeViewContainer::Pdb));
  };
  for (const Program::Parameter &P : Parameters) {
    LocalSym Local(SymbolRecordKind::LocalSym);
    Local.Type = P.Type;
    Local.Flags = LocalSymFlags::IsParameter;
    Local.Name = P.Name;
    Add(Local);
    LocalVariableAddrRange Range;
    Range.ISectStart = 1;
    Range.OffsetStart = Entry + (P.Where == Place::Later ? 4 : 0);
    Range.Range = 8;
    switch (P.Where) {
    case Place::Entry:
    case Place::Later: {
      DefRangeRegisterSym In(SymbolRecordKind::DefRangeRegisterSym);
      In.Hdr.Register = static_cast<uint16_t>(P.Register);
      In.Hdr.MayHaveNoName = 0;
      In.Range = Range;
      Add(In);
      break;
    }
    case Place::Split:
      for (const uint32_t Offset : {4, 0}) {
        DefRangeSubfieldRegisterSym In(
            SymbolRecordKind::DefRangeSubfieldRegisterSym);
        In.Hdr.Register =
            static_cast<uint16_t>(Offset ? P.Register : RegisterId::EAX);
        In.Hdr.MayHaveNoName = 0;
        In.Hdr.OffsetInParent = Offset;
        In.Range = Range;
        In.Range.OffsetStart += 4;
        Add(In);
      }
      break;
    case Place::Memory: {
      DefRangeFramePointerRelFullScopeSym At(
          SymbolRecordKind::DefRangeFramePointerRelFullScopeSym);
      At.Offset = 0x20;
      Add(At);
      break;
    }
    case Place::Address: {
      DefRangeRegisterRelSym At(SymbolRecordKind::DefRangeRegisterRelSym);
      At.Hdr.Register = static_cast<uint16_t>(P.Register);
      At.Hdr.Flags = 0;
      At.Hdr.BasePointerOffset = 0;
      At.Range = Range;
      Add(At);
      break;
    }
    case Place::None:
      break;
    }
  }
  return Records;
}

/// The records of the calls of \p M inside the procedure at \p Entry, as
/// Microsoft's compiler has them behind all others there.
std::vector<CVSymbol> callRecords(const Program::Module &M, uint32_t Entry,
                                  llvm::BumpPtrAllocator &Allocator) {
  std::vector<CVSymbol> Records;
  const auto Add = [&](auto Symbol, uint32_t Offset, TypeIndex Type) {
    if (Offset < Entry || Offset - Entry >= 0x10)
      return;
    Symbol.CodeOffset = Offset;
    Symbol.Segment = 1;
    Symbol.Type = Type;
    Records.push_back(SymbolSerializer::writeOneSymbol(Symbol, Allocator,
                                                       CodeViewContainer::Pdb));
  };
  for (const auto &[Offset, Type] : M.Calls)
    Add(CallSiteInfoSym(SymbolRecordKind::CallSiteInfoSym), Offset, Type);
  for (const auto &[Offset, Type] : M.Allocations)
    Add(HeapAllocationSiteSym(SymbolRecordKind::HeapAllocationSiteSym), Offset,
        Type);
  return Records;
}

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
      std::vector<CVSymbol> Inside =
          parameterRecords(M.Parameters, Offset, Allocator);
      llvm::append_range(Inside, callRecords(M, Offset, Allocator));
      ProcSym Procedure(M.Local ? SymbolRecordKind::ProcSym
                                : SymbolRecordKind::GlobalProcSym);
      Procedure.Segment = 1;
      Procedure.CodeOffset = Offset;
      Procedure.CodeSize = 0x10;
      Procedure.FunctionType = Type;
      Procedure.Name = M.Name;
      Procedure.End = Added->getNextSymbolOffset() +
                      SymbolSerializer::writeOneSymbol(Procedure, Allocator,
                                                       CodeViewContainer::Pdb)
                          .length();
      for (const CVSymbol &Record : Inside)
        Procedure.End += Record.length();
      Add(Procedure);
      for (const CVSymbol &Record : Inside)
        Added->addSymbol(Record);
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

/// A type as `i32`, `u8`, `e32`, `p64`, `f32`, `void`, `v128`, or a record as
/// its bytes and how it passes: `12`, `8 by address`, `4 perhaps by address`.
std::string spelled(const TypeRef &Type) {
  if (!Type)
    return "?";
  const std::string Bits = std::to_string(Type->Size * 8);
  if (Type->IsEnum)
    return "e" + Bits;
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
  if (Signature.ReturnsObject)
    Text += " returning it";
  Text += Signature.InstanceMethod ? " object(" : " (";
  std::vector<std::string> Taken;
  for (const TypeRef &Type : Signature.Parameters)
    Taken.push_back(spelled(Type));
  if (Signature.Variadic)
    Taken.push_back("...");
  if (Signature.TakesFlag)
    Taken.push_back("flag");
  Text += llvm::join(Taken, ", ");
  return Text + (Signature.MayLackParameters ? ") at most" : ")");
}

/// The parameters of \p Function with their names.
std::string spelled(const FunctionSym &Function) {
  std::vector<std::string> Taken;
  for (const auto &[Name, Type] : Function.Params)
    Taken.push_back(spelled(Type) + (Name.empty() ? "" : " " + Name));
  return llvm::join(Taken, ", ");
}

/// What is stated at \p Offset of the section, each signature once.
std::vector<std::string> at(const ProcedureSignatures &Signatures,
                            uint32_t Offset) {
  std::vector<std::string> Found;
  for (const ProcedureSignatures::Place &Place : Signatures.Procedures)
    if (Place.Address == ImageBase + TextRVA + Offset)
      Found.push_back(spelled(Signatures.Distinct[Place.Signature]));
  llvm::sort(Found);
  Found.erase(llvm::unique(Found), Found.end());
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

TEST(PDBProcedureSignatures, RepeatedValueTypesAcrossIndexWords) {
  Program P;
  const TypeIndex First = P.constant(Int32);
  for (unsigned I = 1; I < 63; ++I)
    P.constant(Float32);
  const TypeIndex Last = P.constant(Int64);
  const TypeIndex Next = P.constant(Float64);
  ASSERT_EQ(Last.getIndex() - First.getIndex(), 63u);
  ASSERT_EQ(Next.getIndex() - First.getIndex(), 64u);
  P.add({{0x000, P.function(Next, {First, Last, Next, First})},
         {0x010, P.function(Last, {Next, First, First, Last})}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{"f64 (i32, i64, f64, i32)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"i64 (f64, i32, i32, i64)"});
  EXPECT_EQ(Read.Undescribed, 0u);
}

TEST(PDBProcedureSignatures, SharedArgumentListsAcrossIndexWords) {
  Program P;
  // Each function follows its argument list. Put the second list at the
  // end of the first word and the third in the next one.
  const TypeIndex First = P.function(Int32, {Float32});
  for (unsigned I = 2; I < 63; ++I)
    P.constant(Int32);
  const TypeIndex Second = P.function(Int64, {Int32, Float64});
  const TypeIndex Third = P.function(Void, {Int64});
  ASSERT_EQ(Second.getIndex() - First.getIndex(), 63u);
  ASSERT_EQ(Third.getIndex() - First.getIndex(), 65u);

  P.add({{0x000, First}, {0x010, Second}, {0x020, Third}});
  P.Modules.back().Calls = {{0x004, P.pointer(Third)},
                            {0x014, P.pointer(First)},
                            {0x024, P.pointer(Second)}};
  const auto Read = P.signatures();
  ASSERT_EQ(Read.Procedures.size(), 3u);
  ASSERT_EQ(Read.CallSites.size(), 3u);
  EXPECT_EQ(at(Read, 0x000), Stated{"i32 (f32)"});
  EXPECT_EQ(at(Read, 0x010), Stated{"i64 (i32, f64)"});
  EXPECT_EQ(at(Read, 0x020), Stated{"void (i64)"});
  EXPECT_EQ(Read.CallSites[0].Signature, Read.Procedures[2].Signature);
  EXPECT_EQ(Read.CallSites[1].Signature, Read.Procedures[0].Signature);
  EXPECT_EQ(Read.CallSites[2].Signature, Read.Procedures[1].Signature);
}

TEST(PDBProcedureSignatures, RepeatedUsesKeepTheirModuleAndAddress) {
  Program P;
  // Cross a byte boundary in the type index. Each type occurs both at
  // entries that can lack a parameter and at entries that cannot.
  std::vector<TypeIndex> Functions;
  for (unsigned I = 0; I < 137; ++I)
    Functions.push_back(P.function(I % 2 ? Int32 : Float64, {Int64}));
  P.add({});
  P.add({});
  P.Modules.back().Compiler = "clang version 23.1.2";
  P.Modules.back().Local = true;
  constexpr uint32_t Count = 512;
  for (uint32_t I = 0; I < Count; ++I)
    P.Modules[I % 2].Procedures.emplace_back(I * 0x10,
                                             Functions[I % Functions.size()]);

  const auto Read = P.signatures();
  EXPECT_EQ(Read.Undescribed, 0u);
  ASSERT_EQ(Read.Procedures.size(), Count);
  for (uint32_t I = 0; I < Count; ++I) {
    const auto &Entry = Read.Procedures[I];
    const size_t Index = I % Functions.size();
    EXPECT_EQ(Entry.Address, ImageBase + TextRVA + I * 0x10);
    EXPECT_EQ(Entry.Type, Functions[Index].getIndex());
    ASSERT_LT(Entry.Signature, Read.Distinct.size());
    std::string Expected = Index % 2 ? "i32 (i64)" : "f64 (i64)";
    if (I % 2)
      Expected += " at most";
    EXPECT_EQ(spelled(Read.Distinct[Entry.Signature]), Expected);
  }
}

TEST(PDBProcedureSignatures, IncompleteAndExtendedTypeRecords) {
  Program P;
  const TypeIndex Function = P.function(Int32, {Int64});
  const TypeIndex Method =
      P.method(Float64, P.pointer(P.forward("Vessel")), {Int32});
  const TypeIndex List = P.list({Int64});
  const auto Resize = [&](TypeIndex Type, bool Extend) {
    const auto Bytes = P.bytes(Type);
    std::vector<uint8_t> Copy(Bytes.begin(), Bytes.end());
    if (Extend)
      Copy.insert(Copy.end(), {0xf4, 0xf3, 0xf2, 0xf1});
    else
      Copy.resize(Copy.size() - sizeof(uint32_t));
    llvm::support::endian::write16le(
        Copy.data(), static_cast<uint16_t>(Copy.size() - sizeof(uint16_t)));
    return P.insert(Copy);
  };
  const auto Taking = [&](TypeIndex Arguments) {
    const auto Bytes = P.bytes(Function);
    std::vector<uint8_t> Copy(Bytes.begin(), Bytes.end());
    llvm::support::endian::write32le(
        Copy.data() + Copy.size() - sizeof(uint32_t), Arguments.getIndex());
    return P.insert(Copy);
  };
  // Even the adjustment following the argument list of a member function
  // must be present. Extra padding after a complete record is harmless.
  P.add({{0x000, Resize(Function, false)},
         {0x010, Resize(Method, false)},
         {0x020, Taking(Resize(List, false))},
         {0x030, Resize(Function, true)},
         {0x040, Resize(Method, true)},
         {0x050, Taking(Resize(List, true))}});
  const auto Read = P.signatures();
  EXPECT_EQ(at(Read, 0x000), Stated{});
  EXPECT_EQ(at(Read, 0x010), Stated{});
  EXPECT_EQ(at(Read, 0x020), Stated{});
  EXPECT_EQ(at(Read, 0x030), Stated{"i32 (i64)"});
  EXPECT_EQ(at(Read, 0x040), Stated{"f64 object(i32)"});
  EXPECT_EQ(at(Read, 0x050), Stated{"i32 (i64)"});
  EXPECT_EQ(Read.Undescribed, 3u);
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
  P.read([&](const PDBDebugContext &Context) {
    const ProcedureSignatures &Read = Context.procedureSignatures();
    EXPECT_EQ(at(Read, 0x000), Stated{"i32 object(i32)"});
    EXPECT_EQ(at(Read, 0x010), Stated{"i32 (i32)"});
    EXPECT_EQ(at(Read, 0x020), Stated{"void returning it object()"});
    EXPECT_EQ(at(Read, 0x030), Stated{"void returning it object(i64, flag)"});
    const auto Constructor =
        Context.resolveFunction(ImageBase + TextRVA + 0x030);
    ASSERT_TRUE(Constructor);
    EXPECT_EQ(spelled(*Constructor), "p64 this, i64, i32");
  });
}

TEST(PDBProcedureSignatures, RecordsNameAFlagNoTypeLists) {
  // Clang names the int that tells a constructor to construct the virtual
  // bases too, and a destructor to free its object, among the records of the
  // procedure alone.
  using Place = Program::Parameter::Place;
  Program P;
  const TypeIndex None;
  const TypeIndex This = P.pointer(P.forward("Widget"));
  const Program::Parameter Object = {"this", This, RegisterId::RCX};
  const Program::Parameter Kept = {"this", This, RegisterId::NONE,
                                   Place::Memory};
  const auto Flag = [](const char *Name, RegisterId Register) {
    return Program::Parameter{Name, Int32, Register,
                              Register == RegisterId::NONE ? Place::Memory
                                                           : Place::Entry};
  };
  const TypeIndex Destroys = P.method(Void, This, {});
  const TypeIndex Takes = P.method(Void, This, {Int32});
  const TypeIndex TakesTwo = P.method(Void, This, {Int32, Int64});
  struct Case {
    const char *What;
    TypeIndex Type;
    bool Local;
    std::vector<Program::Parameter> Parameters;
    const char *Expected;
    const char *Named;
  };
  const Case Cases[] = {
      {"a destructor's",
       Destroys,
       false,
       {Object, Flag("should_call_delete", RegisterId::EDX)},
       "void returning it object(flag)",
       "p64 this, i32 should_call_delete"},
      {"a constructor's",
       Takes,
       false,
       {Object,
        {"A", Int32, RegisterId::EDX},
        Flag("is_most_derived", RegisterId::R8D)},
       "void returning it object(i32, flag)",
       "p64 this, i32 A, i32 is_most_derived"},
      {"behind one nothing reads",
       TakesTwo,
       false,
       {Object,
        {"B", Int64, RegisterId::R8},
        Flag("is_most_derived", RegisterId::R9D)},
       "void returning it object(i32, i64, flag)",
       "p64 this, i32, i64 B, i32 is_most_derived"},
      {"before the arguments of any number",
       P.method(Void, This, {Int32, None}),
       false,
       {Object,
        Flag("is_most_derived", RegisterId::EDX),
        {"Count", Int32, RegisterId::R8D}},
       "void returning it object(i32, ..., flag)",
       "p64 this, i32 is_most_derived, i32 Count"},
      {"in memory",
       Takes,
       false,
       {Kept,
        {"A", Int32, RegisterId::NONE, Place::Memory},
        Flag("is_most_derived", RegisterId::NONE)},
       "void returning it object(i32, flag)",
       "p64 this, i32 A, i32 is_most_derived"},
      {"of a module's own constructor",
       Takes,
       true,
       {Object,
        {"A", Int32, RegisterId::EDX},
        Flag("is_most_derived", RegisterId::R8D)},
       "void returning it object(i32, flag)",
       "p64 this, i32 A, i32 is_most_derived"},
      {"behind one that is dropped",
       TakesTwo,
       true,
       {Object,
        {"B", Int64, RegisterId::RDX},
        Flag("is_most_derived", RegisterId::R8D)},
       "void object(i32, i64) at most",
       "p64 this, i64 B, i32 is_most_derived"},
      // The source may use the name too.
      {"a declared parameter",
       Takes,
       false,
       {Object, Flag("should_call_delete", RegisterId::EDX)},
       "void object(i32)",
       "p64 this, i32 should_call_delete"},
      {"a declared parameter before another",
       TakesTwo,
       false,
       {Object,
        Flag("is_most_derived", RegisterId::EDX),
        {"B", Int64, RegisterId::R8}},
       "void object(i32, i64)",
       "p64 this, i32 is_most_derived, i64 B"},
      {"a function's parameter",
       P.function(Void, {Int32}),
       false,
       {Flag("is_most_derived", RegisterId::ECX)},
       "void (i32)",
       "i32 is_most_derived"},
  };
  uint32_t Offset = 0;
  for (const Case &C : Cases) {
    Program::Module &M = P.Modules.emplace_back();
    M.Compiler = "clang version 23.1.2";
    M.Local = C.Local;
    M.Parameters = C.Parameters;
    M.Procedures = {{Offset, C.Type}};
    Offset += 0x20;
  }
  P.read([&](const PDBDebugContext &Context) {
    const ProcedureSignatures &Read = Context.procedureSignatures();
    for (size_t I = 0; I < std::size(Cases); ++I) {
      SCOPED_TRACE(Cases[I].What);
      const uint32_t At = static_cast<uint32_t>(I * 0x20);
      EXPECT_EQ(at(Read, At), Stated{Cases[I].Expected});
      const auto Function = Context.resolveFunction(ImageBase + TextRVA + At);
      ASSERT_TRUE(Function);
      EXPECT_EQ(spelled(*Function), Cases[I].Named);
      const auto Call = Context.resolveCallSignature(ImageBase + TextRVA + At);
      EXPECT_EQ(Call.has_value(),
                !llvm::StringRef(Cases[I].Expected).ends_with(" at most"));
      if (Call)
        EXPECT_EQ(Call->Params.size(), Function->Params.size());
    }
  });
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

// What copies or moves a small class, or a class it holds, may do more than
// copy its bytes, and then a call passes the address of a copy.
TEST(PDBProcedureSignatures, SmallClassesPassAsTheirMembersLetThem) {
  Program P;
  std::vector<std::pair<std::string, std::string>> Expected;
  std::vector<std::pair<uint32_t, TypeIndex>> Procedures;
  using Add = std::function<void(Program::Members &, llvm::StringRef, TypeIndex,
                                 TypeIndex)>;
  const auto Built = ClassOptions::HasConstructorOrDestructor;
  // A class with a constructor that takes a number and what Fill adds.
  const auto Class = [&](llvm::StringRef Name, llvm::StringRef Own,
                         uint64_t Bytes, const Add &Fill) {
    const TypeIndex Self = P.forward(Name), This = P.pointer(Self);
    Program::Members Members;
    Members.Methods.push_back(
        {Own.str(),
         {P.method(Void, This, {Int32}, FunctionOptions::Constructor)}});
    if (Fill)
      Fill(Members, Own, Self, This);
    P.record(Name, Bytes, Built, P.members(Members));
    return Self;
  };
  const auto Expect = [&](llvm::StringRef Name, TypeIndex Type,
                          llvm::StringRef Passes) {
    Expected.emplace_back(Name.str(), ("void (" + Passes + ")").str());
    Procedures.emplace_back(0x10 * static_cast<uint32_t>(Procedures.size()),
                            P.function(Void, {Type}));
  };
  const auto Takes = [&](PointerMode Mode, bool Constant, TypeIndex Self,
                         TypeIndex This, FunctionOptions Options) {
    return P.method(Void, This,
                    {P.reference(Constant ? P.constant(Self) : Self, Mode)},
                    Options);
  };
  constexpr auto Constructor = FunctionOptions::Constructor;
  constexpr auto LValue = PointerMode::LValueReference;
  constexpr auto RValue = PointerMode::RValueReference;
  const Add Copied = [&](Program::Members &M, llvm::StringRef Own,
                         TypeIndex Self, TypeIndex This) {
    M.Methods[0] = {
        Own.str(),
        {M.Methods[0].second[0], Takes(LValue, true, Self, This, Constructor)}};
  };
  const Add Moved = [&](Program::Members &M, llvm::StringRef Own,
                        TypeIndex Self, TypeIndex This) {
    M.Methods.push_back(
        {Own.str(), {Takes(RValue, false, Self, This, Constructor)}});
  };
  const auto Assigned = [&](PointerMode Mode) -> Add {
    return [&, Mode](Program::Members &M, llvm::StringRef, TypeIndex Self,
                     TypeIndex This) {
      M.Methods.push_back(
          {"operator=",
           {Takes(Mode, Mode == LValue, Self, This, FunctionOptions::None)}});
    };
  };
  const auto Holding = [&](std::vector<TypeIndex> Bases,
                           std::vector<TypeIndex> Data) -> Add {
    return [=](Program::Members &M, llvm::StringRef, TypeIndex, TypeIndex) {
      M.Bases = Bases;
      M.Data = Data;
    };
  };
  const llvm::StringRef Unclear = " perhaps by address";
  const auto Four = [&](llvm::StringRef Name, const Add &Fill, bool Clear) {
    const TypeIndex Self = Class(Name, Name, 4, Fill);
    Expect(Name, Self, ("4" + (Clear ? "" : Unclear)).str());
    return Self;
  };

  const TypeIndex Plain = Four("Plain", nullptr, true);
  const TypeIndex Copies = Four("Copies", Copied, false);
  Four("Moves", Moved, false);
  Four("Assigns", Assigned(LValue), true);
  Four("MoveAssigns", Assigned(RValue), false);
  // From another class it is no copy.
  Four(
      "Converts",
      [&](Program::Members &M, llvm::StringRef Own, TypeIndex, TypeIndex This) {
        M.Methods.push_back(
            {Own.str(), {Takes(LValue, true, Plain, This, Constructor)}});
      },
      true);
  // Compilers name a template's constructors with its arguments or without.
  Expect("scope::Box<scope::Plain>",
         Class("scope::Box<scope::Plain>", "Box", 2, Copied),
         "2 perhaps by address");
  Expect("scope::Bin<scope::Plain>",
         Class("scope::Bin<scope::Plain>", "Bin<scope::Plain>", 2, Copied),
         "2 perhaps by address");
  // Every lambda expression's class lists the constructor that moves it.
  Expect("scope::<lambda_1>",
         Class("scope::<lambda_1>", "<lambda_1>", 1, Moved), "1");

  // The copies of what it holds are part of its own.
  Four("HoldsPlain", Holding({}, {P.constant(Plain), Int32}), true);
  Four("HoldsCopies", Holding({}, {Int32, Copies}), false);
  Four("HoldsArray", Holding({}, {P.array(P.constant(Copies), 4)}), false);
  const TypeIndex Based = Four("BasedOnPlain", Holding({Plain}, {}), true);
  const TypeIndex Apart = Four("BasedOnCopies", Holding({Copies}, {}), false);
  Four("HoldsBased", Holding({}, {Based}), true);
  Four("HoldsApart", Holding({}, {Apart}), false);
  Four("HoldsNoDefinition", Holding({}, {P.forward("Nowhere")}), false);

  // One module had a use for the copy constructor its compiler made.
  const TypeIndex Twice = Four("Twice", nullptr, false);
  (void)Twice;
  Class("Twice", "Twice", 4, Copied);

  // A register holds either whole, and a class that lists nothing of itself
  // does not tell.
  Expect("Wide", Class("Wide", "Wide", 8, nullptr), "8 perhaps by address");
  P.record("Bare", 4, Built);
  Expect("Bare", P.forward("Bare"), "4 perhaps by address");

  P.Modules.push_back({});
  P.Modules.back().Procedures = Procedures;
  const auto Read = P.signatures();
  for (size_t I = 0; I < Expected.size(); ++I)
    EXPECT_EQ(at(Read, Procedures[I].first), Stated{Expected[I].second})
        << Expected[I].first;
  EXPECT_EQ(Read.Undescribed, 0u);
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

TEST(PDBFunctionType, AHandlersRecordsNameWhatItsFunctionHas) {
  // The handler of a function's exceptions is a procedure of no type, and
  // finds the function's parameters in the function's frame. Where records of
  // such a procedure name its own registers, they are what it takes.
  using Place = Program::Parameter::Place;
  Program P;
  const auto Add = [&](uint32_t Entry,
                       std::vector<Program::Parameter> Parameters) {
    P.add({{Entry, TypeIndex()}});
    P.Modules.back().Parameters = std::move(Parameters);
  };
  Add(0x000, {{"Count", Int32, RegisterId::RBP, Place::Address},
              {"Rest", Int64, RegisterId::RBP, Place::Address}});
  Add(0x100,
      {{"Count", Int32, RegisterId::ECX}, {"Rest", Int64, RegisterId::RDX}});
  P.read([](const PDBDebugContext &Context) {
    const auto Handler = Context.resolveFunction(ImageBase + TextRVA);
    ASSERT_TRUE(Handler.has_value());
    EXPECT_EQ(Handler->Name, "procedure");
    EXPECT_TRUE(Handler->Params.empty());
    const auto Own = Context.resolveFunction(ImageBase + TextRVA + 0x100);
    ASSERT_TRUE(Own.has_value());
    ASSERT_EQ(Own->Params.size(), 2u);
    EXPECT_EQ(Own->Params[0].first, "Count");
    EXPECT_EQ(Own->Params[1].first, "Rest");
  });
}

// A declaration without a unique name takes the first matching definition
// in the type stream. Without the index it stays incomplete, while a direct
// reference to a definition still carries its size.
TEST(PDBFunctionType, ResolvesAForwardRecordOnlyWithItsTypeIndex) {
  for (bool Unindexed : {false, true}) {
    SCOPED_TRACE(Unindexed);
    Program P;
    const TypeIndex Declared = P.named(TypeRecordKind::Struct, "Ticket", 0,
                                       ClassOptions::ForwardReference);
    P.record("Ticket", 16);
    const TypeIndex Other = P.named(TypeRecordKind::Struct, "Ticket", 32);
    P.add({{0x000, P.function(Declared, {})}, {0x010, P.function(Other, {})}});
    P.read(
        [&](const PDBDebugContext &Context) {
          const auto ViaName = Context.resolveFunction(ImageBase + TextRVA);
          const auto Direct =
              Context.resolveFunction(ImageBase + TextRVA + 0x10);
          ASSERT_TRUE(ViaName && ViaName->ReturnType);
          ASSERT_TRUE(Direct && Direct->ReturnType);
          EXPECT_EQ(ViaName->ReturnType->SourceName, "Ticket");
          EXPECT_EQ(ViaName->ReturnType->Size, Unindexed ? 0u : 16u);
          EXPECT_EQ(Direct->ReturnType->Size, 32u);
        },
        Unindexed);
  }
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

TEST(PDBProcedureSignatures, ALocalProcedureMayLackParameters) {
  // The type of a procedure only its module calls lists every parameter,
  // also ones its compiler dropped.  Microsoft's drops none; for another's,
  // the records inside the procedure tell where each parameter is.
  using Place = Program::Parameter::Place;
  const TypeIndex Three[] = {Int32, Float64, Int64};
  const Stated All = {"i32 (i32, f64, i64)"};
  const Stated Fewer = {"i32 (i32, f64, i64) at most"};
  const std::vector<Program::Parameter> Whole = {
      {"A", Int32, RegisterId::ECX},
      {"B", Float64, RegisterId::XMM1},
      {"C", Int64, RegisterId::R8}};
  const std::vector<Program::Parameter> Dropped = {
      {"A", Int32, RegisterId::ECX}, {"C", Int64, RegisterId::RDX}};
  const std::vector<Program::Parameter> Unread = {{"A", Int32, RegisterId::ECX},
                                                  {"C", Int64, RegisterId::R8}};
  const std::vector<Program::Parameter> Reused = {
      {"A", Int32, RegisterId::ECX, Place::Later},
      {"B", Float64, RegisterId::XMM0},
      {"C", Int64, RegisterId::RDX}};
  const std::vector<Program::Parameter> Unoptimized = {
      {"A", Int32, RegisterId::NONE, Place::Memory},
      {"B", Float64, RegisterId::NONE, Place::Memory},
      {"C", Int64, RegisterId::NONE, Place::Memory}};
  struct Case {
    const char *Compiler;
    bool Local;
    std::vector<Program::Parameter> Parameters;
    const Stated &Expected;
  };
  const Case Cases[] = {{"clang version 23.1.2", true, Whole, All},
                        {"clang version 23.1.2", true, Unoptimized, All},
                        {"clang version 23.1.2", true, {}, Fewer},
                        {"clang version 23.1.2", true, Dropped, Fewer},
                        {"clang version 23.1.2", true, Unread, Fewer},
                        {"clang version 23.1.2", true, Reused, Fewer},
                        {"clang version 23.1.2", false, Dropped, All},
                        {"Microsoft (R) Optimizing Compiler", true, {}, All}};
  Program P;
  const TypeIndex Type = P.function(Int32, Three);
  uint32_t Offset = 0;
  for (const Case &C : Cases) {
    Program::Module &M = P.Modules.emplace_back();
    M.Compiler = C.Compiler;
    M.Local = C.Local;
    M.Parameters = C.Parameters;
    M.Procedures = {{Offset, Type}};
    Offset += 0x20;
  }
  // Another function of the same code may be sure of its own.
  const uint32_t Shared = Offset;
  P.Modules.push_back(P.Modules[2]);
  P.Modules.back().Procedures = {{Shared, Type}};
  P.add({{Shared, P.function(Int32, {Int32, Float64})}});
  P.read([&](const PDBDebugContext &Context) {
    const ProcedureSignatures &Read = Context.procedureSignatures();
    for (size_t I = 0; I < std::size(Cases); ++I) {
      SCOPED_TRACE(I);
      const uint32_t At = static_cast<uint32_t>(I * 0x20);
      EXPECT_EQ(at(Read, At), Cases[I].Expected);
      // A call is told only what is certain.
      EXPECT_EQ(
          Context.resolveCallSignature(ImageBase + TextRVA + At).has_value(),
          &Cases[I].Expected == &All);
    }
    const auto Call =
        Context.resolveCallSignature(ImageBase + TextRVA + Shared);
    ASSERT_TRUE(Call);
    EXPECT_EQ(Call->Params.size(), 2u);
  });
}

TEST(PDBFunctionType, RecordsTellWhichParametersTheCodeHas) {
  using Place = Program::Parameter::Place;
  Program P;
  const TypeIndex Address = P.pointer(Void);
  const TypeIndex Two = P.record("Two", 8), Big = P.record("Big", 32);
  const TypeIndex Own = P.pointer(P.record("Own", 4));
  struct Case {
    const char *What;
    TypeIndex Type;
    bool Local;
    std::vector<Program::Parameter> Parameters;
    const char *Expected;
  };
  const TypeIndex Three = P.function(Int32, {Int32, Float64, Int64});
  const TypeIndex Called = P.function(Int32, {Address, Int32, Int64});
  const TypeIndex Method = P.method(Int32, Own, {Int32, Int64});
  const TypeIndex Makes = P.function(Big, {Int32, Int64});
  const Case Cases[] = {
      {"all of them",
       Three,
       true,
       {{"A", Int32, RegisterId::ECX},
        {"B", Float64, RegisterId::XMM1},
        {"C", Int64, RegisterId::R8}},
       "i32 A, f64 B, i64 C"},
      {"the first dropped",
       Three,
       true,
       {{"B", Float64, RegisterId::XMM0}, {"C", Int64, RegisterId::RDX}},
       "f64 B, i64 C"},
      {"the middle dropped",
       Three,
       true,
       {{"A", Int32, RegisterId::ECX}, {"C", Int64, RegisterId::RDX}},
       "i32 A, i64 C"},
      {"the last dropped",
       Three,
       true,
       {{"A", Int32, RegisterId::ECX}, {"B", Float64, RegisterId::XMM1}},
       "i32 A, f64 B"},
      {"the first one's variable used again",
       Three,
       true,
       {{"A", Int32, RegisterId::EBX, Place::Later},
        {"B", Float64, RegisterId::XMM0},
        {"C", Int64, RegisterId::RDX}},
       "f64 B, i64 C"},
      {"a record in memory",
       Three,
       true,
       {{"B", Float64, RegisterId::NONE, Place::Memory},
        {"C", Int64, RegisterId::RDX}},
       "f64 B, i64 C"},
      {"none left", Three, true, {}, ""},
      {"one of a record's members first",
       P.function(Int32, {Int32, Two, Int64}),
       true,
       {{"T", Two, RegisterId::ECX, Place::Split},
        {"C", Int64, RegisterId::RDX}},
       "8 perhaps by address T, i64 C"},
      {"a record by address",
       P.function(Int32, {Int32, Big, Int64}),
       true,
       {{"T", Big, RegisterId::RCX, Place::Address},
        {"C", Int64, RegisterId::RDX}},
       "32 perhaps by address T, i64 C"},
      {"the object dropped",
       Method,
       true,
       {{"B", Int64, RegisterId::RCX}},
       "i64 B"},
      {"a method's parameter dropped",
       Method,
       true,
       {{"this", Own, RegisterId::RCX}, {"B", Int64, RegisterId::RDX}},
       "p64 this, i64 B"},
      {"behind the result's address",
       Makes,
       true,
       {{"B", Int64, RegisterId::RDX}},
       "i64 B"},
      {"past the registers",
       P.function(Int32, {Int32, Int32, Int32, Int32, Int32, Int32}),
       true,
       {{"B", Int32, RegisterId::ECX},
        {"C", Int32, RegisterId::EDX},
        {"D", Int32, RegisterId::R8D},
        {"E", Int32, RegisterId::R9D},
        {"F", Int32, RegisterId::NONE, Place::Memory}},
       "i32 B, i32 C, i32 D, i32 E, i32 F"},
      // One that is called through a pointer keeps those nothing reads.
      {"the first unread",
       Called,
       true,
       {{"B", Int32, RegisterId::EDX}, {"C", Int64, RegisterId::R8}},
       "p64, i32 B, i64 C"},
      {"the middle unread",
       Called,
       true,
       {{"A", Address, RegisterId::RCX}, {"C", Int64, RegisterId::R8}},
       "p64 A, i64, i64 C"},
      // What a pointer addressed passes instead, and the others moved.
      {"a place of another type",
       P.function(Int32, {Int32, Address, Int64}),
       true,
       {{"C", Int64, RegisterId::RDX}},
       "its own way"},
      // Every other unit's callers pass them all.
      {"the first unread by all",
       Three,
       false,
       {{"B", Float64, RegisterId::XMM1}, {"C", Int64, RegisterId::R8}},
       "i32, f64 B, i64 C"},
      {"the middle unread by all",
       Called,
       false,
       {{"A", Address, RegisterId::RCX}, {"C", Int64, RegisterId::R8}},
       "p64 A, i32, i64 C"},
      {"unread behind the object",
       Method,
       false,
       {{"this", Own, RegisterId::RCX}, {"B", Int64, RegisterId::R8}},
       "p64 this, i32, i64 B"},
      {"unread behind the result's address",
       Makes,
       false,
       {{"B", Int64, RegisterId::R8}},
       "i32, i64 B"},
      {"no place told",
       Three,
       false,
       {{"A", Int32, RegisterId::NONE, Place::None},
        {"B", Float64, RegisterId::NONE, Place::None}},
       "i32 A, f64 B, i64"},
  };
  uint32_t Offset = 0;
  for (const Case &C : Cases) {
    Program::Module &M = P.Modules.emplace_back();
    M.Compiler = "clang version 23.1.2";
    M.Local = C.Local;
    M.Parameters = C.Parameters;
    M.Procedures = {{Offset, C.Type}};
    Offset += 0x20;
  }
  P.read([&](const PDBDebugContext &Context) {
    Offset = 0;
    for (const Case &C : Cases) {
      SCOPED_TRACE(C.What);
      const auto Function =
          Context.resolveFunction(ImageBase + TextRVA + Offset);
      Offset += 0x20;
      ASSERT_TRUE(Function);
      EXPECT_EQ(Function->PlatformConvention ? spelled(*Function)
                                             : "its own way",
                C.Expected);
    }
  });
}

TEST(PDBFunctionType, RecordsTellHowASmallClassArrives) {
  using Place = Program::Parameter::Place;
  const std::string Microsoft = "Microsoft (R) Optimizing Compiler";
  const std::string Clang = "clang version 23.1.2";
  Program P;
  const TypeIndex Two = P.record("Two", 8), Big = P.record("Big", 32);
  const TypeIndex Other = P.record("Other", 8);
  const TypeIndex First = P.function(Int32, {Two, Int32});
  const TypeIndex Fifth = P.function(Int32, {Int32, Int32, Int32, Int32, Two});
  struct Case {
    const char *What;
    std::string Compiler;
    TypeIndex Type;
    /// Of the class.
    Program::Parameter Parameter;
    const char *Expected;
  };
  const Case Cases[] = {
      // Microsoft's compiler gives one that passes by address a pointer type.
      {"its address",
       Microsoft,
       First,
       {"T", P.pointer(Two), RegisterId::RCX},
       "8 by address"},
      {"its bytes", Microsoft, First, {"T", Two, RegisterId::RCX}, "8"},
      {"its address on the stack",
       Microsoft,
       Fifth,
       {"T", P.pointer(Two), RegisterId::NONE, Place::Memory},
       "8 by address"},
      {"its bytes on the stack",
       Microsoft,
       Fifth,
       {"T", Two, RegisterId::NONE, Place::Memory},
       "8"},
      {"another's address",
       Microsoft,
       First,
       {"T", P.pointer(Other), RegisterId::RCX},
       "8 perhaps by address"},
      // Clang tells the two apart by what the register does.
      {"where the register points",
       Clang,
       First,
       {"T", Two, RegisterId::RCX, Place::Address},
       "8 by address"},
      {"what the register holds",
       Clang,
       First,
       {"T", Two, RegisterId::RCX},
       "8"},
      {"only that it is in memory",
       Clang,
       First,
       {"T", Two, RegisterId::NONE, Place::Memory},
       "8 perhaps by address"},
      // Its size already says how a larger one passes.
      {"a larger one",
       Microsoft,
       P.function(Int32, {Big, Int32}),
       {"T", P.pointer(Big), RegisterId::RCX},
       "32 perhaps by address"},
  };
  uint32_t Offset = 0;
  for (const Case &C : Cases) {
    Program::Module &M = P.Modules.emplace_back();
    M.Compiler = C.Compiler;
    if (C.Type == Fifth)
      for (const auto &[Name, Register] :
           {std::pair("A", RegisterId::ECX), std::pair("B", RegisterId::EDX),
            std::pair("C", RegisterId::R8D), std::pair("D", RegisterId::R9D)})
        M.Parameters.push_back({Name, Int32, Register});
    M.Parameters.push_back(C.Parameter);
    M.Procedures = {{Offset, C.Type}};
    Offset += 0x20;
  }
  P.read([&](const PDBDebugContext &Context) {
    Offset = 0;
    for (const Case &C : Cases) {
      SCOPED_TRACE(C.What);
      const auto Function =
          Context.resolveFunction(ImageBase + TextRVA + Offset);
      Offset += 0x20;
      ASSERT_TRUE(Function);
      const size_t Index = C.Type == Fifth ? 4 : 0;
      ASSERT_LT(Index, Function->Params.size());
      const auto &[Name, Type] = Function->Params[Index];
      EXPECT_EQ(Name, "T");
      EXPECT_EQ(spelled(Type), C.Expected);
      // It is the record that the function's type names, with its members.
      if (Type && Type->Kind == NdTypeKind::Struct)
        EXPECT_EQ(Type->SourceName, Type->Size == 8 ? "Two" : "Big");
    }
  });
}

/// What \p Type is, with the members of its record and of what it points to
/// as a reader sees them that asks for them.
std::string shape(const PDBDebugContext &Context, const TypeRef &Type,
                  unsigned Depth = 0) {
  if (!Type)
    return "nothing";
  switch (Type->Kind) {
  case NdTypeKind::Void:
    return "void";
  case NdTypeKind::Int:
    return "int" + std::to_string(Type->Size);
  case NdTypeKind::Ptr:
    return shape(Context, Type->Pointee, Depth + 1) + "*";
  case NdTypeKind::Array:
    return shape(Context, Type->ElemType, Depth) + "[" +
           std::to_string(Type->ArrayCount) + "]";
  case NdTypeKind::Func: {
    std::string Text = shape(Context, Type->RetType, Depth) + "(";
    for (const TypeRef &Param : Type->ParamTypes)
      Text += shape(Context, Param, Depth) + ";";
    return Text + ")";
  }
  case NdTypeKind::Struct: {
    std::string Text = Type->SourceName + std::to_string(Type->Size);
    if (Depth > 1)
      return Text;
    if (Depth)
      Context.completeType(Type);
    Text += "{";
    for (size_t I = 0; I < Type->FieldDisplayNames.size(); ++I)
      Text += Type->FieldDisplayNames[I] + ":" +
              shape(Context, Type->FieldDisplayTypes[I], Depth + 1) + ";";
    return Text + "}";
  }
  default:
    return "?";
  }
}

std::string shape(const PDBDebugContext &Context, TypeIndex Type) {
  const auto Found = Context.resolveType(Type.getIndex());
  return Found ? shape(Context, Found->Type) : "nothing";
}

TEST(PDBTypes, WhatOneIsDoesNotDependOnWhatWasReadBefore) {
  Program P;
  // One that points to itself, as another type names it before its members
  // are known, and every way a type leads to it.
  const TypeIndex Later = P.forward("Node");
  const TypeIndex Next = P.pointer(Later);
  const TypeIndex Node =
      P.record("Node", 8, ClassOptions::None, P.members({{}, {Next}, {}}));
  const TypeIndex Row = P.array(Node, 32);
  const std::vector<std::pair<const char *, TypeIndex>> Types = {
      {"its name", Later},
      {"a pointer to its name", Next},
      {"itself", Node},
      {"a pointer to it", P.pointer(Node)},
      {"a constant one", P.constant(Later)},
      {"several", Row},
      {"a pointer to several", P.pointer(Row)},
      {"one that holds it",
       P.record("Holder", 8, ClassOptions::None, P.members({{}, {Later}, {}}))},
      {"one that is it", P.record("Derived", 8, ClassOptions::None,
                                  P.members({{Later}, {}, {}}))},
      {"what takes it", P.function(Later, {Node, Next, Int32})},
      {"a pointer to what takes it", P.pointer(P.function(Void, {Node}))},
  };
  std::vector<std::string> Alone;
  for (const auto &[What, Type] : Types)
    P.read([&](const PDBDebugContext &Context) {
      Alone.push_back(shape(Context, Type));
    });
  ASSERT_EQ(Alone.size(), Types.size());
  const std::string Whole = "Node8{held:Node8*;}";
  EXPECT_EQ(Alone[0], Whole);
  EXPECT_EQ(Alone[1], Whole + "*");
  EXPECT_EQ(Alone[2], Whole);
  EXPECT_EQ(Alone[3], Whole + "*");
  EXPECT_EQ(Alone[4], Whole);
  EXPECT_EQ(Alone[5], Whole + "[4]");
  EXPECT_EQ(Alone[6], Whole + "[4]*");
  EXPECT_EQ(Alone[7], "Holder8{held:" + Whole + ";}");
  EXPECT_EQ(Alone[8], "Derived8{held:Node8*;}");
  EXPECT_EQ(Alone[9], Whole + "(" + Whole + ";" + Whole + "*;int4;)");
  EXPECT_EQ(Alone[10], "void(" + Whole + ";)*");
  for (const auto &[Before, First] : Types)
    P.read([&](const PDBDebugContext &Context) {
      shape(Context, First);
      for (size_t I = 0; I < Types.size(); ++I)
        EXPECT_EQ(shape(Context, Types[I].second), Alone[I])
            << Types[I].first << " after " << Before;
    });
}

TEST(PDBTypes, EveryThreadGetsWholeTypes) {
  Program P;
  // A ring in which each points to the next, which one thread reads while
  // another asks for the same types from another place on.
  constexpr size_t Count = 64, Threads = 8;
  const auto Name = [](size_t I) { return "Link" + std::to_string(I); };
  std::vector<TypeIndex> Next, Types;
  for (size_t I = 0; I < Count; ++I)
    Next.push_back(P.pointer(P.forward(Name((I + 1) % Count))));
  for (size_t I = 0; I < Count; ++I)
    Types.push_back(P.record(Name(I), 8, ClassOptions::None,
                             P.members({{}, {Next[I]}, {}})));
  llvm::append_range(Types, Next);
  P.read([&](const PDBDebugContext &Context) {
    std::vector<std::vector<std::string>> Seen(Threads);
    std::vector<std::thread> Readers;
    for (size_t T = 0; T < Threads; ++T)
      Readers.emplace_back([&, T] {
        for (size_t I = 0; I < Types.size(); ++I)
          Seen[T].push_back(shape(
              Context, Types[(I + T * Types.size() / Threads) % Types.size()]));
      });
    for (std::thread &Reader : Readers)
      Reader.join();
    for (size_t T = 0; T < Threads; ++T)
      for (size_t I = 0; I < Types.size(); ++I) {
        const size_t Which = (I + T * Types.size() / Threads) % Types.size();
        const size_t At = Which < Count ? Which : (Which + 1) % Count;
        EXPECT_EQ(Seen[T][I], Name(At) + "8{held:" + Name((At + 1) % Count) +
                                  "8*;}" + (Which < Count ? "" : "*"))
            << "thread " << T;
      }
  });
}

TEST(PDBTypes, RecordsNestedWithoutEndAreReadStepByStep) {
  Program P;
  TypeIndex Inner = P.record("Core", 8);
  for (size_t I = 0; I < 50000; ++I)
    Inner =
        P.record("Shell", 8, ClassOptions::None, P.members({{}, {Inner}, {}}));
  P.read([&](const PDBDebugContext &Context) {
    const auto Found = Context.resolveType(Inner.getIndex());
    ASSERT_TRUE(Found);
    // As deep as anyone asks, each has its member.
    TypeRef Type = Found->Type;
    for (size_t I = 0; I < 1000; ++I) {
      Context.completeType(Type);
      ASSERT_EQ(Type->FieldDisplayTypes.size(), 1u) << I;
      Type = Type->FieldDisplayTypes.front();
      ASSERT_TRUE(Type) << I;
      EXPECT_EQ(Type->SourceName, "Shell") << I;
    }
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
  // Each type stated there is kept, once, also where one signature is both's.
  EXPECT_EQ(Read.Procedures.size(), 4u);
}

TEST(PDBProcedureSignatures, FoldedPlacesKeepAllDistinctTypesInOrder) {
  Program P;
  const TypeIndex First = P.function(Void, {Int32});
  const TypeIndex Other = P.function(Int32, {});
  const TypeIndex Same = P.function(Void, {P.constant(Int32)});
  // Each address carries two types with the same signature, another
  // signature and one repeated type. Type order differs from signature order.
  P.add({});
  auto &Entries = P.Modules.back().Procedures;
  constexpr uint32_t Count = 128;
  for (uint32_t I = 0; I < Count; ++I) {
    const uint32_t Offset = (Count - I - 1) * 0x10;
    for (const auto T : {Other, I % 2 ? Same : First, First, Same})
      Entries.emplace_back(Offset, T);
  }

  const auto Read = P.signatures();
  ASSERT_EQ(Read.Procedures.size(), Count * 3);
  ASSERT_EQ(Read.Distinct.size(), 2u);
  EXPECT_TRUE(std::is_sorted(Read.Procedures.begin(), Read.Procedures.end()));
  const std::set<uint32_t> Expected = {First.getIndex(), Other.getIndex(),
                                       Same.getIndex()};
  for (uint32_t I = 0; I < Count; ++I) {
    std::set<uint32_t> Types;
    for (size_t J = 0; J < Expected.size(); ++J) {
      const auto &Entry = Read.Procedures[I * Expected.size() + J];
      EXPECT_EQ(Entry.Address, ImageBase + TextRVA + I * 0x10);
      ASSERT_LT(Entry.Signature, Read.Distinct.size());
      EXPECT_EQ(spelled(Read.Distinct[Entry.Signature]),
                Entry.Type == Other.getIndex() ? "i32 ()" : "void (i32)");
      Types.insert(Entry.Type);
    }
    EXPECT_EQ(Types, Expected);
  }
}

TEST(PDBProcedureSignatures, CallsAndEntriesShareTypesButKeepTheirPlaces) {
  Program P;
  const TypeIndex Called = P.function(Int32, {Int64});
  const TypeIndex Shared = P.function(Void, {Float32});
  const TypeIndex Entry = P.function(Float64, {});
  const TypeIndex Missing = P.list({});
  P.add({{0x030, Entry},
         {0x000, Shared},
         {0x010, Missing},
         {0x020, Missing},
         {0x040, Shared}});
  P.Modules.back().Calls = {
      {0x034, Shared}, {0x002, Called}, {0x008, Missing}, {0x034, Shared}};
  for (bool Unindexed : {false, true}) {
    const auto Read = P.signatures(Unindexed);
    // Count every undescribed procedure, including repeated types. A
    // missing call type says nothing about the number of procedures.
    EXPECT_EQ(Read.Undescribed, 2u);
    ASSERT_EQ(Read.Distinct.size(), 3u);
    ASSERT_EQ(Read.Procedures.size(), 3u);
    EXPECT_EQ(at(Read, 0x000), Stated{"void (f32)"});
    EXPECT_EQ(at(Read, 0x030), Stated{"f64 ()"});
    EXPECT_EQ(at(Read, 0x040), Stated{"void (f32)"});

    ASSERT_EQ(Read.CallSites.size(), 2u);
    const auto &First = Read.CallSites.front();
    EXPECT_EQ(First.Address, ImageBase + TextRVA + 0x002);
    EXPECT_EQ(First.Type, Called.getIndex());
    ASSERT_LT(First.Signature, Read.Distinct.size());
    EXPECT_EQ(spelled(Read.Distinct[First.Signature]), "i32 (i64)");
    const auto &Last = Read.CallSites.back();
    EXPECT_EQ(Last.Address, ImageBase + TextRVA + 0x034);
    EXPECT_EQ(Last.Type, Shared.getIndex());
    EXPECT_EQ(Last.Signature, Read.Procedures.front().Signature);
    EXPECT_EQ(Last.Signature, Read.Procedures.back().Signature);
  }
}

TEST(PDBTypes, AReaderCanSeekAfterASplitRecordAndAFailedWalk) {
  using pdb_loader_detail::PDBTypeStream;
  Program P;
  P.add({});
  const auto First = P.list({Int32});
  const auto Second = P.list({Int64, Float64});
  // Larger than a file block. Reading it again rewrites the reader's copy.
  const auto Split = P.list(std::vector<TypeIndex>(1500, Bool8));
  const auto Next = P.list({Float32});
  for (unsigned I = 0; I != 64; ++I)
    P.record(std::string(256, 't') + std::to_string(I), I + 1);
  const auto Last = P.list({Int32, Float32});

  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("type-reader", "pdb", Path));
  llvm::FileRemover Remove(Path);
  ASSERT_FALSE(llvm::errorToBool(P.write(Path.str().str(), GUID{})));
  for (const bool Damaged : {false, true}) {
    std::unique_ptr<llvm::pdb::IPDBSession> Session;
    ASSERT_FALSE(llvm::errorToBool(llvm::pdb::loadDataForPDB(
        llvm::pdb::PDB_ReaderType::Native, Path, Session)));
    const auto &File =
        static_cast<llvm::pdb::NativeSession &>(*Session).getPDBFile();
    const uint64_t Start =
        uint64_t(File.getStreamBlockList(llvm::pdb::StreamTPI)[0]) *
        File.getBlockSize();
    {
      PDBTypeStream Stream(File, llvm::pdb::StreamTPI);
      PDBTypeStream::Reader Read(Stream);
      const auto Check = [&](TypeIndex T) {
        const auto Record = Read.find(T);
        ASSERT_TRUE(Record);
        EXPECT_EQ(Record->data(), P.bytes(T));
      };
      Check(First);
      if (Damaged) {
        EXPECT_FALSE(Read.find(Split));
        Check(First);
        EXPECT_FALSE(Read.find(Second));
      } else {
        for (auto T : {Split, Split, Next, Second, First, Second, Split, Next})
          Check(T);
      }
      // Its run starts beyond the damage. The run index still locates it.
      Check(Last);
      EXPECT_FALSE(Read.find(Int32));
      Check(First);
    }
    if (Damaged)
      break;
    Session.reset();
    // Leave the run index intact but give the second record no payload.
    std::fstream Out(Path.str().str(),
                     std::ios::binary | std::ios::in | std::ios::out);
    Out.seekp(static_cast<std::streamoff>(
        Start + sizeof(llvm::pdb::TpiStreamHeader) + P.bytes(First).size()));
    Out.write("\0\0", 2);
    Out.close();
    ASSERT_TRUE(Out.good());
  }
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
      EXPECT_EQ(spelled(Read.Distinct[Read.Procedures[I].Signature]),
                Expected[I]);
  }
}

/// What a call passes and what comes back, with the argument that is.
std::string spelled(const std::optional<FunctionSym> &Call) {
  if (!Call)
    return "nothing";
  std::string Text = spelled(Call->ReturnType);
  if (Call->ReturnedParameter)
    Text += " = " + std::to_string(*Call->ReturnedParameter);
  Text += " (";
  for (size_t I = 0; I < Call->Params.size(); ++I)
    Text += (I ? ", " : "") + spelled(Call->Params[I].second);
  if (Call->IsVariadic)
    Text += Call->Params.empty() ? "..." : ", ...";
  return Text + ")";
}

// A call passes one scalar in each place: beside the declared arguments the
// object of a method and the address of room for a result, and for a record
// its bytes or the address of its caller's copy.
TEST(PDBCallSignature, EachPlaceHoldsOneScalar) {
  Program P;
  constexpr auto InMemory = FunctionOptions::CxxReturnUdt;
  constexpr auto Constructor = FunctionOptions::Constructor;
  const TypeIndex This = P.pointer(P.forward("Widget"));
  const TypeIndex Small = P.record("Small", 8);
  const TypeIndex Narrow = P.record("Narrow", 2);
  const TypeIndex Odd = P.record("Odd", 12);
  const TypeIndex Built =
      P.record("Built", 4, ClassOptions::HasConstructorOrDestructor);
  const TypeIndex Lanes = P.record("Lanes", 16, ClassOptions::Intrinsic);
  const std::vector<std::pair<TypeIndex, std::string>> Expected = {
      {P.function(Int32, {Int64, Float32, Bool8, Float64, Float32}),
       "i32 (i64, f32, u8, f64, f32)"},
      {P.function(Void, {}), "void ()"},
      {P.method(Float32, This, {Float32}), "f32 (p64, f32)"},
      // The object stands for a constructor's result, and its address for
      // that of a function given room for one.
      {P.method(Void, This, {Int32}, Constructor), "p64 = 0 (p64, i32)"},
      {P.method(Void, This, {Int64},
                Constructor | FunctionOptions::ConstructorWithVirtualBases),
       "p64 = 0 (p64, i64, i32)"},
      {P.function(Odd, {Int32}), "p64 = 0 (p64, i32)"},
      {P.function(Small, {Int32}, InMemory), "p64 = 0 (p64, i32)"},
      {P.method(Small, This, {Int32}, InMemory), "p64 = 1 (p64, p64, i32)"},
      // What may be the address of a copy fills its register.
      {P.function(Small, {Small, Narrow, Odd, Built}),
       "u64 (u64, u16, p64, u64)"},
      {P.function(Int32, {Lanes}), "i32 (p64)"},
      {P.function(Int32, {P.pointer(Int32), TypeIndex()}), "i32 (p64, ...)"},
      // Neither has places this can say.
      {P.function(Lanes, {Int32}), "nothing"},
      {P.function(Int32, {Int32}, FunctionOptions::None,
                  CallingConvention::NearVector),
       "nothing"}};
  P.add({});
  for (uint32_t I = 0; I < Expected.size(); ++I)
    P.Modules.back().Procedures.emplace_back(I * 0x10, Expected[I].first);
  P.Modules.push_back({SourceLanguage::Masm,
                       "Microsoft (R) Macro Assembler",
                       {{0x800, P.function(Void, {})}}});
  P.read([&](const PDBDebugContext &Context) {
    for (uint32_t I = 0; I < Expected.size(); ++I) {
      const va_t Entry = ImageBase + TextRVA + I * 0x10;
      const auto Call = Context.resolveCallSignature(Entry);
      EXPECT_EQ(spelled(Call), Expected[I].second);
      if (Call) {
        EXPECT_EQ(Call->Addr, Entry);
        EXPECT_TRUE(Call->StatesCall);
      }
    }
    for (const uint32_t Offset : {0x800, 0x004, 0x900})
      EXPECT_EQ(
          spelled(Context.resolveCallSignature(ImageBase + TextRVA + Offset)),
          "nothing")
          << Offset;
  });
}

// Code that is right for each of several functions reads no argument one of
// them is not given, and no more of an argument than each is.
TEST(PDBCallSignature, SharedCodeTakesWhatEachOfItsFunctionsIsGiven) {
  Program P;
  const TypeIndex Pointer = P.pointer(Void);
  const TypeIndex This = P.pointer(P.forward("Widget"));
  struct Shared {
    std::vector<TypeIndex> Types;
    std::string Call;
    size_t Declared;
  };
  const std::vector<Shared> Entries = {
      {{P.function(Void, {Int64, Int32}), P.function(Int32, {Int32})},
       "i32 (i32)",
       1},
      {{P.function(Int32, {Int32}), P.function(Void, {Int64, Int32, Int32}),
        P.function(Int64, {Int64, Int64})},
       "i64 (i32)",
       1},
      {{P.function(Void, {Int32}), P.function(Void, {Int32, Float32})},
       "void (i32)",
       1},
      // The same place is a general register for one and a vector's for the
      // other: neither is read, which the types do not say.
      {{P.function(Void, {Int32}), P.function(Void, {Float32})}, "nothing", 1},
      {{P.function(Int32, {}), P.function(Float32, {})}, "nothing", 0},
      {{P.function(Int32, {Pointer, TypeIndex()}),
        P.function(Int32, {Pointer})},
       "nothing",
       1},
      {{P.function(Pointer, {Pointer, Int32}),
        P.method(Void, This, {Int32}, FunctionOptions::Constructor)},
       "p64 = 0 (p64, i32)",
       2}};
  for (uint32_t I = 0; I < Entries.size(); ++I)
    for (const TypeIndex Type : Entries[I].Types) {
      P.add({{I * 0x10, Type}});
      P.Modules.back().Name = "procedure" + std::to_string(P.Modules.size());
    }
  P.read([&](const PDBDebugContext &Context) {
    for (uint32_t I = 0; I < Entries.size(); ++I) {
      SCOPED_TRACE(I);
      const va_t Entry = ImageBase + TextRVA + I * 0x10;
      EXPECT_EQ(spelled(Context.resolveCallSignature(Entry)), Entries[I].Call);
      const auto Function = Context.resolveFunction(Entry);
      ASSERT_TRUE(Function.has_value());
      EXPECT_EQ(Function->Params.size(), Entries[I].Declared);
    }
  });
}

/// \p Type by the names the source gives it.
std::string named(const TypeRef &Type) {
  if (Type && Type->Kind == NdTypeKind::Ptr)
    return (Type->Pointee ? named(Type->Pointee) : "void") + "*";
  return Type && !Type->SourceName.empty() ? Type->SourceName : spelled(Type);
}

// A call of code that several functions share may be of any of them. It has
// the types they all name; the code itself is shown as one of them.
TEST(PDBCallee, SharedCodeHasTheTypesAllItsFunctionsName) {
  Program P;
  const TypeIndex Widget = P.forward("Widget"), Gadget = P.forward("Gadget");
  const TypeIndex ToWidget = P.pointer(Widget), ToGadget = P.pointer(Gadget);
  const TypeIndex Shade = P.enumeration("Shade", Int32);
  const TypeIndex Tone = P.enumeration("Tone", Int32);
  const TypeIndex Odd = P.record("Odd", 12), Even = P.record("Even", 12);
  struct Shared {
    std::vector<TypeIndex> Types;
    std::string Called;
  };
  const std::vector<Shared> Entries = {
      // One function, and several of one type.
      {{P.function(ToWidget, {Shade})}, "Widget* (Shade)"},
      {{P.method(Shade, ToWidget, {Int32}),
        P.function(Shade, {ToWidget, Int32})},
       "Shade (Widget*, i32)"},
      // Another class of object, of argument and of result.
      {{P.method(Int32, ToWidget, {ToWidget, Shade}),
        P.method(Int32, ToGadget, {ToWidget, Tone})},
       "i32 (void*, Widget*, i32)"},
      {{P.function(ToWidget, {ToGadget}), P.function(ToGadget, {ToGadget})},
       "void* (Gadget*)"},
      {{P.function(P.pointer(ToWidget), {}),
        P.function(P.pointer(ToGadget), {})},
       "void** ()"},
      // The same place holds a pointer for one and a number for the other.
      {{P.function(ToWidget, {Int64}), P.function(Int64, {ToWidget})},
       "u64 (u64)"},
      // The room for one record holds the other just as well.
      {{P.method(Odd, ToWidget, {Shade}), P.method(Odd, ToGadget, {Shade})},
       "Odd (void*, Shade)"},
      {{P.function(Odd, {Shade}), P.function(Even, {Shade})},
       "void* (void*, Shade)"},
      {{P.method(Odd, ToWidget, {Shade}), P.method(Even, ToWidget, {Shade})},
       "void* (Widget*, void*, Shade)"},
      {{P.function(Odd, {Shade}),
        P.function(P.pointer(Odd), {P.pointer(Odd), Shade})},
       "either"}};
  for (uint32_t I = 0; I < Entries.size(); ++I)
    for (const TypeIndex Type : Entries[I].Types) {
      P.add({{I * 0x10, Type}});
      P.Modules.back().Name = "procedure" + std::to_string(P.Modules.size());
    }
  P.read([&](const PDBDebugContext &Context) {
    const auto Spelled = [](const std::optional<FunctionSym> &Function) {
      if (!Function)
        return std::string("nothing");
      std::string Text = named(Function->ReturnType) + " (";
      for (size_t I = 0; I < Function->Params.size(); ++I)
        Text += (I ? ", " : "") + named(Function->Params[I].second);
      return Text + ")";
    };
    for (uint32_t I = 0; I < Entries.size(); ++I) {
      SCOPED_TRACE(I);
      const va_t Entry = ImageBase + TextRVA + I * 0x10;
      const auto Shown = Context.resolveFunction(Entry);
      const std::string Called = Spelled(Context.resolveCallee(Entry));
      if (Entries[I].Called == "either") {
        EXPECT_TRUE(Called == "Odd (Shade)" || Called == "Odd* (Odd*, Shade)")
            << Called;
        continue;
      }
      EXPECT_EQ(Called, Entries[I].Called);
      // Its definition is that of a function there is.
      EXPECT_EQ(Spelled(Shown).find("void*"), std::string::npos);
    }
    // An address inside of code is no function's a call reaches.
    const auto Inside = Context.resolveCallee(ImageBase + TextRVA + 4);
    EXPECT_TRUE(!Inside || Inside->Addr != ImageBase + TextRVA + 4);
  });
}

// Microsoft's compiler records the type of what each call through a pointer
// calls, behind everything else it says of the procedure with the call.
TEST(PDBCallSite, EveryCallHasTheTypeRecordedOfIt) {
  Program P;
  const TypeIndex Widget = P.forward("Widget");
  const TypeIndex This = P.pointer(Widget);
  const TypeIndex Shade = P.enumeration("Shade", Int32);
  const TypeIndex Odd = P.record("Odd", 12);
  const TypeIndex Function = P.function(Int32, {Int64, Float32, Bool8});
  const std::vector<std::pair<TypeIndex, std::string>> Expected = {
      {Function, "i32 (i64, f32, u8)"},
      // The record may name the pointer that the call goes through.
      {P.pointer(Function), "i32 (i64, f32, u8)"},
      {P.method(Shade, This, {Shade, This}), "e32 (p64, e32, p64)"},
      {P.function(Void, {}), "void ()"},
      {P.function(Int32, {This, TypeIndex()}), "i32 (p64, ...)"},
      {P.method(Odd, This, {Int32}), "p64 = 1 (p64, p64, i32)"},
      {P.function(Void, {Odd}), "void (p64)"},
      // Neither is a function's.
      {Int32, "nothing"},
      {Odd, "nothing"}};
  P.add({{0x000, P.function(Void, {})}, {0x100, P.function(Void, {})}});
  Program::Module &M = P.Modules.back();
  M.Parameters = {{"Count", Int32, RegisterId::ECX}};
  for (uint32_t I = 0; I < Expected.size(); ++I)
    M.Calls.emplace_back(0x100 + I, Expected[I].first);
  M.Calls.emplace_back(0x00F, Function);
  // The memory a procedure allocates says nothing of a call, and hides none.
  M.Allocations = {{0x10E, Widget}, {0x10F, Function}};
  P.read([&](const PDBDebugContext &Context) {
    const auto At = [&](uint32_t Offset) {
      return Context.resolveCallSite(ImageBase + TextRVA + Offset);
    };
    for (uint32_t I = 0; I < Expected.size(); ++I)
      EXPECT_EQ(spelled(At(0x100 + I)), Expected[I].second) << I;
    EXPECT_EQ(spelled(At(0x00F)), "i32 (i64, f32, u8)");
    // An entry is no call, nor is what no record names.
    for (const uint32_t Offset : {0x000, 0x001, 0x10D, 0x10E, 0x10F})
      EXPECT_EQ(spelled(At(Offset)), "nothing") << Offset;
    // The types are those the source names, a record passed by address too.
    const auto Method = At(0x102), Room = At(0x105), Copy = At(0x106);
    ASSERT_TRUE(Method && Room && Copy);
    ASSERT_EQ(Method->Params.size(), 3u);
    EXPECT_EQ(Method->ReturnType->SourceName, "Shade");
    EXPECT_EQ(Method->Params[0].second->Pointee->SourceName, "Widget");
    EXPECT_EQ(Method->Params[1].second->SourceName, "Shade");
    EXPECT_EQ(Room->ReturnType->Pointee->SourceName, "Odd");
    EXPECT_EQ(Room->Params[1].second->Pointee->SourceName, "Odd");
    EXPECT_EQ(Copy->Params[0].second->Pointee->SourceName, "Odd");
  });
}

// The linker gives several functions one code when it is the same: the calls
// in it are those of each of them.
TEST(PDBCallSite, ACallInSharedCodePassesWhatEachTypeSays) {
  Program P;
  const TypeIndex Pointer = P.pointer(P.forward("Widget"));
  struct Shared {
    std::vector<TypeIndex> Types;
    std::string Call;
  };
  const std::vector<Shared> Calls = {
      {{P.function(Int32, {Pointer}), P.function(Int32, {Pointer})},
       "i32 (p64)"},
      {{P.function(Void, {Pointer, Int32}), P.function(Pointer, {Pointer})},
       "p64 (p64)"},
      {{P.function(Int32, {Int32}), P.function(Int32, {Float32})}, "nothing"}};
  for (uint32_t I = 0; I < Calls.size(); ++I)
    for (const TypeIndex Type : Calls[I].Types) {
      P.add({{I * 0x10, P.function(Void, {})}});
      P.Modules.back().Name = "procedure" + std::to_string(P.Modules.size());
      P.Modules.back().Calls = {{I * 0x10 + 8, Type}};
    }
  P.read([&](const PDBDebugContext &Context) {
    for (uint32_t I = 0; I < Calls.size(); ++I)
      EXPECT_EQ(
          spelled(Context.resolveCallSite(ImageBase + TextRVA + I * 0x10 + 8)),
          Calls[I].Call)
          << I;
  });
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
  Signature.ReturnsObject = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "p64 (p64, f32)");
  Signature.TakesFlag = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "p64 (p64, f32, i32)");
  Signature.Variadic = true;
  EXPECT_EQ(Spelled(microsoftCallSignature(Signature)), "p64 (p64, i32, f32)");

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
