//===- SPULifter.cpp - Cell SPU instruction lifting ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lower SPU transfers, memory, integer and floating-point instructions.
/// Operand numbers and byte order follow SPU ISA v1.2.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/SPU/SPULifter.h"

#include "../IntegerLiftState.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/SPU/Instruction.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/lift/SPU/SPUInsertion.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd::spu {
namespace {

using Words = std::array<NdVar, kWordsPerRegister>;

// Cell Broadband Engine Architecture v1.02, pp. 139-141. These channels
// transfer 32 bits. Keep all four slots for unspecified channel widths.
constexpr unsigned kOutboundMailbox = 28;
constexpr unsigned kInboundMailbox = 29;
constexpr unsigned kOutboundInterruptMailbox = 30;

std::optional<Instruction> checked(const cs_insn &I) {
  if (I.illegal || !validPC(I.address) || I.size != kInstructionBytes)
    return std::nullopt;
  Instruction D(llvm::support::endian::read32be(I.bytes));
  if (D.opcode() == Opcode::Invalid ||
      static_cast<unsigned>(D.opcode()) != I.id)
    return std::nullopt;
  return D;
}

IntegerControl transfer(Instruction D, uint32_t PC) {
  switch (D.opcode()) {
  case Opcode::IRET:
  case Opcode::STOP:
  case Opcode::STOPD:
    return {NdOp::INTRINSIC};
  case Opcode::BR:
  case Opcode::BRA:
    return {NdOp::BRANCH, D.target(PC)};
  case Opcode::BRSL:
  case Opcode::BRASL:
    // An in-line request for the PC sets the link without entering a callee.
    if (D.target(PC) == nextPC(PC))
      return {NdOp::COPY, D.target(PC)};
    return {D.rt() == kLinkRegister ? NdOp::CALL : NdOp::BRANCH, D.target(PC)};
  case Opcode::BRZ:
  case Opcode::BRNZ:
  case Opcode::BRHZ:
  case Opcode::BRHNZ:
    return {NdOp::COND_BR, D.target(PC)};
  case Opcode::BISLED:
    if (D.rt() != kLinkRegister)
      return {NdOp::INDIR_BR, nextPC(PC)};
    [[fallthrough]];
  case Opcode::BISL:
    return {D.rt() == kLinkRegister ? NdOp::INDIR_CALL : NdOp::INDIR_BR};
  case Opcode::BI:
    return {D.ra() == kLinkRegister ? NdOp::RETURN : NdOp::INDIR_BR};
  case Opcode::BIZ:
  case Opcode::BINZ:
  case Opcode::BIHZ:
  case Opcode::BIHNZ:
    return {D.ra() == kLinkRegister ? NdOp::RETURN : NdOp::INDIR_BR,
            nextPC(PC)};
  default:
    return {};
  }
}

struct State : IntegerLiftState {
  const Instruction D;

  State(va_t PC, Instruction D, std::vector<LowOp> &Ops)
      : IntegerLiftState(PC, kInstructionBytes, Ops, kWordBytes), D(D) {}

  static NdVar lane(unsigned R, unsigned L = 0) {
    return NdVar::reg(word(R, L), kWordBytes);
  }

  static NdVar literal(uint32_t V, unsigned Bytes) {
    return NdVar::scalar(V & llvm::maskTrailingOnes<uint32_t>(Bytes * 8),
                         Bytes);
  }

  NdVar slice(NdVar V, unsigned Offset, unsigned Size) {
    if (!Offset)
      return resize(V, Size);
    return op(NdOp::SUBBYTES, V, imm(Offset), Size);
  }

  NdVar join(NdVar High, NdVar Low) {
    return op(NdOp::CONCAT, High, Low, High.Size + Low.Size);
  }

  NdVar bit(NdVar V, unsigned Index) {
    if (Index)
      V = op(NdOp::INT_RIGHT, V, imm(Index));
    return op(NdOp::INT_AND, V, imm(1));
  }

  // All source slots refer to the old architectural state, even when RT
  // is a source. Cross-word permutations can read a word written earlier.
  void write(unsigned R, Words Values) {
    for (unsigned L = 0; L < Values.size(); ++L) {
      auto &V = Values[L];
      if (V.isReg() && V.Offset >= word(R) && V.Offset < word(R + 1) &&
          V.Offset < word(R, L))
        V = op(NdOp::COPY, V);
    }
    for (unsigned L = 0; L < Values.size(); ++L)
      emit(NdOp::COPY, lane(R, L), {Values[L]});
  }

  bool branch() {
    const IntegerControl Flow = transfer(D, Addr);
    if (Flow.Opcode == NdOp::NOP || Flow.Opcode == NdOp::INTRINSIC)
      return false;
    const Opcode Code = D.opcode();
    const bool Indirect =
        D.format() == Format::Indirect || D.format() == Format::IndirectPair;
    // Capture the old preferred word before a possible link write
    // to the same register, including on a conditional BISLED.
    const NdVar Dest =
        Indirect ? op(NdOp::INT_AND, lane(D.ra()), imm(kInstructionMask))
                 : NdVar::codeAddress(Flow.Target, Width);
    const bool Event = Code == Opcode::BISLED;
    const bool Link = Code == Opcode::BRSL || Code == Opcode::BRASL ||
                      Code == Opcode::BISL || Event;
    if (Link) {
      // The register receives a local-store byte offset. Its use as
      // data, including BRSL to the next instruction, is numerical.
      write(D.rt(), {imm(nextPC(Addr)), imm(0), imm(0), imm(0)});
      if (Flow.Opcode == NdOp::COPY)
        return true;
    }
    if (Event) {
      // BISLED sets RT on either path. Skip both the state change
      // and the transfer when there is no external event.
      auto Pending = makeTemp(kWordBytes);
      emitIntrinsic(Intrinsic::SPUExternalEvent, Pending);
      const auto Skip = op(NdOp::INT_EQUAL, Pending, imm(0), 1);
      emit(NdOp::COND_BR, {}, {NdVar::codeAddress(nextPC(Addr), Width), Skip});
    } else if (Flow.Opcode == NdOp::COND_BR ||
               (Indirect && Flow.Target != InvalidVA)) {
      const bool Half = Code == Opcode::BRHZ || Code == Opcode::BRHNZ ||
                        Code == Opcode::BIHZ || Code == Opcode::BIHNZ;
      const bool Zero = Code == Opcode::BRZ || Code == Opcode::BRHZ ||
                        Code == Opcode::BIZ || Code == Opcode::BIHZ;
      const NdVar Input = resize(lane(D.rt()), Half ? 2 : kWordBytes);
      // A conditional indirect transfer skips the indirect operation
      // on the fallthrough path. Direct branches test the taken edge.
      const NdVar Taken =
          op(Zero != Indirect ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, Input,
             literal(0, Input.Size), 1);
      emit(NdOp::COND_BR, {}, {NdVar::codeAddress(Flow.Target, Width), Taken});
      if (!Indirect)
        return true;
    }
    if (const unsigned Mode = D.interruptBits())
      emitVoidIntrinsic(Intrinsic::SPUSetInterrupts, {imm(Mode)});
    const bool Call =
        Flow.Opcode == NdOp::CALL || Flow.Opcode == NdOp::INDIR_CALL;
    emit(Flow.Opcode, Call ? lane(kFirstArgument) : NdVar{}, {Dest});
    return true;
  }

  // Big-endian slot zero contains the most significant word. SUBBYTES
  // counts from the least significant end of the quadword.
  NdVar pack(const Words &Values) {
    const auto High = join(Values[0], Values[1]);
    const auto Low = join(Values[2], Values[3]);
    return join(High, Low);
  }

