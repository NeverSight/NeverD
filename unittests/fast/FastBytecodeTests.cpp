//===- FastBytecodeTests.cpp - Fast pseudocode for VM targets -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check VM arithmetic and instruction mappings on the fast view.
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastBytecode.h"

using namespace neverd;

namespace {

TEST(FastBytecode, EVMRendersArithmeticAndUsesTheSelectedFork) {
  BinaryImage Image;
  Image.Arch = Arch::EVM;
  Image.Format = BinaryFormat::EVM;
  Image.Raw = {0x60, 0x02, 0x60, 0x05, 0x01, 0x00};
  fast::FastDecompileOutput Output;
  auto Failure = fast::fastDecompileFunction(Image, {{0, "entry"}}, 0, Output);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  ASSERT_EQ(Output.Functions.size(), 1u);
  const auto &F = Output.Functions.front();
  EXPECT_NE(F.Text.find("a0 + a1"), std::string::npos) << F.Text;
  ASSERT_EQ(F.Instructions.size(), 4u);
  EXPECT_EQ(F.Instructions[2].first, 4u);
  EXPECT_TRUE(F.LeftOut.empty());

  // PUSH0 was introduced in Shanghai.
  Image.Raw = {0x5f, 0x00};
  fast::FastBytecodeOptions Options;
  Options.EVM.Fork = evm::Hardfork::Paris;
  Failure = fast::fastDecompileFunction(Image, {{0, "entry"}}, 0, Output,
                                        nullptr, &Options);
  EXPECT_TRUE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  Options.EVM.Fork = evm::Hardfork::Shanghai;
  Failure = fast::fastDecompileFunction(Image, {{0, "entry"}}, 0, Output,
                                        nullptr, &Options);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  EXPECT_NE(Output.Functions.front().Text.find("evm_push("), std::string::npos);
}

TEST(FastBytecode, EVMEmitsOneDestinationTableForAllJumps) {
  BinaryImage Image;
  Image.Arch = Arch::EVM;
  Image.Format = BinaryFormat::EVM;
  // JUMPI to PC 8; otherwise JUMP to PC 10. Both destinations stop.
  Image.Raw = {0x60, 0x01, 0x60, 0x08, 0x57, 0x60,
               0x0a, 0x56, 0x5b, 0x00, 0x5b, 0x00};
  fast::FastDecompileOutput Output;
  auto Failure = fast::fastDecompileFunction(Image, {{0, "entry"}}, 0, Output);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  const llvm::StringRef Text(Output.Functions.front().Text);
  EXPECT_EQ(Text.count("goto evm_jump;"), 2u);
  EXPECT_EQ(Text.count("case 8: goto pc_8;"), 1u);
  EXPECT_EQ(Text.count("case 10: goto pc_10;"), 1u);
}

TEST(FastBytecode, SBFRendersTheSelectedFunctionAtItsVMAddresses) {
  BinaryImage Image;
  Image.Arch = Arch::SBF;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.Entry = sbf::kBytecodeStart;
  // MOV64 r0, 7; EXIT.
  Image.Raw = {0xb7, 0, 0, 0, 7, 0, 0, 0, 0x95, 0, 0, 0, 0, 0, 0, 0};
  Section Code;
  Code.Name = sbf::kTextSectionName.str();
  Code.VA = Image.Entry;
  Code.Size = Code.FileSz = Image.Raw.size();
  Code.Alignment = sbf::kInstructionSize;
  Code.Flags = SegmentFlags::Executable;
  Code.Data = Image.Raw;
  Image.Sections.push_back(Code);
  Image.SBF.emplace();
  Image.SBF->Machine = sbf::kELFMachineBPF;
  Image.SBF->Version = sbf::Version::V0;
  Image.SBF->TextFile = {0, Code.Size};
  Image.SBF->TextVM = {Code.VA, Code.Size};
  fast::FastDecompileOutput Output;
  auto Failure =
      fast::fastDecompileFunction(Image, {{Code.VA, "seven"}}, Code.VA, Output);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  ASSERT_EQ(Output.Functions.size(), 1u);
  const auto &F = Output.Functions.front();
  EXPECT_NE(F.Text.find("case 0:"), std::string::npos) << F.Text;
  EXPECT_NE(F.Text.find("0x7"), std::string::npos) << F.Text;
  ASSERT_EQ(F.Instructions.size(), 2u);
  EXPECT_EQ(F.Instructions.front().first, Code.VA);
  EXPECT_EQ(F.Instructions.back().first, Code.VA + sbf::kInstructionSize);
}
} // namespace
