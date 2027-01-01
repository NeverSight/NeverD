//===- Decoder.h - Capstone-based instruction decoder --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the Decoder class that wraps Capstone for instruction decoding
/// and lifting to LowIR, and the UnliftedInstruction exception for explicit
/// semantic refusal.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_DECODER_H
#define NEVERD_DECODE_DECODER_H

#include "neverd/decode/AArch64/AArch64DecodeContract.h"
#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowPreservedState.h"
#include "neverd/ir/low/LowUndefinedEffects.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/ARM/ThumbITState.h"

#include "llvm/ADT/ArrayRef.h"

#include <capstone/capstone.h>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace neverd {

class X86Lifter;
class ARMLifter;
class AArch64Lifter;
class MIPSLifter;

/// Thrown when the selected architecture cannot lift an instruction.
/// x86 refuses unsupported instructions in both strict and permissive modes.
class UnliftedInstruction : public std::runtime_error {
public:
  UnliftedInstruction(va_t Addr, const char *Mnem, const char *Ops)
      : std::runtime_error(formatMsg(Addr, Mnem, Ops)), TheAddr(Addr),
        TheMnemonic(Mnem ? Mnem : ""), TheOpStr(Ops ? Ops : "") {}

  va_t getAddr() const { return TheAddr; }
  const std::string &getMnemonic() const { return TheMnemonic; }
  const std::string &getOpStr() const { return TheOpStr; }

private:
  static std::string formatMsg(va_t A, const char *M, const char *O) {
    std::string S = "unlifted instruction at 0x";
    char Buf[32];
    snprintf(Buf, sizeof(Buf), "%llX", static_cast<unsigned long long>(A));
    S += Buf;
    S += ": ";
    S += (M ? M : "?");
    if (O && *O) {
      S += ' ';
      S += O;
    }
    return S;
  }
  va_t TheAddr;
  std::string TheMnemonic;
  std::string TheOpStr;
};

/// Exact raw words captured together for one AArch64 prefix occurrence.
struct AArch64PrefixWords {
  uint32_t Prefix;
  uint32_t Follower;
};

struct DecodedInsn {
  va_t Addr;
  uint16_t Size;
  uint32_t Id;
  /// Borrowed until the next decode attempt, reset or successful init of the
  /// producing Decoder. An owned snapshot must copy both cs_insn and cs_detail
  /// and retain the occurrence evidence below.
  cs_insn *Raw;
  /// Snapshot of PC+4 from the same decode buffer for an AArch64 MOVPRFX.
  /// Missing bytes never grant prefix semantics; this is not executed state.
  /// Classification-only decoding carries no pair evidence.
  std::optional<AArch64PrefixWords> AArch64Prefix = std::nullopt;
  /// Raw identity and operand availability captured by the producing decoder.
  /// Native decoding can supply complete detail without rendered text.
  std::optional<AArch64DecodeOccurrence> AArch64Occurrence = std::nullopt;
  /// A Release 6 conditional compact branch with a CTI at PC+4 faults only
  /// on the fallthrough path. An absent value means the follower was outside
  /// the supplied byte window. Disassembly still returns the physical head.
  std::optional<bool> MIPSForbiddenFollower;
  /// Available UD0 address bytes in the same code64 input window. Its
  /// disassembly boundary remains the size reported by the decoder.
  X86UD0FetchTail UD0Tail{};
};

/// A semantic unit with truthful physical-instruction identities. MIPS delayed
/// transfers own two snapshots because decoding the slot reuses Capstone's
/// instruction buffer. Other architectures retain their normal borrowed head.
struct DecodedExecutionUnit {
  DecodedInsn Head{};
  DecodedInsn Slot{};
  bool HasDelaySlot = false;

  DecodedExecutionUnit() = default;
  DecodedExecutionUnit(const DecodedExecutionUnit &) = delete;
  DecodedExecutionUnit &operator=(const DecodedExecutionUnit &) = delete;