  NdVar quadword(unsigned R) {
    return pack({lane(R, 0), lane(R, 1), lane(R, 2), lane(R, 3)});
  }

  Words unpack(NdVar V) {
    Words Result;
    for (unsigned L = 0; L < Result.size(); ++L)
      Result[L] = slice(V, kQuadwordBytes - (L + 1) * kWordBytes, kWordBytes);
    return Result;
  }

  // Keep the entire operation and its FPSCR update together even when
  // a later write kills RT. Single precision uses RC as the addend,
  // whereas double precision uses the incoming value of RT.
  bool floatingArithmetic(Intrinsic Id) {
    const auto A = quadword(D.ra());
    const unsigned Count = effect(Id)->Quadwords;
    NdVar Result = makeTemp(kQuadwordBytes);
    if (Count == 1)
      emitIntrinsic(Id, Result, {A});
    else if (Count == 3)
      emitIntrinsic(Id, Result,
                    {A, quadword(D.rb()),
                     quadword(D.format() == Format::RRR ? D.rc() : D.rt())});
    else
      emitIntrinsic(Id, Result, {A, quadword(D.rb())});
    write(D.rt(), unpack(Result));
    return true;
  }

  bool stateAccess() {
    switch (D.opcode()) {
    case Opcode::IRET:
      // ISA sections 7 and 12. The device resumes at synchronized
      // SRR0 with the requested interrupt state. RA is ignored. No
      // source-level function is called and there is no fallthrough.
      emitVoidIntrinsic(Intrinsic::SPUInterruptReturn,
                        {imm(D.interruptBits())});
      return true;
    case Opcode::STOP:
      emitVoidIntrinsic(Intrinsic::SPUStop, {imm(D.signal())});
      return true;
    case Opcode::STOPD:
      // The encoded registers constrain scheduling only.
      emitVoidIntrinsic(Intrinsic::SPUStopD);
      return true;
    case Opcode::HEQ:
    case Opcode::HEQI:
    case Opcode::HGT:
    case Opcode::HGTI:
    case Opcode::HLGT:
    case Opcode::HLGTI: {
      // ISA section 7. All three immediate forms sign-extend I10,
      // including the unsigned comparison. RT is a scheduling hint.
      const auto A = lane(D.ra());
      const auto B =
          D.format() == Format::RI10 ? imm(D.signed10()) : lane(D.rb());
      const auto Code = D.opcode();
      const auto Test =
          Code == Opcode::HEQ || Code == Opcode::HEQI   ? NdOp::INT_EQUAL
          : Code == Opcode::HGT || Code == Opcode::HGTI ? NdOp::INT_SLESS
                                                        : NdOp::INT_LESS;
      // The environment decides when a requested halt takes effect.
      // There is a normal fallthrough when the predicate is false.
      const auto Halt = op(Test, B, A, 1);
      emitVoidIntrinsic(Intrinsic::SPUHaltIf, {resize(Halt, kWordBytes)});
      return true;
    }
    case Opcode::SYNC:
      emitVoidIntrinsic(D.synchronizesChannels() ? Intrinsic::SPUChannelSync
                                                 : Intrinsic::SPUSync);
      return true;
    case Opcode::DSYNC:
      emitVoidIntrinsic(Intrinsic::SPUDataSync);
      return true;
    case Opcode::FREST:
      return floatingArithmetic(Intrinsic::SPUReciprocalEstimate);
    case Opcode::FRSQEST:
      return floatingArithmetic(Intrinsic::SPURootEstimate);
    case Opcode::FA:
      return floatingArithmetic(Intrinsic::SPUSingleAdd);
    case Opcode::FS:
      return floatingArithmetic(Intrinsic::SPUSingleSubtract);
    case Opcode::FM:
      return floatingArithmetic(Intrinsic::SPUSingleMultiply);
    case Opcode::FMA:
      return floatingArithmetic(Intrinsic::SPUSingleMultiplyAdd);
    case Opcode::FMS:
      return floatingArithmetic(Intrinsic::SPUSingleMultiplySubtract);
    case Opcode::FNMS:
      return floatingArithmetic(Intrinsic::SPUSingleNegativeMultiplySubtract);
    case Opcode::FI:
      return floatingArithmetic(Intrinsic::SPUSingleInterpolate);
    case Opcode::DFA:
      return floatingArithmetic(Intrinsic::SPUDoubleAdd);
    case Opcode::DFS:
      return floatingArithmetic(Intrinsic::SPUDoubleSubtract);
    case Opcode::DFM:
      return floatingArithmetic(Intrinsic::SPUDoubleMultiply);
    case Opcode::DFMA:
      return floatingArithmetic(Intrinsic::SPUDoubleMultiplyAdd);
    case Opcode::DFMS:
      return floatingArithmetic(Intrinsic::SPUDoubleMultiplySubtract);
    case Opcode::DFNMA:
      return floatingArithmetic(Intrinsic::SPUDoubleNegativeMultiplyAdd);
    case Opcode::DFNMS:
      return floatingArithmetic(Intrinsic::SPUDoubleNegativeMultiplySubtract);
    case Opcode::FSCRWR:
      // RT is only a scheduling hint. It receives no value.
      emitVoidIntrinsic(Intrinsic::SPUWriteFPSCR, {quadword(D.ra())});
      return true;
    case Opcode::FSCRRD: {
      NdVar V = makeTemp(kQuadwordBytes);
      emitIntrinsic(Intrinsic::SPUReadFPSCR, V);
      auto Result = unpack(V);
      // ISA 9.3. Unused bits read as zero, including after FSCRWR.
      constexpr std::array<uint32_t, kWordsPerRegister> Masks = {
          0x0f07, 0x3f07, 0x3f07, 0x0f07};
      for (unsigned L = 0; L < Result.size(); ++L)
        Result[L] = op(NdOp::INT_AND, Result[L], imm(Masks[L]));
      write(D.rt(), Result);
      return true;
    }
    case Opcode::MTSPR:
      emitVoidIntrinsic(Intrinsic::SPUWriteSpecial,
                        {imm(D.ra()), quadword(D.rt())});
      return true;
    case Opcode::WRCH: {
      const bool Mailbox =
          D.ra() == kOutboundMailbox || D.ra() == kOutboundInterruptMailbox;
      const auto Value = Mailbox ? pack({lane(D.rt()), imm(0), imm(0), imm(0)})
                                 : quadword(D.rt());
      emitVoidIntrinsic(Intrinsic::SPUWriteChannel, {imm(D.ra()), Value});
      return true;
    }
    case Opcode::MFSPR:
    case Opcode::RDCH: {
      NdVar V = makeTemp(kQuadwordBytes);
      emitIntrinsic(D.opcode() == Opcode::MFSPR ? Intrinsic::SPUReadSpecial
                                                : Intrinsic::SPUReadChannel,
                    V, {imm(D.ra())});
      if (D.opcode() == Opcode::RDCH && D.ra() == kInboundMailbox) {
        const auto First = slice(V, kQuadwordBytes - kWordBytes, kWordBytes);
        write(D.rt(), {First, imm(0), imm(0), imm(0)});
      } else {
        write(D.rt(), unpack(V));
      }
      return true;
    }
    case Opcode::RCHCNT: {
      NdVar V = makeTemp(kWordBytes);
      emitIntrinsic(Intrinsic::SPUChannelCount, V, {imm(D.ra())});
      write(D.rt(), {V, imm(0), imm(0), imm(0)});
      return true;
    }
    default:
      return false;
    }
  }

