//===- FuncDetectorDetail.h - Per-arch function scanners --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal declarations shared between FuncDetector.cpp and the
/// architecture-specific scanners (FuncDetectorX86.cpp, FuncDetectorARM.cpp,
/// FuncDetectorAArch64.cpp).  Not a public header.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_FUNCDETECTORDETAIL_H
#define NEVERD_IR_LOW_FUNCDETECTORDETAIL_H

#include "neverd/decode/Decoder.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
class InternalNoReturnIndex;

namespace libc {
class NoReturnTargetIndex;
} // namespace libc

namespace func_detect_detail {

/// Internal unwind marker; the public controlled detector translates it to
/// nullopt only after every scan worker has joined.
struct DiscoveryCancelled {};

struct Cancellation {
  const std::function<bool()> &Probe;
  mutable std::atomic<bool> Requested{false};

  void check() const {
    if (Requested.load(std::memory_order_relaxed) || (Probe && Probe())) {
      Requested.store(true, std::memory_order_relaxed);
      throw DiscoveryCancelled{};
    }
  }
};

inline void checkCancellation(const Cancellation *Control) {
  if (Control)
    Control->check();
}

/// The index of the code owners of an image that does not change while its
/// functions are looked for, made when a candidate first asks. Without it each
/// question goes over every symbol. Scan workers may share it.
struct CodeOwners {
  const BinaryImage &Image;
  mutable std::once_flag Once;
  mutable std::optional<ExecutableCodeOwnerIndex> Index;

  const ExecutableCodeOwnerIndex *get() const {
    std::call_once(Once, [&] { Index.emplace(Image); });
    return &*Index;
  }
};

/// One step of the x86 call-target sweep: the instruction (or the byte that
/// does not decode) at \p Addr, where the sweep goes next, and the direct
/// call target and linked PE code address it found there.
struct CallScanStep {
  va_t Addr = 0;
  va_t Next = 0;
  va_t Target = InvalidVA;
  va_t CodeTarget = InvalidVA;
};

/// Sort the destinations found across scan pieces and retain each once.
void sortUniqueCallTargets(std::vector<va_t> &Targets);

/// Bytes owned by one executable section of one executable segment, or
/// by one section-less executable segment, with no intervening data. Thus
/// BinaryImage::hasExecutableCodeOwnerRange accepts every byte range inside
/// it.  Lo == Hi when there is none.
struct CodeInterval {
  va_t Lo = 0;
  va_t Hi = 0;

  bool contains(va_t Address, uint64_t Size) const {
    return Size && Address >= Lo && Address < Hi && Size <= Hi - Address;
  }
};

/// The widest such stretch around \p Addr.
CodeInterval codeIntervalAround(const BinaryImage &Img, va_t Addr);

/// Tail targets of linked x64 PE adapters whose complete unwind record and
/// entire instruction sequence prove a restored caller frame. Only existing
/// entries may supply this evidence; targets still need ordinary verification.
/// \p Names, when given, answers which callees never return, as
/// libc::isNoReturnTarget does.
std::map<va_t, va_t>
checkedUnwindTailTargetsX64(const BinaryImage &Img,
                            const std::set<va_t> &Entries,
                            const libc::NoReturnTargetIndex *Names,
                            const Cancellation *Control = nullptr);

/// A call-target sweep of one immutable segment with a fixed decode bound.
class X86CallScan {
public:
  X86CallScan(const BinaryImage &Img, Decoder &Dec, const Segment &Seg,
              va_t Start, va_t End);
  /// Return the step at Cur. The parallel merge can resume at a new boundary.
  std::optional<CallScanStep> step(va_t Cur) {
    // A cached prefix already fits the segment and the scan bound. Most
    // steps in it need only advance the instruction boundary.
    if (Cur == Next && !Dec.detailEnabled() && !Dec.textEnabled() &&
        hasLengthOnlyStep())
      return takeLengthOnlyStep();
    return readStep(Cur);
  }

