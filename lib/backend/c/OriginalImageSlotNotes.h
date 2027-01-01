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
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// A named internal label can initialize a word without being callable.
inline bool mayHaveAssemblyInitializers(const BinaryImage &Image) {
  return Image.Arch == Arch::X86 && Image.X86LinuxSites &&
         !Image.X86LinuxSites->AssemblyLabels.empty() &&
         !Image.X86LinuxSites->CallbackInitializers.empty();
}

/// Complete code slots covered by the selected objects, in address order.
inline llvm::SmallVector<std::pair<va_t, va_t>>
originalImageCodeSlotTargets(const BinaryImage &Image, const DebugContext *Dbg,
                             const std::set<va_t> &Taken, unsigned Word) {
  llvm::SmallVector<std::pair<va_t, va_t>> Slots;
  // Taken is ordered. Overlapping ranges of an object must describe each
  // slot once. A partial word at the end may still fit in the next range.
  auto Slot = Image.CodePtrRelocSlots.begin();
  const va_t Reach =
      va_t{Word} * limits::backend::kLLVMCImageObjectCodeSlotWords;
  std::optional<std::vector<va_t>> SymbolStarts;
  for (const va_t Address : Taken) {
    if (Slot != Image.CodePtrRelocSlots.end() && *Slot < Address)
      Slot = Image.CodePtrRelocSlots.lower_bound(Address);
    if (Slot == Image.CodePtrRelocSlots.end())
      break;
    // An object the debug information sizes, starting there. An object it
    // does not size reaches the next symbol of its section, at most
    // kLLVMCImageObjectCodeSlotWords words: Rust's vtables are anonymous
    // constants, which Mach-O names by no symbol (`l_anon`), and a payload's
    // vtable that `panic_with_hook` calls through held the storage's copy of
    // each method. A slot of what follows holds its own function too.
    // Compare distances, not exclusive ends: a final complete slot
    // can reach the last byte of the address space.
    const auto Fits = [&](uint64_t Bytes) {
      return Slot != Image.CodePtrRelocSlots.end() && Bytes >= Word &&
             *Slot - Address <= Bytes - Word;
    };
    uint64_t Bytes = 0;
    if (const auto Object =
            Dbg ? Dbg->resolveDataObject(Address) : std::nullopt;
        Object && Object->Addr == Address && Object->Size)
      Bytes = Object->Size;
    else if (const Section *Holder = Image.getSectionFor(Address)) {
      Bytes = std::min<va_t>(Holder->Size - (Address - Holder->VA), Reach);
      // The next symbol can only shorten this range. Avoid collecting and
      // sorting every symbol when even the first code slot cannot fit.
      // A later range may still cover that same slot.
      if (!Fits(Bytes))
        continue;
      if (!SymbolStarts) {
        // A remaining object can start no later than the last address
        // taken or the last slot it can cover. Only symbols above Address
        // and within reach can shorten such a range. Compare distances
        // to avoid overflowing at the top of the image.
        const va_t Last =
            std::min(*Taken.rbegin(), *Image.CodePtrRelocSlots.rbegin());
        auto &Starts = SymbolStarts.emplace();
        for (const Symbol &Sym : Image.Symbols)
          if (Sym.Addr > Address &&
              (Sym.Addr <= Last || Sym.Addr - Last < Reach))
            Starts.push_back(Sym.Addr);
        llvm::sort(Starts);
      }
      if (const auto Next = llvm::upper_bound(*SymbolStarts, Address);
          Next != SymbolStarts->end())
        Bytes = std::min(Bytes, *Next - Address);
    }
    for (; Fits(Bytes); ++Slot)
      if (const auto Target = normalizedRelocatedCodeTarget(Image, *Slot))
        Slots.emplace_back(*Slot, *Target);
  }
  return Slots;
}

inline std::string originalImageCodeSlotsNote(
    const BinaryImage &Image, const DebugContext *Dbg,
    const std::set<va_t> &Taken, unsigned Word,
    const std::map<va_t, std::string> &Definitions = {}) {
  const auto Slots = originalImageCodeSlotTargets(Image, Dbg, Taken, Word);
  const bool HasLabels = mayHaveAssemblyInitializers(Image);
  if (Slots.empty() && !HasLabels)
    return {};

  // Resolve just the targets without definitions in one pass. Preserve
  // findSymbolAt's first non-section symbol even when it is not a function.
  std::map<va_t, const Symbol *> First;
  for (const auto &[Address, Target] : Slots)
    if (!Definitions.count(Target))
      First.try_emplace(Target, nullptr);
  if (First.size() == 1) {
    auto &[Target, Match] = *First.begin();
    Match = Image.findSymbolAt(Target);
  } else if (!First.empty()) {
    const va_t Low = First.begin()->first, High = First.rbegin()->first;
    size_t Remaining = First.size();
    for (const Symbol &Sym : Image.Symbols) {
      if (Sym.Addr < Low || Sym.Addr > High || Sym.IsSection)
        continue;
      auto It = First.find(Sym.Addr);
      if (It == First.end() || It->second)
        continue;
      It->second = &Sym;
      if (--Remaining == 0)
        break;
    }
  }

  std::string Pairs;
  const auto Add = [&](va_t Slot, const std::string &Name) {
    if (!Name.empty() && Name.find_first_of(" */") == std::string::npos)
      Pairs += " 0x" + llvm::utohexstr(Slot) + "=" + Name;
  };
  // An i386 assembler exit label has a link identity but no independent
  // function extent. The loader only admits these at the start of a
  // stated object. Do not seed function discovery from the initial slot.
  if (HasLabels)
    for (const auto Address : Taken)
      if (Image.X86LinuxSites->CallbackInitializers.count(Address) &&
          !Image.CodePtrRelocSlots.count(Address))
        if (const auto *Bytes = Image.readVA(Address, 4))
          if (const auto *Label = Image.X86LinuxSites->assemblyLabel(
                  Image, llvm::support::endian::read32le(Bytes)))
            Add(Address, Label->Name);
  for (const auto &[Address, Target] : Slots) {
    const std::string *Name = nullptr;
    if (const auto It = Definitions.find(Target); It != Definitions.end())
      Name = &It->second;
    else if (const Symbol *Function = First.at(Target);
             Function && Function->IsFunc)
      Name = &Function->Name;
    if (Name)
      Add(Address, *Name);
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