  bool memory() {
    NdVar Address;
    switch (D.opcode()) {
    case Opcode::LQD:
    case Opcode::STQD:
      Address = op(NdOp::INT_ADD, lane(D.ra()), imm(D.displacement()));
      break;
    case Opcode::LQX:
    case Opcode::STQX:
      Address = op(NdOp::INT_ADD, lane(D.ra()), lane(D.rb()));
      break;
    case Opcode::LQA:
    case Opcode::STQA:
    case Opcode::LQR:
    case Opcode::STQR:
      Address = NdVar::addressFragment(D.target(Addr) & kQuadwordMask, Width);
      break;
    default:
      return false;
    }
    if (!Address.isConst())
      Address = op(NdOp::INT_AND, Address, imm(kQuadwordMask));

    const auto T = D.rt();
    if (D.opcode() == Opcode::STQD || D.opcode() == Opcode::STQX ||
        D.opcode() == Opcode::STQA || D.opcode() == Opcode::STQR)
      emit(NdOp::STORE, {}, {Address, quadword(T)});
    else
      write(T, unpack(load(Address, kQuadwordBytes)));
    return true;
  }

  // A shift count spans twice the element width. Clamp the actual IR
  // shift so that no path evaluates a shift by the width of its input.
  NdVar shift(NdVar X, NdVar Y, NdOp Direction) {
    const unsigned Size = X.Size, Bits = Size * 8;
    const bool Right = Direction != NdOp::INT_LEFT;
    const bool Arithmetic = Direction == NdOp::INT_ASHR;
    const auto Zero = literal(0, Size);
    const auto Last = literal(Bits - 1, Size);
    if (Y.isConst()) {
      const unsigned Count = (Right ? -Y.Offset : Y.Offset) & (Bits * 2 - 1);
      if (Count == 0)
        return X;
      if (Count >= Bits && !Arithmetic)
        return Zero;
      return op(Direction, X, Count >= Bits ? Last : literal(Count, Size));
    }
    NdVar Count = Right ? op(NdOp::INT_SUB, Zero, Y) : Y;
    Count = op(NdOp::INT_AND, Count, literal(2 * Bits - 1, Size));
    const NdVar Within = op(NdOp::INT_LESS, Count, literal(Bits, Size), 1);
    const NdVar Limited = op(NdOp::INT_AND, Count, Last);
    if (Arithmetic)
      return op(Direction, X, select(Within, Limited, Last));
    return select(Within, op(Direction, X, Limited), Zero);
  }

  NdVar mask(NdVar Condition, unsigned Size) {
    return op(NdOp::INT_SUB, literal(0, Size), resize(Condition, Size));
  }

  // Lane-wise operations with byte, halfword and word variants. An immediate
  // is replicated after extending or truncating it to the element width.
  std::optional<NdVar> element(NdVar X, NdVar Y) {
    const auto Size = X.Size;
    switch (D.opcode()) {
    case Opcode::A:
    case Opcode::AH:
    case Opcode::AI:
    case Opcode::AHI:
      return op(NdOp::INT_ADD, X, Y);
    case Opcode::SF:
    case Opcode::SFH:
    case Opcode::SFI:
    case Opcode::SFHI:
      return op(NdOp::INT_SUB, Y, X);
    case Opcode::AND:
    case Opcode::ANDI:
    case Opcode::ANDHI:
    case Opcode::ANDBI:
      return op(NdOp::INT_AND, X, Y);
    case Opcode::OR:
    case Opcode::ORI:
    case Opcode::ORHI:
    case Opcode::ORBI:
      return op(NdOp::INT_OR, X, Y);
    case Opcode::XOR:
    case Opcode::XORI:
    case Opcode::XORHI:
    case Opcode::XORBI:
      return op(NdOp::INT_XOR, X, Y);
    case Opcode::CEQ:
    case Opcode::CEQH:
    case Opcode::CEQB:
    case Opcode::CEQI:
    case Opcode::CEQHI:
    case Opcode::CEQBI:
      return mask(op(NdOp::INT_EQUAL, X, Y, 1), Size);
    case Opcode::CGT:
    case Opcode::CGTH:
    case Opcode::CGTB:
    case Opcode::CGTI:
    case Opcode::CGTHI:
    case Opcode::CGTBI:
      return mask(op(NdOp::INT_SLESS, Y, X, 1), Size);
    case Opcode::CLGT:
    case Opcode::CLGTH:
    case Opcode::CLGTB:
    case Opcode::CLGTI:
    case Opcode::CLGTHI:
    case Opcode::CLGTBI:
      return mask(op(NdOp::INT_LESS, Y, X, 1), Size);
    case Opcode::SHL:
    case Opcode::SHLH:
    case Opcode::SHLI:
    case Opcode::SHLHI:
      return shift(X, Y, NdOp::INT_LEFT);
    case Opcode::ROT:
    case Opcode::ROTH:
    case Opcode::ROTI:
    case Opcode::ROTHI:
      return rotate(X, Y);
    case Opcode::ROTM:
    case Opcode::ROTHM:
    case Opcode::ROTMI:
    case Opcode::ROTHMI:
      return shift(X, Y, NdOp::INT_RIGHT);
    case Opcode::ROTMA:
    case Opcode::ROTMAH:
    case Opcode::ROTMAI:
    case Opcode::ROTMAHI:
      return shift(X, Y, NdOp::INT_ASHR);
    case Opcode::CNTB:
      return op(NdOp::POPCOUNT, X);
    case Opcode::XSBH:
      return resize(resize(X, 1), 2, true);
    case Opcode::ABSDB:
      return select(op(NdOp::INT_LESS, X, Y, 1), op(NdOp::INT_SUB, Y, X),
                    op(NdOp::INT_SUB, X, Y));
    case Opcode::AVGB: {
      auto Sum = op(NdOp::INT_ADD, resize(X, 2), resize(Y, 2));
      auto One = literal(1, 2);
      return resize(op(NdOp::INT_RIGHT, op(NdOp::INT_ADD, Sum, One), One), 1);
    }
    default:
      return std::nullopt;
    }
  }

  static unsigned elementBytes(Opcode Code) {
    switch (Code) {
    case Opcode::AH:
    case Opcode::AHI:
    case Opcode::SFH:
    case Opcode::SFHI:
    case Opcode::ANDHI:
    case Opcode::ORHI:
    case Opcode::XORHI:
    case Opcode::CEQH:
    case Opcode::CEQHI:
    case Opcode::CGTH:
    case Opcode::CGTHI:
    case Opcode::CLGTH:
    case Opcode::CLGTHI:
    case Opcode::SHLH:
    case Opcode::SHLHI:
    case Opcode::ROTH:
    case Opcode::ROTHI:
    case Opcode::ROTHM:
    case Opcode::ROTHMI:
    case Opcode::ROTMAH:
    case Opcode::ROTMAHI:
    case Opcode::XSBH:
      return 2;
    case Opcode::ANDBI:
    case Opcode::ORBI:
    case Opcode::XORBI:
    case Opcode::CEQB:
    case Opcode::CEQBI:
    case Opcode::CGTB:
    case Opcode::CGTBI:
    case Opcode::CLGTB:
    case Opcode::CLGTBI:
    case Opcode::CNTB:
    case Opcode::ABSDB:
    case Opcode::AVGB:
      return 1;
    default:
      return kWordBytes;
    }
  }

  std::optional<NdVar> elements(NdVar A, NdVar B) {
    const unsigned Size = elementBytes(D.opcode());
    std::array<NdVar, kWordBytes> Pieces{};
    for (unsigned Off = 0; Off < kWordBytes; Off += Size) {
      auto X = slice(A, Off, Size);
      NdVar Y;
      if (D.format() == Format::RI10)
        Y = literal(D.signed10(), Size);
      else if (D.format() == Format::RI7)
        Y = literal(D.signed7(), Size);
      else if (D.format() == Format::RR)
        Y = slice(B, Off, Size);
      auto V = element(X, Y);
      if (!V)
        return std::nullopt;
      Pieces[Off] = *V;
    }
    return pack(Pieces, Size);
  }

