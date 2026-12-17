//===- GoInterfaceMethods.cpp - Go interface method names -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The methods each interface type of a Go module declares, read from the
/// runtime's type metadata (internal/abi): the interface each of the module's
/// itabs is for, and the types `typelinks` lists where the module data has
/// it.  A type is an internal/abi.Type, whose name is an offset from the
/// module's `types`; an interface type follows it with its package path and
/// its methods, each an internal/abi.Imethod whose name is such an offset
/// too.  Two layouts of the module data keep them (runtime.moduledata):
///
///   Go 1.18 on:  types etypes rodata gofunc textsectmap typelinks itablinks
///   later:       types typedesclen etypes itaboffset itabsize rodata gofunc
///                epclntab textsectmap
///
/// where the later one lays the itabs out one after another from `types`
/// plus `itaboffset`.  The funcdata base the decoder confirmed tells which:
/// `gofunc` is just before `textsectmap`, or one word further.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/Go/GoInterfaceMethods.h"

#include "GoRuntimeDetail.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"

#include <optional>

using namespace neverd;
using namespace neverd::go_loader::detail;

namespace {

// internal/abi.Type on a 64-bit target: its flags, its kind and its name, and
// its bytes, which an interface type's package path and methods follow.
constexpr unsigned kTypeFlagsOffset = 20;
constexpr unsigned kTypeKindOffset = 23;
constexpr unsigned kTypeNameOffset = 40;
constexpr unsigned kTypeBytes = 48;
constexpr unsigned kImethodBytes = 8;
constexpr uint8_t kKindMask = 0x1f;
constexpr uint8_t kKindInterface = 20;
/// The name of a type a pointer to it does not name also names that pointer,
/// with a `*` to drop (internal/abi.TFlagExtraStar).
constexpr uint8_t kFlagExtraStar = 1 << 1;
/// Where the fields are, in words from `textsectmap`, in each layout.
constexpr unsigned kSlicesTypesBefore = 4;
constexpr unsigned kSlicesTypesEndBefore = 3;
constexpr unsigned kSlicesTypeLinksAfter = 3;
constexpr unsigned kSlicesItabLinksAfter = 6;
constexpr unsigned kLaidOutTypesBefore = 8;
constexpr unsigned kLaidOutTypesEndBefore = 6;
constexpr unsigned kLaidOutItabOffsetBefore = 5;
constexpr unsigned kLaidOutItabSizeBefore = 4;
/// internal/abi.ITab: the interface, the type, the hash and its padding, and
/// a word of `fun` for each method, of which a type that does not implement
/// the interface has the first only, zero.
constexpr unsigned kItabFunOffset = 24;
/// The bytes a varint length takes at most.
constexpr unsigned kMaxVarintBytes = 10;

class TypeMetadata {
public:
  TypeMetadata(const ImageReader &R, va_t Types, va_t TypesEnd)
      : R(R), Types(Types), TypesEnd(TypesEnd) {}

  bool contains(va_t Address) const {
    return Address >= Types && Address < TypesEnd;
  }

  /// The name the internal/abi.Name at \p At holds: a flags byte, the
  /// length as a varint, then its bytes.
  std::optional<std::string> name(va_t At) const {
    uint64_t Length = 0;
    va_t Next = At + 1;
    for (unsigned I = 0;; ++I) {
      if (I == kMaxVarintBytes)
        return std::nullopt;
      const std::optional<uint8_t> Byte = R.u8(Next++);
      if (!Byte)
        return std::nullopt;
      Length |= uint64_t(*Byte & 0x7f) << (7 * I);
      if (!(*Byte & 0x80))
        break;
    }
    if (Length > limits::loader::kGoInterfaceMethodsMaxNameBytes)
      return std::nullopt;
    std::string Text;
    for (uint64_t I = 0; I < Length; ++I) {
      const std::optional<uint8_t> Byte = R.u8(Next + I);
      if (!Byte)
        return std::nullopt;
      Text.push_back(static_cast<char>(*Byte));
    }
    return Text;
  }

