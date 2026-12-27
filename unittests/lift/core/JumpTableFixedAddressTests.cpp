//===- JumpTableFixedAddressTests.cpp - Unrelocated absolute tables ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/IR/LLVMContext.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

using namespace neverd;

namespace {
constexpr va_t Entry = 0x401000;
constexpr va_t Table = 0x402000;

/// A machine with `gcc -O2 -fno-pie -no-pie`'s code for the head of a switch.
struct Machine {
  const char *Name;
  Arch TheArch;
  Bitness Bits;
  /// The check of the selector and the jump through the table.
  std::vector<uint8_t> Head;
  /// Where the jump starts in them.
  unsigned Jump;

  unsigned addressBytes() const { return getBitnessValue(Bits) / 8; }
  va_t dispatch() const { return Entry + Jump; }
  /// What the table holds: six bytes of code for each of the seven cases
  /// follow the head, then the code for every other value.
  std::vector<va_t> targets() const {
    const va_t Cases = Entry + Head.size();
    const va_t Default = Cases + 42;
    return {Cases,      Cases + 6, Cases + 12, Default,   Cases + 18,
            Cases + 24, Default,   Cases + 30, Cases + 36};
  }
};

const Machine Machines[] = {
    // sub edi,10; cmp edi,8; ja default; jmp [rdi*8 + 0x402000]
    {"x86-64",
     Arch::X64,
     Bitness::Bits64,
     {0x83, 0xef, 0x0a, 0x83, 0xff, 0x08, 0x77, 0x31, 0xff, 0x24, 0xfd, 0x00,
      0x20, 0x40, 0x00},
     8},
    // mov eax,[esp+4]; sub eax,10; cmp eax,8; ja default;
    // jmp [eax*4 + 0x402000]
    {"i386",
     Arch::X86,
     Bitness::Bits32,
     {0x8b, 0x44, 0x24, 0x04, 0x83, 0xe8, 0x0a, 0x83, 0xf8, 0x08, 0x77, 0x31,
      0xff, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00},
     12},
};

/// `switch (c)` over cases 10, 11, 12, 14, 15, 17 and 18. The executable is
/// linked at a fixed address, so no relocation names the table or its entries.
BinaryImage fixedAddressSwitch(const Machine &M = Machines[0],
                               bool LoadsAtLinkAddress = true) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = M.TheArch;
  Image.Bits = M.Bits;
  Image.Entry = Entry;
  Image.LoadsAtLinkAddress = LoadsAtLinkAddress;
  Segment Text;
  Text.VA = Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = M.Head;
  // mov eax, 100 + position; ret
  for (uint8_t Position : {0, 1, 2, 4, 5, 7, 8})
    Text.Data.insert(
        Text.Data.end(),
        {0xb8, static_cast<uint8_t>(100 + Position), 0, 0, 0, 0xc3});
  // default: mov eax, -1; ret
  Text.Data.insert(Text.Data.end(), {0xb8, 0xff, 0xff, 0xff, 0xff, 0xc3});
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Symbols.push_back(Symbol::makeFunc(Text.VA, Text.Size));
  Section Code;
  Code.Name = ".text";
  Code.VA = Text.VA;
  Code.Size = Text.Size;
  Code.Flags = Text.Flags;
  Image.Sections.push_back(Code);
  Image.Segments.push_back(std::move(Text));
  Segment Constants;
  Constants.VA = Table;
  Constants.Flags = SegmentFlags::Readable;
  for (va_t Target : M.targets())
    for (unsigned Byte = 0; Byte < M.addressBytes(); ++Byte)
      Constants.Data.push_back(static_cast<uint8_t>(Target >> (8 * Byte)));
  Constants.Size = Constants.FileSz = Constants.Data.size();
  Section ReadOnly;
  ReadOnly.Name = ".rodata";
  ReadOnly.VA = Constants.VA;
  ReadOnly.Size = Constants.Size;
  ReadOnly.Flags = Constants.Flags;
  Image.Sections.push_back(ReadOnly);
  Image.Segments.push_back(std::move(Constants));
  return Image;
}

