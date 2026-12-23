//===- AVRTests.cpp - AVR decoding, loading and lifting tests -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The AVR's instruction words as the decoder names them and the cores it
/// reads them for, the ELF files the loader admits, and functions of linked
/// AVR executables through the lifter and the C route.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/lift/AVR/AVRInstruction.h"
#include "neverd/lift/AVR/AVRLifter.h"
#include "neverd/lift/AVR/AVRRegisters.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/ObjectYAML/yaml2obj.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace neverd;
namespace {

/// The text the decoder gives \p Words on \p Core: mnemonic and operands.
std::string text(std::vector<uint16_t> Words, uint8_t Core = 5) {
  std::vector<uint8_t> Bytes;
  for (uint16_t W : Words) {
    Bytes.push_back(uint8_t(W));
    Bytes.push_back(uint8_t(W >> 8));
  }
  const auto Profile = avr::profileOf(Core);
  if (!Profile)
    return "no core";
  const auto I = avr::decode(Bytes, *Profile);
  if (!I)
    return "<unknown>";
  char Ops[64];
  avr::operands(*I, Ops, sizeof(Ops));
  std::string Out = avr::mnemonic(*I);
  if (Ops[0])
    Out += std::string(" ") + Ops;
  return Out;
}

TEST(AVRDecode, NamesTheWordsAsLLVMDoes) {
  EXPECT_EQ(text({0x0f86}), "add r24, r22");
  EXPECT_EQ(text({0x1f97}), "adc r25, r23");
  // The same words as another instruction's take its name.
  EXPECT_EQ(text({0x2411}), "clr r1");
  EXPECT_EQ(text({0x0f88}), "lsl r24");
  EXPECT_EQ(text({0x1f99}), "rol r25");
  EXPECT_EQ(text({0x2388}), "tst r24");
  EXPECT_EQ(text({0xf7f1}), "brne .-4");
  EXPECT_EQ(text({0x9478}), "sei");
  EXPECT_EQ(text({0x94f8}), "cli");
  EXPECT_EQ(text({0x01fc}), "movw r30, r24");
  EXPECT_EQ(text({0x9603}), "adiw r24, 0x3");
  EXPECT_EQ(text({0xe085}), "ldi r24, 0x5");
  EXPECT_EQ(text({0x8185}), "ldd r24, Z+5");
  EXPECT_EQ(text({0x8188}), "ldd r24, Y+0");
  EXPECT_EQ(text({0x9381}), "st Z+, r24");
  EXPECT_EQ(text({0xb78f}), "in r24, 0x3f");
  EXPECT_EQ(text({0x9a28}), "sbi 0x5, 0x0");
  EXPECT_EQ(text({0x91e0, 0x0100}), "lds r30, 0x100");
  EXPECT_EQ(text({0x940e, 0x0044}), "call 0x88");
  EXPECT_EQ(text({0xcfff}), "rjmp .-2");
  EXPECT_EQ(text({0x9508}), "ret");
  // A word the manual leaves undefined, and a two-word one cut off.
  EXPECT_EQ(text({0x9008}), "<unknown>");
  EXPECT_EQ(text({0x940e}), "<unknown>");
}

TEST(AVRDecode, EachCoreHasItsOwnInstructions) {
  // avr2 has no MUL, JMP, CALL or MOVW; avr25 has MOVW; avr4 multiplies;
  // avr6 has EICALL.
  EXPECT_EQ(text({0x9f86}, 2), "<unknown>");
  EXPECT_EQ(text({0x9f86}, 4), "mul r24, r22");
  EXPECT_EQ(text({0x940e, 0x0044}, 2), "<unknown>");
  EXPECT_EQ(text({0x940e, 0x0044}, 3), "call 0x88");
  EXPECT_EQ(text({0x01fc}, 2), "<unknown>");
  EXPECT_EQ(text({0x01fc}, 25), "movw r30, r24");
  EXPECT_EQ(text({0x9519}, 5), "<unknown>");
  EXPECT_EQ(text({0x9519}, 6), "eicall");
  // The cores NeverD does not read have no profile.
  for (uint8_t Core : {1, 100, 101, 102, 107})
    EXPECT_FALSE(avr::profileOf(Core)) << int(Core);
  EXPECT_STREQ(avr::coreName(100), "avrtiny");
  EXPECT_EQ(avr::profileOf(5)->returnAddressBytes(), 2u);
  EXPECT_EQ(avr::profileOf(6)->returnAddressBytes(), 3u);
}

TEST(AVRDecode, ASkipPassesOverOneOrTwoWords) {
  // `cpse` before a one-word instruction and before LDS's two words.
  EXPECT_EQ(avr::skippedBytes(0x0f86), 2u);
  EXPECT_EQ(avr::skippedBytes(0x91e0), 4u);
  EXPECT_EQ(avr::skippedBytes(0x940e), 4u);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AVR));
  const uint8_t Code[] = {0x86, 0x13, 0xe0, 0x91, 0x00, 0x01, 0x08, 0x95};
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), 0x100, Insn), 2);
  const IntegerControl Flow = avr::control(*avr::profileOf(6), *Insn.Raw);
  EXPECT_EQ(Flow.Opcode, NdOp::COND_BR);
  EXPECT_EQ(Flow.Target, 0x106u);
  // A skip with nothing after it to pass over does not decode.
  EXPECT_EQ(Dec.decodeOne(Code, 2, 0x100, Insn), 0);
}

