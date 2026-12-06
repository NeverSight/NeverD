//===- RegistrationConditionalSEHTests.cpp - Bound SEH scalar results -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind initialized inputs and ordinary return values of authored SEH helpers.
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/low/X86/RegistrationABIPrivate.h"
#include "../../../lib/ir/low/X86/RegistrationConditionalFrame.h"
#include "../../../lib/ir/low/X86/RegistrationOriginalImage.h"
#include "RegistrationSEH4SharedTestUtils.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/X86/X86RegistrationSEHBoundCall.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/BinaryFormat/COFF.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <vector>

namespace {
using namespace neverd;
using namespace neverd::registration_state;

struct ScalarSEHFixture {
  BinaryImage Image;
  FrameState Parent;
  LowOp Call;
  std::set<int32_t> Initialized;
  size_t ReturnOffset = 0;

  ScalarSEHFixture(uint32_t Base, std::initializer_list<uint8_t> Body)
      : Image(registration_test::sharedSEH4Image(Base, false)) {
    auto &Text = Image.Segments.front().Data;
    std::fill(Text.begin() + 12, Text.begin() + 0x80, 0xcc);
    std::vector<uint8_t> Code(Body);
    // Keep the shared frame protocol; only the authored ordinary body varies.
    Code.insert(Code.end(), {0xc7, 0x45, 0xfc, 0xfe, 0xff, 0xff, 0xff});
    const size_t Exit = 12 + Code.size();
    Code.push_back(0xe8);
    Code.resize(Code.size() + 4);
    writeLE<uint32_t>(Code.data() + Code.size() - 4,
                      uint32_t(0x150 - Exit - 5));
    ReturnOffset = 12 + Code.size();
    Code.push_back(0xc3);
    std::copy(Code.begin(), Code.end(), Text.begin() + 12);
    Text[0x300] = 0xe8;
    writeLE<uint32_t>(Text.data() + 0x301, uint32_t(-0x305));
    Text[0x305] = 0xc3;
    Image.Symbols.push_back(Symbol::makeFunc(Base + 0x1300));
    Image.ExceptionMetadata = {};
    coff_loader::parseX86RegistrationExceptions(Image);
    Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(-64);
    Parent.store(-64, 4, FrameValue::constant(37));
    for (int32_t Byte = -64; Byte != -60; ++Byte)
      Initialized.insert(Byte);
    Call.Opcode = NdOp::CALL;
    Call.Addr = Base + 0x1300;
    Call.Seq = 0;
    Call.Output = NdVar::reg(x86reg::RAX, 4);
    Call.addInput(NdVar::cst(Base + 0x1000, 4));
  }
};

struct HeaderReadSEHFixture : ScalarSEHFixture {
  HeaderReadSEHFixture(uint32_t Base, uint16_t Count, bool FixedResult)
      : ScalarSEHFixture(Base,
                         {0xff, 0x75, 8, 0xe8, 0x6c, 1, 0, 0, 0x83, 0xc4, 4}) {
    // Forward the actual image argument to an ordinary helper. Its immutable
    // NumberOfSections read must not become a layout-independent SEH result.
    std::vector<uint8_t> Helper = {0x55, 0x8b, 0xec, 0x8b, 0x45,
                                   8,    0x0f, 0xb7, 0};
    if (FixedResult)
      Helper.insert(Helper.end(), {0xb8, 37, 0, 0, 0});
    Helper.insert(Helper.end(), {0x5d, 0xc3});
    std::copy(Helper.begin(), Helper.end(),
              Image.Segments.front().Data.begin() + 0x180);
    Image.Symbols.push_back(Symbol::makeFunc(Base + 0x1180));
    Segment Header;
    Header.VA = Base;
    Header.Size = Header.FileSz = 0x400;
    Header.Flags = SegmentFlags::Readable;
    Header.Data.resize(Header.Size);
    writeLE<uint16_t>(Header.Data.data(), 0x5a4d);
    writeLE<uint32_t>(Header.Data.data() + 0x3c, 0x80);
    writeLE<uint32_t>(Header.Data.data() + 0x80, 0x4550);
    writeLE<uint16_t>(Header.Data.data() + 0x86, Count);
    Section HeaderSection;
    HeaderSection.VA = Base;
    HeaderSection.Size = HeaderSection.FileSz = Header.Size;
    HeaderSection.Flags = Header.Flags;
    Image.Segments.push_back(std::move(Header));
    Image.Sections.push_back(std::move(HeaderSection));
    Parent.store(-64, 4, FrameValue::imageAddress(Base + 0x86));
  }
};

void bindBorrowedFilter(ScalarSEHFixture &F, int32_t Disposition,
                        uint8_t Increment,
                        std::initializer_list<uint8_t> Handler) {
  const uint32_t Base = F.Image.Base;
  auto &Text = F.Image.Segments.front().Data;
  // Add to the caller's word and return the signed disposition in EAX.
  const uint8_t Filter[] = {0x8b, 0x4d, 8,    0x8b, 1, 0x83, 0xc0, Increment,
                            0x89, 1,    0xb8, 0,    0, 0,    0,    0xc3};
  std::copy(std::begin(Filter), std::end(Filter), Text.begin() + 0x60);
  writeLE<uint32_t>(Text.data() + 0x6b, uint32_t(Disposition));
  std::copy(Handler.begin(), Handler.end(), Text.begin() + 0x70);
  auto &Data = F.Image.Segments.back().Data;
  writeLE<uint32_t>(Data.data() + 0x114, Base + 0x1060);
  writeLE<uint32_t>(Data.data() + 0x118, Base + 0x1070);
  F.Image.ExceptionMetadata = {};
  coff_loader::parseX86RegistrationExceptions(F.Image);
  F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
      FrameValue::frame(-200);
  F.Parent.store(-200, 4, FrameValue::frame(-28));
  F.Parent.store(-28, 4, FrameValue::constant(0));
  for (int32_t Offset : {-200, -28})
    for (int32_t Byte = Offset; Byte < Offset + 4; ++Byte)
      F.Initialized.insert(Byte);
}

void bindRetainedProtocolStorage(ScalarSEHFixture &F, uint32_t Base) {
  auto &Image = F.Image;
  auto &Text = Image.Segments.front().Data;
  const uint8_t Checker[] = {0x3b, 0x0d, 0, 0, 0, 0, 0x75, 32, 0xc3};
  std::copy(std::begin(Checker), std::end(Checker), Text.begin() + 0x280);
  writeLE<uint32_t>(Text.data() + 0x282, Base + 0x2080);
  // The authored root also reads the current cookie before returning its
  // scalar argument. The read must keep protocol identity, never cookie bits.
  writeLE<uint32_t>(Text.data() + 14, Base + 0x2080);
  // An unused relocated immediate still belongs to preserved code. Deleting
  // its fixup and classification cannot shrink the candidate's obligations.
  writeLE<uint32_t>(Text.data() + 22, Base + 0x2300);
  for (uint32_t RVA : {0x1003, 0x100e, 0x1016, 0x1101, 0x111e, 0x1210, 0x1215,
                       0x1282, 0x1292, 0x2118})
    Image.BaseRelocations.push_back({Base + RVA, 3});
  for (const auto &[Address, Target] :
       std::map<va_t, va_t>{{Base + 0x1003, Base + 0x2100},
                            {Base + 0x100e, Base + 0x2080},
                            {Base + 0x1016, Base + 0x2300}}) {
    RelocatedAddressField Field;
    Field.Width = 4;
    Field.TargetVA = Field.EncodedValue = Target;
    Field.TargetOwnerVA = Base + 0x2000;
    Image.DataAddressRelocOperands.emplace(Address, Field);
  }
  Image.CodePtrRelocSlots.insert(Base + 0x2118);
  ASSERT_TRUE(
      Image.recordImportStorageSlot(Base + 0x2008, "_except_handler4_common", 0,
                                    ImportStorageEvidence::ImportDirectory));
}
} // namespace

