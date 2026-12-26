//===- SBFCallXQualificationTests.cpp - Conditional dispatch ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exercise conditional CALLX proofs and their failure cases with small
/// SBF images independent of any corpus names, slots or traces.
///
//===----------------------------------------------------------------------===//

#include "SBFSolanaTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/sbf/analysis/SBFCallXPath.h"
#include "neverd/sbf/analysis/SBFCallXQualification.h"
#include "neverd/sbf/analysis/SBFDataflow.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::sbf {
namespace {

using test::encode;
using Text = std::vector<test::EncodedInstruction>;

static void check(const Text &Code, size_t Site, CallXProofKind Expected,
                  const CallXQualificationOptions &Options = {},
                  llvm::ArrayRef<uint8_t> Data = {},
                  std::optional<size_t> Target = std::nullopt,
                  llvm::ArrayRef<size_t> Witness = {},
                  llvm::ArrayRef<std::pair<size_t, unsigned>> Visits = {}) {
  SCOPED_TRACE(Site);
  auto Image = test::makeImage(Code, Data);
  if (!Data.empty()) {
    Image.Sections[1].VA = 0x19280;
    Image.SBF->RodataVM = {0x19280, Data.size()};
  }
  AnalyzeOptions Opts;
  Opts.StopAfter = AnalysisStage::MedIR;
  auto P = analyze(Image, Opts);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  auto Q = qualifyCallX(*P, Options);
  ASSERT_TRUE(bool(Q)) << llvm::toString(Q.takeError());
  auto It =
      llvm::find_if(Q->Sites, [=](const auto &R) { return R.Slot == Site; });
  ASSERT_NE(It, Q->Sites.end());
  EXPECT_EQ(It->Kind, Expected);
  EXPECT_EQ(It->TargetSlot, Target);
  if (!Witness.empty())
    EXPECT_EQ(llvm::ArrayRef<size_t>(It->Witness), Witness);
  for (auto [Slot, Count] : Visits)
    EXPECT_EQ(llvm::count(It->Witness, Slot), Count) << Slot;
}

TEST(SBFCallXQualification, ReserveRequiresEveryGuardAndCaller) {
  Text Code{encode(Opcode::LD_DW_REG, 4, 1, 16), // growth
            encode(Opcode::JGE64_REG, 4, 2, 1),
            encode(Opcode::CALL_IMM, 0, 1, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 6, 1, 24), // items
            encode(Opcode::MOV64_REG, 7, 6),
            encode(Opcode::ADD64_REG, 7, 2),
            encode(Opcode::JLT64_REG, 7, 6, 8), // carry
            encode(Opcode::LD_DW_REG, 2, 1, 8), // bucket mask
            encode(Opcode::JLT64_IMM, 2, 0, 3, 8),
            encode(Opcode::ADD64_IMM, 2, 0, 0, 1),
            encode(Opcode::RSH64_IMM, 2, 0, 0, 3),
            encode(Opcode::MUL64_IMM, 2, 0, 0, 7),
            encode(Opcode::RSH64_IMM, 2, 0, 0, 1),
            encode(Opcode::JGT64_REG, 7, 2, 1),
            encode(Opcode::CALL_IMM, 0, 1, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::ST_DW_REG, 10, 3, -16),
            encode(Opcode::LD_DW_REG, 4, 10, -16),
            encode(Opcode::CALL_REG, 4),
            encode(Opcode::EXIT)};
  check(Code, 19, CallXProofKind::ReserveGuard);
  CallXQualificationOptions Options;
  Options.ValidTableHeaders = false;
  check(Code, 19, CallXProofKind::Unresolved, Options);
  Options.ValidTableHeaders = true;
  Options.PrivateFrames = false;
  check(Code, 19, CallXProofKind::Unresolved, Options);
  auto Partial = Code;
  Partial[0] = encode(Opcode::LD_B_REG, 4, 1, 16);
  check(Partial, 19, CallXProofKind::Unresolved);
  for (size_t Slot : {0u, 1u, 4u, 7u, 9u, 12u, 14u}) {
    SCOPED_TRACE(Slot);
    auto Broken = Code;
    Broken[Slot] = encode(Opcode::MOV64_IMM, 5);
    check(Broken, 19, CallXProofKind::Unresolved);
  }
  Code[3] = encode(Opcode::CALL_IMM, 0, 1, 0, 13);
  check(Code, 19, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, BorrowNeedsAdapterAndEveryRelease) {
  std::array<uint8_t, 48> Data{};
  const auto Address = [](size_t S) {
    return kBytecodeStart + S * kInstructionSize;
  };
  llvm::support::endian::write64le(Data.data(), Address(19));
  llvm::support::endian::write64le(Data.data() + 8, 8);
  llvm::support::endian::write64le(Data.data() + 16, 8);
  llvm::support::endian::write64le(Data.data() + 24, Address(21));
  Text Code = test::loadImm64(4, 0x19280);
  llvm::append_range(Code, Text{encode(Opcode::CALL_IMM, 0, 1, 0, 0),
                                encode(Opcode::ST_DW_REG, 10, 4, -40),
                                encode(Opcode::ST_DW_REG, 10, 3, -48),
                                encode(Opcode::MOV64_REG, 1, 10),
                                encode(Opcode::ADD64_IMM, 1, 0, 0, -48),
                                encode(Opcode::ST_DW_REG, 10, 1, -16)});
  llvm::append_range(Code, test::loadImm64(1, Address(13)));
  llvm::append_range(
      Code, Text{encode(Opcode::ST_DW_REG, 10, 1, -8),
                 encode(Opcode::CALL_IMM, 0, 1, 0, 10), // diverging formatter
                 encode(Opcode::EXIT), encode(Opcode::LD_DW_REG, 3, 1),
                 encode(Opcode::LD_DW_REG, 1, 1, 8),
                 encode(Opcode::LD_DW_REG, 4, 1, 24),
                 encode(Opcode::MOV64_REG, 1, 3), encode(Opcode::CALL_REG, 4),
                 encode(Opcode::EXIT), encode(Opcode::CALL_REG, 2), // drop
                 encode(Opcode::EXIT),
                 encode(Opcode::EXIT), // method
                 encode(Opcode::CALL_REG, 3), encode(Opcode::JA, 0, 0, -1)});
  check(Code, 19, CallXProofKind::BorrowedDispatch, {}, Data);
  CallXQualificationOptions Options;
  Options.BorrowedFormatting = false;
  check(Code, 19, CallXProofKind::Unresolved, Options, Data);
  auto Wrong = Code;
  Wrong[15] = encode(Opcode::LD_DW_REG, 4, 1, 0);
  check(Wrong, 19, CallXProofKind::Unresolved, {}, Data);
  // One valid adapter does not justify suppressing an unaccounted
  // second use of the same pair. Relocate the original targets too.
  auto Shared = Code;
  Shared.insert(Shared.begin() + 8, encode(Opcode::ST_DW_REG, 10, 1, -32));
  llvm::copy(test::loadImm64(1, Address(14)), Shared.begin() + 9);
  auto SharedData = Data;
  llvm::support::endian::write64le(SharedData.data(), Address(20));
  llvm::support::endian::write64le(SharedData.data() + 24, Address(22));
  check(Shared, 20, CallXProofKind::Unresolved, {}, SharedData);
  // A second (unaligned) source reopens indirect entry to the drop.
  llvm::support::endian::write64le(Data.data() + 33, Address(19));
  check(Code, 19, CallXProofKind::Unresolved, {}, Data);
}

static auto table(size_t Drop, size_t Method) {
  std::array<uint8_t, 32> Data{};
  const auto put = [&](unsigned Word, uint64_t Value) {
    llvm::support::endian::write64le(Data.data() + Word * 8, Value);
  };
  put(0, kBytecodeStart + Drop * kInstructionSize);
  put(1, 8);
  put(2, 8);
  put(3, kBytecodeStart + Method * kInstructionSize);
  return Data;
}

TEST(SBFCallXQualification, PrivateSpillIsNotAnArbitraryScratchSnapshot) {
  Text Code = test::loadImm64(5, kBytecodeStart + 8 * kInstructionSize);
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 10, 5, -80),
                                encode(Opcode::CALL_REG, 1),
                                encode(Opcode::MOV64_REG, 1, 6),
                                encode(Opcode::LD_DW_REG, 3, 10, -80),
                                encode(Opcode::CALL_REG, 3),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  check(Code, 6, CallXProofKind::SelectedRoute, {}, {}, 8);
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 6, CallXProofKind::Unresolved, O);
  // A known partial overwrite must not be skipped by a privacy premise.
  Code[4] = encode(Opcode::ST_B_REG, 10, 7, -77);
  check(Code, 6, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, BalancedOutArgumentResolvesTheLoadedMethod) {
  Text Code{encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -56),
            encode(Opcode::CALL_IMM, 0, 1, 0, 4),
            encode(Opcode::LD_DW_REG, 2, 10, -48),
            encode(Opcode::LD_DW_REG, 3, 2, 24),
            encode(Opcode::CALL_REG, 3),
            encode(Opcode::EXIT)};
  llvm::append_range(Code, test::loadImm64(3, 0x19280));
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 1, 3, 8),
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT)});
  auto Data = table(11, 12);
  check(Code, 5, CallXProofKind::SelectedRoute, {}, Data, 12);
  // The very same table word points elsewhere after relocation.
  check(Code, 5, CallXProofKind::SelectedRoute, {}, table(12, 11), 11);
  Code[9] = encode(Opcode::ST_DW_REG, 1, 3, 0);
  check(Code, 5, CallXProofKind::Unresolved, {}, Data);
}

