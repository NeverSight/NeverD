//===- MachOExceptions.cpp - Darwin exception recovery driver -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/MachO/MachOExceptions.h"

#include "neverd/loader/DWARF/EHFrame.h"
#include "neverd/loader/DWARF/LSDA.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/MachO/CompactUnwind.h"
#include "neverd/loader/MachO/DyldSharedCache.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <vector>

#define DEBUG_TYPE "neverd-macho-unwind"

namespace neverd::macho_unwind {
namespace {

/// Locate `__eh_frame`, which a Darwin image only carries for the frames the
/// compact encodings cannot describe.
bool findEHFrame(const BinaryImage &Img, dwarf_eh::FrameSection &Out) {
  const Section *Sec = Img.getSectionByName(section_names::macho::EhFrame);
  if (!Sec || Sec->Size == 0)
    return false;
  if (!Sec->Data.empty()) {
    Out.Data = Sec->Data.data();
    Out.Size =
        std::min<size_t>(Sec->Data.size(), static_cast<size_t>(Sec->Size));
  } else {
    Out.Data = Img.readVA(Sec->VA, static_cast<size_t>(Sec->Size));
    Out.Size = Out.Data ? static_cast<size_t>(Sec->Size) : 0;
  }
  Out.VA = Sec->VA;
  return Out.Data != nullptr && Out.Size != 0;
}

dwarf_eh::PointerBases computeBases(const BinaryImage &Img) {
  dwarf_eh::PointerBases Bases;
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    if (Bases.Text == 0 || Seg.VA < Bases.Text)
      Bases.Text = Seg.VA;
  }
  if (const Section *Got = Img.getSectionByName(section_names::macho::Got))
    Bases.Data = Got->VA;
  return Bases;
}

/// Attach a decoded LSDA to \p F, recording whatever the record proved.
void attachLSDA(const BinaryImage &Img, const dwarf_eh::PointerBases &Bases,
                va_t LSDAVA, ExceptionFunction &F) {
  if (LSDAVA == 0)
    return;
  dwarf_eh::LSDAParseRequest Req;
  Req.LSDAVA = LSDAVA;
  Req.FunctionStart = F.CodeRange.Begin;
  Req.FunctionEnd = F.CodeRange.End;
  // Compact lookup can include padding before the next entry. An indexed FDE
  // owns its LSDA's code extent, as does a supplemental FDE supplying the
  // only language table. A native compact recipe can own its own LSDA.
  if (F.Dwarf && F.Compact &&
      (F.Compact->Kind == CompactUnwindKind::DwarfFDE || !F.Compact->LSDAVA))
    Req.FunctionEnd = F.Dwarf->InitialLocation + F.Dwarf->AddressRange;
  Req.Personality = F.Personality;
  Req.IsSJLJ = isSJLJPersonality(F.Personality);
  dwarf_eh::PointerBases LSDABases = Bases;
  LSDABases.Func = F.CodeRange.Begin;

  dwarf_eh::LSDAParseResult LSDA = dwarf_eh::parseLSDA(Img, Req, LSDABases);
  F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus, LSDA.ParseStatus);
  for (std::string &Diag : LSDA.Diagnostics)
    F.Diagnostics.push_back(std::move(Diag));
  if (LSDA.Info)
    F.Itanium = std::move(*LSDA.Info);
}

/// The starts of code other metadata states, where no LC_FUNCTION_STARTS
/// delimits the image's functions: exported code and function symbols.
/// With the linker's starts, the rows stay as written and each function's
/// extent comes from those starts.
std::vector<va_t> statedFunctionStarts(const BinaryImage &Img) {
  std::vector<va_t> Starts;
  if (Img.MachOHasFunctionStarts)
    return Starts;
  for (const Export &Exp : Img.Exports)
    if (Img.isCodeAddress(Exp.Addr))
      Starts.push_back(canonicalCodeAddress(Img.Arch, Exp.Addr));
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && Img.isCodeAddress(Sym.Addr))
      Starts.push_back(canonicalCodeAddress(Img.Arch, Sym.Addr));
  llvm::sort(Starts);
  Starts.erase(std::unique(Starts.begin(), Starts.end()), Starts.end());
  return Starts;
}