/// The bytes of \p Words.
std::vector<uint8_t> bytesOf(std::vector<uint16_t> Words) {
  std::vector<uint8_t> Code;
  for (uint16_t W : Words) {
    Code.push_back(uint8_t(W));
    Code.push_back(uint8_t(W >> 8));
  }
  return Code;
}

/// The instructions of \p Words on avr6, one after another.
std::vector<avr::Instruction> instructions(std::vector<uint16_t> Words) {
  std::vector<uint8_t> Bytes;
  for (uint16_t W : Words) {
    Bytes.push_back(uint8_t(W));
    Bytes.push_back(uint8_t(W >> 8));
  }
  std::vector<avr::Instruction> Out;
  llvm::ArrayRef<uint8_t> Rest(Bytes);
  while (!Rest.empty()) {
    const auto I = avr::decode(Rest, *avr::profileOf(6));
    if (!I)
      break;
    Out.push_back(*I);
    Rest = Rest.drop_front(I->Bytes);
  }
  return Out;
}

/// How many of \p Words' instructions lift as one operation, into \p Ops.
unsigned fused(std::vector<uint16_t> Words, std::vector<LowOp> &Ops) {
  return avr::liftRun(*avr::profileOf(6), 0x100, instructions(Words), Ops);
}

bool writes(const std::vector<LowOp> &Ops, uint64_t Register, uint16_t Size) {
  return std::any_of(Ops.begin(), Ops.end(), [&](const LowOp &Op) {
    return Op.Output.isReg() && Op.Output.Offset == Register &&
           Op.Output.Size == Size;
  });
}

TEST(AVRLift, APairsBytesInTurnAreOneSixteenBitOperation) {
  std::vector<LowOp> Ops;
  // add r24, r22; adc r25, r23: r25:r24 += r23:r22.
  EXPECT_EQ(fused({0x0f86, 0x1f97}, Ops), 2u);
  EXPECT_TRUE(writes(Ops, avr::reg::pair(12), 2));
  EXPECT_TRUE(std::any_of(Ops.begin(), Ops.end(), [](const LowOp &Op) {
    return Op.Opcode == NdOp::INT_ADD && Op.Output.Size == 2 &&
           Op.Inputs[0].isReg() && Op.Inputs[0].Offset == avr::reg::pair(12) &&
           Op.Inputs[1].isReg() && Op.Inputs[1].Offset == avr::reg::pair(11);
  }));
  // lsr r25; ror r24: a logical shift right of r25:r24.
  Ops.clear();
  EXPECT_EQ(fused({0x9596, 0x9587}, Ops), 2u);
  EXPECT_TRUE(std::any_of(Ops.begin(), Ops.end(), [](const LowOp &Op) {
    return Op.Opcode == NdOp::INT_RIGHT && Op.Output.Size == 2;
  }));
  // lds r24, 0x100; lds r25, 0x101: one 16-bit load.
  Ops.clear();
  EXPECT_EQ(fused({0x9180, 0x0100, 0x9190, 0x0101}, Ops), 2u);
  EXPECT_TRUE(std::any_of(Ops.begin(), Ops.end(), [](const LowOp &Op) {
    return Op.Opcode == NdOp::LOAD && Op.Output.Size == 2;
  }));
  // Bytes of different pairs, a store of the low byte first and a load into
  // the pointer that addresses the second byte stay two operations.
  Ops.clear();
  EXPECT_EQ(fused({0x0f86, 0x1f95}, Ops), 0u);
  EXPECT_EQ(fused({0x9380, 0x0100, 0x9390, 0x0101}, Ops), 0u);
  EXPECT_EQ(fused({0x81e0, 0x81f1}, Ops), 0u);
  EXPECT_TRUE(Ops.empty());
}