TEST(RegistrationConditionalSEH, PlainImageReadsRequireAnEffectOwner) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (bool FixedResult : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Base << " " << FixedResult);
      HeaderReadSEHFixture F(Base, 5, FixedResult);
      auto Call = F.Call;
      Call.Addr = Base + 0x100f;
      Call.Inputs[0] = NdVar::cst(Base + 0x1180, 4);
      size_t Work = 0;
      std::optional<FrameValue> Returned = FrameValue::constant(UINT32_MAX);
      EXPECT_FALSE(registration_abi::hasConditionalCallFrame(
          F.Image, Call, F.Parent, Work, &F.Initialized, &Returned));
      EXPECT_FALSE(Returned);
      Work = 0;
      EXPECT_FALSE(registration_abi::hasConditionalCallFrame(
          F.Image, Call, F.Parent, Work, &F.Initialized));
      Work = 0;
      BoundPlainCalleeEffect Effect;
      ASSERT_TRUE(registration_abi::hasConditionalCallFrame(
          F.Image, Call, F.Parent, Work, &F.Initialized, &Returned, &Effect));
      EXPECT_EQ(Returned, FrameValue::constant(FixedResult ? 37 : 5));
      EXPECT_EQ(Effect.ReturnValue, *Returned);
      ASSERT_EQ(Effect.ImageReads.size(), 1u);
      EXPECT_EQ(Effect.ImageReads.front().Begin, Base + 0x86);
      EXPECT_EQ(Effect.ImageReads.front().End, Base + 0x88);
      size_t Exact = limits::kMaxRegistrationEHStateWork - Work;
      EXPECT_TRUE(registration_abi::hasConditionalCallFrame(
          F.Image, Call, F.Parent, Exact, &F.Initialized, &Returned, &Effect));
      EXPECT_EQ(Exact, limits::kMaxRegistrationEHStateWork);
      size_t Short = limits::kMaxRegistrationEHStateWork - Work + 1;
      EXPECT_FALSE(registration_abi::hasConditionalCallFrame(
          F.Image, Call, F.Parent, Short, &F.Initialized, &Returned, &Effect));
      EXPECT_FALSE(Returned);
      EXPECT_TRUE(Effect.ImageReads.empty());
    }
}

TEST(RegistrationConditionalSEH, CallerWordMustAgreeOnEveryNormalExit) {
  for (uint8_t Replacement : {2, 3})
    for (std::optional<uint32_t> Branch :
         {std::optional<uint32_t>{0}, std::optional<uint32_t>{1},
          std::optional<uint32_t>{}}) {
      SCOPED_TRACE(::testing::Message() << unsigned(Replacement) << ' '
                                        << ::testing::PrintToString(Branch));
      // *arg = 2; if (condition) *arg = replacement; return 37;
      ScalarSEHFixture F(0x400000,
                         {0x8b, 0x45, 8,  0xc7, 0,    2, 0,    0, 0,
                          0x83, 0x7d, 12, 0,    0x74, 6, 0xc7, 0, Replacement,
                          0,    0,    0,  0xb8, 37,   0, 0,    0});
      F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
          FrameValue::frame(-200);
      F.Parent.store(-200, 4, FrameValue::frame(-28));
      F.Parent.store(-196, 4,
                     Branch ? FrameValue::constant(*Branch) : FrameValue{});
      F.Parent.store(-28, 4, FrameValue::constant(0));
      for (int32_t Offset : {-200, -196, -28})
        for (int32_t Byte = Offset; Byte < Offset + 4; ++Byte)
          F.Initialized.insert(Byte);
      size_t Work = 0;
      const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                              nullptr, &F.Initialized);
      ASSERT_TRUE(Effect);
      ASSERT_EQ(Effect->Writes.size(), 1u);
      EXPECT_EQ(Effect->Writes.front().Begin, -28);
      EXPECT_EQ(Effect->Writes.front().End, -24);
      if (!Branch && Replacement != 2) {
        EXPECT_TRUE(Effect->NormalReturnWords.empty());
      } else {
        const std::map<int32_t, uint32_t> Expected = {
            {-28, Branch == 0 ? 2u : uint32_t(Replacement)}};
        EXPECT_EQ(Effect->NormalReturnWords, Expected);
      }
    }
}

TEST(RegistrationConditionalSEH, FilterWriteInvalidatesPreSearchReturnValues) {
  constexpr uint32_t Base = 0x400000;
  for (bool Overwrite : {false, true}) {
    SCOPED_TRACE(Overwrite);
    // Protect a call, leave the try, then return *arg. The handler restores
    // ESP and joins the same return path. The filter increments *arg.
    ScalarSEHFixture F(Base, {0xc7, 0x45, 0xfc, 0,    0,    0,    0,    0xe8,
                              0x68, 1,    0,    0,    0xc7, 0x45, 0xfc, 0xfe,
                              0xff, 0xff, 0xff, 0x8b, 0x4d, 8,    0xc7, 1,
                              37,   0,    0,    0,    0x8b, 1});
    auto &Text = F.Image.Segments.front().Data;
    if (!Overwrite)
      std::fill_n(Text.begin() + 0x22, 6, 0x90);
    F.Image.Symbols.push_back(Symbol::makeFunc(Base + 0x1180));
    bindBorrowedFilter(F, 1, 1, {0x8b, 0x65, 0xe8, 0xeb, 0xaa});

    size_t Work = 0;
    const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                            nullptr, &F.Initialized);
    ASSERT_TRUE(Effect);
    ASSERT_TRUE(Effect->HasOrdinaryReturn);
    ASSERT_EQ(Effect->Writes.size(), 1u);
    EXPECT_EQ(Effect->Writes.front().Begin, -28);
    EXPECT_EQ(Effect->Writes.front().End, -24);
    if (Overwrite) {
      const std::map<int32_t, uint32_t> Expected{{-28, 37}};
      EXPECT_EQ(Effect->NormalReturnWords, Expected);
      EXPECT_EQ(Effect->ReturnValue, FrameValue::constant(37));
      if (Effect->NativeCall)
        EXPECT_EQ(Effect->NativeCall->ConstantReturn, 37u);
    } else {
      EXPECT_TRUE(Effect->NormalReturnWords.empty());
      EXPECT_EQ(Effect->ReturnValue, FrameValue{});
      if (Effect->NativeCall)
        EXPECT_FALSE(Effect->NativeCall->ConstantReturn);
    }
  }
}

TEST(RegistrationConditionalSEH, ResumedRaiseRetainsFilterWrites) {
  constexpr uint32_t Base = 0x400000;
  for (uint8_t Increment : {0, 1}) {
    SCOPED_TRACE(unsigned(Increment));
    // Raise a continuable exception, then return *arg. The filter resumes
    // the raising instruction. The alternative handler stores and returns 0.
    ScalarSEHFixture F(
        Base, {0xc7, 0x45, 0xfc, 0,    0,    0,    0,    0x6a, 0, 0x6a, 0,
               0x6a, 0,    0x6a, 42,   0xff, 0x15, 0,    0,    0, 0,    0xc7,
               0x45, 0xfc, 0xfe, 0xff, 0xff, 0xff, 0x8b, 0x45, 8, 0x8b, 0});
    const va_t Slot = Base + 0x2020;
    writeLE<uint32_t>(F.Image.Segments.front().Data.data() + 0x1d, Slot);
    F.Image.Imports.push_back({"kernel32.dll", "RaiseException", 0, Slot});
    ASSERT_TRUE(F.Image.recordImportStorageSlot(
        Slot, "RaiseException", 0, ImportStorageEvidence::ImportDirectory));
    bindBorrowedFilter(
        F, -1, Increment,
        {0x8b, 0x65, 0xe8, 0x8b, 0x4d, 8, 0x31, 0xc0, 0x89, 1, 0xeb, 0xb1});
    size_t Work = 0;
    const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                            nullptr, &F.Initialized);
    ASSERT_TRUE(Effect);
    ASSERT_TRUE(Effect->HasOrdinaryReturn);
    // Re-enter the same helper after an opaque caller effect. The bytes at
    // the indirect call and its four arguments still match the first run.
    F.Parent.ImportBindingsIntact = false;
    size_t StaleWork = 0;
    EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, StaleWork,
                                     nullptr, &F.Initialized));
    for (const va_t Tracked : {Slot, Slot + 4}) {
      SCOPED_TRACE(Tracked);
      const std::set<va_t> Live{Tracked};
      size_t BoundWork = 0;
      const auto Bound = proveBoundSEHCallee(
          F.Image, F.Call, F.Parent, BoundWork, nullptr, &F.Initialized, &Live);
      EXPECT_EQ(bool(Bound), Tracked == Slot);
      if (Bound)
        EXPECT_EQ(Bound->ReturnValue, Effect->ReturnValue);
    }

    if (Increment) {
      EXPECT_TRUE(Effect->NormalReturnWords.empty());
      EXPECT_EQ(Effect->ReturnValue, FrameValue{});
      if (Effect->NativeCall)
        EXPECT_FALSE(Effect->NativeCall->ConstantReturn);
    } else {
      const std::map<int32_t, uint32_t> Initial{{-28, 0}};
      EXPECT_EQ(Effect->NormalReturnWords, Initial);
      EXPECT_EQ(Effect->ReturnValue, FrameValue::constant(0));
    }
  }
}

