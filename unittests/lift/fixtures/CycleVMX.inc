//===- CycleVMX.inc - Assembled counter and VMX instructions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

namespace cycle_fixture {
struct CounterWords {
  riscv::Counter Kind;
  uint32_t Low, High, Discard, Last; // rd=a0, a1, zero, a2 respectively.
};
constexpr CounterWords Counters[] = {
    {riscv::Counter::Cycle, 0xc0002573, 0xc80025f3, 0xc0002073, 0xc8002673},
    {riscv::Counter::Time, 0xc0102573, 0xc81025f3, 0xc0102073, 0xc8102673},
    {riscv::Counter::Instret, 0xc0202573, 0xc82025f3, 0xc0202073, 0xc8202673},
};
// Differences from CSRRS in assembled CSRRS, CSRRC, CSRRSI, CSRRCI.
constexpr uint32_t ReadFormBits[] = {0, 0x1000, 0x4000, 0x5000};
constexpr uint32_t FirstHPM = 0xc0302573;      // csrr a0,hpmcounter3
constexpr uint32_t FirstHPMHigh = 0xc83025f3;  // csrr a1,hpmcounter3h
constexpr uint32_t LastHPM = 0xc1f02573;       // csrr a0,hpmcounter31
constexpr uint32_t LastHPMHigh = 0xc9f02673;   // csrr a2,hpmcounter31h
constexpr uint32_t FirstHPMAgain = 0xc8302673; // csrr a2,hpmcounter3h
// csrr a0,CSR and csrr zero,CSR from the assembler.
struct MachineCSR {
  uint32_t Word, Discard;
  unsigned CSR;
  bool IsWord = false;
  Intrinsic Read = Intrinsic::RISCVMachineIDRead;
  bool RV32Only = false;
};
constexpr auto MachineRead = Intrinsic::RISCVMachineCSRRead;
constexpr MachineCSR MISA{0x30102573, 0x30102073, 0x301, false, MachineRead};
constexpr MachineCSR MachineCSRs[] = {
    MISA,
    {0xf1102573, 0xf1102073, 0xf11, true},                    // mvendorid
    {0xf1202573, 0xf1202073, 0xf12},                          // marchid
    {0xf1302573, 0xf1302073, 0xf13},                          // mimpid
    {0xf1402573, 0xf1402073, 0xf14},                          // mhartid
    {0xf1502573, 0xf1502073, 0xf15},                          // mconfigptr
    {0xb0002573, 0xb0002073, 0xb00, false, MachineRead},      // mcycle
    {0xb0202573, 0xb0202073, 0xb02, false, MachineRead},      // minstret
    {0xb8002573, 0xb8002073, 0xb80, true, MachineRead, true}, // mcycleh
    {0xb8202573, 0xb8202073, 0xb82, true, MachineRead, true}, // minstreth
};
constexpr unsigned CSRBit = 20;
struct MachineCounterSelector {
  unsigned CSR;
  riscv::Counter Kind;
  bool High;
};
constexpr MachineCounterSelector MachineCounters[] = {
    {0xb00, riscv::Counter::Cycle, false},
    {0xb02, riscv::Counter::Instret, false},
    {0xb80, riscv::Counter::Cycle, true},
    {0xb82, riscv::Counter::Instret, true},
};
// Assembled CSR forms with bits 31:20 cleared for the selected counter.
// A negative operand denotes the incoming a0, including a register holding 0.
struct CounterUpdateCase {
  uint32_t Word;
  Intrinsic Id;
  int Operand;
  bool ReturnsA0;
};
constexpr CounterUpdateCase CounterUpdates[] = {
    {0x01073, Intrinsic::RISCVWriteMachineCounter, 0, false},  // csrw csr,zero
    {0x51073, Intrinsic::RISCVWriteMachineCounter, -1, false}, // csrw csr,a0
    {0x05073, Intrinsic::RISCVWriteMachineCounter, 0, false},  // csrwi csr,0
    {0x01573, Intrinsic::RISCVSwapMachineCounter, 0, true}, // csrrw a0,csr,zero
    {0x51573, Intrinsic::RISCVSwapMachineCounter, -1, true}, // csrrw a0,csr,a0
    {0xfd573, Intrinsic::RISCVSwapMachineCounter, 31, true}, // csrrwi a0,csr,31
    {0x52573, Intrinsic::RISCVSetMachineCounter, -1, true},  // csrrs a0,csr,a0
    {0x0e573, Intrinsic::RISCVSetMachineCounter, 1, true},   // csrrsi a0,csr,1
    {0x52073, Intrinsic::RISCVSetMachineCounter, -1, false}, // csrs csr,a0
    {0x53573, Intrinsic::RISCVClearMachineCounter, -1, true}, // csrrc a0,csr,a0
    {0x0f573, Intrinsic::RISCVClearMachineCounter, 1, true},  // csrrci a0,csr,1
    {0x53073, Intrinsic::RISCVClearMachineCounter, -1, false}, // csrc csr,a0
};
constexpr uint32_t HPMDiscard = 0xc0302073; // csrr zero,hpmcounter3
// With a0=0x12 and misa low bits=0x25, compare the proposed WARL value.
struct MISAUpdateCase {
  uint32_t Word;
  Intrinsic Id;
  unsigned RequestedLow;
};
constexpr MISAUpdateCase MISAUpdates[] = {
    {0x30101073, Intrinsic::RISCVWriteMISA, 0},    // csrw misa,zero
    {0x30105073, Intrinsic::RISCVWriteMISA, 0},    // csrwi misa,0
    {0x30151573, Intrinsic::RISCVSwapMISA, 0x12},  // csrrw a0,misa,a0
    {0x301fd573, Intrinsic::RISCVSwapMISA, 31},    // csrrwi a0,misa,31
    {0x30152573, Intrinsic::RISCVSetMISA, 0x37},   // csrrs a0,misa,a0
    {0x30153073, Intrinsic::RISCVClearMISA, 0x25}, // csrrc zero,misa,a0
    {0x3010e573, Intrinsic::RISCVSetMISA, 0x25},   // csrrsi a0,misa,1
    {0x3010f073, Intrinsic::RISCVClearMISA, 0x24}, // csrrci zero,misa,1
};
constexpr uint32_t ClearMISAMask = 0x30153573; // csrrc a0,misa,a0
constexpr uint32_t Other[] = {
    0xc0052573, // csrrs a0,cycle,a0 (attempted write)
    0xc0001573, // csrrw a0,cycle,zero (attempted write)
    0xc0005073, // csrrwi zero,cycle,0 (attempted write)
    0xc0053073, // csrrc zero,cycle,a0 (attempted write)
    0xc000e573, // csrrsi a0,cycle,1 (attempted write)
    0xc00ff073, // csrrci zero,cycle,31 (attempted write)
    0xf1101573, // csrrw a0,mvendorid,zero (attempted write)
    0xf1205073, // csrrwi zero,marchid,0
    0xf1312073, // csrrs zero,mimpid,sp
    0xf140f573, // csrrci a0,mhartid,1
    0xb0102573, // reserved machine counter selector
    0xb8102573, // reserved machine high-half selector
    0x30002573, // csrr a0,mstatus
    0x30202573, // csrr a0,medeleg
    0xf1602573, // next CSR is outside the machine information group
    0xc2002573, // adjacent unassigned CSR
    0xca002573, // adjacent unassigned upper-half CSR
    0xc0301573, // csrrw a0,hpmcounter3,zero
    0xc1f05073, // csrrwi zero,hpmcounter31,0
    0xc83f3573, // csrrc a0,hpmcounter3h,t5
    0xc1f0e073, // csrrsi zero,hpmcounter31,1
};
constexpr uint32_t ReadFCSR = 0x00302673;    // frcsr a2
constexpr uint32_t Retry = 0xfec59ae3;       // bne a1,a2,.-12
constexpr uint32_t Equal = 0xfec58ae3;       // beq a1,a2,.-12
constexpr uint32_t Return = 0x00008067;      // ret
constexpr uint32_t ReplaceHigh = 0x00100593; // li a1,1
} // namespace cycle_fixture

