//===- VitaLoader.cpp - PlayStation Vita modules --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map a module of the PlayStation Vita, keep what its relocations say of the
/// addresses in it, and name what it exports and imports.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Vita/VitaLoader.h"

#include "neverd/loader/ARM/RelocatedCode.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/loader/ELF/ARMEHABI.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/ObjectExterns.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/Vita/VitaNames.h"
#include "neverd/object/SectionNames.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace neverd {
namespace {

using namespace llvm::ELF;
using llvm::support::endian::read32le;
using llvm::support::endian::write32le;

constexpr unsigned kWordBytes = 4;
/// The three ARM instructions of a stub. The system writes a jump over them.
constexpr unsigned kStubBytes = 12;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "PlayStation Vita module: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

/// The variables of other modules, which only the system can place: each has
/// a place behind this module instead.
struct Variables {
  object_externs::ExternLayout Layout;
  /// Where each imported variable is.
  llvm::DenseMap<const vita::LibrarySymbol *, va_t> Places;
};

llvm::Expected<Variables> placeVariables(const vita::Module &M) {
  Variables Out;
  object_externs::ExternRequests Requests;
  // A library may be listed twice, and two may have a variable of one name.
  std::map<std::pair<std::string, uint32_t>, std::string> Named;
  std::set<std::string> Taken;
  std::vector<std::pair<const vita::LibrarySymbol *, std::string>> Wanted;
  for (const vita::Library &L : M.Imports)
    for (const vita::LibrarySymbol &S : L.Symbols) {
      if (S.Kind != vita::SymbolKind::Variable)
        continue;
      const auto [At, New] = Named.try_emplace({L.Name, S.NID});
      if (New) {
        At->second = vita::symbolName(L, S);
        while (!Taken.insert(At->second).second)
          At->second += "@" + L.Name;
      }
      Requests.noteUndefined(At->second, /*Called=*/false, /*Addend=*/0);
      for (const vita::Use &U : S.Uses)
        Requests.noteUndefined(At->second, /*Called=*/false, U.Addend);
      Wanted.emplace_back(&S, At->second);
    }
  va_t End = 0;
  for (const vita::Segment &S : M.File.Segments)
    if (S.isLoaded())
      End = std::max(End, va_t(S.Address) + S.MemorySize);
  llvm::Expected<object_externs::ExternLayout> Layout =
      object_externs::layoutExterns(Requests, /*Cells=*/0, kWordBytes, End);
  if (!Layout)
    return Layout.takeError();
  Out.Layout = std::move(*Layout);
  if (Out.Layout.ExternBase + Out.Layout.ExternSize > va_t(1) << 32)
    return failure("no room behind it for the variables it imports");
  for (const auto &[Symbol, Name] : Wanted)
    if (const auto At = Out.Layout.SymbolSlots.find(Name);
        At != Out.Layout.SymbolSlots.end())
      Out.Places[Symbol] = At->second;
  return Out;
}

/// What the image learns of the module's addresses from its relocations and
/// from the places where the system stores those of imports.
class AddressFacts {
public:
  AddressFacts(const vita::Module &M, BinaryImage &Img)
      : Code(Img), Records(M.Records), Img(Img) {}

  /// The relocation of type \p Type at \p Address has stored \p Target, or
  /// the distance to it. \p Within is the start of what the relocation counts
  /// it from.
  void applied(uint8_t Type, va_t Address, uint32_t Target, va_t Within);

  /// The bytes at \p Address are not those the module runs with.
  void leftOut(uint8_t Type, va_t Address);

  /// Store \p Target where \p U says.
  void bind(const vita::Use &U, uint32_t Target, va_t Within);

  /// Hand them to the image. A module that states its addresses for good has
  /// none that the system moves.
  void record(bool IsMovable);

  /// What they say of the module's code.
  ARMRelocatedCode Code;

private:
  /// Whether \p Address is in a record of the module, which only the system
  /// reads.
  bool isInRecord(va_t Address) const {
    const auto After = llvm::partition_point(
        Records, [&](const vita::AddressRange &R) { return R.End <= Address; });
    return After != Records.end() && After->Begin <= Address;
  }

