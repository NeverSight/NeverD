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

TEST(SBFCallXRelocatedClosure, ChecksReturnedFieldsOnEveryIncomingPath) {
  // The constructor copies its argument into the second word of the
  // returned object. The caller dispatches only for tag 1.
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::MOV64_IMM, 1, 0, 0, 7), // 0: non-dispatch tag
      encode(Opcode::CALL_IMM, 0, 1, 0, 7),  // 1: call 9
      encode(Opcode::MOV64_REG, 7, 0),       // 2: alias the result
      encode(Opcode::LD_DW_REG, 3, 7, 8),    // 3: load its field
      encode(Opcode::AND64_IMM, 3, 0, 0, 3), // 4
      encode(Opcode::JNE64_IMM, 3, 0, 2, 1), // 5: skip dispatch
      encode(Opcode::LD_DW_REG, 2, 7, 16),   // 6
      encode(Opcode::CALL_REG, 2),           // 7
      encode(Opcode::EXIT),                  // 8
      encode(Opcode::MOV64_REG, 6, 1),       // 9
      encode(Opcode::CALL_IMM, 0, 1, 0, 5),  // 10: call 16
      encode(Opcode::JNE64_IMM, 0, 0, 1, 0), // 11: only normal path
      encode(Opcode::JA, 0, 0, -1),          // 12: no return
      encode(Opcode::ST_DW_REG, 0, 6, 8),    // 13
      encode(Opcode::ST_B_IMM, 0, 0, 0, 0),  // 14: disjoint
      encode(Opcode::EXIT),                  // 15
      encode(Opcode::MOV64_REG, 0, 2),       // 16
      encode(Opcode::EXIT)};                 // 17
  auto Check = [&](bool Excluded) {
    auto Proof = proveWithVTable(Text, 8);
    ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
    ASSERT_TRUE(Proof->Closed);
    EXPECT_EQ(Proof->UnreachableSlots,
              Excluded ? std::vector<size_t>{7} : std::vector<size_t>{});
  };
  Check(true);
  Text[0] = encode(Opcode::MOV64_IMM, 1, 0, 0, 5);
  Check(false);
  Text[0] = encode(Opcode::MOV64_IMM, 1, 0, 0, 7);
  Text[14] = encode(Opcode::ST_B_IMM, 0, 0, 8, 1);
  Check(false); // A partial overwrite can change the tag.
  Text[14] = encode(Opcode::ST_B_IMM, 4, 0, 0, 1);
  Check(false); // An unknown destination might alias the object.
  Text[14] = encode(Opcode::ST_B_IMM, 0, 0, 0, 0);
  Text[12] = encode(Opcode::EXIT);
  Check(false); // An alternate normal return did not initialize the field.
  Text[12] = encode(Opcode::JA, 0, 0, -1);
  Text[2] = encode(Opcode::MOV32_REG, 7, 0);
  Check(false); // A truncated pointer need not identify the object.
}

