//===- FunctionDiscovery.cpp - Heuristic function start detection ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/FunctionDiscovery.h"

#include "../AArch64LinuxVectors.h"
#include "FunctionDiscoveryDetail.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/LinkerThunk.h"
#include "neverd/loader/MetadataOrder.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/Limits.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/support/SortedSearch.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#define DEBUG_TYPE "neverd-func-discovery"

namespace neverd {

const Import *BinaryImage::decodeImportThunkAt(va_t Addr) const {
  if (Addr == 0 || Addr == InvalidVA || Imports.empty())
    return nullptr;
  const Segment *Seg = getSegmentFor(Addr);
  if (!Seg || !Seg->isExecutable())
    return nullptr;

  auto ByIAT = [&](va_t Slot) -> const Import * {
    if (Slot == 0)
      return nullptr;
    for (const Import &Imp : Imports)
      if (Imp.IATAddr == Slot)
        return &Imp;
    return nullptr;
  };

  if (isMIPS(Arch)) {
    const auto Slot = mipsImportThunkSlot(*this, Addr);
    return Slot ? ByIAT(*Slot) : nullptr;
  }
  if (Arch == Arch::X86 || Arch == Arch::X64) {
    if (!hasExecutableCodeOwnerRange(Addr, x86::kJmpIndirectLen))
      return nullptr;
    const uint8_t *Bytes = readVA(Addr, x86::kJmpIndirectLen);
    if (!Bytes || Bytes[0] != x86::kJmpIndirectOp)
      return nullptr;
    // An i386 PIC PLT entry jumps through its GOT entry by the base the
    // dynamic section names, DT_PLTGOT, which its caller holds in EBX.
    if (Arch == Arch::X86 && Bytes[1] == x86::kJmpIndirectGOTModRM) {
      if (!DynInfo.PltGotAddr)
        return nullptr;
      int32_t Disp = 0;
      std::memcpy(&Disp, Bytes + x86::kJmpIndirectDispOffset, sizeof(Disp));
      return ByIAT(static_cast<va_t>(static_cast<uint32_t>(
          DynInfo.PltGotAddr + static_cast<int64_t>(Disp))));
    }
    if (Bytes[1] != x86::kJmpIndirectModRM)
      return nullptr;
    va_t Slot = 0;
    if (Arch == Arch::X64) {
      int32_t Disp = 0;
      std::memcpy(&Disp, Bytes + x86::kJmpIndirectDispOffset, sizeof(Disp));
      Slot = Addr + x86::kJmpIndirectLen + static_cast<int64_t>(Disp);
    } else {
      uint32_t Abs = 0;
      std::memcpy(&Abs, Bytes + x86::kJmpIndirectDispOffset, sizeof(Abs));
      Slot = Abs;
    }
    return ByIAT(Slot);
  }
  return nullptr;
}

// ===--------------------------------------------------------------------===//
// Import thunk scanning — shared by COFF (IAT thunks) and ELF (PLT stubs)
// ===--------------------------------------------------------------------===//
//
// The per-architecture machine-code recognition lives in
// FunctionDiscovery{X86,AArch64,ARM}.cpp; this dispatcher only builds the
// import-target map and routes each executable segment by Arch.

void registerLoaderRunFunctions(BinaryImage &Img) {
  std::set<va_t> Functions;
  for (const auto &Sym : Img.Symbols)
    if (Sym.IsFunc)
      Functions.insert(Sym.Addr);
  const DynamicInfo &Dynamic = Img.DynInfo;
  std::vector<va_t> Entries{Dynamic.InitAddr, Dynamic.FiniAddr};
  for (const auto *Array :
       {&Dynamic.PreinitArray, &Dynamic.InitArray, &Dynamic.FiniArray})
    Entries.insert(Entries.end(), Array->begin(), Array->end());
  [[maybe_unused]] size_t Added = 0;
  for (va_t Addr : Entries) {
    // The loaders record only executable code as runtime-called.
    if (!Addr || !Img.isRuntimeFunctionAt(Addr) ||
        !Functions.insert(Addr).second)
      continue;
    Img.Symbols.push_back(Symbol::makeFunc(Addr));
    ++Added;
  }
  LLVM_DEBUG(llvm::dbgs() << "func-discovery: registered " << Added
                          << " loader-run functions\n");
}

ImportThunkCandidates::ImportThunkCandidates(const BinaryImage &Img) {
  Entries.reserve(Img.Symbols.size() + Img.COFFPDataRecords.size());
  Bodies.reserve(Img.KnownCodeRanges.size() + Img.Symbols.size() +
                 Img.COFFPDataRecords.size());
  // One ELF FDE can cover a whole PLT, including several callable veneers.
  // Only a wholly contained range has that loader-owned role. Stated function
  // symbols still own their bodies, even when they overlap such a range.
  const auto IsPLT = [&](va_t Start, va_t End) {
    return Img.isELF() && Start < End &&
           llvm::any_of(
               Img.ImportStubRanges,
               [&](const auto &Range) {
                 return Range.first <= Start && End <= Range.second;
               });
  };
  const auto Add = [&](va_t Start, va_t End) {
    if (Start >= End || End == InvalidVA)
      return;
    Bodies.emplace_back(Start, End);
  };
  for (const auto &[Start, End] : Img.KnownCodeRanges)
    if (!IsPLT(Start, End))
      Add(Start, End);
  for (const Symbol &Sym : Img.Symbols) {
    if (!Sym.IsFunc)
      continue;
    const va_t Start = normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode);
    Entries.push_back(Start);
    if (Sym.Size && Sym.Size < InvalidVA - Start &&
        (Sym.Origin != NameOrigin::Synthesized ||
         !IsPLT(Start, Start + Sym.Size)))
      Add(Start, Start + Sym.Size);
  }
  // Restricted PE loads keep the other unwind ranges in their raw table.
  for (const auto &Record : Img.COFFPDataRecords)
    if (Record.BeginRVA < Record.EndRVA &&
        Record.EndRVA < InvalidVA - Img.Base) {
      Entries.push_back(Img.Base + Record.BeginRVA);
      Add(Img.Base + Record.BeginRVA, Img.Base + Record.EndRVA);
    }
  llvm::sort(Entries);
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());
  llvm::sort(Bodies);
  size_t Count = 0;
  for (const auto &Range : Bodies) {
    if (Count && Range.first <= Bodies[Count - 1].second)
      Bodies[Count - 1].second =
          std::max(Bodies[Count - 1].second, Range.second);
    else
      Bodies[Count++] = Range;
  }
  Bodies.resize(Count);
}