/// A concrete machine for the LowIR the AVR lifter writes: register,
/// temporary and memory bytes, those nothing wrote drawn from a seed, flags
/// as 0 or 1 and the stack pointer in the data space.
struct Machine {
  std::map<uint64_t, uint8_t> Reg, Temp, Mem;
  uint64_t Seed = 0;
  uint8_t initial(uint64_t Key, int Space) const {
    uint64_t X = (Key * 3 + uint64_t(Space) + Seed) * 0x9E3779B97F4A7C15ull;
    X ^= X >> 29;
    X *= 0xBF58476D1CE4E5B9ull;
    X ^= X >> 32;
    if (Space == 0 && Key >= avr::reg::Flags && Key < avr::reg::FlagsEnd)
      return X & 1;
    return uint8_t(X);
  }
  uint8_t byte(int Space, uint64_t Key) {
    auto &Store = Space == 0 ? Reg : Space == 1 ? Temp : Mem;
    auto It = Store.find(Key);
    if (It != Store.end())
      return It->second;
    // The stack pointer's image address keeps the data space's place.
    if (Space == 0 && Key >= avr::reg::SP && Key < avr::reg::SP + 4) {
      const uint32_t SP = 0x800000u + (initial(avr::reg::SP, 3) << 4) + 0x100u;
      return uint8_t(SP >> (8 * (Key - avr::reg::SP)));
    }
    return initial(Key, Space);
  }
  static uint64_t mask(unsigned Bytes) {
    return Bytes >= 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * Bytes)) - 1;
  }
  uint64_t get(int Space, uint64_t At, unsigned Bytes) {
    uint64_t V = 0;
    for (unsigned I = 0; I < Bytes; ++I)
      V |= uint64_t(byte(Space, At + I)) << (8 * I);
    return V;
  }
  void put(int Space, uint64_t At, unsigned Bytes, uint64_t V) {
    auto &Store = Space == 0 ? Reg : Space == 1 ? Temp : Mem;
    for (unsigned I = 0; I < Bytes; ++I)
      Store[At + I] = uint8_t(V >> (8 * I));
  }
  uint64_t value(const NdVar &V) {
    if (V.isConst())
      return V.Offset & mask(V.Size);
    return get(V.isReg() ? 0 : 1, V.Offset, V.Size);
  }
  void set(const NdVar &V, uint64_t X) {
    put(V.isReg() ? 0 : 1, V.Offset, V.Size, X & mask(V.Size));
  }
  static int64_t signedOf(uint64_t X, unsigned Bytes) {
    const unsigned Bits = 8 * Bytes;
    return Bits >= 64 ? int64_t(X) : int64_t(X << (64 - Bits)) >> (64 - Bits);
  }
  /// Run \p Ops; false at an operation this machine does not know.
  bool run(const std::vector<LowOp> &Ops) {
    for (const LowOp &Op : Ops) {
      const auto In = [&](unsigned I) { return value(Op.Inputs[I]); };
      const unsigned InBytes = Op.NumInputs ? Op.Inputs[0].Size : 0;
      const uint64_t M = mask(InBytes);
      uint64_t R = 0;
      switch (Op.Opcode) {
      case NdOp::COPY:
        R = In(0);
        break;
      case NdOp::INT_ADD:
        R = In(0) + In(1);
        break;
      case NdOp::INT_SUB:
        R = In(0) - In(1);
        break;
      case NdOp::INT_AND:
        R = In(0) & In(1);
        break;
      case NdOp::INT_OR:
        R = In(0) | In(1);
        break;
      case NdOp::INT_XOR:
        R = In(0) ^ In(1);
        break;
      case NdOp::INT_MULT:
        R = In(0) * In(1);
        break;
      case NdOp::INT_NOT:
        R = ~In(0);
        break;
      case NdOp::INT_NEGATE:
        R = 0 - In(0);
        break;
      case NdOp::INT_LEFT:
        R = In(1) >= 64 ? 0 : In(0) << In(1);
        break;
      case NdOp::INT_RIGHT:
        R = In(1) >= 64 ? 0 : In(0) >> In(1);
        break;
      case NdOp::INT_ASHR:
        R = uint64_t(signedOf(In(0), InBytes) >> std::min<uint64_t>(In(1), 63));
        break;
      case NdOp::INT_ZEXT:
        R = In(0);
        break;
      case NdOp::INT_SEXT:
        R = uint64_t(signedOf(In(0), InBytes));
        break;
      case NdOp::SUBBYTES:
        R = In(0) >> (8 * In(1));
        break;
      case NdOp::CONCAT:
        R = (In(0) << (8 * Op.Inputs[1].Size)) | In(1);
        break;
      case NdOp::INT_EQUAL:
        R = In(0) == In(1);
        break;
      case NdOp::INT_NOTEQUAL:
        R = In(0) != In(1);
        break;
      case NdOp::INT_LESS:
        R = In(0) < In(1);
        break;
      case NdOp::INT_LESSEQUAL:
        R = In(0) <= In(1);
        break;
      case NdOp::INT_SLESS:
        R = signedOf(In(0), InBytes) < signedOf(In(1), InBytes);
        break;
      case NdOp::INT_SLESSEQUAL:
        R = signedOf(In(0), InBytes) <= signedOf(In(1), InBytes);
        break;
      case NdOp::INT_CARRY:
        R = ((In(0) + In(1)) & M) < In(0);
        break;
      case NdOp::INT_SOVF: {
        const int64_t Sum = signedOf(In(0), InBytes) + signedOf(In(1), InBytes);
        R = Sum != signedOf(uint64_t(Sum), InBytes);
        break;
      }
      case NdOp::INT_SBOR: {
        const int64_t Diff =
            signedOf(In(0), InBytes) - signedOf(In(1), InBytes);
        R = Diff != signedOf(uint64_t(Diff), InBytes);
        break;
      }
      case NdOp::BOOL_AND:
        R = (In(0) & 1) & (In(1) & 1);
        break;
      case NdOp::BOOL_OR:
        R = (In(0) & 1) | (In(1) & 1);
        break;
      case NdOp::BOOL_XOR:
        R = (In(0) & 1) ^ (In(1) & 1);
        break;
      case NdOp::BOOL_NOT:
        R = !(In(0) & 1);
        break;
      case NdOp::LOAD:
        R = get(2, In(0), Op.Output.Size);
        break;
      case NdOp::STORE:
        put(2, In(0), Op.Inputs[1].Size, In(1));
        continue;
      default:
        return false;
      }
      set(Op.Output, R);
    }
    return true;
  }
};