  NdVar pack(std::array<NdVar, kWordBytes> Pieces, unsigned Size) {
    for (; Size < kWordBytes; Size *= 2)
      for (unsigned Off = 0; Off < kWordBytes; Off += 2 * Size)
        Pieces[Off] = join(Pieces[Off + Size], Pieces[Off]);
    return Pieces[0];
  }

  NdVar gather(unsigned L, unsigned Size) {
    if (L)
      return imm(0);
    NdVar Result = imm(0);
    for (unsigned I = 0; I < kQuadwordBytes / Size; ++I) {
      unsigned Byte = I * Size;
      NdVar V = lane(D.ra(), kWordsPerRegister - 1 - Byte / kWordBytes);
      auto Flag = bit(V, (Byte % kWordBytes) * 8);
      if (I)
        Flag = op(NdOp::INT_LEFT, Flag, imm(I));
      Result = op(NdOp::INT_OR, Result, Flag);
    }
    return Result;
  }

  NdVar formMask(unsigned L, unsigned Size) {
    unsigned Start = (kWordsPerRegister - 1 - L) * kWordBytes / Size;
    std::array<NdVar, kWordBytes> Values{};
    for (unsigned I = 0; I < kWordBytes / Size; ++I)
      Values[I * Size] =
          D.opcode() == Opcode::FSMBI
              ? literal(0u - ((D.i16() >> (Start + I)) & 1), Size)
              : mask(bit(lane(D.ra()), Start + I), Size);
    return pack(Values, Size);
  }

  // Byte controls 0..127 index the concatenation RA || RB with five
  // low bits. The upper three bits select a constant for other controls.
  NdVar shuffleByte(NdVar Control, const Words &Pairs) {
    NdVar Index = resize(Control, kWordBytes);
    NdVar High = bit(Index, 4);
    NdVar Odd = bit(Index, 3);
    auto test = [&](NdVar Flag) {
      return op(NdOp::INT_NOTEQUAL, Flag, imm(0), 1);
    };
    const NdVar Second = test(Odd);
    NdVar Pair = select(test(High), select(Second, Pairs[3], Pairs[2]),
                        select(Second, Pairs[1], Pairs[0]));
    const NdVar Offset = op(NdOp::INT_AND, Index, imm(7));
    NdVar Count = op(NdOp::INT_LEFT, op(NdOp::INT_SUB, imm(7), Offset), imm(3));
    NdVar Value = resize(op(NdOp::INT_RIGHT, Pair, resize(Count, 8)), 1);
    auto Below = [&](unsigned N) {
      return op(NdOp::INT_LESS, Index, imm(N), 1);
    };
    NdVar Special =
        select(Below(0xc0), literal(0, 1),
               select(Below(0xe0), literal(0xff, 1), literal(0x80, 1)));
    return select(Below(0x80), Value, Special);
  }

  // The first word of an inserted element selects bytes 0..3 of RA,
  // the second (for a doubleword) bytes 4..7.
  static uint32_t insertionControl(unsigned SourceWord) {
    return 0x00010203u + SourceWord * 0x04040404u;
  }

  void insertWords(unsigned ElementWords) {
    Words Result;
    for (unsigned L = 0; L < Result.size(); ++L) {
      const unsigned From = L % ElementWords;
      const NdVar Take =
          op(NdOp::INT_EQUAL, lane(D.rc(), L), imm(insertionControl(From)), 1);
      Result[L] = select(Take, lane(D.ra(), From), lane(D.rb(), L));
    }
    write(D.rt(), Result);
  }

  Words shuffle() {
    Words Pairs;
    for (unsigned J = 0; J < Pairs.size(); ++J) {
      const unsigned R = J < 2 ? D.ra() : D.rb();
      const unsigned First = (J % 2) * 2;
      Pairs[J] = join(lane(R, First), lane(R, First + 1));
    }
    Words Result;
    for (unsigned L = 0; L < kWordsPerRegister; ++L) {
      std::array<NdVar, kWordBytes> Bytes{};
      for (unsigned J = 0; J < kWordBytes; ++J)
        Bytes[J] = shuffleByte(slice(lane(D.rc(), L), J, 1), Pairs);
      Result[L] = pack(Bytes, 1);
    }
    return Result;
  }

  NdVar shiftedBytes(unsigned L) {
    const bool Rotate = D.opcode() == Opcode::ROTQBYI;
    const bool Right = D.opcode() == Opcode::ROTQMBYI;
    const unsigned Count =
        (Right ? 0u - D.rb() : D.rb()) & (2 * kQuadwordBytes - 1);
    std::array<NdVar, kWordBytes> Bytes{};
    for (unsigned J = 0; J < kWordBytes; ++J) {
      unsigned Index = L * kWordBytes + kWordBytes - 1 - J;
      Index = Right ? Index - Count : Index + Count;
      if (Rotate)
        Index %= kQuadwordBytes;
      Bytes[J] = Index >= kQuadwordBytes
                     ? literal(0, 1)
                     : slice(lane(D.ra(), Index / kWordBytes),
                             kWordBytes - 1 - Index % kWordBytes, 1);
    }
    return pack(Bytes, 1);
  }

  // A quadword is numbered from the most significant byte. The bit
  // count forms use the preferred word of RB, including when RB is
  // the destination.
  Words quadShift(bool Bytes, bool FromBits, bool Rotate, bool Right) {
    const unsigned Bits = kQuadwordBytes * 8;
    NdVar Count = D.format() == Format::RI7 ? imm(D.rb()) : lane(D.rb());
    if (FromBits)
      Count = op(NdOp::INT_RIGHT, Count, imm(3));
    if (Right)
      Count = op(NdOp::INT_SUB, imm(0), Count);
    if (Bytes)
      Count = op(NdOp::INT_LEFT, Count, imm(3));
    // The low seven bits give a safe shift. The next bit zeroes the
    // result for shifts by 16..31 bytes. Bit shifts count modulo eight.
    const NdVar Shift = op(NdOp::INT_AND, Count, imm(Bytes ? Bits - 1 : 7));
    const unsigned A = D.ra();
    const NdVar High = join(lane(A, 0), lane(A, 1));
    const NdVar Low = join(lane(A, 2), lane(A, 3));
    const NdVar Source = join(High, Low);
    auto Value = op(Right ? NdOp::INT_RIGHT : NdOp::INT_LEFT, Source, Shift);
    if (Rotate) {
      const NdVar Back =
          op(NdOp::INT_AND, op(NdOp::INT_SUB, imm(0), Shift), imm(Bits - 1));
      Value = op(NdOp::INT_OR, Value, op(NdOp::INT_RIGHT, Source, Back));
    } else if (Bytes) {
      const NdVar Beyond = op(NdOp::INT_NOTEQUAL,
                              op(NdOp::INT_AND, Count, imm(Bits)), imm(0), 1);
      Value = select(Beyond, resize(imm(0), kQuadwordBytes), Value);
    }
    Words Result;
    for (unsigned L = 0; L < Result.size(); ++L)
      Result[L] =
          slice(Value, kQuadwordBytes - (L + 1) * kWordBytes, kWordBytes);
    return Result;
  }