bool ImportThunkCandidates::allows(va_t Start, uint64_t Size) const {
  if (!Size || Size >= InvalidVA - Start)
    return false;
  if (std::binary_search(Entries.begin(), Entries.end(), Start))
    return true;
  const auto Next = std::lower_bound(
      Bodies.begin(), Bodies.end(), Start + Size,
      [](const auto &Range, va_t End) { return Range.first < End; });
  return Next == Bodies.begin() || std::prev(Next)->second <= Start;
}

static bool areDisjoint(llvm::MutableArrayRef<std::pair<va_t, va_t>> Ranges) {
  llvm::sort(Ranges);
  for (size_t I = 1; I < Ranges.size(); ++I)
    if (Ranges[I].first < Ranges[I - 1].second)
      return false;
  return true;
}

static bool hasDisjointSegmentMappings(const BinaryImage &Img) {
  std::vector<std::pair<va_t, va_t>> Ranges;
  for (const Segment &Seg : Img.Segments) {
    if (Seg.Size > InvalidVA - Seg.VA)
      return false;
    Ranges.emplace_back(Seg.VA, Seg.VA + Seg.Size);
  }
  return areDisjoint(Ranges);
}

/// Pair each long-branch or interworking thunk a linker wrote that jumps to
/// an import's stub with that import: a Thumb tail call reaches an ARM PLT
/// entry through `__ThumbV7PILongThunk_puts`, a distant A64 call through
/// `__AArch64ADRPThunk_*`.  Only the forms a linker alone writes count
/// (linkerLongBranchThunkAt); a direct jump to a stub ends many a routine.
static size_t
pairLinkerThunksWithImports(BinaryImage &Img, std::set<va_t> &Existing,
                            const ImportThunkCandidates &Candidates) {
  if ((Img.Arch != Arch::ARM && Img.Arch != Arch::AArch64) ||
      Img.ImportStubIndices.empty())
    return 0;
  // A Thumb thunk may start at any halfword, an ARM or A64 one at a word.
  const size_t Step =
      Img.Arch == Arch::ARM ? arm::kThumbInsnSize : aarch64::kInsnSize;
  const bool DirectA64Bytes =
      Img.Arch == Arch::AArch64 && hasDisjointSegmentMappings(Img);
  size_t Added = 0;
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    // With one mapping for each address, test the first word directly.
    // Overlapping mappings must still use the image's first-owner lookup.
    const bool Filter = DirectA64Bytes && Seg.Data.size() <= Seg.Size;
    for (size_t Offset = 0; Offset + Step <= Seg.Data.size(); Offset += Step) {
      if (Filter && !branch::a64CanStartLongBranch(
                        readLE<uint32_t>(Seg.Data.data() + Offset)))
        continue;
      const va_t VA = Seg.VA + Offset;
      for (const InstructionMode Mode :
           {InstructionMode::Thumb, InstructionMode::ARM}) {
        if (Img.Arch == Arch::AArch64 && Mode == InstructionMode::Thumb)
          continue;
        if (Img.Arch == Arch::ARM && Mode == InstructionMode::ARM &&
            VA % arm::kInsnSize != 0)
          continue;
        const std::optional<LinkerThunk> Thunk = linkerLongBranchThunkAt(
            Img, VA, Img.Arch == Arch::ARM ? Mode : InstructionMode::Default);
        if (!Thunk)
          continue;
        const auto Stub = Img.ImportStubIndices.find(Thunk->Target);
        if (Stub == Img.ImportStubIndices.end())
          continue;
        // Bytes known to run in the other instruction set are no such thunk.
        if (Img.Arch == Arch::ARM)
          if (const std::optional<InstructionMode> Known =
                  Img.instructionModeAt(VA);
              Known && *Known != Mode)
            continue;
        if (!Img.isCodeRange(VA, Thunk->Size) ||
            !Candidates.allows(VA, Thunk->Size))
          continue;
        Img.recordImportStub(VA, Stub->second);
        if (Existing.insert(VA).second) {
          Img.Symbols.push_back(Symbol::makeFunc(VA, Thunk->Size));
          ++Added;
        }
        break;
      }
    }
  }
  return Added;
}

size_t pairVariadicImportJumps(BinaryImage &Img) {
  if (Img.ImportStubIndices.empty())
    return 0;
  const libc::LibCVariant Variant = libc::libcVariantOf(Img);
  std::set<va_t> Entries;
  if (!Img.LoadOnlyFunctionEntries.empty())
    for (const va_t Selected : Img.LoadOnlyFunctionEntries)
      Entries.insert(normalizeCodeAddress(Selected, Img.Arch, Img.Mode));
  else
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.IsFunc && !Sym.IsSection)
        Entries.insert(normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode));
  std::vector<std::pair<va_t, size_t>> Paired;
  for (const va_t Entry : Entries) {
    if (Img.ImportStubIndices.count(Entry))
      continue;
    const std::optional<InstructionMode> Mode = Img.instructionModeAt(Entry);
    const va_t Jump = Entry + branchTargetMarkerBytes(Img, Entry);
    const std::optional<LinkerThunk> Thunk =
        linkerThunkAt(Img, Jump, Mode.value_or(InstructionMode::Default));
    if (!Thunk || !Thunk->DirectJump ||
        !Img.isCodeRange(Entry, Jump - Entry + Thunk->Size))
      continue;
    const auto Stub = Img.ImportStubIndices.find(
        normalizeCodeAddress(Thunk->Target, Img.Arch, Img.Mode));
    if (Stub == Img.ImportStubIndices.end() ||
        Stub->second >= Img.Imports.size())
      continue;
    const Import &Imported = Img.Imports[Stub->second];
    if (!Imported.Name.empty() &&
        libc::declaresVariadic(
            cNameOfStatedName(Imported.Name, Img.Format, Img.Arch), Img.Format,
            Variant))
      Paired.emplace_back(Entry, Stub->second);
  }
  size_t Added = 0;
  for (const auto &[Entry, Index] : Paired)
    Added += Img.recordImportStub(Entry, Index);
  return Added;
}

