//===- X64HandlerArgumentsTests.cpp - Stack arguments of handlers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which stack arguments of a Windows x64 function its exception handlers read
/// and write through the frame the runtime gives them.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/X86/X64HandlerArguments.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace neverd;

using Bytes = std::vector<uint8_t>;
using Words = std::set<int64_t>;

/// A function with a frame of 0x38 bytes, whose first stack argument lies at
/// frame + 0x60, its handlers and a routine they call.
constexpr va_t Function = 0x1000, Handler = 0x1100, Other = 0x1200,
               Routine = 0x1300;
constexpr uint32_t FrameBytes = 0x38;
constexpr size_t CodeBytes = 0x400;

Bytes operator+(Bytes A, const Bytes &B) {
  A.insert(A.end(), B.begin(), B.end());
  return A;
}

/// mov [rsp+10h], rdx; push rbp; sub rsp, 20h; mov rbp, rdx
const Bytes Enter = {0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x48,
                     0x83, 0xEC, 0x20, 0x48, 0x8B, 0xEA};
/// add rsp, 20h; pop rbp; ret
const Bytes Leave = {0x48, 0x83, 0xC4, 0x20, 0x5D, 0xC3};

/// \p Before and a call of the routine, in the handler at \p At.
Bytes calls(const Bytes &Before, va_t At = Handler, uint8_t Opcode = 0xE8) {
  const uint32_t Delta = uint32_t(Routine - (At + Before.size() + 5));
  return Before + Bytes{Opcode, uint8_t(Delta), uint8_t(Delta >> 8),
                        uint8_t(Delta >> 16), uint8_t(Delta >> 24)};
}

/// What the handlers of \p EH, at their addresses in \p Routines, use.
std::optional<X64HandlerArguments> used(const std::map<va_t, Bytes> &Routines,
                                        ExceptionFunction EH) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Entry = Function;
  Segment Code;
  Code.VA = Function;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.assign(CodeBytes, 0xCC);
  Code.Data[Routine - Function] = 0xC3;
  Code.Size = Code.FileSz = Code.Data.size();
  for (const auto &[At, Body] : Routines)
    std::copy(Body.begin(), Body.end(), Code.Data.begin() + (At - Function));
  Image.Segments.push_back(std::move(Code));
  Decoder Decode;
  EXPECT_TRUE(Decode.init(Image));

  EH.CodeRange = {Function, Function + 0x80};
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.UnwindVersion = 1;
  EH.PrologueSize = 4;
  UnwindOperation Allocation;
  Allocation.Kind = UnwindOperationKind::AllocateSmall;
  Allocation.CodeOffset = 4;
  Allocation.StackOffset = FrameBytes;
  EH.UnwindOperations = {Allocation};
  return x64HandlerArguments(
      Image, EH,
      [&](va_t Entry, llvm::function_ref<void(CallRegisterBodyView)> Visit) {
        if (!Routines.count(Entry))
          return;
        const LowFunc Body = CFGBuilder().build(Image, Decode, Entry);
        Visit(CallRegisterBodyView(Body));
      });
}

/// A record whose one termination handler is \p Callback.
ExceptionFunction finallyRecord(va_t Callback = Handler) {
  ExceptionFunction EH;
  SEHScopeRecord Scope;
  Scope.Kind = SEHScopeKind::Finally;
  Scope.GuardedRange = {Function + 0x10, Function + 0x20};
  Scope.FilterOrFinallyVA = Callback;
  EH.SEH.emplace().Scopes = {Scope};
  return EH;
}

