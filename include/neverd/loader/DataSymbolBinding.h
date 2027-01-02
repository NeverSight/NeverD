//===- DataSymbolBinding.h - Symbol-bound data pointer storage --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LOADER_DATASYMBOLBINDING_H
#define NEVERD_LOADER_DATASYMBOLBINDING_H

#include "neverd/Common.h"

#include "llvm/ADT/StringRef.h"

#include <map>
#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
struct Import;

/// The loader binds this pointer slot to a symbol's address.
/// Unknown (STT_NOTYPE) symbols remain untyped; TLS and callable resolvers
/// cannot be treated as ordinary object addresses.
struct DataSymbolBinding {
  std::string Name;
  std::optional<va_t> Definition;
  int64_t Addend = 0;
  bool Weak = false;
  bool Immutable = false;
  /// The symbol is a function another module defines (an undefined STT_FUNC
  /// symbol a linked ELF image's GLOB_DAT names): the slot holds the
  /// function's address, as `&malloc` reads in code built without a PLT.
  /// The slot is the function's import storage too, which a call through it
  /// calls (elf_loader::recordBoundFunctionImports).
  bool Function = false;
  /// The binding is of an ordinary data word, which an absolute relocation
  /// starts at the address of a symbol the image leaves undefined: a
  /// variable's initializer (`int *p = &shared;`), a table's entry, the
  /// virtual table pointer a type_info begins with. A slot of its own
  /// otherwise, as a GOT cell is, which exists to hold the address.
  bool Word = false;
  bool operator==(const DataSymbolBinding &) const = default;
};

/// Builds a snapshot from linked ELF data relocations, implicit MIPS GOT
/// bindings, the non-lazy pointer slots a Mach-O image imports data symbols
/// in, or the GOT cells ObjectExterns gives a relocatable object's undefined
/// data symbols. Conflicting bindings fail clearly.
std::map<va_t, DataSymbolBinding>
collectDataSymbolBindings(const BinaryImage &Image);

/// Record \p Image's BoundObjectCells: each slot collectDataSymbolBindings
/// binds, read-only once relocated, to an object the image defines, with no
/// addend. A retained MIPS relocation also supplies such a cell when its
/// linked bytes name the defined object exactly. An image whose bindings
/// conflict records none.
void recordBoundObjectCells(BinaryImage &Image);

/// Objects whose storage is in the executable but whose initial contents
/// come from another module through an admitted dynamic COPY relocation.
/// Source emission must bind these objects externally, not initialize them
/// from the executable's pre-relocation file bytes.
std::map<va_t, std::string> collectCopiedDataObjects(const BinaryImage &Image);

/// An Itanium virtual table or VTT, including a local class's. The
/// pointer used to describe one in debug information is not its extent.
bool isItaniumTableSymbol(llvm::StringRef Name);

/// Whether \p Name names an object whose address the Itanium C++ ABI
/// compares and other objects can name: the type_info (`_ZTI`), its name
/// (`_ZTS`), the virtual table (`_ZTV`) or the VTT (`_ZTT`) of a type with
/// external linkage (`__ZTI` on Mach-O). A type in an anonymous namespace,
/// or a local class, has one of its own in each object that uses it.
bool isExternalItaniumIdentitySymbol(llvm::StringRef Name);

/// An object of the image that C translated from part of the program names
/// by its symbol, never as a copy of its bytes.
struct LinkedDataObject {
  std::string Name;
  uint64_t Bytes = 0;
};

/// The objects such C names by symbol, by address: each copied object
/// (collectCopiedDataObjects), whose contents the dynamic loader brings, and
/// each object whose identity the C++ ABI compares
/// (isExternalItaniumIdentitySymbol, and a COFF image's external vftables,
/// coff_loader::externalVFTables), whose copy would be another object whose
/// pointers the loader never relocated. Each with the extent its symbol
/// states, or for a vftable its entries give. Where symbols state none
/// (Mach-O, COFF), a type_info has the first two words the Itanium C++ ABI
/// gives every one, its virtual table pointer and its name, and a type's
/// name its bytes to the terminating NUL: Mach-O's `__ZTI1E` of a type the
/// program and its translated part both use, which the linker made local,
/// is one object for both. One with none is left out.
std::map<va_t, LinkedDataObject>
collectLinkedDataObjects(const BinaryImage &Image);

/// The pointer-width data words the dynamic loader starts at a function
/// another module defines. An absolute symbol relocation or MIPS symbolic
/// REL32 can bind a non-weak function with zero addend as a pointer
/// variable's initializer (`void (*sink)(int) = exit;`).  The program may
/// store another function there, so the word holds a callable value without
/// being the function's import slot.  A word two such relocations name
/// differently is left out.  A relocatable object's are the words its loader
/// starts at an undefined function (ObjectExternFunctionPointers).
std::map<va_t, std::string>
collectExternalFunctionPointers(const BinaryImage &Image);

/// The routine a function-pointer variable starts at: another module's
/// function, by name (collectExternalFunctionPointers), or this image's code,
/// at the address a relocated code pointer holds.  The variable has the type
/// of that routine, so a call through it passes the arguments the routine
/// takes; it never takes the routine's name or contract, since the program may
/// store another routine there.
struct PointerVariableCallee {
  std::string ImportName;
  va_t LocalEntry = InvalidVA;
};

/// Each pointer-width word outside import storage that the loader starts at
/// a routine, by the word's address.
std::map<va_t, PointerVariableCallee>
collectPointerVariableCallees(const BinaryImage &Image);

/// The routine of this image the import \p Imp reaches: the loader starts
/// the slot of a symbol the image defines itself, as the ELF PLT or GOT slot
/// of a preemptible function, at that routine instead of binding it to
/// another module's (collectPointerVariableCallees keys the slot to it).
/// Only the loader writes such a slot, so a call through it, or through the
/// stub that jumps through it, is a call to that routine under the name the
/// slot is bound by.
std::optional<va_t> ownRoutineOfImport(const BinaryImage &Image,
                                       const Import &Imp);
} // namespace neverd
#endif