  // The mask normally copies the second SHUFB source. Replace exactly
  // one aligned element with selectors for the first source's preferred
  // byte, halfword, word or doubleword.
  Words insertionMask(unsigned Size) {
    const NdVar Offset =
        D.format() == Format::ControlDisp ? imm(D.signed7()) : lane(D.rb());
    const NdVar Index =
        op(NdOp::INT_AND, op(NdOp::INT_ADD, lane(D.ra()), Offset),
           imm(kQuadwordBytes - Size));
    Words Result;
    for (unsigned L = 0; L < Result.size(); ++L) {
      const unsigned Start = L * kWordBytes;
      const uint32_t Keep = 0x10111213u + Start * 0x01010101u;
      if (Size >= kWordBytes) {
        const unsigned At = Start & ~(Size - 1);
        const uint32_t Take = insertionControl((Start - At) / kWordBytes);
        Result[L] = select(op(NdOp::INT_EQUAL, Index, imm(At), 1), imm(Take),
                           imm(Keep));
        continue;
      }
      std::array<NdVar, kWordBytes> Pieces{};
      for (unsigned J = 0; J < kWordBytes; J += Size) {
        const unsigned At = Start + kWordBytes - Size - J;
        Pieces[J] =
            select(op(NdOp::INT_EQUAL, Index, imm(At), 1),
                   literal(0x0203, Size), literal(Keep >> (8 * J), Size));
      }
      Result[L] = pack(Pieces, Size);
    }
    return Result;
  }

  NdVar byteSum(NdVar V) {
    auto Sum = resize(slice(V, 0, 1), 2);
    for (unsigned I = 1; I < kWordBytes; ++I)
      Sum = op(NdOp::INT_ADD, Sum, resize(slice(V, I, 1), 2));
    return Sum;
  }

  bool rearrange() {
    Words Result;
    switch (D.opcode()) {
    case Opcode::CBD:
    case Opcode::CBX:
      Result = insertionMask(1);
      break;
    case Opcode::CHD:
    case Opcode::CHX:
      Result = insertionMask(2);
      break;
    case Opcode::CWD:
    case Opcode::CWX:
      Result = insertionMask(kWordBytes);
      break;
    case Opcode::CDD:
    case Opcode::CDX:
      Result = insertionMask(2 * kWordBytes);
      break;
    case Opcode::ROTQBI:
    case Opcode::ROTQBII:
      Result = quadShift(false, false, true, false);
      break;
    case Opcode::SHLQBI:
    case Opcode::SHLQBII:
      Result = quadShift(false, false, false, false);
      break;
    case Opcode::ROTQMBI:
    case Opcode::ROTQMBII:
      Result = quadShift(false, false, false, true);
      break;
    case Opcode::ROTQBY:
    case Opcode::ROTQBYBI:
      Result = quadShift(true, D.opcode() == Opcode::ROTQBYBI, true, false);
      break;
    case Opcode::SHLQBY:
    case Opcode::SHLQBYBI:
      Result = quadShift(true, D.opcode() == Opcode::SHLQBYBI, false, false);
      break;
    case Opcode::ROTQMBY:
    case Opcode::ROTQMBYBI:
      Result = quadShift(true, D.opcode() == Opcode::ROTQMBYBI, false, true);
      break;
    default:
      return false;
    }
    write(D.rt(), Result);
    return true;
  }

  // Extended-range comparisons treat every exponent-zero encoding as
  // zero. Exponent 255 is part of the ordinary ordering, so using a host
  // floating-point comparison would misclassify some valid operands.
  NdVar compareSingle(NdVar A, NdVar B) {
    const auto Code = D.opcode();
    auto key = [&](NdVar X) {
      auto Magnitude = op(NdOp::INT_AND, X, imm(0x7fffffffu));
      auto IsZero = op(NdOp::INT_LESS, Magnitude, imm(0x00800000u), 1);
      auto Value = Code == Opcode::FCEQ ? X : Magnitude;
      if (Code == Opcode::FCGT) {
        // Convert sign and magnitude to an ordered signed integer.
        auto Sign = op(NdOp::INT_ASHR, X, imm(31));
        Value = op(NdOp::INT_SUB, op(NdOp::INT_XOR, Magnitude, Sign), Sign);
      }
      return select(IsZero, imm(0), Value);
    };
    const bool Equal = Code == Opcode::FCEQ || Code == Opcode::FCMEQ;
    auto Left = key(A), Right = key(B);
    return mask(op(Equal ? NdOp::INT_EQUAL : NdOp::INT_SLESS, Right, Left, 1),
                Width);
  }

  struct DoubleInput {
    NdVar Raw, Magnitude, NaN, Denormal;
  };

  static NdVar doubleBits(uint64_t Value) {
    return NdVar::scalar(Value, 2 * kWordBytes);
  }

  DoubleInput classifyDouble(unsigned R, unsigned L) {
    auto Raw = join(lane(R, L), lane(R, L + 1));
    auto Bits = op(NdOp::INT_AND, Raw, doubleBits(0x7fffffffffffffffULL));
    auto NaN = op(NdOp::INT_LESS, doubleBits(0x7ff0000000000000ULL), Bits, 1);
    auto Tiny = op(NdOp::INT_LESS, Bits, doubleBits(0x0010000000000000ULL), 1);
    auto Nonzero = op(NdOp::INT_NOTEQUAL, Bits, doubleBits(0), 1);
    return {Raw, Bits, NaN, op(NdOp::BOOL_AND, Tiny, Nonzero)};
  }

  // DFTSV inspects the original encoding, including signed zeros and
  // denormals. In each pair of I7 bits the lower bit selects a negative.
  NdVar testDouble(DoubleInput A) {
    const unsigned Checks = D.rb();
    auto Negative = op(NdOp::INT_SLESS, A.Raw, doubleBits(0), 1);
    auto enabled = [&](unsigned Bit) {
      return select(Negative, imm((Checks & Bit) != 0),
                    imm((Checks & (2 * Bit)) != 0));
    };
    auto Infinity =
        op(NdOp::INT_EQUAL, A.Magnitude, doubleBits(0x7ff0000000000000ULL), 1);
    auto Zero = op(NdOp::INT_EQUAL, A.Magnitude, doubleBits(0), 1);
    auto Match = select(A.Denormal, enabled(1), imm(0));
    Match = select(Zero, enabled(4), Match);
    Match = select(Infinity, enabled(16), Match);
    return mask(select(A.NaN, imm((Checks & 64) != 0), Match), Width);
  }

  NdVar compareDouble(DoubleInput A, DoubleInput B, NdVar &Flags) {
    const auto Code = D.opcode();
    const bool Equal = Code == Opcode::DFCEQ || Code == Opcode::DFCMEQ;
    const bool Absolute = Code == Opcode::DFCMEQ || Code == Opcode::DFCMGT;
    auto key = [&](DoubleInput X) {
      // Treat denormal inputs like the other Cell arithmetic operations.
      // Signed magnitude converted to two's complement also joins both zeros.
      auto V = select(X.Denormal, doubleBits(0), X.Magnitude);
      if (Absolute)
        return V;
      auto Sign = op(NdOp::INT_ASHR, X.Raw, imm(63));
      return op(NdOp::INT_SUB, op(NdOp::INT_XOR, V, Sign), Sign);
    };
    const auto Left = key(A), Right = key(B);
    const auto Match =
        op(Equal ? NdOp::INT_EQUAL : NdOp::INT_SLESS, Right, Left, 1);
    // Both quiet and signaling NaNs raise INV. No NaN result is produced.
    auto Unordered = op(NdOp::BOOL_OR, A.NaN, B.NaN);
    auto Flushed = op(NdOp::BOOL_OR, A.Denormal, B.Denormal);
    Flags = op(NdOp::INT_OR, select(Unordered, imm(0x400), imm(0)),
               select(Flushed, imm(0x100), imm(0)));
    return select(Unordered, imm(0), mask(Match, Width));
  }

