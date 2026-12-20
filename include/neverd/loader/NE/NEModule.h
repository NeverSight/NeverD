//===- NEModule.h - The structure of a 16-bit NE module ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a segmented ("new") executable, the format of 16-bit Windows and
/// OS/2 1.x programs and libraries: its header, segments and their
/// relocation records, entry points and their names, the modules it imports
/// from, and its resource directory.  The reader checks every offset, count
/// and length the file gives against the bytes it holds and follows each
/// chain of relocated locations to its end.  A module whose header or core
/// tables the file does not hold, or that asks more than the loader's
/// limits, fails to read; a part the format does not allow is read as the
/// file states it, with a problem that says what is wrong, for whoever uses
/// the part to refuse.  It reads structure only: NECode lists the code
/// segments' 16-bit x86 code for listing and word recovery.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_NE_NEMODULE_H
#define NEVERD_LOADER_NE_NEMODULE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::ne {

/// The operating system a module is for (the header's target byte).
enum class TargetSystem : uint8_t {
  Unknown = 0,
  OS2 = 1,
  Windows = 2,
  EuropeanDOS4 = 3,
  Windows386 = 4,
  BOSS = 5,
};

/// The name of \p System as a listing gives it (`Windows`, `OS/2`).
llvm::StringRef targetSystemName(TargetSystem System);

/// The module flags of the header.
namespace module_flags {
inline constexpr uint16_t SingleData = 0x0001;
inline constexpr uint16_t MultipleData = 0x0002;
inline constexpr uint16_t Library = 0x8000;
} // namespace module_flags

/// The flags of a segment table entry.
namespace segment_flags {
inline constexpr uint16_t Data = 0x0001;
inline constexpr uint16_t Iterated = 0x0008;
inline constexpr uint16_t Movable = 0x0010;
inline constexpr uint16_t Shared = 0x0020;
inline constexpr uint16_t Preload = 0x0040;
/// Execute-only for a code segment, read-only for a data segment.
inline constexpr uint16_t ExecuteOrReadOnly = 0x0080;
inline constexpr uint16_t Relocations = 0x0100;
/// The descriptor privilege level occupies bits 10 and 11.
inline constexpr uint16_t PrivilegeLevelMask = 0x0C00;
inline constexpr uint16_t Discardable = 0x1000;
} // namespace segment_flags

/// The flags of an entry point.
namespace entry_flags {
inline constexpr uint8_t Exported = 0x01;
/// The entry uses the module's single data segment.
inline constexpr uint8_t SingleData = 0x02;
} // namespace entry_flags

/// What a relocation writes at each location it patches.  The type byte
/// may hold a value none of these is: the record keeps it as it is.
enum class SourceType : uint8_t {
  LowByte = 0,
  Selector = 2,
  FarPointer = 3,
  Offset = 5,
  FarPointer48 = 11,
  Offset32 = 13,
};

/// The name of \p Type as a listing gives it (`far pointer`, `selector`),
/// or empty for a value the format does not define.
llvm::StringRef sourceTypeName(SourceType Type);

/// The bytes \p Type writes at a location, or 0 for a value the format does
/// not define.
unsigned sourceTypeBytes(SourceType Type);

/// What a relocation's target is.
enum class TargetKind : uint8_t {
  /// A segment of the module and an offset in it, or an entry point of a
  /// movable segment by its ordinal.
  Internal = 0,
  /// An entry point of an imported module by its ordinal.
  ImportOrdinal = 1,
  /// An entry point of an imported module by its name.
  ImportName = 2,
  /// A fixup the operating system makes, as for floating-point emulation.
  OSFixup = 3,
};

struct Relocation {
  SourceType Source = SourceType::LowByte;
  /// The record's flags byte, as the file holds it.
  uint8_t Flags = 0;
  TargetKind Target = TargetKind::Internal;
  /// Whether the loader adds the target to the bytes at the location;
  /// otherwise it replaces them, and they link the next location to patch.
  bool Additive = false;
  /// The offsets in the segment the loader patches: the record's own for an
  /// additive relocation, otherwise each location of its chain in order, up
  /// to any problem.
  std::vector<uint16_t> Locations;
  /// Internal: the segment (1-based) and offset; for a movable segment's
  /// entry point, its ordinal instead (MovableEntry).
  uint8_t Segment = 0;
  uint16_t Offset = 0;
  std::optional<uint16_t> MovableEntry;
  /// Imports: the module (1-based index into Module::ModuleReferences), and
  /// the ordinal or the name of the entry point.
  uint16_t Module = 0;
  uint16_t Ordinal = 0;
  std::string Name;
  /// OSFixup: the fixup's type.
  uint16_t FixupType = 0;
  /// What the format does not allow in the record or its chain, empty
  /// where nothing: its patches are then unknown.
  std::string Problem;
};

