//===- PDBLoader.cpp - PDB debug info loader -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// PDB debug information loading implementation.
///
//===----------------------------------------------------------------------===//

#include "neverd/debug/PDBLoader.h"

#include "PDBDataContributions.h"
#include "PDBDataDeclarations.h"
#include "PDBIdentity.h"
#include "PDBParameterRecords.h"
#include "PDBProcedureFrame.h"
#include "PDBProcedureSignatures.h"
#include "PDBSectionIdentity.h"
#include "PDBTypeStream.h"
#include "TypeSize.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/debug/Limits.h"
#include "neverd/debug/ParameterPacks.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/PEHeaderMapping.h"
#include "neverd/loader/X86/X64DispatchFrame.h"
#include "neverd/support/FilePath.h"
#include "neverd/types/CodeViewCallingConvention.h"
#include "neverd/types/CodeViewFunctionParameters.h"
#include "neverd/types/PDBTypeImport.h"

#define DEBUG_TYPE "neverd-pdb-loader"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/CodeView/CVTypeVisitor.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/GUID.h"
#include "llvm/DebugInfo/CodeView/RecordSerialization.h"
#include "llvm/DebugInfo/CodeView/SymbolDeserializer.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/DebugInfo/CodeView/TypeDeserializer.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/CodeView/TypeVisitorCallbacks.h"
#include "llvm/DebugInfo/MSF/MappedBlockStream.h"
#include "llvm/DebugInfo/PDB/Native/DbiModuleDescriptor.h"
#include "llvm/DebugInfo/PDB/Native/DbiStream.h"
#include "llvm/DebugInfo/PDB/Native/GlobalsStream.h"
#include "llvm/DebugInfo/PDB/Native/ISectionContribVisitor.h"
#include "llvm/DebugInfo/PDB/Native/InfoStream.h"
#include "llvm/DebugInfo/PDB/Native/ModuleDebugStream.h"
#include "llvm/DebugInfo/PDB/Native/NativeSession.h"
#include "llvm/DebugInfo/PDB/Native/PDBFile.h"
#include "llvm/DebugInfo/PDB/Native/PublicsStream.h"
#include "llvm/DebugInfo/PDB/Native/RawConstants.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/DebugInfo/PDB/Native/SymbolStream.h"
#include "llvm/DebugInfo/PDB/Native/TpiStream.h"
#include "llvm/DebugInfo/PDB/PDB.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/BinaryStreamReader.h"
#include "llvm/Support/BinaryStreamRef.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

// Parallel.h includes the Windows SDK for worker stacks. Its IMAGE_SYM_*
// macros must not precede LLVM's COFF declarations and inline definitions.
#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

#ifdef _WIN32
// The Windows SDK macros collide with LLVM's namespaced COFF section flags.
#undef IMAGE_SCN_CNT_INITIALIZED_DATA
#undef IMAGE_SCN_MEM_READ
#undef IMAGE_SCN_CNT_CODE
#undef IMAGE_SCN_CNT_UNINITIALIZED_DATA
#undef IMAGE_SCN_MEM_EXECUTE
#undef IMAGE_SCN_MEM_WRITE
#endif

namespace neverd {

llvm::Expected<std::vector<pdb_loader_detail::IndexedSymbolRecord>>
pdb_loader_detail::indexSymbolRecords(
    const llvm::codeview::CVSymbolArray &Records) {
  std::vector<IndexedSymbolRecord> Indexed;
  bool HadError = false;

  // VarStreamArray::at() is undefined for a non-record boundary.  Also, this
  // vendored LLVM revision's begin(HadError) does not propagate HadError into
  // its iterator, so construct the public iterator explicitly with the error
  // sink instead of relying on either convenience API.
  auto It = llvm::codeview::CVSymbolArray::Iterator(
      Records, Records.getExtractor(), Records.skew(), &HadError);
  const auto End = Records.end();
  for (; It != End; ++It)
    Indexed.push_back({It.offset(), *It});

  if (HadError)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "malformed CodeView symbol record stream");
  return Indexed;
}

const llvm::codeview::CVSymbol *pdb_loader_detail::findSymbolAtExactOffset(
    llvm::ArrayRef<IndexedSymbolRecord> Records, uint32_t Offset) {
  const auto It = std::lower_bound(
      Records.begin(), Records.end(), Offset,
      [](const IndexedSymbolRecord &Record, uint32_t WantedOffset) {
        return Record.Offset < WantedOffset;
      });
  return It != Records.end() && It->Offset == Offset ? &It->Symbol : nullptr;
}

bool pdb_loader_detail::recordedSectionsMatch(
    const BinaryImage &Image, llvm::ArrayRef<RecordedSection> Recorded) {
  llvm::ArrayRef<Section> Sections = Image.Sections;
  if (!Sections.empty() && Sections.back().IsImageHeader) {
    if (!coff_loader::hasCheckedPEHeaderMapping(Image, Recorded.size()))
      return false;
    Sections = Sections.drop_back();
  }
  if (Recorded.size() != Sections.size())
    return false;
  // Sections from FirstMovable on may be re-laid out; see the declaration.
  const size_t FirstMovable =
      firstPostLinkSection(Sections.size(), [&](size_t I) {
        return llvm::StringRef(Sections[I].Name);
      });
  constexpr uint64_t MaxCOFFField = std::numeric_limits<uint32_t>::max();
  for (size_t I = 0; I < Sections.size(); ++I) {
    const Section &Loaded = Sections[I];
    if (Loaded.IsImageHeader || Loaded.VA < Image.Base ||
        Loaded.VA - Image.Base > MaxCOFFField || Loaded.Size > MaxCOFFField ||
        Loaded.FileOff > MaxCOFFField || Loaded.FileSz > MaxCOFFField)
      return false;
    const RecordedSection Actual{Loaded.Name,
                                 static_cast<uint32_t>(Loaded.VA - Image.Base),
                                 static_cast<uint32_t>(Loaded.Size),
                                 static_cast<uint32_t>(Loaded.FileOff),
                                 static_cast<uint32_t>(Loaded.FileSz),
                                 Loaded.Type};
    if (!sectionIdentityMatches(Actual, Recorded[I], I >= FirstMovable))
      return false;
  }
  return true;
}

llvm::Error
pdb_loader_detail::parsePublicSym32At(llvm::ArrayRef<uint8_t> Stream,
                                      uint32_t Offset, ParsedPublicSym32 &Out) {
  constexpr uint32_t PrefixSize =
      static_cast<uint32_t>(sizeof(llvm::codeview::RecordPrefix));
  constexpr uint32_t HeaderSize =
      static_cast<uint32_t>(sizeof(llvm::codeview::PublicSym32Header));
  if (Offset > Stream.size() || Stream.size() - Offset < PrefixSize)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: Publics GSI offset is not an exact "
                                   "symbol record boundary");

  const uint8_t *const Bytes = Stream.data() + Offset;
  const uint16_t RecordLen = llvm::support::endian::read16le(Bytes);
  const uint16_t Kind = llvm::support::endian::read16le(Bytes + 2);
  if (RecordLen < 2)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: Publics GSI offset is not an exact "
                                   "symbol record boundary");
  const uint32_t Total = static_cast<uint32_t>(RecordLen) + 2;
  if (Stream.size() - Offset < Total)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: Publics GSI offset is not an exact "
                                   "symbol record boundary");
  if (Kind != static_cast<uint16_t>(llvm::codeview::SymbolKind::S_PUB32))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: Publics GSI references a non-public "
                                   "symbol");
  if (RecordLen < 2 + HeaderSize + 1)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: invalid public symbol record");

  const uint8_t *const Body = Bytes + PrefixSize;
  const uint32_t Flags = llvm::support::endian::read32le(Body);
  Out.IsFunction = (Flags & static_cast<uint32_t>(
                                llvm::codeview::PublicSymFlags::Function)) != 0;
  Out.Offset = llvm::support::endian::read32le(Body + 4);
  Out.Segment = llvm::support::endian::read16le(Body + 8);
  const char *const Name = reinterpret_cast<const char *>(Body + HeaderSize);
  const size_t MaxName = Total - PrefixSize - HeaderSize;
  const size_t NameLen = ::strnlen(Name, MaxName);
  if (NameLen == MaxName)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: invalid public symbol record");
  Out.Name = llvm::StringRef(Name, NameLen);
  return llvm::Error::success();
}

llvm::Expected<bool>
pdb_loader_detail::parseProcRefAt(llvm::ArrayRef<uint8_t> Stream,
                                  uint32_t Offset, ParsedProcRef &Out) {
  constexpr uint32_t PrefixSize =
      static_cast<uint32_t>(sizeof(llvm::codeview::RecordPrefix));
  // SumName, the record's offset and the module, before the name.
  constexpr uint32_t HeaderSize = 4 + 4 + 2;
  const auto boundaryError = [] {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: Globals GSI offset is not an exact "
                                   "symbol record boundary");
  };
  if (Offset > Stream.size() || Stream.size() - Offset < PrefixSize)
    return boundaryError();
  const uint8_t *const Bytes = Stream.data() + Offset;
  const uint16_t RecordLen = llvm::support::endian::read16le(Bytes);
  const uint16_t Kind = llvm::support::endian::read16le(Bytes + 2);
  const uint32_t Total = static_cast<uint32_t>(RecordLen) + 2;
  if (RecordLen < 2 || Stream.size() - Offset < Total)
    return boundaryError();
  if (Kind != static_cast<uint16_t>(llvm::codeview::SymbolKind::S_PROCREF) &&
      Kind != static_cast<uint16_t>(llvm::codeview::SymbolKind::S_LPROCREF))
    return false;
  if (Total < PrefixSize + HeaderSize + 1)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: invalid procedure reference record");
  const uint8_t *const Body = Bytes + PrefixSize;
  Out.Offset = llvm::support::endian::read32le(Body + 4);
  Out.Module = llvm::support::endian::read16le(Body + 8);
  const char *const Name = reinterpret_cast<const char *>(Body + HeaderSize);
  const size_t MaxName = Total - PrefixSize - HeaderSize;
  const size_t NameLen = ::strnlen(Name, MaxName);
  if (NameLen == MaxName)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "pdb: invalid procedure reference record");
  Out.Name = llvm::StringRef(Name, NameLen);
  return true;
}

void pdb_loader_detail::FunctionNameRegistry::observe(va_t Address,
                                                      llvm::StringRef Name) {
  // The public address map is already in linked order.
  Record &Entry = Records.try_emplace(Records.end(), Address)->second;
  if (Entry.State == FunctionNameState::Absent && !Name.empty()) {
    Entry.State = FunctionNameState::Unique;
    Entry.Name = Name.str();
    return;
  }
  if (Entry.State == FunctionNameState::Unique && Entry.Name == Name)
    return;
  Entry.State = FunctionNameState::Ambiguous;
  if (Entry.Name.empty() || (!Name.empty() && Name < Entry.Name))
    Entry.Name = Name.str();
}

void pdb_loader_detail::FunctionNameRegistry::adopt(
    FunctionNameRegistry &&Other) {
  Records.merge(Other.Records);
  Other.Records.clear();
}

void pdb_loader_detail::FunctionNameRegistry::consumeUnique(
    llvm::function_ref<void(va_t, std::string &&)> Emit) && {
  for (auto &[Address, Entry] : Records)
    if (Entry.State == FunctionNameState::Unique)
      Emit(Address, std::move(Entry.Name));
  Records.clear();
}

void pdb_loader_detail::FunctionNameRegistry::consume(
    llvm::function_ref<void(va_t, FunctionNameState, std::string &&)> Emit) && {
  for (auto &[Address, Entry] : Records)
    Emit(Address, Entry.State, std::move(Entry.Name));
  Records.clear();
}

pdb_loader_detail::FunctionNameState
pdb_loader_detail::FunctionNameRegistry::state(va_t Address) const {
  const auto It = Records.find(Address);
  return It == Records.end() ? FunctionNameState::Absent : It->second.State;
}

std::optional<std::string>
pdb_loader_detail::FunctionNameRegistry::name(va_t Address) const {
  const auto It = Records.find(Address);
  if (It == Records.end() || It->second.State != FunctionNameState::Unique)
    return std::nullopt;
  return It->second.Name;
}

llvm::Error forEachProcedureSymbol(
    const llvm::codeview::CVSymbolArray &Records,
    llvm::function_ref<llvm::Error(const llvm::codeview::ProcSym &)> OnProc) {
  bool HadError = false;
  auto It = llvm::codeview::CVSymbolArray::Iterator(
      Records, Records.getExtractor(), Records.skew(), &HadError);
  const auto End = Records.end();
  for (; It != End; ++It) {
    const llvm::codeview::SymbolKind Kind = It->kind();
    if (Kind != llvm::codeview::SymbolKind::S_LPROC32 &&
        Kind != llvm::codeview::SymbolKind::S_GPROC32)
      continue;
    auto ProcOr = llvm::codeview::SymbolDeserializer::deserializeAs<
        llvm::codeview::ProcSym>(*It);
    if (!ProcOr)
      return ProcOr.takeError();
    if (llvm::Error E = OnProc(*ProcOr))
      return E;
  }
  if (HadError)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "malformed CodeView symbol record stream");
  return llvm::Error::success();
}

namespace {

llvm::Error pdbLoadError(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "pdb: " + Message);
}

llvm::Error
parsePublicSym32FromStream(llvm::BinaryStreamRef Stream, uint32_t Offset,
                           pdb_loader_detail::ParsedPublicSym32 &Out) {
  llvm::BinaryStreamReader Reader(Stream);
  Reader.setOffset(Offset);
  llvm::ArrayRef<uint8_t> Prefix;
  if (auto Err = Reader.readBytes(Prefix, 4))
    return Err;
  const uint16_t RecordLen = llvm::support::endian::read16le(Prefix.data());
  if (RecordLen < 2)
    return pdbLoadError("invalid public symbol record");
  const uint32_t Total = static_cast<uint32_t>(RecordLen) + 2;
  Reader.setOffset(Offset);
  llvm::ArrayRef<uint8_t> Record;
  if (auto Err = Reader.readBytes(Record, Total))
    return Err;
  return pdb_loader_detail::parsePublicSym32At(Record, 0, Out);
}

constexpr bool machineMatches(llvm::pdb::PDB_Machine Machine, Arch ImageArch) {
  using llvm::pdb::PDB_Machine;
  switch (ImageArch) {
  case Arch::X64:
    return Machine == PDB_Machine::Amd64;
  case Arch::X86:
    return Machine == PDB_Machine::x86;
  case Arch::AArch64:
    return Machine == PDB_Machine::Arm64;
  case Arch::ARM:
    // The PE loader accepts IMAGE_FILE_MACHINE_ARMNT only.  Do not collapse
    // the unsupported legacy ARM machine value into the same Arch enum.
    return Machine == PDB_Machine::ArmNT;
  default:
    return false;
  }
}

static_assert(machineMatches(llvm::pdb::PDB_Machine::ArmNT, Arch::ARM));
static_assert(!machineMatches(llvm::pdb::PDB_Machine::Arm, Arch::ARM));

llvm::Error validateSectionTable(
    const BinaryImage &Image,
    llvm::FixedStreamArray<llvm::object::coff_section> PDBSections) {
  std::vector<pdb_loader_detail::RecordedSection> Recorded;
  Recorded.reserve(PDBSections.size());
  for (const llvm::object::coff_section &Header : PDBSections)
    Recorded.push_back(pdb_loader_detail::sectionIdentity(Header));
  if (!pdb_loader_detail::recordedSectionsMatch(Image, Recorded))
    return pdbLoadError("section table does not match loaded PE image");
  return llvm::Error::success();
}

TypeRef namedPrimitive(uint16_t Size, bool Signed, llvm::StringRef Spelling) {
  auto Ty = NdType::makeInt(Size, Signed);
  Ty->SourceName = Spelling.str();
  return Ty;
}

} // namespace

TypeRef pdb_loader_detail::primitiveType(llvm::codeview::TypeIndex Index,
                                         uint16_t PtrSize) {
  using llvm::codeview::SimpleTypeKind;
  using llvm::codeview::SimpleTypeMode;
  if (!Index.isSimple() || Index.isNoneType())
    return {};
  // The type of nullptr takes the index of a 16-bit pointer to void.
  if (Index == llvm::codeview::TypeIndex::NullptrT()) {
    TypeRef Null = NdType::makePtr();
    Null->Size = PtrSize;
    return Null;
  }
  TypeRef Base;
  switch (Index.getSimpleKind()) {
  case SimpleTypeKind::Void:
    Base = NdType::makeVoid();
    break;
  case SimpleTypeKind::HResult:
    Base = namedPrimitive(4, true, "HRESULT");
    break;
  case SimpleTypeKind::Int32Long:
  case SimpleTypeKind::Int32:
    Base = NdType::makeInt(4, true);
    break;
  case SimpleTypeKind::UInt32Long:
  case SimpleTypeKind::UInt32:
    Base = NdType::makeInt(4, false);
    break;
  case SimpleTypeKind::SignedCharacter:
    Base = namedPrimitive(1, true, "signed char");
    break;
  case SimpleTypeKind::SByte:
    Base = NdType::makeInt(1, true);
    break;
  case SimpleTypeKind::NarrowCharacter:
    Base = namedPrimitive(1, true, "char");
    break;
  case SimpleTypeKind::UnsignedCharacter:
    Base = namedPrimitive(1, false, "unsigned char");
    break;
  case SimpleTypeKind::Byte:
    Base = NdType::makeInt(1, false);
    break;
  case SimpleTypeKind::Boolean8:
    Base = namedPrimitive(1, false, "bool");
    break;
  case SimpleTypeKind::Int16Short:
  case SimpleTypeKind::Int16:
    Base = NdType::makeInt(2, true);
    break;
  case SimpleTypeKind::WideCharacter:
    Base = namedPrimitive(2, true, "wchar_t");
    break;
  case SimpleTypeKind::Character16:
    Base = namedPrimitive(2, false, "char16_t");
    break;
  case SimpleTypeKind::UInt16Short:
  case SimpleTypeKind::UInt16:
  case SimpleTypeKind::Boolean16:
    Base = NdType::makeInt(2, false);
    break;
  case SimpleTypeKind::Character32:
    Base = namedPrimitive(4, false, "char32_t");
    break;
  case SimpleTypeKind::Int64Quad:
  case SimpleTypeKind::Int64:
    Base = NdType::makeInt(8, true);
    break;
  case SimpleTypeKind::UInt64Quad:
  case SimpleTypeKind::UInt64:
  case SimpleTypeKind::Boolean64:
    Base = NdType::makeInt(8, false);
    break;
  case SimpleTypeKind::Float32:
    Base = NdType::makeFloat(4);
    break;
  case SimpleTypeKind::Float64:
    Base = NdType::makeFloat(8);
    break;
  case SimpleTypeKind::Float80:
    Base = NdType::makeFloat(10);
    break;
  default:
    return {};
  }
  uint16_t Size = PtrSize;
  switch (Index.getSimpleMode()) {
  case SimpleTypeMode::Direct:
    return Base;
  case SimpleTypeMode::NearPointer64:
    Size = 8;
    break;
  case SimpleTypeMode::NearPointer128:
    Size = 16;
    break;
  case SimpleTypeMode::NearPointer:
  case SimpleTypeMode::FarPointer:
  case SimpleTypeMode::HugePointer:
    Size = 2;
    break;
  case SimpleTypeMode::NearPointer32:
  case SimpleTypeMode::FarPointer32:
    Size = 4;
    break;
  }
  auto Ptr = NdType::makePtr(Base ? Base : NdType::makeVoid());
  Ptr->Size = Size;
  return Ptr;
}