static Text taggedConstructor() {
  Text Code{
      encode(Opcode::CALL_IMM, 0, 1, 0, 5), encode(Opcode::MOV64_REG, 7, 0),
      encode(Opcode::LD_DW_REG, 3, 7, 7),   encode(Opcode::LD_DW_REG, 2, 3, 0),
      encode(Opcode::CALL_REG, 2),          encode(Opcode::EXIT)};
  llvm::append_range(Code, test::loadImm64(3, 0x19280)); // 6
  llvm::append_range(
      Code, Text{encode(Opcode::CALL_IMM, 0, 1, 0, 1), encode(Opcode::EXIT),
                 encode(Opcode::MOV64_REG, 7, 3), // 10
                 encode(Opcode::MOV64_IMM, 1, 0, 0, 24),
                 encode(Opcode::MOV64_IMM, 2, 0, 0, 8),
                 encode(Opcode::CALL_IMM, 0, 1, 0, 4),
                 encode(Opcode::ST_DW_REG, 0, 7, 8),
                 encode(Opcode::ADD64_IMM, 0, 0, 0, 1), encode(Opcode::EXIT),
                 encode(Opcode::EXIT)});                    // drop
  llvm::append_range(Code, test::loadImm64(3, kHeapStart)); // 18
  llvm::append_range(Code, Text{encode(Opcode::LD_DW_REG, 0, 3),
                                encode(Opcode::SUB64_REG, 0, 1),
                                encode(Opcode::ST_DW_REG, 3, 0),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  return Code;
}

TEST(SBFCallXQualification, CommittedAllocationReturnsTaggedBox) {
  Text Code = taggedConstructor();
  auto Data = table(17, 24);
  check(Code, 4, CallXProofKind::SelectedRoute, {}, Data, 17);
  CallXQualificationOptions O;
  O.FreshAllocations = false;
  check(Code, 4, CallXProofKind::Unresolved, O, Data);
  auto Broken = Code;
  Broken[22] = encode(Opcode::MOV64_REG, 0, 0);
  check(Broken, 4, CallXProofKind::Unresolved, {}, Data);
  Code[14] = encode(Opcode::ST_DW_REG, 0, 7, 16);
  check(Code, 4, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, PreferTheGuardedTaggedResultAtAJoin) {
  // The shorter constructor is selected only for other input lengths.
  // The continuation checks the original length in a caller spill.
  Text Code{encode(Opcode::ST_DW_REG, 10, 5, -80),
            encode(Opcode::JEQ64_IMM, 5, 0, 4, 17), // -> 6
            encode(Opcode::JEQ64_IMM, 5, 0, 3, 18),
            encode(Opcode::CALL_IMM, 0, 1, 0, 11), // -> 15
            encode(Opcode::JA, 0, 0, 2),
            encode(Opcode::EXIT),
            encode(Opcode::CALL_IMM, 0, 1, 0, 12), // -> 19
            encode(Opcode::MOV64_REG, 7, 0),
            encode(Opcode::LD_DW_REG, 1, 10, -80),
            encode(Opcode::JEQ64_IMM, 1, 0, 1, 17),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 3, 7, 7),
            encode(Opcode::LD_DW_REG, 2, 3),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT)};
  llvm::append_range(Code, test::loadImm64(3, 0x19280));
  Code.push_back(encode(Opcode::CALL_IMM, 0, 1, 0, 6)); // -> 24
  Code.push_back(encode(Opcode::EXIT));
  llvm::append_range(Code, test::loadImm64(3, 0x192a0));
  Code.push_back(encode(Opcode::MOV64_REG, 5, 3));
  Code.push_back(encode(Opcode::CALL_IMM, 0, 1, 0, 1)); // -> 24
  Code.push_back(encode(Opcode::EXIT));
  const auto Box = taggedConstructor();
  llvm::append_range(Code, llvm::ArrayRef(Box).drop_front(10));
  llvm::SmallVector<uint8_t, 64> Data;
  llvm::append_range(Data, table(31, 38));
  llvm::append_range(Data, table(38, 31));
  check(Code, 13, CallXProofKind::SelectedRoute, {}, Data, 38,
        {0,  1,  6,  19, 21, 22, 24, 25, 26, 27, 32, 34, 35,
         36, 37, 28, 29, 30, 23, 7,  8,  9,  11, 12, 13});

  // Neither a different frame word nor a different length should
  // promote this constructor. A missing allocation is not a proof.
  auto Other = Code;
  Other[8] = encode(Opcode::LD_DW_REG, 1, 10, -72);
  check(Other, 13, CallXProofKind::SelectedRoute, {}, Data, 31);
  Other = Code;
  Other[9] = encode(Opcode::JEQ64_IMM, 1, 0, 1, 16);
  check(Other, 13, CallXProofKind::SelectedRoute, {}, Data, 31);
  Other = Code;
  Other[0] = encode(Opcode::ST_DW_REG, 10, 4, -80);
  check(Other, 13, CallXProofKind::SelectedRoute, {}, Data, 31);

  // An overlapping store in the caller invalidates the saved scalar.
  // Read the object through r0 directly; moving it to r7 is unnecessary.
  Other = Code;
  Other[7] = encode(Opcode::ST_B_REG, 10, 6, -75);
  Other[11] = encode(Opcode::LD_DW_REG, 3, 0, 7);
  check(Other, 13, CallXProofKind::SelectedRoute, {}, Data, 31);

  // Different register, constant and displacement; the chosen producer
  // still depends on precisely the value reloaded at the join.
  Other = Code;
  Other[0] = encode(Opcode::ST_DW_REG, 10, 4, -56);
  Other[1] = encode(Opcode::JEQ64_IMM, 4, 0, 4, 23);
  Other[8] = encode(Opcode::LD_DW_REG, 1, 10, -56);
  Other[9] = encode(Opcode::JEQ64_IMM, 1, 0, 1, 23);
  check(Other, 13, CallXProofKind::SelectedRoute, {}, Data, 38);

  // The caller saves another argument before its test. Distinct full
  // frame coordinates do not alias, but a byte written inside the
  // saved argument, even at a different displacement, kills its value.
  Other = Code;
  Other.insert(Other.begin() + 1, encode(Opcode::ST_DW_REG, 10, 4, -72));
  llvm::SmallVector<uint8_t, 64> Shifted;
  llvm::append_range(Shifted, table(32, 39));
  llvm::append_range(Shifted, table(39, 32));
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39);
  Other[1] = encode(Opcode::ST_B_REG, 10, 4, -77);
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 32);

  // Store through a displaced frame-pointer copy. Equal immediates do
  // not relate two different effective addresses.
  Other = Code;
  Other[0] = encode(Opcode::ST_DW_REG, 6, 5, -16);
  Other.insert(Other.begin(), {encode(Opcode::MOV64_REG, 6, 10),
                               encode(Opcode::ADD64_IMM, 6, 0, 0, -64)});
  Shifted.clear();
  llvm::append_range(Shifted, table(33, 40));
  llvm::append_range(Shifted, table(40, 33));
  check(Other, 15, CallXProofKind::SelectedRoute, {}, Shifted, 40);
  Other[1] = encode(Opcode::ADD64_IMM, 6, 0, 0, -56);
  check(Other, 15, CallXProofKind::SelectedRoute, {}, Shifted, 33);

  // The guarded constructor alone calls a helper with two paths to its
  // return. Skipping it is not a proof that the caller's word survived.
  // Replaying one complete normal return permits a store in its own frame.
  Other = Code;
  const size_t Constructor = Other.size();
  Other[22] = encode(Opcode::CALL_IMM, 0, 1, 0, Constructor - 23);
  const size_t Helper = Constructor + 8;
  Other.push_back(Code[24]); // retain the original table argument
  Other.push_back(
      encode(Opcode::CALL_IMM, 0, 1, 0, Helper - (Constructor + 2)));
  Other.push_back(Code[25]);
  Other.push_back(Code[26]);
  Other.push_back(encode(Opcode::CALL_IMM, 0, 1, 0, 32 - int(Constructor + 5)));
  llvm::append_range(Other, llvm::ArrayRef(Code).slice(28, 3));
  llvm::append_range(Other, Text{encode(Opcode::JEQ64_IMM, 4, 0, 1, 23),
                                 encode(Opcode::MOV64_REG, 5, 4),
                                 encode(Opcode::ST_B_IMM, 10, 0, -75, 2),
                                 encode(Opcode::EXIT)});
  Other.insert(Other.begin(), encode(Opcode::MOV64_REG, 6, 10));
  Shifted.clear();
  llvm::append_range(Shifted, table(32, 39));
  llvm::append_range(Shifted, table(39, 32));
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39);
  // The shorter edge to the return contradicts the table address in r7.
  // Use the longer returning arm, and check the writes on that arm too.
  auto Longer = Other;
  Longer[Helper + 1] = encode(Opcode::JEQ64_IMM, 7, 0, 1, 0);
  check(Longer, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39);
  Longer[Helper + 2] = encode(Opcode::ST_B_IMM, 6, 0, -75, 2);
  check(Longer, 14, CallXProofKind::SelectedRoute, {}, Shifted, 32);

  // Two guarded calls use the same bump allocator. Keep the empty cursor
  // for the first call; prefer reusing it only after the earlier commit.
  auto Repeated = Other;
  const size_t Bump = Repeated.size();
  Repeated[Helper + 1] =
      encode(Opcode::CALL_IMM, 0, 1, 0, int(Bump - Helper - 2));
  Repeated[Helper + 2] =
      encode(Opcode::CALL_IMM, 0, 1, 0, int(Bump - Helper - 3));
  llvm::append_range(Repeated, test::loadImm64(3, kHeapStart));
  Repeated.push_back(encode(Opcode::LD_DW_REG, 2, 3));
  llvm::append_range(Repeated, test::loadImm64(0, kHeapStart + 1024));
  llvm::append_range(Repeated, Text{encode(Opcode::JEQ64_IMM, 2, 0, 1),
                                    encode(Opcode::MOV64_REG, 0, 2),
                                    encode(Opcode::SUB64_IMM, 0, 0, 0, 8),
                                    encode(Opcode::ST_DW_REG, 3, 0),
                                    encode(Opcode::EXIT)});
  check(Repeated, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39, {},
        {{Bump + 6, 1}, {Bump + 8, 2}});
  // Two certified stores in one activation cannot justify changing the
  // cursor check at that activation's entry: both commits follow the test.
  auto Loop = Repeated;
  Loop[Helper + 1] = encode(Opcode::MOV64_IMM, 4, 0, 0, 2);
  Loop[Bump + 9] = encode(Opcode::SUB64_IMM, 4, 0, 0, 1);
  Loop.push_back(encode(Opcode::JNE64_IMM, 4, 0, -3));
  Loop.push_back(encode(Opcode::EXIT));
  check(Loop, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39, {},
        {{Bump + 6, 0}, {Bump + 8, 2}});

  // A different header word is not initialized by the previous commit.
  Repeated[Bump + 2] = encode(Opcode::LD_DW_REG, 2, 3, 8);
  check(Repeated, 14, CallXProofKind::SelectedRoute, {}, Shifted, 39, {},
        {{Bump + 6, 0}, {Bump + 8, 2}});

  // Same store through the root frame, unproved nested call, and a body
  // with no normal return. None can establish the guarded constructor.
  Other[Helper + 3] = encode(Opcode::ST_B_IMM, 6, 0, -75, 2);
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 32);
  Other[Helper + 3] = encode(Opcode::CALL_REG, 4);
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 32);
  Other[Helper + 1] = encode(Opcode::JA, 0, 0, -1);
  check(Other, 14, CallXProofKind::SelectedRoute, {}, Shifted, 32);

  CallXQualificationOptions Options;
  Options.PrivateFrames = false;
  check(Code, 13, CallXProofKind::SelectedRoute, Options, Data, 31);
  Options.PrivateFrames = true;
  Options.FreshAllocations = false;
  check(Code, 13, CallXProofKind::Unresolved, Options, Data);
}

TEST(SBFCallXQualification, BorrowedWriterTracksActualPairAndSlot) {
  // fmt::Argument { data, callback } and the writer are distinct pairs.
  Text Code = test::loadImm64(5, kBytecodeStart + 16 * kInstructionSize);
  llvm::append_range(Code,
                     Text{encode(Opcode::ST_DW_REG, 10, 5, -8), // 2: callback
                          encode(Opcode::ST_DW_REG, 10, 1, -16)});
  llvm::append_range(Code, test::loadImm64(2, 0x19280)); // 4: writer vtable
  llvm::append_range(
      Code,
      Text{encode(Opcode::CALL_IMM, 0, 1, 0, 1), encode(Opcode::EXIT),
           encode(Opcode::ST_DW_REG, 10, 2, -24), // 8
           encode(Opcode::ST_DW_REG, 10, 1, -32),
           encode(Opcode::LD_DW_REG, 1, 3, 0),
           encode(Opcode::LD_DW_REG, 4, 3, 8), encode(Opcode::MOV64_REG, 2, 10),
           encode(Opcode::ADD64_IMM, 2, 0, 0, -64), encode(Opcode::CALL_REG, 4),
           encode(Opcode::EXIT),
           encode(Opcode::LD_DW_REG, 1, 2, 32), // 16: callback
           encode(Opcode::LD_DW_REG, 3, 2, 40),
           encode(Opcode::LD_DW_REG, 4, 3, 24),
           encode(Opcode::ST_DW_REG, 10, 4, -72),
           encode(Opcode::LD_DW_REG, 5, 10, -72), encode(Opcode::CALL_REG, 5),
           encode(Opcode::EXIT), encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(23, 24);
  check(Code, 21, CallXProofKind::FormatterBinding, {}, Data, 24);
  CallXQualificationOptions O;
  O.BorrowedFormatting = false;
  check(Code, 21, CallXProofKind::Unresolved, O, Data);
  for (auto Index : {2u, 3u, 8u, 9u, 10u, 11u, 13u, 17u, 18u, 19u, 20u}) {
    SCOPED_TRACE(Index);
    auto Broken = Code;
    Broken[Index] = encode(Opcode::MOV64_IMM, 0);
    check(Broken, 21, CallXProofKind::Unresolved, {}, Data);
  }
}

// The first caller installs the writer. Its record and the second
// caller's record enter the same dispatcher with different selectors.
static Text writerCallers(size_t First) {
  Text Code{encode(Opcode::JEQ64_IMM, 6, 0, 11)};
  llvm::append_range(
      Code, test::loadImm64(5, kBytecodeStart + First * kInstructionSize));
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 10, 5, -8),
                                encode(Opcode::ST_DW_REG, 10, 1, -16),
                                encode(Opcode::ST_DW_IMM, 10, 0, -24, 0),
                                encode(Opcode::MOV64_REG, 3, 10),
                                encode(Opcode::ADD64_IMM, 3, 0, 0, -24)});
  llvm::append_range(Code, test::loadImm64(2, 0x19280));
  llvm::append_range(Code,
                     Text{encode(Opcode::CALL_IMM, 0, 1, 0, 10), // 10 -> 21
                          encode(Opcode::EXIT)});
  llvm::append_range(
      Code,
      test::loadImm64(5, kBytecodeStart + (First + 1) * kInstructionSize));
  llvm::append_range(Code,
                     Text{encode(Opcode::ST_DW_REG, 10, 5, -8),
                          encode(Opcode::ST_DW_REG, 10, 1, -16),
                          encode(Opcode::ST_DW_IMM, 10, 0, -24, 1),
                          encode(Opcode::MOV64_REG, 3, 10),
                          encode(Opcode::ADD64_IMM, 3, 0, 0, -24),
                          encode(Opcode::CALL_IMM, 0, 1, 0, 1), // 19 -> 21
                          encode(Opcode::EXIT),
                          encode(Opcode::ST_DW_REG, 10, 2, -24), // 21
                          encode(Opcode::ST_DW_REG, 10, 1, -32),
                          encode(Opcode::LD_DW_REG, 6, 3)});
  return Code;
}

