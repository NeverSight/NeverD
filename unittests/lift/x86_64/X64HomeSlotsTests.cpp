//===- X64HomeSlotsTests.cpp - Reads of homed register arguments ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tells the store by which MSVC makes room for a local in an argument's home
/// slot from the store of an argument some code reads there.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/X86/X64HomeSlots.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

using Bytes = std::vector<uint8_t>;

constexpr va_t Owner = 0x1000, First = 0x1100, Second = 0x1200;
constexpr size_t CodeBytes = 0x300;

Bytes operator+(Bytes A, const Bytes &B) {
  A.insert(A.end(), B.begin(), B.end());
  return A;
}

/// `call To`, or `jmp`, as the bytes that follow \p Before in the routine at
/// \p Entry.
Bytes to(va_t Entry, const Bytes &Before, va_t To, uint8_t Opcode = 0xE8) {
  const uint32_t Delta = uint32_t(To - (Entry + Before.size() + 5));
  return Before + Bytes{Opcode, uint8_t(Delta), uint8_t(Delta >> 8),
                        uint8_t(Delta >> 16), uint8_t(Delta >> 24)};
}

const Bytes HomeR8 = {0x4C, 0x89, 0x44, 0x24, 0x18}; // mov [rsp+18h], r8
/// The same behind `sub rsp, 28h`, with a dword local cleared in the slot and
/// its address in RCX.
const Bytes ShareSlot =
    HomeR8 + Bytes{0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
                   0x83, 0x64, 0x24, 0x40,
                   0x00,                           // and dword [rsp+40h], 0
                   0x48, 0x8D, 0x4C, 0x24, 0x40};  // lea rcx, [rsp+40h]
const Bytes ReturnLocal = {0x8B, 0x44, 0x24, 0x40, // mov eax, [rsp+40h]
                           0x48, 0x83, 0xC4, 0x28, 0xC3}; // add rsp, 28h; ret
/// `sub rsp, 28h` and the end of a routine that starts with it.
const Bytes Frame = {0x48, 0x83, 0xEC, 0x28};
const Bytes Leave = {0x48, 0x83, 0xC4, 0x28, 0xC3};

/// inc dword [rcx]; mov eax, [rcx]; ret
const Bytes ReadsLowHalf = {0xFF, 0x01, 0x8B, 0x01, 0xC3};
/// mov eax, [rcx]; add eax, [rcx+4]; ret
const Bytes ReadsBothHalves = {0x8B, 0x01, 0x03, 0x41, 0x04, 0xC3};

/// Routines at their addresses in a Windows x64 image.
struct Program {
  BinaryImage Image;
  std::map<va_t, LowFunc> Bodies;

  explicit Program(const std::map<va_t, Bytes> &Routines) {
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Entry = Owner;
    Segment Code;
    Code.VA = Owner;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data.assign(CodeBytes, 0xCC);
    Code.Size = Code.FileSz = Code.Data.size();
    for (const auto &[At, Body] : Routines)
      std::copy(Body.begin(), Body.end(), Code.Data.begin() + (At - Owner));
    Image.Segments.push_back(std::move(Code));
    Decoder Decode;
    EXPECT_TRUE(Decode.init(Image));
    for (const auto &[At, Body] : Routines) {
      LowFunc F = CFGBuilder().build(Image, Decode, At);
      EXPECT_TRUE(F.hasCompleteLiftCoverage()) << std::hex << At;
      Bodies.emplace(At, std::move(F));
    }
  }

  X64ArgumentReads reads() const {
    return X64ArgumentReads(
        Image, [this](va_t Entry,
                      llvm::function_ref<void(CallRegisterBodyView)> Visit) {
          if (const auto Body = Bodies.find(Entry); Body != Bodies.end())
            Visit(CallRegisterBodyView(Body->second));
        });
  }

  /// The bytes of \p Register the owner takes from its caller, once the
  /// pipeline has settled what its slot's readers read.
  unsigned takes(uint64_t Register = x86reg::R8) const {
    std::map<va_t, LocalRegisterEffect> Effects;
    LocalRegisterEffectRefs Views;
    for (const auto &[Entry, Body] : Bodies)
      Views[Entry] =
          &Effects
               .emplace(Entry,
                        localRegisterEffect(Image, CallRegisterBodyView(Body)))
               .first->second;
    X64ArgumentReads Reads = reads();
    for (auto &[Entry, Effect] : settleX64HomeSpills(Views, Reads))
      Effects[Entry] = std::move(Effect);
    return solveCallRegisterEffects(Effects, 0xF07, 0x306)
        .EntryReads.at(Owner)[Register / 8];
  }
};