TEST(RegistrationConditionalSEH, CompactBorrowFollowsTheCallersArgumentArea) {
  for (bool Wide : {false, true})
    for (uint32_t Cleanup : {0u, 4u, 8u, 16u, 20u, 6u, 252u})
      for (bool Fixup : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Wide << ' ' << Cleanup << ' ' << Fixup);
        // Load the borrowed pointer from the second physical argument.
        ScalarSEHFixture F(0x400000, {0x8b, 0x45, 12, 0xc7, 0, 2, 0, 0, 0});
        auto &Text = F.Image.Segments.front().Data;
        Text[0x305] = Wide ? 0x81 : 0x83;
        Text[0x306] = 0xc4;
        if (Wide)
          writeLE<uint32_t>(Text.data() + 0x307, Cleanup);
        else
          Text[0x307] = uint8_t(Cleanup);
        if (Fixup)
          F.Image.BaseRelocations.push_back({0x401307, 3});
        F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
            FrameValue::frame(-44);
        F.Parent.store(-44, 4, FrameValue::constant(0));
        F.Parent.store(-40, 4, FrameValue::frame(-28));
        F.Parent.store(-28, 4, FrameValue::constant(0));
        for (int32_t Offset : {-44, -40, -28})
          for (int32_t Byte = Offset; Byte < Offset + 4; ++Byte)
            F.Initialized.insert(Byte);
        size_t Work = 0;
        const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                                nullptr, &F.Initialized);
        ASSERT_EQ(bool(Effect), !Fixup && (Cleanup == 8 || Cleanup == 16));
        if (Effect) {
          EXPECT_FALSE(Effect->NativeCall);
          ASSERT_EQ(Effect->SourceOnlyArguments.size(), 2u);
          EXPECT_EQ(Effect->SourceOnlyArguments[1].ArgumentKind,
                    RegistrationSEHBoundArgument::Kind::Object);
          EXPECT_EQ(Effect->SourceOnlyArguments[1].Offset, -28);
          const std::map<int32_t, uint32_t> Expected{{-28, 2}};
          EXPECT_EQ(Effect->NormalReturnWords, Expected);
        }
      }
}

TEST(RegistrationConditionalSEH, UnrelatedFaultDoesNotRepeatTheCalleeProof) {
  size_t Work[2] = {};
  for (unsigned Cleanup = 0; Cleanup != 2; ++Cleanup) {
    // The first argument is null. Its load fails before the second argument
    // (a nearby caller object) participates in the invocation.
    ScalarSEHFixture F(0x400000, {0x8b, 0x45, 8, 0x8b, 0, 0x8b, 0x45, 12});
    if (Cleanup) {
      auto &Text = F.Image.Segments.front().Data;
      Text[0x305] = 0x83;
      Text[0x306] = 0xc4;
      Text[0x307] = 8;
    }
    F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(-44);
    F.Parent.store(-44, 4, FrameValue::constant(0));
    F.Parent.store(-40, 4, FrameValue::frame(-28));
    F.Parent.store(-28, 4, FrameValue::constant(0));
    EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work[Cleanup]));
  }
  EXPECT_GT(Work[0], 0u);
  EXPECT_EQ(Work[0], Work[1]);
}

TEST(RegistrationConditionalSEH, AnUnusedNearbyPointerKeepsTheNativeProof) {
  ScalarSEHFixture F(0x400000, {0x8b, 0x45, 20}); // Return the fourth word.
  auto &Text = F.Image.Segments.front().Data;
  Text[0x305] = 0x83;
  Text[0x306] = 0xc4;
  Text[0x307] = 8;
  F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
      FrameValue::frame(-44);
  F.Parent.store(-44, 4, FrameValue::frame(-28));
  F.Parent.store(-32, 4, FrameValue::constant(37));
  F.Parent.store(-28, 4, FrameValue::constant(0));
  size_t Work = 0;
  const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work);
  ASSERT_TRUE(Effect);
  ASSERT_TRUE(Effect->NativeCall);
  EXPECT_TRUE(Effect->SourceOnlyArguments.empty());
  EXPECT_EQ(Effect->ReturnValue, FrameValue::constant(37));
}

TEST(RegistrationConditionalSEH, OnlyAUsedDeferredArgumentNeedsCallerCleanup) {
  for (uint8_t Argument : {0, 8, 12}) {
    SCOPED_TRACE(unsigned(Argument));
    size_t Work[2] = {};
    for (unsigned Cleanup = 0; Cleanup != 2; ++Cleanup) {
      // Return 37, or return the word addressed by the specified argument.
      ScalarSEHFixture F(
          0x400000,
          Argument
              ? std::initializer_list<uint8_t>{0x8b, 0x45, Argument, 0x8b, 0x00}
              : std::initializer_list<uint8_t>{0xb8, 37, 0, 0, 0});
      if (Cleanup) {
        auto &Text = F.Image.Segments.front().Data;
        Text[0x305] = 0x83;
        Text[0x306] = 0xc4;
        Text[0x307] = 4;
      }
      // The only incoming word points to an unaligned caller local. The
      // local's value cannot also appear as an aligned scalar argument.
      F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
          FrameValue::frame(-44);
      F.Parent.store(-44, 4, FrameValue::frame(-29));
      F.Parent.store(-29, 4, FrameValue::constant(37));
      const auto Effect =
          proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work[Cleanup]);
      EXPECT_EQ(bool(Effect), Argument == 0 || (Cleanup && Argument == 8));
      if (Effect) {
        EXPECT_EQ(Effect->NativeCall.has_value(), Argument == 0);
        EXPECT_EQ(Effect->ReturnValue, FrameValue::constant(37));
      }
    }
    if (Argument != 8)
      EXPECT_EQ(Work[0], Work[1]);
  }
}

TEST(RegistrationConditionalSEH, NestedCleanupUsesTheCurrentScalarInput) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (unsigned Mode = 0; Mode != 3; ++Mode) {
      SCOPED_TRACE(::testing::Message() << Base << " " << Mode);
      ScalarSEHFixture F(
          Base, Mode == 1
                    ? std::initializer_list<uint8_t>{0xff, 0x75, 8, 0xe8, 0x6c,
                                                     1, 0, 0, 0x83, 0xc4, 4}
                    : std::initializer_list<uint8_t>{0xff, 0x75, 8, 0xe8, 0x6c,
                                                     1, 0, 0});
      // The same callee returns its argument, popping that word only for 37.
      // Its input-dependent cleanup is not a target-wide calling convention.
      const uint8_t Helper[] = {0x8b, 0x44, 0x24, 4, 0x83, 0xf8, 37,
                                0x75, 3,    0xc2, 4, 0,    0xc3};
      std::copy(std::begin(Helper), std::end(Helper),
                F.Image.Segments.front().Data.begin() + 0x180);
      F.Image.Symbols.push_back(Symbol::makeFunc(Base + 0x1180));
      F.Parent.store(-64, 4,
                     Mode == 2 ? FrameValue{}
                               : FrameValue::constant(Mode == 1 ? 0 : 37));
      EXPECT_FALSE(getCheckedX86CalleeStackPop(F.Image, Base + 0x1180));
      size_t Work = 0;
      const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                              nullptr, &F.Initialized);
      ASSERT_EQ(bool(Effect), Mode != 2);
      if (Effect) {
        EXPECT_EQ(Effect->ReturnValue,
                  FrameValue::constant(Mode == 1 ? 0 : 37));
        EXPECT_EQ(Effect->StackPopBytes, 0u);
        EXPECT_TRUE(Effect->Reads.empty());
        EXPECT_TRUE(Effect->Writes.empty());
      }
      EXPECT_FALSE(getCheckedX86CalleeStackPop(F.Image, Base + 0x1180));
    }
}