  uint16_t spanBytes() const {
    return Head.Size + (HasDelaySlot ? Slot.Size : 0);
  }

private:
  friend class Decoder;
  // Populated only by delayed decoding, before publishing their pointers.
  // Do not clear the large Capstone detail banks for every ordinary opcode.
  cs_insn HeadStorage;
  cs_detail HeadDetail;
  cs_insn SlotStorage;
  cs_detail SlotDetail;
};

/// One loader-authenticated address occurrence inside an encoded instruction.
/// FieldVA identifies the exact relocation field; TargetVA is the resolved
/// address represented by that field, and Provenance records whether the
/// loader classified it as data or code.  The architecture lifter must still
/// match FieldVA to the decoded operand encoding before consuming it: numeric
/// equality elsewhere in the same instruction is not occurrence provenance.
struct RelocatedAddressOperand {
  va_t FieldVA = InvalidVA;
  uint64_t EncodedValue = 0;
  va_t TargetVA = InvalidVA;
  uint8_t Width = 0;
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;
  va_t TargetOwnerVA = InvalidVA;
  bool PCRelativeFromInstructionEnd = false;
};

/// One loader-authenticated scalar or negative relocation field inside an
/// encoded instruction.  These records never confer address provenance; the
/// x86 lifter binds the exact immediate/displacement field to a LowOp input so
/// a later CFG proof can consume its identity without matching by numeric
/// value. An unrelocated-immediate record instead certifies disjointness from
/// the loader's complete object relocation write footprint.
struct RelocatedScalarOperand {
  enum class Kind : uint8_t {
    I386ELFGOTPC,
    I386ELFAmbiguousGOTOFF,
    X86ELFUnrelocatedImmediate,
    AArch64ELFUnrelocatedWideMove,
    /// An ARM instruction whose immediates are numbers: no relocation of an
    /// unlinked object, or of an image that relocates its addresses, writes
    /// it, or it moves the low half of an address, which only the high one
    /// that MOVT adds makes an address.
    ARMMovesNumbers,
    /// An absolute PEA extension with neither an image target nor a
    /// relocation. It pushes its numeric value, sign-extending a short.
    M68KAbsolutePush,
  };

  va_t FieldVA = InvalidVA;
  uint64_t EncodedValue = 0;
  uint8_t Width = 0;
  Kind Semantics = Kind::I386ELFGOTPC;
};