namespace {

/// The name of a record, which local types define it under: one template's
/// instances are different types.  A decorated name, or one that only says
/// where an anonymous record lies, gives what can be read of it.
std::string udtSpelling(llvm::StringRef Name, llvm::StringRef UniqueName) {
  if (!types::isUnnamedPDBRecord(Name) && !Name.starts_with(".?A") &&
      !Name.starts_with("?$"))
    return Name.str();
  if (const std::string FromUnique = msvcRttiTypeSpelling(UniqueName);
      !FromUnique.empty())
    return FromUnique;
  if (const std::string FromName = msvcUdtDisplayName(Name); !FromName.empty())
    return FromName;
  return msvcUdtDisplayName(UniqueName);
}

llvm::codeview::CPUType cpuTypeFromMachine(llvm::pdb::PDB_Machine Machine) {
  using llvm::codeview::CPUType;
  using llvm::pdb::PDB_Machine;
  switch (Machine) {
  case PDB_Machine::Amd64:
    return CPUType::X64;
  case PDB_Machine::x86:
    return CPUType::Pentium3;
  case PDB_Machine::Arm64:
    return CPUType::ARM64;
  case PDB_Machine::ArmNT:
    return CPUType::ARMNT;
  default:
    return CPUType::Unknown;
  }
}

bool isIntegerArgumentRegister(llvm::codeview::RegisterId Reg) {
  using llvm::codeview::RegisterId;
  return Reg == RegisterId::RCX || Reg == RegisterId::RDX ||
         Reg == RegisterId::R8 || Reg == RegisterId::R9 ||
         Reg == RegisterId::ECX || Reg == RegisterId::EDX;
}

bool isRecord(const TypeRef &Type) {
  return Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum;
}

/// Whether a call passes the address of room for a result of type \p Result,
/// which no declaration lists: a method's returns every record so.
bool takesResultAddress(const TypeRef &Result, bool Method) {
  return isRecord(Result) &&
         (Method || Result->Passing == NdRecordPassing::ByReference ||
          !pdb_loader_detail::fitsRegister(Result->Size));
}

/// How \p Declared, a small record of a class that its type does not say how
/// calls pass, arrives by \p Param, a procedure's own record of it: \p Held
/// is the type that has, and \p Source the procedure's.
NdRecordPassing recordedPassing(const NdType &Declared, const TypeRef &Held,
                                const pdb_loader_detail::ParameterRecord &Param,
                                const pdb_loader_detail::ModuleSource &Source) {
  const auto Names = [&](const TypeRef &Type) {
    return isRecord(Type) && Type->SourceName == Declared.SourceName &&
           Type->Size == Declared.Size;
  };
  if (Held && Held->Kind == NdTypeKind::Ptr && Names(Held->Pointee))
    return NdRecordPassing::ByReference;
  if (!Names(Held))
    return Declared.Passing;
  if (Param.Pointed)
    return NdRecordPassing::ByReference;
  return Source.PointsToParameters || (Param.Position && !Param.Given)
             ? NdRecordPassing::ByValue
             : Declared.Passing;
}

/// Whether a value of type \p A passes in the bytes one of type \p B does.
bool passAlike(const TypeRef &A, const TypeRef &B) {
  return A && B && A->Kind == B->Kind && A->Size == B->Size;
}

/// Whether a type record names a class, a union or an enumeration, by which
/// other types come back to it.
bool isNamedRecord(llvm::codeview::TypeLeafKind Kind) {
  using LK = llvm::codeview::TypeLeafKind;
  return Kind == LK::LF_CLASS || Kind == LK::LF_STRUCTURE ||
         Kind == LK::LF_INTERFACE || Kind == LK::LF_UNION ||
         Kind == LK::LF_ENUM;
}

/// \p Declared where a value of it passes as the scalar \p Passed, the address
/// of one where that is what passes of a record, and \p Passed otherwise.
TypeRef namedScalar(const TypeRef &Passed, const TypeRef &Declared) {
  if (!Declared)
    return Passed;
  if (Passed->Kind == NdTypeKind::Ptr && isRecord(Declared))
    return NdType::makePtr(Declared);
  const bool Alike = passAlike(Passed, Declared) ||
                     (Passed->Kind == NdTypeKind::Int && Declared->IsEnum &&
                      Declared->Size == Passed->Size);
  return Alike ? Declared : Passed;
}

bool isStackPointerRegister(llvm::codeview::RegisterId Reg) {
  using llvm::codeview::RegisterId;
  return Reg == RegisterId::RSP || Reg == RegisterId::ESP ||
         Reg == RegisterId::SP || Reg == RegisterId::ARM64_SP;
}

bool isFramePointerRegister(llvm::codeview::RegisterId Reg) {
  using llvm::codeview::RegisterId;
  return Reg == RegisterId::RBP || Reg == RegisterId::EBP ||
         Reg == RegisterId::ARM64_FP;
}

bool isProcedureSymbol(llvm::codeview::SymbolKind Kind) {
  using llvm::codeview::SymbolKind;
  return Kind == SymbolKind::S_LPROC32 || Kind == SymbolKind::S_GPROC32 ||
         Kind == SymbolKind::S_LPROC32_ID || Kind == SymbolKind::S_GPROC32_ID ||
         Kind == SymbolKind::S_LPROC32_DPC ||
         Kind == SymbolKind::S_LPROC32_DPC_ID;
}

bool isProcedureIdSymbol(llvm::codeview::SymbolKind Kind) {
  using llvm::codeview::SymbolKind;
  return Kind == SymbolKind::S_LPROC32_ID || Kind == SymbolKind::S_GPROC32_ID ||
         Kind == SymbolKind::S_LPROC32_DPC_ID;
}

/// Where the procedure \p Ref names in \p Module's symbols begins: one
/// record read where the reference points.
std::optional<pdb_loader_detail::ProcedureStart>
readReferencedProcedure(const llvm::pdb::ModuleDebugStreamRef &Module,
                        const pdb_loader_detail::ParsedProcRef &Ref) {
  // The offset counts from the start of the module's symbols, before the
  // first record (the array's skew).
  const llvm::codeview::CVSymbolArray &Records = Module.getSymbolArray();
  if (Ref.Offset < Records.skew())
    return std::nullopt;
  const llvm::BinaryStreamRef Stream = Records.getUnderlyingStream();
  llvm::ArrayRef<uint8_t> Prefix;
  if (auto Err = Stream.readBytes(
          Ref.Offset, sizeof(llvm::codeview::RecordPrefix), Prefix)) {
    llvm::consumeError(std::move(Err));
    return std::nullopt;
  }
  const uint16_t RecordLen = llvm::support::endian::read16le(Prefix.data());
  llvm::ArrayRef<uint8_t> Record;
  if (auto Err = Stream.readBytes(
          Ref.Offset, static_cast<uint32_t>(RecordLen) + 2, Record)) {
    llvm::consumeError(std::move(Err));
    return std::nullopt;
  }
  return pdb_loader_detail::parseReferencedProcedure(Record, Ref.Name);
}

} // namespace

llvm::Expected<PDBBuildIdentity>
readPDBBuildIdentity(const std::filesystem::path &PdbPath) {
  std::unique_ptr<llvm::pdb::IPDBSession> Session;
  if (auto Err = llvm::pdb::loadDataForPDB(llvm::pdb::PDB_ReaderType::Native,
                                           llvm::StringRef(pathToUTF8(PdbPath)),
                                           Session))
    return llvm::createFileError(pathToUTF8(PdbPath), std::move(Err));
  auto &File =
      static_cast<llvm::pdb::NativeSession *>(Session.get())->getPDBFile();
  auto InfoOr = File.getPDBInfoStream();
  if (!InfoOr)
    return pdbLoadError("cannot read PDB Info stream: " +
                        llvm::toString(InfoOr.takeError()));
  PDBBuildIdentity Identity;
  if (File.isPdb20()) {
    Identity.Kind = PDBIdentityKind::NB10;
    Identity.Signature = InfoOr->getSignature();
    Identity.Age = InfoOr->getAge();
  } else {
    auto DbiOr = File.getPDBDbiStream();
    if (!DbiOr)
      return pdbLoadError("cannot read DBI stream: " +
                          llvm::toString(DbiOr.takeError()));
    return pdb_loader_detail::readRSDSBuildIdentity(*InfoOr, *DbiOr);
  }
  if (!Identity.isValid())
    return pdbLoadError("PDB Info stream has an invalid identity");
  return Identity;
}

std::optional<pdb_loader_detail::ProcedureStart>
pdb_loader_detail::parseReferencedProcedure(llvm::ArrayRef<uint8_t> Record,
                                            llvm::StringRef Name) {
  constexpr size_t PrefixSize = sizeof(llvm::codeview::RecordPrefix);
  // A load reads one of these for every procedure the globals name, so the
  // two fields it wants are read where the record has them. Before them come
  // the parent, end and next records, the code's size, the ends of prologue
  // and epilogue and the type, four bytes each; after them the flags.
  constexpr size_t OffsetAt = PrefixSize + 7 * 4;
  constexpr size_t SegmentAt = OffsetAt + 4;
  constexpr size_t NameAt = SegmentAt + 2 + 1;
  if (Record.size() < PrefixSize)
    return std::nullopt;
  const uint16_t RecordLen = llvm::support::endian::read16le(Record.data());
  const auto Kind = static_cast<llvm::codeview::SymbolKind>(
      llvm::support::endian::read16le(Record.data() + 2));
  if (RecordLen < 2 || Record.size() != static_cast<size_t>(RecordLen) + 2 ||
      !isProcedureSymbol(Kind) || Record.size() <= NameAt)
    return std::nullopt;
  const llvm::StringRef Rest(
      reinterpret_cast<const char *>(Record.data() + NameAt),
      Record.size() - NameAt);
  // The name ends within the record.
  const size_t Length = Rest.find('\0');
  if (Length == llvm::StringRef::npos || Rest.take_front(Length) != Name)
    return std::nullopt;
  return ProcedureStart{
      llvm::support::endian::read16le(Record.data() + SegmentAt),
      llvm::support::endian::read32le(Record.data() + OffsetAt)};
}

void pdb_loader_detail::publishNamedOffset(
    std::map<int64_t, VariableSym> &Slots, std::set<int64_t> &Ambiguous,
    int64_t Offset, VariableSym VS) {
  if (Ambiguous.count(Offset))
    return;
  auto IsHomeParam = [](const VariableSym &V) {
    return V.IsParam || V.Name == "this" || V.Name == "result";
  };
  if (IsHomeParam(VS))
    VS.IsParam = true;
  auto [It, Inserted] = Slots.emplace(Offset, VS);
  if (Inserted)
    return;
  if (It->second.Name == VS.Name) {
    if (!VS.IsParam)
      It->second.IsParam = false;
    return;
  }
  if (IsHomeParam(It->second) != IsHomeParam(VS)) {
    if (IsHomeParam(It->second))
      It->second = std::move(VS);
    return;
  }
  Slots.erase(It);
  Ambiguous.insert(Offset);
}

struct PDBDebugContext::Impl {
  std::unique_ptr<llvm::pdb::IPDBSession> Session;
  llvm::pdb::NativeSession *Native = nullptr;
  llvm::codeview::CPUType CPU = llvm::codeview::CPUType::Unknown;
  // Publics, locals and procedure records refer to the original section
  // numbers. Only the ranges need to outlive the image used at load time.
  struct PDBSectionSpan {
    va_t VA;
    uint64_t Size;
  };
  std::vector<PDBSectionSpan> Sections;

  using ModuleRange = pdb_loader_detail::ModuleRange;
  std::vector<ModuleRange> Contribs;
  std::vector<std::pair<va_t, va_t>> ReadOnlyDataRegions;

  /// Address-map + symbol stream kept only when `--func` asked for selected
  /// entries.  Full-image loads still ingest every public and drop the index.
  std::vector<uint8_t> PublicAddrBytes;
  std::unique_ptr<llvm::msf::MappedBlockStream> PublicSymStream;

  mutable std::map<va_t, FunctionSym> Functions;
  mutable std::map<va_t, DataObjectSym> DataObjects;
  mutable std::set<va_t> AbsentPublics;
  /// The stream of symbol records, which holds the declared objects as well as
  /// the publics.
  uint32_t SymbolRecordStream = llvm::pdb::kInvalidStreamIndex;
  /// The objects the program declares and the records of their types, read
  /// when the first object is asked for, with what each of them takes: one
  /// more than its bytes, or zero until someone asks.
  struct DeclaredData {
    pdb_loader_detail::DataDeclarations Declarations;
    pdb_loader_detail::PDBTypeStream Types;
    std::unique_ptr<std::atomic<uint64_t>[]> Bytes;
  };
  mutable std::once_flag DeclaredDataRead;
  mutable DeclaredData Declared;
  const DeclaredData &declaredData() const;
  /// The bytes of the declared object \p Index, or zero.
  uint64_t declaredBytes(size_t Index) const;
  /// The declared object at \p Addr, or the number of them where none begins.
  size_t declaredAt(va_t Addr) const;
  va_t addressOf(const pdb_loader_detail::DataDeclaration &Object) const {
    return resolveVA(Object.Section, Object.Offset);
  }
  /// The declared objects of \p Addr's section nearest to it: where the last
  /// at or before it and the first after it begin.
  std::pair<std::optional<va_t>, std::optional<va_t>>
  declaredAround(va_t Addr) const;
  /// Adds the declared objects that no public names to those the publics
  /// name. What an object takes and its type are read when someone asks.
  void publishDeclaredData();
  /// The declared objects someone asked for, with their types. Guarded by
  /// PublicMutex.
  mutable std::map<va_t, DataObjectSym> TypedDataObjects;
  /// The functions only a procedure read for its locals has named, and those
  /// whose code several functions share.  Reading a procedure comes when a run
  /// first asks, so no name a run reads ahead of that comes from it, and a
  /// name shared code is shown as says not which function a caller means
  /// (functionName).
  mutable std::set<va_t> ProcedureNamedFunctions;
  /// The variables of each function read for them, by their offsets, and the
  /// offsets more than one of a function's variables claims. Guarded by
  /// LocalMutex.
  using VariableTable = std::map<va_t, std::map<int64_t, VariableSym>>;
  using VariableOffsets = std::map<va_t, std::set<int64_t>>;
  mutable VariableTable Locals;
  mutable VariableTable StackPointerLocals;
  mutable VariableOffsets AmbiguousLocalOffsets;
  mutable VariableOffsets AmbiguousStackPointerOffsets;
  /// What a procedure read for its locals keeps in its frame.  The variables
  /// get their types when someone first asks for one.  Guarded by LocalMutex.
  struct FrameContents {
    std::vector<pdb_loader_detail::FrameLocal> Locals;
    std::optional<FrameVariables> Variables;
  };
  mutable std::map<va_t, FrameContents> Frames;
  /// The functions the image gives a frame register, by their entries.
  std::vector<pdb_loader_detail::FrameRegister> FrameRegisters;
  /// The variables of \p Frame by their places.
  const FrameVariables &variablesOf(FrameContents &Frame) const;
  mutable std::set<uint32_t> LoadedModules;
  mutable std::set<va_t> LoadedLocalVAs;
  /// After a complete module walk that did not find the requested VA, every
  /// procedure start in that module is known. Later `--func` unwind ActionVAs
  /// in the same CU must not rescan the symbol stream.
  mutable std::set<uint32_t> FullyIndexedLocalModules;
  /// Next unread symbol offset after a requested `ProcSym` closed. A later
  /// miss in the same CU resumes here instead of walking the prefix again.
  mutable std::map<uint32_t, uint32_t> LocalIndexResume;
  mutable std::map<uint32_t, std::set<va_t>> ModuleProcedureVAs;
  /// Stream offset of each seen `ProcSym`. A later request for a prefix
  /// callee seeks here instead of replaying the CU head.
  mutable std::map<uint32_t, std::map<va_t, uint32_t>> ModuleProcedureOffs;
  /// The debug stream of each module ensureLocalsForAddress() has opened,
  /// for its later procedures: opening one reads the module's descriptor
  /// and substream headers again.  None for a module that has no stream to
  /// open, as no module of a stripped PDB has, which is then not asked
  /// again.  Guarded by LocalMutex.
  mutable std::map<uint32_t, std::optional<llvm::pdb::ModuleDebugStreamRef>>
      LocalModuleStreams;
  /// What the compilers of a module say of its procedures' types, by the
  /// offset of the record that says it, for the procedures after it.  A walk
  /// of the module reaches it before them.  Guarded by LocalMutex.
  mutable std::map<uint32_t,
                   std::map<uint32_t, pdb_loader_detail::ModuleSource>>
      ModuleSources;
  /// The source of the procedure at \p Offset of a module's symbols.
  pdb_loader_detail::ModuleSource sourceAt(uint32_t ModuleIndex,
                                           uint32_t Offset) const {
    const auto Module = ModuleSources.find(ModuleIndex);
    if (Module == ModuleSources.end())
      return {};
    const auto After = Module->second.upper_bound(Offset);
    return After == Module->second.begin() ? pdb_loader_detail::ModuleSource()
                                           : std::prev(After)->second;
  }
  /// \p Record as a function takes or returns it that \p Passing describes.
  TypeRef passedAs(const TypeRef &Record, NdRecordPassing Passing) const;
  /// Its results.  Guarded by TypeMutex.
  mutable std::map<std::pair<const NdType *, NdRecordPassing>, TypeRef>
      PassedRecords;
  /// What the modules state of their procedures, and how one of each distinct
  /// signature is called, both read when first asked for.
  mutable std::once_flag SignaturesRead;
  mutable ProcedureSignatures Signatures;
  mutable std::once_flag CallsRead;
  mutable std::vector<std::optional<FunctionSym>> Calls;
  /// How code is called of which \p Alike states every type, by the scalars
  /// that pass.
  std::optional<FunctionSym>
  statedCall(llvm::ArrayRef<ProcedureSignatures::Place> Alike) const;
  /// The same with the types that the source names in place of the scalars,
  /// where every type names the same one.
  std::optional<FunctionSym>
  namedCall(llvm::ArrayRef<ProcedureSignatures::Place> Alike) const;
  /// namedCall() of a call through a pointer whose type is stated once, by
  /// that type, and of an entry several procedures share.
  mutable std::mutex NamedCallsMutex;
  mutable std::map<uint32_t, std::optional<FunctionSym>> CallSiteTypes;
  mutable std::map<va_t, std::optional<FunctionSym>> SharedEntries;
  /// Gives \p Function, how code of the type \p Type is called, the types the
  /// source names in place of the scalars that pass.
  void nameCallTypes(FunctionSym &Function,
                     llvm::codeview::TypeIndex Type) const;
  mutable std::mutex RecordParameterMutex;
  mutable std::set<uint32_t> RecordParameterModules;
  mutable std::map<va_t, std::vector<AuthenticatedRecordParameter>>
      RecordParameters;
  mutable std::map<va_t, AuthenticatedRecordParameter> RecordReturns;
  mutable std::map<va_t, AuthenticatedReturnValueState> ProcedureReturns;
  mutable std::mutex LocalMutex;
  mutable std::mutex PublicMutex;
  mutable std::mutex TypeMutex;
  /// Held while a type is made or a record's members are read, which take
  /// TypeMutex for each step: another thread waits for the whole type instead
  /// of taking one that has no pointee or no members yet.
  mutable std::recursive_mutex TypeBuildMutex;
  /// First `getPDBTpiStream` on a large companion is tens of milliseconds.
  /// Run it after publics so `--func` CFG / Med / High overlap the open.
  mutable std::mutex TypePrefetchMutex;
  mutable std::thread TypePrefetch;

  void startTypePrefetch() {
    TypePrefetch = std::thread([this] { prefetchTypeStreams(); });
  }
  void joinTypePrefetch() const {
    std::lock_guard<std::mutex> Guard(TypePrefetchMutex);
    if (TypePrefetch.joinable())
      TypePrefetch.join();
  }
  void prefetchTypeStreams() const {
    llvm::pdb::TpiStream *TpiS = nullptr;
    llvm::pdb::TpiStream *IpiS = nullptr;
    if (Native) {
      llvm::pdb::PDBFile &PDB = Native->getPDBFile();
      if (PDB.hasPDBTpiStream()) {
        if (auto StreamOr = PDB.getPDBTpiStream())
          TpiS = &*StreamOr;
        else
          llvm::consumeError(StreamOr.takeError());
      }
      if (PDB.hasPDBIpiStream()) {
        if (auto StreamOr = PDB.getPDBIpiStream())
          IpiS = &*StreamOr;
        else
          llvm::consumeError(StreamOr.takeError());
      }
    }
    std::lock_guard<std::mutex> Guard(TypeMutex);
    if (!Tpi.Indexed) {
      Tpi.Stream = TpiS;
      Tpi.Valid = TpiS != nullptr;
      Tpi.Indexed = true;
    }
    if (!Ipi.Indexed) {
      Ipi.Stream = IpiS;
      Ipi.Valid = IpiS != nullptr;
      Ipi.Indexed = true;
    }
  }
  ~Impl() { joinTypePrefetch(); }