TEST(RegistrationConditionalSEH, NestedHeaderReadsCannotBecomeNativeConstants) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (bool FixedResult : {false, true})
      for (uint16_t Count : {uint16_t(5), uint16_t(6)}) {
        SCOPED_TRACE(::testing::Message()
                     << Base << " " << FixedResult << " " << Count);
        HeaderReadSEHFixture F(Base, Count, FixedResult);
        size_t Work = 0;
        EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                         nullptr, &F.Initialized));
        Work = 0;
        const auto Scoped = proveBoundOriginalImageSEHCallee(
            F.Image, F.Call, F.Parent, Work, &F.Initialized);
        ASSERT_TRUE(Scoped);
        EXPECT_EQ(Scoped->ReturnValue,
                  OriginalImageReturn{FixedResult ? 37u : Count});
        EXPECT_FALSE(Scoped->Call.ConstantReturn);
        ASSERT_EQ(Scoped->Reads.size(), 1u);
        EXPECT_EQ(Scoped->Reads.at({Base + 0x86, 2}).Value, Count);
        auto Candidate = F.Image;
        writeLE<uint16_t>(Candidate.Segments.back().Data.data() + 0x86,
                          uint16_t(Count + 1));
        Work = 0;
        EXPECT_EQ(replayBoundOriginalImageSEHCallee(F.Image, Candidate, F.Call,
                                                    F.Parent, Work,
                                                    &F.Initialized)
                      .has_value(),
                  FixedResult);
      }
}

TEST(RegistrationConditionalSEH, ScalarInputsNeedNoObjectBorrow) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (unsigned Mode = 0; Mode != 14; ++Mode) {
      SCOPED_TRACE(Base);
      SCOPED_TRACE(Mode);
      ScalarSEHFixture F(Base, {0x8b, 0x45, 8});
      const auto Argument = Mode == 1 ? FrameValue::imageAddress(Base + 0x2200)
                            : Mode == 2 || Mode == 3 ? FrameValue{}
                                                     : FrameValue::constant(37);
      F.Parent.store(-64, 4, Argument);
      if (Mode == 4)
        F.Initialized.erase(-61);
      if (Mode == 5)
        F.Parent.store(-61, 1, FrameValue::frame(-32));
      if (Mode == 6)
        ++F.Call.Addr;
      if (Mode == 7)
        F.Image.Segments.front().Data[F.ReturnOffset] = 0xcb;
      if (Mode == 8)
        F.Image.Segments.front().Flags =
            F.Image.Segments.front().Flags | SegmentFlags::Writable;
      if (Mode == 9)
        F.Call.Seq = -1;
      if (Mode == 10)
        F.Call.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      if (Mode == 11)
        F.Call.Inputs[0].Size = 8;
      if (Mode == 12)
        F.Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] = {};
      size_t Work = Mode == 13 ? limits::kMaxRegistrationEHStateWork : 0;
      const auto *Initialized = Mode == 3 ? nullptr : &F.Initialized;
      const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                              nullptr, Initialized);
      ASSERT_EQ(bool(Effect), Mode < 3);
      if (!Effect)
        continue;
      EXPECT_TRUE(Effect->HasOrdinaryReturn);
      EXPECT_EQ(Effect->ReturnValue, Argument);
      EXPECT_TRUE(Effect->Reads.empty());
      EXPECT_TRUE(Effect->Writes.empty());
      ASSERT_TRUE(Effect->NativeCall);
      ASSERT_EQ(Effect->NativeCall->Arguments.size(), 1u);
      EXPECT_EQ(Effect->NativeCall->Arguments[0].ArgumentKind,
                RegistrationSEHBoundArgument::Kind::Scalar);
      EXPECT_EQ(Effect->NativeCall->Arguments[0].Offset, -64);
      EXPECT_EQ(Effect->NativeCall->ConstantReturn, Argument.Constant);
      ASSERT_GT(Work, 0u);
      ASSERT_LT(Work, limits::kMaxRegistrationEHStateWork);
      size_t Exact = limits::kMaxRegistrationEHStateWork - Work;
      EXPECT_TRUE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Exact, nullptr,
                                      Initialized));
      EXPECT_EQ(Exact, limits::kMaxRegistrationEHStateWork);
      size_t Short = limits::kMaxRegistrationEHStateWork - Work + 1;
      EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Short,
                                       nullptr, Initialized));
    }
}

TEST(RegistrationConditionalSEH, ReturnsJoinWithoutLeakingCalleeIdentities) {
  for (unsigned Mode = 0; Mode != 6; ++Mode) {
    SCOPED_TRACE(Mode);
    ScalarSEHFixture F(
        0x400000,
        Mode == 0   ? std::initializer_list<uint8_t>{0x8b, 0xc2}
        : Mode == 1 ? std::initializer_list<uint8_t>{0x8b, 0xc3}
        : Mode == 2 ? std::initializer_list<uint8_t>{0x8b, 0x45, 4}
        : Mode == 3 ? std::initializer_list<uint8_t>{0x8d, 0x45, 0xd0}
        : Mode == 4 ? std::initializer_list<uint8_t>{0x8b, 0x45, 8, 0x85, 0xc0,
                                                     0x74, 7, 0xb8, 37, 0, 0, 0,
                                                     0xeb, 5, 0xb8, 38, 0, 0, 0}
                    : std::initializer_list<uint8_t>{0x8b, 0x45, 8, 0x8b, 0});
    F.Parent.store(-64, 4, {});
    size_t Work = 0;
    const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                            nullptr, &F.Initialized);
    ASSERT_EQ(bool(Effect), Mode != 5);
    if (!Effect)
      continue;
    ASSERT_TRUE(Effect->ReturnValue);
    const auto &Value = *Effect->ReturnValue;
    EXPECT_FALSE(Value.Offset);
    EXPECT_FALSE(Value.ReturnPC);
    EXPECT_EQ(Value.SavedRegister, 0u);
    if (Effect->NativeCall)
      EXPECT_FALSE(Effect->NativeCall->ConstantReturn);
    if (Mode == 4)
      EXPECT_EQ(Value, FrameValue{});
    else {
      EXPECT_TRUE(Value.MayBeFrame);
      EXPECT_TRUE(Value.FrameOnlyFromCall);
    }
  }
}

TEST(RegistrationConditionalSEH, FilterResultsDoNotBecomeOrdinaryReturns) {
  for (unsigned Mode = 0; Mode != 3; ++Mode) {
    SCOPED_TRACE(Mode);
    ScalarSEHFixture F(0x400000, {0x8b, 0x45, 8});
    auto Image = registration_test::sharedSEH4Image(
        0x400000, false, 32, registration_test::SharedSEH4Body::FilteredCall);
    auto &Text = Image.Segments.front().Data;
    std::copy(F.Image.Segments.front().Data.begin() + 0x300,
              F.Image.Segments.front().Data.begin() + 0x306,
              Text.begin() + 0x300);
    if (Mode) {
      Text[60] = Text[61] = 0x90; // Retain the ordinary/except-body EAX.
      if (Mode == 2) {
        writeLE<uint32_t>(Text.data() + 32, 37);
        writeLE<uint32_t>(Text.data() + 49, 37);
      }
    }
    size_t Work = 0;
    const auto Effect = proveBoundSEHCallee(Image, F.Call, F.Parent, Work,
                                            nullptr, &F.Initialized);
    ASSERT_TRUE(Effect);
    EXPECT_TRUE(Effect->HasOrdinaryReturn);
    // The filter returns one. The two parent paths return zero, different
    // scalars, or the same scalar; only those parent paths own the result.
    EXPECT_EQ(Effect->ReturnValue, Mode == 0   ? FrameValue::constant(0)
                                   : Mode == 1 ? FrameValue{}
                                               : FrameValue::constant(37));
  }
}

