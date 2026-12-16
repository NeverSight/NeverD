//===- MicrosoftRTTI.cpp - Classes from Microsoft C++ type information ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The word before a virtual table's first slot points to a complete object
/// locator: a signature, the offset of the subobject that points to the
/// table, the constructor displacement offset, then the class's type
/// descriptor and class hierarchy descriptor. With signature 1, as 64-bit
/// images use, those are image-relative and the locator ends with its own
/// address; with signature 0 they are addresses. A type descriptor holds
/// type_info's virtual table, a spare word and the decorated name
/// `.?AV<name>@@`; a hierarchy descriptor a signature, attributes, the count
/// of its base class array, and the array, whose descriptors give each
/// base's type descriptor, the count of bases it contains, its member
/// displacement, its virtual base table displacement (-1 for a base that is
/// not virtual) and the displacement within that table, and attributes. The
/// first descriptor is the class's own.
//===----------------------------------------------------------------------===//

#include "CxxRTTI.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Demangle/Demangle.h"

#include <cstdlib>
#include <map>
#include <optional>

namespace neverd::cxx_rtti {
namespace {

struct Locator {
  int64_t Offset = 0;
  va_t Descriptor = 0;
  va_t Hierarchy = 0;
};

/// The type a type descriptor's name decorates: `.?AVInner@Outer@@` is
/// Outer::Inner.
std::optional<std::string> typeDecorated(llvm::StringRef Decorated) {
  if (!Decorated.starts_with(".?A") || !Decorated.ends_with("@"))
    return std::nullopt;
  std::string Text = "??_R0" + Decorated.drop_front().str() + "@8";
  char *Demangled = llvm::microsoftDemangle(Text, nullptr, nullptr);
  if (!Demangled)
    return Decorated.str();
  llvm::StringRef Type(Demangled);
  Type.consume_back(" `RTTI Type Descriptor'");
  for (llvm::StringRef Key : {"class ", "struct ", "union ", "enum "})
    if (Type.consume_front(Key))
      break;
  std::string Result = Type.str();
  std::free(Demangled);
  return Result;
}

} // namespace

std::vector<CxxClass> microsoftClasses(const ImageWords &Words) {
  const BinaryImage &Image = Words.image();
  const unsigned P = Words.pointerBytes();
  const bool Relative = P == 8;
  // A 32-bit field naming an address: image-relative in 64-bit images.
  const auto AddressAt = [&](va_t At) -> std::optional<va_t> {
    const auto Value = Words.unsignedAt(At, 4);
    if (!Value || !*Value)
      return std::nullopt;
    const va_t Address = Relative ? Image.rvaToVA(*Value) : va_t(*Value);
    return Image.isDataAddress(Address) ? std::optional<va_t>(Address)
                                        : std::nullopt;
  };
  std::map<va_t, std::optional<std::pair<std::string, std::string>>> Names;
  // A type descriptor's decorated name and the type it names.
  const auto Described =
      [&](va_t Descriptor) -> const std::pair<std::string, std::string> * {
    auto [It, Fresh] = Names.try_emplace(Descriptor);
    if (Fresh) {
      const auto Decorated = Words.textAt(Descriptor + 2 * P,
                                          limits::loader::kMaxCxxTypeNameBytes);
      if (Decorated)
        if (auto Type = typeDecorated(*Decorated))
          It->second.emplace(*Decorated, std::move(*Type));
    }
    return It->second ? &*It->second : nullptr;
  };
  // Every locator: one is all its fields describe, and with signature 1
  // also where it says it is.
  std::map<va_t, Locator> Locators;
  const unsigned Bytes = Relative ? 24 : 20;
  for (const Section &S : Image.Sections) {
    if (S.isExecutable() || !S.isReadable() || S.isDebugInfo() ||
        S.Size < Bytes)
      continue;
    for (va_t At = (S.VA + 3) & ~va_t(3); At - S.VA <= S.Size - Bytes;
         At += 4) {
      const auto Signature = Words.unsignedAt(At, 4);
      if (!Signature || *Signature != (Relative ? 1u : 0u))
        continue;
      if (Relative) {
        const auto Self = Words.unsignedAt(At + 20, 4);
        if (!Self || Image.rvaToVA(*Self) != At)
          continue;
      }
      const auto Descriptor = AddressAt(At + 12);
      const auto Hierarchy = AddressAt(At + 16);
      const auto Offset = Words.unsignedAt(At + 4, 4);
      if (!Descriptor || !Hierarchy || !Offset || !Described(*Descriptor))
        continue;
      const auto HierarchySignature = Words.unsignedAt(*Hierarchy, 4);
      const auto Count = Words.unsignedAt(*Hierarchy + 8, 4);
      if (!HierarchySignature || *HierarchySignature || !Count || !*Count ||
          *Count > limits::loader::kMaxCxxBaseClasses ||
          !AddressAt(*Hierarchy + 12))
        continue;
      Locators.emplace(At, Locator{int64_t(*Offset), *Descriptor, *Hierarchy});
    }
  }

  std::map<va_t, CxxClass> Classes;
  for (const auto &[At, L] : Locators) {
    auto [It, Fresh] = Classes.try_emplace(L.Descriptor);
    if (!Fresh)
      continue;
    CxxClass &Class = It->second;
    const auto *Name = Described(L.Descriptor);
    Class.ABI = CxxRTTIABI::Microsoft;
    Class.TypeInfo = L.Descriptor;
    Class.MangledName = Name->first;
    Class.Name = Name->second;
    const auto Count = Words.unsignedAt(L.Hierarchy + 8, 4);
    const auto Array = AddressAt(L.Hierarchy + 12);
    // The first descriptor is the class's own.
    for (uint64_t I = 1; Count && Array && I < *Count; ++I) {
      const auto BaseAt = AddressAt(*Array + 4 * I);
      const auto Descriptor = BaseAt ? AddressAt(*BaseAt) : std::nullopt;
      const auto *BaseName = Descriptor ? Described(*Descriptor) : nullptr;
      const auto Member =
          BaseAt ? Words.signedAt(*BaseAt + 8, 4) : std::nullopt;
      const auto Table =
          BaseAt ? Words.signedAt(*BaseAt + 12, 4) : std::nullopt;
      const auto Attributes =
          BaseAt ? Words.unsignedAt(*BaseAt + 20, 4) : std::nullopt;
      if (!BaseName || !Member || !Table || !Attributes)
        break;
      CxxBaseClass Base;
      Base.Name = BaseName->second;
      Base.TypeInfo = *Descriptor;
      Base.Virtual = *Table >= 0;
      Base.Offset = Base.Virtual ? *Table : *Member;
      // A private or protected base, or one inside such a base.
      Base.Public = !(*Attributes & 0x4);
      Class.Bases.push_back(std::move(Base));
    }
  }

  // The tables: the word before the first slot points to a locator.
  Words.forEachDataWord([&](va_t At, va_t Value) {
    const auto L = Locators.find(Value);
    if (L == Locators.end())
      return;
    std::vector<CxxVirtualSlot> Slots = Words.slotsFrom(At + P, InvalidVA);
    if (Slots.empty())
      return;
    Classes[L->second.Descriptor].VirtualTables.push_back(
        CxxVirtualTable{At + P, L->second.Offset, std::move(Slots)});
  });

  std::vector<CxxClass> Result;
  Result.reserve(Classes.size());
  for (auto &[Descriptor, Class] : Classes) {
    llvm::sort(Class.VirtualTables,
               [](const CxxVirtualTable &A, const CxxVirtualTable &B) {
                 return A.Address < B.Address;
               });
    Result.push_back(std::move(Class));
  }
  return Result;
}

} // namespace neverd::cxx_rtti