void scanImportThunks(BinaryImage &Img) {
  std::map<va_t, size_t> TargetImports;
  for (size_t I = 0; I < Img.Imports.size(); ++I)
    if (Img.Imports[I].IATAddr != 0)
      TargetImports.try_emplace(Img.Imports[I].IATAddr, I);
  const bool HasSlots =
      !TargetImports.empty() || !Img.RuntimeCallablePointerSlots.empty();
  // A console's module names the stub of an import and no slot; a linker's
  // thunk can still lead there.
  if (!HasSlots && Img.ImportStubIndices.empty())
    return;

  if (!Img.LoadOnlyFunctionEntries.empty() &&
      Img.Format == BinaryFormat::COFF && Img.Arch == Arch::AArch64) {
    scanSelectedImportThunksAArch64(Img, TargetImports);
    return;
  }

  auto Existing = Img.getSymbolAddresses();
  const ImportThunkCandidates Candidates(Img);
  [[maybe_unused]] size_t Added = 0;

  for (const auto &Seg : Img.Segments) {
    if (!HasSlots || !Seg.isExecutable())
      continue;
    switch (Img.Arch) {
    case Arch::X64:
    case Arch::X86:
      Added +=
          scanImportThunksX86(Img, Seg, TargetImports, Existing, Candidates);
      break;
    case Arch::AArch64:
      Added += scanImportThunksAArch64(Img, Seg, TargetImports, Existing,
                                       Candidates);
      break;
    case Arch::ARM:
      Added +=
          scanImportThunksARM(Img, Seg, TargetImports, Existing, Candidates);
      break;
    case Arch::MIPS32:
    case Arch::MIPS32EL:
    case Arch::MIPS64O32:
    case Arch::MIPS64O32EL:
    case Arch::MIPS64EABIEL:
    case Arch::MIPS64:
    case Arch::MIPS64N32:
    case Arch::MIPS64N32EL:
    case Arch::MIPS64EL:
      Added +=
          scanImportThunksMIPS(Img, Seg, TargetImports, Existing, Candidates);
      break;
    default:
      break;
    }
  }
  Added += pairLinkerThunksWithImports(Img, Existing, Candidates);
  LLVM_DEBUG(llvm::dbgs() << "func-discovery: import thunk scan added " << Added
                          << " functions\n");
}

/// The alignment of an address a prologue can begin at on \p A.  ARM probing
/// accepts both ARM and Thumb, so Thumb's halfword alignment is kept.
static size_t prologueAlignment(Arch A) {
  return A == Arch::AArch64 || isMIPS(A) ? 4
         : A == Arch::ARM                ? arm::kThumbInsnSize
                                         : 1;
}

bool checkPrologueAtOffset(const Segment &Seg, size_t Off, Arch A) {
  if (Off >= Seg.Data.size() || Off > InvalidVA - Seg.VA)
    return false;
  const va_t Address = Seg.VA + Off;
  // Byte-wise padding scans can stop inside an instruction. Check the guest
  // address, not the buffer offset.
  const size_t Alignment = prologueAlignment(A);
  if (Address == InvalidVA || Address % Alignment != 0)
    return false;
  size_t Size = Seg.Data.size() - Off;
  // ARM-state instructions stand on words. At the halfword between two, the
  // end of a literal and the Thumb `push.w` behind it read as an ARM push, so
  // only the halfword there is asked.
  if (A == Arch::ARM && Address % arm::kInsnSize != 0)
    Size = std::min(Size, arm::kThumbInsnSize);
  return isPrologueAt(Seg.Data.data() + Off, Size, A);
}

// Both discovery scans discard every address in collectClaimedRanges().
static bool checkUnclaimedPrologue(const BinaryImage &Img, const Segment &Seg,
                                   size_t Off, Arch A) {
  // Most padding boundaries are not prologues. Reject their bounded byte
  // probes before consulting image-wide ownership metadata.
  if (!checkPrologueAtOffset(Seg, Off, A))
    return false;
  const uint64_t ProbeSize = A == Arch::X64 || A == Arch::X86 ? 1
                             : A == Arch::Unknown             ? 0
                                                              : 4;
  const va_t Addr = Seg.VA + Off;
  // In an executable x86 ELF mapping, every fallback owner (stub, unwind
  // range or sized function) already claims this byte. x86 symbol addresses
  // have no mode tag. Check the section directly instead of scanning every
  // symbol for each prologue lookalike in a kernel's read-only data.
  if (ProbeSize == 1 && Img.isELF() && Seg.isExecutable() &&
      Img.getSegmentFor(Addr) == &Seg)
    return Img.isCodeRange(Addr, 1);
  return Img.hasExecutableCodeOwnerRange(Addr, ProbeSize);
}

/// Whether no two segments, and no two readable sections, of \p Img overlap:
/// an address then lies in at most one of each.
static bool hasDisjointOwners(const BinaryImage &Img) {
  if (!hasDisjointSegmentMappings(Img))
    return false;
  std::vector<std::pair<va_t, va_t>> Sections;
  for (const Section &Sec : Img.Sections) {
    if (!Sec.isReadable())
      continue;
    if (Sec.Size > InvalidVA - Sec.VA)
      return false;
    Sections.emplace_back(Sec.VA, Sec.VA + Sec.Size);
  }
  return areDisjoint(Sections);
}

