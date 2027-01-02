//===- X86LinuxPatchSites.h - Linked Linux x86 sites -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_X86LINUXPATCHSITES_H
#define NEVERD_LOADER_X86LINUXPATCHSITES_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace llvm::object {
class ELFObjectFileBase;
}

namespace neverd {
struct BinaryImage;

/// An ordinary RET or a direct transfer to a bare RET, never RET imm.
bool isX86LinuxPlainReturn(const BinaryImage &Image, va_t Target);

/// One linked .altinstructions site. Both offsets are relative to their
/// own fields. Preserve the packed feature/flag width when reassembling.
struct X86LinuxAlternative {
  va_t Site;
  va_t Replacement;
  uint32_t Feature;
  uint8_t FeatureBytes;
  uint8_t SiteSize;
  uint8_t ReplacementSize;
};

/// For a proven physical leaf only. Reject multiple, overlapping or
/// partially contained alternatives, including ambiguous table formats.
std::optional<X86LinuxAlternative>
x86LinuxSingleAlternative(const BinaryImage &Image, const Symbol &Function);

/// A linked __mcount_loc record and a direct call to __fentry__ at
/// the entry (optionally after the branch-target marker).
bool isX86LinuxTracedEntry(const BinaryImage &Image, va_t Entry);

/// Target encoded in an intact x86 Linux JMP + UD1 static-call slot.
std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             const Symbol &S);

/// Look up an already indexed slot without rescanning the symbol table.
/// The encoded target is the linked initializer, not a permanent binding.
std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             va_t Entry);

/// Inlining would remove a patch point or change its observed return PC.
bool isX86LinuxPatchableEntry(const BinaryImage &Image, va_t Entry);

/// Immutable evidence from the linked ELF. File == InvalidVA denotes a
/// compact bug_entry. Only BUGFLAG_WARNING permits resumption.
struct X86LinuxBugEntry {
  va_t Site;
  va_t Record;
  va_t File;
  uint16_t Line;
  uint16_t Flags;
};

using X86LinuxWarning = X86LinuxBugEntry;

struct X86LinuxJumpLabel {
  va_t Site;
  va_t Record;
  va_t Target;
  va_t KeyAndFlags;
  uint8_t Size;
  bool Taken;
};

/// A field-relative fixup with a known register result.
/// The lifter verifies the instruction and the success path before use.
struct X86LinuxRegisterFixup {
  va_t Site;
  va_t Record;
  va_t Fixup;
  unsigned Register;
  int16_t Value;
  enum class Kind : uint8_t { Immediate, TrapNumber, Sgx } Handler;
};

struct X86LinuxPatchSites {
  // A user patch can invalidate the table after the loader indexed it.
  va_t FtraceTableStart = 0;
  uint64_t FtraceTableSize = 0;
  std::vector<va_t> FtraceSites;
  std::vector<va_t> StaticCallEntries;

  // Sorted, contiguous .rel[a].<code> runs already held by the image.
  // A missing field in a stripped image is not evidence of a scalar.
  struct RelocationRun {
    size_t First;
    size_t Count;
  };
  llvm::DenseMap<va_t, RelocationRun> CodeRelocations;
  // Exact named table extents proved by the retained .rodata relocations.
  llvm::DenseMap<va_t, uint64_t> PointerArrays;

  // Owner and target are both significant: one section's one-past label
  // may share its address with the next section's first object.
  std::map<std::pair<va_t, va_t>, std::string> SectionLabels;

  const std::string *sectionLabel(va_t Owner, va_t Address) const {
    auto It = SectionLabels.find({Owner, Address});
    return It == SectionLabels.end() ? nullptr : &It->second;
  }

  // A section relocation may name a local function by its offset. Only a
  // stated function boundary can turn that offset into a callback.
  llvm::DenseSet<va_t> CallbackEntries;
  llvm::DenseMap<va_t, uint64_t> CallbackRecords;
  // Initial contents only: registration and paravirtual patching may
  // replace these entries before an indirect call reads the record.
  std::set<va_t> CallbackInitializers;