  /// Visit each boundary in order, up to the first one at or beyond
  /// Stop. The caller records the evidence without changing the decoder.
  template <typename Visitor>
  va_t sweep(va_t Cur, va_t Stop, const Cancellation *Control, Visitor Visit) {
    while (Cur < Stop) {
      checkCancellation(Control);
      const auto Step = step(Cur);
      if (!Step)
        break;
      Visit(*Step);
      Cur = Step->Next;
      // A cancellation probe must still see every step. Otherwise all
      // the lengths before the next operand of interest are ready.
      if (Control)
        continue;
      while (Cur < Stop && hasLengthOnlyStep()) {
        Visit(takeLengthOnlyStep());
        Cur = Next;
      }
    }
    return Cur;
  }

private:
  // Decoder::classifyX86Prefix packs the length into the low byte.
  static unsigned id(uint32_t Item) { return Item >> 8; }
  static unsigned length(uint32_t Item) { return Item & 0xff; }
  static bool mayNameCode(unsigned Id) {
    return Id == X86_INS_CALL || Id == X86_INS_LEA;
  }
  bool hasLengthOnlyStep() const {
    return Index < Count && !mayNameCode(id(Instructions[Index]));
  }
  CallScanStep takeLengthOnlyStep() {
    const va_t Addr = Next;
    Next += length(Instructions[Index++]);
    return {Addr, Next};
  }
  std::optional<CallScanStep> readStep(va_t Cur);

