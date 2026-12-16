//===- ItaniumRTTI.cpp - Classes from Itanium C++ ABI type information ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A typeinfo object of a class starts with a pointer two words into the
/// virtual table of the __cxxabiv1 class that describes its kind, then the
/// address of its mangled name. One with a single public non-virtual base at
/// offset 0 (__si_class_type_info) follows with the base's typeinfo; one
/// with other bases (__vmi_class_type_info) with 32-bit flags and count,
/// then each base's typeinfo and offset flags: the offset in the bits above
/// the low eight, a virtual base in bit 0 and a public one in bit 1. A
/// virtual table holds the offset to the top of the object, the class's
/// typeinfo and its function slots; a virtual table pointer points to the
/// first slot.
//===----------------------------------------------------------------------===//

#include "CxxRTTI.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Demangle/Demangle.h"

#include <algorithm>
#include <iterator>
#include <map>

namespace neverd::cxx_rtti {
namespace {

enum class Kind : uint8_t { Plain, Single, Multiple };

// The ABI's class type information classes' virtual tables, by kind.
constexpr llvm::StringRef KindTables[] = {
    "_ZTVN10__cxxabiv117__class_type_infoE",
    "_ZTVN10__cxxabiv120__si_class_type_infoE",
    "_ZTVN10__cxxabiv121__vmi_class_type_infoE"};

Kind kindOf(llvm::StringRef Table) {
  return Kind(llvm::find(KindTables, Table) - std::begin(KindTables));
}

/// The type a typeinfo name spells: `7Counter` is Counter.
std::string typeNamed(llvm::StringRef Mangled) {
  const std::string Text = llvm::demangle(("_ZTS" + Mangled).str());
  llvm::StringRef Type(Text);
  return Type.consume_front("typeinfo name for ") ? Type.str() : Mangled.str();
}

/// The class a typeinfo symbol is of: `_ZTI4Base` is Base's.
std::string classOfTypeInfo(llvm::StringRef Symbol) {
  const std::string Text = llvm::demangle(Symbol.str());
  llvm::StringRef Class(Text);
  return Class.consume_front("typeinfo for ") ? Class.str() : Symbol.str();
}

} // namespace

std::vector<CxxClass> itaniumClasses(const ImageWords &Words) {
  const BinaryImage &Image = Words.image();
  const unsigned P = Words.pointerBytes();
  // The typeinfo objects, by the class type information table each points
  // into: a relocation binds it in a position-independent image, and in
  // one linked with the ABI library a symbol defines the table.
  std::map<va_t, Kind> Infos;
  for (const auto &[At, Table] : Words.relocationsTo(KindTables))
    Infos.emplace(At, kindOf(Table));
  std::map<va_t, Kind> Points;
  for (const Symbol &S : Image.Symbols) {
    const llvm::StringRef Name =
        cNameOfSymbol(S.Name, Image.Format, Image.Arch);
    if (!S.IsFunc && !S.IsSection && llvm::is_contained(KindTables, Name) &&
        S.Addr && S.Addr <= InvalidVA - 2 * P)
      Points.emplace(S.Addr + 2 * P, kindOf(Name));
  }
  if (!Points.empty())
    Words.forEachDataWord([&](va_t At, va_t Value) {
      if (const auto It = Points.find(Value); It != Points.end())
        Infos.emplace(At, It->second);
    });

  std::map<va_t, CxxClass> Classes;
  // Where the typeinfo objects lie: a base's typeinfo in one is no table.
  std::map<va_t, va_t> Extents;
  const auto BaseAt = [&](va_t At, int64_t OffsetFlags,
                          bool Flags) -> std::optional<CxxBaseClass> {
    const auto Pointer = Words.pointerAt(At);
    if (!Pointer)
      return std::nullopt;
    CxxBaseClass Base;
    if (Infos.count(*Pointer))
      Base.TypeInfo = *Pointer;
    else if (const llvm::StringRef Symbol = Words.symbolAt(At);
             Symbol.starts_with("_ZTI"))
      Base.Name = classOfTypeInfo(Symbol);
    else
      return std::nullopt;
    if (Flags) {
      Base.Offset = OffsetFlags >> 8;
      Base.Virtual = OffsetFlags & 1;
      Base.Public = OffsetFlags & 2;
    }
    return Base;
  };
  for (const auto &[Info, Which] : Infos) {
    const auto NameAt = Words.pointerAt(Info + P);
    const auto Mangled =
        NameAt ? Words.textAt(*NameAt, limits::loader::kMaxCxxTypeNameBytes)
               : std::nullopt;
    if (!Mangled || Mangled->empty())
      continue;
    CxxClass Class;
    Class.ABI = CxxRTTIABI::Itanium;
    Class.TypeInfo = Info;
    Class.MangledName = *Mangled;
    Class.Name = typeNamed(*Mangled);
    va_t End = Info + 2 * P;
    if (Which == Kind::Single) {
      if (auto Base = BaseAt(Info + 2 * P, 0, false))
        Class.Bases.push_back(std::move(*Base));
      End += P;
    } else if (Which == Kind::Multiple) {
      const auto Count = Words.unsignedAt(Info + 2 * P + 4, 4);
      if (!Count || *Count > limits::loader::kMaxCxxBaseClasses)
        continue;
      const va_t First = Info + 2 * P + 8;
      for (uint64_t I = 0; I < *Count; ++I) {
        const va_t Entry = First + I * 2 * P;
        const auto OffsetFlags = Words.signedAt(Entry + P, P);
        if (!OffsetFlags)
          break;
        if (auto Base = BaseAt(Entry, *OffsetFlags, true))
          Class.Bases.push_back(std::move(*Base));
      }
      End = First + *Count * 2 * P;
    }
    Extents.emplace(Info, End);
    Classes.emplace(Info, std::move(Class));
  }
  for (auto &[Info, Class] : Classes)
    for (CxxBaseClass &Base : Class.Bases)
      if (Base.TypeInfo)
        if (const auto It = Classes.find(Base.TypeInfo); It != Classes.end())
          Base.Name = It->second.Name;

  // The tables: a word holding a class's typeinfo, after the offset to the
  // top of the object (none above it), before at least one function slot.
  struct Candidate {
    va_t At;
    CxxClass *Class;
    int64_t Top;
  };
  std::vector<Candidate> Candidates;
  Words.forEachDataWord([&](va_t At, va_t Value) {
    const auto It = Classes.find(Value);
    if (It == Classes.end() || At < P)
      return;
    if (const auto Owner = Extents.upper_bound(At);
        Owner != Extents.begin() && At < std::prev(Owner)->second)
      return;
    const auto Top = Words.signedAt(At - P, P);
    if (!Top || *Top > 0 || *Top < -limits::loader::kMaxCxxObjectOffset)
      return;
    Candidates.push_back({At, &It->second, *Top});
  });
  llvm::sort(Candidates, [](const Candidate &A, const Candidate &B) {
    return A.At < B.At;
  });
  for (size_t I = 0; I < Candidates.size(); ++I) {
    const Candidate &C = Candidates[I];
    // A table ends before the next one, and before a typeinfo object.
    va_t Stop =
        I + 1 < Candidates.size() ? Candidates[I + 1].At - P : InvalidVA;
    if (const auto Next = Extents.upper_bound(C.At); Next != Extents.end())
      Stop = std::min(Stop, Next->first);
    std::vector<CxxVirtualSlot> Slots = Words.slotsFrom(C.At + P, Stop);
    if (!Slots.empty())
      C.Class->VirtualTables.push_back(
          CxxVirtualTable{C.At + P, -C.Top, std::move(Slots)});
  }

  std::vector<CxxClass> Result;
  Result.reserve(Classes.size());
  for (auto &[Info, Class] : Classes)
    Result.push_back(std::move(Class));
  return Result;
}

} // namespace neverd::cxx_rtti
