//===- PDBProcedureSignatures.cpp - Signatures a PDB states ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads every procedure's signature at once. The symbols of each module name
/// its procedures' types; those types, the lists of arguments they name and
/// the types in these are then each read once, in the order of the stream,
/// so that a program of tens of thousands of procedures takes a few passes
/// over the parts of the type stream that describe them. Only the class and
/// the size of a type are read of it, and the members of none but the small
/// classes that could pass either as their bytes or by address.
///
//===----------------------------------------------------------------------===//

#include "PDBProcedureSignatures.h"

#include "PDBParameterRecords.h"
#include "PDBStreamBytes.h"

#include "neverd/debug/Limits.h"
#include "neverd/types/CodeViewFunctionParameters.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CVTypeVisitor.h"
#include "llvm/DebugInfo/CodeView/TypeDeserializer.h"
#include "llvm/DebugInfo/CodeView/TypeRecord.h"
#include "llvm/DebugInfo/CodeView/TypeVisitorCallbacks.h"
#include "llvm/DebugInfo/PDB/Native/DbiModuleDescriptor.h"
#include "llvm/DebugInfo/PDB/Native/DbiModuleList.h"
#include "llvm/DebugInfo/PDB/Native/DbiStream.h"
#include "llvm/DebugInfo/PDB/Native/Hash.h"
#include "llvm/DebugInfo/PDB/Native/PDBFile.h"
#include "llvm/DebugInfo/PDB/Native/RawConstants.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

// Parallel.h includes the Windows SDK for worker stacks. Its IMAGE_SYM_*
// macros must not precede LLVM's COFF declarations and inline definitions.
#include "neverd/support/Parallel.h"

#include <algorithm>
#include <compare>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

using namespace neverd;
using namespace neverd::pdb_loader_detail;
using namespace llvm::codeview;
using llvm::support::endian::read16le;
using llvm::support::endian::read32le;

namespace {

/// Runs \p Work(Begin, End) over [0, \p Count) in runs of neighbours, some
/// at once.
template <typename Fn> void forEachRun(size_t Count, Fn Work) {
  constexpr size_t Run = limits::debug::kPDBSignatureRunRecords;
  parallelForEach((Count + Run - 1) / Run, [&](auto Claim, size_t Total) {
    for (size_t I = Claim(); I < Total; I = Claim())
      Work(I * Run, std::min(Count, (I + 1) * Run));
  });
}

template <typename T> void sortUnique(std::vector<T> &Values) {
  llvm::sort(Values);
  Values.erase(std::unique(Values.begin(), Values.end()), Values.end());
}

template <typename T>
size_t indexIn(const std::vector<T> &Sorted, const T &Value) {
  return std::lower_bound(Sorted.begin(), Sorted.end(), Value) - Sorted.begin();
}

/// A record of \p Kind read from \p Type, or none where it is malformed.
template <typename Record>
std::optional<Record> deserialized(const CVType &Type) {
  std::optional<Record> Result(std::in_place);
  if (llvm::Error Failure = TypeDeserializer::deserializeAs(
          const_cast<CVType &>(Type), *Result)) {
    llvm::consumeError(std::move(Failure));
    return std::nullopt;
  }
  return Result;
}

//===----------------------------------------------------------------------===//
// Type records
//===----------------------------------------------------------------------===//

/// A stream of type records, by index.
class TypeRecords {
public:
  TypeRecords(const llvm::pdb::PDBFile &File, uint32_t StreamIndex)
      : Stream(File, StreamIndex) {
    PDBStreamBytes::Room Copy;
    llvm::pdb::TpiStreamHeader Header;
    const auto Bytes = Stream.read(0, sizeof(Header), Copy);
    if (Bytes.empty())
      return;
    std::memcpy(&Header, Bytes.data(), sizeof(Header));
    if (Header.Version != llvm::pdb::PdbTpiV80 ||
        Header.HeaderSize != sizeof(Header) ||
        Header.TypeRecordBytes > Stream.size() - sizeof(Header) ||
        Header.TypeIndexBegin < TypeIndex::FirstNonSimpleIndex ||
        Header.TypeIndexBegin >= Header.TypeIndexEnd)
      return;
    RecordBytes = Header.TypeRecordBytes;
    First = Header.TypeIndexBegin;
    Past = Header.TypeIndexEnd;
    readRuns(File, Header);
  }

  uint32_t count() const { return Past - First; }

  /// Calls \p Visit(Index) for the types whose name falls in one of the
  /// \p Wanted buckets, several at once, in no order.
  template <typename Fn>
  void forEachHashed(const llvm::BitVector &Wanted, Fn Visit) const {
    forEachRun(HashValues ? count() : 0, [&](size_t Begin, size_t End) {
      PDBStreamBytes::Room Copy;
      const auto Bytes = Hashes.read(
          static_cast<uint32_t>(HashOffset + Begin * sizeof(uint32_t)),
          static_cast<uint32_t>((End - Begin) * sizeof(uint32_t)), Copy);
      for (size_t I = 0; I < Bytes.size() / sizeof(uint32_t); ++I) {
        const uint32_t Bucket = read32le(Bytes.data() + I * sizeof(uint32_t));
        if (Bucket < Wanted.size() && Wanted[Bucket])
          Visit(First + static_cast<uint32_t>(Begin + I), Bucket);
      }
    });
  }
  /// The buckets names fall in, or zero where the file has no such index.
  uint32_t buckets() const { return HashValues ? Buckets : 0; }

  /// Reads records for one thread, quickest in the order of their indices.
  class Reader {
  public:
    explicit Reader(const TypeRecords &Types) : Types(Types) {}

    /// The record of \p Type, until the next one is read.
    std::optional<CVType> find(TypeIndex Type) {
      const uint32_t Index = Type.getIndex();
      if (Index < Types.First || Index >= Types.Past)
        return std::nullopt;
      const RunStart &Run = *std::prev(llvm::upper_bound(
          Types.Runs, Index,
          [](uint32_t I, const RunStart &R) { return I < R.Type; }));
      if (At < Run.Type || At > Index) {
        At = Run.Type;
        Offset = Run.Offset;
      }
      for (;;) {
        const uint32_t Bytes = Types.recordBytes(Offset, Copy);
        if (Bytes == 0) {
          At = 0;
          return std::nullopt;
        }
        if (At == Index)
          return CVType(Types.read(Offset, Bytes, Copy));
        Offset += Bytes;
        ++At;
      }
    }

  private:
    const TypeRecords &Types;
    PDBStreamBytes::Room Copy;
    uint32_t At = 0, Offset = 0;
  };

private:
  struct RunStart {
    uint32_t Type, Offset;
  };

  llvm::ArrayRef<uint8_t> read(uint32_t Offset, uint32_t Size,
                               PDBStreamBytes::Room &Copy) const {
    if (Offset > RecordBytes || Size > RecordBytes - Offset)
      return {};
    return Stream.read(Offset + sizeof(llvm::pdb::TpiStreamHeader), Size, Copy);
  }

  /// The bytes of the record at \p Offset with its prefix, or zero.
  uint32_t recordBytes(uint32_t Offset, PDBStreamBytes::Room &Copy) const {
    const auto Prefix = read(Offset, sizeof(RecordPrefix), Copy);
    if (Prefix.empty())
      return 0;
    const uint32_t Bytes = read16le(Prefix.data()) + sizeof(uint16_t);
    return Bytes < sizeof(RecordPrefix) || Bytes > RecordBytes - Offset ? 0
                                                                        : Bytes;
  }

