//===- M68KDecoder.cpp - M68000-family instruction decoder ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode the M68000 integer formats and their effective addresses. A source
/// and a destination may each consume extension words. Only a complete shape
/// can reach the physical instruction stream.
//===----------------------------------------------------------------------===//

#include "M68KDecoder.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace neverd::m68k {
namespace {

using Operand = cs_m68k_op;
constexpr auto Byte = M68K_CPU_SIZE_BYTE;
constexpr auto Word = M68K_CPU_SIZE_WORD;
constexpr auto Long = M68K_CPU_SIZE_LONG;
constexpr auto Unsized = M68K_CPU_SIZE_NONE;

// Full-format displacements use 0 for word, 1 for long in the physical
// operand. Distinguish an absent field from an encoded zero word.
constexpr uint8_t NullDisplacement = 2;

struct Opcode {
  unsigned Id;
  const char *Name;
};

constexpr Opcode mulDivOpcode(bool Multiply, bool Signed,
                              bool NarrowPair = false) {
  if (Multiply)
    return Signed ? Opcode{M68K_INS_MULS, "muls"}
                  : Opcode{M68K_INS_MULU, "mulu"};
  if (NarrowPair)
    return Signed ? Opcode{M68K_INS_DIVSL, "divsl"}
                  : Opcode{M68K_INS_DIVUL, "divul"};
  return Signed ? Opcode{M68K_INS_DIVS, "divs"} : Opcode{M68K_INS_DIVU, "divu"};
}

constexpr Opcode Branches[] = {
    {M68K_INS_BRA, "bra"}, {M68K_INS_BSR, "bsr"}, {M68K_INS_BHI, "bhi"},
    {M68K_INS_BLS, "bls"}, {M68K_INS_BCC, "bcc"}, {M68K_INS_BCS, "bcs"},
    {M68K_INS_BNE, "bne"}, {M68K_INS_BEQ, "beq"}, {M68K_INS_BVC, "bvc"},
    {M68K_INS_BVS, "bvs"}, {M68K_INS_BPL, "bpl"}, {M68K_INS_BMI, "bmi"},
    {M68K_INS_BGE, "bge"}, {M68K_INS_BLT, "blt"}, {M68K_INS_BGT, "bgt"},
    {M68K_INS_BLE, "ble"}};

constexpr Opcode Counters[] = {
    {M68K_INS_DBT, "dbt"},   {M68K_INS_DBF, "dbf"},   {M68K_INS_DBHI, "dbhi"},
    {M68K_INS_DBLS, "dbls"}, {M68K_INS_DBCC, "dbcc"}, {M68K_INS_DBCS, "dbcs"},
    {M68K_INS_DBNE, "dbne"}, {M68K_INS_DBEQ, "dbeq"}, {M68K_INS_DBVC, "dbvc"},
    {M68K_INS_DBVS, "dbvs"}, {M68K_INS_DBPL, "dbpl"}, {M68K_INS_DBMI, "dbmi"},
    {M68K_INS_DBGE, "dbge"}, {M68K_INS_DBLT, "dblt"}, {M68K_INS_DBGT, "dbgt"},
    {M68K_INS_DBLE, "dble"}};

constexpr Opcode SetConditions[] = {
    {M68K_INS_ST, "st"},   {M68K_INS_SF, "sf"},   {M68K_INS_SHI, "shi"},
    {M68K_INS_SLS, "sls"}, {M68K_INS_SCC, "scc"}, {M68K_INS_SCS, "scs"},
    {M68K_INS_SNE, "sne"}, {M68K_INS_SEQ, "seq"}, {M68K_INS_SVC, "svc"},
    {M68K_INS_SVS, "svs"}, {M68K_INS_SPL, "spl"}, {M68K_INS_SMI, "smi"},
    {M68K_INS_SGE, "sge"}, {M68K_INS_SLT, "slt"}, {M68K_INS_SGT, "sgt"},
    {M68K_INS_SLE, "sle"}};

constexpr Opcode TrapConditions[] = {
    {M68K_INS_TRAPT, "trapt"},   {M68K_INS_TRAPF, "trapf"},
    {M68K_INS_TRAPHI, "traphi"}, {M68K_INS_TRAPLS, "trapls"},
    {M68K_INS_TRAPCC, "trapcc"}, {M68K_INS_TRAPCS, "trapcs"},
    {M68K_INS_TRAPNE, "trapne"}, {M68K_INS_TRAPEQ, "trapeq"},
    {M68K_INS_TRAPVC, "trapvc"}, {M68K_INS_TRAPVS, "trapvs"},
    {M68K_INS_TRAPPL, "trappl"}, {M68K_INS_TRAPMI, "trapmi"},
    {M68K_INS_TRAPGE, "trapge"}, {M68K_INS_TRAPLT, "traplt"},
    {M68K_INS_TRAPGT, "trapgt"}, {M68K_INS_TRAPLE, "traple"}};

struct ControlRegister {
  unsigned Selector;
  m68k_reg Reg;
  const char *Name;
  Core First;
};

constexpr ControlRegister ControlRegisters[] = {
    {0x000, M68K_REG_SFC, "sfc", Core::M68010},
    {0x001, M68K_REG_DFC, "dfc", Core::M68010},
    {0x800, M68K_REG_USP, "usp", Core::M68010},
    {0x801, M68K_REG_VBR, "vbr", Core::M68010},
    {0x002, M68K_REG_CACR, "cacr", Core::M68020},
    {0x802, M68K_REG_CAAR, "caar", Core::M68020},
    {0x803, M68K_REG_MSP, "msp", Core::M68020},
    {0x804, M68K_REG_ISP, "isp", Core::M68020}};

// Bits 0..6 denote the first seven mode fields. Mode 7 has a separate
// bit for each legal selector, starting at bit 7 for absolute short.
enum EASet : unsigned {
  DataReg = 1 << 0,
  AddrReg = 1 << 1,
  Indirect = 1 << 2,
  PostInc = 1 << 3,
  PreDec = 1 << 4,
  Displaced = 1 << 5,
  Indexed = 1 << 6,
  Absolute = (1 << 7) | (1 << 8),
  PCRelative = (1 << 9) | (1 << 10),
  Immediate = 1 << 11,
  ControlAlterable = Indirect | Displaced | Indexed | Absolute,
  Control = ControlAlterable | PCRelative,
  MemoryAlterable = ControlAlterable | PostInc | PreDec,
  DataAlterable = DataReg | MemoryAlterable,
  Data = DataAlterable | PCRelative | Immediate,
  All = Data | AddrReg,
};

constexpr m68k_reg dataReg(unsigned Index) {
  return m68k_reg(M68K_REG_D0 + Index);
}

constexpr m68k_reg addressReg(unsigned Index) {
  return m68k_reg(M68K_REG_A0 + Index);
}

constexpr m68k_cpu_size sizeField(unsigned Field) {
  constexpr m68k_cpu_size Sizes[] = {Byte, Word, Long, Unsized};
  return Sizes[Field & 3];
}

void reg(Operand &O, m68k_reg R) {
  O.type = M68K_OP_REG;
  O.reg = R;
  if (R >= M68K_REG_D0 && R <= M68K_REG_D7)
    O.address_mode = M68K_AM_REG_DIRECT_DATA;
  else if (R >= M68K_REG_A0 && R <= M68K_REG_A7)
    O.address_mode = M68K_AM_REG_DIRECT_ADDR;
}

void regPair(Operand &O, m68k_reg First, m68k_reg Second) {
  O.type = M68K_OP_REG_PAIR;
  O.reg_pair = {First, Second};
}

void immediate(Operand &O, uint32_t Value) {
  O.type = M68K_OP_IMM;
  O.address_mode = M68K_AM_IMMEDIATE;
  O.imm = Value;
}

void branch(Operand &O, int32_t Disp, m68k_op_br_disp_size Size) {
  O.type = M68K_OP_BR_DISP;
  O.address_mode = M68K_AM_BRANCH_DISPLACEMENT;
  O.br_disp = {Disp, uint8_t(Size)};
}

// X and Y name the high and low three-bit register
// fields. OpMode can also carry a destination mode or direction and size.
struct Reader {
  llvm::ArrayRef<uint8_t> Code;
  cs_m68k &D;
  Core CPU;
  Operand &A = D.operands[0];
  Operand &B = D.operands[1];
  const uint16_t Bits = llvm::support::endian::read16be(Code.data());
  const unsigned X = (Bits >> 9) & 7;
  const unsigned Y = Bits & 7;
  const unsigned Mode = (Bits >> 3) & 7;
  const unsigned OpMode = (Bits >> 6) & 7;
  const m68k_cpu_size Size = sizeField(OpMode);
  size_t Cursor = sizeof(uint16_t);
  Opcode Op{};
  bool Suffix = false;

