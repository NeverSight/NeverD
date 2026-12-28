//===- VitaModule.cpp - PlayStation Vita modules --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a PlayStation Vita module. Every number in it is little-endian.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Vita/VitaModule.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <zlib.h>

namespace neverd::vita {
namespace {

using limits::loader::kMaxDeflateExpansion;
using limits::loader::kMaxVitaModuleBytes;

constexpr unsigned kWordBytes = 4;

// The ELF header of a module and its program headers, by offsets.
constexpr unsigned kELFHeaderBytes = 52;
constexpr unsigned kProgramHeaderBytes = 32;
constexpr unsigned kTypeAt = 16;
constexpr unsigned kMachineAt = 18;
constexpr unsigned kVersionAt = 20;
constexpr unsigned kEntryAt = 24;
constexpr unsigned kProgramHeadersAt = 28;
constexpr unsigned kFlagsAt = 36;
constexpr unsigned kProgramHeaderSizeAt = 42;
constexpr unsigned kProgramHeaderCountAt = 44;

// The header of a signed file. The other headers, and a record for each
// segment of where the file has it, are at the offsets it gives.
constexpr uint32_t kSignedMagic = 0x00454353; // "SCE" and a zero.
constexpr uint32_t kSignedVersion = 3;
constexpr uint16_t kSignedProgram = 1;
constexpr unsigned kSignedHeaderBytes = 0x80;
constexpr unsigned kSignedVersionAt = 0x04;
constexpr unsigned kSignedCategoryAt = 0x0A;
constexpr unsigned kSignatureAt = 0x38;
constexpr unsigned kSignedELFHeaderAt = 0x40;
constexpr unsigned kSignedProgramHeadersAt = 0x48;
constexpr unsigned kSignedSegmentsAt = 0x58;
constexpr unsigned kSignatureBytes = 0x20;
constexpr unsigned kSignedSegmentBytes = 0x20;
// How such a file stores a segment.
constexpr uint64_t kStoredPlain = 1;
constexpr uint64_t kStoredCompressed = 2;
constexpr uint64_t kStoredEncrypted = 1;
constexpr uint64_t kStoredReadable = 2;

// Where the public tools link a module. One that the system may put anywhere,
// and that states no addresses a program can use, is read as if it was put
// there. Below the first page no address is valid.
constexpr uint32_t kUsualAddress = 0x81000000;
constexpr uint32_t kPageBytes = 0x1000;

// A place in a segment, as the module's records give it: the number of the
// segment above its offset. All bits set stand for no place.
constexpr unsigned kOffsetBits = 30;
constexpr uint32_t kNoPlace = 0xFFFFFFFF;

/// What the address of a function in Thumb code has set.
constexpr uint32_t kThumbBit = 1;

// The module's own record of itself, by offsets. What stands behind the part
// that every version has is in kInformationLayouts.
constexpr unsigned kModuleVersionAt = 0x02;
constexpr unsigned kModuleNameAt = 0x04;
constexpr unsigned kModuleNameBytes = 26;
constexpr unsigned kInformationFormatAt = 0x1F;
constexpr unsigned kExportsAt = 0x24;
constexpr unsigned kImportsAt = 0x2C;
constexpr unsigned kFingerprintAt = 0x34;

/// Where a version of the record has a field, or zero for one it lacks.
struct InformationLayout {
  uint8_t Format;
  uint8_t Bytes;
  uint8_t Start;
  uint8_t UnwindIndex;
  uint8_t UnwindTable;
  uint8_t ThreadLocal;
};
constexpr InformationLayout kInformationLayouts[] = {
    {0, 0x34, 0, 0, 0, 0},
    {1, 0x40, 0x38, 0, 0, 0},
    {2, 0x48, 0x38, 0x40, 0, 0},
    {3, 0x54, 0x38, 0x40, 0, 0x48},
    {6, 0x5C, 0x44, 0x4C, 0x54, 0x38},
};

/// A record of a library, by the size it starts with: where it has the
/// library's number, or zero if it lacks that, its name, and the tables of
/// its symbols. They are pairs of a table of numbers and one of addresses,
/// and hold the functions, the variables and the thread-local variables. The
/// kinds that have no pair of their own follow in the last one.
struct LibraryLayout {
  uint8_t Bytes;
  uint8_t NID;
  uint8_t Name;
  uint8_t Tables;
  uint8_t Pairs;
};
constexpr LibraryLayout kExportLayouts[] = {
    {0x1C, 0, 0x10, 0x14, 1},
    {0x20, 0x10, 0x14, 0x18, 1},
};
constexpr LibraryLayout kImportLayouts[] = {
    {0x24, 0x0C, 0x10, 0x14, 2},
    {0x2C, 0, 0x10, 0x14, 3},
    {0x34, 0x10, 0x14, 0x1C, 3},
};
constexpr unsigned kLibraryVersionAt = 0x02;
constexpr unsigned kLibraryAttributesAt = 0x04;
constexpr unsigned kLibraryCountsAt = 0x06;

/// The number under which a module exports where it starts.
constexpr uint32_t kModuleStartNID = 0x935CD196;

// The stub of an imported function: three instructions, and the address of
// the list of its other uses, if it has any.
constexpr unsigned kStubCodeBytes = 12;
constexpr unsigned kStubBytes = 16;

// A list of uses starts with a word that has its version, zero, below its
// size in bytes, that word with them.
constexpr uint32_t kUseListSize = 0x0FFFFFF0;
constexpr unsigned kUseListVersionBits = 4;
constexpr unsigned kShortUseBytes = 8;
constexpr unsigned kLongUseBytes = 12;

/// The relocation that marks where a module starts and changes nothing. The
/// ELF ABI has given the number up.
constexpr uint8_t R_ARM_RBASE = 255;

/// Whether the system has a relocation of type \p Type that stores a target.
bool storesTarget(uint8_t Type) {
  using namespace llvm::ELF;
  switch (Type) {
  case R_ARM_ABS32:
  case R_ARM_REL32:
  case R_ARM_THM_CALL:
  case R_ARM_CALL:
  case R_ARM_JUMP24:
  case R_ARM_TARGET1:
  case R_ARM_TARGET2:
  case R_ARM_PREL31:
  case R_ARM_MOVW_ABS_NC:
  case R_ARM_MOVT_ABS:
  case R_ARM_THM_MOVW_ABS_NC:
  case R_ARM_THM_MOVT_ABS:
    return true;
  default:
    return false;
  }
}

/// The bytes of an entry of relocations, by its format.
constexpr uint8_t kRelocationBytes[] = {12, 8, 8, 8, 4, 4, 4, 4, 4, 4};

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "PlayStation Vita module: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

uint16_t half(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read16le(Bytes.data() + At);
}

uint32_t word(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read32le(Bytes.data() + At);
}

uint64_t twoWords(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read64le(Bytes.data() + At);
}

/// The \p Count bits of \p Word from \p First on.
constexpr uint32_t bits(uint32_t Word, unsigned First, unsigned Count) {
  return (Word >> First) & llvm::maskTrailingOnes<uint32_t>(Count);
}

/// Whether \p Size bytes from \p At on lie within the first \p End.
bool fits(uint64_t At, uint64_t Size, uint64_t End) {
  return At <= End && Size <= End - At;
}

bool isSigned(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= kSignedHeaderBytes && word(Bytes, 0) == kSignedMagic &&
         word(Bytes, kSignedVersionAt) == kSignedVersion &&
         half(Bytes, kSignedCategoryAt) == kSignedProgram;
}

/// Whether \p Bytes start with the header of a little-endian 32-bit ELF file.
bool isELF(llvm::ArrayRef<uint8_t> Bytes) {
  using namespace llvm::ELF;
  return Bytes.size() >= kELFHeaderBytes &&
         std::memcmp(Bytes.data(), ElfMagic, std::strlen(ElfMagic)) == 0 &&
         Bytes[EI_CLASS] == ELFCLASS32 && Bytes[EI_DATA] == ELFDATA2LSB;
}

/// What reading a module may still take of memory. Records can share a table
/// or a name, and state sizes and counts the file need not have the bytes
/// for: each is paid for before it is read.
class Allowance {
public:
  llvm::Error take(uint64_t Bytes, const llvm::Twine &What) {
    if (Bytes > Left)
      return failure(What + " would take it past the " +
                     hex(kMaxVitaModuleBytes) + " bytes a module may hold");
    Left -= Bytes;
    return llvm::Error::success();
  }

private:
  uint64_t Left = kMaxVitaModuleBytes;
};

/// The bytes of \p S, segment \p Index of the file \p Bytes.
llvm::Expected<std::vector<uint8_t>> expand(llvm::ArrayRef<uint8_t> Bytes,
                                            const Segment &S, size_t Index) {
  if (S.IsEncrypted)
    return failure("segment " + llvm::Twine(Index) + " is encrypted");
  if (!S.InitialSize)
    return std::vector<uint8_t>();
  const llvm::ArrayRef<uint8_t> Stored = Bytes.slice(S.FileOffset, S.FileSize);
  if (!S.IsCompressed)
    return std::vector<uint8_t>(Stored.begin(), Stored.end());
  const auto Misfit = [&] {
    return failure("segment " + llvm::Twine(Index) +
                   " does not expand to its " + hex(S.InitialSize) + " bytes");
  };
  // No stream of this length can: nothing is made room for on its word.
  if (S.InitialSize > uint64_t(Stored.size()) * kMaxDeflateExpansion)
    return Misfit();
  std::vector<uint8_t> Data(S.InitialSize);
  uLongf Written = static_cast<uLongf>(Data.size());
  // What the file has behind the stream fills it up to a whole block.
  uLong Read = static_cast<uLong>(Stored.size());
  if (uncompress2(Data.data(), &Written, Stored.data(), &Read) != Z_OK ||
      Written != Data.size())
    return Misfit();
  return Data;
}

/// Give the loaded segments of \p File their addresses: those it states
/// where a program can have them there. Otherwise a module that the system
/// may put anywhere is moved as a whole, and if its segments overlap, they
/// are put one behind the other.
llvm::Error place(Headers &File) {
  std::vector<Segment *> Loaded;
  uint64_t Together = 0;
  for (Segment &S : File.Segments) {
    S.Address = S.StatedAddress;
    if (!S.isLoaded() || !S.MemorySize)
      continue;
    Loaded.push_back(&S);
    Together += S.MemorySize;
  }
  if (Loaded.empty())
    return failure("it has no segment to load");
  if (Together > kMaxVitaModuleBytes)
    return failure("its segments take " + hex(Together) +
                   " bytes, more than the console has");
  std::vector<Segment *> ByAddress = Loaded;
  llvm::stable_sort(ByAddress, [](const Segment *A, const Segment *B) {
    return A->StatedAddress < B->StatedAddress;
  });
  constexpr uint64_t End = uint64_t(1) << 32;
  // The first address behind the segments, or End + 1 where two overlap.
  uint64_t Behind = 0;
  for (const Segment *S : ByAddress)
    Behind = S->StatedAddress < Behind
                 ? End + 1
                 : uint64_t(S->StatedAddress) + S->MemorySize;
  if (Behind <= End && ByAddress.front()->StatedAddress >= kPageBytes)
    return llvm::Error::success();
  if (File.Type == FixedProgram)
    return failure("its segments cannot be at the addresses it states");
  if (Behind <= End - kUsualAddress) {
    for (Segment &S : File.Segments)
      if (S.isLoaded())
        S.Address += kUsualAddress;
    return llvm::Error::success();
  }
  uint64_t Next = kUsualAddress;
  for (Segment &S : File.Segments) {
    if (!S.isLoaded())
      continue;
    Next = llvm::alignTo(Next, llvm::isPowerOf2_32(S.Alignment)
                                   ? std::max(S.Alignment, kPageBytes)
                                   : kPageBytes);
    if (Next + S.MemorySize > End)
      return failure("its segments do not fit into the console's memory");
    S.Address = static_cast<uint32_t>(Next);
    Next += S.MemorySize;
  }
  return llvm::Error::success();
}

/// Applies the relocations of a module in the order the system does. An entry
/// can count from the one before it, and take over its target and types.
class Relocator {
public:
  Relocator(Module &M, Allowance &Left)
      : M(M), Segments(M.File.Segments), Left(Left) {}

