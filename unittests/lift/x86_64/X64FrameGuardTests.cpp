//===- X64FrameGuardTests.cpp - Frames with a cookie or a probe ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stack cookie and the page probe a compiler puts in a prologue hide
/// neither how many stack arguments a function takes nor that it is variadic.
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
#include <utility>
#include <vector>

namespace {
using namespace neverd;

using Bytes = std::vector<uint8_t>;

constexpr va_t Owner = 0x1000, Helper = 0x1100, Reader = 0x1200;
constexpr va_t Cookie = 0x3000, OtherCell = 0x3008;
constexpr size_t CodeBytes = 0x300;

/// The code of a routine at Owner.
struct Code {
  Bytes Data;

  Code &add(const Bytes &More) {
    Data.insert(Data.end(), More.begin(), More.end());
    return *this;
  }
  /// \p Opcode with the distance from its end to \p To.
  Code &to(const Bytes &Opcode, va_t To) {
    add(Opcode);
    const uint32_t Delta = uint32_t(To - (Owner + Data.size() + 4));
    return add({uint8_t(Delta), uint8_t(Delta >> 8), uint8_t(Delta >> 16),
                uint8_t(Delta >> 24)});
  }
  Code &call(va_t To) { return to({0xE8}, To); }
};

const Bytes Home2To4 = {0x48, 0x89, 0x54, 0x24, 0x10,  // mov [rsp+10h], rdx
                        0x4C, 0x89, 0x44, 0x24, 0x18,  // mov [rsp+18h], r8
                        0x4C, 0x89, 0x4C, 0x24, 0x20}; // mov [rsp+20h], r9
const Bytes Return = {0xC3};

struct Program {
  BinaryImage Image;
  LowFunc Body;

  explicit Program(const Code &C) {
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Entry = Owner;
    Segment Text;
    Text.VA = Owner;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(CodeBytes, 0xCC);
    Text.Size = Text.FileSz = CodeBytes;
    std::copy(C.Data.begin(), C.Data.end(), Text.Data.begin());
    for (const va_t At : {Helper, Reader})
      Text.Data[At - Owner] = 0xC3;
    Image.Segments.push_back(std::move(Text));
    Segment Data;
    Data.VA = Cookie;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.assign(0x10, 0x5A);
    Data.Size = Data.FileSz = Data.Data.size();
    Image.Segments.push_back(std::move(Data));
    Decoder Decode;
    EXPECT_TRUE(Decode.init(Image));
    Body = CFGBuilder().build(Image, Decode, Owner);
    EXPECT_TRUE(Body.hasCompleteLiftCoverage());
  }