/// One instruction's capstone record, as the decoder gives it.
cs_insn recordOf(llvm::ArrayRef<uint8_t> Bytes, va_t Address) {
  cs_insn Insn{};
  Insn.address = Address;
  Insn.size = static_cast<uint16_t>(Bytes.size());
  std::copy(Bytes.begin(), Bytes.end(), Insn.bytes);
  return Insn;
}

TEST(AVRLift, APairsOneOperationLeavesWhatItsInstructionsLeave) {
  // Every run liftRun takes, each instruction of it lifted alone and run in
  // turn on the same state, against the one operation.
  const std::vector<std::vector<uint16_t>> Runs = {
      {0x0f86, 0x1f97},
      {0x1f86, 0x1f97},
      {0x1b86, 0x0b97},
      {0x0b86, 0x0b97},
      {0x1786, 0x0797},
      {0x0786, 0x0797},
      {0x5085, 0x4090},
      {0x4085, 0x4090},
      {0x3083, 0x0591},
      {0x0f88, 0x1f99},
      {0x1f88, 0x1f99},
      {0x9596, 0x9587},
      {0x9595, 0x9587},
      {0x9597, 0x9587},
      {0x2f86, 0x2f97},
      {0xe085, 0xe090},
      {0x9180, 0x0100, 0x9190, 0x0101},
      {0x9390, 0x0101, 0x9380, 0x0100},
      {0x8180, 0x8191},
      {0x8391, 0x8380},
      {0x918d, 0x919d},
      {0x918d, 0x919c},
      {0xb7cd, 0xb7de},
      {0xbfde, 0xbe0f, 0xbfcd},
      {0xbfde, 0xbfcd}};
  const avr::Profile Core = *avr::profileOf(6);
  for (const auto &Words : Runs) {
    const std::vector<uint8_t> Bytes = bytesOf(Words);
    const std::vector<avr::Instruction> Run = instructions(Words);
    std::vector<LowOp> Fused;
    ASSERT_EQ(avr::liftRun(Core, 0x100, Run, Fused), Run.size())
        << std::hex << Words[0];
    for (uint64_t Seed = 1; Seed <= 2000; ++Seed) {
      Machine One, Each;
      One.Seed = Each.Seed = Seed;
      ASSERT_TRUE(One.run(Fused)) << std::hex << Words[0];
      size_t At = 0;
      for (const avr::Instruction &I : Run) {
        std::vector<LowOp> Ops;
        const cs_insn Insn = recordOf(
            llvm::ArrayRef<uint8_t>(Bytes).slice(At, I.Bytes), 0x100 + At);
        ASSERT_TRUE(avr::lift(Core, Insn, Ops)) << std::hex << Words[0];
        ASSERT_TRUE(Each.run(Ops)) << std::hex << Words[0];
        At += I.Bytes;
      }
      for (uint64_t R = avr::reg::pair(0); R < avr::reg::FlagsEnd; ++R)
        ASSERT_EQ(One.byte(0, R), Each.byte(0, R))
            << std::hex << Words[0] << " register byte 0x" << R << " seed "
            << std::dec << Seed;
      std::set<uint64_t> Written;
      for (const auto &[Address, Byte] : One.Mem)
        Written.insert(Address);
      for (const auto &[Address, Byte] : Each.Mem)
        Written.insert(Address);
      for (uint64_t Address : Written)
        ASSERT_EQ(One.byte(2, Address), Each.byte(2, Address))
            << std::hex << Words[0] << " memory 0x" << Address;
    }
  }
}

