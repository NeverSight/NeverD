//===- NECode.h - The 16-bit code of an NE module's segments ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// List the 16-bit x86 code an NE module's code segments hold: decode it
/// from the module's entry point and the entries it exports, then from every
/// jump and call target a listed instruction names, through the relocations
/// far transfers take, and last, marked as candidates, from the targets of
/// internal relocations and the entries it does not export, which nothing
/// else reached: a linker makes such an entry for every far reference into a
/// movable segment, to data as well as to code.  Where a call or interrupt
/// returns to is decoded after every root and target of its tier, since a
/// call need not return.  Code may enter an instruction past its first byte
/// if it runs on in step with it, as a jump past a prefix does; any other
/// overlap is a conflict the listing states.  The relocations
/// check the listing: each location a proven instruction holds lies wholly
/// inside it after its first byte, as an operand does; a system fixup marks
/// the first byte of an x87 instruction.  The word routine lifter also
/// uses the proven instruction boundaries and near targets.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_NE_NECODE_H
#define NEVERD_LOADER_NE_NECODE_H

#include "neverd/loader/Limits.h"
#include "neverd/loader/NE/NEModule.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::ne {

/// How the listing came to decode at an address.
enum class RootKind : uint8_t {
  /// The module's entry point (CS:IP).
  EntryPoint,
  /// An entry of the entry table the module exports.
  Entry,
  /// A jump or call target a listed instruction names.
  Transfer,
  /// The target of an internal relocation, or an entry the module does not
  /// export, that no proven root reached.
  Candidate,
};

/// The name of \p Kind as a listing gives it (`entry point`, `candidate`).
llvm::StringRef rootKindName(RootKind Kind);

struct CodeRoot {
  /// The segment (1-based) and the offset in it.
  unsigned Segment = 0;
  uint16_t Offset = 0;
  RootKind Kind = RootKind::EntryPoint;
};

struct CodeInstruction {
  /// Where it is in its segment, and its bytes.
  uint16_t Offset = 0;
  uint8_t Length = 0;
  /// Its text in Intel syntax, as the decoder gives it for the module's
  /// bytes in the file; a near jump's or call's operand is the offset it
  /// goes to, wrapped within the segment.
  std::string Mnemonic;
  std::string Operands;
  /// The target of a direct near transfer in this segment, using the
  /// instruction pointer width of this instruction.
  std::optional<uint16_t> NearTarget;
  /// The segment's relocations (indices into Segment::Relocations) the
  /// loader patches in its bytes, where the format's rule holds: an
  /// operand's after its first byte, a system fixup's at its WAIT or NOP.
  std::vector<size_t> Fixups;
  /// Whether only a candidate root reached it.
  bool Candidate = false;
  /// The instruction it lies inside, ending with it, where code enters that
  /// instruction past its first byte: the relocations it holds are the
  /// enclosing instruction's.
  std::optional<uint16_t> Inside;
};

/// Where the listing could not go on: bytes that do not decode as an
/// instruction, an instruction out of step with one already listed, or a
/// transfer past the segment.
struct DecodeFailure {
  uint16_t Offset = 0;
  std::string Why;
  /// Whether only a candidate root led there.
  bool Candidate = false;
};

struct SegmentCode {
  /// The segment, 1-based.
  unsigned Segment = 0;
  /// Why the segment is not listed (a data segment, iterated bytes, bytes
  /// the file does not hold); empty where it is.
  std::string Skipped;
  /// Its listed instructions, by offset.
  std::vector<CodeInstruction> Instructions;
  /// Where the listing could not go on, by offset.
  std::vector<DecodeFailure> DecodeFailures;
  /// Relocation locations a proven instruction holds where the format's
  /// rule does not hold.
  std::vector<std::string> Problems;
  /// The segment's relocation locations: in proven instructions, in
  /// instructions only a candidate reached (and of those, the ones where the
  /// format's rule does not hold), and in bytes nothing reached.
  unsigned LocationsListed = 0;
  unsigned LocationsCandidate = 0;
  unsigned LocationsCandidateConflicting = 0;
  unsigned LocationsUnreached = 0;
};

struct CodeListing {
  /// One per segment of the module, in its order.
  std::vector<SegmentCode> Segments;
  /// The roots the listing decoded from, in the order it took them.
  std::vector<CodeRoot> Roots;
};

/// Lists the code of \p Module, which was read from \p Bytes.  Fails where
/// it would decode more than \p MaxInstructions instructions.
llvm::Expected<CodeListing>
listCode(const Module &Module, llvm::ArrayRef<uint8_t> Bytes,
         uint32_t MaxInstructions = limits::loader::kMaxNECodeInstructions);

} // namespace neverd::ne

#endif // NEVERD_LOADER_NE_NECODE_H