TEST(SBFCallXRelocatedClosure, TracksNarrowTagsAndAlternativeSuffixes) {
  // Two incoming paths: the low byte of a wider store, and an unknown
  // value shifted out of the mask. Both must contradict the dispatch.
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::JEQ64_IMM, 3, 0, 6, 0),   // 0
      encode(Opcode::MOV64_IMM, 1, 0, 0, 258), // 1
      encode(Opcode::MOV64_IMM, 2, 0, 0, 0),   // 2
      encode(Opcode::CALL_IMM, 0, 1, 0, 11),   // 3: call 15
      encode(Opcode::LD_B_REG, 3, 0, 8),       // 4
      encode(Opcode::JNE64_IMM, 3, 0, 8, 1),   // 5
      encode(Opcode::JA, 0, 0, 5),             // 6
      encode(Opcode::CALL_IMM, 0, 1, 0, 9),    // 7: call 17
      encode(Opcode::LSH64_IMM, 0, 0, 0, 8),   // 8
      encode(Opcode::MOV64_REG, 3, 0),         // 9
      encode(Opcode::AND64_IMM, 3, 0, 0, 1),   // 10
      encode(Opcode::JEQ64_IMM, 3, 0, 2, 0),   // 11
      encode(Opcode::LD_DW_REG, 2, 7, 16),     // 12
      encode(Opcode::CALL_REG, 2),             // 13
      encode(Opcode::EXIT),                    // 14
      encode(Opcode::ST_DW_REG, 0, 1, 8),      // 15
      encode(Opcode::EXIT),                    // 16
      encode(Opcode::EXIT)};                   // 17
  auto Check = [&](bool Excluded) {
    auto Proof = proveWithVTable(Text, 14);
    ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
    ASSERT_TRUE(Proof->Closed);
    EXPECT_EQ(Proof->UnreachableSlots,
              Excluded ? std::vector<size_t>{13} : std::vector<size_t>{});
  };
  Check(true);
  Text[1] = encode(Opcode::MOV64_IMM, 1, 0, 0, 257);
  Check(false);
  Text[1] = encode(Opcode::MOV64_IMM, 1, 0, 0, 258);
  Text[10] = encode(Opcode::AND64_IMM, 3, 0, 0, 256);
  Check(false);
  Text[10] = encode(Opcode::AND64_IMM, 3, 0, 0, 1);
  Text[0] = encode(Opcode::JEQ64_IMM, 3, 0, 2, 0);
  Check(false); // Bypass the argument definition.
}

TEST(SBFCallXRelocatedClosure, ProvesSeparationBeforeFollowingASpill) {
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::MOV64_IMM, 1, 0, 0, 7),  // 0
      encode(Opcode::CALL_IMM, 0, 1, 0, 6),   // 1: call 8
      encode(Opcode::ST_DW_REG, 10, 0, -8),   // 2
      encode(Opcode::MOV64_REG, 1, 10),       // 3
      encode(Opcode::ADD64_IMM, 1, 0, 0, -8), // 4
      encode(Opcode::CALL_IMM, 0, 1, 0, 6),   // 5: call 12
      encode(Opcode::MOV64_IMM, 1, 0, 0, 0),  // 6
      encode(Opcode::EXIT),                   // 7
      encode(Opcode::MOV64_REG, 6, 1),        // 8
      encode(Opcode::CALL_IMM, 0, 1, 0, 8),   // 9: call 18
      encode(Opcode::ST_DW_REG, 0, 6, 8),     // 10
      encode(Opcode::EXIT),                   // 11
      encode(Opcode::MOV64_REG, 6, 1),        // 12
      encode(Opcode::LD_DW_REG, 1, 6, 0),     // 13
      encode(Opcode::LD_DW_REG, 3, 1, 8),     // 14
      encode(Opcode::JNE64_IMM, 3, 0, 1, 1),  // 15
      encode(Opcode::CALL_REG, 2),            // 16
      encode(Opcode::EXIT),                   // 17
      encode(Opcode::CALL_IMM, 0, 1, 0, 1),   // 18: call 20
      encode(Opcode::EXIT)};                  // 19
  auto Heap = test::loadImm64(2, kHeapStart);
  Text.insert(Text.end(), Heap.begin(), Heap.end());
  Text.push_back(encode(Opcode::MOV64_IMM, 0, 0, 0, 0)); // 22
  Text.push_back(encode(Opcode::JGT64_REG, 2, 1, 1));    // 23
  Text.push_back(encode(Opcode::MOV64_REG, 0, 1));       // 24
  Text.push_back(encode(Opcode::EXIT));                  // 25
  auto Check = [&](bool Excluded, size_t Method = 7) {
    auto Proof = proveWithVTable(Text, Method, true);
    ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
    ASSERT_TRUE(Proof->Closed);
    if (Method == 12) {
      ASSERT_EQ(Proof->PendingGuards.size(), 1u);
      EXPECT_EQ(Proof->PendingGuards.front().Slot, 16u);
      EXPECT_EQ(Proof->PendingGuards.front().IndirectEntries,
                std::vector<size_t>{12});
    } else {
      EXPECT_TRUE(Proof->PendingGuards.empty());
    }
    EXPECT_EQ(Proof->UnreachableSlots,
              Excluded ? std::vector<size_t>{16} : std::vector<size_t>{});
  };
  Check(true);
  Check(false, 12); // An indirect caller need not pass the spill.
  Text[6] = encode(Opcode::CALL_IMM, 0, 1, 0, 5);
  Check(false); // Another direct caller passes an unknown argument.
  Text[6] = encode(Opcode::MOV64_IMM, 1, 0, 0, 0);
  Text[4] = encode(Opcode::ADD64_IMM, 1, 0, 0, -16);
  Check(false); // The forwarded address is not the stored pointer.
  Text[4] = encode(Opcode::ADD64_IMM, 1, 0, 0, -8);
  Text[23] = encode(Opcode::JGT64_REG, 2, 1, 0);
  Check(false); // Both outcomes reach the copy, so it has no lower bound.
  Text[23] = encode(Opcode::JGT64_REG, 2, 1, 1);
  Text[22] = encode(Opcode::MOV64_REG, 0, 4);
  Check(false); // Another exit can return an address in the caller frame.
}