  /// Section owning a linked absolute immediate at the end of the decoded
  /// instruction, or the exact assembly label in a stated code extent.
  /// The operand role and width come from the decoder.
  /// CursorBase is supplied only for a proven array bound (one-past
  /// or last element). A named relocation must identify that exact array.
  /// Register moves and runtime callback comparisons need a named
  /// function. A section addend alone cannot establish this identity.
  std::optional<va_t> immediateOwner(const BinaryImage &Image, va_t At,
                                     unsigned Size, unsigned Width, va_t Target,
                                     va_t CursorBase = InvalidVA,
                                     bool RequireNamedCode = false) const;

  /// Two retained AMD64 fields name the first and one-past bytes of a
  /// data section. For executable text, the index subtraction must also
  /// name the very same first byte. The limit itself need not be mapped.
  struct ExtentField {
    va_t At;
    unsigned Size;
    va_t Target;
  };
  bool isSectionExtent(const BinaryImage &Image, ExtentField First,
                       ExtentField Last,
                       std::optional<ExtentField> TextSub = std::nullopt) const;

  /// Match the absolute destination of an i386 store to an initialized
  /// assembly pointer. The source immediate still needs its own relocation.
  bool assemblyStoreDestination(const BinaryImage &Image, va_t At,
                                unsigned Size, va_t Slot, va_t Target) const;

  /// The decoder proved an AMD64 ADD to the source register. Require
  /// independently linked fields for both the object and its direct use.
  std::optional<va_t> copySourceOwner(const BinaryImage &Image, va_t At,
                                      unsigned Size, va_t Target) const;

  /// A retained i386 field names an assembly data label, not a sized
  /// object. Only an independent indexed read of the same symbol can
  /// anchor a biased read cursor there.
  struct DataLabel {
    va_t Base;
    uint32_t Table, Symbol, NameOffset;
    uint16_t Section;
    bool operator==(const DataLabel &) const = default;
  };
  std::optional<DataLabel> indexedDataLabel(const BinaryImage &Image, va_t At,
                                            unsigned Size, va_t Target) const;

  /// A full text operand and a biased use of its first byte (amd64)
  /// or the byte past its terminator (i386). Both need their own field.
  std::optional<va_t> literalSuffixOwner(const BinaryImage &Image, va_t Start,
                                         uint64_t Length, va_t Full,
                                         unsigned FullSize, va_t Part,
                                         unsigned PartSize) const;

  /// The instruction is inside a section with a retained, ordered table
  /// of relocations and none of its fields has an entry in that table.
  bool hasUnrelocatedInstruction(const BinaryImage &Image, va_t At,
                                 unsigned Size) const;
  bool hasUnrelocatedLea(const BinaryImage &Image, va_t At,
                         unsigned Size) const;

  bool hasFtraceSites(const BinaryImage &Image) const;
  std::vector<X86LinuxWarning> Warnings;
  std::vector<X86LinuxBugEntry> FatalBugs;
  std::vector<X86LinuxJumpLabel> Jumps;
  std::vector<X86LinuxRegisterFixup> RegisterFixups;

  // A cold symbol is still a selectable entry. An unambiguous parent
  // permits a direct edge; a table needs its own label-set proof below.
  struct ColdPart {
    va_t Parent;
    uint64_t ParentSize;
    uint64_t Size;
  };
  llvm::DenseMap<va_t, ColdPart> ColdParts;
  // Per parent, the unique retained object mixing its internal labels
  // with a named cold continuation. Not general function pointers.
  struct LabelTable {
    va_t Base;
    va_t Cold;
    uint64_t Bytes;
  };
  llvm::DenseMap<va_t, LabelTable> LabelTables;
  // A format's position, grammar and the fixed ABI are separate facts.
  // In particular alloc_workqueue takes the format before two integers.
  struct Logger {
    uint8_t FixedCount;
    bool ReturnsValue;
    enum class Prefix : uint8_t {
      Context,
      Bounded,       // buffer, size_t
      Allocating,    // optional context, gfp_t; returns a string
      ModuleLine,    // module, u32 line, optional acpi_status
      ContextInt,    // context, signed error or offset
      WaitFlag,      // bool wait
      Workqueue,     // format, unsigned flags, int max_active
      Thread,        // function, data, int node, format
      LogLevel,      // log, prefix, char level, format
      TypeDetail,    // verifier, type, bool details, format
      MemberDetail,  // verifier, type, member or section info, format
      LeadingWord,   // xenbus transaction id or gfp_t, pointers, format
      ContextOffset, // verifier, u32 offset, format
      Device,        // class, parent, dev_t, data, format
      Factory,       // pointers, format; returns a pointer
      Clock,         // clock, connection id, optional device format
      Kobject,       // object, optional type/parent, optional name format
      Worker,        // optional int cpu, unsigned flags, format
      Audit,         // audit context, gfp_t, int type, format
      CursorReader,  // consumes an integer after forwarding the list
      FacilityLevel, // int facility, int level, format
      ContextInts,   // context, int depth, int error, format
      Predefined,    // module, u32 line, path, u16 flags, format
      DynamicName,   // char buffer, int length; returns a string
      SignedBounded  // buffer, ssize_t
    };
    Prefix Form = Prefix::Context;
    bool Scan = false;

