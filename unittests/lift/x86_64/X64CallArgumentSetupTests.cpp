//===- X64CallArgumentSetupTests.cpp - What code sets for a call ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Finds what every way to a call through memory leaves in its argument
/// registers, and tells it from what the code or an earlier call left there.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallArgumentSetup.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

using Bytes = std::vector<uint8_t>;

constexpr va_t Entry = 0x1000, Other = 0x1080;
constexpr size_t CodeBytes = 0x100;

Bytes operator+(Bytes A, const Bytes &B) {
  A.insert(A.end(), B.begin(), B.end());
  return A;
}

/// sub rsp, 28h ... call [rax]; add rsp, 28h; ret
const Bytes Frame = {0x48, 0x83, 0xEC, 0x28};
const Bytes CallAndLeave = {0xFF, 0x10, 0x48, 0x83, 0xC4, 0x28, 0xC3};

/// `call Other` behind \p Before at the start of the function.
Bytes callsOther(const Bytes &Before) {
  const auto Delta = uint32_t(Other - (Entry + Before.size() + 5));
  return Before + Bytes{0xE8, uint8_t(Delta), uint8_t(Delta >> 8),
                        uint8_t(Delta >> 16), uint8_t(Delta >> 24)};
}

/// The setup of the only call through memory of the routine \p Body, whose
/// lifted form \p Change may change, where \p ReturnsNoFloat knows its calls.
std::optional<CallArgumentSetup> setupOf(
    const Bytes &Body,
    llvm::function_ref<void(LowFunc &)> Change = [](LowFunc &) {},
    std::function<bool(const LowOp &)> ReturnsNoFloat = {}) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Entry = Entry;
  Segment Code;
  Code.VA = Entry;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.assign(CodeBytes, 0xCC);
  Code.Size = Code.FileSz = Code.Data.size();
  std::copy(Body.begin(), Body.end(), Code.Data.begin());
  Code.Data[Other - Entry] = 0xC3;
  Image.Segments.push_back(std::move(Code));
  Decoder Decode;
  if (!Decode.init(Image))
    return std::nullopt;
  LowFunc F = CFGBuilder().build(Image, Decode, Entry);
  if (!F.hasCompleteLiftCoverage())
    return std::nullopt;
  Change(F);
  CallArgumentSetups Setups(F.Blocks, getTargetRegInfo(Image.Arch),
                            Image.Format, std::move(ReturnsNoFloat));
  for (const LowBlock &Block : F.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (Block.Ops[I].Opcode == NdOp::INDIR_CALL)
        return Setups.at(Block, I);
  return std::nullopt;
}

/// RCX, RDX, R8 and R9, as the masks of a setup number them.
constexpr unsigned RCX = 1, RDX = 2, R8 = 4, R9 = 8, All = 15;

TEST(CallArgumentSetups, IntegerRegistersSetForTheCall) {
  struct Shape {
    const char *Name;
    Bytes Body;
    unsigned Held, Set;
  };
  const Shape Shapes[] = {
      {"both set",
       Frame +
           Bytes{0xFF, 0xC1, // inc ecx
                 0x8B, 0xD1} // mov edx, ecx
           + CallAndLeave,
       All, RDX},
      {"what an earlier call left is not the caller's",
       callsOther(Frame) + Bytes{0xBA, 1, 0, 0, 0} // mov edx, 1
           + CallAndLeave,
       RDX, RDX},
      {"set on one way of two",
       Frame +
           Bytes{0x85, 0xC9,             // test ecx, ecx
                 0x74, 0x05,             // je past the write
                 0xBA, 1, 0, 0, 0,       // mov edx, 1
                 0x41, 0xB8, 2, 0, 0, 0} // mov r8d, 2
           + CallAndLeave,
       All, R8},
      {"set on both",
       Frame +
           Bytes{0x85, 0xC9,       // test ecx, ecx
                 0x74, 0x07,       // je to the other write
                 0xBA, 1, 0, 0, 0, // mov edx, 1
                 0xEB, 0x05,       // jmp past it
                 0xBA, 2, 0, 0, 0} // mov edx, 2
           + CallAndLeave,
       All, RDX},
      {"set before a loop that keeps it",
       Frame +
           Bytes{0x41, 0xB9, 3, 0, 0, 0, // mov r9d, 3
                 0xFF, 0xC9,             // dec ecx
                 0x75, 0xFC}             // jne to the decrement
           + CallAndLeave,
       All, RCX | R9},
      {"a byte keeps what lies above it",
       callsOther(Frame) + Bytes{0xB2, 1} // mov dl, 1
           + CallAndLeave,
       0, RDX},
      {"so does one merged into the register",
       callsOther(Frame) + Bytes{0x0F, 0x93, 0xC2} // setae dl
           + CallAndLeave,
       0, RDX},
      {"merged into a value of the caller's",
       callsOther(Frame) +
           Bytes{0xBA, 1, 0, 0, 0, // mov edx, 1
                 0x0F, 0x93, 0xC2} // setae dl
           + CallAndLeave,
       RDX, RDX}};
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    const auto Setup = setupOf(S.Body);
    ASSERT_TRUE(Setup);
    EXPECT_EQ(Setup->Held & All, S.Held);
    EXPECT_EQ(Setup->SetForCall & All, S.Set);
  }
}