  /// Where each run of records begins, which the file lists every few
  /// thousand bytes, or found by reading every record's length; and where
  /// the file has the hash of every record's name.
  void readRuns(const llvm::pdb::PDBFile &File,
                const llvm::pdb::TpiStreamHeader &Header) {
    PDBStreamBytes::Room Copy;
    if (Header.HashStreamIndex != llvm::pdb::kInvalidStreamIndex)
      Hashes = PDBStreamBytes(File, Header.HashStreamIndex);
    if (Header.HashKeySize == sizeof(uint32_t) &&
        Header.HashValueBuffer.Off >= 0 &&
        Header.HashValueBuffer.Length == uint64_t(count()) * sizeof(uint32_t) &&
        Header.NumHashBuckets >= llvm::pdb::MinTpiHashBuckets &&
        Header.NumHashBuckets <= llvm::pdb::MaxTpiHashBuckets) {
      HashOffset = static_cast<uint32_t>(Header.HashValueBuffer.Off);
      HashValues =
          uint64_t(HashOffset) + Header.HashValueBuffer.Length <= Hashes.size();
      Buckets = Header.NumHashBuckets;
    }
    llvm::ArrayRef<uint8_t> Listed;
    if (Header.IndexOffsetBuffer.Off >= 0)
      Listed = Hashes.read(static_cast<uint32_t>(Header.IndexOffsetBuffer.Off),
                           Header.IndexOffsetBuffer.Length, Copy);
    Runs.reserve(Listed.size() / sizeof(RunStart) + 1);
    for (; Listed.size() >= sizeof(RunStart);
         Listed = Listed.drop_front(sizeof(RunStart)))
      Runs.push_back({read32le(Listed.data()),
                      read32le(Listed.data() + sizeof(uint32_t))});
    const auto InOrder = [&] {
      if (Runs.empty() || Runs.front().Type != First ||
          Runs.front().Offset != 0 || Runs.back().Type >= Past)
        return false;
      for (size_t I = 1; I < Runs.size(); ++I)
        if (Runs[I].Type <= Runs[I - 1].Type ||
            Runs[I].Offset <= Runs[I - 1].Offset)
          return false;
      return true;
    };
    if (InOrder())
      return;
    Runs.assign(1, {First, 0});
    uint32_t Offset = 0;
    for (uint32_t Type = First; Type < Past; ++Type) {
      if (Offset - Runs.back().Offset >= limits::debug::kPDBTypeRunBytes)
        Runs.push_back({Type, Offset});
      const uint32_t Bytes = recordBytes(Offset, Copy);
      if (Bytes == 0)
        break;
      Offset += Bytes;
    }
  }

  PDBStreamBytes Stream, Hashes;
  uint32_t First = 0, Past = 0, RecordBytes = 0;
  std::vector<RunStart> Runs;
  bool HashValues = false;
  uint32_t HashOffset = 0, Buckets = 0;
};

//===----------------------------------------------------------------------===//
// The procedures of the modules
//===----------------------------------------------------------------------===//

/// A procedure's type as a symbol names it: that of the procedure itself, or
/// that of a call through a pointer for what it calls.
struct TypeUse {
  uint32_t Type = 0;
  /// It names an identifier, which names the type.
  bool Identifier = false;
  /// Its code may lack parameters its type lists, unless this many are
  /// placed inside it, in the order of the declaration.
  bool MayLackParameters = false;
  uint16_t Placed = 0;
  /// When they are where such a list puts them: bit 0 without an address of
  /// room for the result, bits 1 and 2 with one as argument 0 or 1.
  uint8_t InOrder = 0;
  /// The parameter its records name that its type may not list.
  ImplicitFlag Flag;
  ModuleSource Source;

