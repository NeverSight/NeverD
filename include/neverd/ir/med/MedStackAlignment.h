//===- MedStackAlignment.h - Proven entry-stack alignment -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDSTACKALIGNMENT_H
#define NEVERD_IR_MED_MEDSTACKALIGNMENT_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedIntegerReturnRange.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace neverd {

/// How execution reaches \p Func when the image says the kernel enters its
/// address as \p AtEntry.  The kernel leaves no return address at a process
/// entry point, so code there that returns was called instead: a test harness
/// or a loader can call an image's entry point as a function.  A function
/// whose own unwind record begins below the error code of a processor
/// exception is entered like a process wherever it stands: with an aligned
/// stack pointer and no return address (x64EntersBelowAnErrorCode).  So is
/// one that reads the stack it is entered on with accesses that fault unless
/// their address is aligned, would fault at each of them behind a call, and
/// never returns by the word it was entered on: code that resumes a saved
/// context jumps to it with the stack pointer at the record it reads (the
/// kernel's processor startup stub).
StackEntryKind functionEntryKind(const MedFunc &Func, StackEntryKind AtEntry,
                                 Arch Architecture = Arch::Unknown,
                                 BinaryFormat Format = BinaryFormat::Unknown);

/// A synthetic PE32 runtime-entry definition, with its full register carrier.
bool hasValidRegistrationRootShape(const MedOp &Op);

/// A direct established frame and its continuation have exact entry-stack
/// offsets. Realigned frames and private callback stacks deliberately do not.
std::optional<int64_t> registrationRootEntryStackOffset(const MedOp &Op);

/// In source mode, simplify an alignment mask only when its operand is an
/// exact offset from an authenticated entry stack pointer and the target ABI
/// fixes every bit discarded by the mask for a function entered as \p Entry.
void simplifyProvenStackAlignment(MedFunc &Func, Arch Architecture,
                                  BinaryFormat Format,
                                  StackEntryKind Entry = StackEntryKind::Call);

/// The offset of \p Value from the authenticated entry stack pointer, when
/// copies, constant adjustments and proven low address bits define it from that
/// pointer.
std::optional<int64_t>
entryStackOffset(const MedFunc &Func, const MedVar &Value, Arch Architecture,
                 BinaryFormat Format,
                 StackEntryKind Entry = StackEntryKind::Call);

/// The register bias that may be omitted from both synthetic storage
/// layouts. Zero unless every access fits in the allocated private bytes.
int64_t privateFrameBias(const MedFunc &Func, Arch Architecture,
                         BinaryFormat Format);

/// entryStackOffset of each of \p Values, by one proof over \p Func.
std::vector<std::optional<int64_t>>
entryStackOffsets(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                  Arch Architecture, BinaryFormat Format,
                  StackEntryKind Entry = StackEntryKind::Call);

/// entryStackOffset of the values of \p Func, by one proof built at the first
/// query. It keeps what it proved and what it failed to prove: adding,
/// removing, moving or changing an operation, an operand or a PHI requires a
/// new one.
class EntryStackOffsetProof {
public:
  EntryStackOffsetProof(const MedFunc &Func, Arch Architecture,
                        BinaryFormat Format,
                        StackEntryKind Entry = StackEntryKind::Call);
  ~EntryStackOffsetProof();
  EntryStackOffsetProof(const EntryStackOffsetProof &) = delete;
  EntryStackOffsetProof &operator=(const EntryStackOffsetProof &) = delete;

  bool provesFor(Arch A, BinaryFormat F, StackEntryKind E) const {
    return A == Architecture && F == Format && E == Entry;
  }
  std::optional<int64_t> offset(const MedVar &Value);

  /// Both addresses name the same bytes strictly below entry SP. A stronger
  /// alignment can leave the absolute offset unknown; the two expressions
  /// must then agree on the realignment origin as well as the displacement.
  bool samePrivateSlot(const MedVar &A, const MedVar &B, uint16_t Bytes);

  struct Alternatives {
    std::vector<int64_t> Offsets;
    std::vector<const PhiNode *> Joins;
  };

  /// The distinct, individually proven offsets selected by a PHI/copy graph
  /// and the joins it traversed. No result for unknown sources or a bounded
  /// dynamic displacement that does not name individual places.
  std::optional<Alternatives> fixedAlternatives(const MedVar &Value);

private:
  class Proof;
  Proof *proof();
  const MedFunc &Func;
  Arch Architecture;
  BinaryFormat Format;
  StackEntryKind Entry;
  std::unique_ptr<Proof> Built;
};

/// Inclusive bounds on a pointer's signed displacement from entry SP. A
/// dynamic allocation can have bounds without having an exact stack offset.
struct EntryStackOffsetRange {
  int64_t Min;
  int64_t Max;
};

/// Bounded dynamic displacements and PHI alternatives rooted at entry SP.
/// Unanchored cycles, unbounded arithmetic and offset overflow stay unknown.
std::vector<std::optional<EntryStackOffsetRange>>
entryStackOffsetRanges(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                       Arch Architecture, BinaryFormat Format,
                       StackEntryKind Entry = StackEntryKind::Call,
                       const MedCallReturnRanges *CallReturns = nullptr);

/// The largest displacement from entry SP each of \p Values can have, where
/// copies, bounded displacements, alignment masks and joins define it and no
/// cycle among them can raise it. A dynamic allocation in a loop has such a
/// bound without a lower one.
std::vector<std::optional<int64_t>>
entryStackOffsetUpperBounds(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                            Arch Architecture, BinaryFormat Format,
                            StackEntryKind Entry = StackEntryKind::Call,
                            const MedCallReturnRanges *CallReturns = nullptr);

/// Displacements from entry SP modulo a power-of-two \p Alignment >= 2 smaller
/// than the native address space. Masked dynamic sizes can retain a residue
/// without bounds. Native-width wrapping preserves this residue; it does not
/// establish an exact offset, a nonwrapping interval or a nonnegative size.
std::vector<std::optional<uint64_t>>
entryStackOffsetResidues(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                         Arch Architecture, BinaryFormat Format,
                         uint64_t Alignment,
                         StackEntryKind Entry = StackEntryKind::Call);

/// Full-width SP definitions in the entry block that align an authenticated
/// entry-stack offset. Each definition is a distinct frame origin; this does
/// not establish a constant displacement from the unaligned entry SP.
std::vector<MedVar> entryStackRealignmentRoots(const MedFunc &Func,
                                               Arch Architecture,
                                               BinaryFormat Format);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDSTACKALIGNMENT_H