  bool word(uint16_t &Value) {
    if (Code.size() - Cursor < sizeof(Value))
      return false;
    Value = llvm::support::endian::read16be(Code.data() + Cursor);
    Cursor += sizeof(Value);
    return true;
  }

  bool literal(Operand &O, m68k_cpu_size Width) {
    uint16_t First, Second;
    if (!word(First))
      return false;
    if (Width == Long) {
      if (!word(Second))
        return false;
      immediate(O, (uint32_t(First) << 16) | Second);
    } else {
      immediate(O, Width == Byte ? uint8_t(First) : First);
    }
    return true;
  }

  bool displacement(unsigned Field, int32_t &Value, uint8_t &SizeCode) {
    uint16_t Hi, Lo;
    if (Field < 2) {
      SizeCode = NullDisplacement;
      Value = 0;
      return true;
    }
    if (!word(Hi))
      return false;
    if (Field == 2) {
      SizeCode = 0;
      Value = int16_t(Hi);
    } else {
      if (!word(Lo))
        return false;
      SizeCode = 1;
      Value = int32_t((uint32_t(Hi) << 16) | Lo);
    }
    return true;
  }

  bool indexed(Operand &O, bool PC) {
    uint16_t Ext;
    if (!word(Ext) || (CPU != Core::M68020 && (Ext & 0x0700)))
      return false;
    auto &M = O.mem;
    const bool Full = Ext & 0x0100;
    const bool SuppressIndex = Full && (Ext & 0x0040);
    if (!SuppressIndex) {
      M.index_reg = m68k_reg(M68K_REG_D0 + (Ext >> 12));
      M.index_size = (Ext >> 11) & 1;
      M.scale = 1u << ((Ext >> 9) & 3);
    }
    if (!Full) {
      O.address_mode =
          PC ? M68K_AM_PCI_INDEX_8_BIT_DISP : M68K_AM_AREGI_INDEX_8_BIT_DISP;
      M.disp = int8_t(Ext);
      return true;
    }

    // M68000 family reference, table 2-2. Bit 3 and action 100 are
    // reserved. Postindexing requires an index register.
    const unsigned Base = (Ext >> 4) & 3;
    const unsigned Action = Ext & 7;
    if (!Base || (Ext & 8) || Action == 4 || (SuppressIndex && Action > 4))
      return false;
    if (Ext & 0x0080)
      M.base_reg = M68K_REG_INVALID;
    if (!displacement(Base, M.in_disp, M.in_disp_size) ||
        !displacement(Action & 3, M.out_disp, M.out_disp_size))
      return false;
    if (!Action) {
      O.address_mode =
          PC ? M68K_AM_PCI_INDEX_BASE_DISP : M68K_AM_AREGI_INDEX_BASE_DISP;
    } else {
      M.in_base_reg = M.base_reg;
      if (Action < 4)
        O.address_mode =
            PC ? M68K_AM_PC_MEMI_PRE_INDEX : M68K_AM_MEMI_PRE_INDEX;
      else
        O.address_mode =
            PC ? M68K_AM_PC_MEMI_POST_INDEX : M68K_AM_MEMI_POST_INDEX;
    }
    return true;
  }