/// The function's operations, or none where the machine has no decoder.
LowFunc lift(const BinaryImage &Image) {
  Decoder Dec;
  if (!Dec.init(Image)) {
    ADD_FAILURE() << "no decoder";
    return {};
  }
  return CFGBuilder().build(Image, Dec, Entry);
}

/// The labels of the switch that the pipeline makes of a machine's jump.
std::optional<HighFunc::SwitchLabels> switchLabels(const Machine &M) {
  BinaryImage Image = fixedAddressSwitch(M);
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Entry};
  const auto Result = Pipeline().run(Image, Context, Options);
  EXPECT_TRUE(Result.Success) << Result.Error;
  for (const HighFunc &Func : Result.HighFuncs)
    if (Func.Entry == Entry)
      if (const auto At = Func.SwitchLabelsByJump.find(M.dispatch());
          At != Func.SwitchLabelsByJump.end())
        return At->second;
  return std::nullopt;
}
} // namespace

TEST(JumpTableFixedAddress, UnrelocatedAbsoluteTableResolves) {
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    const LowFunc Low = lift(fixedAddressSwitch(M));
    ASSERT_EQ(Low.JumpTables.size(), 1U);
    EXPECT_EQ(Low.JumpTables.front().InsnAddr, M.dispatch());
    EXPECT_EQ(Low.JumpTables.front().Targets, M.targets());
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST(JumpTableFixedAddress, RelocatableImageNeedsARelocation) {
  // The same bytes in an image the loader may move: the displacement is a
  // number until a relocation says otherwise, so the jump stays unresolved.
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    EXPECT_TRUE(lift(fixedAddressSwitch(M, /*LoadsAtLinkAddress=*/false))
                    .JumpTables.empty());
  }
}

TEST(JumpTableFixedAddress, FieldOffsetOfAScaledPointerStaysANumber) {
  // `mov 0x40(,%rdi,8), %rax` reads field 0x40 of a pointer kept shifted
  // right by 3. Even in a fixed image the offset lands in no segment, so it
  // must not become an address the backends would rebase.
  BinaryImage Image = fixedAddressSwitch();
  auto &Text = Image.Segments.front();
  // mov rax, [rdi*8 + 0x40]; ret
  const std::vector<uint8_t> Code = {0x48, 0x8b, 0x04, 0xfd, 0x40,
                                     0x00, 0x00, 0x00, 0xc3};
  std::copy(Code.begin(), Code.end(), Text.Data.begin());
  const LowFunc Low = lift(Image);
  bool SawOffset = false;
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 0x40) {
          SawOffset = true;
          EXPECT_EQ(Op.Inputs[I].Provenance, ConstantAddressProvenance::Scalar);
        }
  EXPECT_TRUE(SawOffset);
}

TEST(JumpTableFixedAddress, SwitchPublishesTheSourceCaseOfEachEntry) {
  for (const Machine &M : Machines) {
    SCOPED_TRACE(M.Name);
    const auto Labels = switchLabels(M);
    EXPECT_TRUE(Labels);
    if (!Labels)
      continue;
    EXPECT_EQ(Labels->Values,
              (std::vector<uint64_t>{10, 11, 12, 13, 14, 15, 16, 17, 18}));
    EXPECT_EQ(Labels->DefaultPosition, 3);
    EXPECT_EQ(Labels->SelectorBits, 32U);
  }
}

TEST(JumpTableFixedAddress, ACheckThatSkipsToTheJumpNamesTheDefault) {
  // The x86-64 row with jbe .+2; jmp default in place of ja default.
  Machine M = Machines[0];
  M.Head = {0x83, 0xef, 0x0a, 0x83, 0xff, 0x08, 0x76, 0x02, 0xeb,
            0x31, 0xff, 0x24, 0xfd, 0x00, 0x20, 0x40, 0x00};
  M.Jump = 10;
  const auto Labels = switchLabels(M);
  ASSERT_TRUE(Labels);
  EXPECT_EQ(Labels->DefaultPosition, 3);
}
