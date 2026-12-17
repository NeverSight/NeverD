#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>

using namespace neverd;
namespace {
TEST(AdjacentCalls, ProvenNoReturnTargetKeepsDecodedCallInsteadOfGetPCPush) {
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Indexed : {false, true})
        for (bool NoReturn : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << static_cast<int>(Architecture) << " "
                       << static_cast<int>(Format) << " indexed=" << Indexed);
          BinaryImage Image;
          Image.Arch = Architecture;
          Image.Bits =
              Architecture == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
          Image.Format = Format;
          Image.Base = 0x1000;
          // call next; ud2. The next address names an independently known
          // no-return function. The caller must end at its real CALL.
          Segment Text;
          Text.VA = Image.Base;
          Text.Size = 7;
          Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
          Text.Data = NoReturn
                          ? std::vector<uint8_t>{0xe8, 0, 0, 0, 0, 0x0f, 0x0b}
                          : std::vector<uint8_t>{0xe8, 0, 0, 0, 0, 0x58, 0xc3};
          Image.Segments.push_back(std::move(Text));
          auto Callee = Symbol::makeFunc(0x1005);
          Callee.Name = NoReturn ? "abort" : "warn";
          Image.Symbols.push_back(Callee);
          Decoder Dec;
          ASSERT_TRUE(Dec.init(Architecture));
          CFGBuilder Builder;
          std::optional<libc::NoReturnTargetIndex> Index;
          if (Indexed) {
            Index.emplace(Image);
            Builder.setNoReturnTargetIndex(&*Index);
          }
          auto Function =
              Builder.build(Image, Dec, Image.Base, "adjacent_call");
          ASSERT_EQ(Function.Blocks.size(), 1U);
          const auto &Block = Function.Blocks.front();
          if (!NoReturn) {
            ASSERT_EQ(Block.InstructionBoundaries.size(), 3U);
            EXPECT_EQ(Block.InstructionBoundaries.front().Control,
                      LowInstructionControl::None);
            EXPECT_TRUE(std::any_of(
                Block.Ops.begin(), Block.Ops.end(),
                [](const auto &Op) { return Op.Opcode == NdOp::STORE; }));
            continue;
          }
          ASSERT_EQ(Block.InstructionBoundaries.size(), 1U);
          const auto &Boundary = Block.InstructionBoundaries.front();
          EXPECT_EQ(Boundary.Control, LowInstructionControl::Call);
          EXPECT_TRUE(hasLowInstructionControlFlag(
              Boundary.ControlFlags, LowInstructionControlFlag::NoReturn));
          ASSERT_EQ(Block.Ops.size(), 1U);
          EXPECT_EQ(Block.Ops[0].Opcode, NdOp::CALL);
          ASSERT_EQ(Block.Ops[0].NumInputs, 1U);
          EXPECT_EQ(Block.Ops[0].Inputs[0].Offset, 0x1005U);
          EXPECT_FALSE(static_cast<bool>(validateLowInstructionBoundaries(
              Function, LowInstructionBoundaryRequirement::Required)));
        }
}

TEST(AdjacentCalls, DirectTailTransferRespectsSymbolOutsideFunctionWorkSet) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
      SCOPED_TRACE(testing::Message() << static_cast<int>(Architecture) << " "
                                      << static_cast<int>(Format));
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Bits = Architecture == Arch::X64 || Architecture == Arch::AArch64
                       ? Bitness::Bits64
                       : Bitness::Bits32;
      Image.Format = Format;
      Image.Base = 0x1000;
      // jmp next; ret. The target symbol is not in a supplied function work
      // set, but the explicit transfer must still preserve its identity.
      Segment Text;
      Text.VA = Image.Base;
      Text.Data = {0xe9, 0, 0, 0, 0, 0xc3};
      unsigned CalleeOffset = 5;
      if (Architecture == Arch::AArch64) {
        Text.Data = {0x01, 0x00, 0x00, 0x14, 0xc0, 0x03, 0x5f, 0xd6};
        CalleeOffset = 4;
      } else if (Architecture == Arch::ARM) {
        Image.Mode = InstructionMode::ARM;
        Text.Data = {0xff, 0xff, 0xff, 0xea, 0x1e, 0xff, 0x2f, 0xe1};
        CalleeOffset = 4;
      }
      Text.Size = Text.Data.size();
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Image.Segments.push_back(std::move(Text));
      auto Callee = Symbol::makeFunc(Image.Base + CalleeOffset);
      Callee.Name = "returning_tail_callee";
      Image.Symbols.push_back(Callee);
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Architecture));
      CFGBuilder Builder;
      const auto Function =
          Builder.build(Image, Dec, Image.Base, "adjacent_tail");
      ASSERT_EQ(Function.Blocks.size(), 1U);
      const auto &Block = Function.Blocks.front();
      ASSERT_EQ(Block.InstructionBoundaries.size(), 1U);
      EXPECT_EQ(Block.InstructionBoundaries.front().Control,
                LowInstructionControl::TailCall);
      ASSERT_EQ(Block.Ops.size(), 2U);
      EXPECT_EQ(Block.Ops[0].Opcode, NdOp::CALL);
      ASSERT_EQ(Block.Ops[0].NumInputs, 1U);
      EXPECT_EQ(Block.Ops[0].Inputs[0].Offset, Callee.Addr);
      EXPECT_EQ(Block.Ops[1].Opcode, NdOp::RETURN);
      EXPECT_FALSE(static_cast<bool>(validateLowInstructionBoundaries(
          Function, LowInstructionBoundaryRequirement::Required)));
    }
}

