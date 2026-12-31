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
#include "neverd/ir/low/CallRegisterEffects.h"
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
    std::function<bool(const LowOp &)> ReturnsNoFloat = {},
    CallArgumentSetup *Local = nullptr) {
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
      if (Block.Ops[I].Opcode == NdOp::INDIR_CALL) {
        if (Local)
          *Local = Setups.inBlock(Block, I);
        return Setups.at(Block, I);
      }
  return std::nullopt;
}

/// RCX, RDX, R8 and R9, as the masks of a setup number them.
constexpr unsigned RCX = 1, RDX = 2, R8 = 4, R9 = 8, All = 15;

TEST(CallArgumentSetups, IntegerRegistersSetForTheCall) {
  struct Shape {
    const char *Name;
    Bytes Body;
    unsigned Held, Set;
    unsigned Updated = 0;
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
       All, RDX | R8},
      {"set on one way and read there",
       Frame +
           Bytes{0x85, 0xC9,       // test ecx, ecx
                 0x74, 0x08,       // je past the write
                 0xBA, 1, 0, 0, 0, // mov edx, 1
                 0x41, 0x89, 0xD2} // mov r10d, edx
           + CallAndLeave,
       All, 0},
      {"set on one way, left by a call on the other",
       callsOther(Frame) +
           Bytes{0x85, 0xC0,       // test eax, eax
                 0x74, 0x05,       // je past the write
                 0xBA, 1, 0, 0, 0} // mov edx, 1
           + CallAndLeave,
       0, 0},
      {"read as it arrived, changed on one way",
       Frame +
           Bytes{0xF6, 0xC1, 0x03,       // test cl, 3
                 0x74, 0x04,             // je past the mask
                 0x48, 0x83, 0xE1, 0xFC} // and rcx, -4
           + CallAndLeave,
       All, RCX, RCX},
      {"flags of what sets it are no use, a comparison is",
       Frame +
           Bytes{0x48, 0x83, 0xC2, 0x01, // add rdx, 1
                 0x49, 0x83, 0xC0, 0x01, // add r8, 1
                 0x4D, 0x85, 0xC0,       // test r8, r8
                 0x74, 0x00}             // je to the next
           + CallAndLeave,
       All, RDX, RDX},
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
       All, R9},
      {"read through and advanced by a loop",
       Frame +
           Bytes{0x48, 0x8B, 0x02,       // mov rax, [rdx]
                 0x48, 0x83, 0xC2, 0x08, // add rdx, 8
                 0x41, 0xFF, 0xC8,       // dec r8d
                 0x75, 0xF4}             // jne to the load
           + CallAndLeave,
       All, 0},
      {"advanced by a loop that does not read it",
       Frame +
           Bytes{0x48, 0x83, 0xC2, 0x08, // add rdx, 8
                 0x41, 0xFF, 0xC8,       // dec r8d
                 0x75, 0xF7}             // jne to the addition
           + CallAndLeave,
       All, RDX, RDX},
      {"walked to the end of its list",
       Frame +
           Bytes{0x48, 0x8B, 0x12, // mov rdx, [rdx]
                 0x48, 0x85, 0xD2, // test rdx, rdx
                 0x75, 0xF8}       // jne to the load
           + CallAndLeave,
       All, 0},
      {"loaded through itself",
       Frame + Bytes{0x48, 0x8B, 0x52, 0x08} // mov rdx, [rdx+8]
           + CallAndLeave,
       All, RDX},
      {"computed in steps",
       callsOther(Frame) +
           Bytes{0x44, 0x8B, 0x03,       // mov r8d, [rbx]
                 0x41, 0x83, 0xC0, 0x04, // add r8d, 4
                 0x41, 0xC1, 0xE0, 0x03} // shl r8d, 3
           + CallAndLeave,
       R8, R8, R8},
      {"stored between its steps",
       callsOther(Frame) +
           Bytes{0x44, 0x8B, 0x03,       // mov r8d, [rbx]
                 0x44, 0x89, 0x03,       // mov [rbx], r8d
                 0x41, 0x83, 0xC0, 0x04} // add r8d, 4
           + CallAndLeave,
       R8, 0},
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
    EXPECT_EQ(Setup->UpdatedForCall & All, S.Updated);
  }
}

