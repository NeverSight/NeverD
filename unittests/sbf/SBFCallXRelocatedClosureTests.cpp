//===- SBFCallXRelocatedClosureTests.cpp - Code-address provenance -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks which code addresses the relocated CALLX closure releases: a vtable
/// that only a panic receives stays withheld, and every way it could escape
/// releases it.
///
//===----------------------------------------------------------------------===//

#include "SBFSolanaTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/sbf/analysis/SBFCallXRelocatedClosure.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace neverd::sbf {
namespace {

using test::encode;

// Above every small integer, which would otherwise read as a reference to it.
constexpr va_t kRodata = 0x10000;
constexpr va_t kVTable = kRodata + 8;

enum class Callee { Sink, Returns, Unsupported };

/// An LDDW of a one-method vtable, then a call. The method holds a CALLX.
struct Fixture {
  Callee Call = Callee::Sink;
  /// A syscall between the LDDW and the call.
  std::optional<Syscall> Before;
  /// The sink executes a CALLX before it loops forever.
  bool SinkCallsX = false;
  /// A data word points at the vtable.
  bool DataRefersToVTable = false;
  /// The method word follows a valid vtable header.
  bool ValidHeader = true;
  /// A packed copy of the method address sits at an unaligned offset.
  bool UnalignedCopy = false;
};

/// Proves Text with a vtable whose one method starts at Method.
llvm::Expected<CallXRelocatedClosure>
proveWithVTable(llvm::ArrayRef<test::EncodedInstruction> Text, size_t Method,
                bool DataRefersToVTable = false, bool ValidHeader = true,
                bool UnalignedCopy = false) {
  // A word, then drop glue, size, alignment and the method, then room for an
  // unaligned copy.
  std::array<uint8_t, 56> Rodata{};
  const auto Put = [&](size_t Word, uint64_t Value) {
    llvm::support::endian::write64le(Rodata.data() + 8 * Word, Value);
  };
  Put(0, DataRefersToVTable ? kVTable : 0x1234);
  Put(1, 0);
  Put(2, 8);
  Put(3, ValidHeader ? 8 : 3);
  Put(4, kBytecodeStart + Method * kInstructionSize);
  if (UnalignedCopy)
    llvm::support::endian::write64le(
        Rodata.data() + 41, kBytecodeStart + Method * kInstructionSize);
  auto Image = test::makeImage(Text, Rodata);
  Image.Sections[1].VA = kRodata;
  Image.SBF->RodataVM = {kRodata, Rodata.size()};
  auto Program = analyze(Image);
  if (!Program)
    return Program.takeError();
  return proveCallXRelocatedClosure(*Program);
}

struct Proved {
  CallXRelocatedClosure Proof;
  size_t Sink = 0;
  size_t Method = 0;
};

llvm::Expected<Proved> prove(const Fixture &F) {
  std::vector<test::EncodedInstruction> Text = test::loadImm64(1, kVTable);
  if (F.Before)
    Text.push_back(
        encode(Opcode::CALL_IMM, 0, 0, 0, getSyscallInfo(*F.Before)->Hash));
  const size_t Call = Text.size();
  Text.push_back(encode(Opcode::EXIT));
  Text.push_back(encode(Opcode::EXIT));
  const size_t Sink = Text.size();
  if (F.SinkCallsX)
    Text.push_back(encode(Opcode::CALL_REG, 2));
  Text.push_back(encode(Opcode::JA, 0, 0, -1));
  const size_t Returns = Text.size();
  Text.push_back(encode(Opcode::EXIT));
  const size_t Method = Text.size();
  Text.push_back(encode(Opcode::CALL_REG, 1));
  Text.push_back(encode(Opcode::EXIT));
  const auto Relative = [&](size_t Target) {
    return static_cast<int32_t>(Target) - static_cast<int32_t>(Call) - 1;
  };
  switch (F.Call) {
  case Callee::Sink:
    Text[Call] = encode(Opcode::CALL_IMM, 0, 1, 0, Relative(Sink));
    break;
  case Callee::Returns:
    Text[Call] = encode(Opcode::CALL_IMM, 0, 1, 0, Relative(Returns));
    break;
  case Callee::Unsupported:
    Text[Call] = encode(Opcode::CALL_IMM, 0, 2);
    break;
  }
  auto Proof = proveWithVTable(Text, Method, F.DataRefersToVTable,
                               F.ValidHeader, F.UnalignedCopy);
  if (!Proof)
    return Proof.takeError();
  return Proved{std::move(*Proof), Sink, Method};
}

TEST(SBFCallXRelocatedClosure, WithholdsAVTableOnlyAPanicReceives) {
  for (std::optional<Syscall> Before :
       {std::optional<Syscall>(), std::optional(Syscall::Log)}) {
    SCOPED_TRACE(Before.has_value());
    auto Result = prove({Callee::Sink, Before});
    ASSERT_TRUE(static_cast<bool>(Result))
        << llvm::toString(Result.takeError());
    const CallXRelocatedClosure &Proof = Result->Proof;
    EXPECT_TRUE(Proof.Closed);
    EXPECT_EQ(Proof.VTables, 1u);
    EXPECT_EQ(Proof.LooseCodeWords, 0u);
    EXPECT_EQ(Proof.PanicOnlyMaterializations, std::vector<size_t>{0});
    EXPECT_EQ(Proof.PanicSinks, std::vector<size_t>{Result->Sink});
    EXPECT_TRUE(Proof.ReleasedSlots.empty());
    EXPECT_EQ(Proof.UnreachableSlots, std::vector<size_t>{Result->Method});
  }
}

TEST(SBFCallXRelocatedClosure, CodeAfterANonReturningCallIsAnotherFunction) {
  // The sink ends in a call that never returns, and the next function starts
  // right after it. Neither its CALLX nor the method's is reachable.
  std::vector<test::EncodedInstruction> Text = test::loadImm64(1, kVTable);
  Text.insert(Text.end(),
              {encode(Opcode::CALL_IMM, 0, 1, 0, 1), encode(Opcode::EXIT),
               encode(Opcode::CALL_IMM, 0, 1, 0, 4),
               encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT),
               encode(Opcode::CALL_REG, 1), encode(Opcode::EXIT),
               encode(Opcode::JA, 0, 0, -1)});
  auto Proof = proveWithVTable(Text, 7);
  ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
  EXPECT_TRUE(Proof->Closed);
  EXPECT_EQ(Proof->PanicSinks, (std::vector<size_t>{4, 9}));
  EXPECT_EQ(Proof->PanicOnlyMaterializations, std::vector<size_t>{0});
  EXPECT_TRUE(Proof->ReleasedSlots.empty());
  EXPECT_EQ(Proof->UnreachableSlots, (std::vector<size_t>{5, 7}));
}

