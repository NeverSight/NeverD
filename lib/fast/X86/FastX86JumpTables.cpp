//===- FastX86JumpTables.cpp - x86 jump table shapes ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give an x86 jump through a table, read from the
/// value the jump's destination has:
///
///   base + sext(load32(table + index * 4))    offsets from the table
///   base + zext(load32(table + index * 4))    offsets from the image base
///   load64(table + index * 8)                 addresses
///
//===----------------------------------------------------------------------===//

#include "../../loader/ReadOnlyBytesIndex.h"
#include "../FastJumps.h"

#include "neverd/fast/Limits.h"
#include "neverd/support/X86AddressReference.h"

#include "llvm/Support/Endian.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchX86JumpTable(const ValueGraph &Values,
                                     unsigned AddressBytes, Value Destination,
                                     JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  return Shape.Entries == JumpTableShape::Entry::Address ||
         (Shape.EntryBytes == 4 && Shape.Shift == 0);
}

void neverd::fast::findX64NamedAddresses(llvm::ArrayRef<uint8_t> Code, va_t At,
                                         va_t Begin, va_t End,
                                         llvm::SmallVectorImpl<va_t> &Named) {
  // The bytes of LEA r64,[RIP+disp32] are looked for at every address, not
  // only where a decode of the code comes by: others that look the same and
  // give an address of a table hardly occur, and data among the code does
  // not hide what follows it.
  constexpr size_t Size = x86::kAddressInstructionSize;
  constexpr uint8_t Opcode = 0x8d;
  if (Code.size() < Size)
    return;
  const uint8_t *const Last = Code.end() - (Size - 1);
  for (const uint8_t *P = std::find(Code.begin() + 1, Last, Opcode); P != Last;
       P = std::find(P + 1, Last, Opcode)) {
    const llvm::ArrayRef<uint8_t> Instruction(P - 1, Size);
    if (!x86::isRipRelativeAddressInstruction(Instruction))
      continue;
    const va_t Address =
        At + static_cast<uint64_t>(Instruction.end() - Code.begin()) +
        static_cast<int64_t>(
            static_cast<int32_t>(llvm::support::endian::read32le(
                Instruction.data() + x86::kAddressDisplacementOffset)));
    if (Address >= Begin && Address < End)
      Named.push_back(Address);
  }
}

bool neverd::fast::hasRelocatedX86TableBase(const BinaryImage &Image,
                                            const ExploredInstruction &Insn,
                                            const JumpTableShape &Shape) {
  // JMP [index * 4 + disp32]. Require an exact HIGHLOW on disp32 and
  // agreement with the evaluated address. The contents remain unknown.
  if (Insn.Leaves != Transfer::IndirectJump || Insn.Size != 7 ||
      Shape.Entries != JumpTableShape::Entry::Address || Shape.EntryBytes != 4)
    return false;
  size_t Work = 0;
  const auto Bytes = readIndexedRelocatedPE32CodeBytes(
      Image, Insn.Address, Insn.Size, {Insn.Address + 3}, Work,
      fast::limits::kMaxTableEntryReadWork);
  return Bytes && (*Bytes)[0] == 0xff && (*Bytes)[1] == 0x24 &&
         ((*Bytes)[2] & 0xc7) == 0x85 && (*Bytes)[2] != 0xa5 &&
         llvm::support::endian::read32le(Bytes->data() + 3) == Shape.Table;
}
