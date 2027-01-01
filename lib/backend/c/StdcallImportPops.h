//===- StdcallImportPops.h - What i386 stdcall imports pop -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_BACKEND_C_STDCALLIMPORTPOPS_H
#define NEVERD_BACKEND_C_STDCALLIMPORTPOPS_H

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/libc/LibCFixedIntegerArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/Support/MathExtras.h"

#include <map>
#include <optional>
#include <string>

namespace neverd::c_library {

/// A PE import name has no stack size. The import library still names
/// both its i386 jump thunk and the pointer it calls with the @N suffix.
/// Only a complete fixed API prototype supplies that number.
inline std::optional<unsigned> win32ImportBytes(const BinaryImage &Image,
                                                const Import &Imp,
                                                const DebugContext *Debug) {
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.IsRelocatable || Imp.IsDelayImport || !Imp.IATAddr ||
      Imp.Name.empty() || Imp.Name.find('@') != std::string::npos)
    return std::nullopt;
  if (const auto *P = libc::libcPrototype(Imp.Name, Image.Format))
    return libc::i386WinapiStackBytes(*P);
  if (!Debug)
    return std::nullopt;
  // Windows headers also declare APIs outside the C runtime catalog.
  // Use the same physical argument placement as call recovery: a 64-bit
  // integer takes two stack slots, even in a two-parameter prototype.
  const auto Decl = Debug->resolvePrototypeABI(Imp.Name);
  if (!Decl || Decl->CallConv != DebugCallConv::Stdcall)
    return std::nullopt;
  const auto Args =
      libc::fixedIntegerCallArguments(*Decl, Image.Arch, Image.Format);
  if (!Args)
    return std::nullopt;
  if (Args->Parameters.empty())
    return 0;
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.Format);
  const auto &Last = Args->Parameters.back();
  if (Last.Kind != SourceABICarrierKind::Stack || !Layout.SlotBytes ||
      Last.StackOffset < Layout.EntryStackBase)
    return std::nullopt;
  return static_cast<unsigned>(Last.StackOffset - Layout.EntryStackBase +
                               llvm::alignTo(Last.Bytes, Layout.SlotBytes));
}

/// Bytes popped, by the name a routine is imported by.
using ImportPops = std::map<std::string, std::optional<unsigned>, std::less<>>;

/// The bytes each i386 stdcall routine \p Img imports pops, by the name it
/// is imported by: its import library's thunk and slot spell them
/// (`_Validate@8`, `__imp__Validate@8`), as the call analysis reads them for
/// an import no declaration types.  None where two of its names disagree.
/// A routine whose calls C compiled from the output makes must be declared
/// stdcall with as many parameters, or the stack would lose its arguments
/// twice.
inline ImportPops stdcallImportPops(const BinaryImage &Img) {
  ImportPops Pops;
  const BinaryFormat Format = Img.abiFormat();
  // Most images' names carry no argument bytes: nothing to read in them.
  if (!stdcallNamesCarryArgumentBytes(Format, Img.Arch))
    return Pops;
  for (const Symbol &Sym : Img.Symbols)
    if (const std::optional<unsigned> Bytes =
            stdcallArgumentBytes(Sym.Name, Format, Img.Arch)) {
      const auto [Entry, Added] = Pops.emplace(
          importNameOfSymbol(Sym.Name, Format, Img.Arch).str(), Bytes);
      if (!Added && Entry->second != Bytes)
        Entry->second.reset();
    }
  return Pops;
}

} // namespace neverd::c_library

#endif // NEVERD_BACKEND_C_STDCALLIMPORTPOPS_H