TEST(SBFCallXQualification, PreferARecordThatReachesTheWriterArm) {
  auto Code = writerCallers(32);
  llvm::append_range(Code, Text{encode(Opcode::JEQ64_IMM, 6, 0, 6, 0),
                                encode(Opcode::LD_DW_REG, 1, 3, 8),
                                encode(Opcode::LD_DW_REG, 4, 3, 16),
                                encode(Opcode::MOV64_REG, 2, 10),
                                encode(Opcode::ADD64_IMM, 2, 0, 0, -64),
                                encode(Opcode::CALL_REG, 4), // 29
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(34, 35);
  check(Code, 29, CallXProofKind::SelectedRoute, {}, Data, 33,
        {12, 14, 15, 16, 17, 18, 19, 21, 22, 23, 24, 25, 26, 27, 28, 29});

  // No contradiction: a different caller is not a reason to change
  // a matching binding, or one whose discriminator remains unknown.
  Code[5] = encode(Opcode::ST_DW_IMM, 10, 0, -24, 1);
  check(Code, 29, CallXProofKind::FormatterBinding, {}, Data, 32);
  Code[5] = encode(Opcode::ST_DW_REG, 10, 7, -24);
  check(Code, 29, CallXProofKind::FormatterBinding, {}, Data, 32);
}

TEST(SBFCallXQualification, BorrowedIndexSurvivesOnlyAPrivateWrite) {
  auto Code = writerCallers(42);
  Code[5] = encode(Opcode::ST_DW_IMM, 10, 0, -24, 1);
  Code[16] = encode(Opcode::ST_DW_IMM, 10, 0, -24, 0);
  llvm::append_range(Code,
                     Text{encode(Opcode::JNE64_IMM, 6, 0, 16, 0), // 24 -> 41
                          encode(Opcode::MOV64_REG, 6, 3),
                          encode(Opcode::MOV64_IMM, 1)});
  llvm::append_range(Code, test::loadImm64(2, 0x19288));
  llvm::append_range(
      Code,
      Text{encode(Opcode::MOV64_IMM, 3, 0, 0, 3),
           encode(Opcode::CALL_REG, 4), // 30: write an immutable slice
           encode(Opcode::MOV64_REG, 5, 0), encode(Opcode::LD_DW_REG, 1, 6),
           encode(Opcode::LSH64_IMM, 1, 0, 0, 4),
           encode(Opcode::ADD64_REG, 6, 1), encode(Opcode::LD_DW_REG, 1, 6, 8),
           encode(Opcode::LD_DW_REG, 4, 6, 16),
           encode(Opcode::MOV64_REG, 2, 10),
           encode(Opcode::ADD64_IMM, 2, 0, 0, -64),
           encode(Opcode::CALL_REG, 4), // 39
           encode(Opcode::EXIT), encode(Opcode::EXIT), encode(Opcode::EXIT),
           encode(Opcode::EXIT), encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(44, 45);
  check(Code, 39, CallXProofKind::SelectedRoute, {}, Data, 43);

  // No private index if the writer sees the record as an argument,
  // the slice is not in the image, or a later store changed the cell.
  auto Exposed = Code;
  Exposed[26] = encode(Opcode::MOV64_REG, 1, 6);
  check(Exposed, 39, CallXProofKind::FormatterBinding, {}, Data, 42);
  auto Outside = Code;
  Outside[29] = encode(Opcode::MOV64_IMM, 3, 0, 0, 25);
  check(Outside, 39, CallXProofKind::FormatterBinding, {}, Data, 42);
  Code[31] = encode(Opcode::ST_B_REG, 6, 5);
  check(Code, 39, CallXProofKind::FormatterBinding, {}, Data, 42);
}

TEST(SBFCallXQualification, PreferDistinctGettersForSeparateMatches) {
  // Each of two inputs is compared with a getter result. The final
  // branch needs different inputs. Prefer trying the second getter
  // instead of depending on incompatible opaque equality results.
  const auto Address = [](size_t PC) {
    return kBytecodeStart + PC * kInstructionSize;
  };
  Text Code = test::loadImm64(6, Address(26));
  llvm::append_range(
      Code,
      Text{encode(Opcode::CALL_REG, 6), // 2
           encode(Opcode::MOV64_REG, 1, 8), encode(Opcode::MOV64_REG, 2, 0),
           encode(Opcode::CALL_IMM, 0, 1, 0, 24), // 5 -> 30
           encode(Opcode::JNE64_IMM, 0, 0, 18),   // 6 -> 25
           encode(Opcode::CALL_REG, 6), encode(Opcode::MOV64_REG, 1, 9),
           encode(Opcode::MOV64_REG, 2, 0),
           encode(Opcode::CALL_IMM, 0, 1, 0, 19), // 10 -> 30
           encode(Opcode::JEQ64_IMM, 0, 0, 7)});  // 11 -> 19
  llvm::append_range(Code, test::loadImm64(7, Address(28)));
  llvm::append_range(Code, Text{encode(Opcode::CALL_REG, 7), // 14
                                encode(Opcode::MOV64_REG, 1, 9),
                                encode(Opcode::MOV64_REG, 2, 0),
                                encode(Opcode::CALL_IMM, 0, 1, 0, 12),
                                encode(Opcode::JNE64_IMM, 0, 0, 6), // -> 25
                                encode(Opcode::MOV64_REG, 1, 8),
                                encode(Opcode::MOV64_REG, 2, 9),
                                encode(Opcode::CALL_IMM, 0, 1, 0, 8),
                                encode(Opcode::JEQ64_IMM, 0, 0, 2), // -> 25
                                encode(Opcode::CALL_REG, 6),        // 23
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT),
                                encode(Opcode::MOV64_IMM, 0),
                                encode(Opcode::EXIT),
                                encode(Opcode::MOV64_IMM, 0, 0, 0, 1),
                                encode(Opcode::EXIT),
                                encode(Opcode::MOV64_IMM, 0),
                                encode(Opcode::JEQ64_REG, 1, 2, 1),
                                encode(Opcode::MOV64_IMM, 0, 0, 0, 1),
                                encode(Opcode::EXIT)});
  check(Code, 23, CallXProofKind::SelectedRoute, {}, {}, 26,
        {0,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11,
         12, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23});
  const size_t Short[] = {0, 2,  3,  4,  5,  6,  7,  8,
                          9, 10, 11, 19, 20, 21, 22, 23};
  // A second address of the *same* getter supplies no alternative.
  auto Same = Code;
  llvm::copy(test::loadImm64(7, Address(26)), Same.begin() + 12);
  check(Same, 23, CallXProofKind::SelectedRoute, {}, {}, 26, Short);
  // A different check outcome doesn't request distinct values.
  Code[22] = encode(Opcode::JNE64_IMM, 0, 0, 2);
  check(Code, 23, CallXProofKind::SelectedRoute, {}, {}, 26, Short);
}

TEST(SBFCallXQualification, NullDropOnlyOnTheCheckedReturnArm) {
  Text Code{encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -32),
            encode(Opcode::CALL_IMM, 0, 1, 0, 8),
            encode(Opcode::MOV64_REG, 4, 4),
            encode(Opcode::LD_DW_REG, 6, 10, -16),
            encode(Opcode::LD_DW_REG, 2, 10, -32),
            encode(Opcode::JNE64_IMM, 2, 0, 3, 0),
            encode(Opcode::LD_DW_REG, 4, 6, 0),
            encode(Opcode::JEQ64_IMM, 4, 0, 1, 0),
            encode(Opcode::CALL_REG, 4),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_REG, 6, 1), // 11
            encode(Opcode::JEQ64_IMM, 2, 0, 4, 0)};
  llvm::append_range(Code, test::loadImm64(7, 0x19280));
  llvm::append_range(Code, Text{encode(Opcode::MOV64_IMM, 1, 0, 0, 0),
                                encode(Opcode::JA, 0, 0, 1),
                                encode(Opcode::MOV64_IMM, 1, 0, 0, 1),
                                encode(Opcode::ST_DW_REG, 6, 1, 0),
                                encode(Opcode::ST_DW_REG, 6, 7, 16),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(21, 21);
  llvm::support::endian::write64le(Data.data(), 0);
  check(Code, 9, CallXProofKind::ResultGuard, {}, Data);
  check(Code, 9, CallXProofKind::SelectedRoute, {}, table(21, 21), 21);
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 9, CallXProofKind::Unresolved, O, Data);
  for (auto I : {3u, 6u, 8u, 11u, 15u, 17u, 18u, 19u}) {
    SCOPED_TRACE(I);
    auto Bad = Code;
    Bad[I] = I == 3 ? encode(Opcode::ST_B_REG, 10, 4, -15)
                    : encode(Opcode::MOV64_REG, 4, 4);
    check(Bad, 9, CallXProofKind::Unresolved, {}, Data);
  }
}

TEST(SBFCallXQualification, PrivateMemberSurvivesOnlyDisjointHelperWrites) {
  Text Code{encode(Opcode::MOV64_IMM, 5, 0, 0, 0),
            encode(Opcode::ST_DW_REG, 10, 5, -40),
            encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -16),
            encode(Opcode::MOV64_REG, 2, 10),
            encode(Opcode::ADD64_IMM, 2, 0, 0, -64),
            encode(Opcode::CALL_IMM, 0, 1, 0, 4),
            encode(Opcode::LD_DW_REG, 4, 10, -40),
            encode(Opcode::JEQ64_IMM, 4, 0, 1, 0),
            encode(Opcode::CALL_REG, 6),
            encode(Opcode::EXIT),
            encode(Opcode::ST_DW_REG, 1, 3, 0),
            encode(Opcode::ST_DW_REG, 2, 3, 16),
            encode(Opcode::EXIT)};
  check(Code, 9, CallXProofKind::EntryClosure);
  // Make the global entry analysis open. Only the local private-member
  // reasoning can now discharge the later call.
  Code.insert(Code.begin(), encode(Opcode::CALL_REG, 6));
  check(Code, 10, CallXProofKind::FieldGuard);
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 10, CallXProofKind::Unresolved, O);
  Code[13] = encode(Opcode::ST_B_REG, 2, 3, 30);
  check(Code, 10, CallXProofKind::Unresolved);
  Code[13] = encode(Opcode::ST_DW_REG, 2, 3, 24);
  check(Code, 10, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, ProjectionRequiresBothAnActiveTableAndAFieldUse) {
  // A method-only entry cannot enable its own slot, even though drop
  // through the same table is live. Arbitrary data is not a table key.
  Text Code = test::loadImm64(5, 0x19280);
  llvm::append_range(Code,
                     Text{encode(Opcode::LD_DW_REG, 2, 1, 7),
                          encode(Opcode::LD_DW_REG, 4, 2, 0),
                          encode(Opcode::CALL_REG, 4), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), // 6 drop
                          encode(Opcode::LD_DW_REG, 3, 1, 24),
                          encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT)});
  auto Header = table(6, 7);
  std::array<uint8_t, 56> Data{};
  llvm::copy(Header, Data.begin());
  llvm::support::endian::write64le(Data.data() + 40, UINT64_MAX);
  llvm::support::endian::write64le(Data.data() + 48, UINT64_MAX - 1);
  check(Code, 8, CallXProofKind::ProjectedDispatch, {}, Data);
  CallXQualificationOptions O;
  O.ProjectedMethods = false;
  check(Code, 8, CallXProofKind::Unresolved, O, Data);
  auto Modified = Code;
  Modified[3] = encode(Opcode::LD_DW_REG, 4, 2, 24);
  check(Modified, 8, CallXProofKind::Unresolved, {}, Data);
  Modified[3] = encode(Opcode::MOV64_REG, 4, 3);
  check(Modified, 8, CallXProofKind::Unresolved, {}, Data);
  llvm::support::endian::write64le(Data.data() + 33,
                                   kBytecodeStart + 7 * kInstructionSize);
  check(Code, 8, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, PayloadRequiresMatchingTagDataAndTable) {
  Text Code = taggedConstructor();
  Code[24] = encode(Opcode::LD_DW_REG, 6, 1);
  llvm::append_range(Code,
                     Text{encode(Opcode::MOV64_REG, 2, 6),
                          encode(Opcode::AND64_IMM, 2, 0, 0, 3),
                          encode(Opcode::JNE64_IMM, 2, 0, 4, 1),
                          encode(Opcode::LD_DW_REG, 1, 6, -1),
                          encode(Opcode::LD_DW_REG, 4, 6, 7),
                          encode(Opcode::LD_DW_REG, 3, 4, 32),
                          encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT)});
  auto Header = table(17, 24);
  std::array<uint8_t, 40> Data{};
  llvm::copy(Header, Data.begin());
  llvm::support::endian::write64le(Data.data() + 32,
                                   kBytecodeStart + 32 * kInstructionSize);
  CallXQualificationOptions O;
  O.ProjectedMethods = false;
  check(Code, 31, CallXProofKind::PayloadBinding, O, Data, 32);
  for (auto I : {22u, 26u, 27u, 28u, 29u}) {
    SCOPED_TRACE(I);
    auto Broken = Code;
    Broken[I] = encode(Opcode::MOV64_IMM, 5);
    check(Broken, 31, CallXProofKind::Unresolved, O, Data);
  }
  O.BorrowedPayloads = false;
  check(Code, 31, CallXProofKind::Unresolved, O, Data);
}

