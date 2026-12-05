//===- RegistrationConditionalReturnTests.cpp - Bound return proofs -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Returning cleanup and scalar values share the current invocation's inputs.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/low/X86/RegistrationABIPrivate.h"
#include "../../../lib/ir/low/X86/RegistrationConditionalFrame.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::registration_state;

namespace {

BinaryImage returnImage(va_t Base, const std::vector<uint8_t> &OtherReturn) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = Base + 0x1000;
  Segment Text;
  Text.VA = Image.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  // cmp dword ptr [esp+4], 0; jnz other; mov eax, 37; ret;
  // other: mov eax, 91; <OtherReturn>
  Text.Data = {0x83, 0x7c, 0x24, 0x04, 0x00, 0x75, 0x06, 0xb8, 37,
               0x00, 0x00, 0x00, 0xc3, 0xb8, 91,   0x00, 0x00, 0x00};
  Text.Data.insert(Text.Data.end(), OtherReturn.begin(), OtherReturn.end());
  Text.Size = Text.FileSz = Text.Data.size();
  Section Code;
  Code.VA = Text.VA;
  Code.Size = Code.FileSz = Text.Size;
  Code.Flags = Text.Flags;
  Image.Sections.push_back(Code);
  Image.Segments.push_back(std::move(Text));
  return Image;
}

} // namespace

TEST(RegistrationConditionalReturn, ReadsSubwordsOnlyInsideBoundArguments) {
  // The PE32 caller supplies a single initialized DWORD.
  for (uint8_t Displacement : {4, 5, 7, 8}) {
    for (bool Word : {false, true}) {
      SCOPED_TRACE(::testing::Message() << +Displacement << " " << Word);
      auto Image = returnImage(0x400000, {0xc3});
      auto &Text = Image.Segments.front();
      // call reader; ret; reader: movzx eax, byte/word ptr [esp+disp]; ret
      Text.Data = {0xe8,
                   1,
                   0,
                   0,
                   0,
                   0xc3,
                   0x0f,
                   uint8_t(Word ? 0xb7 : 0xb6),
                   0x44,
                   0x24,
                   Displacement,
                   0xc3};
      Image.Sections.front().Size = Image.Sections.front().FileSz = Text.Size =
          Text.FileSz = Text.Data.size();
      LowOp Call;
      Call.Addr = Image.Entry;
      Call.Seq = 0;
      Call.Opcode = NdOp::CALL;
      Call.addInput(NdVar::cst(Image.Entry + 6, 4));
      FrameState Parent;
      Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
          FrameValue::frame(-64);
      constexpr uint32_t Input = 0x80007f01;
      Parent.store(-64, 4, FrameValue::constant(Input));
      const std::set<int32_t> Initialized{-64, -63, -62, -61};
      size_t Work = 0;
      std::optional<FrameValue> Returned;
      BoundPlainCalleeEffect Effect;
      ConditionalCallResult Invocation;
      const bool Fits = Displacement + (Word ? 2 : 1) <= 8;
      ASSERT_EQ(registration_abi::hasConditionalCallFrame(
                    Image, Call, Parent, Work, &Initialized, &Returned, &Effect,
                    nullptr, &Invocation),
                Fits);
      if (Fits) {
        EXPECT_EQ(Returned,
                  FrameValue::constant((Input >> (8 * (Displacement - 4))) &
                                       (Word ? UINT16_MAX : UINT8_MAX)));
        EXPECT_TRUE(Effect.ImageReads.empty());
        EXPECT_EQ(Effect.StackPopBytes, 0u);
        ASSERT_TRUE(Invocation.Dispatch);
        EXPECT_EQ(Invocation.Dispatch->ArgumentEnd,
                  4 + Displacement + (Word ? 2 : 1));
      } else {
        EXPECT_FALSE(Returned);
        EXPECT_FALSE(Invocation.Dispatch);
      }
    }
  }
}

