//===- RPXLoader.cpp - Wii U modules --------------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lay a Cafe OS module out in memory, relocate it and name what it imports.
//===----------------------------------------------------------------------===//

#include "neverd/loader/RPX/RPXLoader.h"

#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/ObjectExterns.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/RPX/RPXModule.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace neverd {
namespace {

using namespace llvm::ELF;
using llvm::support::endian::read16be;
using llvm::support::endian::read32be;
using llvm::support::endian::write16be;
using llvm::support::endian::write32be;

// The entry as IDA names the entry of an image no symbol names.
constexpr llvm::StringLiteral kEntryName = "start";
constexpr llvm::StringLiteral kTrampolinesName = "trampolines";
// What the module only tells its loader lies from here on: the system frees
// it once the module runs.
constexpr va_t kLoaderPart = 0xC0000000;
// A jump to a function anywhere, by four instructions: the function's address
// in a register, by its high and its low half, then a jump through the count
// register. The linker writes some, and the system writes some.
constexpr unsigned kJumpBytes = 16;
constexpr unsigned kInstructionBytes = 4;
// How far a branch and a conditional branch reach, by the bits of the
// distance in bytes.
constexpr unsigned kBranchBits = 26;
constexpr unsigned kConditionalBranchBits = 16;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "Wii U module: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

/// The first of \p Names, and how many more there are.
template <typename Range> std::string firstOf(const Range &Names) {
  std::string Text(*Names.begin());
  if (Names.size() > 1)
    Text += " and " + std::to_string(Names.size() - 1) + " more";
  return Text;
}

/// Whether \p S is in memory as the module runs. What only its loader reads
/// is not, whatever address it states. Thread-local storage the file has no
/// bytes for is in none of the module's memory: its addresses are those of
/// what lies behind it.
bool isInMemory(const rpx::Section &S) {
  if (!S.isAllocated() || !S.Size || S.Address >= kLoaderPart)
    return false;
  switch (S.Type) {
  case SHT_SYMTAB:
  case SHT_STRTAB:
  case SHT_RELA:
  case rpx::Exports:
  case rpx::Imports:
  case rpx::Checksums:
  case rpx::FileInformation:
    return false;
  case SHT_NOBITS:
    return !S.isThreadLocal();
  default:
    return true;
  }
}

va_t endOf(const rpx::Section &S) { return va_t(S.Address) + S.Size; }

/// Whether the ELF convention keeps constants only in a section of the name.
/// The console maps all data for writing, and tools that make modules mark
/// every data section so: the name is what remains of the compiler's word.
bool holdsConstants(llvm::StringRef Name) {
  return Name == ".rodata" || Name.starts_with(".rodata.") ||
         Name == ".sdata2" || Name == ".eh_frame" ||
         Name == ".gcc_except_table";
}

/// Whether a relocation of the type is a branch to its symbol.
bool isBranch(unsigned Type) {
  return Type == R_PPC_REL24 || Type == R_PPC_REL14;
}

/// The distance of \p Target from \p From, or nothing where it is none a
/// branch with \p Bits for it can have.
std::optional<uint32_t> branchDistance(va_t From, va_t Target, unsigned Bits) {
  const uint32_t Distance = static_cast<uint32_t>(Target - From);
  if (Distance % kInstructionBytes ||
      !llvm::isIntN(Bits, static_cast<int32_t>(Distance)))
    return std::nullopt;
  return Distance;
}

/// Where the module's memory has room, beside its sections: around its code,
/// which branches there are to reach.
struct Room {
  /// The code, and the ends of what lies before and behind it.
  va_t CodeBegin = 0, CodeEnd = 0;
  va_t Floor = 0, Ceiling = kLoaderPart;
};

/// The sections of \p M in memory by their address, which may not share one.
llvm::Expected<std::vector<rpx::Section *>> sectionsInMemory(rpx::Module &M,
                                                             Room &Around) {
  std::vector<rpx::Section *> Mapped;
  uint64_t Bytes = 0;
  for (rpx::Section &S : M.Sections)
    if (isInMemory(S)) {
      Mapped.push_back(&S);
      Bytes += S.Size;
    }
  if (Mapped.empty())
    return failure("it has nothing to load");
  if (Bytes > limits::loader::kMaxRPXModuleBytes)
    return failure(
        "its sections take " + hex(Bytes) + " bytes of memory, more than the " +
        hex(limits::loader::kMaxRPXModuleBytes) + " a module may hold");
  llvm::sort(Mapped, [](const rpx::Section *A, const rpx::Section *B) {
    return A->Address < B->Address;
  });
  const auto NextAt = [&](size_t I) {
    return I + 1 < Mapped.size() ? va_t(Mapped[I + 1]->Address) : kLoaderPart;
  };
  std::optional<size_t> First, Last;
  for (size_t I = 0; I < Mapped.size(); ++I) {
    if (endOf(*Mapped[I]) > NextAt(I))
      return failure("section " + Mapped[I]->Name +
                     " runs into what lies behind it");
    if (Mapped[I]->isExecutable()) {
      Last = I;
      if (!First)
        First = I;
    }
  }
  if (!First)
    First = Last = Mapped.size() - 1;
  Around.CodeBegin = Mapped[*First]->Address;
  Around.CodeEnd = endOf(*Mapped[*Last]);
  // Nothing is ever put at zero, which stands for no address.
  Around.Floor = *First ? endOf(*Mapped[*First - 1]) : kJumpBytes;
  Around.Ceiling = NextAt(*Last);
  return Mapped;
}

/// Where a function or a variable of another module stands in for itself.
struct Place {
  va_t Address = 0;
  /// The bytes from there on that are its own.
  uint64_t Bytes = 0;
  bool IsFunction = false;
};

/// The places of what the module refers to and does not hold.
struct Externs {
  object_externs::ExternLayout Layout;
  /// By the index of its symbol.
  llvm::DenseMap<uint32_t, Place> Places;
  /// By the name of a function's place, the library it is of.
  std::map<std::string, std::string> Libraries;
  /// Routines that code branches to and no module defines, by name.
  std::set<std::string> Undefined;
};

/// Lay out a place behind the code for each function and variable the module
/// imports, as the system puts there the jumps by which code reaches them:
/// a branch gets there.
llvm::Expected<Externs> placeExterns(const rpx::Module &M, const Room &Around) {
  Externs Out;
  object_externs::ExternRequests Requests;
  // Two libraries may define the same name, and one a function and a variable
  // of it: a name stands for one place.
  std::map<std::tuple<llvm::StringRef, llvm::StringRef, bool>, std::string>
      Named;
  std::set<std::string> Taken;
  std::map<uint32_t, std::string> NameOf;
  const auto Request = [&](uint32_t Symbol, llvm::StringRef Library,
                           llvm::StringRef Name, bool IsFunction) {
    const auto [At, New] = Named.try_emplace({Library, Name, IsFunction});
    if (New) {
      At->second = Name.str();
      while (!Taken.insert(At->second).second)
        At->second += ("@" + Library).str();
      if (IsFunction)
        Out.Libraries.emplace(At->second, Library.str());
    }
    NameOf.emplace(Symbol, At->second);
    Requests.noteUndefined(At->second, IsFunction, 0);
  };
  for (const rpx::ImportedSymbol &I : M.Imports)
    if (!I.IsThreadLocal)
      Request(I.Symbol, I.Library, I.Name, I.IsFunction);
  for (const rpx::Relocation &R : M.Relocations) {
    if (!isInMemory(M.Sections[R.Section]))
      continue;
    // A routine that code branches to where a module defines it, and none
    // does, is one another module would define.
    const rpx::Symbol &S = M.Symbols[R.Symbol];
    if (S.Section == SHN_UNDEF && isBranch(R.Type) && !S.Name.empty()) {
      Out.Undefined.insert(S.Name);
      Request(R.Symbol, kExternModule, S.Name, /*IsFunction=*/true);
    } else if (const auto At = NameOf.find(R.Symbol); At != NameOf.end()) {
      Requests.noteUndefined(At->second, /*Called=*/false, R.Addend);
    }
  }
  llvm::Expected<object_externs::ExternLayout> Layout =
      object_externs::layoutExterns(Requests, /*Cells=*/0,
                                    /*PointerBytes=*/kInstructionBytes,
                                    Around.CodeEnd);
  if (!Layout)
    return Layout.takeError();
  Out.Layout = std::move(*Layout);
  if (Out.Layout.ExternBase + Out.Layout.ExternSize > Around.Ceiling)
    return failure("no room behind its code for what it imports");
  for (const auto &[Symbol, Name] : NameOf) {
    const auto At = Out.Layout.SymbolSlots.find(Name);
    if (At == Out.Layout.SymbolSlots.end())
      continue;
    const auto Bytes = Out.Layout.SymbolBytes.find(Name);
    const bool IsFunction = Bytes == Out.Layout.SymbolBytes.end();
    Out.Places[Symbol] = {
        At->second, IsFunction ? kInstructionBytes : Bytes->second, IsFunction};
  }
  return Out;
}

/// Jumps to what lies farther from a branch than it reaches. The system puts
/// them behind and before the code of a module and has the branch go there.
class Trampolines {
public:
  /// What lies behind the code already ends at \p Occupied.
  Trampolines(const Room &Around, va_t Occupied) : Around(Around) {
    Behind.Begin = Behind.End = llvm::alignTo(Occupied, kJumpBytes);
    Before.Begin = Before.End = llvm::alignDown(Around.CodeBegin, kJumpBytes);
  }