  const BinaryImage &Img;
  Decoder &Dec;
  const Segment &Seg;
  va_t End;
  CodeInterval Known;
  // Only the entries in [Index, Count) starting at Next are reusable.
  std::array<uint32_t, 64> Instructions;
  size_t Index = 0;
  size_t Count = 0;
  va_t Next = 0;
};

/// Functions x86-64 code takes the address of with RIP-relative `lea`, such
/// as main handed to __libc_start_main: each target that starts with a
/// prologue, for the bounded decoder to verify.  For images with no other
/// function metadata, binary files.
void scanCodePointersX64(const BinaryImage &Img, Decoder &Dec,
                         std::set<va_t> &Out,
                         const Cancellation *Control = nullptr);

/// The code an i386 instruction names through a relocated four-byte
/// immediate, such as `push offset handler` or `mov [esi+10h], offset
/// callback`: (instruction, target) pairs, in sweep order.  A relocated
/// displacement names memory the instruction reads or writes, not code to
/// run, and is left out. Indexed dispatch storage is authenticated separately
/// by the loader; ordinary data references do not grant table ownership.
/// FrameUses records pushes and stores of an exact, owned EBP frame
/// address whose relocation agrees with the encoded immediate.
void scanCodeAddressImmediatesX86(const BinaryImage &Img, Decoder &Dec,
                                  std::vector<std::pair<va_t, va_t>> &Out,
                                  std::vector<std::pair<va_t, va_t>> &FrameUses,
                                  const Cancellation *Control = nullptr);

/// A stack argument load that can also be a reload inside another frame.
bool isX86StackReload(const BinaryImage &Img, va_t Addr);

/// Whether the x86 instruction at \p Insn lets the code address its
/// immediate names escape: `push imm32` passes it as an argument and
/// `mov dword ptr [mem], imm32` stores it.  A register load of it, such as a
/// catch block's `mov eax, offset continuation`, does not.
bool isX86EscapingCodeImmediate(const BinaryImage &Img, va_t Insn);

/// A linked Win64 frame passes a full code address beyond its unwind range
/// in a register or a stack argument used as a call target. The caller
/// still checks label reachability.
bool passesX64CodeAddress(const BinaryImage &Img, Decoder &Dec, va_t Entry,
                          va_t Insn, va_t Target, const std::set<va_t> &Calls,
                          const Cancellation *Control);

void scanSegmentCallsX86(const BinaryImage &Img, Decoder &Dec,
                         const Segment *Seg, va_t Start, va_t End,
                         std::set<va_t> &Out,
                         std::vector<std::pair<va_t, va_t>> &CodeAddresses,
                         const Cancellation *Control = nullptr);
void scanSegmentCallsARM(const BinaryImage &Img, Decoder &Dec,
                         const Segment *Seg, va_t Start, va_t End,
                         std::set<va_t> &Out,
                         const Cancellation *Control = nullptr);
/// A Thumb leaf that tail-calls through one independently relocated,
/// writable data word. The word remains a runtime load.
bool isThumbWordTailCall(const BinaryImage &Img, va_t Entry);
/// The routines that code of one instruction state reaches only by a jump:
/// the targets of the unconditional direct jumps that leave the routine
/// they are in, added to \p Out. \p Entries are the routine starts other
/// evidence names. Each routine's instructions are read from its start
/// along its own branches as far as the next start known. A routine is one
/// run of code, so a jump of it to before its start, or past the next
/// start, goes to a routine of its own, as a call compiled into a jump
/// does; each start found bounds a routine and is read in turn.
void findARMTailJumpTargets(const BinaryImage &Img, Decoder &Dec,
                            const std::set<va_t> &Entries, std::set<va_t> &Out,
                            const Cancellation *Control = nullptr);
/// Local MIPS GOT slots used as the high part of a linked call address.
std::set<va_t> adjustedMIPSGOTPages(const BinaryImage &Img, Decoder &Dec,
                                    const Cancellation *Control);
void scanSegmentCallsMIPS(const BinaryImage &Img, Decoder &Dec,
                          const Segment *Seg, va_t Start, va_t End,
                          std::set<va_t> &Out,
                          const Cancellation *Control = nullptr);
/// Phase-local AArch64 entry evidence, merged before admitting markers.
struct AArch64EntryScan {
  /// Direct calls name four-byte aligned targets, apart from the rejected
  /// InvalidVA result. Neither DenseSet sentinel is an aligned address.
  llvm::DenseSet<va_t> DirectTargets;
  /// Conditional targets packed into groups of aligned words by the worker
  /// that finds them. The complete map is the bitwise union of all scans.
  llvm::DenseMap<va_t, uint64_t> ConditionalTargets;
  void recordConditionalTarget(va_t Target);
  void recordReplacementTargets(const BinaryImage &Img);
  va_t lastConditionalTarget(va_t Marker) const;
  /// Marker addresses from every executable scan range.
  std::vector<va_t> EntryCandidates;
};
void scanSegmentCallsAArch64(const BinaryImage &Img, const Segment *Seg,
                             va_t Start, va_t End, AArch64EntryScan &Entries,
                             const Cancellation *Control = nullptr);
/// Require an entry marker following a terminator or a proven no-return
/// call. With a complete scan, check incoming edges and recover the
/// fallthrough prefix of an unlabelled marker in the kernel text index.
/// A direct or explicitly seeded address cannot be moved. Return InvalidVA
/// for an interior marker, not the next symbol in the image.
va_t aarch64EntryAtMarker(const BinaryImage &Img, va_t Addr,
                          const InternalNoReturnIndex &NoReturn,
                          const AArch64EntryScan *Scan = nullptr,
                          bool RecoverPrefix = false);

void scanELFIntegerCalls(const BinaryImage &Img, Decoder &Dec,
                         const Segment *Seg, va_t Start, va_t End,
                         std::set<va_t> &Out,
                         std::vector<std::pair<va_t, va_t>> &CodeAddresses,
                         const Cancellation *Control);

void recoverRISCVCallEntries(const BinaryImage &Img, Decoder &Dec,
                             llvm::ArrayRef<std::pair<va_t, va_t>> Pairs,
                             std::set<va_t> &Entries, std::set<va_t> &Calls,
                             const Cancellation *Control);

inline void scanSegmentCalls(const BinaryImage &Img, Decoder &Dec,
                             const Segment *Seg, va_t Start, va_t End,
                             std::set<va_t> &Out,
                             std::vector<std::pair<va_t, va_t>> &CodeAddresses,
                             const Cancellation *Control,
                             AArch64EntryScan &A64) {
  switch (Img.Arch) {
  case Arch::AArch64:
    scanSegmentCallsAArch64(Img, Seg, Start, End, A64, Control);
    return;
  case Arch::ARM:
    scanSegmentCallsARM(Img, Dec, Seg, Start, End, Out, Control);
    return;
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling) case Arch::Name:
#include "neverd/ELFIntegerTargets.def"
    scanELFIntegerCalls(Img, Dec, Seg, Start, End, Out, CodeAddresses, Control);
    return;
  case Arch::MIPS32:
  case Arch::MIPS32EL:
  case Arch::MIPS64O32:
  case Arch::MIPS64O32EL:
  case Arch::MIPS64EABIEL:
  case Arch::MIPS64:
  case Arch::MIPS64N32:
  case Arch::MIPS64N32EL:
  case Arch::MIPS64EL:
    scanSegmentCallsMIPS(Img, Dec, Seg, Start, End, Out, Control);
    return;
  case Arch::X86:
  case Arch::X64:
    scanSegmentCallsX86(Img, Dec, Seg, Start, End, Out, CodeAddresses, Control);
    return;
  default:
    scanSegmentCallsX86(Img, Dec, Seg, Start, End, Out, CodeAddresses, Control);
    return;
  }
}

} // namespace func_detect_detail
} // namespace neverd

#endif // NEVERD_IR_LOW_FUNCDETECTORDETAIL_H