  struct TypeGraph {
    bool Indexed = false;
    bool Valid = false;
    llvm::pdb::TpiStream *Stream = nullptr;
    std::map<uint32_t, TypeRef> Cache;
  };
  mutable TypeGraph Tpi;
  mutable TypeGraph Ipi;
  enum class RecordMembers { Unread, Reading, Read };
  /// Named TPI records remember their field list so pointer pointees can
  /// stay name-only until \ref completeType / a Fields walk.
  struct RecordMeta {
    llvm::codeview::TypeIndex FieldList;
    bool UseIpi = false;
    RecordMembers Members = RecordMembers::Unread;
  };
  mutable std::map<const NdType *, RecordMeta> RecordFields;
  /// How many records' members are being read, one inside the other.  Guarded
  /// by TypeBuildMutex.
  mutable unsigned RecordsBeingRead = 0;
  uint16_t PtrSize = 8;

  /// Whether the records a value of the type holds have their members.
  enum class TpiWalk { Named, Fields };

  bool ImageIdentityAuthenticated = false;
  bool UserSelectedForAnalysis = false;
  bool FunctionSignaturesAuthenticated = false;
  bool ObjectExtentsAuthenticated = false;
  bool ReturnDeclarationsAuthenticated = false;
  bool Loaded = false;

  bool hasAnalysisAuthority() const {
    return ImageIdentityAuthenticated || UserSelectedForAnalysis;
  }

  va_t resolveVA(uint16_t Seg, uint32_t Off) const {
    if (Seg == 0 || Seg > Sections.size())
      return 0;
    const PDBSectionSpan &Owner = Sections[Seg - 1];
    if (Off >= Owner.Size || Off > InvalidVA - Owner.VA)
      return 0;
    return Owner.VA + Off;
  }

  const ModuleRange *contributionForVA(va_t Addr) const {
    const auto It = std::upper_bound(Contribs.begin(), Contribs.end(), Addr,
                                     [](va_t Value, const ModuleRange &Range) {
                                       return Value < Range.Start;
                                     });
    if (It == Contribs.begin() || Addr >= std::prev(It)->End)
      return nullptr;
    return &*std::prev(It);
  }

  std::optional<uint16_t> moduleForVA(va_t Addr) const {
    if (const auto *Range = contributionForVA(Addr))
      return Range->Module;
    return std::nullopt;
  }

  bool hasLazyPublics() const {
    return PublicSymStream && !PublicAddrBytes.empty() &&
           PublicAddrBytes.size() % sizeof(uint32_t) == 0;
  }

  uint32_t publicCount() const {
    return static_cast<uint32_t>(PublicAddrBytes.size() / sizeof(uint32_t));
  }

  llvm::Error readPublic(uint32_t Index,
                         pdb_loader_detail::ParsedPublicSym32 &Out) const {
    if (!PublicSymStream || Index >= publicCount())
      return pdbLoadError("publics index is out of range");
    const uint32_t RecordOff = llvm::support::endian::read32le(
        PublicAddrBytes.data() + Index * sizeof(uint32_t));
    return parsePublicSym32FromStream(llvm::BinaryStreamRef(*PublicSymStream),
                                      RecordOff, Out);
  }

  std::optional<std::pair<uint16_t, uint32_t>> sectOffForVA(va_t Addr) const {
    for (size_t I = 0; I < Sections.size(); ++I) {
      const PDBSectionSpan &Owner = Sections[I];
      if (Addr < Owner.VA || Addr - Owner.VA >= Owner.Size)
        continue;
      return std::make_pair(static_cast<uint16_t>(I + 1),
                            static_cast<uint32_t>(Addr - Owner.VA));
    }
    return std::nullopt;
  }

  /// Publish what the publics at \p Addr say.  A conflicting pair of names
  /// is not a semantic identity source, matching the full-scan
  /// FunctionNameRegistry policy: code of several functions is shown by one
  /// of their names, which functionName() does not answer with.
  llvm::Error ingestPublicAt(va_t Addr, bool Strict) const {
    std::lock_guard<std::mutex> Guard(PublicMutex);
    if (Addr == 0 || !hasLazyPublics())
      return llvm::Error::success();
    if (Functions.count(Addr) || DataObjects.count(Addr) ||
        AbsentPublics.count(Addr))
      return llvm::Error::success();

    const auto Key = sectOffForVA(Addr);
    if (!Key) {
      AbsentPublics.insert(Addr);
      return llvm::Error::success();
    }

    const uint32_t Count = publicCount();
    uint32_t Lo = 0;
    uint32_t Hi = Count;
    while (Lo < Hi) {
      const uint32_t Mid = Lo + (Hi - Lo) / 2;
      pdb_loader_detail::ParsedPublicSym32 Pub;
      if (auto Err = readPublic(Mid, Pub)) {
        if (Strict)
          return Err;
        llvm::consumeError(std::move(Err));
        Hi = Mid;
        continue;
      }
      if (std::tie(Pub.Segment, Pub.Offset) < std::tie(Key->first, Key->second))
        Lo = Mid + 1;
      else
        Hi = Mid;
    }

    pdb_loader_detail::FunctionNameRegistry FunctionNames;
    pdb_loader_detail::FunctionNameRegistry DataNames;
    bool Found = false;
    for (uint32_t I = Lo; I < Count; ++I) {
      pdb_loader_detail::ParsedPublicSym32 Pub;
      if (auto Err = readPublic(I, Pub)) {
        if (Strict)
          return Err;
        llvm::consumeError(std::move(Err));
        break;
      }
      if (std::tie(Pub.Segment, Pub.Offset) !=
          std::tie(Key->first, Key->second))
        break;
      Found = true;
      if (Pub.IsFunction)
        FunctionNames.observe(Addr, Pub.Name);
      else
        DataNames.observe(Addr, Pub.Name);
    }

    std::move(FunctionNames)
        .consume([&](va_t, pdb_loader_detail::FunctionNameState State,
                     std::string &&Name) {
          if (Name.empty())
            return;
          FunctionSym &FS = Functions[Addr];
          FS.Addr = Addr;
          FS.Name = std::move(Name);
          if (State == pdb_loader_detail::FunctionNameState::Unique)
            return;
          FS.Origin = NameOrigin::Analysis;
          ProcedureNamedFunctions.insert(Addr);
        });
    if (const std::optional<std::string> Name = DataNames.name(Addr)) {
      DataObjectSym &Obj = DataObjects[Addr];
      Obj.Name = *Name;
      Obj.Addr = Addr;
      Obj.Size = 0;
      Obj.IsBuffer = false;
    }
    if (!Functions.count(Addr) && !DataObjects.count(Addr))
      AbsentPublics.insert(Addr);
    (void)Found;
    return llvm::Error::success();
  }

  /// The index, in the publics' address map, of the first public past the
  /// section and offset \p Key.
  uint32_t firstPublicAfter(const std::pair<uint16_t, uint32_t> &Key) const {
    uint32_t Lo = 0;
    uint32_t Hi = publicCount();
    while (Lo < Hi) {
      const uint32_t Mid = Lo + (Hi - Lo) / 2;
      pdb_loader_detail::ParsedPublicSym32 Pub;
      if (auto Err = readPublic(Mid, Pub)) {
        llvm::consumeError(std::move(Err));
        Hi = Mid;
        continue;
      }
      if (std::tie(Pub.Segment, Pub.Offset) <= std::tie(Key.first, Key.second))
        Lo = Mid + 1;
      else
        Hi = Mid;
    }
    return Lo;
  }

  /// The publics nearest \p Addr in its section, through the publics'
  /// address map: the last at or before it and the first after it.
  std::pair<std::optional<va_t>, std::optional<va_t>>
  publicsAround(va_t Addr) const {
    std::lock_guard<std::mutex> Guard(PublicMutex);
    if (!hasLazyPublics())
      return {};
    const auto Key = sectOffForVA(Addr);
    if (!Key)
      return {};
    const uint32_t Lo = firstPublicAfter(*Key);
    // A public of the same section, as an address.
    const auto AddressOf = [&](uint32_t Index) -> std::optional<va_t> {
      pdb_loader_detail::ParsedPublicSym32 Pub;
      if (auto Err = readPublic(Index, Pub)) {
        llvm::consumeError(std::move(Err));
        return std::nullopt;
      }
      if (Pub.Segment != Key->first)
        return std::nullopt;
      return Sections[Pub.Segment - 1].VA + Pub.Offset;
    };
    std::optional<va_t> Before, After;
    if (Lo > 0)
      Before = AddressOf(Lo - 1);
    if (Lo < publicCount())
      After = AddressOf(Lo);
    return {Before, After};
  }

  /// The last data object of \p Addr's section at or before it, among the
  /// symbols read in whole, when no function begins between the two.
  std::optional<va_t> materializedDataBefore(va_t Addr) const {
    std::lock_guard<std::mutex> Guard(PublicMutex);
    auto Data = DataObjects.upper_bound(Addr);
    if (Data == DataObjects.begin())
      return std::nullopt;
    --Data;
    if (auto Function = Functions.upper_bound(Addr);
        Function != Functions.begin() &&
        std::prev(Function)->first >= Data->first)
      return std::nullopt;
    const auto Where = sectOffForVA(Addr);
    const auto Object = sectOffForVA(Data->first);
    if (!Where || !Object || Where->first != Object->first)
      return std::nullopt;
    return Data->first;
  }

  /// The last public of \p Addr's section at or before it, through the
  /// publics' address map, and whether one of the publics there names a
  /// function.
  std::optional<std::pair<va_t, bool>> publicAtOrBefore(va_t Addr) const {
    std::lock_guard<std::mutex> Guard(PublicMutex);
    if (!hasLazyPublics())
      return std::nullopt;
    const auto Key = sectOffForVA(Addr);
    if (!Key)
      return std::nullopt;
    std::optional<std::pair<uint16_t, uint32_t>> At;
    bool IsFunction = false;
    for (uint32_t I = firstPublicAfter(*Key); I-- > 0;) {
      pdb_loader_detail::ParsedPublicSym32 Pub;
      if (auto Err = readPublic(I, Pub)) {
        llvm::consumeError(std::move(Err));
        break;
      }
      if (!At) {
        if (Pub.Segment != Key->first)
          return std::nullopt;
        At.emplace(Pub.Segment, Pub.Offset);
      } else if (std::pair(Pub.Segment, Pub.Offset) != *At) {
        break;
      }
      IsFunction |= Pub.IsFunction;
    }
    if (!At)
      return std::nullopt;
    return std::pair{Sections[At->first - 1].VA + At->second, IsFunction};
  }

  std::optional<AuthenticatedRecordParameter>
  recordParameter(llvm::codeview::TypeIndex TI, uint64_t Register) const;
  AuthenticatedReturnValueState
  returnDeclaration(llvm::codeview::TypeIndex TI) const;
  void loadRecordParameters(uint32_t ModuleIndex) const;
  void ensureGraph(TypeGraph &Graph, bool UseIpi) const;
  void noteRecordFields(const TypeRef &Named,
                        llvm::codeview::TypeIndex FieldList, bool UseIpi) const;
  void ensureRecordFields(const TypeRef &Ty) const;
  /// ensureRecordFields() of each record a value of the type \p Ty holds.  What
  /// it points to is read when it is asked for.
  void ensureValueFields(const TypeRef &Ty) const;
  void materializeVariableType(VariableSym &VS) const;
  /// The variable of the function at \p FuncAddr that \p Variables holds at
  /// \p Offset, with its type.
  std::optional<VariableSym> variableAt(VariableTable &Variables,
                                        const VariableOffsets &Ambiguous,
                                        va_t FuncAddr, int64_t Offset) const;
  TypeRef resolveIndex(TypeGraph &Graph, llvm::codeview::TypeIndex TI,
                       bool UseIpi, int Depth,
                       TpiWalk Walk = TpiWalk::Fields) const;
  TypeRef resolveRecord(llvm::codeview::CVType CV, bool UseIpi, int Depth,
                        llvm::codeview::TypeIndex Self) const;
  TypeRef resolveTpi(llvm::codeview::TypeIndex TI, int Depth = 0,
                     TpiWalk Walk = TpiWalk::Fields) const;
  TypeRef resolveIpi(llvm::codeview::TypeIndex TI, int Depth = 0,
                     TpiWalk Walk = TpiWalk::Fields) const;
  void attachDisplayFields(const TypeRef &Record,
                           llvm::codeview::TypeIndex FieldList, bool UseIpi,
                           int Depth) const;
  TypeRef functionTypeFromType(llvm::codeview::TypeIndex TI,
                               bool FromIpi) const;
  std::optional<llvm::codeview::CVType>
  loadType(TypeGraph &Graph, bool UseIpi, llvm::codeview::TypeIndex TI) const;
  bool visitProcedureType(
      llvm::codeview::TypeIndex TI, bool FromIpi,
      const llvm::function_ref<
          void(llvm::codeview::TypeIndex, llvm::codeview::CallingConvention,
               llvm::codeview::TypeIndex, llvm::codeview::FunctionOptions)> &Fn)
      const;
};

void PDBDebugContext::Impl::ensureGraph(TypeGraph &Graph, bool UseIpi) const {
  if (Graph.Indexed)
    return;
  Graph.Indexed = true;
  if (!Native)
    return;
  llvm::pdb::PDBFile &PDB = Native->getPDBFile();
  if (UseIpi ? !PDB.hasPDBIpiStream() : !PDB.hasPDBTpiStream())
    return;
  auto StreamOr = UseIpi ? PDB.getPDBIpiStream() : PDB.getPDBTpiStream();
  if (!StreamOr) {
    llvm::consumeError(StreamOr.takeError());
    return;
  }
  Graph.Stream = &*StreamOr;
  Graph.Valid = Graph.Stream != nullptr;
}

void PDBDebugContext::Impl::noteRecordFields(
    const TypeRef &Named, llvm::codeview::TypeIndex FieldList,
    bool UseIpi) const {
  if (!Named || FieldList.isNoneType() || FieldList.isSimple())
    return;
  std::lock_guard<std::mutex> Guard(TypeMutex);
  RecordFields.insert_or_assign(Named.get(), RecordMeta{FieldList, UseIpi});
}

void PDBDebugContext::Impl::ensureRecordFields(const TypeRef &Ty) const {
  TypeRef Cur = Ty;
  while (Cur && Cur->Kind == NdTypeKind::Ptr)
    Cur = Cur->Pointee;
  if (!Cur || Cur->Kind != NdTypeKind::Struct)
    return;
  const auto MembersAre = [&](RecordMembers State) {
    std::lock_guard<std::mutex> Guard(TypeMutex);
    const auto It = RecordFields.find(Cur.get());
    return It == RecordFields.end() || It->second.Members == State;
  };
  if (MembersAre(RecordMembers::Read))
    return;
  // Another thread that reads them has the lock until they are all there.
  std::lock_guard<std::recursive_mutex> Building(TypeBuildMutex);
  // A record this deep in others is read when it is asked for itself.
  if (!MembersAre(RecordMembers::Unread) ||
      RecordsBeingRead >= limits::debug::kPDBNestedRecordLimit)
    return;
  RecordMeta Meta;
  {
    std::lock_guard<std::mutex> Guard(TypeMutex);
    RecordMeta &Known = RecordFields.at(Cur.get());
    Known.Members = Cur->FieldDisplayNames.empty() ? RecordMembers::Reading
                                                   : RecordMembers::Read;
    Meta = Known;
  }
  if (Meta.Members == RecordMembers::Read)
    return;
  ++RecordsBeingRead;
  attachDisplayFields(Cur, Meta.FieldList, Meta.UseIpi, 0);
  --RecordsBeingRead;
  std::lock_guard<std::mutex> Guard(TypeMutex);
  RecordFields.at(Cur.get()).Members = RecordMembers::Read;
}

void PDBDebugContext::Impl::ensureValueFields(const TypeRef &Ty) const {
  if (!Ty)
    return;
  if (Ty->Kind == NdTypeKind::Struct) {
    ensureRecordFields(Ty);
  } else if (Ty->Kind == NdTypeKind::Array) {
    ensureValueFields(Ty->ElemType);
  } else if (Ty->Kind == NdTypeKind::Func) {
    ensureValueFields(Ty->RetType);
    for (const TypeRef &Param : Ty->ParamTypes)
      ensureValueFields(Param);
  }
}

TypeRef PDBDebugContext::Impl::passedAs(const TypeRef &Record,
                                        NdRecordPassing Passing) const {
  // Every use of the type shares Record, and others may be attaching its
  // members, so this is a record of its own that lists the same ones.
  std::lock_guard<std::recursive_mutex> Building(TypeBuildMutex);
  std::optional<RecordMeta> Fields;
  {
    std::lock_guard<std::mutex> Guard(TypeMutex);
    if (const auto It = PassedRecords.find({Record.get(), Passing});
        It != PassedRecords.end())
      return It->second;
    if (const auto It = RecordFields.find(Record.get());
        It != RecordFields.end())
      Fields = It->second;
  }
  const TypeRef Passed =
      NdType::makeNamedRecord(Record->SourceName, Record->Size);
  Passed->Passing = Passing;
  if (Fields) {
    noteRecordFields(Passed, Fields->FieldList, Fields->UseIpi);
    ensureRecordFields(Passed);
  }
  std::lock_guard<std::mutex> Guard(TypeMutex);
  return PassedRecords.try_emplace({Record.get(), Passing}, Passed)
      .first->second;
}

void PDBDebugContext::Impl::materializeVariableType(VariableSym &VS) const {
  if (VS.Type || VS.TypeId == 0)
    return;
  VS.Type = resolveTpi(llvm::codeview::TypeIndex(VS.TypeId));
}

const FrameVariables &
PDBDebugContext::Impl::variablesOf(FrameContents &Frame) const {
  if (!Frame.Variables) {
    Frame.Variables.emplace();
    for (pdb_loader_detail::FrameLocal &Local : Frame.Locals) {
      materializeVariableType(Local.Variable);
      if (Local.Place)
        Frame.Variables->add(*Local.Place, std::move(Local.Variable));
      else
        Frame.Variables->addElsewhere(Local.Variable);
    }
    Frame.Variables->settle();
    Frame.Locals = {};
  }
  return *Frame.Variables;
}

TypeRef PDBDebugContext::Impl::resolveIndex(TypeGraph &Graph,
                                            llvm::codeview::TypeIndex TI,
                                            bool UseIpi, int Depth,
                                            TpiWalk Walk) const {
  joinTypePrefetch();
  if (Depth > ::neverd::limits::debug::
                  kPDBLoaderPDBDebugContextImplResolveIndexDepthLimit ||
      TI.isNoneType())
    return {};
  if (TI.isSimple())
    return pdb_loader_detail::primitiveType(TI, PtrSize);

  const uint32_t Index = TI.getIndex();
  const auto Made = [&]() -> TypeRef {
    std::lock_guard<std::mutex> Guard(TypeMutex);
    const auto It = Graph.Cache.find(Index);
    return It == Graph.Cache.end() ? TypeRef() : It->second;
  };
  TypeRef Result = Made();
  if (!Result) {
    std::lock_guard<std::recursive_mutex> Building(TypeBuildMutex);
    llvm::codeview::CVType CV;
    {
      std::lock_guard<std::mutex> Guard(TypeMutex);
      ensureGraph(Graph, UseIpi);
      if (!Graph.Valid || !Graph.Stream)
        return {};
      if (const auto It = Graph.Cache.find(Index); It != Graph.Cache.end()) {
        // One that cannot be read, or that holds itself without a record
        // between, as no compiler writes it.
        if (!It->second)
          return {};
        Result = It->second;
      } else {
        auto TypeOr = Graph.Stream->tryGetType(TI);
        if (!TypeOr)
          return {};
        CV = *TypeOr;
        if (!isNamedRecord(CV.kind()))
          Graph.Cache.emplace(Index, TypeRef{});
      }
    }
    if (!Result) {
      // A record is here before its members are read, which may point to it.
      Result = resolveRecord(CV, UseIpi, Depth, TI);
      std::lock_guard<std::mutex> Guard(TypeMutex);
      Graph.Cache[Index] = Result;
    }
  }
  if (Walk == TpiWalk::Fields)
    ensureValueFields(Result);
  return Result;
}