  /// The jump to \p Target the branch at \p From reaches, or nothing where it
  /// reaches no room for one.
  std::optional<va_t> to(va_t Target, va_t From) {
    for (Region *R : {&Behind, &Before}) {
      const auto Known = R->Jumps.find(Target);
      va_t At = 0;
      if (Known != R->Jumps.end())
        At = Known->second;
      else if (R == &Behind && R->End + kJumpBytes <= Around.Ceiling)
        At = R->End;
      else if (R == &Before && R->Begin >= Around.Floor + kJumpBytes)
        At = R->Begin - kJumpBytes;
      if (!At || !branchDistance(From, At, kBranchBits))
        continue;
      if (Known == R->Jumps.end()) {
        R->Jumps.emplace(Target, At);
        R->Begin = std::min(R->Begin, At);
        R->End = std::max(R->End, At + kJumpBytes);
      }
      return At;
    }
    return std::nullopt;
  }

  /// Add their code to \p Img.
  void add(BinaryImage &Img) const {
    for (const Region *R : {&Before, &Behind}) {
      if (R->Jumps.empty())
        continue;
      std::vector<uint8_t> Code(R->End - R->Begin);
      for (const auto &[Target, At] : R->Jumps) {
        uint8_t *To = Code.data() + (At - R->Begin);
        // lis r11, high; ori r11, r11, low; mtctr r11; bctr
        write32be(To, 0x3D600000u | static_cast<uint32_t>(Target >> 16));
        write32be(To + 4, 0x616B0000u | static_cast<uint32_t>(Target & 0xFFFF));
        write32be(To + 8, 0x7D6903A6u);
        write32be(To + 12, 0x4E800420u);
      }
      auto &Seg = Img.Segments.emplace_back();
      auto &Sec = Img.Sections.emplace_back();
      Seg.Name = Sec.Name = Sec.SegmentName = kTrampolinesName.str();
      Seg.VA = Sec.VA = R->Begin;
      Seg.Size = Sec.Size = Code.size();
      // The bytes of memory this holds; none are the file's.
      Seg.FileOff = Sec.FileOff = InvalidVA;
      Seg.FileSz = Sec.FileSz = Code.size();
      Seg.Flags = Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Sec.Type = SHT_PROGBITS;
      Sec.Alignment = kJumpBytes;
      Seg.Data = std::move(Code);
    }
  }