TEST(CallArgumentSetups, TheWidestValueOfARegister) {
  // mov edx, 1 on one way and lea rdx, [rsp] on the other, then mov r8d, 2
  const auto Setup = setupOf(
      Frame + Bytes{0x85, 0xC9, 0x74, 0x07, 0xBA, 1,    0, 0, 0, 0xEB, 0x04,
                    0x48, 0x8D, 0x14, 0x24, 0x41, 0xB8, 2, 0, 0, 0} +
      CallAndLeave);
  ASSERT_TRUE(Setup);
  EXPECT_EQ(Setup->HeldBytes[0], 8u); // as the function was entered
  EXPECT_EQ(Setup->HeldBytes[1], 8u);
  EXPECT_EQ(Setup->HeldBytes[2], 4u);

  // movzx rdx, cl computes all of RDX.
  const auto Widened =
      setupOf(Frame + Bytes{0x48, 0x0F, 0xB6, 0xD1} + CallAndLeave);
  ASSERT_TRUE(Widened);
  EXPECT_EQ(Widened->HeldBytes[1], 8u);

  // movzx edx, dl computes four bytes, two of which mov dx, 5 or add dx, 5
  // computes anew.
  for (const Bytes &Word :
       {Bytes{0x66, 0xBA, 5, 0}, Bytes{0x66, 0x83, 0xC2, 5}}) {
    const auto Narrow =
        setupOf(Frame + Bytes{0x0F, 0xB6, 0xD2} + Word + CallAndLeave);
    ASSERT_TRUE(Narrow);
    EXPECT_EQ(Narrow->HeldBytes[1], 4u);
  }
}

TEST(CallArgumentSetups, NothingIsKnownBehindAnUnseenWay) {
  // mov edx, 1; test ecx, ecx; je to the next instruction
  const Bytes Body =
      Frame + Bytes{0xBA, 1, 0, 0, 0, 0x85, 0xC9, 0x74, 0x00} + CallAndLeave;
  const auto Seen = setupOf(Body);
  ASSERT_TRUE(Seen);
  EXPECT_EQ(Seen->Held & All, All);
  EXPECT_EQ(Seen->SetForCall & All, RDX);
  // The block of the call, entered by a handler or by a jump out of sight.
  for (const bool Handler : {false, true}) {
    SCOPED_TRACE(Handler);
    const auto Setup = setupOf(Body, [&](LowFunc &F) {
      LowBlock &Call = F.Blocks.at(1);
      if (Handler)
        Call.ExceptionalPreds.emplace_back();
      else
        Call.Preds.clear();
    });
    ASSERT_TRUE(Setup);
    EXPECT_EQ(Setup->Held & All, 0u);
    EXPECT_EQ(Setup->SetForCall & All, 0u);
  }
}