TypeRef
PDBDebugContext::Impl::resolveRecord(llvm::codeview::CVType CV, bool UseIpi,
                                     int Depth,
                                     llvm::codeview::TypeIndex Self) const {
  using LK = llvm::codeview::TypeLeafKind;
  auto Recurse = [&](llvm::codeview::TypeIndex Next) -> TypeRef {
    return resolveTpi(Next, Depth + 1, TpiWalk::Named);
  };
  // Procedure and member-function records share the same fixed parameters
  // and trailing no-type marker. Never truncate an inconsistent list or
  // replace an unreadable signature with a zero-argument function.
  const auto FunctionType = [&](const auto &Rec) -> TypeRef {
    TypeRef Return = Rec.ReturnType.isNoneType() ? NdType::makeVoid()
                                                 : Recurse(Rec.ReturnType);
    auto Function = NdType::makeFunc(
        Return, {}, types::codeViewCallingConvention(Rec.CallConv, PtrSize));
    if (Rec.ArgumentList.isNoneType() && Rec.ParameterCount == 0)
      return Function;
    llvm::codeview::CVType ArgCV;
    bool HaveArgs = false;
    {
      std::lock_guard<std::mutex> Guard(TypeMutex);
      TypeGraph &Graph = UseIpi ? Ipi : Tpi;
      ensureGraph(Graph, UseIpi);
      if (Graph.Valid && Graph.Stream && !Rec.ArgumentList.isSimple()) {
        if (auto TypeOr = Graph.Stream->tryGetType(Rec.ArgumentList)) {
          ArgCV = *TypeOr;
          HaveArgs = true;
        }
      }
    }
    llvm::codeview::ArgListRecord Args;
    bool Valid = HaveArgs;
    if (Valid) {
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(ArgCV, Args)) {
        llvm::consumeError(std::move(Err));
        Valid = false;
      }
    }
    const auto Parameters =
        Valid ? types::codeViewFunctionParameters(
                    Rec.ParameterCount, Args.ArgIndices.size(),
                    [&](size_t I) { return Args.ArgIndices[I].isNoneType(); })
              : std::nullopt;
    if (!Parameters) {
      Function->RetType.reset();
      return Function;
    }
    Function->FunctionVariadic = Parameters->Variadic;
    for (size_t I = 0; I < Parameters->FixedCount; ++I)
      Function->ParamTypes.push_back(Recurse(Args.ArgIndices[I]));
    return Function;
  };

  switch (CV.kind()) {
  case LK::LF_MODIFIER: {
    llvm::codeview::ModifierRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return Recurse(Rec.ModifiedType);
  }
  case LK::LF_POINTER: {
    llvm::codeview::PointerRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    TypeRef Pointee = Recurse(Rec.ReferentType);
    if (!Pointee)
      Pointee = NdType::makeVoid();
    auto Ptr = NdType::makePtr(Pointee);
    if (const uint8_t Size = Rec.getSize())
      Ptr->Size = Size;
    else
      Ptr->Size = PtrSize;
    return Ptr;
  }
  case LK::LF_ARRAY: {
    llvm::codeview::ArrayRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    TypeRef Elem = Recurse(Rec.ElementType);
    if (!Elem)
      return {};
    uint32_t Count = 0;
    if (Elem->Size > 0 && Rec.Size > 0 && Rec.Size % Elem->Size == 0 &&
        Rec.Size / Elem->Size <= std::numeric_limits<uint32_t>::max())
      Count = static_cast<uint32_t>(Rec.Size / Elem->Size);
    return NdType::makeArray(Elem, Count, boundedTypeSize(Rec.Size));
  }
  case LK::LF_CLASS:
  case LK::LF_STRUCTURE:
  case LK::LF_INTERFACE:
  case LK::LF_UNION: {
    llvm::codeview::ClassRecord Rec;
    if (CV.kind() == LK::LF_UNION) {
      llvm::codeview::UnionRecord Union;
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(CV, Union)) {
        llvm::consumeError(std::move(Err));
        return {};
      }
      const std::string Name =
          udtSpelling(Union.getName(), Union.getUniqueName());
      if (Name.empty())
        return {};
      if (Union.isForwardRef() && !Self.isNoneType()) {
        std::optional<llvm::codeview::TypeIndex> Full;
        {
          std::lock_guard<std::mutex> Guard(TypeMutex);
          TypeGraph &Graph = UseIpi ? Ipi : Tpi;
          ensureGraph(Graph, UseIpi);
          if (Graph.Valid && Graph.Stream) {
            auto FullOr = Graph.Stream->findFullDeclForForwardRef(Self);
            if (FullOr)
              Full = *FullOr;
            else
              llvm::consumeError(FullOr.takeError());
          }
        }
        if (Full && *Full != Self)
          return Recurse(*Full);
      }
      TypeRef Named =
          NdType::makeNamedRecord(Name, boundedTypeSize(Union.getSize()));
      Named->Passing = NdRecordPassing::Microsoft;
      noteRecordFields(Named, Union.getFieldList(), UseIpi);
      return Named;
    }
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    const std::string Name = udtSpelling(Rec.getName(), Rec.getUniqueName());
    if (Name.empty())
      return {};
    if (Rec.isForwardRef() && !Self.isNoneType()) {
      std::optional<llvm::codeview::TypeIndex> Full;
      {
        std::lock_guard<std::mutex> Guard(TypeMutex);
        TypeGraph &Graph = UseIpi ? Ipi : Tpi;
        ensureGraph(Graph, UseIpi);
        if (Graph.Valid && Graph.Stream) {
          auto FullOr = Graph.Stream->findFullDeclForForwardRef(Self);
          if (FullOr)
            Full = *FullOr;
          else
            llvm::consumeError(FullOr.takeError());
        }
      }
      if (Full && *Full != Self)
        return Recurse(*Full);
    }
    // The program follows the Microsoft C++ ABI, whose class traits PDB
    // does not record.
    TypeRef Named =
        NdType::makeNamedRecord(Name, boundedTypeSize(Rec.getSize()));
    Named->Passing = NdRecordPassing::Microsoft;
    noteRecordFields(Named, Rec.getFieldList(), UseIpi);
    return Named;
  }
  case LK::LF_ENUM: {
    llvm::codeview::EnumRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    const std::string Name = udtSpelling(Rec.getName(), Rec.getUniqueName());
    if (Name.empty())
      return {};
    if (Rec.isForwardRef() && !Self.isNoneType()) {
      std::optional<llvm::codeview::TypeIndex> Full;
      {
        std::lock_guard<std::mutex> Guard(TypeMutex);
        TypeGraph &Graph = UseIpi ? Ipi : Tpi;
        ensureGraph(Graph, UseIpi);
        if (Graph.Valid && Graph.Stream) {
          auto FullOr = Graph.Stream->findFullDeclForForwardRef(Self);
          if (FullOr)
            Full = *FullOr;
          else
            llvm::consumeError(FullOr.takeError());
        }
      }
      if (Full && *Full != Self)
        return Recurse(*Full);
    }
    // An enumeration is as wide and signed as its underlying integer, which
    // a convention passes it as.
    const TypeRef Underlying = Recurse(Rec.getUnderlyingType());
    TypeRef Named = NdType::makeNamedRecord(
        Name,
        Underlying && Underlying->Kind == NdTypeKind::Int ? Underlying->Size
                                                          : 0,
        true);
    if (Underlying && Underlying->Kind == NdTypeKind::Int)
      Named->IsSigned = Underlying->IsSigned;
    noteRecordFields(Named, Rec.getFieldList(), UseIpi);
    return Named;
  }
  case LK::LF_PROCEDURE: {
    llvm::codeview::ProcedureRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return FunctionType(Rec);
  }
  case LK::LF_MFUNCTION: {
    llvm::codeview::MemberFunctionRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return FunctionType(Rec);
  }
  case LK::LF_BITFIELD: {
    llvm::codeview::BitFieldRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return Recurse(Rec.Type);
  }
  case LK::LF_FUNC_ID: {
    llvm::codeview::FuncIdRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return Recurse(Rec.FunctionType);
  }
  case LK::LF_MFUNC_ID: {
    llvm::codeview::MemberFuncIdRecord Rec;
    if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(CV, Rec)) {
      llvm::consumeError(std::move(Err));
      return {};
    }
    return Recurse(Rec.FunctionType);
  }
  default:
    return {};
  }
}

const PDBDebugContext::Impl::DeclaredData &
PDBDebugContext::Impl::declaredData() const {
  std::call_once(DeclaredDataRead, [&] {
    if (!Native || SymbolRecordStream == llvm::pdb::kInvalidStreamIndex)
      return;
    const llvm::pdb::PDBFile &File = Native->getPDBFile();
    Declared.Declarations =
        pdb_loader_detail::DataDeclarations(File, SymbolRecordStream);
    Declared.Types =
        pdb_loader_detail::PDBTypeStream(File, llvm::pdb::StreamTPI);
    Declared.Bytes = std::make_unique<std::atomic<uint64_t>[]>(
        Declared.Declarations.objects().size());
  });
  return Declared;
}

uint64_t PDBDebugContext::Impl::declaredBytes(size_t Index) const {
  const DeclaredData &Data = declaredData();
  std::atomic<uint64_t> &Known = Declared.Bytes[Index];
  if (const uint64_t Bytes = Known.load(std::memory_order_relaxed))
    return Bytes - 1;
  pdb_loader_detail::PDBTypeStream::Reader Types(Data.Types);
  auto Extent = pdb_loader_detail::objectExtent(
      Types, Data.Declarations.objects()[Index].Type, PtrSize);
  if (!Extent.Named.isNoneType()) {
    joinTypePrefetch();
    std::lock_guard<std::mutex> Guard(TypeMutex);
    ensureGraph(Tpi, /*UseIpi=*/false);
    if (Tpi.Valid && Tpi.Stream) {
      auto Full = Tpi.Stream->findFullDeclForForwardRef(Extent.Named);
      if (!Full)
        llvm::consumeError(Full.takeError());
      else if (*Full != Extent.Named)
        Extent = pdb_loader_detail::objectExtent(Types, *Full, PtrSize);
    }
  }
  if (Extent.Bytes == std::numeric_limits<uint64_t>::max())
    Extent.Bytes = 0;
  Known.store(Extent.Bytes + 1, std::memory_order_relaxed);
  return Extent.Bytes;
}

size_t PDBDebugContext::Impl::declaredAt(va_t Addr) const {
  const auto Objects = declaredData().Declarations.objects();
  const auto Place = sectOffForVA(Addr);
  if (!Place)
    return Objects.size();
  const size_t Through =
      Declared.Declarations.countThrough(Place->first, Place->second);
  return Through && Objects[Through - 1].Section == Place->first &&
                 Objects[Through - 1].Offset == Place->second
             ? Through - 1
             : Objects.size();
}

std::pair<std::optional<va_t>, std::optional<va_t>>
PDBDebugContext::Impl::declaredAround(va_t Addr) const {
  const auto Objects = declaredData().Declarations.objects();
  const auto Place = sectOffForVA(Addr);
  if (!Place)
    return {};
  const size_t Through =
      Declared.Declarations.countThrough(Place->first, Place->second);
  std::optional<va_t> Before, After;
  if (Through && Objects[Through - 1].Section == Place->first)
    Before = addressOf(Objects[Through - 1]);
  if (Through < Objects.size() && Objects[Through].Section == Place->first)
    if (const va_t Next = addressOf(Objects[Through]))
      After = Next;
  return {Before, After};
}

void PDBDebugContext::Impl::publishDeclaredData() {
  const pdb_loader_detail::DataDeclarations &Declarations =
      declaredData().Declarations;
  auto Next = DataObjects.begin();
  va_t Last = 0;
  for (const auto &Object : Declarations.objects()) {
    const va_t Addr = addressOf(Object);
    if (Addr == 0)
      continue;
    // The sections lie in the order of their numbers as linkers write them.
    if (Addr < Last)
      Next = DataObjects.lower_bound(Addr);
    Last = Addr;
    while (Next != DataObjects.end() && Next->first < Addr)
      ++Next;
    if (Next != DataObjects.end() && Next->first == Addr)
      continue;
    std::string Name = Declarations.name(Object);
    if (Name.empty())
      continue;
    Next = DataObjects.try_emplace(Next, Addr);
    Next->second.Name = std::move(Name);
    Next->second.Addr = Addr;
  }
}

TypeRef PDBDebugContext::Impl::resolveTpi(llvm::codeview::TypeIndex TI,
                                          int Depth, TpiWalk Walk) const {
  return resolveIndex(Tpi, TI, /*UseIpi=*/false, Depth, Walk);
}

namespace {

bool isDisplayFieldName(llvm::StringRef Name) {
  if (Name.empty() ||
      (!std::isalpha(static_cast<unsigned char>(Name.front())) &&
       Name.front() != '_'))
    return false;
  return llvm::all_of(Name, [](char Ch) {
    return std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_';
  });
}

} // namespace

void PDBDebugContext::Impl::attachDisplayFields(
    const TypeRef &Record, llvm::codeview::TypeIndex FieldList, bool UseIpi,
    int Depth) const {
  if (!Record ||
      Depth > ::neverd::limits::debug::
                  kPDBLoaderPDBDebugContextImplAttachDisplayFieldsDepthLimit ||
      FieldList.isNoneType() || FieldList.isSimple())
    return;
  // Do not bail when names are already present: LF_FIELDLIST
  // continuations append onto the same record. A nonempty first chunk
  // used to drop later enumerators (string-id enums past ~1.8k).
  if (Record->FieldDisplayNames.size() >= limits::kMaxTpiDisplayFields)
    return;

  auto CV = loadType(UseIpi ? Ipi : Tpi, UseIpi, FieldList);
  if (!CV || CV->kind() != llvm::codeview::TypeLeafKind::LF_FIELDLIST)
    return;
  llvm::codeview::FieldListRecord List;
  if (auto Err = llvm::codeview::TypeDeserializer::deserializeAs(*CV, List)) {
    llvm::consumeError(std::move(Err));
    return;
  }

  struct Collector : llvm::codeview::TypeVisitorCallbacks {
    const Impl *Owner = nullptr;
    TypeRef Record;
    bool UseIpi = false;
    int Depth = 0;
    bool Failed = false;

    void add(uint64_t Off, llvm::StringRef Name, TypeRef Ty = {}) {
      if (Failed || Off > std::numeric_limits<uint16_t>::max() ||
          !isDisplayFieldName(Name) ||
          Record->FieldDisplayNames.size() >= limits::kMaxTpiDisplayFields)
        return;
      const uint16_t ByteOff = static_cast<uint16_t>(Off);
      const std::string Id = Name.str();
      for (size_t I = 0; I < Record->FieldDisplayOffsets.size(); ++I) {
        if (Record->FieldDisplayOffsets[I] != ByteOff)
          continue;
        if (Record->FieldDisplayNames[I] == Id)
          return;
        // Same offset, different name: keep both. A union overlay
        // (`_m_nRef` / `_m_pNext`) is resolved later by access width.
        // Clearing used to drop every name at the slot.
      }
      Record->FieldDisplayOffsets.push_back(ByteOff);
      Record->FieldDisplayNames.push_back(Id);
      Record->FieldDisplayTypes.push_back(std::move(Ty));
    }

    llvm::Error
    visitKnownMember(llvm::codeview::CVMemberRecord &,
                     llvm::codeview::DataMemberRecord &Field) override {
      add(Field.getFieldOffset(), Field.getName(),
          Owner->resolveTpi(Field.getType(), Depth + 1));
      return llvm::Error::success();
    }

    llvm::Error
    visitKnownMember(llvm::codeview::CVMemberRecord &,
                     llvm::codeview::EnumeratorRecord &Field) override {
      const llvm::APSInt Value = Field.getValue();
      if (Value.isNegative() || Value.getActiveBits() > 16)
        return llvm::Error::success();
      add(Value.getZExtValue(), Field.getName());
      return llvm::Error::success();
    }

    llvm::Error
    visitKnownMember(llvm::codeview::CVMemberRecord &,
                     llvm::codeview::BaseClassRecord &Base) override {
      if (Failed)
        return llvm::Error::success();
      TypeRef BaseTy = Owner->resolveTpi(Base.getBaseType(), Depth + 1);
      if (!BaseTy)
        return llvm::Error::success();
      const uint64_t BaseOff = Base.getBaseOffset();
      for (size_t I = 0; I < BaseTy->FieldDisplayOffsets.size(); ++I) {
        if (BaseTy->FieldDisplayNames[I].empty())
          continue;
        if (BaseOff >
            static_cast<uint64_t>(std::numeric_limits<uint16_t>::max()) -
                BaseTy->FieldDisplayOffsets[I]) {
          Failed = true;
          return llvm::Error::success();
        }
        TypeRef InnerTy;
        if (BaseTy->FieldDisplayTypes.size() ==
            BaseTy->FieldDisplayOffsets.size())
          InnerTy = BaseTy->FieldDisplayTypes[I];
        add(BaseOff + BaseTy->FieldDisplayOffsets[I],
            BaseTy->FieldDisplayNames[I], InnerTy);
      }
      return llvm::Error::success();
    }

    llvm::Error
    visitKnownMember(llvm::codeview::CVMemberRecord &,
                     llvm::codeview::ListContinuationRecord &Cont) override {
      if (!Failed)
        Owner->attachDisplayFields(Record, Cont.getContinuationIndex(), UseIpi,
                                   Depth + 1);
      return llvm::Error::success();
    }
  };

  Collector Visit;
  Visit.Owner = this;
  Visit.Record = Record;
  Visit.UseIpi = UseIpi;
  Visit.Depth = Depth;
  if (auto Err = llvm::codeview::visitMemberRecordStream(List.Data, Visit)) {
    llvm::consumeError(std::move(Err));
    Record->FieldDisplayNames.clear();
    Record->FieldDisplayOffsets.clear();
    Record->FieldDisplayTypes.clear();
    return;
  }
  if (Visit.Failed) {
    Record->FieldDisplayNames.clear();
    Record->FieldDisplayOffsets.clear();
    Record->FieldDisplayTypes.clear();
  }
}

TypeRef PDBDebugContext::Impl::resolveIpi(llvm::codeview::TypeIndex TI,
                                          int Depth, TpiWalk Walk) const {
  return resolveIndex(Ipi, TI, /*UseIpi=*/true, Depth, Walk);
}

DebugCallConv
pdb_loader_detail::debugCallConv(llvm::codeview::CallingConvention Call) {
  using CC = llvm::codeview::CallingConvention;
  switch (Call) {
  case CC::NearC:
  case CC::FarC:
    return DebugCallConv::Cdecl;
  case CC::NearStdCall:
  case CC::FarStdCall:
    return DebugCallConv::Stdcall;
  case CC::ThisCall:
    return DebugCallConv::Thiscall;
  case CC::NearFast:
  case CC::FarFast:
    return DebugCallConv::Fastcall;
  default:
    return DebugCallConv::Unknown;
  }
}

std::optional<llvm::codeview::CVType>
PDBDebugContext::Impl::loadType(TypeGraph &Graph, bool UseIpi,
                                llvm::codeview::TypeIndex TI) const {
  joinTypePrefetch();
  std::lock_guard<std::mutex> Guard(TypeMutex);
  ensureGraph(Graph, UseIpi);
  if (!Graph.Valid || !Graph.Stream || TI.isNoneType() || TI.isSimple())
    return std::nullopt;
  auto TypeOr = Graph.Stream->tryGetType(TI);
  if (!TypeOr)
    return std::nullopt;
  return *TypeOr;
}

bool PDBDebugContext::Impl::visitProcedureType(
    llvm::codeview::TypeIndex TI, bool FromIpi,
    const llvm::function_ref<void(
        llvm::codeview::TypeIndex ReturnTI, llvm::codeview::CallingConvention,
        llvm::codeview::TypeIndex ThisTI, llvm::codeview::FunctionOptions)> &Fn)
    const {
  llvm::codeview::TypeIndex Cur = TI;
  bool UseIpi = FromIpi;
  for (int Depth = 0;
       Depth < ::neverd::limits::debug::
                   kPDBLoaderPDBDebugContextImplVisitProcedureTypeDepthLimit;
       ++Depth) {
    auto CV = loadType(UseIpi ? Ipi : Tpi, UseIpi, Cur);
    if (!CV)
      return false;
    using LK = llvm::codeview::TypeLeafKind;
    if (CV->kind() == LK::LF_FUNC_ID) {
      llvm::codeview::FuncIdRecord Rec;
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(*CV, Rec)) {
        llvm::consumeError(std::move(Err));
        return false;
      }
      Cur = Rec.FunctionType;
      UseIpi = false;
      continue;
    }
    if (CV->kind() == LK::LF_MFUNC_ID) {
      llvm::codeview::MemberFuncIdRecord Rec;
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(*CV, Rec)) {
        llvm::consumeError(std::move(Err));
        return false;
      }
      Cur = Rec.FunctionType;
      UseIpi = false;
      continue;
    }
    if (CV->kind() == LK::LF_PROCEDURE) {
      llvm::codeview::ProcedureRecord Rec;
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(*CV, Rec)) {
        llvm::consumeError(std::move(Err));
        return false;
      }
      Fn(Rec.ReturnType, Rec.CallConv, {}, Rec.Options);
      return true;
    }
    if (CV->kind() == LK::LF_MFUNCTION) {
      llvm::codeview::MemberFunctionRecord Rec;
      if (auto Err =
              llvm::codeview::TypeDeserializer::deserializeAs(*CV, Rec)) {
        llvm::consumeError(std::move(Err));
        return false;
      }
      Fn(Rec.ReturnType, Rec.CallConv, Rec.ThisType, Rec.Options);
      return true;
    }
    return false;
  }
  return false;
}