TEST(SBFCallXQualification, AscendingCursorMustAdvanceFromTheReturnedBase) {
  auto Code = taggedConstructor();
  Code[21] = encode(Opcode::MOV64_REG, 4, 0);
  Code[22] = encode(Opcode::ADD64_REG, 4, 1);
  Code[23] = encode(Opcode::ST_DW_REG, 3, 4);
  Code.push_back(encode(Opcode::EXIT));
  const auto Data = table(17, 25);
  check(Code, 4, CallXProofKind::SelectedRoute, {}, Data, 17);
  for (auto Broken : {21u, 22u}) {
    auto Copy = Code;
    Copy[Broken] = encode(Opcode::MOV64_IMM, 4, 0, 0, 1);
    check(Copy, 4, CallXProofKind::Unresolved, {}, Data);
  }
}

// Give the final call a target independently of the guards. A rejected
// candidate must report the inconsistent edge, not just lose that target.
static void checkRoute(const Text &Code, llvm::ArrayRef<unsigned> Steps,
                       std::optional<size_t> Conflict = std::nullopt) {
  const auto Image = test::makeImage(Code, {});
  AnalyzeOptions Options;
  Options.StopAfter = AnalysisStage::MedIR;
  auto Program = analyze(Image, Options);
  ASSERT_TRUE(bool(Program)) << llvm::toString(Program.takeError());
  MachineState Initial;
  const auto Exit = Code.size() - 1;
  Initial.Registers[9] = {RegisterValue::Kind::Constant,
                          kBytecodeStart + Exit * kInstructionSize};
  auto Result = proveCallXRoute(*Program, Steps, &Initial);
  if (Conflict) {
    ASSERT_FALSE(Result);
    EXPECT_EQ(llvm::toString(Result.takeError()),
              "inconsistent path successor after slot " +
                  std::to_string(*Conflict));
    return;
  }
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(*Result, Exit);
}

TEST(SBFCallXQualification, AlignDisplacedProductsAtTheComparedWordWidth) {
  // In the low word, P=(i+1)*s and Q=i*s. The first guard requires
  // 20 <= P < 70. Q=19%s-s-19 would put P in [-19,0] instead.
  Text Code{encode(Opcode::MOV64_IMM, 3, 0, 0, 1),
            encode(Opcode::ADD64_REG, 3, 1),
            encode(Opcode::MUL64_REG, 3, 2),
            encode(Opcode::ADD64_IMM, 3, 0, 0, -20),
            encode(Opcode::LSH64_IMM, 3, 0, 0, 32),
            encode(Opcode::RSH64_IMM, 3, 0, 0, 32),
            encode(Opcode::JGE64_IMM, 3, 0, 12, 50), // 6 -> 19
            encode(Opcode::MOV64_REG, 4, 1),
            encode(Opcode::MUL64_REG, 4, 2),
            encode(Opcode::LSH64_IMM, 4, 0, 0, 32),
            encode(Opcode::ARSH64_IMM, 4, 0, 0, 32),
            encode(Opcode::MOV64_IMM, 5, 0, 0, 19),
            encode(Opcode::MOD64_REG, 5, 2),
            encode(Opcode::SUB64_REG, 5, 2),
            encode(Opcode::ADD64_IMM, 5, 0, 0, -19),
            encode(Opcode::LSH64_IMM, 5, 0, 0, 32),
            encode(Opcode::ARSH64_IMM, 5, 0, 0, 32),
            encode(Opcode::JNE64_REG, 4, 5, 1),
            encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT)};
  const unsigned Steps[] = {0,  1,  2,  3,  4,  5,  6,  7,  8, 9,
                            10, 11, 12, 13, 14, 15, 16, 17, 18};
  checkRoute(Code, Steps, 17);
  Code[17] = encode(Opcode::JNE64_REG, 5, 4, 1);
  checkRoute(Code, Steps, 17);
  auto Different = Code;
  Different[13] = encode(Opcode::SUB64_REG, 5, 6);
  checkRoute(Different, Steps);
  Different = Code;
  Different[8] = encode(Opcode::MUL64_REG, 4, 6);
  checkRoute(Different, Steps);
  Different = Code;
  Different[16] = encode(Opcode::ARSH64_IMM, 5, 0, 0, 31);
  checkRoute(Different, Steps);
  Code[3] = encode(Opcode::ADD64_IMM, 3, 0, 0, 0);
  checkRoute(Code, Steps); // i=-1, s=20 gives P=0.
}

TEST(SBFCallXQualification, RouteChecksTheSameValueAcrossGuards) {
  Text Code{
      encode(Opcode::JEQ64_IMM, 2, 0, 4), encode(Opcode::MOV64_REG, 6, 2),
      encode(Opcode::MOV64_REG, 2, 1),    encode(Opcode::JNE64_IMM, 6, 0, 1),
      encode(Opcode::CALL_REG, 9),        encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 1, 2, 3, 4};
  checkRoute(Code, Steps, 3);
  Code[0] = encode(Opcode::JGE64_IMM, 2, 0, 4, 37);
  Code[3] = encode(Opcode::JSLE64_IMM, 6, 0, 1, 37);
  checkRoute(Code, Steps, 3); // x < 37 unsigned and x > 37 signed.
  Code[3] = encode(Opcode::JSLE64_IMM, 6, 0, 1, 35);
  checkRoute(Code, Steps); // 36 satisfies both.
  Code[3] = encode(Opcode::JSLE64_IMM, 2, 0, 1, 37);
  checkRoute(Code, Steps); // r2 was replaced.
  Code[3] = encode(Opcode::JSLE64_IMM, 6, 0, 1, 37);
  Code[0] = encode(Opcode::JGE64_IMM, 2, 0, 0, 37);
  checkRoute(Code, Steps); // Same destination supplies no premise.
}

TEST(SBFCallXQualification, RouteOrdersOnlyTheComparedValues) {
  Text Code{
      encode(Opcode::JGE64_REG, 1, 2, 4), encode(Opcode::MOV64_REG, 6, 1),
      encode(Opcode::MOV64_REG, 7, 2),    encode(Opcode::JGT64_REG, 7, 6, 1),
      encode(Opcode::CALL_REG, 9),        encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 1, 2, 3, 4};
  checkRoute(Code, Steps, 3); // x < y, then y <= x.
  Code[3] = encode(Opcode::JSGT64_REG, 7, 6, 1);
  checkRoute(Code, Steps); // 0 and -1 have opposite signed order.
  Code[1] = encode(Opcode::ADD64_IMM, 1, 0, 0, 1);
  Code[2] = encode(Opcode::ADD64_IMM, 2, 0, 0, 1);
  Code[3] = encode(Opcode::JGT64_REG, 2, 1, 1);
  checkRoute(Code, Steps); // Only y may have wrapped.
  Code[3] = encode(Opcode::JNE64_REG, 2, 1, 1);
  checkRoute(Code, Steps, 3); // Equal displacement preserves disequality.
}

TEST(SBFCallXQualification, RouteDistinguishesBorrowFromAnEmptyCursor) {
  Text Code{encode(Opcode::MOV64_REG, 2, 3),
            encode(Opcode::ADD64_IMM, 2, 0, 0, -24),
            encode(Opcode::JGT64_REG, 2, 3, 1),
            encode(Opcode::MOV64_IMM, 5),
            encode(Opcode::JNE64_IMM, 3, 0, 1),
            encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT)};
  const unsigned Fallthrough[] = {0, 1, 2, 3, 4, 5};
  const unsigned Taken[] = {0, 1, 2, 4, 5};
  checkRoute(Code, Fallthrough, 4);
  checkRoute(Code, Taken);
  Code[4] = encode(Opcode::JNE64_IMM, 3, 0, 1, 24);
  checkRoute(Code, Fallthrough); // First cursor without a borrow.
  // Zero minus 24 wraps in unsigned order, but not in signed order.
  Code[2] = encode(Opcode::JSGT64_REG, 2, 3, 1);
  Code[4] = encode(Opcode::JNE64_IMM, 3, 0, 1);
  checkRoute(Code, Taken, 4);
  checkRoute(Code, Fallthrough);
}

TEST(SBFCallXQualification, ReloadedGuardRequiresTheSameFrameWord) {
  Text Code{encode(Opcode::LD_DW_REG, 1, 10, -8),
            encode(Opcode::JLE64_REG, 1, 2, 4),
            encode(Opcode::MOV64_REG, 1, 3),
            encode(Opcode::LD_DW_REG, 4, 10, -8),
            encode(Opcode::JNE64_REG, 2, 4, 1),
            encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 1, 2, 3, 4, 5};
  checkRoute(Code, Steps, 4); // Greater than r2, not equal to it.
  Code[3] = encode(Opcode::LD_DW_REG, 4, 10, -16);
  checkRoute(Code, Steps);
  Code[3] = encode(Opcode::LD_DW_REG, 4, 10, -8);
  Code[4] = encode(Opcode::JNE64_IMM, 4, 0, 1);
  checkRoute(Code, Steps, 4); // Strictly greater implies nonzero.
  Code[4] = encode(Opcode::JNE64_IMM, 4, 0, 1, 1);
  checkRoute(Code, Steps);
  Code[4] = encode(Opcode::JNE64_IMM, 4, 0, 1);
  Code[2] = encode(Opcode::LD_DW_REG, 1, 10, -16);
  checkRoute(Code, Steps, 4); // An unrelated load cannot change the word.
  Code[2] = encode(Opcode::ST_DW_REG, 10, 5, -8);
  checkRoute(Code, Steps); // The store ends the reload premise.
}

TEST(SBFCallXQualification, GuestChecksTheSavedValueBeforeReplacingIt) {
  Text Code{encode(Opcode::CALL_IMM, 0, 1, 0, 3),
            encode(Opcode::JNE64_IMM, 6, 0, 1),
            encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT),
            encode(Opcode::JEQ64_IMM, 6, 0, 1),
            encode(Opcode::MOV64_IMM, 6),
            encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 4, 5, 6, 1, 2};
  checkRoute(Code, Steps, 1);
  checkRoute(Code, {0, 4, 6, 1, 2});
  checkRoute(Code, {0, 1, 2}); // No guest guard on a summarized call.
  Code[4] = encode(Opcode::JEQ64_IMM, 8, 0, 1);
  checkRoute(Code, Steps); // Testing r8 says nothing about the saved r6.
}

