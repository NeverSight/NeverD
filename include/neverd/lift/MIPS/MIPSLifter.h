//===- MIPSLifter.h - Classic MIPS integer lifting -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Profile-selected MIPS semantics, independent of Capstone alias spelling.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_MIPS_MIPSLIFTER_H
#define NEVERD_LIFT_MIPS_MIPSLIFTER_H

#include "neverd/Common.h"
#include "neverd/lift/LiftCommon.h"

#include "capstone/capstone.h"
#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <vector>

namespace neverd {

class MIPSLifter {
public:
  explicit MIPSLifter(Arch Target,
                      InstructionMode Mode = InstructionMode::Default,
                      uint8_t Revision = 2, uint8_t Historical = 0);

  void lift(const cs_insn &Instruction, std::vector<LowOp> &Ops,
            std::optional<bool> ForbiddenFollower = std::nullopt) const;
  static std::optional<bool> r6ForbiddenFollower(llvm::ArrayRef<uint8_t> Code,
                                                 bool Little);
  LowDelaySlot liftUnit(const cs_insn &Head, const cs_insn &Slot,
                        std::vector<LowOp> &Ops) const;
  uint32_t word(const cs_insn &Instruction) const;
  // Native instruction identities follow the public Capstone MIPS range.
#define NEVERD_MIPS_PHYSICAL_FORM(Name, Offset, Text)                          \
  static constexpr unsigned Name##ID = MIPS_INS_ENDING + Offset;
#include "neverd/lift/MIPS/MIPSPhysicalForms.def"
  bool hasClassicDSP64() const;
  bool isDSPIndexedDoubleword(uint32_t Word) const;
  std::optional<uint32_t> microASEWord(uint32_t PhysicalWord) const;
  /// Resolve a normalized compact branch using the physical occurrence length.
  uint64_t r6BranchTarget(uint32_t Word, uint64_t PC, unsigned Size) const;
  static bool hasDelaySlot(uint32_t Word);
  /// Zero: no slot; one: either physical width; two/four: required width.
  unsigned delaySlotBytes(const cs_insn &Instruction) const;
  static constexpr unsigned microInstructionBytes(uint16_t First) {
    const unsigned LengthCode = (First >> 10) & 7;
    return LengthCode >= 1 && LengthCode <= 3 ? 2 : 4;
  }
  LowInstructionTargetMode controlTargetMode(const cs_insn &Instruction) const;
  bool isReturn(const cs_insn &Instruction) const;
  /// Qualify a physical R1 word and resolve its backward-compatible hints.
  std::optional<uint32_t> classicReleaseOneEncoding(uint32_t Word) const;
  bool isAlignmentNop(const cs_insn &Instruction) const;
  bool isFunctionTerminator(const cs_insn &Instruction) const;
  va_t directCallTarget(const cs_insn &Instruction) const;
  void setDSPEnabled(bool Enabled, bool Rev2 = false) {
    HasDSP = Enabled || Rev2;
    HasDSPR2 = Rev2;
  }
  void setMSAEnabled(bool Enabled) { HasMSA = Enabled; }
  /// \p EvenRegistersOnly: FPXX code, read as FR=1, means the same under
  /// either FR mode only in the even-numbered FPRs.
  void setScalarFPEnabled(bool Enabled, bool PairedRegisters = false,
                          bool EvenRegistersOnly = false) {
    HasScalarFP = Enabled;
    FP32Registers = Enabled && PairedRegisters;
    EvenFPRsOnly = Enabled && EvenRegistersOnly;
  }
  void setMIPS16Enabled(bool Enabled) { HasMIPS16 = Enabled; }
  void setMIPS16E2Enabled(bool Enabled) { HasMIPS16E2 = Enabled; }
  void setMTEnabled(bool Enabled) { HasMT = Enabled; }
  /// The R5900's instruction set (MIPSR5900.h). Its multiply and divide
  /// interlock and its loads have no delay, so its code needs no marks of
  /// timing.
  void setR5900Enabled(bool Enabled) {
    R5900 = Enabled;
    if (Enabled)
      TimedInstructions = false;
  }
  /// Mark where each instruction of a MIPS I to III processor starts and
  /// retires (Decoder::setMIPSTimingMarks).
  void setTimingMarks(bool Enabled) {
    TimedInstructions =
        Enabled && !R5900 && HistoricalISA >= 1 && HistoricalISA <= 3;
  }

private:
  struct State : LiftStateBase {
    uint16_t Width;
    State(va_t Address, std::vector<LowOp> &Ops, uint16_t Width,
          uint16_t Size = 4)
        : LiftStateBase(Address, Size, Ops), Width(Width) {}

    NdVar read(unsigned Register, uint16_t Bytes = 0);
    NdVar select(NdVar Condition, NdVar Yes, NdVar No);
    NdVar accumulator(unsigned Bank);
    void writeAccumulator(unsigned Bank, NdVar Value);
    void discardHILO();
    NdVar floatClass(NdVar X);
    NdVar floatConditions(bool Historical);
    NdVar vectorElement(unsigned Reg, unsigned Index, uint16_t Bytes);
    void writeVector(unsigned Reg, llvm::MutableArrayRef<NdVar> Elements);
    void requireWord(unsigned Register);
    void divide(NdVar A, NdVar B, bool Signed, NdVar Quotient, NdVar Remainder);
    NdVar resize(NdVar Value, uint16_t Bytes, bool SignExtend = false);
    void write(unsigned Register, NdVar Value, bool SignExtend = true);
    NdVar binary(NdOp Opcode, NdVar A, NdVar B, uint16_t Bytes = 0);
  };