  bool ea(Operand &O, unsigned Field, unsigned Allowed, m68k_cpu_size Width) {
    const unsigned M = (Field >> 3) & 7, R = Field & 7;
    const unsigned Selector = M == 7 ? M + R : M;
    if (!(Allowed & (1u << Selector)) || (M == 1 && Width == Byte))
      return false;
    if (M < 2) {
      reg(O, M == 0 ? dataReg(R) : addressReg(R));
      return true;
    }
    if (M == 7 && R == 4)
      return literal(O, Width);
    O.type = M68K_OP_MEM;
    if (M != 7)
      O.mem.base_reg = addressReg(R);
    else if (R == 2 || R == 3)
      O.mem.base_reg = M68K_REG_PC;
    uint16_t First, Second;
    switch (Selector) {
    case 2:
      O.address_mode = M68K_AM_REGI_ADDR;
      return true;
    case 3:
      O.address_mode = M68K_AM_REGI_ADDR_POST_INC;
      return true;
    case 4:
      O.address_mode = M68K_AM_REGI_ADDR_PRE_DEC;
      return true;
    case 5:
    case 9:
      if (!word(First))
        return false;
      O.address_mode = M == 7 ? M68K_AM_PCI_DISP : M68K_AM_REGI_ADDR_DISP;
      O.mem.disp = int16_t(First);
      O.mem.disp_size = 1;
      return true;
    case 6:
    case 10:
      return indexed(O, M == 7);
    case 7:
      if (!word(First))
        return false;
      O.address_mode = M68K_AM_ABSOLUTE_DATA_SHORT;
      O.mem.address = First;
      return true;
    case 8:
      if (!word(First) || !word(Second))
        return false;
      O.address_mode = M68K_AM_ABSOLUTE_DATA_LONG;
      O.mem.address = (uint32_t(First) << 16) | Second;
      return true;
    default:
      return false;
    }
  }

  bool finish(Opcode Name, unsigned Count, m68k_cpu_size Width = Unsized,
              bool ShowSize = true) {
    Op = Name;
    D.op_count = Count;
    D.op_size.type = M68K_SIZE_TYPE_CPU;
    D.op_size.cpu_size = Width;
    Suffix = ShowSize && Width != Unsized;
    return true;
  }

  bool move() {
    constexpr m68k_cpu_size Widths[] = {Unsized, Byte, Long, Word};
    const auto Width = Widths[Bits >> 12];
    const bool Address = OpMode == 1;
    if (!ea(A, Bits, All, Width) ||
        !ea(B, (OpMode << 3) | X, DataAlterable | AddrReg, Width))
      return false;
    return finish(Address ? Opcode{M68K_INS_MOVEA, "movea"}
                          : Opcode{M68K_INS_MOVE, "move"},
                  2, Width);
  }

  bool alternateSpaceMove() {
    uint16_t Ext;
    if (!word(Ext) || (Ext & 0x07ff))
      return false;
    const bool Store = Ext & 0x0800;
    reg(Store ? A : B, m68k_reg(M68K_REG_D0 + (Ext >> 12)));
    return ea(Store ? B : A, Bits, MemoryAlterable, Size) &&
           finish({M68K_INS_MOVES, "moves"}, 2, Size);
  }

  bool boundsCompare() {
    uint16_t Ext;
    if (!word(Ext) || (Ext & 0x07ff))
      return false;
    const auto Width = sizeField(X);
    reg(B, m68k_reg(M68K_REG_D0 + (Ext >> 12)));
    const Opcode Op = Ext & 0x0800 ? Opcode{M68K_INS_CHK2, "chk2"}
                                   : Opcode{M68K_INS_CMP2, "cmp2"};
    return ea(A, Bits, Control, Width) && finish(Op, 2, Width);
  }

  bool compareSwap() {
    const auto Width = sizeField(X - 5);
    uint16_t First, Second;
    if (!word(First))
      return false;
    auto &C = D.operands[2];
    if ((Bits & 0x3f) == 0x3c) {
      // CAS2 uses the immediate EA slot. Both extension words encode a
      // compare register, an update register and a Dn/An holding an address.
      if (Width == Byte || !word(Second) || ((First | Second) & 0x0e38))
        return false;
      regPair(A, dataReg(First & 7), dataReg(Second & 7));
      regPair(B, dataReg((First >> 6) & 7), dataReg((Second >> 6) & 7));
      regPair(C, m68k_reg(M68K_REG_D0 + (First >> 12)),
              m68k_reg(M68K_REG_D0 + (Second >> 12)));
      return finish({M68K_INS_CAS2, "cas2"}, 3, Width);
    }
    if (First & 0xfe38)
      return false;
    reg(A, dataReg(First & 7));
    reg(B, dataReg((First >> 6) & 7));
    return ea(C, Bits, MemoryAlterable, Width) &&
           finish({M68K_INS_CAS, "cas"}, 3, Width);
  }

  bool moduleTransfer() {
    if (Mode < 2) {
      reg(A, Mode ? addressReg(Y) : dataReg(Y));
      return finish({M68K_INS_RTM, "rtm"}, 1);
    }
    uint16_t Count;
    if (!word(Count) || (Count & 0xff00))
      return false;
    immediate(A, Count);
    return ea(B, Bits, Control, Long) && finish({M68K_INS_CALLM, "callm"}, 2);
  }