TEST(SBFCallXQualification, LogicalRightShiftCannotKeepTheHighBit) {
  Text Code{encode(Opcode::MOV64_IMM, 7, 0, 0, -1),
            encode(Opcode::RSH64_IMM, 3, 0, 0, 1),
            encode(Opcode::JNE64_REG, 7, 3, 1), encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 1, 2, 3};
  checkRoute(Code, Steps, 2);
  Code[1] = encode(Opcode::ARSH64_IMM, 3, 0, 0, 1);
  checkRoute(Code, Steps); // A signed shift can preserve -1.
  Code[1] = encode(Opcode::RSH64_IMM, 3);
  checkRoute(Code, Steps);
}

TEST(SBFCallXQualification, ZeroUnionConstrainsOnlyUnmodifiedOperands) {
  Text Code{encode(Opcode::MOV64_REG, 8, 7),
            encode(Opcode::OR64_REG, 8, 1),
            encode(Opcode::MOV64_REG, 1, 2),
            encode(Opcode::JNE64_IMM, 8, 0, 2),
            encode(Opcode::JEQ64_IMM, 7, 0, 1),
            encode(Opcode::CALL_REG, 9),
            encode(Opcode::EXIT)};
  const unsigned Steps[] = {0, 1, 2, 3, 4, 5};
  checkRoute(Code, Steps, 4);
  Code[4] = encode(Opcode::JEQ64_IMM, 1, 0, 1);
  checkRoute(Code, Steps); // The current r1 is not the earlier operand.
  Code[4] = encode(Opcode::JEQ64_IMM, 7, 0, 1);
  Code[2] = encode(Opcode::ADD64_IMM, 7, 0, 0, 1);
  checkRoute(Code, Steps); // Now r7 has been incremented.
}

TEST(SBFCallXQualification, ARepeatedGuardMustHaveAConsistentOutcome) {
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(
      Code, Text{encode(Opcode::JEQ64_IMM, 6, 0, 4), // 2 -> 7
                 encode(Opcode::JEQ64_IMM, 6, 0, 1), // 3 -> 5
                 encode(Opcode::EXIT), encode(Opcode::LD_DW_REG, 5, 7, 24),
                 encode(Opcode::CALL_REG, 5), encode(Opcode::EXIT),
                 encode(Opcode::EXIT), encode(Opcode::EXIT)});
  const auto Data = table(8, 9);
  check(Code, 6, CallXProofKind::Unresolved, {}, Data);
  Code[3] = encode(Opcode::JNE64_IMM, 6, 0, 1);
  check(Code, 6, CallXProofKind::SelectedRoute, {}, Data, 9);
}

TEST(SBFCallXQualification, IncludeTheBranchThatSelectsTheProducer) {
  // Both the table literal and the receiver are guarded by the same
  // discriminant. Starting at the literal alone admits the wrong arm.
  Text Code{encode(Opcode::JEQ64_IMM, 3, 0, 2, 2)};
  llvm::append_range(Code, test::loadImm64(7, 0x19280));
  llvm::append_range(Code,
                     Text{encode(Opcode::LD_DW_REG, 2, 6, 8),
                          encode(Opcode::JEQ64_IMM, 3, 0, 1, 2),
                          encode(Opcode::MOV64_REG, 2, 6),
                          encode(Opcode::LD_DW_REG, 7, 7, 24),
                          encode(Opcode::CALL_REG, 7), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), encode(Opcode::EXIT)});
  const auto Data = table(9, 10);
  check(Code, 7, CallXProofKind::SelectedRoute, {}, Data, 10,
        {0, 1, 3, 4, 5, 6, 7});
  Code[5] = encode(Opcode::MOV64_IMM, 7);
  check(Code, 7, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, AReleasedMethodMustHaveAReturnToSkipIt) {
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(
      Code, Text{encode(Opcode::LD_DW_REG, 3, 7, 24),
                 encode(Opcode::CALL_REG, 3), encode(Opcode::LD_DW_REG, 4, 7),
                 encode(Opcode::CALL_REG, 4), encode(Opcode::EXIT),
                 encode(Opcode::JA, 0, 0, -1), encode(Opcode::EXIT)});
  // The method has no direct callers. Entering it is possible but
  // proceeding to the drop after it is not.
  const auto Data = table(8, 7);
  check(Code, 3, CallXProofKind::SelectedRoute, {}, Data, 7);
  check(Code, 5, CallXProofKind::Unresolved, {}, Data);
  Code[7] = encode(Opcode::EXIT);
  check(Code, 5, CallXProofKind::SelectedRoute, {}, Data, 8);
}

TEST(SBFCallXQualification, PreferAnAvailableNormalContinuation) {
  Text Code{encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -56),
            encode(Opcode::CALL_IMM, 0, 1, 0, 4),
            encode(Opcode::LD_DW_REG, 2, 10, -48),
            encode(Opcode::LD_DW_REG, 3, 2, 24),
            encode(Opcode::CALL_REG, 3),
            encode(Opcode::EXIT),
            encode(Opcode::JEQ64_IMM, 2, 0, 4)};
  // The shorter constructor path binds a method with no EXIT.
  llvm::append_range(Code, test::loadImm64(3, 0x19280));
  llvm::append_range(
      Code, Text{encode(Opcode::ST_DW_REG, 1, 3, 8), encode(Opcode::EXIT)});
  llvm::append_range(Code, test::loadImm64(3, 0x192a0));
  llvm::append_range(Code,
                     Text{encode(Opcode::ST_DW_REG, 1, 3, 8),
                          encode(Opcode::MOV64_IMM, 0), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), encode(Opcode::JA, 0, 0, -1),
                          encode(Opcode::EXIT)});
  std::array<uint8_t, 64> Data{};
  llvm::copy(table(17, 18), Data.begin());
  llvm::copy(table(17, 19), Data.begin() + 32);
  check(Code, 5, CallXProofKind::SelectedRoute, {}, Data, 19);
  // When both methods can return, keep the shorter checked witness.
  Code[18] = encode(Opcode::EXIT);
  check(Code, 5, CallXProofKind::SelectedRoute, {}, Data, 18);
}

TEST(SBFCallXQualification, RecheckTheInputBeforeChoosingAConstructor) {
  // A checked input is returned through a private out parameter. Only
  // values other than five can enter the constructor. The argument is
  // read again from the original base, not from that out parameter.
  Text Code{encode(Opcode::MOV64_REG, 7, 2),
            encode(Opcode::ADD64_IMM, 2, 0, 0, 8),
            encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -48),
            encode(Opcode::CALL_IMM, 0, 1, 0, 15), // 4 -> 20
            encode(Opcode::LD_DW_REG, 6, 10, -48),
            encode(Opcode::JNE64_IMM, 6, 0, 12, 1),
            encode(Opcode::LD_B_REG, 1, 10, -40),
            encode(Opcode::JNE64_IMM, 1, 0, 1, 5),
            encode(Opcode::EXIT),
            encode(Opcode::LD_B_REG, 5, 7, 11),
            encode(Opcode::ST_DW_REG, 10, 5, -64),
            encode(Opcode::MOV64_REG, 3, 10),
            encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -80),
            encode(Opcode::CALL_IMM, 0, 1, 0, 14), // 15 -> 30
            encode(Opcode::LD_DW_REG, 2, 10, -72),
            encode(Opcode::LD_DW_REG, 3, 2, 24),
            encode(Opcode::CALL_REG, 3),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_REG, 6, 1),
            encode(Opcode::LD_B_REG, 1, 2, 3),
            encode(Opcode::JGE64_IMM, 1, 0, 3, 6),
            encode(Opcode::ST_B_REG, 6, 1, 8),
            encode(Opcode::ST_DW_IMM, 6, 0, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_IMM, 2, 0, 0, 3),
            encode(Opcode::ST_DW_REG, 6, 2),
            encode(Opcode::MOV64_IMM, 0),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 4, 3, -64),
            encode(Opcode::AND64_IMM, 4, 0, 0, 255),
            encode(Opcode::JEQ64_IMM, 4, 0, 5, 5)};
  llvm::append_range(Code, test::loadImm64(5, 0x192a0));
  llvm::append_range(Code, Text{encode(Opcode::MOV64_IMM, 0),
                                encode(Opcode::ST_DW_REG, 1, 5, 8),
                                encode(Opcode::EXIT)});
  llvm::append_range(Code, test::loadImm64(5, 0x19280));
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 1, 5, 8),
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  std::array<uint8_t, 64> Data{};
  llvm::copy(table(42, 43), Data.begin());
  llvm::copy(table(42, 44), Data.begin() + 32);
  check(Code, 18, CallXProofKind::SelectedRoute, {}, Data, 44,
        {0,  1,  2,  3,  4,  20, 21, 22, 23, 24, 25, 5,  6,  7,  8, 10,
         11, 12, 13, 14, 15, 30, 31, 32, 33, 35, 36, 37, 16, 17, 18});
  // Ordinary replay cannot use the private-frame premise. Even with
  // the validator listed, do not reject the other arm as contradictory.
  auto Plain = Code;
  Plain[18] = encode(Opcode::CALL_REG, 9);
  checkRoute(Plain,
             {0,  1,  2,  3,  4,  20, 21, 22, 23, 24, 25, 5,  6,  7,  8,
              10, 11, 12, 13, 14, 15, 30, 31, 32, 38, 40, 41, 16, 17, 18});
  // Without a private out parameter the shorter, conditional arm is
  // still possible. The same is true of a different input or field.
  CallXQualificationOptions Options;
  Options.PrivateFrames = false;
  check(Code, 18, CallXProofKind::SelectedRoute, Options, Data, 43);
  auto Other = Code;
  Other[10] = encode(Opcode::LD_B_REG, 5, 7, 12);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 43);
  Other = Code;
  Other[0] = encode(Opcode::MOV64_REG, 7, 3);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 43);
  // An overlapping store destroys the private copy. A possible write
  // to the incoming field invalidates it even if the result survives.
  Other = Code;
  Other[5] = encode(Opcode::ST_B_IMM, 10, 0, -40, 0);
  Other[6] = encode(Opcode::MOV64_IMM, 6);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 43);
  Other[5] = encode(Opcode::ST_B_IMM, 7, 0, 11, 5);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 43);
  // The same check works on a halfword and with a different stack slot.
  Other = Code;
  Other[7] = encode(Opcode::LD_H_REG, 1, 10, -38);
  Other[10] = encode(Opcode::LD_H_REG, 5, 7, 11);
  Other[21] = encode(Opcode::LD_H_REG, 1, 2, 3);
  Other[23] = encode(Opcode::ST_H_REG, 6, 1, 10);
  Other[31] = encode(Opcode::AND64_IMM, 4, 0, 0, 65535);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 44);
  // A mask preserving only some of the bits can turn 133 into five.
  Other = Code;
  Other[22] = encode(Opcode::JGE64_IMM, 1, 0, 3, 200);
  Other[8] = encode(Opcode::JEQ64_IMM, 1, 0, 1, 133);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 44);
  Other[31] = encode(Opcode::AND64_IMM, 4, 0, 0, 127);
  check(Other, 18, CallXProofKind::SelectedRoute, {}, Data, 43);
}