  llvm::ArrayRef<vita::AddressRange> Records;
  BinaryImage &Img;
  std::vector<AbsolutePointerRelocation> Pointers;
  std::set<unsigned> LeftOut;
  size_t LeftOutCount = 0;
  va_t FirstLeftOut = 0;
};

void AddressFacts::applied(uint8_t Type, va_t Address, uint32_t Target,
                           va_t Within) {
  if (isInRecord(Address))
    return;
  const auto Owner = [&] {
    const va_t Of = Img.layoutAddressOwner(Target);
    return Of != InvalidVA ? Of : Within;
  };
  switch (Type) {
  case R_ARM_ABS32:
  case R_ARM_TARGET1:
    Pointers.push_back({Address, Target, Owner()});
    Code.addWord(Address, Target);
    break;
  case R_ARM_MOVT_ABS:
  case R_ARM_THM_MOVT_ABS:
    // The instruction adds the high half of an address. The low half is a
    // number of its own until then.
    if (Img.isCodeRange(Address, kWordBytes)) {
      recordUpperAddressPart(Img, Address, Target, Owner());
      Code.addAddress(Address, Target);
    }
    break;
  case R_ARM_THM_CALL:
    Code.addBranch(Address, InstructionMode::Thumb);
    break;
  case R_ARM_CALL:
  case R_ARM_JUMP24:
    Code.addBranch(Address, InstructionMode::ARM);
    break;
  default:
    break;
  }
}

void AddressFacts::leftOut(uint8_t Type, va_t Address) {
  if (!LeftOutCount++)
    FirstLeftOut = Address;
  LeftOut.insert(Type);
  if (Img.isCodeAddress(Address))
    Img.UnappliedCodeRelocations.emplace(Address, Type);
}

void AddressFacts::bind(const vita::Use &U, uint32_t Target, va_t Within) {
  if (U.Type == R_ARM_NONE)
    return;
  const uint8_t *Held = Img.readVA(U.Address, kWordBytes);
  const std::optional<uint32_t> Stored =
      Held ? vita::relocate(U.Type, read32le(Held), Target, U.Address)
           : std::nullopt;
  uint8_t Bytes[kWordBytes];
  if (Stored)
    write32le(Bytes, *Stored);
  if (!Stored || !Img.writeVA(U.Address, Bytes, kWordBytes))
    return leftOut(U.Type, U.Address);
  applied(U.Type, U.Address, Target, Within);
}

void AddressFacts::record(bool IsMovable) {
  if (IsMovable)
    for (const AbsolutePointerRelocation &P : Pointers)
      Img.BaseRelocations.push_back({P.SlotVA, 0});
  recordAbsolutePointerRelocations(Img, Pointers);
  if (LeftOutCount)
    Img.addLoadDiagnostic(
        "vita.relocation",
        "relocations left as the file has their words: " +
            std::to_string(LeftOutCount) + ", the first at " +
            hex(FirstLeftOut) + ", of type " +
            llvm::join(
                llvm::map_range(LeftOut,
                                [](unsigned T) { return std::to_string(T); }),
                ", "));
}

/// Have \p Regions, by address and apart from each other, say \p Known of
/// what these cover, whatever they said of it.
void overlay(std::vector<ARMCodeRegion> &Regions,
             std::vector<ARMCodeRegion> Known) {
  llvm::sort(Known, [](const ARMCodeRegion &A, const ARMCodeRegion &B) {
    return A.Start < B.Start;
  });
  std::vector<ARMCodeRegion> Out;
  va_t Covered = 0;
  auto Next = Known.begin();
  const auto Add = [&](ARMCodeRegion R) {
    R.Start = std::max(R.Start, Covered);
    if (R.Start >= R.End)
      return;
    Covered = R.End;
    Out.push_back(R);
  };
  for (const ARMCodeRegion &R : Regions) {
    for (; Next != Known.end() && Next->Start < R.End; ++Next) {
      Add({R.Start, std::min(R.End, Next->Start), R.Kind});
      Add(*Next);
    }
    Add(R);
  }
  for (; Next != Known.end(); ++Next)
    Add(*Next);
  Regions = std::move(Out);
}

/// Add the loaded segments of \p M to \p Img.
void addSegments(vita::Module &M, BinaryImage &Img) {
  Img.Base = InvalidVA;
  for (vita::Segment &S : M.File.Segments) {
    if (!S.isLoaded())
      continue;
    SegmentFlags Flags = SegmentFlags::Readable;
    if (S.isExecutable())
      Flags = Flags | SegmentFlags::Executable;
    if (S.isWritable())
      Flags = Flags | SegmentFlags::Writable;
    Segment &Seg = Img.addSegment(
        (kLoadSegmentPrefix + llvm::Twine(Img.Segments.size())).str(),
        S.Address, S.MemorySize, Flags);
    // No byte of the file is one byte of a compressed segment.
    Seg.FileOff = S.IsCompressed ? InvalidVA : va_t(S.FileOffset);
    Seg.FileSz = std::min(S.InitialSize, S.MemorySize);
    Seg.Data = std::move(S.Data);
    // The rest of it is zero, within what a module may take of memory.
    Seg.Data.resize(S.MemorySize, 0);
    Img.Base = std::min(Img.Base, Seg.VA);
  }
}

/// Whether a string of printable characters starts at \p Address.
bool startsText(const BinaryImage &Img, va_t Address) {
  constexpr unsigned kFewestCharacters = 4;
  const uint8_t *Before = Img.readVA(Address - 1, 1);
  if (!Before || *Before)
    return false;
  for (va_t At = Address;; ++At) {
    const uint8_t *Byte = Img.readVA(At, 1);
    if (!Byte)
      return false;
    if (!*Byte)
      return At - Address >= kFewestCharacters;
    if (!llvm::isPrint(*Byte) && !llvm::isSpace(*Byte))
      return false;
  }
}

/// Whether \p Address, which a module takes, can be one of ARM code: it is a
/// word's, and the instruction there runs under any condition.
bool mayBeARMCode(const BinaryImage &Img, va_t Address) {
  constexpr uint32_t kAnyCondition = 0xE;
  const uint8_t *Word =
      Address % kWordBytes ? nullptr : Img.readVA(Address, kWordBytes);
  return Word && read32le(Word) >> 28 == kAnyCondition;
}

/// Where a module's segment holds constants beside its code. No section says
/// it, but a linker puts all the code of a segment first, and relocations tell
/// a good part of it: they change instructions, and lead to others. Only the
/// import stubs may stand among the constants.
class ConstantParts {
public:
  /// \p Starts are the routines that the unwind index lists.
  ConstantParts(const vita::Module &M, const vita::Segment &S,
                const std::set<va_t> &Starts, const BinaryImage &Img)
      : M(M), S(S), Img(Img) {
    findTables();
    findStubs();
    findLastCode(Starts);
    findFirstConstant();
  }