  bool bitsOrImmediate() {
    if (CPU != Core::M68000 && (Bits & 0xff00) == 0x0e00 && Size)
      return alternateSpaceMove();
    const bool Dynamic = Bits & 0x0100;
    if (CPU == Core::M68020 && !Dynamic && !Size) {
      if (X < 3)
        return boundsCompare();
      if (X == 3)
        return moduleTransfer();
      if (X >= 5)
        return compareSwap();
    }
    if (Dynamic && Mode == 1) {
      // MOVEP occupies the address-register holes in dynamic bit operations.
      const bool Store = Bits & 0x0080;
      const auto Width = Bits & 0x0040 ? Long : Word;
      reg(Store ? A : B, dataReg(X));
      return ea(Store ? B : A, (5 << 3) | Y, Displaced, Width) &&
             finish({M68K_INS_MOVEP, "movep"}, 2, Width);
    }
    if (Dynamic || X == 4) {
      constexpr Opcode BitOps[] = {{M68K_INS_BTST, "btst"},
                                   {M68K_INS_BCHG, "bchg"},
                                   {M68K_INS_BCLR, "bclr"},
                                   {M68K_INS_BSET, "bset"}};
      const unsigned Kind = OpMode & 3;
      if (Dynamic)
        reg(A, dataReg(X));
      else if (!literal(A, Byte))
        return false;
      unsigned Allowed = DataAlterable;
      if (!Kind)
        Allowed |= PCRelative | (Dynamic ? Immediate : 0u);
      const auto Width = Mode ? Byte : Long;
      return ea(B, Bits, Allowed, Width) && finish(BitOps[Kind], 2, Width);
    }

    Opcode Operation;
    switch (X) {
    case 0:
      Operation = {M68K_INS_ORI, "ori"};
      break;
    case 1:
      Operation = {M68K_INS_ANDI, "andi"};
      break;
    case 2:
      Operation = {M68K_INS_SUBI, "subi"};
      break;
    case 3:
      Operation = {M68K_INS_ADDI, "addi"};
      break;
    case 5:
      Operation = {M68K_INS_EORI, "eori"};
      break;
    case 6:
      Operation = {M68K_INS_CMPI, "cmpi"};
      break;
    default:
      return false;
    }
    if (!Size || !literal(A, Size))
      return false;
    if ((Bits & 0x3f) == 0x3c && (X == 0 || X == 1 || X == 5) && Size != Long)
      reg(B, Size == Byte ? M68K_REG_CCR : M68K_REG_SR);
    else {
      const bool PC = CPU == Core::M68020 && Operation.Id == M68K_INS_CMPI;
      if (!ea(B, Bits, DataAlterable | (PC ? PCRelative : 0u), Size))
        return false;
    }
    return finish(Operation, 2, Size);
  }

  bool controlMove() {
    uint16_t Ext;
    if (!word(Ext))
      return false;
    for (const auto &Control : ControlRegisters) {
      if (Control.Selector != (Ext & 0xfff) || CPU < Control.First)
        continue;
      const bool WriteControl = Bits & 1;
      reg(WriteControl ? B : A, Control.Reg);
      reg(WriteControl ? A : B, m68k_reg(M68K_REG_D0 + (Ext >> 12)));
      return finish({M68K_INS_MOVEC, "movec"}, 2, Long, false);
    }
    return false;
  }

  bool system() {
    if ((Bits & 0xfff0) == 0x4e40) {
      immediate(A, Bits & 15);
      return finish({M68K_INS_TRAP, "trap"}, 1);
    }
    if ((Bits & 0xfff8) == 0x4e50) {
      reg(A, addressReg(Y));
      return literal(B, Word) && finish({M68K_INS_LINK, "link"}, 2, Word);
    }
    if ((Bits & 0xfff8) == 0x4e58) {
      reg(A, addressReg(Y));
      return finish({M68K_INS_UNLK, "unlk"}, 1);
    }
    if ((Bits & 0xfff0) == 0x4e60) {
      const bool Read = Bits & 8;
      reg(Read ? B : A, addressReg(Y));
      reg(Read ? A : B, M68K_REG_USP);
      return finish({M68K_INS_MOVE, "move"}, 2, Long);
    }
    switch (Bits) {
    case 0x4e70:
      return finish({M68K_INS_RESET, "reset"}, 0);
    case 0x4e71:
      return finish({M68K_INS_NOP, "nop"}, 0);
    case 0x4e72:
      return literal(A, Word) && finish({M68K_INS_STOP, "stop"}, 1);
    case 0x4e73:
      return finish({M68K_INS_RTE, "rte"}, 0);
    case 0x4e74:
      return CPU != Core::M68000 && literal(A, Word) &&
             finish({M68K_INS_RTD, "rtd"}, 1, Word, false);
    case 0x4e7a:
    case 0x4e7b:
      return controlMove();
    case 0x4e75:
      return finish({M68K_INS_RTS, "rts"}, 0);
    case 0x4e76:
      return finish({M68K_INS_TRAPV, "trapv"}, 0);
    case 0x4e77:
      return finish({M68K_INS_RTR, "rtr"}, 0);
    }
    if (OpMode < 2 || !ea(A, Bits, Control, Long))
      return false;
    return finish(OpMode == 2 ? Opcode{M68K_INS_JSR, "jsr"}
                              : Opcode{M68K_INS_JMP, "jmp"},
                  1);
  }

  bool multiple() {
    const bool Load = Bits & 0x0400;
    const auto Width = Bits & 0x0040 ? Long : Word;
    unsigned Allowed = Load ? Control | PostInc : ControlAlterable | PreDec;
    uint16_t Mask;
    if (!word(Mask) || !ea(Load ? A : B, Bits, Allowed, Width))
      return false;
    auto &List = Load ? B : A;
    List.type = M68K_OP_REG_BITS;
    List.register_bits = Mode == 4 ? llvm::reverseBits(Mask) : Mask;
    return finish({M68K_INS_MOVEM, "movem"}, 2, Width);
  }