namespace vmx_fixture {
enum class Operation {
  Add,
  Sub,
  AddCarry,
  SubCarry,
  UMin,
  UMax,
  SMin,
  SMax,
  UAvg,
  SAvg,
  UAddSat,
  USubSat
};
struct VectorBinary {
  uint32_t Word;
  unsigned Dst, A, B, LaneBytes;
  Operation Op = Operation::Add;
};
constexpr VectorBinary Operations[] = {
    {0x10431000, 2, 3, 2, 1},                       // vaddubm v2,v3,v2 (clang)
    {0x1000f800, 0, 0, 31, 1},                      // vaddubm v0,v0,v31
    {0x13fff800, 31, 31, 31, 1},                    // vaddubm v31,v31,v31
    {0x1040f800, 2, 0, 31, 1},                      // vaddubm v2,v0,v31
    {0x10431040, 2, 3, 2, 2},                       // vadduhm v2,v3,v2
    {0x1000f840, 0, 0, 31, 2},                      // vadduhm v0,v0,v31
    {0x13fff840, 31, 31, 31, 2},                    // vadduhm v31,v31,v31
    {0x10431080, 2, 3, 2, 4},                       // vadduwm v2,v3,v2
    {0x1000f880, 0, 0, 31, 4},                      // vadduwm v0,v0,v31
    {0x13fff880, 31, 31, 31, 4},                    // vadduwm v31,v31,v31
    {0x10431400, 2, 3, 2, 1, Operation::Sub},       // vsububm v2,v3,v2
    {0x1000fc00, 0, 0, 31, 1, Operation::Sub},      // vsububm v0,v0,v31
    {0x13fffc00, 31, 31, 31, 1, Operation::Sub},    // vsububm v31,v31,v31
    {0x10431440, 2, 3, 2, 2, Operation::Sub},       // vsubuhm v2,v3,v2
    {0x1000fc40, 0, 0, 31, 2, Operation::Sub},      // vsubuhm v0,v0,v31
    {0x13fffc40, 31, 31, 31, 2, Operation::Sub},    // vsubuhm v31,v31,v31
    {0x10431480, 2, 3, 2, 4, Operation::Sub},       // vsubuwm v2,v3,v2
    {0x1000fc80, 0, 0, 31, 4, Operation::Sub},      // vsubuwm v0,v0,v31
    {0x13fffc80, 31, 31, 31, 4, Operation::Sub},    // vsubuwm v31,v31,v31
    {0x10431180, 2, 3, 2, 4, Operation::AddCarry},  // vaddcuw v2,v3,v2
    {0x1000f980, 0, 0, 31, 4, Operation::AddCarry}, // vaddcuw v0,v0,v31
    {0x13fff980, 31, 31, 31, 4, Operation::AddCarry}, // vaddcuw v31,v31,v31
    {0x10431580, 2, 3, 2, 4, Operation::SubCarry},    // vsubcuw v2,v3,v2
    {0x1000fd80, 0, 0, 31, 4, Operation::SubCarry},   // vsubcuw v0,v0,v31
    {0x13fffd80, 31, 31, 31, 4, Operation::SubCarry}, // vsubcuw v31,v31,v31
    {0x10431202, 2, 3, 2, 1, Operation::UMin},        // vminub v2,v3,v2
    {0x10431242, 2, 3, 2, 2, Operation::UMin},        // vminuh v2,v3,v2
    {0x10431282, 2, 3, 2, 4, Operation::UMin},        // vminuw v2,v3,v2
    {0x10431002, 2, 3, 2, 1, Operation::UMax},        // vmaxub v2,v3,v2
    {0x10431042, 2, 3, 2, 2, Operation::UMax},        // vmaxuh v2,v3,v2
    {0x10431082, 2, 3, 2, 4, Operation::UMax},        // vmaxuw v2,v3,v2
    {0x10431302, 2, 3, 2, 1, Operation::SMin},        // vminsb v2,v3,v2
    {0x10431342, 2, 3, 2, 2, Operation::SMin},        // vminsh v2,v3,v2
    {0x10431382, 2, 3, 2, 4, Operation::SMin},        // vminsw v2,v3,v2
    {0x10431102, 2, 3, 2, 1, Operation::SMax},        // vmaxsb v2,v3,v2
    {0x10431142, 2, 3, 2, 2, Operation::SMax},        // vmaxsh v2,v3,v2
    {0x10431182, 2, 3, 2, 4, Operation::SMax},        // vmaxsw v2,v3,v2
    {0x104310c0, 2, 3, 2, 8, Operation::Add},         // vaddudm v2,v3,v2
    {0x104314c0, 2, 3, 2, 8, Operation::Sub},         // vsubudm v2,v3,v2
    {0x104312c2, 2, 3, 2, 8, Operation::UMin},        // vminud v2,v3,v2
    {0x104310c2, 2, 3, 2, 8, Operation::UMax},        // vmaxud v2,v3,v2
    {0x104313c2, 2, 3, 2, 8, Operation::SMin},        // vminsd v2,v3,v2
    {0x104311c2, 2, 3, 2, 8, Operation::SMax},        // vmaxsd v2,v3,v2
    {0x10431402, 2, 3, 2, 1, Operation::UAvg},        // vavgub v2,v3,v2
    {0x10431442, 2, 3, 2, 2, Operation::UAvg},        // vavguh v2,v3,v2
    {0x10431482, 2, 3, 2, 4, Operation::UAvg},        // vavguw v2,v3,v2
    {0x10431502, 2, 3, 2, 1, Operation::SAvg},        // vavgsb v2,v3,v2
    {0x10431542, 2, 3, 2, 2, Operation::SAvg},        // vavgsh v2,v3,v2
    {0x10431582, 2, 3, 2, 4, Operation::SAvg},        // vavgsw v2,v3,v2
    {0x10431240, 2, 3, 2, 2, Operation::UAddSat},     // vadduhs v2,v3,v2
    {0x13fffa40, 31, 31, 31, 2, Operation::UAddSat},  // vadduhs v31,v31,v31
    {0x10431280, 2, 3, 2, 4, Operation::UAddSat},     // vadduws v2,v3,v2
    {0x13fffa80, 31, 31, 31, 4, Operation::UAddSat},  // vadduws v31,v31,v31
    {0x10431200, 2, 3, 2, 1, Operation::UAddSat},     // vaddubs v2,v3,v2
    {0x1000fa00, 0, 0, 31, 1, Operation::UAddSat},    // vaddubs v0,v0,v31
    {0x13fffa00, 31, 31, 31, 1, Operation::UAddSat},  // vaddubs v31,v31,v31
    {0x10431600, 2, 3, 2, 1, Operation::USubSat},     // vsububs v2,v3,v2
    {0x13fffe00, 31, 31, 31, 1, Operation::USubSat},  // vsububs v31,v31,v31
    {0x10421e40, 2, 2, 3, 2, Operation::USubSat},     // vsubuhs v2,v2,v3
    {0x13fffe40, 31, 31, 31, 2, Operation::USubSat},  // vsubuhs v31,v31,v31
    {0x10431680, 2, 3, 2, 4, Operation::USubSat},     // vsubuws v2,v3,v2
    {0x13fffe80, 31, 31, 31, 4, Operation::USubSat},  // vsubuws v31,v31,v31
    {0x13fffa82, 31, 31, 31, 4, Operation::UMin},     // vminuw v31,v31,v31
};
// Expected byte for v3=0xcc and v2=0xaa. All forms write v2.
struct LogicalForm {
  uint32_t Word;
  uint8_t Expected;
};
constexpr LogicalForm Logical[] = {
    {0x10431404, 0x88}, // vand
    {0x10431444, 0x44}, // vandc
    {0x10431484, 0xee}, // vor
    {0x104314c4, 0x66}, // vxor
    {0x10431504, 0x11}, // vnor
    {0x10431c04, 0xcc}, // vand v2,v3,v3
    {0x10431c44, 0x00}, // vandc v2,v3,v3
    {0x10431c84, 0xcc}, // vmr v2,v3 (vor v2,v3,v3)
    {0x10431cc4, 0x00}, // vxor v2,v3,v3
    {0x10431d04, 0x33}, // vnot v2,v3 (vnor v2,v3,v3)
};
constexpr uint32_t Other[] = {
    0x10431001, // same register fields, different low bit
    0x10431700, // vsubsbs (signed saturation)
    0x10431584, // vnand
    0x10431544, // vorc
    0x10431684, // veqv
    0x10431140, // vaddcuq (quadword carry)
    0x10431540, // vsubcuq (quadword carry)
};
constexpr uint32_t AddGPR = 0x7c632214;       // add r3,r3,r4
constexpr uint32_t Return = 0x4e800020;       // blr
constexpr uint32_t UnusedFirst = 0x10432000;  // vaddubm v2,v3,v4
constexpr uint32_t UnusedMiddle = 0x10422000; // vaddubm v2,v2,v4
constexpr uint32_t ReturnsGPR[] = {Operations[0].Word, AddGPR, Return};
constexpr uint32_t EarlierGPR[] = {AddGPR, Operations[0].Word, Return};
} // namespace vmx_fixture