  /// The name at \p Offset from the module's types.
  std::optional<std::string> nameAt(int32_t Offset) const {
    if (Offset < 0 || !contains(Types + static_cast<uint64_t>(Offset)))
      return std::nullopt;
    return name(Types + static_cast<uint64_t>(Offset));
  }

  /// The number of methods the interface type at \p Type declares.
  std::optional<uint64_t> methodCount(va_t Type) const {
    return R.word(Type + kTypeBytes + 2 * R.pointerSize());
  }

  /// The interface type at \p Type, as its name and its methods' names.
  std::optional<std::pair<std::string, std::vector<std::string>>>
  interface(va_t Type) const {
    if (!contains(Type))
      return std::nullopt;
    const std::optional<uint8_t> Kind = R.u8(Type + kTypeKindOffset);
    const std::optional<uint8_t> Flags = R.u8(Type + kTypeFlagsOffset);
    const std::optional<int32_t> NameOffset = R.i32(Type + kTypeNameOffset);
    if (!Kind || !Flags || !NameOffset || (*Kind & kKindMask) != kKindInterface)
      return std::nullopt;
    std::optional<std::string> Name = nameAt(*NameOffset);
    if (!Name)
      return std::nullopt;
    if ((*Flags & kFlagExtraStar) && !Name->empty() && Name->front() == '*')
      Name->erase(0, 1);
    if (Name->empty())
      return std::nullopt;
    // Methods []Imethod, after the package path's pointer.
    const va_t Slice = Type + kTypeBytes + R.pointerSize();
    const std::optional<uint64_t> Data = R.word(Slice);
    const std::optional<uint64_t> Length = R.word(Slice + R.pointerSize());
    const std::optional<uint64_t> Capacity =
        R.word(Slice + 2 * R.pointerSize());
    if (!Data || !Length || !Capacity || *Length > *Capacity ||
        *Length > limits::loader::kGoInterfaceMethodsMaxMethods)
      return std::nullopt;
    std::vector<std::string> Methods;
    for (uint64_t I = 0; I < *Length; ++I) {
      const std::optional<int32_t> Offset =
          R.i32(static_cast<va_t>(*Data + I * kImethodBytes));
      if (!Offset)
        return std::nullopt;
      std::optional<std::string> Method = nameAt(*Offset);
      if (!Method || Method->empty())
        return std::nullopt;
      Methods.push_back(std::move(*Method));
    }
    return std::pair(std::move(*Name), std::move(Methods));
  }

private:
  const ImageReader &R;
  va_t Types = 0, TypesEnd = 0;
};

} // namespace