TEST(CallArgumentSetups, VectorRegistersSetForTheCall) {
  const Bytes LoadsFirst = {0xF2, 0x0F, 0x10, 0x02};  // movsd xmm0, [rdx]
  const Bytes LoadsDouble = {0xF2, 0x0F, 0x10, 0x0A}; // movsd xmm1, [rdx]
  const Bytes LoadsFloat = {0xF3, 0x0F, 0x10, 0x0A};  // movss xmm1, [rdx]
  const Bytes KeepsDouble = {0xF2, 0x0F, 0x11, 0x4C, 0x24, 0x20}; // of xmm1
  // test ecx, ecx; je past the next four bytes, or past them and the jump by
  // which they pass over as many of the other way
  const Bytes Skips = {0x85, 0xC9, 0x74, 0x04};
  const Bytes Either = {0x85, 0xC9, 0x74, 0x06};
  const auto Over = [](uint8_t Other) { return Bytes{0xEB, Other}; };
  struct Shape {
    const char *Name;
    Bytes Body;
    std::array<unsigned, 3> Vectors;
    /// Of those, the ones only the call reads.
    unsigned ForCall;
    bool FirstMayBeResult;
  };
  const Shape Shapes[] = {
      {"none", Frame + CallAndLeave, {0, 0, 0}, 0, false},
      {"a double", Frame + LoadsDouble + CallAndLeave, {0, 8, 0}, 2, false},
      {"a float", Frame + LoadsFloat + CallAndLeave, {0, 4, 0}, 2, false},
      {"the first", Frame + LoadsFirst + CallAndLeave, {8, 0, 0}, 1, true},
      {"set and used",
       Frame + LoadsDouble + Bytes{0xF2, 0x0F, 0x59, 0xC1} // mulsd xmm0, xmm1
           + CallAndLeave,
       {8, 8, 0},
       1,
       true},
      {"a double by way of another register",
       Frame + LoadsDouble + Bytes{0x0F, 0x28, 0xC1} // movaps xmm0, xmm1
           + CallAndLeave,
       {8, 8, 0},
       1,
       true},
      {"a vector copied on its way",
       Frame +
           Bytes{0x0F, 0x10, 0x12, // movups xmm2, [rdx]
                 0x0F, 0x11, 0x11} // movups [rcx], xmm2
           + CallAndLeave,
       {0, 0, 0},
       0,
       false},
      {"a vector only the call can read",
       Frame + Bytes{0x0F, 0x10, 0x12} // movups xmm2, [rdx]
           + CallAndLeave,
       {0, 0, 16},
       4,
       false},
      {"before another call",
       callsOther(Frame + LoadsDouble) + CallAndLeave,
       {0, 0, 0},
       0,
       true},
      {"the result of another call, kept",
       callsOther(Frame) +
           Bytes{0xF2, 0x0F, 0x11, 0x44, 0x24, 0x20} // movsd [rsp+20h], xmm0
           + CallAndLeave,
       {8, 0, 0},
       0,
       true},
      {"a narrow one",
       callsOther(Frame) +
           Bytes{0xF3, 0x0F, 0x11, 0x44, 0x24, 0x20} // movss [rsp+20h], xmm0
           + CallAndLeave,
       {4, 0, 0},
       0,
       true},
      {"on one way of two",
       Frame + Skips + LoadsDouble + CallAndLeave,
       {0, 0, 0},
       0,
       false},
      {"the first on one way of two",
       Frame + Skips + LoadsFirst + CallAndLeave,
       {0, 0, 0},
       0,
       false},
      {"a double or a float",
       Frame + Either + LoadsDouble + Over(4) + LoadsFloat + CallAndLeave,
       {0, 4, 0},
       2,
       false},
      {"a float or a double",
       Frame + Either + LoadsFloat + Over(4) + LoadsDouble + CallAndLeave,
       {0, 4, 0},
       2,
       false},
      {"set, or what another call left",
       callsOther(Frame + Either + LoadsDouble + Over(5)) + CallAndLeave,
       {0, 0, 0},
       0,
       false},
      {"set, or what another call left, and kept",
       callsOther(Frame + Either + LoadsDouble + Over(5)) + KeepsDouble +
           CallAndLeave,
       {0, 0, 0},
       0,
       false}};
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    const auto Setup = setupOf(S.Body);
    ASSERT_TRUE(Setup);
    for (size_t K = 0; K < S.Vectors.size(); ++K)
      EXPECT_EQ(Setup->Vectors[K], S.Vectors[K]) << K;
    EXPECT_EQ(Setup->VectorsForCall, S.ForCall);
    EXPECT_EQ(Setup->FirstVectorMayBeResult, S.FirstMayBeResult);
  }
}

TEST(CallArgumentSetups, OnlyACalleeThatWritesItReturnsAFloat) {
  // call other; call [rax], where only Known tells what the first leaves.
  for (const bool Known : {false, true}) {
    const auto Setup = setupOf(
        callsOther(Frame) + CallAndLeave, [](LowFunc &) {},
        [&](const LowOp &Call) {
          return Known && Call.Inputs[0].isConst() &&
                 Call.Inputs[0].Offset == Other;
        });
    ASSERT_TRUE(Setup);
    EXPECT_NE(Setup->FirstVectorMayBeResult, Known);
  }
}

} // namespace
