//===- SPUDecoder.cpp - Cell SPU physical decoding ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read one big-endian instruction and format its operands on demand.
///
//===----------------------------------------------------------------------===//

#include "SPUDecoder.h"

#include "neverd/decode/SPU/Instruction.h"

#include "llvm/Support/Endian.h"

#include <cstdio>
#include <cstring>

namespace neverd::spu {
namespace {

void formatOperands(const Instruction &D, cs_insn &I) {
  auto print = [&](const char *Pattern, auto... Args) {
    std::snprintf(I.op_str, sizeof(I.op_str), Pattern, Args...);
  };
  switch (D.format()) {
  case Format::RR:
    print("$%u, $%u, $%u", D.rt(), D.ra(), D.rb());
    break;
  case Format::RRR:
    print("$%u, $%u, $%u, $%u", D.rt(), D.ra(), D.rb(), D.rc());
    break;
  case Format::Unary:
  case Format::IndirectPair:
    print("$%u, $%u", D.rt(), D.ra());
    break;
  case Format::Indirect:
    print("$%u", D.ra());
    break;
  case Format::RI7:
    print("$%u, $%u, %d", D.rt(), D.ra(), D.signed7());
    break;
  case Format::RI10:
    print("$%u, $%u, %d", D.rt(), D.ra(), D.signed10());
    break;
  case Format::RI16:
    if (D.opcode() == Opcode::IL)
      print("$%u, %d", D.rt(), D.signed16());
    else
      print("$%u, %u", D.rt(), D.i16());
    break;
  case Format::RI18:
    print("$%u, %u", D.rt(), D.i18());
    break;
  case Format::ControlDisp:
    print("$%u, %d($%u)", D.rt(), D.signed7(), D.ra());
    break;
  case Format::Disp:
    print("$%u, %d($%u)", D.rt(), D.displacement(), D.ra());
    break;
  case Format::Jump:
    print("0x%x", D.target(I.address));
    break;
  case Format::Address:
  case Format::Relative:
    print("$%u, 0x%x", D.rt(), D.target(I.address));
    break;
  case Format::StopSignal:
    print("0x%x", D.signal());
    break;
  case Format::ReadChannel:
    print("$%u, $ch%u", D.rt(), D.ra());
    break;
  case Format::WriteChannel:
    print("$ch%u, $%u", D.ra(), D.rt());
    break;
  case Format::Scale:
    print("$%u, $%u, %u", D.rt(), D.ra(), D.scale());
    break;
  case Format::HintRegister:
    // With P set the processor ignores RA and there is no hinted branch.
    if (!D.prefetch())
      print("0x%x, $%u", D.hintedBranch(I.address), D.ra());
    break;
  case Format::HintAbsolute:
  case Format::HintRelative:
    print("0x%x, 0x%x", D.hintedBranch(I.address), D.target(I.address));
    break;
  case Format::ReadSpecial:
    print("$%u, $sp%u", D.rt(), D.ra());
    break;
  case Format::WriteSpecial:
    print("$sp%u, $%u", D.ra(), D.rt());
    break;
  case Format::Unsigned7:
    print("$%u, $%u, %u", D.rt(), D.ra(), D.rb());
    break;
  case Format::SingleRegister:
    print("$%u", D.rt());
    break;
  case Format::Synchronize:
  case Format::NoOperands:
    break;
  }
}

} // namespace

bool decode(llvm::ArrayRef<uint8_t> Code, uint64_t PC, cs_insn &I, bool Text) {
  I.id = I.size = 0;
  I.mnemonic[0] = I.op_str[0] = 0;
  if (!validPC(PC) || Code.size() < kInstructionBytes)
    return false;
  Instruction D(llvm::support::endian::read32be(Code.data()));
  if (D.opcode() == Opcode::Invalid)
    return false;
  I.address = PC;
  I.size = kInstructionBytes;
  I.id = static_cast<unsigned>(D.opcode());
  I.illegal = false;
  std::memcpy(I.bytes, Code.data(), I.size);
  if (Text) {
    std::snprintf(I.mnemonic, sizeof(I.mnemonic), "%s%s", D.name(), D.suffix());
    formatOperands(D, I);
  }
  return true;
}

} // namespace neverd::spu