  bool longMultiplyDivide() {
    uint16_t Ext;
    if (!word(Ext) || (Ext & 0x83f8) || !ea(A, Bits, Data, Long))
      return false;

    const bool Divide = Bits & 0x0040;
    const bool Wide = Ext & 0x0400;
    const auto Low = dataReg(Ext >> 12), High = dataReg(Ext & 7);
    // DIVSL/DIVUL return a remainder and a quotient for a 32-bit dividend.
    // A 64-bit dividend always needs both input halves, even if Dr == Dq.
    const bool NarrowPair = Divide && !Wide && High != Low;
    if (Wide || NarrowPair)
      regPair(B, High, Low);
    else
      reg(B, Low);
    return finish(mulDivOpcode(!Divide, Ext & 0x0800, NarrowPair), 2, Long);
  }

  bool miscellaneous() {
    if (CPU == Core::M68020 && (Bits & 0xff80) == 0x4c00)
      return longMultiplyDivide();
    if (CPU != Core::M68000 && (Bits & 0xfff8) == 0x4848) {
      immediate(A, Y);
      return finish({M68K_INS_BKPT, "bkpt"}, 1);
    }
    if (CPU == Core::M68020 && (Bits & 0xfff8) == 0x4808) {
      reg(A, addressReg(Y));
      return literal(B, Long) && finish({M68K_INS_LINK, "link"}, 2, Long);
    }
    if (CPU == Core::M68020 && (Bits & 0xfff8) == 0x49c0) {
      reg(A, dataReg(Y));
      return finish({M68K_INS_EXTB, "extb"}, 1, Long);
    }
    if (Bits & 0x0100) {
      if (OpMode == 7) {
        reg(B, addressReg(X));
        return ea(A, Bits, Control, Long) &&
               finish({M68K_INS_LEA, "lea"}, 2, Long, false);
      }
      if (OpMode != 6 && !(CPU == Core::M68020 && OpMode == 4))
        return false;
      reg(B, dataReg(X));
      const auto Width = OpMode == 4 ? Long : Word;
      return ea(A, Bits, Data, Width) &&
             finish({M68K_INS_CHK, "chk"}, 2, Width);
    }
    if (X == 7)
      return system();
    if (Bits == 0x4afc)
      return finish({M68K_INS_ILLEGAL, "illegal"}, 0);
    if (X == 4 && !OpMode)
      return ea(A, Bits, DataAlterable, Byte) &&
             finish({M68K_INS_NBCD, "nbcd"}, 1, Byte, false);
    if (X == 4 && OpMode == 1) {
      if (!Mode) {
        reg(A, dataReg(Y));
        return finish({M68K_INS_SWAP, "swap"}, 1, Long, false);
      }
      return ea(A, Bits, Control, Long) &&
             finish({M68K_INS_PEA, "pea"}, 1, Long, false);
    }
    if (X == 4 && !Mode) {
      reg(A, dataReg(Y));
      return finish({M68K_INS_EXT, "ext"}, 1, OpMode == 2 ? Word : Long);
    }
    if ((X == 4 || X == 6) && OpMode >= 2)
      return multiple();
    if (!Size) {
      switch (X) {
      case 0:
      case 1:
        if (X == 1 && CPU == Core::M68000)
          return false;
        reg(A, X == 1 ? M68K_REG_CCR : M68K_REG_SR);
        return ea(B, Bits, DataAlterable, Word) &&
               finish({M68K_INS_MOVE, "move"}, 2, Word);
      case 2:
      case 3:
        reg(B, X == 2 ? M68K_REG_CCR : M68K_REG_SR);
        return ea(A, Bits, Data, Word) &&
               finish({M68K_INS_MOVE, "move"}, 2, Word);
      case 5:
        return ea(A, Bits, DataAlterable, Byte) &&
               finish({M68K_INS_TAS, "tas"}, 1, Byte, false);
      default:
        return false;
      }
    }
    const auto Allowed = CPU == Core::M68020 && X == 5 ? All : DataAlterable;
    if (!ea(A, Bits, Allowed, Size))
      return false;
    switch (X) {
    case 0:
      return finish({M68K_INS_NEGX, "negx"}, 1, Size);
    case 1:
      return finish({M68K_INS_CLR, "clr"}, 1, Size);
    case 2:
      return finish({M68K_INS_NEG, "neg"}, 1, Size);
    case 3:
      return finish({M68K_INS_NOT, "not"}, 1, Size);
    case 5:
      return finish({M68K_INS_TST, "tst"}, 1, Size);
    default:
      return false;
    }
  }

  bool quickOrConditional() {
    if (Size) {
      immediate(A, X ? X : 8);
      return ea(B, Bits, DataAlterable | AddrReg, Size) &&
             finish(Bits & 0x0100 ? Opcode{M68K_INS_SUBQ, "subq"}
                                  : Opcode{M68K_INS_ADDQ, "addq"},
                    2, Size);
    }
    const unsigned CC = (Bits >> 8) & 15;
    if (CPU == Core::M68020 && Mode == 7) {
      if (Y == 4)
        return finish(TrapConditions[CC], 0);
      if (Y == 2 || Y == 3) {
        const auto Width = Y == 2 ? Word : Long;
        return literal(A, Width) && finish(TrapConditions[CC], 1, Width);
      }
    }
    if (Mode != 1)
      return ea(A, Bits, DataAlterable, Byte) &&
             finish(SetConditions[CC], 1, Byte, false);
    uint16_t Disp;
    if (!word(Disp))
      return false;
    reg(A, dataReg(Y));
    branch(B, int16_t(Disp), M68K_OP_BR_DISP_SIZE_WORD);
    return finish(Counters[CC], 2, Word, false);
  }