TEST(RegistrationConditionalReturn, BoundPathsDoNotBorrowAnIndependentABI) {
  for (va_t Base : {0x400000u, 0x18000000u})
    for (bool IndirectTail : {false, true}) {
      SCOPED_TRACE(Base);
      SCOPED_TRACE(IndirectTail);
      const auto Image =
          returnImage(Base, IndirectTail ? std::vector<uint8_t>{0xff, 0xe2}
                                         : std::vector<uint8_t>{0xc2, 4, 0});
      // The target has no uniform input-independent return contract.
      EXPECT_FALSE(getCheckedX86CalleeStackPop(Image, Image.Entry));
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(NdVar::cst(Image.Entry, 4));
      FrameState Parent;
      Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
          FrameValue::frame(-64);
      const std::set<int32_t> Initialized{-64, -63, -62, -61};
      // Reverse and repeat inputs against one image. A target-only memo must
      // not lend a previous invocation's chosen return to another caller.
      for (unsigned Input : {0, 1, 2, 1, 0, 2})
        for (bool EffectRequested : {false, true}) {
          SCOPED_TRACE(Input);
          SCOPED_TRACE(EffectRequested);
          Parent.store(-64, 4,
                       Input == 2 ? FrameValue{} : FrameValue::constant(Input));
          size_t Work = 0;
          std::optional<FrameValue> Returned = FrameValue::constant(999);
          BoundPlainCalleeEffect Effect;
          Effect.StackPopBytes = 999;
          ConditionalCallResult Invocation{999, FrameValue::constant(999)};
          const bool Valid = registration_abi::hasConditionalCallFrame(
              Image, Call, Parent, Work, &Initialized, &Returned,
              EffectRequested ? &Effect : nullptr, nullptr, &Invocation);
          const bool Expected = Input == 0 || (Input == 1 && !IndirectTail);
          ASSERT_EQ(Valid, Expected);
          if (!Expected) {
            EXPECT_FALSE(Returned);
            EXPECT_FALSE(Invocation.StackPopBytes);
            EXPECT_FALSE(Invocation.ReturnValue);
            if (EffectRequested)
              EXPECT_EQ(Effect.StackPopBytes, 0u);
            continue;
          }
          EXPECT_EQ(Returned, FrameValue::constant(Input ? 91 : 37));
          EXPECT_EQ(Invocation.StackPopBytes, Input ? 4u : 0u);
          EXPECT_EQ(Invocation.ReturnValue, Returned);
          if (EffectRequested)
            EXPECT_EQ(Effect.StackPopBytes, Input ? 4u : 0u);
          ASSERT_GT(Work, 0u);
          ASSERT_LT(Work, limits::kMaxRegistrationEHStateWork);
          size_t Exact = limits::kMaxRegistrationEHStateWork - Work;
          EXPECT_TRUE(registration_abi::hasConditionalCallFrame(
              Image, Call, Parent, Exact, &Initialized, &Returned,
              EffectRequested ? &Effect : nullptr, nullptr, &Invocation));
          EXPECT_EQ(Exact, limits::kMaxRegistrationEHStateWork);
          EXPECT_EQ(Invocation.StackPopBytes, Input ? 4u : 0u);
          size_t Short = limits::kMaxRegistrationEHStateWork - Work + 1;
          EXPECT_FALSE(registration_abi::hasConditionalCallFrame(
              Image, Call, Parent, Short, &Initialized, &Returned,
              EffectRequested ? &Effect : nullptr, nullptr, &Invocation));
          EXPECT_FALSE(Returned);
          EXPECT_FALSE(Invocation.StackPopBytes);
          EXPECT_FALSE(Invocation.ReturnValue);
        }
      EXPECT_FALSE(getCheckedX86CalleeStackPop(Image, Image.Entry));
    }
}