TypeRef
PDBDebugContext::Impl::functionTypeFromType(llvm::codeview::TypeIndex TI,
                                            bool FromIpi) const {
  const TypeRef Ty = FromIpi ? resolveIpi(TI) : resolveTpi(TI);
  if (Ty && Ty->Kind == NdTypeKind::Func)
    return Ty;
  return {};
}

PDBDebugContext::PDBDebugContext() = default;
PDBDebugContext::~PDBDebugContext() = default;

void PDBDebugContext::commitFunctions(std::vector<FunctionSym> Functions,
                                      bool Authenticated) {
  commitDebugFacts(std::move(Functions), {}, {}, Authenticated, false, false);
}

void PDBDebugContext::commitDebugFacts(
    std::vector<FunctionSym> Functions,
    std::map<va_t, std::map<int64_t, VariableSym>> Locals,
    std::map<va_t, std::vector<pdb_loader_detail::FrameLocal>> Frames,
    bool Authenticated, bool Signatures, bool Extents) {
  PImpl = std::make_unique<Impl>();
  for (FunctionSym &FS : Functions)
    PImpl->Functions[FS.Addr] = std::move(FS);
  PImpl->Locals = std::move(Locals);
  for (auto &[Entry, Variables] : Frames)
    PImpl->Frames[Entry].Locals = std::move(Variables);
  PImpl->ImageIdentityAuthenticated = Authenticated;
  PImpl->FunctionSignaturesAuthenticated = Signatures;
  PImpl->ObjectExtentsAuthenticated = Extents;
  PImpl->Loaded = !PImpl->Functions.empty();
}

llvm::Expected<std::unique_ptr<PDBDebugContext>>
PDBDebugContext::load(const std::filesystem::path &PdbPath,
                      const BinaryImage &Image, const LoadProgress &Progress) {
  return loadImpl(PdbPath, Image, Progress, LoadPolicy::MatchingIdentity);
}

llvm::Expected<std::unique_ptr<PDBDebugContext>>
PDBDebugContext::inspect(const std::filesystem::path &PdbPath,
                         const BinaryImage &Image,
                         const LoadProgress &Progress) {
  return loadImpl(PdbPath, Image, Progress, LoadPolicy::Inspect);
}

llvm::Expected<std::unique_ptr<PDBDebugContext>>
PDBDebugContext::loadUserSelected(const std::filesystem::path &PdbPath,
                                  const BinaryImage &Image,
                                  const LoadProgress &Progress) {
  return loadImpl(PdbPath, Image, Progress, LoadPolicy::UserSelected);
}

llvm::Expected<std::unique_ptr<PDBDebugContext>>
PDBDebugContext::loadImpl(const std::filesystem::path &PdbPath,
                          const BinaryImage &Image,
                          const LoadProgress &Progress, LoadPolicy Policy) {
  if (Image.Format != BinaryFormat::COFF || Image.IsRelocatable)
    return pdbLoadError("strict PDB loading requires a linked PE image");
  const bool MissingIdentity =
      Image.DynInfo.CodeViewPDBIdentityState == PDBIdentityState::Absent &&
      !Image.DynInfo.CodeViewPDBIdentity;
  const bool AllowMissingIdentity = Policy != LoadPolicy::MatchingIdentity;
  if ((!AllowMissingIdentity || !MissingIdentity) &&
      (Image.DynInfo.CodeViewPDBIdentityState != PDBIdentityState::Unique ||
       !Image.DynInfo.CodeViewPDBIdentity))
    return pdbLoadError(Image.DynInfo.CodeViewPDBIdentityState ==
                                PDBIdentityState::Ambiguous
                            ? "PE CodeView identity is malformed or ambiguous"
                            : "PE image has no unique CodeView identity");
  if (!MissingIdentity &&
      Image.DynInfo.CodeViewPDBIdentity->Kind == PDBIdentityKind::NB10)
    return loadPdb20DebugContext(PdbPath, Image);

  auto Ctx = std::unique_ptr<PDBDebugContext>(new PDBDebugContext());
  Ctx->PImpl = std::make_unique<Impl>();

  Progress.report("debug", 0, 1, "opening pdb");
  std::unique_ptr<llvm::pdb::IPDBSession> Session;
  auto Err =
      llvm::pdb::loadDataForPDB(llvm::pdb::PDB_ReaderType::Native,
                                llvm::StringRef(pathToUTF8(PdbPath)), Session);
  if (Err)
    return llvm::createFileError(pathToUTF8(PdbPath), std::move(Err));

  auto *Native = static_cast<llvm::pdb::NativeSession *>(Session.get());
  Session->setLoadAddress(Image.Base);
  auto &PDB = Native->getPDBFile();
  // A present NB10 identity took the PDB 2.00 loader above, and a present
  // RSDS identity is checked against the PDB's info stream below.
  if (MissingIdentity && PDB.isPdb20())
    return pdbLoadError("loading without PE identity requires an RSDS PDB");

  auto InfoOr = PDB.getPDBInfoStream();
  if (!InfoOr) {
    const std::string Detail = llvm::toString(InfoOr.takeError());
    return pdbLoadError("cannot read PDB Info stream: " + Detail);
  }
  auto &Info = *InfoOr;

  auto DbiOr = PDB.getPDBDbiStream();
  if (!DbiOr) {
    const std::string Detail = llvm::toString(DbiOr.takeError());
    return pdbLoadError("cannot read DBI stream: " + Detail);
  }
  auto &DBI = *DbiOr;
  auto IdentityOr = pdb_loader_detail::readRSDSBuildIdentity(
      Info, DBI,
      MissingIdentity ? nullptr : &*Image.DynInfo.CodeViewPDBIdentity);
  if (!IdentityOr)
    return IdentityOr.takeError();
  if (!machineMatches(DBI.getMachineType(), Image.Arch))
    return pdbLoadError("DBI machine does not match loaded PE image");

  auto SecHeaders = DBI.getSectionHeaders();
  if (auto SectionError = validateSectionTable(Image, SecHeaders))
    return std::move(SectionError);

  Ctx->PImpl->ImageIdentityAuthenticated = !MissingIdentity;
  Ctx->PImpl->UserSelectedForAnalysis = Policy == LoadPolicy::UserSelected;
  Ctx->PImpl->Native = Native;
  Ctx->PImpl->SymbolRecordStream = DBI.getSymRecordStreamIndex();
  Ctx->PImpl->CPU = cpuTypeFromMachine(DBI.getMachineType());
  Ctx->PImpl->FrameRegisters = pdb_loader_detail::frameRegisters(Image);
  Ctx->PImpl->PtrSize =
      (Image.Arch == Arch::X64 || Image.Arch == Arch::AArch64) ? 8 : 4;
  {
    const auto Sections =
        llvm::ArrayRef(Image.Sections).take_front(SecHeaders.size());
    Ctx->PImpl->Sections.reserve(Sections.size());
    for (const Section &S : Sections)
      Ctx->PImpl->Sections.push_back({S.VA, S.Size});
    const size_t FixedSectionCount =
        pdb_loader_detail::firstPostLinkSection(Sections.size(), [&](size_t I) {
          return llvm::StringRef(Sections[I].Name);
        });
    class Visitor : public llvm::pdb::ISectionContribVisitor {
    public:
      Visitor(Impl &Owner, llvm::ArrayRef<Section> Sections,
              size_t FixedSectionCount)
          : Owner(Owner), Sections(Sections),
            FixedSectionCount(FixedSectionCount) {}
      void visit(const llvm::pdb::SectionContrib &C) override {
        if (C.Size <= 0)
          return;
        const va_t VA = Owner.resolveVA(C.ISect, static_cast<uint32_t>(C.Off));
        if (VA == 0)
          return;
        const uint64_t Size = static_cast<uint64_t>(C.Size);
        if (Size > InvalidVA - VA)
          return;
        const Section &Section = Sections[C.ISect - 1];
        const uint32_t Flags = C.Characteristics;
        const bool ReadOnlyData =
            C.ISect <= FixedSectionCount &&
            (Flags & llvm::COFF::IMAGE_SCN_CNT_INITIALIZED_DATA) &&
            (Flags & llvm::COFF::IMAGE_SCN_MEM_READ) &&
            !(Flags & (llvm::COFF::IMAGE_SCN_CNT_CODE |
                       llvm::COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                       llvm::COFF::IMAGE_SCN_MEM_EXECUTE |
                       llvm::COFF::IMAGE_SCN_MEM_WRITE)) &&
            Section.isReadable() && !Section.isWritable() &&
            Size <= Section.Size - static_cast<uint32_t>(C.Off);
        const bool Code = C.ISect <= FixedSectionCount &&
                          Section.isExecutable() &&
                          (Flags & llvm::COFF::IMAGE_SCN_CNT_CODE) &&
                          (Flags & llvm::COFF::IMAGE_SCN_MEM_EXECUTE) &&
                          Size <= Section.Size - static_cast<uint32_t>(C.Off);
        Owner.Contribs.push_back(
            {VA, VA + Size, C.Imod, C.ISect, ReadOnlyData, Code});
      }
      void visit(const llvm::pdb::SectionContrib2 &C) override {
        visit(C.Base);
      }
      Impl &Owner;
      llvm::ArrayRef<Section> Sections;
      size_t FixedSectionCount;
    };
    Visitor ContribVisitor(*Ctx->PImpl, Sections, FixedSectionCount);
    DBI.visitSectionContributions(ContribVisitor);
    std::sort(Ctx->PImpl->Contribs.begin(), Ctx->PImpl->Contribs.end(),
              [](const Impl::ModuleRange &A, const Impl::ModuleRange &B) {
                return A.Start < B.Start;
              });
    // An OMAP or original section table means contribution addresses may
    // precede binary translation. Do not use them as current storage bounds
    // without an authenticated translation of the complete interval.
    const bool HasAddressTranslation =
        DBI.getDebugStreamIndex(llvm::pdb::DbgHeaderType::OmapToSrc) !=
            llvm::pdb::kInvalidStreamIndex ||
        DBI.getDebugStreamIndex(llvm::pdb::DbgHeaderType::OmapFromSrc) !=
            llvm::pdb::kInvalidStreamIndex ||
        DBI.getDebugStreamIndex(llvm::pdb::DbgHeaderType::SectionHdrOrig) !=
            llvm::pdb::kInvalidStreamIndex;
    if (Ctx->PImpl->ImageIdentityAuthenticated && !HasAddressTranslation) {
      Ctx->PImpl->ReadOnlyDataRegions =
          pdb_loader_detail::readOnlyDataRegions(Ctx->PImpl->Contribs);
      if (Image.Arch == Arch::X64 || Image.Arch == Arch::AArch64) {
        pdb_loader_detail::excludeSharedCode(Ctx->PImpl->Contribs);
        Ctx->PImpl->ReturnDeclarationsAuthenticated = true;
      }
    }
  }
  // Phase B walks TPI/IPI records on first type use.  Load still does not
  // enter LLVM's SymbolCache lazy type graph.

  pdb_loader_detail::FunctionNameRegistry FunctionNames;
  pdb_loader_detail::FunctionNameRegistry DataNames;
  // The procedures of the module whose copy the linker kept at each address
  // the publics do not name alone, by the first record there: what code that
  // several functions share is shown as.  ensureLocalsForAddress() reads the
  // same record for its prototype.
  std::map<va_t, std::pair<uint32_t, std::string>> KeptProcedures;
  const auto ObserveProcedure = [&](uint32_t ModuleIndex, va_t VA,
                                    uint32_t Record, llvm::StringRef Name) {
    if (Ctx->PImpl->moduleForVA(VA) != ModuleIndex)
      return;
    const auto [It, New] =
        KeptProcedures.try_emplace(VA, Record, std::string());
    if (New || Record < It->second.first)
      It->second = {Record, Name.str()};
  };
  const bool RestrictPublics = !Image.LoadOnlyFunctionEntries.empty();
  if (PDB.hasPDBPublicsStream()) {
    auto PubOr = PDB.getPDBPublicsStream();
    if (!PubOr) {
      const std::string Detail = llvm::toString(PubOr.takeError());
      return pdbLoadError("cannot read Publics stream: " + Detail);
    }
    auto &Publics = *PubOr;
    const uint32_t SymIndex = DBI.getSymRecordStreamIndex();
    if (SymIndex == llvm::pdb::kInvalidStreamIndex ||
        SymIndex >= PDB.getNumStreams())
      return pdbLoadError("Publics stream has no backing symbol stream");

    // Address map is a dense list of S_PUB32 offsets.  Copy it once so
    // FixedStreamArray does not issue a MappedBlockStream read per public.
    llvm::ArrayRef<uint8_t> AddrBytes;
    {
      llvm::BinaryStreamRef AddrStream =
          Publics.getAddressMap().getUnderlyingStream();
      const uint64_t AddrLen = AddrStream.getLength();
      if (AddrLen > 0) {
        if (auto ReadErr = AddrStream.readBytes(0, AddrLen, AddrBytes)) {
          llvm::consumeError(std::move(ReadErr));
          return pdbLoadError("cannot read Publics address map");
        }
      }
    }
    if (AddrBytes.size() % sizeof(uint32_t) != 0)
      return pdbLoadError("Publics address map is truncated");
    const uint32_t PubCount =
        static_cast<uint32_t>(AddrBytes.size() / sizeof(uint32_t));
    if (PubCount != 0) {
      // LLVM's SymbolStream::reload() indexes every global symbol.  Phase A
      // only needs the publics the address map points at, so linearize the
      // backing stream once and parse those records from the contiguous view.
      // `--func` keeps the stream and address map instead: a 328MB companion
      // must not copy every S_PUB32 to name one entry.
      // LLVM materializes a fragmented stream in its allocator. The full
      // scan copies the names it keeps, so its scratch can die with the
      // stream. A selected read retains the stream and uses the PDB arena.
      llvm::BumpPtrAllocator PublicRecordStorage;
      auto SymStream =
          RestrictPublics
              ? PDB.createIndexedStream(static_cast<uint16_t>(SymIndex))
              : llvm::msf::MappedBlockStream::createIndexedStream(
                    PDB.getMsfLayout(), PDB.getMsfBuffer(), SymIndex,
                    PublicRecordStorage);
      if (!SymStream)
        return pdbLoadError("cannot read backing symbol stream");
      if (RestrictPublics) {
        Ctx->PImpl->PublicAddrBytes.assign(AddrBytes.begin(), AddrBytes.end());
        Ctx->PImpl->PublicSymStream = std::move(SymStream);
        const uint32_t Wanted =
            static_cast<uint32_t>(Image.LoadOnlyFunctionEntries.size());
        Progress.report("debug", 0, Wanted, "pdb publics");
        uint32_t Done = 0;
        for (va_t VA : Image.LoadOnlyFunctionEntries) {
          if (auto Err = Ctx->PImpl->ingestPublicAt(VA, /*Strict=*/true))
            return Err;
          // A physical bridge links its two code operands from assembly. The
          // ordinary call-site name resolver never sees either reference.
          if (const auto Frame = decodeX64DispatchFrame(Image, VA))
            for (va_t Target : {Frame->Linkage, Frame->Target})
              if (auto Err =
                      Ctx->PImpl->ingestPublicAt(Target, /*Strict=*/true))
                return Err;
          ++Done;
          Progress.report("debug", Done, Wanted, "pdb publics");
        }
      } else {
        Progress.report("debug", 0, 1, "pdb symbol stream");
        llvm::BinaryStreamReader SymReader(*SymStream);
        const uint64_t SymLen = SymReader.getLength();
        if (SymLen > std::numeric_limits<uint32_t>::max())
          return pdbLoadError("backing symbol stream is too large");
        llvm::ArrayRef<uint8_t> SymBytes;
        if (SymLen > 0) {
          if (auto ReadErr =
                  SymReader.readBytes(SymBytes, static_cast<uint32_t>(SymLen)))
            return pdbLoadError("cannot read backing symbol stream: " +
                                llvm::toString(std::move(ReadErr)));
        }

        Progress.report("debug", 0, PubCount, "pdb publics");
        for (uint32_t I = 0; I < PubCount; ++I) {
          if (I % limits::debug::kPDBLoadPublicProgressRecords == 0)
            Progress.check();
          const uint32_t Off = llvm::support::endian::read32le(
              AddrBytes.data() + I * sizeof(uint32_t));
          pdb_loader_detail::ParsedPublicSym32 Pub;
          if (auto ParseErr =
                  pdb_loader_detail::parsePublicSym32At(SymBytes, Off, Pub))
            return ParseErr;
          const va_t VA = Ctx->PImpl->resolveVA(Pub.Segment, Pub.Offset);
          if (VA == 0)
            continue;
          if (Pub.IsFunction)
            FunctionNames.observe(VA, Pub.Name);
          else
            DataNames.observe(VA, Pub.Name);
          const uint32_t Done = I + 1;
          if (Done == PubCount ||
              (Done % limits::debug::kPDBLoadPublicProgressRecords) == 0)
            Progress.report("debug", Done, PubCount, "pdb publics");
        }

        // Names of the procedures the publics leave out, static ones (an SEH
        // filter such as `IopTimerDispatch$filt$2`), through the globals'
        // references into the module symbol streams: one record each rather
        // than a walk of every module.  Phase A keeps them names only, as it
        // keeps the publics; their lengths stay unauthenticated.
        if (PDB.hasPDBGlobalsStream()) {
          auto GlobalsOr = PDB.getPDBGlobalsStream();
          if (!GlobalsOr)
            return pdbLoadError("cannot read Globals stream: " +
                                llvm::toString(GlobalsOr.takeError()));
          std::map<uint16_t, std::vector<pdb_loader_detail::ParsedProcRef>>
              RefsByModule;
          for (const uint32_t Off : GlobalsOr->getGlobalsTable()) {
            pdb_loader_detail::ParsedProcRef Ref;
            llvm::Expected<bool> IsRef =
                pdb_loader_detail::parseProcRefAt(SymBytes, Off, Ref);
            if (!IsRef)
              return IsRef.takeError();
            if (*IsRef && Ref.Module != 0)
              RefsByModule[Ref.Module - 1].push_back(Ref);
          }
          pdb_loader_detail::FunctionNameRegistry ProcedureNames;
          const uint32_t ModuleCount = DBI.modules().getModuleCount();
          for (const auto &[ModuleIndex, Refs] : RefsByModule) {
            // A public PDB can keep the references and drop the module.
            if (ModuleIndex >= ModuleCount ||
                DBI.modules()
                        .getModuleDescriptor(ModuleIndex)
                        .getModuleStreamIndex() ==
                    llvm::pdb::kInvalidStreamIndex)
              continue;
            auto ModuleOr = Native->getModuleDebugStream(ModuleIndex);
            if (!ModuleOr) {
              llvm::consumeError(ModuleOr.takeError());
              continue;
            }
            for (const auto &Ref : Refs) {
              const auto Start = readReferencedProcedure(*ModuleOr, Ref);
              const va_t VA =
                  Start ? Ctx->PImpl->resolveVA(Start->Segment, Start->Offset)
                        : 0;
              if (VA == 0)
                continue;
              // Publics name the linked functions as callers spell them; a
              // procedure's own, undecorated name only fills in the rest.
              const auto Public = FunctionNames.state(VA);
              if (Public == pdb_loader_detail::FunctionNameState::Unique)
                continue;
              if (Public == pdb_loader_detail::FunctionNameState::Absent)
                ProcedureNames.observe(VA, Ref.Name);
              ObserveProcedure(ModuleIndex, VA, Ref.Offset, Ref.Name);
            }
          }
          FunctionNames.adopt(std::move(ProcedureNames));
        }
      }
    }
  }

  // Publics already named the linked functions.  Walking every module
  // symbol stream is what made a large PDB stall load for tens of seconds
  // with no UI; do that only when Publics did not contribute any function.
  // `--func` must not fall through to a full module walk after skipping
  // the publics scan.
  const bool NeedModuleWalk = FunctionNames.empty() && !RestrictPublics;
  const uint32_t ModuleCount =
      NeedModuleWalk ? DBI.modules().getModuleCount() : 0;
  if (NeedModuleWalk && ModuleCount > 0)
    Progress.report("debug", 0, ModuleCount, "pdb modules");
  std::mutex NamesMutex;
  std::mutex ErrorMutex;
  std::string ModuleError;
  std::atomic<bool> Failed{false};
  std::atomic<uint32_t> Finished{0};
  std::mutex ProgressMutex;
  auto ScanModule = [&](uint32_t ModuleIndex) {
    if (Failed.load(std::memory_order_relaxed))
      return;
    const auto Descriptor = DBI.modules().getModuleDescriptor(ModuleIndex);
    if (Descriptor.getModuleStreamIndex() == llvm::pdb::kInvalidStreamIndex)
      return;
    llvm::Expected<llvm::pdb::ModuleDebugStreamRef> ModuleOr =
        Native->getModuleDebugStream(ModuleIndex);
    if (!ModuleOr) {
      const std::string Detail = llvm::toString(ModuleOr.takeError());
      std::lock_guard<std::mutex> Guard(ErrorMutex);
      if (!Failed.exchange(true))
        ModuleError = ("cannot read module debug stream " +
                       llvm::Twine(ModuleIndex) + ": " + Detail)
                          .str();
      return;
    }
    uint32_t Record = 0;
    llvm::Error ScanErr = forEachProcedureSymbol(
        ModuleOr->getSymbolArray(), [&](const llvm::codeview::ProcSym &Proc) {
          const va_t VA = Ctx->PImpl->resolveVA(Proc.Segment, Proc.CodeOffset);
          if (VA == 0)
            return llvm::Error::success();
          std::lock_guard<std::mutex> Guard(NamesMutex);
          FunctionNames.observe(VA, Proc.Name);
          ObserveProcedure(ModuleIndex, VA, Record++, Proc.Name);
          return llvm::Error::success();
        });
    if (ScanErr) {
      const std::string Detail = llvm::toString(std::move(ScanErr));
      std::lock_guard<std::mutex> Guard(ErrorMutex);
      if (!Failed.exchange(true))
        ModuleError = ("invalid module symbol stream " +
                       llvm::Twine(ModuleIndex) + ": " + Detail)
                          .str();
    }
  };
  if (ModuleCount == 0) {
    if (NeedModuleWalk)
      Progress.report("debug", 1, 1, "pdb modules");
  } else {
    parallelForEach(ModuleCount, [&](auto Claim, size_t Total) {
      for (size_t Index = Claim(); Index < Total; Index = Claim()) {
        Progress.check();
        ScanModule(static_cast<uint32_t>(Index));
        const uint32_t Done =
            Finished.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Done == ModuleCount ||
            (Done % limits::debug::kPDBLoadModuleProgressRecords) == 0) {
          std::lock_guard<std::mutex> Guard(ProgressMutex);
          Progress.report("debug", Done, ModuleCount, "pdb modules");
        }
      }
    });
  }
  if (Failed.load(std::memory_order_relaxed))
    return pdbLoadError(ModuleError);

  // Each registry already owns an ordered index. Publish directly into
  // the new context without a second set of keys or a lookup per name.
  // Code several functions share still begins a function. What it is shown
  // as identifies none of them, so functionName() does not answer with it.
  std::move(FunctionNames)
      .consume([&](va_t VA, pdb_loader_detail::FunctionNameState State,
                   std::string &&Name) {
        const bool Shared =
            State == pdb_loader_detail::FunctionNameState::Ambiguous;
        if (Shared)
          if (const auto Kept = KeptProcedures.find(VA);
              Kept != KeptProcedures.end())
            Name = std::move(Kept->second.second);
        if (Name.empty())
          return;
        auto &Functions = Ctx->PImpl->Functions;
        FunctionSym &FS = Functions.try_emplace(Functions.end(), VA)->second;
        FS.Addr = VA;
        FS.Name = std::move(Name);
        if (!Shared)
          return;
        FS.Origin = NameOrigin::Analysis;
        auto &Unidentified = Ctx->PImpl->ProcedureNamedFunctions;
        Unidentified.insert(Unidentified.end(), VA);
      });
  std::move(DataNames).consumeUnique([&](va_t VA, std::string &&Name) {
    auto &Data = Ctx->PImpl->DataObjects;
    DataObjectSym &Obj = Data.try_emplace(Data.end(), VA)->second;
    Obj.Name = std::move(Name);
    Obj.Addr = VA;
    Obj.Size = 0;
    Obj.IsBuffer = false;
  });
  if (!RestrictPublics)
    Ctx->PImpl->publishDeclaredData();
  Ctx->PImpl->Loaded =
      !Ctx->PImpl->Functions.empty() || Ctx->PImpl->hasLazyPublics();
  Ctx->PImpl->Session = std::move(Session);
  // The procedure of a selected function that no public names alone names
  // it, as a load of the whole image does.  A run reads its prototype from
  // the same record.
  if (RestrictPublics && Ctx->PImpl->Loaded && Policy != LoadPolicy::Inspect)
    for (va_t VA : Image.LoadOnlyFunctionEntries)
      if (const auto Named = Ctx->PImpl->Functions.find(VA);
          Named == Ctx->PImpl->Functions.end() ||
          Named->second.Origin == NameOrigin::Analysis)
        Ctx->ensureLocalsForAddress(VA);
  // A selected function can overlap the type read with analysis. A full
  // image can serve names alone for its entire lifetime. Let ensureGraph
  // open its type streams on demand under TypeMutex.
  if (RestrictPublics && Ctx->PImpl->Loaded && Ctx->PImpl->Native &&
      Policy != LoadPolicy::Inspect)
    Ctx->PImpl->startTypePrefetch();
  LLVM_DEBUG(llvm::dbgs() << "pdb: loaded " << Ctx->PImpl->Functions.size()
                          << " function symbols from "
                          << pathToUTF8(PdbPath.filename()) << "\n");
  return Ctx;
}