  auto operator<=>(const TypeUse &) const = default;
};

/// Where a type is used: at a procedure's entry, or at a call.
struct TypedPlace {
  va_t Address = 0;
  TypeUse Use;
};

/// What the symbols of a program state of its code.
struct TypedPlaces {
  std::vector<TypedPlace> Procedures, CallSites;
};

/// Whether the records from \p Offset to \p End of \p Stream, the inside of a
/// procedure, name a parameter as isImplicitFlag says.  Clang writes the
/// parameters and their places first, after what it says of the whole
/// procedure.
bool namesImplicitFlag(const PDBStreamBytes &Stream, uint32_t Offset,
                       uint32_t End) {
  // From the prefix on: the type of a variable, its flags and its name.
  constexpr uint32_t FlagsAt = sizeof(RecordPrefix) + sizeof(uint32_t);
  constexpr uint32_t NameAt = FlagsAt + sizeof(uint16_t);
  PDBStreamBytes::Room Copy;
  while (Offset < End && End - Offset >= sizeof(RecordPrefix)) {
    const auto Prefix = Stream.read(Offset, sizeof(RecordPrefix), Copy);
    if (Prefix.empty())
      return false;
    const uint32_t Length = read16le(Prefix.data()) + sizeof(uint16_t);
    if (Length < sizeof(RecordPrefix) || Length > End - Offset)
      return false;
    switch (
        static_cast<SymbolKind>(read16le(Prefix.data() + sizeof(uint16_t)))) {
    case SymbolKind::S_FRAMEPROC:
    case SymbolKind::S_INLINEES:
    case SymbolKind::S_DEFRANGE_REGISTER:
    case SymbolKind::S_DEFRANGE_SUBFIELD_REGISTER:
    case SymbolKind::S_DEFRANGE_REGISTER_REL:
    case SymbolKind::S_DEFRANGE_REGISTER_REL_INDIR:
    case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL:
    case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL_FULL_SCOPE:
      break;
    case SymbolKind::S_LOCAL: {
      const auto Record = Stream.read(Offset, Length, Copy);
      if (Record.size() <= NameAt || !(read16le(Record.data() + FlagsAt) &
                                       uint16_t(LocalSymFlags::IsParameter)))
        return false;
      const llvm::StringRef Name(reinterpret_cast<const char *>(Record.data()) +
                                     NameAt,
                                 Record.size() - NameAt);
      if (isImplicitFlag(Name.take_until([](char C) { return C == '\0'; })))
        return true;
      break;
    }
    default:
      return false;
    }
    Offset += Length;
  }
  return false;
}

/// Reads the records from \p Offset to \p End of \p Stream, the inside of a
/// procedure, for the parameters its code has.
void notePlacedParameters(const PDBStreamBytes &Stream, uint32_t Offset,
                          uint32_t End, ParameterRecords Records,
                          TypeUse &Use) {
  PDBStreamBytes::Room Copy;
  while (Offset < End && End - Offset >= sizeof(RecordPrefix)) {
    const auto Prefix = Stream.read(Offset, sizeof(RecordPrefix), Copy);
    if (Prefix.empty())
      return;
    const uint32_t Length = read16le(Prefix.data()) + sizeof(uint16_t);
    if (Length < sizeof(RecordPrefix) || Length > End - Offset)
      return;
    const auto Record = Stream.read(Offset, Length, Copy);
    if (Record.empty())
      return;
    Records.read(CVSymbol(Record));
    Offset += Length;
  }
  Use.Flag = Records.implicitFlag();
  if (!Use.MayLackParameters)
    return;
  const std::vector<ParameterRecord> Passed = Records.passed();
  if (Passed.size() > std::numeric_limits<uint16_t>::max())
    return;
  Use.Placed = static_cast<uint16_t>(Passed.size());
  Use.InOrder = arriveInOrder(Passed, std::nullopt) |
                arriveInOrder(Passed, 0) << 1 | arriveInOrder(Passed, 1) << 2;
}

/// Appends the calls through a pointer in the procedure of a module of
/// \p Source whose inside the records from \p Begin to \p End of \p Stream
/// describe, with the type each states of what it calls. Microsoft's compiler
/// writes these records and those of the memory the procedure allocates last,
/// all of one size, so that nothing else has to be read for them.
void readCallSites(const PDBStreamBytes &Stream, uint32_t Begin, uint32_t End,
                   llvm::function_ref<va_t(uint16_t, uint32_t)> AddressOf,
                   const ModuleSource &Source, std::vector<TypedPlace> &Found) {
  // From the prefix on: the offset of the call, its section, two bytes that
  // say nothing of a call, and the type.
  constexpr uint32_t SiteBytes = 16;
  PDBStreamBytes::Room Copy;
  for (; End >= Begin && End - Begin >= SiteBytes; End -= SiteBytes) {
    const uint8_t *Record =
        Stream.read(End - SiteBytes, SiteBytes, Copy).data();
    if (!Record || read16le(Record) != SiteBytes - sizeof(uint16_t))
      return;
    const auto Kind =
        static_cast<SymbolKind>(read16le(Record + sizeof(uint16_t)));
    if (Kind == SymbolKind::S_HEAPALLOCSITE)
      continue;
    if (Kind != SymbolKind::S_CALLSITEINFO)
      return;
    TypedPlace Call;
    Call.Address = AddressOf(read16le(Record + 8), read32le(Record + 4));
    Call.Use.Type = read32le(Record + 12);
    Call.Use.Source = Source;
    if (Call.Address && Call.Use.Type)
      Found.push_back(Call);
  }
}

/// Appends the procedures the symbols in the first \p Bytes of \p Stream
/// describe, and the calls in them.
void readModule(const PDBStreamBytes &Stream, uint32_t Bytes,
                llvm::function_ref<va_t(uint16_t, uint32_t)> AddressOf,
                TypedPlaces &Found) {
  // The fixed part of a procedure's record, from its prefix on.
  constexpr uint32_t ProcedureBytes = 39;
  PDBStreamBytes::Room Copy;
  Bytes = std::min(Bytes, Stream.size());
  const auto Magic = Stream.read(0, sizeof(uint32_t), Copy);
  if (Magic.empty() ||
      read32le(Magic.data()) != llvm::COFF::DEBUG_SECTION_MAGIC)
    return;
  ModuleSource Source;
  for (uint32_t Offset = sizeof(uint32_t);
       Offset < Bytes && Bytes - Offset >= sizeof(RecordPrefix);) {
    const auto Prefix = Stream.read(Offset, sizeof(RecordPrefix), Copy);
    const uint32_t Length = read16le(Prefix.data()) + sizeof(uint16_t);
    const auto Kind =
        static_cast<SymbolKind>(read16le(Prefix.data() + sizeof(uint16_t)));
    if (Length < sizeof(RecordPrefix) || Length > Bytes - Offset)
      return;
    uint32_t Next = Offset + Length;
    switch (Kind) {
    case SymbolKind::S_COMPILE2:
    case SymbolKind::S_COMPILE3:
      if (const auto Stated =
              moduleSource(Kind, Stream.read(Offset, Length, Copy)))
        Source = *Stated;
      break;
    case SymbolKind::S_LPROC32:
    case SymbolKind::S_GPROC32:
    case SymbolKind::S_LPROC32_ID:
    case SymbolKind::S_GPROC32_ID:
    case SymbolKind::S_LPROC32_DPC:
    case SymbolKind::S_LPROC32_DPC_ID: {
      if (Length < ProcedureBytes)
        break;
      const uint8_t *Record = Stream.read(Offset, ProcedureBytes, Copy).data();
      const uint32_t End = read32le(Record + 8);
      TypedPlace P;
      P.Address = AddressOf(read16le(Record + 36), read32le(Record + 32));
      P.Use.Type = read32le(Record + 28);
      P.Use.Identifier = Kind == SymbolKind::S_LPROC32_ID ||
                         Kind == SymbolKind::S_GPROC32_ID ||
                         Kind == SymbolKind::S_LPROC32_DPC_ID;
      P.Use.MayLackParameters = mayLackParameters(Kind, Source);
      const bool Described = P.Address && P.Use.Type &&
                             Source.DescribesProcedures &&
                             Source.PlatformConvention;
      const uint32_t Inside = std::min(End, Bytes);
      if (Described &&
          (P.Use.MayLackParameters ||
           (!Source.StatesFlags && namesImplicitFlag(Stream, Next, Inside))))
        notePlacedParameters(Stream, Next, Inside,
                             {read16le(Record + 36), read32le(Record + 32)},
                             P.Use);
      if (Described) {
        P.Use.Source = Source;
        Found.Procedures.push_back(P);
      }
      // What lies up to its end describes its inside.
      if (End > Offset && End < Bytes) {
        const auto Last = Stream.read(End, sizeof(RecordPrefix), Copy);
        if (Last.empty())
          break;
        const auto EndKind =
            static_cast<SymbolKind>(read16le(Last.data() + sizeof(uint16_t)));
        if (EndKind == SymbolKind::S_END ||
            EndKind == SymbolKind::S_PROC_ID_END) {
          if (Described)
            readCallSites(Stream, Next, End, AddressOf, Source,
                          Found.CallSites);
          Next = End;
        }
      }
      break;
    }
    default:
      break;
    }
    Offset = Next;
  }
}

TypedPlaces
readProcedures(llvm::pdb::PDBFile &File,
               llvm::function_ref<va_t(uint16_t, uint32_t)> AddressOf) {
  auto Dbi = File.getPDBDbiStream();
  if (!Dbi) {
    llvm::consumeError(Dbi.takeError());
    return {};
  }
  struct ModuleSymbols {
    uint32_t Stream, Bytes;
  };
  std::vector<ModuleSymbols> Modules;
  const llvm::pdb::DbiModuleList &List = Dbi->modules();
  for (uint32_t I = 0; I < List.getModuleCount(); ++I) {
    const auto Module = List.getModuleDescriptor(I);
    if (Module.getModuleStreamIndex() != llvm::pdb::kInvalidStreamIndex &&
        Module.getSymbolDebugInfoByteSize() > sizeof(uint32_t))
      Modules.push_back(
          {Module.getModuleStreamIndex(), Module.getSymbolDebugInfoByteSize()});
  }
  TypedPlaces All;
  std::mutex AllMutex;
  parallelForEach(Modules.size(), [&](auto Claim, size_t Total) {
    TypedPlaces Found;
    for (size_t I = Claim(); I < Total; I = Claim())
      readModule(PDBStreamBytes(File, Modules[I].Stream), Modules[I].Bytes,
                 AddressOf, Found);
    std::lock_guard<std::mutex> Guard(AllMutex);
    llvm::append_range(All.Procedures, Found.Procedures);
    llvm::append_range(All.CallSites, Found.CallSites);
  });
  return All;
}

//===----------------------------------------------------------------------===//
// The types they name
//===----------------------------------------------------------------------===//

/// The class and size of a value.
struct ValueType {
  enum class Class : uint8_t {
    Unknown,
    Nothing,
    Signed,
    Unsigned,
    Pointer,
    Floating,
    Record,
    /// A compiler's vector, such as __m128. It is a record to the types.
    Vector,
  };
  Class Of = Class::Unknown;
  /// Of a record, how a call passes it; Unknown where its size is not known.
  NdRecordPassing Passing = NdRecordPassing::Unknown;
  uint32_t Bytes = 0;