  /// Apply \p Entries, the bytes of segment \p Index.
  llvm::Error run(llvm::ArrayRef<uint8_t> Entries, size_t Index) {
    Source = Index;
    Place = 0;
    Offset = Addend = 0;
    Symbol = kNoSegment;
    First = Second = llvm::ELF::R_ARM_NONE;
    for (size_t At = 0; At < Entries.size();) {
      if (Entries.size() - At < kWordBytes)
        return invalid("end within an entry");
      const uint32_t Entry = word(Entries, At);
      const unsigned Format = bits(Entry, 0, 4);
      if (Format >= std::size(kRelocationBytes))
        return invalid("have an entry of unknown format " +
                       llvm::Twine(Format));
      // Every other format counts from an earlier entry.
      if (At == 0 && Format > 1)
        return invalid("start with an entry that counts from another");
      const unsigned Bytes = kRelocationBytes[Format];
      if (Entries.size() - At < Bytes)
        return invalid("end within an entry");
      if (llvm::Error E = apply(Format, Entry, Entries.slice(At, Bytes)))
        return E;
      At += Bytes;
    }
    return llvm::Error::success();
  }

private:
  llvm::Error invalid(const llvm::Twine &What) const {
    return failure("the relocations in segment " + llvm::Twine(Source) + " " +
                   What);
  }

