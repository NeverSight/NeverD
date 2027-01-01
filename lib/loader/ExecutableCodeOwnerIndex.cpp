//===- ExecutableCodeOwnerIndex.cpp - Scoped code ownership --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/MetadataOrder.h"
#include "neverd/support/SortedSearch.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <set>

namespace neverd {
namespace {

template <typename Iterator> void sortIfNeeded(Iterator Begin, Iterator End) {
  const auto Break = std::is_sorted_until(Begin, End);
  if (Break == End)
    return;

  // One ordered directory often supplies more entries than all other
  // sources together. Such a run must include the middle. Look outwards
  // from there instead of walking all the runs of an unordered table.
  const auto Middle = Begin + (End - Begin) / 2;
  auto First = Begin;
  auto Last = Break;
  if (Break <= Middle) {
    First = Middle;
    while (First != Break && !(*First < *std::prev(First)))
      --First;
    Last = std::is_sorted_until(Middle, End);
    if (Last - First <= Middle - Begin) {
      std::sort(Begin, End);
      return;
    }
  }
  if (First != Begin) {
    std::sort(Begin, First);
    std::inplace_merge(Begin, First, Last);
  }
  if (Last != End) {
    std::sort(Last, End);
    std::inplace_merge(Begin, Last, End);
  }
}

void sortUnique(std::vector<va_t> &Addresses) {
  sortIfNeeded(Addresses.begin(), Addresses.end());
  Addresses.erase(std::unique(Addresses.begin(), Addresses.end()),
                  Addresses.end());
}

// Loaders often give sorted unwind ranges and sorted symbol ranges. Restore
// their separate order only as needed before merging the two sources.
void sortMetadataRanges(std::vector<std::pair<va_t, va_t>> &Ranges,
                        size_t KnownCount) {
  const auto Middle = Ranges.begin() + KnownCount;
  sortIfNeeded(Ranges.begin(), Middle);
  sortIfNeeded(Middle, Ranges.end());
  if (Middle != Ranges.begin() && Middle != Ranges.end() &&
      *Middle < *std::prev(Middle))
    std::inplace_merge(Ranges.begin(), Middle, Ranges.end());
}

using OwnerRanges = llvm::ArrayRef<std::pair<va_t, va_t>>;

// For a query [Start, Last] only owners starting at or before Start
// qualify. Their furthest end proves that *one* of them contains Last.
// Merging adjacent or overlapping intervals would instead accept a range
// that straddles two owners.
template <typename Iterator> void indexEnds(Iterator Begin, Iterator End) {
  va_t Furthest = 0;
  for (; Begin != End; ++Begin) {
    Furthest = std::max(Furthest, Begin->second);
    Begin->second = Furthest;
  }
}

bool contains(OwnerRanges Ranges, va_t Start, va_t Last) {
  const auto It = std::upper_bound(
      Ranges.begin(), Ranges.end(), Start,
      [](va_t Address, const auto &Range) { return Address < Range.first; });
  return It != Ranges.begin() && Last < std::prev(It)->second;
}

bool hasFiniteOwnerEnd(va_t Start, va_t End) {
  return Start < End && End != InvalidVA;
}

template <typename Visitor>
size_t visitFunctionMetadataRanges(const BinaryImage &Image, Visitor Visit) {
  // InvalidVA means there is no finite ownership end, even if a sized symbol
  // reaches that address without overflowing.
  size_t KnownCount = 0;
  for (const auto &[Start, End] : Image.KnownCodeRanges) {
    if (!hasFiniteOwnerEnd(Start, End))
      continue;
    Visit(Start, End);
    ++KnownCount;
  }
  for (const Symbol &Sym : Image.Symbols)
    if (Sym.IsFunc && Sym.Size <= InvalidVA - Sym.Addr &&
        hasFiniteOwnerEnd(Sym.Addr, Sym.Addr + Sym.Size))
      Visit(Sym.Addr, Sym.Addr + Sym.Size);
  return KnownCount;
}

template <typename Visitor>
void visitFunctionFragments(const BinaryImage &Image, std::optional<va_t> Owner,
                            Visitor Visit) {
  const auto &Functions = Image.ExceptionMetadata.Functions;
  const auto IsPrimary = [&](const ExceptionFunction &Function) {
    return Function.Kind == RuntimeFunctionKind::Primary &&
           (!Owner || Function.CodeRange.Begin == *Owner);
  };
  std::optional<std::vector<va_t>> PrimaryStarts;
  for (const auto &Fragment : Functions) {
    if (Fragment.Kind == RuntimeFunctionKind::Primary) {
      // A chain can pass through intermediate records. The resolved
      // primary can own ranges that do not directly name it.
      if (IsPrimary(Fragment))
        for (const auto &Range : Fragment.FragmentRanges)
          if (Range.Begin < Range.End)
            Visit(Fragment.CodeRange.Begin, Range);
      continue;
    }
    if (Fragment.CodeRange.Begin >= Fragment.CodeRange.End)
      continue;
    if (Fragment.PrimaryFunctionIndex &&
        *Fragment.PrimaryFunctionIndex < Functions.size()) {
      const auto &Primary = Functions[*Fragment.PrimaryFunctionIndex];
      if (IsPrimary(Primary)) {
        Visit(Primary.CodeRange.Begin, Fragment.CodeRange);
        // A matching range adds no owner. A different range still
        // needs to be checked, even with a valid indexed parent.
        if (Fragment.ChainedPrimaryRange &&
            Primary.CodeRange.Begin == Fragment.ChainedPrimaryRange->Begin)
          continue;
      }
    }
    if (!Fragment.ChainedPrimaryRange)
      continue;
    if (!PrimaryStarts) {
      PrimaryStarts.emplace();
      for (const auto &Function : Functions)
        if (IsPrimary(Function))
          PrimaryStarts->push_back(Function.CodeRange.Begin);
      sortIfNeeded(PrimaryStarts->begin(), PrimaryStarts->end());
    }
    if (std::binary_search(PrimaryStarts->begin(), PrimaryStarts->end(),
                           Fragment.ChainedPrimaryRange->Begin))
      Visit(Fragment.ChainedPrimaryRange->Begin, Fragment.CodeRange);
  }
}

} // namespace

ExecutableCodeOwnerIndex::ExecutableCodeOwnerIndex(const BinaryImage &Image,
                                                   SymbolLookup Lookup)
    : Image(&Image), ImportRanges(Image.ImportStubRanges),
      CodeRanges(Image.KnownCodeRanges) {
  for (const auto &[Addr, Index] : Image.ImportStubIndices)
    if (Index < Image.Imports.size())
      ImportStubs.push_back(Addr);
  // Preserve the legacy Mach-O IAT spelling without promoting PE/ELF data
  // slots or Mach-O non-instruction sections in coarse executable mappings.
  if (Image.isMachO())
    for (const Import &Imp : Image.Imports)
      if (Image.isCodeAddress(Imp.IATAddr))
        ImportStubs.push_back(Imp.IATAddr);
  const auto BoundaryGuesses = Image.boundaryGuessFunctionStarts();
  bool RawRangesMatchOwners = true;
  bool RawStarts = true;
  if (Lookup == SymbolLookup::Indexed)
    SymbolOrder.emplace().reserve(Image.Symbols.size());
  for (size_t I = 0; I < Image.Symbols.size(); ++I) {
    const Symbol &Sym = Image.Symbols[I];
    if (SymbolOrder && !Sym.IsSection)
      SymbolOrder->emplace_back(Sym.Addr, I);
    if (!Sym.IsFunc)
      continue;
    const va_t Start = normalizeCodeAddress(Sym.Addr, Image.Arch, Image.Mode);
    FunctionStarts.push_back(Start);
    RawStarts &= Start == Sym.Addr;
    if (Sym.Size != 0) {
      RawRangesMatchOwners &= Start == Sym.Addr;
      if (Sym.Size <= InvalidVA - Start)
        CodeRanges.emplace_back(Start, Start + Sym.Size);
    }
  }
  // Of the ranges that begin at one address the first one says whether any
  // code is there, as it does in a live lookup.
  va_t Covered = 0;
  const auto &Known = Image.KnownCodeRanges;
  for (auto It = Known.begin(); It != Known.end();) {
    const va_t Start = It->first;
    if (It->second > Start && Covered <= Start)
      KnownRangeStarts.push_back(Start);
    for (; It != Known.end() && It->first == Start; ++It)
      Covered = std::max(Covered, It->second);
  }
  sortUnique(ImportStubs);
  // The kernel's ordered kallsyms run often has independently discovered
  // symbols on both sides. Retain the run for each view of those symbols.
  if (Image.AArch64LinuxKernel) {
    if (SymbolOrder)
      stableSortMetadata(*SymbolOrder);
    stableSortMetadata(FunctionStarts);
  } else {
    if (SymbolOrder)
      sortIfNeeded(SymbolOrder->begin(), SymbolOrder->end());
    sortIfNeeded(FunctionStarts.begin(), FunctionStarts.end());
  }
  FunctionStarts.erase(
      std::unique(FunctionStarts.begin(), FunctionStarts.end()),
      FunctionStarts.end());
  NonGuessedFunctionStarts.reserve(FunctionStarts.size());
  if (RawStarts || BoundaryGuesses.empty()) {
    std::set_difference(FunctionStarts.begin(), FunctionStarts.end(),
                        BoundaryGuesses.begin(), BoundaryGuesses.end(),
                        std::back_inserter(NonGuessedFunctionStarts));
  } else {
    // A guessed and a confirmed raw address can normalize to one entry.
    // Filter before normalization in this case.
    for (const Symbol &Sym : Image.Symbols)
      if (Sym.IsFunc && !BoundaryGuesses.count(Sym.Addr))
        NonGuessedFunctionStarts.push_back(
            normalizeCodeAddress(Sym.Addr, Image.Arch, Image.Mode));
    sortUnique(NonGuessedFunctionStarts);
  }
  sortIfNeeded(ImportRanges.begin(), ImportRanges.end());
  indexEnds(ImportRanges.begin(), ImportRanges.end());
  // Single-byte and multi-byte lookups distinguish unwind records from
  // symbols. Keep that partition even when the kernel has both sources.
  const auto Symbols = CodeRanges.begin() + Known.size();
  if (Image.AArch64LinuxKernel && Known.empty()) {
    stableSortMetadata(CodeRanges);
  } else {
    sortIfNeeded(CodeRanges.begin(), Symbols);
    sortIfNeeded(Symbols, CodeRanges.end());
  }
  // Preserve the smallest finite raw end at each entry before indexing
  // coverage. Reuse both sorted runs unless entry mode bits changed.
  if (RawRangesMatchOwners) {
    FunctionMetadataEnds.reserve(CodeRanges.size());
    std::merge(CodeRanges.begin(), Symbols, Symbols, CodeRanges.end(),
               std::back_inserter(FunctionMetadataEnds));
    std::erase_if(FunctionMetadataEnds, [](const auto &Range) {
      return !hasFiniteOwnerEnd(Range.first, Range.second);
    });
  } else {
    const size_t KnownCount =
        visitFunctionMetadataRanges(Image, [&](va_t Start, va_t End) {
          FunctionMetadataEnds.emplace_back(Start, End);
        });
    sortMetadataRanges(FunctionMetadataEnds, KnownCount);
  }
  FunctionMetadataEnds.erase(std::unique(FunctionMetadataEnds.begin(),
                                         FunctionMetadataEnds.end(),
                                         [](const auto &A, const auto &B) {
                                           return A.first == B.first;
                                         }),
                             FunctionMetadataEnds.end());
  indexEnds(CodeRanges.begin(), Symbols);
  indexEnds(Symbols, CodeRanges.end());

  visitFunctionFragments(Image, std::nullopt, [&](va_t Owner, auto Range) {
    FunctionFragments.emplace_back(Owner, Range.Begin, Range.End);
  });
  std::sort(FunctionFragments.begin(), FunctionFragments.end());
  size_t Count = 0;
  for (const auto &[Owner, Begin, End] : FunctionFragments) {
    if (Count != 0 && Owner == std::get<0>(FunctionFragments[Count - 1]) &&
        Begin <= std::get<2>(FunctionFragments[Count - 1])) {
      auto &PreviousEnd = std::get<2>(FunctionFragments[Count - 1]);
      PreviousEnd = std::max(PreviousEnd, End);
    } else {
      FunctionFragments[Count++] = {Owner, Begin, End};
    }
  }
  FunctionFragments.resize(Count);
}

std::optional<size_t>
ExecutableCodeOwnerIndex::fragmentLookupWork(const BinaryImage &Image) const {
  if (this->Image != &Image)
    return std::nullopt;
  // Each binary-search comparison checks two address fields. Include the
  // image identity, endpoint lookup and final owner/range comparisons.
  size_t Work = 8;
  for (size_t N = FunctionFragments.size(); N != 0; N /= 2)
    Work += 4;
  return Work;
}

bool ExecutableCodeOwnerIndex::ownsFunctionFragment(va_t Entry,
                                                    va_t Target) const {
  const auto Key = std::pair{Entry, Target};
  auto It = std::upper_bound(FunctionFragments.begin(), FunctionFragments.end(),
                             Key, [](auto Address, const auto &Range) {
                               return Address < std::pair{std::get<0>(Range),
                                                          std::get<1>(Range)};
                             });
  return It != FunctionFragments.begin() && std::get<0>(*--It) == Entry &&
         Target < std::get<2>(*It);
}

bool isExplicitlyOwnedFunctionFragment(const BinaryImage &Image,
                                       va_t FunctionEntry, va_t Target,
                                       const ExecutableCodeOwnerIndex *Index) {
  if (Index && Index->Image == &Image)
    return Index->ownsFunctionFragment(FunctionEntry, Target);
  bool Found = false;
  visitFunctionFragments(Image, FunctionEntry, [&](va_t, auto Range) {
    Found |= Range.contains(Target);
  });
  return Found;
}

std::optional<size_t>
explicitFunctionFragmentLookupWork(const BinaryImage &Image,
                                   const ExecutableCodeOwnerIndex *Index) {
  if (Index)
    if (auto Work = Index->fragmentLookupWork(Image))
      return Work;
  const size_t Count = Image.ExceptionMetadata.Functions.size();
  size_t Lookup = 1;
  for (size_t N = Count; N > 1; N = N / 2 + N % 2)
    ++Lookup;
  const size_t PerEntry = Lookup * 2 + 3;
  if (Count > std::numeric_limits<size_t>::max() / PerEntry)
    return std::nullopt;
  return Count * PerEntry;
}

va_t ExecutableCodeOwnerIndex::getFunctionMetadataEnd(va_t Entry) const {
  const auto It = std::lower_bound(
      FunctionMetadataEnds.begin(), FunctionMetadataEnds.end(), Entry,
      [](const auto &Range, va_t Address) { return Range.first < Address; });
  if (It == FunctionMetadataEnds.end() || It->first != Entry)
    return InvalidVA;
  return It->second;
}

va_t BinaryImage::getFunctionMetadataEnd(
    va_t Entry, const ExecutableCodeOwnerIndex *Index) const {
  if (Index && Index->Image == this)
    return Index->getFunctionMetadataEnd(Entry);
  va_t End = InvalidVA;
  visitFunctionMetadataRanges(*this, [&](va_t Start, va_t Candidate) {
    if (Start == Entry)
      End = std::min(End, Candidate);
  });
  return End;
}

const Symbol *indexedSymbolAt(const BinaryImage &Image, va_t Addr,
                              const ExecutableCodeOwnerIndex *Index) {
  if (!Index || Index->Image != &Image || !Index->SymbolOrder)
    return Image.findSymbolAt(Addr);
  const auto &Order = *Index->SymbolOrder;
  const auto It = std::lower_bound(Order.begin(), Order.end(),
                                   std::pair<va_t, size_t>{Addr, 0});
  return It != Order.end() && It->first == Addr ? &Image.Symbols[It->second]
                                                : nullptr;
}

bool ExecutableCodeOwnerIndex::isImportStubAt(va_t Addr) const {
  return sorted::contains64(ImportStubs.data(), ImportStubs.size(), Addr) ||
         contains(ImportRanges, Addr, Addr);
}

bool ExecutableCodeOwnerIndex::hasFunctionSymbolAt(
    va_t Addr, bool IncludeBoundaryGuesses) const {
  const auto &Starts =
      IncludeBoundaryGuesses ? FunctionStarts : NonGuessedFunctionStarts;
  return sorted::contains64(Starts.data(), Starts.size(), Addr);
}

bool ExecutableCodeOwnerIndex::hasKnownOrTypedOwnerAt(va_t Addr) const {
  const OwnerRanges Ranges(CodeRanges);
  const size_t Known = Image->KnownCodeRanges.size();
  return sorted::contains64(FunctionStarts.data(), FunctionStarts.size(),
                            Addr) ||
         contains(Ranges.take_front(Known), Addr, Addr) ||
         contains(Ranges.drop_front(Known), Addr, Addr);
}

bool ExecutableCodeOwnerIndex::startsKnownCodeRange(va_t Addr) const {
  return sorted::contains64(KnownRangeStarts.data(), KnownRangeStarts.size(),
                            Addr);
}

bool BinaryImage::startsKnownCodeRange(
    va_t Addr, const ExecutableCodeOwnerIndex *Index) const {
  if (Index && Index->Image == this)
    return Index->startsKnownCodeRange(Addr);
  const auto It = std::lower_bound(
      KnownCodeRanges.begin(), KnownCodeRanges.end(), Addr,
      [](const auto &Range, va_t Address) { return Range.first < Address; });
  if (It == KnownCodeRanges.end() || It->first != Addr || It->second <= Addr)
    return false;
  // A range that contains it is most often the one just before.
  return std::none_of(std::make_reverse_iterator(It), KnownCodeRanges.rend(),
                      [&](const auto &Range) { return Range.second > Addr; });
}

bool BinaryImage::hasExecutableCodeOwnerAt(
    va_t Addr, const ExecutableCodeOwnerIndex *Index) const {
  const va_t Normalized = normalizeCodeAddress(Addr, Arch, Mode);
  if (!machODataInCodeRanges(MachODataInCode, Normalized, 1).empty())
    return false;
  const Segment *Seg = getSegmentFor(Normalized);
  if (!Seg)
    return false;
  // COFF's code-content declaration is structural analysis provenance, not
  // permission to execute the original mapping. Keep the page flags intact.
  if (Format == BinaryFormat::COFF && isCodeAddress(Normalized))
    return true;
  if (!Seg->isExecutable()) {
    // The x86 kernel linker can put boot/exit instructions in a writable
    // PT_LOAD. Only the matching file-backed SHF_EXECINSTR section supplies
    // code ownership, not that segment's neighbouring data or zero fill.
    if (!isELF() || (Arch != neverd::Arch::X86 && Arch != neverd::Arch::X64))
      return false;
    const Section *Sec = getSectionFor(Normalized);
    if (!Sec || !Sec->isExecutable() || !Sec->isReadable() ||
        Sec->FileSz != Sec->Size || Sec->VA < Seg->VA ||
        Sec->FileOff < Seg->FileOff)
      return false;
    const uint64_t Offset = Sec->VA - Seg->VA;
    return Offset == Sec->FileOff - Seg->FileOff && Offset < Seg->FileSz &&
           Sec->Size <= Seg->FileSz - Offset && Offset < Seg->Size &&
           Sec->Size <= Seg->Size - Offset && isLinuxKernelTypeImage(*this);
  }
  if (const ARMCodeRegion *Region = armMappingRegionAt(Normalized);
      Region && Region->Kind == ARMCodeRegionKind::Data)
    return false;
  if (isCodeAddress(Normalized) ||
      (Entry != 0 && normalizeCodeAddress(Entry, Arch, Mode) == Normalized) ||
      RuntimeFunctionAddrs.count(Addr) != 0 ||
      RuntimeFunctionAddrs.count(Normalized) != 0 ||
      VerifiedFunctionEntries.count(Normalized) != 0)
    return true;
  if (Index && Index->Image == this)
    return Index->isImportStubAt(Addr) || Index->isImportStubAt(Normalized) ||
           Index->hasKnownOrTypedOwnerAt(Normalized);

  if (isImportStubAt(Addr) || isImportStubAt(Normalized))
    return true;
  for (const auto &[Start, End] : KnownCodeRanges)
    if (Normalized >= Start && Normalized < End)
      return true;
  for (const Symbol &Sym : Symbols) {
    if (!Sym.IsFunc)
      continue;
    const va_t Start = normalizeCodeAddress(Sym.Addr, Arch, Mode);
    if (Normalized == Start)
      return true;
    if (Sym.Size != 0 && Sym.Size <= InvalidVA - Start && Normalized > Start &&
        Normalized < Start + Sym.Size)
      return true;
  }
  return false;
}

bool BinaryImage::hasExecutableCodeOwnerRange(va_t Address,
                                              uint64_t Size) const {
  return neverd::hasExecutableCodeOwnerRange(*this, Address, Size, nullptr);
}

bool hasExecutableCodeOwnerRange(const BinaryImage &Image, va_t Address,
                                 uint64_t Size,
                                 const ExecutableCodeOwnerIndex *Index) {
  const va_t Start = normalizeCodeAddress(Address, Image.Arch, Image.Mode);
  if (!Size || Size - 1 > InvalidVA - Start ||
      !machODataInCodeRanges(Image.MachODataInCode, Start, Size).empty())
    return false;
  const va_t Last = Start + Size - 1;
  const Segment *Seg = Image.getSegmentFor(Start);
  if (!Seg || Image.getSegmentFor(Last) != Seg)
    return false;
  if ((Seg->isExecutable() || Image.Format == BinaryFormat::COFF ||
       (Image.isELF() && Image.hasExecutableCodeOwnerAt(Start, Index))) &&
      Image.isCodeRange(Start, Size))
    return true;
  if (!Seg->isExecutable())
    return false;

  const auto &Known = Image.KnownCodeRanges;
  if (Index && Index->Image == &Image) {
    const OwnerRanges Ranges(Index->CodeRanges);
    // A point query admits any enclosing unwind range. For an entire
    // instruction, retain the live image's nearest preceding unwind record.
    const OwnerRanges Unwind =
        Size == 1 ? Ranges.take_front(Known.size()) : OwnerRanges(Known);
    return contains(Index->ImportRanges, Start, Last) ||
           contains(Unwind, Start, Last) ||
           contains(Ranges.drop_front(Known.size()), Start, Last);
  }

  for (const auto &[Begin, End] : Image.ImportStubRanges)
    if (Start >= Begin && Last < End)
      return true;
  if (contains(Known, Start, Last))
    return true;
  for (const Symbol &Sym : Image.Symbols) {
    if (!Sym.IsFunc || !Sym.Size)
      continue;
    const va_t Begin = normalizeCodeAddress(Sym.Addr, Image.Arch, Image.Mode);
    if (Sym.Size <= InvalidVA - Begin && Start >= Begin &&
        Last < Begin + Sym.Size)
      return true;
  }
  return false;
}

bool BinaryImage::hasFunctionSymbolAt(va_t Addr,
                                      const ExecutableCodeOwnerIndex *Index,
                                      bool IncludeBoundaryGuesses) const {
  const va_t Normalized = normalizeCodeAddress(Addr, Arch, Mode);
  if (Index && Index->Image == this)
    return Index->hasFunctionSymbolAt(Normalized, IncludeBoundaryGuesses);
  const auto BoundaryGuesses =
      IncludeBoundaryGuesses ? std::set<va_t>{} : boundaryGuessFunctionStarts();
  for (const Symbol &Sym : Symbols)
    if (Sym.IsFunc && !BoundaryGuesses.count(Sym.Addr) &&
        normalizeCodeAddress(Sym.Addr, Arch, Mode) == Normalized)
      return true;
  return false;
}

} // namespace neverd