TEST(X64HandlerArguments, AHandlerNamesTheWordsItUses) {
  struct Shape {
    const char *Name;
    Bytes Body;
    Words Read, Written;
  };
  const Shape Shapes[] = {
      {"a local", Enter + Bytes{0x8B, 0x4D, 0x20} + Leave, {}, {}},
      {"the home slot of a register",
       Enter + Bytes{0x8B, 0x4D, 0x50} + Leave,
       {},
       {}},
      {"the last home slot, up to its end",
       Enter + Bytes{0x48, 0x8B, 0x4D, 0x58} + Leave,
       {},
       {}},
      {"mov ecx, [rbp+60h]",
       Enter + Bytes{0x8B, 0x4D, 0x60} + Leave,
       {0x28},
       {}},
      {"mov dword [rbp+70h], 5",
       Enter + Bytes{0xC7, 0x45, 0x70, 0x05, 0x00, 0x00, 0x00} + Leave,
       {},
       {0x38}},
      {"add [rbp+68h], eax",
       Enter + Bytes{0x01, 0x45, 0x68} + Leave,
       {0x30},
       {0x30}},
      {"mov cl, [rbp+6Dh]",
       Enter + Bytes{0x8A, 0x4D, 0x6D} + Leave,
       {0x30},
       {}},
      {"movups xmm0, [rbp+60h]",
       Enter + Bytes{0x0F, 0x10, 0x45, 0x60} + Leave,
       {0x28, 0x30},
       {}},
      {"movups [rbp+60h], xmm0",
       Enter + Bytes{0x0F, 0x11, 0x45, 0x60} + Leave,
       {},
       {0x28, 0x30}},
      {"addsd xmm0, [rbp+60h]",
       Enter + Bytes{0xF2, 0x0F, 0x58, 0x45, 0x60} + Leave,
       {0x28},
       {}},
      {"lock inc dword [rbp+60h]",
       Enter + Bytes{0xF0, 0xFF, 0x45, 0x60} + Leave,
       {0x28},
       {0x28}},
      {"lea rcx, [rbp+60h] for a call",
       calls(Enter + Bytes{0x48, 0x8D, 0x4D, 0x60}) + Leave,
       {0x28},
       {0x28}},
      {"the frame, read back from its home: mov rax, [rsp+38h]",
       calls(Enter + Bytes{0x33, 0xD2}) +
           Bytes{0x48, 0x8B, 0x44, 0x24, 0x38, 0x8B, 0x48, 0x60} + Leave,
       {0x28},
       {}},
      {"the same, where one way keeps something else there",
       Enter +
           Bytes{0x84, 0xC9, 0x74, 0x05,       // test cl, cl; je past
                 0x48, 0x89, 0x4C, 0x24, 0x38, // mov [rsp+38h], rcx
                 0x48, 0x8B, 0x44, 0x24, 0x38, 0x8B, 0x48, 0x60} +
           Leave,
       {0x28},
       {}},
      {"the same, where one way brings the frame back",
       Enter + Bytes{0x48, 0x89, 0x4C, 0x24, 0x38, // mov [rsp+38h], rcx
                     0x84, 0xC9, 0x74, 0x05,       // test cl, cl; je past
                     0x48, 0x89, 0x6C, 0x24, 0x38, // mov [rsp+38h], rbp
                     0x48, 0x8B, 0x44, 0x24, 0x38, 0x8B, 0x48, 0x60} +
           Leave,
       {0x28},
       {}},
      {"half of it replaced there: mov [rsp+38h], ecx",
       Enter +
           Bytes{0x89, 0x4C, 0x24, 0x38, 0x48, 0x8B, 0x44, 0x24, 0x38, 0x8B,
                 0x48, 0x60} +
           Leave,
       {0x28},
       {}},
      {"something else from there: mov [rsp+38h], rcx; mov rax, [rsp+38h]",
       Enter +
           Bytes{0x48, 0x89, 0x4C, 0x24, 0x38, 0x48, 0x8B, 0x44, 0x24, 0x38,
                 0x8B, 0x48, 0x60} +
           Leave,
       {},
       {}},
      {"mov rcx, [rdx+60h] before a jump",
       calls({0x48, 0x8B, 0x4A, 0x60}, Handler, 0xE9),
       {0x28},
       {}},
  };
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    const auto Used = used({{Handler, S.Body}}, finallyRecord());
    ASSERT_TRUE(Used.has_value());
    EXPECT_EQ(Used->Read, S.Read);
    EXPECT_EQ(Used->Written, S.Written);
  }
}

