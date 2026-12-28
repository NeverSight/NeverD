//===- VitaModule.h - PlayStation Vita modules ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a module of the PlayStation Vita's system: a program or a library.
/// It is a little-endian 32-bit ARM ELF file of a type of the console's own,
/// alone or in a signed file (SELF), which stores each segment plain,
/// compressed or encrypted. Records of the console's own hold what to
/// relocate, and what the module exports and imports: libraries, and symbols
/// by number (NID) where other systems have names.
///
/// The reader does what the console's loader does. It gives each segment an
/// address, applies the relocations, and follows the records through the
/// bytes that result. It checks every offset, size and number against the
/// file, and takes no more memory for a module than the console has. A module
/// it cannot follow fails to read, and so does an encrypted one: of that only
/// the headers can be read.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_VITA_VITAMODULE_H
#define NEVERD_LOADER_VITA_VITAMODULE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::vita {

/// What a file is, by the type in its ELF header (e_type).
enum FileType : uint16_t {
  /// A program that runs at the addresses it states.
  FixedProgram = 0xFE00,
  /// A program or a library that the system puts where it has room.
  RelocatableModule = 0xFE04,
  /// What programs are linked against to import from a library.
  StubLibrary = 0xFE0C,
  DynamicModule = 0xFE18,
  /// A module of the console's first tools, whose records are others.
  EarlyModule = 0xFFA5,
};

/// The type of a segment that holds relocations (p_type).
inline constexpr uint32_t kRelocationSegment = 0x60000000;

/// The machine of code for the console's security processor (e_machine).
inline constexpr uint16_t kSecurityProcessor = 0xF00D;

/// What a relocation counts from where it counts from no segment.
inline constexpr uint8_t kNoSegment = 15;

/// A part of the module's memory: End is the first address behind it.
struct AddressRange {
  uint32_t Begin = 0;
  uint32_t End = 0;

  bool empty() const { return Begin == End; }
};

struct Segment {
  uint32_t Type = 0;
  uint32_t Flags = 0;
  /// Where it lies as the module is read, and where the file says it does.
  uint32_t Address = 0;
  uint32_t StatedAddress = 0;
  uint32_t PhysicalAddress = 0;
  uint32_t MemorySize = 0;
  uint32_t Alignment = 0;
  /// Its bytes in the ELF file: InitialSize of them, from ELFOffset on.
  uint32_t ELFOffset = 0;
  uint32_t InitialSize = 0;
  /// Where the file that was read has them, and in how many bytes. These two
  /// differ from the ones above in a signed file.
  uint64_t FileOffset = 0;
  uint64_t FileSize = 0;
  bool IsCompressed = false;
  bool IsEncrypted = false;
  /// What it holds once the relocations are applied; the rest of its memory
  /// is zero. Empty for a segment that is not loaded.
  std::vector<uint8_t> Data;

  bool isLoaded() const;
  bool isExecutable() const;
  bool isWritable() const;
};

/// What a signed file says of the module in it.
struct Signature {
  /// Who may run it and what it may do, by the system's numbers.
  uint64_t Authority = 0;
  uint32_t Vendor = 0;
  uint32_t ProgramType = 0;
  uint64_t ProgramVersion = 0;
};

/// What the file says before any segment is read.
struct Headers {
  /// Nothing where the file is the ELF file itself.
  std::optional<Signature> Signed;
  /// Where the file has the ELF header and the program headers.
  uint64_t HeaderOffset = 0;
  uint64_t ProgramHeadersOffset = 0;
  uint16_t Type = 0;
  uint16_t Machine = 0;
  uint32_t Flags = 0;
  uint32_t Entry = 0;
  std::vector<Segment> Segments;
};

enum class SymbolKind : uint8_t { Function, Variable, ThreadLocal };

/// A place that has, or counts the distance to, the address of an imported
/// symbol. The system stores it when it finds the symbol.
struct Use {
  uint32_t Address = 0;
  int32_t Addend = 0;
  /// The relocation that stores it (R_ARM_*).
  uint8_t Type = 0;
};

struct LibrarySymbol {
  uint32_t NID = 0;
  SymbolKind Kind = SymbolKind::Function;
  /// Of an exported symbol, its address, with the low bit set for a function
  /// in Thumb code. Of an imported function, the address of its stub, three
  /// ARM instructions that the system replaces with a jump to the function.
  /// Zero for an imported variable: only Uses say where the module needs it.
  uint32_t Address = 0;
  std::vector<Use> Uses;
};