  bool operator==(const ValueType &) const = default;

  bool isRecord() const { return Of == Class::Record; }
  bool fitsRegister() const { return pdb_loader_detail::fitsRegister(Bytes); }
  /// All of it in one word. A size is told up to the largest a type of the
  /// decompiler has: no register holds more.
  uint32_t code() const {
    return uint32_t(Of) | uint32_t(Passing) << 8 |
           std::min<uint32_t>(Bytes, std::numeric_limits<uint16_t>::max())
               << 16;
  }
  static ValueType of(uint32_t Code) {
    return {static_cast<Class>(Code & 0xff),
            static_cast<NdRecordPassing>(Code >> 8 & 0xff), Code >> 16};
  }
  TypeRef type() const;
};

TypeRef ValueType::type() const {
  const auto Size = static_cast<uint16_t>(code() >> 16);
  switch (Of) {
  case Class::Unknown:
    return nullptr;
  case Class::Nothing:
    return NdType::makeVoid();
  case Class::Signed:
  case Class::Unsigned:
    return NdType::makeInt(Size, Of == Class::Signed);
  case Class::Pointer: {
    TypeRef Pointer = NdType::makePtr();
    Pointer->Size = Size;
    return Pointer;
  }
  case Class::Floating:
    return NdType::makeFloat(Size);
  case Class::Record: {
    TypeRef Record = NdType::makeNamedRecord({}, Size);
    Record->Passing = Passing;
    return Record;
  }
  case Class::Vector:
    return NdType::makeVector(NdType::makeFloat(sizeof(float)),
                              Size / sizeof(float), Size);
  }
  return nullptr;
}

/// A record, union or enumeration by the names it is declared with.
struct Declaration {
  /// What declarations of one type share: whether it has a unique name, that
  /// or else its name, and its kind, which a unique name tells too.
  using Identity = std::tuple<bool, llvm::StringRef, TypeLeafKind>;

  TypeLeafKind Kind{};
  bool Forward = false;
  bool Scoped = false;
  bool HasUniqueName = false;
  llvm::StringRef Name, UniqueName;
  ValueType Value;
  /// The list of a record's members.
  TypeIndex Members;

  Identity identity() const {
    return HasUniqueName ? Identity(true, UniqueName, TypeLeafKind{})
                         : Identity(false, Name, Kind);
  }
  /// Its name without the scopes it is declared in.
  llvm::StringRef ownName() const {
    size_t Begin = 0;
    int Nested = 0;
    for (size_t I = 0; I < Name.size(); ++I) {
      Nested += Name[I] == '<' ? 1 : Name[I] == '>' ? -1 : 0;
      if (Nested == 0 && Name.substr(I).starts_with("::"))
        Begin = I + 2;
    }
    return Name.substr(std::min(Begin, Name.size()));
  }
};

/// What a class lists of itself that bears on how it is copied.
struct ClassMembers : TypeVisitorCallbacks {
  /// The types of its bases and of its data.
  llvm::SmallVector<TypeIndex, 4> Holds;
  /// Its methods' names, with the type of each or of its overloads.
  llvm::SmallVector<std::pair<llvm::StringRef, TypeIndex>, 8> Methods;
  /// Where the list goes on.
  TypeIndex Rest;