TEST(RegistrationConditionalSEH, RootBindsAConstantNativeReturn) {
  for (uint32_t Argument : {37u, 38u}) {
    SCOPED_TRACE(Argument);
    ScalarSEHFixture F(0x400000, {0x8b, 0x45, 8});
    auto &Text = F.Image.Segments.front().Data;
    // Relocate the authored scalar helper and reuse the authenticated shared
    // entry/exit instructions. Each physical relative CALL is adjusted.
    const size_t CalleeSize = F.ReturnOffset + 1;
    std::copy_n(Text.begin(), CalleeSize, Text.begin() + 0x300);
    writeLE<uint32_t>(Text.data() + 0x308, uint32_t(0x100 - 0x30c));
    const size_t CalleeExit = 0x300 + F.ReturnOffset - 5;
    writeLE<uint32_t>(Text.data() + CalleeExit + 1,
                      uint32_t(0x150 - CalleeExit - 5));
    std::fill(Text.begin() + 12, Text.begin() + 0x80, 0xcc);
    std::vector<uint8_t> Parent = {
        0x6a, uint8_t(Argument), // PUSH an initialized scalar argument.
        0xe8, 0,
        0,    0,
        0, // CALL the scalar SEH helper.
        0x83, 0xc4,
        4, // Retire the incoming argument.
        0x83, 0xf8,
        37,   0x74,
        2,    0x89,
        0x28, // A mismatching result exposes EBP.
        0xe8, 0,
        0,    0,
        0,    0xc3};
    writeLE<uint32_t>(Parent.data() + 3, uint32_t(0x300 - 19));
    writeLE<uint32_t>(Parent.data() + 18, uint32_t(0x150 - 34));
    std::copy(Parent.begin(), Parent.end(), Text.begin() + 12);
    F.Image.ExceptionMetadata = {};
    coff_loader::parseX86RegistrationExceptions(F.Image);
    const auto Low = registration_test::liftSharedSEH4(F.Image);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &States = *Low.RegistrationStates;
    EXPECT_EQ(States.Complete, Argument == 37);
    EXPECT_TRUE(States.HasBoundSEHCallees);
    if (Argument == 37) {
      EXPECT_TRUE(States.SEHBoundCallsComplete);
      const auto Med =
          LowToMedConverter().convert(Low, Arch::X86, BinaryFormat::COFF);
      const auto Bound = getX86RegistrationSEHBoundCalls(Med);
      ASSERT_TRUE(Bound);
      ASSERT_EQ(Bound->size(), 1u);
      EXPECT_EQ(Bound->begin()->second.Source->ConstantReturn, 37u);
      EXPECT_TRUE(Bound->begin()->second.ObservesScalarReturn);
      for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
        SCOPED_TRACE(Mutation);
        auto Changed = Med;
        auto &Call = Changed.RegistrationStates->SEHBoundCalls.front();
        if (Mutation == 0)
          Call.ConstantReturn.reset();
        if (Mutation == 1)
          Call.HasOrdinaryReturn = false;
        if (Mutation == 2)
          Call.CalleeKind = RegistrationSEHBoundCall::Kind::ControlFP;
        if (Mutation == 3)
          Changed.SkippedSSA = true;
        for (auto &Block : Changed.Blocks)
          for (auto &Op : Block.Ops)
            if (Op.Addr == Call.Address && Op.Opcode == NdOp::CALL) {
              if (Mutation == 4)
                Op.Output.Size = 2;
              if (Mutation == 5) {
                Op.Output.Kind = MedVar::Reg;
                Op.Output.RegOff = x86reg::RDX;
              }
            }
        EXPECT_FALSE(getX86RegistrationSEHBoundCalls(Changed));
      }
    }
  }
}

TEST(RegistrationConditionalSEH, RelocatedArithmeticKeepsItsAddressIdentity) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (uint8_t Opcode : {uint8_t(0x05), uint8_t(0x2d)})
      for (unsigned Mode = 0; Mode != 13; ++Mode) {
        SCOPED_TRACE(Base);
        SCOPED_TRACE(Opcode);
        SCOPED_TRACE(Mode);
        ScalarSEHFixture F(Base,
                           {0x8b, 0x45, 8, Opcode, 0, 0, 0, 0, 0x90, 0x90});
        const va_t Field = Base + 0x1010;
        const uint32_t Target = Base + 0x2200;
        auto &Text = F.Image.Segments.front().Data;
        writeLE<uint32_t>(Text.data() + 16, Target);
        F.Image.BaseRelocations.push_back(
            {Field, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
        F.Image.DataAddressRelocOperands[Field] = {Target, Target, 4,
                                                   Base + 0x2000};
        F.Parent.store(-64, 4, FrameValue::imageAddress(Target + 64));
        if (Mode == 1)
          F.Image.DataAddressRelocOperands.clear();
        if (Mode == 2)
          ++F.Image.DataAddressRelocOperands[Field].EncodedValue;
        if (Mode == 3)
          F.Image.DataAddressRelocOperands[Field].TargetVA = 0x7fff0000;
        if (Mode == 4)
          F.Image.BaseRelocations.push_back(F.Image.BaseRelocations.front());
        if (Mode == 5)
          F.Image.BaseRelocations.front().Type =
              llvm::COFF::IMAGE_REL_BASED_DIR64;
        if (Mode == 6)
          --F.Image.BaseRelocations.front().Address;
        if (Mode == 7)
          F.Image.Segments.front().Flags =
              F.Image.Segments.front().Flags | SegmentFlags::Writable;
        if (Mode == 8)
          F.Image.Sections.front().Flags =
              F.Image.Sections.front().Flags | SegmentFlags::Writable;
        if (Mode == 9)
          F.Image.DataAddressRelocOperands[Field].PCRelativeFromInstructionEnd =
              true;
        if (Mode == 10)
          F.Image.CodeAddressRelocOperands[Field] =
              F.Image.DataAddressRelocOperands[Field];
        if (Mode == 11)
          Text[15] = 0xe8; // A control displacement is not an absolute operand.
        if (Mode == 12) {
          Text[20] = 0x8b;
          Text[21] = 0x00; // No storage proof follows from the arithmetic.
        }
        Decoder Dec;
        ASSERT_TRUE(Dec.init(F.Image));
        LowInstructionBoundary Boundary;
        Boundary.Address = Field - 1;
        Boundary.Size = 5;
        EXPECT_EQ(registration_abi::hasImmutableCalleeInstruction(
                      F.Image, Boundary, Dec),
                  Mode == 0 || Mode == 12);
        size_t Work = 0;
        const auto Effect = proveBoundSEHCallee(F.Image, F.Call, F.Parent, Work,
                                                nullptr, &F.Initialized);
        ASSERT_EQ(bool(Effect), Mode == 0);
        if (!Effect)
          continue;
        // Even subtraction of addresses in this one source data segment
        // retains an unknown result; independently emitted objects may move.
        EXPECT_EQ(Effect->ReturnValue, FrameValue{});
        EXPECT_TRUE(Effect->Reads.empty());
        EXPECT_TRUE(Effect->Writes.empty());
        ASSERT_LT(Work, limits::kMaxRegistrationEHStateWork);
        size_t Exact = limits::kMaxRegistrationEHStateWork - Work;
        EXPECT_TRUE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Exact,
                                        nullptr, &F.Initialized));
        EXPECT_EQ(Exact, limits::kMaxRegistrationEHStateWork);
        size_t Short = limits::kMaxRegistrationEHStateWork - Work + 1;
        EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, Short,
                                         nullptr, &F.Initialized));
      }
}

TEST(RegistrationConditionalSEH,
     InvocationJoinsRetainOnlyACommonConstantReturn) {
  for (bool Same : {false, true})
    for (bool Observed : {false, true}) {
      SCOPED_TRACE(Same);
      SCOPED_TRACE(Observed);
      ScalarSEHFixture F(0x400000, {0x8b, 0x45, 8});
      auto &Text = F.Image.Segments.front().Data;
      std::copy_n(Text.begin(), F.ReturnOffset + 1, Text.begin() + 0x300);
      writeLE<uint32_t>(Text.data() + 0x308, uint32_t(0x100 - 0x30c));
      const size_t CalleeExit = 0x300 + F.ReturnOffset - 5;
      writeLE<uint32_t>(Text.data() + CalleeExit + 1,
                        uint32_t(0x150 - CalleeExit - 5));
      std::fill(Text.begin() + 12, Text.begin() + 0x80, 0xcc);
      // Different live scope levels keep both actual argument states at the
      // same call. The native signature is shared; its returned value need not
      // be.
      std::vector<uint8_t> Body = {
          0x85, 0xc9, 0x74, 11,   0xc7, 0x45, 0xfc, 0,
          0,    0,    0,    0x6a, 37,   0xeb, 9,    0xc7,
          0x45, 0xfc, 0xfe, 0xff, 0xff, 0xff, 0x6a, uint8_t(Same ? 37 : 38)};
      const auto Call = [&](size_t Target) {
        const size_t At = 12 + Body.size();
        Body.push_back(0xe8);
        Body.resize(Body.size() + 4);
        writeLE<uint32_t>(Body.data() + Body.size() - 4,
                          uint32_t(Target - At - 5));
      };
      Call(0x300);
      Body.insert(Body.end(), {0x83, 0xc4, 4});
      if (Observed)
        Body.insert(Body.end(), {0x83, 0xc0, 1});
      else
        Body.insert(Body.end(), {0x31, 0xc0});
      Body.insert(Body.end(), {0xc7, 0x45, 0xfc, 0xfe, 0xff, 0xff, 0xff});
      Call(0x150);
      Body.push_back(0xc3);
      std::copy(Body.begin(), Body.end(), Text.begin() + 12);
      F.Image.ExceptionMetadata = {};
      coff_loader::parseX86RegistrationExceptions(F.Image);
      const auto Low = registration_test::liftSharedSEH4(F.Image);
      ASSERT_TRUE(Low.RegistrationStates);
      const auto &States = *Low.RegistrationStates;
      ASSERT_TRUE(States.Complete);
      ASSERT_TRUE(States.SEHBoundCallsComplete);
      ASSERT_EQ(States.SEHBoundCalls.size(), 1u);
      EXPECT_EQ(States.SEHBoundCalls.front().ConstantReturn,
                Same ? std::optional<uint32_t>{37} : std::nullopt);
      const auto Med =
          LowToMedConverter().convert(Low, Arch::X86, BinaryFormat::COFF);
      const auto Bound = getX86RegistrationSEHBoundCalls(Med);
      EXPECT_EQ(bool(Bound), Same || !Observed);
      if (Bound)
        EXPECT_EQ(Bound->begin()->second.ObservesScalarReturn, Observed);
    }
}