TEST(RegistrationConditionalReturn, AllReachedReturnsMustRestoreTheFrame) {
  const std::vector<std::vector<uint8_t>> Returns{
      {0xc3},                   // Same cleanup, different scalar result.
      {0xcb},                   // A far return is not a near-call return.
      {0x83, 0xc4, 4, 0xc3},    // Unrestored ESP.
      {0xbb, 1, 0, 0, 0, 0xc3}, // Unrestored EBX.
      {0xc7, 4, 0x24, 0, 0, 0, 0, 0xc3}, // Overwritten caller PC.
      {0xeb, 0xfe}}; // A closed loop has no ordinary result.
  for (size_t Mode = 0; Mode != Returns.size(); ++Mode) {
    SCOPED_TRACE(Mode);
    const auto Image = returnImage(0x400000, Returns[Mode]);
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(NdVar::cst(Image.Entry, 4));
    FrameState Parent;
    Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(-64);
    Parent.store(-64, 4, Mode == 0 ? FrameValue{} : FrameValue::constant(1));
    const std::set<int32_t> Initialized{-64, -63, -62, -61};
    size_t Work = 0;
    BoundPlainCalleeEffect Effect;
    std::optional<FrameValue> Returned = FrameValue::constant(999);
    ConditionalCallResult Invocation{999, FrameValue::constant(999)};
    const bool Valid = registration_abi::hasConditionalCallFrame(
        Image, Call, Parent, Work, &Initialized, &Returned, &Effect, nullptr,
        &Invocation);
    ASSERT_EQ(Valid, Mode == 0);
    if (Valid) {
      EXPECT_EQ(Effect.StackPopBytes, 0u);
      EXPECT_EQ(Returned, FrameValue{});
      EXPECT_EQ(Invocation.StackPopBytes, 0u);
      EXPECT_EQ(Invocation.ReturnValue, Returned);
    } else {
      EXPECT_FALSE(Returned);
      EXPECT_FALSE(Invocation.StackPopBytes);
      EXPECT_FALSE(Invocation.ReturnValue);
    }
  }
}

TEST(RegistrationConditionalReturn, ReadsSubwordsOfOneBoundCallerArgument) {
  struct Read {
    uint8_t Opcode;
    uint8_t Displacement;
    std::optional<uint32_t> Expected;
  };
  // MOVZX EAX,byte/word ptr [ESP+disp8]; RET. The caller supplies its
  // third argument only, and can change its value at each invocation.
  const Read Reads[] = {{0xb6, 12, 0x78},
                        {0xb6, 15, 0x12},
                        {0xb7, 13, 0x3456},
                        {0xb7, 15, std::nullopt},
                        {0xb6, 16, std::nullopt}};
  for (const auto &Read : Reads) {
    SCOPED_TRACE(::testing::Message() << unsigned(Read.Opcode) << " at "
                                      << unsigned(Read.Displacement));
    auto Image = returnImage(0x400000, {0xc3});
    auto &Text = Image.Segments.front();
    Text.Data = {0x0f, Read.Opcode, 0x44, 0x24, Read.Displacement, 0xc3};
    Image.Sections.front().Size = Image.Sections.front().FileSz = Text.Size =
        Text.FileSz = Text.Data.size();
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(NdVar::cst(Image.Entry, 4));
    FrameState Parent;
    Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(-64);
    Parent.store(-56, 4, FrameValue::constant(0x12345678));
    const std::set<int32_t> Initialized{-56, -55, -54, -53};
    std::optional<FrameValue> Returned;
    size_t Work = 0;
    EXPECT_EQ(registration_abi::hasConditionalCallFrame(
                  Image, Call, Parent, Work, &Initialized, &Returned),
              Read.Expected.has_value());
    if (Read.Expected) {
      EXPECT_EQ(Returned, FrameValue::constant(*Read.Expected));
      Parent.store(-56, 4, FrameValue::imageAddress(0x401234));
      EXPECT_TRUE(registration_abi::hasConditionalCallFrame(
          Image, Call, Parent, Work, &Initialized, &Returned));
      ASSERT_TRUE(Returned);
      EXPECT_FALSE(Returned->Constant);
      EXPECT_FALSE(Returned->ImageAddress);
    }
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}