  /// Call \p Visit for each with its address and its target.
  template <typename Visitor> void forEach(Visitor &&Visit) const {
    for (const Region *R : {&Before, &Behind})
      for (const auto &[Target, At] : R->Jumps)
        Visit(At, Target);
  }

private:
  struct Region {
    va_t Begin = 0, End = 0;
    std::map<va_t, va_t> Jumps;
  };
  const Room Around;
  Region Behind, Before;
};

/// What relocations do to the bytes of a module.
class Relocator {
public:
  Relocator(rpx::Module &M, const llvm::DenseMap<uint32_t, Place> &Places,
            Trampolines &Far)
      : M(M), Places(Places), Far(Far) {}

  void run(BinaryImage &Img);

  /// The words that hold an address of the module or of what it imports.
  std::vector<AbsolutePointerRelocation> Pointers;
  /// An instruction that holds the high half of an address, for a low half
  /// that is a signed number.
  struct HighHalf {
    va_t Instruction, Target;
    /// The section the symbol is in, which Target may lie behind, or
    /// InvalidVA for what another module defines.
    va_t Owner;
    /// Whether Target is the place of a function another module defines.
    bool IsFunctionPlace;
  };
  std::vector<HighHalf> HighHalves;
  /// The sections with a word that is not the one the module runs with.
  std::set<const rpx::Section *> Unsettled;

private:
  /// Apply \p R to its section, or return false and change nothing where the
  /// loader does not know its type or its value does not fit.
  bool apply(const rpx::Relocation &R);
  /// The word \p R makes of the word \p Held for \p Target, or the halfword
  /// it stores.
  std::optional<uint32_t> value(const rpx::Relocation &R, uint32_t Target,
                                uint32_t Held);