/// The block of \p Function holding the instruction at \p Address.
const LowBlock *blockAt(const LowFunc &Function, va_t Address) {
  for (const auto &Block : Function.Blocks)
    if (Block.StartAddr <= Address && Address < Block.EndAddr)
      return &Block;
  return nullptr;
}

TEST(AdjacentCalls, ARetOfAPushedLabelIsProvedInTheGraphItsJumpGives) {
  // A RET whose block pushed a label is the jump to it only while every path
  // to the RET passes the push. `call next; ret` pushes the RET's own
  // address: the RET jumps to itself and then runs again on the slot above,
  // so it is the release of its slot followed by the RET, with no branch to
  // split its block. A jump back to the RET from the label's code reaches it
  // without the push, so that RET stays a RET. With nothing reaching the RET
  // past the push, it is the jump.
  enum class Lifted { Return, ReleaseThenReturn, Jump };
  struct Case {
    const char *Name;
    std::vector<uint8_t> Code;
    Lifted As;
  };
  const Case Cases[] = {
      {"call next; ret", {0xe8, 0, 0, 0, 0, 0xc3}, Lifted::ReleaseThenReturn},
      {"push label; ret; label: jmp ret",
       {0x68, 0x06, 0x10, 0, 0, 0xc3, 0xeb, 0xfd},
       Lifted::Return},
      {"push label; ret; label: ret",
       {0x68, 0x06, 0x10, 0, 0, 0xc3, 0xc3},
       Lifted::Jump}};
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (const auto &C : Cases) {
      SCOPED_TRACE(testing::Message()
                   << static_cast<int>(Architecture) << " " << C.Name);
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Bits =
          Architecture == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
      Image.Format = BinaryFormat::ELF;
      Image.Base = 0x1000;
      Segment Text;
      Text.VA = Image.Base;
      Text.Data = C.Code;
      Text.Size = Text.Data.size();
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Image.Segments.push_back(std::move(Text));
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Architecture));
      CFGBuilder Builder;
      const auto Function =
          Builder.build(Image, Dec, Image.Base, "pushed_label");
      const LowBlock *Ret = blockAt(Function, 0x1005);
      ASSERT_NE(Ret, nullptr);
      ASSERT_FALSE(Ret->Ops.empty());
      const LowOp &Last = Ret->Ops.back();
      EXPECT_EQ(Last.Addr, 0x1005U);
      switch (C.As) {
      case Lifted::Return:
        EXPECT_EQ(Last.Opcode, NdOp::RETURN);
        EXPECT_TRUE(Ret->Succs.empty());
        ASSERT_GE(Ret->Ops.size(), 2U);
        EXPECT_NE(Ret->Ops[Ret->Ops.size() - 2].Addr, 0x1005U);
        break;
      case Lifted::ReleaseThenReturn: {
        // One block from the push through the RET, and no loop.
        EXPECT_EQ(Function.Blocks.size(), 1U);
        EXPECT_EQ(Ret->StartAddr, 0x1000U);
        EXPECT_TRUE(Ret->Succs.empty());
        EXPECT_EQ(Last.Opcode, NdOp::RETURN);
        ASSERT_GE(Ret->Ops.size(), 2U);
        const LowOp &Release = Ret->Ops[Ret->Ops.size() - 2];
        EXPECT_EQ(Release.Addr, 0x1005U);
        EXPECT_EQ(Release.Opcode, NdOp::INT_ADD);
        ASSERT_EQ(Release.NumInputs, 2U);
        EXPECT_EQ(Release.Output, Release.Inputs[0]);
        EXPECT_EQ(Release.Inputs[1].Offset,
                  Architecture == Arch::X64 ? 8U : 4U);
        break;
      }
      case Lifted::Jump: {
        EXPECT_EQ(Last.Opcode, NdOp::BRANCH);
        ASSERT_EQ(Last.NumInputs, 1U);
        EXPECT_EQ(Last.Inputs[0].Offset, 0x1006U);
        const LowBlock *Label = blockAt(Function, 0x1006);
        ASSERT_NE(Label, nullptr);
        ASSERT_FALSE(Label->Ops.empty());
        EXPECT_EQ(Label->Ops.back().Opcode, NdOp::RETURN);
        break;
      }
      }
    }
}
} // namespace