/// The ranges in which no scan looks for a function: the code of those the
/// image names, and the unwinder's tables where they are loaded with code.
static std::vector<std::pair<va_t, va_t>>
collectClaimedRanges(const BinaryImage &Img) {
  std::vector<std::pair<va_t, va_t>> Known = Img.KnownCodeRanges, Sized;
  Known.insert(Known.end(), Img.ImportStubRanges.begin(),
               Img.ImportStubRanges.end());
  const auto Tables = dwarf_eh::frameTablesAmongCode(Img);
  Known.insert(Known.end(), Tables.begin(), Tables.end());
  for (const Symbol &Sym : Img.Symbols) {
    if (!Sym.IsFunc || Sym.Size == 0 || Sym.Size > InvalidVA - Sym.Addr)
      continue;
    Sized.emplace_back(Sym.Addr, Sym.Addr + Sym.Size);
  }
  // Each part usually comes sorted -- the code ranges once an unwind table
  // is committed, the sized symbols in that table's order -- and merging
  // them is linear, where sorting the two runs together is not.
  if (!std::is_sorted(Known.begin(), Known.end()))
    llvm::sort(Known);
  // A kernel's ordered kallsyms entries can have a few independent
  // symbols at either end. Merge the runs as in function discovery.
  if (Img.AArch64LinuxKernel)
    stableSortMetadata(Sized);
  else if (!std::is_sorted(Sized.begin(), Sized.end()))
    llvm::sort(Sized);
  std::vector<std::pair<va_t, va_t>> Ranges(Known.size() + Sized.size());
  std::merge(Known.begin(), Known.end(), Sized.begin(), Sized.end(),
             Ranges.begin());

  std::vector<std::pair<va_t, va_t>> Merged;
  Merged.reserve(Ranges.size());
  for (const auto &Range : Ranges) {
    if (Merged.empty() || Range.first > Merged.back().second) {
      Merged.push_back(Range);
      continue;
    }
    Merged.back().second = std::max(Merged.back().second, Range.second);
  }
  return Merged;
}

void recordRelocatedLiteralTargets(BinaryImage &Img) {
  if (Img.Arch != Arch::X86 && Img.Arch != Arch::X64)
    return;
  X86StringLiteralRuns Literals(Img);
  std::map<va_t, bool> Classified;
  std::vector<va_t> Objects;
  std::vector<DataInCodePool> Pools;
  Literals.collectPaddedWidePools(Pools);
  for (const auto &Pool : Pools)
    for (va_t Start : Pool.Starts)
      Classified.emplace(Start, true);
  // Text alone is not enough: the shared literal decoder also requires every
  // path through its bytes and padding to end in a trap. Decide every target
  // before publishing any data objects or changing relocation classifications.
  for (va_t Slot : Img.CodePtrRelocSlots) {
    const uint8_t *Bytes = Img.readVA(Slot, Img.getPointerSize());
    if (!Bytes)
      continue;
    const va_t Addr = readPtr(Bytes, Img.is64Bit(), archLittleEndian(Img.Arch));
    const auto [It, Inserted] = Classified.try_emplace(Addr, false);
    if (!Inserted)
      continue;
    const Segment *Seg = Img.getSegmentFor(Addr);
    if (Seg && Seg->isExecutable() &&
        Literals.at(*Seg, static_cast<size_t>(Addr - Seg->VA))) {
      It->second = true;
      Objects.push_back(Addr);
    }
  }
  // With no proved literal, neither publication nor relocation reclassification
  // can change the image. Avoid building their image-wide code indices.
  if (Objects.empty() && Pools.empty())
    return;
  // Existing code metadata, including a function's exclusive end, has priority
  // over this proof. Reuse the shared rules used for debug data objects.
  recordDataInCode(Img, Objects, Pools);
  recordDataPointerTargets(Img, [&](va_t Addr) {
    const auto It = Classified.find(Addr);
    return It != Classified.end() && It->second && Img.DataInCode.count(Addr);
  });
}

static const void *findLoadByte(const uint8_t *Data, int Byte, size_t Size,
                                const LoadProgress &Progress) {
  if (!Progress)
    return std::memchr(Data, Byte, Size);
  for (size_t Done = 0; Done < Size;) {
    Progress.check();
    const size_t Count =
        std::min(limits::support::kLoadByteCheckpointBytes, Size - Done);
    if (const void *Found = std::memchr(Data + Done, Byte, Count))
      return Found;
    Done += Count;
  }
  return nullptr;
}

namespace {
/// A pass needs no symbol-address index until it finds a candidate. Keep the
/// original addresses in one sorted allocation and index only the symbols
/// this pass appends as it walks the image.
class DiscoverySymbols {
public:
  explicit DiscoverySymbols(BinaryImage &Img) : Img(Img) {}

  bool contains(va_t Addr) {
    if (!Original) {
      Original.emplace();
      Original->reserve(Img.Symbols.size());
      for (const Symbol &Sym : Img.Symbols)
        Original->push_back(Sym.Addr);
      if (Img.AArch64LinuxKernel)
        stableSortMetadata(*Original);
      else
        llvm::sort(*Original);
    }
    return Added.contains(Addr) ||
           sorted::contains64(Original->data(), Original->size(), Addr);
  }

  void append(Symbol Sym) {
    Added.insert(Sym.Addr);
    Img.Symbols.push_back(std::move(Sym));
  }

private:
  BinaryImage &Img;
  std::optional<std::vector<va_t>> Original;
  std::set<va_t> Added;
};
} // namespace

// In a flat kernel, small integers and relative table fields can look like
// pointers to prologue instructions inside a function. A heuristic boundary
// must agree with kallsyms; explicit entries and relocated pointers stand
// on their own. The text index does not make every local label a function.
bool matchesKernelTextStart(const BinaryImage &Img, va_t Address) {
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  return !Kernel || Kernel->EmbeddedTextStarts.empty() ||
         Kernel->hasEmbeddedTextStart(Address);
}