void PDBDebugContext::ensureLocalsForAddress(va_t Addr) const {
  if (!PImpl || !PImpl->Native || Addr == 0)
    return;
  PImpl->joinTypePrefetch();

  const std::optional<uint16_t> Module = PImpl->moduleForVA(Addr);
  if (!Module)
    return;

  const uint32_t ModuleIndex = *Module;
  std::lock_guard<std::mutex> Guard(PImpl->LocalMutex);
  if (PImpl->LoadedLocalVAs.count(Addr))
    return;
  if (PImpl->FullyIndexedLocalModules.count(ModuleIndex) &&
      !PImpl->ModuleProcedureVAs[ModuleIndex].count(Addr)) {
    PImpl->LoadedLocalVAs.insert(Addr);
    return;
  }
  PImpl->LoadedModules.insert(ModuleIndex);

  auto Stream = PImpl->LocalModuleStreams.find(ModuleIndex);
  if (Stream == PImpl->LocalModuleStreams.end()) {
    llvm::Expected<llvm::pdb::ModuleDebugStreamRef> ModuleOr =
        PImpl->Native->getModuleDebugStream(ModuleIndex);
    if (!ModuleOr) {
      llvm::consumeError(ModuleOr.takeError());
      PImpl->LocalModuleStreams.emplace(ModuleIndex, std::nullopt);
      return;
    }
    Stream =
        PImpl->LocalModuleStreams.emplace(ModuleIndex, std::move(*ModuleOr))
            .first;
  }
  if (!Stream->second)
    return;

  const llvm::codeview::CVSymbolArray &Records =
      Stream->second->getSymbolArray();
  bool HadError = false;
  uint32_t StartOff = Records.skew();
  // Seek a ProcSym we already saw. Resume only for a VA the prefix walk
  // has not already seen. A callee whose ProcSym sits before the last
  // requested function must not start after that function or its TPI
  // params stay empty even when its type information exists.
  if (auto Offs = PImpl->ModuleProcedureOffs.find(ModuleIndex);
      Offs != PImpl->ModuleProcedureOffs.end()) {
    if (auto ProcOff = Offs->second.find(Addr); ProcOff != Offs->second.end())
      StartOff = ProcOff->second;
  }
  if (StartOff == Records.skew() &&
      !PImpl->ModuleProcedureVAs[ModuleIndex].count(Addr)) {
    if (auto Resume = PImpl->LocalIndexResume.find(ModuleIndex);
        Resume != PImpl->LocalIndexResume.end())
      StartOff = Resume->second;
  }
  auto It = llvm::codeview::CVSymbolArray::Iterator(
      Records, Records.getExtractor(), StartOff, &HadError);
  const auto End = Records.end();

  struct OpenProc {
    va_t VA = 0;
    uint32_t End = 0;
    uint32_t FrameBytes = 0;
    llvm::codeview::RegisterId LocalFP = llvm::codeview::RegisterId::NONE;
    std::optional<std::string> PendingName;
    llvm::codeview::TypeIndex PendingType;
    llvm::codeview::TypeIndex FunctionType;
    bool FunctionTypeFromIpi = false;
    bool PendingIsParam = false;
    bool PendingPlaced = false;
    bool Wanted = false;
    pdb_loader_detail::ModuleSource Source;
    // The inline sites open at this record. Their variables are their
    // callees', where each was inlined, not this procedure's.
    unsigned InlineSites = 0;
    // For a wanted procedure, the variables of its frame, inline sites'
    // included.
    std::optional<pdb_loader_detail::ProcedureFrame> Frame;
    // Names only during the CU walk. Resolving TPI per S_LOCAL IsParameter
    // was the `--func` LowIR cost of a moderately sized helper (200+
    // records). `place()` already stores TypeId; finish() applies LF_PROCEDURE
    // types, or resolves these indices once if TPI arity is empty.
    pdb_loader_detail::ParameterRecords Parameters{0, 0};
    // Its type may list parameters the code does not take.
    bool MayLackParameters = false;
  };
  std::vector<OpenProc> Open;

  auto finish = [&](OpenProc &Proc) {
    if (Proc.VA == 0)
      return;
    if (Proc.Frame)
      PImpl->Frames.try_emplace(
          Proc.VA, Impl::FrameContents{Proc.Frame->locals(), std::nullopt});
    auto FuncIt = PImpl->Functions.find(Proc.VA);
    if (FuncIt == PImpl->Functions.end())
      return;
    FunctionSym &Function = FuncIt->second;
    // An assembler's one type for all its procedures says nothing of this
    // one: how the code uses its registers tells what it takes and returns.
    if (!Proc.Source.DescribesProcedures)
      Proc.FunctionType = llvm::codeview::TypeIndex();
    if (!Proc.Source.PlatformConvention)
      Function.PlatformConvention = false;
    const auto Signature = PImpl->functionTypeFromType(
        Proc.FunctionType, Proc.FunctionTypeFromIpi);
    TypeRef ThisType;
    bool TakesFlag = false;
    if (!Proc.FunctionType.isNoneType()) {
      const bool Found = PImpl->visitProcedureType(
          Proc.FunctionType, Proc.FunctionTypeFromIpi,
          [&](llvm::codeview::TypeIndex Return,
              llvm::codeview::CallingConvention CC,
              llvm::codeview::TypeIndex This,
              llvm::codeview::FunctionOptions Options) {
            if (!Function.ReturnType) {
              Function.ReturnType = PImpl->resolveTpi(Return);
              // Whether a small record comes back in a register or through
              // memory, only the procedure's options tell. A method's
              // always comes back through memory.
              const TypeRef Record = Function.ReturnType;
              if (Record && Record->Kind == NdTypeKind::Struct &&
                  !Record->IsEnum && This.isNoneType() &&
                  pdb_loader_detail::fitsRegister(Record->Size))
                if (const auto Passing =
                        pdb_loader_detail::returnedRecordPassing(
                            Proc.Source, /*Instance=*/false, Options,
                            Record->Size);
                    Passing != Record->Passing)
                  Function.ReturnType = PImpl->passedAs(Record, Passing);
            }
            TakesFlag = (Options & llvm::codeview::FunctionOptions::
                                       ConstructorWithVirtualBases) !=
                        llvm::codeview::FunctionOptions::None;
            if (Function.CallConv == DebugCallConv::Unknown)
              Function.CallConv = pdb_loader_detail::debugCallConv(CC);
            if (!This.isNoneType()) {
              ThisType = PImpl->resolveTpi(This);
              if (!ThisType || ThisType->Kind != NdTypeKind::Ptr) {
                ThisType.reset();
                Function.PlatformConvention = false;
              }
            }
          });
      if (!Found && !Function.ReturnType && Signature)
        Function.ReturnType = Signature->RetType;
    }
    if (!Proc.FunctionType.isNoneType() &&
        (!Signature || !Signature->RetType || !Signature->FunctionConvention))
      Function.PlatformConvention = false;
    if (Signature)
      Function.IsVariadic = Signature->FunctionVariadic;
    // Template / optimized procs often have LF_PROCEDURE arity but no
    // S_LOCAL IsParameter names. TPI still owns display params.
    if (!Function.Params.empty())
      return;
    std::vector<std::pair<std::string, TypeRef>> Params;
    const llvm::ArrayRef<pdb_loader_detail::ParameterRecord> Recorded =
        Proc.Parameters.parameters();
    const auto IsObject = [&](const pdb_loader_detail::ParameterRecord &P) {
      return ThisType && P.Name == "this";
    };
    const auto StatePassing =
        [&](TypeRef &Type, const pdb_loader_detail::ParameterRecord &Param) {
          if (!isRecord(Type) || Type->Passing != NdRecordPassing::Microsoft ||
              !pdb_loader_detail::fitsRegister(Type->Size))
            return;
          const NdRecordPassing Passing = recordedPassing(
              *Type, PImpl->resolveTpi(Param.Type), Param, Proc.Source);
          if (Passing != Type->Passing)
            Type = PImpl->passedAs(Type, Passing);
        };
    const size_t Listed = Signature ? Signature->ParamTypes.size() : 0;
    const bool HasPositions = PImpl->CPU == llvm::codeview::CPUType::X64;
    // A handler of a function's exceptions is a procedure without a type
    // where the runtime calls it. Its records name the function's variables,
    // in the function's frame, and not what the runtime passes.
    if (Proc.FunctionType.isNoneType() &&
        (HasPositions || PImpl->CPU == llvm::codeview::CPUType::ARM64) &&
        !(HasPositions && llvm::any_of(Recorded, [](const auto &Param) {
            return Param.Position.has_value();
          })))
      return;
    const bool ResultRoom =
        takesResultAddress(Function.ReturnType, ThisType != nullptr);
    const bool MayLack =
        HasPositions && Proc.MayLackParameters && !Function.IsVariadic;
    pdb_loader_detail::ImplicitFlag Flag = Proc.Parameters.implicitFlag();
    if (!HasPositions)
      Flag.Position.reset();
    bool AllPassed = true;
    if (MayLack) {
      // The code has the parameters its records place. With each where a
      // declaration of just those puts it, that is what it takes.
      const std::vector<pdb_loader_detail::ParameterRecord> Passed =
          Proc.Parameters.passed();
      const bool HasObject = !Passed.empty() && IsObject(Passed.front());
      const bool InOrder = pdb_loader_detail::arriveInOrder(
          Passed,
          ResultRoom ? std::optional<unsigned>(HasObject) : std::nullopt);
      AllPassed = InOrder && !Flag.Recorded &&
                  Passed.size() == Listed + (ThisType ? 1 : 0);
      if (InOrder && !AllPassed) {
        for (const pdb_loader_detail::ParameterRecord &Param : Passed) {
          Params.emplace_back(Param.Name, PImpl->resolveTpi(Param.Type));
          StatePassing(Params.back().second, Param);
        }
        namePackParameters(Params);
        Function.Params = std::move(Params);
        return;
      }
    }
    // LF_MFUNCTION carries its object pointer separately from LF_ARGLIST.
    // An unoptimized MSVC PDB can describe its stack home without a
    // parameter flag. The member type still places it before the arguments.
    if (ThisType)
      Params.emplace_back("this", ThisType);
    const unsigned Ahead = (ThisType ? 1 : 0) + (ResultRoom ? 1 : 0);
    const bool RecordsFlag =
        ThisType &&
        Flag.follows(Listed + 1, Function.IsVariadic ? 1 : Listed + 1);
    std::vector<const pdb_loader_detail::ParameterRecord *> Declared;
    std::string ImplicitName;
    for (const pdb_loader_detail::ParameterRecord &Param : Recorded)
      if (RecordsFlag && pdb_loader_detail::isImplicitFlag(Param.Name))
        ImplicitName = Param.Name;
      else if (!IsObject(Param))
        Declared.push_back(&Param);
    if (HasPositions)
      Declared = pdb_loader_detail::declaredParameters(Declared, Listed, Ahead);
    for (const pdb_loader_detail::ParameterRecord *Param : Declared)
      Params.emplace_back(Param ? Param->Name : std::string(), TypeRef{});
    if (Listed)
      Params = bindDebugParamsToTpi(std::move(Params), Signature->ParamTypes);
    size_t Id = 0;
    for (auto &Param : Params) {
      if (Param.second)
        continue;
      while (Id < Recorded.size() && Recorded[Id].Name != Param.first)
        ++Id;
      if (Id < Recorded.size())
        Param.second = PImpl->resolveTpi(Recorded[Id++].Type);
    }
    for (size_t I = 0; I < Declared.size(); ++I)
      if (const size_t At = I + (ThisType ? 1 : 0);
          Declared[I] && At < Params.size())
        StatePassing(Params[At].second, *Declared[I]);
    if (!AllPassed) {
      // Code that is called through a pointer keeps the parameters nothing
      // reads, and the others are where the declaration has them. A register
      // no record names may hold something else, a whole word at most.
      const size_t First = ThisType ? 1 : 0;
      for (size_t I = First; I < Params.size(); ++I) {
        const pdb_loader_detail::ParameterRecord *Param =
            I - First < Declared.size() ? Declared[I - First] : nullptr;
        TypeRef &Type = Params[I].second;
        if (!Param) {
          if (Type && Type->Kind == NdTypeKind::Int)
            Type = NdType::makeInt(PImpl->PtrSize);
        } else if (Param->Position &&
                   (*Param->Position != I - First + Ahead ||
                    !passAlike(Type, PImpl->resolveTpi(Param->Type)))) {
          Function.PlatformConvention = false;
        }
      }
    }
    // The int no declaration lists is where microsoftCallSignature has it.
    if (ThisType && (TakesFlag || RecordsFlag))
      Params.insert(Function.IsVariadic ? Params.begin() + 1 : Params.end(),
                    {ImplicitName, NdType::makeInt(sizeof(int32_t))});
    if (Params.empty())
      return;
    namePackParameters(Params);
    Function.Params = std::move(Params);
  };

  auto place = [&](OpenProc &Proc, int64_t Rel,
                   llvm::codeview::RegisterId Register, bool FrameProcRel) {
    if (Proc.VA == 0 || !Proc.PendingName || Proc.PendingPlaced)
      return;
    VariableSym VS;
    VS.Name = *Proc.PendingName;
    VS.TypeId = Proc.PendingType.getIndex();
    VS.IsParam = Proc.PendingIsParam;
    const llvm::codeview::RegisterId Effective =
        FrameProcRel ? Proc.LocalFP : Register;
    int64_t FrameOff = Rel;
    if (isStackPointerRegister(Effective) && Proc.FrameBytes != 0)
      FrameOff = Rel - static_cast<int64_t>(Proc.FrameBytes);
    VS.StackOffset = FrameOff;
    pdb_loader_detail::publishNamedOffset(PImpl->Locals[Proc.VA],
                                          PImpl->AmbiguousLocalOffsets[Proc.VA],
                                          FrameOff, VS);
    if (isStackPointerRegister(Effective)) {
      VS.StackOffset = Rel;
      pdb_loader_detail::publishNamedOffset(
          PImpl->StackPointerLocals[Proc.VA],
          PImpl->AmbiguousStackPointerOffsets[Proc.VA], Rel, VS);
    }
    Proc.PendingPlaced = true;
  };

  bool TargetDone = false;
  for (; It != End; ++It) {
    const uint32_t Off = It.offset();
    while (!Open.empty() && Open.back().End != 0 && Off >= Open.back().End) {
      const bool Done = Open.back().Wanted && Open.back().VA == Addr;
      if (Open.back().Wanted)
        finish(Open.back());
      Open.pop_back();
      if (Done)
        TargetDone = true;
    }
    if (TargetDone) {
      auto &Resume = PImpl->LocalIndexResume[ModuleIndex];
      if (Off > Resume)
        Resume = Off;
      break;
    }

    const llvm::codeview::SymbolKind Kind = It->kind();
    if (const auto Source = pdb_loader_detail::moduleSource(Kind, It->data())) {
      PImpl->ModuleSources[ModuleIndex].insert_or_assign(Off, *Source);
      continue;
    }
    if (isProcedureSymbol(Kind)) {
      auto ProcOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::ProcSym>(*It);
      if (!ProcOr) {
        llvm::consumeError(ProcOr.takeError());
        continue;
      }
      OpenProc Next;
      Next.VA = PImpl->resolveVA(ProcOr->Segment, ProcOr->CodeOffset);
      Next.End = ProcOr->End;
      Next.FunctionType = ProcOr->FunctionType;
      Next.FunctionTypeFromIpi = isProcedureIdSymbol(Kind);
      if (Next.VA != 0) {
        PImpl->ModuleProcedureVAs[ModuleIndex].insert(Next.VA);
        PImpl->ModuleProcedureOffs[ModuleIndex].emplace(Next.VA, Off);
      }
      Next.Wanted = Next.VA == Addr;
      if (Next.Wanted)
        Next.Frame.emplace(PImpl->CPU, pdb_loader_detail::frameRegisterOf(
                                           PImpl->FrameRegisters, Next.VA));
      Next.Source = PImpl->sourceAt(ModuleIndex, Off);
      Next.Parameters = {ProcOr->Segment, ProcOr->CodeOffset};
      Next.MayLackParameters =
          pdb_loader_detail::mayLackParameters(Kind, Next.Source);
      if (Next.Wanted && Next.VA != 0 && !ProcOr->Name.empty()) {
        std::lock_guard<std::mutex> Publics(PImpl->PublicMutex);
        FunctionSym &FS = PImpl->Functions[Next.VA];
        FS.Addr = Next.VA;
        // Code no public names alone is shown by the procedure whose
        // prototype is read here.  Its own module may not be the only one
        // with a function there.
        if (FS.Name.empty() || FS.Origin == NameOrigin::Analysis) {
          FS.Name = ProcOr->Name.str();
          FS.Origin = NameOrigin::Analysis;
          PImpl->ProcedureNamedFunctions.insert(Next.VA);
        }
      }
      // `End` is the matching S_END. Skip unrequested bodies so a late
      // `--func` hit does not deserialize every prefix S_LOCAL.
      if (!Next.Wanted && Next.End > Off && Records.isOffsetValid(Next.End)) {
        It = llvm::codeview::CVSymbolArray::Iterator(
            Records, Records.getExtractor(), Next.End, &HadError);
        continue;
      }
      Open.push_back(std::move(Next));
      continue;
    }
    if (Open.empty() || !Open.back().Wanted)
      continue;

    OpenProc &Proc = Open.back();
    Proc.Parameters.read(*It);
    if (Proc.Frame)
      Proc.Frame->read(*It);
    // A callee's parameters inlined here are no parameters of this
    // procedure: the register an inlined constructor takes its argument in
    // may hold this procedure's own hidden return address at entry.
    if (Kind == llvm::codeview::SymbolKind::S_INLINESITE ||
        Kind == llvm::codeview::SymbolKind::S_INLINESITE2) {
      ++Proc.InlineSites;
      Proc.PendingName.reset();
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_INLINESITE_END) {
      if (Proc.InlineSites)
        --Proc.InlineSites;
      Proc.PendingName.reset();
      continue;
    }
    if (Proc.InlineSites)
      continue;
    if (Kind == llvm::codeview::SymbolKind::S_FRAMEPROC) {
      auto FrameOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::FrameProcSym>(*It);
      if (!FrameOr) {
        llvm::consumeError(FrameOr.takeError());
        continue;
      }
      Proc.FrameBytes = FrameOr->TotalFrameBytes;
      if (PImpl->CPU != llvm::codeview::CPUType::Unknown)
        Proc.LocalFP = FrameOr->getLocalFramePtrReg(PImpl->CPU);
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_LOCAL) {
      auto LocalOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::LocalSym>(*It);
      if (!LocalOr) {
        llvm::consumeError(LocalOr.takeError());
        continue;
      }
      if (LocalOr->Name.empty())
        continue;
      Proc.PendingName = LocalOr->Name.str();
      Proc.PendingType = LocalOr->Type;
      Proc.PendingIsParam =
          (LocalOr->Flags & llvm::codeview::LocalSymFlags::IsParameter) !=
          llvm::codeview::LocalSymFlags::None;
      Proc.PendingPlaced = false;
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL) {
      auto RangeOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::DefRangeFramePointerRelSym>(*It);
      if (!RangeOr) {
        llvm::consumeError(RangeOr.takeError());
        continue;
      }
      place(Proc, RangeOr->Hdr.Offset, llvm::codeview::RegisterId::NONE, true);
      continue;
    }
    if (Kind ==
        llvm::codeview::SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL_FULL_SCOPE) {
      auto RangeOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::DefRangeFramePointerRelFullScopeSym>(*It);
      if (!RangeOr) {
        llvm::consumeError(RangeOr.takeError());
        continue;
      }
      place(Proc, RangeOr->Offset, llvm::codeview::RegisterId::NONE, true);
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_DEFRANGE_REGISTER_REL) {
      auto RangeOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::DefRangeRegisterRelSym>(*It);
      if (!RangeOr) {
        llvm::consumeError(RangeOr.takeError());
        continue;
      }
      if (RangeOr->hasSpilledUDTMember())
        continue;
      place(Proc, static_cast<int32_t>(RangeOr->Hdr.BasePointerOffset),
            static_cast<llvm::codeview::RegisterId>(
                static_cast<uint16_t>(RangeOr->Hdr.Register)),
            false);
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_BPREL32) {
      auto RelOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::BPRelativeSym>(*It);
      if (!RelOr) {
        llvm::consumeError(RelOr.takeError());
        continue;
      }
      if (RelOr->Name.empty())
        continue;
      Proc.PendingName = RelOr->Name.str();
      Proc.PendingType = RelOr->Type;
      Proc.PendingIsParam = RelOr->Offset >= 0;
      Proc.PendingPlaced = false;
      if (Proc.PendingIsParam)
        Proc.Parameters.addInMemory(*Proc.PendingName, RelOr->Type);
      place(Proc, RelOr->Offset, llvm::codeview::RegisterId::EBP, false);
      continue;
    }
    if (Kind == llvm::codeview::SymbolKind::S_REGREL32) {
      auto RelOr = llvm::codeview::SymbolDeserializer::deserializeAs<
          llvm::codeview::RegRelativeSym>(*It);
      if (!RelOr) {
        llvm::consumeError(RelOr.takeError());
        continue;
      }
      if (RelOr->Name.empty())
        continue;
      Proc.PendingName = RelOr->Name.str();
      Proc.PendingType = RelOr->Type;
      Proc.PendingIsParam = isIntegerArgumentRegister(RelOr->Register);
      Proc.PendingPlaced = false;
      if (Proc.PendingIsParam)
        Proc.Parameters.addInMemory(*Proc.PendingName, RelOr->Type);
      place(Proc, static_cast<int32_t>(RelOr->Offset), RelOr->Register, false);
      continue;
    }
  }
  while (!Open.empty()) {
    if (Open.back().Wanted)
      finish(Open.back());
    Open.pop_back();
  }
  if (!TargetDone && !HadError) {
    PImpl->FullyIndexedLocalModules.insert(ModuleIndex);
    PImpl->LocalIndexResume.erase(ModuleIndex);
  }
  PImpl->LoadedLocalVAs.insert(Addr);
  (void)HadError;
}