TEST(X64HomeSlots, ALocalInTheSlotLeavesTheArgumentUnread) {
  struct Shape {
    const char *Name;
    Bytes Body;
    unsigned Takes;
  };
  const Shape Shapes[] = {
      {"the local's own bytes",
       HomeR8 + Bytes{0x83, 0x64, 0x24, 0x18, 0x00,  // and dword [rsp+18h], 0
                      0x8B, 0x44, 0x24, 0x18, 0xC3}, // mov eax, [rsp+18h]; ret
       0},
      {"a byte the local leaves",
       HomeR8 + Bytes{0x83, 0x64, 0x24, 0x18, 0x00, // and dword [rsp+18h], 0
                      0x48, 0x8B, 0x44, 0x24, 0x18, // mov rax, [rsp+18h]
                      0xC3},
       8},
      {"a way around the local's store",
       HomeR8 + Bytes{0x85, 0xC9,             // test ecx, ecx
                      0x74, 0x06,             // je past the store
                      0x48, 0x83, 0x64, 0x24, // and qword [rsp+18h], 0
                      0x18, 0x00,             //
                      0x48, 0x8B, 0x44, 0x24, // mov rax, [rsp+18h]
                      0x18, 0xC3},
       8},
      {"a store that may be another slot's",
       HomeR8 + Bytes{0x48, 0x8D, 0x44, 0x24, 0x18, // lea rax, [rsp+18h]
                      0x48, 0x8D, 0x54, 0x24, 0x08, // lea rdx, [rsp+8]
                      0x85, 0xC9,                   // test ecx, ecx
                      0x48, 0x0F, 0x44, 0xC2,       // cmove rax, rdx
                      0x48, 0x83, 0x20, 0x00,       // and qword [rax], 0
                      0x48, 0x8B, 0x44, 0x24, 0x18, // mov rax, [rsp+18h]
                      0xC3},
       8}};
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    EXPECT_EQ(Program({{Owner, S.Body}}).takes(), S.Takes);
  }
}

TEST(X64HomeSlots, ARoutineHandedTheSlotDecidesByWhatItReads) {
  // KxWaitForLockOwnerShipWithIrql clears four bytes of R8's slot and hands
  // KeYieldProcessorEx their address, which counts there.  A structure of two
  // ints passed by value starts the same way, its first member set to 0, and
  // the routine reads the second as the caller passed it.
  const Bytes Shares = to(Owner, ShareSlot, First) + ReturnLocal;
  struct Reader {
    const char *Name;
    std::map<va_t, Bytes> Routines;
    unsigned Takes;
  };
  const Reader Readers[] = {
      {"the local", {{First, ReadsLowHalf}}, 0},
      {"both members", {{First, ReadsBothHalves}}, 8},
      {"the slot at once", {{First, {0x48, 0x8B, 0x01, 0xC3}}}, 8},
      {"by a routine of its own",
       {{First, to(First, Frame, Second) + Leave}, {Second, ReadsLowHalf}},
       0},
      {"both by a routine of its own",
       {{First, to(First, Frame, Second) + Leave}, {Second, ReadsBothHalves}},
       8},
      {"the second member's address passed on",
       {{First, to(First, Frame + Bytes{0x48, 0x83, 0xC1, 0x04}, // add rcx, 4
                   Second) +
                    Leave},
        {Second, ReadsLowHalf}},
       8},
      {"by a jump",
       {{First, to(First, {}, Second, 0xE9)}, {Second, ReadsLowHalf}},
       0},
      {"behind a call that leaves RBX",
       {{First, to(First,
                   {0x53,                   // push rbx
                    0x48, 0x83, 0xEC, 0x20, // sub rsp, 20h
                    0x48, 0x89, 0xCB},      // mov rbx, rcx
                   Second) +
                    Bytes{0x03, 0x43, 0x04, // add eax, [rbx+4]
                          0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3}},
        {Second, ReadsLowHalf}},
       8},
      {"by an index of two",
       {{First, {0x83, 0xE2, 0x01, 0x8B, 0x04, 0x91, 0xC3}}}, // [rcx+rdx*4]
       8},
      {"an address kept",
       {{First, {0x48, 0x89, 0x0A, 0xC3}}}, // mov [rdx], rcx
       8},
      {"an address handed back",
       {{First, {0x48, 0x89, 0xC8, 0xC3}}}, // mov rax, rcx
       8},
      {"code the image has none of", {}, 8},
  };
  for (const Reader &R : Readers) {
    SCOPED_TRACE(R.Name);
    std::map<va_t, Bytes> Routines = R.Routines;
    Routines.emplace(Owner, Shares);
    EXPECT_EQ(Program(Routines).takes(), R.Takes);
  }
}

