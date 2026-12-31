//===- ELFLinkNames.h - Omitted ELF code -----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Link omitted routines by their image identity across both C backends.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_ELFLINKNAMES_H
#define NEVERD_LIB_BACKEND_ELFLINKNAMES_H

#include "neverd/ir/low/ImportCallee.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringExtras.h"

#include <optional>
#include <string>

namespace neverd {

/// A code constant owned by an assembly label rather than its text
/// section. The x86 Linux loader authenticates the individual relocation;
/// looking up the label by its numeric value alone would rebase literals.
inline const Symbol *linkedAssemblyLabel(const BinaryImage *Image, va_t Address,
                                         va_t Owner) {
  if (!Image || !Image->X86LinuxSites || Owner != Address)
    return nullptr;
  return Image->X86LinuxSites->assemblyLabel(*Image, Address);
}

/// A flat arm64 Linux Image retains the linked kernel's file-local names
/// in kallsyms. The raw loader alone is not evidence of ELF symbol rules.
inline bool hasELFLinkNames(const BinaryImage &Image) {
  return Image.isELF() ||
         (Image.Format == BinaryFormat::Raw && Image.AArch64LinuxKernel);
}

/// A file-local routine and another file's function or object may have the
/// same spelling. Resolve the ELF link name, not just the source identifier:
/// a callback store and a direct call must refer to the same omitted entry.
/// Index the image once on first use, borrowing its immutable symbol names.
inline void
qualifyELFLinkName(std::optional<llvm::DenseMap<llvm::StringRef, va_t>> &Owners,
                   const BinaryImage &Image, va_t Entry, std::string &Name,
                   llvm::StringRef LocalName = {}) {
  if (!hasELFLinkNames(Image) || Name.empty() || Entry == InvalidVA)
    return;
  // A listing ordinal is not an object symbol. Use the same symbol for
  // the first definition and its numbered peers before checking ownership.
  if (const auto It = Image.SharedFunctionNames.find(Entry);
      It != Image.SharedFunctionNames.end() && Name == It->second.second)
    Name = It->second.first;
  if (!Owners) {
    auto &Index = Owners.emplace();
    Index.reserve(Image.Symbols.size());
    for (const Symbol &Sym : Image.Symbols) {
      if (Sym.IsSection || Sym.Name.empty())
        continue;
      const auto [It, Added] = Index.try_emplace(Sym.Name, Sym.Addr);
      if (!Added && It->second != Sym.Addr)
        It->second = InvalidVA;
    }
  }
  const auto Taken = [&] {
    const auto It = Owners->find(Name);
    return It != Owners->end() && It->second != Entry;
  };
  // A resolved call through a loader-bound cell carries the address of
  // the cell, not the function symbol. It is not a second definition.
  if ((LocalName.empty() && !Taken()) || Image.findImportAt(Entry) ||
      importCalleeName(Image, Entry) == Name)
    return;
  if (!LocalName.empty())
    Name = LocalName.str();
  const std::string Suffix = "_" + llvm::utohexstr(Entry);
  do {
    Name += Suffix;
  } while (Taken());
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_ELFLINKNAMES_H