TEST(X64HandlerArguments, WhatIsOutOfSightTellsNothing) {
  const std::pair<const char *, Bytes> Shapes[] = {
      {"mov ecx, [rbp+rax*4+60h]",
       Enter + Bytes{0x8B, 0x4C, 0x85, 0x60} + Leave},
      {"mov [rbp+rax*4+60h], ecx",
       Enter + Bytes{0x89, 0x4C, 0x85, 0x60} + Leave},
      {"the frame's address in a local",
       Enter + Bytes{0x48, 0x89, 0x54, 0x24, 0x18} + Leave},
      {"a read that begins below the arguments",
       Enter + Bytes{0x0F, 0x10, 0x45, 0x58} + Leave},
      {"one of two arguments",
       Enter +
           Bytes{0x48, 0x8D, 0x45, 0x60, // lea rax, [rbp+60h]
                 0x48, 0x8D, 0x55, 0x70, // lea rdx, [rbp+70h]
                 0x84, 0xC9,             // test cl, cl
                 0x48, 0x0F, 0x44, 0xC2, // cmove rax, rdx
                 0x8B, 0x08} +           // mov ecx, [rax]
           Leave},
      {"a jump through a register", Enter + Bytes{0xFF, 0xE0}},
  };
  for (const auto &[Name, Body] : Shapes) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(used({{Handler, Body}}, finallyRecord()).has_value());
  }
  EXPECT_FALSE(used({}, finallyRecord()).has_value());
}

TEST(X64HandlerArguments, EveryHandlerOfTheRecordCounts) {
  const Bytes First = Enter + Bytes{0x8B, 0x4D, 0x60} + Leave,
              Second = Enter + Bytes{0x01, 0x45, 0x70} + Leave;
  // A filter and a termination handler, beside a scope without a filter.
  ExceptionFunction Scopes = finallyRecord();
  SEHScopeRecord Filter = Scopes.SEH->Scopes.front(), Constant = Filter;
  Filter.Kind = SEHScopeKind::Filter;
  Filter.FilterOrFinallyVA = Other;
  Constant.Kind = SEHScopeKind::CatchAll;
  Constant.FilterOrFinallyVA = 0;
  Scopes.SEH->Scopes = {Filter, Scopes.SEH->Scopes.front(), Constant};
  auto Used = used({{Handler, First}, {Other, Second}}, Scopes);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, (Words{0x28, 0x38}));
  EXPECT_EQ(Used->Written, Words{0x38});
  EXPECT_FALSE(used({{Handler, First}}, Scopes).has_value());

  // A catch block and an unwind action.
  ExceptionFunction Cxx;
  CxxExceptionInfo &Info = Cxx.Cxx.emplace();
  Info.MaxState = 2;
  CxxCatchHandler Catch;
  Catch.HandlerVA = Handler;
  CxxTryBlock Try;
  Try.TryLow = Try.TryHigh = 0;
  Try.CatchHigh = 1;
  Try.Handlers = {Catch};
  Info.TryBlocks = {Try};
  CxxUnwindAction Action;
  Action.ActionVA = Other;
  Info.UnwindMap = {{}, Action};
  Used = used({{Handler, First}, {Other, Second}}, Cxx);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, (Words{0x28, 0x38}));
  EXPECT_EQ(Used->Written, Words{0x38});

  // The runtime puts a caught object where the handler names it.
  Info.TryBlocks.front().Handlers.front().CatchObjectOffset = 0x70;
  Used = used({{Handler, First}, {Other, First}}, Cxx);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, (Words{0x28, 0x38}));
  EXPECT_EQ(Used->Written, Words{0x38});
  Info.TryBlocks.front().Handlers.front().CatchObjectOffset = 0x60;
  Used = used({{Handler, Second}, {Other, Second}}, Cxx);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, (Words{0x28, 0x38}));
  EXPECT_EQ(Used->Written, (Words{0x28, 0x38}));
  Info.TryBlocks.front().Handlers.front().CatchObjectOffset = 0x20;
  Used = used({{Handler, First}, {Other, First}}, Cxx);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, Words{0x28});
  EXPECT_EQ(Used->Written, Words{});

  // Destructors the runtime itself calls, for an object in the frame and for
  // one whose address the caller passed.
  Action.ActionVA = Routine;
  Action.Kind = CxxUnwindAction::ActionKind::DestructorWithObject;
  Action.ObjectOffset = 0x20;
  CxxUnwindAction Passed = Action;
  Passed.Kind = CxxUnwindAction::ActionKind::DestructorWithObjectPointer;
  Passed.ObjectOffset = 0x68;
  Info.UnwindMap = {Action, Passed};
  Used = used({{Handler, First}}, Cxx);
  ASSERT_TRUE(Used.has_value());
  EXPECT_EQ(Used->Read, (Words{0x28, 0x30}));
  EXPECT_EQ(Used->Written, Words{});
}

} // namespace