std::optional<std::string> PDBDebugContext::functionName(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  if (auto Err = PImpl->ingestPublicAt(Addr, /*Strict=*/false))
    llvm::consumeError(std::move(Err));
  std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
  const auto It = PImpl->Functions.find(Addr);
  if (It != PImpl->Functions.end() && !It->second.Name.empty() &&
      !PImpl->ProcedureNamedFunctions.count(Addr))
    return It->second.Name;
  return std::nullopt;
}

std::optional<FunctionSym> PDBDebugContext::resolveFunction(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  if (auto Err = PImpl->ingestPublicAt(Addr, /*Strict=*/false))
    llvm::consumeError(std::move(Err));
  ensureLocalsForAddress(Addr);
  std::unique_lock<std::mutex> Guard(PImpl->PublicMutex);
  auto It = PImpl->Functions.find(Addr);
  if (It != PImpl->Functions.end()) {
    FunctionSym Function = It->second;
    Guard.unlock();
    if (Function.Origin == NameOrigin::Analysis)
      keepSharedParameters(Function);
    return Function;
  }
  auto LB = PImpl->Functions.lower_bound(Addr);
  if (LB != PImpl->Functions.begin()) {
    --LB;
    if (LB->second.contains(Addr))
      return LB->second;
  }
  return std::nullopt;
}

std::optional<VariableSym>
PDBDebugContext::Impl::variableAt(VariableTable &Variables,
                                  const VariableOffsets &Ambiguous,
                                  va_t FuncAddr, int64_t Offset) const {
  // A run that reads another function's variables adds to the same tables.
  std::lock_guard<std::mutex> Guard(LocalMutex);
  if (const auto Unclear = Ambiguous.find(FuncAddr);
      Unclear != Ambiguous.end() && Unclear->second.count(Offset))
    return std::nullopt;
  const auto Function = Variables.find(FuncAddr);
  if (Function == Variables.end())
    return std::nullopt;
  const auto Variable = Function->second.find(Offset);
  if (Variable == Function->second.end())
    return std::nullopt;
  materializeVariableType(Variable->second);
  return Variable->second;
}

std::optional<VariableSym>
PDBDebugContext::resolveVariable(va_t FuncAddr, int64_t Offset) const {
  if (!PImpl)
    return std::nullopt;
  ensureLocalsForAddress(FuncAddr);
  return PImpl->variableAt(PImpl->Locals, PImpl->AmbiguousLocalOffsets,
                           FuncAddr, Offset);
}

std::optional<VariableSym>
PDBDebugContext::resolveStackPointerVariable(va_t FuncAddr,
                                             int64_t Offset) const {
  if (!PImpl)
    return std::nullopt;
  ensureLocalsForAddress(FuncAddr);
  return PImpl->variableAt(PImpl->StackPointerLocals,
                           PImpl->AmbiguousStackPointerOffsets, FuncAddr,
                           Offset);
}

void PDBDebugContext::forEachVariableName(
    va_t FuncAddr, llvm::function_ref<void(llvm::StringRef)> Visit) const {
  if (!PImpl)
    return;
  ensureLocalsForAddress(FuncAddr);
  std::lock_guard<std::mutex> Guard(PImpl->LocalMutex);
  for (const auto *Variables : {&PImpl->Locals, &PImpl->StackPointerLocals})
    if (const auto Function = Variables->find(FuncAddr);
        Function != Variables->end())
      for (const auto &[Offset, Variable] : Function->second)
        Visit(Variable.Name);
  if (const auto Frame = PImpl->Frames.find(FuncAddr);
      Frame != PImpl->Frames.end())
    PImpl->variablesOf(Frame->second).forEachName(Visit);
}

std::optional<VariableSym>
PDBDebugContext::resolveFrameVariable(va_t Entry, int64_t Offset) const {
  if (!PImpl)
    return std::nullopt;
  ensureLocalsForAddress(Entry);
  std::lock_guard<std::mutex> Guard(PImpl->LocalMutex);
  const auto At = PImpl->Frames.find(Entry);
  if (At == PImpl->Frames.end())
    return std::nullopt;
  return PImpl->variablesOf(At->second).at(Offset);
}

void PDBDebugContext::completeType(const TypeRef &Ty) const {
  if (!PImpl || !Ty)
    return;
  PImpl->ensureRecordFields(Ty);
}

std::optional<TypeSym> PDBDebugContext::resolveType(uint64_t TypeId) const {
  if (!PImpl)
    return std::nullopt;
  const TypeRef Ty = PImpl->resolveTpi(
      llvm::codeview::TypeIndex(static_cast<uint32_t>(TypeId)));
  if (!Ty)
    return std::nullopt;
  TypeSym Out;
  Out.Type = Ty;
  Out.Name = Ty->SourceName;
  return Out;
}

std::optional<SourceLoc> PDBDebugContext::sourceLocation(va_t) const {
  return std::nullopt;
}

std::vector<FunctionSym> PDBDebugContext::allFunctions() const {
  std::vector<FunctionSym> Result;
  if (!PImpl)
    return Result;
  std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
  Result.reserve(PImpl->Functions.size());
  for (auto &[_, FS] : PImpl->Functions)
    Result.push_back(FS);
  return Result;
}

std::vector<DataObjectSym> PDBDebugContext::allDataObjects() const {
  std::vector<DataObjectSym> Result;
  if (!PImpl)
    return Result;
  std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
  Result.reserve(PImpl->DataObjects.size());
  for (auto &[_, Obj] : PImpl->DataObjects)
    Result.push_back(Obj);
  return Result;
}

std::optional<std::pair<va_t, va_t>>
PDBDebugContext::readOnlyDataRegion(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  const auto &Regions = PImpl->ReadOnlyDataRegions;
  const auto Next = std::upper_bound(
      Regions.begin(), Regions.end(), Addr,
      [](va_t Address, const auto &Region) { return Address < Region.first; });
  if (Next == Regions.begin() || Addr >= std::prev(Next)->second)
    return std::nullopt;
  return *std::prev(Next);
}

std::optional<DataObjectSym>
PDBDebugContext::resolveDataObject(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  if (auto Err = PImpl->ingestPublicAt(Addr, /*Strict=*/false))
    llvm::consumeError(std::move(Err));
  std::optional<DataObjectSym> Object;
  {
    std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
    if (const auto Typed = PImpl->TypedDataObjects.find(Addr);
        Typed != PImpl->TypedDataObjects.end())
      return Typed->second;
    if (const auto Public = PImpl->DataObjects.find(Addr);
        Public != PImpl->DataObjects.end())
      Object = Public->second;
  }
  const auto &Declared = PImpl->declaredData().Declarations;
  if (const size_t Index = PImpl->declaredAt(Addr);
      Index < Declared.objects().size()) {
    const pdb_loader_detail::DataDeclaration &Declaration =
        Declared.objects()[Index];
    // The public name is decorated, and is the one the linker knows.
    if (!Object) {
      Object.emplace();
      Object->Name = Declared.name(Declaration);
      Object->Addr = Addr;
    }
    Object->Size = PImpl->declaredBytes(Index);
    Object->Type = PImpl->resolveTpi(Declaration.Type);
    Object->IsBuffer =
        Object->Size && Object->Type && Object->Type->Kind == NdTypeKind::Array;
    std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
    PImpl->TypedDataObjects.emplace(Addr, *Object);
  }
  if (!Object || Object->Name.empty())
    return std::nullopt;
  return Object;
}

std::optional<std::pair<va_t, uint64_t>>
PDBDebugContext::sizedObjectBefore(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  const auto Place = PImpl->sectOffForVA(Addr);
  if (!Place)
    return std::nullopt;
  const auto &Declared = PImpl->declaredData().Declarations;
  const size_t Through = Declared.countThrough(Place->first, Place->second);
  if (Through == 0 || Declared.objects()[Through - 1].Section != Place->first)
    return std::nullopt;
  const uint64_t Bytes = PImpl->declaredBytes(Through - 1);
  if (Bytes == 0)
    return std::nullopt;
  return std::pair{PImpl->addressOf(Declared.objects()[Through - 1]), Bytes};
}

std::pair<std::optional<va_t>, std::optional<va_t>>
PDBDebugContext::dataSymbolsAround(va_t Addr) const {
  if (!PImpl)
    return {};
  if (PImpl->hasLazyPublics()) {
    auto [Before, After] = PImpl->publicsAround(Addr);
    const auto [DeclaredBefore, DeclaredAfter] = PImpl->declaredAround(Addr);
    if (DeclaredBefore && (!Before || *DeclaredBefore > *Before))
      Before = DeclaredBefore;
    if (DeclaredAfter && (!After || *DeclaredAfter < *After))
      After = DeclaredAfter;
    return {Before, After};
  }
  // What the default reads of allDataObjects(), whose objects are kept by
  // their address: the last at or before Addr and the first after it.
  std::lock_guard<std::mutex> Guard(PImpl->PublicMutex);
  std::optional<va_t> Before, After;
  const auto Next = PImpl->DataObjects.upper_bound(Addr);
  if (Next != PImpl->DataObjects.end())
    After = Next->first;
  if (Next != PImpl->DataObjects.begin())
    Before = std::prev(Next)->first;
  return {Before, After};
}

std::optional<va_t> PDBDebugContext::precedingDataSymbol(va_t Addr) const {
  if (!PImpl)
    return std::nullopt;
  if (PImpl->hasLazyPublics()) {
    const auto Public = PImpl->publicAtOrBefore(Addr);
    const std::optional<va_t> Declared = PImpl->declaredAround(Addr).first;
    if (Declared && (!Public || *Declared > Public->first))
      return Declared;
    if (!Public || Public->second)
      return std::nullopt;
    return Public->first;
  }
  return PImpl->materializedDataBefore(Addr);
}

