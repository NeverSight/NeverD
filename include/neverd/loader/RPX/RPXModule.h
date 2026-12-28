//===- RPXModule.h - Wii U modules ------------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a module of the Wii U's system, Cafe OS: a program (RPX) or a library
/// (RPL). Both are big-endian 32-bit PowerPC ELF files of the console's own
/// ABI and type, without program headers. A section can be compressed;
/// sections of types of their own hold what the module exports and imports by
/// library, a checksum of every section, and the values the system needs to
/// load it.
///
/// The reader asks of a module what the console's loader asks of it, and
/// takes no more memory for one than the console has. It expands the
/// sections, checks every offset, size and index against the file and
/// against each other, and compares the checksums: a module it cannot follow
/// fails to read, and one whose bytes differ from their checksum reads with
/// the sections it names.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_RPX_RPXMODULE_H
#define NEVERD_LOADER_RPX_RPXMODULE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace neverd::rpx {

/// What a section holds that only such a module has (sh_type).
enum SectionType : uint32_t {
  Exports = 0x80000001,
  Imports = 0x80000002,
  Checksums = 0x80000003,
  FileInformation = 0x80000004,
};

/// What only such a module says of a section (sh_flags): that its bytes in
/// the file are its size, then a zlib stream; and that it is thread-local,
/// which the flag of the ELF format says too.
inline constexpr uint32_t kCompressedSection = 0x08000000;
inline constexpr uint32_t kThreadLocalSection = 0x04000000;

/// The relocations the system applies when it loads a module, beside those
/// of the 32-bit PowerPC ELF ABI (R_PPC_*).
enum RelocationType : uint32_t {
  EmbeddedSmallData21 = 109,
  PCRelativeHighAdjusted = 251,
  PCRelativeHigh = 252,
  PCRelativeLow = 253,
};

struct Section {
  std::string Name;
  uint32_t Type = 0;
  uint32_t Flags = 0;
  uint32_t Address = 0;
  /// Its size in memory; the bytes the file has for it are Data, expanded,
  /// from FileOffset on in FileSize bytes.
  uint32_t Size = 0;
  uint32_t FileOffset = 0;
  uint32_t FileSize = 0;
  uint32_t Link = 0;
  uint32_t Info = 0;
  /// The size of a record in it, or zero for the usual one of its type.
  uint32_t EntryBytes = 0;
  std::vector<uint8_t> Data;
  /// Whether its bytes are what the module's checksum says.
  bool Intact = true;

  bool isAllocated() const;
  bool isExecutable() const;
  bool isWritable() const;
  bool isThreadLocal() const;
  bool isCompressed() const;
};

/// What the module tells the system that loads it.
struct Information {
  uint32_t TextSize = 0;
  uint32_t DataSize = 0;
  /// What r13 and r2 hold as the program runs, zero for nothing: the module's
  /// small data lies within 32 KiB of them.
  uint32_t SmallDataBase = 0;
  uint32_t SmallData2Base = 0;
  uint32_t StackSize = 0;
  uint32_t HeapSize = 0;
  uint32_t MinimumSDK = 0;
  uint32_t SDKVersion = 0;
  uint32_t SDKRevision = 0;
  uint16_t TLSModuleIndex = 0;
  /// Whether it is a program, which starts at the file's entry, and not a
  /// library other modules import from.
  bool IsProgram = false;
};

struct Symbol {
  std::string Name;
  uint32_t Address = 0;
  uint32_t Size = 0;
  uint8_t Kind = 0;
  uint8_t Binding = 0;
  uint16_t Section = 0;
};

/// A function or a variable of another module. The system finds it by its
/// name in the library and puts its address where the module's words have
/// the one in the section of that library.
struct ImportedSymbol {
  std::string Library;
  std::string Name;
  /// Which of the module's symbols it is.
  uint32_t Symbol = 0;
  uint32_t Address = 0;
  bool IsFunction = false;
  /// It lies in the thread-local storage of its module.
  bool IsThreadLocal = false;
};

struct ExportedSymbol {
  std::string Name;
  uint32_t Address = 0;
  bool IsFunction = false;
  /// The address is an offset into the module's thread-local storage.
  bool IsThreadLocal = false;
};

struct Relocation {
  /// The address it changes, and the section that holds it.
  uint32_t Address = 0;
  uint16_t Section = 0;
  uint8_t Type = 0;
  /// Its symbol, an index into the module's.
  uint32_t Symbol = 0;
  int32_t Addend = 0;
};

/// The bytes a relocation of type \p Type stores, or zero for a type whose
/// value only the system knows, as the number it gives the module, and for
/// one no tool documents.
unsigned storedBytes(unsigned Type);

struct Module {
  uint32_t Entry = 0;
  Information Info;
  std::vector<Section> Sections;
  std::vector<Symbol> Symbols;
  std::vector<ImportedSymbol> Imports;
  std::vector<ExportedSymbol> Exports;
  /// In the order of the file, those of type R_PPC_NONE left out.
  std::vector<Relocation> Relocations;
  /// What does not fit together and the console's loader passes over.
  std::vector<std::string> Remarks;
};

/// Whether \p Bytes start as a module does: the header of a big-endian 32-bit
/// PowerPC ELF file of the console's ABI, and of a type ELF leaves to
/// operating systems. The files of every other ABI, and those of this one
/// that call themselves an ordinary executable, library or object, are not
/// modules.
bool hasRPXHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Read the module \p Bytes.
llvm::Expected<Module> readRPX(llvm::ArrayRef<uint8_t> Bytes);

/// Where the file of \p M has the fields of its relocations, which the system
/// writes as it loads the module: each an offset and a size, by offset. The
/// file has none of those in a compressed section.
std::vector<std::pair<uint64_t, uint64_t>>
relocatedFieldsInFile(const Module &M);

/// Only what tells the system how to load the module \p Bytes, without
/// expanding a section.
llvm::Expected<Information> readRPXInformation(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::rpx

#endif // NEVERD_LOADER_RPX_RPXMODULE_H