TEST(SBFCallXQualification, RevisitTheGuardBehindAConjunction) {
  // The first conjunction must be false and the second true. Both
  // include the same live operand: bypass its clear in both arms.
  auto Code = test::loadImm64(7, 0x19280);
  for (unsigned R : {2u, 3u})
    llvm::append_range(
        Code,
        Text{encode(Opcode::MOV64_IMM, 4, 0, 0, 1),
             encode(Opcode::JGT64_REG, R, 5, 1), encode(Opcode::MOV64_IMM, 4),
             encode(Opcode::JEQ64_IMM, 6, 0, 1), encode(Opcode::MOV64_IMM, 4),
             encode(Opcode::JNE64_IMM, 4, 0, R == 2 ? 9 : 1)});
  llvm::append_range(
      Code, Text{encode(Opcode::EXIT), encode(Opcode::LD_DW_REG, 5, 7, 24),
                 encode(Opcode::CALL_REG, 5), encode(Opcode::EXIT),
                 encode(Opcode::EXIT), encode(Opcode::EXIT)});
  const auto Data = table(18, 19);
  check(Code, 16, CallXProofKind::SelectedRoute, {}, Data, 19);
  Code[3] = encode(Opcode::JA, 0, 0, 1);
  check(Code, 16, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, DuplicatedTestReplaysThePredicateProducer) {
  // The shortest path to the call sets r4=1, contradicting the
  // following condition. The other comparison has to bypass that
  // assignment, even though a shorter arm loops back into it.
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(
      Code,
      Text{encode(Opcode::JEQ64_REG, 1, 2, 6), // 2 -> 9
           encode(Opcode::MOV64_IMM, 4, 0, 0, 1),
           encode(Opcode::JEQ64_IMM, 4, 0, 1), // 4 -> 6
           encode(Opcode::EXIT), encode(Opcode::LD_DW_REG, 5, 7, 24),
           encode(Opcode::CALL_REG, 5), encode(Opcode::EXIT),
           encode(Opcode::JNE64_REG, 5, 6, -7), // 9 -> 3
           encode(Opcode::MOV64_IMM, 4),
           encode(Opcode::JEQ64_IMM, 4, 0, -6), // 11 -> 6
           encode(Opcode::EXIT), encode(Opcode::EXIT), encode(Opcode::EXIT)});
  const auto Data = table(13, 14);
  check(Code, 7, CallXProofKind::SelectedRoute, {}, Data, 14);
  Code[10] = encode(Opcode::MOV64_IMM, 4, 0, 0, 1);
  check(Code, 7, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, SeparatelyNamedRowsDoNotExtendAnEarlierMethodRun) {
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(Code,
                     Text{encode(Opcode::LD_DW_REG, 3, 1, 32),
                          encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), encode(Opcode::EXIT),
                          encode(Opcode::CALL_REG, 2), // 7 second drop
                          encode(Opcode::EXIT), encode(Opcode::EXIT)});
  llvm::append_range(Code, test::loadImm64(2, 0x19280 + 32));
  Code.push_back(encode(Opcode::EXIT));
  std::array<uint8_t, 64> Data{};
  llvm::copy(table(5, 6), Data.begin());
  llvm::copy(table(7, 9), Data.begin() + 32);
  check(Code, 7, CallXProofKind::ProjectedDispatch, {}, Data);
  // Once the second table is active and the drop field is read, it
  // cannot be excluded from the closure.
  Code[4] = encode(Opcode::JA, 0, 0, 5);
  Code[2] = encode(Opcode::LD_DW_REG, 3, 1, 0);
  check(Code, 7, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, ScalarGuardNeedsEveryNormalResult) {
  // Both returns bypass the custom payload, including the result
  // forwarded from the nested call.
  Text Code{encode(Opcode::CALL_IMM, 0, 1, 0, 5),
            encode(Opcode::MOV64_REG, 1, 0),
            encode(Opcode::AND64_IMM, 1, 0, 0, 3),
            encode(Opcode::JNE64_IMM, 1, 0, 1, 1),
            encode(Opcode::CALL_REG, 4),
            encode(Opcode::EXIT),
            encode(Opcode::JEQ64_IMM, 4, 0, 2),
            encode(Opcode::MOV64_IMM, 0, 0, 0, 3),
            encode(Opcode::EXIT),
            encode(Opcode::CALL_IMM, 0, 1, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_IMM, 0),
            encode(Opcode::EXIT)};
  check(Code, 4, CallXProofKind::ScalarGuard);
  Code[11] = encode(Opcode::MOV64_IMM, 0, 0, 0, 1);
  check(Code, 4, CallXProofKind::Unresolved);
  Code[11] = encode(Opcode::MOV64_REG, 0, 1);
  check(Code, 4, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, BothSidesOfADropJoinNeedNullMethods) {
  Text Code = test::loadImm64(6, 0x19280);
  Code.push_back(encode(Opcode::JEQ64_IMM, 1, 0, 2));
  llvm::append_range(Code, test::loadImm64(6, 0x192a0));
  llvm::append_range(
      Code,
      Text{encode(Opcode::ST_DW_REG, 10, 6, -80), encode(Opcode::CALL_REG, 2),
           encode(Opcode::MOV64_REG, 4, 4),
           encode(Opcode::LD_DW_REG, 1, 10, -80),
           encode(Opcode::LD_DW_REG, 3, 1, 0),
           encode(Opcode::JEQ64_IMM, 3, 0, 1), encode(Opcode::CALL_REG, 3),
           encode(Opcode::EXIT), encode(Opcode::EXIT), encode(Opcode::EXIT)});
  std::array<uint8_t, 64> Data{};
  llvm::copy(table(13, 14), Data.begin());
  llvm::copy(table(13, 14), Data.begin() + 32);
  llvm::support::endian::write64le(Data.data(), 0);
  llvm::support::endian::write64le(Data.data() + 32, 0);
  check(Code, 11, CallXProofKind::NullDropGuard, {}, Data);
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 11, CallXProofKind::Unresolved, O, Data);
  auto Bad = Code;
  Bad[7] = encode(Opcode::ST_B_REG, 10, 2, -74);
  check(Bad, 11, CallXProofKind::Unresolved, {}, Data);
  llvm::copy(table(13, 14), Data.begin() + 32);
  check(Code, 11, CallXProofKind::SelectedRoute, {}, Data, 13);
}

TEST(SBFCallXQualification, IndexedArrayUsesTheSelectedWord) {
  Text Code{encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -32),
            encode(Opcode::CALL_IMM, 0, 1, 0, 3),
            encode(Opcode::LD_DW_REG, 2, 10, -24),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_IMM, 3, 0, 0, 1),
            encode(Opcode::LSH64_IMM, 3, 0, 0, 3)};
  llvm::append_range(Code, test::loadImm64(4, 0x19280));
  llvm::append_range(Code, Text{encode(Opcode::ADD64_REG, 4, 3),
                                encode(Opcode::LD_DW_REG, 5, 4, 16),
                                encode(Opcode::ST_DW_REG, 1, 5, 8),
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT)});
  std::array<uint8_t, 32> Data{};
  for (size_t I : {0u, 1u})
    llvm::support::endian::write64le(
        Data.data() + 16 + I * 8, kBytecodeStart + (14 + I) * kInstructionSize);
  check(Code, 4, CallXProofKind::SelectedRoute, {}, Data, 15);
  Code[6] = encode(Opcode::MOV64_IMM, 3);
  check(Code, 4, CallXProofKind::SelectedRoute, {}, Data, 14);
  Code[6] = encode(Opcode::MOV64_REG, 3, 2);
  check(Code, 4, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, ExplicitTagMustBelongToTheDroppedObject) {
  Text Code{encode(Opcode::CALL_IMM, 0, 1, 0, 14),
            encode(Opcode::MOV64_IMM, 6, 0, 0, 3),
            encode(Opcode::ST_DW_REG, 10, 6, -56),
            encode(Opcode::ST_DW_REG, 10, 0, -48),
            encode(Opcode::LD_DW_REG, 2, 10, -56),
            encode(Opcode::AND64_IMM, 2, 0, 0, 255),
            encode(Opcode::JNE64_IMM, 2, 0, 5, 3),
            encode(Opcode::LD_DW_REG, 6, 10, -48),
            encode(Opcode::LD_DW_REG, 1, 6, 8),
            encode(Opcode::LD_DW_REG, 2, 1),
            encode(Opcode::LD_DW_REG, 1, 6),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT),
            encode(Opcode::EXIT),
            encode(Opcode::EXIT)};
  llvm::append_range(Code, test::loadImm64(7, 0x19280)); // 15: constructor
  llvm::append_range(Code, Text{encode(Opcode::MOV64_IMM, 1, 0, 0, 24),
                                encode(Opcode::MOV64_IMM, 2, 0, 0, 8),
                                encode(Opcode::CALL_IMM, 0, 1, 0, 3),
                                encode(Opcode::ST_DW_REG, 0, 7, 8),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  llvm::append_range(Code, test::loadImm64(3, kHeapStart)); // 23
  llvm::append_range(
      Code,
      Text{encode(Opcode::LD_DW_REG, 0, 3), encode(Opcode::SUB64_REG, 0, 1),
           encode(Opcode::ST_DW_REG, 3, 0), encode(Opcode::EXIT),
           encode(Opcode::LD_B_REG, 5, 1), // 29: decoder
           encode(Opcode::JNE64_IMM, 5, 0, 5, 3),
           encode(Opcode::LD_DW_REG, 6, 1, 8), encode(Opcode::LD_DW_REG, 1, 6),
           encode(Opcode::LD_DW_REG, 4, 6, 8),
           encode(Opcode::LD_DW_REG, 3, 4, 32), encode(Opcode::CALL_REG, 3),
           encode(Opcode::EXIT), encode(Opcode::EXIT)});
  std::array<uint8_t, 40> Data{};
  llvm::copy(table(13, 29), Data.begin());
  llvm::support::endian::write64le(Data.data() + 32,
                                   kBytecodeStart + 37 * kInstructionSize);
  CallXQualificationOptions O;
  O.ProjectedMethods = false;
  check(Code, 11, CallXProofKind::SelectedRoute, O, Data, 13);
  check(Code, 35, CallXProofKind::PayloadBinding, O, Data, 37);
  auto Broken = Code;
  Broken[4] = encode(Opcode::LD_DW_REG, 2, 10, -64);
  check(Broken, 35, CallXProofKind::Unresolved, O, Data);
  Broken = Code;
  Broken[31] = encode(Opcode::LD_DW_REG, 6, 1, 16);
  check(Broken, 35, CallXProofKind::Unresolved, O, Data);
  O.BorrowedPayloads = false;
  check(Code, 35, CallXProofKind::Unresolved, O, Data);
}

TEST(SBFCallXQualification, RetryNonemptyInitializerBeforeReenteringLoop) {
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(Code,
                     Text{encode(Opcode::MOV64_IMM, 2, 0, 0, 8),
                          encode(Opcode::MOV64_REG, 3, 2),
                          encode(Opcode::JEQ64_IMM, 1, 0, 2, 0),
                          encode(Opcode::ADD64_IMM, 3, 0, 0, 8),
                          encode(Opcode::MOV64_REG, 4, 3),
                          encode(Opcode::JEQ64_REG, 2, 3, -6), // empty: retry
                          encode(Opcode::LD_DW_REG, 3, 7, 24),
                          encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(11, 12);
  check(Code, 9, CallXProofKind::SelectedRoute, {}, Data, 12);
  Code[5] = encode(Opcode::MOV64_REG, 3, 2);
  check(Code, 9, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, ResizeMustRuleOutSentinelOnAllNormalReturns) {
  Text Code{encode(Opcode::CALL_REG, 5), // force an open entry closure
            encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -32),
            encode(Opcode::MOV64_IMM, 4, 0, 0, 1),
            encode(Opcode::MOV64_IMM, 5, 0, 0, 1),
            encode(Opcode::CALL_IMM, 0, 1, 0, 8),
            encode(Opcode::LD_DW_REG, 2, 10, -32)};
  constexpr auto Sentinel = uint64_t(1) << 63;
  llvm::append_range(Code, test::loadImm64(3, Sentinel));
  llvm::append_range(
      Code, Text{encode(Opcode::JEQ64_REG, 2, 3, 1), encode(Opcode::EXIT)});
  llvm::append_range(
      Code, test::loadImm64(1, kBytecodeStart + 25 * kInstructionSize));
  llvm::append_range(Code, Text{encode(Opcode::CALL_IMM, 0, 1, 0, 9),
                                encode(Opcode::MOV64_REG, 6,
                                       1), // 14: preserve the destination
                                encode(Opcode::MOV64_REG, 7, 3)});
  llvm::append_range(Code, test::loadImm64(4, Sentinel));
  llvm::append_range(
      Code,
      Text{encode(Opcode::JEQ64_REG, 7, 4, 3), // 18: the rejected input
           encode(Opcode::ST_DW_REG, 6, 7), encode(Opcode::ST_DW_REG, 6, 2, 8),
           encode(Opcode::EXIT), encode(Opcode::JA, 0, 0, -1),
           encode(Opcode::CALL_REG, 4), // 23: nonreturning formatter
           encode(Opcode::JA, 0, 0, -1),
           encode(Opcode::CALL_REG, 3), // 25: released only by the error arm
           encode(Opcode::EXIT)});
  check(Code, 25, CallXProofKind::CapacityGuard);
  CallXQualificationOptions O;
  O.ValidByteVectors = false;
  check(Code, 25, CallXProofKind::Unresolved, O);
  for (size_t Slot : {14u, 18u, 19u, 20u}) {
    SCOPED_TRACE(Slot);
    auto Other = Code;
    Other[Slot] = encode(Opcode::MOV64_IMM, 5);
    check(Other, 25, CallXProofKind::Unresolved);
  }
  Code[22] = encode(Opcode::EXIT); // a second, unchecked return
  check(Code, 25, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, FreshRowsMustActuallyContainNullDrop) {
  Text Code{encode(Opcode::MOV64_IMM, 1, 0, 0, 8),
            encode(Opcode::MOV64_IMM, 2),
            encode(Opcode::ST_DW_REG, 10, 1, -40),
            encode(Opcode::ST_DW_REG, 10, 2, -32),
            encode(Opcode::ST_DW_REG, 10, 2, -48),
            encode(Opcode::MOV64_REG, 1, 10),
            encode(Opcode::ADD64_IMM, 1, 0, 0, -48),
            encode(Opcode::CALL_IMM, 0, 1, 0, 7),
            encode(Opcode::LD_DW_REG, 6, 10, -40),
            encode(Opcode::LD_DW_REG, 1, 6, 8),
            encode(Opcode::LD_DW_REG, 2, 1),
            encode(Opcode::JEQ64_IMM, 2, 0, 2),
            encode(Opcode::LD_DW_REG, 1, 6),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT)};
  llvm::append_range(Code, test::loadImm64(3, kHeapStart)); // 15
  llvm::append_range(Code, Text{encode(Opcode::LD_DW_REG, 0, 3),
                                encode(Opcode::ADD64_IMM, 0, 0, 0, -16),
                                encode(Opcode::ST_DW_REG, 3, 0),
                                encode(Opcode::ST_DW_REG, 1, 0, 8)});
  llvm::append_range(Code, test::loadImm64(4, 0x19280)); // 21
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 0, 4, 8),
                                encode(Opcode::EXIT), encode(Opcode::EXIT),
                                encode(Opcode::EXIT)});
  auto Data = table(25, 26);
  llvm::support::endian::write64le(Data.data(), 0);
  check(Code, 13, CallXProofKind::NullDropGuard, {}, Data);
  CallXQualificationOptions O;
  O.FreshAllocations = false;
  check(Code, 13, CallXProofKind::Unresolved, O, Data);
  auto Bad = Code;
  Bad[23] = encode(Opcode::ST_B_REG, 0, 4, 9);
  check(Bad, 13, CallXProofKind::Unresolved, {}, Data);
  check(Code, 13, CallXProofKind::SelectedRoute, {}, table(25, 26), 25);
}

