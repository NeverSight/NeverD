//===- OriginalImageSlotNotes.h - Relocations in original C storage -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The code entries and dynamic symbols a provider of original-image storage
/// binds for the objects a C unit reaches. Both C views describe the same
/// loaded bytes with the same relocation identities.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_ORIGINALIMAGESLOTNOTES_H
#define NEVERD_LIB_BACKEND_C_ORIGINALIMAGESLOTNOTES_H

#include "neverd/backend/Limits.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/DataSymbolBinding.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace neverd {

inline std::string originalImageCodeSlotsNote(const BinaryImage &Image,
                                              const DebugContext *Dbg,
                                              const std::set<va_t> &Taken,
                                              unsigned Word) {
  std::string Pairs;
  // Where the image's symbols start, in order, found once.
  std::vector<va_t> SymbolStarts;
  for (const va_t Address : Taken) {
    // An object the debug information sizes, starting there. An object it
    // does not size reaches the next symbol of its section, at most
    // kLLVMCImageObjectCodeSlotWords words: Rust's vtables are anonymous
    // constants, which Mach-O names by no symbol (`l_anon`), and a payload's
    // vtable that `panic_with_hook` calls through held the storage's copy of
    // each method. A slot of what follows holds its own function too.
    va_t End = 0;
    if (const auto Object =
            Dbg ? Dbg->resolveDataObject(Address) : std::nullopt;
        Object && Object->Addr == Address && Object->Size)
      End = Address + Object->Size;
    else if (const Section *Holder = Image.getSectionFor(Address)) {
      End = std::min<va_t>(
          Holder->VA + Holder->Size,
          Address +
              va_t{Word} * limits::backend::kLLVMCImageObjectCodeSlotWords);
      if (SymbolStarts.empty()) {
        for (const Symbol &Sym : Image.Symbols)
          SymbolStarts.push_back(Sym.Addr);
        llvm::sort(SymbolStarts);
      }
      if (const auto Next = std::upper_bound(SymbolStarts.begin(),
                                             SymbolStarts.end(), Address);
          Next != SymbolStarts.end() && *Next < End)
        End = *Next;
    }
    for (auto Slot = Image.CodePtrRelocSlots.lower_bound(Address);
         Slot != Image.CodePtrRelocSlots.end() && *Slot + Word <= End; ++Slot) {
      const auto Target = normalizedRelocatedCodeTarget(Image, *Slot);
      const Symbol *Function = Target ? Image.findSymbolAt(*Target) : nullptr;
      if (!Function || !Function->IsFunc || Function->Name.empty() ||
          Function->Name.find_first_of(" */") != std::string::npos)
        continue;
      Pairs += " 0x" + llvm::utohexstr(*Slot) + "=" + Function->Name;
    }
  }
  return Pairs.empty() ? std::string()
                       : "/* neverd.image-code:" + Pairs + " */\n";
}

inline std::string
originalImageDataSlotsNote(const std::map<va_t, DataSymbolBinding> &Bindings,
                           const std::set<va_t> &Taken) {
  if (Taken.empty())
    return {};
  std::string Pairs;
  for (const auto &[Slot, Binding] : Bindings) {
    if (!Taken.count(Slot) || Binding.Name.empty() ||
        Binding.Name.find_first_of(" */=+-:") != std::string::npos)
      continue;
    Pairs += " 0x" + llvm::utohexstr(Slot) + "=" +
             (Binding.Weak ? "weak:" : "") + Binding.Name;
    if (Binding.Addend)
      Pairs += (Binding.Addend < 0 ? "-0x" : "+0x") +
               llvm::utohexstr(Binding.Addend < 0
                                   ? uint64_t{0} - uint64_t(Binding.Addend)
                                   : uint64_t(Binding.Addend));
  }
  return Pairs.empty() ? std::string()
                       : "/* neverd.image-data:" + Pairs + " */\n";
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_ORIGINALIMAGESLOTNOTES_H
