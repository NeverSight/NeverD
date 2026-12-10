//===- LanguageRuntime.cpp - Source language runtime detection ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Classifies which language runtime produced an image from its sections,
/// symbols, and embedded runtime banners.  The per-address side of the same
/// question -- which routine a personality pointer names, and which runtime
/// that personality belongs to -- lives in LanguagePersonality.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/LanguageRuntime.h"

#include "LanguageRuntimeDetail.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/SymbolSpelling.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ByteScan.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <iterator>
#include <string_view>

#define DEBUG_TYPE "neverd-language-runtime"

namespace neverd {
namespace {

bool sectionExists(const BinaryImage &Img, llvm::StringRef Name) {
  return Img.getSectionByName(Name) != nullptr;
}

/// Search every readable segment for a byte pattern.  Used only for the small
/// number of fixed runtime magics that identify a language, each of which is
/// long enough that a false positive would be a deliberate plant rather than
/// an accident.
bool imageContains(const BinaryImage &Img, llvm::StringRef Needle,
                   va_t *FoundVA = nullptr) {
  if (Needle.empty())
    return false;
  // `--func` already has the requested VA.  Banner scans of a multi-megabyte
  // image are only a fallback for unclassified full loads.
  if (!Img.LoadOnlyFunctionEntries.empty())
    return false;
  for (const Segment &Seg : Img.Segments) {
    // Runtime banners live in data.  Scanning a 24MB `.text` for `go1.` is
    // what made language detection dominate `--func` load of a large PE.
    if (Seg.isExecutable())
      continue;
    if (Seg.Data.size() < Needle.size())
      continue;
    const std::string_view Bytes(
        reinterpret_cast<const char *>(Seg.Data.data()), Seg.Data.size());
    const size_t Pos = strings::detail::findByteSequence(
        Bytes, std::string_view(Needle.data(), Needle.size()));
    if (Pos == std::string_view::npos)
      continue;
    if (FoundVA)
      *FoundVA = Seg.VA + Pos;
    return true;
  }
  return false;
}

// The evidence detectLanguageRuntime reads; see LanguageRuntime.def.
enum class EvidenceOrder { Chain, Otherwise, Fallback };
enum class ProbeKind {
  Section,
  Symbol,
  SymbolPrefix,
  Bytes,
  Itanium,
  Microsoft
};

enum class EvidenceId {
#define NEVERD_LANGUAGE_EVIDENCE(Id, Runtime, Order, Description) Id,
#include "LanguageRuntime.def"
};

struct Evidence {
  EvidenceId Id;
  SourceLanguageRuntime Runtime;
  EvidenceOrder Order;
  llvm::StringLiteral Description;
};

constexpr Evidence Evidences[] = {
#define NEVERD_LANGUAGE_EVIDENCE(Id, Runtime, Order, Description)              \
  {EvidenceId::Id, SourceLanguageRuntime::Runtime, EvidenceOrder::Order,       \
   Description},
#include "LanguageRuntime.def"
};

struct Probe {
  EvidenceId Group;
  ProbeKind Kind;
  llvm::StringLiteral Value;
};

constexpr Probe Probes[] = {
#define NEVERD_LANGUAGE_PROBE(Id, Kind, Value)                                 \
  {EvidenceId::Id, ProbeKind::Kind, Value},
#include "LanguageRuntime.def"
};

#define NEVERD_LANGUAGE_STRING(Name, Value)                                    \
  constexpr llvm::StringLiteral Name(Value);
#define NEVERD_LANGUAGE_CHAR(Name, Value) constexpr char Name = Value;
#define NEVERD_LANGUAGE_VALUE(Name, Value) constexpr size_t Name = Value;
#include "LanguageRuntime.def"

// Normalize each symbol, import and export at most once. Resume at the next
// entry after a hit so a match near the front can still end a search early.
class ExactSymbolSearch {
public:
  explicit ExactSymbolSearch(const BinaryImage &Img)
      : Symbols(Img.Symbols), Imports(Img.Imports), Exports(Img.Exports) {}