  bool relative() {
    const Opcode Operation = Branches[(Bits >> 8) & 15];
    // The low byte $ff is -1 on the 68000 and 68010. On the 68020
    // it requires a complete long displacement, even at the end of a file.
    if ((Bits & 255) == 255 && CPU == Core::M68020) {
      uint16_t Hi, Lo;
      if (!word(Hi) || !word(Lo))
        return false;
      branch(A, int32_t((uint32_t(Hi) << 16) | Lo), M68K_OP_BR_DISP_SIZE_LONG);
      return finish(Operation, 1, Long);
    }
    if (Bits & 255) {
      branch(A, int8_t(Bits), M68K_OP_BR_DISP_SIZE_BYTE);
      return finish(Operation, 1, Byte);
    }
    uint16_t Disp;
    if (!word(Disp))
      return false;
    branch(A, int16_t(Disp), M68K_OP_BR_DISP_SIZE_WORD);
    return finish(Operation, 1, Word);
  }

  bool paired(Opcode Operation, m68k_cpu_size Width, bool Compare = false) {
    if (Mode == 0) {
      reg(A, dataReg(Y));
      reg(B, dataReg(X));
    } else {
      const unsigned M = (Compare ? 3 : 4) << 3;
      if (!ea(A, M | Y, PostInc | PreDec, Width) ||
          !ea(B, M | X, PostInc | PreDec, Width))
        return false;
    }
    if (Operation.Id == M68K_INS_PACK || Operation.Id == M68K_INS_UNPK)
      return literal(D.operands[2], Word) && finish(Operation, 3);
    return finish(Operation, 2, Width);
  }

  bool binary(Opcode Operation, unsigned Sources, unsigned Destinations) {
    const bool ToEA = Bits & 0x0100;
    reg(ToEA ? A : B, dataReg(X));
    return ea(ToEA ? B : A, Bits, ToEA ? Destinations : Sources, Size) &&
           finish(Operation, 2, Size);
  }

  bool addSubtractCompare(unsigned Major) {
    const bool Compare = Major == 11;
    if (!Size) {
      const auto Width = OpMode == 3 ? Word : Long;
      reg(B, addressReg(X));
      if (!ea(A, Bits, All, Width))
        return false;
      if (Compare)
        return finish({M68K_INS_CMPA, "cmpa"}, 2, Width);
      return finish(Major == 9 ? Opcode{M68K_INS_SUBA, "suba"}
                               : Opcode{M68K_INS_ADDA, "adda"},
                    2, Width);
    }
    if (Compare) {
      if (OpMode >= 4 && Mode == 1)
        return paired({M68K_INS_CMPM, "cmpm"}, Size, true);
      return binary(OpMode >= 4 ? Opcode{M68K_INS_EOR, "eor"}
                                : Opcode{M68K_INS_CMP, "cmp"},
                    All, DataAlterable);
    }
    if (OpMode >= 4 && Mode < 2)
      return paired(Major == 9 ? Opcode{M68K_INS_SUBX, "subx"}
                               : Opcode{M68K_INS_ADDX, "addx"},
                    Size);
    return binary(Major == 9 ? Opcode{M68K_INS_SUB, "sub"}
                             : Opcode{M68K_INS_ADD, "add"},
                  All, MemoryAlterable);
  }

  bool logical(bool GroupC) {
    if (!Size) {
      reg(B, dataReg(X));
      return ea(A, Bits, Data, Word) &&
             finish(mulDivOpcode(GroupC, OpMode & 4), 2, Word);
    }
    if (OpMode == 4 && Mode < 2)
      return paired(GroupC ? Opcode{M68K_INS_ABCD, "abcd"}
                           : Opcode{M68K_INS_SBCD, "sbcd"},
                    Byte);
    if (!GroupC && CPU == Core::M68020 && Mode < 2 &&
        (OpMode == 5 || OpMode == 6))
      return paired(OpMode == 5 ? Opcode{M68K_INS_PACK, "pack"}
                                : Opcode{M68K_INS_UNPK, "unpk"},
                    Unsized);
    if (GroupC && ((OpMode == 5 && Mode < 2) || (OpMode == 6 && Mode == 1))) {
      reg(A, OpMode == 5 && Mode == 1 ? addressReg(X) : dataReg(X));
      reg(B, Mode == 1 ? addressReg(Y) : dataReg(Y));
      return finish({M68K_INS_EXG, "exg"}, 2, Long, false);
    }
    return binary(GroupC ? Opcode{M68K_INS_AND, "and"}
                         : Opcode{M68K_INS_OR, "or"},
                  Data, MemoryAlterable);
  }

  bool bitField() {
    constexpr Opcode Fields[] = {
        {M68K_INS_BFTST, "bftst"}, {M68K_INS_BFEXTU, "bfextu"},
        {M68K_INS_BFCHG, "bfchg"}, {M68K_INS_BFEXTS, "bfexts"},
        {M68K_INS_BFCLR, "bfclr"}, {M68K_INS_BFFFO, "bfffo"},
        {M68K_INS_BFSET, "bfset"}, {M68K_INS_BFINS, "bfins"}};
    const auto Op = Fields[(Bits >> 8) & 7];
    const bool Insert = Op.Id == M68K_INS_BFINS;
    const bool HasReg = Bits & 0x0100;
    const bool ReadOnly = !Insert && (HasReg || Op.Id == M68K_INS_BFTST);
    uint16_t Ext;
    if (!word(Ext) || (Ext & (HasReg ? 0x8000 : 0xf000)))
      return false;
    const bool RegOffset = Ext & 0x0800, RegWidth = Ext & 0x0020;
    const unsigned Offset = (Ext >> 6) & 31, Width = Ext & 31;
    if ((RegOffset && Offset > 7) || (RegWidth && Width > 7))
      return false;
    auto &Field = Insert ? B : A;
    if (!ea(Field, Bits, DataReg | (ReadOnly ? Control : ControlAlterable),
            Long))
      return false;
    Field.mem.bitfield = 1;
    Field.mem.offset = RegOffset ? M68K_BF_REG_FLAG | Offset : Offset;
    // A zero immediate encodes all 32 bits. A zero register field selects D0.
    Field.mem.width =
        RegWidth ? M68K_BF_REG_FLAG | Width : (Width ? Width : 32);
    if (HasReg)
      reg(Insert ? A : B, dataReg(Ext >> 12));
    return finish(Op, HasReg ? 2 : 1);
  }