TEST(AVRLift, TheStackPointerWrittenWithInterruptsOffIsOneWrite) {
  std::vector<LowOp> Ops;
  // out SPH, r29; out SREG, r0; out SPL, r28.
  EXPECT_EQ(fused({0xbfde, 0xbe0f, 0xbfcd}, Ops), 3u);
  EXPECT_TRUE(writes(Ops, avr::reg::SP, 4));
  EXPECT_TRUE(writes(Ops, avr::reg::flag(avr::reg::I), 1));
  // in r28, SPL; in r29, SPH: the stack pointer's data address.
  Ops.clear();
  EXPECT_EQ(fused({0xb7cd, 0xb7de}, Ops), 2u);
  EXPECT_TRUE(writes(Ops, avr::reg::pair(14), 2));
}

/// A linked AVR executable of one PT_LOAD holding \p Code at address 0, for
/// the core \p Core, of type \p Type.
struct LinkedImage {
  std::vector<uint8_t> Bytes;
  void put(size_t Offset, uint64_t V, unsigned N) {
    for (unsigned I = 0; I < N; ++I)
      Bytes[Offset + I] = static_cast<uint8_t>(V >> (8 * I));
  }
  LinkedImage(llvm::ArrayRef<uint8_t> Code, uint32_t Flags = 0x85,
              uint16_t Type = llvm::ELF::ET_EXEC)
      : Bytes(0x100) {
    using namespace llvm::ELF;
    std::copy_n(ElfMagic, 4, Bytes.begin());
    Bytes[EI_CLASS] = ELFCLASS32;
    Bytes[EI_DATA] = ELFDATA2LSB;
    Bytes[EI_VERSION] = EV_CURRENT;
    put(16, Type, 2);
    put(18, EM_AVR, 2);
    put(20, EV_CURRENT, 4);
    put(24, 0, 4);
    put(28, 52, 4);
    put(36, Flags, 4);
    put(40, 52, 2);
    put(42, 32, 2);
    put(44, 1, 2);
    put(46, 40, 2);
    put(52, PT_LOAD, 4);
    put(52 + 4, 0x100, 4);
    put(52 + 8, 0, 4);
    put(52 + 12, 0, 4);
    put(52 + 16, Code.size(), 4);
    put(52 + 20, Code.size(), 4);
    put(52 + 24, PF_R | PF_X, 4);
    put(52 + 28, 2, 4);
    Bytes.insert(Bytes.end(), Code.begin(), Code.end());
  }
  llvm::MemoryBufferRef buffer() const {
    return {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                            Bytes.size()),
            "avr.elf"};
  }
};