  llvm::Error apply(unsigned Format, uint32_t Entry,
                    llvm::ArrayRef<uint8_t> Bytes) {
    using namespace llvm::ELF;
    switch (Format) {
    case 0:
      if (llvm::Error E = setPlace(bits(Entry, 16, 4), word(Bytes, 8)))
        return E;
      if (llvm::Error E = setTarget(Entry, word(Bytes, 4)))
        return E;
      First = static_cast<uint8_t>(bits(Entry, 8, 8));
      Second = static_cast<uint8_t>(bits(Entry, 20, 7));
      return storeBoth(bits(Entry, 27, 5));
    case 1: {
      const uint32_t More = word(Bytes, 4);
      if (llvm::Error E =
              setPlace(bits(Entry, 16, 4),
                       bits(Entry, 20, 12) | bits(More, 0, 10) << 12))
        return E;
      if (llvm::Error E = setTarget(Entry, bits(More, 10, 22)))
        return E;
      First = static_cast<uint8_t>(bits(Entry, 8, 8));
      Second = R_ARM_NONE;
      return storeBoth(0);
    }
    case 2:
      if (llvm::Error E = setTarget(Entry, word(Bytes, 4)))
        return E;
      First = static_cast<uint8_t>(bits(Entry, 8, 8));
      Second = R_ARM_NONE;
      Offset += bits(Entry, 16, 16);
      return storeBoth(0);
    case 3: {
      if (llvm::Error E = setTarget(Entry, word(Bytes, 4)))
        return E;
      const bool IsThumb = bits(Entry, 8, 1) != 0;
      First = IsThumb ? R_ARM_THM_MOVW_ABS_NC : R_ARM_MOVW_ABS_NC;
      Second = IsThumb ? R_ARM_THM_MOVT_ABS : R_ARM_MOVT_ABS;
      Offset += bits(Entry, 9, 18);
      return storeBoth(bits(Entry, 27, 5));
    }
    // Another pair of instructions that make up the same address.
    case 4:
      if (!storesHalves())
        return invalid("repeat a pair that is none");
      Offset += bits(Entry, 4, 23);
      return storeBoth(bits(Entry, 27, 5));
    case 5:
      if (!storesHalves())
        return invalid("repeat a pair that is none");
      Offset += bits(Entry, 4, 9);
      if (llvm::Error E = storeBoth(bits(Entry, 13, 5)))
        return E;
      Offset += bits(Entry, 18, 9);
      return storeBoth(bits(Entry, 27, 5));
    // Words that have an address of the file's own.
    case 6:
      if (!bits(Entry, 4, 28))
        return invalid("name a place twice");
      Offset += bits(Entry, 4, 28);
      return moveWord();
    default: {
      constexpr uint8_t StepBits[] = {7, 4, 2};
      const unsigned Width = StepBits[Format - 7];
      uint32_t Steps = bits(Entry, 4, 28);
      do {
        Offset += bits(Steps, 0, Width) * kWordBytes;
        if (llvm::Error E = moveWord())
          return E;
        Steps >>= Width;
      } while (Steps);
      return llvm::Error::success();
    }
    }
  }

  llvm::Error setPlace(unsigned Segment, uint32_t At) {
    if (!isLoaded(Segment))
      return invalid("are for segment " + llvm::Twine(Segment) +
                     ", which is not loaded");
    Place = Segment;
    Offset = At;
    return llvm::Error::success();
  }

  /// The target of \p Entry, \p Value behind the start of its segment.
  llvm::Error setTarget(uint32_t Entry, uint32_t Value) {
    Symbol = static_cast<uint8_t>(bits(Entry, 4, 4));
    if (Symbol != kNoSegment && !isLoaded(Symbol))
      return invalid("lead to segment " + llvm::Twine(Symbol) +
                     ", which is not loaded");
    Addend = Value;
    return llvm::Error::success();
  }

  bool isLoaded(unsigned Segment) const {
    return Segment < Segments.size() && Segments[Segment].isLoaded();
  }

  bool storesHalves() const {
    using namespace llvm::ELF;
    return (First == R_ARM_MOVW_ABS_NC && Second == R_ARM_MOVT_ABS) ||
           (First == R_ARM_THM_MOVW_ABS_NC && Second == R_ARM_THM_MOVT_ABS);
  }

  /// Store the target at the place and, by the second type, \p Distance bytes
  /// behind it.
  llvm::Error storeBoth(uint32_t Distance) {
    if (llvm::Error E = store(First, Offset))
      return E;
    if (Second == llvm::ELF::R_ARM_NONE)
      return llvm::Error::success();
    return store(Second, uint64_t(Offset) + Distance);
  }

  llvm::Error store(uint8_t Type, uint64_t At) {
    if (!storesTarget(Type)) {
      if (Type != llvm::ELF::R_ARM_NONE && Type != llvm::ELF::R_ARM_V4BX &&
          Type != R_ARM_RBASE)
        ++M.UnknownTypes[Type];
      return llvm::Error::success();
    }
    llvm::Expected<uint32_t> Held = wordAt(At);
    if (!Held)
      return Held.takeError();
    const uint32_t Base = Symbol == kNoSegment ? 0 : Segments[Symbol].Address;
    return record(At, Type, Symbol, Base + Addend, *Held);
  }

  /// Move the address in the word at the place to where its segment is now.
  llvm::Error moveWord() {
    First = llvm::ELF::R_ARM_ABS32;
    Second = llvm::ELF::R_ARM_NONE;
    llvm::Expected<uint32_t> Held = wordAt(Offset);
    if (!Held)
      return Held.takeError();
    for (size_t I = 0; I < Segments.size() && I < kNoSegment; ++I) {
      const Segment &S = Segments[I];
      const uint32_t Into = *Held - S.StatedAddress;
      if (S.isLoaded() && Into < S.MemorySize)
        return record(Offset, First, static_cast<uint8_t>(I), S.Address + Into,
                      *Held);
    }
    return invalid("take " + hex(*Held) + " for an address of the module");
  }