class Decoder {
public:
  /// Decode an entire semantic unit. A missing/invalid delay slot is a decode
  /// failure; ordinary disassembly APIs consume one physical instruction,
  /// including a two- or four-byte microMIPS instruction.
  int decodeUnitForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                        DecodedExecutionUnit &Out);
  /// Lift in execution order, retaining the slot's operation ownership.
  /// The returned slot offsets are relative to the newly appended unit.
  std::optional<LowDelaySlot>
  liftUnitToLow(const DecodedExecutionUnit &Unit, std::vector<LowOp> &Ops,
                llvm::ArrayRef<RelocatedAddressOperand> Relocs = {},
                llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs = {});
  /// Lift enough for a control-flow probe, applying the same validation.
  /// The probe may inspect transfers and their inputs only.
  void liftForControlFlow(const DecodedExecutionUnit &Unit,
                          std::vector<LowOp> &Ops);
  Decoder();
  ~Decoder();

  bool init(Arch A, InstructionMode Mode = InstructionMode::Default);
  /// Decode Thumb code of an M-profile processor, where no image says so:
  /// with the profile's own system instructions (`mrs r0, primask`).
  bool initARMMicrocontroller();

  /// Start from image evidence, then select the mode at each decoded address.
  bool init(const BinaryImage &Img);
  /// Apply the lifting settings \p Img implies beyond its architecture and
  /// mode, such as the system call convention of its platform.
  void configureFor(const BinaryImage &Img);
  /// Whether x64 x87 instructions lift onto the function's owned x87 context
  /// (x87ContextOwnsStack). configureFor sets it from the image; a decoder
  /// initialized from an architecture alone keeps typed values unless told.
  void setX87ContextOwnership(bool Owned);
  /// Read o32 FPXX code that leaves the odd single-precision registers alone
  /// as FR=1, which it means the same under, where an image's floating ABI
  /// is FPXX (MIPSImageMetadata::hasScalarFPXXABI). Set before init: without
  /// it, FPXX code keeps its floating instructions unlifted, for a pipeline
  /// whose floating call ABI does not take FPXX.
  void setMIPSFPXXAsFR1(bool On) { MIPSFPXXAsFR1 = On; }
  /// Lift MIPS I to III code with marks of where each instruction starts and
  /// retires. An evaluator needs them to follow the processor's pipeline and
  /// system state (mips::HistoricalSchedule), so a decoder makes them until
  /// readsWholeFunctions() is called. \p On makes them after that as well.
  void setMIPSTimingMarks(bool On);
  /// Code is lifted to be read as a function, whose graph the caller checks
  /// for what depends on the timing (mips::findTimingHazard).
  void readsWholeFunctions();
  bool selectMode(const BinaryImage &Img, va_t Addr,
                  std::optional<InstructionMode> IncomingMode = {});
  InstructionMode currentMode() const { return CurrentMode; }
  /// Whether the same x86 encoding has the same length throughout this
  /// image. A proven code32 prefix in a long-mode image changes that rule.
  bool hasUniformX86Mode() const { return X86 && !X86Code32; }
  /// The AVR core whose instructions decode.
  const avr::Profile &avrCore() const { return AVRCore; }

  /// Release active decoder state. Decoding returns failure until init
  /// succeeds.
  void reset();

  /// Decode a single instruction at \p Addr; returns size or 0 on failure.
  int decodeOne(const uint8_t *Bytes, size_t Len, va_t Addr, DecodedInsn &Out);

  /// Decode a single instruction for the lift / CFG path, trying a Capstone-
  /// free native fast path for the common AArch64 classes and falling back to
  /// decodeOne (full Capstone) otherwise.  Produces the same operand detail
  /// the lifter reads and lifts identically to Capstone (see
  /// AArch64NativeDecode.h), but leaves the rendered mnemonic/op_str text
  /// empty, so it must not be used by callers that print disassembly.
  /// For x64, a LOCK-prefixed UD0 rejected by strict disassembly can still
  /// be lifted as an architecturally faulting instruction.
  int decodeOneForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                       DecodedInsn &Out);

  /// Lightweight decode for classification-only passes (function-entry
  /// verification, size stepping): fills Addr/Size/Id/Raw but skips the
  /// capstone id fixups that decodeOne performs for the lift path. Encoded
  /// displacement detail is normalized identically when available. Combined
  /// with setDetail(false) it also skips the expensive per-instruction
  /// operand-detail fill.  Only Size and Id are meaningful when detail is
  /// disabled; targets with operand-aware terminators must leave it enabled.
  /// Returns size or 0.
  int decodeOneLight(const uint8_t *Bytes, size_t Len, va_t Addr,
                     DecodedInsn &Out);

  /// Enable/disable capstone operand-detail generation for subsequent decodes.
  /// Detail is on by default (the lift path needs operands); turning it off for
  /// classification-only scans (which read just Size/Id) skips the per-
  /// instruction cs_detail fill and is materially faster.  No-op if the state
  /// is unchanged.
  void setDetail(bool On);
  bool detailEnabled() const { return Detail; }

  /// Enable/disable capstone's printing of the mnemonic and operand text for
  /// subsequent decodes.  Text is on by default.  With it off, a decode fills
  /// only Addr/Size/Id and the instruction bytes: no text and no operand
  /// detail, and an x86 compare with a predicate keeps capstone's base id.
  /// decodeOneForLift can still supply complete AArch64 native operand detail;
  /// its Capstone fallback remains classification-only with text disabled.
  /// About half an x86 decode is printing, so a sweep that reads only sizes
  /// and call ids turns it off.  No-op if the state is unchanged.
  void setText(bool On);
  bool textEnabled() const { return Text; }

  /// Whether this AArch64 occurrence still owns complete operand detail.
  /// Classification-only and expired borrowed records cannot supply operands.
  bool hasAArch64OperandDetail(const DecodedInsn &Insn) const;

  /// True when \p Insn is a trap execution can continue past, so the bytes
  /// after it may still belong to the same function (x86, ARM32, or the
  /// compiler's AArch64 debugtrap).
  bool isResumableTrap(const DecodedInsn &Insn) const;

  /// Whether nothing follows this ARM trap: __fastfail in a Windows image,
  /// a compiler's __builtin_trap in any other.
  bool isFatalARMTrap(const BinaryImage &Img, const DecodedInsn &Insn) const;

  /// A decoded NOP or a mode-correct legacy alignment self-copy. Canonical
  /// x86 NOP identities include valid prefixes and the architectural register
  /// NOP forms of 0F 1A/1B; memory forms retain their MPX identity.
  bool isAlignmentNop(const DecodedInsn &Insn) const;

  /// Lift a single decoded instruction to LowIR ops. When supplied, \p Relocs
  /// describes exact loader-authenticated address operands in the encoded
  /// instruction; unsupported architectures/operand encodings ignore them.
  /// Optional undefined effects describe the exact appended instruction span,
  /// without changing ordinary LowIR. They are reset before every attempt and
  /// published only on success; Missing is never evidence of defined outputs.
  /// Insn must come from the trusted decoder: the undefined-output audit checks
  /// supported operand shapes, not raw-byte/detail authentication or complete
  /// equivalence of the lifted implementation. Non-complete records have no
  /// usable Effects; their diagnostic and operation binding remain available.
  /// Optional PreservedState follows the same reset-before-attempt discipline
  /// but carries an independent, closed x64 architectural bank audit. Neither
  /// sidecar authenticates decoded metadata supplied by an untrusted caller.
  void liftToLow(const DecodedInsn &Insn, std::vector<LowOp> &Ops,
                 llvm::ArrayRef<RelocatedAddressOperand> Relocs = {},
                 llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs = {},
                 LowInstructionUndefinedEffects *UndefinedEffects = nullptr,
                 LowInstructionPreservedState *PreservedState = nullptr);

  /// Return the undefined-bit transfer for immediate use with this lift.
  /// Architectures without an audit produce an incomplete transfer.
  void
  liftWithUndefinedTransfer(const DecodedInsn &Insn, std::vector<LowOp> &Ops,
                            llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                            llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
                            LowUndefinedTransfer &Transfer);

  /// Explicit target-value projection for ordinary unsegmented x64 r/m64
  /// near CALL. Unlike the import-slot representation, this retains the
  /// target LOAD even for a constant slot. Returns false without changing Ops
  /// for other architectures or unsupported encodings; stack effects are
  /// still the responsibility of the machine-state recovery contract.
  bool liftX64MemoryCallToLow(
      const DecodedInsn &Insn, std::vector<LowOp> &Ops,
      LowInstructionUndefinedEffects *UndefinedEffects = nullptr,
      LowInstructionPreservedState *PreservedState = nullptr);

  /// Exact target-value projection for ordinary unsegmented x64 r/m64 near
  /// JMP. A constant slot is read once before the indirect branch. Returns
  /// false without changing Ops for other or unsupported encodings.
  bool liftX64MemoryJumpToLow(
      const DecodedInsn &Insn, std::vector<LowOp> &Ops,
      LowInstructionUndefinedEffects *UndefinedEffects = nullptr,
      LowInstructionPreservedState *PreservedState = nullptr);

  /// Exact scalar relocation operand consumed by the most recently lifted x86
  /// instruction, if any.  The occurrence is reset for every instruction.
  std::optional<RelocatedInstructionScalarOperandOccurrence>
  getX86ScalarOperandOccurrence() const;

  /// Whether \p Insn ends a function's straight-line decode.  Dispatches to
  /// the active architecture lifter's terminator classification.
  bool isFunctionTerminator(const DecodedInsn &Insn) const;

  /// Whether \p Insn returns to a caller, as the active architecture
  /// lifter classifies it, or nullopt when no lifter classifies returns.
  std::optional<bool> returnsToCaller(const DecodedInsn &Insn) const;

  /// Whether \p Insn ends a function's straight-line decode with a terminal
  /// state transfer, which returns to no caller: an x86 far, interrupt or
  /// system return, far jump or system entry, or a 68k exception return.
  bool isTerminalStateTransfer(const DecodedInsn &Insn) const;

  /// Direct (immediate) call target of \p Insn, or InvalidVA if \p Insn is
  /// not a direct call.  Dispatches to the active architecture lifter.
  va_t directCallTarget(const DecodedInsn &Insn) const;

  /// Classify a contiguous prefix for a textless, detailless x86 sweep.
  /// Each word holds the physical instruction ID above its low length byte.
  /// Stops at the first rejected input or when Output fills. A rejection may
  /// still have a NeverD-specific decode in decodeOneLight().
  size_t classifyX86Prefix(llvm::ArrayRef<uint8_t> Bytes, va_t Addr,
                           llvm::MutableArrayRef<uint32_t> Output) const;

  /// Resolve one complete x86 near CALL without touching the borrowed decode.
  /// Returns InvalidVA for indirect calls, incomplete or surplus bytes.
  va_t directX86CallTarget(llvm::ArrayRef<uint8_t> Bytes, va_t Addr) const;

  /// Encoded return-pop immediate, including an explicitly encoded zero.
  /// Empty for ordinary returns and non-x86 instructions.
  std::optional<uint64_t> returnImmediate(const DecodedInsn &Insn) const;

  /// Destination execution-mode contract of a control transfer.  The source
  /// mode must be the effective decode mode (never ARM's Default alias).
  LowInstructionTargetMode controlTargetMode(const DecodedInsn &Insn,
                                             InstructionMode SourceMode) const;

  /// Target VA of a relocation-free PC-relative address-of (x86 `lea rip`), or
  /// InvalidVA.  Used to record a same-section function pointer the assembler
  /// resolved, which carries no relocation for the loader to catch.
  va_t pcRelCodeRefTarget(const DecodedInsn &Insn) const;

  void setStrict(bool S);
  bool isStrict() const { return Strict; }

  csh getHandle() const { return Handle; }

  /// x87 stack-top (TOP) state for the active x86 lifter, read by the CFG
  /// builder around each lift to re-base ST(i) references into CFG order.
  /// No-ops / 0 for non-x86 targets.
  int getX86FpuTop() const;
  /// Reset all x86 instruction-sequence state before an independent function
  /// or translation block.  The historical name is retained for compatibility.
  void resetX86FpuState();
  bool x86FpuDidReset() const;

  /// Largest x86 `ret imm` callee-cleanup pop seen while lifting the current
  /// function (the i386 SysV sret hidden-pointer pop); 0 for non-x86 / ordinary
  /// `ret`.  Reset by resetX86FpuState().  Read by the CFG builder after a
  /// function's instructions are lifted to record LowFunc::CalleePopBytes.
  int getX86RetPopBytes() const;

  /// Exact LowIR producer for a completed i386 `call $+5; pop reg` pair in the
  /// most recently lifted instruction.
  std::optional<I386GetPcOccurrence> getX86GetPcOccurrence() const;