void scanAArch64LinuxReplacementCalls(BinaryImage &Img) {
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  if (Img.Arch != Arch::AArch64 || !Kernel ||
      Kernel->ReplacementTransfers.empty())
    return;
  DiscoverySymbols Symbols(Img);
  std::optional<ExecutableCodeOwnerIndex> Owners;
  std::set<va_t> Seen;
  std::vector<std::pair<va_t, va_t>> Extents;
  for (const auto &Sym : Img.Symbols)
    if (Sym.IsFunc && Sym.Size && Sym.Size <= InvalidVA - Sym.Addr)
      Extents.emplace_back(Sym.Addr, Sym.Addr + Sym.Size);
  llvm::sort(Extents);
  const auto Interior = [&Extents](va_t Target) {
    const auto It = llvm::lower_bound(
        Extents, Target,
        [](const auto &E, va_t At) { return E.first < At; });
    if (It != Extents.end() && It->first == Target)
      return false;
    if (It == Extents.begin())
      return false;
    const auto &Prev = *std::prev(It);
    return Target < Prev.second;
  };
  for (const auto &Transfer : Kernel->ReplacementTransfers) {
    if (!Transfer.IsCall || Transfer.Target % 4 ||
        !Seen.insert(Transfer.Target).second ||
        Kernel->isReplacementStorage(Transfer.Target) ||
        Img.DataInCode.contains(Transfer.Target) ||
        !Img.readVA(Transfer.Target, 4))
      continue;
    if (!Owners)
      Owners.emplace(Img);
    if (!Img.hasExecutableCodeOwnerAt(Transfer.Target, &*Owners) ||
        Symbols.contains(Transfer.Target))
      continue;
    // A target strictly inside a published extent is not an entry: the
    // owner reserves it. At a one-word alternative over a stored NOP,
    // only a call to a known entry can share the NOP fallthrough; any
    // other target keeps the owner loose instead of becoming a function.
    if (Interior(Transfer.Target))
      continue;
    Symbols.append(Symbol::makeFunc(Transfer.Target));
  }
}

void scanPaddingBoundaries(BinaryImage &Img, const LoadProgress &Progress) {
  Progress.check();
  // LC_FUNCTION_STARTS lists every function a linked Mach-O image lays out,
  // so a byte between two of its starts belongs to the function before it.
  // Padding there begins no function: an `int3` byte inside an instruction
  // (`call` with a displacement of 0xffffcc9a) or among the jump tables a
  // function keeps in __text reads as padding, and the byte after it as a
  // prologue.
  if (Img.Format == BinaryFormat::MachO && !Img.IsRelocatable &&
      Img.MachOHasFunctionStarts)
    return;

  const auto Known = collectClaimedRanges(Img);
  DiscoverySymbols Symbols(Img);

  const uint8_t PadByte = codePaddingByte(Img.Arch);
  const size_t Alignment = prologueAlignment(Img.Arch);
  // An x86 prologue is a single byte, and text is full of them.
  std::optional<X86StringLiteralRuns> Literals;
  if (Img.Arch == Arch::X86 || Img.Arch == Arch::X64)
    Literals.emplace(Img);

  // Some arm64 assembly aligns a NOP, then starts the actual function one
  // word later. The NOP alone is not a second entry. Only discard this weak
  // padding cue: symbols, direct calls and relocated pointers stand on their
  // own. An alternative can make the same spelling a real instruction.
  const auto AlignmentNop = [&](va_t Addr, const uint8_t *Bytes) {
    const auto *Kernel = Img.AArch64LinuxKernel.get();
    if (!Kernel || Img.Format != BinaryFormat::ELF || Img.IsRelocatable ||
        Img.Arch != Arch::AArch64 || readLE<uint32_t>(Bytes) != aarch64::kNop ||
        !insideInterval(Known, Addr + 4) || !Symbols.contains(Addr + 4) ||
        linux_arm64::hasForeignSite(*Kernel, Addr, Addr + 4) ||
        Img.hasBytePatchIn(Addr, 8) ||
        Img.hasBytePatchIn(Kernel->TableStart, Kernel->TableSize))
      return false;
    // Non-branch alternatives are not in the CFG index.
    const auto Patches = aarch64LinuxPhysicalPatches(Img, Addr, Addr + 4);
    return Patches && llvm::none_of(*Patches, [](const auto &Patch) {
             return Patch.Size != 0;
           });
  };

  [[maybe_unused]] size_t Added = 0;
  for (const auto &Seg : Img.Segments) {
    Progress.check();
    if (!Seg.isExecutable() || Seg.Data.size() < 4)
      continue;
    const uint8_t *D = Seg.Data.data();
    const size_t N = Seg.Data.size();
    auto Consider = [&](size_t I) {
      const va_t Addr = Seg.VA + I;
      if (checkUnclaimedPrologue(Img, Seg, I, Img.Arch) &&
          matchesKernelTextStart(Img, Addr) && !insideInterval(Known, Addr) &&
          !(Literals && Literals->at(Seg, I)) && !Symbols.contains(Addr) &&
          !AlignmentNop(Addr, D + I)) {
        Symbol Guess = Symbol::makeFunc(Addr);
        Guess.IsBoundaryGuess = true;
        Symbols.append(std::move(Guess));
        ++Added;
      }
    };
    // A boundary is a byte that is no padding right after one that is, past
    // the padding the segment may open with.
    size_t First = 0;
    while (First < N && D[First] == PadByte) {
      if (First % limits::support::kLoadByteCheckpointBytes == 0)
        Progress.check();
      ++First;
    }
    if (Alignment == 1) {
      for (size_t From = First; From < N;) {
        Progress.check();
        const void *Pad = findLoadByte(D + From, PadByte, N - From, Progress);
        if (!Pad)
          break;
        size_t I = static_cast<size_t>(static_cast<const uint8_t *>(Pad) - D);
        while (I < N && D[I] == PadByte) {
          if (I % limits::support::kLoadByteCheckpointBytes == 0)
            Progress.check();
          ++I;
        }
        if (I >= N)
          break;
        Consider(I);
        From = I + 1;
      }
      continue;
    }
    // A binary file's or a PE's AArch64 bytes can hold constants, as a kernel
    // Image's one executable section holds its read-only data: a page of
    // them, after a zero word, begins no function.
    const bool MayHoldData =
        Img.Arch == Arch::AArch64 &&
        (Img.Format == BinaryFormat::Raw || Img.Format == BinaryFormat::COFF);
    va_t ClassifiedPage = InvalidVA;
    bool DataPage = false;
    const auto InDataPage = [&](size_t I) {
      const va_t Page =
          (Seg.VA + I) &
          ~static_cast<va_t>(limits::support::kAArch64PageBytes - 1);
      if (Page != ClassifiedPage) {
        ClassifiedPage = Page;
        const size_t From =
            static_cast<size_t>(std::max(Page, Seg.VA) - Seg.VA);
        const size_t To = std::min<size_t>(
            static_cast<size_t>(Page + limits::support::kAArch64PageBytes -
                                Seg.VA),
            N);
        DataPage = isAArch64DataPage(D + From, To - From);
      }
      return DataPage;
    };
    const auto AArch64Boundary = [&](size_t I) {
      return I >= 4 && N - I >= 4 && readLE<uint32_t>(D + I - 4) == 0 &&
             readLE<uint32_t>(D + I) != 0;
    };
    // With kallsyms, matchesKernelTextStart rejects every address outside
    // the sorted text index. Walk the same candidates in segment order.
    const auto *Kernel = Img.AArch64LinuxKernel.get();
    if (MayHoldData && Kernel && !Kernel->EmbeddedTextStarts.empty()) {
      const auto &Starts = Kernel->EmbeddedTextStarts;
      for (auto It = llvm::lower_bound(Starts, Seg.VA);
           It != Starts.end() && *It - Seg.VA < N; ++It) {
        Progress.check();
        const size_t I = static_cast<size_t>(*It - Seg.VA);
        if (I > First && *It % Alignment == 0 && AArch64Boundary(I) &&
            !InDataPage(I))
          Consider(I);
      }
      continue;
    }
    // Only a boundary a prologue can begin at is looked at.
    const size_t Skew = static_cast<size_t>((Seg.VA + First + 1) % Alignment);
    for (size_t I = First + 1 + (Skew ? Alignment - Skew : 0); I < N;
         I += Alignment) {
      Progress.check();
      // AArch64 pads with whole zero words: a constant whose high byte is
      // zero, before a word that reads as a branch, ends no padding.
      const bool Boundary = Img.Arch == Arch::AArch64
                                ? AArch64Boundary(I)
                                : D[I - 1] == PadByte && D[I] != PadByte;
      if (Boundary && !(MayHoldData && InDataPage(I)))
        Consider(I);
    }
  }
  LLVM_DEBUG(llvm::dbgs() << "func-discovery: padding scan added " << Added
                          << " functions\n");
}