TEST(RegistrationConditionalSEH, OriginalImageDifferenceStaysScoped) {
  for (uint32_t Base : {0x400000u, 0x18000000u}) {
    SCOPED_TRACE(Base);
    ScalarSEHFixture F(Base, {0x8b, 0x45, 8, 0x2d, 0, 0, 0, 0});
    const va_t Field = Base + 0x1010;
    const uint32_t Target = Base + 0x2200;
    writeLE<uint32_t>(F.Image.Segments.front().Data.data() + 16, Target);
    F.Image.BaseRelocations.push_back(
        {Field, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
    F.Image.DataAddressRelocOperands[Field] = {Target, Target, 4,
                                               Base + 0x2000};
    F.Parent.store(-64, 4, FrameValue::imageAddress(Target + 64));
    size_t Work = 0;
    const auto Scoped = proveBoundOriginalImageSEHCallee(
        F.Image, F.Call, F.Parent, Work, &F.Initialized);
    ASSERT_TRUE(Scoped);
    EXPECT_EQ(Scoped->ReturnValue, OriginalImageReturn{64u});
    EXPECT_FALSE(Scoped->Call.ConstantReturn);
    EXPECT_EQ(Scoped->Arguments.at(-64), FrameValue::imageAddress(Target + 64));
    EXPECT_EQ(Scoped->Addresses, (std::set<uint32_t>{Target, Target + 64}));
    EXPECT_FALSE(Scoped->Code.empty());
    EXPECT_TRUE(Scoped->Reads.empty());
    ASSERT_LT(Work, limits::kMaxRegistrationEHStateWork);
    size_t Exact = limits::kMaxRegistrationEHStateWork - Work;
    EXPECT_TRUE(proveBoundOriginalImageSEHCallee(F.Image, F.Call, F.Parent,
                                                 Exact, &F.Initialized));
    EXPECT_EQ(Exact, limits::kMaxRegistrationEHStateWork);
    size_t Short = limits::kMaxRegistrationEHStateWork - Work + 1;
    EXPECT_FALSE(proveBoundOriginalImageSEHCallee(F.Image, F.Call, F.Parent,
                                                  Short, &F.Initialized));
    size_t OrdinaryWork = 0;
    const auto Ordinary = proveBoundSEHCallee(
        F.Image, F.Call, F.Parent, OrdinaryWork, nullptr, &F.Initialized);
    ASSERT_TRUE(Ordinary);
    EXPECT_EQ(Ordinary->ReturnValue, FrameValue{});
    ASSERT_TRUE(Ordinary->NativeCall);
    EXPECT_FALSE(Ordinary->NativeCall->ConstantReturn);
  }
}

TEST(RegistrationConditionalSEH, OriginalImageReadRecordsExactInputsAndBytes) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (unsigned Mode = 0; Mode != 7; ++Mode) {
      SCOPED_TRACE(Base);
      SCOPED_TRACE(Mode);
      ScalarSEHFixture F(Base, {0x8b, 0x45, 8, 0x8b, 0});
      const uint32_t Address = Base + 0x2300;
      F.Parent.store(-64, 4, FrameValue::imageAddress(Address));
      writeLE<uint32_t>(F.Image.Segments.back().Data.data() + 0x300, 37u);
      if (Mode == 1)
        F.Image.Segments.back().Flags =
            SegmentFlags::Readable | SegmentFlags::Writable;
      if (Mode == 2)
        writeLE<uint32_t>(F.Image.Segments.back().Data.data() + 0x300, Address);
      if (Mode == 3)
        F.Image.BaseRelocations.push_back(
            {Address, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
      if (Mode == 4)
        F.Parent.store(-64, 4, FrameValue{});
      if (Mode == 5)
        F.Initialized.erase(-61);
      if (Mode == 6)
        ++F.Call.Addr;
      size_t Work = 0;
      const auto Scoped = proveBoundOriginalImageSEHCallee(
          F.Image, F.Call, F.Parent, Work, &F.Initialized);
      ASSERT_EQ(bool(Scoped), Mode == 0);
      if (!Scoped)
        continue;
      EXPECT_EQ(Scoped->ReturnValue, OriginalImageReturn{37u});
      EXPECT_FALSE(Scoped->Call.ConstantReturn);
      EXPECT_EQ(Scoped->Arguments.at(-64), FrameValue::imageAddress(Address));
      ASSERT_EQ(Scoped->Reads.size(), 1u);
      const auto &Read = Scoped->Reads.at({Address, 4});
      EXPECT_EQ(Read.Value, 37u);
      ASSERT_EQ(Read.Bytes.size(), 4u);
      EXPECT_EQ(readLE<uint32_t>(Read.Bytes.data()), 37u);
      size_t OrdinaryWork = 0;
      EXPECT_FALSE(proveBoundSEHCallee(F.Image, F.Call, F.Parent, OrdinaryWork,
                                       nullptr, &F.Initialized));
    }
}

TEST(RegistrationConditionalSEH, CandidateReplayBindsTheOriginalCall) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (unsigned Mode = 0; Mode != 11; ++Mode) {
      SCOPED_TRACE(::testing::Message() << Base << " " << Mode);
      ScalarSEHFixture F(Base, {0x8b, 0x45, 8, 0x8b, 0, 0x25, 1, 0, 0, 0});
      const uint32_t Address = Base + 0x2300;
      F.Parent.store(-64, 4, FrameValue::imageAddress(Address));
      writeLE<uint32_t>(F.Image.Segments.back().Data.data() + 0x300, 37u);
      auto Candidate = F.Image;
      if (Mode)
        Candidate.Segments.front().Data[0x300] = 0xe9;
      if (Mode == 2 || Mode == 3)
        writeLE<uint32_t>(Candidate.Segments.back().Data.data() + 0x300,
                          Mode == 2 ? 39u : 38u);
      if (Mode == 4)
        Candidate.Segments.front().Data[18] = 3; // Same scalar, different code.
      if (Mode == 5) {
        F.Image.Segments.front().Data[0x300] = 0xe9;
        Candidate.Segments.front().Data[0x300] = 0xe8;
      }
      if (Mode == 6)
        Candidate.Base += 0x1000;
      if (Mode == 7)
        F.Initialized.erase(-61);
      if (Mode == 8)
        Candidate.Segments.back().Flags =
            SegmentFlags::Readable | SegmentFlags::Writable;
      if (Mode == 9)
        Candidate.BaseRelocations.push_back(
            {Address, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
      if (Mode == 10) {
        auto Tainted = FrameValue::imageAddress(Address);
        Tainted.MayBeFrame = true;
        F.Parent.store(-64, 4, Tainted);
      }
      size_t Work = 0;
      const auto Replay = replayBoundOriginalImageSEHCallee(
          F.Image, Candidate, F.Call, F.Parent, Work, &F.Initialized);
      ASSERT_EQ(bool(Replay), Mode < 3);
      if (!Replay)
        continue;
      EXPECT_EQ(Replay->Original.ReturnValue, OriginalImageReturn{1u});
      EXPECT_EQ(Replay->Candidate.ReturnValue, OriginalImageReturn{1u});
      EXPECT_FALSE(Replay->Original.Call.ConstantReturn);
      EXPECT_FALSE(Replay->Candidate.Call.ConstantReturn);
      EXPECT_EQ(Replay->Original.Code, Replay->Candidate.Code);
      EXPECT_EQ(Replay->Original.Arguments, Replay->Candidate.Arguments);
      EXPECT_EQ(Replay->Original.Reads.at({Address, 4}).Value, 37u);
      EXPECT_EQ(Replay->Candidate.Reads.at({Address, 4}).Value,
                Mode == 2 ? 39u : 37u);
      if (Mode) {
        size_t CandidateWork = 0;
        EXPECT_FALSE(proveBoundOriginalImageSEHCallee(
            Candidate, F.Call, F.Parent, CandidateWork, &F.Initialized));
      }
    }
}

TEST(RegistrationConditionalSEH, CandidateReplaySharesOneWorkBudget) {
  ScalarSEHFixture F(0x400000, {0x8b, 0x45, 8, 0x8b, 0});
  F.Parent.store(-64, 4, FrameValue::imageAddress(0x402300));
  writeLE<uint32_t>(F.Image.Segments.back().Data.data() + 0x300, 37u);
  auto Candidate = F.Image;
  Candidate.Segments.front().Data[0x300] = 0xe9;
  size_t Required = 0;
  ASSERT_TRUE(replayBoundOriginalImageSEHCallee(
      F.Image, Candidate, F.Call, F.Parent, Required, &F.Initialized));
  ASSERT_GT(Required, 0u);
  for (size_t Available : {size_t{0}, Required - 1, Required}) {
    size_t Work = limits::kMaxRegistrationEHStateWork - Available;
    EXPECT_EQ(replayBoundOriginalImageSEHCallee(F.Image, Candidate, F.Call,
                                                F.Parent, Work, &F.Initialized)
                  .has_value(),
              Available == Required);
    EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
    EXPECT_FALSE(replayBoundOriginalImageSEHCallee(
        F.Image, Candidate, F.Call, F.Parent, Work, &F.Initialized));
  }
}

TEST(RegistrationConditionalSEH, OriginalImageReadsRetainAddressProvenance) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (bool Nested : {false, true})
      for (bool FixedResult : {false, true})
        for (bool IntegerAddress : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << Base << " " << Nested << " " << FixedResult << " "
                       << IntegerAddress);
          HeaderReadSEHFixture F(Base, 5, FixedResult);
          if (!Nested) {
            std::vector<uint8_t> Body = {0x8b, 0x45, 8, 0x0f, 0xb7, 0};
            if (FixedResult)
              Body.insert(Body.end(), {0xb8, 37, 0, 0, 0});
            Body.resize(11, 0x90);
            std::copy(Body.begin(), Body.end(),
                      F.Image.Segments.front().Data.begin() + 12);
          }
          if (IntegerAddress)
            F.Parent.store(-64, 4, FrameValue::constant(Base + 0x86));
          size_t Work = 0;
          const auto Proof = proveBoundOriginalImageSEHCallee(
              F.Image, F.Call, F.Parent, Work, &F.Initialized);
          ASSERT_EQ(bool(Proof), Nested || FixedResult || !IntegerAddress);
          if (!Proof)
            continue;
          EXPECT_EQ(Proof->ReturnValue,
                    OriginalImageReturn{FixedResult ? 37u : 5u});
          EXPECT_FALSE(Proof->Call.ConstantReturn);
          ASSERT_EQ(Proof->Reads.size(), 1u);
          ASSERT_EQ(Proof->ReadAddressIdentities.size(), 1u);
          EXPECT_EQ(Proof->ReadAddressIdentities.at({Base + 0x86, 2}),
                    !IntegerAddress);
        }
}

TEST(RegistrationConditionalSEH, IndexedPEHeaderReadUsesTheCurrentOffset) {
  for (uint32_t Base : {0x400000u, 0x18000000u}) {
    SCOPED_TRACE(Base);
    HeaderReadSEHFixture F(Base, 5, false);
    auto &Text = F.Image.Segments.front().Data;
    // MOV EAX,[EBP+8]; MOVZX EAX,word ptr [EAX+image_base]
    const uint8_t Body[] = {0x8b, 0x45, 8, 0x0f, 0xb7, 0x80, 0, 0, 0, 0, 0x90};
    std::copy(std::begin(Body), std::end(Body), Text.begin() + 12);
    const va_t Field = Base + 0x1012;
    writeLE<uint32_t>(Text.data() + 18, Base);
    F.Image.BaseRelocations.push_back(
        {Field, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
    F.Image.DataAddressRelocOperands[Field] = {Base, Base, 4, Base};
    const auto Prove = [&] {
      size_t Work = 0;
      return proveBoundOriginalImageSEHCallee(F.Image, F.Call, F.Parent, Work,
                                              &F.Initialized);
    };
    for (const auto &[Offset, Value] :
         {std::pair{0u, 0x5a4du}, std::pair{0x86u, 5u}}) {
      F.Parent.store(-64, 4, FrameValue::constant(Offset));
      const auto Proof = Prove();
      ASSERT_TRUE(Proof);
      EXPECT_EQ(Proof->ReturnValue, OriginalImageReturn{Value});
      EXPECT_FALSE(Proof->Call.ConstantReturn);
      EXPECT_EQ(Proof->CodeOperands.at(Field), Base);
      EXPECT_TRUE(Proof->ReadAddressIdentities.at({Base + Offset, 2}));
    }
    F.Parent.store(-64, 4, FrameValue{});
    EXPECT_FALSE(Prove());
    F.Parent.store(-64, 4, FrameValue::constant(0x86));
    F.Image.BaseRelocations.back().Type = llvm::COFF::IMAGE_REL_BASED_DIR64;
    EXPECT_FALSE(Prove());
    F.Image.BaseRelocations.back().Type = llvm::COFF::IMAGE_REL_BASED_HIGHLOW;
    F.Image.DataAddressRelocOperands.erase(Field);
    EXPECT_FALSE(Prove());
  }
}

TEST(RegistrationConditionalSEH, ReadAddressIdentityRequiresEveryObservation) {
  HeaderReadSEHFixture F(0x400000, 5, false);
  for (bool ImageFirst : {false, true}) {
    SCOPED_TRACE(ImageFirst);
    const auto Observe = [&](size_t &Work) {
      OriginalImageFrameProof Proof(F.Image);
      const auto Image = FrameValue::imageAddress(0x400086);
      const auto Integer = FrameValue::constant(0x400086);
      if (!Proof.recordReadAddress(ImageFirst ? Image : Integer, 2, Work) ||
          !Proof.recordReadAddress(ImageFirst ? Integer : Image, 2, Work) ||
          !Proof.recordReadAddress(Image, 2, Work) ||
          !Proof.recordReadAddress(Image, 1, Work))
        return false;
      EXPECT_FALSE(Proof.readAddressIdentities().at({0x400086, 2}));
      EXPECT_TRUE(Proof.readAddressIdentities().at({0x400086, 1}));
      return true;
    };
    size_t Required = 0;
    ASSERT_TRUE(Observe(Required));
    ASSERT_GT(Required, 0u);
    for (size_t Available : {size_t{0}, Required - 1, Required}) {
      size_t Work = limits::kMaxRegistrationEHStateWork - Available;
      EXPECT_EQ(Observe(Work), Available == Required);
      EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
    }
  }
}

TEST(RegistrationConditionalSEH, ScopedProofRetainsSharedFrameProtocols) {
  for (uint32_t Base : {0x400000u, 0x18000000u}) {
    ScalarSEHFixture F(Base, {0x8b, 0x45, 8});
    size_t Required = 0;
    const auto Proof = proveBoundOriginalImageSEHCallee(
        F.Image, F.Call, F.Parent, Required, &F.Initialized);
    ASSERT_TRUE(Proof);
    EXPECT_EQ(Proof->ProtocolCode.size(), 4u);
    EXPECT_EQ(Proof->ProtocolOperands,
              (std::map<va_t, va_t>{{Base + 0x1003, Base + 0x2100},
                                    {Base + 0x1101, Base + 0x1200},
                                    {Base + 0x111e, Base + 0x2080}}));
    EXPECT_EQ(Proof->ProtocolCode.at(Base + 0x1100).size(), 69u);
    EXPECT_EQ(Proof->ProtocolCode.at(Base + 0x1150).size(), 20u);
    EXPECT_TRUE(Proof->CookieReadAddressIdentities.empty());
    EXPECT_FALSE(Proof->Call.ConstantReturn);
    for (size_t Available : {Required - 1, Required}) {
      size_t Work = limits::kMaxRegistrationEHStateWork - Available;
      EXPECT_EQ(bool(proveBoundOriginalImageSEHCallee(F.Image, F.Call, F.Parent,
                                                      Work, &F.Initialized)),
                Available == Required);
      EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
    }
  }
}

TEST(RegistrationConditionalSEH, CookieAddressObservationsKeepProtocolValues) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (bool ImageAddress : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Base << " " << ImageAddress);
      ScalarSEHFixture F(Base, {0x8b, 0x55, 8, 0x8b, 0x12, 0xb8, 37, 0, 0, 0});
      F.Parent.store(-64, 4,
                     ImageAddress ? FrameValue::imageAddress(Base + 0x2080)
                                  : FrameValue::constant(Base + 0x2080));
      size_t Work = 0;
      const auto Proof = proveBoundOriginalImageSEHCallee(
          F.Image, F.Call, F.Parent, Work, &F.Initialized);
      ASSERT_TRUE(Proof);
      EXPECT_EQ(Proof->ReturnValue, OriginalImageReturn{37u});
      EXPECT_TRUE(Proof->Reads.empty());
      EXPECT_TRUE(Proof->ReadAddressIdentities.empty());
      EXPECT_EQ(Proof->CookieReadAddressIdentities,
                (std::map<va_t, bool>{{Base + 0x2080, ImageAddress}}));
      EXPECT_FALSE(Proof->Call.ConstantReturn);
    }
}

TEST(RegistrationConditionalSEH, RetainedReplayClosesProtocolDependencies) {
  for (uint32_t Base : {0x400000u, 0x18000000u}) {
    ScalarSEHFixture F(
        Base, {0x8b, 0x15, 0, 0, 0, 0, 0x8b, 0x45, 8, 0xb9, 0, 0, 0, 0});
    bindRetainedProtocolStorage(F, Base);
    size_t ControlWork = 0;
    ASSERT_TRUE(replayBoundOriginalImageSEHCallee(
        F.Image, F.Image, F.Call, F.Parent, ControlWork, &F.Initialized));
    const auto *EH = F.Image.ExceptionMetadata.findFunction(Base + 0x1000);
    ASSERT_TRUE(EH);
    ASSERT_TRUE(coff_loader::getCheckedX86SEHScopeTableBytes(F.Image, *EH,
                                                             ControlWork));
    ASSERT_TRUE(
        coff_loader::getCheckedX86SEHRuntimeCode(F.Image, *EH, ControlWork));
    size_t Required = 0;
    const auto Initial = replayRetainedOriginalImageSEHCallee(
        F.Image, F.Image, F.Call, F.Parent, Required, &F.Initialized);
    ASSERT_TRUE(Initial);
    EXPECT_EQ(Initial->Invocation.Original.ReturnValue,
              OriginalImageReturn{37u});
    EXPECT_FALSE(Initial->Invocation.Original.Call.ConstantReturn);
    EXPECT_EQ(Initial->Invocation.Original.ProtocolCode.size(), 4u);
    EXPECT_EQ(Initial->ScopeRange.Begin, Base + 0x2100);
    EXPECT_EQ(Initial->ScopeBytes.size(), 28u);
    EXPECT_EQ(Initial->Runtime.AbsoluteOperands.size(), 4u);
    for (size_t Available : {size_t{0}, Required - 1, Required}) {
      size_t Work = limits::kMaxRegistrationEHStateWork - Available;
      EXPECT_EQ(bool(replayRetainedOriginalImageSEHCallee(
                    F.Image, F.Image, F.Call, F.Parent, Work, &F.Initialized)),
                Available == Required);
      EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
    }
    for (unsigned Mutation = 0; Mutation != 11; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Base << " " << Mutation);
      auto Original = F.Image;
      auto Candidate = F.Image;
      if (Mutation == 0)
        Candidate.Segments.front().Data[0x300] = 0xe9;
      else if (Mutation == 1)
        Original.Segments.front().Data[0x300] = 0xe9;
      else if (Mutation == 6)
        Candidate.Imports.front().Module = "ucrtbase.dll";
      else if (Mutation == 9)
        Candidate.Segments.front().Data[0x150] ^= 1;
      else {
        const va_t Operand = Base + (Mutation == 2   ? 0x1003
                                     : Mutation == 3 ? 0x111e
                                     : Mutation == 4 ? 0x1282
                                     : Mutation == 5 ? 0x100e
                                     : Mutation == 7 ? 0x1292
                                     : Mutation == 8 ? 0x2118
                                                     : 0x1016);
        std::erase_if(Candidate.BaseRelocations,
                      [&](const auto &R) { return R.Address == Operand; });
        Candidate.DataAddressRelocOperands.erase(Operand);
      }
      size_t Work = 0;
      if ((Mutation >= 2 && Mutation <= 8) || Mutation == 10) {
        // These inputs still have the same source result and shared bytes.
        // Native retention must additionally require the missing dependency.
        ASSERT_TRUE(replayBoundOriginalImageSEHCallee(
            Original, Candidate, F.Call, F.Parent, Work, &F.Initialized));
        Work = 0;
      }
      EXPECT_EQ(
          bool(replayRetainedOriginalImageSEHCallee(
              Original, Candidate, F.Call, F.Parent, Work, &F.Initialized)),
          Mutation == 0);
    }
  }
}

TEST(RegistrationConditionalSEH, RetainedReplayChecksLiveCookieStorage) {
  const uint32_t Base = 0x400000;
  ScalarSEHFixture F(Base,
                     {0x8b, 0x15, 0, 0, 0, 0, 0x8b, 0x45, 8, 0xb9, 0, 0, 0, 0});
  bindRetainedProtocolStorage(F, Base);
  // Give the live cookie its own mapping so a permission change cannot be
  // accidentally rejected through the unrelated typed scope table.
  auto Data = F.Image.Segments.back();
  F.Image.Segments.pop_back();
  F.Image.Sections.pop_back();
  for (const auto &[Begin, End] :
       {std::pair{0u, 0x80u}, std::pair{0x80u, 0x84u},
        std::pair{0x84u, 0x400u}}) {
    auto Segment = Data;
    Segment.VA += Begin;
    Segment.Size = Segment.FileSz = End - Begin;
    Segment.Data = {Data.Data.begin() + Begin, Data.Data.begin() + End};
    Section Section;
    Section.VA = Segment.VA;
    Section.Size = Section.FileSz = Segment.Size;
    Section.Flags = Segment.Flags;
    F.Image.Segments.push_back(std::move(Segment));
    F.Image.Sections.push_back(Section);
  }
  for (auto &[Address, Field] : F.Image.DataAddressRelocOperands)
    Field.TargetOwnerVA = F.Image.getSectionFor(Field.TargetVA)->VA;
  size_t Work = 0;
  ASSERT_TRUE(replayRetainedOriginalImageSEHCallee(
      F.Image, F.Image, F.Call, F.Parent, Work, &F.Initialized));
  for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Original = F.Image;
    auto Candidate = F.Image;
    if (Mutation == 0)
      writeLE<uint32_t>(Candidate.Segments[2].Data.data(), 0x12345678u);
    else if (Mutation == 1)
      Candidate.Sections[2].Flags = SegmentFlags::None;
    else if (Mutation == 2)
      Candidate.Segments[2].Flags = SegmentFlags::None;
    else if (Mutation == 3)
      Original.Sections[2].Flags = SegmentFlags::None;
    else if (Mutation == 4)
      Original.Segments[2].Flags = SegmentFlags::None;
    else if (Mutation == 5)
      Candidate.Sections[2].Flags =
          Candidate.Sections[2].Flags | SegmentFlags::Executable;
    else
      Candidate.Segments.push_back(Candidate.Segments[2]);
    Work = 0;
    EXPECT_EQ(bool(replayRetainedOriginalImageSEHCallee(
                  Original, Candidate, F.Call, F.Parent, Work, &F.Initialized)),
              Mutation == 0);
  }
}

TEST(RegistrationConditionalSEH, OrdinaryReadsCannotFoldLiveCookieBytes) {
  for (uint32_t Base : {0x400000u, 0x18000000u})
    for (bool Nested : {false, true})
      for (bool FixedResult : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Base << " " << Nested << " " << FixedResult);
        HeaderReadSEHFixture F(Base, 5, FixedResult);
        F.Parent.store(-64, 4, FrameValue::imageAddress(Base + 0x2080));
        writeLE<uint32_t>(F.Image.Segments[1].Data.data() + 0x80, 37u);
        if (!Nested) {
          std::vector<uint8_t> Body{0x8b, 0x45, 8, 0x0f, 0xb7, 0};
          if (FixedResult)
            Body.insert(Body.end(), {0xb8, 37, 0, 0, 0});
          Body.resize(11, 0x90);
          std::copy(Body.begin(), Body.end(),
                    F.Image.Segments.front().Data.begin() + 12);
        }
        size_t Work = 0;
        EXPECT_FALSE(proveBoundOriginalImageSEHCallee(F.Image, F.Call, F.Parent,
                                                      Work, &F.Initialized));
      }
}