TEST(CallArgumentSetups, AParameterChangedInItsRegister) {
  // test ecx, ecx; je past the next N bytes
  const auto Skips = [](uint8_t N) { return Bytes{0x85, 0xC9, 0x74, N}; };
  struct Shape {
    const char *Name;
    Bytes Body;
    unsigned Entered;
  };
  const Shape Shapes[] = {
      {"untouched", Frame + CallAndLeave, All},
      {"masked and tested on one way",
       Frame + Skips(6) +
           Bytes{0x48, 0x83, 0xE2, 0xFC, // and rdx, -4
                 0x74, 0x02} +           // je past the call
           CallAndLeave,
       All},
      {"advanced by a loop that reads it",
       Frame +
           Bytes{0x48, 0x8B, 0x02,       // mov rax, [rdx]
                 0x48, 0x83, 0xC2, 0x08, // add rdx, 8
                 0x41, 0xFF, 0xC8,       // dec r8d
                 0x75, 0xF4} +           // jne to the load
           CallAndLeave,
       All},
      {"set on one way",
       Frame + Skips(5) + Bytes{0xBA, 1, 0, 0, 0} + CallAndLeave, // mov edx, 1
       All & ~RDX},
      {"loaded through itself on one way",
       Frame + Skips(4) + Bytes{0x48, 0x8B, 0x52, 0x08} + // mov rdx, [rdx+8]
           CallAndLeave,
       All & ~RDX},
      {"a byte merged into it on one way",
       Frame + Skips(3) + Bytes{0x0F, 0x93, 0xC2} + CallAndLeave, // setae dl
       All & ~RDX},
      {"cleared on one way",
       Frame + Skips(2) + Bytes{0x31, 0xD2} + CallAndLeave, // xor edx, edx
       All & ~RDX},
      {"changed behind a call on one way",
       callsOther(Frame + Skips(5)) + Bytes{0x48, 0x83, 0xE2, 0xFC} +
           CallAndLeave,
       0},
  };
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    const auto Setup = setupOf(S.Body);
    ASSERT_TRUE(Setup);
    EXPECT_EQ(Setup->Entered & All, S.Entered);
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
    EXPECT_EQ(Setup->Entered & All, 0u);
  }
}