struct Segment {
  /// Where the segment table places the segment's bytes in the file, and
  /// how many, up to 64 KiB; 0 where it places none, and the segment starts
  /// zero-filled.  Problem says when the file does not hold them.
  uint32_t FileOffset = 0;
  uint32_t FileBytes = 0;
  uint16_t Flags = 0;
  /// The bytes the loader allocates, as the table states it (0 read as
  /// 64 KiB).
  uint32_t MinAlloc = 0;
  std::vector<Relocation> Relocations;
  /// Why the file's bytes or relocation records of the segment cannot be
  /// read, empty where they can.
  std::string Problem;

  bool isData() const { return Flags & segment_flags::Data; }
};

struct Entry {
  uint16_t Ordinal = 0;
  /// The segment (1-based) the entry point is in, as the table states it;
  /// none for a constant.
  std::optional<uint8_t> Segment;
  /// The offset in the segment, or a constant's value.
  uint16_t Offset = 0;
  uint8_t Flags = 0;
  /// Whether the segment is movable, and the entry is reached through the
  /// module's entry table.
  bool Movable = false;
  /// The name the resident or non-resident name table gives the ordinal.
  std::string Name;
  bool ResidentName = false;
};

/// A name a name table gives an ordinal no entry has.
struct UnboundName {
  std::string Name;
  uint16_t Ordinal = 0;
  bool Resident = false;
};

struct Resource {
  /// Where the file holds the resource, and its bytes.
  uint32_t FileOffset = 0;
  uint32_t FileBytes = 0;
  uint16_t Flags = 0;
  /// The resource's integer identifier, or its name.
  std::optional<uint16_t> Id;
  std::string Name;
};

/// The name Windows gives resource type \p Id (`dialog` for 5), or empty.
llvm::StringRef resourceTypeName(uint16_t Id);

struct ResourceType {
  /// The type's integer identifier (RT_DIALOG is 5), or its name.
  std::optional<uint16_t> Id;
  std::string Name;
  std::vector<Resource> Resources;
};

struct Module {
  uint8_t LinkerVersion = 0;
  uint8_t LinkerRevision = 0;
  uint16_t Flags = 0;
  TargetSystem System = TargetSystem::Unknown;
  uint8_t OtherFlags = 0;
  /// The expected Windows version, major in the high byte.
  uint16_t WindowsVersion = 0;
  /// The automatic data segment (1-based) as the header states it: 0, or a
  /// number past the segment table, for none.  A linker writes one past the
  /// table for a library of a single data segment that has no data.
  uint16_t AutoDataSegment = 0;
  uint16_t HeapBytes = 0;
  uint16_t StackBytes = 0;
  /// Where execution starts (CS:IP) and the initial stack (SS:SP), by
  /// segment number (1-based) and offset, as the header states them;
  /// segment 0 for none.
  uint16_t EntrySegment = 0;
  uint16_t EntryOffset = 0;
  uint16_t StackSegment = 0;
  uint16_t StackOffset = 0;
  /// The shift that turns a sector number into a file offset.
  uint16_t AlignShift = 0;
  /// Where the NE header is in the file.
  uint32_t HeaderOffset = 0;
  /// The module's name and description: the first entries of the resident
  /// and the non-resident name tables.
  std::string Name;
  std::string Description;
  std::vector<Segment> Segments;
  /// The modules it imports from, as Relocation::Module counts them.
  std::vector<std::string> ModuleReferences;
  /// Its entry points by ordinal; unused ordinals are left out.
  std::vector<Entry> Entries;
  /// The names its name tables give ordinals no entry has.
  std::vector<UnboundName> UnboundNames;
  /// A Windows module's resources by type.  An OS/2 module's resources are
  /// its last segments, which the segment table lists.
  std::vector<ResourceType> Resources;
  /// Why the resource table cannot be read, empty where it can.
  std::string ResourceProblem;

  bool isLibrary() const { return Flags & module_flags::Library; }
};

/// Whether \p Bytes are a DOS executable whose new header is an NE one.
bool hasNEHeader(llvm::ArrayRef<uint8_t> Bytes);

/// The system the NE header of \p Bytes says the module is for, read from
/// the header alone, as identifying a file asks; an error where the file
/// holds no whole NE header.
llvm::Expected<TargetSystem> readTargetSystem(llvm::ArrayRef<uint8_t> Bytes);

/// Reads the NE module \p Bytes hold.
llvm::Expected<Module> parseModule(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::ne

#endif // NEVERD_LOADER_NE_NEMODULE_H