  /// The word at \p At, or a failure where the system would not store one.
  llvm::Expected<uint32_t> wordAt(uint64_t At) const {
    const Segment &S = Segments[Place];
    if (!fits(At, kWordBytes, S.MemorySize))
      return invalid("name " + hex(At) + ", which is outside segment " +
                     llvm::Twine(Place));
    uint8_t Bytes[kWordBytes] = {};
    if (At < S.Data.size())
      std::memcpy(Bytes, S.Data.data() + At,
                  std::min<size_t>(kWordBytes, S.Data.size() - At));
    return word(Bytes, 0);
  }

  llvm::Error record(uint64_t At, uint8_t Type, uint8_t Of, uint32_t Target,
                     uint32_t Held) {
    if (llvm::Error E = Left.take(sizeof(Relocation), "its relocations"))
      return E;
    Segment &S = Segments[Place];
    const uint32_t Address = S.Address + static_cast<uint32_t>(At);
    // No more than 31 bits of such a distance are stored, and the public tools
    // leave the last bit of the addend as their sum has it.
    if (Type == llvm::ELF::R_ARM_PREL31)
      Target = Address + llvm::SignExtend32<31>(Target - Address);
    const std::optional<uint32_t> Value = relocate(Type, Held, Target, Address);
    M.Relocations.push_back({Address, Target, Type, Of, Value.has_value()});
    if (!Value || *Value == Held)
      return llvm::Error::success();
    ++M.ChangedPlaces;
    // The memory behind the file's bytes is zero until now.
    const size_t End = static_cast<size_t>(At) + kWordBytes;
    if (End > S.Data.size()) {
      if (llvm::Error E =
              Left.take(End - S.Data.size(), "segment " + llvm::Twine(Place)))
        return E;
      S.Data.resize(End);
    }
    llvm::support::endian::write32le(S.Data.data() + At, *Value);
    return llvm::Error::success();
  }

  Module &M;
  std::vector<Segment> &Segments;
  Allowance &Left;
  /// The segment the entries are from.
  size_t Source = 0;
  // What an entry leaves to the next: the place, what was stored there, and
  // by which relocations.
  size_t Place = 0;
  uint32_t Offset = 0;
  uint8_t Symbol = kNoSegment;
  uint32_t Addend = 0;
  uint8_t First = llvm::ELF::R_ARM_NONE;
  uint8_t Second = llvm::ELF::R_ARM_NONE;
};

/// Follows the records of a module whose relocations are applied.
class RecordReader {
public:
  RecordReader(Module &M, Allowance &Left) : M(M), Left(Left) {}

  llvm::Error run() {
    AddressRange Exports, Imports;
    if (llvm::Error E = findInformation(Exports, Imports))
      return E;
    if (llvm::Error E = readLibraries(Exports, kExportLayouts, M.Exports))
      return E;
    if (llvm::Error E = readLibraries(Imports, kImportLayouts, M.Imports))
      return E;
    for (Library &L : M.Imports)
      for (LibrarySymbol &S : L.Symbols)
        if (llvm::Error E = readImport(L, S))
          return E;
    findStart();
    uniteRecords();
    return llvm::Error::success();
  }

private:
  /// The \p Size bytes the module has at \p Address, or nothing.
  std::optional<llvm::ArrayRef<uint8_t>> bytesAt(uint32_t Address,
                                                 uint64_t Size) const {
    for (const Segment &S : M.File.Segments)
      if (S.isLoaded() && Address >= S.Address &&
          fits(Address - S.Address, Size, S.Data.size()))
        return llvm::ArrayRef<uint8_t>(S.Data).slice(Address - S.Address, Size);
    return std::nullopt;
  }

  /// The \p Size bytes at \p Address, which are a record of the module.
  llvm::Expected<llvm::ArrayRef<uint8_t>>
  record(uint32_t Address, uint64_t Size, const llvm::Twine &What) {
    const auto Bytes = bytesAt(Address, Size);
    if (!Bytes)
      return failure(What + " would be at " + hex(Address) +
                     ", which the module does not have");
    if (llvm::Error E = keep(Address, Size))
      return std::move(E);
    return *Bytes;
  }

  llvm::Error keep(uint32_t Address, uint64_t Size) {
    if (!Size)
      return llvm::Error::success();
    M.Records.push_back({Address, Address + static_cast<uint32_t>(Size)});
    return Left.take(sizeof(AddressRange), "its records");
  }

  /// The name at \p Address, up to a zero.
  llvm::Expected<std::string> name(uint32_t Address, const llvm::Twine &What) {
    for (const Segment &S : M.File.Segments) {
      if (!S.isLoaded() || Address < S.Address ||
          Address - S.Address >= S.Data.size())
        continue;
      const llvm::StringRef Rest =
          llvm::toStringRef(S.Data).drop_front(Address - S.Address);
      const size_t Length = Rest.find('\0');
      if (Length == llvm::StringRef::npos)
        break;
      if (llvm::Error E = Left.take(Length, What))
        return std::move(E);
      if (llvm::Error E = keep(Address, uint64_t(Length) + 1))
        return std::move(E);
      return Rest.take_front(Length).str();
    }
    return failure(What + " would be at " + hex(Address) +
                   ", which the module does not have");
  }

  /// The address of \p Stored, a number of a segment and an offset in it.
  std::optional<uint32_t> placeOf(uint32_t Stored) const {
    const uint32_t Index = Stored >> kOffsetBits;
    const uint32_t Offset = bits(Stored, 0, kOffsetBits);
    if (Index >= M.File.Segments.size() || !M.File.Segments[Index].isLoaded() ||
        Offset > M.File.Segments[Index].MemorySize)
      return std::nullopt;
    return M.File.Segments[Index].Address + Offset;
  }

  /// The addresses from \p First to \p Last, two places in one segment. Two
  /// zeros stand for none.
  llvm::Expected<AddressRange> rangeOf(uint32_t First, uint32_t Last,
                                       const llvm::Twine &What) const {
    if (!First && !Last)
      return AddressRange();
    const std::optional<uint32_t> Begin = placeOf(First), End = placeOf(Last);
    if (!Begin || !End || First >> kOffsetBits != Last >> kOffsetBits ||
        *End < *Begin)
      return failure(What + " would be from " + hex(First) + " to " +
                     hex(Last) + ", which the module does not have");
    return AddressRange{*Begin, *End};
  }