  bool liftInteger(State &S, uint32_t Word) const;
  bool liftSystem(State &S, uint32_t Word) const;
  bool liftBitfield(State &S, uint32_t Word) const;
  bool liftMemory(State &S, uint32_t Word,
                  std::optional<NdVar> BaseOverride = std::nullopt) const;
  bool liftPCRelative(State &S, uint32_t Word, va_t BasePC) const;
  void liftMIPS16Frame(State &S, uint32_t Word) const;
  bool liftDSP(State &S, uint32_t Word) const;
  bool liftDSP64Packed(State &S, uint32_t Word) const;
  bool liftDSP64Accumulator(State &S, uint32_t Word) const;
  bool liftDSP64Extract(State &S, uint32_t Word) const;
  bool liftDSPAdditional(State &S, uint32_t Word) const;
  bool liftMSA(State &S, uint32_t Word) const;
  bool liftMSAAdditional(State &S, uint32_t Word) const;
  static unsigned msaElementBytes(unsigned Tag);
  bool liftMSAPermutation(State &S, uint32_t Word) const;
  enum class SequenceKind : uint8_t {
    None,
    MIPS16Frame,
    MovePair,
    LoadMultiple,
    StoreMultiple
  };
  struct Encoding {
    uint32_t Word;
    // 0, either width (1), or a required 2/4 bytes. Keep the optional
    // encoding within the two-register aggregate return on 64-bit hosts.
    unsigned SlotBytes : 8 = 0;
    bool PCRelative = false;
    SequenceKind Sequence = SequenceKind::None;
    bool R6 = false;
    std::optional<uint8_t> StackIncrement = std::nullopt;
    bool hasSequence() const { return Sequence != SequenceKind::None; }
  };
  void liftMicroSequence(State &S, Encoding Code) const;
  Encoding release6Encoding(uint32_t Word) const;
  static bool isR6Compact(uint32_t Word);
  static bool isR6ConditionalCompact(uint32_t Word);
  bool liftR6Compact(State &S, uint32_t Word, bool ForbiddenFollower) const;
  bool liftScalarFloat(State &S, uint32_t Word) const;
  /// The scalar floating instruction \p Word, setting \p Odd where it names
  /// an odd-numbered FPR.
  bool liftScalarFloatOperation(State &S, uint32_t Word, bool &Odd) const;
  bool liftRelease6(State &S, uint32_t Word) const;
  bool liftHistoricalSystem(State &S, uint32_t Word) const;
  bool liftNonControl(State &S, Encoding Code, va_t BasePC) const;
  bool liftR5900(State &S, uint32_t Word) const;
  /// The R5900's floating-point instruction \p Word: COP1's and its loads
  /// and stores.
  bool liftR5900Float(State &S, uint32_t Word) const;
  std::optional<Encoding> encoding(const cs_insn &Instruction) const;
  unsigned microDelaySlotBytes(const cs_insn &Instruction) const;
  std::optional<Encoding> microLegacyJump(uint16_t First,
                                          uint16_t Second) const;
  std::optional<Encoding> microEncoding(const cs_insn &Instruction) const;
  std::optional<Encoding> mips16JumpEncoding(const cs_insn &Instruction) const;
  std::optional<Encoding> mips16E2Encoding(uint16_t First, uint16_t Half) const;
  std::optional<Encoding> mips16Encoding(const cs_insn &Instruction) const;
  template <bool Timed>
  void liftInstruction(const cs_insn &Instruction, std::vector<LowOp> &Ops,
                       std::optional<bool> ForbiddenFollower) const;
  void liftHistoricalInstruction(const cs_insn &Instruction,
                                 std::vector<LowOp> &Ops,
                                 std::optional<bool> ForbiddenFollower) const;
  template <bool Timed>
  LowDelaySlot liftControl(const cs_insn &Head, const cs_insn *Slot,
                           Encoding Code, std::vector<LowOp> &Ops) const;
  Arch Target;
  InstructionMode Mode;
  uint8_t ISARevision;
  uint8_t HistoricalISA;
  bool LittleEndian;
  uint8_t RegisterBytes;
  uint16_t EncodingProfile;
  bool HasDSP = false;
  bool HasDSPR2 = false;
  bool HasMSA = false;
  bool HasScalarFP = false;
  bool FP32Registers = false;
  bool EvenFPRsOnly = false;
  bool HasMIPS16 = false;
  bool HasMIPS16E2 = false;
  // Share the final capability byte so historical timing does not grow the
  // common lifter or move the existing DSP/MSA/floating capability fields.
  bool HasMT : 1 = false;
  bool TimedInstructions : 1;
  bool R5900 : 1 = false;
};

} // namespace neverd

#endif // NEVERD_LIFT_MIPS_MIPSLIFTER_H