  bool shift() {
    constexpr Opcode Shifts[] = {
        {M68K_INS_ASR, "asr"}, {M68K_INS_ASL, "asl"},   {M68K_INS_LSR, "lsr"},
        {M68K_INS_LSL, "lsl"}, {M68K_INS_ROXR, "roxr"}, {M68K_INS_ROXL, "roxl"},
        {M68K_INS_ROR, "ror"}, {M68K_INS_ROL, "rol"}};
    if (!Size) {
      if (Bits & 0x0800)
        return CPU == Core::M68020 && bitField();
      return ea(A, Bits, MemoryAlterable, Word) &&
             finish(Shifts[(Bits >> 8) & 7], 1, Word);
    }
    if (Bits & 0x0020)
      reg(A, dataReg(X));
    else
      immediate(A, X ? X : 8);
    reg(B, dataReg(Y));
    return finish(Shifts[((Mode & 3) << 1) | ((Bits >> 8) & 1)], 2, Size);
  }

  bool parse() {
    const unsigned Major = Bits >> 12;
    switch (Major) {
    case 0:
      return bitsOrImmediate();
    case 1:
    case 2:
    case 3:
      return move();
    case 4:
      return miscellaneous();
    case 5:
      return quickOrConditional();
    case 6:
      return relative();
    case 7:
      if (Bits & 0x0100)
        return false;
      immediate(A, uint8_t(Bits));
      reg(B, dataReg(X));
      return finish({M68K_INS_MOVEQ, "moveq"}, 2, Long, false);
    case 8:
    case 12:
      return logical(Major == 12);
    case 9:
    case 11:
    case 13:
      return addSubtractCompare(Major);
    case 10:
    case 15:
      if (Major == 15 && CPU == Core::M68020)
        return false; // A coprocessor transaction needs its own decoder.
      // The 68000 takes an emulator exception on the opcode word alone.
      // The low twelve bits belong to the handler, which sees the whole word.
      immediate(A, Bits);
      return finish(
          Major == 10 ? Opcode{LineAId, "linea"} : Opcode{LineFId, "linef"}, 1);
    case 14:
      return shift();
    default:
      return false;
    }
  }
};

const char *regName(m68k_reg R) {
  constexpr const char *Registers[] = {"d0", "d1", "d2", "d3", "d4", "d5",
                                       "d6", "d7", "a0", "a1", "a2", "a3",
                                       "a4", "a5", "a6", "a7"};
  if (R >= M68K_REG_D0 && R <= M68K_REG_A7)
    return Registers[R - M68K_REG_D0];
  switch (R) {
  case M68K_REG_PC:
    return "pc";
  case M68K_REG_SR:
    return "sr";
  case M68K_REG_CCR:
    return "ccr";
  default:
    for (const auto &Control : ControlRegisters)
      if (R == Control.Reg)
        return Control.Name;
    return "";
  }
}

void printIndex(llvm::raw_ostream &OS, const m68k_op_mem &M) {
  OS << regName(M.index_reg) << (M.index_size ? ".l" : ".w");
  if (M.scale > 1)
    OS << '*' << unsigned(M.scale);
}

void printFullAddress(llvm::raw_ostream &OS, const m68k_op_mem &M,
                      bool Indirect, bool Post) {
  OS << (Indirect ? "([" : "(");
  bool First = true;
  const auto Separate = [&] {
    if (!First)
      OS << ',';
    First = false;
  };
  const auto Displacement = [&](int32_t Value, uint8_t Size) {
    if (Size == NullDisplacement)
      return;
    Separate();
    OS << Value << (Size ? ".l" : ".w");
  };
  Displacement(M.in_disp, M.in_disp_size);
  if (M.base_reg != M68K_REG_INVALID) {
    Separate();
    OS << regName(M.base_reg);
  }
  if (!Post && M.index_reg != M68K_REG_INVALID) {
    Separate();
    printIndex(OS, M);
  }
  if (First)
    OS << '0';
  if (Indirect) {
    OS << ']';
    First = false;
    if (Post) {
      Separate();
      printIndex(OS, M);
    }
    Displacement(M.out_disp, M.out_disp_size);
  }
  OS << ')';
}

void printOperand(llvm::raw_ostream &OS, const Reader &R, unsigned Index,
                  uint32_t Address) {
  const auto &O = R.D.operands[Index];
  const auto Id = R.Op.Id;
  const auto Width = R.D.op_size.cpu_size;
  switch (O.type) {
  case M68K_OP_REG_PAIR:
    if (Id == M68K_INS_CAS2 && Index == 2)
      OS << '(' << regName(O.reg_pair.reg_0) << "):("
         << regName(O.reg_pair.reg_1) << ')';
    else
      OS << regName(O.reg_pair.reg_0) << ':' << regName(O.reg_pair.reg_1);
    return;
  case M68K_OP_REG:
    OS << regName(O.reg);
    return;
  case M68K_OP_IMM:
    // Print the signed adjustment while keeping the encoded field intact.
    if (Id == LineAId || Id == LineFId)
      OS << '$' << llvm::format_hex_no_prefix(O.imm, 4);
    else if (Id == M68K_INS_CALLM)
      OS << '#' << O.imm;
    else if (Id == M68K_INS_MOVEQ)
      OS << '#' << llvm::SignExtend32<8>(O.imm);
    else if (Id == M68K_INS_LINK && Width == Long)
      OS << '#' << int32_t(O.imm);
    else if (Id == M68K_INS_LINK || Id == M68K_INS_RTD || Id == M68K_INS_PACK ||
             Id == M68K_INS_UNPK)
      OS << '#' << llvm::SignExtend32<16>(O.imm);
    else
      OS << "#$" << llvm::format_hex_no_prefix(O.imm, 1);
    return;
  case M68K_OP_BR_DISP:
    OS << '$'
       << llvm::format_hex_no_prefix(uint32_t(Address + 2 + O.br_disp.disp), 1);
    return;
  case M68K_OP_REG_BITS: {
    if (!O.register_bits) {
      OS << "#0";
      return;
    }
    bool First = true;
    for (unsigned K = 0; K < 16; ++K) {
      if (!(O.register_bits & (1u << K)))
        continue;
      if (!First)
        OS << '/';
      OS << regName(m68k_reg(M68K_REG_D0 + K));
      First = false;
    }
    return;
  }
  case M68K_OP_MEM:
    break;
  default:
    return;
  }
  const auto &M = O.mem;
  switch (O.address_mode) {
  case M68K_AM_AREGI_INDEX_BASE_DISP:
  case M68K_AM_PCI_INDEX_BASE_DISP:
    return printFullAddress(OS, M, false, false);
  case M68K_AM_MEMI_PRE_INDEX:
  case M68K_AM_PC_MEMI_PRE_INDEX:
    return printFullAddress(OS, M, true, false);
  case M68K_AM_MEMI_POST_INDEX:
  case M68K_AM_PC_MEMI_POST_INDEX:
    return printFullAddress(OS, M, true, true);
  case M68K_AM_ABSOLUTE_DATA_SHORT:
  case M68K_AM_ABSOLUTE_DATA_LONG:
    OS << '$' << llvm::format_hex_no_prefix(M.address, 1)
       << (O.address_mode == M68K_AM_ABSOLUTE_DATA_SHORT ? ".w" : ".l");
    return;
  case M68K_AM_REGI_ADDR_PRE_DEC:
    OS << '-';
    break;
  case M68K_AM_REGI_ADDR_DISP:
  case M68K_AM_PCI_DISP:
  case M68K_AM_AREGI_INDEX_8_BIT_DISP:
  case M68K_AM_PCI_INDEX_8_BIT_DISP:
    OS << M.disp;
    break;
  default:
    break;
  }
  OS << '(' << regName(M.base_reg);
  if (M.index_reg != M68K_REG_INVALID) {
    OS << ',';
    printIndex(OS, M);
  }
  OS << ')';
  if (O.address_mode == M68K_AM_REGI_ADDR_POST_INC)
    OS << '+';
}

void printBitSelector(llvm::raw_ostream &OS, unsigned Value) {
  if (M68K_BF_IS_REG(Value))
    OS << regName(dataReg(M68K_BF_REG_NUM(Value)));
  else
    OS << '#' << Value;
}

void print(const Reader &R, cs_insn &Insn) {
  const auto Width = R.D.op_size.cpu_size;
  const char *Suffix = !R.Suffix       ? ""
                       : Width == Byte ? ".b"
                       : Width == Word ? ".w"
                                       : ".l";
  std::snprintf(Insn.mnemonic, sizeof(Insn.mnemonic), "%s%s", R.Op.Name,
                Suffix);
  llvm::SmallString<sizeof(Insn.op_str)> Text;
  llvm::raw_svector_ostream OS(Text);
  for (unsigned I = 0; I < R.D.op_count; ++I) {
    if (I)
      OS << ", ";
    const auto &O = R.D.operands[I];
    printOperand(OS, R, I, Insn.address);
    if (O.mem.bitfield) {
      OS << '{';
      printBitSelector(OS, O.mem.offset);
      OS << ':';
      printBitSelector(OS, O.mem.width);
      OS << '}';
    }
  }
  const size_t Size = std::min(Text.size(), sizeof(Insn.op_str) - 1);
  std::memcpy(Insn.op_str, Text.data(), Size);
  Insn.op_str[Size] = 0;
}

} // namespace

