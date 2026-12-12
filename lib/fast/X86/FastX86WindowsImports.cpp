//===- FastX86WindowsImports.cpp - Windows call declarations ----------===//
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
/// takes off those. Fixed argument positions for Windows x64 calls.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"
#include "FastWin64Arguments.h"
#include "FastX86ImportPops.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSet.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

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

#ifdef NEVERD_FAST_X86_IMPORT_INDEX
struct ImportRow {
  uint32_t Offset;
  uint32_t Length;
  int Bytes;
  bool Known;
};

struct KernelRow {
  uint32_t Offset;
  uint32_t Length;
  uint32_t First;
  uint32_t Count;
};

#include "FastX86ImportPops.inc"

template <typename Row, size_t N>
const Row *findRow(const Row (&Rows)[N], const unsigned char *Names,
                   llvm::StringRef Name) {
  const auto NameOf = [Names](const Row &R) {
    return llvm::StringRef(reinterpret_cast<const char *>(Names + R.Offset),
                           R.Length);
  };
  const auto It =
      llvm::lower_bound(Rows, Name, [&](const Row &R, llvm::StringRef Key) {
        return NameOf(R) < Key;
      });
  return It != std::end(Rows) && NameOf(*It) == Name ? It : nullptr;
}

template <size_t N>
X86ImportDeclaration lookup(const ImportRow (&Rows)[N],
                            const unsigned char *Names, llvm::StringRef Name) {
  const auto *It = findRow(Rows, Names, Name);
  if (!It)
    return {};
  return {true, It->Known ? std::optional<int>(It->Bytes) : std::nullopt};
}
#endif

} // namespace

X86ImportDeclaration
neverd::fast::x86ImportDeclaration(types::HeaderLibrary Library,
                                   llvm::StringRef Name) {
#ifdef NEVERD_FAST_X86_IMPORT_INDEX
  if (Library == types::HeaderLibrary::WindowsUserX86)
    return lookup(UserImports, UserImportsNames, Name);
  if (Library == types::HeaderLibrary::WindowsKernelX86)
    return lookup(KernelImports, KernelImportsNames, Name);
#endif
  if (const auto *Headers = types::headerLibrary(Library))
    if (const auto *Function = Headers->findPrototype(Name))
      return {true, x86DeclaredPops(*Headers, *Function)};
  return {};
}

std::optional<Win64Arguments>
neverd::fast::x64WindowsKernelArguments(const BinaryImage &Image,
                                        llvm::StringRef Name) {
  if (!Image.DynInfo.PESubsystem ||
      types::peHeaderImageKind(*Image.DynInfo.PESubsystem) !=
          types::HeaderImageKind::WindowsKernel)
    return std::nullopt;
#ifdef NEVERD_FAST_X86_IMPORT_INDEX
  if (const auto *Row = findRow(KernelArguments, KernelNames, Name))
    return Win64Arguments(KernelWidths + Row->First,
                          KernelWidths + Row->First + Row->Count);
#else
  const auto *Kernel =
      types::headerLibrary(types::HeaderLibrary::WindowsKernelX64);
  const auto *User = types::headerLibrary(types::HeaderLibrary::WindowsUserX64);
  if (Kernel && User)
    return win64KernelDeclaration(*Kernel, *User, Name);
#endif
  return std::nullopt;
}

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
  // The first header library to declare a name owns it, even where the
  // declaration gives no stack adjustment we can use.
  std::vector<types::HeaderLibrary> Libraries;
  if (Image.DynInfo.PESubsystem)
    if (const auto Kind = types::peHeaderImageKind(*Image.DynInfo.PESubsystem))
      Libraries = types::imageHeaderLibraries(*Kind, Image.Arch);
  const auto Declared = [&](llvm::StringRef Name) -> X86ImportDeclaration {
    for (types::HeaderLibrary Library : Libraries)
      if (types::headerLibraryModel(Library) == types::DataModel::ILP32)
        if (auto Header = x86ImportDeclaration(Library, Name); Header.Found)
          return Header;
    return {};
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
      const X86ImportDeclaration Header = Declared(Name);
      const auto Module = ModuleOf.find(Slot);
      if (Undecorated.count(Slot) && Module != ModuleOf.end() &&
          Spelling.count(Module->second)) {
        // A slot name that spells no bytes is a C routine's, unless the
        // headers declare the routine to take something off: then what
        // it takes off is not known.
        if (!Header.Found || Header.Bytes == 0)
          Bytes = 0;
      } else if (Header.Found) {
        Bytes = Header.Bytes;
      }
    }
    if (Bytes)
      Pops[Address] = *Bytes;
  }
}