  bool matches(const Probe &Wanted) {
    const size_t WantedIndex = &Wanted - Probes;
    if (Seen[WantedIndex])
      return true;
    if (Symbols.empty() && Imports.empty() && Exports.empty())
      return false;

    return scanUntil(WantedIndex);
  }

private:
  // One spelling can satisfy several probes. Bit positions follow Probes.
  using ProbeBits = std::bitset<std::size(Probes)>;

  bool scanUntil(size_t WantedIndex) {
    static const auto ProbesByName = [] {
      llvm::DenseMap<llvm::StringRef, ProbeBits> Index;
      for (auto [I, P] : llvm::enumerate(Probes))
        if (P.Kind == ProbeKind::Symbol)
          Index[P.Value].set(I);
      return Index;
    }();

    auto consume = [&](auto &Remaining) {
      while (!Remaining.empty()) {
        const llvm::StringRef Name = Remaining.front().Name;
        Remaining = Remaining.drop_front();
        for (llvm::StringRef Spelling : symbolNameCandidates(Name))
          if (auto It = ProbesByName.find(Spelling); It != ProbesByName.end())
            Seen |= It->second;
        if (Seen[WantedIndex])
          return true;
      }
      return false;
    };
    return consume(Symbols) || consume(Imports) || consume(Exports);
  }

  ProbeBits Seen;
  llvm::ArrayRef<Symbol> Symbols;
  llvm::ArrayRef<Import> Imports;
  llvm::ArrayRef<Export> Exports;
};

/// Which prefix probes some symbol, import or export starts with, read in
/// one walk over the names the first time a prefix is asked for. A runtime
/// the image does not carry would otherwise have every name compared once
/// for each of its prefixes: dozens of walks over a large image's symbols.
class PrefixSymbolSearch {
public:
  explicit PrefixSymbolSearch(const BinaryImage &Img) : Img(Img) {}

  bool matches(const Probe &Wanted) {
    if (!Searched)
      search();
    return Seen[&Wanted - Probes];
  }

private:
  using ProbeBits = std::bitset<std::size(Probes)>;

  void search() {
    Searched = true;
    std::array<llvm::SmallVector<uint16_t, 4>, 256> ByFirstByte;
    for (auto [I, P] : llvm::enumerate(Probes))
      if (P.Kind == ProbeKind::SymbolPrefix && !P.Value.empty())
        ByFirstByte[static_cast<uint8_t>(P.Value.front())].push_back(
            static_cast<uint16_t>(I));
    const auto Visit = [&](llvm::StringRef Name) {
      if (Name.empty())
        return;
      for (uint16_t I : ByFirstByte[static_cast<uint8_t>(Name.front())]) {
        const llvm::StringRef Prefix = Probes[I].Value;
        if (Name.size() < Prefix.size())
          continue;
        // Most names part from a prefix in its first bytes: compare those
        // here before the whole prefix.
        const size_t Head = std::min<size_t>(Prefix.size(), 4);
        size_t K = 1;
        while (K < Head && Name[K] == Prefix[K])
          ++K;
        if (K == Head && Name.starts_with(Prefix))
          Seen.set(I);
      }
    };
    for (const Symbol &Sym : Img.Symbols)
      Visit(Sym.Name);
    for (const Import &Imp : Img.Imports)
      Visit(Imp.Name);
    for (const Export &Exp : Img.Exports)
      Visit(Exp.Name);
  }

  const BinaryImage &Img;
  bool Searched = false;
  ProbeBits Seen;
};

// Search the data for every byte probe at the first question, in pieces on
// the worker threads, answering as imageContains() does for each: an image of
// none of the languages they name, as most are, asks about them all.
class ByteSearch {
public:
  explicit ByteSearch(const BinaryImage &Img) : Img(Img) {}

  bool matches(const Probe &Wanted) {
    if (!Searched)
      search();
    return Seen[&Wanted - Probes];
  }

private:
  using ProbeBits = std::bitset<std::size(Probes)>;

