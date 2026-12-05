//===- RegistrationStdioFrameTests.cpp - PE32 variadic frame transport ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise both original formatter wrappers and alterations to their source.

#include "../../../lib/ir/low/X86/RegistrationFrame.h"
#include "../../../lib/ir/low/X86/RegistrationOriginalImage.h"
#include "../../../lib/ir/low/X86/RegistrationSEHPrivateCall.h"
#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFLoader.h"

#include "llvm/Support/MemoryBuffer.h"

#ifdef NEVERD_BINARY_CORPUS_ROOT
namespace {
using namespace neverd;
using namespace neverd::registration_state;
constexpr char Path[] = NEVERD_BINARY_CORPUS_ROOT
    "/corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o0/windows-seh-tests/"
    "xcpt4-msvc-x86-native-no-gs-o0.exe";

TEST(RegistrationStdioFrame, BindsTheOriginalFormatterArgumentsToEachCaller) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  struct Edit {
    va_t Address;
    uint8_t From, To;
  };
  for (const auto Change :
       {Edit{0, 0, 0}, Edit{0x4045dau, 4, 0}, // high options word aliases low
        Edit{0x404601u, 0, 1},                // nonnull locale
        Edit{0x4045f8u, 12, 8},               // va_list points to format
        Edit{0x404626u, 0xf8, 0xfc}}) {       // result from the wrong spill
    SCOPED_TRACE(Change.Address);
    auto Bytes = (*Original)->getBuffer().str();
    if (Change.Address) {
      auto Offset = Loaded->vaToFileOffset(Change.Address);
      ASSERT_LT(Offset, Bytes.size());
      ASSERT_EQ(uint8_t(Bytes.at(Offset)), Change.From);
      Bytes[Offset] = char(Change.To);
    }
    auto Img = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Img));
    auto Func =
        CFGBuilder().buildIntegerFrameProof(*Img, Dec, 0x401580, "main");
    SEHPrivateCallProof Calls(*Img, Func);
    unsigned Count = 0;
    size_t Work = 0;
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL ||
            (Op.Addr != 0x4015b5 && Op.Addr != 0x4015e1))
          continue;
        ++Count;
        FrameState Parent;
        Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
            FrameValue::frame(-304);
        const uint32_t Format = Op.Addr == 0x4015b5 ? 0x40a000 : 0x40a01c;
        Parent.store(-304, 4, FrameValue::imageAddress(Format));
        std::set<int32_t> Live{-304, -303, -302, -301};
        const auto Args = Calls.stdioInvocation(Op, Parent, &Live, Work);
        if (Change.Address) {
          EXPECT_FALSE(Args);
          continue;
        }
        ASSERT_TRUE(Args);
        EXPECT_EQ(
            Args->Forwarding,
            (StdioForwarding{0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}));
        EXPECT_EQ(Args->Format, Format);
        EXPECT_EQ(Args->VariadicArguments, -300);
        const LowOp Detached = Op;
        EXPECT_FALSE(Calls.stdioInvocation(Detached, Parent, &Live, Work));
        const std::set<int32_t> Partial{-304, -303, -301};
        EXPECT_FALSE(Calls.stdioInvocation(Op, Parent, &Partial, Work));
        Parent.ImportBindingsIntact = false;
        EXPECT_FALSE(Calls.stdioInvocation(Op, Parent, &Live, Work));
      }
    EXPECT_EQ(Count, 2u);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, CapturesTheFirstFormatFromTheLiveParent) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  auto Parent =
      CFGBuilder().buildIntegerFrameProof(*Image, Dec, 0x401580, "main");
  size_t Work = 0;
  auto Proof = analyzeOriginalImageSEHCaller(*Image, Parent, Work);
  const auto First = Proof.Stdio.find({0x4015b5, 0});
  ASSERT_NE(First, Proof.Stdio.end());
  ASSERT_TRUE(First->second);
  EXPECT_EQ(*First->second,
            (StdioInvocation{{0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}},
                             0x40a000,
                             -300}));
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}
} // namespace
#endif