void scanX86HotpatchEntries(BinaryImage &Img, const LoadProgress &Progress) {
  Progress.check();
  if (Img.Arch != Arch::X86 || Img.Format != BinaryFormat::COFF ||
      Img.IsRelocatable)
    return;
  const auto Known = collectClaimedRanges(Img);
  DiscoverySymbols Symbols(Img);

  [[maybe_unused]] size_t Added = 0;
  for (const auto &Seg : Img.Segments) {
    Progress.check();
    if (!Seg.isExecutable())
      continue;
    const uint8_t *D = Seg.Data.data();
    const size_t N = Seg.Data.size();
    // Every entry begins with 8B, so only those bytes are examined.
    for (size_t Off = 0; Off < N; ++Off) {
      Progress.check();
      const void *Hit = findLoadByte(D + Off, 0x8B, N - Off, Progress);
      if (!Hit)
        break;
      Off = static_cast<size_t>(static_cast<const uint8_t *>(Hit) - D);
      if (!isX86HotpatchEntryAt(D, N, Off))
        continue;
      const va_t Addr = Seg.VA + Off;
      // A hotpatch entry is the compiler's own mark of a function start, so
      // unlike a guess after padding it is not flagged IsBoundaryGuess: a
      // direct jump to it is a tail call.
      if (insideInterval(Known, Addr) ||
          !Img.hasExecutableCodeOwnerRange(Addr, 3) || Symbols.contains(Addr))
        continue;
      Symbols.append(Symbol::makeFunc(Addr));
      ++Added;
    }
  }
  LLVM_DEBUG(llvm::dbgs() << "func-discovery: x86 hotpatch scan added " << Added
                          << " functions\n");
}