  void doublePredicate() {
    const bool Test = D.opcode() == Opcode::DFTSV;
    Words Result, Flags = {imm(0), imm(0), imm(0), imm(0)};
    for (unsigned I = 0; I < kWordsPerRegister / 2; ++I) {
      const auto A = classifyDouble(D.ra(), 2 * I);
      auto Word =
          Test ? testDouble(A)
               : compareDouble(A, classifyDouble(D.rb(), 2 * I), Flags[I + 1]);
      Result[2 * I] = Result[2 * I + 1] = Word;
    }
    if (!Test)
      emitVoidIntrinsic(Intrinsic::SPURaiseFPSCR, {pack(Flags)});
    write(D.rt(), Result);
  }

  // CFLTS and CFLTU do not set FPSCR flags. Place the implicit leading
  // one at bit 31, then align the magnitude with a single logical shift.
  // An exponent of zero stays zero even at the largest scale.
  NdVar toInteger(NdVar A) {
    constexpr unsigned Bias = 127;
    const unsigned Scale = D.scale();
    const bool Signed = D.opcode() == Opcode::CFLTS;
    auto Exponent =
        op(NdOp::INT_AND, op(NdOp::INT_RIGHT, A, imm(23)), imm(0xff));
    auto Significand =
        op(NdOp::INT_OR, op(NdOp::INT_LEFT, A, imm(8)), imm(0x80000000u));
    // Keep the shift defined even for values discarded by the selects.
    auto Shift = op(NdOp::INT_SUB, imm(Bias + 31 - Scale), Exponent);
    auto Magnitude =
        op(NdOp::INT_RIGHT, Significand, op(NdOp::INT_AND, Shift, imm(31)));
    auto Small =
        op(NdOp::INT_LESS, Exponent, imm(Scale == Bias ? 1 : Bias - Scale), 1);
    auto Fits =
        op(NdOp::INT_LESS, Exponent, imm(Bias + (Signed ? 31 : 32) - Scale), 1);
    auto Negative = op(NdOp::INT_SLESS, A, imm(0), 1);
    Magnitude = select(Small, imm(0), Magnitude);
    if (!Signed)
      return select(Negative, imm(0),
                    select(Fits, Magnitude, imm(0xffffffffu)));
    auto Value =
        select(Negative, op(NdOp::INT_SUB, imm(0), Magnitude), Magnitude);
    auto Limit = select(Negative, imm(0x80000000u), imm(0x7fffffffu));
    return select(Fits, Value, Limit);
  }

  // Integer magnitudes fit exactly in the exponent range through scale
  // 126. Shift the leading one to the top, dropping the low eight bits to
  // truncate, including for negative numbers. ORing in one for the count
  // keeps the shift below 32 without changing any nonzero count.
  NdVar fromInteger(NdVar A, NdVar &Flags) {
    const bool Signed = D.opcode() == Opcode::CSFLT;
    NdVar Magnitude = A;
    if (Signed) {
      auto Negative = op(NdOp::INT_SLESS, A, imm(0), 1);
      Magnitude = select(Negative, op(NdOp::INT_SUB, imm(0), A), A);
    }
    auto Leading = op(NdOp::LZCOUNT, op(NdOp::INT_OR, Magnitude, imm(1)));
    auto Normal = op(NdOp::INT_LEFT, Magnitude, Leading);
    auto Fraction = op(NdOp::INT_AND, op(NdOp::INT_RIGHT, Normal, imm(8)),
                       imm(0x007fffffu));
    auto Exponent = op(NdOp::INT_SUB, imm(127 + 31 - D.scale()), Leading);
    auto Value =
        op(NdOp::INT_OR, op(NdOp::INT_LEFT, Exponent, imm(23)), Fraction);
    if (Signed)
      Value = op(NdOp::INT_OR, Value, op(NdOp::INT_AND, A, imm(0x80000000u)));
    // Only a magnitude of one at scale 127 is nonzero and below
    // the normal range. Set both UNF and DIFF for that slice.
    if (D.scale() == 127) {
      auto Tiny = op(NdOp::INT_EQUAL, Magnitude, imm(1), 1);
      Flags = select(Tiny, imm(3), imm(0));
      return select(op(NdOp::INT_LESS, Magnitude, imm(2), 1), imm(0), Value);
    }
    return select(op(NdOp::INT_EQUAL, A, imm(0), 1), imm(0), Value);
  }

  // SPU ISA 9.2.1. FESD interprets an IEEE single, including infinities,
  // unlike the extended-range arithmetic instructions. Model the original
  // Cell/B.E. profile with signed flush of subnormal inputs and the default
  // quiet NaN. These choices set the corresponding sticky FPSCR flags.
  void extendSingle() {
    Words Result;
    Words Flags = {imm(0), imm(0), imm(0), imm(0)};
    for (unsigned I = 0; I < kWordsPerRegister / 2; ++I) {
      const auto Input = lane(D.ra(), 2 * I);
      const auto Sign = op(NdOp::INT_AND, Input, imm(0x80000000u));
      const auto Bits = op(NdOp::INT_AND, Input, imm(0x7fffffffu));
      const auto Tiny = op(NdOp::INT_LESS, Bits, imm(0x00800000u), 1);
      const auto Inf = op(NdOp::INT_EQUAL, Bits, imm(0x7f800000u), 1);
      const auto NaN = op(NdOp::INT_LESS, imm(0x7f800000u), Bits, 1);

      // Rebase the exponent and split the 23 fraction bits, 20 in the
      // upper word and 3 in the lower. The extension is exact.
      const auto Head = op(NdOp::INT_ADD, op(NdOp::INT_RIGHT, Bits, imm(3)),
                           imm((1023 - 127) << 20));
      const auto High =
          select(Tiny, imm(0), select(Inf, imm(0x7ff00000u), Head));
      Result[2 * I] =
          select(NaN, imm(0x7ff80000u), op(NdOp::INT_OR, Sign, High));
      const auto Low = op(NdOp::INT_LEFT, Bits, imm(29));
      Result[2 * I + 1] = select(Tiny, imm(0), select(NaN, imm(0), Low));

      // IEEE exceptions for the two doubleword slots occupy bits
      // 50..55 and 82..87. Only INV, NAN and DENORM can arise here.
      const auto Signaling = op(NdOp::INT_LESS, Bits, imm(0x7fc00000u), 1);
      const auto Zero = op(NdOp::INT_EQUAL, Bits, imm(0), 1);
      const auto Denorm =
          select(Tiny, select(Zero, imm(0), imm(0x100)), imm(0));
      Flags[1 + I] =
          select(NaN, select(Signaling, imm(0x600), imm(0x200)), Denorm);
    }
    emitVoidIntrinsic(Intrinsic::SPURaiseFPSCR, {pack(Flags)});
    write(D.rt(), Result);
  }

  // FRDS first rounds to 24 bits of precision as if the exponent were
  // unbounded. Align tiny values farther to the right to allow gradual
  // underflow. At 54 discarded bits even the leading bit is below half an
  // ulp. Larger counts have the same rounding decision in every mode.
  NdVar roundSignificand(NdVar Mantissa, NdVar Shift, NdVar Nearest, NdVar Away,
                         NdVar &Inexact) {
    const auto One = NdVar::scalar(1, Mantissa.Size);
    const auto Unit = op(NdOp::INT_LEFT, One, Shift);
    const auto Half = op(NdOp::INT_RIGHT, Unit, imm(1));
    const auto Rest = op(NdOp::INT_AND, Mantissa, op(NdOp::INT_SUB, Unit, One));
    const auto Kept = resize(op(NdOp::INT_RIGHT, Mantissa, Shift), kWordBytes);
    Inexact = op(NdOp::INT_NOTEQUAL, Rest, NdVar::scalar(0, Rest.Size), 1);

    const auto Odd = op(NdOp::INT_NOTEQUAL, bit(Kept, 0), imm(0), 1);
    const auto Tie = op(NdOp::INT_EQUAL, Rest, Half, 1);
    const auto Above = op(NdOp::INT_LESS, Half, Rest, 1);
    const auto RoundUp = op(NdOp::BOOL_OR, Above, op(NdOp::BOOL_AND, Tie, Odd));
    const auto Increment =
        select(Nearest, RoundUp, op(NdOp::BOOL_AND, Away, Inexact));
    return op(NdOp::INT_ADD, Kept, resize(Increment, kWordBytes));
  }