  rpx::Module &M;
  const llvm::DenseMap<uint32_t, Place> &Places;
  Trampolines &Far;
  /// How many places held something other than what is stored there.
  size_t Differing = 0;
};

std::optional<uint32_t> Relocator::value(const rpx::Relocation &R,
                                         uint32_t Target, uint32_t Held) {
  // The high half to go with a low half that is a signed number.
  const auto HighAdjusted = [](uint32_t Value) {
    return ((Value + 0x8000) >> 16) & 0xFFFF;
  };
  const auto Branch = [&](std::optional<uint32_t> Distance,
                          unsigned Bits) -> std::optional<uint32_t> {
    if (!Distance)
      return std::nullopt;
    // The two low bits of the word are the instruction's own.
    const uint32_t Mask = llvm::maskTrailingOnes<uint32_t>(Bits) & ~3u;
    return (Held & ~Mask) | (*Distance & Mask);
  };
  const uint32_t Distance = Target - R.Address;
  switch (R.Type) {
  case R_PPC_ADDR32:
    return Target;
  case R_PPC_DTPREL32:
    // An offset into the thread-local storage, as its symbol's value is.
    if (M.Symbols[R.Symbol].Kind != STT_TLS)
      return std::nullopt;
    return Target;
  case R_PPC_ADDR16_LO:
    return Target & 0xFFFF;
  case R_PPC_ADDR16_HI:
    return Target >> 16;
  case R_PPC_ADDR16_HA:
    return HighAdjusted(Target);
  case rpx::PCRelativeLow:
    return Distance & 0xFFFF;
  case rpx::PCRelativeHigh:
    return Distance >> 16;
  case rpx::PCRelativeHighAdjusted:
    return HighAdjusted(Distance);
  case R_PPC_REL14:
    return Branch(branchDistance(R.Address, Target, kConditionalBranchBits),
                  kConditionalBranchBits);
  case R_PPC_REL24: {
    std::optional<uint32_t> To = branchDistance(R.Address, Target, kBranchBits);
    if (!To && Target % kInstructionBytes == 0)
      if (const std::optional<va_t> Jump = Far.to(Target, R.Address))
        To = branchDistance(R.Address, *Jump, kBranchBits);
    return Branch(To, kBranchBits);
  }
  case rpx::EmbeddedSmallData21: {
    // The distance from what the instruction's base register holds, for the
    // program's lifetime: a library has no such data.
    constexpr unsigned kSmallData = 13, kSmallData2 = 2, kNoBase = 0;
    const unsigned Register = (Held >> 16) & 31;
    if (!M.Info.IsProgram || (Register != kSmallData &&
                              Register != kSmallData2 && Register != kNoBase))
      return std::nullopt;
    const uint32_t FromBase =
        Target - (Register == kSmallData    ? M.Info.SmallDataBase
                  : Register == kSmallData2 ? M.Info.SmallData2Base
                                            : 0);
    if (!llvm::isInt<16>(static_cast<int32_t>(FromBase)))
      return std::nullopt;
    return (Held & ~0xFFFFu) | (FromBase & 0xFFFF);
  }
  default:
    return std::nullopt;
  }
}

bool Relocator::apply(const rpx::Relocation &R) {
  rpx::Section &Of = M.Sections[R.Section];
  const size_t At = R.Address - Of.Address;
  const unsigned Bytes = rpx::storedBytes(R.Type);
  if (!Bytes || At > Of.Data.size() || Of.Data.size() - At < Bytes)
    return false;
  const rpx::Symbol &S = M.Symbols[R.Symbol];
  // A weak symbol nothing defines is zero, which code asks before it branches
  // there: the branch alone names the routine's place.
  const bool Undefined = S.Section == SHN_UNDEF;
  const auto Found = Places.find(R.Symbol);
  const Place *There = Found != Places.end() && (!Undefined || isBranch(R.Type))
                           ? &Found->second
                           : nullptr;
  // What lies past a place is another's.
  if (There && R.Addend != 0 &&
      (There->IsFunction || R.Addend < 0 || uint64_t(R.Addend) >= There->Bytes))
    return false;
  // Only the system knows where another module has its thread-local storage.
  if (S.Kind == STT_TLS && S.Section < M.Sections.size() &&
      M.Sections[S.Section].Type == rpx::Imports)
    return false;
  const uint32_t Target =
      (There ? static_cast<uint32_t>(There->Address) : S.Address) +
      static_cast<uint32_t>(R.Addend);
  uint8_t *Field = Of.Data.data() + At;
  const uint32_t Held = Bytes == 4 ? read32be(Field) : read16be(Field);
  const std::optional<uint32_t> Stored = value(R, Target, Held);
  if (!Stored)
    return false;
  // A place is the loader's own; every other word is as the linker left it.
  Differing += !There && *Stored != Held;
  if (Bytes == 4)
    write32be(Field, *Stored);
  else
    write16be(Field, static_cast<uint16_t>(*Stored));

  const bool Within = !There && !Undefined && S.Section < M.Sections.size() &&
                      isInMemory(M.Sections[S.Section]);
  if (R.Type == R_PPC_ADDR32) {
    Pointers.push_back({R.Address, Target,
                        There    ? There->Address
                        : Within ? va_t(M.Sections[S.Section].Address)
                                 : InvalidVA});
  } else if (R.Type == R_PPC_ADDR16_HA && Of.isExecutable() && !Undefined &&
             R.Address % kInstructionBytes == 2 && At >= 2) {
    // The halfword ends an instruction, which adds it as a high half.
    constexpr uint32_t kAddShifted = 15;
    if (read32be(Field - 2) >> 26 == kAddShifted)
      HighHalves.push_back(
          {R.Address - 2, Target,
           Within ? va_t(M.Sections[S.Section].Address) : InvalidVA,
           There && There->IsFunction});
  }
  return true;
}

void Relocator::run(BinaryImage &Img) {
  // They stay out of Img.Relocations: the loader applies them, and a reader of
  // that list may take an addend for an address, which here counts from a
  // symbol. The object inspector lists them.
  std::set<unsigned> Unapplied;
  size_t Count = 0;
  va_t First = 0;
  for (const rpx::Relocation &R : M.Relocations) {
    const rpx::Section &Of = M.Sections[R.Section];
    if (!isInMemory(Of) || apply(R))
      continue;
    if (!Count++)
      First = R.Address;
    Unapplied.insert(R.Type);
    Unsettled.insert(&Of);
    if (!Of.isExecutable())
      continue;
    // An instruction with such a field does not read as it will run, nor
    // does the next one where the field goes on into it.
    Img.UnappliedCodeRelocations.emplace(R.Address, R.Type);
    const va_t Next =
        llvm::alignTo(va_t(R.Address) + 1, llvm::Align(kInstructionBytes));
    if (R.Address + va_t(rpx::storedBytes(R.Type)) > Next)
      Img.UnappliedCodeRelocations.emplace(Next, R.Type);
  }
  if (Count)
    Img.addLoadDiagnostic(
        "rpx.relocation",
        "relocations left as the file has their words: " +
            std::to_string(Count) + ", the first at " + hex(First) +
            ", of type " +
            llvm::join(
                llvm::map_range(Unapplied,
                                [](unsigned T) { return std::to_string(T); }),
                ", "));
  if (Differing)
    Img.addLoadDiagnostic("rpx.relocation",
                          "words that held something other than what their "
                          "relocations give: " +
                              std::to_string(Differing));
}

/// Whether the instructions at \p Address jump to \p Target by a register
/// that they first load with its address, as the linker writes it.
bool isLinkerJump(const BinaryImage &Img, va_t Address, va_t Target) {
  const uint8_t *Code = Img.readVA(Address, kJumpBytes);
  if (!Code)
    return false;
  // lis rN, high; addi rN, rN, low; mtctr rN; bctr
  const uint32_t Load = read32be(Code), Add = read32be(Code + 4);
  const uint32_t Register = (Load >> 21) & 31;
  return Load >> 16 == (0x3C00u | Register << 5) &&
         Add >> 16 == (0x3800u | Register << 5 | Register) &&
         (Load << 16) + static_cast<uint32_t>(llvm::SignExtend32<16>(Add)) ==
             Target &&
         read32be(Code + 8) == (0x7C0903A6u | Register << 21) &&
         read32be(Code + 12) == 0x4E800420u;
}

/// Add the sections \p Mapped to \p Img. Their relocations are applied, but
/// for some in those \p Unsettled.
void addSections(llvm::ArrayRef<rpx::Section *> Mapped,
                 const std::set<const rpx::Section *> &Unsettled,
                 BinaryImage &Img) {
  for (rpx::Section *S : Mapped) {
    auto &Seg = Img.Segments.emplace_back();
    auto &Sec = Img.Sections.emplace_back();
    Seg.Name = Sec.Name = Sec.SegmentName = S->Name;
    Seg.VA = Sec.VA = S->Address;
    Seg.Size = Sec.Size = S->Size;
    // No byte of the file is one byte of a compressed section.
    Seg.FileOff = Sec.FileOff =
        S->isCompressed() ? InvalidVA : va_t(S->FileOffset);
    Seg.FileSz = Sec.FileSz = S->Data.size();
    Sec.Type = S->Type;
    SegmentFlags Flags = SegmentFlags::Readable;
    // Nothing is constant beside a word the loader does not know.
    if (S->isExecutable())
      Flags = Flags | SegmentFlags::Executable;
    else if (Unsettled.count(S) ||
             (S->isWritable() && !holdsConstants(S->Name)))
      Flags = Flags | SegmentFlags::Writable;
    Seg.Flags = Sec.Flags = Flags;
    // As in every linked image, the segment alone holds the bytes. The rest
    // of them is zero, within what a module may take of memory.
    Seg.Data = std::move(S->Data);
    Seg.Data.resize(S->Size, 0);
  }
}

/// Name what the symbols and the exports of \p M name, and its entry.
llvm::Error addNames(const rpx::Module &M, BinaryImage &Img) {
  std::set<va_t> Functions;
  for (const rpx::Symbol &S : M.Symbols) {
    if (S.Name.empty() || S.Section >= M.Sections.size() ||
        S.Kind == STT_FILE || S.Kind == STT_SECTION || S.Kind == STT_TLS ||
        !isInMemory(M.Sections[S.Section]))
      continue;
    const bool IsFunction = S.Kind == STT_FUNC;
    Img.addSymbol(S.Name, S.Address, S.Size, IsFunction);
    if (IsFunction)
      Functions.insert(S.Address);
  }
  for (const rpx::ExportedSymbol &E : M.Exports) {
    if (E.IsThreadLocal)
      continue;
    Img.Exports.push_back({E.Name, 0, E.Address});
    if (E.IsFunction && Img.isCodeAddress(E.Address) &&
        Functions.insert(E.Address).second)
      Img.addSymbol(E.Name, E.Address, 0, /*IsFunc=*/true);
  }
  // A library's entry is the routine the system calls as it loads and frees
  // it; one of a library without such a routine is zero.
  if (Img.isCodeAddress(Img.Entry)) {
    if (!Functions.count(Img.Entry))
      Img.addSymbol(kEntryName, Img.Entry, 0, /*IsFunc=*/true);
  } else if (M.Info.IsProgram || Img.Entry) {
    return failure("the entry " + hex(Img.Entry) + " is no code of the module");
  }
  return llvm::Error::success();
}

} // namespace