struct Library {
  /// Empty for the exports the system itself asks for: where the module
  /// starts and stops, and the records on how to run it.
  std::string Name;
  std::optional<uint32_t> NID;
  uint16_t Version = 0;
  uint16_t Attributes = 0;
  std::vector<LibrarySymbol> Symbols;
};

struct Relocation {
  uint32_t Address = 0;
  /// The address that is stored there, or that the distance goes to.
  uint32_t Target = 0;
  /// Its type in the ARM ELF ABI (R_ARM_*).
  uint8_t Type = 0;
  /// The segment that Target counts from, or kNoSegment.
  uint8_t Segment = kNoSegment;
  /// False where the place holds nothing that such a relocation could change.
  /// It keeps its bytes then.
  bool IsApplied = false;
};

/// What the module's own record says of it.
struct Information {
  std::string Name;
  uint16_t Attributes = 0;
  uint8_t MajorVersion = 0;
  uint8_t MinorVersion = 0;
  /// The version of the record itself.
  uint8_t Format = 0;
  uint32_t Fingerprint = 0;
  /// Where it starts and stops, the low bit set for Thumb code.
  std::optional<uint32_t> Start;
  std::optional<uint32_t> Stop;
  /// The index and the table that say how to unwind its functions.
  AddressRange UnwindIndex;
  AddressRange UnwindTable;
  /// What a thread's own variables start as; the rest of ThreadLocalSize
  /// bytes is zero.
  AddressRange ThreadLocalImage;
  uint32_t ThreadLocalSize = 0;
};

struct Module {
  /// Of the file; its loaded segments have their addresses and bytes.
  Headers File;
  Information Info;
  std::vector<Library> Exports;
  std::vector<Library> Imports;
  /// In the order the system applies them. Those that ask for no change are
  /// left out.
  std::vector<Relocation> Relocations;
  /// The types the system has no relocation of, and how many entries have
  /// each. It passes over them: the public tools leave such entries for what
  /// their linker has settled for good, like the short branches of a function
  /// and the offsets of thread-local variables.
  std::map<uint8_t, size_t> UnknownTypes;
  /// How many of them changed what the file has. A file linked for the
  /// addresses it states has every value already.
  uint64_t ChangedPlaces = 0;
  /// The records of the module, by address and apart from each other: what
  /// lies there is neither code nor data of the program.
  std::vector<AddressRange> Records;

  /// Whether every loaded segment is at the address the file states.
  bool isWhereStated() const;
};

/// Whether \p Bytes start as a module does: as a signed file of the console
/// that holds a program, or as an ELF file for 32-bit ARM of one of its types.
bool hasVitaHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Read only the headers of \p Bytes, which an encrypted file has in plain.
llvm::Expected<Headers> readVitaHeaders(llvm::ArrayRef<uint8_t> Bytes);

/// Why no module can be read from a file with headers \p File, or nothing.
std::optional<std::string> unreadableReason(const Headers &File);

/// The bytes of segment \p Index in \p Bytes, a file with headers \p File,
/// expanded and not relocated.
llvm::Expected<std::vector<uint8_t>>
readVitaSegment(llvm::ArrayRef<uint8_t> Bytes, const Headers &File,
                size_t Index);

/// Read the module \p Bytes.
llvm::Expected<Module> readVitaModule(llvm::ArrayRef<uint8_t> Bytes);

/// What a relocation of type \p Type stores for the address \p Target at
/// \p Address, which holds \p Held: the whole word there. The address of a
/// function in Thumb code has its lowest bit set. Nothing for a type the
/// system does not have, for a place that holds no instruction of the kind
/// the type is for, and for a target the instruction cannot lead to.
std::optional<uint32_t> relocate(uint8_t Type, uint32_t Held, uint32_t Target,
                                 uint32_t Address);

/// Where the file of \p M has bytes that the system replaces as it loads the
/// module, relocated places and the instructions of import stubs: each an
/// offset and a size of at most a word, by offset. The file has none of those
/// in a compressed segment.
std::vector<std::pair<uint64_t, uint64_t>>
relocatedFieldsInFile(const Module &M);

} // namespace neverd::vita

#endif // NEVERD_LOADER_VITA_VITAMODULE_H