  /// The parts that hold constants, by address and apart from each other.
  std::vector<vita::AddressRange> list() const;

private:
  void findTables();
  void findStubs();
  void findLastCode(const std::set<va_t> &Starts);
  void findFirstConstant();

  bool isHere(uint32_t Address) const {
    return S.Address <= Address && Address - S.Address < S.MemorySize;
  }

  /// The end of the stub at \p Stub. Behind its instructions most have a word
  /// for the system, which is zero in the file.
  uint32_t stubEnd(uint32_t Stub) const {
    const uint8_t *Room = Img.readVA(Stub + kStubBytes, kWordBytes);
    return Stub + kStubBytes + (Room && !read32le(Room) ? kWordBytes : 0);
  }

  bool isInStub(uint32_t Address) const {
    const auto After = llvm::upper_bound(Stubs, Address);
    return After != Stubs.begin() && Address < stubEnd(*std::prev(After));
  }

  /// Whether \p Address lies behind the last code known.
  bool isBehind(uint32_t Address) const {
    return isHere(Address) && Address > Last && !isInStub(Address);
  }

  /// Whether \p Address would be the first constant known.
  bool isBeforeFirst(uint32_t Address) const {
    return isBehind(Address) && (!First || Address < *First);
  }

  void addCode(uint32_t Address) {
    if (isBehind(Address))
      Last = Address;
  }

  void addConstant(uint32_t Address) {
    if (isBeforeFirst(Address))
      First = Address;
  }

