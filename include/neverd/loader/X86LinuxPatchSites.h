//===- X86LinuxPatchSites.h - Linked Linux x86 sites -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_X86LINUXPATCHSITES_H
#define NEVERD_LOADER_X86LINUXPATCHSITES_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace llvm::object {
class ELFObjectFileBase;
}

namespace neverd {
struct BinaryImage;

/// An ordinary RET or a direct transfer to a bare RET, never RET imm.
bool isX86LinuxPlainReturn(const BinaryImage &Image, va_t Target);

/// A linked __mcount_loc record and a direct call to __fentry__ at
/// the entry (optionally after the branch-target marker).
bool isX86LinuxTracedEntry(const BinaryImage &Image, va_t Entry);

/// Target encoded in an intact x86 Linux JMP + UD1 static-call slot.
std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             const Symbol &S);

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

  /// Section owning a linked absolute data immediate at the end of the
  /// decoded instruction. The operand role and width come from the decoder.
  std::optional<va_t> dataImmediateOwner(const BinaryImage &Image, va_t At,
                                         unsigned Size, unsigned Width,
                                         va_t Target) const;

  bool hasUnrelocatedLea(const BinaryImage &Image, va_t At,
                         unsigned Size) const;

  bool hasFtraceSites(const BinaryImage &Image) const;
  std::vector<X86LinuxWarning> Warnings;
  std::vector<X86LinuxBugEntry> FatalBugs;
  std::vector<X86LinuxJumpLabel> Jumps;
  std::vector<X86LinuxRegisterFixup> RegisterFixups;

  // A cold symbol is still a selectable entry. Only a direct jump from
  // the matching live parent or the part itself may continue in its frame.
  struct ColdPart {
    va_t Parent;
    uint64_t ParentSize;
    uint64_t Size;
  };
  llvm::DenseMap<va_t, ColdPart> ColdParts;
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
};

/// A complete linked list head with both initial links to itself.
/// This proves the object's identity, not the contents of a runtime load.
bool isX86LinuxCircularListHead(const BinaryImage &Image, va_t Head);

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