TEST(CallArgumentSetups, EveryPredecessorMustIdentifyOneBlock) {
  // movsd xmm0, [rcx]; mov edx, 1; test ecx, ecx; je to the next instruction
  const Bytes Before = Frame + Bytes{0xF2, 0x0F, 0x10, 0x01, 0xBA, 1,   0,
                                     0,    0,    0x85, 0xC9, 0x74, 0x00};
  const auto Seen = setupOf(Before + CallAndLeave);
  ASSERT_TRUE(Seen);
  EXPECT_EQ(Seen->SetForCall & All, RDX);
  EXPECT_EQ(Seen->Vectors[0], 8u);
  EXPECT_TRUE(Seen->FirstVectorMayBeResult);
  for (const bool Duplicate : {false, true}) {
    SCOPED_TRACE(Duplicate);
    const auto Change = [Duplicate](LowFunc &F) {
      LowBlock &Call = F.Blocks.at(1);
      if (Duplicate)
        Call.Id = F.Blocks.front().Id;
      else
        Call.Preds.push_back(-1);
    };
    const auto Setup = setupOf(Before + CallAndLeave, Change);
    ASSERT_TRUE(Setup);
    EXPECT_EQ(Setup->Held & All, 0u);
    EXPECT_EQ(Setup->SetForCall & All, 0u);
    EXPECT_EQ(Setup->Entered & All, 0u);
    EXPECT_EQ(Setup->Vectors[0], 0u);
    EXPECT_EQ(Setup->VectorsForCall, 0u);
    EXPECT_FALSE(Setup->FirstVectorMayBeResult);
    // A complete definition after the join still answers that register.
    const auto After =
        setupOf(Before + Bytes{0xB9, 3, 0, 0, 0} + CallAndLeave, Change);
    ASSERT_TRUE(After);
    EXPECT_EQ(After->Held & All, RCX);
    EXPECT_EQ(After->SetForCall & All, RCX);
    EXPECT_EQ(After->HeldBytes[0], 4u);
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

TEST(CallArgumentSetups, AWin64ScalarForwardsLowerIntegerSlots) {
  const Bytes LoadFloat = {0xF3, 0x0F, 0x10, 0x1A};  // movss xmm3,[rdx]
  const Bytes LoadDouble = {0xF2, 0x0F, 0x10, 0x1A}; // movsd xmm3,[rdx]
  const Bytes LoadVector = {0x0F, 0x10, 0x1A};       // movups xmm3,[rdx]
  const Bytes StoreFloat = {0xF3, 0x0F, 0x11, 0x19}; // movss [rcx],xmm3
  const Bytes SetThird = {0x41, 0xB8, 1, 0, 0, 0};   // mov r8d,1
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Slots = TRI.integerArgumentLayout(Image.Format).Registers;
  const auto Family = gprFamilyOf(Image.Arch, Slots[2]);
  ASSERT_TRUE(Family);
  const GPRFamilyMask Third = GPRFamilyMask{1} << *Family;
  const auto Check = [&](const Bytes &Before, bool Forwarded) {
    SCOPED_TRACE(::testing::PrintToString(Before));
    auto Setup = setupOf(Before + CallAndLeave, [&](LowFunc &F) {
      const auto Effect = localRegisterEffect(Image, F);
      const auto Summary =
          solveCallRegisterEffects({{F.Entry, Effect}}, Third, Third);
      ASSERT_TRUE(Summary.EntryReads.count(F.Entry));
      EXPECT_EQ(Summary.EntryReads.at(F.Entry)[*Family],
                Forwarded ? TRI.PointerSize : 0);
    });
    ASSERT_TRUE(Setup);
  };
  Check(Frame + LoadFloat, true);
  Check(Frame + LoadDouble, true);
  Check(Frame + LoadFloat + StoreFloat, false);
  Check(Frame + LoadVector, false);
  Check(Frame + SetThird + LoadDouble, false);
  Check(callsOther(Frame) + LoadFloat, false);
}

TEST(CallArgumentSetups, AWin64StackWordCanForwardTheFourthRegister) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Slots = TRI.integerArgumentLayout(Image.Format).Registers;
  const auto Family = gprFamilyOf(Image.Arch, Slots[3]);
  ASSERT_TRUE(Family);
  const GPRFamilyMask Fourth = GPRFamilyMask{1} << *Family;
  const auto Check = [&](const Bytes &Body, bool Forwarded) {
    SCOPED_TRACE(::testing::PrintToString(Body));
    const auto Setup = setupOf(Body, [&](LowFunc &F) {
      const auto Summary = solveCallRegisterEffects(
          {{F.Entry, localRegisterEffect(Image, F)}}, Fourth, Fourth);
      ASSERT_TRUE(Summary.EntryReads.count(F.Entry));
      EXPECT_EQ(Summary.EntryReads.at(F.Entry)[*Family],
                Forwarded ? TRI.PointerSize : 0);
    });
    ASSERT_TRUE(Setup);
  };
  const Bytes Fifth = {0x48, 0xC7, 0x44, 0x24, 0x20, 29, 0, 0, 0};
  const Bytes ShortFifth = {0xC7, 0x44, 0x24, 0x20, 29, 0, 0, 0};
  const Bytes Home = {0x48, 0xC7, 0x44, 0x24, 0x18, 29, 0, 0, 0};
  const Bytes SetFourth = {0x41, 0xB9, 11, 0, 0, 0};
  const Bytes Reload = {0x48, 0x8B, 0x44, 0x24, 0x20};
  const Bytes Address = {0x48, 0x8D, 0x54, 0x24, 0x20};
  const Bytes After = {0x48, 0x83, 0xC4, 0x28, 0xC3};
  Check(Frame + Fifth + CallAndLeave, true);
  Check(Frame + ShortFifth + CallAndLeave, true);
  // One edge changes SP. A transient exact offset from the first visit
  // to the join cannot establish a word in the final frame.
  const Bytes Split = {0x85, 0xD2, 0x74, 0x04, 0x48, 0x83, 0xEC, 0x10};
  Check(Frame + Split + Fifth + CallAndLeave, false);
  Check(Frame + Home + CallAndLeave, false);
  Check(Frame + Fifth + SetFourth + CallAndLeave, false);
  Check(Frame + Fifth + Reload + CallAndLeave, false);
  Check(Frame + Fifth + Address + CallAndLeave, false);
  Check(Frame + Fifth + Bytes{0x8B, 0x44, 0x24, 0x24} + CallAndLeave, false);
  // An eight-byte load from the last home slot ends immediately before
  // the first outgoing word. Moving it one byte up reads that word too.
  const Bytes LastHome = {0x4C, 0x8B, 0x5C, 0x24, 0x18};
  const Bytes Straddles = {0x4C, 0x8B, 0x5C, 0x24, 0x19};
  const Bytes Wide = {0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x18};
  const Bytes FloatLoad = {0xDD, 0x44, 0x24, 0x1C};
  const Bytes WithinHome = {0x44, 0x8B, 0x54, 0x24, 0x1C};
  Check(Frame + Fifth + LastHome + CallAndLeave, true);
  Check(Frame + Fifth + Straddles + CallAndLeave, false);
  Check(Frame + Fifth + Wide + WithinHome + CallAndLeave, false);
  Check(Frame + Fifth + FloatLoad + CallAndLeave, false);
  // A later store that edits part of the word is not a scalar setup.
  // An adjacent store or one overwritten by the setup is harmless.
  const Bytes EditLow = {0xC7, 0x44, 0x24, 0x1F, 1, 0, 0, 0};
  const Bytes EditHigh = {0xC7, 0x44, 0x24, 0x24, 1, 0, 0, 0};
  Check(Frame + Fifth + Home + CallAndLeave, true);
  Check(Frame + EditLow + Fifth + CallAndLeave, true);
  Check(Frame + Fifth + EditLow + CallAndLeave, false);
  Check(Frame + Fifth + EditHigh + CallAndLeave, false);
  // fld1; fstp qword [rsp+28] and vcvtps2ph [rsp+28],xmm4,0.
  const Bytes FloatEdit = {0xD9, 0xE8, 0xDD, 0x5C, 0x24, 0x1C};
  const Bytes Halves = {0xC4, 0xE3, 0x79, 0x1D, 0x64, 0x24, 0x1C, 0};
  Check(Frame + Fifth + FloatEdit + CallAndLeave, false);
  Check(Frame + Fifth + Halves + CallAndLeave, false);
  // At rsp+24 only the YMM form writes into the outgoing word.
  const Bytes FourHalves = {0xC4, 0xE3, 0x79, 0x1D, 0x64, 0x24, 0x18, 0};
  const Bytes EightHalves = {0xC4, 0xE3, 0x7D, 0x1D, 0x64, 0x24, 0x18, 0};
  Check(Frame + Fifth + FourHalves + CallAndLeave, true);
  Check(Frame + Fifth + EightHalves + CallAndLeave, false);
  Check(Frame + Fifth + Bytes{0xFF, 0x10} + Reload + After, false);
  Check(callsOther(Frame + Fifth) + CallAndLeave, false);
  Check(callsOther(Frame) + Fifth + CallAndLeave, false);
}

TEST(CallArgumentSetups, AResultCopyCannotBorrowAPreCallWidth) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const Bytes Load = {0xF2, 0x0F, 0x10, 0x02}; // movsd xmm0,[rdx]
  const Bytes Copy = {0x0F, 0x28, 0xD8};       // movaps xmm3,xmm0
  for (bool AcrossCall : {false, true}) {
    SCOPED_TRACE(AcrossCall);
    const auto Before = AcrossCall ? callsOther(Frame + Load) : Frame + Load;
    CallArgumentSetup Local;
    const auto Setup =
        setupOf(Before + Copy + CallAndLeave, [](LowFunc &) {}, {}, &Local);
    ASSERT_TRUE(Setup);
    const auto Expected = AcrossCall ? TRI.FPABIRegWidth : sizeof(double);
    EXPECT_EQ(Setup->Vectors[3], Expected);
    EXPECT_EQ(Local.Vectors[3], Expected);
  }
}

TEST(CallArgumentSetups, LocalVectorSetupStopsAtTheJoin) {
  // Both arms prepare XMM1. Only XMM2 is written in the call block.
  const Bytes Both = {0x85, 0xC9, 0x74, 0x06,  // test ecx,ecx / je second
                      0xF2, 0x0F, 0x10, 0x0A,  // movsd xmm1,[rdx]
                      0xEB, 0x04,              // jmp join
                      0xF2, 0x0F, 0x10, 0x09,  // movsd xmm1,[rcx]
                      0xF3, 0x0F, 0x10, 0x12}; // movss xmm2,[rdx]
  CallArgumentSetup Local;
  const auto All =
      setupOf(Frame + Both + CallAndLeave, [](LowFunc &) {}, {}, &Local);
  ASSERT_TRUE(All);
  EXPECT_EQ(All->Vectors[1], 8u);
  EXPECT_EQ(All->Vectors[2], 4u);
  EXPECT_EQ(Local.Vectors[1], 0u);
  EXPECT_EQ(Local.Vectors[2], 4u);
  EXPECT_EQ(Local.VectorsForCall, 1u << 2);
  EXPECT_FALSE(Local.FirstVectorMayBeResult);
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