TEST(X64HomeSlots, AClearedSlotHoldsNoArgumentToHandOn) {
  const Bytes Clears =
      HomeR8 + Bytes{0x48, 0x83, 0xEC, 0x28,             // sub rsp, 28h
                     0x48, 0x83, 0x64, 0x24, 0x40, 0x00, // and qword [slot], 0
                     0x48, 0x8D, 0x4C, 0x24, 0x40};      // lea rcx, [slot]
  const Program P({{Owner, to(Owner, Clears, First) + ReturnLocal},
                   {First, ReadsBothHalves}});
  const auto Spills =
      x64HomeSpills(P.Image, CallRegisterBodyView(P.Bodies.at(Owner)));
  ASSERT_EQ(Spills.size(), 1u);
  EXPECT_EQ(Spills[0].Position, 2u);
  EXPECT_FALSE(Spills[0].Read);
  EXPECT_TRUE(Spills[0].Readers.empty());
  EXPECT_EQ(P.takes(), 0u);
}

TEST(X64HomeSlots, AnAddressLeftByOneCallReachesTheNext) {
  // The compiler knows that the first routine leaves RCX and does not set it
  // again for the second, which reads the bytes the local leaves.
  for (const bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    const Program P(
        {{Owner, to(Owner, to(Owner, ShareSlot, First), Second) + ReturnLocal},
         {First, ReadsLowHalf},
         {Second, Wide ? ReadsBothHalves : ReadsLowHalf}});
    const auto Spills =
        x64HomeSpills(P.Image, CallRegisterBodyView(P.Bodies.at(Owner)));
    ASSERT_EQ(Spills.size(), 1u);
    EXPECT_FALSE(Spills[0].Read);
    const std::vector<AddressedSlotRead> Expected = {{First, 0, 4, 8},
                                                     {Second, 0, 4, 8}};
    EXPECT_EQ(Spills[0].Readers, Expected);
    EXPECT_EQ(P.takes(), Wide ? 8u : 0u);
  }
}

TEST(X64HomeSlots, CodeNoOneNamesMayReadTheSlot) {
  const Program P(
      {{Owner, ShareSlot + Bytes{0xFF, 0x12} /* call [rdx] */ + ReturnLocal}});
  const auto Spills =
      x64HomeSpills(P.Image, CallRegisterBodyView(P.Bodies.at(Owner)));
  ASSERT_EQ(Spills.size(), 1u);
  EXPECT_TRUE(Spills[0].Read);
  EXPECT_EQ(P.takes(), 8u);
}

TEST(X64HomeSlots, AnAddressOfOneSlotLeadsToTheOthers) {
  // The first local's address goes to a routine of the image, or to code no
  // one names, which may step on to the next slot as va_arg does.
  const Bytes HomesBoth =
      Bytes{0x48, 0x89, 0x54, 0x24, 0x10} /* mov [rsp+10h], rdx */ + ShareSlot;
  const Program Seen({{Owner, to(Owner, HomesBoth, First) + ReturnLocal},
                      {First, ReadsLowHalf}});
  EXPECT_EQ(Seen.takes(x86reg::RDX), 0u);
  EXPECT_EQ(Seen.takes(x86reg::R8), 0u);
  const Program Unseen(
      {{Owner, HomesBoth + Bytes{0xFF, 0x13} /* call [rbx] */ + ReturnLocal}});
  EXPECT_EQ(Unseen.takes(x86reg::RDX), 8u);
  EXPECT_EQ(Unseen.takes(x86reg::R8), 8u);
  // One that reads the eight bytes ahead of the address reads the other
  // argument.
  const Program Back(
      {{Owner, to(Owner, HomesBoth, First) + ReturnLocal},
       {First, {0x48, 0x8B, 0x41, 0xF8, 0xC3}}}); // mov rax, [rcx-8]
  EXPECT_EQ(Back.takes(x86reg::RDX), 8u);
  EXPECT_EQ(Back.takes(x86reg::R8), 0u);
}

TEST(X64HomeSlots, ARoutineThatPassesAMovingAddressToItselfEnds) {
  // sub rsp, 28h; add rcx, 8; call itself; add rsp, 28h; ret: the routine
  // reads none of the bytes itself, and each turn asks about others.
  const Bytes Moves =
      to(First, Frame + Bytes{0x48, 0x83, 0xC1, 0x08}, First) + Leave;
  const Program P(
      {{Owner, to(Owner, ShareSlot, First) + ReturnLocal}, {First, Moves}});
  X64ArgumentReads Reads = P.reads();
  EXPECT_FALSE(Reads.leavesUnread({First, 0, 4, 8}));
}

} // namespace
