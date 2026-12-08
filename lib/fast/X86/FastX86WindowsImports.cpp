//===- FastX86WindowsImports.cpp - What 32-bit Windows imports pop --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the imports of a 32-bit Windows image take off the stack as they
/// return, as the image and the declarations NeverD carries say: a routine
/// of the C library takes nothing off, a Windows API routine its arguments,
/// and a routine its import library names as taking some bytes or none
/// takes off those.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSet.h"

#include <optional>
#include <string_view>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// Whether the convention has the callee take its arguments off the stack
/// (CallingConventions.def).
bool calleeTakesArguments(types::CallingConvention Convention) {
  switch (Convention) {
#define NEVERD_CALLING_CONVENTION(Name, C, Rust, IDA, Wide, Pops)              \
  case types::CallingConvention::Name:                                         \
    return Pops;
#include "neverd/types/CallingConventions.def"
  }
  return false;
}

/// What the routine \p Name the C library catalog knows takes off: a
/// Windows API routine whose arguments each fill a word takes them all;
/// any other routine of the catalog is the C library's, and takes nothing.
/// None for a routine the catalog does not know, or one whose words it
/// does not count.
std::optional<int> catalogPops(std::string_view Name,
                               const BinaryImage &Image) {
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(Name, Image.abiFormat())) {
    if (!Prototype->Winapi || Prototype->Variadic)
      return 0;
    for (uint8_t K = 0; K < Prototype->ParamCount; ++K)
      if (libc::isFloatingType(Prototype->Params[K]) ||
          libc::isWiderThanStackWord(Prototype->Params[K]))
        return std::nullopt;
    return Prototype->ParamCount * 4;
  }
  const libc::LibCVariant Variant = libc::libcVariantOf(Image);
  if (libc::libcArity(Name, Variant) || libc::varArgFixedCount(Name, Variant))
    return 0;
  return std::nullopt;
}

/// What a routine the header library \p Headers declares takes off: its
/// arguments, each in whole words, where its convention has it take them
/// all; nothing where the caller takes them. None for one that passes
/// leading arguments in registers, or a parameter of no known size.
std::optional<int> declaredPops(const types::TypeLibrary &Headers,
                                const types::FunctionDef &Function) {
  if (!calleeTakesArguments(Function.Convention) || Function.Variadic)
    return 0;
  if (Function.Convention != types::CallingConvention::Stdcall)
    return std::nullopt;
  uint64_t Bytes = 0;
  for (const types::Parameter &Param : Function.Params) {
    if (!Param.Type)
      return std::nullopt;
    // An array or a function as a parameter is passed by its address.
    uint64_t Size = 4;
    if (Param.Type->Kind != types::TypeExprKind::Array &&
        Param.Type->Kind != types::TypeExprKind::Function) {
      const std::optional<uint64_t> Known = Headers.sizeOf(*Param.Type);
      if (!Known || *Known == 0)
        return std::nullopt;
      Size = *Known;
    }
    Bytes += (Size + 3) & ~uint64_t(3);
  }
  return static_cast<int>(Bytes);
}

} // namespace

bool neverd::fast::windowsUserImage(const BinaryImage &Image) {
  if (!Image.DynInfo.PESubsystem)
    return false;
  const std::optional<types::HeaderImageKind> Kind =
      types::peHeaderImageKind(*Image.DynInfo.PESubsystem);
  if (!Kind)
    return false;
  for (types::HeaderLibrary Library :
       types::imageHeaderLibraries(*Kind, Image.Arch))
    if (Library == types::HeaderLibrary::WindowsUserX64 ||
        Library == types::HeaderLibrary::WindowsUserX86 ||
        Library == types::HeaderLibrary::WindowsUserARM64)
      return true;
  return false;
}

bool neverd::fast::x64WindowsUserImportPositions(
    const BinaryImage &Image, llvm::StringRef Name,
    RegisterModel::DeclaredPositions &Positions) {
  (void)Image;
  const libc::WindowsUserRoutine *Routine =
      libc::windowsUserRoutine(std::string_view(Name.data(), Name.size()));
  if (!Routine)
    return false;
  Positions.Count = Routine->Positions;
  Positions.Floating = Routine->Floating;
  for (unsigned K = 0; K < Routine->Positions && K < Positions.Bytes.size();
       ++K)
    Positions.Bytes[K] = Routine->Widths[K];
  return true;
}