std::map<std::string, std::vector<std::string>>
neverd::goInterfaceMethods(const BinaryImage &Img) {
  std::map<std::string, std::vector<std::string>> Methods;
  const auto &Module = Img.ExceptionMetadata.GoModule;
  if (!Module || !Module->ModuleDataVA || !Img.is64Bit() ||
      (Module->PclnTabVersion != "go1.18" &&
       Module->PclnTabVersion != "go1.20"))
    return Methods;
  const ImageReader R(Img);
  const va_t Data = Module->ModuleDataVA;
  // `textsectmap` fixes where the fields around it are.
  unsigned Index = 0;
  for (unsigned I = ModuleDataTextWordIndex + 2;
       I < ModuleDataTextWordIndex + MaxModuleDataSearchWords; ++I) {
    std::vector<TextSection> Sections;
    if (readTextSectionMap(R, Data, I, Sections)) {
      Index = I;
      break;
    }
  }
  if (!Index)
    return Methods;
  // `gofunc` says which layout this is.
  const va_t GoFunc = Module->GoFuncBase;
  const bool Slices = GoFunc && R.wordAt(Data, Index - 1) == GoFunc;
  const bool LaidOut = GoFunc && R.wordAt(Data, Index - 2) == GoFunc;
  if (!Slices && !LaidOut)
    return Methods;
  const std::optional<uint64_t> Types = R.wordAt(
      Data, Index - (Slices ? kSlicesTypesBefore : kLaidOutTypesBefore));
  const std::optional<uint64_t> TypesEnd = R.wordAt(
      Data, Index - (Slices ? kSlicesTypesEndBefore : kLaidOutTypesEndBefore));
  if (!Types || !TypesEnd || *Types >= *TypesEnd ||
      !R.isMapped(static_cast<va_t>(*Types)))
    return Methods;
  const TypeMetadata Metadata(R, static_cast<va_t>(*Types),
                              static_cast<va_t>(*TypesEnd));
  const auto Add = [&](va_t Type) {
    if (auto Interface = Metadata.interface(Type))
      Methods.emplace(std::move(Interface->first),
                      std::move(Interface->second));
  };
  // A slice of the module data: its elements' address and their count.
  const auto Slice =
      [&](unsigned At,
          uint64_t Bound) -> std::optional<std::pair<va_t, uint64_t>> {
    const std::optional<uint64_t> Elements = R.wordAt(Data, At);
    const std::optional<uint64_t> Length = R.wordAt(Data, At + 1);
    const std::optional<uint64_t> Capacity = R.wordAt(Data, At + 2);
    if (!Elements || !Length || !Capacity || *Length > *Capacity ||
        *Length > Bound)
      return std::nullopt;
    return std::pair(static_cast<va_t>(*Elements), *Length);
  };
  if (LaidOut) {
    // The itabs, one after another; an itab opens with its interface.
    const std::optional<uint64_t> Offset =
        R.wordAt(Data, Index - kLaidOutItabOffsetBefore);
    const std::optional<uint64_t> Size =
        R.wordAt(Data, Index - kLaidOutItabSizeBefore);
    if (!Offset || !Size || *Offset > *TypesEnd - *Types ||
        *Size > *TypesEnd - *Types - *Offset)
      return Methods;
    va_t Itab = static_cast<va_t>(*Types + *Offset);
    const va_t End = static_cast<va_t>(Itab + *Size);
    for (uint64_t Count = 0;
         Itab < End && Count < limits::loader::kGoInterfaceMethodsMaxItabLinks;
         ++Count) {
      const std::optional<uint64_t> Interface = R.word(Itab);
      const std::optional<uint64_t> First = R.word(Itab + kItabFunOffset);
      if (!Interface || !First)
        break;
      const std::optional<uint64_t> Declared =
          Metadata.methodCount(static_cast<va_t>(*Interface));
      if (!Declared || *Declared == 0 ||
          *Declared > limits::loader::kGoInterfaceMethodsMaxMethods)
        break;
      Add(static_cast<va_t>(*Interface));
      Itab += kItabFunOffset + R.pointerSize() * (*First ? *Declared : 1);
    }
    return Methods;
  }
  // Each itab's interface: an itab opens with it.
  if (const auto Itabs = Slice(Index + kSlicesItabLinksAfter,
                               limits::loader::kGoInterfaceMethodsMaxItabLinks))
    for (uint64_t I = 0; I < Itabs->second; ++I)
      if (const std::optional<uint64_t> Itab =
              R.word(static_cast<va_t>(Itabs->first + I * R.pointerSize())))
        if (const std::optional<uint64_t> Interface =
                R.word(static_cast<va_t>(*Itab)))
          Add(static_cast<va_t>(*Interface));
  // And each type the module lists, as an offset from its types.
  if (const auto Links = Slice(Index + kSlicesTypeLinksAfter,
                               limits::loader::kGoInterfaceMethodsMaxTypeLinks))
    for (uint64_t I = 0; I < Links->second; ++I)
      if (const std::optional<int32_t> Offset =
              R.i32(static_cast<va_t>(Links->first + I * 4));
          Offset && *Offset >= 0)
        Add(static_cast<va_t>(*Types + static_cast<uint64_t>(*Offset)));
  return Methods;
}