llvm::Expected<BinaryImage> RPXLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
RPXLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  llvm::Expected<rpx::Module> Read = rpx::readRPX(Img.Raw);
  if (!Read)
    return Read.takeError();
  rpx::Module &M = *Read;
  Progress.check();
  Img.Arch = Arch::PPC32;
  Img.Bits = Bitness::Bits32;
  Img.Entry = M.Entry;
  Img.ConventionFormat = BinaryFormat::ELF;
  Img.IsRelocatable = false;
  Img.LoadsAtLinkAddress = true;
  std::vector<llvm::StringRef> Damaged;
  for (const rpx::Section &S : M.Sections)
    if (!S.Intact)
      Damaged.push_back(S.Name);
  if (!Damaged.empty())
    Img.addLoadDiagnostic("rpx.checksum",
                          "sections whose bytes are not those the file has a "
                          "checksum of: " +
                              firstOf(Damaged));
  for (const std::string &Remark : M.Remarks)
    Img.addLoadDiagnostic("rpx.symbol", Remark);

  Room Around;
  llvm::Expected<std::vector<rpx::Section *>> Mapped =
      sectionsInMemory(M, Around);
  if (!Mapped)
    return Mapped.takeError();
  llvm::Expected<Externs> Out = placeExterns(M, Around);
  if (!Out)
    return Out.takeError();
  if (!Out->Undefined.empty())
    Img.addLoadDiagnostic("rpx.undefined",
                          "routines that code branches to and no library "
                          "defines: " +
                              firstOf(Out->Undefined));
  Trampolines Far(Around, std::max(Around.CodeEnd, Out->Layout.ExternBase +
                                                       Out->Layout.ExternSize));
  Relocator Relocations(M, Out->Places, Far);
  Relocations.run(Img);
  Progress.check();

  addSections(*Mapped, Relocations.Unsettled, Img);
  object_externs::addExternSegment(Out->Layout, Img);
  Far.add(Img);
  Img.Base = InvalidVA;
  for (const Segment &S : Img.Segments)
    Img.Base = std::min(Img.Base, S.VA);
  std::map<va_t, size_t> ImportAt;
  for (size_t I = 0; I < Img.Imports.size(); ++I) {
    Import &Imported = Img.Imports[I];
    ImportAt.emplace(Imported.IATAddr, I);
    if (const auto Of = Out->Libraries.find(Imported.Name);
        Of != Out->Libraries.end())
      Imported.Module = Of->second;
  }
  recordAbsolutePointerRelocations(Img, Relocations.Pointers);

  // A jump to an import, the linker's or the system's, is that import.
  const auto IsImport = [&](va_t Jump, va_t Target) {
    if (const auto Of = ImportAt.find(Target); Of != ImportAt.end())
      Img.recordImportStub(Jump, Of->second);
  };
  for (const auto &[At, Target, Owner, IsFunctionPlace] :
       Relocations.HighHalves) {
    Img.InstructionPageAddressFragments[At] = {
        Target, Owner != InvalidVA ? Owner : Img.layoutAddressOwner(Target)};
    if (IsFunctionPlace && isLinkerJump(Img, At, Target))
      IsImport(At, Target);
  }
  Far.forEach(IsImport);
  if (llvm::Error E = addNames(M, Img))
    return std::move(E);

  dwarf_eh::recordFrameExtents(Img);
  runPostLoadDiscovery(
      Img,
      "rpx: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  Img.ExceptionMetadata.Runtime = detectLanguageRuntime(Img);
  dwarf_eh::parseItaniumExceptions(Img);
  return Img;
}

} // namespace neverd
