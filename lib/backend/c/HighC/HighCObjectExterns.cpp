//===- HighCObjectExterns.cpp - An object's undefined data symbols -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A relocatable object reads and writes data another module defines through
/// the addresses ObjectExterns gives its undefined symbols.  The unit
/// declares each such symbol it reaches as bytes the linker binds by the
/// symbol, prints each address in its storage as `&neverd_data_X[offset]`,
/// and defines nothing there: the storage is the other module's.
//===----------------------------------------------------------------------===//

#include "../LinkedObjects.h"
#include "HighCWriter.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include <algorithm>

namespace neverd {

std::optional<std::pair<const BinaryImage::ObjectExternData *, uint64_t>>
declaredObjectExternAt(const BinaryImage &Img, va_t Addr) {
  const auto Extern = Img.objectExternDataAt(Addr);
  if (!Extern)
    return std::nullopt;
  if (Extern->second == 0 && libc::headerOfDataObject(cNameOfSymbol(
                                 Extern->first->Name, Img.Format, Img.Arch)))
    return std::nullopt;
  return Extern;
}

std::optional<std::pair<va_t, uint64_t>>
HighCWriter::linkedObjectAt(va_t Addr) const {
  if (!Opts.Image || Opts.WholeProgram)
    return std::nullopt;
  const auto *Object = linkedObjectHolding(
      *Opts.Image, linkedObjects(*Opts.Image, Opts, OwnLinkedObjects), Addr);
  if (!Object)
    return std::nullopt;
  return std::pair(Object->first, Addr - Object->first);
}

void HighCWriter::noteObjectExternAddress(va_t Addr) {
  if (!Opts.Image)
    return;
  if (const auto Extern = declaredObjectExternAt(*Opts.Image, Addr))
    ReachedObjectExterns.insert(Addr - Extern->second);
  else if (const auto Linked = linkedObjectAt(Addr))
    ReachedLinkedObjects.insert(Linked->first);
}

std::string HighCWriter::externalDataIdentifier(const std::string &Symbol) {
  if (const auto It = ExternalDataNames.find(Symbol);
      It != ExternalDataNames.end())
    return It->second;
  const auto Identifier = GlobalIdentifierAllocator.allocate(
      "neverd_data_" + Symbol, "neverd_data");
  ExternalDataNames.emplace(Symbol, Identifier);
  return Identifier;
}

void HighCWriter::addObjectExternBackings() {
  if (!Opts.Image)
    return;
  const auto Add = [&](va_t Slot, const std::string &Name, uint64_t Bytes) {
    ImageBacking Backing{
        Slot, Slot + Bytes, externalDataIdentifier(Name), {}, {}};
    Backing.External = true;
    ImageBackings.insert(
        std::upper_bound(ImageBackings.begin(), ImageBackings.end(),
                         Backing.Base,
                         [](va_t Base, const ImageBacking &Other) {
                           return Base < Other.Base;
                         }),
        std::move(Backing));
  };
  for (va_t Slot : ReachedObjectExterns) {
    const auto &Extern = Opts.Image->ObjectExternDataSymbols.at(Slot);
    Add(Slot, Extern.Name, Extern.Bytes);
  }
  for (va_t Base : ReachedLinkedObjects) {
    const LinkedDataObject &Object =
        linkedObjects(*Opts.Image, Opts, OwnLinkedObjects).at(Base);
    Add(Base, Object.Name, Object.Bytes);
  }
}

void HighCWriter::writeObjectExternDeclarations() {
  if (!Opts.Image)
    return;
  // An untyped byte alias binds the linker's symbol without inventing a
  // source type or colliding with a header's declaration of the name.
  const auto Declare = [&](const std::string &Name) {
    OS << "extern unsigned char " << ExternalDataNames.at(Name)
       << "[] __asm__(\"";
    OS.write_escaped(Name);
    OS << "\");\n";
  };
  if (const auto &Sites = Opts.Image->X86LinuxSites)
    for (const auto &[Key, Name] : Sites->SectionLabels)
      if (ExternalDataNames.contains(Name))
        Declare(Name);
  for (const auto &[Addr, Label] : TextLabels)
    Declare(Label);
  if (const auto &Kernel = Opts.Image->AArch64LinuxKernel)
    for (const auto &[Page, Address] : Kernel->LinkerAddresses)
      if (!Address.Addend && ExternalDataNames.contains(Address.Name))
        Declare(Address.Name);
  for (va_t Slot : ReachedObjectExterns)
    Declare(Opts.Image->ObjectExternDataSymbols.at(Slot).Name);
  for (va_t Base : ReachedLinkedObjects)
    Declare(linkedObjects(*Opts.Image, Opts, OwnLinkedObjects).at(Base).Name);
}

} // namespace neverd