  using TypeVisitorCallbacks::visitKnownMember;
  llvm::Error visitKnownMember(CVMemberRecord &,
                               BaseClassRecord &Base) override {
    Holds.push_back(Base.getBaseType());
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(CVMemberRecord &,
                               DataMemberRecord &Member) override {
    Holds.push_back(Member.getType());
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(CVMemberRecord &,
                               OneMethodRecord &Method) override {
    Methods.emplace_back(Method.getName(), Method.getType());
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(CVMemberRecord &,
                               OverloadedMethodRecord &Method) override {
    Methods.emplace_back(Method.getName(), Method.getMethodList());
    return llvm::Error::success();
  }
  llvm::Error visitKnownMember(CVMemberRecord &,
                               ListContinuationRecord &List) override {
    Rest = List.getContinuationIndex();
    return llvm::Error::success();
  }
};

class ValueTypes {
public:
  ValueTypes(const TypeRecords &Types, uint16_t PointerBytes)
      : Types(Types), PointerBytes(PointerBytes) {}

  /// Reads the types \p Indices name, each once.
  void read(std::vector<uint32_t> Indices) {
    sortUnique(Indices);
    Known = std::move(Indices);
    Values.resize(Known.size());
    // What only names a record: the definition is elsewhere in the stream.
    std::vector<uint32_t> Forward(Known.size());
    forEachRun(Known.size(), [&](size_t Begin, size_t End) {
      TypeRecords::Reader Records(Types);
      for (size_t I = Begin; I < End; ++I)
        Values[I] = classify(Records, TypeIndex(Known[I]), Forward[I]);
    });
    std::vector<uint32_t> Names;
    for (const uint32_t Index : Forward)
      if (Index)
        Names.push_back(Index);
    sortUnique(Names);
    const std::vector<ValueType> Defined = definitions(Names, 0);
    for (size_t I = 0; I < Known.size(); ++I)
      if (Forward[I])
        if (const ValueType &Value = Defined[indexIn(Names, Forward[I])];
            Value.Of != ValueType::Class::Unknown)
          Values[I] = Value;
  }

  ValueType operator[](TypeIndex Index) const {
    const size_t I = indexIn(Known, Index.getIndex());
    return I < Known.size() && Known[I] == Index.getIndex() ? Values[I]
                                                            : ValueType();
  }

private:
  ValueType primitive(TypeIndex Index) const {
    ValueType Value;
    const TypeRef Type = primitiveType(Index, PointerBytes);
    if (!Type)
      return Value;
    Value.Bytes = Type->Size;
    switch (Type->Kind) {
    case NdTypeKind::Void:
      Value.Of = ValueType::Class::Nothing;
      break;
    case NdTypeKind::Int:
      Value.Of = Type->IsSigned ? ValueType::Class::Signed
                                : ValueType::Class::Unsigned;
      break;
    case NdTypeKind::Ptr:
      Value.Of = ValueType::Class::Pointer;
      break;
    case NdTypeKind::Float:
      Value.Of = ValueType::Class::Floating;
      break;
    default:
      return {};
    }
    return Value;
  }

  ValueType pointer(const PointerRecord &Pointer) const {
    ValueType Value;
    Value.Of = ValueType::Class::Pointer;
    Value.Bytes = PointerBytes;
    if (!Pointer.isPointerToMember())
      return Value;
    // What points to a member is a number, or more of them together, which
    // pass as a record of that size does.
    Value.Bytes = Pointer.getSize();
    if (Value.Bytes == 0) {
      // Its class was not defined there, and so neither is its size.
      Value.Of = ValueType::Class::Record;
      Value.Bytes = PointerBytes;
      return Value;
    }
    if (!Value.fitsRegister()) {
      Value.Of = ValueType::Class::Record;
      Value.Passing = NdRecordPassing::ByValue;
    }
    return Value;
  }

  /// Whether a call may pass \p Value, a record, as the address of a copy
  /// where its bytes would take less of the argument's register: which of
  /// them it does is then worth the reading of its members.
  bool passesUnclearly(const ValueType &Value) const {
    return Value.isRecord() && Value.Passing == NdRecordPassing::Microsoft &&
           Value.fitsRegister() && Value.Bytes < PointerBytes;
  }

  static ValueType record(uint32_t Options, uint64_t Bytes) {
    ValueType Value;
    if (Bytes == 0)
      return Value;
    Value.Bytes = static_cast<uint32_t>(
        std::min<uint64_t>(Bytes, std::numeric_limits<uint32_t>::max()));
    if ((Options & uint32_t(ClassOptions::Intrinsic)) &&
        !Value.fitsRegister()) {
      Value.Of = ValueType::Class::Vector;
      return Value;
    }
    Value.Of = ValueType::Class::Record;
    // Without a constructor of its own its copies are its bytes. With one
    // they may not be, and then a call passes the address of a copy: the
    // members of a small one tell, see copiesItsBytes().
    Value.Passing = Options & uint32_t(ClassOptions::HasConstructorOrDestructor)
                        ? NdRecordPassing::Microsoft
                        : NdRecordPassing::ByValue;
    return Value;
  }

  /// What \p Record declares, its names until the next record is read.
  std::optional<Declaration> declaration(const CVType &Record) const {
    Declaration Result;
    Result.Kind = Record.kind();
    const auto Named = [&](const auto &Tag) {
      const auto Options = static_cast<uint32_t>(Tag.getOptions());
      Result.Forward = Options & uint32_t(ClassOptions::ForwardReference);
      Result.Scoped = Options & uint32_t(ClassOptions::Scoped);
      Result.HasUniqueName = Options & uint32_t(ClassOptions::HasUniqueName);
      Result.Name = Tag.getName();
      Result.UniqueName = Tag.getUniqueName();
      return Options;
    };
    switch (Record.kind()) {
    case LF_CLASS:
    case LF_STRUCTURE:
    case LF_INTERFACE:
      if (const auto Class = deserialized<ClassRecord>(Record)) {
        Result.Value = record(Named(*Class), Class->getSize());
        Result.Members = Class->getFieldList();
        return Result;
      }
      break;
    case LF_CLASS2:
    case LF_STRUCTURE2:
    case LF_INTERFACE2:
      if (const auto Class = deserialized<Class2Record>(Record)) {
        Result.Value = record(Named(*Class), Class->getSize());
        Result.Members = Class->getFieldList();
        return Result;
      }
      break;
    case LF_UNION:
      if (const auto Union = deserialized<UnionRecord>(Record)) {
        Result.Value = record(Named(*Union), Union->getSize());
        Result.Members = Union->getFieldList();
        return Result;
      }
      break;
    case LF_ENUM:
      if (const auto Enum = deserialized<EnumRecord>(Record)) {
        Named(*Enum);
        Result.Value = primitive(Enum->getUnderlyingType());
        return Result;
      }
      break;
    default:
      break;
    }
    return std::nullopt;
  }

  /// The class and size of \p Index. \p Forward is the record to find by
  /// name, where that is one that only names it or the members of each of
  /// its definitions are to be read.
  ValueType classify(TypeRecords::Reader &Records, TypeIndex Index,
                     uint32_t &Forward) const {
    for (int Depth = 0; Depth < limits::debug::kMaxPDBUnwrapDepth; ++Depth) {
      if (Index.isSimple())
        return primitive(Index);
      const std::optional<CVType> Record = Records.find(Index);
      if (!Record)
        return {};
      switch (Record->kind()) {
      case LF_MODIFIER: {
        const auto Modifier = deserialized<ModifierRecord>(*Record);
        if (!Modifier)
          return {};
        Index = Modifier->getModifiedType();
        continue;
      }
      case LF_POINTER: {
        const auto Pointer = deserialized<PointerRecord>(*Record);
        return Pointer ? pointer(*Pointer) : ValueType();
      }
      default: {
        const auto Declared = declaration(*Record);
        if (!Declared)
          return {};
        if (Declared->Forward || passesUnclearly(Declared->Value))
          Forward = Index.getIndex();
        return Declared->Value;
      }
      }
    }
    return {};
  }

  /// The record of \p Index, none where it is not one of \p Kind.
  template <typename Record>
  static std::optional<Record> recordAt(TypeRecords::Reader &Records,
                                        TypeIndex Index, TypeLeafKind Kind) {
    const auto Found = Records.find(Index);
    return Found && Found->kind() == Kind ? deserialized<Record>(*Found)
                                          : std::nullopt;
  }

  /// What \p Index is but for its qualifiers and, with \p Elements, for
  /// being an array of it.
  static TypeIndex unmodified(TypeRecords::Reader &Records, TypeIndex Index,
                              bool Elements = false) {
    for (int Depth = 0; Depth < limits::debug::kMaxPDBUnwrapDepth; ++Depth) {
      if (const auto Modifier =
              recordAt<ModifierRecord>(Records, Index, LF_MODIFIER))
        Index = Modifier->getModifiedType();
      else if (const auto Array =
                   Elements ? recordAt<ArrayRecord>(Records, Index, LF_ARRAY)
                            : std::nullopt)
        Index = Array->getElementType();
      else
        break;
    }
    return Index;
  }

  /// Whether \p Method, a constructor of \p Class or an \p Assignment to
  /// one, or an overload it lists takes away the copy constructor every class
  /// has: another that copies one does, and whatever moves one.
  bool replacesCopies(const Declaration &Class, TypeIndex Method,
                      bool Assignment, TypeRecords::Reader &Records) const {
    llvm::SmallVector<TypeIndex, 4> Overloads;
    const auto Listed = Records.find(Method);
    if (Listed && Listed->kind() == LF_METHODLIST) {
      if (const auto List = deserialized<MethodOverloadListRecord>(*Listed))
        for (const OneMethodRecord &Overload : List->getMethods())
          Overloads.push_back(Overload.getType());
    } else {
      Overloads.push_back(Method);
    }
    return llvm::any_of(Overloads, [&](TypeIndex Overload) {
      const auto Type =
          recordAt<MemberFunctionRecord>(Records, Overload, LF_MFUNCTION);
      const auto List = Type ? recordAt<ArgListRecord>(
                                   Records, Type->getArgumentList(), LF_ARGLIST)
                             : std::nullopt;
      if (!List || List->getIndices().empty())
        return false;
      const auto Pointer = recordAt<PointerRecord>(
          Records, List->getIndices().front(), LF_POINTER);
      if (!Pointer || !(Pointer->getMode() == PointerMode::RValueReference ||
                        (Pointer->getMode() == PointerMode::LValueReference &&
                         !Assignment)))
        return false;
      const auto Record =
          Records.find(unmodified(Records, Pointer->getReferentType()));
      const auto Referent = Record ? declaration(*Record) : std::nullopt;
      return Referent && Referent->identity() == Class.identity();
    });
  }

  /// Whether the members of \p Class let its copies be its bytes, if those
  /// of the records it adds to \p Holds are theirs. A call passes its bytes
  /// where its copy constructor is trivial. None is listed then: one that
  /// the compiler made is listed only where it is not trivial. A lambda
  /// expression's class lists one that moves it, whatever its copies are.
  bool copiesItsBytes(const Declaration &Class,
                      llvm::SmallVectorImpl<uint32_t> &Holds) const {
    const llvm::StringRef Own = Class.ownName();
    const bool Closure = Own.starts_with("<lambda_");
    TypeRecords::Reader Lists(Types), Records(Types);
    TypeIndex Next = Class.Members;
    for (int Depth = 0; Depth < limits::debug::kMaxPDBUnwrapDepth; ++Depth) {
      const auto List = recordAt<FieldListRecord>(Lists, Next, LF_FIELDLIST);
      if (!List)
        return false;
      ClassMembers Members;
      if (llvm::Error Failure = visitMemberRecordStream(List->Data, Members)) {
        llvm::consumeError(std::move(Failure));
        return false;
      }
      for (const auto &[Name, Type] : Members.Methods) {
        const bool Assignment = Name == "operator=";
        // Some compilers leave a template's arguments out of the name.
        if (!Closure &&
            (Assignment || Name == Own || Name == Own.split('<').first) &&
            replacesCopies(Class, Type, Assignment, Records))
          return false;
      }
      for (const TypeIndex Type : Members.Holds) {
        const TypeIndex Held = unmodified(Records, Type, /*Elements=*/true);
        const auto Record = Records.find(Held);
        if (const auto Declared = Record ? declaration(*Record) : std::nullopt;
            Declared && Declared->Kind != LF_ENUM)
          Holds.push_back(Held.getIndex());
      }
      Next = Members.Rest;
      if (Next.isNoneType())
        return true;
    }
    return false;
  }

  /// What defines each of the records and enumerations \p Names name,
  /// Unknown where nothing does or the definitions differ. \p Depth counts
  /// the classes that hold them.
  std::vector<ValueType> definitions(llvm::ArrayRef<uint32_t> Names,
                                     int Depth) const {
    std::vector<ValueType> Result(Names.size());
    const uint32_t Buckets = Types.buckets();
    if (Buckets == 0 || Names.empty())
      return Result;
    // The file hashes the name of every definition, not the record.
    struct Wanted {
      uint32_t Bucket;
      Declaration::Identity Named;
      size_t At;
      auto key() const { return std::tie(Bucket, Named); }
    };
    std::vector<Wanted> Wants;
    Wants.reserve(Names.size());
    llvm::BitVector WantedBuckets(Buckets);
    llvm::BumpPtrAllocator Texts;
    TypeRecords::Reader Records(Types);
    for (size_t I = 0; I < Names.size(); ++I) {
      const auto Record = Records.find(TypeIndex(Names[I]));
      const auto Declared = Record ? declaration(*Record) : std::nullopt;
      if (!Declared)
        continue;
      const uint32_t Bucket =
          llvm::pdb::hashStringV1(Declared->Scoped ? Declared->UniqueName
                                                   : Declared->Name) %
          Buckets;
      WantedBuckets.set(Bucket);
      auto Named = Declared->identity();
      std::get<llvm::StringRef>(Named) =
          std::get<llvm::StringRef>(Named).copy(Texts);
      Wants.push_back({Bucket, Named, I});
    }
    llvm::sort(Wants, [](const Wanted &A, const Wanted &B) {
      return A.key() < B.key();
    });

    std::vector<std::pair<uint32_t, uint32_t>> Candidates;
    std::mutex CandidatesMutex;
    Types.forEachHashed(WantedBuckets, [&](uint32_t Index, uint32_t In) {
      std::lock_guard<std::mutex> Guard(CandidatesMutex);
      Candidates.emplace_back(Index, In);
    });
    llvm::sort(Candidates);
    // A few names have most of the candidates, so that these are what the
    // workers share. Each tells the first that wants it what it defines.
    std::vector<std::pair<size_t, ValueType>> Defines(
        Candidates.size(), {Wants.size(), ValueType()});
    // The small classes whose copies are their bytes if those of the records
    // they hold are.
    std::vector<std::pair<size_t, llvm::SmallVector<uint32_t, 4>>> Holders;
    forEachRun(Candidates.size(), [&](size_t Begin, size_t End) {
      TypeRecords::Reader Defining(Types);
      for (size_t I = Begin; I < End; ++I) {
        const auto Record = Defining.find(TypeIndex(Candidates[I].first));
        const auto Declared = Record ? declaration(*Record) : std::nullopt;
        if (!Declared || Declared->Forward)
          continue;
        const Wanted Has{Candidates[I].second, Declared->identity(), 0};
        const auto First =
            llvm::lower_bound(Wants, Has, [](const Wanted &A, const Wanted &B) {
              return A.key() < B.key();
            });
        if (First == Wants.end() || First->key() != Has.key())
          continue;
        ValueType &Value = Defines[I].second;
        Defines[I] = {First - Wants.begin(), Declared->Value};
        llvm::SmallVector<uint32_t, 4> Holds;
        if (!passesUnclearly(Value) || !copiesItsBytes(*Declared, Holds))
          continue;
        if (Holds.empty()) {
          Value.Passing = NdRecordPassing::ByValue;
          continue;
        }
        std::lock_guard<std::mutex> Guard(CandidatesMutex);
        Holders.emplace_back(I, std::move(Holds));
      }
    });
    if (!Holders.empty() && Depth < limits::debug::kMaxPDBUnwrapDepth) {
      std::vector<uint32_t> Held;
      for (const auto &Holder : Holders)
        llvm::append_range(Held, Holder.second);
      sortUnique(Held);
      const std::vector<ValueType> Parts = definitions(Held, Depth + 1);
      for (const auto &[I, Holds] : Holders)
        if (llvm::all_of(Holds, [&](uint32_t Index) {
              return Parts[indexIn(Held, Index)].Passing ==
                     NdRecordPassing::ByValue;
            }))
          Defines[I].second.Passing = NdRecordPassing::ByValue;
    }
    std::vector<std::optional<ValueType>> Defined(Wants.size());
    for (auto [First, Value] : Defines) {
      if (First >= Wants.size())
        continue;
      std::optional<ValueType> &Other = Defined[First];
      // A copy constructor the compiler made is listed only where a module
      // had a use for it.
      if (Other && Other->isRecord() && Value.isRecord() &&
          Other->Bytes == Value.Bytes && Other->Passing != Value.Passing)
        Other->Passing = Value.Passing = NdRecordPassing::Microsoft;
      Other = Other.value_or(Value) == Value ? Value : ValueType();
    }
    for (size_t I = 0, First = 0; I < Wants.size(); ++I) {
      if (Wants[I].key() != Wants[First].key())
        First = I;
      Result[Wants[I].At] = Defined[First].value_or(ValueType());
    }
    return Result;
  }

  const TypeRecords &Types;
  const uint16_t PointerBytes;
  std::vector<uint32_t> Known;
  std::vector<ValueType> Values;
};

/// A procedure type's record.
struct SignatureRecord {
  bool Read = false;
  /// The type itself, where a symbol names an identifier or a pointer.
  TypeIndex Type;
  bool Instance = false;
  uint8_t Options = 0;
  CallingConvention Convention{};
  uint16_t ParameterCount = 0;
  TypeIndex Result, Arguments;
};

SignatureRecord readSignature(TypeRecords::Reader &Types,
                              TypeRecords::Reader &Identifiers,
                              const TypeUse &Use) {
  SignatureRecord Result;
  TypeIndex Index(Use.Type);
  if (Use.Identifier) {
    const auto Identifier = Identifiers.find(Index);
    if (!Identifier)
      return Result;
    if (Identifier->kind() == LF_FUNC_ID) {
      const auto Function = deserialized<FuncIdRecord>(*Identifier);
      if (!Function)
        return Result;
      Index = Function->getFunctionType();
    } else if (Identifier->kind() == LF_MFUNC_ID) {
      const auto Method = deserialized<MemberFuncIdRecord>(*Identifier);
      if (!Method)
        return Result;
      Index = Method->getFunctionType();
    }
  }
  std::optional<CVType> Record = Types.find(Index);
  // A call may name the pointer it goes through rather than what it calls.
  if (Record && Record->kind() == LF_POINTER) {
    const auto Pointer = deserialized<PointerRecord>(*Record);
    if (!Pointer)
      return Result;
    Index = Pointer->getReferentType();
    Record = Types.find(Index);
  }
  if (!Record)
    return Result;
  Result.Type = Index;
  const auto Take = [&](const auto &Type) {
    Result.Read = true;
    Result.Options = static_cast<uint8_t>(Type.getOptions());
    Result.Convention = Type.getCallConv();
    Result.ParameterCount = Type.getParameterCount();
    Result.Result = Type.getReturnType();
    Result.Arguments = Type.getArgumentList();
  };
  if (Record->kind() == LF_PROCEDURE) {
    if (const auto Type = deserialized<ProcedureRecord>(*Record))
      Take(*Type);
  } else if (Record->kind() == LF_MFUNCTION) {
    if (const auto Type = deserialized<MemberFunctionRecord>(*Record)) {
      Take(*Type);
      Result.Instance = !Type->getThisType().isNoneType();
    }
  }
  return Result;
}

/// A signature in words, none if it is not described: its SignatureFlags,
/// then its result and its parameters by ValueType::code().
using SignatureCode = llvm::SmallVector<uint32_t, 8>;

/// What a signature says of the procedure, above its calling convention.
enum SignatureFlags : uint32_t {
  ConventionMask = 0xff,
  VariadicFlag = 1u << 8,
  InstanceMethodFlag = 1u << 9,
  ResultByAddressFlag = 1u << 10,
  ReturnsObjectFlag = 1u << 11,
  TakesFlagFlag = 1u << 12,
  MayLackParametersFlag = 1u << 13,
};

/// The signature that \p Record and the arguments it lists state of the
/// procedures of \p Use.
SignatureCode signatureCode(const TypeUse &Use, const SignatureRecord &Record,
                            llvm::ArrayRef<TypeIndex> List,
                            const ValueTypes &Values) {
  const ModuleSource &Source = Use.Source;
  const auto NamesNoType = [&](size_t I) { return List[I].isNoneType(); };
  // The empty list of a C definition, which has no parameters, is written as
  // an entry the count leaves out.
  const auto Counted =
      Record.ParameterCount == 0 && List.size() == 1 && NamesNoType(0)
          ? types::CodeViewFunctionParameters{0, false}
          : types::codeViewFunctionParameters(Record.ParameterCount,
                                              List.size(), NamesNoType);
  if (!Counted)
    return {};
  const auto Passes = [&](const ValueType &Value) {
    return Value.Of != ValueType::Class::Unknown &&
           Value.Of != ValueType::Class::Nothing &&
           (Source.PassesRecordsAsC || (Value.Of != ValueType::Class::Record &&
                                        Value.Of != ValueType::Class::Vector));
  };
  const auto Has = [&](FunctionOptions Option) {
    return (Record.Options & uint8_t(Option)) != 0;
  };

  ValueType Returned = Values[Record.Result];
  if (Returned.Of != ValueType::Class::Nothing && !Passes(Returned))
    return {};
  bool ResultByAddress = false;
  if (Returned.isRecord()) {
    if (Returned.Passing == NdRecordPassing::Unknown)
      return {};
    Returned.Passing = returnedRecordPassing(
        Source, Record.Instance, static_cast<FunctionOptions>(Record.Options),
        Returned.Bytes);
    ResultByAddress = Returned.Passing == NdRecordPassing::ByReference;
  }
  uint32_t Flags = uint32_t(debugCallConv(Record.Convention));
  if (Counted->Variadic)
    Flags |= VariadicFlag;
  if (ResultByAddress)
    Flags |= ResultByAddressFlag;
  const unsigned ResultAt = !ResultByAddress ? 0 : Record.Instance ? 2 : 1;
  const unsigned Object = Record.Instance ? 1 : 0;
  const unsigned Listed = Counted->FixedCount + Object;
  const bool TakesFlag =
      Record.Instance &&
      (Has(FunctionOptions::ConstructorWithVirtualBases) ||
       Use.Flag.follows(Listed, Counted->Variadic ? Object : Listed));
  // Where the flag is not after what the type lists, parameters before it may
  // be missing: the code's, or the records'.
  const bool Unclear = Use.Flag.Recorded && !TakesFlag &&
                       (Use.MayLackParameters || !Use.Flag.Position);
  if (Unclear ||
      (Use.MayLackParameters && (!(Use.InOrder >> ResultAt & 1) ||
                                 Use.Placed != Listed + (TakesFlag ? 1 : 0))))
    Flags |= MayLackParametersFlag;
  if (Record.Instance) {
    Flags |= InstanceMethodFlag;
    if (TakesFlag)
      Flags |= ReturnsObjectFlag | TakesFlagFlag;
    else if (Has(FunctionOptions::Constructor))
      Flags |= ReturnsObjectFlag;
  }

  SignatureCode Code;
  Code.reserve(Counted->FixedCount + 2);
  Code.push_back(Flags);
  Code.push_back(Returned.code());
  for (const TypeIndex Index : List.take_front(Counted->FixedCount)) {
    ValueType Value = Values[Index];
    if (!Passes(Value))
      return {};
    if (Value.Of == ValueType::Class::Vector) {
      // A vector passes as a record of its size.
      Value.Of = ValueType::Class::Record;
      Value.Passing = NdRecordPassing::ByReference;
    } else if (Value.isRecord() && Value.Passing == NdRecordPassing::Unknown) {
      // It is the word it takes, or the address of more.
      Value.Passing = NdRecordPassing::Microsoft;
    }
    Code.push_back(Value.code());
  }
  return Code;
}

/// The signature that \p Code is, its types from \p Typed or added there.
ProcedureSignature signatureOf(llvm::ArrayRef<uint32_t> Code,
                               llvm::DenseMap<uint32_t, TypeRef> &Typed) {
  const auto TypeOf = [&](uint32_t Value) {
    const auto [It, New] = Typed.try_emplace(Value);
    if (New)
      It->second = ValueType::of(Value).type();
    return It->second;
  };
  ProcedureSignature Result;
  Result.Convention = static_cast<DebugCallConv>(Code[0] & ConventionMask);
  Result.Variadic = Code[0] & VariadicFlag;
  Result.InstanceMethod = Code[0] & InstanceMethodFlag;
  Result.ResultByAddress = Code[0] & ResultByAddressFlag;
  Result.ReturnsObject = Code[0] & ReturnsObjectFlag;
  Result.TakesFlag = Code[0] & TakesFlagFlag;
  Result.MayLackParameters = Code[0] & MayLackParametersFlag;
  Result.Result = TypeOf(Code[1]);
  for (const uint32_t Value : Code.drop_front(2))
    Result.Parameters.push_back(TypeOf(Value));
  return Result;
}

} // namespace

std::optional<ModuleSource>
pdb_loader_detail::moduleSource(SymbolKind Kind,
                                llvm::ArrayRef<uint8_t> Record) {
  // The fixed parts, from the prefix on; the compiler's name follows them.
  constexpr size_t Compile2Bytes = 22, Compile3Bytes = 26;
  size_t Fixed = 0;
  if (Kind == SymbolKind::S_COMPILE3)
    Fixed = Compile3Bytes;
  else if (Kind == SymbolKind::S_COMPILE2)
    Fixed = Compile2Bytes;
  if (Fixed == 0 || Record.size() <= Fixed)
    return std::nullopt;
  const llvm::StringRef Compiler(reinterpret_cast<const char *>(Record.data()) +
                                     Fixed,
                                 Record.size() - Fixed);
  const uint32_t Flags = read32le(Record.data() + sizeof(RecordPrefix));
  const bool Microsoft = Compiler.starts_with("Microsoft");
  ModuleSource Source;
  Source.KeepsLocalParameters = Microsoft;
  Source.StatesFlags = Microsoft;
  Source.PointsToParameters = Microsoft;
  switch (static_cast<SourceLanguage>(Flags & 0xff)) {
  case SourceLanguage::C:
    Source.StatesSmallResults = true;
    break;
  case SourceLanguage::Cpp:
    Source.StatesSmallResults = Microsoft;
    break;
  case SourceLanguage::Rust:
    // Two registers for a record of two scalars, as a slice is.
    Source.PassesRecordsAsC = false;
    break;
  case SourceLanguage::ObjC:
  case SourceLanguage::ObjCpp:
  case SourceLanguage::Link:
  case SourceLanguage::Cvtres:
    break;
  case SourceLanguage::Masm:
    Source.DescribesProcedures = false;
    break;
  default:
    Source.PlatformConvention = false;
    break;
  }
  return Source;
}

NdRecordPassing
pdb_loader_detail::returnedRecordPassing(const ModuleSource &Source,
                                         bool Instance, FunctionOptions Options,
                                         uint64_t Bytes) {
  if (Instance)
    return NdRecordPassing::ByReference;
  if (fitsRegister(Bytes) && !Source.StatesSmallResults)
    return NdRecordPassing::Microsoft;
  return (Options & FunctionOptions::CxxReturnUdt) != FunctionOptions::None
             ? NdRecordPassing::ByReference
             : NdRecordPassing::ByValue;
}

ProcedureSignatures pdb_loader_detail::readProcedureSignatures(
    llvm::pdb::PDBFile &File,
    llvm::function_ref<va_t(uint16_t Section, uint32_t Offset)> AddressOf,
    uint16_t PointerBytes) {
  ProcedureSignatures Result;
  const TypeRecords Types(File, llvm::pdb::StreamTPI);
  if (Types.count() == 0)
    return Result;
  const TypeRecords Identifiers(File, llvm::pdb::StreamIPI);
  const TypedPlaces Places = readProcedures(File, AddressOf);

  std::vector<TypeUse> Uses;
  Uses.reserve(Places.Procedures.size() + Places.CallSites.size());
  for (const auto *Kind : {&Places.Procedures, &Places.CallSites})
    for (const TypedPlace &Place : *Kind)
      Uses.push_back(Place.Use);
  sortUnique(Uses);
  std::vector<SignatureRecord> Records(Uses.size());
  forEachRun(Uses.size(), [&](size_t Begin, size_t End) {
    TypeRecords::Reader Type(Types), Identifier(Identifiers);
    for (size_t I = Begin; I < End; ++I)
      Records[I] = readSignature(Type, Identifier, Uses[I]);
  });

  std::vector<uint32_t> Lists;
  for (const SignatureRecord &Record : Records)
    if (Record.Read)
      Lists.push_back(Record.Arguments.getIndex());
  sortUnique(Lists);
  std::vector<std::optional<llvm::SmallVector<TypeIndex, 4>>> Arguments(
      Lists.size());
  forEachRun(Lists.size(), [&](size_t Begin, size_t End) {
    TypeRecords::Reader Type(Types);
    for (size_t I = Begin; I < End; ++I) {
      const TypeIndex Index(Lists[I]);
      if (Index.isNoneType())
        Arguments[I].emplace();
      else if (const auto Record = Type.find(Index);
               Record && Record->kind() == LF_ARGLIST)
        if (const auto List = deserialized<ArgListRecord>(*Record))
          Arguments[I].emplace(List->getIndices());
    }
  });

  std::vector<uint32_t> Named;
  for (const SignatureRecord &Record : Records)
    if (Record.Read)
      Named.push_back(Record.Result.getIndex());
  for (const auto &List : Arguments)
    if (List)
      for (const TypeIndex Index : *List)
        Named.push_back(Index.getIndex());
  ValueTypes Values(Types, PointerBytes);
  Values.read(std::move(Named));

  std::vector<SignatureCode> Codes(Uses.size());
  forEachRun(Uses.size(), [&](size_t Begin, size_t End) {
    for (size_t I = Begin; I < End; ++I)
      if (Records[I].Read)
        if (const auto &List =
                Arguments[indexIn(Lists, Records[I].Arguments.getIndex())])
          Codes[I] = signatureCode(Uses[I], Records[I], *List, Values);
  });

  // One signature for the procedures that take and return the same.
  constexpr uint32_t Undescribed = std::numeric_limits<uint32_t>::max();
  llvm::DenseMap<llvm::ArrayRef<uint32_t>, uint32_t> Known;
  llvm::DenseMap<uint32_t, TypeRef> Typed;
  std::vector<uint32_t> SignatureOf(Uses.size(), Undescribed);
  for (size_t I = 0; I < Uses.size(); ++I) {
    if (Codes[I].empty())
      continue;
    const auto [It, New] = Known.try_emplace(
        Codes[I], static_cast<uint32_t>(Result.Distinct.size()));
    SignatureOf[I] = It->second;
    if (New)
      Result.Distinct.push_back(signatureOf(Codes[I], Typed));
  }

  // The places of a kind whose types are described, and the number of others.
  const auto Describe =
      [&](llvm::ArrayRef<TypedPlace> Found,
          std::vector<ProcedureSignatures::Place> &Described) {
        size_t Others = 0;
        Described.reserve(Found.size());
        for (const TypedPlace &Place : Found) {
          const size_t Use = indexIn(Uses, Place.Use);
          if (SignatureOf[Use] == Undescribed)
            ++Others;
          else
            Described.push_back({Place.Address, SignatureOf[Use],
                                 Records[Use].Type.getIndex()});
        }
        sortUnique(Described);
        return Others;
      };
  Result.Undescribed = Describe(Places.Procedures, Result.Procedures);
  Describe(Places.CallSites, Result.CallSites);
  return Result;
}