void neverd::fast::x86WindowsImportPops(
    const BinaryImage &Image, const llvm::DenseMap<va_t, std::string> &Imports,
    llvm::DenseMap<va_t, int> &Pops) {
  // The library each slot binds an import from, by the slot.
  llvm::DenseMap<va_t, std::string> ModuleOf;
  for (const Import &Bound : Image.Imports)
    ModuleOf.try_emplace(Bound.IATAddr, llvm::StringRef(Bound.Module).lower());
  const auto SlotOf = [&](va_t Address) {
    const Import *Stubbed = Image.findImportStubAt(Address);
    return Stubbed ? Stubbed->IATAddr : Address;
  };
  // The thunk an import library links for a stdcall routine, and its slot,
  // spell the bytes the routine takes off (`_Sleep@4`, `__imp__Sleep@4`).
  // A library whose names spell them spells none in the slot of a C
  // routine (`__imp___p__iob`); one whose names spell none says nothing
  // so, as a linker may bind a stdcall call to such a name.
  llvm::DenseMap<va_t, unsigned> Decorated;
  llvm::DenseSet<va_t> Undecorated;
  llvm::StringSet<> Spelling;
  if (stdcallNamesCarryArgumentBytes(Image.abiFormat(), Image.Arch))
    for (const Symbol &Sym : Image.Symbols) {
      if (const std::optional<unsigned> Bytes =
              stdcallArgumentBytes(Sym.Name, Image.abiFormat(), Image.Arch)) {
        if (*Bytes % 4 != 0)
          continue;
        Decorated.try_emplace(Sym.Addr, *Bytes);
        if (const auto Module = ModuleOf.find(SlotOf(Sym.Addr));
            Module != ModuleOf.end())
          Spelling.insert(Module->second);
      } else if (namesCdeclImportSlot(Sym.Name, Image.abiFormat(),
                                      Image.Arch)) {
        Undecorated.insert(Sym.Addr);
      }
    }
  // The header libraries that describe the image, read the first time an
  // import needs them: the first to declare a name gives it. None where
  // none declares the name; none in it where it declares the routine but
  // says nothing this route counts of what it takes off.
  std::vector<const types::TypeLibrary *> Headers;
  bool HeadersRead = false;
  const auto Declared =
      [&](llvm::StringRef Name) -> std::optional<std::optional<int>> {
    if (!HeadersRead) {
      HeadersRead = true;
      if (Image.DynInfo.PESubsystem)
        if (const std::optional<types::HeaderImageKind> Kind =
                types::peHeaderImageKind(*Image.DynInfo.PESubsystem))
          for (types::HeaderLibrary Library :
               types::imageHeaderLibraries(*Kind, Image.Arch))
            if (types::headerLibraryModel(Library) == types::DataModel::ILP32)
              if (const types::TypeLibrary *Read =
                      types::headerLibrary(Library))
                Headers.push_back(Read);
    }
    for (const types::TypeLibrary *Library : Headers)
      if (const types::FunctionDef *Function = Library->findPrototype(Name))
        return declaredPops(*Library, *Function);
    return std::nullopt;
  };
  for (const auto &[Address, Name] : Imports) {
    // A stub is named by the slot it jumps through too.
    const va_t Slot = SlotOf(Address);
    std::optional<int> Bytes = catalogPops(Name, Image);
    for (const va_t Named : {Address, Slot})
      if (const auto Spelled = Decorated.find(Named);
          !Bytes && Spelled != Decorated.end())
        Bytes = static_cast<int>(Spelled->second);
    if (!Bytes) {
      const std::optional<std::optional<int>> Header = Declared(Name);
      const auto Module = ModuleOf.find(Slot);
      if (Undecorated.count(Slot) && Module != ModuleOf.end() &&
          Spelling.count(Module->second)) {
        // A slot name that spells no bytes is a C routine's, unless the
        // headers declare the routine to take something off: then what
        // it takes off is not known.
        if (!Header || *Header == std::optional<int>(0))
          Bytes = 0;
      } else if (Header) {
        Bytes = *Header;
      }
    }
    if (Bytes)
      Pops[Address] = *Bytes;
  }
}