/// A compact row's parts, one per function the stated starts put in it.
/// The linker writes one row for a run of adjacent functions whose recipes
/// are equal, so each part follows the row's recipe; its frame size, when
/// the prologue holds it, and its signing position are its own.  A row with
/// an LSDA or an FDE describes one function: each needs a row of its own.
std::vector<CompactUnwindEntry> rowParts(const BinaryImage &Img,
                                         const CompactUnwindEntry &Row,
                                         llvm::ArrayRef<va_t> Starts) {
  const auto *Inside = llvm::upper_bound(Starts, Row.CodeRange.Begin);
  if (Row.HasLSDA || Row.Kind == CompactUnwindKind::DwarfFDE ||
      Inside == Starts.end() || *Inside >= Row.CodeRange.End)
    return {Row};
  std::vector<CompactUnwindEntry> Parts;
  va_t Begin = Row.CodeRange.Begin;
  const auto Part = [&](va_t End) {
    CompactUnwindEntry Entry = Row;
    Entry.CodeRange = {Begin, End};
    if (Entry.Kind == CompactUnwindKind::FramelessIndirect)
      Entry.HasStackSize = resolveIndirectStackSize(
          Img, Row.NativeEncoding, Entry.CodeRange, Entry.StackSize);
    if (Entry.ReturnAddressSigningOffset &&
        !isValidEncodingRange(Img.Arch, Row.NativeEncoding, Entry.CodeRange))
      Entry.SemanticStatus = CompactUnwindSemanticStatus::Partial;
    Parts.push_back(std::move(Entry));
    Begin = End;
  };
  for (; Inside != Starts.end() && *Inside < Row.CodeRange.End; ++Inside)
    Part(*Inside);
  Part(Row.CodeRange.End);
  return Parts;
}

} // namespace