void scanDataFuncPointers(BinaryImage &Img, const LoadProgress &Progress) {
  Progress.check();
  const size_t PtrSize = Img.getPointerSize();
  if (PtrSize == 0)
    return;

  // LC_FUNCTION_STARTS is the linked Mach-O image's format-native function
  // identity table.  Scanning arbitrary read-only sections after it succeeds
  // is weaker evidence and is actively ambiguous: Objective-C and Swift
  // metadata store adjacent 32-bit relative fields which can look like an
  // aligned 64-bit absolute code pointer when read without their schema.  Keep
  // this heuristic for old/packed Mach-O images that lack a usable starts
  // stream, and for formats whose data pointer tables are not described by
  // that load command.
  if (Img.Format == BinaryFormat::MachO && !Img.IsRelocatable &&
      Img.MachOHasFunctionStarts)
    return;

  // Sized function symbols claim their whole body just as unwind-derived code
  // ranges do.  Relocatable objects often have the former but no unwind
  // metadata; without folding those extents into Known, an absolute jump table
  // makes every case label look like a new function when its bytes happen to
  // resemble a prologue.
  // Delay the range index until a slot can designate a function.
  // All symbols this scan appends have zero size and claim no bytes.
  std::optional<decltype(collectClaimedRanges(Img))> Known;
  const auto Claimed = [&](va_t Addr) {
    if (!Known)
      Known = collectClaimedRanges(Img);
    return insideInterval(*Known, Addr);
  };
  DiscoverySymbols Symbols(Img);

  // This scan only appends zero-sized symbols at already-owned addresses
  // and confirms boundary guesses. Neither changes the ownership predicate,
  // so its metadata index remains valid while Symbols grows.
  std::optional<ExecutableCodeOwnerIndex> CodeOwners;
  auto InExecSeg = [&](va_t Addr) -> const Segment * {
    const auto *S = Img.getSegmentFor(Addr);
    // Most read-only data values are not prologue addresses. Reject their
    // bounded byte probes before consulting image-wide ownership metadata.
    if (!S || !S->isExecutable() ||
        !checkPrologueAtOffset(*S, static_cast<size_t>(Addr - S->VA), Img.Arch))
      return nullptr;
    if (Img.isCodeAddress(Addr))
      return S;
    // Exact instruction storage already answers the common case. The index
    // handles targets owned by symbols, stubs or unwind ranges outside it.
    if (!CodeOwners)
      CodeOwners.emplace(Img);
    return Img.hasExecutableCodeOwnerAt(Addr, &*CodeOwners) ? S : nullptr;
  };

  // A value is a code pointer only if it lies in an executable segment; most
  // read-only data does not, and is rejected before any lookup.
  std::vector<const Segment *> ExecutableSegments;
  va_t FirstEvidence = InvalidVA, LastEvidence = 0;
  for (const Segment &Seg : Img.Segments)
    if (Seg.isExecutable() && Seg.Size) {
      ExecutableSegments.push_back(&Seg);
      FirstEvidence = std::min(FirstEvidence, Seg.VA);
      LastEvidence = std::max(
          LastEvidence, Seg.VA + std::min(Seg.Size - 1, InvalidVA - Seg.VA));
    }
  auto InExecutableSegment = [&](va_t Addr) {
    return llvm::any_of(ExecutableSegments, [&](const Segment *Seg) {
      return Seg->contains(Addr);
    });
  };
  // Every slot of one section, or of a segment no section describes, has the
  // same owner end, unless an ARM mapping symbol makes a slot data or
  // segments or sections overlap; otherwise it is looked up once per range.
  const bool OwnerPerRange = Img.Arch != Arch::ARM && hasDisjointOwners(Img);
  // A table of strings an executable section keeps points at data.
  std::optional<X86StringLiteralRuns> Literals;
  if (Img.Arch == Arch::X86 || Img.Arch == Arch::X64)
    Literals.emplace(Img);

  // Only a relocated slot confirms the pointer interpretation of its bytes.
  // An untyped integer or string can coincide with a prologue-looking address
  // inside another instruction. Keep that candidate as a boundary guess so
  // the same decoded ownership proof used for padding can disprove it.
  // An ELF file that may be loaded anywhere has a relocation for each pointer:
  // one of its other words is a small number, as the addresses from zero are.
  // A file without any may have them in a form this loader does not read.
  const bool OnlyRelocated =
      Img.isELF() && relocatesItsAddresses(Img) &&
      !(Img.Relocations.empty() && Img.BaseRelocations.empty());
  // Indices: the scan below appends symbols.
  std::unordered_map<va_t, size_t> Guesses;
  if (!Img.CodePtrRelocSlots.empty())
    for (size_t I = 0; I < Img.Symbols.size(); ++I) {
      const auto &Sym = Img.Symbols[I];
      if (!Sym.IsFunc || !Sym.IsBoundaryGuess)
        continue;
      Guesses.try_emplace(Sym.Addr, I);
      FirstEvidence = std::min(FirstEvidence, Sym.Addr);
      LastEvidence = std::max(LastEvidence, Sym.Addr);
    }

  // Only an authenticated JMP reader supplies case-label evidence.
  // A CALL through the same slot independently requires a function entry.
  auto OnlyJumpedThrough = [&](va_t Slot) {
    return Img.JumpDispatchTableSources.count(Slot) &&
           !Img.CallDispatchRelocSlots.count(Slot);
  };
  auto ConfirmGuess = [&](va_t Target) {
    if (const auto Guess = Guesses.find(Target); Guess != Guesses.end()) {
      Img.Symbols[Guess->second].IsBoundaryGuess = false;
      Guesses.erase(Guess);
    }
  };
  // The scan can append symbols, but the pointer encoding is fixed for
  // the entire image, including the writable slots checked below.
  const auto PointerAt =
      [Wide = Img.is64Bit(), Little = archLittleEndian(Img.Arch),
       Target = Img.Arch, Mode = Img.Mode](const uint8_t *Bytes) {
        return normalizeCodeAddress(readPtr(Bytes, Wide, Little), Target, Mode);
      };

  [[maybe_unused]] size_t Added = 0;
  auto ScanRange = [&](const Segment *Seg, va_t Start, uint64_t RequestedLen) {
    // Mach-O link-edit offsets can equal code addresses in a zero-based
    // image. Dyld consumes these records through their load commands.
    if (!Seg || !Seg->isReadable() || Seg->isWritable() ||
        (Img.Format == BinaryFormat::MachO &&
         Seg->Name == section_names::macho::LinkeditSeg) ||
        Seg->Data.size() < PtrSize || Start < Seg->VA)
      return;
    const uint64_t StartOff64 = Start - Seg->VA;
    if (StartOff64 >= Seg->Data.size())
      return;
    const size_t StartOff = static_cast<size_t>(StartOff64);
    const size_t ScanLen = static_cast<size_t>(
        std::min<uint64_t>(RequestedLen, Seg->Data.size() - StartOff));
    if (ScanLen < PtrSize || ScanLen > InvalidVA - Start)
      return;
    const va_t End = Start + ScanLen;
    // Even overlapping or unreadable section metadata must not let a coarse
    // segment fallback reinterpret debug records as runtime pointer storage.
    for (const Section &Sec : Img.Sections)
      if (Sec.isDebugInfo() && Sec.Size &&
          (Sec.VA <= Start ? Start - Sec.VA < Sec.Size : Sec.VA < End))
        return;
    va_t Cur = Start;
    const uint64_t Misalignment = Cur % PtrSize;
    if (Misalignment != 0)
      Cur += PtrSize - Misalignment;
    // Slots are visited in address order within this range. A relocation
    // need not be pointer-aligned, so advance past every intervening slot.
    auto NextReloc = Img.CodePtrRelocSlots.lower_bound(Cur);
    std::optional<va_t> OwnerEnd;
    Progress.check();
    for (; Cur <= End && End - Cur >= PtrSize; Cur += PtrSize) {
      if (OnlyRelocated) {
        while (NextReloc != Img.CodePtrRelocSlots.end() &&
               (*NextReloc < Cur || *NextReloc % PtrSize != 0))
          ++NextReloc;
        if (NextReloc == Img.CodePtrRelocSlots.end() ||
            *NextReloc > End - PtrSize)
          break;
        Cur = *NextReloc;
      }
      // Pointer scans can visit millions of slots. Poll by covered bytes,
      // preserving every semantic visit without calling the host per pointer.
      if (Cur % limits::support::kLoadByteCheckpointBytes == 0)
        Progress.check();
      if (!OwnerEnd || !OwnerPerRange)
        OwnerEnd = Img.mappedObjectOwnerEnd(Cur);
      if (!OwnerEnd || *OwnerEnd < Cur || PtrSize > *OwnerEnd - Cur)
        break;
      const size_t I = static_cast<size_t>(Cur - Seg->VA);
      const uint64_t Val = PointerAt(Seg->Data.data() + I);
      // Only a value inside executable memory or naming an existing guess
      // can affect this scan. New guesses also start in executable memory.
      if (Val < FirstEvidence || Val > LastEvidence)
        continue;
      while (NextReloc != Img.CodePtrRelocSlots.end() && *NextReloc < Cur)
        ++NextReloc;
      const bool Relocated =
          NextReloc != Img.CodePtrRelocSlots.end() && *NextReloc == Cur;
      if (Relocated && OnlyJumpedThrough(Cur))
        continue;
      if (Relocated)
        ConfirmGuess(Val);
      if (!InExecutableSegment(Val) ||
          (!Relocated && !matchesKernelTextStart(Img, Val)))
        continue;
      if (Claimed(Val) || Symbols.contains(Val))
        continue;
      const auto *ESeg = InExecSeg(Val);
      if (!ESeg)
        continue;
      size_t Off = static_cast<size_t>(Val - ESeg->VA);
      if (!checkUnclaimedPrologue(Img, *ESeg, Off, Img.Arch) ||
          (Literals && Literals->at(*ESeg, Off)))
        continue;
      auto Candidate = Symbol::makeFunc(Val);
      Candidate.IsBoundaryGuess = !Relocated;
      if (Candidate.IsBoundaryGuess && !Img.CodePtrRelocSlots.empty())
        Guesses.emplace(Val, Img.Symbols.size());
      Symbols.append(std::move(Candidate));
      ++Added;
    }
  };

  // An ELF relocation table is input to the loader, not storage the program
  // reads. A RELATIVE record's addend repeats the value its slot receives,
  // and that slot already carries the relocation evidence (CodePtrRelocSlots).
  // Reading the record as an unrelocated word would make a boundary guess of
  // every relocated code label, such as each case label of a PIE jump table.
  const auto IsELFRelocationTable = [&](const Section &Sec) {
    using namespace llvm::ELF;
    return Img.isELF() &&
           (Sec.Type == SHT_REL || Sec.Type == SHT_RELA ||
            Sec.Type == SHT_RELR || Sec.Type == SHT_CREL ||
            Sec.Type == SHT_ANDROID_REL || Sec.Type == SHT_ANDROID_RELA ||
            Sec.Type == SHT_ANDROID_RELR);
  };
  for (const Section &Sec : Img.Sections)
    if (!Sec.isDebugInfo() && Sec.Size != 0 && Sec.isReadable() &&
        !Sec.isWritable() && !Img.isCodeAddress(Sec.VA) &&
        !IsELFRelocationTable(Sec))
      ScanRange(Img.getSegmentFor(Sec.VA), Sec.VA, Sec.Size);
  for (const Segment &Seg : Img.Segments) {
    Progress.check();
    if (section_names::isDebugSectionName(Seg.Name) || Seg.Name == "__DWARF" ||
        Img.segmentHasReadableSectionMetadata(Seg) || !Seg.isReadable() ||
        Seg.isExecutable() || Seg.isWritable())
      continue;
    ScanRange(&Seg, Seg.VA, Seg.Data.size());
  }
  // The words of writable memory are not scanned, since the program stores
  // anything there. A relocated one is a pointer all the same, and confirms a
  // guess as one in read-only memory does: an address kept in a table or a
  // variable, right after padding, is a function's. A small leaf function has
  // no unwind record, and often no direct call, to say so.
  for (const va_t Slot : Img.CodePtrRelocSlots) {
    if (Guesses.empty())
      break;
    const Segment *Seg = Img.getSegmentFor(Slot);
    if (!Seg || !Seg->isReadable() || !Seg->isWritable() ||
        Seg->isExecutable() || OnlyJumpedThrough(Slot))
      continue;
    if (const uint8_t *Bytes = Img.readVA(Slot, PtrSize))
      ConfirmGuess(PointerAt(Bytes));
  }
  LLVM_DEBUG(llvm::dbgs() << "func-discovery: data ptr scan added " << Added
                          << " functions\n");
}

} // namespace neverd