  NdVar roundDouble(NdVar High, NdVar Low, NdVar Mode, NdVar &Flags) {
    constexpr unsigned MinExponent = 1023 - 126;
    constexpr unsigned MaxExponent = 1023 + 127;
    constexpr unsigned Drop = 52 - 23;
    const auto Sign = op(NdOp::INT_AND, High, imm(0x80000000u));
    const auto Bits = op(NdOp::INT_AND, High, imm(0x7fffffffu));
    const auto Exponent = op(NdOp::INT_RIGHT, Bits, imm(20));
    const auto Fraction = op(NdOp::INT_AND, High, imm(0xfffff));
    const auto Mantissa = join(op(NdOp::INT_OR, Fraction, imm(0x100000)), Low);
    const auto Tiny = op(NdOp::INT_LESS, Exponent, imm(MinExponent), 1);
    const auto Distance = op(NdOp::INT_SUB, imm(MinExponent + Drop), Exponent);
    const auto Shift = select(
        Tiny,
        select(op(NdOp::INT_LESS, Distance, imm(54), 1), Distance, imm(54)),
        imm(Drop));

    // RN = 2 rounds positive magnitudes up and RN = 3 rounds negative
    // magnitudes up. Neither direction increments an exact result.
    const auto Nearest = op(NdOp::INT_EQUAL, Mode, imm(0), 1);
    const auto Away =
        op(NdOp::INT_EQUAL, Mode, op(NdOp::INT_ADD, imm(2), bit(High, 31)), 1);
    NdVar Inexact;
    const auto Rounded =
        roundSignificand(Mantissa, Shift, Nearest, Away, Inexact);
    // The implicit leading one contributes the first exponent unit.
    // Addition carries a rounded fraction into the next exponent.
    const auto Base =
        select(Tiny, imm(0), op(NdOp::INT_SUB, Exponent, imm(MinExponent)));
    const auto Magnitude =
        op(NdOp::INT_ADD, op(NdOp::INT_LEFT, Base, imm(23)), Rounded);
    const auto Infinity = imm(0x7f800000u);
    const auto Overflow =
        op(NdOp::BOOL_OR, op(NdOp::INT_LESS, imm(MaxExponent), Exponent, 1),
           op(NdOp::INT_LESSEQUAL, Infinity, Magnitude, 1));
    const auto Limit =
        select(op(NdOp::BOOL_OR, Nearest, Away), Infinity, imm(0x7f7fffffu));
    auto Value = select(Overflow, Limit, Magnitude);
    // SPU ISA 9.2.2 measures tininess before rounding and only raises
    // underflow for inexact results. Overflow always implies inexact.
    Flags =
        select(Overflow, imm(0x2800),
               select(Inexact, select(Tiny, imm(0x1800), imm(0x800)), imm(0)));

    // Replace the finite computation for zeros, subnormal inputs,
    // infinities and NaNs using the same Cell/B.E. profile as FESD.
    const auto ZeroExp = op(NdOp::INT_EQUAL, Exponent, imm(0), 1);
    const auto MaxExp = op(NdOp::INT_EQUAL, Exponent, imm(0x7ff), 1);
    const auto HasPayload =
        op(NdOp::INT_NOTEQUAL, op(NdOp::INT_OR, Fraction, Low), imm(0), 1);
    const auto NaN = op(NdOp::BOOL_AND, MaxExp, HasPayload);
    const auto Signaling = op(NdOp::INT_LESS, Fraction, imm(0x80000), 1);
    Value = select(ZeroExp, imm(0), select(MaxExp, Infinity, Value));
    Flags = select(ZeroExp, select(HasPayload, imm(0x100), imm(0)),
                   select(MaxExp, imm(0), Flags));
    Flags = select(NaN, select(Signaling, imm(0x600), imm(0x200)), Flags);
    return select(NaN, imm(0x7fc00000u), op(NdOp::INT_OR, Sign, Value));
  }

  void narrowDouble() {
    NdVar Status = makeTemp(kQuadwordBytes);
    emitIntrinsic(Intrinsic::SPUReadFPSCR, Status);
    const auto Control = slice(Status, kQuadwordBytes - kWordBytes, kWordBytes);
    Words Result;
    Words Flags = {imm(0), imm(0), imm(0), imm(0)};
    for (unsigned I = 0; I < kWordsPerRegister / 2; ++I) {
      const auto Mode = op(
          NdOp::INT_AND, op(NdOp::INT_RIGHT, Control, imm(10 - 2 * I)), imm(3));
      Result[2 * I] = roundDouble(lane(D.ra(), 2 * I), lane(D.ra(), 2 * I + 1),
                                  Mode, Flags[I + 1]);
      Result[2 * I + 1] = imm(0);
    }
    emitVoidIntrinsic(Intrinsic::SPURaiseFPSCR, {pack(Flags)});
    write(D.rt(), Result);
  }