TEST(AVRProfile, TheLoaderReadsTheClassicAndEnhancedCores) {
  const uint8_t Code[] = {0x08, 0x95};
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(LinkedImage(Code).buffer(), Rows);
  ASSERT_EQ(Rows.size(), 1u);
  EXPECT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  EXPECT_EQ(Rows[0].TheArch, Arch::AVR);
  auto Img = ELFLoader().loadBuffer(LinkedImage(Code, 0x86).buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  ASSERT_TRUE(Img->AVR.has_value());
  EXPECT_EQ(Img->AVR->Core, 6u);
  // The reduced and XMEGA cores, and object files, are refused by name.
  for (const auto &[Flags, Type, Says] :
       {std::tuple<uint32_t, uint16_t, const char *>{100, llvm::ELF::ET_EXEC,
                                                     "avrtiny"},
        {0x67, llvm::ELF::ET_EXEC, "xmega3"},
        {5, llvm::ELF::ET_REL, "object file"}}) {
    auto Refused =
        ELFLoader().loadBuffer(LinkedImage(Code, Flags, Type).buffer());
    ASSERT_FALSE(bool(Refused)) << Says;
    EXPECT_NE(llvm::toString(Refused.takeError()).find(Says), std::string::npos)
        << Says;
  }
}

TEST(AVRProfile, AFunctionAtTheStartOfFlashKeepsItsName) {
  // Flash starts at address zero, where a linker places the first function.
  const std::string YAML = R"(--- !ELF
FileHeader: { Class: ELFCLASS32, Data: ELFDATA2LSB, Type: ET_EXEC, Machine: EM_AVR, Flags: [ EF_AVR_ARCH_AVR5 ] }
ProgramHeaders:
  - { Type: PT_LOAD, Flags: [ PF_R, PF_X ], VAddr: 0, FirstSec: .text, LastSec: .text }
Sections:
  - { Name: .text, Type: SHT_PROGBITS, Flags: [ SHF_ALLOC, SHF_EXECINSTR ], Address: 0, Content: "860f971f08950895" }
Symbols:
  - { Name: first, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0, Size: 6 }
  - { Name: second, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 6, Size: 2 }
  - { Name: __zero_reg__, Binding: STB_LOCAL, Index: SHN_ABS, Value: 1 }
)";
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  auto Obj = llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); });
  ASSERT_TRUE(Obj) << Diagnostic;
  auto Img = ELFLoader().loadBuffer(Obj->getMemoryBufferRef());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  const auto Named = [&](llvm::StringRef Name) {
    return std::find_if(Img->Symbols.begin(), Img->Symbols.end(),
                        [&](const Symbol &S) { return S.Name == Name; });
  };
  ASSERT_NE(Named("first"), Img->Symbols.end());
  EXPECT_EQ(Named("first")->Addr, 0u);
  EXPECT_TRUE(Named("first")->IsFunc);
  EXPECT_NE(Named("second"), Img->Symbols.end());
}

/// The C the pipeline writes for the function at 0 of \p Code, for the
/// core \p Flags names.
std::string decompile(llvm::ArrayRef<uint8_t> Code, uint32_t Flags = 0x85) {
  LinkedImage File(Code, Flags);
  auto Img = ELFLoader().loadBuffer(File.buffer());
  EXPECT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  if (!Img)
    return {};
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {0};
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto Result = Pipeline().run(*Img, Ctx, Options);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (!Result.Success || Result.FunctionAudits.size() != 1)
    return {};
  EXPECT_TRUE(Result.FunctionAudits.front().UnsupportedInstructions.empty());
  CEmitterOptions Emit;
  Emit.TheArch = Arch::AVR;
  Emit.Format = BinaryFormat::ELF;
  Emit.Image = &*Img;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
  return Text;
}