TEST(SBFCallXQualification, ReportSeparatesSkippedAndProvedSites) {
  auto Code = test::loadImm64(4, kBytecodeStart + 5 * kInstructionSize);
  llvm::append_range(Code, Text{encode(Opcode::CALL_REG, 4),
                                encode(Opcode::CALL_REG, 5),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  AnalyzeOptions Opts;
  Opts.StopAfter = AnalysisStage::MedIR;
  auto P = analyze(test::makeImage(Code, {}), Opts);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  O.BorrowedFormatting = false;
  auto Q = qualifyCallX(*P, O);
  ASSERT_TRUE(bool(Q)) << llvm::toString(Q.takeError());
  auto JSON = callXQualificationJSON(*Q);
  EXPECT_EQ(JSON.getBoolean("conditional"), true);
  EXPECT_EQ(JSON.getBoolean("visit_budget_exhausted"), false);
  EXPECT_EQ(JSON.getInteger("site_count"), 2);
  EXPECT_EQ(JSON.getInteger("conditional_targets"), 1);
  EXPECT_EQ(JSON.getInteger("conditional_exclusions"), 0);
  EXPECT_EQ(JSON.getInteger("unresolved"), 1);
  const auto *Premises = JSON.getArray("enabled_premises");
  ASSERT_NE(Premises, nullptr);
  for (const auto &V : *Premises) {
    EXPECT_NE(V.getAsString(), "private_frames");
    EXPECT_NE(V.getAsString(), "borrowed_formatting");
  }
  auto *Sites = JSON.getArray("sites");
  ASSERT_TRUE(Sites && Sites->size() == 2);
  auto *First = (*Sites)[0].getAsObject();
  auto *Second = (*Sites)[1].getAsObject();
  ASSERT_TRUE(First && Second);
  EXPECT_EQ(First->getInteger("slot"), 2);
  EXPECT_EQ(First->getInteger("target_slot"), 5);
  EXPECT_EQ(First->getString("proof"), "selected_route");
  EXPECT_EQ(Second->getInteger("slot"), 3);
  EXPECT_FALSE(Second->getInteger("target_slot"));
  EXPECT_EQ(Second->getString("proof"), "unresolved");
}

TEST(SBFCallXQualification, NormalReturnCannotSkipAKnownFaultingCall) {
  Text Code{encode(Opcode::CALL_REG, 5)};
  llvm::append_range(Code, test::loadImm64(6, 0x19280));
  llvm::append_range(Code,
                     test::loadImm64(1, kBytecodeStart + 9 * kInstructionSize));
  llvm::append_range(Code,
                     Text{encode(Opcode::CALL_REG, 1),
                          encode(Opcode::LD_DW_REG, 2, 6, 24),
                          encode(Opcode::CALL_REG, 2), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), encode(Opcode::EXIT)});
  auto Data = table(9, 10);
  check(Code, 7, CallXProofKind::SelectedRoute, {}, Data, 10);
  for (uint64_t Bad :
       {uint64_t(0), uint64_t(kBytecodeStart + 2 * kInstructionSize)}) {
    SCOPED_TRACE(Bad);
    llvm::copy(test::loadImm64(1, Bad), Code.begin() + 3);
    check(Code, 7, CallXProofKind::Unresolved, {}, Data);
  }
}

TEST(SBFCallXQualification, CallbackBorrowsAnActualReferenceChain) {
  auto Code = test::loadImm64(7, 0x19280);
  llvm::append_range(Code, Text{encode(Opcode::MOV64_REG, 1, 10),
                                encode(Opcode::ADD64_IMM, 1, 0, 0, -96),
                                encode(Opcode::ST_DW_REG, 10, 1, -80),
                                encode(Opcode::ST_DW_REG, 10, 7, -72),
                                encode(Opcode::MOV64_REG, 6, 10),
                                encode(Opcode::ADD64_IMM, 6, 0, 0, -80),
                                encode(Opcode::ST_DW_REG, 10, 6, -64),
                                encode(Opcode::MOV64_REG, 3, 10),
                                encode(Opcode::ADD64_IMM, 3, 0, 0, -64)});
  llvm::append_range(
      Code, test::loadImm64(5, kBytecodeStart + 27 * kInstructionSize));
  llvm::append_range(Code, Text{encode(Opcode::ST_DW_REG, 10, 5, -8),
                                encode(Opcode::ST_DW_REG, 10, 3, -16)});
  llvm::append_range(Code,
                     test::loadImm64(2, 0x19280 + 40)); // different writer
  llvm::append_range(Code, Text{encode(Opcode::CALL_IMM, 0, 1, 0, 1),
                                encode(Opcode::EXIT),
                                encode(Opcode::ST_DW_REG, 10, 2, -24), // 19
                                encode(Opcode::ST_DW_REG, 10, 1, -32),
                                encode(Opcode::LD_DW_REG, 1, 3),
                                encode(Opcode::LD_DW_REG, 4, 3, 8),
                                encode(Opcode::MOV64_REG, 2, 10),
                                encode(Opcode::ADD64_IMM, 2, 0, 0, -64),
                                encode(Opcode::CALL_REG, 4),
                                encode(Opcode::EXIT),
                                encode(Opcode::LD_DW_REG, 6, 1), // 27: callback
                                encode(Opcode::LD_DW_REG, 1, 6),
                                encode(Opcode::LD_DW_REG, 3, 6, 8),
                                encode(Opcode::LD_DW_REG, 5, 3, 32),
                                encode(Opcode::CALL_REG, 5),
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT),
                                encode(Opcode::EXIT)});
  std::array<uint8_t, 72> Data{};
  llvm::copy(table(33, 34), Data.begin());
  llvm::support::endian::write64le(Data.data() + 32,
                                   kBytecodeStart + 35 * kInstructionSize);
  llvm::copy(table(36, 37), Data.begin() + 40);
  check(Code, 31, CallXProofKind::FormatterBinding, {}, Data, 35);
  for (unsigned Slot : {4u, 5u, 8u, 14u, 27u, 29u}) {
    SCOPED_TRACE(Slot);
    auto Bad = Code;
    Bad[Slot] = encode(Opcode::MOV64_IMM, 0);
    check(Bad, 31, CallXProofKind::Unresolved, {}, Data);
  }
  Code[5] = encode(Opcode::ST_B_REG, 10, 7, -72);
  check(Code, 31, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, BorrowedPartsMustSurviveBothGuestBoundaries) {
  Text Code{
      encode(Opcode::CALL_REG, 4), // an unknown caller, no entry-closure proof
      encode(Opcode::MOV64_REG, 1, 10),
      encode(Opcode::ADD64_IMM, 1, 0, 0, -64),
      encode(Opcode::MOV64_IMM, 2),
      encode(Opcode::ST_DW_REG, 1, 2),
      encode(Opcode::CALL_IMM, 0, 1, 0, 1),
      encode(Opcode::EXIT),
      encode(Opcode::MOV64_REG, 6, 1), // 7: keep the descriptor
      encode(Opcode::CALL_REG, 5),
      encode(Opcode::MOV64_REG, 1, 6),
      encode(Opcode::CALL_IMM, 0, 1, 0, 1),
      encode(Opcode::EXIT),
      encode(Opcode::LD_H_REG, 2, 1), // 12: test the borrowed count
      encode(Opcode::JEQ64_IMM, 2, 0, 1),
      encode(Opcode::CALL_REG, 3),
      encode(Opcode::EXIT)};
  check(Code, 14, CallXProofKind::PartsGuard);
  CallXQualificationOptions O;
  O.BorrowedFormatting = false;
  check(Code, 14, CallXProofKind::Unresolved, O);
  O.BorrowedFormatting = true;
  O.PrivateFrames = false;
  check(Code, 14, CallXProofKind::Unresolved, O);
  Code[8] = encode(Opcode::ST_B_REG, 6, 5, 1);
  check(Code, 14, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, GuardedPrivateWordsMustBeUnmodified) {
  Text Code{encode(Opcode::CALL_REG, 5),
            encode(Opcode::MOV64_IMM, 1),
            encode(Opcode::ST_DW_REG, 10, 1, -48),
            encode(Opcode::CALL_REG, 3),
            encode(Opcode::LD_DW_REG, 6, 10, -48),
            encode(Opcode::JNE64_IMM, 6, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 2, 7, 7),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT)};
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 8, CallXProofKind::VectorGuard);
  check(Code, 8, CallXProofKind::Unresolved, O);
  Code[3] = encode(Opcode::ST_B_REG, 10, 5, -46);
  check(Code, 8, CallXProofKind::Unresolved);

  // A repeated call on a guarded arm can also be ruled out locally.
  // Here there is no pair load or vector layout to rely on.
  Code[3] = encode(Opcode::CALL_REG, 2);
  Code[7] = encode(Opcode::MOV64_REG, 2, 7);
  check(Code, 8, CallXProofKind::LocalGuard);
  check(Code, 8, CallXProofKind::Unresolved, O);
  Code[1] = encode(Opcode::MOV64_IMM, 1, 0, 0, 1);
  check(Code, 8, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, HeapRangeNeedsAFullCursorCommit) {
  Text Code{encode(Opcode::CALL_REG, 5)};
  llvm::append_range(Code, test::loadImm64(3, kHeapStart));
  llvm::append_range(Code, Text{encode(Opcode::LD_DW_REG, 0, 3),
                                encode(Opcode::ADD64_IMM, 0, 0, 0, -24),
                                encode(Opcode::ST_DW_REG, 3, 0)});
  llvm::append_range(Code, test::loadImm64(4, uint64_t(1) << 63));
  llvm::append_range(
      Code, Text{encode(Opcode::JEQ64_REG, 0, 4, 1), encode(Opcode::EXIT),
                 encode(Opcode::LD_DW_REG, 3, 0, 7),
                 encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT)});
  check(Code, 11, CallXProofKind::BoxGuard);
  CallXQualificationOptions O;
  O.FreshAllocations = false;
  check(Code, 11, CallXProofKind::Unresolved, O);
  Code[5] = encode(Opcode::ST_B_REG, 3, 0);
  check(Code, 11, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, TaggedHelperMustWriteTheActualArgument) {
  Text Code{encode(Opcode::CALL_REG, 5),
            encode(Opcode::MOV64_REG, 6, 10),
            encode(Opcode::ADD64_IMM, 6, 0, 0, -48),
            encode(Opcode::MOV64_REG, 1, 6),
            encode(Opcode::CALL_IMM, 0, 1, 0, 3),
            encode(Opcode::MOV64_REG, 1, 6),
            encode(Opcode::CALL_IMM, 0, 1, 0, 4),
            encode(Opcode::EXIT),
            encode(Opcode::MOV64_IMM, 3), // 8: result producer
            encode(Opcode::ST_DW_REG, 1, 3),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 3, 1), // 11: consumer
            encode(Opcode::JEQ64_IMM, 3, 0, 2),
            encode(Opcode::LD_DW_REG, 2, 3, 7),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT)};
  check(Code, 14, CallXProofKind::TaggedGuard);
  CallXQualificationOptions O;
  O.PrivateFrames = false;
  check(Code, 14, CallXProofKind::Unresolved, O);
  Code[9] = encode(Opcode::ST_DW_REG, 1, 3, 8);
  check(Code, 14, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, ZeroSitesIsNotAnAnalysisFailure) {
  AnalyzeOptions Opts;
  Opts.StopAfter = AnalysisStage::MedIR;
  auto P = analyze(test::makeImage({encode(Opcode::EXIT)}, {}), Opts);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  auto Empty = qualifyCallX(*P);
  ASSERT_TRUE(bool(Empty)) << llvm::toString(Empty.takeError());
  EXPECT_TRUE(Empty->Sites.empty());
  EXPECT_EQ(callXQualificationJSON(*Empty).getInteger("unresolved"), 0);

  Opts.StopAfter = AnalysisStage::Verification;
  auto Low = analyze(test::makeImage({encode(Opcode::EXIT)}, {}), Opts);
  ASSERT_TRUE(bool(Low)) << llvm::toString(Low.takeError());
  auto Missing = qualifyCallX(*Low);
  ASSERT_FALSE(bool(Missing));
  EXPECT_EQ(llvm::toString(Missing.takeError()),
            "CALLX qualification requires MedIR");

  Opts.StopAfter = AnalysisStage::MedIR;
  auto Open = analyze(
      test::makeImage({encode(Opcode::CALL_IMM, 0, 2),
                       encode(Opcode::CALL_REG, 4), encode(Opcode::EXIT)},
                      {}),
      Opts);
  ASSERT_TRUE(bool(Open)) << llvm::toString(Open.takeError());
  auto Unclosed = qualifyCallX(*Open);
  ASSERT_FALSE(bool(Unclosed));
  EXPECT_EQ(llvm::toString(Unclosed.takeError()),
            "open call in the relocated CALLX closure");
}