  const vita::Module &M;
  const vita::Segment &S;
  const BinaryImage &Img;
  /// What only the system reads, by address.
  std::vector<vita::AddressRange> Tables;
  std::vector<uint32_t> Stubs;
  /// The last address known to be code, and the first constant behind it.
  uint32_t Last = 0;
  std::optional<uint32_t> First;
};

void ConstantParts::findTables() {
  std::vector<vita::AddressRange> Known = M.Records;
  Known.push_back(M.Info.UnwindIndex);
  Known.push_back(M.Info.UnwindTable);
  Known.push_back(M.Info.ThreadLocalImage);
  for (const vita::AddressRange &R : Known)
    if (!R.empty() && isHere(R.Begin) && isHere(R.End - 1))
      Tables.push_back(R);
  llvm::sort(Tables,
             [](const vita::AddressRange &A, const vita::AddressRange &B) {
               return A.Begin < B.Begin;
             });
}

void ConstantParts::findStubs() {
  for (const vita::Library &L : M.Imports)
    for (const vita::LibrarySymbol &Of : L.Symbols)
      if (Of.Kind == vita::SymbolKind::Function && isHere(Of.Address))
        Stubs.push_back(Of.Address);
  llvm::sort(Stubs);
}

void ConstantParts::findLastCode(const std::set<va_t> &Starts) {
  Last = S.Address;
  for (const vita::Relocation &R : M.Relocations) {
    if (!R.IsApplied)
      continue;
    switch (R.Type) {
    case R_ARM_THM_CALL:
    case R_ARM_CALL:
    case R_ARM_JUMP24:
      // What a branch counts to is its target less what the processor adds.
      addCode(R.Address);
      addCode(R.Target +
              (R.Type == R_ARM_THM_CALL ? kWordBytes : 2 * kWordBytes));
      break;
    case R_ARM_MOVW_ABS_NC:
    case R_ARM_MOVT_ABS:
    case R_ARM_THM_MOVW_ABS_NC:
    case R_ARM_THM_MOVT_ABS:
      addCode(R.Address);
      [[fallthrough]];
    case R_ARM_ABS32:
    case R_ARM_TARGET1:
      // Nothing may lead to a routine but its address.
      if ((R.Target & 1u) && isBehind(R.Target) && !startsText(Img, R.Target) &&
          savesReturnAddress(Img, clearThumbBit(R.Target), /*IsThumb=*/true))
        addCode(R.Target);
      break;
    default:
      break;
    }
  }
  for (const va_t Start : Starts)
    addCode(static_cast<uint32_t>(Start));
  for (const std::optional<uint32_t> &At : {M.Info.Start, M.Info.Stop})
    if (At)
      addCode(*At);
  for (const vita::Library &L : M.Exports)
    for (const vita::LibrarySymbol &Of : L.Symbols)
      if (Of.Kind == vita::SymbolKind::Function)
        addCode(Of.Address);
}

void ConstantParts::findFirstConstant() {
  // Bit 0 is set in the address of Thumb code, and in every other one of data.
  const auto IsConstant = [&](uint32_t Address, bool MayBeLabel) {
    return isBeforeFirst(Address) &&
           (startsText(Img, Address) ||
            (!MayBeLabel && !(Address & 1u) && !mayBeARMCode(Img, Address)));
  };
  std::vector<std::pair<uint32_t, uint32_t>> Words;
  for (const vita::Relocation &R : M.Relocations) {
    if (!R.IsApplied)
      continue;
    if (R.Type == R_ARM_ABS32 || R.Type == R_ARM_TARGET1 ||
        R.Type == R_ARM_REL32)
      Words.emplace_back(R.Address, R.Target);
    else if ((R.Type == R_ARM_MOVT_ABS || R.Type == R_ARM_THM_MOVT_ABS) &&
             IsConstant(R.Target, /*MayBeLabel=*/false))
      addConstant(R.Target);
  }
  // Where a program jumps to labels of its own by a table of their addresses,
  // these are even in Thumb code too: a table that names one place in the code
  // names no constants.
  llvm::sort(Words);
  for (size_t I = 0, End; I < Words.size(); I = End) {
    bool HasLabels = false;
    for (End = I; End < Words.size() &&
                  Words[End].first == Words[I].first + kWordBytes * (End - I);
         ++End)
      HasLabels |= !(Words[End].second & 1u) && isHere(Words[End].second) &&
                   Words[End].second <= Last;
    for (const auto &[Place, Target] : llvm::ArrayRef(Words).slice(I, End - I))
      if (IsConstant(Target, HasLabels))
        addConstant(Target);
  }
  for (const vita::Library &L : M.Exports)
    for (const vita::LibrarySymbol &Of : L.Symbols)
      if (Of.Kind == vita::SymbolKind::Variable)
        addConstant(Of.Address);
  for (const vita::AddressRange &R : Tables)
    addConstant(R.Begin);
}

std::vector<vita::AddressRange> ConstantParts::list() const {
  std::vector<vita::AddressRange> Out;
  uint32_t Done = S.Address;
  const auto Add = [&](uint32_t Begin, uint32_t End) {
    Begin = std::max(Begin, Done);
    if (Begin < End)
      Out.push_back({Begin, End});
    Done = std::max(Done, End);
  };
  const uint32_t End = S.Address + S.MemorySize;
  const uint32_t Tail = First.value_or(End);
  for (const vita::AddressRange &R : Tables)
    Add(R.Begin, std::min(R.End, Tail));
  if (Tail == End)
    return Out;
  uint32_t At = Tail;
  for (const uint32_t Stub : Stubs) {
    if (Stub < Tail)
      continue;
    Add(At, Stub);
    At = stubEnd(Stub);
  }
  Add(At, End);
  return Out;
}

/// Publish what the segments of \p M hold as sections, where the file has
/// none that say it.
void addSections(const vita::Module &M, const std::set<va_t> &Starts,
                 BinaryImage &Img) {
  if (!Img.Sections.empty())
    return;
  for (const vita::Segment &S : M.File.Segments) {
    const Segment *Seg = S.isLoaded() ? Img.getSegmentFor(S.Address) : nullptr;
    if (!Seg)
      continue;
    const auto Add = [&](llvm::StringRef Name, va_t Begin, va_t End,
                         SegmentFlags Flags) {
      if (Begin == End)
        return;
      const uint64_t At = Begin - Seg->VA;
      Section &Part = Img.addSection(Name, Begin, End - Begin, Flags);
      Part.SegmentName = Seg->Name;
      Part.FileOff = Seg->FileOff == InvalidVA ? InvalidVA : Seg->FileOff + At;
      Part.FileSz =
          At < Seg->FileSz ? std::min(Seg->FileSz - At, Part.Size) : 0;
    };
    const va_t End = Seg->VA + Seg->Size;
    if (!Seg->isExecutable()) {
      Add(Seg->isWritable() ? section_names::elf::Data
                            : section_names::elf::Rodata,
          Seg->VA, End, Seg->Flags);
      continue;
    }
    va_t Done = Seg->VA;
    for (const vita::AddressRange &R :
         ConstantParts(M, S, Starts, Img).list()) {
      Add(section_names::elf::Text, Done, R.Begin, Seg->Flags);
      Add(section_names::elf::Rodata, R.Begin, R.End, SegmentFlags::Readable);
      Done = R.End;
    }
    Add(section_names::elf::Text, Done, End, Seg->Flags);
  }
}

/// Say what of the code segments of \p M is code, where no symbol does.
void addRegions(const vita::Module &M, BinaryImage &Img) {
  // With sections and no symbols for its instructions, those that run show
  // what is code, as in any such ELF file.
  const auto StatesNoCode = [&](const Segment &Seg) {
    return Img.ARMCodeRegions.empty() &&
           Img.segmentHasReadableSectionMetadata(Seg);
  };
  std::vector<ARMCodeRegion> Known;
  std::vector<vita::AddressRange> Data = M.Records;
  Data.push_back(M.Info.UnwindIndex);
  Data.push_back(M.Info.UnwindTable);
  Data.push_back(M.Info.ThreadLocalImage);
  for (const vita::AddressRange &R : Data)
    if (const Segment *Seg = Img.getSegmentFor(R.Begin);
        !R.empty() && Seg && Seg->isExecutable() && !StatesNoCode(*Seg))
      Known.push_back({R.Begin, R.End, ARMCodeRegionKind::Data});
  // A stub may be written as words, which the symbols call data then. What
  // the system writes there is code.
  if (!Img.ARMCodeRegions.empty())
    for (const vita::Library &L : M.Imports)
      for (const vita::LibrarySymbol &S : L.Symbols)
        if (S.Kind == vita::SymbolKind::Function)
          Known.push_back({S.Address, va_t(S.Address) + kStubBytes,
                           ARMCodeRegionKind::ARM});
  overlay(Img.ARMCodeRegions, std::move(Known));
}

/// Name what \p M exports, and where it starts.
void addExports(const vita::Module &M, BinaryImage &Img) {
  llvm::DenseMap<va_t, std::string> NameAt;
  for (const Symbol &S : Img.Symbols)
    if (S.IsFunc)
      NameAt.try_emplace(S.Addr, S.Name);
  for (const vita::Library &L : M.Exports)
    for (const vita::LibrarySymbol &S : L.Symbols) {
      // Such a variable has an offset in the storage of each thread.
      if (S.Kind == vita::SymbolKind::ThreadLocal)
        continue;
      const bool IsFunction = S.Kind == vita::SymbolKind::Function;
      const va_t Address = IsFunction ? clearThumbBit(S.Address) : S.Address;
      if (IsFunction)
        recordARMCodePointerMode(Img, S.Address, ARMCodePointerUse::Called);
      // A name the file has itself is better than a number.
      const auto Known = NameAt.find(Address);
      std::string Name = IsFunction && Known != NameAt.end() &&
                                 vita::publishedName(L, S).empty()
                             ? Known->second
                             : vita::symbolName(L, S);
      Img.Exports.push_back({Name, 0, Address});
      if (!IsFunction) {
        Img.addSymbol(Name, Address);
        // The records the system asks for lie among the code.
        if (Img.isCodeAddress(Address))
          Img.DataInCode.insert(Address);
      } else if (Img.isCodeAddress(Address) &&
                 NameAt.try_emplace(Address, Name).second)
        Img.addSymbol(Name, Address, /*Size=*/0, /*IsFunc=*/true);
    }
  for (const std::optional<uint32_t> &At : {M.Info.Start, M.Info.Stop})
    if (At)
      recordARMCodePointerMode(Img, *At, ARMCodePointerUse::Called);
  if (!M.Info.Start)
    return;
  Img.Entry = clearThumbBit(*M.Info.Start);
  Img.recordRuntimeFunction(Img.Entry);
  if (Img.isCodeAddress(Img.Entry) && !NameAt.count(Img.Entry))
    Img.addSymbol("module_start", Img.Entry, /*Size=*/0, /*IsFunc=*/true);
}

/// Have the stubs of \p M be the functions it imports, and store the address
/// of each import where the module has a place for it.
void addImports(const vita::Module &M, const Variables &Vars,
                AddressFacts &Facts, BinaryImage &Img) {
  // The file's own symbols name the stubs too, as functions that return -1.
  // The system replaces them, so that they are none of the module's.
  std::map<va_t, std::string> StubNames;
  for (const vita::Library &L : M.Imports)
    for (const vita::LibrarySymbol &S : L.Symbols)
      if (S.Kind == vita::SymbolKind::Function)
        StubNames.try_emplace(S.Address);
  llvm::erase_if(Img.Symbols, [&](const Symbol &S) {
    const auto At = StubNames.find(S.Addr);
    if (At == StubNames.end())
      return false;
    if (S.IsFunc && At->second.empty())
      At->second = S.Name;
    return true;
  });
  llvm::erase_if(Img.Exports,
                 [&](const Export &E) { return StubNames.count(E.Addr); });
  for (const vita::Library &L : M.Imports)
    for (const vita::LibrarySymbol &S : L.Symbols) {
      if (S.Kind == vita::SymbolKind::ThreadLocal) {
        // Only the system knows where another module has its own.
        for (const vita::Use &U : S.Uses)
          if (U.Type != R_ARM_NONE)
            Facts.leftOut(U.Type, U.Address);
        continue;
      }
      if (S.Kind == vita::SymbolKind::Variable) {
        const va_t Place = Vars.Places.lookup(&S);
        for (const vita::Use &U : S.Uses)
          Facts.bind(U, static_cast<uint32_t>(Place) + U.Addend, Place);
        continue;
      }
      recordARMCodePointerMode(Img, S.Address, ARMCodePointerUse::Called);
      Import Of;
      Of.Module = L.Name;
      const std::string &Own = StubNames[S.Address];
      const auto Published = vita::publishedName(L, S);
      Of.Name =
          Own.empty() || !Published.empty() ? vita::symbolName(L, S) : Own;
      if (Published == "sceClibPrintf")
        Of.NarrowFormatArgument = 0;
      Img.Imports.push_back(std::move(Of));
      Img.recordImportStub(S.Address, Img.Imports.size() - 1);
      for (const vita::Use &U : S.Uses)
        Facts.bind(U, S.Address + U.Addend, S.Address);
    }
}

ExceptionAddressRange rangeOf(const vita::AddressRange &R) {
  return {R.Begin, R.End};
}

} // namespace