// add r24, r22; adc r25, r23; ret: a 16-bit sum of the first two arguments,
// with no byte left of the pair's two additions.
TEST(AVRTarget, ASixteenBitAddToC) {
  const uint8_t Code[] = {0x86, 0x0f, 0x97, 0x1f, 0x08, 0x95};
  const std::string Text = decompile(Code);
  EXPECT_NE(Text.find("int16_t arg0, int16_t arg1"), std::string::npos) << Text;
  EXPECT_NE(Text.find("arg0 + "), std::string::npos) << Text;
  EXPECT_EQ(Text.find("int8_t"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__builtin_add_overflow"), std::string::npos) << Text;
}

// The same sum lifted to LLVM IR, which verifies.
TEST(AVRTarget, ASixteenBitAddToVerifiedLLVM) {
  const uint8_t Code[] = {0x86, 0x0f, 0x97, 0x1f, 0x08, 0x95};
  LinkedImage File(Code);
  auto Img = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {0};
  Options.LiftMode = true;
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto Result = Pipeline().run(*Img, Ctx, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_NE(Result.LlvmModule, nullptr);
  EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
  EXPECT_TRUE(Result.LlvmModule->getDataLayout().isLittleEndian());
}

// lsl r24; rol r25, three times: one shift of the pair by three.
TEST(AVRTarget, APairShiftedByteByByteIsOneShift) {
  const uint8_t Code[] = {0x88, 0x0f, 0x99, 0x1f, 0x88, 0x0f, 0x99,
                          0x1f, 0x88, 0x0f, 0x99, 0x1f, 0x08, 0x95};
  const std::string Text = decompile(Code);
  EXPECT_NE(Text.find("<< 3"), std::string::npos) << Text;
}

// wdr; sleep; ret: native operations, not refused.
TEST(AVRTarget, TheWatchdogAndSleepAreNativeOperations) {
  const uint8_t Code[] = {0xa8, 0x95, 0x88, 0x95, 0x08, 0x95};
  const std::string Text = decompile(Code);
  EXPECT_NE(Text.find("wdr"), std::string::npos) << Text;
  EXPECT_NE(Text.find("sleep"), std::string::npos) << Text;
}

// A frame reached through Y, as avr-gcc sets one up: the saves of r28 and
// r29 are no stores of the C, and the frame's word is a local.
//   push r28; push r29; in r28, SPL; in r29, SPH; sbiw r28, 2
//   in r0, SREG; cli; out SPH, r29; out SREG, r0; out SPL, r28
//   std Y+2, r25; std Y+1, r24; ldd r24, Y+1; ldd r25, Y+2
//   adiw r28, 2; in r0, SREG; cli; out SPH, r29; out SREG, r0; out SPL, r28
//   pop r29; pop r28; ret
TEST(AVRTarget, AFrameReachedThroughYIsTheFunctionsFrame) {
  const std::vector<uint16_t> Words = {
      0x93cf, 0x93df, 0xb7cd, 0xb7de, 0x9722, 0xb60f, 0x94f8, 0xbfde,
      0xbe0f, 0xbfcd, 0x839a, 0x8389, 0x8189, 0x819a, 0x9622, 0xb60f,
      0x94f8, 0xbfde, 0xbe0f, 0xbfcd, 0x91df, 0x91cf, 0x9508};
  std::vector<uint8_t> Code;
  for (uint16_t W : Words) {
    Code.push_back(uint8_t(W));
    Code.push_back(uint8_t(W >> 8));
  }
  const std::string Text = decompile(Code);
  EXPECT_NE(Text.find("(int16_t arg0)"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("0x800000"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
}

// push r28; push r29; in r28, SPL; in r29, SPH; ldd r24, Y+q; ldd r25, Y+q+1;
// pop r29; pop r28; ret: the first argument the caller left on the stack,
// past a two-byte return address on avr5 and a three-byte one on avr6.
TEST(AVRTarget, AStackArgumentLiesPastTheCoresReturnAddress) {
  const std::vector<uint16_t> Prologue = {0x93cf, 0x93df, 0xb7cd, 0xb7de};
  const std::vector<uint16_t> Epilogue = {0x91df, 0x91cf, 0x9508};
  for (const auto &[Flags, Low, High] :
       {std::tuple<uint32_t, uint16_t, uint16_t>{0x85, 0x818d, 0x819e},
        {0x86, 0x818e, 0x819f}}) {
    std::vector<uint16_t> Words = Prologue;
    Words.push_back(Low);
    Words.push_back(High);
    Words.insert(Words.end(), Epilogue.begin(), Epilogue.end());
    const std::string Text = decompile(bytesOf(Words), Flags);
    EXPECT_NE(Text.find("return arg"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("var_"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("0x800000"), std::string::npos) << Text;
  }
}

} // namespace