  void search() {
    Searched = true;
    // A load restricted to `--func` searches nothing; see imageContains().
    if (!Img.LoadOnlyFunctionEntries.empty())
      return;
    struct Piece {
      size_t Probe;
      const Segment *Seg;
      size_t Begin;
      size_t End;
    };
    constexpr size_t PieceBytes = limits::loader::kLanguageByteProbePieceBytes;
    std::vector<Piece> Pieces;
    for (auto [I, P] : llvm::enumerate(Probes)) {
      if (P.Kind != ProbeKind::Bytes || P.Value.empty())
        continue;
      for (const Segment &Seg : Img.Segments) {
        if (Seg.isExecutable() || Seg.Data.size() < P.Value.size())
          continue;
        for (size_t Begin = 0; Begin < Seg.Data.size(); Begin += PieceBytes)
          Pieces.push_back(
              {I, &Seg, Begin, std::min(Seg.Data.size(), Begin + PieceBytes)});
      }
    }
    std::array<std::atomic<bool>, std::size(Probes)> Found{};
    parallelForEach(Pieces.size(), [&](auto Claim, size_t Total) {
      for (size_t K = Claim(); K < Total; K = Claim()) {
        const Piece &Each = Pieces[K];
        if (Found[Each.Probe].load(std::memory_order_relaxed))
          continue;
        const llvm::StringRef Needle = Probes[Each.Probe].Value;
        // A match that starts in the piece can run on past its end.
        const size_t End =
            std::min(Each.Seg->Data.size(), Each.End + Needle.size() - 1);
        const std::string_view Bytes(
            reinterpret_cast<const char *>(Each.Seg->Data.data()) + Each.Begin,
            End - Each.Begin);
        if (strings::detail::findByteSequence(
                Bytes, std::string_view(Needle.data(), Needle.size())) !=
            std::string_view::npos)
          Found[Each.Probe].store(true, std::memory_order_relaxed);
      }
    });
    for (size_t I = 0; I < std::size(Probes); ++I)
      if (Found[I].load(std::memory_order_relaxed))
        Seen.set(I);
  }

