//===- CxxClasses.cpp - C++ classes from run-time type information -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the image as run-time type information lays it out, and recover the
/// classes of the ABI its format uses.
//===----------------------------------------------------------------------===//

#include "CxxRTTI.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd {
namespace cxx_rtti {

ImageWords::ImageWords(const BinaryImage &Image,
                       const std::set<va_t> *ObjectStarts)
    : Image(Image), PointerBytes(Image.getPointerSize()),
      Little(archLittleEndian(Image.Arch)) {
  if (ObjectStarts)
    Starts = *ObjectStarts;
  for (const Symbol &S : Image.Symbols)
    if (!S.IsFunc && !S.IsSection && S.Addr && Image.isDataAddress(S.Addr))
      Starts.insert(S.Addr);
  for (const ExactDataObjectExtent &Object : Image.ExactDataObjects)
    Starts.insert(Object.Base);
  // A relocatable object's relocations are section-relative.
  if (Image.IsRelocatable)
    return;
  const auto Bind = [&](va_t At, llvm::StringRef Symbol) {
    Relocated.insert(At);
    if (!Symbol.empty())
      Bound.emplace(At, cNameOfSymbol(Symbol, Image.Format, Image.Arch));
  };
  for (const RelocationEntry &Relocation : Image.Relocations)
    Bind(Relocation.Address, Relocation.SymbolName);
  for (const auto &[At, Slot] : Image.DyldBindSlots)
    Bind(At, Slot.Name);
  for (const BaseRelocation &Relocation : Image.BaseRelocations)
    Relocated.insert(Relocation.Address);
  for (const auto *Slots :
       {&Image.CodePtrRelocSlots, &Image.DataPtrRelocSlots,
        &Image.RelDataPtrRelocSlots, &Image.RelCodeRelocSlots})
    Relocated.insert(Slots->begin(), Slots->end());
  for (const auto &[At, Pointer] : Image.MachOAuthenticatedPointers)
    Relocated.insert(At);
}

std::optional<uint64_t> ImageWords::unsignedAt(va_t At, unsigned Bytes) const {
  if (Bytes != 2 && Bytes != 4 && Bytes != 8)
    return std::nullopt;
  const uint8_t *Data = Image.readVA(At, Bytes);
  if (!Data)
    return std::nullopt;
  uint64_t Value = 0;
  for (unsigned I = 0; I < Bytes; ++I)
    Value |= uint64_t(Data[Little ? I : Bytes - 1 - I]) << (8 * I);
  return Value;
}

std::optional<int64_t> ImageWords::signedAt(va_t At, unsigned Bytes) const {
  const auto Value = unsignedAt(At, Bytes);
  if (!Value)
    return std::nullopt;
  const unsigned Shift = 64 - 8 * Bytes;
  return int64_t(*Value << Shift) >> Shift;
}

std::optional<std::string> ImageWords::textAt(va_t At, size_t Max) const {
  std::string Text;
  for (size_t I = 0; I <= Max; ++I) {
    const uint8_t *Byte = Image.readVA(At + I, 1);
    if (!Byte)
      return std::nullopt;
    if (!*Byte)
      return Text;
    Text += char(*Byte);
  }
  return std::nullopt;
}

llvm::StringRef ImageWords::symbolAt(va_t At) const {
  const auto It = Bound.find(At);
  return It == Bound.end() ? llvm::StringRef() : It->second;
}

std::vector<std::pair<va_t, llvm::StringRef>>
ImageWords::relocationsTo(llvm::ArrayRef<llvm::StringRef> Symbols) const {
  std::vector<std::pair<va_t, llvm::StringRef>> Found;
  for (const auto &[At, Symbol] : Bound)
    if (llvm::is_contained(Symbols, Symbol))
      Found.emplace_back(At, Symbol);
  return Found;
}

std::optional<CxxVirtualSlot> ImageWords::slotAt(va_t At) const {
  const auto Value = pointerAt(At);
  if (!Value)
    return std::nullopt;
  const llvm::StringRef Symbol = symbolAt(At);
  // A function this image holds: relocated where the image is relocated,
  // as every slot of a position-independent image is.
  if (*Value && (Relocated.count(At) || Relocated.empty()) &&
      Image.hasExecutableCodeOwnerAt(*Value))
    return CxxVirtualSlot{normalizeCodeAddress(*Value, Image.Arch, Image.Mode),
                          Symbol.str()};
  // One in another module, as __cxa_pure_virtual or an imported override.
  // The Itanium ABI's tables, typeinfo objects and their names are data:
  // a word bound to one starts what follows a table.
  if (!Symbol.empty() &&
      !llvm::any_of(
          llvm::ArrayRef<llvm::StringRef>{"_ZTV", "_ZTI", "_ZTS", "_ZTT",
                                          "_ZTC"},
          [&](llvm::StringRef Data) { return Symbol.starts_with(Data); }))
    return CxxVirtualSlot{0, Symbol.str()};
  return std::nullopt;
}

std::vector<CxxVirtualSlot> ImageWords::slotsFrom(va_t First, va_t Stop) const {
  std::vector<CxxVirtualSlot> Slots;
  for (va_t At = First;
       At < Stop && Slots.size() < limits::loader::kMaxCxxVirtualSlots &&
       (At == First || !Starts.count(At));
       At += PointerBytes) {
    auto Slot = slotAt(At);
    if (!Slot)
      break;
    Slots.push_back(std::move(*Slot));
  }
  return Slots;
}

} // namespace cxx_rtti

std::vector<CxxClass> recoverCxxClasses(const BinaryImage &Image,
                                        const std::set<va_t> *ObjectStarts) {
  const cxx_rtti::ImageWords Words(Image, ObjectStarts);
  if (Words.pointerBytes() != 4 && Words.pointerBytes() != 8)
    return {};
  // Each format's C++ compilers use one ABI: Windows' Microsoft, the
  // others Itanium (MinGW's Itanium classes on Windows are not read).
  std::vector<CxxClass> Classes = Image.Format == BinaryFormat::COFF
                                      ? cxx_rtti::microsoftClasses(Words)
                                      : cxx_rtti::itaniumClasses(Words);
  llvm::sort(Classes, [](const CxxClass &A, const CxxClass &B) {
    return A.TypeInfo < B.TypeInfo;
  });
  return Classes;
}

} // namespace neverd
