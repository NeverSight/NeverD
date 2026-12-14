//===- X86LinuxPatchSites.h - Linked Linux x86 sites -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_X86LINUXPATCHSITES_H
#define NEVERD_LOADER_X86LINUXPATCHSITES_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <vector>

namespace llvm::object {
class ELFObjectFileBase;
}

namespace neverd {
struct BinaryImage;

/// An ordinary RET or a direct transfer to a bare RET, never RET imm.
bool isX86LinuxPlainReturn(const BinaryImage &Image, va_t Target);

/// Immutable evidence from the linked ELF. File == InvalidVA denotes a
/// compact bug_entry. Fatal BUG entries keep ordinary UD2 semantics.
struct X86LinuxWarning {
  va_t Site;
  va_t Record;
  va_t File;
  uint16_t Line;
  uint16_t Flags;
};

struct X86LinuxJumpLabel {
  va_t Site;
  va_t Record;
  va_t Target;
  va_t KeyAndFlags;
  uint8_t Size;
  bool Taken;
};

/// A field-relative fixup writing either an immediate or the trap number.
/// The lifter verifies the instruction and the success path before use.
struct X86LinuxRegisterFixup {
  va_t Site;
  va_t Record;
  va_t Fixup;
  unsigned Register;
  int16_t Value;
  bool TrapNumber;
};

struct X86LinuxPatchSites {
  std::vector<X86LinuxWarning> Warnings;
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
  // _printk and __warn_printk have identical fixed parameters but
  // different result contracts. The format is the last fixed parameter.
  struct Logger {
    uint8_t FixedCount;
    bool ReturnsValue;
    // The final fixed argument is the format. Earlier arguments are
    // not necessarily pointers even when their carriers are pointer-sized.
    enum class Prefix : uint8_t {
      Context,
      Bounded,    // buffer, size_t
      Allocating, // optional context, gfp_t; returns a string
      ModuleLine, // module, u32 line, optional acpi_status
      ContextInt, // context, signed error or offset
      WaitFlag    // bool wait
    };
    Prefix Form = Prefix::Context;
  };
  llvm::DenseMap<va_t, Logger> Loggers;
  bool isVoidLogger(va_t Entry) const {
    const auto It = Loggers.find(Entry);
    return It != Loggers.end() && !It->second.ReturnsValue;
  }
};

/// Read once before discovery; consumers must check byte-patch invalidation.
void readX86LinuxPatchSites(
    BinaryImage &Image, const llvm::object::ELFObjectFileBase *File = nullptr);

} // namespace neverd

#endif // NEVERD_LOADER_X86LINUXPATCHSITES_H
