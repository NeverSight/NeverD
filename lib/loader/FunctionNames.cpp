//===- FunctionNames.cpp - Numbers for names that functions share ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Numbers the names several functions of an image share.  Few names are
/// shared even among tens of thousands of functions, so one pass over the
/// symbols finds those first, and only the functions that have them are put
/// in order.
///
//===----------------------------------------------------------------------===//

#include "AArch64LinuxKallsyms.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>

namespace neverd {
namespace {

/// Whether \p Sym can name the function at its address.
bool namesFunction(const Symbol &Sym) {
  return Sym.IsFunc && !Sym.Name.empty() &&
         Sym.Origin != NameOrigin::Synthesized;
}

/// A hash of \p Name that no set of hashes keeps for itself.
uint64_t nameHash(llvm::StringRef Name) { return llvm::xxh3_64bits(Name) >> 1; }

/// Whether \p Name ends as a numbered name does, in an underscore and digits.
bool endsInNumber(llvm::StringRef Name) {
  const llvm::StringRef Front = Name.rtrim("0123456789");
  return Front.size() != Name.size() && Front.ends_with("_");
}

/// An address whose name another function may have too.
struct SharedEntry {
  va_t Addr = 0;
  /// The first symbol that names the function there, by its index.
  size_t Symbol = std::numeric_limits<size_t>::max();
  bool Exported = false;
};

/// The functions of \p Img no export names whose names other symbols of
/// functions may have too, in address order.
std::vector<SharedEntry> entriesOfRepeatedNames(const BinaryImage &Img) {
  llvm::DenseSet<uint64_t> Seen, Repeated;
  std::vector<std::pair<uint64_t, size_t>> Hashes;
  Seen.reserve(Img.Symbols.size());
  Hashes.reserve(Img.Symbols.size());
  for (size_t I = 0; I < Img.Symbols.size(); ++I)
    if (namesFunction(Img.Symbols[I])) {
      const uint64_t Hash = nameHash(Img.Symbols[I].Name);
      Hashes.emplace_back(Hash, I);
      if (!Seen.insert(Hash).second)
        Repeated.insert(Hash);
    }
  std::vector<SharedEntry> Entries;
  if (Repeated.empty())
    return Entries;

  for (const auto &[Hash, I] : Hashes)
    if (Repeated.contains(Hash))
      Entries.push_back({Img.Symbols[I].Addr});
  llvm::sort(Entries, [](const SharedEntry &A, const SharedEntry &B) {
    return A.Addr < B.Addr;
  });
  Entries.erase(llvm::unique(Entries,
                             [](const SharedEntry &A, const SharedEntry &B) {
                               return A.Addr == B.Addr;
                             }),
                Entries.end());
  const auto At = [&](va_t Addr) -> SharedEntry * {
    const auto It = llvm::partition_point(
        Entries, [&](const SharedEntry &E) { return E.Addr < Addr; });
    return It != Entries.end() && It->Addr == Addr ? &*It : nullptr;
  };
  // The first stated function symbol at an address names it, as
  // functionNameRank chooses.
  for (const auto &[Hash, I] : Hashes)
    if (SharedEntry *Entry = At(Img.Symbols[I].Addr))
      Entry->Symbol = std::min(Entry->Symbol, I);
  for (const Export &Exp : Img.Exports)
    if (!Exp.Name.empty())
      if (SharedEntry *Entry = At(Exp.Addr))
        Entry->Exported = true;
  llvm::erase_if(Entries, [](const SharedEntry &E) { return E.Exported; });
  return Entries;
}

// Only a single strong kernel definition among matching private definitions
// can displace the first entry. Never infer linkage from the display name.
va_t unnumberedEntry(const BinaryImage &Img, llvm::StringRef Name,
                     llvm::ArrayRef<SharedEntry> Group) {
  const va_t First = Group.front().Addr;
  if (Group.size() == 1 || !Img.AArch64LinuxKernel ||
      !Img.AArch64LinuxKernel->EmbeddedTextNames ||
      !Img.BytePatchRanges.empty())
    return First;
  const auto &Kernel = *Img.AArch64LinuxKernel;
  const auto &Names = *Kernel.EmbeddedTextNames;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  std::optional<va_t> Public;
  for (const auto &E : Group) {
    if (Img.Symbols[E.Symbol].Origin != NameOrigin::Stated)
      return First;
    const auto It = llvm::lower_bound(Starts, E.Addr);
    if (It == Starts.end() || *It != E.Addr)
      return First;
    const size_t Index = It - Starts.begin();
    if (Names.localDefinition(Index, Name))
      continue;
    if (Public ||
        !Names.anyName(Index, [&](llvm::StringRef Label, bool Global) {
          return Global && Label == Name;
        }))
      return First;
    Public = E.Addr;
  }
  return Public.value_or(First);
}

} // namespace

void BinaryImage::numberSharedFunctionNames() {
  SharedFunctionNames.clear();
  std::vector<SharedEntry> Entries = entriesOfRepeatedNames(*this);
  const auto NameOf = [&](const SharedEntry &E) -> llvm::StringRef {
    return Symbols[E.Symbol].Name;
  };
  // By name; of one name, those the program states first, each part in
  // address order.
  llvm::sort(Entries, [&](const SharedEntry &A, const SharedEntry &B) {
    if (const int Order = NameOf(A).compare(NameOf(B)))
      return Order < 0;
    return std::make_tuple(Symbols[A.Symbol].Origin < NameOrigin::Stated,
                           A.Addr) <
           std::make_tuple(Symbols[B.Symbol].Origin < NameOrigin::Stated,
                           B.Addr);
  });
  // The names that a number must not make again: only ones that end in one.
  llvm::DenseSet<llvm::StringRef> Held;
  bool HeldKnown = false;
  for (auto First = Entries.begin(); First != Entries.end();) {
    const llvm::StringRef Name = NameOf(*First);
    const auto Last =
        std::find_if(First, Entries.end(),
                     [&](const SharedEntry &E) { return NameOf(E) != Name; });
    if (std::next(First) != Last && !HeldKnown) {
      HeldKnown = true;
      for (const Symbol &Sym : Symbols)
        if (endsInNumber(Sym.Name))
          Held.insert(Sym.Name);
      for (const Export &Exp : Exports)
        if (endsInNumber(Exp.Name))
          Held.insert(Exp.Name);
    }
    const va_t Plain = unnumberedEntry(
        *this, Name, llvm::ArrayRef<SharedEntry>(&*First, Last - First));
    unsigned Number = 0;
    for (auto It = First; It != Last; ++It) {
      if (It->Addr == Plain)
        continue;
      std::string Listed;
      do
        Listed = (Name + "_" + llvm::Twine(Number++)).str();
      while (Held.contains(Listed));
      auto &Names = SharedFunctionNames[It->Addr];
      Names = {Name.str(), std::move(Listed)};
      Held.insert(Names.second);
    }
    First = Last;
  }
}

} // namespace neverd