llvm::Expected<BinaryImage>
VitaLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
VitaLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  Img.ReadsStaticSymbols = ReadsStaticSymbols;
  llvm::Expected<vita::Module> Read = vita::readVitaModule(Img.Raw);
  if (!Read)
    return Read.takeError();
  vita::Module &M = *Read;
  Progress.check();
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.ConventionFormat = BinaryFormat::ELF;
  Img.IsRelocatable = false;
  Img.LoadsAtLinkAddress = M.File.Type == vita::FixedProgram;
  Img.ARMModeRequiresLocalEvidence = true;
  Img.ARMFloatsInVFPRegisters = true;

  llvm::Expected<Variables> Vars = placeVariables(M);
  if (!Vars)
    return Vars.takeError();
  addSegments(M, Img);
  // A module that no tool has signed or stripped is the linker's ELF file
  // still, with its sections and symbols.
  if (!M.File.Signed && M.isWhereStated())
    if (llvm::Error E = elf_loader::addLinkedSectionsAndSymbols(Img.Raw, Img))
      return std::move(E);
  const ExceptionAddressRange Index = rangeOf(M.Info.UnwindIndex);
  const std::set<va_t> Starts = arm_ehabi::indexedFunctionStarts(Img, Index);
  addSections(M, Starts, Img);
  addRegions(M, Img);
  object_externs::addExternSegment(Vars->Layout, Img);
  Progress.check();

  AddressFacts Facts(M, Img);
  for (const vita::Relocation &R : M.Relocations)
    if (R.IsApplied)
      Facts.applied(R.Type, R.Address, R.Target,
                    R.Segment < M.File.Segments.size()
                        ? va_t(M.File.Segments[R.Segment].Address)
                        : InvalidVA);
    else
      Facts.leftOut(R.Type, R.Address);
  if (!M.UnknownTypes.empty())
    Img.addLoadDiagnostic(
        "vita.relocation_type",
        "relocations of types that the system passes over: " +
            llvm::join(llvm::map_range(M.UnknownTypes,
                                       [](const auto &Kind) {
                                         return std::to_string(Kind.second) +
                                                " of type " +
                                                std::to_string(Kind.first);
                                       }),
                       ", "));
  if (M.ChangedPlaces && M.isWhereStated())
    Img.addLoadDiagnostic("vita.relocation",
                          "words that held something other than what their "
                          "relocations give: " +
                              std::to_string(M.ChangedPlaces));
  addImports(M, *Vars, Facts, Img);
  addExports(M, Img);
  Facts.record(/*IsMovable=*/M.File.Type != vita::FixedProgram);
  Progress.check();

  if (llvm::Error E = applyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);
  recordARMStoredCodePointerModes(Img);
  const std::vector<va_t> Pointed = Facts.Code.recordEntries();
  ARMModeDiscovery ARMModes(Img);
  if (llvm::Error E = ARMModes.discover(Starts, Pointed))
    return std::move(E);
  if (llvm::Error E = verifyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);
  Facts.Code.listRoutines();
  Progress.check();
  dwarf_eh::recordFrameExtents(Img);
  runPostLoadDiscovery(
      Img,
      "vita: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  Img.ExceptionMetadata.Runtime = detectLanguageRuntime(Img);
  dwarf_eh::parseItaniumExceptions(Img);
  arm_ehabi::parseARMEHABIExceptions(Img, Index);
  if (llvm::Error E = ARMModes.followLandingPads())
    return std::move(E);
  return Img;
}

} // namespace neverd