bool decode(llvm::ArrayRef<uint8_t> Code, uint32_t Address, cs_insn &Insn,
            bool Text, Core CPU) {
  Insn.size = 0;
  Insn.id = M68K_INS_INVALID;
  if (CPU > Core::M68020 || !Insn.detail || (Address & 1) ||
      Code.size() < sizeof(uint16_t))
    return false;
  auto &D = Insn.detail->m68k;
  D = {};
  Reader R{Code, D, CPU};
  if (!R.parse() || R.Cursor - 1 > UINT32_MAX - Address)
    return false;
  Insn.alias_id = 0;
  Insn.is_alias = Insn.usesAliasDetails = false;
  Insn.detail->regs_read_count = Insn.detail->regs_write_count = 0;
  Insn.detail->groups_count = 0;
  Insn.detail->writeback = false;
  Insn.address = Address;
  static_assert(sizeof(Insn.bytes) >= 22,
                "a MOVE may have two full extensions");
  Insn.size = R.Cursor;
  Insn.id = R.Op.Id;
  Insn.illegal = false;
  std::memcpy(Insn.bytes, Code.data(), R.Cursor);
  if (Text)
    print(R, Insn);
  else {
    Insn.mnemonic[0] = 0;
    Insn.op_str[0] = 0;
  }
  return true;
}

} // namespace neverd::m68k