TEST(SBFCallXQualification, SlotZeroIsAValidGuestTarget) {
  auto Code = test::loadImm64(4, kBytecodeStart);
  llvm::append_range(Code,
                     Text{encode(Opcode::CALL_REG, 4), encode(Opcode::EXIT)});
  check(Code, 2, CallXProofKind::SelectedRoute, {}, {}, 0);
}

TEST(SBFCallXQualification, SeparateGuardSlicesRevisitTheSameJoinedState) {
  // The unknown comparison has two equivalent inputs at the join.
  // Each call needs a separate complete traversal through that join.
  Text Code{encode(Opcode::CALL_REG, 5),
            encode(Opcode::JGT64_IMM, 7, 0, 1, 3),
            encode(Opcode::MOV64_REG, 8, 8),
            encode(Opcode::MOV64_IMM, 1),
            encode(Opcode::ST_DW_REG, 10, 1, -48),
            encode(Opcode::CALL_REG, 3),
            encode(Opcode::LD_DW_REG, 6, 10, -48),
            encode(Opcode::JNE64_IMM, 6, 0, 1),
            encode(Opcode::EXIT),
            encode(Opcode::LD_DW_REG, 2, 7, 7),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::LD_DW_REG, 2, 7, 7),
            encode(Opcode::CALL_REG, 2),
            encode(Opcode::EXIT)};
  check(Code, 10, CallXProofKind::VectorGuard);
  check(Code, 12, CallXProofKind::VectorGuard);
  Code[2] = encode(Opcode::JA, 0, 0, 6);
  check(Code, 10, CallXProofKind::Unresolved);
  check(Code, 12, CallXProofKind::Unresolved);
}

TEST(SBFCallXQualification, ProjectionRespectsAliasedSpillOverwrites) {
  // Both methods are in the same table. A store through a frame copy
  // replaces the original drop word before the reload and indirect call.
  auto Code = test::loadImm64(5, 0x19280);
  llvm::append_range(Code,
                     Text{encode(Opcode::MOV64_REG, 2, 5),
                          encode(Opcode::LD_DW_REG, 4, 2, 0),
                          encode(Opcode::ST_DW_REG, 10, 4, -8),
                          encode(Opcode::MOV64_REG, 6, 10),
                          encode(Opcode::LD_DW_REG, 3, 2, 24),
                          encode(Opcode::ST_DW_REG, 6, 3, -8),
                          encode(Opcode::LD_DW_REG, 4, 10, -8),
                          encode(Opcode::CALL_REG, 4), encode(Opcode::EXIT),
                          encode(Opcode::EXIT), // drop
                          encode(Opcode::LD_DW_REG, 3, 1, 24),
                          encode(Opcode::CALL_REG, 3), encode(Opcode::EXIT)});
  const auto Data = table(11, 12);
  check(Code, 9, CallXProofKind::SelectedRoute, {}, Data, 12);
  check(Code, 13, CallXProofKind::Unresolved, {}, Data);
  // A direct write has the same effect.
  Code[7] = encode(Opcode::ST_DW_REG, 10, 3, -8);
  check(Code, 13, CallXProofKind::Unresolved, {}, Data);
}

TEST(SBFCallXQualification, LateExclusionWithdrawsAConflictingRoute) {
  // The table is active but its only caller loads the drop, not the
  // method. The method's first CALLX is excluded by projection, after
  // route discovery. It cannot justify reaching the second CALLX.
  auto Code = test::loadImm64(5, 0x19280);
  llvm::append_range(Code, Text{encode(Opcode::LD_DW_REG, 2, 1, 7),
                                encode(Opcode::LD_DW_REG, 4, 2, 0),
                                encode(Opcode::CALL_REG, 4),
                                encode(Opcode::EXIT), encode(Opcode::EXIT)});
  llvm::append_range(Code,
                     test::loadImm64(8, kBytecodeStart + 6 * kInstructionSize));
  llvm::append_range(Code,
                     Text{encode(Opcode::LD_DW_REG, 3, 1, 0),
                          encode(Opcode::CALL_REG, 3),
                          encode(Opcode::CALL_REG, 8), encode(Opcode::EXIT)});
  const auto Data = table(6, 7);
  check(Code, 10, CallXProofKind::ProjectedDispatch, {}, Data);
  check(Code, 11, CallXProofKind::Unresolved, {}, Data);
  // A real demand for the method makes both calls possible again.
  Code[3] = encode(Opcode::LD_DW_REG, 4, 2, 24);
  check(Code, 10, CallXProofKind::Unresolved, {}, Data);
  check(Code, 11, CallXProofKind::SelectedRoute, {}, Data, 6);
}

TEST(SBFCallXQualification, SelectedRoutesAvoidExcludedCalls) {
  // Keeping private scalar fields is a stronger rule in the guard
  // solver than in path replay. The shorter path crosses an excluded
  // call. Both the predecessor walk and a helper return must avoid it.
  auto verify = [](const Text &Code, size_t Site, size_t Target,
                   size_t Excluded, size_t Detour) {
    SCOPED_TRACE(Site);
    AnalyzeOptions Opts;
    Opts.StopAfter = AnalysisStage::MedIR;
    auto P = analyze(test::makeImage(Code, {}), Opts);
    ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
    auto Q = qualifyCallX(*P);
    ASSERT_TRUE(bool(Q)) << llvm::toString(Q.takeError());
    auto At = [&](size_t Slot) {
      return llvm::find_if(Q->Sites,
                           [=](const auto &R) { return R.Slot == Slot; });
    };
    auto Guard = At(Excluded);
    auto Selected = At(Site);
    ASSERT_NE(Guard, Q->Sites.end());
    ASSERT_NE(Selected, Q->Sites.end());
    ASSERT_EQ(Guard->Kind, CallXProofKind::LocalGuard);
    ASSERT_EQ(Selected->Kind, CallXProofKind::SelectedRoute);
    EXPECT_EQ(Selected->TargetSlot, Target);
    EXPECT_FALSE(llvm::is_contained(Selected->Witness, Excluded));
    EXPECT_TRUE(llvm::is_contained(Selected->Witness, Detour));
  };

  Text Direct{encode(Opcode::CALL_REG, 5)};
  llvm::append_range(
      Direct, test::loadImm64(8, kBytecodeStart + 15 * kInstructionSize));
  llvm::append_range(
      Direct,
      Text{encode(Opcode::MOV64_IMM, 1), encode(Opcode::ST_DW_REG, 10, 1, -48),
           encode(Opcode::CALL_REG, 3), encode(Opcode::LD_DW_REG, 6, 10, -48),
           encode(Opcode::JEQ64_IMM, 6, 0, 2), encode(Opcode::CALL_REG, 3),
           encode(Opcode::JA, 0, 0, 3), encode(Opcode::MOV64_IMM, 1),
           encode(Opcode::MOV64_IMM, 2), encode(Opcode::MOV64_IMM, 3),
           encode(Opcode::CALL_REG, 8), encode(Opcode::EXIT),
           encode(Opcode::EXIT)});
  verify(Direct, 13, 15, 8, 10);
  // When the detour exits, the excluded arm is not a valid fallback.
  Direct[7] = encode(Opcode::JEQ64_IMM, 6, 0, 6);
  check(Direct, 13, CallXProofKind::Unresolved);

  Text Helper{encode(Opcode::CALL_REG, 5),
              encode(Opcode::MOV64_REG, 1, 10),
              encode(Opcode::ADD64_IMM, 1, 0, 0, -56),
              encode(Opcode::CALL_IMM, 0, 1, 0, 4),
              encode(Opcode::LD_DW_REG, 4, 10, -48),
              encode(Opcode::CALL_REG, 4),
              encode(Opcode::EXIT),
              encode(Opcode::EXIT)};
  llvm::append_range(Helper,
                     test::loadImm64(7, kBytecodeStart + 7 * kInstructionSize));
  llvm::append_range(
      Helper,
      Text{encode(Opcode::ST_DW_REG, 1, 7, 8), encode(Opcode::MOV64_IMM, 6),
           encode(Opcode::ST_DW_REG, 10, 6, -48), encode(Opcode::CALL_REG, 3),
           encode(Opcode::LD_DW_REG, 6, 10, -48),
           encode(Opcode::JEQ64_IMM, 6, 0, 2), encode(Opcode::CALL_REG, 3),
           encode(Opcode::EXIT), encode(Opcode::MOV64_IMM, 1),
           encode(Opcode::MOV64_IMM, 2), encode(Opcode::EXIT)});
  verify(Helper, 5, 7, 16, 18);
}

} // namespace
} // namespace neverd::sbf
