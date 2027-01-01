//===- SymbolDecoration.h - C names and the symbols they link as -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Converts between a C name and the symbol an object format links it as
/// (SymbolDecorations.def).  A symbol's own leading underscores beyond the
/// format's decoration are part of the name: ELF `__libc_start_main` and
/// `_ZdlPv` keep them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_SYMBOLDECORATION_H
#define NEVERD_LOADER_SYMBOLDECORATION_H

#include "neverd/Common.h"

#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>

namespace neverd {

/// The complete destructor decoration in a Microsoft C++ link name.
inline constexpr char MsvcDestructorDecoration = '1';

inline bool isMsvcDestructorName(llvm::StringRef Name) {
  return Name.consume_front("??") && !Name.empty() &&
         Name.front() == MsvcDestructorDecoration;
}

/// The complete constructor decoration in a Microsoft C++ link name.
inline constexpr char MsvcConstructorDecoration = '0';

/// The decorations of operator= and of a conversion operator in a Microsoft
/// C++ link name.
inline constexpr char MsvcAssignmentDecoration = '4';
inline constexpr char MsvcConversionDecoration = 'B';

/// Whether \p Name is a constructor's Microsoft C++ link name, `??0T@@...`, or
/// a constructor template's, `??$?0H@T@@...`.
inline bool isMsvcConstructorName(llvm::StringRef Name) {
  if (!Name.consume_front("??"))
    return false;
  Name.consume_front("$?");
  return !Name.empty() && Name.front() == MsvcConstructorDecoration;
}

/// Whether \p Format on \p Target links a C name with one added leading
/// underscore.
inline bool hasABIUnderscore(BinaryFormat Format, Arch Target) {
#define NEVERD_ABI_UNDERSCORE(FormatId)                                        \
  if (Format == BinaryFormat::FormatId)                                        \
    return true;
#define NEVERD_ABI_UNDERSCORE_ON(FormatId, ArchId)                             \
  if (Format == BinaryFormat::FormatId && Target == Arch::ArchId)              \
    return true;
#include "neverd/loader/SymbolDecorations.def"
  return false;
}

/// The C name symbol \p Symbol spells: without the format's one underscore.
inline llvm::StringRef cNameOfSymbol(llvm::StringRef Symbol,
                                     BinaryFormat Format, Arch Target) {
  if (hasABIUnderscore(Format, Target))
    Symbol.consume_front("_");
  return Symbol;
}

/// Whether \p Name is already the symbol on \p Format and \p Target, which a
/// format's underscore does not decorate (SymbolDecorations.def).
inline bool isUndecoratedSymbol(llvm::StringRef Name, BinaryFormat Format,
                                Arch Target) {
#define NEVERD_ABI_UNDECORATED_PREFIX(FormatId, ArchId, Prefix)                \
  if (Format == BinaryFormat::FormatId && Target == Arch::ArchId &&            \
      Name.starts_with(Prefix))                                                \
    return true;
#include "neverd/loader/SymbolDecorations.def"
  return false;
}

/// The symbol C name \p Name links as, which an assembler label must spell.
inline std::string symbolOfCName(llvm::StringRef Name, BinaryFormat Format,
                                 Arch Target) {
  const bool Underscore = hasABIUnderscore(Format, Target) &&
                          !isUndecoratedSymbol(Name, Format, Target);
  return (llvm::StringRef(Underscore ? "_" : "") + Name).str();
}

/// The prefix the linker of \p Format gives the symbol of an import's
/// address slot (SymbolDecorations.def), or empty when it names none.
inline llvm::StringRef importSlotPrefix(BinaryFormat Format) {
#define NEVERD_IMPORT_SLOT_PREFIX(FormatId, Prefix)                            \
  if (Format == BinaryFormat::FormatId)                                        \
    return Prefix;
#include "neverd/loader/SymbolDecorations.def"
  return {};
}

/// Whether an import entry of \p Format names its function by the C name
/// rather than by its symbol (SymbolDecorations.def).
inline bool importNamesAreCNames(BinaryFormat Format) {
#define NEVERD_IMPORT_C_NAMES(FormatId)                                        \
  if (Format == BinaryFormat::FormatId)                                        \
    return true;
#include "neverd/loader/SymbolDecorations.def"
  return false;
}

/// The C name \p Name spells, which the image states for a function as a
/// symbol or an import entry: as it is where import entries name C names
/// (PE's `_initterm`), otherwise without the format's underscore (Mach-O's
/// `_stat$INODE64` is `stat$INODE64`).  A prototype is looked up by it.
inline llvm::StringRef cNameOfStatedName(llvm::StringRef Name,
                                         BinaryFormat Format, Arch Target) {
  return importNamesAreCNames(Format) ? Name
                                      : cNameOfSymbol(Name, Format, Target);
}

/// The symbol the import its import entry names \p Name links as, so that
/// cNameOfSymbol gives that name back: 32-bit Windows' `_initterm` is the
/// symbol `__initterm`, not the C name `initterm`.
inline std::string symbolOfImportName(llvm::StringRef Name, BinaryFormat Format,
                                      Arch Target) {
  return importNamesAreCNames(Format) ? symbolOfCName(Name, Format, Target)
                                      : Name.str();
}

/// The name an import entry gives the function symbol \p Symbol links: on a
/// format whose import entries name C names, the C name without the argument
/// bytes a stdcall or fastcall name carries (SymbolDecorations.def), so that
/// `__imp__Sleep@4` imports `Sleep`.
inline llvm::StringRef importNameOfSymbol(llvm::StringRef Symbol,
                                          BinaryFormat Format, Arch Target) {
  if (!importNamesAreCNames(Format))
    return Symbol;
  llvm::StringRef Name = cNameOfSymbol(Symbol, Format, Target);
  bool ArgumentBytes = false;
#define NEVERD_ABI_ARGUMENT_BYTES_SUFFIX(FormatId, ArchId)                     \
  if (Format == BinaryFormat::FormatId && Target == Arch::ArchId)              \
    ArgumentBytes = true;
#include "neverd/loader/SymbolDecorations.def"
  // A Microsoft C++ name spells its own `@`s.
  if (!ArgumentBytes || Name.starts_with("?"))
    return Name;
  const size_t At = Name.rfind('@');
  if (At == llvm::StringRef::npos || At + 1 == Name.size() ||
      Name.drop_front(At + 1).find_first_not_of("0123456789") !=
          llvm::StringRef::npos)
    return Name;
  Name = Name.take_front(At);
  Name.consume_front("@");
  return Name;
}

/// The bytes of arguments stdcall symbol \p Symbol says its routine takes
/// Whether stdcall names on \p Format and \p Target carry the bytes their
/// routine's arguments take (SymbolDecorations.def): stdcallArgumentBytes
/// reads none from any other name.
inline bool stdcallNamesCarryArgumentBytes(BinaryFormat Format, Arch Target) {
  bool ArgumentBytes = false;
#define NEVERD_ABI_ARGUMENT_BYTES_SUFFIX(FormatId, ArchId)                     \
  if (Format == BinaryFormat::FormatId && Target == Arch::ArchId)              \
    ArgumentBytes = true;
#include "neverd/loader/SymbolDecorations.def"
  return ArgumentBytes && hasABIUnderscore(Format, Target);
}

/// and pops, on a format and architecture whose stdcall names carry them
/// (SymbolDecorations.def): 8 for an import library's thunk
/// `_NlsValidateLocale@8` and its slot `__imp__NlsValidateLocale@8`.  None
/// for a cdecl name, a fastcall one (`@f@8`, whose leading arguments are in
/// registers) or a C++ one.
inline std::optional<unsigned>
stdcallArgumentBytes(llvm::StringRef Symbol, BinaryFormat Format, Arch Target) {
  if (!stdcallNamesCarryArgumentBytes(Format, Target))
    return std::nullopt;
  Symbol.consume_front(importSlotPrefix(Format));
  if (!Symbol.consume_front("_"))
    return std::nullopt;
  const size_t At = Symbol.rfind('@');
  if (At == llvm::StringRef::npos || At == 0 ||
      Symbol.take_front(At).find_first_of("@?") != llvm::StringRef::npos)
    return std::nullopt;
  const llvm::StringRef Digits = Symbol.drop_front(At + 1);
  unsigned Bytes = 0;
  if (Digits.empty() ||
      Digits.find_first_not_of("0123456789") != llvm::StringRef::npos ||
      Digits.getAsInteger(10, Bytes))
    return std::nullopt;
  return Bytes;
}

/// Whether \p Symbol names the slot of an import without the bytes its
/// arguments take, on a format and architecture whose stdcall names carry
/// them (SymbolDecorations.def), as an import library that spells them
/// names a C routine's slot (`__imp___p__iob`). A linker may also bind a
/// stdcall call to such a name, from a library that spells none. A stdcall
/// name, a fastcall one (`__imp_@f@8`) and a C++ one (`__imp_?f@@YAXXZ`)
/// are not such names.
inline bool namesCdeclImportSlot(llvm::StringRef Symbol, BinaryFormat Format,
                                 Arch Target) {
  const llvm::StringRef Prefix = importSlotPrefix(Format);
  if (!stdcallNamesCarryArgumentBytes(Format, Target) || Prefix.empty() ||
      !Symbol.consume_front(Prefix) || !Symbol.consume_front("_"))
    return false;
  return !Symbol.empty() && Symbol.find_first_of("@?") == llvm::StringRef::npos;
}

} // namespace neverd

#endif // NEVERD_LOADER_SYMBOLDECORATION_H