TEST(SBFCallXRelocatedClosure, ChecksBothArmsOfAnOutputParameter) {
  // write_result(&pair) either writes a zero tag, or writes a nonzero
  // tag and a pointer to a returned object. Its payload must be checked
  // separately from the tag on the success arm.
  std::vector<test::EncodedInstruction> Text{
      encode(Opcode::MOV64_REG, 1, 10),        // 0
      encode(Opcode::ADD64_IMM, 1, 0, 0, -16), // 1
      encode(Opcode::CALL_IMM, 0, 1, 0, 7),    // 2: call 10
      encode(Opcode::LD_B_REG, 2, 10, -16),    // 3
      encode(Opcode::JEQ64_IMM, 2, 0, 4, 0),   // 4
      encode(Opcode::LD_DW_REG, 1, 10, -8),    // 5
      encode(Opcode::LD_DW_REG, 2, 1, 8),      // 6
      encode(Opcode::JNE64_IMM, 2, 0, 1, 1),   // 7
      encode(Opcode::CALL_REG, 2),             // 8
      encode(Opcode::EXIT),                    // 9
      encode(Opcode::MOV64_REG, 6, 1),         // 10
      encode(Opcode::JEQ64_IMM, 3, 0, 2, 0),   // 11
      encode(Opcode::MOV64_IMM, 1, 0, 0, 0),   // 12
      encode(Opcode::JA, 0, 0, 4),             // 13
      encode(Opcode::MOV64_IMM, 1, 0, 0, 3),   // 14
      encode(Opcode::CALL_IMM, 0, 1, 0, 4),    // 15: call 20
      encode(Opcode::ST_DW_REG, 6, 0, 8),      // 16
      encode(Opcode::MOV64_IMM, 1, 0, 0, 1),   // 17
      encode(Opcode::ST_B_REG, 6, 1, 0),       // 18
      encode(Opcode::EXIT),                    // 19
      encode(Opcode::CALL_IMM, 0, 1, 0, 1),    // 20: forward to 22
      encode(Opcode::EXIT)};                   // 21
  auto Heap = test::loadImm64(0, kHeapStart);
  Text.insert(Text.end(), Heap.begin(), Heap.end());
  Text.push_back(encode(Opcode::ST_DW_REG, 0, 1, 8));
  Text.push_back(encode(Opcode::EXIT));
  auto Check = [&](bool Excluded) {
    auto Proof = proveWithVTable(Text, 9);
    ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
    ASSERT_TRUE(Proof->Closed);
    EXPECT_EQ(Proof->UnreachableSlots,
              Excluded ? std::vector<size_t>{8} : std::vector<size_t>{});
  };
  Check(true);
  Text[14] = encode(Opcode::MOV64_IMM, 1, 0, 0, 1);
  Check(false);
  Text[14] = encode(Opcode::MOV64_IMM, 1, 0, 0, 3);
  Text[12] = encode(Opcode::MOV64_IMM, 1, 0, 0, 1);
  Check(false); // The other arm now reaches the dispatch with no pointer.
  Text[12] = encode(Opcode::MOV64_IMM, 1, 0, 0, 0);
  Text[16] = encode(Opcode::ST_W_REG, 6, 0, 8);
  Check(false);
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