// This narrow reader deliberately avoids resolveTpi's display fallbacks. A
// named, size-less forward declaration is useful in source output but cannot
// authenticate a library receiver or its configuration.
std::optional<AuthenticatedRecordParameter>
PDBDebugContext::Impl::recordParameter(llvm::codeview::TypeIndex TI,
                                       uint64_t Register) const {
  using namespace llvm::codeview;
  bool Pointer = false;
  std::string ForwardName;
  for (unsigned Depth = 0; Depth != ::neverd::limits::debug::kMaxPDBUnwrapDepth;
       ++Depth) {
    auto CV = loadType(Tpi, false, TI);
    if (!CV)
      return std::nullopt;
    if (CV->kind() == TypeLeafKind::LF_MODIFIER) {
      ModifierRecord M;
      if (auto Error = TypeDeserializer::deserializeAs(*CV, M)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      if ((M.Modifiers & ModifierOptions::Volatile) != ModifierOptions::None)
        return std::nullopt;
      TI = M.ModifiedType;
      continue;
    }
    if (!Pointer && CV->kind() == TypeLeafKind::LF_POINTER) {
      PointerRecord P;
      if (auto Error = TypeDeserializer::deserializeAs(*CV, P)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      if (P.getSize() != 8 || P.getPointerKind() != PointerKind::Near64 ||
          (P.getMode() != PointerMode::Pointer &&
           P.getMode() != PointerMode::LValueReference) ||
          P.isVolatile())
        return std::nullopt;
      Pointer = true;
      TI = P.ReferentType;
      continue;
    }
    if (!Pointer || (CV->kind() != TypeLeafKind::LF_CLASS &&
                     CV->kind() != TypeLeafKind::LF_STRUCTURE &&
                     CV->kind() != TypeLeafKind::LF_INTERFACE))
      return std::nullopt;
    ClassRecord C;
    if (auto Error = TypeDeserializer::deserializeAs(*CV, C)) {
      llvm::consumeError(std::move(Error));
      return std::nullopt;
    }
    if (C.getName().empty() ||
        C.getName().size() >
            ::neverd::limits::debug::
                kPDBLoaderPDBDebugContextImplRecordParameterCGetNameSizeLimit ||
        (!ForwardName.empty() && C.getName() != ForwardName))
      return std::nullopt;
    if (C.isForwardRef()) {
      if (!ForwardName.empty())
        return std::nullopt;
      ForwardName = C.getName().str();
      std::lock_guard<std::mutex> Guard(TypeMutex);
      if (!Tpi.Valid || !Tpi.Stream)
        return std::nullopt;
      auto Full = Tpi.Stream->findFullDeclForForwardRef(TI);
      if (!Full) {
        llvm::consumeError(Full.takeError());
        return std::nullopt;
      }
      if (*Full == TI)
        return std::nullopt;
      TI = *Full;
      continue;
    }
    if (!C.getSize() || C.getSize() > std::numeric_limits<uint32_t>::max())
      return std::nullopt;
    return AuthenticatedRecordParameter{Register, C.getName().str(),
                                        static_cast<uint32_t>(C.getSize())};
  }
  return std::nullopt;
}

AuthenticatedReturnValueState
PDBDebugContext::Impl::returnDeclaration(llvm::codeview::TypeIndex TI) const {
  using namespace llvm::codeview;
  using K = AuthenticatedReturnKind;
  if (TI == TypeIndex::Void())
    return {K::NoValue};
  if (TI.isSimple())
    return TI.getSimpleMode() == SimpleTypeMode::NearPointer64
               ? AuthenticatedReturnValueState{K::Pointer, PtrSize}
               : AuthenticatedReturnValueState{};
  auto CV = loadType(Tpi, false, TI);
  if (!CV || CV->kind() != TypeLeafKind::LF_POINTER)
    return {};
  PointerRecord Pointer;
  if (auto E = TypeDeserializer::deserializeAs(*CV, Pointer)) {
    llvm::consumeError(std::move(E));
    return {};
  }
  if (Pointer.getMode() == PointerMode::Pointer &&
      Pointer.getPointerKind() == PointerKind::Near64 &&
      Pointer.getSize() == PtrSize)
    return {K::Pointer, PtrSize};
  return {};
}

void PDBDebugContext::Impl::loadRecordParameters(uint32_t ModuleIndex) const {
  using namespace llvm::codeview;
  if (!RecordParameterModules.insert(ModuleIndex).second || !Native ||
      !hasAnalysisAuthority() || (CPU != CPUType::X64 && CPU != CPUType::ARM64))
    return;
  auto Module = Native->getModuleDebugStream(ModuleIndex);
  if (!Module) {
    llvm::consumeError(Module.takeError());
    return;
  }
  // Walk a module once to reject duplicate procedure entries and malformed
  // tails before publishing any evidence. Neither parameter order nor home
  // slots establish a physical register location.
  const auto &Records = Module->getSymbolArray();
  bool Error = false;
  auto It = CVSymbolArray::Iterator(Records, Records.getExtractor(),
                                    Records.skew(), &Error);
  std::map<va_t, std::vector<AuthenticatedRecordParameter>> Staged;
  std::set<va_t> Ambiguous;
  std::map<va_t, AuthenticatedRecordParameter> Returns;
  std::map<va_t, AuthenticatedReturnValueState> Declarations;
  va_t Entry = 0;
  uint32_t End = 0, CodeSize = 0, Nesting = 0;
  pdb_loader_detail::ModuleSource Source;
  std::optional<TypeIndex> Parameter;
  size_t Work = ::neverd::limits::debug::
      kPDBLoaderPDBDebugContextImplLoadRecordParametersWork;
  auto Registers =
      getTargetRegInfo(Arch::X64).integerParamRegs(BinaryFormat::COFF);
  for (; It != Records.end(); ++It) {
    if (!Work)
      return;
    --Work;
    const auto Kind = It->kind();
    if (const auto Stated = pdb_loader_detail::moduleSource(Kind, It->data())) {
      Source = *Stated;
      continue;
    }
    if (isProcedureSymbol(Kind)) {
      if (Entry)
        return;
      auto Proc = SymbolDeserializer::deserializeAs<ProcSym>(*It);
      if (!Proc) {
        llvm::consumeError(Proc.takeError());
        return;
      }
      Entry = resolveVA(Proc->Segment, Proc->CodeOffset);
      End = Proc->End;
      CodeSize = Proc->CodeSize;
      if (!Entry || !CodeSize || End <= It.offset() ||
          !Records.isOffsetValid(End))
        return;
      if (!Staged.emplace(Entry, std::vector<AuthenticatedRecordParameter>{})
               .second)
        Ambiguous.insert(Entry);
      // Only an ordinary procedure type supplies a source return declaration,
      // and none of an assembler's module does.
      // The physical record-pointer binding below is specific to Win64 RAX.
      if (!isProcedureIdSymbol(Kind) && Source.DescribesProcedures)
        if (auto CV = loadType(Tpi, false, Proc->FunctionType);
            CV && CV->kind() == TypeLeafKind::LF_PROCEDURE) {
          ProcedureRecord Type;
          if (auto E = TypeDeserializer::deserializeAs(*CV, Type))
            llvm::consumeError(std::move(E));
          else if (Type.CallConv == CallingConvention::NearC) {
            if (ReturnDeclarationsAuthenticated) {
              const auto *Range = contributionForVA(Entry);
              if (Range && Range->ExclusiveCode &&
                  Range->Module == ModuleIndex &&
                  Range->Section == Proc->Segment &&
                  CodeSize <= Range->End - Entry) {
                const auto State = returnDeclaration(Type.ReturnType);
                if (State.Kind != AuthenticatedReturnKind::Unknown)
                  Declarations.emplace(Entry, State);
              }
            }
            if (CPU == CPUType::X64)
              if (auto Return =
                      recordParameter(Type.ReturnType,
                                      getTargetRegInfo(Arch::X64).IntReturnReg))
                Returns.emplace(Entry, std::move(*Return));
          }
        }
      Nesting = 0;
      Parameter.reset();
      continue;
    }
    if (!Entry)
      continue;
    if (It.offset() >= End) {
      if (It.offset() != End || Kind != SymbolKind::S_END || Nesting)
        return;
      Entry = 0;
      Parameter.reset();
      continue;
    }
    if (Kind == SymbolKind::S_BLOCK32 || Kind == SymbolKind::S_INLINESITE ||
        Kind == SymbolKind::S_INLINESITE2) {
      ++Nesting;
      Parameter.reset();
      continue;
    }
    if (Kind == SymbolKind::S_END || Kind == SymbolKind::S_INLINESITE_END) {
      if (!Nesting)
        return;
      --Nesting;
      Parameter.reset();
      continue;
    }
    if (Nesting || CPU != CPUType::X64)
      continue;
    if (Kind == SymbolKind::S_LOCAL) {
      Parameter.reset();
      auto Local = SymbolDeserializer::deserializeAs<LocalSym>(*It);
      if (!Local) {
        llvm::consumeError(Local.takeError());
        return;
      }
      if ((Local->Flags & LocalSymFlags::IsParameter) != LocalSymFlags::None)
        Parameter = Local->Type;
      continue;
    }
    if (Kind != SymbolKind::S_DEFRANGE_REGISTER || !Parameter)
      continue;
    auto Range = SymbolDeserializer::deserializeAs<DefRangeRegisterSym>(*It);
    if (!Range) {
      llvm::consumeError(Range.takeError());
      return;
    }
    if (resolveVA(Range->Range.ISectStart, Range->Range.OffsetStart) != Entry ||
        !Range->Range.Range || Range->Range.Range > CodeSize)
      continue;
    bool ContainsEntry = true;
    for (const auto &Gap : Range->Gaps) {
      if (!Gap.Range ||
          uint32_t(Gap.GapStartOffset) + Gap.Range > Range->Range.Range)
        return;
      if (!Gap.GapStartOffset)
        ContainsEntry = false;
    }
    if (!ContainsEntry)
      continue;
    const RegisterId CVRegister =
        static_cast<RegisterId>(uint16_t(Range->Hdr.Register));
    unsigned Index;
    switch (CVRegister) {
    case RegisterId::RCX:
      Index = 0;
      break;
    case RegisterId::RDX:
      Index = 1;
      break;
    case RegisterId::R8:
      Index = 2;
      break;
    case RegisterId::R9:
      Index = 3;
      break;
    default:
      continue;
    }
    if (Index >= Registers.size())
      continue;
    auto Fact = recordParameter(*Parameter, Registers[Index]);
    if (!Fact)
      continue;
    auto &At = Staged[Entry];
    if (At.size() >=
        ::neverd::limits::debug::
            kPDBLoaderPDBDebugContextImplLoadRecordParametersAtSizeLimit)
      return;
    const auto Previous = llvm::find_if(
        At, [&](const auto &P) { return P.Register == Fact->Register; });
    if (Previous == At.end())
      At.push_back(std::move(*Fact));
    else if (Previous->QualifiedType != Fact->QualifiedType ||
             Previous->ObjectBytes != Fact->ObjectBytes)
      Ambiguous.insert(Entry);
  }
  if (Error || Entry)
    return;
  for (auto &[VA, Parameters] : Staged)
    if (!Ambiguous.contains(VA))
      RecordParameters.emplace(VA, std::move(Parameters));
  for (auto &[VA, Return] : Returns)
    if (!Ambiguous.contains(VA))
      RecordReturns.emplace(VA, std::move(Return));
  for (const auto &[VA, State] : Declarations)
    if (!Ambiguous.contains(VA))
      ProcedureReturns.emplace(VA, State);
}

const ProcedureSignatures &PDBDebugContext::procedureSignatures() const {
  static const ProcedureSignatures None;
  if (!PImpl || !PImpl->Native || !PImpl->hasAnalysisAuthority())
    return None;
  std::call_once(PImpl->SignaturesRead, [this] {
    PImpl->joinTypePrefetch();
    PImpl->Signatures = pdb_loader_detail::readProcedureSignatures(
        PImpl->Native->getPDBFile(),
        [this](uint16_t Section, uint32_t Offset) {
          return PImpl->resolveVA(Section, Offset);
        },
        PImpl->PtrSize);
  });
  return PImpl->Signatures;
}

/// The places of \p All at \p Address.
static llvm::ArrayRef<ProcedureSignatures::Place>
placesAt(llvm::ArrayRef<ProcedureSignatures::Place> All, va_t Address) {
  const auto *const First =
      llvm::lower_bound(All, Address, [](const auto &Place, va_t Sought) {
        return Place.Address < Sought;
      });
  const auto *Last = First;
  while (Last != All.end() && Last->Address == Address)
    ++Last;
  return {First, Last};
}

std::optional<FunctionSym> PDBDebugContext::Impl::statedCall(
    llvm::ArrayRef<ProcedureSignatures::Place> Alike) const {
  std::call_once(CallsRead, [&] {
    Calls.reserve(Signatures.Distinct.size());
    for (const ProcedureSignature &Signature : Signatures.Distinct)
      Calls.push_back(microsoftCallScalars(Signature));
  });
  // The code has the signature of each procedure the linker found alike. One
  // that its compiler may have changed says nothing of their code.
  std::optional<FunctionSym> Function;
  std::optional<uint32_t> Last;
  for (const ProcedureSignatures::Place &Place : Alike) {
    if (Last == Place.Signature ||
        Signatures.Distinct[Place.Signature].MayLackParameters)
      continue;
    Last = Place.Signature;
    const std::optional<FunctionSym> &One = Calls[Place.Signature];
    if (!One)
      return std::nullopt;
    Function = Function ? callScalarsOfBoth(std::move(*Function), *One) : One;
    if (!Function)
      return std::nullopt;
  }
  return Function;
}

std::optional<FunctionSym> PDBDebugContext::Impl::namedCall(
    llvm::ArrayRef<ProcedureSignatures::Place> Alike) const {
  std::optional<FunctionSym> Function;
  for (const ProcedureSignatures::Place &Place : Alike) {
    if (Signatures.Distinct[Place.Signature].MayLackParameters)
      continue;
    std::optional<FunctionSym> One = statedCall(Place);
    if (!One)
      return std::nullopt;
    nameCallTypes(*One, llvm::codeview::TypeIndex(Place.Type));
    Function = Function ? callScalarsOfBoth(std::move(*Function), *One)
                        : std::move(One);
    if (!Function)
      return std::nullopt;
  }
  return Function;
}

std::optional<FunctionSym>
PDBDebugContext::resolveCallSignature(va_t Entry) const {
  if (!PImpl || PImpl->CPU != llvm::codeview::CPUType::X64)
    return std::nullopt;
  std::optional<FunctionSym> Function =
      PImpl->statedCall(placesAt(procedureSignatures().Procedures, Entry));
  if (Function)
    Function->Addr = Entry;
  return Function;
}

std::optional<FunctionSym> PDBDebugContext::resolveCallSite(va_t Call) const {
  if (!PImpl || PImpl->CPU != llvm::codeview::CPUType::X64)
    return std::nullopt;
  const auto Alike = placesAt(procedureSignatures().CallSites, Call);
  if (Alike.size() != 1)
    return PImpl->namedCall(Alike);
  std::lock_guard<std::mutex> Guard(PImpl->NamedCallsMutex);
  const auto [Known, Fresh] =
      PImpl->CallSiteTypes.try_emplace(Alike.front().Type);
  if (Fresh)
    Known->second = PImpl->namedCall(Alike);
  return Known->second;
}

std::optional<FunctionSym> PDBDebugContext::resolveCallee(va_t Entry) const {
  std::optional<FunctionSym> Function = resolveFunction(Entry);
  if (!Function || Function->Addr != Entry || !Function->ReturnType ||
      PImpl->CPU != llvm::codeview::CPUType::X64)
    return Function;
  const auto Alike = placesAt(procedureSignatures().Procedures, Entry);
  if (Alike.size() < 2)
    return Function;
  std::optional<FunctionSym> Shared;
  {
    std::lock_guard<std::mutex> Guard(PImpl->NamedCallsMutex);
    const auto [Known, Fresh] = PImpl->SharedEntries.try_emplace(Entry);
    if (Fresh)
      Known->second = PImpl->namedCall(Alike);
    Shared = Known->second;
  }
  if (!Shared)
    return Function;
  // What passes alike has the type every one of them names, a number where
  // one names a pointer or an enumeration and another does not.
  const auto Share = [](TypeRef &Own, const TypeRef &Common) {
    if (!Own || !Common || Own->Size != Common->Size)
      return;
    if (Own->Kind == Common->Kind ||
        (Common->Kind == NdTypeKind::Int &&
         (Own->IsEnum || Own->Kind == NdTypeKind::Ptr)))
      Own = Common;
  };
  // The declaration does not list the address of room for its result, which
  // is the first argument, or the second after a method's object.
  const bool Method =
      !Function->Params.empty() && Function->Params.front().first == "this";
  const std::optional<size_t> Room =
      takesResultAddress(Function->ReturnType, Method)
          ? std::optional<size_t>(Method ? 1 : 0)
          : std::nullopt;
  for (size_t I = 0; I < Function->Params.size(); ++I) {
    const size_t Passed = Room && I >= *Room ? I + 1 : I;
    if (Passed < Shared->Params.size())
      Share(Function->Params[I].second, Shared->Params[Passed].second);
  }
  if (!Room) {
    Share(Function->ReturnType, Shared->ReturnType);
    return Function;
  }
  // Functions that return different records alike write them where the call
  // says: that address is what they have in common.
  if (*Room >= Shared->Params.size())
    return Function;
  const TypeRef &Object = Shared->Params[*Room].second;
  if (Object->Pointee &&
      Object->Pointee->SourceName == Function->ReturnType->SourceName)
    return Function;
  Function->Params.insert(Function->Params.begin() + *Room, {"result", Object});
  Function->ReturnType = Shared->ReturnType;
  return Function;
}

void PDBDebugContext::Impl::nameCallTypes(
    FunctionSym &Function, llvm::codeview::TypeIndex Type) const {
  const TypeRef Declared = functionTypeFromType(Type, /*FromIpi=*/false);
  if (!Declared || !Declared->RetType)
    return;
  // What a call passes, in its order: the object, room for the result, and
  // the declared parameters.
  std::vector<TypeRef> Passed;
  visitProcedureType(
      Type, /*FromIpi=*/false,
      [&](llvm::codeview::TypeIndex, llvm::codeview::CallingConvention,
          llvm::codeview::TypeIndex This, llvm::codeview::FunctionOptions) {
        if (!This.isNoneType())
          Passed.push_back(resolveTpi(This));
      });
  TypeRef Result = Declared->RetType;
  if (Function.ReturnedParameter == Passed.size() && isRecord(Result)) {
    Result = NdType::makePtr(Result);
    Passed.push_back(Result);
  }
  llvm::append_range(Passed, Declared->ParamTypes);
  // No declaration names the type of the flag among them.
  if (Passed.size() + 1 == Function.Params.size() && !Passed.empty())
    Passed.insert(Function.IsVariadic ? Passed.begin() + 1 : Passed.end(),
                  nullptr);
  if (Passed.size() != Function.Params.size())
    return;
  for (size_t I = 0; I < Passed.size(); ++I)
    Function.Params[I].second =
        namedScalar(Function.Params[I].second, Passed[I]);
  Function.ReturnType = namedScalar(Function.ReturnType, Result);
}

void PDBDebugContext::keepSharedParameters(FunctionSym &Function) const {
  if (Function.Params.empty() || Function.IsVariadic || !Function.ReturnType)
    return;
  const std::optional<FunctionSym> Call = resolveCallSignature(Function.Addr);
  if (!Call || Call->IsVariadic)
    return;
  // The declaration does not list the address of room for its result, which
  // is the first argument, or the second after a method's object.
  size_t Kept = Call->Params.size();
  const bool Method = Function.Params.front().first == "this";
  if (takesResultAddress(Function.ReturnType, Method) &&
      Kept > (Method ? 1 : 0))
    --Kept;
  if (Kept < Function.Params.size())
    Function.Params.resize(Kept);
}

std::vector<AuthenticatedRecordParameter>
PDBDebugContext::resolveAuthenticatedRecordParameters(va_t Addr) const {
  if (!PImpl || !PImpl->hasAnalysisAuthority())
    return {};
  const auto Module = PImpl->moduleForVA(Addr);
  if (!Module)
    return {};
  std::lock_guard<std::mutex> Guard(PImpl->RecordParameterMutex);
  PImpl->loadRecordParameters(*Module);
  const auto At = PImpl->RecordParameters.find(Addr);
  return At == PImpl->RecordParameters.end()
             ? std::vector<AuthenticatedRecordParameter>{}
             : At->second;
}

std::optional<AuthenticatedRecordParameter>
PDBDebugContext::resolveAuthenticatedRecordReturn(va_t Addr) const {
  // This populates and validates the same complete module transaction.
  (void)resolveAuthenticatedRecordParameters(Addr);
  if (!PImpl || !PImpl->hasAnalysisAuthority())
    return std::nullopt;
  std::lock_guard<std::mutex> Guard(PImpl->RecordParameterMutex);
  const auto At = PImpl->RecordReturns.find(Addr);
  return At == PImpl->RecordReturns.end() ? std::nullopt
                                          : std::optional(At->second);
}

llvm::Error PDBDebugContext::withPDBFile(
    llvm::function_ref<llvm::Error(llvm::pdb::PDBFile &)> Use) const {
  if (!PImpl || !PImpl->Native)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "the PDB is not kept open");
  // The prefetch opens the type streams unlocked; type resolution shares
  // their lazy record cache under TypeMutex.
  PImpl->joinTypePrefetch();
  std::lock_guard<std::mutex> Guard(PImpl->TypeMutex);
  return Use(PImpl->Native->getPDBFile());
}

bool PDBDebugContext::hasInfo() const { return PImpl && PImpl->Loaded; }

bool PDBDebugContext::hasAuthenticatedImageIdentity() const {
  return PImpl && PImpl->ImageIdentityAuthenticated;
}

bool PDBDebugContext::hasAnalysisAuthority() const {
  return PImpl && PImpl->hasAnalysisAuthority();
}

bool PDBDebugContext::hasAuthenticatedFunctionSignatures() const {
  return PImpl && PImpl->FunctionSignaturesAuthenticated;
}

bool PDBDebugContext::hasAuthenticatedReturnDeclarations() const {
  return PImpl && PImpl->ReturnDeclarationsAuthenticated;
}

AuthenticatedReturnValueState
PDBDebugContext::resolveAuthenticatedReturnValueState(va_t Entry) const {
  if (!hasAuthenticatedReturnDeclarations())
    return {};
  const auto Module = PImpl->moduleForVA(Entry);
  if (!Module)
    return {};
  std::lock_guard<std::mutex> Guard(PImpl->RecordParameterMutex);
  PImpl->loadRecordParameters(*Module);
  const auto It = PImpl->ProcedureReturns.find(Entry);
  return It == PImpl->ProcedureReturns.end() ? AuthenticatedReturnValueState{}
                                             : It->second;
}

bool PDBDebugContext::hasAuthenticatedObjectExtents() const {
  return PImpl && PImpl->ObjectExtentsAuthenticated;
}

bool PDBDebugContext::hasExactObjectMetadataPrerequisites() const {
  // RSDS Phase A remains names-only, including S_LOCAL frame names.  JG TPI
  // + S_BPREL32_ST recovery is the only PDB path that currently authorizes
  // exact locals/params.
  return PImpl && PImpl->ObjectExtentsAuthenticated;
}

} // namespace neverd