  std::optional<NdVar> compute(unsigned L) {
    const NdVar A = lane(D.ra(), L), B = lane(D.rb(), L), C = lane(D.rc(), L),
                T = lane(D.rt(), L);
    switch (D.opcode()) {
    case Opcode::CFLTS:
    case Opcode::CFLTU:
      return toInteger(A);
    case Opcode::FCEQ:
    case Opcode::FCMEQ:
    case Opcode::FCGT:
    case Opcode::FCMGT:
      return compareSingle(A, B);
    case Opcode::IL:
      return imm(D.signed16());
    case Opcode::ILA:
      return imm(D.i18());
    case Opcode::ILH:
      return imm(D.i16() * 0x10001u);
    case Opcode::ILHU:
      return imm(D.i16() << 16);
    case Opcode::IOHL:
      return op(NdOp::INT_OR, T, imm(D.i16()));
    case Opcode::ANDC:
      return op(NdOp::INT_AND, A, op(NdOp::INT_NOT, B));
    case Opcode::ORC:
      return op(NdOp::INT_OR, A, op(NdOp::INT_NOT, B));
    case Opcode::NAND:
      return op(NdOp::INT_NOT, op(NdOp::INT_AND, A, B));
    case Opcode::NOR:
      return op(NdOp::INT_NOT, op(NdOp::INT_OR, A, B));
    case Opcode::EQV:
      return op(NdOp::INT_NOT, op(NdOp::INT_XOR, A, B));
    case Opcode::SELB:
      return op(NdOp::INT_OR, op(NdOp::INT_AND, A, op(NdOp::INT_NOT, C)),
                op(NdOp::INT_AND, B, C));
    case Opcode::CLZ:
      return op(NdOp::LZCOUNT, A);
    case Opcode::XSHW:
      return resize(resize(A, 2), kWordBytes, true);
    case Opcode::XSWD:
      if (L & 1)
        return A;
      return op(NdOp::INT_ASHR, lane(D.ra(), L + 1), imm(31));
    case Opcode::ADDX:
      return op(NdOp::INT_ADD, op(NdOp::INT_ADD, A, B), bit(T, 0));
    case Opcode::SFX:
      return op(NdOp::INT_ADD, op(NdOp::INT_ADD, op(NdOp::INT_NOT, A), B),
                bit(T, 0));
    case Opcode::CGX:
    case Opcode::BGX: {
      // Subtracting with borrow adds the complement and carry-in.
      // Widen before either addition, including when A+B is all ones.
      const NdVar X = D.opcode() == Opcode::BGX ? op(NdOp::INT_NOT, A) : A;
      const NdVar Partial = op(NdOp::INT_ADD, resize(X, 8), resize(B, 8));
      const NdVar Sum = op(NdOp::INT_ADD, Partial, resize(bit(T, 0), 8));
      return slice(Sum, kWordBytes, kWordBytes);
    }
    case Opcode::SUMB:
      return join(byteSum(B), byteSum(A));
    case Opcode::CG:
      // The unsigned sum carries exactly when B exceeds UINT32_MAX - A.
      return resize(op(NdOp::INT_LESS, op(NdOp::INT_NOT, A), B, 1), Width);
    case Opcode::BG:
      return resize(op(NdOp::INT_LESSEQUAL, A, B, 1), Width);
    case Opcode::MPYH:
      return op(NdOp::INT_MULT, op(NdOp::INT_AND, A, imm(0xffff0000)), B);
    case Opcode::MPY:
    case Opcode::MPYU:
    case Opcode::MPYI:
    case Opcode::MPYUI:
    case Opcode::MPYHH:
    case Opcode::MPYHHU:
    case Opcode::MPYS:
    case Opcode::MPYHHA:
    case Opcode::MPYHHAU:
    case Opcode::MPYA: {
      const auto Code = D.opcode();
      const bool Accumulate = Code == Opcode::MPYHHA || Code == Opcode::MPYHHAU;
      const bool High =
          Accumulate || Code == Opcode::MPYHH || Code == Opcode::MPYHHU;
      const bool Signed = Code != Opcode::MPYU && Code != Opcode::MPYUI &&
                          Code != Opcode::MPYHHU && Code != Opcode::MPYHHAU;
      auto Extend = [&](NdVar V) {
        return resize(slice(V, High ? 2 : 0, 2), Width, Signed);
      };
      const NdVar Y = D.format() == Format::RI10
                          ? resize(literal(D.signed10(), 2), Width, Signed)
                          : Extend(B);
      auto Product = op(NdOp::INT_MULT, Extend(A), Y);
      if (Code == Opcode::MPYS)
        return op(NdOp::INT_ASHR, Product, imm(16));
      if (Accumulate)
        return op(NdOp::INT_ADD, Product, T);
      return Code == Opcode::MPYA ? op(NdOp::INT_ADD, Product, C) : Product;
    }
    case Opcode::GB:
      return gather(L, 4);
    case Opcode::GBH:
      return gather(L, 2);
    case Opcode::GBB:
      return gather(L, 1);
    case Opcode::FSM:
      return formMask(L, 4);
    case Opcode::FSMH:
      return formMask(L, 2);
    case Opcode::FSMB:
    case Opcode::FSMBI:
      return formMask(L, 1);
    case Opcode::ORX: {
      if (L)
        return imm(0);
      NdVar Reduced = A;
      for (unsigned J = 1; J < kWordsPerRegister; ++J)
        Reduced = op(NdOp::INT_OR, Reduced, lane(D.ra(), J));
      return Reduced;
    }
    case Opcode::ROTQBYI:
    case Opcode::ROTQMBYI:
    case Opcode::SHLQBYI:
      return shiftedBytes(L);
    default:
      return elements(A, B);
    }
  }

  bool run() {
    if (branch() || memory() || stateAccess() || rearrange())
      return true;
    // ISA section 8. Branch hints affect prediction only, never the PC
    // or register state. Retain a separate instruction boundary.
    if (D.opcode() == Opcode::NOP || D.opcode() == Opcode::LNOP ||
        D.opcode() == Opcode::HBR || D.opcode() == Opcode::HBRA ||
        D.opcode() == Opcode::HBRR) {
      emit(NdOp::NOP, {}, {});
      return true;
    }
    if (D.opcode() == Opcode::SHUFB) {
      write(D.rt(), shuffle());
      return true;
    }
    if (D.opcode() == Opcode::DFCEQ || D.opcode() == Opcode::DFCMEQ ||
        D.opcode() == Opcode::DFCGT || D.opcode() == Opcode::DFCMGT ||
        D.opcode() == Opcode::DFTSV) {
      doublePredicate();
      return true;
    }
    if (D.opcode() == Opcode::FRDS) {
      narrowDouble();
      return true;
    }
    if (D.opcode() == Opcode::FESD) {
      extendSingle();
      return true;
    }
    if (D.opcode() == Opcode::CSFLT || D.opcode() == Opcode::CUFLT) {
      Words Values, Flags;
      for (unsigned L = 0; L < Values.size(); ++L)
        Values[L] = fromInteger(lane(D.ra(), L), Flags[L]);
      if (D.scale() == 127)
        emitVoidIntrinsic(Intrinsic::SPURaiseFPSCR, {pack(Flags)});
      write(D.rt(), Values);
      return true;
    }
    Words Result;
    for (unsigned L = 0; L < Result.size(); ++L) {
      auto V = compute(L);
      if (!V)
        return false;
      Result[L] = *V;
    }
    write(D.rt(), Result);
    return true;
  }
};

} // namespace

llvm::ArrayRef<LowOp> InsertionShuffles::read(
    va_t PC, uint32_t Word,
    llvm::function_ref<bool(llvm::ArrayRef<LowOp>)> Matches) {
  const unsigned Available = Next == PC ? ElementWords : 0;
  ElementWords = 0;
  if (!validPC(PC))
    return {};
  const Instruction D(Word);
  unsigned Produces = 0;
  switch (D.opcode()) {
  case Opcode::CWD:
  case Opcode::CWX:
    Produces = 1;
    break;
  case Opcode::CDD:
  case Opcode::CDX:
    Produces = 2;
    break;
  case Opcode::SHUFB:
    if (!Available || D.rc() != Control)
      return {};
    break;
  case Opcode::STQD:
  case Opcode::STQX:
  case Opcode::STQA:
  case Opcode::STQR:
  case Opcode::NOP:
  case Opcode::LNOP:
    // No register changes between the mask and the shuffle.
    if (!Available)
      return {};
    break;
  default:
    return {};
  }

  Scratch.clear();
  State Original(PC, D, Scratch);
  if (!Original.run() || !Matches(Scratch))
    return {};
  Next = PC + kInstructionBytes;
  if (Produces) {
    Control = D.rt();
    ElementWords = Produces;
    return {};
  }
  ElementWords = Available;
  if (D.opcode() != Opcode::SHUFB)
    return {};
  if (D.rt() == Control)
    ElementWords = 0;
  Scratch.clear();
  State(PC, D, Scratch).insertWords(Available);
  return Scratch;
}

IntegerControl control(const cs_insn &I) {
  if (auto D = checked(I))
    return transfer(*D, I.address);
  return {};
}

void lift(const cs_insn &I, std::vector<LowOp> &Ops) {
  if (auto D = checked(I)) {
    State S(I.address, *D, Ops);
    llvm::scope_exit Rollback([&] { Ops.resize(S.OpsStart); });
    if (S.run()) {
      Rollback.release();
      return;
    }
    const auto Mnemonic = std::string(D->name()) + D->suffix();
    throw UnliftedInstruction(I.address, Mnemonic.c_str(), I.op_str);
  }
  throw UnliftedInstruction(I.address, I.mnemonic, I.op_str);
}
} // namespace neverd::spu