TEST(SBFCallXRelocatedClosure, AShapeInsideALargerStaticStaysLoose) {
  // static OPS: [Op; 3] = [{f, 0, 2}, {g, 16, 8}, {h, 0, 2}], loaded at its
  // base. The words from g look like a vtable that nothing refers to by its
  // first word; h must still be released for OPS[2].run.
  std::vector<test::EncodedInstruction> Text = test::loadImm64(1, kRodata);
  Text.push_back(encode(Opcode::EXIT));
  for (int Function = 0; Function < 3; ++Function) {
    Text.push_back(encode(Opcode::CALL_REG, 1));
    Text.push_back(encode(Opcode::EXIT));
  }
  const auto Code = [](size_t Slot) {
    return kBytecodeStart + Slot * kInstructionSize;
  };
  const std::array<uint64_t, 9> Words{Code(3), 0,       2, Code(5), 16,
                                      8,       Code(7), 0, 2};
  std::array<uint8_t, Words.size() * 8> Rodata{};
  for (size_t Word = 0; Word < Words.size(); ++Word)
    llvm::support::endian::write64le(Rodata.data() + 8 * Word, Words[Word]);
  auto Image = test::makeImage(Text, Rodata);
  Image.Sections[1].VA = kRodata;
  Image.SBF->RodataVM = {kRodata, Rodata.size()};
  auto Program = analyze(Image);
  ASSERT_TRUE(static_cast<bool>(Program))
      << llvm::toString(Program.takeError());
  auto Proof = proveCallXRelocatedClosure(*Program);
  ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
  EXPECT_TRUE(Proof->Closed);
  EXPECT_EQ(Proof->VTables, 1u);
  EXPECT_EQ(Proof->UnreferencedVTableShapes, 1u);
  EXPECT_EQ(Proof->ReleasedSlots, (std::vector<size_t>{3, 5, 7}));
  EXPECT_TRUE(Proof->UnreachableSlots.empty());
}