    unsigned formatIndex() const {
      return Form == Prefix::Workqueue ? 0 : FixedCount - 1;
    }
  };
  llvm::DenseMap<va_t, Logger> Loggers;
  // The linker-proved prefix of a mixed .rodata preceding __ro_after_init.
  std::pair<va_t, va_t> LogData;
  // Set only for a unique linked __x86_return_thunk. Check the bytes
  // again on use, since the user can patch either end of the jump.
  va_t ReturnThunk = InvalidVA;
  bool isReturnThunkJump(const BinaryImage &Image, va_t Site, unsigned Size,
                         va_t Destination) const;
  va_t FtraceProbe = InvalidVA;
  bool isPreservingProbe(const BinaryImage &Image, va_t Entry, va_t Site,
                         va_t Destination) const;
  bool isVoidLogger(va_t Entry) const {
    const auto It = Loggers.find(Entry);
    return It != Loggers.end() && !It->second.ReturnsValue;
  }

  // A label inside an assembly body has its own link identity, not
  // necessarily its own extent. Neither fact makes it a function.
  struct AssemblyLabel {
    size_t SymbolIndex;
    va_t Begin;
    uint64_t Size;
  };
  llvm::DenseMap<va_t, AssemblyLabel> AssemblyLabels;
  const Symbol *assemblyLabel(const BinaryImage &Image, va_t Target) const;

  // Linked text initializers only. They establish neither an immutable
  // value nor the role of an indexed load or a call through another field.
  std::set<va_t> StringInitializers;

  // Guard is the displacement of the per-CPU word, not a flat address.
  // Only a comparison leading to Failure can establish a protector check.
  struct StackProtector {
    va_t Guard;
    va_t Failure;
  };
  std::optional<StackProtector> Protector;
};

/// A complete linked list head with both initial links to itself.
/// This proves the object's identity, not the contents of a runtime load.
bool isX86LinuxCircularListHead(const BinaryImage &Image, va_t Head);

/// Immutable, unpatched table and both function extents.
const X86LinuxPatchSites::LabelTable *
x86LinuxLabelTable(const BinaryImage &Image, va_t Parent);

/// Linked cold entry and its owner, if both code ranges are unpatched.
const X86LinuxPatchSites::ColdPart *x86LinuxColdPart(const BinaryImage &Image,
                                                     va_t Entry);

/// Linker range, also available before construction of the patch index.
std::pair<va_t, va_t> x86LinuxLogData(const BinaryImage &Image);

/// Require every byte (including the terminator) to be stable at runtime.
bool isX86LinuxLogData(const BinaryImage &Image, va_t Addr, uint64_t Size);

/// Known fixed-arity kernel interfaces that consume a path or service
/// name by content, without retaining its address.
bool isX86LinuxPathArgument(const BinaryImage &Image, va_t Target,
                            unsigned Arity, unsigned Index);

/// Read once before discovery; consumers must check byte-patch invalidation.
void readX86LinuxPatchSites(
    BinaryImage &Image, const llvm::object::ELFObjectFileBase *File = nullptr);

} // namespace neverd

#endif // NEVERD_LOADER_X86LINUXPATCHSITES_H