  const BinaryImage &Img;
  bool Searched = false;
  ProbeBits Seen;
};

bool probeHolds(const BinaryImage &Img, const Probe &P,
                ExactSymbolSearch &ExactSymbols,
                PrefixSymbolSearch &PrefixSymbols, ByteSearch &ByteProbes) {
  switch (P.Kind) {
  case ProbeKind::Section:
    return sectionExists(Img, P.Value);
  case ProbeKind::Symbol:
    return ExactSymbols.matches(P);
  case ProbeKind::SymbolPrefix:
    return PrefixSymbols.matches(P);
  case ProbeKind::Bytes:
    return ByteProbes.matches(P);
  case ProbeKind::Itanium:
  case ProbeKind::Microsoft: {
    const auto Scheme = P.Kind == ProbeKind::Itanium ? SymbolScheme::Itanium
                                                     : SymbolScheme::Microsoft;
    const auto Matches = [Scheme](const auto &Symbol) {
      return symbolMayHaveScheme(Symbol.Name, Scheme) &&
             symbolScheme(Symbol.Name) == Scheme &&
             !cxxSourceName(Symbol.Name).empty();
    };
    return llvm::any_of(Img.Symbols, Matches) ||
           llvm::any_of(Img.Imports, Matches) ||
           llvm::any_of(Img.Exports, Matches);
  }
  }
  return false;
}

/// Whether any probe of \p Group holds, trying them in the order listed: the
/// byte searches, which scan every data segment, come last in their groups.
bool evidenceHolds(const BinaryImage &Img, EvidenceId Group,
                   ExactSymbolSearch &ExactSymbols,
                   PrefixSymbolSearch &PrefixSymbols, ByteSearch &ByteProbes) {
  return llvm::any_of(Probes, [&](const Probe &P) {
    return P.Group == Group &&
           probeHolds(Img, P, ExactSymbols, PrefixSymbols, ByteProbes);
  });
}

/// The Go release \p Img names first, `go1.` and the digits and dots after
/// it, or an empty string.
std::string findGoVersion(const BinaryImage &Img) {
  va_t VersionVA = 0;
  if (!imageContains(Img, GoVersionPrefix, &VersionVA))
    return {};
  const uint8_t *Bytes = Img.readVA(VersionVA, GoVersionWindow);
  if (!Bytes)
    return {};
  llvm::StringRef Candidate(reinterpret_cast<const char *>(Bytes),
                            GoVersionWindow);
  size_t Length = GoVersionPrefix.size();
  while (Length < Candidate.size() && (llvm::isDigit(Candidate[Length]) ||
                                       Candidate[Length] == GoVersionSeparator))
    ++Length;
  if (Length == GoVersionPrefix.size())
    return {};
  return Candidate.take_front(Length).str();
}

} // namespace

const char *getSourceLanguageRuntimeName(SourceLanguageRuntime Runtime) {
  switch (Runtime) {
#define NEVERD_LANGUAGE_RUNTIME_NAME(Name, Spelling)                           \
  case SourceLanguageRuntime::Name:                                            \
    return Spelling;
#include "LanguageRuntime.def"
  }
  return getSourceLanguageRuntimeName(SourceLanguageRuntime::Unknown);
}

bool itaniumCxxOnCOFF(const BinaryImage &Img) {
  if (Img.Format != BinaryFormat::COFF)
    return false;
  bool Itanium = false;
  // Whether \p Name is a Microsoft name, which ends the walk.
  const auto Microsoft = [&](llvm::StringRef Name) {
    Name.consume_front("__imp_");
    if (Name.starts_with("?"))
      return true;
    // An i386 symbol carries one more underscore than its C++ name.
    Itanium |= Name.starts_with("_Z") || Name.starts_with("__Z");
    return false;
  };
  for (const Import &Imp : Img.Imports)
    if (Microsoft(Imp.Name))
      return false;
  for (const Symbol &Sym : Img.Symbols)
    if (Microsoft(Sym.Name))
      return false;
  return Itanium;
}

LanguageRuntimeInfo detectLanguageRuntime(const BinaryImage &Img) {
  ExactSymbolSearch ExactSymbols(Img);
  PrefixSymbolSearch PrefixSymbols(Img);
  ByteSearch ByteProbes(Img);
  LanguageRuntimeInfo Info;
  std::vector<SourceLanguageRuntime> Found;
  auto record = [&](SourceLanguageRuntime Runtime, std::string Evidence) {
    Info.Evidence.push_back(std::move(Evidence));
    for (SourceLanguageRuntime R : Found)
      if (R == Runtime)
        return;
    Found.push_back(Runtime);
  };

  // A group marked Otherwise is tried only while no group of its chain has
  // held; a Fallback group only while nothing has been found.
  bool ChainHeld = false;
  for (const Evidence &E : Evidences) {
    if (E.Order == EvidenceOrder::Fallback)
      continue;
    if (E.Order == EvidenceOrder::Chain)
      ChainHeld = false;
    else if (ChainHeld)
      continue;
    if (evidenceHolds(Img, E.Id, ExactSymbols, PrefixSymbols, ByteProbes)) {
      record(E.Runtime, E.Description.str());
      ChainHeld = true;
    }
  }
  for (const Evidence &E : Evidences)
    if (E.Order == EvidenceOrder::Fallback && Found.empty() &&
        evidenceHolds(Img, E.Id, ExactSymbols, PrefixSymbols, ByteProbes))
      record(E.Runtime, E.Description.str());
  if (Found.empty())
    return Info;
  // `go1.` is only a Go release in a Go image.
  if (llvm::is_contained(Found, SourceLanguageRuntime::Go))
    Info.Version = findGoVersion(Img);

  Info.Runtime = Found.front();
  Info.IsMixed = Found.size() > 1;
  Info.SecondaryRuntimes.assign(Found.begin() + 1, Found.end());
  LLVM_DEBUG(llvm::dbgs() << "language-runtime: "
                          << getSourceLanguageRuntimeName(Info.Runtime)
                          << (Info.IsMixed ? " (mixed)" : "") << "\n");
  return Info;
}

} // namespace neverd