  /// Read the module's record of itself, and from it where those of the
  /// libraries are.
  llvm::Error findInformation(AddressRange &Exports, AddressRange &Imports) {
    const Headers &File = M.File;
    if (File.Type != FixedProgram) {
      const std::optional<uint32_t> At = placeOf(File.Entry);
      if (!At)
        return failure("its header has no place of the record on it");
      return readInformation(*At, Exports, Imports);
    }
    // A program at fixed addresses has it in its first segment, at the entry
    // or, where the header has no entry, where the physical address says: an
    // offset in the file or, from the public tools, one in the segment.
    const Segment &S = *llvm::find_if(
        File.Segments, [](const auto &S) { return S.isLoaded(); });
    if (File.Entry)
      return readInformation(S.Address + File.Entry, Exports, Imports);
    llvm::Error E = readInformation(S.Address + S.PhysicalAddress - S.ELFOffset,
                                    Exports, Imports);
    if (!E)
      return E;
    M.Records.clear();
    if (llvm::Error Again =
            readInformation(S.Address + S.PhysicalAddress, Exports, Imports)) {
      llvm::consumeError(std::move(Again));
      return E;
    }
    llvm::consumeError(std::move(E));
    return llvm::Error::success();
  }

  llvm::Error readInformation(uint32_t Address, AddressRange &Exports,
                              AddressRange &Imports) {
    constexpr unsigned Shortest = kInformationLayouts[0].Bytes;
    const auto Head = bytesAt(Address, Shortest);
    if (!Head)
      return failure("the record on it would be at " + hex(Address) +
                     ", which the module does not have");
    const uint8_t Format = (*Head)[kInformationFormatAt];
    const auto *Layout = llvm::find_if(
        kInformationLayouts, [&](const auto &L) { return L.Format == Format; });
    if (Layout == std::end(kInformationLayouts) ||
        (*Head)[kModuleNameAt + kModuleNameBytes] != 0)
      return failure("the record on it, at " + hex(Address) +
                     ", is of no known version");
    llvm::Expected<llvm::ArrayRef<uint8_t>> Record =
        record(Address, Layout->Bytes, "the record on it");
    if (!Record)
      return Record.takeError();

    Information Info;
    Info.Name =
        llvm::toStringRef(Record->slice(kModuleNameAt, kModuleNameBytes))
            .take_until([](char C) { return C == '\0'; })
            .str();
    Info.Attributes = half(*Record, 0);
    Info.MajorVersion = (*Record)[kModuleVersionAt];
    Info.MinorVersion = (*Record)[kModuleVersionAt + 1];
    Info.Format = Format;
    if (Layout->Bytes > kFingerprintAt)
      Info.Fingerprint = word(*Record, kFingerprintAt);
    const auto Range = [&](unsigned At, AddressRange &Into,
                           const llvm::Twine &What) -> llvm::Error {
      llvm::Expected<AddressRange> Read =
          rangeOf(word(*Record, At), word(*Record, At + kWordBytes), What);
      if (!Read)
        return Read.takeError();
      Into = *Read;
      return llvm::Error::success();
    };
    if (llvm::Error E = Range(kExportsAt, Exports, "its exports"))
      return E;
    if (llvm::Error E = Range(kImportsAt, Imports, "its imports"))
      return E;
    if (Layout->UnwindIndex)
      if (llvm::Error E = Range(Layout->UnwindIndex, Info.UnwindIndex,
                                "the index of its unwind records"))
        return E;
    if (Layout->UnwindTable)
      if (llvm::Error E = Range(Layout->UnwindTable, Info.UnwindTable,
                                "its unwind records"))
        return E;
    // A zero can stand for the first address of the module or for none: the
    // record does not tell, and what the module exports can.
    const auto Code = [&](unsigned At, std::optional<uint32_t> &Into) {
      const uint32_t Stored = word(*Record, At);
      if (!Stored || Stored == kNoPlace)
        return true;
      Into = placeOf(Stored);
      return Into && bytesAt(*Into & ~kThumbBit, 1);
    };
    if (Layout->Start && (!Code(Layout->Start, Info.Start) ||
                          !Code(Layout->Start + kWordBytes, Info.Stop)))
      return failure("it would start or stop where it has no code");
    if (Layout->ThreadLocal) {
      const uint32_t At = word(*Record, Layout->ThreadLocal);
      const uint32_t Initial = word(*Record, Layout->ThreadLocal + kWordBytes);
      Info.ThreadLocalSize =
          word(*Record, Layout->ThreadLocal + 2 * kWordBytes);
      const std::optional<uint32_t> Begin = placeOf(At);
      if (Initial > Info.ThreadLocalSize ||
          (Initial && (!Begin || !bytesAt(*Begin, Initial))))
        return failure("its thread-local variables would start as " +
                       hex(Initial) + " bytes at " + hex(At) +
                       ", which the module does not have");
      if (Initial)
        Info.ThreadLocalImage = {*Begin, *Begin + Initial};
    }
    M.Info = std::move(Info);
    return llvm::Error::success();
  }

  /// Read the records of libraries in \p Range, each of a layout of
  /// \p Layouts, into \p Into.
  llvm::Error readLibraries(AddressRange Range,
                            llvm::ArrayRef<LibraryLayout> Layouts,
                            std::vector<Library> &Into) {
    const llvm::StringRef What = &Into == &M.Imports ? "import" : "export";
    for (uint32_t At = Range.Begin; At != Range.End;) {
      const auto Size = bytesAt(At, 1);
      const auto *Layout = llvm::find_if(Layouts, [&](const auto &L) {
        return Size && L.Bytes == Size->front();
      });
      if (Layout == Layouts.end() || Range.End - At < Layout->Bytes)
        return failure("its record at " + hex(At) + " of a library to " + What +
                       " is of no known layout");
      llvm::Expected<llvm::ArrayRef<uint8_t>> Record =
          record(At, Layout->Bytes, "a library to " + What);
      if (!Record)
        return Record.takeError();
      At += Layout->Bytes;
      if (llvm::Error E = Left.take(sizeof(Library), "its libraries"))
        return E;
      Library &L = Into.emplace_back();
      L.Version = half(*Record, kLibraryVersionAt);
      L.Attributes = half(*Record, kLibraryAttributesAt);
      if (Layout->NID)
        L.NID = word(*Record, Layout->NID);
      if (const uint32_t NameAt = word(*Record, Layout->Name)) {
        llvm::Expected<std::string> Name =
            name(NameAt, "the name of a library to " + What);
        if (!Name)
          return Name.takeError();
        L.Name = std::move(*Name);
      }
      if (llvm::Error E = readSymbols(L, *Layout, *Record))
        return E;
    }
    return llvm::Error::success();
  }