private:
  /// Clear occurrence evidence and invalidate the previous borrowed result.
  bool beginDecode(DecodedInsn &Out);

  /// Reserve the maximum generation as permanent exhaustion, never wrap.
  bool advanceAArch64DecodeGeneration();
  static uint64_t nextAArch64DecodeIdentity();

  template <bool X64Lift>
  int decodePhysicalOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                        DecodedInsn &Out);
  /// Install a native integer decoder that uses no Capstone handle.
  bool initBuiltinInteger(Arch TheArch, InstructionMode Mode);
  /// Decode one AVR instruction into the instruction buffer.
  int decodeAVROne(const uint8_t *Bytes, size_t Len, va_t Addr,
                   DecodedInsn &Out);
  int decodeIntegerOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                       DecodedInsn &Out);
  bool decodeOtherPhysical(const uint8_t *Bytes, size_t Len, va_t Addr);
  bool decodeMIPSProfile(const uint8_t *Bytes, size_t Len, va_t Addr);
  int decodeMIPSOne(const uint8_t *Bytes, size_t Len, va_t Addr,
                    DecodedInsn &Out);
  bool decodeMIPSEquivalent(const uint8_t *Bytes, uint32_t Classic, va_t Addr,
                            bool HalfwordBranch = false);
  bool decodeR6FloatCompare(const uint8_t *Bytes, uint32_t Classic, va_t Addr);
  bool decodeMIPSHardwareRegister(const uint8_t *Bytes, uint32_t Word,
                                  va_t Addr);
  bool decodeMicroMIPSRelease6(const uint8_t *Bytes, size_t Len, va_t Addr);
  bool decodeMIPSReservation(const uint8_t *Bytes, uint32_t Word, va_t Addr);
  /// The R5900's own instruction \p Word, spelled \p Name.
  bool decodeR5900(const uint8_t *Bytes, uint32_t Word, const char *Name,
                   va_t Addr);
  bool decodeMIPSPairedSingle(const uint8_t *Bytes, uint32_t Physical,
                              va_t Addr);
  /// Classic DSP64 forms have no native Capstone entry. Absent means the
  /// word belongs to the ordinary decoder; false means its adapter failed.
  std::optional<bool> decodeMIPSDSP64(const uint8_t *Bytes, size_t Len,
                                      va_t Addr);
  bool decodeMIPSASE(const uint8_t *Bytes, size_t Len, va_t Addr);

  /// Decode the unprivileged atomic forms missing from Capstone.
  bool decodeAArch64LSUI(const uint8_t *Bytes, size_t Len, va_t Addr);

  /// Decode AArch64 with its native path and full Capstone fallback.
  int decodeAArch64ForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                           DecodedInsn &Out);

  /// Publish complete operand detail and any available MOVPRFX follower.
  void recordAArch64Decode(const uint8_t *Bytes, size_t Len, DecodedInsn &Out,
                           bool HasOperandDetail, bool HasRegisterAccess) const;

  /// Check raw identity without requiring operand detail for classification.
  bool hasAArch64DecodeOccurrence(const DecodedInsn &Insn) const;
  bool isCurrentAArch64Decode(const AArch64DecodeOccurrence &Occurrence) const;

  /// Select an authenticated initial mode for a mixed ARM/Thumb image.
  bool initARMImageMode(const BinaryImage &Img);
  bool initWithMIPSRevision(Arch Target, InstructionMode Mode, uint8_t Revision,
                            uint8_t Historical = 0);

  /// Configure the x86 platform ABI and x87 ownership, when active.
  void configureX86For(const BinaryImage &Img);

  bool inX86Code32(va_t Addr) const {
    return Addr >= X86Code32Start && Addr < X86Code64Start;
  }

  // Both the batch scan and an individual decode must stop at the next
  // proved mode change, including the start of a code32 entry.
  struct X86ModeSpan {
    size_t Size;
    bool Code32;
  };
  X86ModeSpan x86ModeSpan(va_t Addr, size_t Len) const {
    if (!X86Code32) [[likely]]
      return {Len, false};
    if (Addr >= X86Code64Start)
      return {Len, false};
    const bool Compat = inX86Code32(Addr);
    const va_t End = Compat ? X86Code64Start : X86Code32Start;
    if (End - Addr < Len)
      Len = static_cast<size_t>(End - Addr);
    return {Len, Compat};
  }

  void liftAArch64ToLow(const DecodedInsn &Insn, std::vector<LowOp> &Ops,
                        llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
                        bool ControlFlowOnly = false);
  void liftARMToLow(const DecodedInsn &Insn, std::vector<LowOp> &Ops,
                    llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                    llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs);

  static void recordX64UD0Tail(const uint8_t *Bytes, size_t Len,
                               DecodedInsn &Out);
  int decodeX64LockedUD0ForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                                DecodedInsn &Out);

  /// Decode an x86 fence carrying otherwise redundant operand-size prefixes.
  /// Capstone rejects these encodings even though LLVM and real x86-64
  /// binaries accept them.  Returns true after populating InsnBuf.
  bool decodePrefixedX86Fence(const uint8_t *Bytes, size_t Len, va_t Addr);

  /// Decode qualified MPX forms rejected by Capstone, including LOCK BNDMOV
  /// stores and architectural register NOPs. Never infer MPX enablement.
  bool decodeX86MpxFallback(const uint8_t *Bytes, size_t Len, va_t Addr);

  /// Normalize MPX address operands from the original encoding, including
  /// ignored 67H in long mode. Shared by full and lightweight decoding.
  void fixupX86MpxDetail(cs_insn *I) const;

  /// Correct capstone decode-id quirks on \p I, dispatching to the active
  /// architecture lifter's fixup.
  void fixupDecodedInsn(cs_insn *I) const;

  /// The Go module of the AArch64 image configureFor last applied, if Go
  /// built it: in its text, Go's legacy UNDEF word decodes for lifting as
  /// `udf #0` (decodeAArch64ForLift).
  const GoModuleInfo *GoModule = nullptr;
  csh Handle = 0;
  csh MicroASEHandle = 0;
  cs_insn *InsnBuf = nullptr;
  const uint64_t AArch64DecodeIdentity;
  uint64_t AArch64DecodeGeneration = 0;
  va_t InvalidInstructionAddressBits = 0;
  RISCVProfile RISCV;
  /// The AVR core whose instructions decode; the largest classic core's
  /// until an image names its own.
  avr::Profile AVRCore;
  Arch TargetArch = Arch::Unknown;
  InstructionMode CurrentMode = InstructionMode::Default;
  uint8_t MIPSISARevision = 2;
  uint8_t MIPSHistoricalISA = 0;
  bool MIPSNeedsDecodeGuard = false;
  /// The image's code is the R5900's (MIPSR5900.h).
  bool MIPSR5900 = false;
  /// The ARM handle reads the M-profile instruction set (BinaryImage's
  /// ARMMicrocontrollerProfile).
  bool ARMMicrocontroller = false;
  bool Strict = true;
  bool Detail = true;
  bool MIPSFPXXAsFR1 = false;
  bool Text = true;
  bool MIPSTimingMarks = true;
  bool KeepMIPSTimingMarks = false;

  ThumbITState ThumbState;
  /// The handle decodes Thumb.
  bool ThumbIT = false;
  /// The address past the last instruction of each Xtensa zero-overhead
  /// loop whose LOOP instruction has been lifted, with the address of the
  /// loop's first; InvalidVA where two loops end there.
  std::map<va_t, va_t> XtensaLoopEnds;

  std::unique_ptr<X86Lifter> X86;
  // A proven Xen transition delimits a code32 prefix in a long-mode image.
  std::unique_ptr<Decoder> X86Code32;
  va_t X86Code32Start = InvalidVA;
  va_t X86Code64Start = InvalidVA;
  std::unique_ptr<ARMLifter> ARM;
  std::unique_ptr<AArch64Lifter> AArch64;
  std::unique_ptr<MIPSLifter> MIPS;
};

} // namespace neverd

#endif // NEVERD_DECODE_DECODER_H