TEST(SBFCallXRelocatedClosure, AMoveImmediateReleasesAVTable) {
  // Only an unreachable LDDW and a reachable move refer to the vtable.
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::MOV64_IMM, 1, 0, 0, static_cast<int32_t>(kVTable)),
      encode(Opcode::EXIT)};
  const auto Load = test::loadImm64(2, kVTable);
  Text.insert(Text.end(), Load.begin(), Load.end());
  Text.insert(Text.end(), {encode(Opcode::EXIT), encode(Opcode::CALL_REG, 1),
                           encode(Opcode::EXIT)});
  auto Proof = proveWithVTable(Text, 5);
  ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
  EXPECT_TRUE(Proof->Closed);
  EXPECT_EQ(Proof->VTables, 1u);
  EXPECT_EQ(Proof->ReleasedSlots, std::vector<size_t>{5});
  EXPECT_TRUE(Proof->UnreachableSlots.empty());
}

TEST(SBFCallXRelocatedClosure, ARecursiveCallReturnsUntilProvenOtherwise) {
  // F calls itself before its CALLX and EXIT, so it may return.
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::CALL_IMM, 0, 1, 0, 1), encode(Opcode::EXIT),
      encode(Opcode::CALL_IMM, 0, 1, 0, -1), encode(Opcode::CALL_REG, 1),
      encode(Opcode::EXIT)};
  auto Proof = proveWithVTable(Text, 4);
  ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
  EXPECT_TRUE(Proof->Closed);
  EXPECT_TRUE(Proof->PanicSinks.empty());
  EXPECT_TRUE(Proof->UnreachableSlots.empty());
}

TEST(SBFCallXRelocatedClosure, ReleasesAVTableThatCanEscape) {
  const std::vector<std::pair<const char *, Fixture>> Escapes{
      {"the callee returns", {Callee::Returns}},
      {"a CPI precedes the panic", {Callee::Sink, Syscall::InvokeSignedRust}},
      {"the panic reaches a CALLX", {Callee::Sink, std::nullopt, true}},
      {"data points at the vtable", {Callee::Sink, std::nullopt, false, true}},
      {"the method word is no vtable entry",
       {Callee::Sink, std::nullopt, false, false, false}},
      {"a packed copy holds the method address",
       {Callee::Sink, std::nullopt, false, false, true, true}}};
  for (const auto &[Name, F] : Escapes) {
    SCOPED_TRACE(Name);
    auto Result = prove(F);
    ASSERT_TRUE(static_cast<bool>(Result))
        << llvm::toString(Result.takeError());
    const CallXRelocatedClosure &Proof = Result->Proof;
    EXPECT_TRUE(Proof.Closed);
    EXPECT_EQ(Proof.ReleasedSlots, std::vector<size_t>{Result->Method});
    EXPECT_TRUE(Proof.UnreachableSlots.empty());
    EXPECT_EQ(Proof.VTables, F.ValidHeader ? 1u : 0u);
    EXPECT_EQ(Proof.LooseCodeWords,
              !F.ValidHeader || F.UnalignedCopy ? 1u : 0u);
  }
}

TEST(SBFCallXRelocatedClosure, UnsupportedCallWithholdsTheProof) {
  auto Result = prove({Callee::Unsupported});
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_FALSE(Result->Proof.Closed);
  EXPECT_TRUE(Result->Proof.UnreachableSlots.empty());
}

TEST(SBFCallXRelocatedClosure, RejectsVersionsWithoutLDDW) {
  auto Image = test::makeImage({encode(Opcode::EXIT)}, {});
  Image.Sections.pop_back();
  Image.SBF->RodataVM = {};
  Image.SBF->Version = Version::V2;
  Image.SBF->ELFFlags = static_cast<uint32_t>(Version::V2);
  Image.SBF->StrictLayout = false;
  auto Program = analyze(Image);
  ASSERT_TRUE(static_cast<bool>(Program))
      << llvm::toString(Program.takeError());
  auto Proof = proveCallXRelocatedClosure(*Program);
  ASSERT_FALSE(static_cast<bool>(Proof));
  EXPECT_NE(llvm::toString(Proof.takeError()).find("retires"),
            std::string::npos);
}

} // namespace
} // namespace neverd::sbf