  llvm::Error readSymbols(Library &L, const LibraryLayout &Layout,
                          llvm::ArrayRef<uint8_t> Record) {
    constexpr SymbolKind Kinds[] = {SymbolKind::Function, SymbolKind::Variable,
                                    SymbolKind::ThreadLocal};
    uint32_t Before = 0;
    for (unsigned K = 0; K < std::size(Kinds); ++K) {
      const uint32_t Count = half(Record, kLibraryCountsAt + 2 * K);
      // Where the kinds share their tables, this one follows the last.
      if (K < Layout.Pairs)
        Before = 0;
      const unsigned Tables =
          Layout.Tables +
          std::min<unsigned>(K, Layout.Pairs - 1) * 2 * kWordBytes;
      if (Count) {
        constexpr llvm::StringLiteral What = "the symbols of a library";
        const uint32_t Skipped = Before * kWordBytes;
        llvm::Expected<llvm::ArrayRef<uint8_t>> NIDs = record(
            word(Record, Tables) + Skipped, uint64_t(Count) * kWordBytes, What);
        if (!NIDs)
          return NIDs.takeError();
        llvm::Expected<llvm::ArrayRef<uint8_t>> Addresses =
            record(word(Record, Tables + kWordBytes) + Skipped,
                   uint64_t(Count) * kWordBytes, What);
        if (!Addresses)
          return Addresses.takeError();
        if (llvm::Error E =
                Left.take(uint64_t(Count) * sizeof(LibrarySymbol), What))
          return E;
        L.Symbols.reserve(L.Symbols.size() + Count);
        for (uint32_t I = 0; I < Count; ++I)
          L.Symbols.push_back({word(*NIDs, I * kWordBytes),
                               Kinds[K],
                               word(*Addresses, I * kWordBytes),
                               {}});
      }
      Before += Count;
    }
    return llvm::Error::success();
  }

  /// Read where the module uses \p S, a symbol it imports from \p L. The
  /// address in its record leads to a function's stub, and to the list of
  /// uses of a variable.
  llvm::Error readImport(const Library &L, LibrarySymbol &S) {
    if (S.Kind != SymbolKind::Function)
      return readUses(std::exchange(S.Address, 0), S);
    const auto Stub = bytesAt(S.Address, kStubBytes);
    if (S.Address % kWordBytes || !Stub)
      return failure("the stub of function " + hex(S.NID) + " of " + L.Name +
                     " would be at " + hex(S.Address) +
                     ", which the module does not have");
    // The first tools left the word behind the instructions out: what stands
    // there then is the next stub, and no address of the module.
    const uint32_t List = word(*Stub, kStubCodeBytes);
    if (!bytesAt(List, kWordBytes))
      return llvm::Error::success();
    return readUses(List, S);
  }

  /// Read the list of uses at \p Address, zero for none, into \p S.
  llvm::Error readUses(uint32_t Address, LibrarySymbol &S) {
    if (!Address)
      return llvm::Error::success();
    const auto Invalid = [&](const llvm::Twine &What) {
      return failure("the list at " + hex(Address) +
                     " of where it uses an import " + What);
    };
    const auto Head = bytesAt(Address, kWordBytes);
    if (Head && (word(*Head, 0) & ~kUseListSize))
      return Invalid("is of an unknown version");
    const uint32_t Size = Head ? word(*Head, 0) >> kUseListVersionBits : 0;
    llvm::Expected<llvm::ArrayRef<uint8_t>> List =
        record(Address, std::max<uint32_t>(Size, kWordBytes),
               "a list of where it uses an import");
    if (!List)
      return List.takeError();
    for (size_t At = kWordBytes; At < List->size();) {
      const size_t Rest = List->size() - At;
      const uint32_t Entry = Rest < kWordBytes ? 0 : word(*List, At);
      const unsigned Form = bits(Entry, 0, 4);
      const unsigned Bytes = Form == 1   ? kShortUseBytes
                             : Form == 2 ? kLongUseBytes
                                         : 0;
      if (!Bytes || Rest < Bytes)
        return Invalid("has an entry of no known form");
      const unsigned Index = bits(Entry, 4, 4);
      const uint32_t Offset = word(*List, At + kWordBytes);
      if (Index >= M.File.Segments.size() ||
          !M.File.Segments[Index].isLoaded() ||
          !fits(Offset, kWordBytes, M.File.Segments[Index].MemorySize))
        return Invalid("names " + hex(Offset) + " in segment " +
                       llvm::Twine(Index) + ", which the module does not have");
      if (llvm::Error E = Left.take(sizeof(Use), "where it uses its imports"))
        return E;
      S.Uses.push_back(
          {M.File.Segments[Index].Address + Offset,
           Form == 1 ? static_cast<int16_t>(Entry >> 16)
                     : static_cast<int32_t>(word(*List, At + 2 * kWordBytes)),
           static_cast<uint8_t>(bits(Entry, 8, 8))});
      At += Bytes;
    }
    return llvm::Error::success();
  }

  /// Take where the module starts from what it exports, where its record
  /// does not tell.
  void findStart() {
    if (M.Info.Start)
      return;
    for (const Library &L : M.Exports)
      for (const LibrarySymbol &S : L.Symbols)
        if (L.Name.empty() && S.Kind == SymbolKind::Function &&
            S.NID == kModuleStartNID && bytesAt(S.Address & ~kThumbBit, 1)) {
          M.Info.Start = S.Address;
          return;
        }
  }

  /// Sort the ranges of the records and join those that touch.
  void uniteRecords() {
    llvm::sort(M.Records, [](const AddressRange &A, const AddressRange &B) {
      return A.Begin < B.Begin;
    });
    std::vector<AddressRange> United;
    for (const AddressRange &R : M.Records) {
      if (!United.empty() && R.Begin <= United.back().End)
        United.back().End = std::max(United.back().End, R.End);
      else
        United.push_back(R);
    }
    M.Records = std::move(United);
  }

