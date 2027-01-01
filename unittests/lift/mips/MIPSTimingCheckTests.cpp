//===- MIPSTimingCheckTests.cpp - Code that keeps to a pipeline ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Early MIPS code reads as plain code where no way through a function uses a
/// result before the processor delivers it. A function with such a way is not
/// read at all.

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/ELF/MIPSImageMetadata.h"

#include "llvm/ADT/ArrayRef.h"

#include <optional>
#include <vector>

using namespace neverd;

namespace {

constexpr va_t Entry = 0x1000;
constexpr va_t Callee = 0x2000;

constexpr uint32_t Nop = 0;
constexpr uint32_t Return = 0x03e00008;    // jr ra
constexpr uint32_t LoadV0 = 0x8ca20000;    // lw v0,0(a1)
constexpr uint32_t CountV0 = 0x24420001;   // addiu v0,v0,1
constexpr uint32_t SetV0 = 0x24020007;     // addiu v0,zero,7
constexpr uint32_t ReadProduct = 0x1012;   // mflo v0
constexpr uint32_t Multiply = 0x00a60018;  // mult a1,a2
constexpr uint32_t LoadA0 = 0x8e040000;    // lw a0,0(s0)
constexpr uint32_t UseA0 = 0x24820001;     // addiu v0,a0,1
constexpr uint32_t CallOther = 0x0c000800; // jal 0x2000
constexpr uint32_t JumpOther = 0x08000800; // j 0x2000

void addCode(BinaryImage &Image, va_t At, llvm::ArrayRef<uint32_t> Words) {
  Segment Code;
  Code.VA = At;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  for (const uint32_t Word : Words)
    for (unsigned I = 0; I < 4; ++I)
      Code.Data.push_back(static_cast<uint8_t>(
          Word >> 8 * (archLittleEndian(Image.Arch) ? I : 3 - I)));
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(std::move(Code));
  Image.Symbols.push_back(Symbol::makeFunc(At));
}

/// The instruction the function of \p Words is refused for on a processor of
/// MIPS level \p Level, if it is. \p Other is the code of another function.
std::optional<va_t> refusedAt(unsigned Level, llvm::ArrayRef<uint32_t> Words,
                              llvm::ArrayRef<uint32_t> Other = {}) {
  std::optional<va_t> Refused;
  for (const Arch Target : {Level == 3 ? Arch::MIPS64 : Arch::MIPS32,
                            Level == 3 ? Arch::MIPS64EL : Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(Target));
    BinaryImage Image;
    Image.Arch = Target;
    Image.Bits = isMIPS64(Target) ? Bitness::Bits64 : Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    Image.Base = Image.Entry = Entry;
    Image.MIPS.emplace();
    Image.MIPS->ISARevision = 0;
    Image.MIPS->HistoricalISA = static_cast<uint8_t>(Level);
    Image.MIPS->ABI = isMIPS64(Target) ? MIPSABI::N64 : MIPSABI::O32;
    addCode(Image, Entry, Words);
    if (!Other.empty())
      addCode(Image, Callee, Other);
    Decoder Decode;
    EXPECT_TRUE(Decode.init(Image));
    const LowFunc Func = CFGBuilder().build(Image, Decode, Entry, "early");
    EXPECT_TRUE(Func.DecodeFailureAddresses.empty());
    EXPECT_LE(Func.UnsupportedInstructionAddresses.size(), 1u);
    for (const LowBlock &Block : Func.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::INTRINSIC) {
          EXPECT_NE(Op.Inputs[0].Offset,
                    static_cast<uint64_t>(Intrinsic::MIPSHistoricalBegin));
          EXPECT_NE(Op.Inputs[0].Offset,
                    static_cast<uint64_t>(Intrinsic::MIPSHistoricalRetire));
        }
    const std::optional<va_t> At =
        Func.UnsupportedInstructionAddresses.empty()
            ? std::nullopt
            : std::optional(Func.UnsupportedInstructionAddresses.front());
    if (Target != Arch::MIPS32 && Target != Arch::MIPS64)
      EXPECT_EQ(At, Refused) << "the byte orders differ";
    Refused = At;
  }
  return Refused;
}

TEST(MIPSTimingCheck, ALoadedRegisterIsThereOneInstructionLater) {
  EXPECT_EQ(refusedAt(1, {LoadV0, Nop, CountV0, Return, Nop}), std::nullopt);
  EXPECT_EQ(refusedAt(1, {LoadV0, CountV0, Return, Nop}), Entry + 4);
  // The later levels wait for a load.
  EXPECT_EQ(refusedAt(2, {LoadV0, CountV0, Return, Nop}), std::nullopt);
  EXPECT_EQ(refusedAt(3, {LoadV0, CountV0, Return, Nop}), std::nullopt);
  // What nobody reads may come late.
  EXPECT_EQ(refusedAt(1, {LoadV0, SetV0, Return, Nop}), std::nullopt);
  // The second half of an unaligned load takes over the first's register.
  const uint32_t Left = 0x88a20003, Right = 0x98a20000;
  EXPECT_EQ(refusedAt(1, {Left, Right, Nop, CountV0, Return, Nop}),
            std::nullopt);
  EXPECT_EQ(refusedAt(1, {Left, Right, CountV0, Return, Nop}), Entry + 8);
}

TEST(MIPSTimingCheck, AProductStaysTwoInstructionsAfterItIsRead) {
  for (const unsigned Level : {1u, 2u, 3u}) {
    SCOPED_TRACE(Level);
    EXPECT_EQ(refusedAt(Level, {ReadProduct, Nop, Nop, Multiply, Return, Nop}),
              std::nullopt);
    EXPECT_EQ(refusedAt(Level, {ReadProduct, Nop, Multiply, Return, Nop}),
              Entry + 8);
  }
}

TEST(MIPSTimingCheck, EveryWayToAnInstructionCounts) {
  // beqz a0,+0x10 with the load in its delay slot.
  const uint32_t Branch = 0x10800003;
  EXPECT_EQ(refusedAt(1, {Branch, LoadV0, Return, Nop, Return, Nop}),
            std::nullopt);
  EXPECT_EQ(refusedAt(1, {Branch, LoadV0, CountV0, Nop, Return, Nop}),
            Entry + 8);
  EXPECT_EQ(refusedAt(1, {Branch, LoadV0, Return, Nop, CountV0, Return, Nop}),
            Entry + 0x10);
  // A loop whose first instruction reads what the slot of its last one loads.
  const uint32_t Again = 0x1480fffe; // bnez a0,-4
  EXPECT_EQ(refusedAt(1, {SetV0, CountV0, Again, LoadV0, Return, Nop}),
            Entry + 4);
  EXPECT_EQ(refusedAt(1, {SetV0, CountV0, Again, Nop, Return, Nop}),
            std::nullopt);
}

TEST(MIPSTimingCheck, ASkippedDelaySlotLeavesNothingOnItsWay) {
  const uint32_t Branch = 0x10800004;       // beqz a0,+0x14
  const uint32_t LikelyBranch = 0x50800004; // beqzl a0,+0x14
  EXPECT_EQ(
      refusedAt(2, {Branch, ReadProduct, Multiply, Return, Nop, Return, Nop}),
      Entry + 8);
  EXPECT_EQ(refusedAt(2, {LikelyBranch, ReadProduct, Multiply, Return, Nop,
                          Return, Nop}),
            std::nullopt);
  EXPECT_EQ(refusedAt(2, {LikelyBranch, ReadProduct, Return, Nop, Nop, Multiply,
                          Return, Nop}),
            Entry + 0x14);
  // Both ways lead behind the slot, and one of them runs it.
  const uint32_t LikelyOnward = 0x50800001; // beqzl a0,+8
  EXPECT_EQ(refusedAt(2, {LikelyOnward, ReadProduct, Multiply, Return, Nop}),
            Entry + 8);
}

TEST(MIPSTimingCheck, ACallHandsOverWhatItsDelaySlotLoads) {
  for (const uint32_t Transfer : {CallOther, JumpOther}) {
    SCOPED_TRACE(Transfer == CallOther ? "call" : "tail jump");
    // The callee starts with the argument that is on its way.
    EXPECT_EQ(refusedAt(1, {Transfer, LoadA0, CountV0, Return, Nop},
                        {UseA0, Return, Nop}),
              Callee);
    // It is there for the callee's second instruction.
    EXPECT_EQ(refusedAt(1, {Transfer, LoadA0, CountV0, Return, Nop},
                        {Nop, UseA0, Return, Nop}),
              std::nullopt);
    EXPECT_EQ(refusedAt(2, {Transfer, LoadA0, CountV0, Return, Nop},
                        {UseA0, Return, Nop}),
              std::nullopt);
  }
  // A caller finds the result that the slot of a return loads.
  EXPECT_EQ(refusedAt(1, {Return, LoadV0}), std::nullopt);
}

} // namespace