void parseDarwinExceptions(BinaryImage &Img) {
  dwarf_eh::FrameSection FrameSec;
  const bool HasFrames = findEHFrame(Img, FrameSec);
  const dwarf_eh::PointerBases Bases = computeBases(Img);

  dwarf_eh::ParseResult Frames;
  if (HasFrames)
    Frames = dwarf_eh::parseEHFrame(Img, FrameSec, Bases);
  ParseResult Compact = Frames.ParseStatus == ExceptionParseStatus::Complete
                            ? parseCompactUnwind(Img, Frames.FDEs)
                            : parseCompactUnwind(Img);

  // Pointer encodings and relative data addresses have already been decoded
  // against their original bases. Normalize only the semantic code fields;
  // retain the raw frame bytes, range lengths and LSDA/personality pointers.
  auto NormalizeLocations = [&](std::vector<CFIInstruction> &Instructions) {
    for (CFIInstruction &Instruction : Instructions)
      if (Instruction.Kind == CFIOpKind::SetLoc)
        Instruction.Offset = static_cast<int64_t>(canonicalCodeAddress(
            Img.Arch, static_cast<uint64_t>(Instruction.Offset)));
  };
  for (DwarfCIE &CIE : Frames.CIEs)
    NormalizeLocations(CIE.InitialInstructions);
  for (DwarfFDE &FDE : Frames.FDEs) {
    FDE.InitialLocation = canonicalCodeAddress(Img.Arch, FDE.InitialLocation);
    NormalizeLocations(FDE.Instructions);
  }

  if (Compact.Entries.empty() && Frames.FDEs.empty())
    return;

  ExceptionInfo &Out = Img.ExceptionMetadata;
  Out.ParseStatus =
      mergeExceptionParseStatus(Out.ParseStatus, Compact.ParseStatus);
  Out.ParseStatus =
      mergeExceptionParseStatus(Out.ParseStatus, Frames.ParseStatus);
  for (std::string &Diag : Compact.Diagnostics)
    Out.Diagnostics.push_back(std::move(Diag));
  for (std::string &Diag : Frames.Diagnostics)
    Out.Diagnostics.push_back(std::move(Diag));
  if (!Compact.Entries.empty())
    Out.addModel(ExceptionModel::CompactUnwind);
  if (!Frames.FDEs.empty())
    Out.addModel(ExceptionModel::Itanium);

  for (DwarfCIE &CIE : Frames.CIEs)
    if (!Out.findCIE(CIE.SectionOffset))
      Out.CIEs.push_back(CIE);

  // A compact entry in DWARF mode names its FDE by section offset, and an FDE
  // that has no compact entry at all must still be recorded.
  std::map<uint64_t, size_t> FDEByOffset;
  std::map<va_t, size_t> FDEByAddress;
  for (size_t I = 0; I < Frames.FDEs.size(); ++I) {
    FDEByOffset[Frames.FDEs[I].SectionOffset] = I;
    FDEByAddress[Frames.FDEs[I].InitialLocation] = I;
  }
  std::vector<bool> FDEConsumed(Frames.FDEs.size(), false);

  // Resolving a personality routine to a name is the expensive part and the
  // same handful of routines recur across every entry, so cache by address.
  std::map<std::pair<va_t, va_t>, std::pair<std::string, ExceptionPersonality>>
      NameCache;
  auto resolvePersonality = [&](va_t Routine, va_t Slot, std::string &Name,
                                ExceptionPersonality &Personality) {
    const auto Key = std::make_pair(Routine, Slot);
    if (Routine == 0 && Slot == 0)
      return;
    auto It = NameCache.find(Key);
    if (It == NameCache.end()) {
      std::string Resolved = resolveRoutineName(Img, Routine, Slot);
      if (Resolved.empty() && Routine && Img.MachOSharedCache) {
        auto Export = Img.MachOSharedCache->readTextExportName(Routine);
        if (Export) {
          Resolved = std::move(*Export);
        } else {
          Out.ParseStatus = mergeExceptionParseStatus(
              Out.ParseStatus, ExceptionParseStatus::Partial);
          Out.Diagnostics.push_back(llvm::toString(Export.takeError()));
        }
      }
      It = NameCache
               .emplace(Key,
                        std::make_pair(Resolved,
                                       Resolved.empty()
                                           ? ExceptionPersonality::Unknown
                                           : classifyPersonalityName(Resolved)))
               .first;
    }
    Name = It->second.first;
    Personality = It->second.second;
  };

  // A compact entry and its FDE are two descriptions of the same frame.
  // Consuming the FDE must preserve its CIE's dispatch provider and LSDA,
  // including disagreements with the compact description.
  auto mergeDwarfLanguage = [&](ExceptionFunction &F) {
    if (!F.Dwarf)
      return;
    const DwarfCIE *CIE = Out.findCIE(F.Dwarf->CIESectionOffset);
    auto Incomplete = [&](const char *Diagnostic) {
      F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus,
                                                ExceptionParseStatus::Partial);
      F.Diagnostics.emplace_back(Diagnostic);
    };
    if (!CIE) {
      Incomplete("attached DWARF FDE has no decoded CIE");
      return;
    }
    if (F.HandlerDataVA && F.Dwarf->LSDAVA &&
        F.HandlerDataVA != F.Dwarf->LSDAVA)
      Incomplete("compact unwind and DWARF FDE disagree on LSDA");
    else if (!F.HandlerDataVA)
      F.HandlerDataVA = F.Dwarf->LSDAVA;

    if (!CIE->PersonalityVA && !CIE->PersonalitySlotVA)
      return;
    if (F.Compact &&
        (F.PersonalityVA || (F.Compact->NativeEncoding & kPersonalityMask))) {
      const bool SameProvider = sameRoutineProvider(
          Img, F.PersonalityVA, F.Compact->PersonalitySlotVA,
          CIE->PersonalityVA, CIE->PersonalitySlotVA);
      if (!SameProvider) {
        Incomplete("compact unwind and DWARF CIE disagree on personality");
        return;
      }
    }
    F.PersonalityVA = CIE->PersonalityVA;
    resolvePersonality(CIE->PersonalityVA, CIE->PersonalitySlotVA,
                       F.PersonalityName, F.Personality);
    if (F.Personality == ExceptionPersonality::Unknown)
      Incomplete("unknown DWARF CIE personality");
  };

  auto attachDwarf = [&](ExceptionFunction &F, size_t Index) {
    const DwarfFDE &FDE = Frames.FDEs[Index];
    const auto Range = ExceptionAddressRange::fromStartAndSize(
        FDE.InitialLocation, FDE.AddressRange);
    if (!Range || Range->Begin != F.CodeRange.Begin ||
        Range->End > F.CodeRange.End) {
      F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus,
                                                ExceptionParseStatus::Partial);
      F.Diagnostics.emplace_back(
          "compact unwind range does not enclose its declared DWARF FDE");
      return;
    }
    F.Dwarf = FDE;
    FDEConsumed[Index] = true;
  };

  // Keep every alias, using indices that remain valid when a new function
  // grows the symbol vector. Rebuild the index for each parser invocation.
  std::map<va_t, std::vector<size_t>> SymbolsByAddress;
  for (size_t I = 0; I < Img.Symbols.size(); ++I)
    SymbolsByAddress[Img.Symbols[I].Addr].push_back(I);

  auto recordFunctionRange = [&](const ExceptionAddressRange &Range) {
    if (!Range.isValid())
      return;
    Img.KnownCodeRanges.emplace_back(Range.Begin, Range.End);
    const Segment *Seg = Img.getSegmentFor(Range.Begin);
    if (!Seg || !Seg->isExecutable())
      return;

    auto It = SymbolsByAddress.find(Range.Begin);
    if (It == SymbolsByAddress.end()) {
      const size_t Index = Img.Symbols.size();
      Img.Symbols.push_back(Symbol::makeFunc(Range.Begin, Range.size()));
      SymbolsByAddress[Range.Begin].push_back(Index);
      return;
    }
    for (size_t Index : It->second) {
      Symbol &Sym = Img.Symbols[Index];
      Sym.IsFunc = true;
      if (Sym.Size == 0)
        Sym.Size = Range.size();
    }
  };

  const std::vector<va_t> StatedStarts = statedFunctionStarts(Img);
  std::vector<CompactUnwindEntry> Entries;
  for (const CompactUnwindEntry &Row : Compact.Entries) {
    // A zero recipe only delimits a lookup interval without unwind information.
    // It supplies neither an entry nor a code extent. An independent FDE keeps
    // its own range when normalized below; raw compact parsing retains the gap.
    if (Row.NativeEncoding == 0)
      continue;
    llvm::append_range(Entries, rowParts(Img, Row, StatedStarts));
  }
  for (const CompactUnwindEntry &Entry : Entries) {
    ExceptionFunction F;
    F.Encoding = ExceptionEncoding::CompactUnwind;
    F.Kind = RuntimeFunctionKind::Primary;
    F.CodeRange = Entry.CodeRange;
    F.Compact = Entry;
    F.HandlerDataVA = Entry.LSDAVA;

    if (Entry.SemanticStatus == CompactUnwindSemanticStatus::Partial) {
      F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus,
                                                ExceptionParseStatus::Partial);
      if (Img.Arch == Arch::ARM &&
          (Entry.NativeEncoding & kModeMask) == kARMModeFrameD &&
          Entry.Kind == CompactUnwindKind::FramePointer) {
        F.Diagnostics.emplace_back(
            "compact unwind register layout depends on runtime stack "
            "alignment");
      } else {
        F.Diagnostics.emplace_back(
            "compact unwind encoding semantics are only partially decoded");
      }
    }

    if (Entry.Kind == CompactUnwindKind::Unknown) {
      F.ParseStatus = ExceptionParseStatus::Partial;
      F.Diagnostics.emplace_back("unrecognized compact unwind encoding");
    }

    // The frameless-indirect form exists precisely because the frame was too
    // large to encode inline, so an unresolved size is never a small one and
    // must not be read as zero by whatever consumes the frame layout.
    if (Entry.Kind == CompactUnwindKind::FramelessIndirect &&
        !Entry.HasStackSize) {
      F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus,
                                                ExceptionParseStatus::Partial);
      F.Diagnostics.emplace_back(
          "compact unwind frame size is not readable from the prologue");
    }

    // The decoder retains the slot even for a dynamically bound routine.
    if (Entry.PersonalityVA != 0 || (Entry.NativeEncoding & kPersonalityMask)) {
      F.PersonalityVA = Entry.PersonalityVA;
      if (!Entry.PersonalityVA && !Entry.PersonalitySlotVA)
        F.Personality = ExceptionPersonality::Unknown;
      else
        resolvePersonality(Entry.PersonalityVA, Entry.PersonalitySlotVA,
                           F.PersonalityName, F.Personality);
      if (F.Personality == ExceptionPersonality::Unknown) {
        F.ParseStatus = mergeExceptionParseStatus(
            F.ParseStatus, ExceptionParseStatus::Partial);
        F.Diagnostics.emplace_back("unknown compact unwind personality");
      }
    }

    if (Entry.Kind == CompactUnwindKind::DwarfFDE) {
      auto It = FDEByOffset.find(Entry.DwarfFDEOffset);
      if (It != FDEByOffset.end()) {
        attachDwarf(F, It->second);
      } else {
        F.ParseStatus = mergeExceptionParseStatus(
            F.ParseStatus, ExceptionParseStatus::Partial);
        F.Diagnostics.emplace_back(
            "compact unwind entry names an FDE that was not decoded");
      }
    } else if (auto It = FDEByAddress.find(F.CodeRange.Begin);
               It != FDEByAddress.end()) {
      // A frame can carry both: the compact entry describes the prologue and
      // the FDE the full rule set.  Keeping both loses nothing.
      attachDwarf(F, It->second);
    }

    mergeDwarfLanguage(F);
    attachLSDA(Img, Bases, F.HandlerDataVA, F);
    if (F.Dwarf)
      dwarf_eh::inheritFrameSectionDecodeStatus(Frames, F);
    Out.ParseStatus = mergeExceptionParseStatus(Out.ParseStatus, F.ParseStatus);

    recordFunctionRange(F.CodeRange);
    Out.Functions.push_back(std::move(F));
  }

  // FDEs with no compact entry: rare, but they exist for assembly routines the
  // linker could not summarize.
  for (size_t I = 0; I < Frames.FDEs.size(); ++I) {
    if (FDEConsumed[I])
      continue;
    DwarfFDE &FDE = Frames.FDEs[I];
    const DwarfCIE *CIE = Out.findCIE(FDE.CIESectionOffset);
    if (!CIE)
      continue;

    ExceptionFunction F;
    F.Encoding = ExceptionEncoding::DwarfFDE;
    F.Kind = RuntimeFunctionKind::Primary;
    F.UnwindInfoVA = FrameSec.VA + FDE.SectionOffset;
    if (auto Range = ExceptionAddressRange::fromStartAndSize(
            FDE.InitialLocation, FDE.AddressRange))
      F.CodeRange = *Range;
    else {
      F.ParseStatus = ExceptionParseStatus::Malformed;
      F.Diagnostics.emplace_back("DWARF FDE describes an invalid code range");
    }
    F.Dwarf = std::move(FDE);
    mergeDwarfLanguage(F);
    attachLSDA(Img, Bases, F.HandlerDataVA, F);
    dwarf_eh::inheritFrameSectionDecodeStatus(Frames, F);
    Out.ParseStatus = mergeExceptionParseStatus(Out.ParseStatus, F.ParseStatus);
    recordFunctionRange(F.CodeRange);
    Out.Functions.push_back(std::move(F));
  }

  std::sort(Img.KnownCodeRanges.begin(), Img.KnownCodeRanges.end());
  Img.KnownCodeRanges.erase(
      std::unique(Img.KnownCodeRanges.begin(), Img.KnownCodeRanges.end()),
      Img.KnownCodeRanges.end());
  Out.rebuildIndex();

  LLVM_DEBUG(llvm::dbgs() << "macho-unwind: normalized " << Out.Functions.size()
                          << " exception records\n");
}

} // namespace neverd::macho_unwind