  Module &M;
  Allowance &Left;
};

} // namespace

bool Segment::isLoaded() const { return Type == llvm::ELF::PT_LOAD; }

bool Segment::isExecutable() const { return (Flags & llvm::ELF::PF_X) != 0; }

bool Segment::isWritable() const { return (Flags & llvm::ELF::PF_W) != 0; }

bool Module::isWhereStated() const {
  return llvm::all_of(File.Segments, [](const Segment &S) {
    return !S.isLoaded() || S.Address == S.StatedAddress;
  });
}

bool hasVitaHeader(llvm::ArrayRef<uint8_t> Bytes) {
  if (isSigned(Bytes))
    return true;
  if (!isELF(Bytes))
    return false;
  const uint16_t Machine = half(Bytes, kMachineAt);
  if (Machine != llvm::ELF::EM_ARM && Machine != kSecurityProcessor)
    return false;
  switch (half(Bytes, kTypeAt)) {
  case FixedProgram:
  case RelocatableModule:
  case StubLibrary:
  case DynamicModule:
  case EarlyModule:
    return true;
  default:
    return false;
  }
}

llvm::Expected<Headers> readVitaHeaders(llvm::ArrayRef<uint8_t> Bytes) {
  if (!hasVitaHeader(Bytes))
    return failure("the file does not start as one");
  Headers File;
  uint64_t ELFAt = 0, SegmentsAt = 0;
  const bool Signed = isSigned(Bytes);
  if (Signed) {
    ELFAt = twoWords(Bytes, kSignedELFHeaderAt);
    SegmentsAt = twoWords(Bytes, kSignedSegmentsAt);
    const uint64_t SignatureAt = twoWords(Bytes, kSignatureAt);
    if (!fits(SignatureAt, kSignatureBytes, Bytes.size()))
      return failure("what it is signed as is not in the file");
    const auto Record = Bytes.slice(SignatureAt, kSignatureBytes);
    File.Signed = Signature{twoWords(Record, 0), word(Record, 8),
                            word(Record, 12), twoWords(Record, 16)};
  }
  if (!fits(ELFAt, kELFHeaderBytes, Bytes.size()) ||
      !isELF(Bytes.drop_front(ELFAt)))
    return failure("the signed file holds no little-endian 32-bit ELF file");
  const auto Header = Bytes.slice(ELFAt, kELFHeaderBytes);
  if (word(Header, kVersionAt) != llvm::ELF::EV_CURRENT)
    return failure("its header is of an unknown version");
  File.Type = half(Header, kTypeAt);
  File.Machine = half(Header, kMachineAt);
  File.Entry = word(Header, kEntryAt);
  File.Flags = word(Header, kFlagsAt);
  const uint32_t Count = half(Header, kProgramHeaderCountAt);
  const uint64_t ProgramHeadersAt =
      Signed ? twoWords(Bytes, kSignedProgramHeadersAt)
             : word(Header, kProgramHeadersAt);
  if (Count && half(Header, kProgramHeaderSizeAt) != kProgramHeaderBytes)
    return failure("its program headers do not have " +
                   llvm::Twine(kProgramHeaderBytes) + " bytes");
  if (!fits(ProgramHeadersAt, uint64_t(Count) * kProgramHeaderBytes,
            Bytes.size()) ||
      !fits(SegmentsAt, uint64_t(Signed ? Count : 0) * kSignedSegmentBytes,
            Bytes.size()))
    return failure("the records of its " + llvm::Twine(Count) +
                   " segments are not in the file");
  File.HeaderOffset = ELFAt;
  File.ProgramHeadersOffset = ProgramHeadersAt;

  File.Segments.resize(Count);
  for (uint32_t I = 0; I < Count; ++I) {
    const auto Record =
        Bytes.slice(ProgramHeadersAt + uint64_t(I) * kProgramHeaderBytes,
                    kProgramHeaderBytes);
    Segment &S = File.Segments[I];
    S.Type = word(Record, 0);
    S.ELFOffset = word(Record, 4);
    S.Address = S.StatedAddress = word(Record, 8);
    S.PhysicalAddress = word(Record, 12);
    S.InitialSize = word(Record, 16);
    S.MemorySize = word(Record, 20);
    S.Flags = word(Record, 24);
    S.Alignment = word(Record, 28);
    S.FileOffset = S.ELFOffset;
    S.FileSize = S.InitialSize;
    if (Signed) {
      const auto Stored = Bytes.slice(
          SegmentsAt + uint64_t(I) * kSignedSegmentBytes, kSignedSegmentBytes);
      S.FileOffset = twoWords(Stored, 0);
      S.FileSize = twoWords(Stored, 8);
      const uint64_t Compression = twoWords(Stored, 16);
      const uint64_t Encryption = twoWords(Stored, 24);
      if ((Compression != kStoredPlain && Compression != kStoredCompressed) ||
          (Encryption != kStoredEncrypted && Encryption != kStoredReadable))
        return failure("segment " + llvm::Twine(I) +
                       " is stored in an unknown way");
      S.IsCompressed = Compression == kStoredCompressed;
      S.IsEncrypted = Encryption == kStoredEncrypted;
    }
    if (S.isLoaded() && S.InitialSize > S.MemorySize)
      return failure("segment " + llvm::Twine(I) +
                     " has more bytes than its memory");
    if (!S.InitialSize)
      continue;
    if (!fits(S.FileOffset, S.FileSize, Bytes.size()))
      return failure("segment " + llvm::Twine(I) +
                     " runs past the end of the file");
    if (!S.IsCompressed && !S.IsEncrypted && S.FileSize != S.InitialSize)
      return failure("segment " + llvm::Twine(I) + " does not have its " +
                     hex(S.InitialSize) + " bytes in the file");
  }
  return File;
}

std::optional<std::string> unreadableReason(const Headers &File) {
  if (File.Machine == kSecurityProcessor)
    return "its code is for the console's security processor";
  if (File.Machine != llvm::ELF::EM_ARM)
    return "its code is for machine " + hex(File.Machine);
  if (File.Type == EarlyModule)
    return "it is of the console's first tools, whose records are not known";
  if (File.Type != FixedProgram && File.Type != RelocatableModule)
    return "a file of type " + hex(File.Type) + " is no program and no library";
  for (const Segment &S : File.Segments)
    if (S.IsEncrypted && (S.isLoaded() || S.Type == kRelocationSegment))
      return "it is encrypted, and only the console has the key";
  return std::nullopt;
}

llvm::Expected<std::vector<uint8_t>>
readVitaSegment(llvm::ArrayRef<uint8_t> Bytes, const Headers &File,
                size_t Index) {
  if (Index >= File.Segments.size())
    return failure("it has no segment " + llvm::Twine(Index));
  const Segment &S = File.Segments[Index];
  Allowance Left;
  if (llvm::Error E = Left.take(S.InitialSize, "segment " + llvm::Twine(Index)))
    return std::move(E);
  return expand(Bytes, S, Index);
}

llvm::Expected<Module> readVitaModule(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<Headers> File = readVitaHeaders(Bytes);
  if (!File)
    return File.takeError();
  if (const std::optional<std::string> Reason = unreadableReason(*File))
    return failure(*Reason);
  Module M;
  M.File = std::move(*File);
  std::vector<Segment> &Segments = M.File.Segments;
  if (llvm::Error E = place(M.File))
    return std::move(E);
  Allowance Left;
  const auto Expand = [&](size_t I) -> llvm::Expected<std::vector<uint8_t>> {
    if (llvm::Error E =
            Left.take(Segments[I].InitialSize, "segment " + llvm::Twine(I)))
      return std::move(E);
    return expand(Bytes, Segments[I], I);
  };
  for (size_t I = 0; I < Segments.size(); ++I) {
    if (!Segments[I].isLoaded())
      continue;
    llvm::Expected<std::vector<uint8_t>> Data = Expand(I);
    if (!Data)
      return Data.takeError();
    Segments[I].Data = std::move(*Data);
  }
  Relocator Relocations(M, Left);
  for (size_t I = 0; I < Segments.size(); ++I) {
    if (Segments[I].Type != kRelocationSegment)
      continue;
    llvm::Expected<std::vector<uint8_t>> Entries = Expand(I);
    if (!Entries)
      return Entries.takeError();
    if (llvm::Error E = Relocations.run(*Entries, I))
      return std::move(E);
  }
  if (llvm::Error E = RecordReader(M, Left).run())
    return std::move(E);
  return M;
}

std::optional<uint32_t> relocate(uint8_t Type, uint32_t Held, uint32_t Target,
                                 uint32_t Address) {
  using namespace llvm::ELF;
  const uint32_t Distance = Target - Address;
  const auto Signed = static_cast<int32_t>(Distance);
  switch (Type) {
  case R_ARM_ABS32:
  case R_ARM_TARGET1:
    return Target;
  case R_ARM_REL32:
  case R_ARM_TARGET2:
    return Distance;
  case R_ARM_PREL31:
    return (Held & 0x80000000) | bits(Distance, 0, 31);
  case R_ARM_CALL:
  case R_ARM_JUMP24: {
    if ((Held & 0x0E000000) != 0x0A000000 || !llvm::isInt<26>(Signed))
      return std::nullopt;
    // BLX leads to Thumb code, which can be between two words: a bit of the
    // instruction says so. The others stay in ARM code.
    const bool IsExchange = Held >> 28 == 0xF;
    if (!IsExchange && Distance % 4)
      return std::nullopt;
    const uint32_t Kept = IsExchange
                              ? (Held & 0xFE000000) | bits(Distance, 1, 1) << 24
                              : Held & 0xFF000000;
    return Kept | bits(Distance, 2, 24);
  }
  case R_ARM_MOVW_ABS_NC:
  case R_ARM_MOVT_ABS: {
    const bool IsHigh = Type == R_ARM_MOVT_ABS;
    if ((Held & 0x0FF00000) != (IsHigh ? 0x03400000 : 0x03000000))
      return std::nullopt;
    const uint32_t Half = bits(Target, IsHigh ? 16 : 0, 16);
    return (Held & 0xFFF0F000) | bits(Half, 12, 4) << 16 | bits(Half, 0, 12);
  }
  // A Thumb instruction of two halves has the first in the low half of the
  // word.
  case R_ARM_THM_MOVW_ABS_NC:
  case R_ARM_THM_MOVT_ABS: {
    const bool IsHigh = Type == R_ARM_THM_MOVT_ABS;
    if ((Held & 0x8000FBF0) != (IsHigh ? 0xF2C0 : 0xF240))
      return std::nullopt;
    const uint32_t Half = bits(Target, IsHigh ? 16 : 0, 16);
    return (Held & 0x8F00FBF0) | bits(Half, 12, 4) | bits(Half, 11, 1) << 10 |
           bits(Half, 8, 3) << 28 | bits(Half, 0, 8) << 16;
  }
  case R_ARM_THM_CALL: {
    // BL and B stay in Thumb code, and BLX leads to ARM code.
    const bool IsExchange = (Held & 0xD001F800) == 0xC000F000;
    const bool IsDirect = (Held & 0x9000F800) == 0x9000F000;
    if ((!IsExchange && !IsDirect) || (IsExchange && Distance % 2) ||
        !llvm::isInt<25>(Signed))
      return std::nullopt;
    // The two bits below the sign are stored as whether they equal it.
    const uint32_t Sign = bits(Distance, 24, 1);
    const uint32_t Next = bits(Distance, 23, 1) == Sign;
    const uint32_t Third = bits(Distance, 22, 1) == Sign;
    // ARM code is a whole number of words from where BLX counts: the system
    // clears the bit that says otherwise.
    const uint32_t Low = bits(Distance, 1, 11) & ~uint32_t(IsExchange);
    return (Held & 0xD000F800) | Sign << 10 | bits(Distance, 12, 10) |
           Next << 29 | Third << 27 | Low << 16;
  }
  default:
    return std::nullopt;
  }
}

std::vector<std::pair<uint64_t, uint64_t>>
relocatedFieldsInFile(const Module &M) {
  std::vector<std::pair<uint64_t, uint64_t>> Fields;
  const auto Add = [&](uint32_t Address, uint32_t Size) {
    for (const Segment &S : M.File.Segments) {
      if (!S.isLoaded() || S.IsCompressed || Address < S.Address ||
          Address - S.Address >= S.InitialSize)
        continue;
      const uint32_t At = Address - S.Address;
      Fields.emplace_back(S.FileOffset + At,
                          std::min(Size, S.InitialSize - At));
      return;
    }
  };
  for (const Relocation &R : M.Relocations)
    if (R.IsApplied)
      Add(R.Address, kWordBytes);
  for (const Library &L : M.Imports)
    for (const LibrarySymbol &S : L.Symbols) {
      if (S.Kind == SymbolKind::Function)
        for (uint32_t At = 0; At < kStubCodeBytes; At += kWordBytes)
          Add(S.Address + At, kWordBytes);
      for (const Use &U : S.Uses)
        Add(U.Address, kWordBytes);
    }
  llvm::sort(Fields);
  return Fields;
}

} // namespace neverd::vita