  LocalRegisterEffect effect() const {
    return localRegisterEffect(Image, CallRegisterBodyView(Body));
  }
};

/// sub rsp, 38h; mov rax, [Cell]; xor rax, rsp; mov [rsp+28h], rax
Code &guarded(Code &C, va_t Cell) {
  return C.add({0x48, 0x83, 0xEC, 0x38})
      .to({0x48, 0x8B, 0x05}, Cell)
      .add({0x48, 0x33, 0xC4, 0x48, 0x89, 0x44, 0x24, 0x28});
}
/// mov rcx, [rsp+28h]; xor rcx, rsp; call Helper; add rsp, 38h; ret
Code &checked(Code &C) {
  return C.add({0x48, 0x8B, 0x4C, 0x24, 0x28, 0x48, 0x33, 0xCC})
      .call(Helper)
      .add({0x48, 0x83, 0xC4, 0x38})
      .add(Return);
}

TEST(X64FrameGuard, AStackCookieIsNoAddressOfTheFrame) {
  struct Case {
    const char *Name;
    va_t Cell;
    bool ACheck, Known;
  };
  for (const Case &K :
       {Case{"the image's cookie", Cookie, true, true},
        Case{"another cell", OtherCell, true, false},
        Case{"a routine that is no check", Cookie, false, false}}) {
    SCOPED_TRACE(K.Name);
    Code C;
    C.add(Home2To4);
    guarded(C, K.Cell).add({0x8B, 0x44, 0x24, 0x60}); // mov eax, [rsp+60h]
    Program P(checked(C));
    P.Image.DynInfo.SecurityCookieRVA = Cookie;
    if (K.ACheck)
      P.Image.DynInfo.SecurityCookieCheckVAs = {Helper};
    const LocalRegisterEffect Effect = P.effect();
    EXPECT_EQ(Effect.UnknownStackReads, !K.Known);
    if (!K.Known)
      continue;
    // The fifth argument, and none of those only stored to their home slots.
    EXPECT_EQ(Effect.StackArgs, 5);
    EXPECT_EQ(Effect.ExactStackArgs, 5);
    EXPECT_EQ(Effect.UnreadHomeSpills.size(), 3u);
  }
}

/// mov eax, 1038h; call Helper; sub rsp, rax
Code &probed(Code &C) {
  return C.add({0xB8, 0x38, 0x10, 0x00, 0x00})
      .call(Helper)
      .add({0x48, 0x2B, 0xE0});
}
/// add rsp, 1038h; ret
Code &released(Code &C) {
  return C.add({0x48, 0x81, 0xC4, 0x38, 0x10, 0x00, 0x00}).add(Return);
}

void nameProbe(BinaryImage &Image) {
  Symbol Probe;
  Probe.Name = "__chkstk";
  Probe.Addr = Helper;
  Probe.Origin = NameOrigin::Stated;
  Image.Symbols.push_back(std::move(Probe));
}

TEST(X64FrameGuard, AProbedFrameKeepsItsSize) {
  for (const bool Probe : {true, false}) {
    SCOPED_TRACE(Probe);
    Code C;
    C.add(Home2To4);
    // mov eax, [rsp+1068h]: the sixth argument.
    probed(C).add({0x8B, 0x84, 0x24, 0x68, 0x10, 0x00, 0x00});
    Program P(released(C));
    if (Probe)
      nameProbe(P.Image);
    const LocalRegisterEffect Effect = P.effect();
    EXPECT_EQ(Effect.UnknownStackReads, !Probe);
    if (!Probe)
      continue;
    EXPECT_EQ(Effect.StackArgs, 6);
    EXPECT_EQ(Effect.ExactStackArgs, 6);
    EXPECT_EQ(Effect.UnreadHomeSpills.size(), 3u);
  }
}

TEST(X64FrameGuard, AGuardedPrologueStartsAVariableArgumentList) {
  // Each hands the address of RDX's home slot on, behind its own prologue.
  for (const bool Probe : {false, true}) {
    SCOPED_TRACE(Probe);
    Code C;
    C.add(Home2To4);
    if (Probe)
      released(probed(C)
                   // lea rdx, [rsp+1048h]
                   .add({0x48, 0x8D, 0x94, 0x24, 0x48, 0x10, 0x00, 0x00})
                   .call(Reader));
    else
      checked(guarded(C, Cookie)
                  .add({0x48, 0x8D, 0x54, 0x24, 0x48}) // lea rdx, [rsp+48h]
                  .call(Reader));
    Program P(C);
    P.Image.DynInfo.SecurityCookieRVA = Cookie;
    if (Probe)
      nameProbe(P.Image);
    else
      P.Image.DynInfo.SecurityCookieCheckVAs = {Helper};
    EXPECT_EQ(P.effect().VariadicFrom, 1);
  }
}

/// lea rdx, [rsp+38h]; call Reader; add rsp, 28h, behind sub rsp, 28h: the
/// address of RDX's home slot handed on.
Code &handsTheListOn(Code &C) {
  return C.add({0x48, 0x83, 0xEC, 0x28})
      .add({0x48, 0x8D, 0x54, 0x24, 0x38})
      .call(Reader)
      .add({0x48, 0x83, 0xC4, 0x28});
}

TEST(X64FrameGuard, ALatePrologueStartsAVariableArgumentList) {
  // test rcx, rcx; je past the stores and the call: a function that leaves
  // early saves nothing on that way.
  Code C;
  C.add({0x48, 0x85, 0xC9, 0x74, 0x1D}).add(Home2To4);
  handsTheListOn(C).add(Return);
  EXPECT_EQ(Program(C).effect().VariadicFrom, 1);
}

TEST(X64FrameGuard, AListTheFunctionStepsThroughIsAVariableArgumentList) {
  Code C;
  C.add(Home2To4)
      .add({0x48, 0x8D, 0x44, 0x24, 0x10}) // lea rax, [rsp+10h]
      .add({0x45, 0x33, 0xC0})             // xor r8d, r8d
      .add({0x4C, 0x03, 0x00})             // add r8, [rax]
      .add({0x48, 0x83, 0xC0, 0x08})       // add rax, 8
      .add({0x48, 0xFF, 0xC9, 0x75, 0xF4}) // dec rcx; jne the read
      .add({0x49, 0x8B, 0xC0})             // mov rax, r8
      .add(Return);
  EXPECT_EQ(Program(C).effect().VariadicFrom, 1);
}

TEST(X64FrameGuard, AProbeLeavesTheArgumentsToBeStored) {
  // The stores come behind the probe, into the larger frame's home slots.
  for (const bool Probe : {true, false}) {
    SCOPED_TRACE(Probe);
    Code C;
    released(probed(C)
                 // mov [rsp+1048h], rdx; mov [rsp+1050h], r8
                 .add({0x48, 0x89, 0x94, 0x24, 0x48, 0x10, 0x00, 0x00})
                 .add({0x4C, 0x89, 0x84, 0x24, 0x50, 0x10, 0x00, 0x00})
                 // mov [rsp+1058h], r9; lea rdx, [rsp+1048h]
                 .add({0x4C, 0x89, 0x8C, 0x24, 0x58, 0x10, 0x00, 0x00})
                 .add({0x48, 0x8D, 0x94, 0x24, 0x48, 0x10, 0x00, 0x00})
                 .call(Reader));
    Program P(C);
    if (Probe)
      nameProbe(P.Image);
    EXPECT_EQ(P.effect().VariadicFrom, Probe ? 1 : -1);
  }
}

TEST(X64FrameGuard, AParameterWithAUseOfItsOwnIsNamed) {
  // The same stores and the same address, and one register read besides:
  // before the list, that is a use of a parameter the list starts behind.
  struct Case {
    const char *Name;
    Bytes Use;
    int From;
  };
  for (const Case &K :
       {Case{"none", {}, 1}, Case{"mov rax, rcx", {0x48, 0x8B, 0xC1}, 1},
        Case{"mov rax, r8", {0x49, 0x8B, 0xC0}, -1},
        Case{"mov rax, r9", {0x49, 0x8B, 0xC1}, -1}}) {
    SCOPED_TRACE(K.Name);
    Code C;
    C.add(Home2To4).add(K.Use);
    handsTheListOn(C).add(Return);
    EXPECT_EQ(Program(C).effect().VariadicFrom, K.From);
  }
}

} // namespace
