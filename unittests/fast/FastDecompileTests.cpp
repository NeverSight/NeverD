//===- FastDecompileTests.cpp - Fast decompile route tests ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled x86-64 image: what it
/// writes for straight code, a loop, a guarded jump table, calls and jumps
/// to other functions, and what it leaves out and why.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastEvaluate.h"
#include "../../lib/fast/FastExplore.h"
#include "../../lib/fast/FastFlow.h"
#include "../../lib/fast/FastGraph.h"
#include "../../lib/fast/FastKept.h"
#include "../../lib/fast/FastParameters.h"
#include "../../lib/fast/FastRegisters.h"
#include "../../lib/fast/FastValue.h"
#include "../../lib/fast/FastWalk.h"
#include "FastTestImage.h"

#include "neverd/Limits.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/fast/FastViewPages.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/OperationLimits.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicOutputs.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/WorkerThreadCount.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000:
//
//   add_one:    lea 1(%rdi), %eax; ret
//   sum_list:   xor %eax, %eax; test %rdi, %rdi; je done
//               loop: add (%rdi), %eax; mov 8(%rdi), %rdi;
//                     test %rdi, %rdi; jne loop
//               done: ret
//   classify:   cmp $3, %edi; ja other; lea table(%rip), %rdx;
//               mov %edi, %edi; movslq (%rdx,%rdi,4), %rax; add %rdx, %rax;
//               jmp *%rax
//               four cases: mov $10/$20/$30/$40, %eax; ret
//               other: xor %eax, %eax; ret
//   unguarded:  lea table(%rip), %rdx; movslq (%rdx,%rdi,4), %rax;
//               add %rdx, %rax; jmp *%rax
//   die:        ud2
//   caller:     test %rdi, %rdi; jne ok; call die
//               ok: call add_one; add $1, %eax; ret
//   tail:       add $5, %rdi; jmp add_one
//   keeps:      push %rbx; mov %rsi, %rbx; call add_one;
//               lea (%rax,%rsi), %rax; pop %rbx; ret
//   scale:      movslq %esi, %rax; shl $4, %rax; add %rdi, %rax; ret
//   below:      xor %eax, %eax; cmp $-5, %edi; setl %al; ret
//   spill:      sub $0x18, %rsp; movl $7, 0xc(%rsp); lea 0xc(%rsp), %rdi;
//               call add_one; add 0xc(%rsp), %eax; add $0x18, %rsp; ret
//   format:     sub $0x58, %rsp; mov %rdx, 0x30(%rsp); mov %rcx, 0x38(%rsp);
//               mov %r8, 0x40(%rsp); mov %r9, 0x48(%rsp); movl $0x10, (%rsp);
//               lea 0x60(%rsp), %rax; mov %rax, 0x8(%rsp);
//               lea 0x20(%rsp), %rax; mov %rax, 0x10(%rsp); mov %rsp, %rdx;
//               call add_one; add $0x58, %rsp; ret
//   report:     mov %rdi, %rdx; lea message(%rip), %rsi; mov $7, %edi;
//               jmp format
//   guarded:    sub $0x18, %rsp; mov %fs:0x28, %rax; mov %rax, 0x8(%rsp);
//               test %edi, %edi; jne other; mov $7, %eax; jmp out
//               other: mov $9, %eax
//               out: mov 0x8(%rsp), %rdx; sub %fs:0x28, %rdx; jne fail;
//                    add $0x18, %rsp; ret
//               fail: call *slot(%rip)
//   again:      test %rdi, %rdi; jne deeper; ud2
//               deeper: sub $1, %rdi; call again
//   onward:     call again; add $1, %eax; ret
//   wraps:      mov $7, %esi; jmp unguarded
//   passes:     mov $5, %edi; call wraps; ret
//   takes2:     lea (%rdi,%rsi), %eax; ret
//   either:     test %edi, %edi; jne on; mov $1, %esi
//               on: jmp takes2
//   outer:      mov $2, %edi; mov $3, %esi; call either; ret
//
// its read-only data, at 0x402000: the table of four offsets from the
// table to the cases, then the string "hello fast"; and, at 0x403000, the
// slot the loader binds to the import __stack_chk_fail.
constexpr uint8_t Code[] = {
    0x8d, 0x47, 0x01, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x48, 0x85, 0xff, 0x74, 0x0b, 0x03,
    0x07, 0x48, 0x8b, 0x7f, 0x08, 0x48, 0x85, 0xff, 0x75, 0xf5, 0xc3, 0x66,
    0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x83, 0xff, 0x03, 0x77, 0x2a, 0x48, 0x8d, 0x15, 0xc4, 0x0f, 0x00, 0x00,
    0x89, 0xff, 0x48, 0x63, 0x04, 0xba, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8,
    0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0x1e, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x28, 0x00, 0x00, 0x00, 0xc3, 0x31,
    0xc0, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x15, 0x89, 0x0f, 0x00, 0x00, 0x48,
    0x63, 0x04, 0xba, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0x0f, 0x0b, 0x0f, 0x1f,
    0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x85, 0xff, 0x75, 0x05, 0xe8, 0xe6, 0xff, 0xff, 0xff, 0xe8, 0x61,
    0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc7, 0x05,
    0xe9, 0x47, 0xff, 0xff, 0xff, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
    0x53, 0x48, 0x89, 0xf3, 0xe8, 0x37, 0xff, 0xff, 0xff, 0x48, 0x8d, 0x04,
    0x30, 0x5b, 0xc3, 0x90, 0x48, 0x63, 0xc6, 0x48, 0xc1, 0xe0, 0x04, 0x48,
    0x01, 0xf8, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x31, 0xc0, 0x83, 0xff,
    0xfb, 0x0f, 0x9c, 0xc0, 0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x83, 0xec, 0x18, 0xc7, 0x44, 0x24, 0x0c, 0x07, 0x00, 0x00, 0x00,
    0x48, 0x8d, 0x7c, 0x24, 0x0c, 0xe8, 0xfa, 0xfe, 0xff, 0xff, 0x03, 0x44,
    0x24, 0x0c, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x90, 0x48, 0x83, 0xec, 0x58,
    0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38, 0x4c, 0x89,
    0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48, 0xc7, 0x04, 0x24, 0x10,
    0x00, 0x00, 0x00, 0x48, 0x8d, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24,
    0x08, 0x48, 0x8d, 0x44, 0x24, 0x20, 0x48, 0x89, 0x44, 0x24, 0x10, 0x48,
    0x89, 0xe2, 0xe8, 0xb5, 0xfe, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x58, 0xc3,
    0x48, 0x89, 0xfa, 0x48, 0x8d, 0x35, 0xb6, 0x0e, 0x00, 0x00, 0xbf, 0x07,
    0x00, 0x00, 0x00, 0xeb, 0xaf, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x18,
    0x64, 0x48, 0x8b, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44,
    0x24, 0x08, 0x85, 0xff, 0x75, 0x07, 0xb8, 0x07, 0x00, 0x00, 0x00, 0xeb,
    0x05, 0xb8, 0x09, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x54, 0x24, 0x08, 0x64,
    0x48, 0x2b, 0x14, 0x25, 0x28, 0x00, 0x00, 0x00, 0x75, 0x05, 0x48, 0x83,
    0xc4, 0x18, 0xc3, 0xff, 0x15, 0x53, 0x1e, 0x00, 0x00, 0x0f, 0x1f, 0x00,
    0x48, 0x85, 0xff, 0x75, 0x02, 0x0f, 0x0b, 0x48, 0x83, 0xef, 0x01, 0xe8,
    0xf0, 0xff, 0xff, 0xff, 0xe8, 0xeb, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01,
    0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0xbe, 0x07, 0x00, 0x00,
    0x00, 0xe9, 0x96, 0xfe, 0xff, 0xff, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
    0xbf, 0x05, 0x00, 0x00, 0x00, 0xe8, 0xe6, 0xff, 0xff, 0xff, 0xc3, 0x0f,
    0x1f, 0x44, 0x00, 0x00, 0x8d, 0x04, 0x37, 0xc3, 0x66, 0x66, 0x2e, 0x0f,
    0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x85, 0xff, 0x75, 0x05,
    0xbe, 0x01, 0x00, 0x00, 0x00, 0xe9, 0xe2, 0xff, 0xff, 0xff, 0x66, 0x90,
    0xbf, 0x02, 0x00, 0x00, 0x00, 0xbe, 0x03, 0x00, 0x00, 0x00, 0xe8, 0xe1,
    0xff, 0xff, 0xff, 0xc3,
};
constexpr uint8_t ReadOnly[] = {
    0x47, 0xf0, 0xff, 0xff, 0x4d, 0xf0, 0xff, 0xff, 0x53,
    0xf0, 0xff, 0xff, 0x59, 0xf0, 0xff, 0xff, 0x68, 0x65,
    0x6c, 0x6c, 0x6f, 0x20, 0x66, 0x61, 0x73, 0x74, 0x00,
};

constexpr va_t AddOne = 0x401000, SumList = 0x401010, Classify = 0x401030,
               Unguarded = 0x401070, Die = 0x401080, Caller = 0x401090,
               Tail = 0x4010b0, Keeps = 0x4010c0, Scale = 0x4010d0,
               Below = 0x4010e0, Spill = 0x4010f0, Format = 0x401110,
               Report = 0x401150, Guarded = 0x401170, Again = 0x4011b0,
               Onward = 0x4011c0, Wraps = 0x4011d0, Passes = 0x4011e0,
               Takes2 = 0x4011f0, Either = 0x401200, Outer = 0x401210;

/// The slot bound to __stack_chk_fail.
constexpr va_t FailureSlot = 0x403000;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(ReadOnly), std::end(ReadOnly));
  // The slot of the one import, which the loader fills.
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", FailureSlot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "__stack_chk_fail", FailureSlot);
  return Image;
}

std::vector<std::pair<va_t, std::string>> fixtureFunctions() {
  return {
      {AddOne, "add_one"},      {SumList, "sum_list"}, {Classify, "classify"},
      {Unguarded, "unguarded"}, {Die, "die"},          {Caller, "caller"},
      {Tail, "tail"},           {Keeps, "keeps"},      {Scale, "scale"},
      {Below, "below"},         {Spill, "spill"},      {Format, "format"},
      {Report, "report"},       {Guarded, "guarded"},  {Again, "again"},
      {Onward, "onward"},       {Wraps, "wraps"},      {Passes, "passes"},
      {Takes2, "takes2"},       {Either, "either"},    {Outer, "outer"}};
}

std::string decompile(const BinaryImage &Image,
                      fast::FastDecompileStats *Stats = nullptr) {
  return fasttest::decompile(Image, fixtureFunctions(), Stats);
}

TEST(FastDecompile, SharedRegistersPreservePaddingAndExistingFloatingSkips) {
  fast::RegisterModel Registers;
  for (bool Shared : {false, true}) {
    Registers.SharesArgumentPositions = Shared;
    for (unsigned Integers : {0u, 1u, 4u, 8u, 9u})
      for (unsigned Floats : {0u, 2u, 4u, 8u, 9u})
        for (uint8_t Padding : {0, 0x55, 0xff}) {
          fast::ArgumentShape Shape;
          Shape.Integers = Integers;
          Shape.Floats = Floats;
          Shape.Skipped = Padding;
          Shape.FloatSkipped = 0x42;
          unsigned Expected = Shape.FloatSkipped;
          if (Shared)
            for (unsigned P = 0; P < 8; ++P)
              if (P < Integers && P < Floats && !(Padding & (1u << P)))
                Expected |= 1u << P;
          fast::sharedArgumentPositions(Registers, Shape);
          EXPECT_EQ(Shape.FloatSkipped, Expected);
          EXPECT_EQ(Shape.Skipped, Padding);
        }
  }
}

TEST(FastDecompile, WritesStraightCodeAsAnExpression) {
  const std::string Text = decompile(fixtureImage());
  const std::string Function = functionText(Text, "add_one");
  EXPECT_NE(Function.find("add_one(uint32_t rdi)"), std::string::npos) << Text;
  EXPECT_NE(Function.find("return rdi + 1;"), std::string::npos) << Function;
}

TEST(FastDecompile, UsesOwnedX87ContextForMMX) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {0x0f, 0x6e, 0xc1, // MOVD MM0, ECX.
                              0x0f, 0xfd, 0xc2, // PADDW MM0, MM2.
                              0x0f, 0x7e, 0xc0, // MOVD EAX, MM0.
                              0x0f, 0x77,       // EMMS.
                              0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Entries{{Text, "mix_words"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Body = View.Functions.front();
  ASSERT_TRUE(Body.LeftOut.empty()) << Body.LeftOut;
  EXPECT_EQ(Body.Text.find("Partial listing."), std::string::npos) << Body.Text;
  EXPECT_NE(Body.Text.find("__neverd_x87_read_mmx("), std::string::npos)
      << Body.Text;
  EXPECT_NE(Body.Text.find("__neverd_x87_write_mmx("), std::string::npos)
      << Body.Text;
  EXPECT_NE(Body.Text.find("__neverd_x87_enter_mmx("), std::string::npos)
      << Body.Text;
  EXPECT_NE(Body.Text.find("__neverd_x87_step_context("), std::string::npos)
      << Body.Text;
  EXPECT_NE(Body.Text.find("return "), std::string::npos) << Body.Text;
  EXPECT_FALSE(Body.Partial);
  const fast::FastViewReader Reader(Image, Entries);
  fast::FastDecompileOutput Local;
  if (auto Error = Reader.readLocal(Text, Local))
    FAIL() << llvm::toString(std::move(Error));
  ASSERT_EQ(Local.Functions.size(), 1u);
  ASSERT_TRUE(Local.Functions.front().LeftOut.empty());
  EXPECT_FALSE(Local.Functions.front().Partial);
  auto Page = Reader.preview(Text);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_TRUE(Page->has_value());
  EXPECT_FALSE((**Page).Partial);
  EXPECT_EQ((**Page).Text, Local.Functions.front().Text);
}

TEST(FastDecompile, OrdersPhysicalMMXStateAroundMemoryAndKeepsEachPC) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0x0f, 0x6f, 0x09,       // MOVQ MM1, [RCX].
      0x0f, 0xf6, 0xca,       // PSADBW MM1, MM2.
      0x0f, 0x7f, 0x0a,       // MOVQ [RDX], MM1.
      0xc3, 0x0f, 0xf6, 0xca, // The same operation at a different address.
      0xc3, 0x0f, 0xef, 0xc1, // PXOR MM0, MM1 needs no lifter temporaries.
      0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  constexpr va_t Entries[] = {Text, Text + 10, Text + 14};
  fast::X64Templates::Table Table;
  for (va_t Entry : {Text, Text + 10, Text + 14, Text}) {
    SCOPED_TRACE(Entry);
    fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
    const auto Registers = fast::registerModel(Image);
    Explorer.setRegisters(Registers);
    Explorer.setUnfollowedRegisters(Registers.UnfollowedBegin,
                                    Registers.UnfollowedEnd);
    Explorer.shareTemplates(Table);
    fast::ExploredFunction Function;
    Explorer.explore(Entry, Function);
    ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    ASSERT_EQ(Function.Instructions.size(), Entry == Text ? 4u : 2u);
    EXPECT_FALSE(Function.UsesUnfollowed);
    EXPECT_TRUE(Function.Intrinsics);
    for (const auto &Insn : Function.Instructions) {
      if (Insn.Size == 1)
        continue;
      SCOPED_TRACE(Insn.Address);
      std::vector<std::string> Effects;
      for (const auto &Kept : Function.Ops[Insn]) {
        const LowOp Op = Function.Ops.expand(Insn, Kept);
        if (Op.Opcode == NdOp::LOAD)
          Effects.push_back("load");
        if (Op.Opcode == NdOp::STORE)
          Effects.push_back("store");
        if (Op.Opcode != NdOp::INTRINSIC)
          continue;
        const NdVar *Handle = x87ContextHandleOperand(Op);
        ASSERT_NE(Handle, nullptr);
        EXPECT_EQ(*Handle, NdVar::reg(x86reg::X87ContextHandle, 8));
        switch (static_cast<Intrinsic>(Op.Inputs[0].Offset)) {
        case Intrinsic::X87ContextStep:
          EXPECT_EQ(Op.Inputs[2].Offset, 0x9bu);
          EXPECT_EQ(Op.Inputs[5].Offset, Insn.Address);
          Effects.push_back("wait");
          break;
        case Intrinsic::X87ContextMMXRead:
          EXPECT_TRUE(Op.Output.isTemp());
          EXPECT_GE(Op.Output.Offset, TmpBase);
          EXPECT_EQ((Op.Output.Offset - TmpBase) % TmpStride, 0u);
          Effects.push_back("read" + std::to_string(Op.Inputs[2].Offset));
          break;
        case Intrinsic::X87ContextMMXEnter:
          Effects.push_back("enter");
          break;
        case Intrinsic::X87ContextMMXWrite:
          EXPECT_TRUE(Op.Inputs[3].isTemp());
          EXPECT_GE(Op.Inputs[3].Offset, TmpBase);
          EXPECT_EQ((Op.Inputs[3].Offset - TmpBase) % TmpStride, 0u);
          Effects.push_back("write" + std::to_string(Op.Inputs[2].Offset));
          break;
        default:
          ADD_FAILURE() << "Unexpected MMX operation";
        }
      }
      if (Insn.Address == Text)
        EXPECT_EQ(Effects, (std::vector<std::string>{"wait", "load", "enter",
                                                     "write1"}));
      else if (Insn.Address == Text + 6)
        EXPECT_EQ(Effects, (std::vector<std::string>{"wait", "read1", "store",
                                                     "enter"}));
      else if (Insn.Address == Text + 14)
        EXPECT_EQ(Effects, (std::vector<std::string>{"wait", "read0", "read1",
                                                     "enter", "write0"}));
      else
        EXPECT_EQ(Effects, (std::vector<std::string>{"wait", "read1", "read2",
                                                     "enter", "write1"}));
    }
  }
}

TEST(FastDecompile, KeepsIntegerWorkAroundOpaqueWin64MMX) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0x0f, 0xef, 0xc1, 0xc3,                // PXOR MM0, MM1 and RET.
      0x0f, 0xef, 0x05, 0,    1,    0,    0, // PXOR MM0, [RIP + 256].
      0xb8, 42,   0,    0,    0,    0xc3,    // An independent integer result.
      0xd9, 0xe8, 0xd9, 0xe8, 0xc3,          // Two FLD1s use the x87 context.
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_400"},
      {Text + 4, "nd_fixture_401"},
      {Text + 17, "nd_fixture_402"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 3u);
  for (const auto &Body : View.Functions) {
    ASSERT_TRUE(Body.LeftOut.empty()) << Body.LeftOut;
    EXPECT_FALSE(Body.Partial) << Body.Text;
  }
  EXPECT_NE(View.Functions[0].Text.find("__neverd_x87_write_mmx("),
            std::string::npos);
  EXPECT_NE(View.Functions[1].Text.find("return 0x2a;"), std::string::npos);
  const auto &Context = View.Functions[2];
  ASSERT_TRUE(Context.LeftOut.empty()) << Context.LeftOut;
  EXPECT_NE(Context.Text.find("__neverd_x87_step_context("), std::string::npos);
  EXPECT_EQ(Context.Text.find("Partial listing."), std::string::npos);

  // With no owned context the stack walk cannot assign physical slots.
  // Keep the original fallback, including its refusal to replay a PC-relative
  // load.
  Image.X87ContextOverride = false;
  fast::FastDecompileOutput Opaque;
  const auto Pair = llvm::ArrayRef(Entries).take_front(2);
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Pair, Opaque)));
  ASSERT_EQ(Opaque.Functions.size(), 2u);
  const auto &Reg = Opaque.Functions[0];
  ASSERT_TRUE(Reg.LeftOut.empty()) << Reg.LeftOut;
  EXPECT_NE(Reg.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Reg.Text.find("__asm__(\".byte 0xF, 0xEF, 0xC1\")"),
            std::string::npos)
      << Reg.Text;
  const auto &Mem = Opaque.Functions[1];
  ASSERT_TRUE(Mem.LeftOut.empty()) << Mem.LeftOut;
  EXPECT_NE(Mem.Text.find("Skipped x87/MMX instruction"), std::string::npos)
      << Mem.Text;
  EXPECT_EQ(Mem.Text.find(".byte"), std::string::npos);
  EXPECT_NE(Mem.Text.find("return 0x2a;"), std::string::npos) << Mem.Text;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Pair, OS)));
  EXPECT_NE(Walk.find("MMX registers"), std::string::npos);
}

/// \p Explorer goes on with \p Function at \p Starts, as if a jump at the start
/// of the function led there.
void goOnAt(fast::FunctionExplorer &Explorer, fast::ExploredFunction &Function,
            llvm::ArrayRef<va_t> Starts) {
  std::vector<fast::WalkTarget> Targets;
  for (const va_t Start : Starts)
    Targets.push_back({Function.Instructions.front().Address, Start});
  Explorer.extend(Function, Targets);
}

TEST(FastDecompile, DistinguishesImportJumpsFromFallThroughInsideAnEntryGap) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0xeb, 0x02, // Jump to the import stub at Text + 4.
      0xc3, 0xc3, 0xc3, 0xc3,
      0x90, // A separate path falls through into the next listed entry.
      0xc3,
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Text, Text + 7};
  const va_t Stubs[] = {Text + 4};
  fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  Explorer.setImportStubs(Stubs);
  fast::ExploredFunction Function;
  Explorer.explore(Text, Function);
  ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
  ASSERT_EQ(Function.Instructions.size(), 1u);
  EXPECT_TRUE(Function.Instructions.front().LeavesFunction);
  goOnAt(Explorer, Function, {Text + 6});
  ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
  ASSERT_EQ(Function.Instructions.size(), 2u);
  EXPECT_TRUE(Function.Instructions.back().FallsIntoEntry);
  goOnAt(Explorer, Function, {Text + 7});
  EXPECT_NE(Function.Refusal.find("another function starts"),
            std::string::npos);
}

TEST(FastDecompile, LocalBranchesKeepThePreviewInstructionLimit) {
  constexpr va_t Entry = 0x500000;
  constexpr size_t Half = fast::limits::kMaxPreviewInstructions / 2;
  for (const size_t Count : {Half - 1, Half, Half + 1}) {
    SCOPED_TRACE(Count);
    auto Image = fixtureImage();
    auto Listed = fixtureFunctions();
    Listed.emplace_back(Entry, "choose");
    std::vector<uint8_t> Code = {
        0x85, 0xff,                   // test edi, edi
        0x74, 0x06,                   // jz second
        0xb8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
        0xc3,                         // ret
        0x31, 0xc0,                   // second: xor eax, eax
    };
    for (size_t I = 6; I < Count; ++I)
      Code.insert(Code.end(), {0x8d, 0x47, 0x02}); // lea eax, [rdi + 2]
    Code.push_back(0xc3);
    fasttest::mapBytes(Image, ".choices", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const fast::FastViewReader Reader(Image, Listed);
    for (bool Preview : {true, false}) {
      SCOPED_TRACE(Preview);
      auto Page = Preview ? Reader.preview(Entry) : Reader.read(Entry);
      ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
      fast::setKeptBound(0);
      auto Fresh = Preview ? Reader.preview(Entry) : Reader.read(Entry);
      fast::setKeptBound(std::nullopt);
      ASSERT_TRUE(bool(Fresh)) << llvm::toString(Fresh.takeError());
      ASSERT_EQ(Page->has_value(), Fresh->has_value());
      ASSERT_EQ(Page->has_value(), !Preview || Count < Half);
      if (*Page) {
        EXPECT_TRUE((**Page).LeftOut.empty()) << (**Page).LeftOut;
        EXPECT_EQ((**Page).Text, (**Fresh).Text);
        EXPECT_EQ((**Page).Lines, (**Fresh).Lines);
        EXPECT_EQ((**Page).Instructions, (**Fresh).Instructions);
        EXPECT_FALSE((**Page).Partial);
        EXPECT_FALSE((**Fresh).Partial);
      }
    }
  }
}

TEST(FastDecompile, AReturningCallKeepsThePreviewInstructionLimit) {
  constexpr va_t Entry = 0x500000;
  constexpr size_t Half = fast::limits::kMaxPreviewInstructions / 2;
  const auto Check = [&](size_t Count, bool Indirect) {
    SCOPED_TRACE(Count);
    SCOPED_TRACE(Indirect);
    auto Image = fixtureImage();
    auto Listed = fixtureFunctions();
    Listed.emplace_back(Entry, "forward");
    std::vector<uint8_t> Code;
    if (Indirect) {
      Code = {0xff, 0xd7}; // call rdi
    } else {
      Code.push_back(0xe8);
      const uint32_t Delta = static_cast<uint32_t>(AddOne - (Entry + 5));
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Code.push_back(static_cast<uint8_t>(Delta >> (8 * Byte)));
    }
    for (size_t I = 2; I < Count; ++I)
      Code.insert(Code.end(), {0x8d, 0x57, 0x02}); // lea edx, [rdi + 2]
    Code.push_back(0xc3);
    fasttest::mapBytes(Image, ".forward", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const fast::FastViewReader Reader(Image, Listed);
    auto Exact = Reader.read(Entry);
    ASSERT_TRUE(bool(Exact)) << llvm::toString(Exact.takeError());
    EXPECT_FALSE(Exact->has_value());
    auto Page = Reader.preview(Entry);
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    ASSERT_EQ(Page->has_value(), Count < Half);
    fast::setKeptBound(0);
    auto Fresh = Reader.preview(Entry);
    fast::setKeptBound(std::nullopt);
    ASSERT_TRUE(bool(Fresh)) << llvm::toString(Fresh.takeError());
    ASSERT_EQ(Page->has_value(), Fresh->has_value());
    if (*Page) {
      EXPECT_TRUE((**Page).LeftOut.empty()) << (**Page).LeftOut;
      EXPECT_EQ((**Page).Text, (**Fresh).Text);
      EXPECT_EQ((**Page).Lines, (**Fresh).Lines);
      EXPECT_EQ((**Page).Instructions, (**Fresh).Instructions);
      EXPECT_FALSE((**Page).Partial);
    }
  };
  for (const size_t Count : {Half - 1, Half, Half + 1}) {
    Check(Count, false);
    Check(Count, true);
  }
}

TEST(FastDecompile, APreviewRechecksAnIndirectCallToItself) {
  constexpr va_t Entry = 0x500000;
  constexpr uint8_t Code[] = {
      0x48, 0x8d, 0x05, 0xf9, 0xff, 0xff, 0xff, // lea rax, [rip - 7]
      0xff, 0xd0,                               // call rax
      0xb8, 0x2a, 0x00, 0x00, 0x00,             // mov eax, 42
      0xc3,                                     // ret
  };
  auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  Listed.emplace_back(Entry, "reenter");
  fasttest::mapBytes(Image, ".reenter", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const fast::FastViewReader Reader(Image, Listed);
  auto Page = Reader.preview(Entry);
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  fast::setKeptBound(0);
  auto Fresh = Reader.preview(Entry);
  fast::setKeptBound(std::nullopt);
  ASSERT_TRUE(bool(Fresh)) << llvm::toString(Fresh.takeError());
  ASSERT_TRUE(*Page);
  ASSERT_TRUE(*Fresh);
  EXPECT_TRUE((**Fresh).LeftOut.empty()) << (**Fresh).LeftOut;
  EXPECT_EQ((**Page).Text, (**Fresh).Text);
  EXPECT_EQ((**Page).Lines, (**Fresh).Lines);
  EXPECT_EQ((**Page).Instructions, (**Fresh).Instructions);
  EXPECT_EQ((**Page).Partial, (**Fresh).Partial);
  EXPECT_EQ((**Page).LeftOut, (**Fresh).LeftOut);
  EXPECT_NE((**Page).Text.find("does not return"), std::string::npos)
      << (**Page).Text;
}

TEST(FastDecompile, StraightPreviewChargesTheSummaryAndTheListing) {
  constexpr va_t Entry = 0x500000;
  constexpr size_t Half = fast::limits::kMaxPreviewInstructions / 2;
  for (const size_t Count : {Half - 1, Half, Half + 1}) {
    SCOPED_TRACE(Count);
    auto Image = fixtureImage();
    auto Listed = fixtureFunctions();
    Listed.emplace_back(Entry, "straight");
    std::vector<uint8_t> Code;
    for (size_t I = 1; I < Count; ++I) {
      if (I % 2)
        Code.insert(Code.end(), {0x48, 0x8d, 0x47, 1}); // lea rax, [rdi+1]
      else
        Code.insert(Code.end(), {0x48, 0x31, 0xf0}); // xor rax, rsi
    }
    Code.push_back(0xc3);
    fasttest::mapBytes(Image, ".straight", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const fast::FastViewReader Reader(Image, Listed);
    auto Before = Reader.preview(AddOne);
    ASSERT_TRUE(bool(Before)) << llvm::toString(Before.takeError());
    ASSERT_TRUE(Before->has_value());

    auto Page = Reader.preview(Entry);
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    ASSERT_EQ(Page->has_value(), Count < Half);
    fast::setKeptBound(0);
    auto Fresh = Reader.preview(Entry);
    fast::setKeptBound(std::nullopt);
    ASSERT_TRUE(bool(Fresh)) << llvm::toString(Fresh.takeError());
    ASSERT_EQ(Fresh->has_value(), Page->has_value());
    if (*Page) {
      EXPECT_EQ((**Page).Text, (**Fresh).Text);
      EXPECT_EQ((**Page).Lines, (**Fresh).Lines);
      EXPECT_EQ((**Page).Instructions, (**Fresh).Instructions);
    }

    auto After = Reader.preview(AddOne);
    ASSERT_TRUE(bool(After)) << llvm::toString(After.takeError());
    ASSERT_TRUE(After->has_value());
    EXPECT_EQ((**After).Text, (**Before).Text);
    EXPECT_EQ((**After).Lines, (**Before).Lines);
    EXPECT_EQ((**After).Instructions, (**Before).Instructions);
  }
}

TEST(FastDecompile, ForegroundWalkStopsWhenTheReturnSpendsTheBudget) {
  constexpr va_t Entry = 0x401000;
  constexpr uint8_t Code[] = {0xb8, 7, 0, 0, 0, 0xc3}; // mov eax, 7; ret
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Entry};
  fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  fast::ExploredFunction Function;
  using neverd::fast::ViewRead;
  for (auto Read :
       {ViewRead::Preview, ViewRead::Independent, ViewRead::Callees}) {
    SCOPED_TRACE(static_cast<int>(Read));
    size_t Budget = 2;
    Explorer.setReadBudget(&Budget, nullptr, Read);
    Explorer.explore(Entry, Function);
    EXPECT_EQ(Budget, 0u);
    EXPECT_NE(Function.Refusal.find("instruction budget"), std::string::npos);
    EXPECT_TRUE(Function.Instructions.empty());

    Budget = 3;
    Explorer.explore(Entry, Function);
    EXPECT_EQ(Budget, 1u);
    EXPECT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    EXPECT_EQ(Function.Instructions.size(), 2u);
  }
}

TEST(FastDecompile, IndependentWalkStopsAtTheFirstCall) {
  constexpr va_t Entry = 0x401000;
  constexpr uint8_t Code[] = {
      0xe8, 0x06, 0, 0, 0, // call the next function
      0xb8, 7,    0, 0, 0, // mov eax, 7
      0xc3, 0xc3,          // return in the caller and in the callee
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Entry, Entry + 11};
  fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  fast::ExploredFunction Function;
  size_t Budget = 3;
  Explorer.setReadBudget(&Budget, nullptr, neverd::fast::ViewRead::Independent);
  Explorer.explore(Entry, Function);
  EXPECT_FALSE(Function.Refusal.empty());
  EXPECT_EQ(Budget, 2u);

  // The same reader can still walk a leaf and read ordinary summaries.
  Explorer.explore(Entries[1], Function);
  EXPECT_TRUE(Function.Refusal.empty()) << Function.Refusal;
  EXPECT_EQ(Function.Instructions.size(), 1u);
  Budget = 3;
  Explorer.setReadBudget(&Budget, nullptr);
  Explorer.explore(Entry, Function);
  EXPECT_TRUE(Function.Refusal.empty()) << Function.Refusal;
  EXPECT_EQ(Function.Instructions.size(), 3u);
  EXPECT_EQ(Budget, 0u);
}

TEST(FastDecompile, SharedReturnAnswersKeepInferencesLocalToThePass) {
  constexpr va_t Entry = 0x401000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.UserNoReturn[Entry + 1] = true;
  const va_t Entries[] = {Entry, Entry + 1};
  const llvm::DenseMap<va_t, size_t> Index = {{Entry, 0}, {Entry + 1, 1}};
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  fast::FunctionExplorer::ReturnCache Cache(Index);
  const llvm::DenseSet<va_t> Inferred = {Entry, Entry + 2};
  for (bool UseInference : {false, true, false}) {
    fast::FunctionExplorer Reader(Image, Entries, Owners, NoReturn);
    Reader.shareReturns(Cache);
    llvm::DenseSet<va_t> Reads;
    Reader.setReadBudget(nullptr, &Reads);
    if (UseInference)
      Reader.setAlsoNeverReturn(&Inferred);
    EXPECT_EQ(Reader.neverReturnsFrom(Entry), UseInference);
    EXPECT_TRUE(Reader.neverReturnsFrom(Entry + 1));
    EXPECT_EQ(Reader.neverReturnsFrom(Entry + 2), UseInference);
    EXPECT_EQ(Reads.size(), 3u);
  }
}

TEST(FastDecompile, NamesResultsByCallWhenUsesAppearInReverseOrder) {
  // Keep the first result in RBX. Store the second result before using
  // the first, leaving a call with no users in between.
  constexpr va_t Entry = 0x401000;
  constexpr uint8_t Code[] = {0xe8, 0x1b, 0,    0,    0, // call +32
                              0x48, 0x89, 0xc3,          // mov rbx, rax
                              0xe8, 0x17, 0,    0,    0, // call +36
                              0xe8, 0x16, 0,    0,    0, // call +40
                              0x49, 0x89, 0x04, 0x24,    // mov [r12], rax
                              0x48, 0x89, 0xd8, 0xc3,    // mov rax, rbx / ret
                              0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x89,
                              0xf8, 0xc3, // mov rax, rdi / ret
                              0x48, 0x89, 0xf8, 0xc3, 0x48, 0x89, 0xf8, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const auto Out = fasttest::decompile(Image, {{Entry, "nd_fixture_201"},
                                               {Entry + 32, "nd_fixture_202"},
                                               {Entry + 36, "nd_fixture_203"},
                                               {Entry + 40, "nd_fixture_204"}});
  const auto Caller = functionText(Out, "nd_fixture_201");
  EXPECT_NE(Caller.find("v1 = nd_fixture_202("), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("= nd_fixture_203("), std::string::npos) << Out;
  EXPECT_NE(Caller.find("v2 = nd_fixture_204("), std::string::npos) << Out;
  EXPECT_NE(Caller.find(" = v2;"), std::string::npos) << Out;
  EXPECT_NE(Caller.find("return v1;"), std::string::npos) << Out;
}

TEST(FastDecompile, LargeCallerRecomputesReachabilityBeforeListing) {
  constexpr va_t Entry = 0x401000;
  constexpr size_t Span = fast::limits::kLargeListingInstructions;
  std::vector<uint8_t> Code(Span, 0x90);
  // Call a function that only traps, which no-ops lead up to. The first
  // walk runs on through them into it. None belongs in the listing once
  // the callee is known.
  Code.insert(Code.end(), {0xe8, 3, 0, 0, 0, 0x90, 0x90, 0x90, 0x0f, 0x0b});
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Entry, "nd_fixture_112"}, {Entry + Span + 8, "nd_fixture_113"}},
      View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Caller = View.Functions.front();
  ASSERT_TRUE(Caller.LeftOut.empty()) << Caller.LeftOut;
  ASSERT_EQ(Caller.Instructions.size(), Span + 1);
  EXPECT_EQ(Caller.Instructions.back().first, Entry + Span);
  EXPECT_NE(Caller.Text.find("nd_fixture_113("), std::string::npos);
  EXPECT_EQ(Caller.Text.find("return 7;"), std::string::npos);
}

TEST(FastDecompile, DenseWalkKeepsInstructionPositionsAcrossExtensions) {
  fast::ExploredFunction F;
  F.Entry = 0x401000;
  const auto Add = [&](uint32_t Offset) {
    auto &I = F.Instructions.emplace_back();
    I.Address = F.Entry + Offset;
    I.First = 100 + Offset;
    I.Size = 2;
  };
  for (uint32_t Offset : {0, 12, 6, 4, 16, 8, 2, 18})
    Add(Offset);
  F.orderInstructions(64);
  ASSERT_FALSE(F.Starts.empty());
  const auto Check = [&] {
    uint32_t Next = 0;
    for (uint32_t Offset = 0; Offset <= 20; ++Offset) {
      const uint32_t Index = F.indexOf(F.Entry + Offset);
      if (Next < F.Instructions.size() &&
          F.Instructions[Next].Address == F.Entry + Offset) {
        EXPECT_EQ(Index, Next);
        EXPECT_EQ(F.Instructions[Next].First, 100 + Offset);
        ++Next;
      } else {
        EXPECT_EQ(Index, UINT32_MAX);
      }
    }
    EXPECT_EQ(Next, F.Instructions.size());
    EXPECT_EQ(F.indexOf(F.Entry - 1), UINT32_MAX);
    EXPECT_EQ(F.indexOf(F.Entry + 64), UINT32_MAX);
  };
  Check();
  Add(10);
  F.orderInstructions(64);
  Check();
  Add(20);
  F.orderInstructions(64);
  Check();
  Add(14);
  F.orderInstructions(fast::limits::kWalkBitmapBytes);
  EXPECT_TRUE(F.Starts.empty());
  Check();
  F.clear();
  EXPECT_EQ(F.indexOf(0x401000), UINT32_MAX);
}

TEST(FastDecompile, ShortIntegerWalkKeepsEveryInstructionOccurrence) {
  // The first two loads share a prefix and differ in the displacement.
  // A third repeats the first bytes at another address, and the last
  // has an unresolved relocation on its displacement.
  // Two additions exercise temporary values and flag outputs. The last
  // inputs differ only in byte five of a stack displacement or immediate.
  constexpr uint8_t Code[] = {
      0x48, 0x8b, 0x41, 0x18, 0xc3, 0x48, 0x8b, 0x41, 0x28, 0xc3, 0x48, 0x8b,
      0x41, 0x18, 0xc3, 0x48, 0x8b, 0x41, 0x18, 0xc3, 0x48, 0x83, 0xc1, 7,
      0xc3, 0x48, 0x83, 0xc1, 7,    0xc3, 0x48, 0x8b, 0x44, 0x24, 8,    0xc3,
      0x48, 0x8b, 0x44, 0x24, 16,   0xc3, 0xb8, 1,    0,    0,    0,    0xc3,
      0xb8, 1,    0,    0,    1,    0xc3, 0xb8, 1,    0,    0,    0,    0xc3};
  constexpr va_t Entry = 0x401000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Image.UnappliedCodeRelocations.emplace(Entry + 18, 1);
  Image.UnappliedCodeRelocations.emplace(Entry + 58, 1);
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Entry,      Entry + 5,  Entry + 10, Entry + 15,
                          Entry + 20, Entry + 25, Entry + 30, Entry + 36,
                          Entry + 42, Entry + 48, Entry + 54};
  fast::FunctionExplorer Reused(Image, Entries, Owners, NoReturn);
  fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
  size_t Budget = std::size(Code);
  Plain.setReadBudget(&Budget, nullptr);
  for (unsigned K :
       {0, 2, 1, 0, 3, 2, 1, 2, 0, 4, 5, 4, 6, 7, 6, 8, 9, 8, 10}) {
    fast::ExploredFunction A, B;
    Reused.explore(Entries[K], A);
    Plain.explore(Entries[K], B);
    EXPECT_EQ(A.Refusal, B.Refusal);
    if (K == 3 || K == 10) {
      EXPECT_NE(A.Refusal.find("unresolved relocation"), std::string::npos);
      continue;
    }
    ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
    ASSERT_EQ(A.Instructions.size(), 2u);
    ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
    const auto Actual = A.Ops[A.Instructions.front()];
    const auto Expected = B.Ops[B.Instructions.front()];
    ASSERT_EQ(Actual.size(), Expected.size());
    for (size_t I = 0; I < Actual.size(); ++I) {
      EXPECT_EQ(A.Ops.expand(A.Instructions.front(), Actual[I]).Addr,
                Entries[K]);
      EXPECT_EQ(Actual[I].expand(), Expected[I].expand());
    }
  }
}

TEST(FastDecompile, ALocalSizeHintDoesNotLimitTheWalk) {
  constexpr size_t MinSlots =
      (size_t{1} << fast::limits::kMinWideTemplateIndexBits) *
      fast::limits::kScalarTemplateWays;
  std::vector<uint8_t> Code = {0xb8, 19, 0, 0, 0, 0x83, 0xc0, 20, 0xc3};
  Code.resize(2 * MinSlots * fast::limits::kX64TemplateCodeBytes, 0x90);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Image.Entry};
  fast::FunctionExplorer Local(Image, Entries, Owners, NoReturn);
  fast::FunctionExplorer Whole(Image, Entries, Owners, NoReturn);
  fast::X64Templates::Table Small, Full;
  Local.shareTemplates(Small, /*LocalBytes=*/1);
  Whole.shareTemplates(Full);
  ASSERT_TRUE(Small);
  ASSERT_TRUE(Full);
  EXPECT_EQ(Small->scalarCount(), MinSlots);
  EXPECT_LT(Small->scalarCount(), Full->scalarCount());
  fast::ExploredFunction A, B;
  Local.explore(Image.Entry, A);
  Whole.explore(Image.Entry, B);
  ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
  ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
  ASSERT_EQ(A.Instructions.size(), 3u);
  ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
  for (size_t I = 0; I < A.Instructions.size(); ++I) {
    const auto Actual = A.Ops[A.Instructions[I]];
    const auto Expected = B.Ops[B.Instructions[I]];
    ASSERT_EQ(Actual.size(), Expected.size());
    for (size_t J = 0; J < Actual.size(); ++J)
      EXPECT_EQ(A.Ops.expand(A.Instructions[I], Actual[J]),
                B.Ops.expand(B.Instructions[I], Expected[J]));
  }
}

TEST(FastDecompile, IndependentWalkStopsAtCachedTransfers) {
  constexpr va_t Entry = 0x401000;
  constexpr uint8_t Code[] = {0xe8, 7,    0,    0, 0, 0xc3, // call target; ret
                              0xff, 0xd0, 0xc3,             // call rax; ret
                              0x75, 1,    0xc3,             // jne target; ret
                              0xc3};                        // target
  const va_t Entries[] = {Entry, Entry + 6, Entry + 9, Entry + 12};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  fast::X64Templates::Table Table;
  const auto Registers = fast::registerModel(Image);
  fast::X64Templates Maker;
  Maker.enable(Image, nullptr, &Table, std::nullopt, &Registers);
  ASSERT_TRUE(Table);
  EXPECT_EQ(Table->MarkedFor, &Registers);
  for (const va_t At : {Entry, Entry + 6, Entry + 9}) {
    SCOPED_TRACE(At);
    fast::ExploredFunction Function;
    {
      fast::FunctionExplorer Seed(Image, Entries, Owners, NoReturn);
      Seed.shareTemplates(Table);
      Seed.explore(At, Function);
      ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    }
    fast::FunctionExplorer Reader(Image, Entries, Owners, NoReturn);
    size_t Budget = 3;
    Reader.setReadBudget(&Budget, nullptr, fast::ViewRead::Independent);
    Reader.shareTemplates(Table);
    Reader.explore(At, Function);
    EXPECT_TRUE(Function.Instructions.empty());
    EXPECT_NE(Function.Refusal.find("whole-program"), std::string::npos);
    EXPECT_EQ(Budget, 2u);

    Budget = 3;
    Reader.setReadBudget(&Budget, nullptr, fast::ViewRead::Preview);
    Reader.explore(At, Function);
    ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    fast::ExploredFunction Expected;
    size_t Left = 3;
    Plain.setReadBudget(&Left, nullptr, fast::ViewRead::Preview);
    Plain.explore(At, Expected);
    ASSERT_TRUE(Expected.Refusal.empty()) << Expected.Refusal;
    ASSERT_EQ(Function.Instructions.size(), Expected.Instructions.size());
    // A conditional exit can also synthesize a separate transfer.
    ASSERT_FALSE(Function.Instructions.empty());
    for (size_t I = 0; I < Function.Instructions.size(); ++I) {
      EXPECT_EQ(Function.Instructions[I].Address,
                Expected.Instructions[I].Address);
      EXPECT_EQ(Function.Instructions[I].Leaves,
                Expected.Instructions[I].Leaves);
      EXPECT_EQ(Function.Instructions[I].Target,
                Expected.Instructions[I].Target);
    }
    EXPECT_EQ(Budget, Left);
    EXPECT_EQ(Budget, 1u);
  }
  EXPECT_EQ(Table->Arenas.size(), 1u);
}

TEST(FastDecompile, PreparedPagesKeepTargetsAndArgumentsLocalToTheWalk) {
  const auto Image = fixtureImage();
  const auto Listed = fixtureFunctions();
  const fast::FastViewReader Reader(Image, Listed);
  const auto Check = [](const fast::FastFunctionText &Got,
                        const fast::FastFunctionText &Want) {
    EXPECT_EQ(Got.Entry, Want.Entry);
    EXPECT_EQ(Got.Text, Want.Text);
    EXPECT_EQ(Got.LeftOut, Want.LeftOut);
    EXPECT_EQ(Got.Partial, Want.Partial);
    EXPECT_EQ(Got.Instructions, Want.Instructions);
    EXPECT_EQ(Got.Lines, Want.Lines);
  };
  for (const va_t At :
       {AddOne, Caller, Tail, Either, SumList, Caller, AddOne}) {
    SCOPED_TRACE(At);
    const fast::FastViewReader Fresh(Image, Listed);
    for (const bool Preview : {false, true}) {
      auto Want =
          Preview ? Fresh.preview(At)
                  : fast::fastDecompileIndependentFunction(Image, Listed, At);
      auto Got = Preview ? Reader.preview(At) : Reader.read(At);
      ASSERT_TRUE(bool(Want)) << llvm::toString(Want.takeError());
      ASSERT_TRUE(bool(Got)) << llvm::toString(Got.takeError());
      ASSERT_EQ(Got->has_value(), Want->has_value());
      if (*Want)
        Check(**Got, **Want);
    }
    fast::FastDecompileOutput Local, Standalone;
    auto Error = llvm::joinErrors(
        Reader.readLocal(At, Local),
        fast::fastDecompileFunction(Image, Listed, At, Standalone));
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Local.Functions.size(), 1u);
    ASSERT_EQ(Standalone.Functions.size(), 1u);
    EXPECT_EQ(Local.Heading, Standalone.Heading);
    Check(Local.Functions.front(), Standalone.Functions.front());
  }
}

TEST(FastDecompile, SharedLiftsOutliveTheFirstExplorerAndCheckTheLastByte) {
  // MOV eax,imm32. The immediate's high byte is beyond the index key.
  // Fill both the primary and the alternate bucket for this key.
  constexpr size_t Ways = 2 * fast::limits::kScalarTemplateWays;
  std::vector<uint8_t> Code;
  std::vector<va_t> Entries;
  for (size_t I = 0; I <= Ways; ++I) {
    Entries.push_back(0x401000 + Code.size());
    Code.insert(Code.end(),
                {0xc7, 0xc0, 1, 0, 0, static_cast<uint8_t>(I + 1), 0xc3});
  }
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Entry = Entries[0];
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  fast::X64Templates::Table Table;
  fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
  size_t Budget = 4 * Code.size();
  Plain.setReadBudget(&Budget, nullptr);
  Plain.shareTemplates(Table);
  EXPECT_FALSE(Table);
  const auto Check = [&](size_t K, bool Shared) {
    SCOPED_TRACE(K);
    fast::FunctionExplorer Reader(Image, Entries, Owners, NoReturn);
    Reader.shareTemplates(Table);
    ASSERT_TRUE(Table);
    fast::ExploredFunction A, B;
    Reader.explore(Entries[K], A);
    Plain.explore(Entries[K], B);
    ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
    ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
    ASSERT_EQ(A.Instructions.size(), 2u);
    ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
    const auto &Insn = A.Instructions.front();
    EXPECT_EQ(Insn.Template != 0, Shared);
    const auto Actual = A.Ops[Insn];
    const auto Expected = B.Ops[B.Instructions.front()];
    ASSERT_EQ(Actual.size(), Expected.size());
    for (size_t I = 0; I < Actual.size(); ++I)
      EXPECT_EQ(A.Ops.expand(Insn, Actual[I]),
                B.Ops.expand(B.Instructions.front(), Expected[I]));
  };
  // A table with a slot for every instruction keeps a lift at once.
  for (size_t K = 0; K < Ways; ++K) {
    Check(K, false);
    Check(K, true);
  }
  // Even a repeated occurrence still has to decode if all slots are full.
  Check(Ways, false);
  Check(Ways, false);
  Check(0, true);
  // Once the open share of a larger image's table is taken, one cold value
  // leaves room for every recurring form.
  Table = std::make_shared<fast::X64Templates::Storage>(
      Arch::X64, /*BindImmediates=*/false, /*CodeBytes=*/UINT32_MAX,
      fast::X64Templates::X64ControlSlots);
  ASSERT_LT(Table->KeptAtOnce, Table->slotCount());
  Table->NumLifts = static_cast<uint32_t>(Table->KeptAtOnce);
  Check(Ways, false);
  for (size_t K = 0; K < Ways; ++K) {
    Check(K, false);
    Check(K, false);
    Check(K, true);
  }
  Check(Ways, false);
  Check(Ways, false);
  Check(Ways, false);
  Check(0, true);
}

TEST(FastDecompile, SharesX86LiftsWithLocalDisplacementsAndChecksRelocations) {
  // INC and DEC are standalone instructions here. The third load shares
  // its address computation but has a different displacement.
  constexpr uint8_t Code[] = {0x40, 0x8b, 0x45, 4,    0x48, 0xc3, 0x40, 0x8b,
                              0x45, 4,    0x48, 0xc3, 0x40, 0x8b, 0x45, 8,
                              0x48, 0xc3, 0x40, 0x8b, 0x45, 4,    0x48, 0xc3};
  constexpr va_t Entries[] = {0x401000, 0x401006, 0x40100c, 0x401012};
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Entry = Entries[0];
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Image.UnappliedCodeRelocations.emplace(Entries[3] + 3, 1);
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  fast::X64Templates::Table Table;
  fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
  size_t Budget = std::size(Code);
  Plain.setReadBudget(&Budget, nullptr);
  for (size_t K = 0; K < std::size(Entries); ++K) {
    SCOPED_TRACE(K);
    fast::FunctionExplorer Reader(Image, Entries, Owners, NoReturn);
    Reader.shareTemplates(Table);
    fast::ExploredFunction A, B;
    Reader.explore(Entries[K], A);
    Plain.explore(Entries[K], B);
    ASSERT_EQ(A.Refusal, B.Refusal);
    if (K == 3) {
      EXPECT_FALSE(A.Refusal.empty());
      continue;
    }
    ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
    ASSERT_EQ(A.Instructions.size(), 4u);
    ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
    // The first occurrence admits the lift for the others.
    EXPECT_EQ(A.Instructions[0].Template != 0, K != 0);
    EXPECT_EQ(A.Instructions[1].Template != 0, K != 0);
    for (size_t I = 0; I < A.Instructions.size(); ++I) {
      const auto &Insn = A.Instructions[I];
      const auto Actual = A.Ops[Insn];
      const auto Expected = B.Ops[B.Instructions[I]];
      ASSERT_EQ(Actual.size(), Expected.size());
      for (size_t J = 0; J < Actual.size(); ++J)
        EXPECT_EQ(A.Ops.expand(Insn, Actual[J]),
                  B.Ops.expand(B.Instructions[I], Expected[J]));
    }
  }
}

TEST(FastDecompile, RelocationCursorCanSeekBackAcrossBothInventories) {
  BinaryImage Image;
  Image.CodeAddressRelocOperands[0x1004] = {};
  Image.CodeAddressRelocOperands[0x100a] = {};
  Image.DataAddressRelocOperands[0x1006] = {};
  Image.DataAddressRelocOperands[0x100c] = {};
  InstructionRelocationCursor Fields(Image);
  for (va_t At : {0x1000, 0x1004, 0x1005, 0x100d, 0x100f, 0x1006, 0x1000,
                  0x1009, 0x100c, 0x1002, 0x1005}) {
    for (unsigned Size : {1, 2, 4, 5}) {
      bool Expected = false;
      for (va_t I = At; I < At + Size; ++I)
        Expected |= Image.CodeAddressRelocOperands.count(I) ||
                    Image.DataAddressRelocOperands.count(I);
      EXPECT_EQ(Fields.hasAddressField(At, Size), Expected);
    }
  }
}

TEST(FastDecompile, SharedMemoryLiftsBindTheLocalPCAndKeepFixedAddresses) {
  const auto Compare = [](Arch A, bool Fixed, std::vector<uint8_t> Code,
                          bool ExpectSharedLift = true) {
    SCOPED_TRACE(unsigned(Code.front()));
    SCOPED_TRACE(Code.size());
    constexpr va_t Entry = 0x401000;
    BinaryImage Image;
    Image.Arch = A;
    Image.Bits = A == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Image.LoadsAtLinkAddress = Fixed;
    Image.Base = 0x400000;
    Image.Entry = Entry;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const va_t Entries[] = {Entry};
    const ExecutableCodeOwnerIndex Owners(Image);
    const libc::NoReturnTargetIndex NoReturn(Image);
    fast::FunctionExplorer Cached(Image, Entries, Owners, NoReturn);
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    fast::X64Templates::Table Table;
    Cached.shareTemplates(Table);
    size_t Budget = Code.size();
    Plain.setReadBudget(&Budget, nullptr);
    fast::ExploredFunction X, Y;
    Cached.explore(Entry, X);
    ASSERT_TRUE(X.Refusal.empty()) << X.Refusal;
    Cached.explore(Entry, X);
    Plain.explore(Entry, Y);
    ASSERT_TRUE(X.Refusal.empty()) << X.Refusal;
    ASSERT_TRUE(Y.Refusal.empty()) << Y.Refusal;
    ASSERT_EQ(X.Instructions.size(), 3u);
    ASSERT_EQ(Y.Instructions.size(), X.Instructions.size());
    EXPECT_EQ(X.Floating, Y.Floating);
    EXPECT_EQ(X.Intrinsics, Y.Intrinsics);
    EXPECT_EQ(X.UsesUnfollowed, Y.UsesUnfollowed);
    // The first walk kept both. Only one form is a lift of the two.
    const auto Shared = X.Instructions[1].Template;
    EXPECT_EQ(Shared != 0 && Shared == X.Instructions[0].Template,
              ExpectSharedLift);
    for (size_t I = 0; I < X.Instructions.size(); ++I) {
      const auto &Insn = X.Instructions[I];
      EXPECT_EQ(Insn.Calls, Y.Instructions[I].Calls);
      EXPECT_EQ(Insn.Intrinsic, Y.Instructions[I].Intrinsic);
      EXPECT_EQ(Insn.CallNeverReturns, Y.Instructions[I].CallNeverReturns);
      auto Actual = X.Ops[Insn], Expected = Y.Ops[Y.Instructions[I]];
      ASSERT_EQ(Actual.size(), Expected.size());
      for (size_t J = 0; J < Actual.size(); ++J)
        EXPECT_EQ(X.Ops.expand(Insn, Actual[J]),
                  Y.Ops.expand(Y.Instructions[I], Expected[J]));
    }
    if (ExpectSharedLift && X.Instructions[1].Calls) {
      const va_t Site = X.Instructions[1].Address;
      Cached.setEndingCalls({Site});
      Cached.explore(Entry, X);
      ASSERT_TRUE(X.Refusal.empty()) << X.Refusal;
      ASSERT_EQ(X.Instructions.size(), 2u);
      EXPECT_FALSE(X.Instructions.front().CallNeverReturns);
      EXPECT_TRUE(X.Instructions.back().CallNeverReturns);
    }
  };
  // A real NOP may be followed by different bytes at either occurrence.
  Compare(Arch::X64, false, {0x90, 0x90, 0xc3, 0xcc, 0xcc, 0xcc});
  // CMOV keeps its condition and third SELECT operand. A memory
  // source can change its displacement without changing either.
  Compare(Arch::X64, false, {0x0f, 0x4c, 0xc1, 0x0f, 0x4c, 0xc1, 0xc3});
  Compare(Arch::X64, false,
          {0x48, 0x0f, 0x45, 0x44, 0x24, 8, 0x48, 0x0f, 0x45, 0x44, 0x24, 16,
           0xc3});
  Compare(Arch::X64, false, {0x0f, 0x4c, 0xc1, 0x0f, 0x4d, 0xc1, 0xc3}, false);
  // The register stays fixed. Each MOV takes its own unsigned dword,
  // including a high bit or a zero at the end of the code range.
  Compare(Arch::X64, false, {0xb8, 1, 0, 0, 0, 0xb8, 2, 0, 0, 0x80, 0xc3});
  Compare(Arch::X64, false,
          {0x41, 0xb9, 0xff, 0xff, 0xff, 0xff, 0x41, 0xb9, 0, 0, 0, 0, 0xc3});
  Compare(Arch::X64, true, {0xb8, 7, 0, 0, 0, 0xb8, 0, 0x10, 0x40, 0, 0xc3},
          false);
  Compare(Arch::X86, false, {0xb8, 1, 0, 0, 0, 0xb8, 2, 0, 0, 0, 0xc3}, false);
  Compare(Arch::X64, false, {0x48, 0xb8, 1, 0, 0, 0, 0, 0, 0, 0,   0x48,
                             0xb8, 2,    0, 0, 0, 0, 0, 0, 0, 0xc3},
          false);
  // These stores have identical first eight bytes. The tail contains
  // part or all of the literal and must match as well.
  Compare(Arch::X64, false,
          {0x48, 0xc7, 0x44, 0x24, 8, 7, 0, 0, 0, 0x48, 0xc7, 0x44, 0x24, 8, 7,
           0, 0, 0, 0xc3});
  Compare(Arch::X64, false,
          {0x48, 0xc7, 0x84, 0x24, 0, 1, 0, 0, 7, 0, 0, 0,   0x48,
           0xc7, 0x84, 0x24, 0,    1, 0, 0, 7, 0, 0, 0, 0xc3});
  Compare(Arch::X64, false,
          {0x48, 0xc7, 0x44, 0x24, 8, 7, 0, 0, 0, 0x48, 0xc7, 0x44, 0x24, 8, 7,
           0, 0, 1, 0xc3},
          false);
  // A long scalar load can still bind its own signed displacement.
  Compare(Arch::X64, false,
          {0xf3, 0x0f, 0x10, 0x84, 0x24, 4, 1, 0, 0, 0xf3, 0x0f, 0x10, 0x84,
           0x24, 0xfc, 0xfe, 0xff, 0xff, 0xc3});
  // A long store relative to RIP has a different destination at each
  // site. Bind the next PC and the signed displacement independently,
  // checking the entire literal that follows the displacement.
  Compare(Arch::X64, false, {0x48, 0xc7, 5, 4, 1, 0, 0, 7, 0, 0, 0,   0x48,
                             0xc7, 5,    4, 1, 0, 0, 7, 0, 0, 0, 0xc3});
  Compare(Arch::X64, false,
          {0x48, 0xc7, 5,    4,    1,    0,    0, 7, 0, 0, 0,   0x48,
           0xc7, 5,    0xfc, 0xfe, 0xff, 0xff, 7, 0, 0, 0, 0xc3});
  Compare(Arch::X64, false,
          {0x48, 0xc7, 5,    4,    1,    0,    0, 7, 0, 0, 0,   0x48,
           0xc7, 5,    0xfc, 0xfe, 0xff, 0xff, 7, 0, 0, 1, 0xc3},
          false);
  // Byte and sign-extended immediates must not enter the bound offset.
  Compare(Arch::X64, false,
          {0xc6, 0x44, 0x24, 8, 0xff, 0xc6, 0x44, 0x24, 0xf0, 0xff, 0xc3});
  Compare(Arch::X64, false,
          {0x83, 0x79, 8, 0xff, 0x83, 0x79, 0xf0, 0xff, 0xc3});
  Compare(Arch::X64, false, {0x80, 0x79, 8, 0, 0x80, 0x79, 0xf0, 1, 0xc3},
          false);
  // A zero displacement has no address addition, so the lift is another one.
  // Its exact encoding collides with the packed key for the first instruction.
  Compare(Arch::X64, false, {0x83, 0x79, 8, 0, 0x83, 0x79, 0, 0, 0xc3}, false);
  // A displacement classified as an address needs its own lift.
  Compare(
      Arch::X64, true,
      {0x83, 0xb9, 8, 0, 0, 0, 0xff, 0x83, 0xb9, 0, 0x10, 0x40, 0, 0xff, 0xc3},
      false);
  Compare(Arch::X64, false,
          {0x81, 0x79, 4, 5, 0, 0, 0, 0x81, 0x79, 0xf8, 5, 0, 0, 0, 0xc3});
  Compare(Arch::X64, false,
          {0xf2, 0x0f, 0x2a, 0xc0, 0xf2, 0x0f, 0x2a, 0xc0, 0xc3});
  Compare(Arch::X64, false, {0x0f, 0x2f, 0xc1, 0x0f, 0x2f, 0xc1, 0xc3});
  Compare(Arch::X64, false, {0xf3, 0xa4, 0xf3, 0xa4, 0xc3});
  // A short segment tail has no readable bytes beyond the return.
  Compare(Arch::X64, false, {0x59, 0x59, 0xc3});
  Compare(Arch::X64, false, {0xff, 0xd0, 0xff, 0xd0, 0xc3});
  Compare(Arch::X64, false, {0xff, 0x51, 8, 0xff, 0x51, 16, 0xc3});
  // Equal RIP-relative call encodings refer to different slots.
  Compare(Arch::X64, false,
          {0xff, 0x15, 4, 0, 0, 0, 0xff, 0x15, 4, 0, 0, 0, 0xc3}, false);
  Compare(Arch::X64, false, {0x0f, 0x28, 0x41, 16, 0x0f, 0x28, 0x41, 32, 0xc3});
  Compare(Arch::X64, false,
          {0xf3, 0x0f, 0x58, 0x41, 4, 0xf3, 0x0f, 0x58, 0x41, 8, 0xc3});
  Compare(Arch::X64, false, {0x0f, 0x57, 0xc9, 0x0f, 0x57, 0xc9, 0xc3});
  // SETNE reads flags and writes only the low byte. IMUL has a wide product.
  Compare(Arch::X64, false, {0x0f, 0x95, 0xc0, 0x0f, 0x95, 0xc0, 0xc3, 0xcc});
  Compare(Arch::X64, false,
          {0x48, 0x0f, 0xaf, 0xc1, 0x48, 0x0f, 0xaf, 0xc1, 0xc3});
  // Scalar vector loads fill the upper lanes. Bind each signed displacement
  // and, for the second pair, the address following that particular load.
  Compare(Arch::X64, false,
          {0xf3, 0x0f, 0x10, 0x41, 4, 0xf3, 0x0f, 0x10, 0x41, 0xf0, 0xc3});
  Compare(Arch::X64, false,
          {0xf2, 0x0f, 0x10, 5, 4, 0, 0, 0, 0xf2, 0x0f, 0x10, 5, 0xf0, 0xff,
           0xff, 0xff, 0xc3});
  Compare(Arch::X86, false,
          {0x0f, 0x10, 0x49, 4, 0x0f, 0x10, 0x49, 0xf0, 0xc3});
  // An integer shift with its complete flag computation.
  Compare(Arch::X64, false, {0x48, 0xc1, 0xe8, 8, 0x48, 0xc1, 0xe8, 8, 0xc3});
  // A positive displacement followed by a negative one with a different PC.
  Compare(
      Arch::X64, false,
      {0x48, 0x8b, 5, 4, 0, 0, 0, 0x48, 0x8b, 5, 0xf2, 0xff, 0xff, 0xff, 0xc3});
  Compare(Arch::X86, false, {0x8b, 0x41, 4, 0x8b, 0x41, 0xf0, 0xc3});
  // In a fixed image 0x401000 is an address, even without a relocation.
  Compare(Arch::X86, true,
          {0x8b, 0x81, 4, 0, 0, 0, 0x8b, 0x81, 0, 0x10, 0x40, 0, 0xc3}, false);
}

TEST(FastDecompile, ShortLookupDoesNotCompleteATruncatedOperandWithZeroes) {
  fast::X64Templates::Entry Slot;
  Slot.Size = 3;
  Slot.Mask = 0xffffff;
  Slot.Bytes = 0x41ff;
  constexpr uint8_t Tail[] = {0xff, 0x41};
  int64_t Delta = 0;
  const auto Key = fast::X64Templates::word(Tail, std::size(Tail));
  EXPECT_EQ(Key, Slot.Bytes);
  EXPECT_FALSE(Slot.matches(Key, Tail, std::size(Tail), Delta));

  // An exact long store differs only in the final byte. The key may
  // match even when the entire trailing literal lies outside the range.
  constexpr uint8_t Store[] = {0x48, 0xc7, 0x84, 0x24, 0, 1, 0, 0, 7, 0, 0, 0};
  Slot.Size = sizeof(Store);
  Slot.Bytes = fast::X64Templates::word(Store, sizeof(Store));
  Slot.Tail = 7;
  EXPECT_FALSE(Slot.matches(Slot.Bytes, Store, sizeof(Slot.Bytes), Delta));
  EXPECT_FALSE(Slot.matches(Slot.Bytes, Store, sizeof(Store) - 1, Delta));
  EXPECT_TRUE(Slot.matches(Slot.Bytes, Store, sizeof(Store), Delta));
  Slot.Tail |= 1u << 24;
  EXPECT_FALSE(Slot.matches(Slot.Bytes, Store, sizeof(Store), Delta));

  // With a variable disp32 the entire immediate still has to match.
  Slot.Field = {4, 0, false, 4};
  Slot.Mask = UINT64_MAX;
  const uint64_t Word = Slot.Bytes;
  Slot.Bytes = 0x000000072484c748ULL;
  EXPECT_FALSE(Slot.matches(Word, Store, sizeof(Store) - 1, Delta));
  EXPECT_TRUE(Slot.matches(Word, Store, sizeof(Store), Delta));
  EXPECT_EQ(Delta, 256);
  Slot.Bytes |= uint64_t{1} << 56;
  EXPECT_FALSE(Slot.matches(Word, Store, sizeof(Store), Delta));
}

TEST(FastDecompile, RemembersNearAndDistantInstructionStartsOnlyForThisWalk) {
  constexpr va_t Entry = 0x401000;
  constexpr va_t Far = Entry + fast::limits::kWalkBitmapBytes;
  constexpr uint8_t Ret[] = {0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  const va_t Starts[] = {Entry - 1,  Entry,   Entry + 63,
                         Entry + 64, Far - 1, Far};
  for (va_t Address : Starts)
    fasttest::mapBytes(Image, ".text", Address,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Ret), std::end(Ret));
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Entry};
  fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  fast::ExploredFunction Function;
  size_t Budget = 0;
  Explorer.setReadBudget(&Budget, nullptr);
  for (unsigned Walk = 0; Walk < 2; ++Walk) {
    Budget = std::size(Starts);
    Explorer.explore(Entry, Function);
    goOnAt(Explorer, Function, Starts);
    goOnAt(Explorer, Function, Starts);
    ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    ASSERT_EQ(Function.Instructions.size(), std::size(Starts));
    EXPECT_EQ(Budget, 0u);
    for (size_t I = 0; I < std::size(Starts); ++I)
      EXPECT_EQ(Function.Instructions[I].Address, Starts[I]);
  }
}

TEST(FastDecompile, IndexesDenseExtensionsWithoutHidingEarlierDistantStarts) {
  constexpr va_t Entry = 0x401000;
  constexpr size_t Span = fast::limits::kWalkBitmapBytes;
  std::vector<uint8_t> Code(Span + 130, 0x90);
  Code.front() = Code.back() = 0xc3;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Entry};
  fast::FunctionExplorer Explorer(Image, Entries, Owners, NoReturn);
  fast::ExploredFunction Function;
  size_t Budget = 0;
  Explorer.setReadBudget(&Budget, nullptr);
  for (bool DistantFirst : {true, false}) {
    Budget = Code.size();
    Explorer.explore(Entry, Function);
    // The same start can be reached first by a distant branch or by
    // continuing a dense walk. Neither path should charge it twice.
    const va_t DistantInsnStart = Entry + Span + 128;
    if (DistantFirst)
      goOnAt(Explorer, Function, {DistantInsnStart});
    goOnAt(Explorer, Function, {Entry + 2});
    goOnAt(Explorer, Function, {Entry + 1});
    goOnAt(Explorer, Function, {DistantInsnStart, Entry + Span});
    ASSERT_TRUE(Function.Refusal.empty()) << Function.Refusal;
    ASSERT_EQ(Function.Instructions.size(), Code.size());
    EXPECT_EQ(Budget, 0u);
    EXPECT_EQ(Function.indexOf(DistantInsnStart), Span + 128);
    EXPECT_EQ(Function.Starts.empty(), DistantFirst);
  }
}

TEST(FastDecompile, ReadsAFunctionWhoseLastJumpHoldsAnotherEntry) {
  // ends: mov ecx, 0x4000; rex.W jmp [rip+X] through the slot of puts, as
  // MSVC ends a function with a tail jump through the import table; the
  // jump's last six bytes, jmp [rip+X] alone, are listed as a function.
  // lea_over: lea rdx, [rip]; ret, with an entry in the lea, and
  // test_over: test edi, edi; je (rel32) to the ret after it, with an entry
  // in the je: control goes on past both of those starts.
  constexpr va_t Text = 0x401000, Slot = 0x403000;
  constexpr uint8_t Code[] = {
      0xb9, 0x00, 0x40, 0x00, 0x00,             // 0x401000 mov ecx, 0x4000
      0x48, 0xff, 0x25, 0xf4, 0x1f, 0x00, 0x00, // 0x401005 rex.W jmp [rip+X]
      0xcc, 0xcc, 0xcc, 0xcc,                   // 0x40100c
      0x48, 0x8d, 0x15, 0x00, 0x00, 0x00, 0x00, // 0x401010 lea rdx, [rip]
      0xc3,                                     // 0x401017 ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // 0x401018
      0x85, 0xff,                                     // 0x401020 test edi, edi
      0x0f, 0x84, 0x00, 0x00, 0x00, 0x00,             // 0x401022 je 0x401028
      0xc3,                                           // 0x401028 ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  static constexpr uint8_t Empty[8] = {};
  fasttest::mapBytes(Image, ".got", Slot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Empty), std::end(Empty));
  fasttest::bindImport(Image, "puts", Slot);
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "ends"},
                                  {0x401006, "inner_jump"},
                                  {0x401010, "lea_over"},
                                  {0x401011, "inner_lea"},
                                  {0x401020, "test_over"},
                                  {0x401023, "inner_test"}});
  // The jump leaves where it goes: the function it ends is read, and the
  // entry inside it is the same jump.
  EXPECT_EQ(Out.find("ends at 0x401000 is left out"), std::string::npos) << Out;
  EXPECT_NE(fasttest::functionText(Out, "ends").find("puts("),
            std::string::npos)
      << Out;
  EXPECT_NE(fasttest::functionText(Out, "inner_jump").find("puts("),
            std::string::npos)
      << Out;
  // Past the lea and the je control goes on, into the other functions.
  EXPECT_NE(Out.find("lea_over at 0x401010 is left out: the instruction at "
                     "0x401010 runs into the function at 0x401011"),
            std::string::npos)
      << Out;
  // The test before the crossing branch is still available. Do not
  // follow either arm of a branch whose bytes belong to two functions.
  const auto Prefix = functionText(Out, "test_over");
  EXPECT_NE(
      Prefix.find(
          "the instruction at 0x401022 runs into the function at 0x401023"),
      std::string::npos)
      << Out;
  EXPECT_EQ(Prefix.find("return "), std::string::npos) << Out;
}

// The two largest addresses are the ones a hash map of addresses keeps for
// its own empty and erased slots, and a lookup of either finds such a slot,
// whose name was never made: the text named a store to address -1 with
// whatever that memory held, or the route crashed (Node.js 24's
// ossl_aes_gcm_encrypt_avx512 has one such store).
TEST(FastDecompile, WritesAStoreToAnAddressHashMapsKeepForThemselves) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0x48, 0x8d, 0x05, 0xf9, 0xff, 0xff, 0xff, // 0x401000 lea rax, [rip-7]
      0x48, 0x2d, 0x01, 0x10, 0x40, 0x00,       // 0x401007 sub rax, 0x401001
      0x48, 0xc7, 0x00, 0x00, 0x00, 0x00, 0x00, // 0x40100d mov qword [rax], 0
      0xc3,                                     // 0x401014 ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out = fasttest::decompile(Image, {{Text, "stores"}});
  const std::string Stores = fasttest::functionText(Out, "stores");
  EXPECT_NE(Stores.find("FFFFFFFFFFFFFFFF = 0;"), std::string::npos) << Out;
  EXPECT_EQ(Stores.find("*(uint64_t *) ="), std::string::npos) << Out;
}

// A call of either of those addresses is no call of the image's code: the
// function is left out for it, not read with what a slot of a map holds.
TEST(FastDecompile, LeavesOutACallOfAnAddressHashMapsKeepForThemselves) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0x31, 0xc0,                   // 0x401000 xor eax, eax
      0xe8, 0xf8, 0xef, 0xbf, 0xff, // 0x401002 call 0xffffffffffffffff
      0xc3,                         // 0x401007 ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out = fasttest::decompile(Image, {{Text, "calls"}});
  EXPECT_NE(Out.find("calls at 0x401000 is left out: the transfer at 0x401002 "
                     "names 0xFFFFFFFFFFFFFFFF, which is not an address of the "
                     "image"),
            std::string::npos)
      << Out;
}

// The other ways code names those addresses: a register that holds one is
// called as the value it is, and a call through a slot at one, or a jump
// to one, leaves the function out as a call of one does.
TEST(FastDecompile, ReadsOtherTransfersToAddressesHashMapsKeepForThemselves) {
  constexpr va_t Text = 0x401000;
  constexpr uint8_t Code[] = {
      0x48, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff,       // 0x401000 mov rax, -1
      0xff, 0xd0,                                     // 0x401007 call rax
      0xc3,                                           // 0x401009 ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,             // 0x40100a
      0xff, 0x14, 0x25, 0xff, 0xff, 0xff, 0xff,       // 0x401010 call [-1]
      0xc3,                                           // 0x401017 ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // 0x401018
      0xe9, 0xda, 0xef, 0xbf, 0xff,                   // 0x401020 jmp -1
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "through_register"},
                                  {0x401010, "through_slot"},
                                  {0x401020, "jumps"}});
  const std::string Register = fasttest::functionText(Out, "through_register");
  EXPECT_NE(Register.find("(*"), std::string::npos) << Out;
  EXPECT_EQ(Register.find("sub_FFFFFFFFFFFFFFFF"), std::string::npos) << Out;
  EXPECT_NE(Out.find("through_slot at 0x401010 is left out: the transfer at "
                     "0x401010 names 0xFFFFFFFFFFFFFFFF, which is not an "
                     "address of the image"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("jumps at 0x401020 is left out: the transfer at 0x401020 "
                     "names 0xFFFFFFFFFFFFFFFF, which is not an address of the "
                     "image"),
            std::string::npos)
      << Out;
}

namespace {
/// A 64-bit Windows image of \p Subsystem whose code calls through the slot
/// at 0x403000, bound to \p Name of \p Module.
BinaryImage win64Caller(llvm::ArrayRef<uint8_t> Code, uint16_t Subsystem,
                        const char *Module, const char *Name) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.DynInfo.PESubsystem = Subsystem;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".idata", 0x403000, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  Import Bound;
  Bound.Module = Module;
  Bound.Name = Name;
  Bound.IATAddr = 0x403000;
  Image.Imports.push_back(Bound);
  return Image;
}

void checkDirectTransfers(Arch Machine, va_t Entry) {
  // A second occurrence of each encoding goes backwards to itself. Each
  // conditional also has a return on the path through the next instruction.
  std::vector<uint8_t> Code;
  std::vector<va_t> Entries;
  const auto Add = [&](std::initializer_list<uint8_t> Bytes) {
    Entries.push_back(Entry + Code.size());
    Code.insert(Code.end(), Bytes);
  };
  for (uint8_t CC = 0; CC != 16; ++CC) {
    const auto Short = static_cast<uint8_t>(0x70 + CC);
    const auto Near = static_cast<uint8_t>(0x80 + CC);
    Add({Short, 1, 0xc3, 0xc3});
    Add({Short, 0xfe, 0xc3});
    Add({0x0f, Near, 1, 0, 0, 0, 0xc3, 0xc3});
    Add({0x0f, Near, 0xfa, 0xff, 0xff, 0xff, 0xc3});
  }
  Add({0xeb, 1, 0xcc, 0xc3});
  Add({0xeb, 0xfe});
  Add({0xe9, 1, 0, 0, 0, 0xcc, 0xc3});
  Add({0xe9, 0xfb, 0xff, 0xff, 0xff});
  Add({0xe8, 7, 0, 0, 0, 0xc3});
  const va_t Never = Entry + Code.size();
  Add({0xe8, 0xfb, 0xff, 0xff, 0xff, 0xc3});
  Add({0xe8, 0, 0, 0, 0, 0x58, 0xc3}); // Materialize the next PC.
  Add({0xe9, 0, 0, 0, 0});             // The destination is another function.
  const va_t GetPC = Entry + Code.size();
  Add({0xe8, 1, 0, 0, 0, 0xc3});
  Add({0x8b, 0x1c, 0x24, 0xc3}); // MOV EBX,[ESP] / RET
  Add({0xc2, 8, 0});             // Cleanup belongs to this occurrence only.
  Add({0xc2, 4, 0});
  Add({0xe8, 0, 0, 0, 0x80, 0xc3}); // May wrap the 32-bit address space.
  const va_t Fixup = Entry + Code.size();
  Add({0xe8, 1, 0, 0, 0, 0xc3});
  Add({0x0f, 0x85, 0}); // The displacement is truncated.

  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Machine;
  Image.Bits = Machine == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
  Image.Base = Entry;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  Image.UnappliedCodeRelocations.emplace(Fixup + 1, 4);
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const llvm::DenseSet<va_t> NoReturnEntries = {Never};
  for (bool Shared : {false, true}) {
    SCOPED_TRACE(Shared);
    fast::FunctionExplorer Cached(Image, Entries, Owners, NoReturn);
    fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
    const auto Registers = fast::registerModel(Image);
    for (auto *Explorer : {&Cached, &Plain})
      Explorer->setReturnPops(Registers.ReturnPops, Registers.TakesNextAddress,
                              Registers.ReturnsCallAddress,
                              Registers.CallAddressAdds,
                              Registers.CallAddressLink);
    fast::X64Templates::Table Table;
    if (Shared)
      Cached.shareTemplates(Table);
    Cached.setAlsoNeverReturn(&NoReturnEntries);
    Plain.setAlsoNeverReturn(&NoReturnEntries);
    size_t Budget = Code.size();
    Plain.setReadBudget(&Budget, nullptr);
    fast::ExploredFunction A, B;
    for (va_t At : Entries) {
      SCOPED_TRACE(At);
      Cached.explore(At, A);
      Plain.explore(At, B);
      ASSERT_EQ(A.Refusal, B.Refusal);
      if (At >= Fixup) {
        EXPECT_FALSE(A.Refusal.empty());
        continue;
      }
      ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
      ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
      ASSERT_FALSE(A.Instructions.empty());
      if (At == GetPC && Machine == Arch::X86)
        EXPECT_FALSE(A.Instructions.front().Calls);
      if (Shared && At == Never)
        EXPECT_NE(A.Instructions.front().Template, 0u);
      for (size_t I = 0; I < A.Instructions.size(); ++I) {
        const auto &X = A.Instructions[I];
        const auto &Y = B.Instructions[I];
        EXPECT_EQ(X.Address, Y.Address);
        EXPECT_EQ(X.Size, Y.Size);
        EXPECT_EQ(X.Pops, Y.Pops);
        EXPECT_EQ(X.Target, Y.Target);
        EXPECT_EQ(X.Leaves, Y.Leaves);
        EXPECT_EQ(bool(X.Calls), bool(Y.Calls));
        EXPECT_EQ(bool(X.CallNeverReturns), bool(Y.CallNeverReturns));
        EXPECT_EQ(bool(X.LeavesFunction), bool(Y.LeavesFunction));
        const auto Ops = A.Ops[X];
        const auto Expected = B.Ops[Y];
        ASSERT_EQ(Ops.size(), Expected.size());
        for (size_t J = 0; J < Ops.size(); ++J)
          EXPECT_EQ(A.Ops.expand(X, Ops[J]), B.Ops.expand(Y, Expected[J]));
      }
    }
  }
}

TEST(FastDecompile, ReusedDirectTransfersMatchBudgetedDecodes) {
  checkDirectTransfers(Arch::X64, 0x401000);
}

TEST(FastDecompile, ReusesX86TransfersWithTheirOriginalOperandWidths) {
  checkDirectTransfers(Arch::X86, 0x401000);
  checkDirectTransfers(Arch::X86, 0x90001000);
}

/// A System V x86-64 image whose code calls through the slot at 0x403000,
/// bound to \p Name.
BinaryImage sysvCaller(llvm::ArrayRef<uint8_t> Code, const char *Name) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, Name, 0x403000);
  return Image;
}
} // namespace

TEST(FastDecompile, ReusedMemoryOperandsMatchEveryDecodedOccurrence) {
  // The same field in the encoding can denote a different object or a
  // different stack slot at every occurrence. A zero displacement omits
  // an addition. The SIB scale can also equal the displacement.
  constexpr va_t Entry = 0x401000;
  std::vector<uint8_t> Code;
  std::vector<va_t> Entries;
  const auto Add = [&](std::initializer_list<uint8_t> Bytes) {
    Entries.push_back(Entry + Code.size());
    Code.insert(Code.end(), Bytes);
    Code.push_back(0xc3);
  };
  Add({0x48, 0x8d, 0x05, 1, 0, 0, 0});
  Add({0x48, 0x8d, 0x05, 1, 0, 0, 0});
  Add({0x48, 0x8d, 0x05, 0xf0, 0xff, 0xff, 0xff});
  Add({0x48, 0x8d, 0x05, 0, 0, 0, 0});
  Add({0x48, 0x8b, 0x44, 0x8a, 4});
  Add({0x48, 0x8b, 0x44, 0x8a, 0x80});
  Add({0x48, 0x89, 0x84, 0x24, 0, 1, 0, 0});
  Add({0x48, 0x89, 0x84, 0x24, 0, 1, 0, 0x80});
  Add({0x8b, 0x05, 0, 0, 0, 0x80});
  Add({0x8b, 0x05, 0xff, 0xff, 0xff, 0x7f});
  // The address-size prefix wraps an EIP-relative reference. Identical
  // bytes at different PCs cannot reuse its final numeric address.
  Add({0x67, 0x8b, 0x05, 8, 0, 0, 0});
  Add({0x67, 0x8b, 0x05, 8, 0, 0, 0});
  Add({0x3b, 0x05, 8, 0, 0, 0});
  Add({0x3b, 0x05, 8, 0, 0, 0});
  // One address addition can move with its displacement. Memory
  // updates such as xor [rsp + disp8],ecx may build the address twice.
  for (uint8_t D : {1, 4, 127, 128, 255, 0}) {
    Add({0x48, 0x63, 0x44, 0x24, D});
    Add({0x0f, 0xb6, 0x44, 0x24, D});
    Add({0x48, 0x0f, 0xbf, 0x44, 0x24, D});
    Add({0x48, 0x03, 0x44, 0x24, D});
    Add({0x48, 0x3b, 0x44, 0x24, D});
    Add({0x48, 0x85, 0x44, 0x24, D});
    Add({0x48, 0x31, 0x4c, 0x24, D});
    Add({0x48, 0x09, 0x4c, 0x24, D});
  }
  Add({0x0f, 0xbe, 0x05, 8, 0, 0, 0});
  Add({0x0f, 0xbe, 0x05, 0xf0, 0xff, 0xff, 0xff});
  Add({0x67, 0x0f, 0xb6, 0x05, 8, 0, 0, 0});
  Add({0x67, 0x0f, 0xb6, 0x05, 8, 0, 0, 0});
  Add({0x48, 0x69, 0xc1, 1, 2, 3, 4});
  Add({0x48, 0x69, 0xc1, 1, 2, 3, 5});
  Add({0xc1, 0xe8, 3, 0xc1, 0xc0, 7});
  Add({0xc1, 0xe8, 3, 0xc1, 0xc0, 7});
  Add({0x48, 0x8d, 0x05, 1, 0, 0, 0});
  const va_t Relocated = Entries.back();
  Entries.push_back(Entry + Code.size());
  Code.insert(Code.end(), {0x48, 0x8d, 0x05, 1, 0});

  auto Image = sysvCaller(Code, "unused");
  Image.UnappliedCodeRelocations.emplace(Relocated + 6, 1);
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  fast::FunctionExplorer Cached(Image, Entries, Owners, NoReturn);
  fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
  fast::X64Templates::Table Table;
  Cached.shareTemplates(Table);
  size_t Budget = Code.size() * 2;
  Plain.setReadBudget(&Budget, nullptr);
  for (bool Reverse : {false, true}) {
    for (size_t I = 0; I < Entries.size(); ++I) {
      const va_t At = Entries[Reverse ? Entries.size() - 1 - I : I];
      SCOPED_TRACE(At);
      fast::ExploredFunction A, B;
      Cached.explore(At, A);
      Plain.explore(At, B);
      ASSERT_EQ(A.Refusal, B.Refusal);
      if (At == Relocated || At == Entries.back()) {
        EXPECT_FALSE(A.Refusal.empty());
        continue;
      }
      ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
      ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
      for (size_t J = 0; J < A.Instructions.size(); ++J) {
        const auto Actual = A.Ops[A.Instructions[J]];
        const auto Expected = B.Ops[B.Instructions[J]];
        ASSERT_EQ(Actual.size(), Expected.size());
        for (size_t K = 0; K < Actual.size(); ++K)
          EXPECT_EQ(A.Ops.expand(A.Instructions[J], Actual[K]),
                    B.Ops.expand(B.Instructions[J], Expected[K]));
      }
    }
  }
}

// Win64 passes the arguments past its four registers in words on the stack,
// above the 32 bytes the caller keeps for the registers. A call of a
// Windows API routine the user-mode headers declare lists them, and the
// stores that put them there are the call's.
TEST(FastDecompile, AWin64CallOfADeclaredRoutineListsItsStackWords) {
  // CreateFileW's sixth and fifth arguments are DWORDs, stored with
  // four-byte moves; its seventh is a HANDLE.
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x48,                   // sub rsp, 0x48
      0x48, 0xc7, 0x44, 0x24, 0x30, 0, 0, 0, 0, // mov qword [rsp+0x30], 0
      0xc7, 0x44, 0x24, 0x28, 0x80, 0, 0, 0,    // mov dword [rsp+0x28], 0x80
      0xc7, 0x44, 0x24, 0x20, 3,    0, 0, 0,    // mov dword [rsp+0x20], 3
      0x45, 0x31, 0xc9,                         // xor r9d, r9d
      0x41, 0xb8, 1,    0,    0,    0,          // mov r8d, 1
      0xba, 0,    0,    0,    0x80,             // mov edx, 0x80000000
      0xff, 0x15, 0xcf, 0x1f, 0,    0,          // call [0x403000]
      0x48, 0x83, 0xc4, 0x48,                   // add rsp, 0x48
      0xc3,                                     // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "CreateFileW");
  const std::string Out = fasttest::decompile(Image, {{0x401000, "opens"}});
  const std::string Opens = fasttest::functionText(Out, "opens");
  EXPECT_NE(Opens.find("CreateFileW(rcx, 0x80000000, 1, 0, 3, 0x80, 0)"),
            std::string::npos)
      << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Opens)) << Out;
}

// Repeated calls can use the same argument slots. A read crossing into
// just one byte of a slot keeps every matching store, but an adjacent
// read does not. Include reads starting below and above the slots.
TEST(FastDecompile, ChecksReadBoundariesAcrossRepeatedStackArguments) {
  const auto Listing = [](uint8_t Offset) {
    std::vector<uint8_t> Code{0x48, 0x83, 0xec, 0x68};
    for (unsigned I = 0; I < 4; ++I) {
      Code.insert(Code.end(), {0x48, 0xc7, 0x44, 0x24, 0x30, 0, 0, 0,    0,
                               0xc7, 0x44, 0x24, 0x28, 0x80, 0, 0, 0,    0xc7,
                               0x44, 0x24, 0x20, 3,    0,    0, 0, 0xff, 0x15});
      const uint32_t Delta = 0x2000 - Code.size() - 4;
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Code.push_back(static_cast<uint8_t>(Delta >> (8 * Byte)));
    }
    Code.insert(Code.end(),
                {0x8b, 0x44, 0x24, Offset, 0x48, 0x83, 0xc4, 0x68, 0xc3});
    const auto Image = win64Caller(Code, 3, "KERNEL32.dll", "CreateFileW");
    return fasttest::decompile(Image, {{0x401000, "nd_fixture_367"}});
  };
  for (uint8_t Offset : {0x1c, 0x1d, 0x23, 0x24, 0x37, 0x38, 0x60}) {
    SCOPED_TRACE(unsigned(Offset));
    const auto Text = Listing(Offset);
    EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
    const llvm::StringRef View(Text);
    EXPECT_EQ(View.count(" = 3;"), Offset == 0x1d || Offset == 0x23 ? 4u : 0u)
        << Text;
    EXPECT_EQ(View.count(" = 0;"), Offset == 0x37 ? 4u : 0u) << Text;
    EXPECT_EQ(View.count(" = 0x80;"), 0u) << Text;
  }
}

// A Win64 caller stores two separate dwords into the fifth argument's
// word. The call takes the low one. Its store also forms part of the
// larger object, so the text must still show it.
TEST(FastDecompile, KeepsAStoreWhenAnotherWriteTouchesTheArgumentWord) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x48,                   // sub rsp, 0x48
      0x48, 0xc7, 0x44, 0x24, 0x30, 0, 0, 0, 0, // mov qword [rsp+0x30], 0
      0xc7, 0x44, 0x24, 0x28, 0x80, 0, 0, 0,    // mov dword [rsp+0x28], 0x80
      0xc7, 0x44, 0x24, 0x20, 3,    0, 0, 0,    // mov dword [rsp+0x20], 3
      0xc7, 0x44, 0x24, 0x24, 7,    0, 0, 0,    // mov dword [rsp+0x24], 7
      0x45, 0x31, 0xc9,                         // xor r9d, r9d
      0x41, 0xb8, 1,    0,    0,    0,          // mov r8d, 1
      0xba, 0,    0,    0,    0x80,             // mov edx, 0x80000000
      0xff, 0x15, 0xc7, 0x1f, 0,    0,          // call [0x403000]
      0x48, 0x83, 0xc4, 0x48,                   // add rsp, 0x48
      0xc3,                                     // ret
  };
  const auto Image = win64Caller(Code, 3, "KERNEL32.dll", "CreateFileW");
  const auto Text = fasttest::decompile(Image, {{0x401000, "opens"}});
  EXPECT_NE(Text.find("CreateFileW(rcx, 0x80000000, 1, 0, 3, 0x80, 0)"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("local_28 = 3;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("local_24 = 7;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("local_20 ="), std::string::npos) << Text;
}

// A stub that only jumps through an import's slot takes what the import
// takes, words on the stack too, and passes them on.
TEST(FastDecompile, AWin64StubOfADeclaredRoutinePassesItsStackWordsOn) {
  constexpr uint8_t Code[] = {
      0xff, 0x25, 0xfa, 0x1f, 0, 0, // jmp [0x403000]
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "CreateFileW");
  const std::string Out = fasttest::decompile(Image, {{0x401000, "stub"}});
  EXPECT_NE(Out.find("stub(uint64_t rcx, uint64_t rdx, uint64_t r8, "
                     "SECURITY_ATTRIBUTES *r9, uint32_t stack_28, uint32_t "
                     "stack_30, uint64_t stack_38)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("CreateFileW(rcx, rdx, r8, r9, stack_28, stack_30, "
                     "stack_38)"),
            std::string::npos)
      << Out;
}

namespace {
/// An unwind record of the function [Begin, End) whose calls at the
/// Guarded ranges land at Pad.
struct Landing {
  va_t Begin = 0;
  va_t End = 0;
  std::vector<std::pair<va_t, va_t>> Guarded;
  va_t Pad = 0;
  /// The rules of its frame, and whether a description of it is at hand.
  std::vector<CFIInstruction> Rules = {};
  bool Described = true;
  ExceptionPersonality Personality = ExceptionPersonality::GxxPersonalityV0;
};

/// Gives \p Image the unwind record \p L describes.
void landsAt(BinaryImage &Image, const Landing &L) {
  ExceptionFunction Unwind;
  Unwind.CodeRange = {L.Begin, L.End};
  Unwind.Encoding = ExceptionEncoding::DwarfFDE;
  Unwind.Personality = L.Personality;
  ItaniumEHInfo Table;
  Table.IsCallSiteAddressForm = true;
  for (const auto &[Begin, End] : L.Guarded) {
    ItaniumCallSite Site;
    Site.GuardedRange = {Begin, End};
    Site.LandingPadVA = L.Pad;
    Table.CallSites.push_back(Site);
  }
  Unwind.Itanium = Table;
  if (L.Described) {
    DwarfFDE Frame;
    Frame.InitialLocation = L.Begin;
    Frame.AddressRange = L.End - L.Begin;
    Frame.Instructions = L.Rules;
    Unwind.Dwarf = Frame;
  }
  Image.ExceptionMetadata.Functions.push_back(Unwind);
  Image.ExceptionMetadata.rebuildIndex();
}

constexpr uint8_t LandingCode[] = {
    0x53,                         // 0x401000 f1: push rbx
    0xbb, 7,    0,    0,    0,    //   mov ebx, 7
    0xe8, 0x35, 0,    0,    0,    //   call g
    0x5b,                         //   pop rbx
    0xc3,                         //   ret
    0x48, 0x89, 0xdf,             // 0x40100d pad: mov rdi, rbx
    0x48, 0x89, 0xc6,             //   mov rsi, rax
    0xe8, 0x38, 0,    0,    0,    //   call h
    0x0f, 0x0b,                   //   ud2
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
    0xcc,                         // to 0x401020
    0x53,                         // 0x401020 f2: push rbx
    0x48, 0x89, 0xfb,             //   mov rbx, rdi
    0xe8, 0x17, 0,    0,    0,    //   call g
    0x5b,                         //   pop rbx
    0xc3,                         //   ret
    0x48, 0x89, 0xdf,             // 0x40102b pad: mov rdi, rbx
    0x48, 0x89, 0xc6,             //   mov rsi, rax
    0xe8, 0x1a, 0,    0,    0,    //   call h
    0x0f, 0x0b,                   //   ud2
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
    0xcc, 0xcc, 0xcc,             // to 0x401040
    0xc3,                         // 0x401040 g: ret
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401050
    0x48, 0x8d, 0x04, 0x37,       // 0x401050 h: lea rax, [rdi+rsi]
    0x48, 0x01, 0xd0,             //   add rax, rdx
    0xc3,                         //   ret
};
} // namespace

TEST(FastDecompile, MatchesInteriorFrameEntriesAndKeepsNestedLookup) {
  auto Image = sysvCaller(LandingCode, "puts");
  landsAt(Image, {0x400ff0, 0x401020, {{0x401006, 0x40100b}}, 0x40100d});
  const auto Read = [&] {
    return fasttest::decompile(
        Image,
        {{0x401050, "h"}, {0x401000, "f1"}, {0x401040, "g"}, {0x401020, "f2"}});
  };
  const auto Disjoint = Read();
  EXPECT_NE(fasttest::functionText(Disjoint, "f1").find("eh_exception"),
            std::string::npos)
      << Disjoint;
  EXPECT_EQ(fasttest::functionText(Disjoint, "f2").find("eh_exception"),
            std::string::npos)
      << Disjoint;
  // The narrower frame contains the entry but has no landing pad.
  landsAt(Image, {0x400ff8, 0x401010, {}, 0});
  const auto Nested = Read();
  EXPECT_EQ(fasttest::functionText(Nested, "f1").find("eh_exception"),
            std::string::npos)
      << Nested;
}

// A landing pad of a table of call sites starts with the exception object
// and its selector in the integer result registers, and each register a
// call keeps as it was at the call that threw: a constant every such call
// held there, and otherwise what the unwinder put back. A range of the pad
// over code no path reaches, as the padding after f1, raises from nowhere.
TEST(FastDecompile, ALandingPadNamesTheExceptionAndTheRegistersKept) {
  for (bool Padding : {false, true}) {
    SCOPED_TRACE(Padding);
    BinaryImage Image = sysvCaller(LandingCode, "puts");
    Landing First{0x401000, 0x401020, {{0x401006, 0x40100b}}, 0x40100d};
    if (Padding)
      First.Guarded.push_back({0x40101a, 0x401020});
    landsAt(Image, First);
    landsAt(Image, {0x401020, 0x401040, {{0x401024, 0x401029}}, 0x40102b});
    const std::string Out = fasttest::decompile(
        Image,
        {{0x401000, "f1"}, {0x401020, "f2"}, {0x401040, "g"}, {0x401050, "h"}});
    EXPECT_NE(fasttest::functionText(Out, "f1").find(
                  "h(7, eh_exception, eh_selector)"),
              std::string::npos)
        << Out;
    EXPECT_NE(fasttest::functionText(Out, "f2").find(
                  "h(__restored_by_unwind(rbx), eh_exception, eh_selector)"),
              std::string::npos)
        << Out;
  }
}

// An argument kept in a slot nothing else is stored to is what every read of
// the slot gives, one in a landing pad too, which no path of the function
// leads to.
TEST(FastDecompile, ALandingPadReadsTheArgumentKeptInTheFrame) {
  constexpr uint8_t Code[] = {
      0x53,                         // 0x401000 f: push rbx
      0x48, 0x83, 0xec, 0x10,       //   sub rsp, 0x10
      0x48, 0x89, 0xfb,             //   mov rbx, rdi
      0x85, 0xf6,                   //   test esi, esi
      0x74, 0x05,                   //   je 0x401011
      0xe8, 0x2f, 0,    0,    0,    //   call g
      0x48, 0x89, 0x5c, 0x24, 0x08, // 0x401011: mov [rsp+8], rbx
      0xe8, 0x25, 0,    0,    0,    //   call g
      0x48, 0x83, 0xc4, 0x10,       //   add rsp, 0x10
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x8b, 0x5c, 0x24, 0x08, // 0x401021 pad: mov rbx, [rsp+8]
      0xc6, 0x03, 0x00,             //   mov byte [rbx], 0
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc,                         // to 0x401040
      0xc3,                         // 0x401040 g: ret
  };
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401016, 0x40101b}}, 0x401021});
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "f"}, {0x401040, "g"}});
  EXPECT_NE(Out.find("f(uint8_t *rdi, "), std::string::npos) << Out;
}

// The exception object and selector a pad starts with are the blocks' that
// only pads lead to: the catch and the cleanup past a test of the selector,
// and a block two pads of one function both jump to.
TEST(FastDecompile, ABlockOnlyPadsLeadToKeepsTheException) {
  constexpr uint8_t Code[] = {
      0x53,                         // 0x401000 f: push rbx
      0xe8, 0x3a, 0,    0,    0,    //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x83, 0xfa, 0x01,       // 0x401008 pad: cmp rdx, 1
      0x75, 0x0c,                   //   jne 0x40101a
      0x48, 0x89, 0xc7,             //   mov rdi, rax
      0xe8, 0x3a, 0,    0,    0,    //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc,                   //
      0x48, 0x89, 0xc7,             // 0x40101a: mov rdi, rax
      0xe8, 0x3e, 0,    0,    0,    //   call h2
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc,             // to 0x401040
      0xc3,                         // 0x401040 g: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401050
      0x48, 0x89, 0xf8,             // 0x401050 h: mov rax, rdi
      0xc3,                         //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401060
      0x48, 0x89, 0xf8,             // 0x401060 h2: mov rax, rdi
      0xc3,                         //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401070
      0x53,                         // 0x401070 f2: push rbx
      0xe8, 0xca, 0xff, 0xff, 0xff, //   call g
      0xe8, 0xc5, 0xff, 0xff, 0xff, //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0xeb, 0x02,                   // 0x40107d pad: jmp 0x401081
      0xeb, 0x00,                   // 0x40107f pad: jmp 0x401081
      0x48, 0x89, 0xc7,             // 0x401081: mov rdi, rax
      0xe8, 0xc7, 0xff, 0xff, 0xff, //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401090
      0x53,                         // 0x401090 f3: push rbx
      0xe8, 0xaa, 0xff, 0xff, 0xff, //   call g
      0xe8, 0xa5, 0xff, 0xff, 0xff, //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0xeb, 0x07,                   // 0x40109d pad: jmp 0x4010a6
      0xb8, 0x05, 0,    0,    0,    // 0x40109f pad: mov eax, 5
      0xeb, 0x00,                   //   jmp 0x4010a6
      0x48, 0x89, 0xc7,             // 0x4010a6: mov rdi, rax
      0xe8, 0xa2, 0xff, 0xff, 0xff, //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc,                         // to 0x4010c0
      0x53,                         // 0x4010c0 f4: push rbx
      0xe8, 0x7a, 0xff, 0xff, 0xff, //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x89, 0xc3,             // 0x4010c8 pad: mov rbx, rax
      0xe8, 0x70, 0xff, 0xff, 0xff, //   call g
      0x48, 0x83, 0xfa, 0x01,       //   cmp rdx, 1
      0x74, 0x0a,                   //   je 0x4010e0
      0x48, 0x89, 0xdf,             //   mov rdi, rbx
      0xe8, 0x82, 0xff, 0xff, 0xff, //   call h2
      0x0f, 0x0b,                   //   ud2
      0x48, 0x89, 0xdf,             // 0x4010e0: mov rdi, rbx
      0xe8, 0x68, 0xff, 0xff, 0xff, //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401100
      0x53,                         // 0x401100 f5: push rbx
      0xe8, 0x3a, 0xff, 0xff, 0xff, //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x89, 0xc3,             // 0x401108 pad: mov rbx, rax
      0x48, 0x83, 0xfa, 0x01,       //   cmp rdx, 1
      0x75, 0x05,                   //   jne 0x401116
      0xe8, 0x0a, 0,    0,    0,    //   call g2
      0x48, 0x89, 0xdf,             // 0x401116: mov rdi, rbx
      0xe8, 0x32, 0xff, 0xff, 0xff, //   call h
      0x0f, 0x0b,                   //   ud2
      0xb8, 1,    0,    0,    0,    // 0x401120 g2: mov eax, 1
      0xc3,                         //   ret
  };
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401001, 0x401006}}, 0x401008});
  landsAt(Image, {0x401070, 0x40108b, {{0x401071, 0x401076}}, 0x40107d});
  // The second call lands at the second pad.
  ExceptionFunction &Two = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Second;
  Second.GuardedRange = {0x401076, 0x40107b};
  Second.LandingPadVA = 0x40107f;
  Two.Itanium->CallSites.push_back(Second);
  // So does f3's, where that pad sets the register the other leaves.
  landsAt(Image, {0x401090, 0x4010b0, {{0x401091, 0x401096}}, 0x40109d});
  ExceptionFunction &Three = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Third;
  Third.GuardedRange = {0x401096, 0x40109b};
  Third.LandingPadVA = 0x40109f;
  Three.Itanium->CallSites.push_back(Third);
  // And f4's pad keeps the object in rbx across a call before it tests the
  // selector, which g leaves alone.
  landsAt(Image, {0x4010c0, 0x4010ea, {{0x4010c1, 0x4010c6}}, 0x4010c8});
  // And f5's calls g2, which returns a value, on one way only before the
  // ways meet.
  landsAt(Image, {0x401100, 0x401120, {{0x401101, 0x401106}}, 0x401108});
  Image.ExceptionMetadata.rebuildIndex();
  const std::string Out = fasttest::decompile(Image, {{0x401000, "f"},
                                                      {0x401040, "g"},
                                                      {0x401050, "h"},
                                                      {0x401060, "h2"},
                                                      {0x401070, "f2"},
                                                      {0x401090, "f3"},
                                                      {0x4010c0, "f4"},
                                                      {0x401100, "f5"},
                                                      {0x401120, "g2"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("eh_selector != 1"), std::string::npos) << Out;
  EXPECT_NE(F.find("h(eh_exception)"), std::string::npos) << Out;
  EXPECT_NE(F.find("h2(eh_exception)"), std::string::npos) << Out;
  EXPECT_EQ(F.find("rax"), std::string::npos) << Out;
  const std::string F2 = fasttest::functionText(Out, "f2");
  EXPECT_NE(F2.find("h(eh_exception)"), std::string::npos) << Out;
  const std::string F3 = fasttest::functionText(Out, "f3");
  EXPECT_NE(F3.find("h(rax)"), std::string::npos) << Out;
  EXPECT_EQ(F3.find("h(eh_exception)"), std::string::npos) << Out;
  const std::string F4 = fasttest::functionText(Out, "f4");
  EXPECT_NE(F4.find("h(eh_exception)"), std::string::npos) << Out;
  EXPECT_NE(F4.find("h2(eh_exception)"), std::string::npos) << Out;
  EXPECT_EQ(F4.find("rbx"), std::string::npos) << Out;
  // Where the ways meet, what g2 returned on one of them is read by
  // nothing: naming the object reads no register.
  const std::string F5 = fasttest::functionText(Out, "f5");
  EXPECT_NE(F5.find("h(eh_exception)"), std::string::npos) << Out;
  EXPECT_EQ(F5.find("rax"), std::string::npos) << Out;
}

// A block two pads jump to is evaluated after both, though one of them comes
// after it in the graph's order: it knows what both pads leave in a
// register, as the exception object each copies there.
TEST(FastDecompile, ABlockTwoPadsJumpToKnowsTheExceptionBothCopied) {
  std::vector<uint8_t> Code = {
      0x53,                   // 0x401000 f: push rbx
      0xe8, 0x3a, 0,    0, 0, //   call g
      0xe8, 0x35, 0,    0, 0, //   call g
      0x5b,                   //   pop rbx
      0xc3,                   //   ret
      0x49, 0x89, 0xc6,       // 0x40100d pad: mov r14, rax
      0xeb, 0x05,             //   jmp 0x401017
      0x49, 0x89, 0xc6,       // 0x401012 pad: mov r14, rax
      0xeb, 0x00,             //   jmp 0x401017
      0x4c, 0x89, 0xf7,       // 0x401017: mov rdi, r14
      0xe8, 0x31, 0,    0, 0, //   call h
      0x0f, 0x0b,             //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401001, 0x401006}}, 0x40100d});
  // The second call lands at the second pad.
  ExceptionFunction &One = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Second;
  Second.GuardedRange = {0x401006, 0x40100b};
  Second.LandingPadVA = 0x401012;
  One.Itanium->CallSites.push_back(Second);
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("h(eh_exception)"), std::string::npos) << Out;
  EXPECT_EQ(F.find("r14"), std::string::npos) << Out;
}

// A landing pad is evaluated after the calls it covers, which tell it what
// the unwinder puts back, though it comes before them in the graph's order:
// here the call is in a block two later pads jump to.
TEST(FastDecompile, ALandingPadIsEvaluatedAfterTheCallsItCovers) {
  std::vector<uint8_t> Code = {
      0x53,                   // 0x401000 f: push rbx
      0xe8, 0x3a, 0,    0, 0, //   call g
      0xe8, 0x35, 0,    0, 0, //   call g
      0x5b,                   //   pop rbx
      0xc3,                   //   ret
      0x48, 0x89, 0xdf,       // 0x40100d pad: mov rdi, rbx
      0x48, 0x89, 0xc6,       //   mov rsi, rax
      0xe8, 0x38, 0,    0, 0, //   call h
      0x0f, 0x0b,             //   ud2
      0xeb, 0x02,             // 0x40101a pad: jmp 0x40101e
      0xeb, 0x00,             // 0x40101c pad: jmp 0x40101e
      0xbb, 7,    0,    0, 0, // 0x40101e: mov ebx, 7
      0xe8, 0x18, 0,    0, 0, //   call g
      0x0f, 0x0b,             //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x8d, 0x04, 0x37, // 0x401050 h
                             0x48, 0x01, 0xd0, 0xc3})
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401001, 0x401006}}, 0x40101a});
  ExceptionFunction &One = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Second;
  Second.GuardedRange = {0x401006, 0x40100b};
  Second.LandingPadVA = 0x40101c;
  One.Itanium->CallSites.push_back(Second);
  // The call past the join lands at the first pad.
  ItaniumCallSite Third;
  Third.GuardedRange = {0x401023, 0x401028};
  Third.LandingPadVA = 0x40100d;
  One.Itanium->CallSites.push_back(Third);
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  EXPECT_NE(
      fasttest::functionText(Out, "f").find("h(7, eh_exception, eh_selector)"),
      std::string::npos)
      << Out;
}

// A loop the function starts in is entered from its caller, whatever else
// leads to its head: a pad that leads there with the registers as the test
// sends the loop round says nothing of how the caller left them, and the
// test stays where the code has it.
TEST(FastDecompile, ALoopTheFunctionStartsInKeepsItsTestWhereItIs) {
  std::vector<uint8_t> Code = {
      0x48, 0x83, 0xc7, 0x01,    // 0x401000 f: add rdi, 1
      0x48, 0x39, 0xf7,          //   cmp rdi, rsi
      0x72, 0xf7,                //   jb f
      0xe8, 0x32, 0,    0,    0, //   call g
      0xc3,                      //   ret
      0xbf, 0,    0,    0,    0, // 0x40100f pad: mov edi, 0
      0xbe, 5,    0,    0,    0, //   mov esi, 5
      0xeb, 0xe5,                //   jmp f
  };
  Code.resize(0x40, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401040 g
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401009, 0x40100e}}, 0x40100f});
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "f"}, {0x401040, "g"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_EQ(F.find("while (rdi < rsi)"), std::string::npos) << Out;
  EXPECT_NE(F.find("    while (1) {\n        rdi = rdi + 1;\n"
                   "        if (rdi >= rsi) break;\n    }\n"),
            std::string::npos)
      << Out;
}

// What the unwinder leaves a landing pad in an argument register is
// nothing the function was passed: a pad that leaves for another function
// with the register as it found it passes no parameter on, and the callers
// of the function are told what its own body reads of the parameter.
TEST(FastDecompile, WhatAPadFindsInARegisterIsNoParameterPassedOn) {
  std::vector<uint8_t> Code = {
      0x53,                // 0x401000 f: push rbx
      0x89, 0xd3,          //   mov ebx, edx
      0xe8, 0x38, 0, 0, 0, //   call g
      0x89, 0xd8,          //   mov eax, ebx
      0x5b,                //   pop rbx
      0xc3,                //   ret
      0x5b,                // 0x40100c pad: pop rbx
      0xeb, 0x41,          //   jmp whole
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xd0, 0xc3}) // 0x401050 whole:
    Code.push_back(Byte);                             //   mov rax, rdx; ret
  Code.resize(0x60, 0xcc);
  for (const uint8_t Byte : {0xe9, 0x9b, 0xff, 0xff, 0xff}) // 0x401060 passes:
    Code.push_back(Byte);                                   //   jmp f
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401003, 0x401008}}, 0x40100c});
  const std::string Out = fasttest::decompile(Image, {{0x401000, "f"},
                                                      {0x401040, "g"},
                                                      {0x401050, "whole"},
                                                      {0x401060, "passes"}});
  EXPECT_NE(fasttest::functionText(Out, "f").find("uint32_t rdx)\n"),
            std::string::npos)
      << Out;
  EXPECT_NE(fasttest::functionText(Out, "passes").find("uint32_t rdx)\n"),
            std::string::npos)
      << Out;
}

// Where a pad covers a call of a block it also leads to, the block another
// pad leads to is read first and the pad after it, so the pad starts knowing
// what the call kept, as it does where nothing leads back.
TEST(FastDecompile, APadCoveringACallOfABlockItLeadsToComesAfterIt) {
  std::vector<uint8_t> Code = {
      0x53,                         // 0x401000 f: push rbx
      0xe8, 0x3a, 0,    0,    0,    //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0xeb, 0x06,                   // 0x401008 pad: jmp 0x401010
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc,                         // to 0x401010
      0xbb, 7,    0,    0,    0,    // 0x401010: mov ebx, 7
      0xe8, 0x26, 0,    0,    0,    //   call g
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc,       // to 0x401020
      0x48, 0x89, 0xdf,             // 0x401020 pad: mov rdi, rbx
      0x48, 0x89, 0xc6,             //   mov rsi, rax
      0xe8, 0x25, 0,    0,    0,    //   call h
      0xeb, 0xe3,                   //   jmp 0x401010
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x8d, 0x04, 0x37, // 0x401050 h
                             0x48, 0x01, 0xd0, 0xc3})
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401001, 0x401006}}, 0x401008});
  // The call of the block the first pad jumps to lands at the second pad.
  ExceptionFunction &One = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Second;
  Second.GuardedRange = {0x401015, 0x40101a};
  Second.LandingPadVA = 0x401020;
  One.Itanium->CallSites.push_back(Second);
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  EXPECT_NE(
      fasttest::functionText(Out, "f").find("h(7, eh_exception, eh_selector)"),
      std::string::npos)
      << Out;
}

// A register a call keeps holds what the unwinder put back in a pad, and
// so it does in a block only that pad leads to, as the catch past a test of
// the selector: neither reads a register nothing set.
TEST(FastDecompile, ABlockPastAPadReadsTheRegistersTheUnwinderRestored) {
  constexpr uint8_t Code[] = {
      0x53,                         // 0x401000 f: push rbx
      0x48, 0x89, 0xfb,             //   mov rbx, rdi
      0xe8, 0x37, 0,    0,    0,    //   call g
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x83, 0xfa, 0x01,       // 0x40100b pad: cmp rdx, 1
      0x75, 0x0a,                   //   jne 0x40101b
      0x48, 0x89, 0xdf,             //   mov rdi, rbx
      0xe8, 0x37, 0,    0,    0,    //   call h
      0x0f, 0x0b,                   //   ud2
      0x48, 0x89, 0xdf,             // 0x40101b: mov rdi, rbx
      0xe8, 0x2d, 0,    0,    0,    //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401040
      0xc3,                         // 0x401040 g: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401050
      0x48, 0x89, 0xf8,             // 0x401050 h: mov rax, rdi
      0xc3,                         //   ret
  };
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401004, 0x401009}}, 0x40100b});
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("h(__restored_by_unwind(rbx))"), std::string::npos) << Out;
  EXPECT_EQ(F.find("h(rbx)"), std::string::npos) << Out;
}

// A register a pad leaves alone for the function it calls holds nothing the
// function with the pad was passed: a call that did not return lost it.
TEST(FastDecompile, APadPassesOnNoneOfTheFunctionsArguments) {
  std::vector<uint8_t> Code = {
      0x53,                   // 0x401000 f: push rbx
      0x48, 0x89, 0xfb,       //   mov rbx, rdi
      0xe8, 0x37, 0,    0, 0, //   call g
      0x5b,                   //   pop rbx
      0xc3,                   //   ret
      0x48, 0x89, 0xdf,       // 0x40100b pad: mov rdi, rbx
      0xe8, 0x3d, 0,    0, 0, //   call h
      0x0f, 0x0b,             //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x8d, 0x04, 0x37, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401004, 0x401009}}, 0x40100b});
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  EXPECT_NE(Out.find("void f()\n"), std::string::npos) << Out;
  EXPECT_NE(Out.find("h(uint64_t rdi, uint64_t rsi)\n"), std::string::npos)
      << Out;
}

// Every pad starts with one value of each register a call keeps: what the
// unwinder put back for the exception that entered. A block two pads jump to
// reads it by that name too, though the way from one of them changed the
// exception object's register, and so does a block that reads a register a
// pad copied it into, where another way changed the register itself, which
// that block does not read.
TEST(FastDecompile, ABlockTwoPadsLeadToReadsTheRegistersTheUnwinderRestored) {
  std::vector<uint8_t> Code = {
      0x53,                   // 0x401000 f: push rbx
      0x48, 0x89, 0xfb,       //   mov rbx, rdi
      0xe8, 0x37, 0,    0, 0, //   call g
      0xe8, 0x32, 0,    0, 0, //   call g
      0x5b,                   //   pop rbx
      0xc3,                   //   ret
      0xeb, 0x04,             // 0x401010 pad: jmp 0x401016
      0x31, 0xc0,             // 0x401012 pad: xor eax, eax
      0xeb, 0x00,             //   jmp 0x401016
      0x48, 0x89, 0xdf,       // 0x401016: mov rdi, rbx
      0xe8, 0x32, 0,    0, 0, //   call h
      0x0f, 0x0b,             //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  Code.resize(0x60, 0xcc);
  for (const uint8_t Byte : {
           0x53,                         // 0x401060 f2: push rbx
           0x41, 0x55,                   //   push r13
           0x48, 0x89, 0xfb,             //   mov rbx, rdi
           0xe8, 0xd5, 0xff, 0xff, 0xff, //   call g
           0x41, 0x5d,                   //   pop r13
           0x5b,                         //   pop rbx
           0xc3,                         //   ret
           0xcc,                         //
           0x49, 0x89, 0xdd,             // 0x401070 pad: mov r13, rbx
           0x48, 0x83, 0xfa, 0x01,       //   cmp rdx, 1
           0x75, 0x08,                   //   jne 0x401081
           0xe8, 0x12, 0,    0,    0,    //   call g2
           0x48, 0x89, 0xc3,             //   mov rbx, rax
           0x4c, 0x89, 0xef,             // 0x401081: mov rdi, r13
           0xe8, 0xc7, 0xff, 0xff, 0xff, //   call h
           0x0f, 0x0b,                   //   ud2
       })
    Code.push_back(Byte);
  Code.resize(0x90, 0xcc);
  for (const uint8_t Byte : {0xb8, 1, 0, 0, 0, 0xc3}) // 0x401090 g2
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401020, {{0x401004, 0x401009}}, 0x401010});
  // The second call lands at the second pad.
  ExceptionFunction &One = Image.ExceptionMetadata.Functions.back();
  ItaniumCallSite Second;
  Second.GuardedRange = {0x401009, 0x40100e};
  Second.LandingPadVA = 0x401012;
  One.Itanium->CallSites.push_back(Second);
  landsAt(Image, {0x401060, 0x401090, {{0x401066, 0x40106b}}, 0x401070});
  const std::string Out = fasttest::decompile(Image, {{0x401000, "f"},
                                                      {0x401040, "g"},
                                                      {0x401050, "h"},
                                                      {0x401060, "f2"},
                                                      {0x401090, "g2"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("h(__restored_by_unwind(rbx))"), std::string::npos) << Out;
  EXPECT_EQ(F.find("h(rbx)"), std::string::npos) << Out;
  const std::string F2 = fasttest::functionText(Out, "f2");
  EXPECT_NE(F2.find("h(__restored_by_unwind(rbx))"), std::string::npos) << Out;
  EXPECT_EQ(F2.find("r13"), std::string::npos) << Out;
  EXPECT_EQ(F2.find("rbx ="), std::string::npos) << Out;
}

// A loop a pad leads to that writes a register and puts it back keeps what
// the unwinder restored in it, though the loop changes another register the
// pad started with: only the assumption about that one is given up.
TEST(FastDecompile, ALoopPastAPadKeepsTheRegisterItPutsBack) {
  std::vector<uint8_t> Code = {
      0x53,                   // 0x401000 f: push rbx
      0x41, 0x54,             //   push r12
      0x48, 0x89, 0xfb,       //   mov rbx, rdi
      0x49, 0x89, 0xf4,       //   mov r12, rsi
      0xe8, 0x32, 0,    0, 0, //   call g
      0x41, 0x5c,             //   pop r12
      0x5b,                   //   pop rbx
      0xc3,                   //   ret
      0x31, 0xf6,             // 0x401012 pad: xor esi, esi
      0x53,                   // 0x401014: push rbx
      0x31, 0xdb,             //   xor ebx, ebx
      0x5b,                   //   pop rbx
      0x49, 0xff, 0xcc,       //   dec r12
      0x75, 0xf7,             //   jnz 0x401014
      0x48, 0x89, 0xdf,       //   mov rdi, rbx
      0xe8, 0x2b, 0,    0, 0, //   call h
      0x0f, 0x0b,             //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x401009, 0x40100e}}, 0x401012});
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("h(__restored_by_unwind(rbx))"), std::string::npos) << Out;
  EXPECT_EQ(F.find("h(rbx)"), std::string::npos) << Out;
}

// The frame pointer the unwinder puts back in a pad keeps its name, as the
// function's frame pointer, where the pad does not start knowing it.
TEST(FastDecompile, ALandingPadReadsItsFrameThroughTheFramePointer) {
  std::vector<uint8_t> Code = {
      0x55,                      // 0x401000 f: push rbp
      0x48, 0x89, 0xe5,          //   mov rbp, rsp
      0xe8, 0x37, 0,    0,    0, //   call g
      0x5d,                      //   pop rbp
      0xc3,                      //   ret
      0x48, 0x8b, 0x7d, 0xf8,    // 0x40100b pad: mov rdi, [rbp-8]
      0xe8, 0x3c, 0,    0,    0, //   call h
      0x0f, 0x0b,                //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  Landing L{0x401000, 0x401040, {{0x401004, 0x401009}}, 0x40100b};
  L.Personality = ExceptionPersonality::GnatPersonalityV0;
  landsAt(Image, L);
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("rbp - 8"), std::string::npos) << Out;
  EXPECT_EQ(F.find("__restored_by_unwind(rbp)"), std::string::npos) << Out;
}

// A block a pad leads to that saves a register again, to the slot the
// function saves it in, saves what the unwinder put back: each store to the
// slot is a save, and none of them is shown.
TEST(FastDecompile, ABlockPastAPadSavesTheRestoredRegister) {
  std::vector<uint8_t> Code = {
      0x55,                      // 0x401000 f: push rbp
      0x48, 0x89, 0xe5,          //   mov rbp, rsp
      0x48, 0x83, 0xec, 0x10,    //   sub rsp, 16
      0x48, 0x89, 0x5d, 0xf8,    //   mov [rbp-8], rbx
      0xe8, 0x2f, 0,    0,    0, //   call g
      0x48, 0x8b, 0x5d, 0xf8,    //   mov rbx, [rbp-8]
      0xc9,                      //   leave
      0xc3,                      //   ret
      0x48, 0x83, 0xfa, 0x01,    // 0x401017 pad: cmp rdx, 1
      0x75, 0x02,                //   jne 0x40101f
      0x0f, 0x0b,                //   ud2
      0x48, 0x89, 0x5d, 0xf8,    // 0x40101f: mov [rbp-8], rbx
      0x48, 0x89, 0xc7,          //   mov rdi, rax
      0xe8, 0x25, 0,    0,    0, //   call h
      0x0f, 0x0b,                //   ud2
  };
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3); // 0x401040 g: ret
  Code.resize(0x50, 0xcc);
  for (const uint8_t Byte : {0x48, 0x89, 0xf8, 0xc3}) // 0x401050 h
    Code.push_back(Byte);
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401040, {{0x40100c, 0x401011}}, 0x401017});
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("h(eh_exception)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(F)) << Out;
}

// What the calls a pad covers held is what it starts with only where the
// calls are all that raise into it: not under a personality that lets a
// fault of any instruction raise, as Ada's does, and not where a range of
// the pad holds no call, as only such a fault raises from there.
TEST(FastDecompile, ALandingPadAFaultMayEnterKeepsTheRegistersRestored) {
  for (int Case = 0; Case < 2; ++Case) {
    SCOPED_TRACE(Case);
    BinaryImage Image = sysvCaller(LandingCode, "puts");
    Landing L{0x401000, 0x401020, {{0x401006, 0x40100b}}, 0x40100d};
    if (Case == 0)
      L.Personality = ExceptionPersonality::GnatPersonalityV0;
    else
      L.Guarded.push_back({0x401000, 0x401006});
    landsAt(Image, L);
    const std::string Out = fasttest::decompile(
        Image, {{0x401000, "f1"}, {0x401040, "g"}, {0x401050, "h"}});
    EXPECT_NE(fasttest::functionText(Out, "f1").find(
                  "h(__restored_by_unwind(rbx), eh_exception, eh_selector)"),
              std::string::npos)
        << Out;
  }
}

// The unwinder enters a landing pad with the stack pointer where the call
// that threw returns to, less the arguments pushed for it, which the frame's
// description says it takes off: the pad reads the frame as the function
// laid it out. Without the description it is not known.
TEST(FastDecompile, ALandingPadStartsWithThePushedArgumentsTakenOff) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x18,       // 0x401000 f: sub rsp, 24
      0x48, 0xc7, 0x44, 0x24, 0x08, //   mov qword [rsp+8], 5
      0x05, 0,    0,    0,          //
      0x6a, 0x09,                   //   push 9
      0xe8, 0x2c, 0,    0,    0,    // 0x40100f: call g
      0x48, 0x83, 0xc4, 0x20,       //   add rsp, 32
      0xc3,                         //   ret
      0x48, 0x8b, 0x7c, 0x24, 0x08, // 0x401019 pad: mov rdi, [rsp+8]
      0xe8, 0x2d, 0,    0,    0,    //   call h
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401040
      0xc3,                         // 0x401040 g: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401050
      0x48, 0x89, 0xf8,             // 0x401050 h: mov rax, rdi
      0xc3,                         //   ret
  };
  CFIInstruction Pushed;
  Pushed.Kind = CFIOpKind::GnuArgsSize;
  Pushed.CodeOffset = 0xf;
  Pushed.Offset = 8;
  for (bool Described : {true, false}) {
    SCOPED_TRACE(Described);
    BinaryImage Image = sysvCaller(Code, "puts");
    Landing L{0x401000, 0x401040, {{0x40100f, 0x401014}}, 0x401019};
    L.Rules = {Pushed};
    L.Described = Described;
    landsAt(Image, L);
    const std::string Out = fasttest::decompile(
        Image, {{0x401000, "f"}, {0x401040, "g"}, {0x401050, "h"}});
    const std::string Text = fasttest::functionText(Out, "f");
    EXPECT_NE(Text.find("local_10 = 5;"), std::string::npos) << Out;
    if (Described)
      EXPECT_NE(Text.find("h(local_10)"), std::string::npos) << Out;
    else
      EXPECT_EQ(Text.find("h(local_"), std::string::npos) << Out;
  }
}

// A stub of .plt.got jumps through a slot only a GLOB_DAT relocation may
// bind, which no stub list of the loader's names: a call of the stub calls
// the slot's name, and one of a routine that does not return goes nowhere
// past it. A slot bound to a routine the image defines may hold another
// module's routine of the name, so its name decides: every std::terminate
// does not return, whatever the image's own body does.
TEST(FastDecompile, APltGotStubCallsTheNameOfItsSlot) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x08,       // 0x401000 f: sub rsp, 8
      0xe8, 0x07, 0x10, 0,    0,    //   call 0x402010
      0xb8, 1,    0,    0,    0,    //   mov eax, 1
      0x48, 0x83, 0xc4, 0x08,       //   add rsp, 8
      0xc3,                         //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc,             // to 0x401020
      0xe9, 0xdb, 0x0f, 0,    0,    // 0x401020 g: jmp 0x402000
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc,                         // to 0x401030
      0xc3,                         // 0x401030 _ZSt9terminatev: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401040
      0x48, 0x83, 0xec, 0x08,       // 0x401040 h: sub rsp, 8
      0xe8, 0xd7, 0x0f, 0,    0,    //   call 0x402020
      0xb8, 2,    0,    0,    0,    //   mov eax, 2
      0x48, 0x83, 0xc4, 0x08,       //   add rsp, 8
      0xc3,                         //   ret
  };
  constexpr uint8_t Stubs[] = {
      0xf3, 0x0f, 0x1e, 0xfa,       // 0x402000: endbr64
      0xff, 0x25, 0xf6, 0x0f, 0, 0, //   jmp [rip + 0xff6] (0x403000)
      0x66, 0x0f, 0x1f, 0x44, 0, 0, //   nop
      0xf3, 0x0f, 0x1e, 0xfa,       // 0x402010: endbr64
      0xff, 0x25, 0xee, 0x0f, 0, 0, //   jmp [rip + 0xfee] (0x403008)
      0x66, 0x0f, 0x1f, 0x44, 0, 0, //   nop
      0xf3, 0x0f, 0x1e, 0xfa,       // 0x402020: endbr64
      0xff, 0x25, 0xe6, 0x0f, 0, 0, //   jmp [rip + 0xfe6] (0x403010)
      0x66, 0x0f, 0x1f, 0x44, 0, 0, //   nop
  };
  constexpr uint8_t Slots[24] = {};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".plt.got", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Stubs), std::end(Stubs));
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "free", 0x403000);
  fasttest::bindImport(Image, "abort", 0x403008);
  ELFRelocationSymbol Terminate;
  Terminate.SectionIndex = 1;
  Terminate.Binding = llvm::ELF::STB_GLOBAL;
  Terminate.Type = llvm::ELF::STT_FUNC;
  Terminate.Value = 0x401030;
  Terminate.Name = "_ZSt9terminatev";
  RelocationEntry Binding;
  Binding.Address = 0x403010;
  Binding.Type = llvm::ELF::R_X86_64_GLOB_DAT;
  Binding.HasExplicitAddend = true;
  Binding.SymbolName = "_ZSt9terminatev";
  Binding.ELF = ELFRelocationProvenance{};
  Binding.ELF->Symbol = Terminate;
  Image.Relocations.push_back(Binding);
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "f"}, {0x401020, "g"}, {0x401040, "h"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("abort(); // does not return"), std::string::npos) << Out;
  EXPECT_EQ(F.find("return 1"), std::string::npos) << Out;
  EXPECT_NE(fasttest::functionText(Out, "g").find("free(rdi)"),
            std::string::npos)
      << Out;
  const std::string H = fasttest::functionText(Out, "h");
  EXPECT_NE(H.find("_ZSt9terminatev(); // does not return"), std::string::npos)
      << Out;
  EXPECT_EQ(H.find("return 2"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("sub_40"), std::string::npos) << Out;
}

// A register a function keeps for its caller is saved where a path first
// needs it, and again on a path that leaves early, as GCC saves one on its
// way to __stack_chk_fail: every store of it to the slot is a save, and
// none of them is shown.
TEST(FastDecompile, ARegisterSavedOnTwoPathsIsSavedNotStored) {
  constexpr uint8_t Code[] = {
      0x55,                            // 0x401000 f: push rbp
      0x48, 0x89, 0xe5,                //   mov rbp, rsp
      0x48, 0x83, 0xec, 0x10,          //   sub rsp, 16
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x15,                      //   je 0x401022
      0x48, 0x89, 0x5d, 0xf8,          //   mov [rbp-8], rbx
      0x48, 0x89, 0xfb,                //   mov rbx, rdi
      0xe8, 0x27, 0,    0,    0,       //   call g
      0x48, 0x89, 0xd8,                //   mov rax, rbx
      0x48, 0x8b, 0x5d, 0xf8,          //   mov rbx, [rbp-8]
      0xc9,                            //   leave
      0xc3,                            //   ret
      0x48, 0x89, 0x5d, 0xf8,          // 0x401022: mov [rbp-8], rbx
      0xff, 0x15, 0xd4, 0x1f, 0,    0, //   call [rip + 0x1fd4] (abort)
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    // to 0x401040
      0xc3,                            // 0x401040 g: ret
  };
  const std::string Out = fasttest::decompile(
      sysvCaller(Code, "abort"), {{0x401000, "f"}, {0x401040, "g"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("abort(); // does not return"), std::string::npos) << Out;
  EXPECT_EQ(F.find("= rbx;"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(F)) << Out;
}

// GCC restores a register before a join and saves it again on a way past
// the join to a call that does not return. The register holds what the
// function was passed wherever it is saved, so every store is a save and
// the restore no assignment the text shows. Where the way to the join wrote
// another value to the register, the store keeps that value and is shown.
TEST(FastDecompile, ARegisterSavedAgainPastItsRestoreIsSavedNotStored) {
  constexpr uint8_t Code[] = {
      0x55,                            // 0x401000 f: push rbp
      0x48, 0x89, 0xe5,                //   mov rbp, rsp
      0x48, 0x83, 0xec, 0x10,          //   sub rsp, 16
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x18,                      //   je 0x401025
      0x48, 0x89, 0x5d, 0xf8,          //   mov [rbp-8], rbx
      0x48, 0x89, 0xfb,                //   mov rbx, rdi
      0xe8, 0x27, 0,    0,    0,       //   call g
      0x48, 0x89, 0xdf,                //   mov rdi, rbx
      0xe8, 0x1f, 0,    0,    0,       //   call g
      0x48, 0x8b, 0x5d, 0xf8,          //   mov rbx, [rbp-8]
      0x48, 0x85, 0xf6,                // 0x401025: test rsi, rsi
      0x75, 0x02,                      //   jne 0x40102c
      0xc9,                            //   leave
      0xc3,                            //   ret
      0x48, 0x89, 0x5d, 0xf8,          // 0x40102c: mov [rbp-8], rbx
      0xff, 0x15, 0xca, 0x1f, 0,    0, //   call [rip + 0x1fca] (abort)
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    // to 0x401040
      0xc3,                            // 0x401040 g: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    // to 0x401050
      0x55,                            // 0x401050 f2: push rbp
      0x48, 0x89, 0xe5,                //   mov rbp, rsp
      0x48, 0x83, 0xec, 0x10,          //   sub rsp, 16
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x18,                      //   je 0x401075
      0x48, 0x89, 0x5d, 0xf8,          //   mov [rbp-8], rbx
      0x48, 0x89, 0xfb,                //   mov rbx, rdi
      0xe8, 0xd7, 0xff, 0xff, 0xff,    //   call g
      0x48, 0x89, 0xdf,                //   mov rdi, rbx
      0xe8, 0xcf, 0xff, 0xff, 0xff,    //   call g
      0x48, 0x89, 0xf3,                //   mov rbx, rsi
      0x90,                            //   nop
      0x48, 0x85, 0xf6,                // 0x401075: test rsi, rsi
      0x75, 0x02,                      //   jne 0x40107c
      0xc9,                            //   leave
      0xc3,                            //   ret
      0x48, 0x89, 0x5d, 0xf8,          // 0x40107c: mov [rbp-8], rbx
      0xff, 0x15, 0x7a, 0x1f, 0,    0, //   call [rip + 0x1f7a] (abort)
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    // to 0x401090
      0x48, 0x89, 0xf8,                // 0x401090 h: mov rax, rdi
      0xc3,                            //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc,                      // to 0x4010a0
      0x55,                            // 0x4010a0 f3: push rbp
      0x48, 0x89, 0xe5,                //   mov rbp, rsp
      0x48, 0x83, 0xec, 0x10,          //   sub rsp, 16
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x18,                      //   je 0x4010c5
      0x48, 0x89, 0x5d, 0xf8,          //   mov [rbp-8], rbx
      0x48, 0x89, 0xfb,                //   mov rbx, rdi
      0xe8, 0x87, 0xff, 0xff, 0xff,    //   call g
      0x48, 0x8b, 0x5d, 0xf8,          //   mov rbx, [rbp-8]
      0x48, 0x89, 0xdf,                //   mov rdi, rbx
      0xe8, 0xcb, 0xff, 0xff, 0xff,    //   call h
      0x48, 0x85, 0xf6,                // 0x4010c5: test rsi, rsi
      0x75, 0x02,                      //   jne 0x4010cc
      0xc9,                            //   leave
      0xc3,                            //   ret
      0x48, 0x89, 0x5d, 0xf8,          // 0x4010cc: mov [rbp-8], rbx
      0xff, 0x15, 0x2a, 0x1f, 0,    0, //   call [rip + 0x1f2a] (abort)
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    // to 0x4010e0
      0x48, 0x83, 0xec, 0x18,          // 0x4010e0 f4: sub rsp, 24
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x02,                      //   je 0x4010eb
      0x53,                            //   push rbx
      0x5b,                            //   pop rbx
      0x48, 0x85, 0xf6,                // 0x4010eb: test rsi, rsi
      0x75, 0x05,                      //   jne 0x4010f5
      0x48, 0x83, 0xc4, 0x18,          //   add rsp, 24
      0xc3,                            //   ret
      0x48, 0x89, 0x5c, 0x24, 0x08,    // 0x4010f5: mov [rsp+8], rbx
      0xff, 0x15, 0x00, 0x1f, 0,    0, //   call [rip + 0x1f00] (abort)
      0x53,                            // 0x401100 f5: push rbx
      0x48, 0x8b, 0x5c, 0x24, 0x10,    //   mov rbx, [rsp+16]
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x0b,                      //   je 0x401116
      0x48, 0x89, 0x5c, 0x24, 0x10,    //   mov [rsp+16], rbx
      0xff, 0x15, 0xea, 0x1e, 0,    0, //   call [rip + 0x1eea] (abort)
      0x5b,                            // 0x401116: pop rbx
      0xc3,                            //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,    //
      0xcc, 0xcc, 0xcc,                // to 0x401120
      0x48, 0x83, 0xec, 0x18,          // 0x401120 f6: sub rsp, 24
      0x48, 0x85, 0xff,                //   test rdi, rdi
      0x74, 0x12,                      //   je 0x40113b
      0x4c, 0x89, 0x6c, 0x24, 0x08,    //   mov [rsp+8], r13
      0x49, 0x89, 0xfd,                //   mov r13, rdi
      0xe8, 0x0a, 0xff, 0xff, 0xff,    //   call g
      0x4c, 0x8b, 0x6c, 0x24, 0x08,    //   mov r13, [rsp+8]
      0x48, 0x85, 0xf6,                // 0x40113b: test rsi, rsi
      0x75, 0x05,                      //   jne 0x401145
      0x48, 0x83, 0xc4, 0x18,          //   add rsp, 24
      0xc3,                            //   ret
      0x4c, 0x89, 0x6c, 0x24, 0x08,    // 0x401145: mov [rsp+8], r13
      0xff, 0x15, 0xb0, 0x1e, 0,    0, //   call [rip + 0x1eb0] (abort)
      0x4c, 0x8b, 0x6c, 0x24, 0x08,    // 0x401150 pad: mov r13, [rsp+8]
      0xeb, 0xee,                      //   jmp 0x401145
  };
  BinaryImage Image = sysvCaller(Code, "abort");
  landsAt(Image, {0x401120, 0x401157, {{0x401131, 0x401136}}, 0x401150});
  const std::string Out = fasttest::decompile(Image, {{0x401000, "f"},
                                                      {0x401040, "g"},
                                                      {0x401050, "f2"},
                                                      {0x401090, "h"},
                                                      {0x4010a0, "f3"},
                                                      {0x4010e0, "f4"},
                                                      {0x401100, "f5"},
                                                      {0x401120, "f6"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("abort(); // does not return"), std::string::npos) << Out;
  EXPECT_EQ(F.find("rbx"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(F)) << Out;
  const std::string F2 = fasttest::functionText(Out, "f2");
  EXPECT_NE(F2.find("= rbx;"), std::string::npos) << Out;
  // Where something the text shows reads what a restore loaded, the slot
  // holds more than a saved register: its stores are shown, and so is the
  // restore the store past the join reads.
  const std::string F3 = fasttest::functionText(Out, "f3");
  EXPECT_NE(F3.find("= rbx;"), std::string::npos) << Out;
  EXPECT_NE(F3.find("rbx = "), std::string::npos) << Out;
  // A block that puts back what it was given in the register, as a push
  // and a pop of it, writes nothing a save past the join needs shown.
  const std::string F4 = fasttest::functionText(Out, "f4");
  EXPECT_NE(F4.find("abort(); // does not return"), std::string::npos) << Out;
  EXPECT_EQ(F4.find("= rbx;"), std::string::npos) << Out;
  // A load of a slot no path saved to first, as one of the caller's
  // arguments, puts back no saved register: what is stored there again is
  // the argument.
  const std::string F5 = fasttest::functionText(Out, "f5");
  EXPECT_NE(F5.find("= rbx;"), std::string::npos) << Out;
  // The unwinder enters a landing pad with the frame of the call that threw:
  // a slot saved to before every call the pad covers holds the register,
  // and the pad's load of it puts it back.
  const std::string F6 = fasttest::functionText(Out, "f6");
  EXPECT_NE(F6.find("abort(); // does not return"), std::string::npos) << Out;
  EXPECT_EQ(F6.find("r13"), std::string::npos) << Out;
  // Go's code keeps no register across a call and passes arguments in RBX:
  // what it loads back into one before storing it again is its own value.
  BinaryImage Go = sysvCaller(Code, "abort");
  Go.ExceptionMetadata.GoModule.emplace();
  const std::string GoOut = fasttest::decompile(Go, {{0x401000, "f"},
                                                     {0x401040, "g"},
                                                     {0x401050, "f2"},
                                                     {0x401090, "h"},
                                                     {0x4010a0, "f3"},
                                                     {0x4010e0, "f4"}});
  EXPECT_NE(fasttest::functionText(GoOut, "f").find("= rbx;"),
            std::string::npos)
      << GoOut;
}

// x86's setcc writes the low byte of a register and keeps the others. A
// function that returns so returns that byte, as the main pipeline types
// it: its caller's own bytes are none of its result. Where only the byte is
// read of a register a block writes the low byte of, the register is written
// as the byte. Where one way returns the whole register and another only the
// byte, no more than the byte is known of every result.
TEST(FastDecompile, ASetccResultIsTheByteItSets) {
  constexpr uint8_t First[] = {
      0x48, 0x83, 0x3f, 0x00, // 0x401000 f: cmp qword [rdi], 0
      0x0f, 0x95, 0xc0,       //   setne al
      0xc3,                   //   ret
  };
  constexpr uint8_t Second[] = {
      0x48, 0x39, 0xf7,       // 0x401010 f2: cmp rdi, rsi
      0x0f, 0x95, 0xc1,       //   setne cl
      0x48, 0x85, 0xd2,       //   test rdx, rdx
      0x74, 0x05,             //   je 0x401020
      0xe8, 0x30, 0,    0, 0, //   call g
      0x0f, 0xb6, 0xc1,       // 0x401020: movzx eax, cl
      0xc3,                   //   ret
  };
  constexpr uint8_t Third[] = {
      0x48, 0x85, 0xff,       // 0x401030 f3: test rdi, rdi
      0x74, 0x04,             //   je 0x401039
      0x48, 0x89, 0xf0,       //   mov rax, rsi
      0xc3,                   //   ret
      0x48, 0x83, 0xfe, 0x05, // 0x401039: cmp rsi, 5
      0x0f, 0x9c, 0xc0,       //   setl al
      0xc3,                   //   ret
  };
  // And one where the ways meet at the return.
  constexpr uint8_t Fourth[] = {
      0x48, 0x85, 0xff,       // 0x401060 f4: test rdi, rdi
      0x74, 0x05,             //   je 0x40106a
      0x48, 0x89, 0xf0,       //   mov rax, rsi
      0xeb, 0x07,             //   jmp 0x401071
      0x48, 0x83, 0xfe, 0x05, // 0x40106a: cmp rsi, 5
      0x0f, 0x9c, 0xc0,       //   setl al
      0xc3,                   // 0x401071: ret
  };
  std::vector<uint8_t> Code(std::begin(First), std::end(First));
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), std::begin(Second), std::end(Second));
  Code.resize(0x30, 0xcc);
  Code.insert(Code.end(), std::begin(Third), std::end(Third));
  Code.resize(0x50, 0xcc);
  Code.push_back(0xc3); // 0x401050 g: ret
  Code.resize(0x60, 0xcc);
  Code.insert(Code.end(), std::begin(Fourth), std::end(Fourth));
  const std::string Out =
      fasttest::decompile(sysvCaller(Code, "puts"), {{0x401000, "f"},
                                                     {0x401010, "f2"},
                                                     {0x401030, "f3"},
                                                     {0x401050, "g"},
                                                     {0x401060, "f4"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("return *(uint64_t *)rdi != 0;"), std::string::npos) << Out;
  const std::string F2 = fasttest::functionText(Out, "f2");
  EXPECT_NE(F2.find(" rcx = rdi != rsi;"), std::string::npos) << Out;
  EXPECT_NE(F2.find("return (uint8_t)rcx;"), std::string::npos) << Out;
  EXPECT_EQ(F2.find("0xffffffffffffff00"), std::string::npos) << Out;
  for (const char *Name : {"f3", "f4"}) {
    const std::string Mixed = fasttest::functionText(Out, Name);
    EXPECT_TRUE(Mixed.starts_with("uint8_t ")) << Out;
    EXPECT_NE(Mixed.find("return rsi;"), std::string::npos) << Out;
    EXPECT_NE(Mixed.find("return (int64_t)rsi < 5;"), std::string::npos) << Out;
    EXPECT_EQ(Mixed.find("0xffffffffffffff00"), std::string::npos) << Out;
  }
}

// libstdc++ combines two partial register writes with a wider OR and then
// uses only the low byte. Bits above that byte can still matter to a wider
// consumer of the same kind of operation.
TEST(FastDecompile, ABitwiseResultUsesTheRegisterBytesItReads) {
  const auto Read = [](llvm::ArrayRef<uint8_t> Bytes) {
    return functionText(
        fasttest::decompile(sysvCaller(Bytes, "puts"), {{0x401000, "f"}}), "f");
  };
  constexpr uint8_t ByteOr[] = {
      0x8a, 0x07,       // mov al, [rdi]
      0x48, 0x85, 0xf6, // test rsi, rsi
      0x0f, 0x95, 0xc1, // setne cl
      0x09, 0xc8,       // or eax, ecx
      0x0f, 0xb6, 0xc0, // movzx eax, al
      0xc3,             // ret
  };
  const std::string LowOr = Read(ByteOr);
  EXPECT_NE(LowOr.find("*rdi | rsi != 0"), std::string::npos) << LowOr;
  EXPECT_EQ(LowOr.find("0xffffffffffffff00"), std::string::npos) << LowOr;

  constexpr uint8_t ByteAnd[] = {
      0x48, 0x85, 0xff, // test rdi, rdi
      0x0f, 0x95, 0xc0, // setne al
      0x21, 0xf0,       // and eax, esi
      0x0f, 0xb6, 0xc0, // movzx eax, al
      0xc3,             // ret
  };
  const std::string LowAnd = Read(ByteAnd);
  EXPECT_NE(LowAnd.find("rdi != 0 & rsi"), std::string::npos) << LowAnd;
  EXPECT_EQ(LowAnd.find("0xffffffffffffff00"), std::string::npos) << LowAnd;

  // The same byte offset must reach both XORs, including the write to AH.
  constexpr uint8_t HighByteXor[] = {
      0x88, 0xd4,       // mov ah, dl
      0x31, 0xf0,       // xor eax, esi
      0x31, 0xf8,       // xor eax, edi
      0x0f, 0xb6, 0xc4, // movzx eax, ah
      0xc3,             // ret
  };
  const std::string HighByte = Read(HighByteXor);
  EXPECT_NE(HighByte.find("rdx ^ (uint8_t)(rsi >> 8) ^ "
                          "(uint8_t)(rdi >> 8)"),
            std::string::npos)
      << HighByte;

  // AH comes from rdx even after AL is set. Both AX and EAX use that byte.
  constexpr uint8_t Xor[] = {
      0x48, 0x89, 0xd0, // mov rax, rdx
      0x48, 0x85, 0xff, // test rdi, rdi
      0x0f, 0x95, 0xc0, // setne al
      0x31, 0xf0,       // xor eax, esi
  };
  std::vector<uint8_t> Word(std::begin(Xor), std::end(Xor));
  Word.insert(Word.end(), {0x0f, 0xb7, 0xc0, 0xc3}); // movzx eax, ax; ret
  const std::string LowWord = Read(Word);
  EXPECT_NE(LowWord.find("rdx", LowWord.find('{')), std::string::npos)
      << LowWord;
  EXPECT_NE(LowWord.find("rdi != 0"), std::string::npos) << LowWord;
  EXPECT_NE(LowWord.find("(uint16_t)"), std::string::npos) << LowWord;

  std::vector<uint8_t> Full(std::begin(Xor), std::end(Xor));
  Full.push_back(0xc3); // ret
  const std::string Whole = Read(Full);
  EXPECT_NE(Whole.find("(uint32_t)(rdx & 0xffffffffffffff00 | rdi != 0) ^ "
                       "rsi"),
            std::string::npos)
      << Whole;
}

// A function of the image names the words it reads above its home area,
// each as wide as it reads it, and takes every register position before
// them; its callers list them.
TEST(FastDecompile, AWin64FunctionNamesTheStackWordsItReads) {
  constexpr uint8_t Code[] = {
      0x8b, 0x44, 0x24, 0x28, // mov eax, [rsp+0x28]
      0x01, 0xc8,             // add eax, ecx
      0xc3,                   // ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401010
      0x48, 0x83, 0xec, 0x38,                               // sub rsp, 0x38
      0xc7, 0x44, 0x24, 0x20, 7,    0,    0,    0, // mov dword [rsp+0x20], 7
      0xb9, 1,    0,    0,    0,                   // mov ecx, 1
      0xba, 2,    0,    0,    0,                   // mov edx, 2
      0x41, 0xb8, 3,    0,    0,    0,             // mov r8d, 3
      0x41, 0xb9, 4,    0,    0,    0,             // mov r9d, 4
      0xe8, 0xc9, 0xff, 0xff, 0xff,                // call 0x401000
      0x48, 0x83, 0xc4, 0x38,                      // add rsp, 0x38
      0xc3,                                        // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "Sleep");
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "adds"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("adds(uint32_t rcx, uint64_t rdx, uint64_t r8, uint64_t "
                     "r9, uint32_t stack_28)"),
            std::string::npos)
      << Out;
  const std::string Calls = fasttest::functionText(Out, "calls");
  EXPECT_NE(Calls.find("adds(1, 2, 3, 4, 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

// The routine that touches a large frame leaves the size of the frame in the
// register the convention returns a value in: the stack pointer it is taken
// from is known, and so are the words above the frame.
TEST(FastDecompile, Win64LocalReadsKeepCheckedProbeAllocations) {
  // A result width is not enough to recover a frame. The direct call must
  // reach the complete helper that returns the incoming allocation in RAX.
  std::vector<uint8_t> Code = {
      0xb8, 0x28, 0x20, 0,    0,          // mov eax, 0x2028
      0xe8, 0x16, 0,    0,    0,          // call touch_pages
      0x48, 0x29, 0xc4,                   // sub rsp, rax
      0x48, 0x81, 0xc4, 0x28, 0x20, 0, 0, // add rsp, 0x2028
      0xff, 0x25, 0xe6, 0x1f, 0,    0};   // jmp [GetTickCount]
  constexpr size_t Probe = 32;
  Code.resize(Probe, 0xcc);
  // The MinGW probe used in OwnInteriorCallTests, including both touches.
  Code.insert(Code.end(),
              {0x51, 0x50, 0x48, 0x3d, 0,    0x10, 0,    0,    0x48, 0x8d,
               0x4c, 0x24, 0x18, 0x72, 0x19, 0x48, 0x81, 0xe9, 0,    0x10,
               0,    0,    0x48, 0x83, 9,    0,    0x48, 0x2d, 0,    0x10,
               0,    0,    0x48, 0x3d, 0,    0x10, 0,    0,    0x77, 0xe7,
               0x48, 0x29, 0xc1, 0x48, 0x83, 9,    0,    0x58, 0x59, 0xc3});
  const auto Read = [&](const BinaryImage &Image) {
    const std::vector<std::pair<va_t, std::string>> Listed = {
        {Image.Entry, "dispatch"}, {Image.Entry + Probe, "touch_pages"}};
    fast::FastDecompileOutput Output;
    auto Error =
        fast::fastDecompileFunction(Image, Listed, Image.Entry, Output);
    if (Error) {
      ADD_FAILURE() << llvm::toString(std::move(Error));
      return std::string();
    }
    EXPECT_EQ(Output.Functions.size(), 1u);
    return Output.Functions.empty() ? std::string()
                                    : Output.Functions.front().Text;
  };
  auto Image = win64Caller(Code, 3, "KERNEL32.dll", "GetTickCount");
  const auto Text = Read(Image);
  EXPECT_NE(Text.find("touch_pages(/* rax */ 0x2028)"), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("rcx"), std::string::npos) << Text;
  EXPECT_NE(Text.find("GetTickCount("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;

  // The other SUB encoding and a destination read from a stack
  // argument exercise the register jump path, separately from the IAT.
  constexpr uint8_t ThroughRegister[] = {
      0x48, 0x2b, 0xe0,                         // sub rsp, rax
      0x48, 0x8b, 0x84, 0x24, 0x50, 0x20, 0, 0, // mov rax, [rsp+0x2050]
      0x48, 0x81, 0xc4, 0x28, 0x20, 0,    0,    // add rsp, 0x2028
      0xff, 0xe0};                              // jmp rax
  auto Indirect = Image;
  std::copy(std::begin(ThroughRegister), std::end(ThroughRegister),
            Indirect.Segments[0].Data.begin() + 10);
  const auto Tail = Read(Indirect);
  EXPECT_NE(Tail.find("touch_pages(/* rax */ 0x2028)"), std::string::npos)
      << Tail;
  EXPECT_NE(Tail.find("jumps there"), std::string::npos) << Tail;
  EXPECT_EQ(Tail.find("Partial listing"), std::string::npos) << Tail;

  // Change only the register popped in place of RAX.
  Image.Segments[0].Data[Code.size() - 3] = 0x5a;
  EXPECT_NE(Read(Image).find("frame still in place"), std::string::npos);
  Image.Segments[0].Data[Code.size() - 3] = 0x58;
  // Even a checked helper cannot make an incomplete release a tail call.
  Image.Segments[0].Data[16] = 0x18;
  EXPECT_NE(Read(Image).find("frame still in place"), std::string::npos);
}

TEST(FastDecompile, AWin64FunctionBehindAStackProbeNamesTheStackWordsItReads) {
  constexpr uint8_t Code[] = {
      0x4c, 0x8d, 0x54, 0x24, 0x08,                // lea r10, [rsp+8]
      0x49, 0x29, 0xc2,                            // sub r10, rax
      0x41, 0xc6, 0x02, 0x00,                      // mov byte [r10], 0
      0xc3,                                        // ret
      0xcc, 0xcc, 0xcc,                            // to 0x401010
      0xb8, 0,    0x10, 0,    0,                   // mov eax, 0x1000
      0xe8, 0xe6, 0xff, 0xff, 0xff,                // call 0x401000
      0x48, 0x29, 0xc4,                            // sub rsp, rax
      0x48, 0x8b, 0x84, 0x24, 0x28, 0x10, 0, 0,    // mov rax, [rsp+0x1028]
      0x48, 0x01, 0xc8,                            // add rax, rcx
      0x48, 0x81, 0xc4, 0,    0x10, 0,    0,       // add rsp, 0x1000
      0xc3,                                        // ret
      0x48, 0x83, 0xec, 0x38,                      // sub rsp, 0x38
      0x48, 0xc7, 0x44, 0x24, 0x20, 7,    0, 0, 0, // mov qword [rsp+0x20], 7
      0xb9, 1,    0,    0,    0,                   // mov ecx, 1
      0xba, 2,    0,    0,    0,                   // mov edx, 2
      0x41, 0xb8, 3,    0,    0,    0,             // mov r8d, 3
      0x41, 0xb9, 4,    0,    0,    0,             // mov r9d, 4
      0xe8, 0xb8, 0xff, 0xff, 0xff,                // call 0x401010
      0x48, 0x83, 0xc4, 0x38,                      // add rsp, 0x38
      0xc3,                                        // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "Sleep");
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "probe"}, {0x401010, "deep"}, {0x401030, "calls"}});
  EXPECT_NE(Out.find("deep(uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t "
                     "r9, uint64_t stack_28)"),
            std::string::npos)
      << Out;
  EXPECT_NE(fasttest::functionText(Out, "calls").find("deep(1, 2, 3, 4, 7)"),
            std::string::npos)
      << Out;
}

// A number made from a stack address by adding one no frame is as large as,
// as a kernel finds the page table entry that maps the address, is no address
// of a word above the frame: the function still names those it reads. The
// number is known past the call, as the function called leaves it alone.
TEST(FastDecompile, AWin64FunctionNamesStackWordsBesideANumberMadeOfAnAddress) {
  constexpr uint8_t Code[] = {
      0x31, 0xc0, 0xc3,                               // xor eax, eax; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,             //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,       // to 0x401010
      0x53,                                           // push rbx
      0x48, 0x83, 0xec, 0x20,                         // sub rsp, 0x20
      0x48, 0x89, 0xcb,                               // mov rbx, rcx
      0x49, 0xba, 0,    0,    0,    0,    0x80, 9,    // mov r10,
      0,    0,                                        //   0x98000000000
      0xe8, 0xd9, 0xff, 0xff, 0xff,                   // call 0x401000
      0x48, 0x8d, 0x54, 0x24, 0x20,                   // lea rdx, [rsp+0x20]
      0x4c, 0x01, 0xd2,                               // add rdx, r10
      0x48, 0x89, 0x13,                               // mov [rbx], rdx
      0x48, 0x8b, 0x44, 0x24, 0x50,                   // mov rax, [rsp+0x50]
      0x48, 0x03, 0x44, 0x24, 0x58,                   // add rax, [rsp+0x58]
      0x48, 0x83, 0xc4, 0x20,                         // add rsp, 0x20
      0x5b, 0xc3,                                     // pop rbx; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,       //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,       // to 0x401050
      0x48, 0x83, 0xec, 0x38,                         // sub rsp, 0x38
      0x48, 0xc7, 0x44, 0x24, 0x20, 7,    0,    0, 0, // mov qword [rsp+0x20], 7
      0x48, 0xc7, 0x44, 0x24, 0x28, 8,    0,    0, 0, // mov qword [rsp+0x28], 8
      0xba, 2,    0,    0,    0,                      // mov edx, 2
      0x41, 0xb8, 3,    0,    0,    0,                // mov r8d, 3
      0x41, 0xb9, 4,    0,    0,    0,                // mov r9d, 4
      0xe8, 0x94, 0xff, 0xff, 0xff,                   // call 0x401010
      0x48, 0x83, 0xc4, 0x38,                         // add rsp, 0x38
      0xc3,                                           // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "Sleep");
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "zero"}, {0x401010, "entry"}, {0x401050, "calls"}});
  EXPECT_NE(Out.find("entry(void *rcx, uint64_t rdx, uint64_t r8, uint64_t r9, "
                     "uint64_t stack_28, uint64_t stack_30)"),
            std::string::npos)
      << Out;
  EXPECT_NE(fasttest::functionText(Out, "calls").find("2, 3, 4, 7, 8)"),
            std::string::npos)
      << Out;
}

// A word the function stores to on every path before it reads it is room
// it uses, as Go's spills of register arguments are: it takes no argument
// there, and its callers list none.
TEST(FastDecompile, AWin64FunctionStoringAStackWordFirstTakesNone) {
  constexpr uint8_t Code[] = {
      0x48, 0x89, 0x4c, 0x24, 0x28,          // mov [rsp+0x28], rcx
      0x85, 0xc9,                            // test ecx, ecx
      0x74, 0x0e,                            // je 0x401017
      0x48, 0x83, 0xec, 0x28,                // sub rsp, 0x28
      0xff, 0x15, 0xed, 0x1f, 0,    0,       // call [0x403000]
      0x48, 0x83, 0xc4, 0x28,                // add rsp, 0x28
      0x48, 0x8b, 0x44, 0x24, 0x28,          // mov rax, [rsp+0x28]
      0xc3,                                  // ret
      0xcc, 0xcc, 0xcc,                      // to 0x401020
      0x48, 0x83, 0xec, 0x38,                // sub rsp, 0x38
      0xc7, 0x44, 0x24, 0x20, 7,    0, 0, 0, // mov dword [rsp+0x20], 7
      0xb9, 1,    0,    0,    0,             // mov ecx, 1
      0xe8, 0xca, 0xff, 0xff, 0xff,          // call 0x401000
      0x48, 0x83, 0xc4, 0x38,                // add rsp, 0x38
      0xc3,                                  // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "Sleep");
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "spills"}, {0x401020, "calls"}});
  EXPECT_NE(Out.find("spills(uint64_t rcx)\n"), std::string::npos) << Out;
  const std::string Calls = fasttest::functionText(Out, "calls");
  EXPECT_NE(Calls.find("spills(1)"), std::string::npos) << Out;
}

// A word the function reads before it stores to it, on any path from its
// start, holds an argument.
TEST(FastDecompile, AWin64FunctionReadingAStackWordOnSomePathTakesIt) {
  constexpr uint8_t Code[] = {
      0x48, 0x8b, 0x44, 0x24, 0x28,             // mov rax, [rsp+0x28]
      0x48, 0xc7, 0x44, 0x24, 0x28, 0, 0, 0, 0, // mov qword [rsp+0x28], 0
      0xc3,                                     // ret
      0xcc,                                     // to 0x401010
      0x85, 0xc9,                               // test ecx, ecx
      0x74, 0x05,                               // je 0x401019
      0x48, 0x89, 0x54, 0x24, 0x28,             // mov [rsp+0x28], rdx
      0x48, 0x8b, 0x44, 0x24, 0x28,             // mov rax, [rsp+0x28]
      0xc3,                                     // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "Sleep");
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "overwrites"}, {0x401010, "joins"}});
  EXPECT_NE(Out.find("overwrites(uint64_t rcx, uint64_t rdx, uint64_t r8, "
                     "uint64_t r9, uint64_t stack_28)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("joins(uint32_t rcx, uint64_t rdx, uint64_t r8, uint64_t "
                     "r9, uint64_t stack_28)"),
            std::string::npos)
      << Out;
}

// A caller that stores a whole word for a narrower argument passes what
// it stored.
TEST(FastDecompile, AWin64CallPassesAWholeWordStoredForANarrowerArgument) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x48,                      // sub rsp, 0x48
      0x48, 0xc7, 0x44, 0x24, 0x30, 0,    0, 0, 0, // mov qword [rsp+0x30], 0
      0x48, 0xc7, 0x44, 0x24, 0x28, 0x80, 0, 0, 0, // mov qword [rsp+0x28], 0x80
      0x48, 0xc7, 0x44, 0x24, 0x20, 3,    0, 0, 0, // mov qword [rsp+0x20], 3
      0x45, 0x31, 0xc9,                            // xor r9d, r9d
      0x41, 0xb8, 1,    0,    0,    0,             // mov r8d, 1
      0xba, 0,    0,    0,    0x80,                // mov edx, 0x80000000
      0xff, 0x15, 0xcd, 0x1f, 0,    0,             // call [0x403000]
      0x48, 0x83, 0xc4, 0x48,                      // add rsp, 0x48
      0xc3,                                        // ret
  };
  const BinaryImage Image =
      win64Caller(Code, /*Console=*/3, "KERNEL32.dll", "CreateFileW");
  const std::string Out = fasttest::decompile(Image, {{0x401000, "opens"}});
  const std::string Opens = fasttest::functionText(Out, "opens");
  EXPECT_NE(Opens.find("CreateFileW(rcx, 0x80000000, 1, 0, 3, 0x80, 0)"),
            std::string::npos)
      << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Opens)) << Out;
}

// System V passes the integer arguments past its six registers in words
// from where the call leaves the stack pointer: a function of the image
// names those it reads, and a call that pushes one passes it.
TEST(FastDecompile, ASystemVFunctionNamesTheStackWordsItReads) {
  constexpr uint8_t Code[] = {
      0x8b, 0x44, 0x24, 0x08,                               // mov eax, [rsp+8]
      0x01, 0xf8,                                           // add eax, edi
      0xc3,                                                 // ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401010
      0x48, 0x83, 0xec, 0x08,                               // sub rsp, 8
      0x6a, 0x07,                                           // push 7
      0xbf, 1,    0,    0,    0,                            // mov edi, 1
      0xbe, 2,    0,    0,    0,                            // mov esi, 2
      0xba, 3,    0,    0,    0,                            // mov edx, 3
      0xb9, 4,    0,    0,    0,                            // mov ecx, 4
      0x41, 0xb8, 5,    0,    0,    0,                      // mov r8d, 5
      0x41, 0xb9, 6,    0,    0,    0,                      // mov r9d, 6
      0xe8, 0xc5, 0xff, 0xff, 0xff,                         // call 0x401000
      0x48, 0x83, 0xc4, 0x10,                               // add rsp, 0x10
      0xc3,                                                 // ret
  };
  const BinaryImage Image = sysvCaller(Code, "puts");
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "adds"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("adds(uint32_t rdi, uint32_t stack_8)"), std::string::npos)
      << Out;
  const std::string Calls = fasttest::functionText(Out, "calls");
  EXPECT_NE(Calls.find("adds(1, 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

// A function that stores a word for the function it then jumps to passes
// its own value there, not one it was passed: it takes no such word, and
// its callers list none.
TEST(FastDecompile, AJumpPassesOnOnlyTheStackWordsLeftAsTheyWerePassed) {
  constexpr uint8_t Code[] = {
      0x48, 0x8b, 0x44, 0x24, 0x08,                   // mov rax, [rsp+8]
      0xc3,                                           // ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401010
      0xcc, 0xcc,                                     //
      0x48, 0x89, 0x7c, 0x24, 0x08,                   // mov [rsp+8], rdi
      0xe9, 0xe6, 0xff, 0xff, 0xff,                   // jmp 0x401000
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,             // to 0x401020
      0xbf, 5,    0,    0,    0,                      // mov edi, 5
      0xe8, 0xe6, 0xff, 0xff, 0xff,                   // call 0x401010
      0xc3,                                           // ret
  };
  const BinaryImage Image = sysvCaller(Code, "puts");
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "reads"}, {0x401010, "stores"}, {0x401020, "calls"}});
  EXPECT_NE(Out.find("reads(uint64_t stack_8)"), std::string::npos) << Out;
  EXPECT_NE(Out.find("stores(uint64_t rdi)\n"), std::string::npos) << Out;
  const std::string Calls = fasttest::functionText(Out, "calls");
  EXPECT_NE(Calls.find("stores(5)"), std::string::npos) << Out;
}

// A function that takes the address of a word it was passed may take any
// number of them: it takes none, not even through a function it leaves for.
TEST(FastDecompile, AFunctionReachingItsStackWordsPassesNoneOn) {
  constexpr uint8_t Code[] = {
      0x48, 0x8b, 0x44, 0x24, 0x08,                   // mov rax, [rsp+8]
      0xc3,                                           // ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401010
      0xcc, 0xcc,                                     //
      0x48, 0x8d, 0x44, 0x24, 0x08,                   // lea rax, [rsp+8]
      0x48, 0x89, 0x07,                               // mov [rdi], rax
      0xe9, 0xe3, 0xff, 0xff, 0xff,                   // jmp 0x401000
      0xcc, 0xcc, 0xcc,                               // to 0x401020
      0xbf, 5,    0,    0,    0,                      // mov edi, 5
      0xe8, 0xe6, 0xff, 0xff, 0xff,                   // call 0x401010
      0xc3,                                           // ret
  };
  const BinaryImage Image = sysvCaller(Code, "puts");
  const std::string Out = fasttest::decompile(
      Image, {{0x401000, "reads"}, {0x401010, "escapes"}, {0x401020, "calls"}});
  EXPECT_NE(Out.find("escapes(void *rdi)\n"), std::string::npos) << Out;
  const std::string Calls = fasttest::functionText(Out, "calls");
  EXPECT_NE(Calls.find("escapes(5)"), std::string::npos) << Out;
}

// A System V call of a C library routine with more integer arguments than
// registers lists the rest on the stack.
TEST(FastDecompile, ASystemVCallOfACatalogRoutineListsItsStackWords) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x08,                   // sub rsp, 8
      0x6a, 0x00,                               // push 0
      0x45, 0x31, 0xc0,                         // xor r8d, r8d
      0x31, 0xc9,                               // xor ecx, ecx
      0x48, 0xc7, 0xc7, 0x00, 0x11, 0x40, 0x00, // mov rdi, 0x401100
      0xff, 0x15, 0xe8, 0x1f, 0,    0,          // call [0x403000]
      0x48, 0x83, 0xc4, 0x10,                   // add rsp, 0x10
      0xc3,                                     // ret
  };
  const BinaryImage Image = sysvCaller(Code, "__libc_start_main");
  const std::string Out = fasttest::decompile(Image, {{0x401000, "starts"}});
  const std::string Starts = fasttest::functionText(Out, "starts");
  EXPECT_NE(Starts.find("__libc_start_main(0x401100, rsi, rdx, 0, 0, r9, 0)"),
            std::string::npos)
      << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Starts)) << Out;
}

TEST(FastDecompile, AWin64DriverCallOfAKernelRoutineListsItsStackWords) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x38,                   // sub rsp, 0x38
      0x48, 0xc7, 0x44, 0x24, 0x28, 0, 0, 0, 0, // mov qword [rsp+0x28], 0
      0x48, 0x89, 0x54, 0x24, 0x20,             // mov [rsp+0x20], rdx
      0x45, 0x31, 0xc9,                         // xor r9d, r9d
      0x45, 0x31, 0xc0,                         // xor r8d, r8d
      0xba, 1,    0,    0,    0,                // mov edx, 1
      0xff, 0x15, 0xdd, 0x1f, 0,    0,          // call [0x403000]
      0x48, 0x83, 0xc4, 0x38,                   // add rsp, 0x38
      0xc3,                                     // ret
  };
  const BinaryImage Image = win64Caller(Code, /*Native=*/1, "ntoskrnl.exe",
                                        "ObReferenceObjectByHandle");
  const std::string Out = fasttest::decompile(Image, {{0x401000, "refers"}});
  const std::string Refers = fasttest::functionText(Out, "refers");
  EXPECT_NE(Refers.find("ObReferenceObjectByHandle(rcx, 1, 0, 0, rdx, 0)"),
            std::string::npos)
      << Out;
}

// This small implementation uses no arguments. The kernel declaration
// still defines what a caller passes, including an unused byte on the stack.
TEST(FastDecompile, KernelHeadingsUseDeclaredArgumentPositions) {
  static constexpr uint8_t Code[] = {0x31, 0xc0, 0xc3}; // xor eax, eax; ret
  const auto Heading = [](const char *Name, uint16_t Subsystem = 1) {
    const auto Image = win64Caller(Code, Subsystem, "unused.dll", "unused");
    return fasttest::decompile(Image, {{0x401000, Name}});
  };
  EXPECT_NE(Heading("KeSetPriorityThread")
                .find("KeSetPriorityThread(uint64_t rcx, uint64_t rdx)"),
            std::string::npos);
  EXPECT_NE(Heading("HalFreeCommonBuffer").find("uint8_t stack_28)"),
            std::string::npos);
  for (const char *Name : {"NtQueryTimer", "ZwQueryTimer"})
    EXPECT_NE(Heading(Name).find("uint64_t r9, uint64_t stack_28)"),
              std::string::npos)
        << Name;
  // The native declarations disagree, are variadic, or do not exist.
  for (const char *Name :
       {"ZwFlushInstructionCache", "NtFlushInstructionCache",
        "ZwWaitForWorkViaWorkerFactory", "NtWaitForWorkViaWorkerFactory",
        "DbgPrint", "ZwQueryTimerSuffix"})
    EXPECT_NE(Heading(Name).find(std::string(Name) + "()"), std::string::npos)
        << Name;
  EXPECT_NE(Heading("KeSetPriorityThread", /*Console=*/3)
                .find("KeSetPriorityThread()"),
            std::string::npos);
}

TEST(FastDecompile, KernelCallsPassOnlyTheDeclaredStackPrefix) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x38,                   // sub rsp, 0x38
      0x48, 0xc7, 0x44, 0x24, 0x28, 7, 0, 0, 0, // mov qword [rsp+0x28], 7
      0x48, 0x89, 0x54, 0x24, 0x20,             // mov [rsp+0x20], rdx
      0x45, 0x31, 0xc9,                         // xor r9d, r9d
      0x45, 0x31, 0xc0,                         // xor r8d, r8d
      0xba, 1,    0,    0,    0,                // mov edx, 1
      0xff, 0x15, 0xdd, 0x1f, 0,    0,          // call [0x403000]
      0x48, 0x83, 0xc4, 0x38,                   // add rsp, 0x38
      0xc3,                                     // ret
  };
  const auto Image =
      win64Caller(Code, /*Native=*/1, "ntoskrnl.exe", "ZwQueryTimer");
  const auto Text = fasttest::decompile(Image, {{0x401000, "query"}});
  EXPECT_NE(Text.find("ZwQueryTimer(rcx, 1, 0, 0, rdx)"), std::string::npos)
      << Text;
}

TEST(FastDecompile, KernelCallsReadOnlyTheDeclaredPartOfARegister) {
  static constexpr uint8_t Code[] = {
      0x41, 0xb0, 1,                // mov r8b, 1
      0xba, 1,    0,    0,    0,    // mov edx, 1
      0xff, 0x15, 0xf2, 0x1f, 0, 0, // call [0x403000]
      0xc3,                         // ret
  };
  const auto Call = [](const char *Name) {
    const auto Image = win64Caller(Code, /*Native=*/1, "ntoskrnl.exe", Name);
    return fasttest::decompile(Image, {{0x401000, "caller"}});
  };
  const auto Narrow = Call("KeSetEvent");
  EXPECT_NE(Narrow.find("KeSetEvent(rcx, 1, 1)"), std::string::npos) << Narrow;
  EXPECT_EQ(Narrow.find("r8"), std::string::npos) << Narrow;
  // A pointer consumes the entire third register, including its old bits.
  const auto Wide = Call("ObReferenceObjectByHandle");
  EXPECT_NE(Wide.find("r8 & 0xffffffffffffff00"), std::string::npos) << Wide;
}

// A declaration describes the call even if the first pass cannot read
// the callee. The truncated instruction must still be reported.
TEST(FastDecompile, KernelCallsKeepDeclarationsForUnreadBodies) {
  constexpr uint8_t Code[] = {
      0xe8, 1, 0, 0, 0, // call 0x401006
      0xc3,             // ret
      0x0f,             // incomplete instruction
  };
  const auto Image = win64Caller(Code, /*Native=*/1, "unused.dll", "unused");
  const auto Text = fasttest::decompile(
      Image, {{0x401000, "caller"}, {0x401006, "KeSetPriorityThread"}});
  EXPECT_NE(Text.find("KeSetPriorityThread at 0x401006 is left out"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("KeSetPriorityThread(rcx, rdx)"), std::string::npos)
      << Text;
}

TEST(FastDecompile, WritesALoopWithoutGotos) {
  const std::string Function =
      functionText(decompile(fixtureImage()), "sum_list");
  EXPECT_NE(Function.find("while (rdi != 0) {"), std::string::npos) << Function;
  EXPECT_NE(Function.find("*(uint32_t *)rdi"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("goto"), std::string::npos) << Function;
}

TEST(FastDecompile, ALoopWhoseLastTestHoldsWhereItIsEnteredOpensWithIt) {
  static constexpr uint8_t Code[] = {
      0x31, 0xc0, 0x31, 0xc9, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x83, 0xf9, 0x0a,
      0x75, 0xf6, 0xc3, 0x90, 0x48, 0x8d, 0x97, 0x80, 0x00, 0x00, 0x00, 0x31,
      0xc0, 0x03, 0x07, 0x48, 0x83, 0xc7, 0x04, 0x48, 0x39, 0xd7, 0x75, 0xf5,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0xb9, 0x05, 0x00, 0x00, 0x00, 0x01, 0xc8, 0x83, 0xe9, 0x01,
      0x75, 0xf9, 0xc3, 0x90, 0x31, 0xc0, 0x31, 0xc9, 0x01, 0xc8, 0x83, 0xc1,
      0x03, 0x83, 0xf9, 0x08, 0x7c, 0xf6, 0xc3, 0x90, 0x31, 0xc0, 0xbf, 0x00,
      0x30, 0x40, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x8b, 0x3f, 0x48, 0x85, 0xff,
      0x75, 0xf5, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x89, 0xf9, 0x01, 0xc8, 0x83, 0xe9,
      0x01, 0x75, 0xf9, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x31, 0xc0, 0xbf, 0x00,
      0x30, 0x40, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc7, 0x08, 0x48, 0x83,
      0x3f, 0x00, 0x75, 0xf3, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0xbb, 0x05, 0x00, 0x00, 0x00, 0x89, 0xdf,
      0xff, 0x15, 0x52, 0x1f, 0x00, 0x00, 0x85, 0xc0, 0x75, 0xf4, 0x31, 0xc0,
      0x5b, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0x31, 0xc9, 0x83, 0xc1, 0x01, 0xf6, 0xc1, 0x01, 0x74, 0xf8,
      0x01, 0xc8, 0x83, 0xf9, 0x09, 0x75, 0xf1, 0xc3, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xb9, 0x0a,
      0x00, 0x00, 0x00, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x83, 0xf9, 0x0a, 0x7f,
      0xf6, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x89, 0xf8, 0x31, 0xc9, 0xba, 0x2c, 0x01, 0x00,
      0x00, 0xbf, 0x07, 0x00, 0x00, 0x00, 0x01, 0xf8, 0x48, 0x83, 0xc1, 0x01,
      0x4c, 0x8d, 0x04, 0x49, 0x4c, 0x89, 0xc7, 0x45, 0x31, 0xc0, 0x48, 0x39,
      0xd7, 0x75, 0xeb, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x83, 0xef, 0x01, 0x75, 0xfb, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xb9, 0x07,
      0x00, 0x00, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x89, 0xca, 0x83, 0xc1, 0x01,
      0x48, 0x83, 0xfa, 0x14, 0x75, 0xf1, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x31, 0xc9, 0x01, 0xc8, 0x83, 0xf9,
      0x09, 0x8d, 0x49, 0x01, 0x75, 0xf6, 0xc3, 0x90, 0x31, 0xc0, 0x31, 0xc9,
      0x01, 0xc8, 0x83, 0xc1, 0x01, 0x83, 0xf9, 0x0a, 0x75, 0xf6, 0xff, 0x24,
      0xfd, 0x00, 0x30, 0x40, 0x00};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "rand"), {{0x401000, "count"},
                                                     {0x401010, "walk"},
                                                     {0x401030, "down"},
                                                     {0x401040, "less"},
                                                     {0x401050, "left"},
                                                     {0x401070, "unknown"},
                                                     {0x401080, "memory"},
                                                     {0x4010a0, "called"},
                                                     {0x4010c0, "two"},
                                                     {0x4010e0, "stays"},
                                                     {0x401100, "narrow"},
                                                     {0x401130, "spin"},
                                                     {0x401140, "wide"},
                                                     {0x401160, "leas"},
                                                     {0x401170, "opened"}});
  const auto Has = [&](const char *Name, const char *Line) {
    return functionText(Text, Name).find(Line) != std::string::npos;
  };
  // A count from one number to another: the test the code ends the loop
  // with is said of the counter as the loop's head finds it.
  EXPECT_TRUE(Has("count", "while ((uint32_t)rcx != 0xa) {")) << Text;
  EXPECT_FALSE(Has("count", "break")) << Text;
  EXPECT_FALSE(Has("count", "uint8_t v")) << Text;
  EXPECT_TRUE(Has("down", "while ((uint32_t)rcx != 0) {")) << Text;
  EXPECT_TRUE(Has("less", "while ((int32_t)rcx < 8) {")) << Text;
  // An address against itself moved by a number is never equal to it.
  EXPECT_TRUE(Has("walk", "while (rdi != rdx) {")) << Text;
  EXPECT_FALSE(Has("walk", "break")) << Text;
  // What the last block read from memory and left in a register is the
  // register where the head starts.
  EXPECT_TRUE(Has("left", "while (rdi != 0) {")) << Text;
  EXPECT_TRUE(Has("left", "rdi = *(uint64_t *)rdi;")) << Text;
  // A counter the function is handed may be anything.
  EXPECT_TRUE(Has("unknown", "while (1) {")) << Text;
  EXPECT_TRUE(Has("unknown", "break;")) << Text;
  // Memory the last block reads and keeps nowhere is read where it is.
  EXPECT_TRUE(Has("memory", "while (1) {")) << Text;
  EXPECT_TRUE(Has("memory", "if (*(uint64_t *)rdi == 0) break;")) << Text;
  // A call the test reads stays in the test.
  EXPECT_TRUE(Has("called", "while ((uint32_t)rand() != 0);")) << Text;
  // Two ways back to the head: the test at the end is not the only one.
  EXPECT_TRUE(Has("two", "while (1) {")) << Text;
  EXPECT_TRUE(Has("two", "if ((uint32_t)rcx == 9) break;")) << Text;
  // A test that fails where the loop is entered does not open it: the
  // loop is gone round once before it is asked.
  EXPECT_TRUE(Has("stays", "while (1) {")) << Text;
  EXPECT_TRUE(Has("stays", "if ((int32_t)v1 <= 0xa) break;")) << Text;
  // A loop the function starts in is entered from its caller, with the
  // counter anything.
  EXPECT_TRUE(Has("spin", "while (1) {")) << Text;
  // A register whose low half was moved, the rest cleared, is not its old
  // whole value moved.
  EXPECT_TRUE(Has("wide", "while (1) {")) << Text;
  // Its low half is, however the sum was made.
  EXPECT_TRUE(Has("leas", "while ((uint32_t)rcx != 0xa) {")) << Text;
  // Where an instruction was passed over, not every way to the loop's
  // head is known.
  EXPECT_TRUE(Has("opened", "Partial listing.")) << Text;
  EXPECT_TRUE(Has("opened", "while (1) {")) << Text;
  // A parameter declared at its low half is no name for the whole value a
  // later block left in its register.
  EXPECT_TRUE(Has("narrow", "uint32_t narrow(uint32_t rdi)")) << Text;
  EXPECT_TRUE(Has("narrow", "while (1) {")) << Text;
  EXPECT_TRUE(Has("narrow", "if (v1 == 0x12c) break;")) << Text;
}

TEST(FastDecompile, ATestThatDecidesWhetherALoopIsEnteredIsTheLoopsOwn) {
  static constexpr uint8_t Code[] = {
      0x31, 0xc0, 0x48, 0x85, 0xff, 0x74, 0x0b, 0x03, 0x47, 0x08, 0x48, 0x8b,
      0x3f, 0x48, 0x85, 0xff, 0x75, 0xf5, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x0e,
      0x31, 0xc9, 0x31, 0xc0, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75,
      0xf7, 0xc3, 0x31, 0xc0, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x0e, 0x31, 0xc9, 0x31, 0xc0,
      0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7, 0xc3, 0xb8, 0xff,
      0xff, 0xff, 0xff, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0x85, 0xf6, 0x74, 0x0f, 0x48, 0x8b, 0x17, 0x31, 0xc9, 0x03,
      0x04, 0x8a, 0x83, 0xc1, 0x01, 0x39, 0xf1, 0x75, 0xf6, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xb8, 0x07, 0x00, 0x00,
      0x00, 0x85, 0xff, 0x74, 0x10, 0xb8, 0x03, 0x00, 0x00, 0x00, 0x31, 0xc9,
      0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7, 0xc3, 0x66, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x31, 0xc0, 0x85, 0xff, 0x74, 0x0d, 0x89, 0x3e,
      0x31, 0xc9, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0x85, 0xff, 0x7e, 0x0b, 0x31, 0xc9, 0x01, 0xc8, 0x83, 0xc1,
      0x01, 0x39, 0xf9, 0x75, 0xf7, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x85, 0xff,
      0x7e, 0x0b, 0x31, 0xc9, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x7c,
      0xf7, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x85, 0xff, 0x74, 0x0b, 0x31, 0xc9,
      0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7, 0x83, 0xee, 0x01,
      0x75, 0xf0, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0x48, 0x39, 0xf7, 0x74, 0x0c, 0x83, 0xc0, 0x01, 0x48, 0x83,
      0xc7, 0x08, 0x48, 0x39, 0xfe, 0x75, 0xf4, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "sum"},
                                                       {0x401020, "upto"},
                                                       {0x401040, "other"},
                                                       {0x401060, "reads"},
                                                       {0x401080, "live"},
                                                       {0x4010a0, "stores"},
                                                       {0x4010c0, "signd"},
                                                       {0x4010e0, "less"},
                                                       {0x401100, "twice"},
                                                       {0x401120, "swapd"}});
  const auto Has = [&](const char *Name, const char *Line) {
    return functionText(Text, Name).find(Line) != std::string::npos;
  };
  // The test before the loop is the loop's own, and the way past the loop
  // runs on to where leaving the loop leads.
  EXPECT_TRUE(Has("sum", "while (rdi != 0) {")) << Text;
  EXPECT_FALSE(Has("sum", "if (")) << Text;
  EXPECT_TRUE(Has("less", "while ((int32_t)rcx < (int32_t)rdi) {")) << Text;
  EXPECT_FALSE(Has("less", "if (")) << Text;
  // The way past the loop returns the number the loop's result starts
  // with: one return is left.
  EXPECT_TRUE(Has("upto", "while ((uint32_t)rcx != rdi) {")) << Text;
  EXPECT_FALSE(Has("upto", "if (")) << Text;
  EXPECT_FALSE(Has("upto", "return 0;")) << Text;
  EXPECT_TRUE(Has("upto", "return rax;")) << Text;
  // Another number: the test stays, and the loop's own stays at its end.
  EXPECT_TRUE(Has("other", "if (rdi == 0) {")) << Text;
  EXPECT_TRUE(Has("other", "return 0xffffffff;")) << Text;
  EXPECT_TRUE(Has("other", "while (1) {")) << Text;
  // What is read through a pointer before the loop is read only where the
  // test let it be.
  EXPECT_TRUE(Has("reads", "if (rsi != 0) {")) << Text;
  EXPECT_TRUE(Has("reads", "while (1) {")) << Text;
  // A register given a value before the loop and read past the loop keeps
  // the value it had where the loop is passed by.
  EXPECT_TRUE(Has("live", "if (rdi != 0) {")) << Text;
  EXPECT_TRUE(Has("live", "while (1) {")) << Text;
  // A store before the loop happens only where the loop is entered.
  EXPECT_TRUE(Has("stores", "if (rdi != 0) {")) << Text;
  EXPECT_TRUE(Has("stores", "while (1) {")) << Text;
  // A test of another kind decides more than the loop's own would.
  EXPECT_TRUE(Has("signd", "if ((int32_t)rdi > 0) {")) << Text;
  EXPECT_TRUE(Has("signd", "while (1) {")) << Text;
  // The same two values compared the other way round are the same test.
  EXPECT_TRUE(Has("swapd", "while (rsi != rdi) {")) << Text;
  EXPECT_FALSE(Has("swapd", "if (")) << Text;
  // The block before the loop is come back to from past the loop, where
  // nothing asks the test again.
  EXPECT_FALSE(Has("twice", "while ((uint32_t)rcx != rdi)")) << Text;
  EXPECT_TRUE(Has("twice", "while (1) {")) << Text;
}

TEST(FastDecompile, ALoopThatOpensWithItsTestLeadsOnToWhereTheTestLeavesIt) {
  static constexpr uint8_t Code[] = {
      0x31, 0xc9, 0x83, 0x3c, 0x8f, 0x00, 0x75, 0x0e, 0x83, 0xc1, 0x01, 0x83,
      0xf9, 0x08, 0x75, 0xf2, 0xb8, 0xff, 0xff, 0xff, 0xff, 0xc3, 0x89, 0xc8,
      0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x31, 0xc9,
      0x83, 0x3c, 0x8f, 0x00, 0x74, 0x0e, 0x03, 0x04, 0x8f, 0x83, 0xc1, 0x01,
      0x83, 0xf9, 0x08, 0x75, 0xef, 0x83, 0xc0, 0x64, 0xc3, 0x0f, 0x1f, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x11, 0x31, 0xc9, 0xb8, 0x01,
      0x00, 0x00, 0x00, 0x01, 0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7,
      0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xeb, 0xf8, 0x0f, 0x1f, 0x40, 0x00,
      0x85, 0xff, 0x74, 0x11, 0x31, 0xc9, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x01,
      0xc8, 0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf7, 0xc3, 0xb8, 0x02, 0x00,
      0x00, 0x00, 0xeb, 0xf8, 0x0f, 0x1f, 0x40, 0x00, 0x31, 0xc0, 0x48, 0x85,
      0xf6, 0x74, 0x10, 0x85, 0xff, 0x74, 0x0c, 0x31, 0xc9, 0x03, 0x04, 0x8e,
      0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf6, 0xc3, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0xb9, 0x05, 0x00, 0x00, 0x00, 0x48, 0x89,
      0xcb, 0x48, 0x83, 0xc3, 0x01, 0xff, 0x15, 0x4d, 0x1f, 0x00, 0x00, 0x48,
      0x83, 0xfb, 0x04, 0x75, 0xed, 0x5b, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x85, 0xff, 0x74, 0x0f, 0x31, 0xc9, 0x83, 0x3c, 0x8e, 0x00, 0x75, 0x0d,
      0x83, 0xc1, 0x01, 0x39, 0xf9, 0x75, 0xf3, 0xb8, 0xff, 0xff, 0xff, 0xff,
      0xc3, 0x89, 0xc8, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "rand"), {{0x401000, "found"},
                                                     {0x401020, "second"},
                                                     {0x401040, "joins"},
                                                     {0x401060, "differs"},
                                                     {0x401080, "both"},
                                                     {0x4010a0, "lost"},
                                                     {0x4010c0, "forced"}});
  const auto Has = [&](const char *Name, const char *Line) {
    return functionText(Text, Name).find(Line) != std::string::npos;
  };
  // The test leaves the loop for a block of its own, and another way out
  // of the loop returns: that return stays where it is, and what the test
  // leaves the loop for follows the loop.
  EXPECT_TRUE(Has("found", "while ((uint32_t)rcx != 8) {\n"
                           "        if (rdi[(int64_t)rcx] != 0) {\n"
                           "            return (uint32_t)rcx;\n"
                           "        }\n"
                           "        rcx = (uint32_t)rcx + 1;\n"
                           "    }\n"
                           "    return 0xffffffff;\n"))
      << Text;
  EXPECT_TRUE(Has("second", "while ((uint32_t)rcx != 8) {")) << Text;
  EXPECT_TRUE(Has("second", "            return rax;\n        }")) << Text;
  EXPECT_TRUE(Has("second", "    }\n    return (uint32_t)rax + 0x64;\n"))
      << Text;
  EXPECT_FALSE(Has("second", "break")) << Text;
  EXPECT_FALSE(Has("second", "goto")) << Text;
  // The block the test leaves the loop for is the one the test before
  // the loop leads to past it, and the loop's other way out has a block of
  // its own: the loop leads on to the first, and the second is a return
  // inside it.
  EXPECT_TRUE(Has("forced", "{\n    uint64_t rcx;\n"
                            "    rcx = 0;\n"
                            "    while ((uint32_t)rcx != rdi) {\n"
                            "        if (rsi[(int64_t)rcx] != 0) {\n"
                            "            return (uint32_t)rcx;\n"
                            "        }\n"
                            "        rcx = (uint32_t)rcx + 1;\n"
                            "    }\n"
                            "    return 0xffffffff;\n"))
      << Text;
  // The way past the loop gives a register the value the way into the
  // loop gives it, and joins the way out of the loop: the test before the
  // loop and that block go.
  EXPECT_TRUE(Has("joins", "{\n    uint64_t rax, rcx;\n"
                           "    rax = 1;\n"
                           "    rcx = 0;\n"
                           "    while ((uint32_t)rcx != rdi) {"))
      << Text;
  EXPECT_FALSE(Has("joins", "if (")) << Text;
  // Another value: both stay.
  EXPECT_TRUE(Has("differs", "if (rdi == 0) {\n        return 2;")) << Text;
  EXPECT_TRUE(Has("differs", "while (1) {")) << Text;
  // The second of two tests joined before the loop is the loop's own: the
  // first stays alone.
  EXPECT_TRUE(Has("both", "if (rsi != 0) {\n"
                          "        rcx = 0;\n"
                          "        while ((uint32_t)rcx != rdi) {"))
      << Text;
  EXPECT_FALSE(Has("both", "&&")) << Text;
  // A register a call of the last block took holds nothing the head can
  // be asked about.
  EXPECT_TRUE(Has("lost", "while (1) {")) << Text;
  EXPECT_TRUE(Has("lost", "rand()")) << Text;
}

TEST(FastDecompile, SelectedEntryReadsOnlyItsOwnInstructions) {
  const auto Image = fixtureImage();
  const auto Listed = fixtureFunctions();
  fast::FastDecompileOutput Output;
  fast::FastDecompileStats Stats;
  auto Error =
      fast::fastDecompileFunction(Image, Listed, AddOne, Output, &Stats);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Output.Functions.size(), 1u);
  EXPECT_EQ(Output.Functions.front().Entry, AddOne);
  EXPECT_EQ(Stats.Functions, 1u);
  EXPECT_EQ(Stats.Instructions, 2u);
  EXPECT_NE(Output.Functions.front().Text.find("add_one("), std::string::npos);
  Error = fast::fastDecompileFunction(Image, Listed, AddOne + 1, Output);
  EXPECT_NE(llvm::toString(std::move(Error)).find("no listed function"),
            std::string::npos);
}

TEST(FastDecompile, PageLookupUsesSortedUniqueEntriesAndRejectsMissingKeys) {
  const auto Image = fixtureImage();
  auto Unsorted = fixtureFunctions();
  std::reverse(Unsorted.begin(), Unsorted.end());
  Unsorted.emplace_back(AddOne, "alternate_name");
  const fast::FastViewReader Reader(Image, Unsorted);

  for (va_t At : {AddOne, SumList, Outer}) {
    fast::FastDecompileOutput Expected, Actual;
    auto Error =
        fast::fastDecompileFunction(Image, fixtureFunctions(), At, Expected);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    Error = Reader.readLocal(At, Actual);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Expected.Functions.size(), 1u);
    ASSERT_EQ(Actual.Functions.size(), 1u);
    EXPECT_EQ(Actual.Functions.front().Text, Expected.Functions.front().Text);
    EXPECT_EQ(Actual.Functions.front().Instructions,
              Expected.Functions.front().Instructions);
  }

  using Keys = llvm::DenseMapInfo<va_t>;
  for (va_t Missing :
       {AddOne + 1, Keys::getEmptyKey(), Keys::getTombstoneKey()}) {
    auto Page = Reader.read(Missing);
    ASSERT_FALSE(bool(Page));
    const std::string Message = llvm::toString(Page.takeError());
    EXPECT_EQ(Message, "no listed function starts at this address");
    auto Preview = Reader.preview(Missing);
    ASSERT_FALSE(bool(Preview));
    EXPECT_EQ(llvm::toString(Preview.takeError()), Message);
    fast::FastDecompileOutput Output;
    Output.Functions.emplace_back();
    auto Error = Reader.readLocal(Missing, Output);
    ASSERT_TRUE(bool(Error));
    EXPECT_EQ(llvm::toString(std::move(Error)), Message);
    EXPECT_TRUE(Output.Functions.empty());
  }
}

TEST(FastDecompile, LocalListingsMatchFreshReadsWhenBodiesCannotBeKept) {
  const auto Image = fixtureImage();
  const auto Listed = fixtureFunctions();
  for (const auto &[Entry, Name] : Listed) {
    SCOPED_TRACE(Name);
    fast::FastDecompileOutput Kept, Fresh;
    fast::FastDecompileStats A, B;
    auto Error = fast::fastDecompileFunction(Image, Listed, Entry, Kept, &A);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    fast::setKeptBound(0);
    Error = fast::fastDecompileFunction(Image, Listed, Entry, Fresh, &B);
    fast::setKeptBound(std::nullopt);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Kept.Functions.size(), 1u);
    ASSERT_EQ(Fresh.Functions.size(), 1u);
    EXPECT_EQ(Kept.Heading, Fresh.Heading);
    const auto &Left = Kept.Functions.front();
    const auto &Right = Fresh.Functions.front();
    EXPECT_EQ(Left.Text, Right.Text);
    EXPECT_EQ(Left.LeftOut, Right.LeftOut);
    EXPECT_EQ(Left.Partial, Right.Partial);
    EXPECT_EQ(Left.Lines, Right.Lines);
    EXPECT_EQ(Left.Instructions, Right.Instructions);
    EXPECT_EQ(A.Instructions, B.Instructions);
    EXPECT_EQ(A.Operations, B.Operations);
    EXPECT_EQ(A.Evaluated, B.Evaluated);
    EXPECT_EQ(A.Rewritten, B.Rewritten);
  }
}

TEST(FastDecompile, ReaderKeepsNamesAfterTheInputListChanges) {
  const auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  Listed.front().second = "nd_fixture_42";
  fast::FastViewReader Reader(Image, Listed);
  Listed.front().second = "nd_fixture_43";
  auto Single = Reader.read(AddOne);
  ASSERT_TRUE(bool(Single)) << llvm::toString(Single.takeError());
  ASSERT_TRUE(Single->has_value());
  EXPECT_NE((**Single).Text.find("nd_fixture_42"), std::string::npos);
  EXPECT_EQ((**Single).Text.find("nd_fixture_43"), std::string::npos);
}

TEST(FastDecompile, BorrowedNamesKeepTheirDisambiguatedSpellings) {
  const auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  ASSERT_GE(Listed.size(), 2u);
  Listed.front().second = "7steps";
  Listed.back().second = "_7steps";
  using Reader = fast::FastViewReader;
  const Reader Shared(Image, Listed, nullptr, Reader::NameLifetime::Borrow);
  const Reader Copied(Image, Listed);
  for (const va_t Entry : {Listed.front().first, Listed.back().first}) {
    fast::FastDecompileOutput Got, Want;
    auto Error = llvm::joinErrors(Shared.readLocal(Entry, Got),
                                  Copied.readLocal(Entry, Want));
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Got.Functions.size(), 1u);
    ASSERT_EQ(Want.Functions.size(), 1u);
    EXPECT_EQ(Got.Functions.front().Text, Want.Functions.front().Text);
    if (Entry == Listed.front().first)
      EXPECT_NE(Got.Functions.front().Text.find("_7steps_"), std::string::npos);
  }
}

TEST(FastDecompile, BorrowedInventoryKeepsDisambiguatedNamesAndLines) {
  const auto Image = fixtureImage();
  auto Listed = fixtureFunctions();
  Listed[0].second = "1long_name_requiring_storage";
  Listed[1].second = "_1long_name_requiring_storage";
  const fast::FastViewReader Owned(Image, Listed);
  const fast::FastViewReader Borrowed(
      Image, Listed, nullptr, fast::FastViewReader::NameLifetime::Borrow);
  for (const auto Entry : {AddOne, SumList, AddOne}) {
    fast::FastDecompileOutput A, B;
    auto Failure = llvm::joinErrors(Owned.readLocal(Entry, A),
                                    Borrowed.readLocal(Entry, B));
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    ASSERT_EQ(A.Functions.size(), 1u);
    ASSERT_EQ(B.Functions.size(), 1u);
    EXPECT_EQ(A.Functions.front().Text, B.Functions.front().Text);
    EXPECT_EQ(A.Functions.front().Lines, B.Functions.front().Lines);
    EXPECT_EQ(A.Functions.front().Instructions,
              B.Functions.front().Instructions);
    if (Entry == AddOne)
      EXPECT_NE(B.Functions.front().Text.find("_1long_name_requiring_storage_"),
                std::string::npos);
  }
}

TEST(FastDecompile, IndependentLeafHasTheWholeProgramsTextAndInstructionMap) {
  const auto Image = fixtureImage();
  const auto Listed = fixtureFunctions();
  fast::FastDecompileOutput Whole;
  auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  for (const auto &Function : Whole.Functions) {
    auto Single =
        fast::fastDecompileIndependentFunction(Image, Listed, Function.Entry);
    ASSERT_TRUE(bool(Single)) << llvm::toString(Single.takeError());
    if (Function.Entry == AddOne)
      EXPECT_TRUE(Single->has_value());
    if (Function.Entry == Caller || Function.Entry == Tail ||
        Function.Entry == Die || Function.Entry == Unguarded)
      EXPECT_FALSE(Single->has_value());
    if (*Single) {
      EXPECT_EQ((**Single).Text, Function.Text);
      EXPECT_EQ((**Single).Lines, Function.Lines);
      EXPECT_EQ((**Single).Instructions, Function.Instructions);
    }
  }
}

TEST(FastDecompile, WhatAFrameSlotWasJustGivenIsReadAsTheSlot) {
  static constexpr uint8_t Code[] = {
      0x8d, 0x47, 0x01, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x89, 0x3d, 0xea, 0x1f, 0x00, 0x00, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x20, 0x89, 0x7d, 0xec, 0x8b, 0x45, 0xec, 0x89, 0xc7,
      0xe8, 0xcb, 0xff, 0xff, 0xff, 0x89, 0x45, 0xfc, 0x83, 0x7d, 0xfc, 0x00,
      0x74, 0x0a, 0x8b, 0x45, 0xfc, 0x89, 0xc7, 0xe8, 0xc8, 0xff, 0xff, 0xff,
      0x8b, 0x45, 0xfc, 0xc9, 0xc3, 0x0f, 0x1f, 0x00, 0x48, 0x83, 0xec, 0x18,
      0x8d, 0x47, 0x05, 0x89, 0x44, 0x24, 0x04, 0xc7, 0x44, 0x24, 0x04, 0x03,
      0x00, 0x00, 0x00, 0x03, 0x44, 0x24, 0x04, 0x8d, 0x57, 0x09, 0x89, 0x54,
      0x24, 0x08, 0xc7, 0x06, 0x00, 0x00, 0x00, 0x00, 0x03, 0x54, 0x24, 0x08,
      0x01, 0xd0, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x90, 0x53, 0x48, 0x83, 0xec,
      0x10, 0xe8, 0x76, 0xff, 0xff, 0xff, 0x89, 0xc3, 0x89, 0xc7, 0xe8, 0x7d,
      0xff, 0xff, 0xff, 0x89, 0x5c, 0x24, 0x0c, 0x8b, 0x44, 0x24, 0x0c, 0x48,
      0x83, 0xc4, 0x10, 0x5b, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x18,
      0xc7, 0x44, 0x24, 0x0c, 0x07, 0x00, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x0c,
      0x01, 0xf8, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x18, 0xe8, 0x27, 0xff, 0xff,
      0xff, 0x48, 0x89, 0x44, 0x24, 0x08, 0x8b, 0x44, 0x24, 0x08, 0x03, 0x44,
      0x24, 0x0c, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x53, 0x48, 0x83, 0xec, 0x10, 0x8d, 0x5f, 0x09, 0x89, 0x5c, 0x24, 0x08,
      0x48, 0x8d, 0x7c, 0x24, 0x0c, 0xe8, 0x0a, 0xff, 0xff, 0xff, 0x8b, 0x44,
      0x24, 0x08, 0x01, 0xd8, 0x48, 0x83, 0xc4, 0x10, 0x5b, 0xc3, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x18, 0xff, 0x15, 0xd6, 0x1e, 0x00, 0x00, 0x8b, 0x10,
      0x48, 0x89, 0x44, 0x24, 0x08, 0xc7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48,
      0x8b, 0x4c, 0x24, 0x08, 0x8b, 0x41, 0x04, 0x01, 0xd0, 0x48, 0x83, 0xc4,
      0x18, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x18, 0xff, 0x15, 0xa6, 0x1e, 0x00, 0x00, 0x89, 0x44,
      0x24, 0x08, 0x48, 0xc1, 0xe8, 0x20, 0x03, 0x44, 0x24, 0x08, 0x48, 0x83,
      0xc4, 0x18, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x48, 0x83, 0xec, 0x18,
      0xff, 0x15, 0x86, 0x1e, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x08, 0x48,
      0x8d, 0x74, 0x24, 0x10, 0x48, 0x89, 0xc7, 0xff, 0x15, 0x73, 0x1e, 0x00,
      0x00, 0x85, 0xc0, 0x74, 0x09, 0x48, 0xc7, 0x44, 0x24, 0x08, 0x00, 0x00,
      0x00, 0x00, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x18, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x47, 0x05, 0x48, 0x89, 0x44, 0x24,
      0x08, 0xff, 0x15, 0x3d, 0x1e, 0x00, 0x00, 0x48, 0x8b, 0x54, 0x24, 0x08,
      0x48, 0x89, 0x44, 0x24, 0x08, 0xc7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48,
      0x03, 0x54, 0x24, 0x08, 0x48, 0x89, 0xd0, 0x48, 0x83, 0xc4, 0x18, 0xc3,
      0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x7c, 0x24, 0x10, 0xff, 0x15, 0x11,
      0x1e, 0x00, 0x00, 0x8b, 0x10, 0x48, 0x89, 0x44, 0x24, 0x08, 0x8b, 0x40,
      0x04, 0x01, 0xd0, 0x74, 0x07, 0x48, 0x8b, 0x4c, 0x24, 0x08, 0x03, 0x01,
      0x48, 0x83, 0xc4, 0x18, 0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x44, 0x24, 0x10, 0x48, 0x89, 0x06,
      0x8d, 0x4f, 0x09, 0x89, 0x4c, 0x24, 0x08, 0xc7, 0x46, 0x08, 0x00, 0x00,
      0x00, 0x00, 0x8b, 0x44, 0x24, 0x08, 0x01, 0xc8, 0x48, 0x83, 0xc4, 0x18,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x18, 0x8d, 0x4f, 0x09, 0x89, 0x4c, 0x24, 0x08, 0xc7,
      0x44, 0x94, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x08, 0x01,
      0xc8, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x66, 0x90, 0x48, 0x83, 0xec, 0x18,
      0xf3, 0x0f, 0x58, 0xc1, 0xf3, 0x0f, 0x11, 0x44, 0x24, 0x08, 0xf3, 0x0f,
      0x59, 0xc0, 0x0f, 0x2e, 0xc1, 0x7a, 0x06, 0xf3, 0x0f, 0x58, 0x44, 0x24,
      0x08, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x18,
      0xff, 0x15, 0x66, 0x1d, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x08, 0x48,
      0x85, 0xc0, 0x74, 0x05, 0x48, 0x03, 0x44, 0x24, 0x08, 0x48, 0x83, 0xc4,
      0x18, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "g"},
                                                       {0x401010, "h"},
                                                       {0x401020, "stored"},
                                                       {0x401050, "changed"},
                                                       {0x401080, "again"},
                                                       {0x4010b0, "number"},
                                                       {0x4010d0, "wide"},
                                                       {0x4010f0, "given"},
                                                       {0x401120, "saved"},
                                                       {0x401150, "both"},
                                                       {0x401170, "tested"},
                                                       {0x4011b0, "old"},
                                                       {0x4011e0, "taken"},
                                                       {0x401210, "lent"},
                                                       {0x401240, "indexed"},
                                                       {0x401260, "fl"},
                                                       {0x401290, "carried"}});
  const auto Has = [&](const char *Name, const char *Line) {
    return functionText(Text, Name).find(Line) != std::string::npos;
  };
  // A call's result stored in a slot by the next statement, and read from
  // then on, is the assignment the source wrote: the test and the call
  // after it read the slot, as the code does.
  EXPECT_TRUE(Has("stored", "    var_4 = g(var_14);\n"
                            "    if (var_4 != 0) {\n"
                            "        h(var_4);\n    }\n"
                            "    return var_4;\n"))
      << Text;
  EXPECT_FALSE(Has("stored", "v1")) << Text;
  // So may a store through a pointer, where the function stored such an
  // address or computes with one: a store into the frame at a place
  // counted from a register may be to the slot itself.
  EXPECT_TRUE(Has("lent", "    *(uint64_t *)rsi = &local_8;\n"
                          "    local_10 = rdi + 9;\n"
                          "    *(uint32_t *)(rsi + 8) = 0;\n"
                          "    return local_10 + (rdi + 9);\n"))
      << Text;
  EXPECT_TRUE(Has(
      "indexed", "    local_10 = rdi + 9;\n"
                 "    *(uint32_t *)((uint64_t)&local_18 + rdx * 4 + 0xc) = 0;\n"
                 "    return local_10 + (rdi + 9);\n"))
      << Text;
  // A floating value keeps its own name: the slot is declared a whole
  // number, and is read as one.
  EXPECT_TRUE(Has("fl", "    *(float *)&local_10 = v1;\n"
                        "    float v2 = v1 * v1;\n"))
      << Text;
  // A result a register carries on to a later block keeps its name too.
  EXPECT_TRUE(Has("carried", "    uint64_t v1 = unused();\n"
                             "    local_10 = v1;\n"
                             "    rax = v1;\n"))
      << Text;
  // What is read through such a result before memory changes, and used
  // after, is read through the slot too: the slot holds the result as
  // soon as the assignment is written.
  EXPECT_TRUE(Has("saved", "    local_10 = unused();\n"
                           "    uint32_t v1 = *(uint32_t *)local_10;\n"
                           "    *(uint32_t *)local_10 = 0;\n"
                           "    return v1 + *(uint32_t *)(local_10 + 4);\n"))
      << Text;
  // What the slot held is read between the call and the store, and used
  // after both: the text reads it before it writes the store, so the call
  // is no assignment to the slot.
  EXPECT_TRUE(Has("old", "    local_10 = (uint32_t *)(rdi + 5);\n"
                         "    uint64_t v1 = unused();\n"
                         "    uint64_t v2 = local_10;\n"
                         "    local_10 = (uint32_t *)v1;\n"))
      << Text;
  // Nor is it where the function made a value of an address of its frame
  // and something is read through a pointer between the two: the pointer
  // may be to the slot.
  EXPECT_TRUE(Has("taken", "    uint64_t v1 = unused(&local_8);\n"
                           "    uint32_t v2 = *(uint32_t *)v1;\n"
                           "    local_10 = (void *)v1;\n"
                           "    uint32_t v3 = v2 + *(uint32_t *)(v1 + 4);\n"))
      << Text;
  // A result the function reads more of than it stores keeps its name: the
  // slot holds only its low half.
  EXPECT_TRUE(Has("both", "    uint64_t v1 = unused();\n"
                          "    local_10 = (uint32_t)v1;\n"
                          "    return (uint32_t)(v1 >> 0x20) + local_10;\n"))
      << Text;
  // A call written in the block's test is written after the rest of the
  // block. Where it is passed an address of the frame it may change any
  // slot, so its own arguments are read as the values they are.
  EXPECT_TRUE(Has("tested", "    uint64_t v1 = unused();\n"
                            "    local_10 = v1;\n"
                            "    if ((uint32_t)unused(v1, &local_8) != 0) {\n"
                            "        local_10 = 0;\n"
                            "    }\n"
                            "    return local_10;\n"))
      << Text;
  // A result read before it is stored keeps its name, and the slot is read
  // once it holds the result.
  EXPECT_TRUE(Has("again", "    uint64_t v1 = g(rdi);\n"
                           "    h((uint32_t)v1);\n"
                           "    local_c = (uint32_t)v1;\n"
                           "    return local_c;\n"))
      << Text;
  // A slot stored to again no longer holds the first value, which is
  // read as itself from there on. A store through a pointer changes no
  // slot of a function that makes a value of no address of its frame.
  EXPECT_TRUE(Has("changed", "    local_14 = rdi + 5;\n"
                             "    local_14 = 3;\n"
                             "    local_10 = rdi + 9;\n"
                             "    *rsi = 0;\n"
                             "    return rdi + 5 + 3 + "
                             "(local_10 + local_10);\n"))
      << Text;
  // One that passes such an address on may have any slot changed by the
  // call: the value is read as itself after it.
  EXPECT_TRUE(Has("given", "    local_10 = rdi + 9;\n"
                           "    h(&local_c);\n"
                           "    return local_10 + (rdi + 9);\n"))
      << Text;
  // A number is itself wherever it stands.
  EXPECT_TRUE(Has("number", "    local_c = 7;\n    return rdi + 7;\n")) << Text;
  // A slot read at other widths than it is stored at is not one variable
  // of the stored width.
  EXPECT_TRUE(Has("wide", "    uint64_t v1 = g(rdi);\n"
                          "    *(uint64_t *)&local_10 = v1;\n"))
      << Text;
}

// Functions no call of the image leads to, at 0x401000:
//
//   valued: mov $7, %eax; ret
//   open:   test %edi, %edi; je 1f; call valued; 1: ret
//   mixed:  test %edi, %edi; je 1f; mov $5, %eax; 1: ret
//   hands:  add $1, %edi; call valued; ret
TEST(FastDecompile, AWayOutThatLeavesTheResultAloneReturnsNothing) {
  static constexpr uint8_t Code[] = {
      0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05, 0xe8, 0xe7, 0xff, 0xff,
      0xff, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05,
      0xb8, 0x05, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x83, 0xc7, 0x01, 0xe8, 0xc8, 0xff, 0xff, 0xff, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "valued"},
                                                       {0x401010, "open"},
                                                       {0x401020, "mixed"},
                                                       {0x401030, "hands"}});
  // One way out leaves the result register as the caller had it and no
  // way out puts a value of the function's own there: what a callee left
  // on the other way is no result, whoever may call the function.
  EXPECT_NE(Text.find("void open(uint32_t rdi)\n{\n"
                      "    if (rdi != 0) {\n        valued();\n    }\n}"),
            std::string::npos)
      << Text;
  // A value of its own on one way out is a result, though another way
  // leaves the register alone.
  EXPECT_NE(functionText(Text, "mixed").find("return 5;"), std::string::npos)
      << Text;
  EXPECT_EQ(functionText(Text, "mixed").find("void mixed"), std::string::npos)
      << Text;
  // And a function that hands back what a callee returns on every way out
  // may be read by a caller the image does not show.
  EXPECT_EQ(functionText(Text, "hands").find("void hands"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "hands").find("return"), std::string::npos)
      << Text;
}

TEST(FastDecompile, OnlyVisibleLeavesCanKeepAnUntouchedScalarResultAlone) {
  auto Image = fixtureImage();
  const va_t Entry = 0x404000;
  const uint8_t Return[] = {0xc3};
  fasttest::mapBytes(Image, ".leaf", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Return), std::end(Return));
  auto Listed = fixtureFunctions();
  Listed.emplace_back(Entry, "identity");
  auto Private = fast::fastDecompileIndependentFunction(Image, Listed, Entry);
  ASSERT_TRUE(bool(Private)) << llvm::toString(Private.takeError());
  EXPECT_FALSE(Private->has_value());
  Image.Exports.push_back({"identity", 0, Entry, false});
  auto Public = fast::fastDecompileIndependentFunction(Image, Listed, Entry);
  ASSERT_TRUE(bool(Public)) << llvm::toString(Public.takeError());
  ASSERT_TRUE(Public->has_value());
  fast::FastDecompileOutput Whole;
  auto Error = fast::fastDecompileFunctions(Image, Listed, Whole);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  EXPECT_EQ(Whole.Functions.back().Text, (**Public).Text);
  EXPECT_EQ(Whole.Functions.back().Instructions, (**Public).Instructions);
}

TEST(FastDecompile, RepeatedViewsKeepExportVisibilityByAddress) {
  auto Image = fixtureImage();
  const va_t Leaf = 0x404000;
  const uint8_t Returns[] = {0xc3, 0xc3, 0xc3};
  fasttest::mapBytes(Image, ".leaves", Leaf,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Returns), std::end(Returns));
  auto Listed = fixtureFunctions();
  Listed.emplace_back(Leaf + 2, "offered");
  Listed.emplace_back(Leaf, "local");
  Listed.emplace_back(Leaf + 1, "shared");
  Image.Exports.push_back({"only_here", 0, Leaf + 1, true});
  Image.Exports.push_back({"offered", 0, Leaf + 2, false});
  Image.Exports.push_back({"local", 0, Leaf, true});
  Image.Exports.push_back({"", 7, Leaf + 1, false});
  Image.Exports.push_back({"alias", 0, Leaf + 2, true});
  // An export of the same name at another address does not expose local.
  Image.Exports.push_back({"local", 0, Leaf + 3, false});
  const fast::FastViewReader Reader(Image, Listed);
  for (va_t Entry : {Leaf, Leaf + 1, Leaf + 2, Leaf + 1, Leaf}) {
    auto Page = Reader.read(Entry);
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    ASSERT_EQ(Page->has_value(), Entry != Leaf);
    if (*Page) {
      EXPECT_EQ((**Page).Entry, Entry);
      EXPECT_TRUE((**Page).LeftOut.empty());
    }
  }
}

TEST(FastDecompile, ReadsAJumpTableAsFarAsItsGuardAllows) {
  const std::string Function =
      functionText(decompile(fixtureImage()), "classify");
  // The guard lets indices 0 to 3 through: four cases, each read from the
  // table, and the path around the table.
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "case 2:", "case 3:"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Function;
  EXPECT_EQ(Function.find("case 4:"), std::string::npos) << Function;
  for (const char *Result : {"return 0xa;", "return 0x14;", "return 0x1e;",
                             "return 0x28;", "return 0;"})
    EXPECT_NE(Function.find(Result), std::string::npos) << Function;
}

// An open destination remains in the listing with no invented case or call.
void expectOpenJump(const std::string &Text) {
  EXPECT_NE(Text.find("Partial listing."), std::string::npos) << Text;
  EXPECT_NE(Text.find("goto *"), std::string::npos) << Text;
  EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("case "), std::string::npos) << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;
}

TEST(FastDecompile, KeepsTheJumpWithoutGuessingAnUnguardedTable) {
  fast::FastDecompileStats Stats;
  const auto Image = fixtureImage();
  const std::string Text = decompile(Image, &Stats);
  const auto Open = functionText(Text, "unguarded");
  expectOpenJump(Open);
  EXPECT_NE(Open.find("0x40107e (no guard bounds the index of its jump table)"),
            std::string::npos)
      << Open;
  EXPECT_EQ(Stats.Functions, 21u);
  EXPECT_EQ(Stats.LeftOut, 0u);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(
      static_cast<bool>(fast::fastWalk(Image, fixtureFunctions(), OS)));
  OS.flush();
  EXPECT_NE(Walk.find("X 401070 the computed jump at 0x40107E: no guard bounds "
                      "the index of its jump table"),
            std::string::npos)
      << Walk;
}

// An image at 0x401000 of functions whose results index jump tables that
// no guard bounds, as a compiler that knows what a callee returns writes
// them; each picks function calls the function named, keeps the low word
// of its result, and jumps through a table of offsets from the table,
// whose cases return a number of their own:
//
//   kind:          returns 0 below 10, 1 below 20 and 2 otherwise
//   kind_of_kind:  jmp kind
//   open_kind:     returns its argument where it is not zero, else 1
//   loops:         returns 2 where its argument is zero, else what it
//                  returns for one less
//   big:           returns 0x101
//   picks:         by kind, three cases
//   picks_through: by kind_of_kind, three cases
//   picks_open:    by open_kind, two cases
//   picks_loops:   by loops, three cases
//   picks_low:     by the low byte of what big returns, two cases
//   picks_joined:  by 1 where its argument is not zero and 0 where it is,
//                  without a call, two cases
//
// with the tables at 0x402000, in memory that is only read.
constexpr uint8_t SourcesCode[] = {
    0x83, 0xff, 0x0a, 0x7c, 0x0b, 0x83, 0xff, 0x14, 0x7c, 0x09, 0xb8, 0x02,
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00,
    0xc3, 0xeb, 0xe5, 0x85, 0xff, 0x74, 0x03, 0x89, 0xf8, 0xc3, 0xb8, 0x01,
    0x00, 0x00, 0x00, 0xc3, 0x85, 0xff, 0x74, 0x08, 0xff, 0xcf, 0xe8, 0xf5,
    0xff, 0xff, 0xff, 0xc3, 0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x01,
    0x01, 0x00, 0x00, 0xc3, 0x53, 0xe8, 0xba, 0xff, 0xff, 0xff, 0x89, 0xc0,
    0x48, 0x8d, 0x0d, 0xb1, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x14, 0x81, 0x48,
    0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8,
    0x14, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8, 0x1e, 0x00, 0x00, 0x00, 0x5b,
    0xc3, 0x53, 0xe8, 0xa6, 0xff, 0xff, 0xff, 0x89, 0xc0, 0x48, 0x8d, 0x0d,
    0x90, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x14, 0x81, 0x48, 0x01, 0xca, 0xff,
    0xe2, 0xb8, 0x0b, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8, 0x15, 0x00, 0x00,
    0x00, 0x5b, 0xc3, 0xb8, 0x1f, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x53, 0xe8,
    0x7b, 0xff, 0xff, 0xff, 0x89, 0xc0, 0x48, 0x8d, 0x0d, 0x6f, 0x0f, 0x00,
    0x00, 0x48, 0x63, 0x14, 0x81, 0x48, 0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0c,
    0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8, 0x16, 0x00, 0x00, 0x00, 0x5b, 0xc3,
    0x53, 0xe8, 0x62, 0xff, 0xff, 0xff, 0x89, 0xc0, 0x48, 0x8d, 0x0d, 0x51,
    0x0f, 0x00, 0x00, 0x48, 0x63, 0x14, 0x81, 0x48, 0x01, 0xca, 0xff, 0xe2,
    0xb8, 0x0d, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8, 0x17, 0x00, 0x00, 0x00,
    0x5b, 0xc3, 0xb8, 0x21, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x53, 0xe8, 0x47,
    0xff, 0xff, 0xff, 0x0f, 0xb6, 0xc0, 0x48, 0x8d, 0x0d, 0x2f, 0x0f, 0x00,
    0x00, 0x48, 0x63, 0x14, 0x81, 0x48, 0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0e,
    0x00, 0x00, 0x00, 0x5b, 0xc3, 0xb8, 0x18, 0x00, 0x00, 0x00, 0x5b, 0xc3,
    0x85, 0xff, 0x74, 0x07, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xeb, 0x02, 0x31,
    0xc0, 0x48, 0x8d, 0x0d, 0x0c, 0x0f, 0x00, 0x00, 0x48, 0x63, 0x14, 0x81,
    0x48, 0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0f, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0x19, 0x00, 0x00, 0x00, 0xc3,
};
constexpr uint8_t SourcesTables[] = {
    0x58, 0xf0, 0xff, 0xff, 0x5f, 0xf0, 0xff, 0xff, 0x66, 0xf0, 0xff, 0xff,
    0x79, 0xf0, 0xff, 0xff, 0x80, 0xf0, 0xff, 0xff, 0x87, 0xf0, 0xff, 0xff,
    0x9a, 0xf0, 0xff, 0xff, 0xa1, 0xf0, 0xff, 0xff, 0xb8, 0xf0, 0xff, 0xff,
    0xbf, 0xf0, 0xff, 0xff, 0xc6, 0xf0, 0xff, 0xff, 0xda, 0xf0, 0xff, 0xff,
    0xe1, 0xf0, 0xff, 0xff, 0xfd, 0xf0, 0xff, 0xff, 0x03, 0xf1, 0xff, 0xff,
};

BinaryImage sourcesImage(llvm::ArrayRef<uint8_t> Code) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(SourcesTables), std::end(SourcesTables));
  return Image;
}

std::string decompileSources() {
  const BinaryImage Image = sourcesImage(SourcesCode);
  return fasttest::decompile(Image, {{0x401000, "kind"},
                                     {0x401019, "kind_of_kind"},
                                     {0x40101b, "open_kind"},
                                     {0x401028, "loops"},
                                     {0x40103a, "big"},
                                     {0x401040, "picks"},
                                     {0x40106d, "picks_through"},
                                     {0x40109a, "picks_open"},
                                     {0x4010c0, "picks_loops"},
                                     {0x4010ed, "picks_low"},
                                     {0x401114, "picks_joined"}});
}

// A table no guard bounds is read where every value its index is carried
// from is a constant, or what a function returns that returns only
// constants, or what such functions return: as many entries as the
// largest of them allows.
TEST(FastDecompile, ReadsATableByWhatACalleeReturns) {
  const std::string Text = decompileSources();
  for (const char *Name : {"picks", "picks_through"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
    for (const char *Case : {"case 0:", "case 1:", "case 2:"})
      EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                        << Function;
    EXPECT_EQ(Function.find("case 3:"), std::string::npos) << Function;
  }
  const std::string Joined = functionText(Text, "picks_joined");
  EXPECT_NE(Joined.find("0xf;"), std::string::npos) << Joined;
  EXPECT_NE(Joined.find("0x19;"), std::string::npos) << Joined;
}

TEST(FastDecompile,
     FollowsSharedForwardResultSourcesAndRejectsMutualRecursion) {
  // picks uses the result of kind to index its three-entry table. Both
  // arms of kind tail-call wrappers, and both wrappers return the same leaf.
  const uint8_t Callees[] = {
      0x85, 0xff, 0x74, 0x02,         // kind: test edi, edi; je alternate
      0xeb, 0x02,                     // jmp right
      0xeb, 0x04,                     // alternate: jmp left
      0xeb, 0x06, 0x90, 0x90,         // right: jmp leaf
      0xeb, 0x02, 0x90, 0x90,         // left: jmp leaf
      0xb8, 2,    0,    0,    0, 0xc3 // leaf: mov eax, 2; ret
  };
  std::vector<uint8_t> Code(std::begin(SourcesCode), std::end(SourcesCode));
  llvm::copy(Callees, Code.begin());
  const auto Render = [&] {
    return fasttest::decompile(sourcesImage(Code), {{0x401000, "kind"},
                                                    {0x401008, "right"},
                                                    {0x40100c, "left"},
                                                    {0x401010, "leaf"},
                                                    {0x401040, "picks"}});
  };
  const std::string Known = functionText(Render(), "picks");
  EXPECT_NE(Known.find("case 2:"), std::string::npos) << Known;
  // Make right jump back to kind. The independent leaf still has a bound,
  // but it can no longer prove one for both ways out of kind.
  Code[9] = 0xf6;
  const std::string Recursive = Render();
  EXPECT_NE(Recursive.find("no guard bounds the index of its jump table"),
            std::string::npos)
      << Recursive;
  expectOpenJump(functionText(Recursive, "picks"));
}

// What a callee returns bounds nothing where it may return what it was
// passed, or what it returns itself, which only it would bound; nor where
// a value too large for the byte the caller keeps of it would change.
TEST(FastDecompile, LeavesOutATableByWhatACalleeMayReturnAnything) {
  const std::string Text = decompileSources();
  for (const auto &[Name, At] :
       {std::pair<const char *, const char *>{"picks_open", "0x4010b0"},
        {"picks_loops", "0x4010d6"},
        {"picks_low", "0x401104"}}) {
    const auto Open = functionText(Text, Name);
    expectOpenJump(Open);
    EXPECT_NE(Open.find(std::string(At) +
                        " (no guard bounds the index of its jump table)"),
              std::string::npos)
        << Open;
  }
  for (const char *Name : {"picks", "picks_through", "picks_joined"})
    EXPECT_EQ(Text.find(std::string("// ") + Name + " at "), std::string::npos)
        << Name << "\n"
        << Text;
}

// An image at 0x401000 of stores that SSE wants aligned to sixteen bytes,
// each then ret, with sixteen bytes of data at 0x402008 and 0x402010:
//
//   f_aligned:  movaps %xmm0, 0x402010
//   f_odd:      movaps %xmm0, 0x402008
//   f_pointer:  movaps %xmm0, (%rdi)
//   f_scaled:   lea 0x402010, %rax; shl $4, %rsi; movaps %xmm0, (%rax,%rsi)
//   f_scaled4:  the same with shl $2
//   f_frame:    sub $24, %rsp; movaps %xmm0, (%rsp); add $24, %rsp
//   f_segment:  movaps %xmm0, %fs:0x10
constexpr uint8_t AlignCode[] = {
    0x0f, 0x29, 0x05, 0x09, 0x10, 0x00, 0x00, 0xc3, 0x0f, 0x29, 0x05,
    0xf9, 0x0f, 0x00, 0x00, 0xc3, 0x0f, 0x29, 0x07, 0xc3, 0x48, 0x8d,
    0x05, 0xf5, 0x0f, 0x00, 0x00, 0x48, 0xc1, 0xe6, 0x04, 0x0f, 0x29,
    0x04, 0x30, 0xc3, 0x48, 0x8d, 0x05, 0xe5, 0x0f, 0x00, 0x00, 0x48,
    0xc1, 0xe6, 0x02, 0x0f, 0x29, 0x04, 0x30, 0xc3, 0x48, 0x83, 0xec,
    0x18, 0x0f, 0x29, 0x04, 0x24, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x64,
    0x0f, 0x29, 0x04, 0x25, 0x10, 0x00, 0x00, 0x00, 0xc3,
};

std::string decompileAligned() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(AlignCode), std::end(AlignCode));
  static constexpr uint8_t Data[32] = {};
  fasttest::mapBytes(Image, ".data", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  return fasttest::decompile(Image, {{0x401000, "f_aligned"},
                                     {0x401008, "f_odd"},
                                     {0x401010, "f_pointer"},
                                     {0x401014, "f_scaled"},
                                     {0x401024, "f_scaled4"},
                                     {0x401034, "f_frame"},
                                     {0x401041, "f_segment"}});
}

// A check of alignment is nothing where the address's own low bits pass
// it: an address of the image, whose low bits are the same wherever it is
// loaded, one sixteen times an index past it, and one of the function's own
// frame, which starts where the convention aligns the stack pointer. It
// stays where they fail it, where they are not known, as of a pointer, and
// where a segment's base is added.
TEST(FastDecompile, LeavesOutACheckOfAlignmentTheAddressPasses) {
  const std::string Text = decompileAligned();
  for (const char *Name : {"f_aligned", "f_scaled", "f_frame"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_EQ(Function.find("__neverd_require_aligned"), std::string::npos)
        << Function;
  }
  for (const char *Name : {"f_odd", "f_pointer", "f_scaled4", "f_segment"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_NE(Function.find("__neverd_require_aligned("), std::string::npos)
        << Name << "\n"
        << Function;
  }
}

// An image at 0x401000 of stores to a frame that SSE wants aligned to
// sixteen bytes, each function sub $32, %rsp first and add $32, %rsp; ret
// last, so that a caller that keeps the convention leaves the frame eight
// bytes off:
//
//   f_twice:    movaps %xmm0, (%rsp); movaps %xmm1, 16(%rsp)
//   f_apart:    movaps %xmm0, (%rsp); movaps %xmm1, 8(%rsp)
//   f_later:    movaps %xmm0, (%rsp); test %edi, %edi; je 1f;
//               movaps %xmm1, 16(%rsp); 1:
//   f_branches: test %edi, %edi; je 2f; movaps %xmm0, (%rsp); jmp 3f;
//               2: movaps %xmm1, 16(%rsp); 3:
//
// and two others, whose frame lies four bytes off the others' and which does
// not return:
//
//   f_wide:     sub $36, %rsp; movaps %xmm0, (%rsp); movaps %xmm1, 16(%rsp);
//               add $36, %rsp; ret
//   f_start:    sub $32, %rsp; movaps %xmm0, (%rsp); 4: jmp 4b
constexpr uint8_t ResidueCode[] = {
    0x48, 0x83, 0xec, 0x20, 0x0f, 0x29, 0x04, 0x24, 0x0f, 0x29, 0x4c,
    0x24, 0x10, 0x48, 0x83, 0xc4, 0x20, 0xc3, 0x48, 0x83, 0xec, 0x20,
    0x0f, 0x29, 0x04, 0x24, 0x0f, 0x29, 0x4c, 0x24, 0x08, 0x48, 0x83,
    0xc4, 0x20, 0xc3, 0x48, 0x83, 0xec, 0x20, 0x0f, 0x29, 0x04, 0x24,
    0x85, 0xff, 0x74, 0x05, 0x0f, 0x29, 0x4c, 0x24, 0x10, 0x48, 0x83,
    0xc4, 0x20, 0xc3, 0x48, 0x83, 0xec, 0x20, 0x85, 0xff, 0x74, 0x06,
    0x0f, 0x29, 0x04, 0x24, 0xeb, 0x05, 0x0f, 0x29, 0x4c, 0x24, 0x10,
    0x48, 0x83, 0xc4, 0x20, 0xc3, 0x48, 0x83, 0xec, 0x24, 0x0f, 0x29,
    0x04, 0x24, 0x0f, 0x29, 0x4c, 0x24, 0x10, 0x48, 0x83, 0xc4, 0x24,
    0xc3, 0x48, 0x83, 0xec, 0x20, 0x0f, 0x29, 0x04, 0x24, 0xeb, 0xfe,
};

std::string decompileResidues(va_t Entry) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ResidueCode), std::end(ResidueCode));
  return fasttest::decompile(Image, {{0x401000, "f_twice"},
                                     {0x401012, "f_apart"},
                                     {0x401024, "f_later"},
                                     {0x40103a, "f_branches"},
                                     {0x401052, "f_wide"},
                                     {0x401064, "f_start"}});
}

size_t occurrences(const std::string &Text, const std::string &Part) {
  size_t Count = 0;
  for (size_t At = Text.find(Part); At != std::string::npos;
       At = Text.find(Part, At + Part.size()))
    ++Count;
  return Count;
}

// A check of a frame address that the convention has fail stays: the
// function is entered in another way. Where it passed, it says what the
// stack pointer the function started with is modulo the alignment, on every
// path past it: a later check of a frame address that every path reaches
// past it is then decided by the two addresses' difference. It is nothing
// where the difference passes, and stays where it fails, as it then must;
// checks on two ways that neither reaches past the other each stay.
TEST(FastDecompile, LeavesOutACheckOfAFrameAddressAnEarlierCheckDecides) {
  const std::string Text = decompileResidues(/*Entry=*/0);
  const std::string Check = "__neverd_require_aligned(";
  EXPECT_EQ(occurrences(functionText(Text, "f_twice"), Check), 1u)
      << functionText(Text, "f_twice");
  EXPECT_EQ(occurrences(functionText(Text, "f_apart"), Check), 2u)
      << functionText(Text, "f_apart");
  EXPECT_EQ(occurrences(functionText(Text, "f_later"), Check), 1u)
      << functionText(Text, "f_later");
  EXPECT_EQ(occurrences(functionText(Text, "f_branches"), Check), 2u)
      << functionText(Text, "f_branches");
  EXPECT_EQ(occurrences(functionText(Text, "f_wide"), Check), 1u)
      << functionText(Text, "f_wide");
  EXPECT_EQ(occurrences(functionText(Text, "f_start"), Check), 1u)
      << functionText(Text, "f_start");
}

// The kernel starts a program on a boundary of sixteen bytes, where the same
// frame is aligned, and leaves no return address: code at the entry point
// that returns was called.
TEST(FastDecompile, TakesTheEntryPointsStackFromHowItIsEntered) {
  const std::string Check = "__neverd_require_aligned(";
  const std::string Started =
      functionText(decompileResidues(/*Entry=*/0x401064), "f_start");
  EXPECT_NE(Started.find("f_start("), std::string::npos) << Started;
  EXPECT_EQ(occurrences(Started, Check), 0u) << Started;
  const std::string Called =
      functionText(decompileResidues(/*Entry=*/0x401000), "f_twice");
  EXPECT_EQ(occurrences(Called, Check), 1u) << Called;
}

// An image at 0x401000 of flags that a later block reads, or not:
//
//   f_one:   add %esi, %edi; mov %edi, %eax; ret
//   f_two:   add %esi, %edi; jmp 1f; 1: mov %edi, %eax; ret
//   f_order: cmp %esi, %edi; je 2f; jl 3f; mov $1, %eax; ret;
//            2: xor %eax, %eax; ret; 3: mov $-1, %eax; ret
//   f_carry: clc; 4: mov (%rsi), %rax; adc (%rdx), %rax; mov %rax, (%rdi);
//            lea 8(%rsi), %rsi; lea 8(%rdx), %rdx; lea 8(%rdi), %rdi;
//            dec %ecx; jnz 4b; mov %rdi, %rax; ret
constexpr uint8_t FlagCode[] = {
    0x01, 0xf7, 0x89, 0xf8, 0xc3, 0x01, 0xf7, 0xeb, 0x00, 0x89, 0xf8,
    0xc3, 0x39, 0xf7, 0x74, 0x08, 0x7c, 0x09, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0xc3, 0x31, 0xc0, 0xc3, 0xb8, 0xff, 0xff, 0xff, 0xff, 0xc3,
    0xf8, 0x48, 0x8b, 0x06, 0x48, 0x13, 0x02, 0x48, 0x89, 0x07, 0x48,
    0x8d, 0x76, 0x08, 0x48, 0x8d, 0x52, 0x08, 0x48, 0x8d, 0x7f, 0x08,
    0xff, 0xc9, 0x75, 0xe7, 0x48, 0x89, 0xf8, 0xc3,
};

std::string
decompileFlags(const std::vector<std::pair<va_t, std::string>> &Functions,
               fast::FastDecompileStats *Stats = nullptr) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FlagCode), std::end(FlagCode));
  return fasttest::decompile(Image, Functions, Stats);
}

// A flag is evaluated only where something may read it. The flags a
// return leaves are not, since a caller reads each flag as the call left
// it, and neither are those of a block whose way on writes each again
// before it reads it, or returns: the addition of f_two leaves as many
// operations unevaluated before its jump as the one of f_one does before
// its return, the jump itself evaluated.
TEST(FastDecompile, EvaluatesAFlagOnlyWhereSomethingMayReadIt) {
  fast::FastDecompileStats One, Two;
  decompileFlags({{0x401000, "f_one"}}, &One);
  decompileFlags({{0x401005, "f_two"}}, &Two);
  ASSERT_EQ(One.Functions, 1u);
  ASSERT_EQ(One.LeftOut, 0u);
  ASSERT_EQ(Two.Functions, 1u);
  ASSERT_EQ(Two.LeftOut, 0u);
  EXPECT_LT(One.Evaluated, One.Operations);
  EXPECT_LT(One.Operations, Two.Operations);
  EXPECT_EQ(Two.Operations - Two.Evaluated, One.Operations - One.Evaluated);
}

// Every addition contributes to the value but leaves its flags dead.
// Reusing the same walk for a short function must count only its own ops.
TEST(FastDecompile, CountsEachOperationOnceAcrossChunksAndFunctions) {
  const auto Run = [](unsigned Adds, fast::FastDecompileStats &Stats) {
    std::vector<uint8_t> Bytes = {0xb8, 5, 0, 0, 0}; // mov $5, %eax
    for (unsigned I = 0; I < Adds; ++I)
      Bytes.insert(Bytes.end(), {0x83, 0xc0, 1}); // add $1, %eax
    Bytes.push_back(0xc3);
    const va_t Next = 0x401000 + Bytes.size();
    Bytes.insert(Bytes.end(), {0xb8, 9, 0, 0, 0, 0xc3}); // mov $9, %eax; ret
    return fasttest::decompile(sysvCaller(Bytes, "puts"),
                               {{0x401000, "sum"}, {Next, "nine"}}, &Stats);
  };
  constexpr unsigned Adds = 512;
  fast::FastDecompileStats Zero, One, Many;
  Run(0, Zero);
  Run(1, One);
  const auto Text = Run(Adds, Many);
  ASSERT_EQ(Many.LeftOut, 0u) << Text;
  ASSERT_GT(Many.Operations, fast::limits::kWalkChunkOperations);
  EXPECT_EQ(Many.Instructions, Adds + 4);
  EXPECT_EQ(Many.Operations - Zero.Operations,
            Adds * (One.Operations - Zero.Operations));
  EXPECT_EQ(Many.Evaluated - Zero.Evaluated,
            Adds * (One.Evaluated - Zero.Evaluated));
  EXPECT_NE(functionText(Text, "sum").find("return 0x205;"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "nine").find("return 9;"), std::string::npos)
      << Text;
}

TEST(FastDecompile, ConditionalSignedOrderRequiresPairedFlags) {
  fast::ValueGraph V;
  const auto X = V.entry(1, 0, 8), Y = V.entry(2, 0, 8);
  const auto Z = V.entry(3, 0, 8);
  const auto Guard = V.operation(NdOp::INT_LESS, 1, Z, X);
  const auto Diff = V.operation(NdOp::INT_SUB, 8, X, Y);
  const auto Sign = V.operation(NdOp::INT_SLESS, 1, Diff, V.constant(0, 8));
  const auto Overflow = V.operation(NdOp::INT_SBOR, 1, X, Y);
  for (bool N : {false, true})
    for (bool O : {false, true}) {
      const auto S =
          V.operation(NdOp::SELECT, 1, Guard, Sign, V.constant(N, 1));
      const auto B =
          V.operation(NdOp::SELECT, 1, Guard, Overflow, V.constant(O, 1));
      for (bool Equal : {false, true}) {
        const auto Op = Equal ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL;
        const auto Order = Equal ? V.operation(NdOp::INT_SLESSEQUAL, 1, Y, X)
                                 : V.operation(NdOp::INT_SLESS, 1, X, Y);
        const auto Expected = V.operation(NdOp::SELECT, 1, Guard, Order,
                                          V.constant((N == O) == Equal, 1));
        EXPECT_EQ(V.operation(Op, 1, S, B), Expected);
        EXPECT_EQ(V.operation(Op, 1, B, S), Expected);
      }
    }
  const auto S = V.operation(NdOp::BOOL_AND, 1, Guard, Sign);
  const auto OtherGuard = V.operation(NdOp::INT_LESS, 1, X, Z);
  const auto OtherOverflow = V.operation(NdOp::INT_SBOR, 1, X, Z);
  for (auto B : {V.operation(NdOp::BOOL_AND, 1, OtherGuard, Overflow),
                 V.operation(NdOp::BOOL_OR, 1, Guard, Overflow),
                 V.operation(NdOp::BOOL_AND, 1, Guard, OtherOverflow)})
    EXPECT_TRUE(V.isOperation(V.operation(NdOp::INT_NOTEQUAL, 1, S, B),
                              NdOp::INT_NOTEQUAL));
}

TEST(FastDecompile, ImmediateCarryUsesTheMachineWidth) {
  fast::ValueGraph V;
  for (unsigned Size : {1u, 2u, 4u, 8u}) {
    const auto X = V.entry(Size, 0, Size);
    const auto K = V.constant(0x70, Size);
    const auto Threshold = V.constant(~uint64_t(0x6f), Size);
    const auto Expected = V.operation(NdOp::INT_LESSEQUAL, 1, Threshold, X);
    EXPECT_EQ(V.operation(NdOp::INT_CARRY, 1, X, K), Expected);
    EXPECT_EQ(V.operation(NdOp::INT_CARRY, 1, K, X), Expected);
    EXPECT_EQ(V.operation(NdOp::INT_CARRY, 1, V.constant(0, Size), X),
              V.constant(0, 1));
  }
  const auto Address = V.constant(0x70, 8, fast::ValueGraph::IsAddress);
  EXPECT_TRUE(
      V.isOperation(V.operation(NdOp::INT_CARRY, 1, V.entry(9, 0, 8), Address),
                    NdOp::INT_CARRY));
}

TEST(FastDecompile, DeepByteSlicesKeepTheUnexaminedOperand) {
  fast::ValueGraph Values;
  const auto Byte = Values.entry(1, 0, 1);
  const auto Word = Values.entry(2, 0, 4);
  const auto Prefix = Values.piece(Word, Byte, 1);
  auto V = Prefix;
  // Alternating writes leave byte zero unchanged and cannot replace
  // each other. Looking through the whole chain would exhaust the stack
  // on large straight-line functions.
  for (unsigned I = 0; I < fast::limits::kMaxByteSliceNodes; ++I)
    V = Values.piece(V, Byte, I % 2 ? 1 : 2);
  const auto Slice = Values.bytes(V, 0, 1);
  ASSERT_TRUE(Values.isOperation(Slice, NdOp::SUBBYTES));
  EXPECT_EQ(Values.node(Slice).A, Prefix);
  EXPECT_EQ(Values.constantBits(Values.node(Slice).B), 0u);
  EXPECT_EQ(Values.node(Slice).Size, 1u);
  EXPECT_EQ(Values.bytes(Prefix, 1, 1), Byte);
  EXPECT_EQ(Values.bytes(Slice, 0, 1), Slice);
}

TEST(FastDecompile, AnExactMaskSelectsOneHalfOfARotation) {
  fast::ValueGraph Values;
  for (unsigned Size : {2u, 4u, 8u}) {
    const auto X = Values.entry(1, 1, Size);
    const auto Y = Values.entry(1, 2, Size);
    const unsigned Bits = Size * 8;
    const uint64_t All = UINT64_MAX >> (64 - Bits);
    for (unsigned Up : {1u, Bits / 2, Bits - 1}) {
      const uint64_t Low = (uint64_t(1) << Up) - 1;
      const uint64_t High = All ^ Low;
      const auto Down = Values.constant(Bits - Up, Size);
      const auto Left =
          Values.operation(NdOp::INT_LEFT, Size, X, Values.constant(Up, Size));
      const auto Right = Values.operation(NdOp::INT_RIGHT, Size, X, Down);
      const auto Mask = [&](fast::Value A, fast::Value B, uint64_t M) {
        const auto Pair = Values.operation(NdOp::INT_OR, Size, A, B);
        return Values.operation(NdOp::INT_AND, Size, Pair,
                                Values.constant(M, Size));
      };
      EXPECT_EQ(Mask(Left, Right, High), Left);
      EXPECT_EQ(Mask(Right, Left, Low), Right);
      EXPECT_NE(Mask(Left, Right, High | 1), Left);
      EXPECT_NE(Mask(Right, Left, Low | (uint64_t(1) << (Bits - 1))), Right);
      const auto Other = Values.operation(NdOp::INT_RIGHT, Size, Y, Down);
      EXPECT_NE(Mask(Left, Other, High), Left);
      const auto Sign = Values.operation(NdOp::INT_ASHR, Size, X, Down);
      EXPECT_NE(Mask(Left, Sign, High), Left);
    }
  }
}

TEST(FastDecompile, FindsIncomingCellsBeforeAndAfterIndexGrowth) {
  fast::ValueGraph Values;
  const auto First = Values.entryOnFirstCellRead(5, 2, 8);
  const auto Other = Values.entryOnFirstCellRead(5, 3, 8);
  EXPECT_NE(First, Other);
  EXPECT_EQ(Values.entry(5, 2, 8), First);
  EXPECT_EQ(Values.entry(5, 3, 8), Other);
  EXPECT_NE(Values.entry(5, 2, 4), First);

  Values.clear();
  const auto Known = Values.entry(6, 1, 4);
  EXPECT_EQ(Values.entryOnFirstCellRead(6, 1, 4), Known);

  Values.clear();
  const auto Saved = Values.entryOnFirstCellRead(3, 8, 8);
  for (size_t I = 0; I < fast::limits::kInitialValueIndexSlots; ++I)
    Values.constant(I, 8);
  EXPECT_EQ(Values.entry(3, 8, 8), Saved);
  EXPECT_NE(Values.entry(4, 8, 8), Saved);
}

TEST(FastDecompile, KeepsValueNumbersAfterReleasingTheLookupTable) {
  fast::ValueGraph Values;
  const auto First = Values.entryOnFirstCellRead(3, 8, 8);
  const auto Word = Values.constant(42, 8);
  for (size_t I = 0; I < fast::limits::kInitialValueIndexSlots; ++I)
    Values.constant(I, 8);
  const size_t Count = Values.size();

  Values.releaseValueIndex();
  Values.releaseValueIndex();
  EXPECT_EQ(Values.constantBits(Word), 42u);
  EXPECT_EQ(Values.entry(3, 8, 8), First);
  EXPECT_EQ(Values.constant(42, 8), Word);
  EXPECT_EQ(Values.size(), Count);
  EXPECT_NE(Values.entry(3, 9, 8), First);

  Values.releaseValueIndex();
  Values.clear();
  EXPECT_EQ(Values.entryOnFirstCellRead(3, 8, 8), First);
  EXPECT_EQ(Values.entry(3, 8, 8), First);
}

TEST(FastDecompile, KeepsValueIdentitiesAcrossIndexGrowth) {
  fast::ValueGraph Values;
  constexpr uint64_t Base = 0x18000000;
  constexpr uint64_t Stride = 0x1000;
  constexpr size_t Count = fast::limits::kInitialValueIndexSlots + 1;
  Values.watch(Base, Base + (Count - 1) * Stride);
  std::vector<fast::Value> Addresses;
  for (size_t I = 0; I < Count; ++I) {
    const uint64_t Bits = Base + I * Stride;
    Addresses.push_back(Values.constant(Bits, 8, fast::ValueGraph::IsAddress));
  }
  ASSERT_EQ(Values.size(), Count + 1);
  for (size_t I = Count; I-- > 0;) {
    const uint64_t Bits = Base + I * Stride;
    EXPECT_EQ(Values.constant(Bits, 8, fast::ValueGraph::IsAddress),
              Addresses[I]);
    EXPECT_EQ(Values.constantBits(Addresses[I]), Bits);
  }
  EXPECT_EQ(Values.watched(), llvm::ArrayRef<fast::Value>(Addresses));
  EXPECT_NE(Values.constant(Base, 8), Addresses.front());
  EXPECT_NE(Values.constant(Base, 4, fast::ValueGraph::IsAddress),
            Addresses.front());
  EXPECT_NE(Values.stack(-8, 8, 1), Values.stack(-8, 8, 2));

  Values.clear();
  EXPECT_TRUE(Values.watched().empty());
  EXPECT_EQ(Values.size(), 1u);
  const auto First = Values.constant(Base, 8, fast::ValueGraph::IsAddress);
  EXPECT_NE(First, fast::NoValue);
  EXPECT_EQ(Values.size(), 2u);
  EXPECT_EQ(Values.watched().size(), 1u);
}

// What a block can be entered with in a cell as the block the function
// starts with left it: a block that gives the cell another value ends that,
// one that moves it by a number does not, and a loop with two ways in takes
// another trip where its order visits a block before one that leads back
// to it.
//
//   0x1000 E: jcc B    0x1004 A: (op)    0x1008 X: jcc Z    0x100c Y: jcc X
//   0x1010 W: ret      0x1014 Z: ret     0x1018 B: jmp Y
TEST(FastDecompile, FindsWhatTheFirstBlockLeftAroundALoopWithTwoWaysIn) {
  fast::ExploredFunction Function;
  Function.Entry = 0x1000;
  const std::pair<fast::Transfer, uint64_t> Shape[] = {
      {fast::Transfer::ConditionalJump, 0x1018},
      {fast::Transfer::None, 0},
      {fast::Transfer::ConditionalJump, 0x1014},
      {fast::Transfer::ConditionalJump, 0x1008},
      {fast::Transfer::Return, 0},
      {fast::Transfer::Return, 0},
      {fast::Transfer::Jump, 0x100c}};
  for (const auto &[Leaves, Target] : Shape) {
    auto &I = Function.Instructions.emplace_back();
    I.Address = Function.Entry + 4 * (Function.Instructions.size() - 1);
    I.Size = 4;
    I.Leaves = Leaves;
    I.Target = Target;
  }
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 7u);
  EXPECT_FALSE(Graph.Topological);
  const auto At = [&](unsigned Instruction) {
    for (uint32_t Id = 0; Id < Graph.Blocks.size(); ++Id)
      if (Graph.Blocks[Id].First == Instruction)
        return Id;
    return fast::NoBlock;
  };
  const uint32_t A = At(1), X = At(2), Y = At(3), W = At(4), Z = At(5),
                 B = At(6);
  ASSERT_NE(B, fast::NoBlock);
  // The way into the loop member the order visits first gives the cell
  // another value, and the other way in moves it: only a second trip
  // round the loop finds the first member, and the block only it leads
  // to, entered with what the first block left.
  const bool XFirst = Graph.Blocks[X].OrderIndex < Graph.Blocks[Y].OrderIndex;
  const uint32_t Gives = XFirst ? A : B, Moves = XFirst ? B : A,
                 After = XFirst ? Z : W;

  fast::RegisterModel Registers;
  Registers.CellCount = 2;
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  Body.Blocks.resize(Graph.Blocks.size());
  Body.Outs.push_back({0, Values.entry(1, Gives, 8)});
  Body.Blocks[Gives].FirstOut = 0;
  Body.Blocks[Gives].OutCount = 1;
  Body.Outs.push_back(
      {0, Values.operation(NdOp::INT_ADD, 8, Values.entry(0, Moves, 8),
                           Values.constant(8, 8))});
  Body.Blocks[Moves].FirstOut = 1;
  Body.Blocks[Moves].OutCount = 1;

  fast::FunctionFlow Flow(Registers, Values);
  Flow.analyze(Graph, Body, nullptr);
  const unsigned Bit = Flow.indexOf(0);
  ASSERT_LT(Bit, 64u);
  EXPECT_TRUE((Flow.rebinds(Gives) >> Bit) & 1);
  EXPECT_FALSE((Flow.rebinds(Moves) >> Bit) & 1);
  for (const uint32_t Id : {X, Y, Z, W})
    EXPECT_TRUE((Flow.keptIn(Id) >> Bit) & 1) << "block " << Id;
  EXPECT_TRUE((Flow.keptIn(After) >> Bit) & 1);
  // Nothing leads to the block the function starts with.
  EXPECT_FALSE((Flow.keptIn(Graph.Entry) >> Bit) & 1);
}

TEST(FastDecompile, ParameterWidthsUseOnlyTheAnalyzedBody) {
  const auto Image = fixtureImage();
  const auto Registers = fast::registerModel(Image);
  ASSERT_FALSE(Registers.IntegerArguments.empty());
  const uint32_t Cell = Registers.IntegerArguments.front();

  fast::ExploredFunction Function;
  Function.Entry = 0x1000;
  auto &Loop = Function.Instructions.emplace_back();
  Loop.Address = Function.Entry;
  Loop.Size = 4;
  Loop.Leaves = fast::Transfer::ConditionalJump;
  Loop.Target = Function.Entry;
  auto &Exit = Function.Instructions.emplace_back();
  Exit.Address = Function.Entry + 4;
  Exit.Size = 4;
  Exit.Leaves = fast::Transfer::Return;
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 2u);

  fast::ValueGraph Values;
  const auto Input = Values.entry(Cell, Graph.Entry, 8);
  const auto Sum =
      Values.operation(NdOp::INT_ADD, 8, Input, Values.constant(1, 8));
  fast::FunctionBody Body;
  Body.Blocks.resize(Graph.Blocks.size());
  Body.Blocks[Graph.Entry].StatementCount = 1;
  auto &Test = Body.Statements.emplace_back();
  Test.Kind = fast::StatementKind::Branch;
  Test.Block = Graph.Entry;
  Test.A = Values.operation(NdOp::INT_NOTEQUAL, 1, Values.bytes(Sum, 0, 4),
                            Values.constant(0, 4));
  ASSERT_EQ(Values.lowArithmetic().size(), 1u);
  fast::FunctionFlow Flow(Registers, Values);
  Flow.analyze(Graph, Body, nullptr);
  fast::ParameterReads Reads(Image, Registers, Values);
  const auto Width = [&] {
    Reads.start(Graph, Body, Flow, /*Settled=*/true, {});
    std::vector<uint8_t> Bytes;
    Reads.widths({}, {}, Bytes, nullptr);
    return Bytes[Cell];
  };
  ASSERT_EQ(Width(), 4u);

  // The printer retells a loop test at its head after flow analysis. Its
  // new sum has no flow entry, and its low reads are not body reads.
  const auto Later =
      Values.operation(NdOp::INT_ADD, 8, Input, Values.constant(2, 8));
  Values.bytes(Later, 0, 4);
  const auto Byte = Values.bytes(Input, 0, 1);
  ASSERT_EQ(Values.lowArithmetic().size(), 2u);
  ASSERT_EQ(Values.lowEntryReads().size(), 1u);
  EXPECT_EQ(Flow.lowArithmetic().size(), 1u);
  EXPECT_TRUE(Flow.lowEntryReads().empty());
  EXPECT_EQ(Width(), 4u);

  // A new analysis can see a low read that is now part of the body.
  Test.A = Values.operation(NdOp::INT_NOTEQUAL, 1, Byte, Values.constant(0, 1));
  Flow.analyze(Graph, Body, nullptr);
  EXPECT_EQ(Flow.lowEntryReads().size(), 1u);
  EXPECT_EQ(Width(), 1u);
}

// Each trip reads cell 2 and passes the incoming 0 and 1 on in 1 and 2.
// The back edge makes both writes reach the entry. Liveness needs two
// more trips to reach cell 0, then one more to see it live on exit.
TEST(FastDecompile, PropagatesWritesAndReadsAroundASelfLoop) {
  fast::ExploredFunction Function;
  Function.Entry = 0x1000;
  Function.Instructions.resize(2);
  auto &Loop = Function.Instructions[0];
  Loop.Address = Function.Entry;
  Loop.Size = 4;
  Loop.Leaves = fast::Transfer::ConditionalJump;
  Loop.Target = Function.Entry;
  Function.Instructions[1].Address = Function.Entry + Loop.Size;
  Function.Instructions[1].Size = 4;
  Function.Instructions[1].Leaves = fast::Transfer::Return;
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 2u);
  EXPECT_FALSE(Graph.Topological);

  fast::RegisterModel Registers;
  Registers.CellCount = 3;
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  Body.Blocks.resize(Graph.Blocks.size());
  Body.Outs = {{1, Values.entry(0, 0, 8)}, {2, Values.entry(1, 0, 8)}};
  Body.Blocks[0].OutCount = 2;
  Body.Blocks[0].StatementCount = 1;
  auto &Branch = Body.Statements.emplace_back();
  Branch.Kind = fast::StatementKind::Branch;
  Branch.Block = 0;
  Branch.A = Values.entry(2, 0, 8);

  fast::FunctionFlow Flow(Registers, Values);
  Flow.analyze(Graph, Body, nullptr);
  EXPECT_FALSE(Flow.writtenOnEntry(0, 0));
  EXPECT_TRUE(Flow.writtenOnEntry(0, 1));
  EXPECT_TRUE(Flow.writtenOnEntry(0, 2));
  for (uint32_t Cell = 0; Cell < Registers.CellCount; ++Cell) {
    EXPECT_TRUE(Flow.liveIn(0, Cell));
    EXPECT_TRUE(Flow.liveOut(0, Cell));
    EXPECT_FALSE(Flow.liveIn(1, Cell));
  }
}

// A low-byte write flows through another cell before the branch reads it.
// Beyond the liveness mask we know that the cell is live but have no byte
// mask for it, so the move must keep the rest of the original word too.
TEST(FastDecompile, TracksDemandAcrossTheLastCellOfTheLivenessMask) {
  fast::ExploredFunction Function;
  Function.Entry = 0x1000;
  Function.Instructions.resize(5);
  for (unsigned I = 0; I < Function.Instructions.size(); ++I) {
    auto &Insn = Function.Instructions[I];
    Insn.Address = Function.Entry + I * 4;
    Insn.Size = 4;
    Insn.Leaves = I < 2 ? fast::Transfer::Jump : fast::Transfer::Return;
    if (I < 2)
      Insn.Target = Insn.Address + Insn.Size;
  }
  Function.Instructions[2].Leaves = fast::Transfer::ConditionalJump;
  Function.Instructions[2].Target = Function.Instructions[4].Address;
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 5u);

  for (uint32_t Last : {63u, 64u}) {
    fast::RegisterModel Registers;
    Registers.CellCount = Last + 1;
    Registers.StackPointer = 1;
    fast::ValueGraph Values;
    const auto Word = Values.entry(0, 0, 8);
    const auto Updated = Values.piece(Word, Values.constant(7, 1), 0);
    // Cells take their places in order of first use.
    for (uint32_t Cell = 1; Cell < Last; ++Cell)
      Values.entry(Cell, 2, 8);
    const auto Moved = Values.entry(Last, 2, 8);
    fast::FunctionBody Body;
    Body.Blocks.resize(Graph.Blocks.size());
    Body.Outs = {{0, Updated}, {Last, Values.entry(0, 1, 8)}};
    Body.Blocks[0].OutCount = 1;
    Body.Blocks[1].FirstOut = 1;
    Body.Blocks[1].OutCount = 1;
    Body.Blocks[2].StatementCount = 1;
    auto &Branch = Body.Statements.emplace_back();
    Branch.Kind = fast::StatementKind::Branch;
    Branch.Block = 2;
    Branch.A = Values.bytes(Moved, 0, 1);

    fast::FunctionFlow Flow(Registers, Values);
    Flow.analyze(Graph, Body, nullptr);
    ASSERT_EQ(Flow.indexOf(Last) < 64, Last < 64);
    ASSERT_TRUE(Flow.liveOut(1, Last));
    ASSERT_TRUE(Flow.liveOut(0, 0));
    EXPECT_EQ(Flow.narrowWrites(Graph, Body, Values), Last < 64);
    EXPECT_EQ(Body.Outs[0].V == Updated, Last >= 64);
  }
}

// The entry and the two direct jumps name instruction indices 2, 4 and
// 0, which become blocks 1, 2 and 0. A missing destination has no edge.
TEST(FastDecompile, ResolvesJumpTargetsWhenNumberingBlocks) {
  fast::ExploredFunction Function;
  Function.Entry = 0x1008;
  auto &Code = Function.Instructions;
  Code.resize(6);
  for (size_t I = 0; I < Code.size(); ++I) {
    Code[I].Address = 0x1000 + 4 * I;
    Code[I].Size = 4;
  }
  Code[1].Leaves = fast::Transfer::ConditionalJump;
  Code[1].Target = 0x1010;
  Code[3].Leaves = fast::Transfer::Jump;
  Code[3].Target = 0x1000;
  Code[4].Leaves = fast::Transfer::ConditionalJump;
  Code[4].Target = 0x1100;
  Code[5].Leaves = fast::Transfer::Jump;
  Code[5].Target = Function.Entry;
  Code[5].LeavesFunction = true;
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 4u);
  EXPECT_FALSE(Graph.Topological);
  EXPECT_EQ(Graph.Entry, 1u);
  EXPECT_EQ(Graph.Blocks[0].Taken, 2u);
  EXPECT_EQ(Graph.Blocks[0].Next, 1u);
  EXPECT_EQ(Graph.Blocks[1].Taken, 0u);
  EXPECT_EQ(Graph.Blocks[2].Taken, fast::NoBlock);
  EXPECT_EQ(Graph.Blocks[2].Next, 3u);
  EXPECT_EQ(Graph.Blocks[3].Taken, fast::NoBlock);

  // The only back edge now comes from a non-root block to itself.
  Function.Entry = Code.front().Address;
  Code[3].Target = 0x1010;
  Code[4].Target = 0x1010;
  Graph.build(Function, {});
  EXPECT_FALSE(Graph.Topological);
  Code[4].Target = 0x1014;
  Graph.build(Function, {});
  EXPECT_TRUE(Graph.Topological);
  EXPECT_EQ(Graph.Blocks[2].Dominator, Graph.Entry);

  // Reuse the same storage for a function without any direct jumps.
  Code.resize(2);
  Code.back().Leaves = fast::Transfer::Return;
  Code.back().Target = InvalidVA;
  Function.Entry = Code.front().Address;
  Graph.build(Function, {});
  ASSERT_EQ(Graph.Blocks.size(), 1u);
  EXPECT_EQ(Graph.Entry, 0u);
  EXPECT_TRUE(Graph.Topological);
  EXPECT_EQ(Graph.Blocks.front().Taken, fast::NoBlock);
  EXPECT_TRUE(Graph.Preds.empty());
}

// A call replaces earlier definitions, including a value read back as
// a call result. Only later writes to clobbered cells restore ownership.
TEST(FastDecompile, CountsOnlySurvivingWritesAfterACall) {
  const auto Image = win64Caller({0xc3}, 1, "nd_fixture_334", "nd_fixture_335");
  const auto Registers = fast::registerModel(Image);
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  fast::BlockEvaluator Evaluator(Registers, Values);
  const uint32_t Result = Registers.IntegerResult;
  const uint32_t Argument = Registers.IntegerArguments.front();
  ASSERT_LT(Result, 64u);
  ASSERT_LT(Argument, 64u);
  std::string Why;
  fast::ExploredFunction Function;
  Function.Entry = Image.Entry;
  const auto AppendBlockInstruction = [&](LowOp Op, bool Call) {
    auto &Insn = Function.Instructions.emplace_back();
    Insn.Address = Function.Entry + Function.Instructions.size() - 1;
    Insn.Size = 1;
    Insn.Calls = Call;
    Insn.Count = 1;
    Function.Ops.append(Insn, {Op});
  };
  LowOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Output = NdVar::reg(Registers.cellOffset(Result), 8);
  Copy.addInput(NdVar::cst(9, 8));
  AppendBlockInstruction(Copy, false);
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(NdVar::cst(Function.Entry + 32, 8));
  AppendBlockInstruction(Call, true);
  Copy.Inputs[0] = Copy.Output;
  Copy.Output = NdVar::reg(Registers.cellOffset(Argument), 8);
  AppendBlockInstruction(Copy, false);
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  AppendBlockInstruction(Ret, false);
  Function.Instructions.back().Leaves = fast::Transfer::Return;
  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  ASSERT_TRUE(Evaluator.evaluate(Function, Graph, nullptr, Body, Why)) << Why;
  ASSERT_EQ(Body.Blocks.size(), 1u);
  const auto &Block = Body.Blocks.front();
  uint64_t Expected = 0;
  for (uint32_t I = 0; I < 64 && I < Registers.CellCount; ++I)
    if (!Registers.CallPreserved[I] && I != Argument)
      Expected |= uint64_t(1) << I;
  EXPECT_EQ(Block.Lost, Expected);
  EXPECT_NE(Block.Lost & (uint64_t(1) << Result), 0u);
  EXPECT_EQ(Block.ResultOf[0], Block.LastCall);
  EXPECT_EQ(Block.ArgumentsSet & 1u, 1u);
}

// An operation names the tiles it works on in what it says of itself, so no
// operand reads or writes one. The registers before and past them are found.
TEST(FastDecompile, GivesX86TilesNoCells) {
  const auto Image = win64Caller({0xc3}, 1, "unused.dll", "unused");
  const auto Registers = fast::registerModel(Image);
  uint32_t Cell = 0;
  unsigned Within = 0;
  EXPECT_FALSE(Registers.locate(x86reg::TileBase, Cell, Within));
  EXPECT_FALSE(Registers.locate(x86reg::X87ContextHandle - 1, Cell, Within));
  ASSERT_TRUE(Registers.locate(x86reg::TileBase - 1, Cell, Within));
  EXPECT_EQ(Within, 7u);
  const uint32_t Before = Cell;
  ASSERT_TRUE(Registers.locate(x86reg::X87ContextHandle + 7, Cell, Within));
  EXPECT_EQ(Within, 7u);
  EXPECT_EQ(Cell, Before + 1);
  EXPECT_EQ(Cell + 1, Registers.CellCount);
  EXPECT_EQ(Registers.cellBytes(Cell), 8u);
  EXPECT_EQ(Registers.cellOffset(Cell), x86reg::X87ContextHandle);
}

// The same worker continues after refusing a block. Writes in every word
// of its register mask must be gone before it evaluates another function.
TEST(FastDecompile, ClearsRegisterCellsAfterFailedAndCompletedBlocks) {
  const auto Image = win64Caller({0xc3}, 1, "unused.dll", "unused");
  const auto Registers = fast::registerModel(Image);
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  fast::BlockEvaluator Evaluator(Registers, Values);
  std::string Why;
  const unsigned Low = Registers.IntegerResult;
  constexpr unsigned High = 64;
  ASSERT_LT(Low, High);
  ASSERT_EQ(Registers.cellBytes(High), 8u);

  const auto Read = [&](bool Writes, bool ReadUnwrittenTemp) {
    fast::ExploredFunction Function;
    Function.Entry = Image.Entry;
    auto &Insn = Function.Instructions.emplace_back();
    Insn.Address = Function.Entry;
    Insn.Size = 1;
    Insn.Leaves = fast::Transfer::Return;
    std::vector<LowOp> Ops;
    const auto Add = [&](unsigned Cell, NdVar Left) {
      auto &Op = Ops.emplace_back();
      Op.Opcode = NdOp::INT_ADD;
      Op.Output = NdVar::reg(Registers.cellOffset(Cell), 8);
      Op.addInput(Left);
      Op.addInput(NdVar::cst(1, 8));
    };
    if (Writes) {
      Add(High, NdVar::cst(7, 8));
      Add(Low, NdVar::cst(5, 8));
    }
    if (ReadUnwrittenTemp)
      Add(Low, NdVar::tmp(TmpBase, 8));
    Ops.emplace_back().Opcode = NdOp::RETURN;
    Insn.Count = static_cast<uint32_t>(Ops.size());
    Function.Ops.append(Insn, Ops);
    fast::FunctionGraph Graph;
    Graph.build(Function, {});
    return Evaluator.evaluate(Function, Graph, nullptr, Body, Why);
  };

  ASSERT_FALSE(Read(true, true));
  EXPECT_NE(Why.find("before it is written"), std::string::npos);
  ASSERT_TRUE(Read(false, false)) << Why;
  EXPECT_TRUE(Body.Outs.empty());
  ASSERT_TRUE(Read(true, false)) << Why;
  ASSERT_EQ(Body.Outs.size(), 2u);
  EXPECT_EQ(Body.Outs[0].Cell, Low);
  EXPECT_EQ(Body.Outs[1].Cell, High);
  EXPECT_EQ(Values.asConstant(Body.Outs[0].V), 6u);
  EXPECT_EQ(Values.asConstant(Body.Outs[1].V), 8u);
  ASSERT_TRUE(Read(false, false)) << Why;
  EXPECT_TRUE(Body.Outs.empty());
}

TEST(FastDecompile, ReadsOnlyTheLastTemporaryWrittenByThisInstruction) {
  fast::InstructionTemps Temps;
  const uint64_t Offsets[] = {0,
                              TmpBase - 1,
                              TmpBase,
                              TmpBase + 1,
                              TmpBase + 63 * TmpStride,
                              TmpBase + 64 * TmpStride,
                              TmpBase + 65 * TmpStride,
                              UINT64_MAX};
  EXPECT_EQ(fast::InstructionTemps::bit(TmpBase), 1u);
  EXPECT_EQ(fast::InstructionTemps::bit(TmpBase + 63 * TmpStride), uint64_t(1)
                                                                       << 63);
  EXPECT_EQ(fast::InstructionTemps::bit(TmpBase + 64 * TmpStride), 0u);
  EXPECT_EQ(fast::InstructionTemps::bit(TmpBase + 1), 0u);
  for (unsigned Round = 0; Round != 2; ++Round) {
    for (uint64_t At : Offsets)
      EXPECT_FALSE(Temps.get(At));
    fast::Value V = 0;
    for (uint64_t At : Offsets) {
      Temps.set(At, 123);
      Temps.set(At, V++);
    }
    V = 0;
    for (uint64_t At : Offsets) {
      EXPECT_EQ(Temps.get(At), V);
      ++V;
    }
    Temps.clear();
  }
}

TEST(FastDecompile, TracksTemporaryLivenessByExactOffsetAcrossTheSlotBoundary) {
  const auto Image = win64Caller({0xc3}, 1, "unused.dll", "unused");
  const auto Registers = fast::registerModel(Image);
  fast::ExploredFunction Function;
  Function.Entry = Image.Entry;
  auto &Insn = Function.Instructions.emplace_back();
  Insn.Address = Function.Entry;
  Insn.Size = 1;
  Insn.Leaves = fast::Transfer::Return;

  // Slots 0 and 64 must be distinct. The temporary between slots 2
  // and 3 is also live. The dead definitions of slot 0 span more
  // than one byte-sized skip. Its final definition must still run.
  const NdVar First = NdVar::tmp(TmpBase, 8);
  const NdVar Last = NdVar::tmp(TmpBase + 63 * TmpStride, 8);
  const NdVar Beyond = NdVar::tmp(TmpBase + 64 * TmpStride, 8);
  const NdVar Between = NdVar::tmp(TmpBase + 2 * TmpStride + 1, 8);
  const NdVar Result =
      NdVar::reg(Registers.cellOffset(Registers.IntegerResult), 8);
  std::vector<LowOp> Ops;
  const auto Add = [&](NdVar Out, NdVar Left, NdVar Right) {
    auto &Op = Ops.emplace_back();
    Op.Opcode = NdOp::INT_ADD;
    Op.Output = Out;
    Op.addInput(Left);
    Op.addInput(Right);
  };
  const NdVar One = NdVar::cst(1, 8);
  for (unsigned I = 0; I <= UINT8_MAX; ++I)
    Add(First, One, One);
  Add(First, One, NdVar::cst(2, 8));
  Add(Beyond, One, NdVar::cst(3, 8));
  Add(Between, One, NdVar::cst(4, 8));
  Add(Last, First, Beyond);
  Add(Result, Last, Between);
  Ops.emplace_back().Opcode = NdOp::RETURN;
  Insn.Count = static_cast<uint32_t>(Ops.size());
  Function.Ops.append(Insn, Ops);

  fast::FunctionGraph Graph;
  Graph.build(Function, {});
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  fast::BlockEvaluator Evaluator(Registers, Values);
  std::string Why;
  ASSERT_TRUE(Evaluator.evaluate(Function, Graph, nullptr, Body, Why)) << Why;
  EXPECT_EQ(Evaluator.seenOperations(), Ops.size() - (UINT8_MAX + 1));
  ASSERT_EQ(Body.Statements.size(), 1u);
  const auto Return = Body.operands(Body.Statements.front());
  ASSERT_FALSE(Return.empty());
  EXPECT_EQ(Values.asConstant(Return.front()), 12u);
}

// One execution unit may be split into guarded parts. The retained
// operations must own all active operands after the lifter starts over.
TEST(FastDecompile, RetainsWideOperandsAcrossWalkChunksAndReuse) {
  fast::WalkOperations Ops;
  LowOp Wide;
  Wide.Opcode = NdOp::INTRINSIC;
  Wide.Output = NdVar::tmp(4, 8);
  Wide.addInput(NdVar::cst(17, 4));
  Wide.addInput(NdVar::reg(8, 8));
  while (Wide.NumInputs < kLowOperationInputs)
    Wide.addInput(NdVar::dataAddress(0x500000 + Wide.NumInputs, 8));
  LowOp Atomic;
  Atomic.Opcode = NdOp::ATOMIC_CMPXCHG;
  Atomic.MemoryOrdering = NdMemoryOrdering::AcquireRelease;
  Atomic.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  Atomic.Output = NdVar::tmp(12, 8);
  Atomic.addInput(NdVar::reg(16, 8));
  Atomic.addInput(NdVar::tmp(4, 8));
  Atomic.addInput(NdVar::cst(9, 8));

  std::vector<LowOp> Lifted = {LowOp(), Wide, Atomic};
  fast::ExploredInstruction First, Middle, Last;
  First.First = 1;
  First.Count = 2;
  Ops.append(First, Lifted);
  Lifted.assign(fast::limits::kWalkChunkOperations, Wide);
  Middle.Count = static_cast<uint32_t>(Lifted.size());
  Ops.append(Middle, Lifted);
  Lifted.assign(1, Atomic);
  Last.Count = 1;
  Ops.append(Last, Lifted);
  Lifted.clear();
  EXPECT_EQ(Ops.offset(First), 0u);
  EXPECT_EQ(Ops.offset(Middle), 2u);
  EXPECT_EQ(Ops.offset(Last), 2u + Middle.Count);
  ASSERT_EQ(Ops[First].size(), 2u);
  EXPECT_EQ(Ops[First][0].expand(), Wide);
  EXPECT_EQ(Ops[First][1].expand(), Atomic);
  // A register stack adjustment affects only the selected operation.
  Ops.edit(Middle).back().Inputs[2] = NdVar::reg(40, 8);
  const LowOp Renamed = Ops[Middle].back().expand();
  EXPECT_EQ(Renamed.Inputs[2], NdVar::reg(40, 8));
  EXPECT_EQ(Ops[Middle].front().expand(), Wide);
  EXPECT_EQ(Ops[First][0].expand(), Wide);
  EXPECT_EQ(Ops[Last].front().expand(), Atomic);
  Ops.replaceLast(First, LowOp());
  EXPECT_EQ(Ops[First].back().expand(), LowOp());

  // Grow beyond the reuse limit twice. No live chunk may be recycled
  // during a walk, including an extension after reusing the first chunks.
  Lifted.assign(fast::limits::kWalkChunkOperations, Atomic);
  for (unsigned Pass = 0; Pass != 2; ++Pass) {
    Ops.clear();
    fast::ExploredInstruction Head;
    Head.Count = 1;
    Ops.append(Head, llvm::ArrayRef(Wide));
    for (size_t I = 0; I != fast::limits::kRetainedWalkChunks; ++I) {
      fast::ExploredInstruction Part;
      Part.Count = static_cast<uint32_t>(Lifted.size());
      Ops.append(Part, Lifted);
      EXPECT_EQ(Ops.offset(Part), 1 + I * Lifted.size());
      EXPECT_EQ(Ops[Part].back().expand(), Atomic);
    }
    EXPECT_EQ(Ops[Head].front().expand(), Wide);
  }

  Ops.clear();
  fast::ExploredInstruction Reused;
  Reused.Count = 1;
  Ops.append(Reused, llvm::ArrayRef(Atomic));
  EXPECT_EQ(Ops.size(), 1u);
  EXPECT_EQ(Ops.offset(Reused), 0u);
  EXPECT_EQ(Ops[Reused].front().expand(), Atomic);
}

// A branch and the instruction in its delay slot are read as one, whose
// operations are of two addresses: the results an intrinsic in the slot
// leaves are gathered from its own operations, not from the branch's.
TEST(FastDecompile, KeepsWhichOperationsBelongToTheDelaySlot) {
  fast::ExploredInstruction Branch;
  Branch.Address = 0x401000;
  Branch.Size = 8;
  Branch.SlotAt = 4;
  std::vector<LowOp> Lifted(4);
  Lifted[0].Opcode = NdOp::COPY;
  Lifted[0].Output = NdVar::tmp(0, 4);
  Lifted[0].addInput(NdVar::reg(8, 4));
  Lifted[1].Opcode = NdOp::INTRINSIC;
  Lifted[1].Output = NdVar::tmp(16, 4);
  Lifted[1].addInput(NdVar::cst(17, 4));
  Lifted[2].Opcode = NdOp::COPY;
  Lifted[2].Output = NdVar::reg(12, 4);
  Lifted[2].addInput(NdVar::tmp(16, 4));
  Lifted[3].Opcode = NdOp::COPY;
  Lifted[3].Output = NdVar::reg(16, 4);
  Lifted[3].addInput(NdVar::tmp(0, 4));
  for (size_t I = 0; I < Lifted.size(); ++I) {
    const bool InSlot = I == 1 || I == 2;
    Lifted[I].Addr = Branch.Address + (InSlot ? Branch.SlotAt : 0);
    Lifted[I].Seq = static_cast<int>(I);
  }
  Branch.Count = static_cast<uint32_t>(Lifted.size());

  fast::WalkOperations Ops;
  Ops.append(Branch, Lifted);
  const auto Kept = Ops[Branch];
  ASSERT_EQ(Kept.size(), Lifted.size());
  for (size_t I = 0; I < Lifted.size(); ++I) {
    EXPECT_EQ(Kept[I].InDelaySlot, I == 1 || I == 2);
    EXPECT_EQ(Ops.expand(Branch, Kept[I]), Lifted[I]);
  }
  const auto Results =
      collectLowIntrinsicOutputBindings(Kept[1], Kept.drop_front(2), 2);
  ASSERT_EQ(Results.size(), 1u);
  EXPECT_EQ(Results.front(), fast::WalkVar(NdVar::tmp(16, 4)));

  Ops.replaceLast(Branch, LowOp());
  EXPECT_FALSE(Ops[Branch].back().InDelaySlot);
}

// A store straddling two saved values invalidates both, including the one
// that starts before it. The next slot is still known. Cross the boundary
// between a short frame and the ordered index in the same block.
TEST(FastDecompile, ForgetsBothOverlappingValuesInALargeFrame) {
  constexpr uint32_t Count = fast::limits::kMaxLinearFrameSlots + 1;
  std::vector<uint8_t> Code;
  const auto Immediate = [&](uint32_t N) {
    Code.resize(Code.size() + 4);
    writeLE<uint32_t>(Code.data() + Code.size() - 4, N);
  };
  Code.insert(Code.end(), {0x48, 0x81, 0xec}); // sub rsp, 8 * Count
  Immediate(8 * Count);
  for (uint32_t I = 0; I < Count; ++I) {
    Code.insert(Code.end(), {0x48, 0x89, 0xbc, 0x24}); // mov [rsp+8*I], rdi
    Immediate(8 * I);
  }
  Code.insert(Code.end(), {0x48, 0x89, 0x74, 0x24, 4,   // mov [rsp+4], rsi
                           0x48, 0x8b, 0x44, 0x24, 0}); // mov rax, [rsp+off]
  const size_t Displacement = Code.size() - 1;
  Code.insert(Code.end(), {0x48, 0x81, 0xc4}); // add rsp, 8 * Count
  Immediate(8 * Count);
  Code.push_back(0xc3);
  const auto Read = [&](uint8_t At) {
    Code[Displacement] = At;
    const auto Text = fasttest::decompile(sysvCaller(Code, "puts"),
                                          {{0x401000, "read_slot"}});
    EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
    return functionText(Text, "read_slot");
  };
  EXPECT_NE(Read(0).find("return *(uint64_t *)"), std::string::npos);
  EXPECT_NE(Read(8).find("return *(uint64_t *)"), std::string::npos);
  EXPECT_NE(Read(4).find("return rsi;"), std::string::npos);
  // The slot the function reads is the first it keeps rdi in that nothing
  // else overlaps: it is the parameter.
  const std::string Kept = Read(16);
  const std::string Slot = "local_" + llvm::utohexstr(8 * Count - 16, true);
  EXPECT_NE(Kept.find("read_slot(uint64_t " + Slot + " /* rdi */, "),
            std::string::npos)
      << Kept;
  // The text goes on with the first slot the parameter was copied to.
  EXPECT_NE(
      Kept.find("return local_" + llvm::utohexstr(8 * Count - 24, true) + ";"),
      std::string::npos)
      << Kept;
}

// A single instruction can lift to more operations than the chunk target.
// A scalar value live across it must reach the addition after it.
TEST(FastDecompile, KeepsAnInstructionLargerThanAWalkChunk) {
  constexpr uint8_t Code[] = {
      0xb8, 5,    0,    0,    0,          // mov $5, %eax
      0x62, 0xf2, 0x7d, 0xc9, 0x63, 0xc0, // vpcompressb %zmm0, %zmm0{%k1}{z}
      0x83, 0xc0, 2,                      // add $2, %eax
      0xc3,                               // ret
  };
  fast::FastDecompileStats Stats;
  const auto Text = fasttest::decompile(sysvCaller(Code, "puts"),
                                        {{0x401000, "wide"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Text;
  EXPECT_GT(Stats.Operations, fast::limits::kWalkChunkOperations);
  EXPECT_EQ(Stats.Instructions, 4u);
  EXPECT_NE(functionText(Text, "wide").find("return 7;"), std::string::npos)
      << Text;
}

// A flag that a block after the one that writes it reads is evaluated
// where it is written: the second jump of f_order tests the comparison the
// first one does, and the addition of f_carry takes the carry of the one
// before it, each time round the loop.
TEST(FastDecompile, KeepsAFlagABlockAfterTheOneThatWritesItReads) {
  const std::string Text =
      decompileFlags({{0x40100c, "f_order"}, {0x401021, "f_carry"}});
  const std::string Order = functionText(Text, "f_order");
  EXPECT_NE(Order.find("sf = (int32_t)(rdi - rsi) < 0;"), std::string::npos)
      << Order;
  EXPECT_NE(Order.find("of = __int_sbor8(rdi, rsi);"), std::string::npos)
      << Order;
  EXPECT_NE(Order.find("if (sf != of) {"), std::string::npos) << Order;
  const std::string Carry = functionText(Text, "f_carry");
  EXPECT_NE(Carry.find("cf = __int_carry8(v2, cf) || __int_carry8(v1, v3);"),
            std::string::npos)
      << Carry;
}

TEST(FastDecompile, EndsAPathAtACallThatNeverReturns) {
  const std::string Text = decompile(fixtureImage());
  // die only traps, so it never returns, and the caller's path through it
  // ends at the call.
  const std::string Function = functionText(Text, "caller");
  EXPECT_NE(Function.find("die(); // does not return"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("add_one(rdi)"), std::string::npos) << Function;
}

TEST(FastDecompile, EndsAPathAtAFunctionThatReturnsOnlyThroughItself) {
  // again traps or calls itself, and nothing follows that call: it could
  // return only if a call of itself did, so it never does, and its own path
  // ends at the call. The compiler went on after onward's call of again,
  // and onward's text keeps what it put there.
  const std::string Text = decompile(fixtureImage());
  const std::string Itself = functionText(Text, "again");
  EXPECT_NE(Itself.find("again(rdi - 1); // does not return"),
            std::string::npos)
      << Itself;
  EXPECT_EQ(Itself.find("onward"), std::string::npos) << Itself;
  const std::string Caller = functionText(Text, "onward");
  EXPECT_EQ(Caller.find("does not return"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("again(rdi) + 1"), std::string::npos) << Caller;
}

// The code a compiler put after a call that never returns is read, however
// many such calls lead to it one after the other. What does not decode is no
// such code: the call ends its path, and nothing of the function is missing.
TEST(FastDecompile, GoesOnAfterCallsThatNeverReturnWhereThereIsCode) {
  constexpr uint8_t Code[] = {
      0xc7, 0x07, 1,    0,    0,    0,                // mov dword [rdi], 1
      0xeb, 0xfe,                                     // jmp to itself
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401010
      0x53,                                           // push rbx
      0x48, 0x89, 0xfb,                               // mov rbx, rdi
      0x85, 0xf6,                                     // test esi, esi
      0x74, 0x0a,                                     // je 0x401022
      0xe8, 0xe3, 0xff, 0xff, 0xff,                   // call 0x401000
      0x06, 0x07, 0x0e, 0x16, 0x17, // no instructions in 64-bit code
      0x8b, 0x03,                   // mov eax, [rbx]
      0x5b, 0xc3,                   // pop rbx; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401030
      0x53,                                                       // push rbx
      0x48, 0x89, 0xfb,                      // mov rbx, rdi
      0x85, 0xf6,                            // test esi, esi
      0x74, 0x18,                            // je 0x401050
      0xe8, 0xc3, 0xff, 0xff, 0xff,          // call 0x401000
      0xc7, 0x43, 0x04, 5,    0,    0,    0, // mov dword [rbx+4], 5
      0xe8, 0xb7, 0xff, 0xff, 0xff,          // call 0x401000
      0xc7, 0x43, 0x08, 6,    0,    0,    0, // mov dword [rbx+8], 6
      0x8b, 0x03,                            // mov eax, [rbx]
      0x5b, 0xc3,                            // pop rbx; ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "dies"}, {0x401010, "ends"}, {0x401030, "goes"}});
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  const std::string Ends = functionText(Text, "ends");
  EXPECT_NE(Ends.find("dies(rdi); // does not return"), std::string::npos)
      << Ends;
  EXPECT_EQ(Ends.find("Incomplete path"), std::string::npos) << Ends;
  const std::string Goes = functionText(Text, "goes");
  EXPECT_EQ(Goes.find("does not return"), std::string::npos) << Goes;
  EXPECT_NE(Goes.find("+ 4) = 5;"), std::string::npos) << Goes;
  EXPECT_NE(Goes.find("+ 8) = 6;"), std::string::npos) << Goes;
}

TEST(FastDecompile, WritesAJumpToAnotherFunctionWithItsArguments) {
  const std::string Function = functionText(decompile(fixtureImage()), "tail");
  EXPECT_NE(Function.find("return add_one(rdi + 5); // jumps there"),
            std::string::npos)
      << Function;
}

TEST(FastDecompile, PE64KeepsTheResultAcrossANonReturningFailurePath) {
  // The check returns without changing rax, or leaves for a helper that
  // writes rax. Only the version whose helper can return may lose 42.
  uint8_t Code[] = {
      0xb8, 42,   0,    0,    0, 0xe8, 1,
      0,    0,    0,    0xc3,                 // mov eax,42; call check; ret
      0x48, 0x85, 0xc9, 0x75, 1, 0xc3,        // test rcx,rcx; jne bad; ret
      0xe9, 0,    0,    0,    0,              // bad: jmp failure
      0xb8, 9,    0,    0,    0, 0x0f, 0x0b}; // mov eax,9; ud2
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    return functionText(
        fasttest::decompile(Image, {{Image.Entry, "make_value"},
                                    {Image.Entry + 11, "check"},
                                    {Image.Entry + 22, "failure"}}),
        "make_value");
  };
  const std::string Fatal = Render();
  EXPECT_NE(Fatal.find("check("), std::string::npos) << Fatal;
  EXPECT_NE(Fatal.find("return 0x2a;"), std::string::npos) << Fatal;
  Code[27] = 0xc3; // The failure helper now returns.
  const std::string Returning = Render();
  EXPECT_EQ(Returning.find("return 0x2a;"), std::string::npos) << Returning;
  EXPECT_NE(Returning.find("check("), std::string::npos) << Returning;
}

TEST(FastDecompile, PE64KeepsTheProducerOfAReturnedValueAcrossACheck) {
  // One path through produce leaves eax untouched. Its caller's use is
  // what makes the write on the other path a result. The call in between
  // either preserves eax or overwrites it.
  for (uint8_t Gap : {0, 1}) {
    uint8_t Code[] = {
        0xe8, 8,    0,    0, 0,    0xeb, 0, // call produce; jmp next
        0xe8, 11,   0,    0, 0,    0xc3,    // next: call check; ret
        0x85, 0xc9, 0x74, 5, 0xb8, 42,   0, 0, 0, 0xc3, // produce
        0xc3, 9,    0,    0, 0,    0xc3}; // check: ret or mov eax,9; ret
    if (!Gap)
      Code[5] = Code[6] = 0x90;
    const auto Render = [&] {
      const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
      return fasttest::decompile(Image, {{Image.Entry, "consumer"},
                                         {Image.Entry + 13, "produce"},
                                         {Image.Entry + 23, "check"}});
    };
    const std::string Kept = Render();
    EXPECT_NE(functionText(Kept, "consumer").find(" = produce("),
              std::string::npos)
        << Kept;
    EXPECT_NE(functionText(Kept, "produce").find("0x2a"), std::string::npos)
        << Kept;
    Code[23] = 0xb8;
    const std::string Lost = Render();
    EXPECT_EQ(functionText(Lost, "consumer").find(" = produce("),
              std::string::npos)
        << Lost;
    EXPECT_EQ(functionText(Lost, "produce").find("0x2a"), std::string::npos)
        << Lost;
  }
}

TEST(FastDecompile, KeepsARegisterTheCalleeDoesNotWrite) {
  const std::string Function = functionText(decompile(fixtureImage()), "keeps");
  // add_one writes only rax and the flags: rsi still holds what it held.
  // The push and pop of rbx only save it.
  EXPECT_NE(Function.find("keeps(uint32_t rdi, uint64_t rsi)"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("+ rsi"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("__left_by_call"), std::string::npos) << Function;
  EXPECT_FALSE(fasttest::namesFrameSlot(Function)) << Function;
}

// The callee itself reads neither write. Its caller can still observe a
// change to just one byte, or to the second cell of a wide register.
TEST(FastDecompile, CountsAllTheCellsOfACalleesRegisterWrite) {
  const auto Caller = [](llvm::ArrayRef<uint8_t> Code, va_t Callee) {
    return functionText(
        fasttest::decompile(sysvCaller(Code, "puts"),
                            {{0x401000, "caller"}, {Callee, "callee"}}),
        "caller");
  };
  // mov $0x1234, %ecx; call callee; mov %ecx, %eax; ret
  // callee: mov $7, %ch; ret
  uint8_t Byte[] = {0xb9, 0x34, 0x12, 0,    0,    0xe8, 3, 0,
                    0,    0,    0x89, 0xc8, 0xc3, 0xb5, 7, 0xc3};
  const std::string Changed = Caller(Byte, 0x40100d);
  EXPECT_NE(Changed.find("__left_by_call(rcx)"), std::string::npos) << Changed;
  Byte[13] = 0xb6; // mov $7, %dh
  const std::string Kept = Caller(Byte, 0x40100d);
  EXPECT_NE(Kept.find("return 0x1234;"), std::string::npos) << Kept;

  // call callee; movhps %xmm1, (%rdi); xor %eax, %eax; ret; nop
  // callee: movaps %xmm2, %xmm1; ret
  const uint8_t Wide[] = {0xe8, 7,    0,    0,    0,    0x0f, 0x17, 0x0f,
                          0x31, 0xc0, 0xc3, 0x90, 0x0f, 0x28, 0xca, 0xc3};
  const std::string High = Caller(Wide, 0x40100c);
  EXPECT_NE(High.find("__left_by_call(xmm1_1)"), std::string::npos) << High;
}

TEST(FastDecompile, WritesExpressionsThatAreTheValuesInC) {
  const std::string Text = decompile(fixtureImage());
  // The index is widened with its sign before the 64-bit shift: without
  // the cast to the wide type C would shift a 32-bit int.
  const std::string Scale = functionText(Text, "scale");
  EXPECT_NE(Scale.find("return ((uint64_t)(int32_t)rsi << 4) + rdi;"),
            std::string::npos)
      << Scale;
  // A negative bound in a signed comparison is written in decimal, which
  // C reads as a signed number.
  const std::string Below = functionText(Text, "below");
  EXPECT_NE(Below.find("return (int32_t)rdi < -5;"), std::string::npos)
      << Below;
}

// A viewer that shows one function at a time takes each text apart, and
// follows the machine code from a line by the instruction its statement
// was made from: the line of each statement, not of the declarations
// written above them after the body.
TEST(FastDecompile, GivesEachTextApartWithTheInstructionsOfItsLines) {
  fast::FastDecompileOutput Output;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      fixtureImage(), fixtureFunctions(), Output)));
  std::string Whole = Output.Heading;
  for (const fast::FastFunctionText &Function : Output.Functions)
    Whole += Function.Text;
  EXPECT_EQ(Whole, decompile(fixtureImage()));
  const auto Found = llvm::find_if(Output.Functions, [](const auto &Function) {
    return Function.Entry == Spill;
  });
  ASSERT_NE(Found, Output.Functions.end());
  llvm::SmallVector<llvm::StringRef, 16> Lines;
  llvm::StringRef(Found->Text).split(Lines, '\n');
  std::map<std::string, va_t> AnchorOf;
  for (const auto &[Line, Address] : Found->Lines) {
    ASSERT_LT(Line, Lines.size());
    AnchorOf[Lines[Line].trim().str()] = Address;
  }
  // movl $7, 0xc(%rsp) at 0x4010f4, call add_one at 0x401101 and the
  // return at 0x40110e.
  EXPECT_EQ(AnchorOf["local_c = 7;"], 0x4010f4u) << Found->Text;
  for (const auto &[Line, Address] : AnchorOf) {
    if (Line.find("add_one(&local_c)") != std::string::npos)
      EXPECT_EQ(Address, 0x401101u) << Line;
    if (llvm::StringRef(Line).starts_with("return"))
      EXPECT_EQ(Address, 0x40110eu) << Line;
  }
  EXPECT_EQ(AnchorOf.count("uint32_t local_c;"), 0u) << Found->Text;
  EXPECT_TRUE(Found->LeftOut.empty());
  // Every instruction goes into the line of the first statement made at or
  // after it: sub $0x18, %rsp into the store's, the lea into the call's and
  // the release of the frame into the return's.
  const std::map<va_t, uint32_t> LineOf(Found->Instructions.begin(),
                                        Found->Instructions.end());
  EXPECT_EQ(LineOf.size(), 7u);
  const auto lineAt = [&](va_t Address) {
    for (const auto &[Line, At] : Found->Lines)
      if (At == Address)
        return Line;
    return ~uint32_t(0);
  };
  const auto into = [&](va_t Address) {
    const auto Known = LineOf.find(Address);
    return Known == LineOf.end() ? ~uint32_t(1) : Known->second;
  };
  EXPECT_EQ(into(0x4010f0), lineAt(0x4010f4));
  EXPECT_EQ(into(0x4010fc), lineAt(0x401101));
  EXPECT_EQ(into(0x40110a), lineAt(0x40110e));
  EXPECT_EQ(into(0x40110e), lineAt(0x40110e));
  // A partial listing maps the jump to the diagnostic at its actual PC.
  const auto Open = llvm::find_if(Output.Functions, [](const auto &Function) {
    return Function.Entry == Unguarded;
  });
  ASSERT_NE(Open, Output.Functions.end());
  EXPECT_TRUE(Open->LeftOut.empty());
  expectOpenJump(Open->Text);
  ASSERT_FALSE(Open->Lines.empty());
  ASSERT_FALSE(Open->Instructions.empty());
  EXPECT_EQ(Open->Instructions.back().first, 0x40107eu);
  EXPECT_EQ(Open->Lines.back().second, Open->Instructions.back().first);
  EXPECT_EQ(Open->Lines.back().first, Open->Instructions.back().second);
  // Refining either's arguments prints outer again. Only the final return,
  // with the call written in it, and one placement per instruction,
  // survive.
  const auto Rewritten = llvm::find_if(
      Output.Functions, [](const auto &F) { return F.Entry == Outer; });
  ASSERT_NE(Rewritten, Output.Functions.end());
  EXPECT_EQ(Rewritten->Lines.size(), 1u);
  EXPECT_EQ(Rewritten->Instructions.size(), 4u);
}

TEST(FastDecompile, PreservesNavigationAcrossCompactAndFullWidthPages) {
  fast::FastViewPages Pages;
  const auto Compare = [&](const BinaryImage &Image, const auto &Names) {
    fast::FastDecompileOutput Whole;
    // Read every body afresh for the reference, including callers that
    // need another listing after their callees' arguments change.
    fast::setKeptBound(0);
    auto Failure = fast::fastDecompileFunctions(Image, Names, Whole);
    fast::setKeptBound(std::nullopt);
    ASSERT_FALSE(static_cast<bool>(Failure))
        << llvm::toString(std::move(Failure));
    ASSERT_FALSE(static_cast<bool>(Pages.read(Image, Names)));
    ASSERT_EQ(Whole.Functions.size(), Pages.Output.Functions.size());
    ASSERT_EQ(Whole.Functions.size(), Pages.Maps.size());
    EXPECT_EQ(Whole.Heading, Pages.Output.Heading);
    for (size_t I = 0; I < Whole.Functions.size(); ++I) {
      const auto &Want = Whole.Functions[I];
      const auto &Got = Pages.Output.Functions[I];
      EXPECT_EQ(Want.Entry, Got.Entry);
      EXPECT_EQ(Want.Text, Got.Text);
      EXPECT_EQ(Want.LeftOut, Got.LeftOut);
      std::vector<std::pair<uint32_t, va_t>> Anchors;
      Pages.forEachLine(I, 0, SIZE_MAX, [&](uint32_t Line, va_t Address) {
        Anchors.emplace_back(Line, Address);
      });
      EXPECT_EQ(Anchors, Want.Lines);
      for (const auto &[Line, Address] : Want.Lines) {
        size_t Matches = 0;
        Pages.forEachLine(I, Line, size_t(Line) + 1,
                          [&](uint32_t Row, va_t At) {
                            ++Matches;
                            EXPECT_EQ(Row, Line);
                            EXPECT_EQ(At, Address);
                          });
        EXPECT_EQ(Matches, 1u);
      }
      std::vector<std::pair<va_t, uint32_t>> Positions;
      Pages.forEachInstruction(I, [&](va_t Address, uint32_t Line) {
        Positions.emplace_back(Address, Line);
      });
      EXPECT_EQ(Positions, Want.Instructions);
      if (!Pages.Maps[I].Positions.empty()) {
        EXPECT_TRUE(Got.Instructions.empty());
        EXPECT_TRUE(Got.Lines.empty());
      }
    }
  };
  Compare(fixtureImage(), fixtureFunctions());
  EXPECT_TRUE(llvm::any_of(
      Pages.Maps, [](const auto &Map) { return !Map.Positions.empty(); }));
  // A backward jump to a distant return tests both the origin and the
  // first span that cannot fit in a short map.
  constexpr va_t Start = 0x140001000;
  for (uint32_t Span : {uint32_t(UINT16_MAX), uint32_t(UINT16_MAX) + 1}) {
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = Start - 0x1000;
    Image.Entry = Start + Span;
    uint8_t Jump[] = {0xe9, 0, 0, 0, 0};
    writeLE<uint32_t>(Jump + 1, 0u - Span - sizeof(Jump));
    const uint8_t Return[] = {0xc3};
    const auto RX = SegmentFlags::Readable | SegmentFlags::Executable;
    fasttest::mapBytes(Image, ".text", Start, RX, Return, Return + 1);
    fasttest::mapBytes(Image, ".text", Image.Entry, RX, Jump,
                       Jump + sizeof(Jump));
    const std::vector<std::pair<va_t, std::string>> Names = {
        {Image.Entry, "nd_fixture_21"}};
    Compare(Image, Names);
    ASSERT_EQ(Pages.Maps.size(), 1u);
    ASSERT_TRUE(Pages.Output.Functions[0].LeftOut.empty())
        << Pages.Output.Functions[0].LeftOut;
    EXPECT_EQ(Pages.Maps.front().Positions.size() - Pages.Maps.front().Anchors,
              Span == UINT16_MAX ? 2u : 0u);
    if (Span == UINT16_MAX)
      EXPECT_EQ(Pages.Maps.front().Base, Start);
  }
}

TEST(FastDecompile, PlacesInstructionsByAddressAcrossASharedReturn) {
  // test %edi, %edi; je store; mov $11, %eax; done: ret
  // store: mov %esi, (%rdi); jmp done
  const uint8_t Bytes[] = {0x85, 0xff, 0x74, 6,    0xb8, 11,   0,
                           0,    0,    0xc3, 0x89, 0x37, 0xeb, 0xfb};
  fast::FastDecompileOutput Out;
  auto Error = fast::fastDecompileFunctions(sysvCaller(Bytes, "puts"),
                                            {{0x401000, "f"}}, Out);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &F = Out.Functions.front();
  ASSERT_EQ(F.Lines.size(), 4u) << F.Text;
  // The store precedes both returns in the text but follows the shared
  // ret in memory. The ret goes to its first line. The final jump has no
  // statement at or after it, so it goes to the store.
  const auto Branch = F.Lines[0].first;
  const auto Store = F.Lines[1].first;
  const auto Return = F.Lines[2].first;
  EXPECT_EQ(F.Lines[1].second, 0x40100au);
  EXPECT_EQ(F.Lines[2].second, 0x401009u);
  EXPECT_EQ(F.Lines[3].second, 0x401009u);
  const std::vector<std::pair<va_t, uint32_t>> Expected = {
      {0x401000, Branch}, {0x401002, Branch}, {0x401004, Return},
      {0x401009, Return}, {0x40100a, Store},  {0x40100c, Store}};
  EXPECT_EQ(F.Instructions, Expected) << F.Text;
}

TEST(FastDecompile, DeclaresTheFrameSlotsItNames) {
  const std::string Function = functionText(decompile(fixtureImage()), "spill");
  // The slot is written and read four bytes wide, and its address is
  // passed on.
  EXPECT_NE(Function.find("    uint32_t local_c;\n"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("local_c = 7;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("add_one(&local_c)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("+ local_c;"), std::string::npos) << Function;
}

TEST(FastDecompile, NamesTheParametersOfAVariadicFunction) {
  const std::string Text = decompile(fixtureImage());
  // format stores the argument registers past the second in its frame, in
  // order, and keeps the address of the arguments on the stack: it takes
  // two by name. report sets three for it.
  const std::string Format = functionText(Text, "format");
  EXPECT_NE(Format.find("format(uint32_t rdi, uint64_t rsi, ...)"),
            std::string::npos)
      << Format;
  const std::string Report = functionText(Text, "report");
  EXPECT_NE(
      Report.find("return format(7, \"hello fast\", rdi); // jumps there"),
      std::string::npos)
      << Report;
}

TEST(FastDecompile, LeavesTheStackProtectorOutAndSaysSo) {
  const std::string Function =
      functionText(decompile(fixtureImage()), "guarded");
  // The guard kept in the frame, its comparison before the return and the
  // report of an overwritten guard are left out, with a note. Each way
  // then ends in its own return, with the value it returns.
  EXPECT_NE(Function.find("// Its stack protector is left out"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("__fs_base"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("__stack_chk_fail"), std::string::npos) << Function;
  EXPECT_FALSE(fasttest::namesFrameSlot(Function)) << Function;
  EXPECT_NE(Function.find("return 9;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return 7;"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("goto"), std::string::npos) << Function;
}

// A function that takes a variable argument list keeps the argument
// registers its named parameters do not use where `va_arg` finds them:
// the integer ones, and the vector ones where the count its caller passes
// is not zero. The heading says `...` for all of it, and the stores and
// the test are left out. The stack protector's guard is stored after
// them, and is found there.
//
//   logf:   sub $0xe8, %rsp; mov %rsi, 0x28(%rsp) ... mov %r9, 0x48(%rsp);
//           test %al, %al; je 1f; movaps %xmm0, 0x50(%rsp) ...
//           movaps %xmm7, 0xc0(%rsp);
//           1: mov %fs:0x28, %rax; mov %rax, 0xd8(%rsp); movl $8, 8(%rsp);
//           movl $0x30, 0xc(%rsp); lea 0xf0(%rsp), %rax;
//           mov %rax, 0x10(%rsp); lea 0x20(%rsp), %rax;
//           mov %rax, 0x18(%rsp); lea 8(%rsp), %rsi; call sink;
//           mov 0xd8(%rsp), %rax; sub %fs:0x28, %rax; jne 2f;
//           add $0xe8, %rsp; ret; 2: call *__stack_chk_fail slot
//   sink:   mov (%rsi), %eax; mov %eax, (%rdi); ret
//   caller: sub $8, %rsp; xor %eax, %eax; call logf; xor %eax, %eax;
//           add $8, %rsp; ret
TEST(FastDecompile, LeavesOutTheRegistersSavedForAVariableArgumentList) {
  const uint8_t Text[] = {
      0x48, 0x81, 0xec, 0xe8, 0x00, 0x00, 0x00, 0x48, 0x89, 0x74, 0x24, 0x28,
      0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38, 0x4c, 0x89,
      0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48, 0x84, 0xc0, 0x74, 0x37,
      0x0f, 0x29, 0x44, 0x24, 0x50, 0x0f, 0x29, 0x4c, 0x24, 0x60, 0x0f, 0x29,
      0x54, 0x24, 0x70, 0x0f, 0x29, 0x9c, 0x24, 0x80, 0x00, 0x00, 0x00, 0x0f,
      0x29, 0xa4, 0x24, 0x90, 0x00, 0x00, 0x00, 0x0f, 0x29, 0xac, 0x24, 0xa0,
      0x00, 0x00, 0x00, 0x0f, 0x29, 0xb4, 0x24, 0xb0, 0x00, 0x00, 0x00, 0x0f,
      0x29, 0xbc, 0x24, 0xc0, 0x00, 0x00, 0x00, 0x64, 0x48, 0x8b, 0x04, 0x25,
      0x28, 0x00, 0x00, 0x00, 0x48, 0x89, 0x84, 0x24, 0xd8, 0x00, 0x00, 0x00,
      0xc7, 0x44, 0x24, 0x08, 0x08, 0x00, 0x00, 0x00, 0xc7, 0x44, 0x24, 0x0c,
      0x30, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x84, 0x24, 0xf0, 0x00, 0x00, 0x00,
      0x48, 0x89, 0x44, 0x24, 0x10, 0x48, 0x8d, 0x44, 0x24, 0x20, 0x48, 0x89,
      0x44, 0x24, 0x18, 0x48, 0x8d, 0x74, 0x24, 0x08, 0xe8, 0x23, 0x00, 0x00,
      0x00, 0x48, 0x8b, 0x84, 0x24, 0xd8, 0x00, 0x00, 0x00, 0x64, 0x48, 0x2b,
      0x04, 0x25, 0x28, 0x00, 0x00, 0x00, 0x75, 0x08, 0x48, 0x81, 0xc4, 0xe8,
      0x00, 0x00, 0x00, 0xc3, 0xff, 0x15, 0x42, 0x1f, 0x00, 0x00, 0x66, 0x90,
      0x8b, 0x06, 0x89, 0x07, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08, 0x31, 0xc0, 0xe8, 0x25,
      0xff, 0xff, 0xff, 0x31, 0xc0, 0x48, 0x83, 0xc4, 0x08, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x4010d0;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", FailureSlot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "__stack_chk_fail", FailureSlot);
  const std::string Function =
      functionText(fasttest::decompile(Image, {{0x401000, "logf"},
                                               {0x4010c0, "sink"},
                                               {0x4010d0, "caller"}}),
                   "logf");
  EXPECT_NE(Function.find("logf(uint32_t *rdi, ...)"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("if ("), std::string::npos) << Function;
  EXPECT_EQ(Function.find("xmm"), std::string::npos) << Function;
  EXPECT_EQ(Function.find(" = rsi;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("sink("), std::string::npos) << Function;
  EXPECT_NE(Function.find("// Its stack protector is left out"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("__fs_base"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("__stack_chk_fail"), std::string::npos) << Function;
}

// The check of a stack protector is computed in the result register only
// where the function has nothing to hand back in it: a compiler keeps a
// result out of the way of the check, in another register. So what the
// check left there is no result, though the function wrote it and a
// pointer may call the function: it returns nothing by its own code. One
// that keeps a result, and checks in another register, still returns it.
//
//   checked: sub $0x18, %rsp; mov %fs:0x28, %rax; mov %rax, 8(%rsp);
//            movl $1, (%rdi); mov 8(%rsp), %rax; sub %fs:0x28, %rax;
//            jne 1f; add $0x18, %rsp; ret; 1: call *__stack_chk_fail slot
//   valued:  the same with movl $2, (%rdi); mov $7, %eax; and the check
//            in %rdx
//   entry:   ret
//   data:    .quad checked, valued
TEST(FastDecompile, WhatAProtectorCheckLeavesIsNoResult) {
  const uint8_t Text[] = {
      0x48, 0x83, 0xec, 0x18, 0x64, 0x48, 0x8b, 0x04, 0x25, 0x28, 0x00, 0x00,
      0x00, 0x48, 0x89, 0x44, 0x24, 0x08, 0xc7, 0x07, 0x01, 0x00, 0x00, 0x00,
      0x48, 0x8b, 0x44, 0x24, 0x08, 0x64, 0x48, 0x2b, 0x04, 0x25, 0x28, 0x00,
      0x00, 0x00, 0x75, 0x05, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0xff, 0x15, 0xcd,
      0x1f, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x18, 0x64, 0x48, 0x8b, 0x04,
      0x25, 0x28, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x08, 0xc7, 0x07,
      0x02, 0x00, 0x00, 0x00, 0xb8, 0x07, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x54,
      0x24, 0x08, 0x64, 0x48, 0x2b, 0x14, 0x25, 0x28, 0x00, 0x00, 0x00, 0x75,
      0x05, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0xff, 0x15, 0x88, 0x1f, 0x00, 0x00,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3};
  const uint8_t Data[] = {0x00, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00,
                          0x40, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401080;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  fasttest::mapBytes(Image, ".data", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", FailureSlot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "__stack_chk_fail", FailureSlot);
  const std::string Whole = fasttest::decompile(
      Image,
      {{0x401000, "checked"}, {0x401040, "valued"}, {0x401080, "entry"}});
  const std::string Checked = functionText(Whole, "checked");
  EXPECT_NE(Checked.find("void checked(uint32_t *rdi)\n"), std::string::npos)
      << Checked;
  EXPECT_NE(Checked.find("    *rdi = 1;\n"), std::string::npos) << Checked;
  EXPECT_EQ(Checked.find("return 0"), std::string::npos) << Checked;
  EXPECT_EQ(Checked.find("return;"), std::string::npos) << Checked;
  EXPECT_NE(Checked.find("// Its stack protector is left out"),
            std::string::npos)
      << Checked;
  const std::string Valued = functionText(Whole, "valued");
  EXPECT_NE(Valued.find("uint32_t valued(uint32_t *rdi)\n"), std::string::npos)
      << Valued;
  EXPECT_NE(Valued.find("return 7;"), std::string::npos) << Valued;
}

TEST(FastDecompile, HandlesTheLastPartialRangeOfSummaries) {
  // Fill enough complete ranges to dispatch workers, then leave a single
  // function in the last one. Only that function takes an argument.
  constexpr size_t Last =
      fast::limits::kCallersPerPiece * limits::kMinParallelIRWorkItems;
  std::vector<uint8_t> Bytes(Last, 0xc3);
  Bytes.insert(Bytes.end(), std::begin(Code), std::begin(Code) + 4);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  std::vector<std::pair<va_t, std::string>> Functions;
  for (size_t I = 0; I < Last; ++I)
    Functions.emplace_back(Image.Entry + I, "copy_" + std::to_string(I));
  Functions.emplace_back(Image.Entry + Last, "add_one");

  fast::FastViewPages Pages;
  ASSERT_FALSE(static_cast<bool>(Pages.read(Image, Functions)));
  ASSERT_EQ(Pages.Output.Functions.size(), Functions.size());
  for (size_t I = 0; I <= Last; ++I) {
    const auto &Page = Pages.Output.Functions[I];
    ASSERT_EQ(Page.Entry, Functions[I].first);
    ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  }
  EXPECT_NE(Pages.Output.Functions.back().Text.find("add_one(uint32_t rdi)"),
            std::string::npos);
}

TEST(FastDecompile, KeepsBothSidesOfTheShortWalkBoundary) {
  // Two separate claims, complete batches, then one more short walk.
  // Interleave the two sizes so that queue order differs from page order.
  constexpr size_t Short =
      fast::limits::kShortWalkBatch * limits::kMinParallelIRWorkItems + 1;
  constexpr size_t SeparateWalkSize = fast::limits::kSeparateWalkBytes;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = AddOne;
  std::vector<uint8_t> Bytes;
  std::vector<std::pair<va_t, std::string>> Functions;
  for (size_t I = 0; I < Short + 2; ++I) {
    Functions.emplace_back(Image.Entry + Bytes.size(),
                           "copy_" + std::to_string(I));
    const size_t Span = I == 1           ? SeparateWalkSize
                        : I == Short     ? SeparateWalkSize + 1
                        : I == Short / 2 ? SeparateWalkSize - 1
                                         : 1;
    const size_t At = Bytes.size();
    Bytes.resize(At + Span, 0xcc);
    Bytes[At] = 0xc3;
  }
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  fast::FastViewPages Pages;
  ASSERT_FALSE(static_cast<bool>(Pages.read(Image, Functions)));
  ASSERT_EQ(Pages.Output.Functions.size(), Functions.size());
  for (size_t I = 0; I < Functions.size(); ++I) {
    const auto &Page = Pages.Output.Functions[I];
    ASSERT_EQ(Page.Entry, Functions[I].first);
    ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
    ASSERT_NE(Page.Text.find(Functions[I].second + "("), std::string::npos);
  }
}

TEST(FastDecompile, WritesTheSameTextForAnyNumberOfWorkers) {
  // More functions than the bound below which one thread does the work:
  // copies of add_one after the fixture's code.
  BinaryImage Image = fixtureImage();
  std::vector<std::pair<va_t, std::string>> Functions = fixtureFunctions();
  std::vector<uint8_t> &Text = Image.Segments.front().Data;
  Text.resize(0x400, 0xcc);
  for (unsigned Copy = 0; Copy < 24; ++Copy) {
    const size_t At = Text.size();
    Text.insert(Text.end(), std::begin(Code), std::begin(Code) + 4);
    Text.resize(At + 16, 0xcc);
    Functions.emplace_back(0x401000 + At, "copy_" + std::to_string(Copy));
  }
  // Different workers can fill the same bucket in either pass.
  for (unsigned I = 0; I < 24; ++I) {
    Functions.emplace_back(0x401000 + Text.size(),
                           "constant_" + std::to_string(I));
    Text.insert(Text.end(),
                {0xc7, 0xc0, 1, 0, 0, static_cast<uint8_t>(I % 3), 0xc3});
  }
  Image.Segments.front().Size = Image.Segments.front().FileSz = Text.size();
  Image.Sections.front().Size = Image.Sections.front().FileSz = Text.size();
  const auto Run = [&](unsigned Threads) {
    setWorkerThreadCount(Threads);
    std::string Written;
    llvm::raw_string_ostream OS(Written);
    llvm::consumeError(fast::fastDecompile(Image, Functions, OS));
    setWorkerThreadCount(0);
    return Written;
  };
  const std::string One = Run(1);
  EXPECT_NE(One.find("copy_23(uint32_t rdi)"), std::string::npos) << One;
  EXPECT_EQ(One, Run(3));
  EXPECT_EQ(One, Run(8));
}

// Nothing will say what a function that is left out takes: a call of it
// passes what the call shows. A function that sets the second argument and
// jumps there passes its own first argument on, so it takes one, and its
// caller says so too.
TEST(FastDecompile, PassesWhatACallShowsToAFunctionThatIsLeftOut) {
  const std::string Text = decompile(fixtureImage());
  const std::string Wrapper = functionText(Text, "wraps");
  EXPECT_NE(Wrapper.find("wraps(uint64_t rdi)"), std::string::npos) << Text;
  EXPECT_NE(Wrapper.find("return unguarded(rdi, 7); // jumps there"),
            std::string::npos)
      << Wrapper;
  const std::string Caller = functionText(Text, "passes");
  EXPECT_NE(Caller.find("wraps(5)"), std::string::npos) << Caller;
}

// A function passes its second argument on to another as it was passed on
// one path and writes it on the other. While the first pass reads it, what
// the other takes is not known yet; the text reads it, so the function
// takes two arguments, and its caller is written with both.
TEST(FastDecompile, TellsCallersWhatTheTextOfAFunctionTakes) {
  const std::string Text = decompile(fixtureImage());
  const std::string Middle = functionText(Text, "either");
  EXPECT_NE(Middle.find("either(uint32_t rdi, uint32_t rsi)"),
            std::string::npos)
      << Text;
  EXPECT_NE(Middle.find("return takes2(rdi, rsi); // jumps there"),
            std::string::npos)
      << Middle;
  const std::string Caller = functionText(Text, "outer");
  EXPECT_NE(Caller.find("either(2, 3)"), std::string::npos) << Caller;
}

// A name that starts with a digit would read as a number: it is written
// with an underscore before it, in the heading and at a call, and with the
// function's address too where another function has that name. Any other
// name is written as the image spells it.
TEST(FastDecompile, WritesAnUnderscoreBeforeANameThatStartsWithADigit) {
  const std::string Text = fasttest::decompile(
      fixtureImage(), {{AddOne, "0add.one"}, {Tail, "tail.cold"}});
  EXPECT_NE(Text.find("\nuint32_t _0add.one(uint32_t rdi)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\nuint32_t tail.cold(uint64_t rdi)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return _0add.one(rdi + 5); // jumps there"),
            std::string::npos)
      << Text;
  const std::string Taken = fasttest::decompile(
      fixtureImage(),
      {{AddOne, "0add.one"}, {Die, "_0add.one"}, {Tail, "tail"}});
  EXPECT_NE(Taken.find("\nuint32_t _0add.one_401000(uint32_t rdi)\n"),
            std::string::npos)
      << Taken;
  EXPECT_NE(Taken.find("\nvoid _0add.one()\n"), std::string::npos) << Taken;
  // Sorting caller-supplied entries keeps the first name for an alias.
  const std::string Unsorted =
      fasttest::decompile(fixtureImage(), {{Tail, "tail"},
                                           {AddOne, "0add.one"},
                                           {Die, "_0add.one"},
                                           {AddOne, "discarded_alias"}});
  EXPECT_EQ(Unsorted, Taken);
}

// Two moves under one condition, the second of what the first made:
//
//   choose: test %edi, %edi; mov %esi, %eax; cmovne %edx, %eax;
//           lea 1(%rax), %ecx; cmovne %ecx, %esi; mov %esi, %eax; ret
//
// Where the condition holds the first move's choice is its new value.
TEST(FastDecompile, MakesAChoiceInsideAChoiceByOneConditionTheSameWay) {
  static constexpr uint8_t Choose[] = {0x85, 0xff, 0x89, 0xf0, 0x0f, 0x45,
                                       0xc2, 0x8d, 0x48, 0x01, 0x0f, 0x45,
                                       0xf1, 0x89, 0xf0, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Choose), std::end(Choose));
  const std::string Function = functionText(
      fasttest::decompile(Image, {{0x401000, "choose"}}), "choose");
  EXPECT_NE(Function.find("rdx + 1"), std::string::npos) << Function;
  EXPECT_EQ(std::count(Function.begin(), Function.end(), '?'), 1) << Function;
}

// A jump through a pointer after a branch, and a floating result read as
// bits, at 0x401000:
//
//   pass_on: mov $5, %edi; test %edx, %edx; je 1f; add $1, %edx; 1: jmp *%rsi
//   half:    cvtsi2sd %edi, %xmm0; ret
//   bits:    sub $8, %rsp; call half; movq %xmm0, %rax; add $8, %rsp; ret
//   mixed:   sub $8, %rsp; call half; movq %xmm0, %rax; and %rdi, %rax;
//            cvtsi2sd %esi, %xmm0; test %edx, %edx; je 1f;
//            addsd %xmm0, %xmm0; 1: movq %xmm0, %rdx; add %rdx, %rax;
//            add $8, %rsp; ret
constexpr uint8_t PassOnCode[] = {
    0xbf, 0x05, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x03, 0x83, 0xc2, 0x01,
    0xff, 0xe6, 0x66, 0x90, 0xf2, 0x0f, 0x2a, 0xc7, 0xc3, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08,
    0xe8, 0xe7, 0xff, 0xff, 0xff, 0x66, 0x48, 0x0f, 0x7e, 0xc0, 0x48, 0x83,
    0xc4, 0x08, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08, 0xe8, 0xc7, 0xff, 0xff,
    0xff, 0x66, 0x48, 0x0f, 0x7e, 0xc0, 0x48, 0x21, 0xf8, 0xf2, 0x0f, 0x2a,
    0xc6, 0x85, 0xd2, 0x74, 0x04, 0xf2, 0x0f, 0x58, 0xc0, 0x66, 0x48, 0x0f,
    0x7e, 0xc2, 0x48, 0x01, 0xd0, 0x48, 0x83, 0xc4, 0x08, 0xc3,
};

std::string decompilePassOn() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PassOnCode), std::end(PassOnCode));
  return fasttest::decompile(Image, {{0x401000, "pass_on"},
                                     {0x401010, "half"},
                                     {0x401020, "bits"},
                                     {0x401040, "mixed"}});
}

// A jump through a pointer is passed the leading argument registers that
// every path to it set and nothing read since.
TEST(FastDecompile, PassesAJumpThroughAPointerWhatEveryPathSetForIt) {
  const std::string Function = functionText(decompilePassOn(), "pass_on");
  EXPECT_NE(Function.find("return (*rsi)(5); // jumps there"),
            std::string::npos)
      << Function;
}

// A floating result read only as bits is declared as bits: a double given
// to an integer would be converted by its value.
TEST(FastDecompile, DeclaresAFloatingResultReadAsBitsAsBits) {
  const std::string Text = decompilePassOn();
  const std::string Bits = functionText(Text, "bits");
  EXPECT_NE(Bits.find("uint64_t v1 = __float_result();"), std::string::npos)
      << Bits;
  EXPECT_EQ(Bits.find("double"), std::string::npos) << Bits;
  // So too where the register that carries it holds doubles elsewhere.
  const std::string Mixed = functionText(Text, "mixed");
  EXPECT_NE(Mixed.find("uint64_t v1 = __float_result();"), std::string::npos)
      << Mixed;
}

// Functions some of which return nothing, at 0x401000, with the address of
// taken at 0x402000:
//
//   main:     push %rbx; sub $16, %rsp; mov %rsp, %rsi; mov $2, %edi;
//             call forward; mov $3, %edi; call value; test %ebx, %ebx;
//             je 1f; inc %ebx; 1: mov %eax, %ebx;
//             mov $4, %edi; call outer; add %ebx, %eax; mov %eax, (%rsp);
//             mov $5, %edi; call taken; mov $6, %edi; call exported;
//             call looped; mov %rsp, %rsi; mov $1, %edi; call setflag;
//             xor %eax, %eax; add $16, %rsp; pop %rbx; ret
//   setflag:  test %edi, %edi; je 1f; movl $1, (%rsi); 1: ret
//   forward:  jmp setflag
//   value:    test %edi, %edi; je 1f; mov %edi, %eax; 1: ret
//   inner:    test %edi, %edi; je 1f; mov $7, %eax; 1: ret
//   outer:    jmp inner
//   taken:    test %edi, %edi; je 1f; mov $9, %eax; 1: ret
//   exported: test %edi, %edi; je 1f; mov $11, %eax; 1: ret
//   looped:   push %rbx; mov $3, %ebx; 1: add %eax, %ebx; mov %ebx, %edi;
//             call again; test %ebx, %ebx; jne 1b; pop %rbx; ret
//   again:    test %edi, %edi; je 1f; mov $13, %eax; 1: ret
//
// The image's dynamic table names exported; its static table names setflag.
constexpr uint8_t VoidCode[] = {
    0x53, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0xe6, 0xbf, 0x02, 0x00, 0x00,
    0x00, 0xe8, 0x6e, 0x00, 0x00, 0x00, 0xbf, 0x03, 0x00, 0x00, 0x00, 0xe8,
    0x74, 0x00, 0x00, 0x00, 0x85, 0xdb, 0x74, 0x02, 0xff, 0xc3, 0x89, 0xc3,
    0xbf, 0x04, 0x00, 0x00, 0x00, 0xe8, 0x82, 0x00, 0x00, 0x00, 0x01, 0xd8,
    0x89, 0x04, 0x24, 0xbf, 0x05, 0x00, 0x00, 0x00, 0xe8, 0x83, 0x00, 0x00,
    0x00, 0xbf, 0x06, 0x00, 0x00, 0x00, 0xe8, 0x89, 0x00, 0x00, 0x00, 0xe8,
    0x94, 0x00, 0x00, 0x00, 0x48, 0x89, 0xe6, 0xbf, 0x01, 0x00, 0x00, 0x00,
    0xe8, 0x17, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x48, 0x83, 0xc4, 0x10, 0x5b,
    0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x06, 0xc7, 0x06, 0x01, 0x00,
    0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0xeb, 0xee, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x85, 0xff, 0x74, 0x02, 0x89, 0xf8, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05, 0xb8, 0x07, 0x00, 0x00,
    0x00, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0xeb, 0xee, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x85, 0xff, 0x74, 0x05, 0xb8, 0x09, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x0f,
    0x1f, 0x44, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05, 0xb8, 0x0b, 0x00, 0x00,
    0x00, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x53, 0xbb, 0x03, 0x00,
    0x00, 0x00, 0x01, 0xc3, 0x89, 0xdf, 0xe8, 0x11, 0x00, 0x00, 0x00, 0x85,
    0xdb, 0x75, 0xf3, 0x5b, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05, 0xb8, 0x0d, 0x00, 0x00,
    0x00, 0xc3,
};

std::string decompileVoid() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(VoidCode), std::end(VoidCode));
  static constexpr uint8_t Data[8] = {0xc0, 0x10, 0x40};
  fasttest::mapBytes(Image, ".data", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  Image.Exports.push_back({"exported", 0, 0x4010d0, /*StaticOnly=*/false});
  Image.Exports.push_back({"setflag", 0, 0x401070, /*StaticOnly=*/true});
  return fasttest::decompile(Image, {{0x401000, "main"},
                                     {0x401070, "setflag"},
                                     {0x401080, "forward"},
                                     {0x401090, "value"},
                                     {0x4010a0, "inner"},
                                     {0x4010b0, "outer"},
                                     {0x4010c0, "taken"},
                                     {0x4010d0, "exported"},
                                     {0x4010e0, "looped"},
                                     {0x401100, "again"}});
}

/// Whether \p Function returns a value anywhere.
bool returnsAValue(const std::string &Function) {
  for (size_t At = Function.find("return"); At != std::string::npos;
       At = Function.find("return", At + 1))
    if (Function.compare(At, 7, "return;") != 0)
      return true;
  return false;
}

TEST(FastDecompile, ASelectedRecursiveFunctionCannotExcludeUnseenCallers) {
  // caller uses the result. The recursive call inside selected discards it.
  const uint8_t Code[] = {0xe8, 0x0b, 0,    0,    0,    0x83, 0xc0, 1,
                          0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
                          0x85, 0xff, 0x74, 9,    0xff, 0xcf, 0xe8, 0xf5,
                          0xff, 0xff, 0xff, 0x31, 0xc0, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const va_t Selected = Image.Entry + 16;
  const std::vector<std::pair<va_t, std::string>> Listed = {
      {Image.Entry, "caller"}, {Selected, "selected"}};
  EXPECT_TRUE(returnsAValue(
      functionText(fasttest::decompile(Image, Listed), "selected")));
  fast::FastDecompileOutput Output;
  auto Error = fast::fastDecompileFunction(Image, Listed, Selected, Output);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Output.Functions.size(), 1u);
  EXPECT_TRUE(returnsAValue(Output.Functions.front().Text))
      << Output.Functions.front().Text;
}

// A function no caller reads the result of, that leaves the result register
// as its caller had it, returns nothing; a zeroing of the register after
// the call reads nothing. A function that only jumps to one that returns
// nothing returns nothing too, and its jump ends the path. Returning
// nothing, each ends where its text does: the store's branch and the path
// around it join at the end, and no `return` is written there or in the
// branch.
TEST(FastDecompile, ReturnsNothingWhereNoCallerReadsWhatItLeaves) {
  const std::string Text = decompileVoid();
  const std::string Setflag = functionText(Text, "setflag");
  EXPECT_FALSE(returnsAValue(Setflag)) << Setflag;
  EXPECT_NE(Setflag.find("        *rsi = 1;\n"), std::string::npos) << Setflag;
  EXPECT_EQ(Setflag.find("return"), std::string::npos) << Setflag;
  const std::string Forward = functionText(Text, "forward");
  EXPECT_FALSE(returnsAValue(Forward)) << Forward;
  EXPECT_NE(Forward.find("setflag("), std::string::npos) << Forward;
  EXPECT_EQ(Forward.find("return"), std::string::npos) << Forward;
}

/// How many times \p Line is written in \p Function.
size_t timesWritten(const std::string &Function, llvm::StringRef Line) {
  size_t Count = 0;
  for (size_t At = Function.find(Line.str()); At != std::string::npos;
       At = Function.find(Line.str(), At + 1))
    ++Count;
  return Count;
}

/// The text of each function of x86-64 code at 0x401000.
std::string
decompileCode(llvm::ArrayRef<uint8_t> Code,
              const std::vector<std::pair<va_t, std::string>> &Functions,
              va_t Entry = 0x401000, llvm::ArrayRef<uint8_t> Data = {}) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  if (!Data.empty())
    fasttest::mapBytes(Image, ".data", 0x402000,
                       SegmentFlags::Readable | SegmentFlags::Writable,
                       Data.begin(), Data.end());
  return fasttest::decompile(Image, Functions);
}

// A function's heading opens with the type its returns give back: `void`
// where none gives a value, the widest integer among them as their text
// types it, the floating format where what is returned is floating, and
// the whole result register where a jump hands back what another function
// returns.
//
//   none:   ret
//   narrow: mov $7, %eax; ret
//   wide:   lea 1(%rdi), %rax; ret
//   real:   movsd (%rdi), %xmm0; ret
//   jumps:  jmp wide
TEST(FastDecompile, AHeadingOpensWithTheTypeItsReturnsGive) {
  const uint8_t Code[] = {0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
                          0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc,
                          0x48, 0x8d, 0x47, 0x01, 0xc3, 0xcc, 0xcc, 0xcc,
                          0xf2, 0x0f, 0x10, 0x07, 0xc3, 0xcc, 0xcc, 0xcc,
                          0xe9, 0xeb, 0xff, 0xff, 0xff, 0xcc, 0xcc, 0xcc};
  const std::string Text = decompileCode(Code, {{0x401000, "none"},
                                                {0x401008, "narrow"},
                                                {0x401010, "wide"},
                                                {0x401018, "real"},
                                                {0x401020, "jumps"}});
  EXPECT_NE(Text.find("\nvoid none()\n{\n}\n"), std::string::npos) << Text;
  EXPECT_NE(Text.find("\nuint32_t narrow()\n{\n    return 7;\n}\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\nuint64_t wide(uint64_t rdi)\n{\n"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\ndouble real(void *rdi)\n{\n"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\nuint64_t jumps(uint64_t rdi)\n{\n"), std::string::npos)
      << Text;
}

// A conditional move chooses between two values. Where the one it gives
// when its condition fails is a number and the other is a name or a number,
// the text is the two statements a source usually has for it: the number
// assigned, and the other value assigned under the condition. Any other
// choice stays one conditional expression, as one between two addresses of
// the image does.
//
//   clamp:  xor %eax, %eax; test %esi, %esi; cmovns %esi, %eax; ret
//   pick:   mov %edi, %eax; test %esi, %esi; cmovne %edx, %eax; ret
//   next:   xor %eax, %eax; lea 1(%rdi), %ecx; test %esi, %esi;
//           cmovne %ecx, %eax; ret
//   either: mov $5, %eax; mov $9, %ecx; test %edi, %edi; cmovne %ecx, %eax;
//           ret
//   names:  lea clamp(%rip), %rax; lea pick(%rip), %rdx; test %edi, %edi;
//           cmovne %rdx, %rax; ret
TEST(FastDecompile, AChoiceOfANumberWhereItsConditionFailsIsTwoStatements) {
  const uint8_t Code[] = {
      0x31, 0xc0, 0x85, 0xf6, 0x0f, 0x49, 0xc6, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x89, 0xf8, 0x85, 0xf6, 0x0f, 0x45,
      0xc2, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x31,
      0xc0, 0x8d, 0x4f, 0x01, 0x85, 0xf6, 0x0f, 0x45, 0xc1, 0xc3, 0x90,
      0x90, 0x90, 0x90, 0x90, 0xb8, 0x05, 0x00, 0x00, 0x00, 0xb9, 0x09,
      0x00, 0x00, 0x00, 0x85, 0xff, 0x0f, 0x45, 0xc1, 0xc3, 0x48, 0x8d,
      0x05, 0xb9, 0xff, 0xff, 0xff, 0x48, 0x8d, 0x15, 0xc2, 0xff, 0xff,
      0xff, 0x85, 0xff, 0x48, 0x0f, 0x45, 0xc2, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "clamp"},
                                                {0x401010, "pick"},
                                                {0x401020, "next"},
                                                {0x401030, "either"},
                                                {0x401040, "names"}});
  const std::string Clamp = functionText(Text, "clamp");
  EXPECT_NE(Clamp.find("    uint32_t v1 = 0;\n"
                       "    if ((int32_t)rsi >= 0) v1 = rsi;\n"
                       "    return v1;\n"),
            std::string::npos)
      << Text;
  const std::string Either = functionText(Text, "either");
  EXPECT_NE(Either.find("    uint32_t v1 = 5;\n"
                        "    if (rdi != 0) v1 = 9;\n"
                        "    return v1;\n"),
            std::string::npos)
      << Text;
  // A register where the condition fails: one expression.
  const std::string Pick = functionText(Text, "pick");
  EXPECT_NE(Pick.find("    return rsi != 0 ? rdx : rdi;\n"), std::string::npos)
      << Text;
  // A value computed where it holds: one expression.
  const std::string Next = functionText(Text, "next");
  EXPECT_NE(Next.find("    return rsi != 0 ? rdi + 1 : 0;\n"),
            std::string::npos)
      << Text;
  // An address where the condition fails: one expression.
  const std::string Names = functionText(Text, "names");
  EXPECT_NE(Names.find("    return rdi != 0 ? &pick : &clamp;\n"),
            std::string::npos)
      << Text;
}

// A byte written through what a landing pad starts with in an argument
// register says nothing of the parameter: it stays the number the function
// reads it as.
TEST(FastDecompile, AByteThroughWhatALandingPadStartsWithIsNoPointerParameter) {
  static constexpr uint8_t Code[] = {
      0x53,                         // 0x401000 f: push rbx
      0x48, 0x89, 0xd3,             //   mov rbx, rdx
      0xe8, 0x17, 0,    0,    0,    //   call g
      0x48, 0x89, 0xd8,             //   mov rax, rbx
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0xc6, 0x02, 0x00,             // 0x40100e pad: mov byte [rdx], 0
      0x0f, 0x0b,                   //   ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc,             // to 0x401020
      0xc3,                         // 0x401020 g: ret
  };
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x401013, {{0x401004, 0x401009}}, 0x40100e});
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "f"}, {0x401020, "g"}});
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("f(uint64_t rdi, uint64_t rsi, uint64_t rdx)\n"),
            std::string::npos)
      << Out;
  EXPECT_NE(F.find("*(uint8_t *)eh_selector = 0;"), std::string::npos) << Out;
}

// A parameter the heading declares narrower than its register names only
// the low bytes of what the text assigns it. A test at the end of the block
// that reads the whole assigned value reads the value, not the name: the
// name would cut it to the parameter's width.
//
//   mov %edi, (%rdx); lea 8(%rsi), %rdi; cmp %rcx, %rdi; je 1f;
//   mov %edi, %eax; ret; 1: xor %eax, %eax; ret
TEST(FastDecompile, ANarrowParameterIsNoNameForAWiderValueItIsAssigned) {
  const uint8_t Code[] = {0x89, 0x3a, 0x48, 0x8d, 0x7e, 0x08, 0x48, 0x39, 0xcf,
                          0x74, 0x03, 0x89, 0xf8, 0xc3, 0x31, 0xc0, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "f"}});
  const std::string F = functionText(Text, "f");
  EXPECT_NE(
      F.find("f(uint32_t rdi, uint64_t rsi, uint32_t *rdx, uint64_t rcx)"),
      std::string::npos)
      << Text;
  EXPECT_NE(F.find("    *rdx = rdi;\n    rdi = rsi + 8;\n"
                   "    if (rsi + 8 == rcx) {"),
            std::string::npos)
      << Text;
  EXPECT_NE(F.find("    return rdi;\n"), std::string::npos) << Text;
}

// What a landing pad starts with in an argument register, as the selector
// of the exception, is no read of the parameter: the parameter is as wide
// as the function reads it, and the selector as wide as its register.
TEST(FastDecompile, WhatALandingPadStartsWithIsNoReadOfAParameter) {
  static constexpr uint8_t Code[] = {
      0x53,                         // 0x401000 f: push rbx
      0x89, 0xd3,                   //   mov ebx, edx
      0xe8, 0x28, 0,    0,    0,    //   call g
      0x89, 0xd8,                   //   mov eax, ebx
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x89, 0xc7,             // 0x40100c pad: mov rdi, rax
      0x83, 0xfa, 0x01,             //   cmp edx, 1
      0x75, 0x05,                   //   jne 0x401019
      0xe8, 0x27, 0,    0,    0,    //   call h
      0x0f, 0x0b,                   // 0x401019: ud2
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc,                         // to 0x401030
      0xc3,                         // 0x401030 g: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, // to 0x401040
      0x48, 0x89, 0xf8,             // 0x401040 h: mov rax, rdi
      0xc3,                         //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   // to 0x401050
      0x53,                         // 0x401050 f2: push rbx
      0x89, 0xd3,                   //   mov ebx, edx
      0xe8, 0xd8, 0xff, 0xff, 0xff, //   call g
      0x89, 0xd8,                   //   mov eax, ebx
      0x5b,                         //   pop rbx
      0xc3,                         //   ret
      0x48, 0x89, 0xc7,             // 0x40105c pad: mov rdi, rax
      0x48, 0x83, 0xfa, 0x01,       //   cmp rdx, 1
      0x75, 0x05,                   //   jne 0x40106a
      0xe8, 0xd6, 0xff, 0xff, 0xff, //   call h
      0x0f, 0x0b,                   // 0x40106a: ud2
  };
  BinaryImage Image = sysvCaller(Code, "puts");
  landsAt(Image, {0x401000, 0x40101b, {{0x401003, 0x401008}}, 0x40100c});
  landsAt(Image, {0x401050, 0x40106c, {{0x401053, 0x401058}}, 0x40105c});
  const std::string Out = fasttest::decompile(
      Image,
      {{0x401000, "f"}, {0x401030, "g"}, {0x401040, "h"}, {0x401050, "f2"}});
  // The pad reads four bytes of the selector, as the function does of its
  // parameter: only the parameter is declared that wide.
  const std::string F = fasttest::functionText(Out, "f");
  EXPECT_NE(F.find("f(uint64_t rdi, uint64_t rsi, uint32_t rdx)\n"),
            std::string::npos)
      << Out;
  EXPECT_NE(F.find("(uint32_t)eh_selector"), std::string::npos) << Out;
  // The pad reads the whole selector: the parameter is no wider for it.
  const std::string F2 = fasttest::functionText(Out, "f2");
  EXPECT_NE(F2.find("f2(uint64_t rdi, uint64_t rsi, uint32_t rdx)\n"),
            std::string::npos)
      << Out;
  EXPECT_NE(F2.find("eh_selector"), std::string::npos) << Out;
  EXPECT_EQ(F2.find("(uint32_t)eh_selector"), std::string::npos) << Out;
}

// A parameter all of whose reads are of its low bytes is a parameter of
// that width, and the text reads its name without a cast, also where the
// text assigns it. One the function reads whole anywhere, or passes on
// whole, keeps the width of its register; so does a register the function
// is not entered with a value in, which the heading lists for its position.
//
//   low4:    mov %edi, %eax; add $1, %eax; ret
//   low1:    movzx %dil, %eax; ret
//   both:    mov %edi, %eax; add %rdi, %rax; ret
//   steps:   1: add $1, %edi; cmp $10, %edi; jb 1b; mov %edi, %eax; ret
//   passes:  jmp low4
//   scratch: mov $3, %esi; 1: sub $1, %esi; jnz 1b; mov %edx, %eax; ret
//   keeps:   test %edi, %edi; mov %rdi, %rax; jz 1f; add $1, %rax; 1: ret
TEST(FastDecompile, AParameterReadAtItsLowBytesIsThatWide) {
  const uint8_t Code[] = {
      0x89, 0xf8, 0x83, 0xc0, 0x01, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x40, 0x0f, 0xb6, 0xc7, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x89, 0xf8, 0x48, 0x01,
      0xf8, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x83, 0xc7, 0x01, 0x83, 0xff, 0x0a, 0x72, 0xf8, 0x89, 0xf8, 0xc3, 0x90,
      0x90, 0x90, 0x90, 0x90, 0xe9, 0xbb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xbe, 0x03, 0x00, 0x00,
      0x00, 0x83, 0xee, 0x01, 0x75, 0xfb, 0x89, 0xd0, 0xc3, 0x90, 0x90, 0x90,
      0x85, 0xff, 0x48, 0x89, 0xf8, 0x74, 0x04, 0x48, 0x83, 0xc0, 0x01, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "low4"},
                                                {0x401010, "low1"},
                                                {0x401020, "both"},
                                                {0x401030, "steps"},
                                                {0x401040, "passes"},
                                                {0x401050, "scratch"},
                                                {0x401060, "keeps"}});
  const std::string Low4 = functionText(Text, "low4");
  EXPECT_NE(Low4.find("low4(uint32_t rdi)\n{\n    return rdi + 1;\n}"),
            std::string::npos)
      << Text;
  const std::string Low1 = functionText(Text, "low1");
  EXPECT_NE(Low1.find("low1(uint8_t rdi)\n{\n    return rdi;\n}"),
            std::string::npos)
      << Text;
  // Read whole once: as wide as the register, and cast where it is cut.
  const std::string Both = functionText(Text, "both");
  EXPECT_NE(Both.find("both(uint64_t rdi)\n"), std::string::npos) << Text;
  EXPECT_NE(Both.find("return (uint32_t)rdi + rdi;"), std::string::npos)
      << Text;
  // Assigned by the text, and read at four bytes after that too.
  const std::string Steps = functionText(Text, "steps");
  EXPECT_NE(Steps.find("steps(uint32_t rdi)\n"), std::string::npos) << Text;
  EXPECT_NE(Steps.find("uint32_t v1 = rdi + 1;\n        rdi = v1;"),
            std::string::npos)
      << Text;
  EXPECT_NE(Steps.find("    return rdi;\n"), std::string::npos) << Text;
  // Passed on whole to the function it jumps to, which reads four bytes
  // of it.
  const std::string Passes = functionText(Text, "passes");
  EXPECT_NE(Passes.find("passes(uint32_t rdi)\n"), std::string::npos) << Text;
  EXPECT_NE(Passes.find("low4(rdi); // jumps there"), std::string::npos)
      << Text;
  // Written before it is read: no value the function is entered with.
  const std::string Scratch = functionText(Text, "scratch");
  EXPECT_NE(Scratch.find("scratch(uint64_t rdi, uint64_t rsi, uint32_t rdx)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Scratch.find("(uint32_t)rsi - 1"), std::string::npos) << Text;
  EXPECT_NE(Scratch.find("    return rdx;\n"), std::string::npos) << Text;
  // Left whole in another register for a later block.
  const std::string Keeps = functionText(Text, "keeps");
  EXPECT_NE(Keeps.find("keeps(uint64_t rdi)\n"), std::string::npos) << Text;
  EXPECT_NE(Keeps.find("(uint32_t)rdi"), std::string::npos) << Text;
}

// The name of a slot says where it lies. Where the function points the
// frame pointer at the word it saved the caller's in, slots are counted
// from there, as the listing names them; elsewhere from the stack pointer
// the function starts with.
//
//   frame:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; lea -12(%rbp), %rdi;
//           call h; mov -12(%rbp), %eax; leave; ret
//   enters: the same with enter $16, $0
//   own:    push %rbp; mov %rsp, %rbp; mov %rbp, %rdi; call h; pop %rbp; ret
//   deeper: as frame, behind a push %rbx, so that %rbp points lower
//   holds:  push %rbp; mov %rdi, %rbp; sub $16, %rsp; lea 4(%rsp), %rdi;
//           call h; mov 4(%rsp), %eax; add %ebp, %eax; add $16, %rsp;
//           pop %rbp; ret
//   none:   sub $24, %rsp; lea 12(%rsp), %rdi; call h; mov 12(%rsp), %eax;
//           add $24, %rsp; ret
//   h:      movb $1, (%rdi); ret
TEST(FastDecompile, SlotsAreCountedFromWhereTheFramePointerPoints) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x8d, 0x7d, 0xf4,
      0xe8, 0xaf, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xf4, 0xc9, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc8, 0x10, 0x00, 0x00,
      0x48, 0x8d, 0x7d, 0xf4, 0xe8, 0x93, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xf4,
      0xc9, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0xef, 0xe8,
      0x74, 0x00, 0x00, 0x00, 0x5d, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
      0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x1f, 0x00,
      0x53, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x7d,
      0xf4, 0xe8, 0x4e, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xf4, 0xc9, 0x5b, 0xc3,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xfd,
      0x48, 0x83, 0xec, 0x10, 0x48, 0x8d, 0x7c, 0x24, 0x04, 0xe8, 0x2e, 0x00,
      0x00, 0x00, 0x8b, 0x44, 0x24, 0x04, 0x01, 0xe8, 0x48, 0x83, 0xc4, 0x10,
      0x5d, 0xc3, 0x66, 0x90, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x7c, 0x24,
      0x0c, 0xe8, 0x12, 0x00, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x0c, 0x48, 0x83,
      0xc4, 0x18, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xc6, 0x07, 0x01, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "frame"},
                                                {0x401020, "enters"},
                                                {0x401040, "own"},
                                                {0x401060, "deeper"},
                                                {0x401080, "holds"},
                                                {0x4010a0, "none"},
                                                {0x4010c0, "h"}});
  for (const auto &[Name, Slot] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"frame", "var_C"},
           {"enters", "var_C"},
           {"deeper", "local_1c"},
           {"holds", "local_14"},
           {"none", "local_c"}}) {
    SCOPED_TRACE(Name);
    const std::string Function = functionText(Text, Name);
    const std::string Slots = Slot;
    EXPECT_NE(Function.find("    uint32_t " + Slots + ";\n"), std::string::npos)
        << Text;
    EXPECT_NE(Function.find("h(&" + Slots + ");"), std::string::npos) << Text;
    EXPECT_NE(Function.find("return " + Slots), std::string::npos) << Text;
  }
  // The word the frame pointer points to is the caller's.
  EXPECT_NE(functionText(Text, "own").find("h(&var_s0);"), std::string::npos)
      << Text;
}

// The operations of a long function are given back before its text is
// written: where they leave the frame pointer is read before that, however
// far into the block the function starts with.
//
//   late: push %rbp; paddd %xmm1, %xmm0 (400 times); mov %rsp, %rbp;
//         sub $16, %rsp; lea -12(%rbp), %rdi; call h; mov -12(%rbp), %eax;
//         leave; ret
//   h:    movb $1, (%rdi); ret
TEST(FastDecompile, AFramePointerSetLateInALongFunctionStillNamesItsSlots) {
  std::vector<uint8_t> Code = {0x55};
  for (unsigned I = 0; I < 400; ++I)
    Code.insert(Code.end(), {0x66, 0x0f, 0xfe, 0xc1});
  // Every one of them takes an operation for each lane at the least.
  static_assert(400 * 4 > fast::limits::kRetainedWalkChunks *
                              fast::limits::kWalkChunkOperations);
  Code.insert(Code.end(),
              {0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x8d, 0x7d, 0xf4,
               0xe8, 0x05, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xf4, 0xc9, 0xc3});
  const uint64_t Next = 0x401000 + Code.size();
  Code.insert(Code.end(), {0xc6, 0x07, 0x01, 0xc3});
  const std::string Text =
      decompileCode(Code, {{0x401000, "late"}, {Next, "h"}});
  const std::string Late = functionText(Text, "late");
  EXPECT_NE(Late.find("    uint32_t var_C;\n"), std::string::npos) << Text;
  EXPECT_NE(Late.find("h(&var_C);"), std::string::npos) << Text;
  EXPECT_NE(Late.find("return var_C;"), std::string::npos) << Text;
}

// An object the function only hands out by its address is declared as the
// bytes from there up to the next slot or object of the frame: an integer
// where those are one's, and an array otherwise, whose name is its address.
//
//   buffer: sub $0x108, %rsp; mov %rsp, %rdi; call h; add $0x108, %rsp; ret
//   mixed:  push %rbp; mov %rsp, %rbp; sub $0x20, %rsp; lea -0x14(%rbp), %rdi;
//           lea -0x10(%rbp), %rsi; lea -1(%rbp), %rdx; call k;
//           mov -4(%rbp), %ax; movzwl %ax, %eax; leave; ret
//   keeps:  push %rbx; sub $0x20, %rsp; lea 8(%rsp), %rbx; mov %rbx, %rdi;
//           call h; mov %rbx, %rax; sub %rsp, %rax; add $0x20, %rsp;
//           pop %rbx; ret
//   inside: sub $0x18, %rsp; mov %rdi, 8(%rsp); lea 12(%rsp), %rdi; call h;
//           mov 8(%rsp), %rax; add $0x18, %rsp; ret
TEST(FastDecompile, AnObjectOnlyItsAddressNamesIsDeclared) {
  static constexpr uint8_t Code[] = {
      0x48, 0x81, 0xec, 0x08, 0x01, 0x00, 0x00, 0x48, 0x89, 0xe7, 0xe8, 0x91,
      0x00, 0x00, 0x00, 0x48, 0x81, 0xc4, 0x08, 0x01, 0x00, 0x00, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x20, 0x48, 0x8d, 0x7d, 0xec, 0x48, 0x8d, 0x75, 0xf0,
      0x48, 0x8d, 0x55, 0xff, 0xe8, 0x77, 0x00, 0x00, 0x00, 0x66, 0x8b, 0x45,
      0xfc, 0x0f, 0xb7, 0xc0, 0xc9, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
      0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x66, 0x66,
      0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8d, 0x5c, 0x24, 0x08, 0x48, 0x89,
      0xdf, 0xe8, 0x2e, 0x00, 0x00, 0x00, 0x48, 0x89, 0xd8, 0x48, 0x29, 0xe0,
      0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0x66, 0x90, 0x48, 0x83, 0xec, 0x18,
      0x48, 0x89, 0x7c, 0x24, 0x08, 0x48, 0x8d, 0x7c, 0x24, 0x0c, 0xe8, 0x0d,
      0x00, 0x00, 0x00, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x18,
      0xc3, 0x0f, 0x1f, 0x00, 0xc6, 0x07, 0x00, 0xc3, 0x66, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x07, 0x00, 0x00,
      0x00, 0x00, 0xc6, 0x06, 0x00, 0xc6, 0x02, 0x00, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "buffer"},
                                                {0x401020, "mixed"},
                                                {0x401060, "keeps"},
                                                {0x401080, "inside"},
                                                {0x4010a0, "h"},
                                                {0x4010b0, "k"}});
  const std::string Buffer = functionText(Text, "buffer");
  EXPECT_NE(Buffer.find("    uint8_t local_108[264];\n    h(local_108);\n"),
            std::string::npos)
      << Text;
  const std::string Mixed = functionText(Text, "mixed");
  EXPECT_NE(Mixed.find("    uint32_t var_14;\n    uint8_t var_10[12];\n"
                       "    uint16_t var_4;\n    uint8_t var_1;\n"
                       "    k(&var_14, var_10, &var_1);\n"),
            std::string::npos)
      << Text;
  // The register saved for the caller bounds an object as a variable does.
  const std::string Keeps = functionText(Text, "keeps");
  EXPECT_NE(Keeps.find("    uint8_t local_20[24];\n"), std::string::npos)
      << Text;
  EXPECT_NE(Keeps.find("h(local_20);\n"), std::string::npos) << Text;
  // Part of a variable is no object of its own.
  const std::string Inside = functionText(Text, "inside");
  EXPECT_NE(Inside.find("h(&local_c);\n"), std::string::npos) << Text;
  EXPECT_EQ(Inside.find("local_c;"), std::string::npos) << Text;
}

// The lines of a function's page say which instructions they show wherever
// the declared arrays leave their addresses shorter. A symbol's own name
// keeps every byte it has, also the one that marks those addresses while the
// text is written.
TEST(FastDecompile, NamesOfArraysMoveNoLineOfAPage) {
  constexpr unsigned Calls = 64;
  std::vector<uint8_t> Code = {0x48, 0x81, 0xec, 0x08, 0x01, 0x00, 0x00};
  const size_t Callee = Code.size() + 8 * Calls + 8;
  for (unsigned K = 0; K < Calls; ++K) {
    Code.insert(Code.end(), {0x48, 0x89, 0xe7, 0xe8}); // mov rdi, rsp; call h
    const auto Displacement = static_cast<uint32_t>(Callee - Code.size() - 4);
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code.push_back(static_cast<uint8_t>(Displacement >> (8 * Byte)));
  }
  // add rsp, 0x108; ret; h: mov byte [rdi], 0; ret
  Code.insert(Code.end(), {0x48, 0x81, 0xc4, 0x08, 0x01, 0x00, 0x00, 0xc3});
  ASSERT_EQ(Code.size(), Callee);
  Code.insert(Code.end(), {0xc6, 0x07, 0x00, 0xc3});
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  fast::FastDecompileOutput Output;
  llvm::Error Failure = fast::fastDecompileFunction(
      Image, {{0x401000, "many"}, {0x401000 + Callee, "\1h"}}, 0x401000,
      Output);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  ASSERT_EQ(Output.Functions.size(), 1u);
  const auto &Many = Output.Functions.front();
  llvm::SmallVector<llvm::StringRef, 80> Lines;
  llvm::StringRef(Many.Text).split(Lines, '\n');
  unsigned Found = 0;
  for (const auto &[Line, Address] : Many.Lines) {
    if (Address < 0x401007 || Address >= 0x401007 + 8 * Calls)
      continue;
    ASSERT_LT(Line, Lines.size());
    EXPECT_TRUE(Lines[Line].ends_with("\1h(local_108);")) << Many.Text;
    ++Found;
  }
  EXPECT_EQ(Found, Calls) << Many.Text;
}

// Code compiled without optimization starts a function by storing each
// parameter in a slot of its frame, and reads and writes the slot from
// then on. Such a slot is the parameter: the heading names the parameter
// as the slot, with the register it arrives in after it, and the text
// writes no store and no local for it.
//
//   bump:   push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp); mov -4(%rbp), %eax;
//           add $1, %eax; pop %rbp; ret
//   count:  push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp); jmp 2f;
//           1: subl $1, -4(%rbp); 2: cmpl $0, -4(%rbp); jg 1b;
//           mov -4(%rbp), %eax; pop %rbp; ret
//   stale:  push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp); addl $5, -4(%rbp);
//           mov %edi, %eax; add -4(%rbp), %eax; pop %rbp; ret
//   addr:   push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %edi, -4(%rbp);
//           lea -4(%rbp), %rdi; call h; mov -4(%rbp), %eax; leave; ret
//   kept:   push %rbp; mov %rsp, %rbp; push %rbx; sub $24, %rsp;
//           mov %edi, -20(%rbp); mov %edi, %ebx; call g; mov -20(%rbp), %eax;
//           add %ebx, %eax; mov -8(%rbp), %rbx; leave; ret
//   widths: push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp);
//           movzbl -4(%rbp), %eax; pop %rbp; ret
//   live:   push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp); test %esi, %esi;
//           je 1f; mov -4(%rbp), %eax; pop %rbp; ret; 1: mov %edi, %eax;
//           pop %rbp; ret
//   g:      ret
//   h:      movl $7, (%rdi); ret
//   early:  mov -12(%rsp), %eax; mov %edi, -12(%rsp); add -12(%rsp), %eax; ret
//   twice:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %edi, -4(%rbp);
//           mov %edi, -8(%rbp); call g; subl $1, -8(%rbp); mov -4(%rbp), %eax;
//           add -8(%rbp), %eax; leave; ret
//   carry:  push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp); mov %edi, %eax;
//           test %esi, %esi; je 1f; add $1, %eax; 1: add -4(%rbp), %eax;
//           pop %rbp; ret
//   later:  push %rbp; mov %rsp, %rbp; push %rbx; sub $24, %rsp;
//           mov %edi, -20(%rbp); mov %edi, %ebx; call g; test %eax, %eax;
//           je 1f; add $1, %ebx; 1: mov -20(%rbp), %eax; add %ebx, %eax;
//           mov -8(%rbp), %rbx; leave; ret
TEST(FastDecompile, AParameterKeptInAFrameSlotIsThatSlot) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0x8b, 0x45, 0xfc, 0x83, 0xc0,
      0x01, 0x5d, 0xc3, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0xeb,
      0x04, 0x83, 0x6d, 0xfc, 0x01, 0x83, 0x7d, 0xfc, 0x00, 0x7f, 0xf6, 0x8b,
      0x45, 0xfc, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0x83,
      0x45, 0xfc, 0x05, 0x89, 0xf8, 0x03, 0x45, 0xfc, 0x5d, 0xc3, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0x89, 0x7d, 0xfc, 0x48, 0x8d, 0x7d, 0xfc, 0xe8, 0x74, 0x00, 0x00, 0x00,
      0x8b, 0x45, 0xfc, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x18, 0x89, 0x7d, 0xec,
      0x89, 0xfb, 0xe8, 0x4d, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xec, 0x01, 0xd8,
      0x48, 0x8b, 0x5d, 0xf8, 0xc9, 0xc3, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0x89, 0x7d, 0xfc, 0x0f, 0xb6, 0x45, 0xfc, 0x5d, 0xc3, 0x90, 0x90, 0x90,
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0x85, 0xf6, 0x74, 0x05, 0x8b,
      0x45, 0xfc, 0x5d, 0xc3, 0x89, 0xf8, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc7, 0x07, 0x07, 0x00,
      0x00, 0x00, 0xc3, 0x90, 0x8b, 0x44, 0x24, 0xf4, 0x89, 0x7c, 0x24, 0xf4,
      0x03, 0x44, 0x24, 0xf4, 0xc3, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x10, 0x89, 0x7d, 0xfc, 0x89, 0x7d, 0xf8, 0xe8, 0xcd,
      0xff, 0xff, 0xff, 0x83, 0x6d, 0xf8, 0x01, 0x8b, 0x45, 0xfc, 0x03, 0x45,
      0xf8, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0x89, 0x7d, 0xfc, 0x89, 0xf8, 0x85, 0xf6, 0x74, 0x03, 0x83, 0xc0, 0x01,
      0x03, 0x45, 0xfc, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec,
      0x18, 0x89, 0x7d, 0xec, 0x89, 0xfb, 0xe8, 0x7d, 0xff, 0xff, 0xff, 0x85,
      0xc0, 0x74, 0x03, 0x83, 0xc3, 0x01, 0x8b, 0x45, 0xec, 0x01, 0xd8, 0x48,
      0x8b, 0x5d, 0xf8, 0xc9, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "bump"},
                                                {0x401010, "count"},
                                                {0x401040, "stale"},
                                                {0x401070, "addr"},
                                                {0x401090, "kept"},
                                                {0x4010b0, "widths"},
                                                {0x4010c0, "live"},
                                                {0x4010f0, "g"},
                                                {0x4010f8, "h"},
                                                {0x401100, "early"},
                                                {0x401110, "twice"},
                                                {0x401140, "carry"},
                                                {0x401160, "later"}});
  EXPECT_NE(functionText(Text, "bump")
                .find("bump(uint32_t var_4 /* rdi */)\n{\n"
                      "    return var_4 + 1;\n}"),
            std::string::npos)
      << Text;
  // The function changes the parameter where it writes the slot.
  const std::string Count = functionText(Text, "count");
  EXPECT_NE(Count.find("count(uint32_t var_4 /* rdi */)\n"), std::string::npos)
      << Text;
  EXPECT_NE(Count.find("var_4 = var_4 - 1;"), std::string::npos) << Text;
  EXPECT_NE(Count.find("    return var_4;\n"), std::string::npos) << Text;
  EXPECT_EQ(Count.find("uint32_t var_4;"), std::string::npos) << Text;
  EXPECT_EQ(Count.find("rdi;"), std::string::npos) << Text;
  // The address of the slot is the address of the parameter.
  const std::string Addr = functionText(Text, "addr");
  EXPECT_NE(Addr.find("{\n    h(&var_4);\n    return var_4;\n}"),
            std::string::npos)
      << Text;
  // The register is read after the slot was given another value: the two
  // are not one variable.
  const std::string Stale = functionText(Text, "stale");
  EXPECT_NE(Stale.find("stale(uint32_t rdi)\n{\n    uint32_t var_4;\n"
                       "    var_4 = rdi;\n    var_4 = rdi + 5;\n"
                       "    return rdi + var_4;\n}"),
            std::string::npos)
      << Text;
  // And after a call, which may have changed the slot.
  const std::string Kept = functionText(Text, "kept");
  EXPECT_NE(Kept.find("    var_14 = rdi;\n"), std::string::npos) << Text;
  EXPECT_NE(Kept.find("return var_14 + rdi;"), std::string::npos) << Text;
  // A slot read at another width than the parameter's is no such variable.
  const std::string Widths = functionText(Text, "widths");
  EXPECT_NE(Widths.find("*(uint32_t *)&var_4 = rdi;"), std::string::npos)
      << Text;
  // A later block reads the register under its name.
  const std::string Live = functionText(Text, "live");
  EXPECT_NE(Live.find("    var_4 = rdi;\n"), std::string::npos) << Text;
  EXPECT_NE(Live.find("return var_4;"), std::string::npos) << Text;
  // The slot is read before the parameter is stored in it.
  const std::string Early = functionText(Text, "early");
  EXPECT_NE(Early.find("uint32_t v1 = local_c;\n    local_c = rdi;\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Early.find("return v1 + rdi;"), std::string::npos) << Text;
  // Stored in two slots: the first is the parameter, the second a local
  // that takes its value.
  const std::string Twice = functionText(Text, "twice");
  EXPECT_NE(Twice.find("twice(uint32_t var_4 /* rdi */)\n{\n"
                       "    uint32_t var_8;\n    var_8 = var_4;\n"
                       "    g();\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Twice.find("    var_8 = var_8 - 1;\n"
                       "    return var_8 + var_4;"),
            std::string::npos)
      << Text;
  // A copy of the register a later block reads is assigned where the entry
  // block ends, with the slot still as it was.
  const std::string Carry = functionText(Text, "carry");
  EXPECT_NE(Carry.find("carry(uint32_t var_4 /* rdi */, uint32_t rsi)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Carry.find("    rax = var_4;\n    if (rsi != 0) {"),
            std::string::npos)
      << Text;
  EXPECT_NE(Carry.find("return (uint32_t)rax + var_4;"), std::string::npos)
      << Text;
  EXPECT_EQ(Carry.find("uint32_t var_4;"), std::string::npos) << Text;
  // Such a copy is assigned after a call of the block, which may have
  // changed the slot.
  const std::string Later = functionText(Text, "later");
  EXPECT_NE(Later.find("    var_14 = rdi;\n    g();\n    rbx = rdi;\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Later.find("return var_14 + (uint32_t)rbx;"), std::string::npos)
      << Text;
}

// A value is named, or counted as so many operations deep, after the
// operands its block marked with it, whichever was marked first. The word
// the second block reads four times was read once by the block before,
// which left it one operation deep: here it has a name, and the bytes read
// through it nest no deeper than one line holds.
TEST(FastDecompile, AValueIsCountedAfterTheOperandsItsBlockMarked) {
  static constexpr uint8_t Code[] = {
      0x85, 0xf6, 0x74, 0x4c, 0x48, 0x83, 0x3c, 0x25, 0x00, 0x00, 0x50, 0x00,
      0x00, 0x74, 0x41, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x50, 0x00, 0x0f,
      0xb6, 0x00, 0x48, 0x8b, 0x14, 0x25, 0x00, 0x00, 0x50, 0x00, 0x0f, 0xb6,
      0x52, 0x01, 0xc1, 0xe2, 0x08, 0x09, 0xc2, 0x48, 0x8b, 0x04, 0x25, 0x00,
      0x00, 0x50, 0x00, 0x0f, 0xb6, 0x40, 0x02, 0xc1, 0xe0, 0x10, 0x09, 0xd0,
      0x89, 0xc2, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x50, 0x00, 0x0f, 0xb6,
      0x40, 0x03, 0xc1, 0xe0, 0x18, 0x09, 0xd0, 0xc3, 0x31, 0xc0, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "join"}});
  EXPECT_NE(Text.find("    uint64_t v1 = qword_500000;\n"
                      "    uint32_t v2 = *(uint8_t *)v1 | "
                      "*(uint8_t *)(v1 + 1) << 8 | "
                      "*(uint8_t *)(v1 + 2) << 0x10 | "
                      "(uint32_t)*(uint8_t *)(v1 + 3) << 0x18;\n"
                      "    return v2;\n"),
            std::string::npos)
      << Text;
}

// Of the two ways of a test that are both written as arms, the one the
// code keeps right after the test is the `if` where the code has the other
// laid out as its `else`.
TEST(FastDecompile,
     TheWayKeptAfterATestIsTheIfWhereTheOtherIsLaidOutAsItsElse) {
  static constexpr uint8_t Code[] = {
      0x48, 0x39, 0xf7, 0x72, 0x05, 0x48, 0x89, 0x3a, 0xeb, 0x03, 0x48, 0x89,
      0x32, 0x48, 0x89, 0xd0, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x39, 0xf7, 0x72,
      0x07, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8, 0x02, 0x00, 0x00,
      0x00, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x39, 0xf7, 0x72, 0x07, 0x48, 0x89, 0x3a,
      0x48, 0x89, 0xd0, 0xc3, 0x48, 0x89, 0x32, 0xeb, 0xf7, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0x07, 0x48, 0x89, 0x32, 0x48, 0x89, 0xd0, 0xc3, 0x48, 0x39, 0xf7,
      0x72, 0xf4, 0x48, 0x89, 0x3a, 0xeb, 0xf2, 0x66, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc9, 0x75,
      0x0c, 0x48, 0x39, 0xf7, 0x72, 0x0c, 0x48, 0x89, 0x3a, 0x48, 0x89, 0xd0,
      0xc3, 0x48, 0x89, 0x0a, 0xeb, 0x03, 0x48, 0x89, 0x32, 0x48, 0x89, 0xd0,
      0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "diamond"},
                                                       {0x401020, "tails"},
                                                       {0x401040, "moved"},
                                                       {0x401060, "lower"},
                                                       {0x401080, "other"}});
  const auto Has = [&](const char *Name, const char *Part) {
    return functionText(Text, Name).find(Part) != std::string::npos;
  };
  // The kept way ends with a jump over the taken one to where they meet.
  EXPECT_TRUE(Has("diamond", "    if (rdi >= rsi) {\n"
                             "        *(uint64_t *)rdx = rdi;\n    }\n"
                             "    else {\n"
                             "        *(uint64_t *)rdx = rsi;\n    }\n"
                             "    return (uint64_t)rdx;\n"))
      << Text;
  // Or to where the function ends: the taken way then follows the `if`.
  EXPECT_TRUE(Has("tails", "    if (rdi >= rsi) {\n        return 1;\n    }\n"
                           "    return 2;\n"))
      << Text;
  // A taken way the code keeps past where the two meet, or before the
  // test, is no `else` of the kept one: it is the `if`, as it was.
  for (const char *Name : {"moved", "lower"})
    EXPECT_TRUE(Has(Name, "    if (rdi < rsi) {\n"
                          "        *(uint64_t *)rdx = rsi;\n    }\n"
                          "    else {\n"
                          "        *(uint64_t *)rdx = rdi;\n    }\n"
                          "    return (uint64_t)rdx;\n"))
        << Text;
  // Nor is one that the block before belongs to another test's way.
  EXPECT_TRUE(Has("other", "        if (rdi < rsi) {\n"
                           "            *(uint64_t *)rdx = rsi;\n        }\n"
                           "        else {\n"
                           "            *(uint64_t *)rdx = rdi;\n"))
      << Text;
}

// A loop whose head asks whether to go on, before anything else is written
// for the loop, opens with that test.
TEST(FastDecompile, ALoopWhoseHeadOnlyTestsOpensWithTheTest) {
  static constexpr uint8_t Code[] = {
      0x8d, 0x47, 0x01, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x48, 0x39, 0xf7, 0x73, 0x09, 0x48,
      0x01, 0xf8, 0x48, 0x83, 0xc7, 0x01, 0xeb, 0xf2, 0xc3, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xc0, 0x48, 0x39, 0xf7, 0x72, 0x02, 0xeb, 0x09, 0x48, 0x01, 0xf8,
      0x48, 0x83, 0xc7, 0x01, 0xeb, 0xf0, 0x48, 0x83, 0xc0, 0x01, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xc7, 0x02,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x39, 0xf7, 0x73, 0x09, 0x48, 0x01, 0xf8,
      0x48, 0x83, 0xc7, 0x01, 0xeb, 0xec, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x39, 0xf7, 0x73, 0x0b, 0x80, 0x3f, 0x00,
      0x74, 0x06, 0x48, 0x83, 0xc7, 0x01, 0xeb, 0xf0, 0x48, 0x89, 0xf8, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x89, 0xfb, 0x48, 0x89, 0xdf, 0xe8, 0x64, 0xff, 0xff, 0xff,
      0x85, 0xc0, 0x74, 0x06, 0x48, 0x83, 0xc3, 0x01, 0xeb, 0xee, 0x48, 0x89,
      0xd8, 0x5b, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x85, 0xd2, 0x75, 0x0b,
      0x48, 0x39, 0xf7, 0x73, 0x11, 0x48, 0x83, 0xc7, 0x01, 0xeb, 0xf5, 0x48,
      0x39, 0xcf, 0x73, 0x06, 0x48, 0x83, 0xc7, 0x02, 0xeb, 0xf5, 0x48, 0x89,
      0xf8, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "g"},
                                                       {0x401010, "count"},
                                                       {0x401030, "stay"},
                                                       {0x401050, "wrote"},
                                                       {0x401070, "both"},
                                                       {0x401090, "called"},
                                                       {0x4010b0, "elsed"}});
  const auto Has = [&](const char *Name, const char *Part) {
    return functionText(Text, Name).find(Part) != std::string::npos;
  };
  // The way the jump takes leaves the loop, or the way it does not.
  EXPECT_TRUE(Has("count", "    rax = 0;\n    while (rsi > rdi) {\n"
                           "        rax = rax + rdi;\n"
                           "        rdi = rdi + 1;\n    }\n"
                           "    return rax;\n"))
      << Text;
  EXPECT_TRUE(Has("stay", "    while (rdi < rsi) {\n"
                          "        rax = rax + rdi;\n"
                          "        rdi = rdi + 1;\n    }\n"
                          "    return rax + 1;\n"))
      << Text;
  // What the head writes before its test is written each time round: the
  // test stays after it.
  EXPECT_TRUE(Has("wrote", "    while (1) {\n"
                           "        *rdx = 0;\n"
                           "        if (rsi <= rdi) break;\n"))
      << Text;
  // Tests joined into one condition open the loop together, and so does a
  // test of what a call gives.
  EXPECT_TRUE(Has("both", "    while (rsi > rdi && *rdi != 0) {\n"
                          "        rdi = rdi + 1;\n    }\n"))
      << Text;
  EXPECT_TRUE(Has("called", "    while ((uint32_t)g(rbx) != 0) {\n"
                            "        rbx = rbx + 1;\n    }\n"))
      << Text;
  EXPECT_EQ(Text.find("break;"), Text.rfind("break;")) << Text;
  // Leaving such a loop is running off its end, to what follows it: the
  // other way of a choice it ends is an `else`.
  EXPECT_TRUE(Has("elsed", "    if (rdx != 0) {\n"
                           "        while (rcx > rdi) {\n"
                           "            rdi = rdi + 2;\n        }\n    }\n"
                           "    else {\n"
                           "        while (rsi > rdi) {\n"
                           "            rdi = rdi + 1;\n        }\n    }\n"
                           "    return rdi;\n"))
      << Text;
}

// The first two uses of the sum can stop at the slot holding the load.
// Once the slot is overwritten, the last use still needs the original
// read, even if the output buffer aliases the input.
TEST(FastDecompile, ASharedSumKeepsItsLoadAcrossAFrameSlotOverwrite) {
  static constexpr uint8_t Code[] = {
      0x4c, 0x8b, 0x17,             // mov r10, [rdi]
      0x4c, 0x89, 0x54, 0x24, 0xf8, // mov [rsp - 8], r10
      0x49, 0x8d, 0x42, 5,          // lea rax, [r10 + 5]
      0x48, 0x89, 0x06,             // mov [rsi], rax
      0x48, 0x89, 0x46, 8,          // mov [rsi + 8], rax
      0x48, 0x8b, 0x4c, 0x24, 0xf8, // mov rcx, [rsp - 8]
      0x48, 0x89, 0x4e, 16,         // mov [rsi + 16], rcx
      0x48, 0x89, 0x54, 0x24, 0xf8, // mov [rsp - 8], rdx
      0x48, 0x89, 0x46, 24,         // mov [rsi + 24], rax
      0x48, 0x03, 0x44, 0x24, 0xf8, // add rax, [rsp - 8]
      0xc3};
  const auto Image = sourcesImage(Code);
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "keep_sample"}});
  EXPECT_NE(Text.find("uint64_t v1 = *(uint64_t *)rdi;\n"
                      "    local_8 = v1;\n"
                      "    uint64_t v2 = v1 + 5;"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("local_8 = rdx;\n"
                      "    *(uint64_t *)(rsi + 0x18) = v2;\n"
                      "    return v2 + local_8;"),
            std::string::npos)
      << Text;
}

// A slot of the frame the text writes as one variable is that variable
// wherever it is read, and two operands of an operation that gives the same
// either way round stand in the order the code computed them.
TEST(FastDecompile, AFrameVariableIsReadWhereItIsUsedInTheOrderTheCodeReadIt) {
  static constexpr uint8_t Code[] = {
      0x89, 0x7c, 0x24, 0xf8, 0x85, 0xf6, 0x74, 0x0a, 0x8b, 0x44, 0x24, 0xf8,
      0x0f, 0xaf, 0x44, 0x24, 0xf8, 0xc3, 0x31, 0xc0, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0x7c, 0x24, 0xf8,
      0x85, 0xf6, 0x74, 0x0d, 0x8b, 0x44, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf8,
      0x03, 0x44, 0x24, 0xf8, 0xc3, 0x8b, 0x44, 0x24, 0xf8, 0xc3, 0x66, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x89, 0x7c, 0x24, 0xf8, 0x85, 0xf6, 0x74, 0x12,
      0x0f, 0xb6, 0x44, 0x24, 0xf8, 0x0f, 0xb6, 0x54, 0x24, 0xf8, 0x0f, 0xaf,
      0xc2, 0x03, 0x44, 0x24, 0xf8, 0xc3, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00,
      0x89, 0x7c, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf4, 0x85, 0xd2, 0x74, 0x0b,
      0x8b, 0x54, 0x24, 0xf8, 0x8b, 0x44, 0x24, 0xf4, 0x01, 0xd0, 0xc3, 0xc7,
      0x01, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x54, 0x24, 0xf4, 0x8b, 0x44, 0x24,
      0xf8, 0x01, 0xd0, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x89, 0x7c, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf4, 0x85, 0xd2, 0x74, 0x08,
      0x8b, 0x44, 0x24, 0xf4, 0x01, 0x44, 0x24, 0xf8, 0x8b, 0x44, 0x24, 0xf8,
      0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x7c, 0x24,
      0xf8, 0x48, 0x89, 0x74, 0x24, 0xf0, 0x85, 0xd2, 0x74, 0x18, 0x48, 0x8b,
      0x44, 0x24, 0xf0, 0x48, 0x8d, 0x14, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48,
      0x8b, 0x44, 0x24, 0xf8, 0x48, 0x01, 0xd0, 0x8b, 0x00, 0xc3, 0x31, 0xc0,
      0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0xf2, 0x0f, 0x11, 0x44,
      0x24, 0xf8, 0x85, 0xff, 0x74, 0x0c, 0xf2, 0x0f, 0x10, 0x44, 0x24, 0xf8,
      0xf2, 0x0f, 0x59, 0x44, 0x24, 0xf8, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x89, 0x7c, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf4,
      0x85, 0xd2, 0x74, 0x10, 0x8b, 0x44, 0x24, 0xf8, 0x39, 0x44, 0x24, 0xf4,
      0x73, 0x06, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90,
      0x89, 0x7c, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf4, 0x85, 0xd2, 0x74, 0x10,
      0x8b, 0x44, 0x24, 0xf8, 0x3b, 0x44, 0x24, 0xf4, 0x7d, 0x06, 0xb8, 0x01,
      0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90, 0x89, 0x7c, 0x24, 0xf8,
      0x89, 0x74, 0x24, 0xf4, 0x85, 0xd2, 0x74, 0x0a, 0x8b, 0x44, 0x24, 0xf8,
      0x3b, 0x44, 0x24, 0xf4, 0x77, 0x03, 0x31, 0xc0, 0xc3, 0xb8, 0x01, 0x00,
      0x00, 0x00, 0xc3, 0x90, 0x89, 0x7c, 0x24, 0xf8, 0x89, 0x74, 0x24, 0xf4,
      0x85, 0xd2, 0x74, 0x14, 0x8b, 0x44, 0x24, 0xf8, 0x3b, 0x44, 0x24, 0xf4,
      0x72, 0x0d, 0x8b, 0x44, 0x24, 0xf4, 0x3b, 0x44, 0x24, 0xf8, 0x77, 0x03,
      0x31, 0xc0, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x20,
      0x48, 0x89, 0x7d, 0xe8, 0x48, 0x89, 0x75, 0xe0, 0x48, 0x8b, 0x55, 0xe8,
      0x48, 0x8b, 0x45, 0xe0, 0x48, 0x89, 0xd6, 0x48, 0x89, 0xc7, 0xff, 0x15,
      0x4c, 0x1e, 0x00, 0x00, 0x89, 0x45, 0xfc, 0x48, 0x8b, 0x45, 0xe8, 0x89,
      0xc2, 0x8b, 0x45, 0xfc, 0x39, 0xc2, 0x0f, 0x4e, 0xc2, 0xc9, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x89, 0x7d, 0xfc, 0x89, 0x75, 0xf8, 0x8b, 0x55, 0xfc, 0x8b, 0x45, 0xf8,
      0x01, 0xd0, 0x5d, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x7c, 0x24, 0xf8, 0x48, 0x89, 0x74,
      0x24, 0xf0, 0x85, 0xd2, 0x74, 0x19, 0x48, 0x8b, 0x44, 0x24, 0xf0, 0x48,
      0x8d, 0x14, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x44, 0x24, 0xf8,
      0x48, 0x01, 0xd0, 0x8b, 0x40, 0x08, 0xc3, 0x31, 0xc0, 0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "sq"},
                                                       {0x401020, "old"},
                                                       {0x401040, "part"},
                                                       {0x401060, "plain"},
                                                       {0x401090, "update"},
                                                       {0x4010b0, "element"},
                                                       {0x4010e0, "fsq"},
                                                       {0x401100, "above"},
                                                       {0x401120, "least"},
                                                       {0x401140, "over"},
                                                       {0x401160, "same"},
                                                       {0x401190, "pick"},
                                                       {0x4011d0, "first"},
                                                       {0x4011f0, "member"}});
  const auto Has = [&](const char *Name, const char *Part) {
    return functionText(Text, Name).find(Part) != std::string::npos;
  };
  // Read twice, the variable is written twice: no name stands for it.
  EXPECT_TRUE(Has("sq", "    return local_8 * local_8;\n")) << Text;
  // What it held is kept under a name where the variable changes before
  // that is used.
  EXPECT_TRUE(Has("old", "    uint32_t v1 = local_8;\n"
                         "    local_8 = rsi;\n"
                         "    return v1 + rsi;\n"))
      << Text;
  // Bytes of a slot the function also reads at another width are no
  // variable of their own.
  EXPECT_TRUE(Has("part", "    uint32_t v1 = *(uint8_t *)&local_8;\n"
                          "    return v1 * v1 + *(uint32_t *)&local_8;\n"))
      << Text;
  // The low bytes of a variable that a choice both tests and gives keep a
  // name: the choice holds two names, not a computation.
  // A variable only read as a signed number is declared signed.
  EXPECT_TRUE(Has("pick", "    int32_t var_4;\n"));
  EXPECT_TRUE(Has("pick", "    uint32_t v1 = (uint32_t)var_18;\n"
                          "    return (int32_t)v1 <= var_4 ? v1 : var_4;\n"))
      << Text;
  // A floating value read from a slot keeps a name: the slot is declared
  // a whole number, and each read of it goes through a pointer.
  EXPECT_TRUE(Has("fsq", "        double v1 = *(double *)&local_8;\n"
                         "        return v1 * v1;\n"))
      << Text;
  // Each sum has its operands as the code read them, whichever register
  // it adds to.
  EXPECT_TRUE(Has("plain", "        return local_c + local_8;\n")) << Text;
  EXPECT_TRUE(Has("plain", "    return local_8 + local_c;\n")) << Text;
  // Parameters the function keeps in slots are variables read where it
  // starts, in their order, whichever register the sum is made in.
  EXPECT_TRUE(Has("first", "    return var_4 + var_8;\n")) << Text;
  // What an assignment gives back to the variable it read has the
  // variable first, though the code read the other operand before.
  EXPECT_TRUE(Has("update", "        local_8 = local_8 + local_c;\n")) << Text;
  // So has a comparison, whichever of the two the code compares with the
  // other and whether its jump is taken where the ordering holds or
  // fails: the variable read first stands on the left.
  EXPECT_TRUE(Has("above", "    if (rdx == 0 || local_8 <= local_c) {\n"))
      << Text;
  // Parameters kept in slots that are only read as signed numbers are
  // declared signed.
  EXPECT_TRUE(Has("least", "least(int32_t local_8 /* rdi */, int32_t "
                           "local_c /* rsi */, uint32_t rdx)\n"))
      << Text;
  EXPECT_TRUE(Has("least", "    if (rdx == 0 || local_8 >= local_c) {\n"))
      << Text;
  EXPECT_TRUE(Has("over", "    if (rdx == 0 || local_8 <= local_c) {\n"))
      << Text;
  // A comparison the function makes twice, the second time the other way
  // round, is one value: it stands as it was first made.
  EXPECT_TRUE(Has("same", "        uint8_t v1 = local_8 < local_c;\n")) << Text;
  // An address keeps its base first, in each of the sums it is made of.
  // Counted to from there it is an element; one that lies further on is of
  // an array a record holds.
  EXPECT_TRUE(Has("element", "    return local_8[(int64_t)local_10];\n"))
      << Text;
  EXPECT_TRUE(Has("member", "    return *(uint32_t *)(local_8 + "
                            "local_10 * 4 + 8);\n"))
      << Text;
}

// A register no heading takes is no parameter, so the slot the function
// keeps it in stays a local.
TEST(FastDecompile, ARegisterNoHeadingTakesHasNoSlotForIt) {
  // sub rsp, 0x28; mov [rsp+0x20], ecx; lea rdx, [rsp+0x20]; add rsp, 0x28;
  // jmp [slot]
  constexpr uint8_t Code[] = {0x48, 0x83, 0xec, 0x28, 0x89, 0x4c, 0x24, 0x20,
                              0x48, 0x8d, 0x54, 0x24, 0x20, 0x48, 0x83, 0xc4,
                              0x28, 0xff, 0x25, 0xe9, 0x0f, 0,    0};
  constexpr uint8_t Slot[8] = {};
  auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const va_t At = Image.Base + 0x2000;
  fasttest::mapBytes(Image, ".rdata", At, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  Image.RuntimeCallablePointerSlots.push_back(
      {At, RuntimeCallablePointerSlotKind::GuardCFDispatch});
  const std::string Text =
      fasttest::decompile(Image, {{Image.Entry, "forward"}});
  EXPECT_NE(Text.find("forward()"), std::string::npos) << Text;
  EXPECT_NE(Text.find("local_8 = (uint32_t)rcx;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("&rcx"), std::string::npos) << Text;
}

// A parameter as wide as an address that the function reads and writes
// through only a byte at a time, or passes where a routine of the C library
// takes a string, is a pointer to bytes: the heading declares it one, a
// byte through it is `*p` or `p[n]`, and arithmetic reads it as a number.
//
//   first:  movzbl (%rdi), %eax; ret
//   at:     movzbl (%rdi,%rsi), %eax; ret
//   nth:    movslq %esi, %rax; movzbl (%rdi,%rax), %eax; ret
//   word:   mov (%rdi), %eax; movzbl 4(%rdi), %ecx; add %ecx, %eax; ret
//   store:  movb $0, 1(%rdi); ret
//   sum:    movzbl (%rdi), %eax; add %rdi, %rax; ret
//   keeps:  push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp); mov -8(%rbp), %rax;
//           movzbl (%rax), %eax; pop %rbp; ret
//   moved:  push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp); addq $1, -8(%rbp);
//           mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret
//   walks:  1: cmpb $0, (%rdi); je 2f; add $1, %rdi; jmp 1b;
//           2: mov %rdi, %rax; ret
//   len:    jmp *strlen@GOT(%rip)
//   walk:   push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp); jmp 2f;
//           1: addq $1, -8(%rbp); 2: mov -8(%rbp), %rax; movzbl (%rax), %eax;
//           test %al, %al; jne 1b; mov -8(%rbp), %rax; pop %rbp; ret
//   back:   the same with subq $1, -8(%rbp)
//   puts:   mov %rdi, %rax; ret
//   own:    jmp puts
TEST(FastDecompile, AParameterReadAByteAtATimeIsAPointerToBytes) {
  static constexpr uint8_t Code[] = {
      0x0f, 0xb6, 0x07, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x0f, 0xb6, 0x04, 0x37, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x63, 0xc6, 0x0f,
      0xb6, 0x04, 0x07, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x8b, 0x07, 0x0f, 0xb6, 0x4f, 0x04, 0x01, 0xc8, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0xc6, 0x47, 0x01, 0x00, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x0f, 0xb6, 0x07, 0x48,
      0x01, 0xf8, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8, 0x48, 0x8b, 0x45, 0xf8,
      0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x89, 0x7d, 0xf8, 0x48, 0x83, 0x45, 0xf8, 0x01, 0x48, 0x8b, 0x45,
      0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x80, 0x3f, 0x00, 0x74, 0x06, 0x48, 0x83, 0xc7,
      0x01, 0xeb, 0xf5, 0x48, 0x89, 0xf8, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0xff, 0x25, 0x3a, 0x1f, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8,
      0xeb, 0x05, 0x48, 0x83, 0x45, 0xf8, 0x01, 0x48, 0x8b, 0x45, 0xf8, 0x0f,
      0xb6, 0x00, 0x84, 0xc0, 0x75, 0xf0, 0x48, 0x8b, 0x45, 0xf8, 0x5d, 0xc3,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8,
      0xeb, 0x05, 0x48, 0x83, 0x6d, 0xf8, 0x01, 0x48, 0x8b, 0x45, 0xf8, 0x0f,
      0xb6, 0x00, 0x84, 0xc0, 0x75, 0xf0, 0x48, 0x8b, 0x45, 0xf8, 0x5d, 0xc3,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x48, 0x89, 0xf8, 0xc3, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xe9, 0xeb, 0xff, 0xff,
      0xff};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "strlen"), {{0x401000, "first"},
                                                       {0x401010, "at"},
                                                       {0x401020, "nth"},
                                                       {0x401030, "word"},
                                                       {0x401040, "store"},
                                                       {0x401050, "sum"},
                                                       {0x401060, "keeps"},
                                                       {0x401080, "moved"},
                                                       {0x4010a0, "walks"},
                                                       {0x4010c0, "len"},
                                                       {0x4010d0, "walk"},
                                                       {0x401100, "back"},
                                                       {0x401130, "puts"},
                                                       {0x401140, "own"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("first", "first(uint8_t *rdi)\n{\n    return *rdi;\n}");
  // An element counted from it by a number.
  Has("nth", "nth(uint8_t *rdi, uint32_t rsi)\n{\n"
             "    return rdi[(int32_t)rsi];\n}");
  Has("store", "store(uint8_t *rdi)\n{\n    rdi[1] = 0;\n}");
  // Arithmetic reads the pointer as the number the machine adds.
  Has("sum", "sum(uint8_t *rdi)\n{\n    return *rdi + (uint64_t)rdi;\n}");
  // Kept in a frame slot, the slot is the pointer.
  Has("keeps", "keeps(uint8_t *var_8 /* rdi */)\n{\n"
               "    return *var_8;\n}");
  // Passed where strlen takes its string.
  Has("len", "len(uint8_t *rdi)\n{\n    return strlen(rdi); // jumps there");
  // The sum of two parameters says of neither that it is the pointer.
  Has("at", "at(uint64_t rdi, uint64_t rsi)\n{\n"
            "    return *(uint8_t *)(rdi + rsi);\n}");
  // Read four bytes wide as well: no pointer to bytes, but to a record.
  Has("word", "word(void *rdi)\n{\n"
              "    return *(uint32_t *)rdi + *(uint8_t *)(rdi + 4);\n}");
  // Where the register is read after the slot it was stored in changed,
  // the two stay apart: the register is the pointer, the slot, which only
  // bytes are read through, a pointer to bytes too, is given the register
  // moved, and the byte is read through what the slot then holds.
  Has("moved", "moved(uint8_t *rdi)\n{\n    uint8_t *var_8;\n"
               "    var_8 = rdi;\n    var_8 = rdi + 1;\n"
               "    return *var_8;\n}");
  // A register the text only moves, by a number, is the pointer still,
  // and is moved as one.
  Has("walks", "walks(uint8_t *rdi)\n{\n    while (*rdi != 0) {\n"
               "        rdi = rdi + 1;\n    }\n");
  // A pointer kept in a slot is moved as one, and given back as a number.
  Has("walk", "walk(uint8_t *var_8 /* rdi */)\n{\n"
              "    while (*var_8 != 0) {\n"
              "        var_8 = var_8 + 1;\n    }\n"
              "    return (uint64_t)var_8;\n}");
  Has("back", "        var_8 = var_8 - 1;\n");
  // A function of the image is not the library's routine of that name.
  Has("own", "own(uint64_t rdi)\n{\n    return puts(rdi); // jumps there");
}

// A parameter as wide as an address that memory is read or written at,
// itself or a number of bytes from it, and not only by the byte, points to
// a record of which nothing else is known: the heading declares it a
// pointer to nothing told, and an address counted from it is written with
// it as it is.
//
//   field:  mov 8(%rdi), %rax; ret
//   mixed:  movzbl (%rdi), %eax; add 4(%rdi), %eax; ret
//   entry:  movzbl table(%rdi), %eax; ret
//   wide:   mov table(%rdi), %eax; add 4(%rdi), %eax; ret
//   next:   mov 8(%rdi), %rdi; test %rdi, %rdi; jne next; ret
//   sum:    mov (%rdi), %rax; add %rdi, %rax; ret
//   masked: mov %rdi, %rax; and $-16, %rax; mov 8(%rax), %rax;
//           add (%rdi), %rax; ret
//   both:   mov (%rdi,%rsi), %rax; ret
//   passes: mov 0x10(%rdi), %esi; jmp field
//   taken:  mov %rsi, 8(%rdi); mov %rdi, (%rsi); lea 0x18(%rdi), %rax; ret
//   picked: lea table(%rip), %rax; movzbl (%rax,%rdi), %eax; ret
//   wider:  mov 4(%rdi), %eax; add table(%rdi), %eax; ret
//   fills:  mov (%rsi), %rax; mov 8(%rax), %ecx; movb $0, (%rax,%rdi);
//           mov %ecx, %eax; ret
//   bcl:    push %rbx; mov table(%rip), %rbx; test %esi, %esi; je 1f;
//           movzbl (%rbx), %eax; pop %rbx; ret;
//           1: movzbl (%rbx,%rdi), %eax; pop %rbx; ret
//   bcm:    push %rbx; mov table(%rip), %rbx; test %esi, %esi; je 1f;
//           movzbl (%rbx), %eax; mov %rdx, %rbx;
//           1: movzbl (%rbx,%rdi), %eax; pop %rbx; ret
//   bs:     mov table(%rip), %r8; mov table+8(%rip), %rcx;
//           movzbl (%r8), %eax; movzbl (%rcx), %edx; add %rcx, %r8;
//           add %edx, %eax; movzbl (%r8,%rdi), %edx; add %edx, %eax; ret
//   eb:     movzbl (%rbx), %eax; push %rbx; mov %rdi, %rbx;
//           test %esi, %esi; je 1f; add $1, %eax; 1: pop %rbx; ret
//   far:    movb $1, 0x40000000(%rdi); ret
//   near:   movzbl 0x8000(%rdi), %eax; ret
TEST(FastDecompile, AParameterMemoryIsReadAtPointsToARecord) {
  static constexpr uint8_t Code[] = {
      0x48, 0x8b, 0x47, 0x08, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x07, 0x03, 0x47, 0x04, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x87, 0x70,
      0x11, 0x40, 0x00, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x8b, 0x87, 0x70, 0x11, 0x40, 0x00, 0x03, 0x47, 0x04, 0xc3, 0x66, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x48, 0x8b, 0x7f, 0x08, 0x48, 0x85, 0xff, 0x75,
      0xf7, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x48, 0x8b, 0x07, 0x48,
      0x01, 0xf8, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x89, 0xf8, 0x48, 0x83, 0xe0, 0xf0, 0x48, 0x8b, 0x40, 0x08, 0x48,
      0x03, 0x07, 0xc3, 0x90, 0x48, 0x8b, 0x04, 0x37, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x77, 0x10, 0xe9,
      0x78, 0xff, 0xff, 0xff, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x89, 0x77, 0x08, 0x48, 0x89, 0x3e, 0x48, 0x8d, 0x47, 0x18, 0xc3,
      0x0f, 0x1f, 0x40, 0x00, 0x48, 0x8d, 0x05, 0xc9, 0x00, 0x00, 0x00, 0x0f,
      0xb6, 0x04, 0x38, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x8b, 0x47, 0x04, 0x03,
      0x87, 0x70, 0x11, 0x40, 0x00, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x48, 0x8b, 0x06, 0x8b, 0x48, 0x08, 0xc6, 0x04, 0x38, 0x00, 0x89, 0xc8,
      0xc3, 0x0f, 0x1f, 0x00, 0x53, 0x48, 0x8b, 0x1d, 0x98, 0x00, 0x00, 0x00,
      0x85, 0xf6, 0x74, 0x05, 0x0f, 0xb6, 0x03, 0x5b, 0xc3, 0x0f, 0xb6, 0x04,
      0x3b, 0x5b, 0xc3, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x8b, 0x1d, 0x78, 0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x06,
      0x0f, 0xb6, 0x03, 0x48, 0x89, 0xd3, 0x0f, 0xb6, 0x04, 0x3b, 0x5b, 0xc3,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x05, 0x59,
      0x00, 0x00, 0x00, 0x48, 0x8b, 0x0d, 0x5a, 0x00, 0x00, 0x00, 0x41, 0x0f,
      0xb6, 0x00, 0x0f, 0xb6, 0x11, 0x49, 0x01, 0xc8, 0x01, 0xd0, 0x41, 0x0f,
      0xb6, 0x14, 0x38, 0x01, 0xd0, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x03, 0x53,
      0x48, 0x89, 0xfb, 0x85, 0xf6, 0x74, 0x03, 0x83, 0xc0, 0x01, 0x5b, 0xc3,
      0xc6, 0x87, 0x00, 0x00, 0x00, 0x40, 0x01, 0xc3, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x87, 0x00, 0x80, 0x00, 0x00, 0xc3,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(Code, {{0x401000, "field"},
                                                {0x401010, "mixed"},
                                                {0x401020, "entry"},
                                                {0x401030, "wide"},
                                                {0x401040, "next"},
                                                {0x401050, "sum"},
                                                {0x401060, "masked"},
                                                {0x401070, "both"},
                                                {0x401080, "passes"},
                                                {0x401090, "taken"},
                                                {0x4010a0, "picked"},
                                                {0x4010b0, "wider"},
                                                {0x4010c0, "fills"},
                                                {0x4010d0, "bcl"},
                                                {0x4010f0, "bcm"},
                                                {0x401110, "bs"},
                                                {0x401140, "eb"},
                                                {0x401150, "far"},
                                                {0x401160, "near"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("field", "field(void *rdi)\n{\n    return *(uint64_t *)(rdi + 8);\n}");
  Has("mixed", "mixed(void *rdi)\n{\n"
               "    return *(uint8_t *)rdi + *(uint32_t *)(rdi + 4);\n}");
  // What an address of the image is counted from is an index into what
  // lies there, whether the code names the address as one or adds a number
  // that can only be one: a number, whatever else is read through it.
  Has("entry", "entry(uint64_t rdi)\n{\n"
               "    return *(uint8_t *)(rdi + 0x401170);\n}");
  Has("picked", "picked(uint64_t rdi)\n{\n"
                "    return *(uint8_t *)(rdi + &g_401170);\n}");
  Has("wide", "wide(uint64_t rdi)\n{\n    return *(uint32_t *)(rdi + 0x401170) "
              "+ *(uint32_t *)(rdi + 4);\n}");
  // Whichever of the two the function reads first.
  Has("wider", "wider(uint64_t rdi)\n");
  // Added to a value that memory is reached at by itself, the parameter is
  // the index and that value the address.
  Has("fills", "fills(uint64_t rdi, void *rsi)\n");
  Has("fills", "    *(uint8_t *)(v1 + rdi) = 0;\n");
  // So is a register in another block than the one memory is reached at
  // it in, where the function gives it one value: the blocks that end a
  // path, and restore it for the caller, give no other block another.
  Has("bcl", "bcl(uint64_t rdi, uint32_t rsi)\n");
  Has("bcl", "        return *(uint8_t *)(rbx + rdi);\n");
  // A register the function gives a value in two places may hold either
  // where it is added to: nothing says which of the two is the address.
  Has("bcm", "bcm(uint64_t rdi, uint32_t rsi, uint64_t rdx)\n");
  // Nor do two other values, of which only one could be the address.
  Has("bs", "bs(uint8_t *rdi)\n");
  // What the register a parameter is kept in held before the block the
  // function starts with put the parameter there is not the parameter.
  Has("eb", "eb(uint64_t rdi, uint32_t rsi)\n");
  // A number too far for a field of a record is the address, as of a
  // device's registers, and the parameter an index from it.
  Has("far", "far(uint64_t rdi)\n");
  Has("near", "near(uint8_t *rdi)\n");
  // A register the text assigns stays a number.
  Has("next", "next(uint64_t rdi)\n");
  Has("next", "        rdi = v1;\n");
  // Arithmetic reads the pointer as the number the machine adds, and so
  // does an address made with more than sums.
  Has("sum", "sum(void *rdi)\n{\n"
             "    return *(uint64_t *)rdi + (uint64_t)rdi;\n}");
  Has("masked",
      "    return *(uint64_t *)(((uint64_t)rdi & 0xfffffffffffffff0) + 8) + "
      "*(uint64_t *)rdi;\n");
  // The sum of two parameters says of neither that it is the pointer.
  Has("both", "both(uint64_t rdi, uint64_t rsi)\n{\n"
              "    return *(uint64_t *)(rdi + rsi);\n}");
  // Passed on and stored as it is; moved by a number outside an address,
  // it is a number.
  Has("passes", "passes(void *rdi)\n{\n    return field(rdi); // jumps there");
  Has("taken",
      "taken(void *rdi, void *rsi)\n{\n"
      "    *(uint64_t *)(rdi + 8) = rsi;\n    *(uint64_t *)rsi = rdi;\n"
      "    return (uint64_t)rdi + 0x18;\n}");
}

// A parameter the function passes on whole, to a function of the image, is
// read as that function reads it: as wide, and as a pointer to what it
// reaches through it.
//
//   low:     mov %edi, %eax; add $1, %eax; ret
//   hands:   jmp low
//   again:   jmp hands
//   two:     mov %esi, %eax; add %edi, %eax; ret
//   moves:   mov %rdi, %rsi; mov $1, %edi; jmp two
//   wide:    mov %rdi, %rax; ret
//   both:    test %edi, %edi; je 1f; jmp wide; 1: jmp low
//   ping:    jmp pong
//   pong:    jmp ping
//   bytes:   movzbl (%rdi), %eax; ret
//   hbytes:  jmp bytes
//   rec:     mov 8(%rdi), %rax; ret
//   hrec:    jmp rec
//   mixp:    push %rbx; mov %rdi, %rbx; call bytes; mov %rbx, %rdi;
//            pop %rbx; jmp rec
//   word:    mov (%rdi), %eax; ret
//   keeps:   test %esi, %esi; je 1f; jmp low; 1: mov %edi, %eax; ret
//   stays:   ret
//   after:   push %rbx; mov %edi, %ebx; call stays; add %rdi, %rbx;
//            mov %rbx, %rax; pop %rbx; ret
//   through: jmp after
//   over:    jmp moves
//   hh:      jmp hbytes
//   none:    mov $1, %eax; ret
//   lowp:    mov %edi, (%rsi); jmp none
//   lowc:    jmp lowp
//   kept:    push %rbx; mov %rdi, %rbx; test %esi, %esi; je 1f; call stays;
//            1: movzbl (%rbx), %eax; pop %rbx; ret
//   keptp:   push %rbx; mov %rdi, %rbx; test %esi, %esi; je 1f; call stays;
//            1: mov %rbx, %rdi; pop %rbx; jmp bytes
//   kc:      jmp kept
//   lost:    push %rbx; mov %rdi, %rbx; test %esi, %esi; je 1f;
//            mov %rdx, %rbx; 1: movzbl (%rbx), %eax; pop %rbx; ret
//   reb:     test %esi, %esi; je 1f; mov %rdx, %rdi;
//            1: movzbl (%rdi), %eax; ret
//   rebc:    jmp reb
//   unc:     test %edx, %edx; je 1f; mov %rcx, %rdi; 1: jmp low
//   uncc:    jmp unc
//   uncb:    test %edx, %edx; je 1f; mov %rcx, %rdi; 1: jmp bytes
//   uncbc:   jmp uncb
//   walk2:   push %rbx; mov %rdi, %rbx; 1: movzbl (%rbx), %eax;
//            add $1, %rbx; test %al, %al; jne 1b; mov %rbx, %rax;
//            pop %rbx; ret
//   mv:      add %rsi, %rdi; 1: movzbl (%rdi), %eax; add $1, %rdi;
//            test %al, %al; jne 1b; mov %rdi, %rax; ret
//   mvc:     jmp mv
//   ix:      lea tbl(%rdi), %rdi; 1: movzbl (%rdi), %eax; add $1, %rdi;
//            test %al, %al; jne 1b; mov %rdi, %rax; ret
//   ixc:     jmp ix
//   dom:     test %esi, %esi; je 2f; mov %rdx, %rdi; test %ecx, %ecx;
//            je 2f; movzbl (%rdi), %eax; ret; 2: mov %rdi, %rax; ret
//   domc:    jmp dom
//   lostd:   push %rbx; mov %rdi, %rbx; test %esi, %esi; je 2f;
//            mov %rdx, %rbx; test %ecx, %ecx; je 2f; movzbl (%rbx), %eax;
//            pop %rbx; ret; 2: mov %rbx, %rax; pop %rbx; ret
//   und:     test %edx, %edx; je 2f; mov %rcx, %rdi; test %esi, %esi;
//            je 2f; jmp bytes; 2: ret
//   undc:    jmp und
//   unl:     test %edx, %edx; je 2f; mov %rcx, %rdi; test %esi, %esi;
//            je 3f; jmp low; 2: mov %edi, %eax; ret; 3: ret
//   unlc:    jmp unl
//   unw:     as unl, with jmp wide
//   unwc:    jmp unw
//   sb:      mov %rdi, %rax; mov %rsi, %rdi; sub %rax, %rdi;
//            1: movzbl (%rdi), %eax; add $1, %rdi; test %al, %al; jne 1b;
//            mov %rdi, %rax; ret
//   sbc:     jmp sb
//   kp:      push %rbx; mov %rsi, %rbx; call still; test %ebx, %ebx;
//            je 1f; movzbl (%rdi), %eax; pop %rbx; ret;
//            1: xor %eax, %eax; pop %rbx; ret
//   kl:      as kp, with call clob
//   still:   ret
//   clob:    xor %edi, %edi; ret
//   kpc:     jmp keptp
//   ent:     mov %rdi, %rax; mov %rdx, %rdi; test %esi, %esi; je 1f;
//            movzbl (%rdi), %ecx; add %rcx, %rax; 1: ret
//   entc:    jmp ent
//   kw:      push %rbx; mov %rsi, %rbx; add %rdi, %rbx; call clob;
//            test %ebx, %ebx; je 1f; movzbl (%rdi), %eax; pop %rbx; ret;
//            1: xor %eax, %eax; pop %rbx; ret
//   kwc:     jmp kw
//   tbl:     .quad 0, 0
TEST(FastDecompile, AParameterPassedOnIsReadAsItsDestinationReadsIt) {
  static constexpr uint8_t Code[] = {
      0x89, 0xf8, 0x83, 0xc0, 0x01, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x89, 0xf0, 0x01, 0xf8, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0xfe, 0xbf, 0x01, 0x00, 0x00, 0x00,
      0xeb, 0xe6, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x48, 0x89, 0xf8, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x85, 0xff, 0x74, 0x02, 0xeb, 0xea, 0xeb, 0x98, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0x0e, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x0f, 0xb6, 0x07, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x47, 0x08,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0xb7, 0xff, 0xff,
      0xff, 0x48, 0x89, 0xdf, 0x5b, 0xeb, 0xd1, 0x90, 0x8b, 0x07, 0xc3, 0x66,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x85, 0xf6, 0x74, 0x05, 0xe9, 0x07, 0xff, 0xff, 0xff, 0x89, 0xf8, 0xc3,
      0x0f, 0x1f, 0x40, 0x00, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x89, 0xfb, 0xe8,
      0xe8, 0xff, 0xff, 0xff, 0x48, 0x01, 0xfb, 0x48, 0x89, 0xd8, 0x5b, 0xc3,
      0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xe9, 0x0b, 0xff, 0xff, 0xff, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe9, 0x5b, 0xff, 0xff,
      0xff, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x89, 0x3e, 0xeb, 0xec, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x89, 0xfb, 0x85, 0xf6, 0x74, 0x05, 0xe8, 0x73, 0xff, 0xff,
      0xff, 0x0f, 0xb6, 0x03, 0x5b, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
      0x85, 0xf6, 0x74, 0x05, 0xe8, 0x53, 0xff, 0xff, 0xff, 0x48, 0x89, 0xdf,
      0x5b, 0xe9, 0xda, 0xfe, 0xff, 0xff, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xbe, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
      0x85, 0xf6, 0x74, 0x03, 0x48, 0x89, 0xd3, 0x0f, 0xb6, 0x03, 0x5b, 0xc3,
      0x85, 0xf6, 0x74, 0x03, 0x48, 0x89, 0xd7, 0x0f, 0xb6, 0x07, 0xc3, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x03,
      0x48, 0x89, 0xcf, 0xe9, 0xf4, 0xfd, 0xff, 0xff, 0x0f, 0x1f, 0x40, 0x00,
      0xeb, 0xee, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x03, 0x48, 0x89, 0xcf, 0xe9,
      0x64, 0xfe, 0xff, 0xff, 0x0f, 0x1f, 0x40, 0x00, 0xeb, 0xee, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x89, 0xfb, 0x0f, 0xb6, 0x03, 0x48, 0x83, 0xc3, 0x01, 0x84,
      0xc0, 0x75, 0xf5, 0x48, 0x89, 0xd8, 0x5b, 0xc3, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x01, 0xf7, 0x0f,
      0xb6, 0x07, 0x48, 0x83, 0xc7, 0x01, 0x84, 0xc0, 0x75, 0xf5, 0x48, 0x89,
      0xf8, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8d, 0xbf, 0xa0,
      0x14, 0x40, 0x00, 0x0f, 0xb6, 0x07, 0x48, 0x83, 0xc7, 0x01, 0x84, 0xc0,
      0x75, 0xf5, 0x48, 0x89, 0xf8, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x0b,
      0x48, 0x89, 0xd7, 0x85, 0xc9, 0x74, 0x04, 0x0f, 0xb6, 0x07, 0xc3, 0x48,
      0x89, 0xf8, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
      0x85, 0xf6, 0x74, 0x0c, 0x48, 0x89, 0xd3, 0x85, 0xc9, 0x74, 0x05, 0x0f,
      0xb6, 0x03, 0x5b, 0xc3, 0x48, 0x89, 0xd8, 0x5b, 0xc3, 0x0f, 0x1f, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x0c, 0x48, 0x89, 0xcf, 0x85,
      0xf6, 0x74, 0x05, 0xe9, 0x70, 0xfd, 0xff, 0xff, 0xc3, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x0c, 0x48, 0x89, 0xcf, 0x85,
      0xf6, 0x74, 0x08, 0xe9, 0xb0, 0xfc, 0xff, 0xff, 0x89, 0xf8, 0xc3, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x0c, 0x48, 0x89, 0xcf, 0x85,
      0xf6, 0x74, 0x08, 0xe9, 0xd0, 0xfc, 0xff, 0xff, 0x89, 0xf8, 0xc3, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0xf8, 0x48, 0x89, 0xf7, 0x48, 0x29,
      0xc7, 0x0f, 0xb6, 0x07, 0x48, 0x83, 0xc7, 0x01, 0x84, 0xc0, 0x75, 0xf5,
      0x48, 0x89, 0xf8, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xf3, 0xe8, 0x37, 0x00, 0x00,
      0x00, 0x85, 0xdb, 0x74, 0x05, 0x0f, 0xb6, 0x07, 0x5b, 0xc3, 0x31, 0xc0,
      0x5b, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x89, 0xf3, 0xe8, 0x27, 0x00, 0x00, 0x00, 0x85, 0xdb, 0x74,
      0x05, 0x0f, 0xb6, 0x07, 0x5b, 0xc3, 0x31, 0xc0, 0x5b, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x31, 0xff, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xe9, 0x6b, 0xfd, 0xff, 0xff, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0xf8, 0x48,
      0x89, 0xd7, 0x85, 0xf6, 0x74, 0x06, 0x0f, 0xb6, 0x0f, 0x48, 0x01, 0xc8,
      0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xf3,
      0x48, 0x01, 0xfb, 0xe8, 0xa4, 0xff, 0xff, 0xff, 0x85, 0xdb, 0x74, 0x05,
      0x0f, 0xb6, 0x07, 0x5b, 0xc3, 0x31, 0xc0, 0x5b, 0xc3, 0x0f, 0x1f, 0x80,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(
      Code, {{0x401000, "low"},     {0x401010, "hands"},  {0x401020, "again"},
             {0x401030, "two"},     {0x401040, "moves"},  {0x401050, "wide"},
             {0x401060, "both"},    {0x401070, "ping"},   {0x401080, "pong"},
             {0x401090, "bytes"},   {0x4010a0, "hbytes"}, {0x4010b0, "rec"},
             {0x4010c0, "hrec"},    {0x4010d0, "mixp"},   {0x4010e0, "word"},
             {0x4010f0, "keeps"},   {0x401100, "stays"},  {0x401110, "after"},
             {0x401120, "through"}, {0x401130, "over"},   {0x401140, "hh"},
             {0x401150, "none"},    {0x401160, "lowp"},   {0x401170, "lowc"},
             {0x401180, "kept"},    {0x4011a0, "keptp"},  {0x4011c0, "kc"},
             {0x4011d0, "lost"},    {0x4011e0, "reb"},    {0x4011f0, "rebc"},
             {0x401200, "unc"},     {0x401210, "uncc"},   {0x401220, "uncb"},
             {0x401230, "uncbc"},   {0x401240, "walk2"},  {0x401260, "mv"},
             {0x401280, "mvc"},     {0x401290, "ix"},     {0x4012b0, "ixc"},
             {0x4012c0, "dom"},     {0x4012e0, "domc"},   {0x4012f0, "lostd"},
             {0x401310, "und"},     {0x401330, "undc"},   {0x401340, "unl"},
             {0x401360, "unlc"},    {0x401370, "unw"},    {0x401390, "unwc"},
             {0x4013a0, "sb"},      {0x4013c0, "sbc"},    {0x4013d0, "kp"},
             {0x4013f0, "kl"},      {0x401410, "still"},  {0x401420, "clob"},
             {0x401430, "kpc"},     {0x401440, "ent"},    {0x401460, "entc"},
             {0x401470, "kw"},      {0x401490, "kwc"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  // Whole to a function that reads four bytes of it, through any number
  // of functions that only pass it on, and in another register.
  Has("low", "low(uint32_t rdi)\n");
  Has("hands", "hands(uint32_t rdi)\n{\n    return low(rdi); // jumps there");
  Has("again", "again(uint32_t rdi)\n{\n"
               "    return hands(rdi); // jumps there");
  Has("moves", "moves(uint32_t rdi)\n{\n"
               "    return two(1, rdi); // jumps there");
  // And read at four bytes by itself as well.
  Has("keeps", "keeps(uint32_t rdi, uint32_t rsi)\n");
  // One of its destinations reads all of it.
  Has("both", "both(uint64_t rdi)\n");
  Has("both", "    if ((uint32_t)rdi == 0) {\n"
              "        return low(rdi); // jumps there");
  // Passed around by functions none of which reads it, it is no argument.
  Has("ping", "void ping()\n{\n    pong(); // jumps there");
  // A pointer to what its destination reaches through it: bytes, or a
  // record, and a record where two destinations do not agree.
  Has("hbytes", "hbytes(uint8_t *rdi)\n{\n"
                "    return bytes(rdi); // jumps there");
  Has("hrec", "hrec(void *rdi)\n{\n    return rec(rdi); // jumps there");
  Has("mixp", "mixp(void *rdi)\n{\n    bytes(rdi);\n"
              "    return rec(rdi); // jumps there");
  // A register a call leaves alone still holds what the function was
  // passed, which only the text pass knows: where the text then reads more
  // of it than the first pass saw, the function that passed its own
  // parameter on, taking it for as narrow, is written again.
  // Through any number of functions that only pass it on, as the width
  // is, and in another register.
  Has("hh", "hh(uint8_t *rdi)\n{\n    return hbytes(rdi); // jumps there");
  Has("over", "over(uint32_t rdi)\n{\n    return moves(rdi); // jumps there");
  // A destination that takes no argument there reads nothing of it.
  Has("lowp", "lowp(uint32_t rdi, uint32_t *rsi)\n{\n"
              "    *rsi = rdi;\n"
              "    return none(); // jumps there");
  Has("lowc", "lowc(uint32_t rdi, uint32_t *rsi)\n{\n"
              "    return lowp(rdi, rsi); // jumps there");
  // A register a call leaves alone still holds what the function was
  // passed, which only the text pass knows: where the text then reads more
  // of it than the first pass saw, the function that passed its own
  // parameter on, taking it for as narrow, is written again.
  Has("after", "after(uint64_t rdi)\n{\n    stays();\n"
               "    return (uint32_t)rdi + rdi;\n}");
  Has("through", "through(uint64_t rdi)\n{\n"
                 "    return after(rdi); // jumps there");
  // A parameter the function keeps in another register, where the block
  // it starts with leaves it, is still the parameter where a later block
  // reads that register: what is read through it there, and where it is
  // passed on from there, says what it is, to the function's callers too.
  Has("kept", "kept(uint8_t *rdi, uint32_t rsi)\n{\n    uint64_t rbx;\n"
              "    rbx = rdi;\n");
  Has("kept", "    return *(uint8_t *)rbx;\n");
  Has("keptp", "keptp(uint8_t *rdi, uint32_t rsi)\n");
  Has("keptp", "    return bytes(rbx); // jumps there");
  Has("kc", "kc(uint8_t *rdi, uint32_t rsi)\n{\n"
            "    return kept(rdi, rsi); // jumps there");
  Has("kpc", "kpc(uint8_t *rdi, uint32_t rsi)\n{\n"
             "    return keptp(rdi, rsi); // jumps there");
  // A block can be entered with the parameter still there where some path
  // to it gave the register no other value: on that path what the block
  // reads through the register it reads through the parameter. So it is
  // where another path gave the register something else first.
  Has("lost", "lost(uint8_t *rdi, uint32_t rsi, uint64_t rdx)\n");
  Has("rebc", "rebc(uint8_t *rdi, uint32_t rsi, uint64_t rdx)\n");
  // A register the text assigns stays a number in the function's own
  // heading.
  Has("reb", "reb(uint64_t rdi, uint32_t rsi, uint64_t rdx)\n");
  // A block every path reaches only after the register was given another
  // value is never entered with the parameter: what it reads through the
  // register says nothing of it, in the argument register or in the one
  // it is kept in.
  Has("domc", "domc(uint64_t rdi, uint32_t rsi, uint64_t rdx, uint32_t rcx)\n");
  Has("lostd",
      "lostd(uint64_t rdi, uint32_t rsi, uint64_t rdx, uint32_t rcx)\n");
  Has("lostd", "    rbx = rdi;\n");
  // Nor is one after the block the function starts with gave the argument
  // register another value itself.
  Has("entc", "entc(uint64_t rdi, uint32_t rsi, uint64_t rdx)\n");
  // The register moved is the parameter still: by a number,
  Has("walk2", "walk2(uint8_t *rdi)\n{\n    uint64_t rbx;\n    rbx = rdi;\n");
  // or by another value added to it, which leaves a pointer a pointer.
  Has("mvc", "mvc(uint8_t *rdi, uint64_t rsi)\n");
  // Taken from another value it is no longer what it was.
  Has("sb", "    rdi = rsi - rdi;\n");
  Has("sbc", "sbc(uint64_t rdi, uint64_t rsi)\n");
  // Added to an address of the image it was an index into what lies
  // there: what is read through the sum says nothing of the parameter.
  Has("ixc", "ixc(uint64_t rdi)\n");
  // A call between changes nothing where the function called keeps the
  // register, which the text pass knows; what a call left there that does
  // not keep it is not the parameter.
  Has("kp", "kp(uint8_t *rdi, uint32_t rsi)\n{\n    still();\n");
  Has("kl", "kl(uint64_t rdi, uint32_t rsi)\n{\n    clob();\n");
  // So where the function read the parameter before the call too.
  Has("kwc", "kwc(uint64_t rdi, uint32_t rsi)\n");
  // Passed on from a block that can be entered with the parameter, the
  // destination reads the parameter as it reads what it is passed.
  Has("uncc", "uncc(uint32_t rdi, uint64_t rsi, uint32_t rdx, uint64_t rcx)\n");
  Has("uncbc",
      "uncbc(uint8_t *rdi, uint64_t rsi, uint32_t rdx, uint64_t rcx)\n");
  // Passed on from a block that is never entered with it, the register is
  // still the one variable the text has for it, which is as wide as what
  // the destination reads of it; how the destination reaches memory
  // through it says nothing of the parameter.
  Has("undc", "undc(uint64_t rdi, uint32_t rsi, uint32_t rdx, uint64_t rcx)\n");
  Has("unlc", "unlc(uint32_t rdi, uint32_t rsi, uint32_t rdx, uint64_t rcx)\n");
  Has("unwc", "unwc(uint64_t rdi, uint32_t rsi, uint32_t rdx, uint64_t rcx)\n");
}

// A slot of the function's own frame that only bytes are read through,
// or that a routine of the C library takes as a string, holds a pointer to
// bytes, as a parameter does: the slot is declared one, and what is read
// through it is read as through a pointer. What the text names as the slot
// says so: a read of it, and a value stored in it, which code compiled
// without optimization reads back at once.
//
//   walk:    push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//            movq $0, -16(%rbp); 1: mov -16(%rbp), %rax;
//            movzbl (%rax), %eax; test %al, %al; je 2f; addq $1, -16(%rbp);
//            jmp 1b; 2: pop %rbp; ret
//   stored:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; call get;
//            mov %rax, -8(%rbp); mov -8(%rbp), %rax; movzbl 1(%rax), %eax;
//            leave; ret
//   passed:  as stored, then mov -8(%rbp), %rax; mov %rax, %rdi;
//            call *strlen; leave; ret
//   indexed: as stored, then mov -8(%rbp), %rax; lea table(%rip), %rdx;
//            movzbl (%rdx,%rax), %eax; leave; ret
//   wide:    as stored, then mov -8(%rbp), %rax; mov 8(%rax), %rax;
//            leave; ret
//   zeroed:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; movq $0, -8(%rbp);
//            xor %edi, %edi; call *strlen; mov -8(%rbp), %rax; leave; ret
//   eighth:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; movq $8, -8(%rbp);
//            movzbl 8(%rdi), %eax; mov -8(%rbp), %rdx; add %rdx, %rax;
//            leave; ret
//   literal: push %rbp; mov %rsp, %rbp; sub $16, %rsp; lea table, %rax;
//            mov %rax, -8(%rbp); mov -8(%rbp), %rax; movzbl (%rax), %eax;
//            leave; ret
//   sized:   push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %rdi, -16(%rbp);
//            call get; mov %rax, -8(%rbp); mov -16(%rbp), %rdx;
//            mov (%rdx), %rdx; mov -8(%rbp), %rax; movb $10, (%rdx,%rax);
//            leave; ret
//   counted: push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %esi, -12(%rbp);
//            call get; mov %rax, -8(%rbp); movslq -12(%rbp), %rdx;
//            mov -8(%rbp), %rax; movzbl (%rax,%rdx), %eax; leave; ret
//   ucounted: the same with mov -12(%rbp), %edx for the movslq
//   scaled:  push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %esi, -12(%rbp);
//            call get; mov %rax, -8(%rbp); mov -8(%rbp), %rax;
//            movzbl (%rax), %ecx; movslq -12(%rbp), %rdx;
//            mov (%rax,%rdx,4), %eax; add %ecx, %eax; leave; ret
//   get:     mov $0, %eax; ret
TEST(FastDecompile, ASlotOnlyBytesAreReadThroughHoldsAPointerToBytes) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8, 0x48, 0xc7, 0x45, 0xf0,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x45, 0xf0, 0x0f, 0xb6, 0x00, 0x84,
      0xc0, 0x74, 0x07, 0x48, 0x83, 0x45, 0xf0, 0x01, 0xeb, 0xee, 0x5d, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0xe8, 0xa3, 0x01, 0x00,
      0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x40,
      0x01, 0xc9, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x10, 0xe8, 0x83, 0x01, 0x00, 0x00, 0x48, 0x89, 0x45,
      0xf8, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x89, 0xc7, 0xff, 0x15, 0x92, 0x1f,
      0x00, 0x00, 0xc9, 0xc3, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0xe8, 0x63, 0x01, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45,
      0xf8, 0x48, 0x8d, 0x15, 0x64, 0x01, 0x00, 0x00, 0x0f, 0xb6, 0x04, 0x02,
      0xc9, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0xe8, 0x33, 0x01, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45,
      0xf8, 0x48, 0x8b, 0x40, 0x08, 0xc9, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0xc7, 0x45, 0xf8,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xff, 0xff, 0x15, 0x28, 0x1f, 0x00, 0x00,
      0x48, 0x8b, 0x45, 0xf8, 0xc9, 0xc3, 0x66, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x10, 0x48, 0xc7, 0x45, 0xf8, 0x08, 0x00, 0x00, 0x00,
      0x0f, 0xb6, 0x47, 0x08, 0x48, 0x8b, 0x55, 0xf8, 0x48, 0x01, 0xd0, 0xc9,
      0xc3, 0x0f, 0x1f, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0x48, 0x8d, 0x05, 0xe1, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48,
      0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0xc9, 0xc3, 0x0f, 0x1f, 0x40, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0x7d, 0xf0,
      0xe8, 0xaf, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x55,
      0xf0, 0x48, 0x8b, 0x12, 0x48, 0x8b, 0x45, 0xf8, 0xc6, 0x04, 0x02, 0x0a,
      0xc9, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x89, 0x75, 0xf4, 0xe8,
      0x80, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x63, 0x55, 0xf4,
      0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x04, 0x10, 0xc9, 0xc3, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x89, 0x75, 0xf4, 0xe8,
      0x50, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x8b, 0x55, 0xf4, 0x48,
      0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x04, 0x10, 0xc9, 0xc3, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x89, 0x75, 0xf4, 0xe8,
      0x20, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45, 0xf8,
      0x0f, 0xb6, 0x08, 0x48, 0x63, 0x55, 0xf4, 0x8b, 0x04, 0x90, 0x01, 0xc8,
      0xc9, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xb8, 0x00, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  static constexpr uint8_t Slots[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "strlen", 0x403000);
  const std::string Text = fasttest::decompile(Image, {{0x401000, "walk"},
                                                       {0x401030, "stored"},
                                                       {0x401050, "passed"},
                                                       {0x401070, "indexed"},
                                                       {0x4010a0, "wide"},
                                                       {0x4010c0, "zeroed"},
                                                       {0x4010e0, "eighth"},
                                                       {0x401100, "literal"},
                                                       {0x401120, "sized"},
                                                       {0x401150, "counted"},
                                                       {0x401180, "ucounted"},
                                                       {0x4011b0, "scaled"},
                                                       {0x4011e0, "get"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  // Read a byte at a time and moved a byte at a time.
  Has("walk", "    uint8_t *var_10;\n    var_10 = 0;\n");
  Has("walk", "        uint8_t v1 = *var_10;\n");
  Has("walk", "        var_10 = var_10 + 1;\n");
  // A value stored in the slot and read back at once is the slot's.
  Has("stored", "    uint8_t *var_8;\n    var_8 = get();\n"
                "    return var_8[1];\n");
  // Passed where strlen takes its string.
  Has("passed", "    uint8_t *var_8;\n    var_8 = get();\n"
                "    return strlen(var_8);\n");
  // Added to an address of the image, it is an index; read wider than a
  // byte, it is no pointer to bytes but to a record of which nothing is
  // known.
  Has("indexed", "    uint64_t var_8;\n");
  Has("wide", "    void *var_8;\n");
  // A number given to the slot is no value of its own: the same number
  // passed as a string, or added to another register in an address, is
  // not the slot read.
  Has("zeroed", "    uint64_t var_8;\n");
  Has("eighth", "    uint64_t var_8;\n");
  // An address of the image is the same address wherever it is read.
  Has("literal", "    uint8_t *var_8;\n");
  // Added to an address read from memory, the slot may as well be the
  // number that indexes it; added to an int widened, it is the address.
  Has("sized", "    uint64_t var_8;\n");
  Has("counted", "    uint8_t *var_8;\n");
  Has("ucounted", "    uint8_t *var_8;\n");
  // An element four bytes wide at a scaled index is no byte: the slot
  // points to something else.
  Has("scaled", "    void *var_8;\n");
  // So where the image lies low, and the table's address is a number a
  // field of a record could lie at: it is the image's.
  BinaryImage Lying;
  Lying.Format = BinaryFormat::ELF;
  Lying.Arch = Arch::X64;
  Lying.Bits = Bitness::Bits64;
  Lying.Base = 0x1000;
  Lying.Entry = 0x2000;
  fasttest::mapBytes(Lying, ".text", 0x2000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Low =
      fasttest::decompile(Lying, {{0x2070, "indexed"}, {0x21e0, "get"}});
  EXPECT_NE(functionText(Low, "indexed").find("    uint64_t var_8;\n"),
            std::string::npos)
      << Low;
}

// A parameter the function passes on whole to a routine of the C library is
// read as the routine's declaration has it: as wide as the integer the
// routine takes, a pointer to bytes where it takes characters, and a
// pointer to nothing told where it takes a pointer to anything.
//
//   shut:   jmp *close
//   frees:  jmp *free
//   both:   push %rbx; mov %rdi, %rbx; call *strlen; mov %rbx, %rdi;
//           pop %rbx; jmp *free
//   copies: jmp *memcpy
//   mixed:  mov (%rdi), %eax; jmp *free
//   fd:     test %edi, %edi; js 1f; jmp *close; 1: ret
//   wided:  cmp $0, %rdi; je 1f; jmp *close; 1: ret
//   lde:    jmp *ldexp
//   uni:    test %edx, %edx; je 2f; mov %rcx, %rdi; test %esi, %esi;
//           je 2f; jmp *strlen; 2: ret
//   unic:   jmp uni
//   ec:     movzbl (%rdi), %eax; test %eax, %eax; je 1f; call *free;
//           1: movb $0x64, (%rdi); ret
TEST(FastDecompile, AParameterPassedToALibraryRoutineIsWhatTheRoutineDeclares) {
  static constexpr uint8_t Code[] = {
      0xff, 0x25, 0xfa, 0x1f, 0x00, 0x00, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xff, 0x25, 0xf2, 0x1f, 0x00, 0x00, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
      0xff, 0x15, 0xe6, 0x1f, 0x00, 0x00, 0x48, 0x89, 0xdf, 0x5b, 0xff, 0x25,
      0xd4, 0x1f, 0x00, 0x00, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xff, 0x25, 0xd2, 0x1f, 0x00, 0x00, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x07, 0xff, 0x25,
      0xb0, 0x1f, 0x00, 0x00, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x85, 0xff, 0x78, 0x06, 0xff, 0x25, 0x96, 0x1f, 0x00, 0x00, 0xc3, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x48, 0x83, 0xff, 0x00, 0x74, 0x06, 0xff, 0x25,
      0x84, 0x1f, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x00, 0xff, 0x25, 0x9a, 0x1f,
      0x00, 0x00, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x85, 0xd2, 0x74, 0x0d, 0x48, 0x89, 0xcf, 0x85, 0xf6, 0x74, 0x06, 0xff,
      0x25, 0x6f, 0x1f, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xeb, 0xde, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x0f, 0xb6, 0x07, 0x85, 0xc0, 0x74, 0x06, 0xff, 0x15, 0x3b, 0x1f, 0x00,
      0x00, 0xc6, 0x07, 0x64, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  static constexpr uint8_t Slots[40] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "close", 0x403000);
  fasttest::bindImport(Image, "free", 0x403008);
  fasttest::bindImport(Image, "strlen", 0x403010);
  fasttest::bindImport(Image, "memcpy", 0x403018);
  fasttest::bindImport(Image, "ldexp", 0x403020);
  const std::string Text = fasttest::decompile(Image, {{0x401000, "shut"},
                                                       {0x401010, "frees"},
                                                       {0x401020, "both"},
                                                       {0x401040, "copies"},
                                                       {0x401050, "mixed"},
                                                       {0x401060, "fd"},
                                                       {0x401070, "wided"},
                                                       {0x401080, "lde"},
                                                       {0x401090, "uni"},
                                                       {0x4010b0, "unic"},
                                                       {0x4010c0, "ec"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("shut", "shut(uint32_t rdi)\n{\n    return close(rdi); // jumps there");
  Has("fd", "fd(uint32_t rdi)\n{\n    if ((int32_t)rdi < 0) {");
  // Read whole by the function itself, it is as wide as that.
  Has("wided", "wided(uint64_t rdi)\n{\n    if (rdi == 0) {");
  Has("frees", "frees(void *rdi)\n{\n    return free(rdi); // jumps there");
  Has("copies", "copies(void *rdi, void *rsi, uint64_t rdx)\n{\n"
                "    return memcpy(rdi, rsi, rdx); // jumps there");
  // A string to one routine and a pointer to anything to another is a
  // pointer to bytes; read four bytes wide by the function itself, it is a
  // pointer to numbers of that width.
  Has("both", "both(uint8_t *rdi)\n{\n    strlen(rdi);\n"
              "    return free(rdi); // jumps there");
  Has("mixed", "mixed(uint32_t *rdi)\n{\n    return free(rdi); // jumps there");
  // A floating argument goes in a register of its own, and takes no
  // integer position.
  Has("lde", "lde(uint32_t rdi, uint64_t xmm0_0)\n{\n"
             "    return ldexp(rdi, xmm0_0); // jumps there");
  // Passed on from a block that is never entered with the parameter, what
  // the routine takes there says nothing of it.
  Has("unic", "unic(uint64_t rdi, uint32_t rsi, uint32_t rdx, uint64_t rcx)\n");
  // What a call leaves in the register is nothing the text assigns it: the
  // parameter is the pointer it was where a later block writes through it.
  Has("ec", "ec(uint8_t *rdi)\n");
}

// A function that returns nothing and ends with a choice between returning
// at once and one more statement has the statement under the `if`: compiled,
// `if (c) statement;` and `if (!c) return; statement;` are the same code,
// and the first is what a source usually has for one statement.
//
//   quiet:   ret
//   wrapped: cmpl $0, flag(%rip); jne 1f; ret; 1: jmp quiet
//   turned:  cmpl $0, flag(%rip); je 1f; jmp quiet; 1: ret
//   stores:  cmpl $0, flag(%rip); jne 1f; ret; 1: movl $7, flag+4(%rip); ret
//   both2:   cmpl $0, flag(%rip); jne 1f; ret;
//            1: movl $7, flag+4(%rip); jmp quiet
//   valued:  cmpl $0, flag(%rip); jne 1f; xor %eax, %eax; ret;
//            1: mov $1, %eax; ret
// A function of the image found never to return: what the compiler put
// after a call of it, where nothing else comes, is the caller's code.
//   forever: jmp forever
//   starter: push %rbp; mov %rsp, %rbp; call forever; call after;
//            pop %rbp; ret
//   after:   ret
//   tailnop: push %rbp; mov %rsp, %rbp; call forever; nop; leave; ret
//   outer:   push %rbp; mov %rsp, %rbp; call starter; call after;
//            pop %rbp; ret
//   ends:    push %rbp; mov %rsp, %rbp; call forever; (no-ops to) ending:
//   ending:  ret
//   joined:  push %rbp; mov %rsp, %rbp; test %edi, %edi; je 1f;
//            call forever; 1: call after; pop %rbp; ret
//   quits:   push %rbp; mov %rsp, %rbp; xor %edi, %edi; call *exit;
//            call after; pop %rbp; ret
//   abuts:   push %rbp; mov %rsp, %rbp; 7 x nop; call forever
//   next16:  call after; ret
//   stated:  jmp stated
//   tells:   push %rbp; mov %rsp, %rbp; call stated; call after;
//            pop %rbp; ret
//   trapped: push %rbp; mov %rsp, %rbp; call forever; int3; int3
//   zeroed:  push %rbp; mov %rsp, %rbp; call after; nop; .long 0
//   zeroword: push %rbp; mov %rsp, %rbp; call after; .long 0;
//            mov $1, %eax; pop %rbp; ret
//   padded:  push %rbp; mov %rsp, %rbp; test %edi, %edi; je 1f;
//            call forever; (no-ops to) 1: call after; pop %rbp; ret
TEST(FastDecompile, CodeAfterACallFoundNeverToReturnIsTheCallersOwn) {
  static constexpr uint8_t Code[] = {
      0xeb, 0xfe, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0xe8, 0xe7, 0xff, 0xff,
      0xff, 0xe8, 0x02, 0x00, 0x00, 0x00, 0x5d, 0xc3, 0xc3, 0x0f, 0x1f, 0x40,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0xe8, 0xc7, 0xff, 0xff, 0xff, 0x90, 0xc9, 0xc3,
      0x0f, 0x1f, 0x40, 0x00, 0x55, 0x48, 0x89, 0xe5, 0xe8, 0xc7, 0xff, 0xff,
      0xff, 0xe8, 0xd2, 0xff, 0xff, 0xff, 0x5d, 0xc3, 0x55, 0x48, 0x89, 0xe5,
      0xe8, 0xa7, 0xff, 0xff, 0xff, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
      0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x85, 0xff, 0x74, 0x05,
      0xe8, 0x83, 0xff, 0xff, 0xff, 0xe8, 0x9e, 0xff, 0xff, 0xff, 0x5d, 0xc3,
      0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x55, 0x48, 0x89, 0xe5, 0x31, 0xff, 0xff, 0x15, 0x64, 0x1f, 0x00, 0x00,
      0xe8, 0x7f, 0xff, 0xff, 0xff, 0x5d, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xe8, 0x40, 0xff, 0xff, 0xff,
      0xe8, 0x5b, 0xff, 0xff, 0xff, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xeb, 0xfe, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0xe8, 0xe7, 0xff, 0xff, 0xff, 0xe8, 0x32, 0xff, 0xff, 0xff, 0x5d, 0xc3,
      0x55, 0x48, 0x89, 0xe5, 0xe8, 0x07, 0xff, 0xff, 0xff, 0xcc, 0xcc, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0xe8, 0x17, 0xff, 0xff,
      0xff, 0x90, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
      0xe8, 0x07, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xb8, 0x01, 0x00,
      0x00, 0x00, 0x5d, 0xc3, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x85, 0xff, 0x74, 0x08,
      0xe8, 0xc3, 0xfe, 0xff, 0xff, 0x0f, 0x1f, 0x00, 0xe8, 0xdb, 0xfe, 0xff,
      0xff, 0x5d, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  static constexpr uint8_t Slots[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "exit", 0x403000);
  // The user says stated never returns.
  Image.UserNoReturn[0x4010d0] = true;
  const std::string Text = fasttest::decompile(Image, {{0x401000, "forever"},
                                                       {0x401010, "starter"},
                                                       {0x401020, "after"},
                                                       {0x401030, "tailnop"},
                                                       {0x401040, "outer"},
                                                       {0x401050, "ends"},
                                                       {0x401060, "ending"},
                                                       {0x401070, "joined"},
                                                       {0x401090, "quits"},
                                                       {0x4010b0, "abuts"},
                                                       {0x4010c0, "next16"},
                                                       {0x4010d0, "stated"},
                                                       {0x4010e0, "tells"},
                                                       {0x4010f0, "trapped"},
                                                       {0x401100, "zeroed"},
                                                       {0x401110, "zeroword"},
                                                       {0x401130, "padded"}});
  const auto Body = [&](const char *Name) {
    const std::string Heading = std::string(Name) + "(";
    const size_t At = Text.find(Heading);
    EXPECT_NE(At, std::string::npos) << Name << "\n" << Text;
    if (At == std::string::npos)
      return std::string();
    return Text.substr(At, Text.find("\n}\n", At) - At);
  };
  // The compiler went on after the call: the source did.
  for (const char *Name : {"starter", "tailnop"})
    EXPECT_EQ(Body(Name).find("does not return"), std::string::npos)
        << Body(Name);
  EXPECT_NE(Body("starter").find("    forever();\n    after();"),
            std::string::npos)
      << Body("starter");
  // So does a caller of a function that goes on.
  EXPECT_NE(Body("outer").find("    starter();\n    after();"),
            std::string::npos)
      << Body("outer");
  // Filler up to the next function, code another path reaches and a routine
  // of the library that never returns end the path as before.
  EXPECT_NE(Body("ends").find("forever(); // does not return"),
            std::string::npos)
      << Body("ends");
  EXPECT_NE(Body("joined").find("forever(); // does not return"),
            std::string::npos)
      << Body("joined");
  // So do the no-ops a compiler aligns that code with.
  EXPECT_NE(Body("padded").find("forever(); // does not return"),
            std::string::npos)
      << Body("padded");
  EXPECT_NE(Body("quits").find("exit(0); // does not return"),
            std::string::npos)
      << Body("quits");
  // So does another function right after the call, and a function the user
  // says never returns.
  EXPECT_NE(Body("abuts").find("forever(); // does not return"),
            std::string::npos)
      << Body("abuts");
  EXPECT_NE(Body("tells").find("stated(); // does not return"),
            std::string::npos)
      << Body("tells");
  // A trap after the call is what a compiler puts after one it knows does
  // not come back.
  EXPECT_NE(Body("trapped").find("forever(); // does not return"),
            std::string::npos)
      << Body("trapped");
  // And a call of a function that returns, after which the compiler put
  // nothing but filler, is one that does not come back here.
  EXPECT_NE(Body("zeroed").find("after(); // does not return"),
            std::string::npos)
      << Body("zeroed");
  // A word of zeros is no instruction a compiler writes, whatever follows.
  EXPECT_NE(Body("zeroword").find("after(); // does not return"),
            std::string::npos)
      << Body("zeroword");
}

// What follows a call of a function found never to return may be a case of
// a table, which the walk knows of only once it has read the jump: it is no
// code the compiler put after the call.
//   forever: jmp forever
//   after:   ret
//   switchy: push %rbp; mov %rsp, %rbp; test %esi, %esi; jne 2f;
//            call forever
//            c1: call after; jmp done
//            2: cmp $1, %edi; ja done; mov %edi, %edi; lea table, %rax;
//            movslq (%rax,%rdi,4), %rdx; add %rdx, %rax; jmp *%rax
//            done: pop %rbp; ret
//   table, at 0x403000: .long done - table, c1 - table
TEST(FastDecompile, ACaseAfterACallFoundNeverToReturnIsTheTablesOwn) {
  static constexpr uint8_t Code[] = {
      0xeb, 0xfe, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84,
      0x00, 0x00, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66,
      0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55,
      0x48, 0x89, 0xe5, 0x85, 0xf6, 0x75, 0x0c, 0xe8, 0xd3, 0xff, 0xff,
      0xff, 0xe8, 0xde, 0xff, 0xff, 0xff, 0xeb, 0x17, 0x83, 0xff, 0x01,
      0x77, 0x12, 0x89, 0xff, 0x48, 0x8d, 0x05, 0xbe, 0x1f, 0x00, 0x00,
      0x48, 0x63, 0x14, 0xb8, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0x5d, 0xc3};
  // The offsets of done and c1 from the table.
  static constexpr uint8_t Table[] = {0x4b, 0xe0, 0xff, 0xff,
                                      0x2d, 0xe0, 0xff, 0xff};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rodata", 0x403000, SegmentFlags::Readable,
                     std::begin(Table), std::end(Table));
  const std::string Text = fasttest::decompile(
      Image,
      {{0x401000, "forever"}, {0x401010, "after"}, {0x401020, "switchy"}});
  const std::string Switchy = fasttest::functionText(Text, "switchy");
  EXPECT_NE(Switchy.find("forever(); // does not return"), std::string::npos)
      << Text;
  EXPECT_NE(Switchy.find("case 1:"), std::string::npos) << Text;
}

// An image whose property note says every function an indirect branch may
// reach starts with endbr64: one that starts without it is reached by no
// such branch, which its heading says.
//   marked: endbr64; mov $1, %eax; ret
//   plain:  mov $2, %eax; ret
TEST(FastDecompile, AFunctionWithoutTheBranchTargetMarkIsNoBranchTarget) {
  static constexpr uint8_t Code[] = {
      0xf3, 0x0f, 0x1e, 0xfa, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x66,
      0x0f, 0x1f, 0x44, 0x00, 0x00, 0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3};
  // A GNU property note: FEATURE_1_AND with IBT and SHSTK.
  static constexpr uint8_t Note[] = {
      0x04, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00,
      0x00, 'G',  'N',  'U',  0x00, 0x02, 0x00, 0x00, 0xc0, 0x04, 0x00,
      0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  // GNU_PROPERTY_1_NEEDED with its lowest bit, then FEATURE_1_AND with
  // SHSTK alone.
  static constexpr uint8_t ShadowStackOnly[] = {
      0x04, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
      'G',  'N',  'U',  0x00, 0x00, 0x80, 0x00, 0xb0, 0x04, 0x00, 0x00, 0x00,
      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0xc0,
      0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  const auto Text = [&](bool Marks, llvm::ArrayRef<uint8_t> Property) {
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", 0x401000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    fasttest::mapBytes(Image, ".note.gnu.property", 0x402000,
                       SegmentFlags::Readable, Property.begin(),
                       Property.end());
    Image.ELFMetadata.emplace();
    if (Marks)
      Image.ELFMetadata->ProgramHeaders.push_back(
          {llvm::ELF::PT_GNU_PROPERTY, llvm::ELF::PF_R, 0x1000, 0x402000,
           Property.size(), Property.size(), 8});
    return fasttest::decompile(Image,
                               {{0x401000, "marked"}, {0x401010, "plain"}});
  };
  const std::string Marked = Text(true, Note);
  EXPECT_NE(Marked.find("__attribute__((nocf_check)) uint32_t plain()"),
            std::string::npos)
      << Marked;
  EXPECT_NE(Marked.find("\nuint32_t marked()"), std::string::npos) << Marked;
  const std::string Unmarked = Text(false, Note);
  EXPECT_EQ(Unmarked.find("nocf_check"), std::string::npos) << Unmarked;
  // Only the feature property says what the code was built with.
  const std::string Shadow = Text(true, ShadowStackOnly);
  EXPECT_EQ(Shadow.find("nocf_check"), std::string::npos) << Shadow;
}

// A frame variable the code only reads as a signed number, in signed
// comparisons, is declared signed, and read without a cast: as the source's
// int, which a compiler compares where it lies. One read as an unsigned
// number, or both ways, stays unsigned.
//   sloop: push %rbp; mov %rsp, %rbp; mov %edi, -0x14(%rbp);
//          movl $0, -4(%rbp); movl $0, -8(%rbp); jmp 2f;
//          1: mov -8(%rbp), %eax; add %eax, -4(%rbp); addl $1, -8(%rbp);
//          2: mov -8(%rbp), %eax; cmp -0x14(%rbp), %eax; jl 1b;
//          mov -4(%rbp), %eax; pop %rbp; ret
//   uloop: as sloop, with jb
//   mixed: push %rbp; mov %rsp, %rbp; mov %edi, -0x14(%rbp);
//          mov -0x14(%rbp), %eax; mov %eax, -4(%rbp);
//          cmpl $0x7f, -4(%rbp); jg 1f; cmpl $0x40, -4(%rbp); jae 1f;
//          mov $0, %eax; pop %rbp; ret; 1: mov $1, %eax; pop %rbp; ret
TEST(FastDecompile, AVariableOnlyReadAsASignedNumberIsDeclaredSigned) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xec, 0xc7, 0x45, 0xfc, 0x00, 0x00,
      0x00, 0x00, 0xc7, 0x45, 0xf8, 0x00, 0x00, 0x00, 0x00, 0xeb, 0x0a, 0x8b,
      0x45, 0xf8, 0x01, 0x45, 0xfc, 0x83, 0x45, 0xf8, 0x01, 0x8b, 0x45, 0xf8,
      0x3b, 0x45, 0xec, 0x7c, 0xee, 0x8b, 0x45, 0xfc, 0x5d, 0xc3, 0x66, 0x90,
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xec, 0xc7, 0x45, 0xfc, 0x00, 0x00,
      0x00, 0x00, 0xc7, 0x45, 0xf8, 0x00, 0x00, 0x00, 0x00, 0xeb, 0x0a, 0x8b,
      0x45, 0xf8, 0x01, 0x45, 0xfc, 0x83, 0x45, 0xf8, 0x01, 0x8b, 0x45, 0xf8,
      0x3b, 0x45, 0xec, 0x72, 0xee, 0x8b, 0x45, 0xfc, 0x5d, 0xc3, 0x66, 0x90,
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xec, 0x8b, 0x45, 0xec, 0x89, 0x45,
      0xfc, 0x83, 0x7d, 0xfc, 0x7f, 0x7f, 0x0d, 0x83, 0x7d, 0xfc, 0x40, 0x73,
      0x07, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x5d, 0xc3, 0xb8, 0x01, 0x00, 0x00,
      0x00, 0x5d, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "sloop"}, {0x401030, "uloop"}, {0x401060, "mixed"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(fasttest::functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("sloop", "    int32_t var_8;\n    uint32_t var_4;\n");
  Has("sloop", "uint32_t sloop(int32_t var_14 /* rdi */)\n");
  Has("sloop", "    while (var_8 < var_14) {\n");
  Has("uloop", "    uint32_t var_8;\n");
  Has("uloop", "    while (var_8 < var_14) {\n");
  Has("mixed", "    uint32_t var_4;\n");
  Has("mixed", "    if ((int32_t)var_4 > 0x7f || var_4 >= 0x40) {\n");
}

// An unsigned operation on a value made of a variable declared signed casts
// the value first, as C converts it, and a byte declared signed is promoted
// as C promotes it:
//   digit: endbr64; push %rbp; mov %rsp, %rbp; mov %edi, -0x14(%rbp);
//          mov -0x14(%rbp), %eax; mov %eax, -4(%rbp); cmpl $0, -4(%rbp);
//          jns 1f; mov $-1, %eax; jmp 2f; 1: mov -4(%rbp), %eax;
//          sub $0x30, %eax; cmp $9, %eax; setbe %al; movzbl %al, %eax;
//          2: pop %rbp; ret
//   small: endbr64; push %rbp; mov %rsp, %rbp; mov %edi, %eax;
//          mov %al, -0x14(%rbp); movzbl -0x14(%rbp), %eax; mov %al, -1(%rbp);
//          cmpb $0, -1(%rbp); jns 1f; cmpb $0x80, -1(%rbp); sete %al;
//          movzbl %al, %eax; jmp 2f; 1: movsbl -1(%rbp), %eax; add $1, %eax;
//          2: pop %rbp; ret
TEST(FastDecompile, ASignedVariableIsCastWhereAnUnsignedOperationReadsIt) {
  static constexpr uint8_t Code[] = {
      0xf3, 0x0f, 0x1e, 0xfa, 0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xec, 0x8b,
      0x45, 0xec, 0x89, 0x45, 0xfc, 0x83, 0x7d, 0xfc, 0x00, 0x79, 0x07, 0xb8,
      0xff, 0xff, 0xff, 0xff, 0xeb, 0x0f, 0x8b, 0x45, 0xfc, 0x83, 0xe8, 0x30,
      0x83, 0xf8, 0x09, 0x0f, 0x96, 0xc0, 0x0f, 0xb6, 0xc0, 0x5d, 0xc3, 0x90,
      0xf3, 0x0f, 0x1e, 0xfa, 0x55, 0x48, 0x89, 0xe5, 0x89, 0xf8, 0x88, 0x45,
      0xec, 0x0f, 0xb6, 0x45, 0xec, 0x88, 0x45, 0xff, 0x80, 0x7d, 0xff, 0x00,
      0x79, 0x0c, 0x80, 0x7d, 0xff, 0x80, 0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0,
      0xeb, 0x07, 0x0f, 0xbe, 0x45, 0xff, 0x83, 0xc0, 0x01, 0x5d, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "digit"}, {0x401030, "small"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(fasttest::functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("digit", "    int32_t var_4;\n");
  Has("digit", "    return (uint32_t)(var_4 - 0x30) <= 9;\n");
  Has("small", "uint32_t small(int8_t var_14 /* rdi */)\n");
  Has("small", "    int8_t var_1;\n");
  Has("small", "        return (uint8_t)var_1 == 0x80;\n");
  Has("small", "    return var_1 + 1;\n");
}

// A function that widens its result by the sign of a narrower value gives
// back the whole register, which its heading declares, unsigned as every
// call is read: a caller that reads the upper half reads the sign, as C
// converts `int32_t` to `uint64_t`. One that gives back the low half alone,
// which the machine zero-extends, keeps the narrow unsigned type.
//   widened: endbr64; push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp);
//            mov -4(%rbp), %eax; cltq; pop %rbp; ret
//   low:     endbr64; push %rbp; mov %rsp, %rbp; mov %edi, -4(%rbp);
//            mov -4(%rbp), %eax; pop %rbp; ret
TEST(FastDecompile, AResultWidenedByItsSignIsDeclaredWhole) {
  static constexpr uint8_t Code[] = {
      0xf3, 0x0f, 0x1e, 0xfa, 0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0x8b,
      0x45, 0xfc, 0x48, 0x98, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xf3, 0x0f, 0x1e, 0xfa,
      0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0x8b, 0x45, 0xfc, 0x5d, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "widened"}, {0x401020, "low"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(fasttest::functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("widened", "uint64_t widened(int32_t var_4 /* rdi */)\n");
  Has("widened", "    return (int32_t)var_4;\n");
  Has("low", "uint32_t low(uint32_t var_4 /* rdi */)\n");
  Has("low", "    return var_4;\n");
}

// A call whose result the next call is passed once, and nothing else reads,
// is written among that call's arguments, as the source wrote it: the call
// of strlen, which writes no memory, beside a read of a global it cannot
// change. A call that may write memory keeps its line where the next call
// also reads memory: C reads the arguments of a call in no fixed order.
//   wipe: push %rbp; mov %rsp, %rbp; mov G(%rip), %rax; test %rax, %rax;
//         je 1f; mov G(%rip), %rax; mov %rax, %rdi; call *strlen;
//         mov %rax, %rdx; mov G(%rip), %rax; mov %rdx, %rsi;
//         mov %rax, %rdi; call *fputs; 1: pop %rbp; ret
//   kept: push %rbp; mov %rsp, %rbp; mov G(%rip), %rax; mov %rax, %rdi;
//         call *getenv; mov %rax, %rdx; mov G(%rip), %rax;
//         mov %rdx, %rsi; mov %rax, %rdi; call *fputs;
//         pop %rbp; ret
//   twice: push %rbx; mov G(%rip), %rdi; call *strlen; mov %rax, %rbx;
//          mov %rax, %rsi; mov G(%rip), %rdi; call *fputs;
//          mov %rbx, %rax; pop %rbx; ret
//   narrow: push %rbx; mov G(%rip), %rdi; call *strlen; mov %eax, %ebx;
//           mov %eax, %esi; mov G(%rip), %rdi; call *fputs;
//           mov %ebx, %eax; pop %rbx; ret
TEST(FastDecompile, ACallIsWrittenInTheArgumentsOfTheCallItIsPassedTo) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0xf5, 0x2f, 0x00, 0x00, 0x48,
      0x85, 0xc0, 0x74, 0x26, 0x48, 0x8b, 0x05, 0xe9, 0x2f, 0x00, 0x00, 0x48,
      0x89, 0xc7, 0xff, 0x15, 0xe0, 0x1f, 0x00, 0x00, 0x48, 0x89, 0xc2, 0x48,
      0x8b, 0x05, 0xd6, 0x2f, 0x00, 0x00, 0x48, 0x89, 0xd6, 0x48, 0x89, 0xc7,
      0xff, 0x15, 0xd2, 0x1f, 0x00, 0x00, 0x5d, 0xc3, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0xb5,
      0x2f, 0x00, 0x00, 0x48, 0x89, 0xc7, 0xff, 0x15, 0xbc, 0x1f, 0x00, 0x00,
      0x48, 0x89, 0xc2, 0x48, 0x8b, 0x05, 0xa2, 0x2f, 0x00, 0x00, 0x48, 0x89,
      0xd6, 0x48, 0x89, 0xc7, 0xff, 0x15, 0x9e, 0x1f, 0x00, 0x00, 0x5d, 0xc3,
      0x0f, 0x1f, 0x40, 0x00, 0x53, 0x48, 0x8b, 0x3d, 0x88, 0x2f, 0x00, 0x00,
      0xff, 0x15, 0x82, 0x1f, 0x00, 0x00, 0x48, 0x89, 0xc3, 0x48, 0x89, 0xc6,
      0x48, 0x8b, 0x3d, 0x75, 0x2f, 0x00, 0x00, 0xff, 0x15, 0x77, 0x1f, 0x00,
      0x00, 0x48, 0x89, 0xd8, 0x5b, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x8b, 0x3d, 0x58, 0x2f, 0x00, 0x00,
      0xff, 0x15, 0x52, 0x1f, 0x00, 0x00, 0x89, 0xc3, 0x89, 0xc6, 0x48, 0x8b,
      0x3d, 0x47, 0x2f, 0x00, 0x00, 0xff, 0x15, 0x49, 0x1f, 0x00, 0x00, 0x89,
      0xd8, 0x5b, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const uint8_t Slots[24] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  const uint8_t Data[8] = {};
  fasttest::mapBytes(Image, ".data", 0x404000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  fasttest::bindImport(Image, "strlen", 0x403000);
  fasttest::bindImport(Image, "fputs", 0x403008);
  fasttest::bindImport(Image, "getenv", 0x403010);
  const std::string Text = fasttest::decompile(Image, {{0x401000, "wipe"},
                                                       {0x401040, "kept"},
                                                       {0x401070, "twice"},
                                                       {0x4010a0, "narrow"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(fasttest::functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  Has("wipe",
      "        uint64_t v2 = fputs(qword_404000, strlen(qword_404000));\n");
  Has("kept", "    uint64_t v1 = getenv(qword_404000);\n");
  Has("kept", "    return fputs(qword_404000, v1);\n");
  // A result read again after the next call keeps its name.
  Has("twice", "    uint64_t v1 = strlen(qword_404000);\n");
  Has("twice", "    fputs(qword_404000, v1);\n");
  // So does its low half, which the next call is passed and the return
  // gives back.
  EXPECT_EQ(fasttest::functionText(Text, "narrow")
                .find("fputs(qword_404000, "
                      "(uint32_t)strlen("),
            std::string::npos)
      << Text;
}

// A routine of the library declares some of its parameters pointers: a
// pointer read from memory is passed to one as a pointer read, as C passes
// a pointer field, `strcmp(var_8, *(void **)var_10)`. A number the
// library takes is passed as it is.
//   cmpname: push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %rdi, -8(%rbp);
//            mov %rsi, -16(%rbp); mov -16(%rbp), %rax; mov (%rax), %rdx;
//            mov -8(%rbp), %rax; mov %rdx, %rsi; mov %rax, %rdi;
//            call *strcmp; leave; ret
//   counted: push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %rdi, -8(%rbp);
//            mov -8(%rbp), %rax; mov 8(%rax), %rdi; call *abs; leave; ret
TEST(FastDecompile, ALibraryPointerParameterIsPassedAPointerRead) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0x7d,
      0xf8, 0x48, 0x89, 0x75, 0xf0, 0x48, 0x8b, 0x45, 0xf0, 0x48, 0x8b,
      0x10, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x89, 0xd6, 0x48, 0x89, 0xc7,
      0xff, 0x15, 0xd9, 0x1f, 0x00, 0x00, 0xc9, 0xc3, 0x0f, 0x1f, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec,
      0x10, 0x48, 0x89, 0x7d, 0xf8, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x8b,
      0x78, 0x08, 0xff, 0x15, 0xbe, 0x1f, 0x00, 0x00, 0xc9, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const uint8_t Slots[16] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "strcmp", 0x403000);
  fasttest::bindImport(Image, "labs", 0x403008);
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "cmpname"}, {0x401030, "counted"}});
  EXPECT_NE(fasttest::functionText(Text, "cmpname")
                .find("    return strcmp(var_8, *var_10);\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(fasttest::functionText(Text, "counted")
                .find("    return labs(*(uint64_t *)(var_8 + 8));\n"),
            std::string::npos)
      << Text;
}

// A global read or written whole at its own address is the item IDA names
// by its width, which C declares of that type; an address taken, or an
// access no such name says, stays an address.
//   widths: movzbl g, %eax; movzwl g+2, %ecx; add %ecx, %eax;
//           add g+4, %eax; add g+8, %rax; movb $1, g; ret
//   floats: movss g+16, %xmm0; cvtss2sd %xmm0, %xmm0; addsd g+24, %xmm0; ret
//   taken:  lea g+32, %rdi; movdqu g+48, %xmm0; movdqu %xmm0, (%rdi);
//           jmp after
//   code:   movzbl after, %eax; ret
//   imp:    mov g+56 (the slot of puts), %rax; ret
//   patch:  mov %rdi, g+56; ret
//   abs:    mov $0x1000, %ecx; mov (%rcx), %eax; ret
//   after:  ret
// A call of a printf-family routine whose format is a constant string the
// image never changes passes what the format's conversions name: not a
// register the call's block set for something else, as unoptimized code
// sets rcx on its way to rsi, and an argument register a block before it
// set too, and the words past the registers. A format the strict reading
// does not take, or one in memory a program may write, says nothing.
//   temp:     push %rbx; mov %rdi, %rbx; call get; mov %eax, %edx;
//             lea fmt_u, %rcx; mov %rcx, %rsi; mov %rbx, %rdi;
//             mov $0, %eax; call *fprintf; pop %rbx; ret
//   unread:   sub $8, %rsp; mov %rdi, %rcx; test %esi, %esi; jne 1f;
//             lea fmt_s, %rdx; mov $1, %esi; mov $4, %edi; xor %eax, %eax;
//             call *__syslog_chk; 1: add $8, %rsp; ret
//   mixed:    sub $8, %rsp; mov %esi, %edx; mov %rdi, %rsi;
//             lea fmt_sf, %rdi; mov $1, %eax; call *printf; add $8, %rsp;
//             ret
//   counted:  as mixed, with mov $0, %eax
//   many:     sub $8, %rsp; push $7; push $6; mov $5..$1 to r9d..esi;
//             lea fmt_many, %rdi; xor %eax, %eax; call *printf;
//             add $24, %rsp; ret
//   writable: as temp, with fmt_w
//   translated: push %rbx; mov %edi, %ebx; mov $5, %edx; lea fmt_u, %rsi;
//             xor %edi, %edi; call *dcgettext; mov %rax, %rdi;
//             mov %ebx, %esi; mov $7, %edx; xor %eax, %eax;
//             call *printf; pop %rbx; ret
//   plural:   as translated, with ngettext(fmt_u, fmt_many, n)
//   kept:     sub $8, %rsp; mov %rdi, %rcx; test %esi, %esi; jne 1f;
//             lea fmt_d, %rdi; xor %eax, %eax; call *printf;
//             1: add $8, %rsp; ret
//   get:      mov $0, %eax; ret
TEST(FastDecompile, AFormatNamesWhatACallOfThePrintfFamilyPasses) {
  static constexpr uint8_t Code[] = {
      0x53, 0x48, 0x89, 0xfb, 0xe8, 0x87, 0x01, 0x00, 0x00, 0x89, 0xc2, 0x48,
      0x8d, 0x0d, 0xee, 0x0f, 0x00, 0x00, 0x48, 0x89, 0xce, 0x48, 0x89, 0xdf,
      0xb8, 0x00, 0x00, 0x00, 0x00, 0xff, 0x15, 0xdd, 0x1f, 0x00, 0x00, 0x5b,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x08, 0x48, 0x89, 0xf9, 0x85, 0xf6, 0x75, 0x19, 0x48,
      0x8d, 0x15, 0xfe, 0x0f, 0x00, 0x00, 0xbe, 0x01, 0x00, 0x00, 0x00, 0xbf,
      0x04, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xff, 0x15, 0xbc, 0x1f, 0x00, 0x00,
      0x48, 0x83, 0xc4, 0x08, 0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x08, 0x89, 0xf2, 0x48, 0x89, 0xfe, 0x48, 0x8d, 0x3d,
      0xa0, 0x0f, 0x00, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xff, 0x15, 0x8d,
      0x1f, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x48, 0x83, 0xec, 0x08,
      0x89, 0xf2, 0x48, 0x89, 0xfe, 0x48, 0x8d, 0x3d, 0x80, 0x0f, 0x00, 0x00,
      0xb8, 0x00, 0x00, 0x00, 0x00, 0xff, 0x15, 0x6d, 0x1f, 0x00, 0x00, 0x48,
      0x83, 0xc4, 0x08, 0xc3, 0x48, 0x83, 0xec, 0x08, 0x6a, 0x07, 0x6a, 0x06,
      0x41, 0xb9, 0x05, 0x00, 0x00, 0x00, 0x41, 0xb8, 0x04, 0x00, 0x00, 0x00,
      0xb9, 0x03, 0x00, 0x00, 0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0xbe, 0x01,
      0x00, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0x56, 0x0f, 0x00, 0x00, 0x31, 0xc0,
      0xff, 0x15, 0x36, 0x1f, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x66,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
      0xe8, 0xa7, 0x00, 0x00, 0x00, 0x89, 0xc2, 0x48, 0x8d, 0x0d, 0x0e, 0x2f,
      0x00, 0x00, 0x48, 0x89, 0xce, 0x48, 0x89, 0xdf, 0xb8, 0x00, 0x00, 0x00,
      0x00, 0xff, 0x15, 0xfd, 0x1e, 0x00, 0x00, 0x5b, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08,
      0x48, 0x89, 0xf9, 0x85, 0xf6, 0x75, 0x0f, 0x48, 0x8d, 0x3d, 0x2e, 0x0f,
      0x00, 0x00, 0x31, 0xc0, 0xff, 0x15, 0xde, 0x1e, 0x00, 0x00, 0x48, 0x83,
      0xc4, 0x08, 0xc3, 0x90, 0x53, 0x89, 0xfb, 0xba, 0x05, 0x00, 0x00, 0x00,
      0x48, 0x8d, 0x35, 0xc1, 0x0e, 0x00, 0x00, 0x31, 0xff, 0xff, 0x15, 0xd1,
      0x1e, 0x00, 0x00, 0x48, 0x89, 0xc7, 0x89, 0xde, 0xba, 0x07, 0x00, 0x00,
      0x00, 0x31, 0xc0, 0xff, 0x15, 0xaf, 0x1e, 0x00, 0x00, 0x5b, 0xc3, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x53, 0x89, 0xfb, 0x89, 0xfa, 0x48, 0x8d, 0x35,
      0xb4, 0x0e, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0x8d, 0x0e, 0x00, 0x00, 0xff,
      0x15, 0xa7, 0x1e, 0x00, 0x00, 0x48, 0x89, 0xc7, 0x89, 0xde, 0xba, 0x07,
      0x00, 0x00, 0x00, 0x31, 0xc0, 0xff, 0x15, 0x7d, 0x1e, 0x00, 0x00, 0x5b,
      0xc3, 0x0f, 0x1f, 0x00, 0xb8, 0x00, 0x00, 0x00, 0x00, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  // The formats, each at its place.
  std::vector<uint8_t> Formats(0x60, 0);
  const auto Put = [&](size_t At, const char *Text) {
    for (size_t I = 0; Text[I]; ++I)
      Formats[At + I] = static_cast<uint8_t>(Text[I]);
  };
  Put(0x00, "No user %lu\n");
  Put(0x10, "%s %f %d\n");
  Put(0x20, "%d %d %d %d %d %d %d\n");
  Put(0x40, "  s: %s\n");
  Put(0x50, "done\n");
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     Formats.data(), Formats.data() + Formats.size());
  const uint8_t Slots[40] = {};
  fasttest::mapBytes(Image, ".got", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  const uint8_t Data[16] = {'%', 'l', 'u', '\n'};
  fasttest::mapBytes(Image, ".data", 0x404000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  fasttest::bindImport(Image, "fprintf", 0x403000);
  fasttest::bindImport(Image, "printf", 0x403008);
  fasttest::bindImport(Image, "__syslog_chk", 0x403010);
  fasttest::bindImport(Image, "dcgettext", 0x403018);
  fasttest::bindImport(Image, "ngettext", 0x403020);
  const std::string Text = fasttest::decompile(Image, {{0x401000, "temp"},
                                                       {0x401030, "unread"},
                                                       {0x401060, "mixed"},
                                                       {0x401080, "counted"},
                                                       {0x4010a0, "many"},
                                                       {0x4010e0, "writable"},
                                                       {0x401110, "kept"},
                                                       {0x401130, "translated"},
                                                       {0x401160, "plural"},
                                                       {0x401190, "get"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(fasttest::functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  // The format names one argument: rcx, set on the way to rsi, is none.
  Has("temp",
      "    return fprintf(rdi, \"No user %lu\\n\", (uint32_t)get());\n");
  // An argument register a block before the call's own set is passed too.
  Has("unread", "        __syslog_chk(4, 1, \"  s: %s\\n\", rcx);\n");
  // The floating one is a double, the string a pointer to its characters, and
  // each comes in the format's order.
  Has("mixed", "uint64_t mixed(uint8_t *rdi, uint32_t rsi, double xmm0_0)\n");
  Has("mixed", "    return printf(\"%s %f %d\\n\", rdi, xmm0_0, rsi);\n");
  // A call that says it passes no floating register does not pass a format
  // that names a floating argument, and what that reads is not said either.
  Has("counted", "uint64_t counted(uint64_t rdi, uint32_t rsi)\n");
  Has("counted", "    return printf(\"%s %f %d\\n\", rdi, rsi);\n");
  // The words past the registers.
  Has("many",
      "    return printf(\"%d %d %d %d %d %d %d\\n\", 1, 2, 3, 4, 5, 6, 7);\n");
  // What the format does not name is not read: rcx, set before, is not
  // kept for the call.
  EXPECT_EQ(fasttest::functionText(Text, "kept").find("rcx"), std::string::npos)
      << Text;
  // The translation of a message has the message's conversions: 7, left
  // in rdx, is no argument. Messages that name different ones say nothing.
  // The lookup is written among the arguments it is passed to.
  Has("translated",
      "    return printf(dcgettext(0, \"No user %lu\\n\", 5), rdi);\n");
  Has("plural", "    return printf(ngettext(\"No user %lu\\n\", \"%d %d %d %d "
                "%d %d %d\\n\", rdi), rdi, 7);\n");
  // A format a program may write says nothing.
  Has("writable",
      "    return fprintf(rdi, &g_404000, (uint32_t)get(), &g_404000);\n");
}

TEST(FastDecompile, AGlobalReadWholeIsNamedByItsWidth) {
  static constexpr uint8_t Code[] = {
      0x0f, 0xb6, 0x05, 0xf9, 0x1f, 0x00, 0x00, 0x0f, 0xb7, 0x0d, 0xf4, 0x1f,
      0x00, 0x00, 0x01, 0xc8, 0x03, 0x05, 0xee, 0x1f, 0x00, 0x00, 0x48, 0x03,
      0x05, 0xeb, 0x1f, 0x00, 0x00, 0xc6, 0x05, 0xdc, 0x1f, 0x00, 0x00, 0x01,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xf3, 0x0f, 0x10, 0x05, 0xd8, 0x1f, 0x00, 0x00, 0xf3, 0x0f, 0x5a, 0xc0,
      0xf2, 0x0f, 0x58, 0x05, 0xd4, 0x1f, 0x00, 0x00, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0xc9,
      0x1f, 0x00, 0x00, 0xf3, 0x0f, 0x6f, 0x05, 0xd1, 0x1f, 0x00, 0x00, 0xf3,
      0x0f, 0x7f, 0x07, 0xeb, 0x4b, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x05, 0x39, 0x00, 0x00, 0x00, 0xc3,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, 0xb1,
      0x1f, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x89, 0x3d, 0xa1, 0x1f, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xb9, 0x00, 0x10, 0x00, 0x00, 0x8b, 0x01, 0xc3,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc3};
  static constexpr uint8_t Data[64] = {};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".data", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  fasttest::bindImport(Image, "puts", 0x403038);
  const std::string Text = fasttest::decompile(Image, {{0x401000, "widths"},
                                                       {0x401030, "floats"},
                                                       {0x401050, "taken"},
                                                       {0x401070, "code"},
                                                       {0x401080, "imp"},
                                                       {0x401090, "patch"},
                                                       {0x4010a0, "abs"},
                                                       {0x4010b0, "after"}});
  const std::string Widths = fasttest::functionText(Text, "widths");
  for (const char *Name : {"byte_403000", "word_403002", "dword_403004",
                           "qword_403008", "    byte_403000 = 1;\n"})
    EXPECT_NE(Widths.find(Name), std::string::npos) << Name << "\n" << Text;
  EXPECT_EQ(Widths.find("&g_"), std::string::npos) << Text;
  const std::string Floats = fasttest::functionText(Text, "floats");
  EXPECT_NE(Floats.find("flt_403010"), std::string::npos) << Text;
  EXPECT_NE(Floats.find("dbl_403018"), std::string::npos) << Text;
  const std::string Taken = fasttest::functionText(Text, "taken");
  EXPECT_NE(Taken.find("&g_403020"), std::string::npos) << Text;
  EXPECT_NE(Taken.find("&g_403030"), std::string::npos) << Text;
  // Nor is a function's code, an import's slot or a number read as an
  // address such an item.
  EXPECT_NE(fasttest::functionText(Text, "code").find("*(uint8_t *)&after"),
            std::string::npos)
      << Text;
  EXPECT_EQ(fasttest::functionText(Text, "imp").find("qword_"),
            std::string::npos)
      << Text;
  EXPECT_EQ(fasttest::functionText(Text, "patch").find("qword_"),
            std::string::npos)
      << Text;
  EXPECT_NE(fasttest::functionText(Text, "abs").find("*(uint32_t *)0x1000"),
            std::string::npos)
      << Text;
}

// A slot a record is reached through, at itself or a number of bytes from
// it and not only by the byte, holds a pointer to a record of which nothing
// is known, as a parameter in a register does: a parameter the function
// keeps in the slot, or a local variable.
//   rec:   push %rbp; mov %rsp, %rbp; sub $16, %rsp; mov %rdi, -8(%rbp);
//          mov -8(%rbp), %rax; mov 0x30(%rax), %rax; leave; ret
//   local: push %rbp; mov %rsp, %rbp; sub $16, %rsp; call get;
//          mov %rax, -8(%rbp); mov -8(%rbp), %rax; mov 0x18(%rax), %eax;
//          leave; ret
//   counted: (as local) mov 0x18(%rax), %rax; mov -8(%rbp), %rdx;
//          imul $3, %rdx, %rdx; add %rdx, %rax; leave; ret
//   indexed: (as local) mov 8(%rax), %rcx; mov -8(%rbp), %rax;
//          lea table, %rdx; movzbl (%rdx,%rax), %eax; add %rcx, %rax;
//          leave; ret
//   looped: (as local) test %eax, %eax; je 1f; call get;
//          1: mov -8(%rbp), %rax; mov 8(%rax), %rcx; imul $3, %rax, %rax;
//          add %rcx, %rax; leave; ret
//   linked: push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//          1: cmpq $0, -8(%rbp); je 2f; mov -8(%rbp), %rax;
//          mov 0x18(%rax), %rax; mov %rax, -8(%rbp); jmp 1b;
//          2: mov -8(%rbp), %rax; pop %rbp; ret
//   get:   mov $0, %eax; ret
TEST(FastDecompile, ASlotARecordIsReachedThroughHoldsAPointer) {
  static constexpr uint8_t Code[] = {
      0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0x7d, 0xf8,
      0x48, 0x8b, 0x45, 0xf8, 0x48, 0x8b, 0x40, 0x30, 0xc9, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5,
      0x48, 0x83, 0xec, 0x10, 0xe8, 0xd3, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45,
      0xf8, 0x48, 0x8b, 0x45, 0xf8, 0x8b, 0x40, 0x18, 0xc9, 0xc3, 0x66, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0xe8, 0xb3, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45,
      0xf8, 0x48, 0x8b, 0x40, 0x18, 0x48, 0x8b, 0x55, 0xf8, 0x48, 0x6b, 0xd2,
      0x03, 0x48, 0x01, 0xd0, 0xc9, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0xe8, 0x83, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45,
      0xf8, 0x48, 0x8b, 0x48, 0x08, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x8d, 0x15,
      0x7c, 0x00, 0x00, 0x00, 0x0f, 0xb6, 0x04, 0x02, 0x48, 0x01, 0xc8, 0xc9,
      0xc3, 0x0f, 0x1f, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
      0xe8, 0x53, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8, 0x85, 0xc0, 0x74,
      0x05, 0xe8, 0x46, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x8b,
      0x48, 0x08, 0x48, 0x6b, 0xc0, 0x03, 0x48, 0x01, 0xc8, 0xc9, 0xc3, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8,
      0x48, 0x83, 0x7d, 0xf8, 0x00, 0x74, 0x0e, 0x48, 0x8b, 0x45, 0xf8, 0x48,
      0x8b, 0x40, 0x18, 0x48, 0x89, 0x45, 0xf8, 0xeb, 0xeb, 0x48, 0x8b, 0x45,
      0xf8, 0x5d, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xb8, 0x00, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Text = fasttest::decompile(Image, {{0x401000, "rec"},
                                                       {0x401020, "local"},
                                                       {0x401040, "counted"},
                                                       {0x401070, "indexed"},
                                                       {0x4010a0, "looped"},
                                                       {0x4010d0, "linked"},
                                                       {0x401100, "get"}});
  const std::string Rec = fasttest::functionText(Text, "rec");
  EXPECT_NE(Rec.find("rec(void *var_8 /* rdi */)"), std::string::npos) << Text;
  EXPECT_NE(Rec.find("*(uint64_t *)(var_8 + 0x30)"), std::string::npos) << Text;
  const std::string Local = fasttest::functionText(Text, "local");
  EXPECT_NE(Local.find("    void *var_8;\n"), std::string::npos) << Text;
  EXPECT_NE(Local.find("*(uint32_t *)(var_8 + 0x18)"), std::string::npos)
      << Text;
  // Arithmetic C does not do on a pointer reads it as a number.
  const std::string Counted = fasttest::functionText(Text, "counted");
  EXPECT_NE(Counted.find("    void *var_8;\n"), std::string::npos) << Text;
  EXPECT_NE(Counted.find("(uint64_t)var_8 * 3"), std::string::npos) << Text;
  // So where the slot is read again after a call, as itself.
  const std::string Looped = fasttest::functionText(Text, "looped");
  EXPECT_NE(Looped.find("(uint64_t)var_8 * 3"), std::string::npos) << Text;
  // A pointer the slot is given from memory is read as one, which a
  // compiler reads at a displacement from the pointer, as a field.
  EXPECT_NE(fasttest::functionText(Text, "linked")
                .find("        var_8 = *(void **)(var_8 + 0x18);\n"),
            std::string::npos)
      << Text;
  // An index is a number whatever else is read through it.
  EXPECT_NE(
      fasttest::functionText(Text, "indexed").find("    uint64_t var_8;\n"),
      std::string::npos)
      << Text;
}

TEST(FastDecompile, OneStatementLeftAfterATestThatReturnsIsUnderTheIf) {
  static constexpr uint8_t Code[] = {
      0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x83, 0x3d, 0x79, 0x00, 0x00, 0x00, 0x00, 0x75,
      0x01, 0xc3, 0xeb, 0xe4, 0x0f, 0x1f, 0x40, 0x00, 0x83, 0x3d, 0x69, 0x00,
      0x00, 0x00, 0x00, 0x74, 0x02, 0xeb, 0xd5, 0xc3, 0x0f, 0x1f, 0x40, 0x00,
      0x83, 0x3d, 0x59, 0x00, 0x00, 0x00, 0x00, 0x75, 0x01, 0xc3, 0xc7, 0x05,
      0x50, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x83, 0x3d, 0x39, 0x00,
      0x00, 0x00, 0x00, 0x75, 0x01, 0xc3, 0xc7, 0x05, 0x30, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0xeb, 0x9a, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x83, 0x3d, 0x19, 0x00, 0x00, 0x00, 0x00, 0x75,
      0x03, 0x31, 0xc0, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f,
      0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(Code, {{0x401000, "quiet"},
                                                {0x401010, "wrapped"},
                                                {0x401020, "turned"},
                                                {0x401030, "stores"},
                                                {0x401050, "both2"},
                                                {0x401070, "valued"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  // Whichever of the two ways the code jumps to, and whatever the one
  // statement is: a jump to another function, or a store.
  Has("wrapped", "void wrapped()\n{\n    if (dword_401090 != 0) {\n"
                 "        quiet(); // jumps there\n    }\n}");
  Has("turned", "void turned()\n{\n    if (dword_401090 != 0) {\n"
                "        quiet(); // jumps there\n    }\n}");
  Has("stores", "void stores()\n{\n    if (dword_401090 != 0) {\n"
                "        dword_401094 = 7;\n    }\n}");
  // More than one statement left stays after a `return;`, which is as
  // often what its source has.
  Has("both2", "    if (dword_401090 == 0) {\n        return;\n    }\n"
               "    dword_401094 = 7;\n"
               "    quiet(); // jumps there\n}");
  // A function that returns a value returns one on each way.
  Has("valued", "    if (dword_401090 != 0) {\n        return 1;\n"
                "    }\n    return 0;\n}");
}

// A register the text assigns is a variable of the function: it is
// declared at the top of the body, with the registers of its width on one
// line. A register the heading takes is declared there already.
//
//   two: mov (%rdi), %eax; mov (%rsi), %ecx; test %eax, %eax; je 1f;
//        add %eax, %ecx; 1: lea 1(%rcx), %eax; ret
//   own: test %esi, %esi; je 1f; add $1, %rdi; 1: mov %rdi, %rax; ret
TEST(FastDecompile, DeclaresTheRegistersItAssigns) {
  const uint8_t Code[] = {0x8b, 0x07, 0x8b, 0x0e, 0x85, 0xc0, 0x74,
                          0x02, 0x01, 0xc1, 0x8d, 0x41, 0x01, 0xc3,
                          0xcc, 0xcc, 0x85, 0xf6, 0x74, 0x04, 0x48,
                          0x83, 0xc7, 0x01, 0x48, 0x89, 0xf8, 0xc3};
  const std::string Text =
      decompileCode(Code, {{0x401000, "two"}, {0x401010, "own"}});
  const std::string Two = functionText(Text, "two");
  EXPECT_NE(Two.find("{\n    uint64_t rax, rcx;\n"), std::string::npos) << Two;
  EXPECT_EQ(timesWritten(Two, "uint64_t rax"), 1u) << Two;
  const std::string Own = functionText(Text, "own");
  EXPECT_NE(Own.find("rdi = rdi + 1;"), std::string::npos) << Own;
  EXPECT_EQ(Own.find("    uint64_t rdi"), std::string::npos) << Own;
}

// The lines recorded for a function's statements are lines of the text
// with the type in its heading: each names the statement written there.
TEST(FastDecompile, TheLinesOfStatementsFollowTheTypeInTheHeading) {
  // test %edi, %edi; je store; mov $11, %eax; done: ret
  // store: mov %esi, (%rdi); jmp done
  const uint8_t Bytes[] = {0x85, 0xff, 0x74, 6,    0xb8, 11,   0,
                           0,    0,    0xc3, 0x89, 0x37, 0xeb, 0xfb};
  fast::FastDecompileOutput Out;
  auto Error = fast::fastDecompileFunctions(sysvCaller(Bytes, "puts"),
                                            {{0x401000, "f"}}, Out);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &F = Out.Functions.front();
  llvm::SmallVector<llvm::StringRef, 16> Lines;
  llvm::StringRef(F.Text).split(Lines, '\n');
  ASSERT_EQ(F.Lines.size(), 4u) << F.Text;
  ASSERT_LT(F.Lines[2].first, Lines.size()) << F.Text;
  EXPECT_TRUE(Lines[1].starts_with("uint32_t f(")) << F.Text;
  EXPECT_TRUE(Lines[F.Lines[0].first].trim().starts_with("if (")) << F.Text;
  EXPECT_TRUE(Lines[F.Lines[1].first].trim().starts_with("*rdi = ")) << F.Text;
  EXPECT_TRUE(Lines[F.Lines[2].first].trim().starts_with("return")) << F.Text;
}

// What a call left that the function itself then read was called for to be
// read there: with no caller that reads what the function leaves, it hands
// nothing back.
//
//   probe:  push %rbx; mov %rdi, %rbx; call helper; test %eax, %eax; je 1f;
//           movl $1, (%rbx); 1: pop %rbx; ret
//   both:   push %rbx; mov %rsi, %rbx; test %edi, %edi; je 1f;
//           mov %rsi, %rdi; call helper; test %eax, %eax; je 1f;
//           movl $1, (%rbx); 1: pop %rbx; ret
//   helper: mov (%rdi), %eax; ret
//   caller: push %rbx; mov %rdi, %rbx; call probe; mov %rbx, %rsi;
//           mov $1, %edi; call both; xor %eax, %eax; pop %rbx; ret
//   reads:  call helper; add $1, %eax; ret
constexpr uint8_t CallTestCode[] = {
    0x53, 0x48, 0x89, 0xfb, 0xe8, 0x37, 0x00, 0x00, 0x00, 0x85, 0xc0,
    0x74, 0x06, 0xc7, 0x03, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x66,
    0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53,
    0x48, 0x89, 0xf3, 0x85, 0xff, 0x74, 0x12, 0x48, 0x89, 0xf7, 0xe8,
    0x10, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x74, 0x06, 0xc7, 0x03, 0x01,
    0x00, 0x00, 0x00, 0x5b, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x8b, 0x07,
    0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0xa7, 0xff, 0xff,
    0xff, 0x48, 0x89, 0xde, 0xbf, 0x01, 0x00, 0x00, 0x00, 0xe8, 0xba,
    0xff, 0xff, 0xff, 0x31, 0xc0, 0x5b, 0xc3, 0x66, 0x0f, 0x1f, 0x44,
    0x00, 0x00, 0xe8, 0xcb, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0xc3};

std::string decompileCallTest() {
  return decompileCode(CallTestCode,
                       {{0x401000, "probe"},
                        {0x401020, "both"},
                        {0x401040, "helper"},
                        {0x401050, "caller"},
                        {0x401070, "reads"}},
                       /*Entry=*/0x401050);
}

TEST(FastDecompile, WhatACallLeftAndTheFunctionReadIsNotHandedBack) {
  const std::string Text = decompileCallTest();
  for (const char *Name : {"probe", "both"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_NE(Function.find("helper("), std::string::npos) << Function;
    EXPECT_EQ(Function.find("return"), std::string::npos) << Function;
  }
  // A caller reads helper's result, so helper returns it.
  EXPECT_TRUE(returnsAValue(functionText(Text, "helper"))) << Text;
}

// A compiler told to clear the registers a call may change before each
// return (`-fzero-call-used-regs`) clears the result register of a function
// that returns nothing with the argument registers. That zero is no value
// written to return; a zero alone is.
//
//   scrub:  movl $1, (%rdi); xor %eax, %eax; xor %edx, %edx; xor %ecx, %ecx;
//           xor %esi, %esi; xor %edi, %edi; ret
//   zero:   movl $2, (%rdi); xor %eax, %eax; ret
//   caller: push %rbx; mov %rdi, %rbx; call scrub; mov %rbx, %rdi;
//           call zero; mov $1, %eax; pop %rbx; ret
TEST(FastDecompile, ARegisterClearedWithTheArgumentRegistersReturnsNothing) {
  const uint8_t Code[] = {
      0xc7, 0x07, 0x01, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x31, 0xd2, 0x31, 0xc9,
      0x31, 0xf6, 0x31, 0xff, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x07, 0x02, 0x00,
      0x00, 0x00, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
      0x53, 0x48, 0x89, 0xfb, 0xe8, 0xc7, 0xff, 0xff, 0xff, 0x48, 0x89, 0xdf,
      0xe8, 0xdf, 0xff, 0xff, 0xff, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xc3};
  const std::string Text = decompileCode(
      Code, {{0x401000, "scrub"}, {0x401020, "zero"}, {0x401030, "caller"}},
      /*Entry=*/0x401030);
  const std::string Scrub = functionText(Text, "scrub");
  EXPECT_NE(Scrub.find("    *rdi = 1;\n"), std::string::npos) << Scrub;
  EXPECT_EQ(Scrub.find("return"), std::string::npos) << Scrub;
  EXPECT_NE(functionText(Text, "zero").find("return 0;"), std::string::npos)
      << Text;
}

// The same compiler option clears the floating result register of a
// function that returns an integer, with the argument registers. That zero
// is no floating value the function returns: it returns what the integer
// result register holds.
//
//   checks: sub $8, %rsp; call probe; test %eax, %eax; jne 1f;
//           movl $1, value(%rip); 1: add $8, %rsp; xor %edx, %edx;
//           xor %ecx, %ecx; xor %esi, %esi; xor %edi, %edi;
//           pxor %xmm0, %xmm0; ret
//   probe:  mov (%rdi), %eax; ret
//   caller: sub $8, %rsp; call checks; add $1, %eax; add $8, %rsp; ret
//   value:  .long 0
TEST(FastDecompile,
     AFloatingRegisterClearedWithTheArgumentRegistersIsNoResult) {
  const uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x08, 0xe8, 0x37, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x75,
      0x0a, 0xc7, 0x05, 0x69, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48,
      0x83, 0xc4, 0x08, 0x31, 0xd2, 0x31, 0xc9, 0x31, 0xf6, 0x31, 0xff, 0x66,
      0x0f, 0xef, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x8b, 0x07, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x08,
      0xe8, 0xa7, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x08,
      0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(
      Code, {{0x401000, "checks"}, {0x401040, "probe"}, {0x401050, "caller"}},
      /*Entry=*/0x401050);
  const std::string Checks = functionText(Text, "checks");
  // What probe returned is what checks returns, on both ways out.
  EXPECT_NE(Checks.find("uint64_t v1 = probe(rdi);\n    rax = v1;\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Checks.find("        return rax;\n    }\n    return rax;\n"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Checks.find("return 0"), std::string::npos) << Text;
}

// A function a pointer may call has callers the image does not show. It
// returns nothing where its own code says so: no way out of it leaves a
// value it wrote, only what a function that returns nothing left there. And
// handing that back does not make the function it calls return a value.
//
//   probe:  push %rbx; mov %rdi, %rbx; call helper; test %eax, %eax; je 1f;
//           movl $1, (%rbx); 1: pop %rbx; ret
//   held:   sub $8, %rsp; call probe; add $8, %rsp; ret
//   helper: mov (%rdi), %eax; ret
//   entry:  xor %eax, %eax; ret
//   reads:  call helper; add $1, %eax; ret
//   data:   .quad held
TEST(FastDecompile, AFunctionWithOtherCallersReturnsNothingByItsOwnCode) {
  const uint8_t Code[] = {
      0x53, 0x48, 0x89, 0xfb, 0xe8, 0x27, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x74,
      0x06, 0xc7, 0x03, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08,
      0xe8, 0xd7, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x66, 0x90,
      0x8b, 0x07, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xdb, 0xff, 0xff,
      0xff, 0x83, 0xc0, 0x01, 0xc3};
  const uint8_t Data[] = {0x20, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(Code,
                                         {{0x401000, "probe"},
                                          {0x401020, "held"},
                                          {0x401030, "helper"},
                                          {0x401040, "entry"},
                                          {0x401050, "reads"}},
                                         /*Entry=*/0x401040, Data);
  const std::string Held = functionText(Text, "held");
  EXPECT_NE(Held.find("    probe(rdi);\n"), std::string::npos) << Held;
  EXPECT_EQ(Held.find("return"), std::string::npos) << Held;
  const std::string Probe = functionText(Text, "probe");
  EXPECT_NE(Probe.find("helper("), std::string::npos) << Probe;
  EXPECT_EQ(Probe.find("return"), std::string::npos) << Probe;
  // The entry's own result stays, and so does what a caller reads.
  EXPECT_NE(functionText(Text, "entry").find("return 0;"), std::string::npos)
      << Text;
  EXPECT_TRUE(returnsAValue(functionText(Text, "helper"))) << Text;
}

// A function all of whose callers are known, none of which reads what it
// leaves, returns nothing where it wrote no result of its own: what a way
// out hands back from a callee is read by nobody, though that callee
// returns a value another function reads. Handed on by a function a
// pointer may call, it may be read by a caller the image does not show,
// and is a result as the callee's is.
//
//   entry:  call f; xor %eax, %eax; ret
//   f:      sub $8, %rsp; call g; add $8, %rsp; ret
//   g:      mov (%rdi), %eax; ret
//   reader: call g; add $1, %eax; ret
//   api:    jmp f2
//   f2:     sub $8, %rsp; call g; add $8, %rsp; ret
//   data:   .quad api
TEST(FastDecompile, WhatACalleeLeftAndNoCallerReadsIsNoResult) {
  const uint8_t Code[] = {
      0xe8, 0x0b, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x08, 0xe8, 0x07, 0x00, 0x00,
      0x00, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x90, 0x90, 0x8b, 0x07, 0xc3, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0xe8, 0xeb, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0xc3, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0xe9, 0x0b, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x08,
      0xe8, 0xc7, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x08, 0xc3};
  const uint8_t Data[] = {0x40, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(Code,
                                         {{0x401000, "entry"},
                                          {0x401010, "f"},
                                          {0x401020, "g"},
                                          {0x401030, "reader"},
                                          {0x401040, "api"},
                                          {0x401050, "f2"}},
                                         /*Entry=*/0x401000, Data);
  const std::string F = functionText(Text, "f");
  EXPECT_NE(F.find("void f(uint32_t *rdi)\n"), std::string::npos) << Text;
  EXPECT_NE(F.find("    g(rdi);\n"), std::string::npos) << Text;
  EXPECT_EQ(F.find("return"), std::string::npos) << Text;
  // The callee keeps the result another function reads.
  EXPECT_TRUE(returnsAValue(functionText(Text, "g"))) << Text;
  // What the function a pointer may call hands on stays a result.
  EXPECT_TRUE(returnsAValue(functionText(Text, "f2"))) << Text;
  EXPECT_NE(functionText(Text, "api").find("return f2(rdi); // jumps there"),
            std::string::npos)
      << Text;
}

// A value a function wrote and then read itself was written for that
// read: the operand of its comparison is no result, though a pointer may
// call the function and no caller is known. One that writes a value last,
// for nothing in the function to read, returns it.
//
//   watch: mov (%rdi), %eax; cmp %esi, %eax; jne 1f; movl $1, (%rdx);
//          1: ret
//   keeps: mov (%rdi), %eax; cmp %esi, %eax; jne 1f; movl $1, (%rdx);
//          1: mov (%rdx), %eax; ret
//   entry: ret
//   data:  .quad watch, keeps
TEST(FastDecompile, AValueAFunctionWroteToReadItselfIsNoResult) {
  const uint8_t Code[] = {0x8b, 0x07, 0x39, 0xf0, 0x75, 0x06, 0xc7, 0x02, 0x01,
                          0x00, 0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x8b, 0x07,
                          0x39, 0xf0, 0x75, 0x06, 0xc7, 0x02, 0x01, 0x00, 0x00,
                          0x00, 0x8b, 0x02, 0xc3, 0x90, 0xc3};
  const uint8_t Data[] = {0x00, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00,
                          0x10, 0x10, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(
      Code, {{0x401000, "watch"}, {0x401010, "keeps"}, {0x401020, "entry"}},
      /*Entry=*/0x401020, Data);
  const std::string Watch = functionText(Text, "watch");
  EXPECT_NE(Watch.find("void watch("), std::string::npos) << Watch;
  EXPECT_EQ(Watch.find("return"), std::string::npos) << Watch;
  EXPECT_NE(Watch.find("        *rdx = 1;\n"), std::string::npos) << Watch;
  const std::string Keeps = functionText(Text, "keeps");
  EXPECT_NE(Keeps.find("uint32_t keeps("), std::string::npos) << Keeps;
  EXPECT_NE(Keeps.find("    return *rdx;\n"), std::string::npos) << Keeps;
}

// The return a branch and the path around it both run on to is where they
// join: it is written once, after the branch, when what it returns is the
// same whichever way it was reached.
//
//   shared: test %edi, %edi; je 1f; movl $1, (%rsi); 1: xor %eax, %eax; ret
//   reader: call shared; add $1, %eax; ret
TEST(FastDecompile, AReturnItsPathsShareIsWrittenOnceWhereTheyJoin) {
  const uint8_t Code[] = {0x85, 0xff, 0x74, 0x06, 0xc7, 0x06, 0x01, 0x00, 0x00,
                          0x00, 0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0xe8, 0xeb,
                          0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Shared = functionText(
      fasttest::decompile(Image, {{0x401000, "shared"}, {0x401010, "reader"}}),
      "shared");
  EXPECT_NE(Shared.find("        *rsi = 1;\n"), std::string::npos) << Shared;
  EXPECT_EQ(timesWritten(Shared, "return 0;"), 1u) << Shared;
  EXPECT_EQ(Shared.find("goto"), std::string::npos) << Shared;
  // The return follows the branch's closing brace, outside it.
  EXPECT_NE(Shared.find("    }\n    return 0;\n"), std::string::npos) << Shared;
}

// A return of what each path left in the result register is each path's
// own: the text says what that path returns, where it returns it.
//
//   chosen: test %edi, %edi; je 1f; mov $1, %eax; jmp 2f;
//           1: mov $2, %eax; 2: ret
//   reader: call chosen; add $1, %eax; ret
TEST(FastDecompile, AReturnOfWhatEachPathSetStaysWithItsPath) {
  const uint8_t Code[] = {0x85, 0xff, 0x74, 0x07, 0xb8, 0x01, 0x00, 0x00, 0x00,
                          0xeb, 0x05, 0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3, 0x90,
                          0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
                          0x90, 0x90, 0x90, 0x90, 0x90, 0xe8, 0xdb, 0xff, 0xff,
                          0xff, 0x83, 0xc0, 0x01, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Chosen = functionText(
      fasttest::decompile(Image, {{0x401000, "chosen"}, {0x401020, "reader"}}),
      "chosen");
  EXPECT_EQ(timesWritten(Chosen, "return 1;"), 1u) << Chosen;
  EXPECT_EQ(timesWritten(Chosen, "return 2;"), 1u) << Chosen;
  EXPECT_EQ(Chosen.find("goto"), std::string::npos) << Chosen;
}

// The test a loop ends with decides whether it goes round again, as the
// `while` of a `do` does. It is that loop's own, and is not joined to a test
// before it that leaves the loop.
//
//   poll: xor %eax, %eax; 1: add $1, %eax; cmp %esi, %eax; ja 2f;
//         testl $0x10, (%rdi); jne 1b; 2: ret
TEST(FastDecompile, ATestThatRepeatsItsLoopIsNotJoinedToTheOneBefore) {
  const uint8_t Code[] = {0x31, 0xc0, 0x83, 0xc0, 0x01, 0x39, 0xf0, 0x77, 0x08,
                          0xf7, 0x07, 0x10, 0x00, 0x00, 0x00, 0x75, 0xf1, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Poll =
      functionText(fasttest::decompile(Image, {{0x401000, "poll"}}), "poll");
  EXPECT_EQ(Poll.find("||"), std::string::npos) << Poll;
  EXPECT_EQ(Poll.find("&&"), std::string::npos) << Poll;
  EXPECT_EQ(Poll.find("goto"), std::string::npos) << Poll;
  EXPECT_NE(Poll.find("if (rsi < v1) break;\n"), std::string::npos) << Poll;
  EXPECT_NE(Poll.find("if ((*rdi & 0x10) == 0) break;\n"), std::string::npos)
      << Poll;
}

// A way out of a loop that only passes a block that writes nothing, on to
// where the loop's `break` goes, is that `break`: the return after the loop
// is written once, not copied into the branch. The test the loop's head
// starts with is the loop's own, in the line that opens it.
//
//   find: 1: cmpl $-1, (%rdi); je 3f; cmp %esi, (%rdi); jne 2f; jmp 3f;
//         2: add $8, %rdi; jmp 1b; 3: mov 4(%rdi), %eax; ret
//   reader: call find; add $1, %eax; ret
TEST(FastDecompile, AWayToWhereALoopLeavesIsItsBreak) {
  const uint8_t Code[] = {0x83, 0x3f, 0xff, 0x74, 0x0c, 0x39, 0x37, 0x75, 0x02,
                          0xeb, 0x06, 0x48, 0x83, 0xc7, 0x08, 0xeb, 0xef, 0x8b,
                          0x47, 0x04, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xdb, 0xff, 0xff,
                          0xff, 0x83, 0xc0, 0x01, 0xc3};
  const std::string Find = functionText(
      decompileCode(Code, {{0x401000, "find"}, {0x401020, "reader"}}), "find");
  EXPECT_NE(Find.find("    while (*(uint32_t *)rdi != 0xffffffff) {\n"
                      "        if (*(uint32_t *)rdi == rsi) break;\n"
                      "        rdi = rdi + 8;\n    }\n"),
            std::string::npos)
      << Find;
  EXPECT_EQ(timesWritten(Find, "break;"), 1u) << Find;
  EXPECT_EQ(timesWritten(Find, "return "), 1u) << Find;
  EXPECT_EQ(Find.find("goto"), std::string::npos) << Find;
}

// What one branch inside a loop alone leads to, and that runs on to where
// the loop leaves, is the body of that branch's `if` and ends in `break`:
// it is not written after the loop with a copy of the return the loop's
// other way out leads to.
//
//   fill: 1: mov (%rdx), %eax; cmp %esi, %eax; jae 3f;
//         cmpb $13, (%rdi,%rax); jne 2f; movb $10, (%rdi,%rax);
//         addl $1, (%rdx); jmp 3f; 2: addl $1, (%rdx); jmp 1b;
//         3: mov (%rdx), %eax; ret
//   reader: call fill; add $1, %eax; ret
TEST(FastDecompile, WhatABranchInALoopLeavesByIsItsBodyAndABreak) {
  const uint8_t Code[] = {0x8b, 0x02, 0x39, 0xf0, 0x73, 0x14, 0x80, 0x3c, 0x07,
                          0x0d, 0x75, 0x09, 0xc6, 0x04, 0x07, 0x0a, 0x83, 0x02,
                          0x01, 0xeb, 0x05, 0x83, 0x02, 0x01, 0xeb, 0xe6, 0x8b,
                          0x02, 0xc3, 0x0f, 0x1f, 0x00, 0xe8, 0xdb, 0xff, 0xff,
                          0xff, 0x83, 0xc0, 0x01, 0xc3};
  const std::string Fill = functionText(
      decompileCode(Code, {{0x401000, "fill"}, {0x401020, "reader"}}), "fill");
  EXPECT_EQ(timesWritten(Fill, "return "), 1u) << Fill;
  EXPECT_EQ(timesWritten(Fill, "break;"), 2u) << Fill;
  EXPECT_EQ(Fill.find("goto"), std::string::npos) << Fill;
  // The store of the body comes before the `break` that ends it, in the
  // loop.
  const size_t Store = Fill.find("= 0xa;");
  const size_t Leaves = Fill.rfind("break;");
  const size_t Returns = Fill.find("return ");
  ASSERT_NE(Store, std::string::npos) << Fill;
  EXPECT_LT(Store, Leaves) << Fill;
  EXPECT_LT(Leaves, Returns) << Fill;
}

// A choice both ways of which only give one register a value, and go on
// to the same place, is one of two values: the source's conditional
// expression, written as one.
//
//   pick: test %edi, %edi; je 1f; mov $0x10, %ecx; jmp 2f;
//         1: mov $0x20, %ecx; 2: mov %ecx, (%rsi); ret
TEST(FastDecompile, AChoiceOfTwoValuesForARegisterIsOneExpression) {
  const uint8_t Code[] = {0x85, 0xff, 0x74, 0x07, 0xb9, 0x10, 0x00,
                          0x00, 0x00, 0xeb, 0x05, 0xb9, 0x20, 0x00,
                          0x00, 0x00, 0x89, 0x0e, 0xc3};
  const std::string Pick =
      functionText(decompileCode(Code, {{0x401000, "pick"}}), "pick");
  EXPECT_NE(Pick.find("rcx = rdi == 0 ? 0x20 : 0x10;\n"), std::string::npos)
      << Pick;
  EXPECT_EQ(Pick.find("if ("), std::string::npos) << Pick;
  EXPECT_EQ(Pick.find("else"), std::string::npos) << Pick;
  EXPECT_NE(Pick.find("    *rsi = "), std::string::npos) << Pick;
}

// What a test reads through the result of the call before it is read
// after the call, so that call too is written in the test:
// `if (*errno_location() != 2)`.
//
//   viaptr: push %rbx; mov %rdi, %rbx; call getp; cmpl $2, (%rax); je 1f;
//           movl $1, (%rbx); 1: pop %rbx; ret
//   getp:   lea 8(%rdi), %rax; ret
//   caller: sub $8, %rsp; call viaptr; xor %eax, %eax; add $8, %rsp; ret
//   reads:  call getp; mov (%rax), %eax; ret
TEST(FastDecompile, ATestMayReadThroughTheResultOfTheCallWrittenInIt) {
  const uint8_t Code[] = {
      0x53, 0x48, 0x89, 0xfb, 0xe8, 0x17, 0x00, 0x00, 0x00, 0x83, 0x38, 0x02,
      0x74, 0x06, 0xc7, 0x03, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x47, 0x08,
      0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xec, 0x08, 0xe8, 0xc7, 0xff, 0xff, 0xff, 0x31, 0xc0, 0x48,
      0x83, 0xc4, 0x08, 0xc3, 0xe8, 0xdb, 0xff, 0xff, 0xff, 0x8b, 0x00, 0xc3};
  const std::string Text = decompileCode(Code,
                                         {{0x401000, "viaptr"},
                                          {0x401020, "getp"},
                                          {0x401030, "caller"},
                                          {0x401040, "reads"}},
                                         /*Entry=*/0x401030);
  const std::string Via = functionText(Text, "viaptr");
  EXPECT_NE(Via.find("if (*(uint32_t *)getp(rdi) != 2) {"), std::string::npos)
      << Via;
  EXPECT_EQ(Via.find(" = getp("), std::string::npos) << Via;
}

// Where the tests of one condition all lead when it fails is one block
// several edges enter, and nothing else leads to it: it is that arm of the
// `if`, written in it. A choice that so gives a register one or zero is
// worth what the condition is worth: `r = a && b;`.
//
//   both:  test %edi, %edi; je 1f; cmpl $0, (%rsi); je 1f; mov $1, %eax;
//          jmp 2f; 1: mov $0, %eax; 2: mov %eax, (%rdx); ret
//   guard: test %edi, %edi; je 1f; cmpl $0, (%rsi); je 1f; movl $7, (%rdx);
//          movl $8, 4(%rdx); ret; 1: movl $9, (%rdx); ret
TEST(FastDecompile, WhereTheTestsOfAConditionLeadIsAnArmOfItsIf) {
  const uint8_t Code[] = {0x85, 0xff, 0x74, 0x0c, 0x83, 0x3e, 0x00, 0x74, 0x07,
                          0xb8, 0x01, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8, 0x00,
                          0x00, 0x00, 0x00, 0x89, 0x02, 0xc3, 0x0f, 0x1f, 0x84,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x13,
                          0x83, 0x3e, 0x00, 0x74, 0x0e, 0xc7, 0x02, 0x07, 0x00,
                          0x00, 0x00, 0xc7, 0x42, 0x04, 0x08, 0x00, 0x00, 0x00,
                          0xc3, 0xc7, 0x02, 0x09, 0x00, 0x00, 0x00, 0xc3};
  const std::string Text =
      decompileCode(Code, {{0x401000, "both"}, {0x401020, "guard"}});
  const std::string Both = functionText(Text, "both");
  EXPECT_NE(Both.find("rax = rdi != 0 && *rsi != 0;\n"), std::string::npos)
      << Both;
  EXPECT_EQ(Both.find("if ("), std::string::npos) << Both;
  EXPECT_EQ(Both.find("goto"), std::string::npos) << Both;
  const std::string Guard = functionText(Text, "guard");
  EXPECT_EQ(Guard.find("goto"), std::string::npos) << Guard;
  EXPECT_EQ(timesWritten(Guard, "if ("), 1u) << Guard;
  EXPECT_NE(Guard.find("*(uint32_t *)rdx = 9;"), std::string::npos) << Guard;
  EXPECT_NE(Guard.find("*(uint32_t *)rdx = 7;"), std::string::npos) << Guard;
}

// A loop that holds nothing but tests has one condition, as the source's
// `while (a && b);` has: the test that repeats it is joined to the one
// before, which is the loop's head.
//
//   wait: 1: test %edi, %edi; je 2f; cmpl $0, (%rsi); je 1b; 2: ret
TEST(FastDecompile, ALoopOfTestsOnlyHasOneCondition) {
  const uint8_t Code[] = {0x85, 0xff, 0x74, 0x05, 0x83,
                          0x3e, 0x00, 0x74, 0xf7, 0xc3};
  const std::string Wait =
      functionText(decompileCode(Code, {{0x401000, "wait"}}), "wait");
  EXPECT_NE(Wait.find("    while (rdi != 0 && *rsi == 0);\n"),
            std::string::npos)
      << Wait;
  EXPECT_EQ(Wait.find("break;"), std::string::npos) << Wait;
  EXPECT_EQ(Wait.find("while (1)"), std::string::npos) << Wait;
}

// A loop that holds nothing but its test waits for it: the test is the
// condition of a `while` with no body, and a call only the test reads is
// written in it. What the loop computes for its test under a name is
// computed each time round, so that loop keeps its body.
//
//   spin:   1: cmpl $0, (%rdi); je 1b; ret
//   poll:   push %rbx; mov %rdi, %rbx; 1: mov %rbx, %rdi; call ready;
//           test %eax, %eax; je 1b; xor %eax, %eax; pop %rbx; ret
//   ready:  mov (%rdi), %eax; ret
//   square: 1: mov (%rdi), %eax; imul %eax, %eax; test %eax, %eax; je 1b;
//           xor %eax, %eax; ret
TEST(FastDecompile, ALoopThatOnlyTestsIsAWhileWithNoBody) {
  const uint8_t Code[] = {
      // spin
      0x83, 0x3f, 0x00, 0x74, 0xfb, 0xc3, 0xcc, 0xcc,
      // poll
      0x53, 0x48, 0x89, 0xfb, 0x48, 0x89, 0xdf, 0xe8, 0x08, 0x00, 0x00, 0x00,
      0x85, 0xc0, 0x74, 0xf4, 0x31, 0xc0, 0x5b, 0xc3,
      // ready
      0x8b, 0x07, 0xc3, 0xcc,
      // square
      0x8b, 0x07, 0x0f, 0xaf, 0xc0, 0x85, 0xc0, 0x74, 0xf7, 0x31, 0xc0, 0xc3};
  const std::string Text = decompileCode(Code, {{0x401000, "spin"},
                                                {0x401008, "poll"},
                                                {0x40101c, "ready"},
                                                {0x401020, "square"}});
  const std::string Spin = functionText(Text, "spin");
  EXPECT_NE(Spin.find("    while (*rdi == 0);\n"), std::string::npos) << Spin;
  EXPECT_EQ(Spin.find("break;"), std::string::npos) << Spin;
  const std::string Poll = functionText(Text, "poll");
  EXPECT_NE(Poll.find("    while ((uint32_t)ready(rbx) == 0);\n"),
            std::string::npos)
      << Poll;
  EXPECT_EQ(Poll.find(" = ready("), std::string::npos) << Poll;
  const std::string Square = functionText(Text, "square");
  EXPECT_NE(Square.find("    while (1) {\n"), std::string::npos) << Square;
  EXPECT_EQ(timesWritten(Square, "break;"), 1u) << Square;
}

// A call whose result only its block's test reads, once and among
// constants, is written in the test, alone or joined to the test before
// it: `if (f(a))`, `if (a && f(b))`. One whose result the return the block
// ends with gives back is written in the return: `return f(a) + 1;`.
TEST(FastDecompile, ACallOnlyItsTestReadsIsWrittenInTheTest) {
  const std::string Text = decompileCallTest();
  const std::string Probe = functionText(Text, "probe");
  EXPECT_NE(Probe.find("if ((uint32_t)helper(rdi) != 0) {"), std::string::npos)
      << Probe;
  EXPECT_EQ(Probe.find(" = helper("), std::string::npos) << Probe;
  const std::string Both = functionText(Text, "both");
  EXPECT_NE(Both.find("if (rdi != 0 && (uint32_t)helper(rsi) != 0) {"),
            std::string::npos)
      << Both;
  // So is one the return the block ends with reads, once.
  const std::string Reads = functionText(Text, "reads");
  EXPECT_NE(Reads.find("    return (uint32_t)helper(rdi) + 1;\n"),
            std::string::npos)
      << Reads;
  EXPECT_EQ(Reads.find(" = helper("), std::string::npos) << Reads;
}

// The call the return a block ends with gives back is written in the
// return where nothing else of the block comes between: what the return
// gives reads the result once, and besides it numbers, registers, and
// memory only through the result. Memory read elsewhere may be what the
// call changed, and C does not say which of the two is read first.
//
//   callee:  mov %edi, %eax; ret
//   r_load:  push %rbx; call callee; mov (%rax), %eax; pop %rbx; ret
//   r_glob:  push %rbx; call callee; add gl(%rip), %eax; pop %rbx; ret
//   r_twice: push %rbx; call callee; imul %eax, %eax; pop %rbx; ret
//   r_arg:   push %rbx; mov %esi, %ebx; call callee; add %ebx, %eax;
//            pop %rbx; ret
//   gl:      .long 5
TEST(FastDecompile, TheCallAReturnGivesBackIsWrittenInTheReturn) {
  static constexpr uint8_t Code[] = {
      0x89, 0xf8, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x53, 0xe8, 0xea, 0xff, 0xff, 0xff, 0x8b, 0x00,
      0x5b, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x53, 0xe8, 0xda, 0xff,
      0xff, 0xff, 0x03, 0x05, 0x24, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x66, 0x90,
      0x53, 0xe8, 0xca, 0xff, 0xff, 0xff, 0x0f, 0xaf, 0xc0, 0x5b, 0xc3, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x53, 0x89, 0xf3, 0xe8, 0xb8, 0xff, 0xff, 0xff,
      0x01, 0xd8, 0x5b, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x05, 0x00, 0x00, 0x00};
  const std::string Text = decompileCode(Code, {{0x401000, "callee"},
                                                {0x401010, "r_load"},
                                                {0x401020, "r_glob"},
                                                {0x401030, "r_twice"},
                                                {0x401040, "r_arg"}});
  const auto Has = [&](const char *Name, const char *Part) {
    EXPECT_NE(functionText(Text, Name).find(Part), std::string::npos)
        << Name << " lacks " << Part << "\n"
        << Text;
  };
  // Memory read through the result is read after the call.
  Has("r_load", "    return *(uint32_t *)callee(rdi);\n}");
  // A register the function kept its argument in is read at no time.
  Has("r_arg", "    return (uint32_t)callee(rdi) + rsi;\n}");
  // Memory read beside the result, and a result read twice, keep the
  // call's own line.
  Has("r_glob", "    uint64_t v1 = callee(rdi);\n");
  Has("r_twice", "    uint64_t v1 = callee(rdi);\n");
}

// One whose result a caller reads, in a later block or around a loop, or
// that a function that returns something hands back, returns it, though a
// path leaves the register alone; so does one whose address a word of data
// holds, or that another module may call.
TEST(FastDecompile, ReturnsWhatACallerMayRead) {
  const std::string Text = decompileVoid();
  for (const char *Name :
       {"value", "inner", "outer", "taken", "exported", "again"}) {
    const std::string Function = functionText(Text, Name);
    EXPECT_TRUE(returnsAValue(Function)) << Function;
  }
  const std::string Outer = functionText(Text, "outer");
  EXPECT_NE(Outer.find("return inner("), std::string::npos) << Outer;
}

// Giving both exits the same ret instruction cannot give the path that
// never wrote a result the other path's return register.
TEST(FastDecompile, SharingAReturnDoesNotInventAnIntegerResult) {
  // test %edi, %edi; je done; mov $11, %eax; [ret]; done: ret
  const uint8_t Shared[] = {0x85, 0xff, 0x74, 5, 0xb8, 11, 0, 0, 0, 0xc3};
  const uint8_t Split[] = {0x85, 0xff, 0x74, 6, 0xb8, 11, 0, 0, 0, 0xc3, 0xc3};
  const auto Print = [](const BinaryImage &Image) {
    return functionText(fasttest::decompile(Image, {{0x401000, "f"}}), "f");
  };
  const std::string Together = Print(sysvCaller(Shared, "puts"));
  EXPECT_EQ(Together, Print(sysvCaller(Split, "puts")));
  EXPECT_NE(Together.find("return;"), std::string::npos) << Together;
  EXPECT_NE(Together.find("return 0xb;"), std::string::npos) << Together;

  // The caller can pass an argument in the result register under Go's ABI.
  BinaryImage Go = sysvCaller(Shared, "puts");
  Go.ExceptionMetadata.GoModule.emplace();
  EXPECT_NE(Print(Go).find("return rax;"), std::string::npos);

  // A write before the choice reaches both arms. A write in the shared
  // block itself does too.
  const uint8_t Before[] = {0xb8, 3,    0,  0, 0, 0x85, 0xff, 0x74,
                            5,    0xb8, 11, 0, 0, 0,    0xc3};
  const uint8_t After[] = {0x85, 0xff, 0x74, 2, 0x89, 0x37,
                           0xb8, 11,   0,    0, 0,    0xc3};
  for (const auto Code :
       {llvm::ArrayRef<uint8_t>(Before), llvm::ArrayRef<uint8_t>(After)}) {
    const std::string Function = Print(sysvCaller(Code, "puts"));
    EXPECT_EQ(Function.find("return;"), std::string::npos) << Function;
    EXPECT_NE(Function.find("return 0xb;"), std::string::npos) << Function;
  }
}

TEST(FastDecompile, BothCopiesOfASharedReturnKeepItsInstruction) {
  // test %edi, %edi; je store; mov $11, %eax; jmp done;
  // store: mov %esi, (%rdi); done: ret
  const uint8_t Code[] = {0x85, 0xff, 0x74, 7, 0xb8, 11,   0,
                          0,    0,    0xeb, 2, 0x89, 0x37, 0xc3};
  fast::FastDecompileOutput Out;
  auto Error = fast::fastDecompileFunctions(sysvCaller(Code, "puts"),
                                            {{0x401000, "f"}}, Out);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &F = Out.Functions.front();
  EXPECT_NE(F.Text.find("    *rdi = rsi;\n"), std::string::npos) << F.Text;
  llvm::SmallVector<llvm::StringRef, 16> Lines;
  llvm::StringRef(F.Text).split(Lines, '\n');
  std::map<std::string, va_t> Anchor;
  for (const auto &[Line, Address] : F.Lines) {
    ASSERT_LT(Line, Lines.size());
    Anchor[Lines[Line].trim().str()] = Address;
  }
  EXPECT_EQ(Anchor["return;"], 0x40100du) << F.Text;
  EXPECT_EQ(Anchor["return 0xb;"], 0x40100du) << F.Text;
}

TEST(FastDecompile, RepeatedSharedReturnsKeepThePathPastEachChoice) {
  // Each pair of arms sets a different result and joins at a return.
  // The third path continues to the next pair. With a jump at the join,
  // the return is in a separate block dominated by the one left out.
  constexpr unsigned Choices = 128;
  for (bool Forward : {false, true}) {
    SCOPED_TRACE(Forward);
    const uint8_t Skip = Forward ? 9 : 6;
    const uint8_t Choice[] = {
        0x85, 0xff,          // test edi,edi
        0x74, 7,             // je second
        0xb8, 8,    0, 0, 0, // mov eax,8
        0xeb, 9,             // jmp join
        0x85, 0xf6,          // second: test esi,esi
        0x75, Skip,          // jne next
        0xb8, 3,    0, 0, 0, // mov eax,3
    };
    std::vector<uint8_t> Code;
    for (unsigned I = 0; I != Choices; ++I) {
      Code.insert(Code.end(), std::begin(Choice), std::end(Choice));
      if (Forward)
        Code.insert(Code.end(), {0xeb, 1, 0xcc});  // join: jmp to ret
      Code.insert(Code.end(), {0xc3, 0x01, 0xf7}); // ret; next: add edi,esi
    }
    Code.insert(Code.end(), {0xb8, 9, 0, 0, 0, 0xc3}); // mov eax,9; ret
    const auto Text = decompileCode(Code, {{0x401000, "choices"}});
    // At the nesting limit a jump can leave the value in the result
    // register for a later return instead of spelling it there.
    const size_t Carried = timesWritten(Text, "rax = 8;");
    EXPECT_EQ(timesWritten(Text, "return rax;"), Carried);
    EXPECT_EQ(timesWritten(Text, "return 8;") + Carried, Choices);
    EXPECT_EQ(timesWritten(Text, "return 3;"), Choices);
    EXPECT_EQ(timesWritten(Text, "return 9;"), 1u);
    EXPECT_EQ(timesWritten(Text, "return"), 2 * Choices + 1);
  }
}

// A register written in part before a call of a function read later, at
// 0x401000:
//
//   flag:    test %edi, %edi; sete %cl; movzbl %cl, %eax; push %rax;
//            call consume; pop %rcx; add %ecx, %eax; ret
//   consume: lea 1(%rdi), %eax; ret
constexpr uint8_t PartCode[] = {
    0x85, 0xff, 0x0f, 0x94, 0xc1, 0x0f, 0xb6, 0xc1, 0x50, 0xe8, 0x12, 0x00,
    0x00, 0x00, 0x59, 0x01, 0xc8, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8d, 0x47, 0x01, 0xc3,
};

// The first pass reads flag before it knows what consume takes, and cl
// leaves the rest of rcx as flag was passed it: flag takes rcx only where
// consume takes it, which consume does not.
TEST(FastDecompile, TakesWhatALaterFunctionIsPassedOnlyWhereItTakesIt) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PartCode), std::end(PartCode));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "flag"}, {0x401020, "consume"}});
  const std::string Flag = functionText(Text, "flag");
  EXPECT_NE(Flag.find("flag(uint32_t rdi)"), std::string::npos) << Flag;
  EXPECT_NE(Flag.find("consume(rdi)"), std::string::npos) << Flag;
}

// A register one path to a call of a function read later writes and another
// leaves as it was, at 0x401000:
//
//   some:    test %edi, %edi; je 1f; mov $7, %esi; 1: jmp consume
//   consume: lea (%rdi,%rsi), %eax; ret
//   outer:   sub $8, %rsp; mov $1, %edi; mov $2, %esi; call some;
//            add $8, %rsp; ret
constexpr uint8_t SomePathCode[] = {
    0x85, 0xff, 0x74, 0x05, 0xbe, 0x07, 0x00, 0x00, 0x00, 0xe9, 0x12, 0x00,
    0x00, 0x00, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x8d, 0x04, 0x37, 0xc3,
    0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90,
    0x48, 0x83, 0xec, 0x08, 0xbf, 0x01, 0x00, 0x00, 0x00, 0xbe, 0x02, 0x00,
    0x00, 0x00, 0xe8, 0xbd, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x08, 0xc3,
};

// The text of some reads the rsi it was passed on the path that leaves it
// alone, because consume takes it.  The first pass finds that once it knows
// consume, before it tells outer what some takes, so no text is written twice.
TEST(FastDecompile, TellsCallersWhatOnlySomePathLeavesForALaterFunction) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SomePathCode), std::end(SomePathCode));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "some"}, {0x401020, "consume"}, {0x401030, "outer"}},
      &Stats);
  EXPECT_NE(Text.find("some(uint32_t rdi, uint32_t rsi)"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "outer").find("some(1, 2)"), std::string::npos)
      << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

// An argument pushed for a function read later, at 0x401000, and one that
// another word replaces before the call, at 0x401010:
//
//   passes:   sub $8, %rsp; push %rsi; call takes; add $16, %rsp; ret
//   replaces: sub $8, %rsp; push %rsi; movq $5, (%rsp); call takes;
//             add $16, %rsp; ret
//   takes:    mov 8(%rsp), %rax; add %rdi, %rax; ret
//   outer:    push %rbx; mov $1, %edi; mov $2, %esi; call passes;
//             mov %rax, %rbx; mov $3, %edi; call replaces; add %rbx, %rax;
//             pop %rbx; ret
constexpr uint8_t PushedCode[] = {
    0x48, 0x83, 0xec, 0x08, 0x56, 0xe8, 0x26, 0x00, 0x00, 0x00, 0x48,
    0x83, 0xc4, 0x10, 0xc3, 0x90, 0x48, 0x83, 0xec, 0x08, 0x56, 0x48,
    0xc7, 0x04, 0x24, 0x05, 0x00, 0x00, 0x00, 0xe8, 0x0e, 0x00, 0x00,
    0x00, 0x48, 0x83, 0xc4, 0x10, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x01,
    0xf8, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0xbf,
    0x01, 0x00, 0x00, 0x00, 0xbe, 0x02, 0x00, 0x00, 0x00, 0xe8, 0xb0,
    0xff, 0xff, 0xff, 0x48, 0x89, 0xc3, 0xbf, 0x03, 0x00, 0x00, 0x00,
    0xe8, 0xb3, 0xff, 0xff, 0xff, 0x48, 0x01, 0xd8, 0x5b, 0xc3,
};

// The first pass takes a push for a save until it knows that takes reads the
// word. It tells outer that passes takes what it pushes before it writes a
// text, and that replaces does not take the rsi it was left with.
TEST(FastDecompile, TellsCallersWhatIsPushedForALaterFunction) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PushedCode), std::end(PushedCode));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(Image,
                                               {{0x401000, "passes"},
                                                {0x401010, "replaces"},
                                                {0x401030, "takes"},
                                                {0x401040, "outer"}},
                                               &Stats);
  for (const char *Has : {"passes(uint64_t rdi, uint64_t rsi)\n",
                          "takes(rdi, rsi)", "replaces(uint64_t rdi)\n",
                          "takes(rdi, 5)", "passes(1, 2)", "replaces(3)"})
    EXPECT_NE(Text.find(Has), std::string::npos) << Has << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

// An argument left in its register for an import nothing is known of, at
// 0x401000:
//
//   passes: sub $8, %rsp; mov $7, %esi; call stub; add $8, %rsp; ret
//   outer:  sub $8, %rsp; mov $1, %edi; call passes; add $8, %rsp; ret
//   stub:   jmp *0x403000
constexpr uint8_t UnknownImportCode[] = {
    0x48, 0x83, 0xec, 0x08, 0xbe, 0x07, 0x00, 0x00, 0x00, 0xe8, 0x32, 0x00,
    0x00, 0x00, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x08,
    0xbf, 0x01, 0x00, 0x00, 0x00, 0xe8, 0xd2, 0xff, 0xff, 0xff, 0x48, 0x83,
    0xc4, 0x08, 0xc3, 0x66, 0x90, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xff, 0x25, 0xba, 0x1f, 0x00, 0x00,
};

// The call sets the second argument, so its text lists the first as well,
// which passes leaves as it was passed it. The first pass finds that before
// it tells outer what passes takes, so no text is written twice.
TEST(FastDecompile, TellsCallersWhatIsLeftForAnUnknownImport) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(UnknownImportCode),
                     std::end(UnknownImportCode));
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "from_another_library", 0x403000);
  ASSERT_TRUE(Image.recordImportStub(0x401040, Image.Imports.size() - 1));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "passes"}, {0x401020, "outer"}, {0x401040, "stub"}},
      &Stats);
  EXPECT_NE(functionText(Text, "passes").find("(uint64_t rdi)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("(rdi, 7)"), std::string::npos) << Text;
  EXPECT_NE(functionText(Text, "outer").find("passes(1)"), std::string::npos)
      << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

TEST(FastDecompile, LocalViewsMatchEachBodyWithItsOwnImportAliases) {
  // Each wrapper moves esi into edi and calls a different stub of the
  // same import. Where the name binds back to the wrapper, the call
  // alone proves no argument.
  constexpr uint8_t Code[] = {
      0x89, 0xf7, 0xe8, 17,   0,    0,    0,    0xc3, 0x89, 0xf7, 0xe8,
      15,   0,    0,    0,    0xc3, 0x89, 0xf7, 0xe8, 13,   0,    0,
      0,    0xc3, 0xff, 0x25, 0xe2, 0x1f, 0,    0,    0xff, 0x25, 0xdc,
      0x1f, 0,    0,    0xff, 0x25, 0xd6, 0x1f, 0,    0};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".got", 0x403000, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "relay", 0x403000);
  ASSERT_TRUE(Image.recordImportStub(0x401024, 0));
  ASSERT_TRUE(Image.recordImportStub(0x401018, 0));
  ASSERT_TRUE(Image.recordImportStub(0x40101e, 0));
  Image.Exports.push_back({"relay", 0, 0x401010, true});
  Image.Exports.push_back({"other", 0, 0x401008, false});
  Image.Exports.push_back({"relay", 0, 0x401000, false});
  Image.Exports.push_back({"relay", 0, 0x401000, true});
  const std::vector<std::pair<va_t, std::string>> Listed = {
      {0x401000, "first"}, {0x401008, "middle"}, {0x401010, "last"}};
  const fast::FastViewReader Reader(Image, Listed);
  for (va_t Entry : {0x401008, 0x401000, 0x401010, 0x401008}) {
    fast::FastDecompileOutput Local;
    if (auto Error = Reader.readLocal(Entry, Local))
      FAIL() << llvm::toString(std::move(Error));
    ASSERT_EQ(Local.Functions.size(), 1u);
    const auto &Text = Local.Functions.front().Text;
    EXPECT_NE(Text.find(Entry == 0x401008 ? "relay(rsi)" : "relay()"),
              std::string::npos)
        << Text;
    auto Page = Reader.preview(Entry);
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    ASSERT_TRUE(Page->has_value());
    EXPECT_EQ((**Page).Text, Text);
  }
}

// Arguments left in their registers for a function that takes a variable
// list, at 0x401000:
//
//   leaves: sub $8, %rsp; mov %rdi, %rcx; mov $7, %edi; call list;
//           add $8, %rsp; ret
//   list:   sub $0x58, %rsp; mov %rdx, 0x30(%rsp); mov %rcx, 0x38(%rsp);
//           mov %r8, 0x40(%rsp); mov %r9, 0x48(%rsp); movl $0x10, (%rsp);
//           lea 0x60(%rsp), %rax; mov %rax, 0x8(%rsp);
//           lea 0x20(%rsp), %rax; mov %rax, 0x10(%rsp); mov %rsp, %rdx;
//           call reads; add $0x58, %rsp; ret
//   reads:  mov (%rdx), %eax; add %edi, %eax; add (%rsi), %eax; ret
//   outer:  sub $8, %rsp; mov $1, %edi; mov $2, %esi; mov $3, %edx;
//           call leaves; add $8, %rsp; ret
constexpr uint8_t VariableListCode[] = {
    0x48, 0x83, 0xec, 0x08, 0x48, 0x89, 0xf9, 0xbf, 0x07, 0x00, 0x00, 0x00,
    0xe8, 0x0f, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x58,
    0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38, 0x4c, 0x89,
    0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48, 0xc7, 0x04, 0x24, 0x10,
    0x00, 0x00, 0x00, 0x48, 0x8d, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24,
    0x08, 0x48, 0x8d, 0x44, 0x24, 0x20, 0x48, 0x89, 0x44, 0x24, 0x10, 0x48,
    0x89, 0xe2, 0xe8, 0x05, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x58, 0xc3,
    0x8b, 0x02, 0x01, 0xf8, 0x03, 0x06, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x08, 0xbf, 0x01, 0x00, 0x00,
    0x00, 0xbe, 0x02, 0x00, 0x00, 0x00, 0xba, 0x03, 0x00, 0x00, 0x00, 0xe8,
    0x78, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x08, 0xc3,
};

// list names two arguments, and the call sets the fourth: its text lists the
// third as well, which leaves takes. That is known before outer is written.
TEST(FastDecompile, TellsCallersWhatIsLeftForAVariableList) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(VariableListCode), std::end(VariableListCode));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(Image,
                                               {{0x401000, "leaves"},
                                                {0x401020, "list"},
                                                {0x401060, "reads"},
                                                {0x401070, "outer"}},
                                               &Stats);
  for (const char *Has : {"leaves(uint64_t rdi, uint64_t rsi, uint64_t rdx)\n",
                          "list(uint32_t rdi, uint32_t *rsi, ...)\n",
                          "list(7, rsi, rdx, rdi)", "leaves(1, 2, 3)"})
    EXPECT_NE(Text.find(Has), std::string::npos) << Has << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

// One path writes the low byte of rsi and the other loses rsi to a call, at
// 0x401000:
//
//   part:  push %rbx; mov %edi, %ebx; test %edi, %edi; je 1f; mov $7, %sil;
//          jmp 2f; 1: call other; 2: mov %ebx, %edi; call low; pop %rbx; ret
//   other: xor %esi, %esi; ret
//   low:   movzbl %sil, %eax; add %edi, %eax; ret
constexpr uint8_t SomePartCode[] = {
    0x53, 0x89, 0xfb, 0x85, 0xff, 0x74, 0x05, 0x40, 0xb6, 0x07, 0xeb,
    0x05, 0xe8, 0x0f, 0x00, 0x00, 0x00, 0x89, 0xdf, 0xe8, 0x18, 0x00,
    0x00, 0x00, 0x5b, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x31,
    0xf6, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x66, 0x90, 0x40, 0x0f, 0xb6, 0xc6, 0x01, 0xf8, 0xc3,
};

// The rest of rsi is still what part was passed, but low reads none of that:
// part takes its one argument.
TEST(FastDecompile, TheRestOfAPartWrittenOnSomePathIsNoArgument) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SomePartCode), std::end(SomePartCode));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "part"}, {0x401020, "other"}, {0x401030, "low"}},
      &Stats);
  EXPECT_NE(Text.find("part(uint32_t rdi)"), std::string::npos) << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

// The argument a Win64 function reads itself in a floating register, where a
// function it leaves for takes the integer register of the same position, at
// 0x140001000:
//
//   scale:   mulsd (%rcx), %xmm1; movsd %xmm1, (%rcx); jmp middle
//   middle:  test %ecx, %ecx; je 1f; mov $7, %edx; 1: jmp consume
//   consume: lea (%rcx,%rdx), %rax; ret
//   outer:   sub $0x28, %rsp; movsd factor(%rip), %xmm1;
//            lea cell(%rip), %rcx; call scale; add $0x28, %rsp; ret
//   factor:  .double 1.5
//   cell:    .double 2.0
constexpr uint8_t OwnFloatCode[] = {
    0xf2, 0x0f, 0x59, 0x09, 0xf2, 0x0f, 0x11, 0x09, 0xeb, 0x16, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x2e, 0x0f, 0x1f,
    0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x90, 0x85, 0xc9, 0x74, 0x05,
    0xba, 0x07, 0x00, 0x00, 0x00, 0xeb, 0x15, 0x66, 0x2e, 0x0f, 0x1f, 0x84,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x90, 0x48, 0x8d, 0x04, 0x11, 0xc3, 0x66, 0x2e, 0x0f,
    0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x2e, 0x0f, 0x1f, 0x84,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x83, 0xec, 0x28, 0xf2, 0x0f, 0x10, 0x0d, 0x14, 0x00, 0x00, 0x00,
    0x48, 0x8d, 0x0d, 0x15, 0x00, 0x00, 0x00, 0xe8, 0x88, 0xff, 0xff, 0xff,
    0x48, 0x83, 0xc4, 0x28, 0xc3, 0x0f, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xf8, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
};

// middle takes the rdx one path leaves it, and scale leaves it what it was
// passed there. No caller of scale sets rdx: its second argument is the one
// it multiplies by.
TEST(FastDecompile, AWin64PositionReadAsAFloatingOneIsNoIntegerPassedOn) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(OwnFloatCode), std::end(OwnFloatCode));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "scale"},
                                  {Image.Base + 0x1020, "middle"},
                                  {Image.Base + 0x1040, "consume"},
                                  {Image.Base + 0x1060, "outer"}});
  EXPECT_NE(Text.find("middle(uint64_t rcx, uint64_t rdx)"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("scale(double *rcx, double xmm1_0)"), std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "outer").find("scale(&g_140001088, qword_140001080)"),
      std::string::npos)
      << Text;
}

// Jump tables whose index the guards bound in other forms, with the
// tables after the code, at 0x401000:
//
//   joined:   test %esi, %esi; je 1f; cmp $3, %edi; ja 9f; jmp 2f;
//             1: cmp $2, %edi; ja 9f; 2: mov %edi, %eax; <table1 by rax>
//             four cases mov $10..13, %eax; ret; 9: mov $-1, %eax; ret
//   niche:    movzbl (%rdi), %ecx; lea -5(%rcx), %r8; xor %eax, %eax;
//             cmp $6, %rcx; cmovb %rax, %r8; test %r8, %r8; jne 9f;
//             mov %ecx, %eax; <table2 by rax>; six cases mov $20..25, %eax;
//             ret; 9: mov $-1, %eax; ret
//   checked:  cmp $3, %edi; ja 9f; cmp %esi, %edi; jae 9f; mov %edi, %eax;
//             <table3 by rax>; four cases mov $30..33, %eax; ret;
//             9: mov $-1, %eax; ret
//   excluded: cmp $4, %edi; ja 9f; cmp $4, %edi; je 8f; mov %edi, %eax;
//             <table4 by rax>; four cases mov $40..43, %eax; ret;
//             8: mov $44, %eax; ret; 9: mov $-1, %eax; ret;
//             bogus: mov $99, %eax; ret
//   clamped:  mov $3, %eax; cmp $3, %edi; cmovbe %edi, %eax;
//             <table5 by rax>; four cases mov $50..53, %eax; ret
//   looped:   cmp $3, %edi; ja 9f; mov %esi, %ecx;
//             1: test %ecx, %ecx; je 2f; dec %ecx; jmp 1b;
//             2: mov %edi, %eax; and $0xfffff, %eax; <table6 by rax>;
//             four cases mov $60..63, %eax; ret; 9: mov $-1, %eax; ret
//   shifted:  mov %edi, %edx; shr $0x18, %edx; cmp $0x03ffffff, %edi;
//             ja 9f; mov %edx, %eax; <table7 by rax, through rcx>; four
//             cases mov $70..73, %eax; ret; 9: mov $-1, %eax; ret;
//             sbogus: mov $98, %eax; ret
//   copied:   mov %edi, %eax; mov %eax, %ecx; cmp $5, %esi; ja 1f;
//             add $1, %esi; 1: cmp $3, %ecx; ja 9f; <table8 by rax>; four
//             cases mov $80..83, %eax; ret; 9: mov $-1, %eax; ret;
//             cbogus: mov $97, %eax; ret
//   masked:   mov %edi, %ecx; and $0xff, %ecx; cmp $3, %ecx; ja 9f;
//             mov %edi, %eax; and $0xff, %eax; <table9 by rax>; four cases
//             mov $90..93, %eax; ret; 9: mov $-1, %eax; ret;
//             kbogus: mov $96, %eax; ret
//   counted:  movzbl %sil, %eax; tzcnt %eax, %eax; cmp $3, %al; ja 9f;
//             <table10 by rax, through rcx>; four cases mov $100..103,
//             %eax; ret; 9: mov $-1, %eax; ret; tbogus: mov $95, %eax; ret
//   based:    push %rbx; mov $3, %ebx; 1: dec %ebx; jne 1b;
//             lea table11(%rip), %rbx; mov %edi, %eax; cmp $1, %esi; ja 3f;
//             2: cmp $3, %eax; ja 4f; movslq (%rbx,%rax,4), %rdx;
//             add %rbx, %rdx; jmp *%rdx; four cases add $1..4, %eax, the
//             first three each followed by jmp 3f; 3: cmp %esi, %eax;
//             jb 2b; 4: pop %rbx; ret; bbogus: mov $94, %eax; pop %rbx; ret
//
// <tableN by rax> is lea tableN(%rip), %rdx; movslq (%rdx,%rax,4), %rax;
// add %rdx, %rax; jmp *%rax. Each table holds the cases' offsets from it;
// table4 is followed by the offset of bogus, table7 by that of sbogus,
// table8 by that of cbogus, table9 by that of kbogus, table10 by that of
// tbogus and table11 by that of bbogus.
constexpr uint8_t GuardCode[] = {
    0x85, 0xf6, 0x74, 0x07, 0x83, 0xff, 0x03, 0x77, 0x31, 0xeb, 0x05, 0x83,
    0xff, 0x02, 0x77, 0x2a, 0x89, 0xf8, 0x48, 0x8d, 0x15, 0x27, 0x03, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x0a,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x0b, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x0c,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x0d, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff,
    0xff, 0xff, 0xff, 0xc3, 0x0f, 0xb6, 0x0f, 0x4c, 0x8d, 0x41, 0xfb, 0x31,
    0xc0, 0x48, 0x83, 0xf9, 0x06, 0x4c, 0x0f, 0x42, 0xc0, 0x4d, 0x85, 0xc0,
    0x75, 0x36, 0x89, 0xc8, 0x48, 0x8d, 0x15, 0xf1, 0x02, 0x00, 0x00, 0x48,
    0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x14, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x15, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x16, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x17, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x18, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x19, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff, 0xff,
    0xff, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x83, 0xff, 0x03, 0x77, 0x2e, 0x39, 0xf7, 0x73,
    0x2a, 0x89, 0xf8, 0x48, 0x8d, 0x15, 0xb6, 0x02, 0x00, 0x00, 0x48, 0x63,
    0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x1e, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x1f, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x20, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x21, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff, 0xff, 0xff,
    0xc3, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0x83, 0xff, 0x04, 0x77,
    0x35, 0x83, 0xff, 0x04, 0x74, 0x2a, 0x89, 0xf8, 0x48, 0x8d, 0x15, 0x95,
    0x02, 0x00, 0x00, 0x48, 0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0,
    0xb8, 0x28, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x29, 0x00, 0x00, 0x00, 0xc3,
    0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x2b, 0x00, 0x00, 0x00, 0xc3,
    0xb8, 0x2c, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff, 0xff, 0xff, 0xc3,
    0xb8, 0x63, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xb8, 0x03, 0x00, 0x00, 0x00, 0x83, 0xff, 0x03,
    0x0f, 0x46, 0xc7, 0x48, 0x8d, 0x15, 0x36, 0x02, 0x00, 0x00, 0x48, 0x63,
    0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x32, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x33, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x34, 0x00, 0x00, 0x00,
    0xc3, 0xb8, 0x35, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x66, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x83, 0xff, 0x03, 0x77,
    0x39, 0x89, 0xf1, 0x85, 0xc9, 0x74, 0x04, 0xff, 0xc9, 0xeb, 0xf8, 0x89,
    0xf8, 0x25, 0xff, 0xff, 0x0f, 0x00, 0x48, 0x8d, 0x15, 0x0f, 0x02, 0x00,
    0x00, 0x48, 0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x3c,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x3d, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x3e,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x3f, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff,
    0xff, 0xff, 0xff, 0xc3, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x89, 0xfa, 0xc1, 0xea, 0x18, 0x81, 0xff, 0xff,
    0xff, 0xff, 0x03, 0x77, 0x2a, 0x89, 0xd0, 0x48, 0x8d, 0x0d, 0xd6, 0x01,
    0x00, 0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8,
    0x46, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x47, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0x48, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x49, 0x00, 0x00, 0x00, 0xc3, 0xb8,
    0xff, 0xff, 0xff, 0xff, 0xc3, 0xb8, 0x62, 0x00, 0x00, 0x00, 0xc3, 0x66,
    0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x89, 0xf8, 0x89, 0xc1, 0x83, 0xfe, 0x05, 0x77, 0x03, 0x83, 0xc6, 0x01,
    0x83, 0xf9, 0x03, 0x77, 0x28, 0x48, 0x8d, 0x15, 0x98, 0x01, 0x00, 0x00,
    0x48, 0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x50, 0x00,
    0x00, 0x00, 0xc3, 0xb8, 0x51, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x52, 0x00,
    0x00, 0x00, 0xc3, 0xb8, 0x53, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff,
    0xff, 0xff, 0xc3, 0xb8, 0x61, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x66, 0x2e,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0xf9, 0x81, 0xe1,
    0xff, 0x00, 0x00, 0x00, 0x83, 0xf9, 0x03, 0x77, 0x2f, 0x89, 0xf8, 0x25,
    0xff, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x15, 0x59, 0x01, 0x00, 0x00, 0x48,
    0x63, 0x04, 0x82, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0xb8, 0x5a, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x5b, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x5c, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x5d, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff, 0xff,
    0xff, 0xc3, 0xb8, 0x60, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x40, 0x0f, 0xb6, 0xc6, 0xf3, 0x0f, 0xbc, 0xc0,
    0x3c, 0x03, 0x77, 0x28, 0x48, 0x8d, 0x0d, 0x25, 0x01, 0x00, 0x00, 0x48,
    0x63, 0x04, 0x81, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0x64, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x65, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x66, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x67, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0xff, 0xff, 0xff,
    0xff, 0xc3, 0xb8, 0x5f, 0x00, 0x00, 0x00, 0xc3, 0x53, 0xbb, 0x03, 0x00,
    0x00, 0x00, 0xff, 0xcb, 0x75, 0xfc, 0x48, 0x8d, 0x1d, 0xfb, 0x00, 0x00,
    0x00, 0x89, 0xf8, 0x83, 0xfe, 0x01, 0x77, 0x20, 0x83, 0xf8, 0x03, 0x77,
    0x1f, 0x48, 0x63, 0x14, 0x83, 0x48, 0x01, 0xda, 0xff, 0xe2, 0x83, 0xc0,
    0x01, 0xeb, 0x0d, 0x83, 0xc0, 0x02, 0xeb, 0x08, 0x83, 0xc0, 0x03, 0xeb,
    0x03, 0x83, 0xc0, 0x04, 0x39, 0xf0, 0x72, 0xdc, 0x5b, 0xc3, 0xb8, 0x5e,
    0x00, 0x00, 0x00, 0x5b, 0xc3, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xe2, 0xfc, 0xff, 0xff, 0xe8, 0xfc, 0xff, 0xff,
    0xee, 0xfc, 0xff, 0xff, 0xf4, 0xfc, 0xff, 0xff, 0x18, 0xfd, 0xff, 0xff,
    0x1e, 0xfd, 0xff, 0xff, 0x24, 0xfd, 0xff, 0xff, 0x2a, 0xfd, 0xff, 0xff,
    0x30, 0xfd, 0xff, 0xff, 0x36, 0xfd, 0xff, 0xff, 0x53, 0xfd, 0xff, 0xff,
    0x59, 0xfd, 0xff, 0xff, 0x5f, 0xfd, 0xff, 0xff, 0x65, 0xfd, 0xff, 0xff,
    0xd3, 0xfd, 0xff, 0xff, 0xd9, 0xfd, 0xff, 0xff, 0xdf, 0xfd, 0xff, 0xff,
    0xe5, 0xfd, 0xff, 0xff, 0x74, 0xfd, 0xff, 0xff, 0x7a, 0xfd, 0xff, 0xff,
    0x80, 0xfd, 0xff, 0xff, 0x86, 0xfd, 0xff, 0xff, 0x98, 0xfd, 0xff, 0xff,
    0xfa, 0xfd, 0xff, 0xff, 0x00, 0xfe, 0xff, 0xff, 0x06, 0xfe, 0xff, 0xff,
    0x0c, 0xfe, 0xff, 0xff, 0x33, 0xfe, 0xff, 0xff, 0x39, 0xfe, 0xff, 0xff,
    0x3f, 0xfe, 0xff, 0xff, 0x45, 0xfe, 0xff, 0xff, 0x51, 0xfe, 0xff, 0xff,
    0x71, 0xfe, 0xff, 0xff, 0x77, 0xfe, 0xff, 0xff, 0x7d, 0xfe, 0xff, 0xff,
    0x83, 0xfe, 0xff, 0xff, 0x8f, 0xfe, 0xff, 0xff, 0xb0, 0xfe, 0xff, 0xff,
    0xb6, 0xfe, 0xff, 0xff, 0xbc, 0xfe, 0xff, 0xff, 0xc2, 0xfe, 0xff, 0xff,
    0xce, 0xfe, 0xff, 0xff, 0xe4, 0xfe, 0xff, 0xff, 0xea, 0xfe, 0xff, 0xff,
    0xf0, 0xfe, 0xff, 0xff, 0xf6, 0xfe, 0xff, 0xff, 0x02, 0xff, 0xff, 0xff,
    0x1a, 0xff, 0xff, 0xff, 0x1f, 0xff, 0xff, 0xff, 0x24, 0xff, 0xff, 0xff,
    0x29, 0xff, 0xff, 0xff, 0x32, 0xff, 0xff, 0xff,
};

std::string decompileGuards() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  // The code, and the tables after it in memory that is only read.
  constexpr size_t Tables = 0x340;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(GuardCode), std::begin(GuardCode) + Tables);
  fasttest::mapBytes(Image, ".rodata", 0x401000 + Tables,
                     SegmentFlags::Readable, std::begin(GuardCode) + Tables,
                     std::end(GuardCode));
  return fasttest::decompile(Image, {{0x401000, "joined"},
                                     {0x401040, "niche"},
                                     {0x4010a0, "checked"},
                                     {0x4010e0, "excluded"},
                                     {0x401130, "clamped"},
                                     {0x401170, "looped"},
                                     {0x4011c0, "shifted"},
                                     {0x401210, "copied"},
                                     {0x401260, "masked"},
                                     {0x4012b0, "counted"},
                                     {0x4012f0, "based"}});
}

// Every way into a table bounds its index, and the table holds the
// largest bound: joined reads four cases where one way allows three. A
// choice equal to a number bounds it either way it chose (niche, as Rust
// matches an enum with a niche); a check against a length bounds nothing
// and keeps nothing from being read (checked); a value ruled out at the
// top of the bound lowers it, so the word after table4 is no case
// (excluded); a clamp bounds the index where it chooses it (clamped); and
// neither a mask too wide for a table nor a loop between the guard and the
// table, which leaves the index alone, stops the search (looped); and a
// test of a value before the shift that makes the index bounds the index
// shifted alike (shifted); and a test of a register that, two blocks back,
// is a copy of the index bounds it there, while a test of another register
// does not hold the search up (copied); a guard bounds a masked index below
// what the mask lets through (masked); and a test of the low byte of a
// count of bits bounds the count (counted).
TEST(FastDecompile, BoundsAJumpTableByTheGuardsOfEveryWayIn) {
  const std::string Text = decompileGuards();
  EXPECT_NE(Text.find("11 functions, 0 left out"), std::string::npos) << Text;
  const std::string Joined = functionText(Text, "joined");
  EXPECT_NE(Joined.find("case 3:\n        return 0xd;"), std::string::npos)
      << Joined;
  const std::string Niche = functionText(Text, "niche");
  EXPECT_NE(Niche.find("case 5:\n        return 0x19;"), std::string::npos)
      << Niche;
  const std::string Checked = functionText(Text, "checked");
  EXPECT_NE(Checked.find("case 3:"), std::string::npos) << Checked;
  const std::string Excluded = functionText(Text, "excluded");
  EXPECT_NE(Excluded.find("case 3:"), std::string::npos) << Excluded;
  EXPECT_EQ(Excluded.find("case 4:"), std::string::npos) << Excluded;
  EXPECT_EQ(Excluded.find("0x63"), std::string::npos) << Excluded;
  const std::string Clamped = functionText(Text, "clamped");
  EXPECT_NE(Clamped.find("case 3:"), std::string::npos) << Clamped;
  const std::string Looped = functionText(Text, "looped");
  EXPECT_NE(Looped.find("case 3:\n"), std::string::npos) << Looped;
  EXPECT_EQ(Looped.find("case 4:"), std::string::npos) << Looped;
  const std::string Shifted = functionText(Text, "shifted");
  EXPECT_NE(Shifted.find("case 3:\n"), std::string::npos) << Shifted;
  EXPECT_EQ(Shifted.find("case 4:"), std::string::npos) << Shifted;
  EXPECT_EQ(Shifted.find("0x62"), std::string::npos) << Shifted;
  const std::string Copied = functionText(Text, "copied");
  EXPECT_NE(Copied.find("case 3:\n"), std::string::npos) << Copied;
  EXPECT_EQ(Copied.find("case 4:"), std::string::npos) << Copied;
  EXPECT_EQ(Copied.find("0x61"), std::string::npos) << Copied;
  const std::string Masked = functionText(Text, "masked");
  EXPECT_NE(Masked.find("case 3:\n"), std::string::npos) << Masked;
  EXPECT_EQ(Masked.find("case 4:"), std::string::npos) << Masked;
  EXPECT_EQ(Masked.find("0x60"), std::string::npos) << Masked;
  const std::string Counted = functionText(Text, "counted");
  EXPECT_NE(Counted.find("case 3:\n"), std::string::npos) << Counted;
  EXPECT_EQ(Counted.find("case 4:"), std::string::npos) << Counted;
  EXPECT_EQ(Counted.find("0x5f"), std::string::npos) << Counted;
}

// Each of two ways to the jump has its own guard of the masked index, and the
// mask alone lets through what follows the table's four entries in memory.
// Read as cases, those would lead between the comparison of a guard and its
// branch, and so past every guard: they are never taken for cases.
TEST(FastDecompile, WhatFollowsAJumpTableDoesNotHideItsGuards) {
  constexpr uint8_t Code[] = {
      0x8b, 0x07,                            // mov eax, [rdi]
      0x85, 0xf6,                            // test esi, esi
      0x74, 0x0c,                            // je 0x401012
      0x89, 0xc1,                            // mov ecx, eax
      0x83, 0xe1, 0x7f,                      // and ecx, 0x7f
      0x83, 0xf9, 3,                         // cmp ecx, 3
      0x76, 0x12,                            // jbe 0x401022
      0xeb, 0x3b,                            // jmp 0x40104d
      0x41, 0x89, 0xc0,                      // mov r8d, eax
      0x41, 0x83, 0xe0, 0x7f,                // and r8d, 0x7f
      0x41, 0x83, 0xf8, 3,                   // cmp r8d, 3
      0x44, 0x89, 0xc0,                      // mov eax, r8d
      0x77, 0x2b,                            // ja 0x40104d
      0x83, 0xe0, 0x7f,                      // and eax, 0x7f
      0x48, 0x8d, 0x15, 0xd4, 0x0f, 0,    0, // lea rdx, [rip+0xfd4]: 0x402000
      0x48, 0x63, 0x0c, 0x82,                // movsxd rcx, dword [rdx+rax*4]
      0x48, 0x01, 0xd1,                      // add rcx, rdx
      0xff, 0xe1,                            // jmp rcx
      0xb8, 10,   0,    0,    0,    0xc3,    // mov eax, 10; ret
      0xb8, 11,   0,    0,    0,    0xc3,    // mov eax, 11; ret
      0xb8, 12,   0,    0,    0,    0xc3,    // mov eax, 12; ret
      0xb8, 13,   0,    0,    0,    0xc3,    // mov eax, 13; ret
      0x31, 0xc0, 0xc3,                      // xor eax, eax; ret
  };
  constexpr va_t TableAt = 0x402000;
  std::vector<uint8_t> Table;
  for (unsigned I = 0; I < 0x80; ++I) {
    const va_t Target = I < 4 ? 0x401035 + 6 * I : 0x40101d;
    const auto Offset = static_cast<uint32_t>(Target - TableAt);
    for (unsigned Byte = 0; Byte < sizeof(Offset); ++Byte)
      Table.push_back(static_cast<uint8_t>(Offset >> (8 * Byte)));
  }
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rodata", TableAt, SegmentFlags::Readable,
                     Table.data(), Table.data() + Table.size());
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Pick =
      functionText(fasttest::decompile(Image, {{0x401000, "pick"}}), "pick");
  EXPECT_NE(Pick.find("case 3:\n        return 0xd;"), std::string::npos)
      << Pick;
  EXPECT_EQ(Pick.find("case 4:"), std::string::npos) << Pick;
}

// based keeps its table's address in rbx across a loop that the jump's
// block does not head, as it is entered by two ways: the address is taken
// to hold around that loop, which the loop bears out. An earlier loop
// counts down in rbx, which bears out no constant; that loop is not read
// as keeping one, so it does not give the cell up for the jump.
TEST(FastDecompile, ReadsATableWhoseAddressALoopKeepsWhereAnotherCounts) {
  const std::string Text = decompileGuards();
  const std::string Based = functionText(Text, "based");
  EXPECT_NE(Based.find("case 3:"), std::string::npos) << Text;
  EXPECT_EQ(Based.find("case 4:"), std::string::npos) << Based;
  EXPECT_EQ(Based.find("0x5e"), std::string::npos) << Based;
}

// A function the image defines, and a slot the dynamic linker binds to its
// name, as the stubs GCC puts in .plt.got jump through, at 0x401000:
//
//   own:      lea 1(%rdi), %eax; ret
//   listed:   endbr64; jmp *slot(%rip)        (0x401010)
//   unlisted: endbr64; jmp *slot(%rip)        (0x401020)
//   tail:     endbr64; jmp unlisted           (0x401030)
//   pointer:  mov slot(%rip), %rax; ret       (0x401040)
//
// The slot at 0x402000 holds own's address, bound by an R_X86_64_GLOB_DAT
// record that names own.
constexpr uint8_t BoundSlotCode[] = {
    0x8d, 0x47, 0x01, 0xc3, 0x66, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xf3, 0x0f, 0x1e, 0xfa, 0xff, 0x25, 0xe6, 0x0f,
    0x00, 0x00, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0xf3, 0x0f, 0x1e, 0xfa,
    0xff, 0x25, 0xd6, 0x0f, 0x00, 0x00, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
    0xf3, 0x0f, 0x1e, 0xfa, 0xeb, 0xea, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, 0xb9, 0x0f, 0x00, 0x00, 0xc3,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x2e, 0x0f,
};

// Two choices, one way of each a block that only jumps on to where the
// choice goes on, at 0x401000:
//
//   emptythen: test %edi, %edi; jne 1f; call g; jmp 2f; 1: jmp 2f; 2: ret
//   emptyelse: test %edi, %edi; jne 3f; jmp 4f; 3: call g; 4: call g; ret
//   g:         ret
//   passthen:  test %edi, %edi; jne 5f; call g; jmp 6f; 5: jmp 6f;
//              6: call g; ret
constexpr uint8_t PassingArmCode[] = {
    0x85, 0xff, 0x75, 0x07, 0xe8, 0x16, 0x00, 0x00, 0x00, 0xeb, 0x02,
    0xeb, 0x00, 0xc3, 0x85, 0xff, 0x75, 0x02, 0xeb, 0x05, 0xe8, 0x06,
    0x00, 0x00, 0x00, 0xe8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xc3, 0x85,
    0xff, 0x75, 0x07, 0xe8, 0xf6, 0xff, 0xff, 0xff, 0xeb, 0x02, 0xeb,
    0x00, 0xe8, 0xed, 0xff, 0xff, 0xff, 0xc3,
};

std::string decompilePassingArms() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PassingArmCode), std::end(PassingArmCode));
  return fasttest::decompile(Image, {{0x401000, "emptythen"},
                                     {0x40100e, "emptyelse"},
                                     {0x40101f, "g"},
                                     {0x401020, "passthen"}});
}

TEST(FastDecompile, WritesNoArmThatOnlyPassesBlocksWritingNothing) {
  const std::string Text = decompilePassingArms();
  EXPECT_NE(Text.find("4 functions, 0 left out"), std::string::npos) << Text;
  // The way taken is no arm: the choice says when the other is.
  const std::string Then = functionText(Text, "passthen");
  EXPECT_NE(Then.find("if (rdi == 0) {\n        g();\n    }\n    g();"),
            std::string::npos)
      << Text;
  // The way run into is no arm either: no else is written.
  const std::string Else = functionText(Text, "emptyelse");
  EXPECT_NE(Else.find("if (rdi != 0) {\n        g();\n    }\n    g();"),
            std::string::npos)
      << Text;
  for (const std::string *Function : {&Then, &Else}) {
    EXPECT_EQ(Function->find("else {"), std::string::npos) << Text;
    EXPECT_EQ(Function->find("{\n    }"), std::string::npos) << Text;
    // And no block passed is written again elsewhere.
    EXPECT_EQ(Function->find("L_"), std::string::npos) << Text;
  }
}

// Code compiled without optimization keeps a `return;` of the source as a
// block of its own that does nothing before the function's end.
TEST(FastDecompile, ABlockThatOnlyLeadsATestToTheEndIsAWrittenReturn) {
  static constexpr uint8_t Code[] = {
      0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x75, 0x07, 0xe8, 0xe7, 0xff, 0xff,
      0xff, 0xeb, 0x01, 0x90, 0xc3, 0x0f, 0x1f, 0x00, 0x85, 0xff, 0x75, 0x05,
      0xe8, 0xd7, 0xff, 0xff, 0xff, 0x90, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00,
      0x85, 0xff, 0x75, 0x0b, 0x85, 0xf6, 0x75, 0x07, 0xe8, 0xc3, 0xff, 0xff,
      0xff, 0xeb, 0x01, 0x90, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x02,
      0xeb, 0x05, 0xe8, 0xa5, 0xff, 0xff, 0xff, 0xc3, 0x0f, 0x1f, 0x40, 0x00,
      0x85, 0xff, 0x75, 0x02, 0x90, 0xc3, 0xe8, 0x95, 0xff, 0xff, 0xff, 0xeb,
      0xf8, 0x0f, 0x1f, 0x00, 0x53, 0x85, 0xf6, 0x74, 0x17, 0x31, 0xdb, 0x83,
      0xfb, 0x03, 0x74, 0x0f, 0xe8, 0x7f, 0xff, 0xff, 0xff, 0x83, 0xc3, 0x01,
      0x83, 0xfb, 0x08, 0x75, 0xee, 0xeb, 0x01, 0x90, 0x5b, 0xc3, 0x66, 0x90,
      0xb8, 0x01, 0x00, 0x00, 0x00, 0x85, 0xff, 0x75, 0x07, 0xb8, 0x02, 0x00,
      0x00, 0x00, 0xeb, 0x01, 0x90, 0xc3, 0x0f, 0x1f, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xff, 0x74, 0x05,
      0xe8, 0x47, 0xff, 0xff, 0xff, 0x90, 0xeb, 0x00, 0xc3, 0x0f, 0x1f, 0x00,
      0x85, 0xff, 0x75, 0x07, 0xe8, 0x37, 0xff, 0xff, 0xff, 0xeb, 0x05, 0xb9,
      0x05, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x66, 0x66, 0x2e,
      0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x0c,
      0x85, 0xff, 0x74, 0x05, 0xe8, 0x13, 0xff, 0xff, 0xff, 0x90, 0xeb, 0x00,
      0xc3};
  const std::string Text =
      fasttest::decompile(sysvCaller(Code, "unused"), {{0x401000, "g"},
                                                       {0x401010, "early"},
                                                       {0x401020, "wrap"},
                                                       {0x401030, "both"},
                                                       {0x401050, "jumps"},
                                                       {0x401060, "fallen"},
                                                       {0x401070, "looped"},
                                                       {0x401090, "value"},
                                                       {0x4010b0, "joined"},
                                                       {0x4010c0, "dead"},
                                                       {0x4010e0, "inarm"}});
  const auto Has = [&](const char *Name, const char *Line) {
    return functionText(Text, Name).find(Line) != std::string::npos;
  };
  // The test jumps to a block that does nothing before the end: the
  // source returned there, and what follows is not inside the `if`.
  EXPECT_TRUE(Has("early", "    if (rdi != 0) {\n        return;\n    }\n"
                           "    g();\n}"))
      << Text;
  EXPECT_TRUE(Has("both", "    if (rdi != 0 || rsi != 0) {\n"
                          "        return;\n    }\n    g();\n}"))
      << Text;
  // So where the block the test runs on into jumps to the end itself.
  EXPECT_TRUE(Has("jumps", "    if (rdi != 0) {\n        return;\n    }\n"
                           "    g();\n}"))
      << Text;
  // A test that jumps to the end itself wrote no return: the `if` holds
  // what the function ends with.
  EXPECT_TRUE(Has("wrap", "    if (rdi == 0) {\n        g();\n    }\n}"))
      << Text;
  // Nor did one that only runs on into a block that runs on into the end.
  EXPECT_TRUE(Has("fallen", "    if (rdi != 0) {\n        g();\n    }\n}"))
      << Text;
  // Nor is a block the code before it runs into a return of one way.
  EXPECT_TRUE(Has("joined", "    if (rdi != 0) {\n        g();\n    }\n}"))
      << Text;
  // The way out of a loop the function ends with is as much a `break;`.
  EXPECT_TRUE(Has("looped", "if ((uint32_t)rbx == 3) break;")) << Text;
  EXPECT_FALSE(Has("looped", "return")) << Text;
  // A block that gives a register a value does something, read or not.
  EXPECT_TRUE(Has("dead", "    if (rdi == 0) {\n        g();\n    }\n}"))
      << Text;
  // And a block the code before it runs into, inside another `if`, is
  // where that code and the test before it join.
  EXPECT_TRUE(Has("inarm", "    if (rsi != 0) {\n        if (rdi != 0) {\n"
                           "            g();\n        }\n    }\n}"))
      << Text;
  EXPECT_FALSE(Has("inarm", "return")) << Text;
}

// A register save whose slot an atomic operation touches, and one whose
// slot a frame pointer points at, at 0x401000:
//
//   fenced: push %rbx; lock addl $0, (%rsp); pop %rbx; ret
//   framed: push %rbp; mov %rsp, %rbp; sub $16, %rsp; movslq %edi, %rdi;
//           lea -16(%rbp,%rdi,8), %rdi; call g; leave; ret
//   g:      mov %rdi, %rax; ret
constexpr uint8_t SaveSlotCode[] = {
    0x53, 0xf0, 0x83, 0x04, 0x24, 0x00, 0x5b, 0xc3, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x83, 0xec, 0x10, 0x48, 0x63, 0xff, 0x48, 0x8d, 0x7c, 0xfd, 0xf0,
    0xe8, 0x02, 0x00, 0x00, 0x00, 0xc9, 0xc3, 0x48, 0x89, 0xf8, 0xc3,
};

TEST(FastDecompile, KeepsASaveWhoseSlotsOwnAddressIsAValue) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SaveSlotCode), std::end(SaveSlotCode));
  const std::string Text = fasttest::decompile(
      Image, {{0x401000, "fenced"}, {0x401008, "framed"}, {0x40101f, "g"}});
  EXPECT_NE(Text.find("3 functions, 0 left out"), std::string::npos) << Text;
  // The atomic operation reads the slot: the save is part of the text.
  const std::string Fenced = functionText(Text, "fenced");
  EXPECT_NE(Fenced.find("local_8 = rbx;\n"
                        "    __atomic_add((uint32_t *)&local_8, 0);"),
            std::string::npos)
      << Text;
  // A base and a variable index point at neither: the slot the frame
  // pointer points at still only saves rbp.
  const std::string Framed = functionText(Text, "framed");
  EXPECT_EQ(Framed.find("local_8 = rbp;"), std::string::npos) << Text;
  EXPECT_NE(
      Framed.find("g((uint64_t)&var_s0 + (uint64_t)(int32_t)rdi * 8 - 0x10)"),
      std::string::npos)
      << Text;
}

// A save whose slot the function also reads as a value is part of the text,
// whatever is read of that slot and of others after it:
//
//   first:   push %rbx; push %r12; test %edi, %edi; je 1f; call nothing;
//            1: mov 8(%rsp), %rax; add $1, %rax; mov %rax, (%rsi);
//            pop %r12; pop %rbx; ret
//   second:  as first, with mov (%rsp), %rax
//   nothing: ret
TEST(FastDecompile, KeepsASaveWhoseSlotIsReadAsAValueBeforeTheRestore) {
  constexpr uint8_t Code[] = {
      0x53, 0x41, 0x54, 0x85, 0xff, 0x74, 0x05, 0xe8, 0x34, 0x00, 0x00,
      0x00, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x83, 0xc0, 0x01, 0x48,
      0x89, 0x06, 0x41, 0x5c, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x53,
      0x41, 0x54, 0x85, 0xff, 0x74, 0x05, 0xe8, 0x14, 0x00, 0x00, 0x00,
      0x48, 0x8b, 0x04, 0x24, 0x48, 0x83, 0xc0, 0x01, 0x48, 0x89, 0x06,
      0x41, 0x5c, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3,
  };
  const std::string Text = fasttest::decompile(
      sysvCaller(Code, "puts"),
      {{0x401000, "first"}, {0x401020, "second"}, {0x401040, "nothing"}});
  const std::string First = functionText(Text, "first");
  EXPECT_NE(First.find("local_8 = rbx;"), std::string::npos) << Text;
  EXPECT_EQ(First.find("= r12;"), std::string::npos) << Text;
  const std::string Second = functionText(Text, "second");
  EXPECT_NE(Second.find("local_10 = r12;"), std::string::npos) << Text;
  EXPECT_EQ(Second.find("= rbx;"), std::string::npos) << Text;
}

// The slot of a pushed register is hidden only if no access overlaps it,
// other than its own restore. Test both ends and a shorter read at the
// same offset, as well as adjacent reads and an ordinary restore.
TEST(FastDecompile, DistinguishesAdjacentAndOverlappingRegisterSaves) {
  const auto ShowsSave = [&](uint8_t Displacement, bool Narrow) {
    std::vector<uint8_t> Code{0x53}; // push rbx
    if (!Narrow)
      Code.push_back(0x48);
    Code.insert(Code.end(),
                {0x8b, 0x44, 0x24, Displacement, // mov (e)ax, [rsp+off]
                 0x5b, 0xc3});                   // pop rbx; ret
    const auto Text = fasttest::decompile(sysvCaller(Code, "puts"),
                                          {{0x401000, "read_frame"}});
    EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
    return Text.find("= rbx;") != std::string::npos;
  };
  EXPECT_FALSE(ShowsSave(0xf8, false));
  EXPECT_TRUE(ShowsSave(0xf9, false));
  EXPECT_TRUE(ShowsSave(0, true));
  EXPECT_TRUE(ShowsSave(7, false));
  EXPECT_FALSE(ShowsSave(8, false));
}

// A slot below the entry stack pointer can extend into bytes above it,
// though the text only groups slots below the pointer into local arrays.
TEST(FastDecompile, SeesAnOverlapAcrossTheEntryStackPointer) {
  constexpr uint8_t Code[] = {
      0x48, 0x89, 0x5c, 0x24, 0xf9, // mov [rsp-7], rbx
      0x8b, 0x04, 0x24,             // mov eax, [rsp]
      0xc3,                         // ret
  };
  const auto Text =
      fasttest::decompile(sysvCaller(Code, "puts"), {{0x401000, "f"}});
  EXPECT_NE(Text.find("local_7 = rbx;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return return_address;"), std::string::npos) << Text;
}

/// BoundSlotCode, where \p Record starts the slot, in memory of \p Flags, at
/// \p Held.
std::string decompileSlot(RelocationEntry Record, va_t Held = 0x401000,
                          SegmentFlags Flags = SegmentFlags::Readable) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(BoundSlotCode), std::end(BoundSlotCode));
  uint8_t Slot[8];
  llvm::support::endian::write64le(Slot, Held);
  fasttest::mapBytes(Image, ".got", 0x402000, Flags, std::begin(Slot),
                     std::end(Slot));
  Record.Address = 0x402000;
  Image.Relocations.push_back(std::move(Record));
  return fasttest::decompile(Image, {{0x401000, "own"},
                                     {0x401010, "listed"},
                                     {0x401030, "tail"},
                                     {0x401040, "pointer"}});
}

std::string decompileBoundSlot() {
  ELFRelocationSymbol Own;
  Own.SectionIndex = 1;
  Own.Binding = llvm::ELF::STB_GLOBAL;
  Own.Type = llvm::ELF::STT_FUNC;
  Own.Value = 0x401000;
  Own.Name = "own";
  RelocationEntry Binding;
  Binding.Type = llvm::ELF::R_X86_64_GLOB_DAT;
  Binding.HasExplicitAddend = true;
  Binding.SymbolName = "own";
  Binding.ELF = ELFRelocationProvenance{};
  Binding.ELF->Symbol = Own;
  return decompileSlot(std::move(Binding));
}

// A jump or a load through the slot is of own by its name: another module
// may define the name first, so the slot is not read as own's address, and
// what the route knows of own tells what a jump to it passes.
TEST(FastDecompile, CallsThroughASlotBoundToAnOwnFunctionByItsName) {
  const std::string Text = decompileBoundSlot();
  EXPECT_NE(Text.find("4 functions, 0 left out"), std::string::npos) << Text;
  EXPECT_NE(functionText(Text, "listed").find("return own(rdi);"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "tail").find("return own(rdi);"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "pointer").find("return &own;"),
            std::string::npos)
      << Text;
}

// A slot whose record names no symbol holds the image's own address, for good
// where nothing may write it later. A jump through it goes to the function
// listed there, though nothing else of the image may name that. A slot the
// program can change, or one that holds the address of no function, says no
// such thing.
TEST(FastDecompile, JumpsThroughASlotToTheFunctionItHoldsForGood) {
  RelocationEntry Relative;
  Relative.Type = llvm::ELF::R_X86_64_RELATIVE;
  Relative.HasExplicitAddend = true;
  Relative.Addend = 0x401000;
  const std::string Text = decompileSlot(Relative);
  EXPECT_NE(Text.find("4 functions, 0 left out"), std::string::npos) << Text;
  for (const char *Name : {"listed", "tail"})
    EXPECT_NE(functionText(Text, Name).find("return own(rdi);"),
              std::string::npos)
        << Text;

  const std::string Writable = decompileSlot(
      Relative, 0x401000, SegmentFlags::Readable | SegmentFlags::Writable);
  EXPECT_NE(functionText(Writable, "listed").find("return (*g_402000)("),
            std::string::npos)
      << Writable;

  Relative.Addend = 0x401002;
  const std::string Inside = decompileSlot(Relative, 0x401002);
  EXPECT_NE(Inside.find("4 functions, 2 left out"), std::string::npos)
      << Inside;
}

// A function that keeps the callback it is passed in rbx across a loop and
// a chain of branches, and jumps to it once its frame is given back, at
// 0x401000:
//
//   push %rbx; mov %rsi, %rbx; test %edi, %edi; je 2f;
//   1: dec %edi; jne 1b;
//   2: test %edx, %edx; je 3f; inc %edx;
//   3: test %ecx, %ecx; je 4f; inc %ecx;
//   4: mov %rbx, %rax; pop %rbx; jmp *%rax
constexpr uint8_t CallbackTailCode[] = {
    0x53, 0x48, 0x89, 0xf3, 0x85, 0xff, 0x74, 0x04, 0xff, 0xcf,
    0x75, 0xfc, 0x85, 0xd2, 0x74, 0x02, 0xff, 0xc2, 0x85, 0xc9,
    0x74, 0x02, 0xff, 0xc1, 0x48, 0x89, 0xd8, 0x5b, 0xff, 0xe0,
};

TEST(FastDecompile, JumpsToACallbackItKeptAcrossALoop) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(CallbackTailCode), std::end(CallbackTailCode));
  const std::string Text = fasttest::decompile(Image, {{0x401000, "calltail"}});
  // rbx holds what the function was passed in rsi on the way in, and the
  // loop brings back what it is entered with: the jump goes to the callback.
  EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
  EXPECT_NE(Text.find("rbx = rsi;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return (*rbx)(); // jumps there"), std::string::npos)
      << Text;
}

// A byte stored at a computed place in a frame slot of four bytes, and the
// slot's address rounded down, at 0x401000:
//
//   sub $24, %rsp; movl $0, 8(%rsp); movslq %edi, %rdi;
//   mov %sil, 8(%rsp,%rdi); lea 8(%rsp), %rax; and $-16, %rax;
//   mov %rax, (%rdx); mov 8(%rsp), %eax; add $24, %rsp; ret
constexpr uint8_t FrameBytesCode[] = {
    0x48, 0x83, 0xec, 0x18, 0xc7, 0x44, 0x24, 0x08, 0x00, 0x00, 0x00,
    0x00, 0x48, 0x63, 0xff, 0x40, 0x88, 0x74, 0x3c, 0x08, 0x48, 0x8d,
    0x44, 0x24, 0x08, 0x48, 0x83, 0xe0, 0xf0, 0x48, 0x89, 0x02, 0x8b,
    0x44, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x18, 0xc3,
};

TEST(FastDecompile, ComputesOnAFrameAddressAsTheMachineDoes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FrameBytesCode), std::end(FrameBytesCode));
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "framebytes"}});
  // The machine computes on the address as a number: C would move a
  // pointer to a slot of four bytes by fours, and takes no bits of one.
  EXPECT_NE(Text.find("*(uint8_t *)((uint64_t)&local_18 + (int32_t)rdi + "
                      "8) = rsi;"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("*(uint64_t *)rdx = (uint64_t)&local_10 & "
                      "0xfffffffffffffff0;"),
            std::string::npos)
      << Text;
}

TEST(FastDecompile, RefusesWhatItDoesNotRead) {
  // Bytecode is not machine code the route reads.
  BinaryImage Other = fixtureImage();
  Other.Arch = Arch::Unknown;
  EXPECT_EQ(fast::fastDecompileRefusal(Other),
            std::optional<std::string>(
                "fast decompile needs a recognized processor"));
  BinaryImage Object = fixtureImage();
  Object.IsRelocatable = true;
  const std::string ObjectText =
      fasttest::decompile(Object, {{AddOne, "add_one"}});
  EXPECT_NE(ObjectText.find("return "), std::string::npos) << ObjectText;
  // A relocation still awaiting the linker must not become a numeric operand.
  Object.UnappliedCodeRelocations.emplace(AddOne, 1);
  const std::string Unresolved =
      fasttest::decompile(Object, {{AddOne, "add_one"}});
  EXPECT_NE(Unresolved.find("unresolved relocation"), std::string::npos)
      << Unresolved;
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure = fast::fastDecompile(Other, fixtureFunctions(), OS);
  EXPECT_TRUE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  EXPECT_TRUE(Text.empty());
}

TEST(FastDecompile, AnObjectsUndefinedFunctionsAreImportsWithoutABody) {
  // An object file as the loader lays it out: its text at 0, and a slot of
  // no bytes for each undefined function, which its calls reach directly.
  //   tail_len:     jmp strlen
  //   called_twice: push rbx; mov rbx, rdi; call puts; mov rdi, rbx;
  //                 call puts; inc eax; pop rbx; ret
  //   pointer_to:   lea rax, [rip + strlen]; ret
  constexpr va_t Strlen = 0x100, Puts = 0x108;
  const uint8_t Code[] = {
      0xe9, 0xfb, 0x00, 0x00, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0xef, 0x00, 0x00,
      0x00, 0x48, 0x89, 0xdf, 0xe8, 0xe7, 0x00, 0x00, 0x00, 0xff, 0xc0, 0x5b,
      0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0x48, 0x8d, 0x05, 0xc9, 0x00, 0x00, 0x00, 0xc3};
  const uint8_t Slots[16] = {};
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.IsRelocatable = true;
  fasttest::mapBytes(Image, ".text", 0,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, "extern", Strlen,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "strlen", Strlen);
  fasttest::bindImport(Image, "puts", Puts);
  Image.ObjectExternFunctionEntries = {Strlen, Puts};
  // The session lists the undefined functions with the others.
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {0, "tail_len"},
      {0x10, "called_twice"},
      {0x30, "pointer_to"},
      {Strlen, "strlen"},
      {Puts, "puts"}};
  const std::string Text = fasttest::decompile(Image, Functions);
  // A call or a jump to one is a call of the import, whose prototype the
  // route knows; no body of one is written or left out.
  EXPECT_NE(Text.find("3 functions, 0 left out"), std::string::npos) << Text;
  EXPECT_NE(Text.find("uint64_t tail_len(uint8_t *rdi)\n{\n    return "
                      "strlen(rdi); // jumps there\n}"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("    puts(rdi);\n    return (uint32_t)puts(rdi) + 1;"),
            std::string::npos)
      << Text;
  // Its address is the function's, not a slot that holds it.
  EXPECT_NE(Text.find("return &strlen;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("left out:"), std::string::npos) << Text;
  // Read alone, one has no body to read.
  fast::FastDecompileOutput Output;
  llvm::Error Declared =
      fast::fastDecompileFunction(Image, Functions, Strlen, Output);
  ASSERT_TRUE(static_cast<bool>(Declared));
  EXPECT_EQ(llvm::toString(std::move(Declared)),
            "the object file declares the function at 0x100 and does not "
            "define it: it has no body to read");
  const auto CheckView = [&] {
    const fast::FastViewReader Reader(Image, Functions);
    auto Page = Reader.read(Strlen);
    ASSERT_FALSE(bool(Page));
    auto Error = fast::fastDecompileFunction(Image, Functions, Strlen, Output);
    ASSERT_TRUE(bool(Error));
    EXPECT_EQ(llvm::toString(Page.takeError()),
              llvm::toString(std::move(Error)));
  };
  CheckView();
  // A module whose system relocates it as it loads it has such a slot for
  // each function it imports.
  Image.IsRelocatable = false;
  CheckView();
  EXPECT_EQ(fasttest::decompile(Image, Functions), Text);
  llvm::Error Imported =
      fast::fastDecompileFunction(Image, Functions, Strlen, Output);
  ASSERT_TRUE(static_cast<bool>(Imported));
  EXPECT_EQ(llvm::toString(std::move(Imported)),
            "the module imports the function at 0x100 and does not define it: "
            "it has no body to read");
}

TEST(FastDecompile, UsesThePlatformOfMappedX64Code) {
  BinaryImage Image = fixtureImage();
  Image.Format = BinaryFormat::Raw;
  for (BinaryFormat Platform :
       {BinaryFormat::MachO, BinaryFormat::ELF, BinaryFormat::COFF}) {
    Image.ConventionFormat = Platform;
    // add_one reads RDI. It is an incoming argument on Darwin and System V,
    // and a preserved register outside the Windows argument bank.
    const std::string Text = fasttest::decompile(Image, {{AddOne, "add_one"}});
    EXPECT_NE(Text.find(Platform == BinaryFormat::COFF
                            ? "add_one()"
                            : "add_one(uint32_t rdi)"),
              std::string::npos)
        << Text;
  }
  fasttest::setFormat(Image, BinaryFormat::MachO);
  const std::string Text = fasttest::decompile(Image, {{AddOne, "add_one"}});
  EXPECT_NE(Text.find("return rdi + 1;"), std::string::npos) << Text;
}

TEST(FastDecompile, PE64FollowsAnInteriorCodeAddressWithALiveFrame) {
  // push rcx; lea rax, [rip+3]; jmp rax; int3; pop rax; add eax, 7; ret
  uint8_t Code[] = {0x51, 0x48, 0x8d, 0x05, 3,    0,    0, 0,
                    0xff, 0xe0, 0xcc, 0x58, 0x83, 0xc0, 7, 0xc3};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    return fasttest::decompile(Image, {{Image.Entry, "forward"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("0 left out"), std::string::npos) << Text;
  EXPECT_NE(Text.find("+ 7"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("switch ("), std::string::npos) << Text;
  Code[4] = 0x70;
  EXPECT_NE(Render().find("is left out:"), std::string::npos);
}

TEST(FastDecompile, PE64BoundsASignExtendedMaskedIndex) {
  // and ecx, 1; movsxd rcx, ecx; lea rdx, [table]; jmp [rdx+rcx*8]
  uint8_t Code[] = {0x83, 0xe1, 1,    0x48, 0x63, 0xc9, 0x48, 0x8d, 0x15, 0xf3,
                    0x0f, 0,    0,    0xff, 0x24, 0xca, 0xb8, 10,   0,    0,
                    0,    0xc3, 0xb8, 20,   0,    0,    0,    0xc3};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    const va_t Table = Image.Base + 0x2000;
    uint8_t Slots[16];
    writeLE<uint64_t>(Slots, Image.Entry + 16);
    writeLE<uint64_t>(Slots + 8, Image.Entry + 22);
    fasttest::mapBytes(Image, ".rdata", Table, SegmentFlags::Readable,
                       std::begin(Slots), std::end(Slots));
    Image.CodePtrRelocSlots = {Table, Table + 8};
    for (va_t Slot : Image.CodePtrRelocSlots)
      Image.BaseRelocations.push_back(
          {Slot, llvm::COFF::IMAGE_REL_BASED_DIR64});
    return fasttest::decompile(Image, {{Image.Entry, "pick"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 2:"), std::string::npos) << Text;
  Code[2] = 0x81;
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64DoesNotRenumberCasesAcrossAnExcludedHole) {
  // cmp ecx,1; je done; cmp ecx,2; ja done; movsxd rax,ecx
  // lea rdx,[image]; mov eax,[rdx+rax*4+0x2000]; add rax,rdx; jmp rax
  uint8_t Code[] = {0x83, 0xf9, 1,    0x74, 0x27, 0x83, 0xf9, 2,    0x77, 0x22,
                    0x48, 0x63, 0xc1, 0x48, 0x8d, 0x15, 0xec, 0xef, 0xff, 0xff,
                    0x8b, 0x84, 0x82, 0,    0x20, 0,    0,    0x48, 0x01, 0xd0,
                    0xff, 0xe0, 0xb8, 10,   0,    0,    0,    0xc3, 0xb8, 20,
                    0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  uint8_t Slots[] = {0x20, 0x10, 0, 0, 0, 0, 0, 0, 0x26, 0x10, 0, 0};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "sparse"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 2:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return 0x14;"), std::string::npos) << Text;
  Code[1] = 0xfa; // A comparison of edx excludes no value of ecx.
  EXPECT_NE(Render().find("which is not code"), std::string::npos);
  // Let the first edge bypass the bound entirely. It must retain the
  // runtime transfer, even once the unreachable hole is repaired.
  Code[4] = 5;
  EXPECT_NE(Render().find("which is not code"), std::string::npos);
  Slots[4] = 0x20;
  Slots[5] = 0x10;
  const std::string Open = Render();
  EXPECT_NE(Open.find("case 1:"), std::string::npos) << Open;
  EXPECT_NE(Open.find("default:"), std::string::npos) << Open;
  EXPECT_NE(Open.find("runtime target, not followed"), std::string::npos)
      << Open;
  Code[6] = 0xfa; // No path bounds the index any more.
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
}

TEST(FastDecompile, PE64FollowsGuardedEntriesThroughTwoTables) {
  // One path skips the check of ecx. The other selects bytes 2 and 3,
  // which pick the second and first targets in that order.
  // cmp edx,0; je table; cmp ecx,1; ja done
  // table: lea eax,[rcx+2]; lea rdx,[image]; movzx eax,[rdx+rax+0x2010]
  // mov ecx,[rdx+rax*4+0x2000]; add rcx,rdx; jmp rcx
  uint8_t Code[] = {0x83, 0xfa, 0,    0x74, 5,    0x83, 0xf9, 1,    0x77, 0x2a,
                    0x8d, 0x41, 2,    0x48, 0x8d, 0x15, 0xec, 0xef, 0xff, 0xff,
                    0x0f, 0xb6, 0x84, 2,    0x10, 0x20, 0,    0,    0x8b, 0x8c,
                    0x82, 0,    0x20, 0,    0,    0x48, 1,    0xd1, 0xff, 0xe1,
                    0xb8, 10,   0,    0,    0,    0xc3, 0xb8, 20,   0,    0,
                    0,    0xc3, 0x31, 0xc0, 0xc3};
  uint8_t Slots[] = {0x28, 0x10, 0, 0, 0x2e, 0x10, 0,    0,    0, 0,
                     0,    0,    0, 0, 0,    0,    0xff, 0xff, 1, 0};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "pick"}});
  };
  const std::string Open = Render();
  EXPECT_NE(Open.find("case 2:"), std::string::npos) << Open;
  EXPECT_NE(Open.find("case 3:"), std::string::npos) << Open;
  EXPECT_EQ(Open.find("case 1:"), std::string::npos) << Open;
  EXPECT_NE(Open.find("default:"), std::string::npos) << Open;
  EXPECT_NE(Open.find("runtime target, not followed"), std::string::npos)
      << Open;

  Slots[18] = 0xff; // The second lookup leaves the read-only section.
  EXPECT_NE(Render().find("not in memory that is read-only"),
            std::string::npos);
  Slots[18] = 1;
  Code[4] = 0x2f; // The only path to the table now passes the check.
  const std::string Closed = Render();
  // The two tests that guard the table are one condition: the second only
  // tests, and fails to where the first fails. Where they both lead when
  // it fails is that arm of the `if`, and the table follows it.
  EXPECT_NE(Closed.find("if (rdx == 0 || rcx > 1) {\n"
                        "        return 0;\n    }\n"),
            std::string::npos)
      << Closed;
  EXPECT_NE(Closed.find("case 2:\n        return 0x14;"), std::string::npos)
      << Closed;
  EXPECT_NE(Closed.find("case 3:\n        return 0xa;"), std::string::npos)
      << Closed;
  EXPECT_EQ(Closed.find("runtime target"), std::string::npos) << Closed;
  Code[6] = 0xfa; // Testing edx leaves the byte index unbounded.
  const std::string Unknown = Render();
  EXPECT_NE(Unknown.find("no guard bounds"), std::string::npos) << Unknown;
  EXPECT_EQ(Unknown.find("case "), std::string::npos) << Unknown;
}

TEST(FastDecompile, PE64DispatchesByByteOffsetIntoCode) {
  // and ecx,1; shl ecx,2; lea rdx,[cases]; add rdx,rcx; jmp rdx
  uint8_t Code[] = {0x83, 0xe1, 1,    0xc1, 0xe1, 2,    0x48, 0x8d, 0x15,
                    5,    0,    0,    0,    0x48, 0x01, 0xca, 0xff, 0xe2,
                    0x31, 0xc0, 0xc3, 0x90, 0x6a, 7,    0x58, 0xc3};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    return fasttest::decompile(Image, {{Image.Entry, "by_offset"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 4:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 1:"), std::string::npos) << Text;
  Code[2] = 3; // Other displacements fall outside the executable mapping.
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64TwoEntriesAroundARexPrefixShareTheirSuccessor) {
  // test edx,edx; je narrow; rex.w; narrow: mov eax,ecx; add rax,1; ret
  uint8_t Code[] = {0x85, 0xd2, 0x74, 1,    0x48, 0x89,
                    0xc8, 0x48, 0x83, 0xc0, 1,    0xc3};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    return fasttest::decompile(Image, {{Image.Entry, "width"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("0 left out"), std::string::npos) << Text;
  EXPECT_NE(Text.find("uint32_t"), std::string::npos) << Text;
  EXPECT_NE(Text.find("+ 1"), std::string::npos) << Text;
  Code[4] = 0x66; // A non-REX overlap still has no supported listing.
  EXPECT_NE(Render().find("overlap"), std::string::npos);
}

TEST(FastDecompile, PE64BoundsARoundedUnsignedQuotient) {
  // cmp rcx,9; jae default; lea rax,[rcx+3]; and rax,-4; shr rax,2
  // The possible quotients are 0, 1 and 2.
  uint8_t Code[] = {0x48, 0x83, 0xf9, 9,    0x73, 0x31, 0x48, 0x8d, 0x41, 3,
                    0x48, 0x83, 0xe0, 0xfc, 0x48, 0xc1, 0xe8, 2,    0x48, 0x8d,
                    0x15, 0xe7, 0xef, 0xff, 0xff, 0x8b, 0x8c, 0x82, 0,    0x20,
                    0,    0,    0x48, 0x01, 0xd1, 0xff, 0xe1, 0xb8, 3,    0,
                    0,    0,    0xc3, 0xb8, 5,    0,    0,    0,    0xc3, 0xb8,
                    7,    0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  const auto Render = [&](llvm::ArrayRef<uint8_t> Body) {
    auto Image = win64Caller(Body, 1, "unused.dll", "unused");
    uint8_t Slots[12];
    const size_t Prefix = Body.size() - std::size(Code);
    for (unsigned I = 0; I != 3; ++I)
      writeLE<uint32_t>(Slots + 4 * I, 0x1025 + Prefix + 6 * I);
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "rounded"}});
  };
  const std::string Text = Render(Code);
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 2:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 3:"), std::string::npos) << Text;
  // Subtract before the test. Pulling the quotient back across that
  // edge folds the subtraction and the rounding bias into one offset.
  std::vector<uint8_t> Folded = {0x48, 0x83, 0xe9, 0x10};
  Folded.insert(Folded.end(), std::begin(Code), std::end(Code));
  Folded[25] -= 4; // Keep the image base fixed.
  const std::string Adjusted = Render(Folded);
  EXPECT_NE(Adjusted.find("case 2:"), std::string::npos) << Adjusted;
  Code[3] = 10; // Nine rounds up to a fourth entry, which is absent.
  EXPECT_NE(Render(Code).find("is left out:"), std::string::npos);
  Code[2] = 0xfa; // A bound on rdx proves nothing about rcx.
  EXPECT_NE(Render(Code).find("no guard bounds"), std::string::npos);
  Code[2] = 0xf9;
  Code[9] = 0xff; // Rounding starts with an addition that can wrap.
  EXPECT_NE(Render(Code).find("no guard bounds"), std::string::npos);
}

TEST(FastDecompile, PE64TestsAWidenedByteAfterAJoin) {
  // movzx eax,cl; loop: dec edx; jne loop; nop
  // check: cmp eax,1; ja done; lea rdx,[image]
  // mov ecx,[rdx+rax*4+0x2000]; add rcx,rdx; jmp rcx
  uint8_t Code[] = {0x0f, 0xb6, 0xc1, 0xff, 0xca, 0x75, 0xfc, 0x90, 0x83, 0xf8,
                    1,    0x77, 0x1f, 0x48, 0x8d, 0x15, 0xec, 0xef, 0xff, 0xff,
                    0x8b, 0x8c, 0x82, 0,    0x20, 0,    0,    0x48, 1,    0xd1,
                    0xff, 0xe1, 0xb8, 7,    0,    0,    0,    0xc3, 0xb8, 9,
                    0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  constexpr uint8_t Slots[] = {0x20, 0x10, 0, 0, 0x26, 0x10, 0, 0};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "pick"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 2:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Text;
  Code[9] = 0xfa; // A test of edx puts no bound on eax.
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
  Code[9] = 0xf8;
  Code[0] = 0x48;
  Code[1] = 0x89; // mov rax,rcx leaves the high half unchecked.
  Code[2] = 0xc8;
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);

  // Sign extension is safe only when the test excludes negative bytes.
  constexpr uint8_t Signed[] = {0x48, 0x0f, 0xbe, 0xc1, 0xff, 0xca, 0x75, 0xfc};
  std::copy(std::begin(Signed), std::end(Signed), Code);
  EXPECT_NE(Render().find("case 1:"), std::string::npos);
  Code[10] = 0xff; // cmp eax,-1 also admits negative values.
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
}

TEST(FastDecompile, PE64BoundsTheLowWordOfASignExtendedIndex) {
  // movsx rax,dl; cmp eax,1; ja default; lea rdx,[image]
  // mov ecx,[rdx+rax*4+0x2000]; add rcx,rdx; jmp rcx
  uint8_t Code[] = {0x48, 0x0f, 0xbe, 0xc2, 0x83, 0xf8, 1,    0x77, 0x1f,
                    0x48, 0x8d, 0x15, 0xf0, 0xef, 0xff, 0xff, 0x8b, 0x8c,
                    0x82, 0,    0x20, 0,    0,    0x48, 0x01, 0xd1, 0xff,
                    0xe1, 0xb8, 7,    0,    0,    0,    0xc3, 0xb8, 9,
                    0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  constexpr uint8_t Slots[] = {0x1c, 0x10, 0, 0, 0x22, 0x10, 0, 0};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "pick"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 2:"), std::string::npos) << Text;
  Code[3] = 0xc1; // movsx rax,cl; the guard still tests eax.
  EXPECT_NE(Render().find("case 1:"), std::string::npos);
  Code[5] = 0xfa; // cmp edx,1 checks another value.
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
  Code[5] = 0xf8;
  Code[1] = 0x89; // mov rax,rdx; nop leaves arbitrary high bits.
  Code[2] = 0xd0;
  Code[3] = 0x90;
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
}

TEST(FastDecompile, PE64ShowsIndexedDispatchWithoutAPrototype) {
  // mov r8,[rcx+rdx*8]; jmp qword ptr [r8+16]
  constexpr uint8_t Dispatch[] = {0x4c, 0x8b, 0x04, 0xd1,
                                  0x41, 0xff, 0x60, 0x10};
  const auto Render = [](llvm::ArrayRef<uint8_t> Code) {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    return fasttest::decompile(Image, {{Image.Entry, "dispatch"}});
  };
  const std::string Text = Render(Dispatch);
  EXPECT_NE(Text.find("goto *"), std::string::npos) << Text;
  EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;

  // A scaled final slot is still an unbounded jump table. Neither a
  // guessed tail call nor an invented case can replace its missing guard.
  constexpr uint8_t Table[] = {0x4c, 0x8b, 0x01, 0x41, 0xff, 0x24, 0xd0};
  expectOpenJump(Render(Table));
  constexpr uint8_t WithFrame[] = {0x50, 0x4c, 0x8b, 0x04, 0xd1,
                                   0x41, 0xff, 0x60, 0x10};
  EXPECT_NE(Render(WithFrame).find("frame is still in place"),
            std::string::npos);
}

TEST(FastDecompile, PE64HonorsLoaderOwnedDispatchSlots) {
  constexpr uint8_t Code[] = {0xff, 0x25, 0xfa, 0x0f, 0, 0};
  constexpr uint8_t Slot[8] = {};
  auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const va_t At = Image.Base + 0x2000;
  fasttest::mapBytes(Image, ".rdata", At, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  const auto Render = [&] {
    return fasttest::decompile(Image, {{Image.Entry, "forward"}});
  };
  EXPECT_NE(Render().find("is left out:"), std::string::npos);
  Image.RuntimeCallablePointerSlots.push_back(
      {At, RuntimeCallablePointerSlotKind::GuardCFDispatch});
  const std::string Text = Render();
  EXPECT_NE(Text.find("forward()"), std::string::npos) << Text;
  EXPECT_NE(Text.find("Prototype unknown"), std::string::npos) << Text;
  EXPECT_NE(Text.find("goto *g_402000"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;
}

// x64 code compiled for Control Flow Guard goes through a dispatcher the
// system supplies, which jumps to the address in RAX: the text shows the
// call of that address, and names a function it is. Code that only jumps to
// the dispatcher hands on what its own caller asked for.
//
//   calls: subq $0x28, %rsp; movq (%rcx), %rax; movl $5, %edx; call *slot;
//          addq $0x28, %rsp; ret
//   jumps: movq (%rcx), %rax; movq 8(%rax), %rax; rex.w jmp *slot
//   known: leaq calls(%rip), %rax; jmp *slot
//   hands: jmp *slot
TEST(FastDecompile, PE64TransfersThroughADispatcherGoWhereItsRegisterSays) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x01, 0xba, 0x05, 0x00, 0x00, 0x00,
      0xff, 0x15, 0xee, 0x0f, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x01, 0x48,
      0x8b, 0x40, 0x08, 0x48, 0xff, 0x25, 0xd2, 0x0f, 0x00, 0x00, 0xcc, 0xcc,
      0x48, 0x8d, 0x05, 0xc9, 0xff, 0xff, 0xff, 0xff, 0x25, 0xc3, 0x0f, 0x00,
      0x00, 0xcc, 0xcc, 0xcc, 0xff, 0x25, 0xba, 0x0f, 0x00, 0x00,
  };
  for (const auto Kind : {RuntimeCallablePointerSlotKind::GuardCFDispatch,
                          RuntimeCallablePointerSlotKind::GuardXFGDispatch}) {
    constexpr uint8_t Slot[8] = {};
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    const va_t At = Image.Base + 0x2000;
    fasttest::mapBytes(Image, ".rdata", At, SegmentFlags::Readable,
                       std::begin(Slot), std::end(Slot));
    Image.RuntimeCallablePointerSlots.push_back({At, Kind});
    const std::string Text =
        fasttest::decompile(Image, {{Image.Entry, "calls"},
                                    {Image.Entry + 0x20, "jumps"},
                                    {Image.Entry + 0x30, "known"},
                                    {Image.Entry + 0x40, "hands"}});
    EXPECT_NE(
        functionText(Text, "calls").find("return (**(uint64_t *)rcx)(rcx, 5);"),
        std::string::npos)
        << Text;
    EXPECT_NE(functionText(Text, "jumps")
                  .find("return (**(uint64_t *)(*(uint64_t *)rcx + 8))(rcx);"),
              std::string::npos)
        << Text;
    EXPECT_NE(functionText(Text, "known").find("return calls("),
              std::string::npos)
        << Text;
    EXPECT_NE(functionText(Text, "hands").find("runtime target, not followed"),
              std::string::npos)
        << Text;
  }
}

// A function whose heading takes no register, since callers were given no
// prototype for it, shows what it was entered with in the registers it
// reads: nothing declares one of them narrower, so each read of its low
// bytes says so.
TEST(FastDecompile, ARegisterNoHeadingTakesKeepsItsWidth) {
  // mov [rdx], ecx; jmp [slot]
  constexpr uint8_t Code[] = {0x89, 0x0a, 0xff, 0x25, 0xf8, 0x0f, 0, 0};
  constexpr uint8_t Slot[8] = {};
  auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const va_t At = Image.Base + 0x2000;
  fasttest::mapBytes(Image, ".rdata", At, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  Image.RuntimeCallablePointerSlots.push_back(
      {At, RuntimeCallablePointerSlotKind::GuardCFDispatch});
  const std::string Text =
      fasttest::decompile(Image, {{Image.Entry, "forward"}});
  EXPECT_NE(Text.find("forward()"), std::string::npos) << Text;
  EXPECT_NE(Text.find("Prototype unknown"), std::string::npos) << Text;
  EXPECT_NE(Text.find("*(uint32_t *)rdx = (uint32_t)rcx;"), std::string::npos)
      << Text;
}

TEST(FastDecompile, PE64RuntimeExitsStillTrackRefinedCallArguments) {
  // The first pass cannot show that keep preserves rcx. Once it does,
  // read takes rcx, including at the call before the runtime transfer. Nor
  // can it show that read leaves rax as it was, so that the transfer goes
  // where the function's own caller asked for.
  constexpr uint8_t Code[] = {
      0xe8, 6, 0, 0, 0, 0xff, 0x25, 0xf5, 0x0f, 0, 0, // call read; jmp [slot]
      0xe8, 4, 0, 0, 0, 0x48, 0x89, 0x09, 0xc3, // read: call keep; mov [rcx],
                                                // rcx; ret
      0xc3};                                    // keep: ret
  auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  constexpr uint8_t Slot[8] = {};
  const va_t At = Image.Base + 0x2000;
  fasttest::mapBytes(Image, ".rdata", At, SegmentFlags::Readable,
                     std::begin(Slot), std::end(Slot));
  Image.RuntimeCallablePointerSlots.push_back(
      {At, RuntimeCallablePointerSlotKind::GuardCFDispatch});
  const std::string Text =
      fasttest::decompile(Image, {{Image.Entry, "forward"},
                                  {Image.Entry + 11, "read_value"},
                                  {Image.Entry + 20, "keep"}});
  EXPECT_NE(Text.find("read_value(void *rcx)"), std::string::npos) << Text;
  const std::string Forward = functionText(Text, "forward");
  EXPECT_NE(Forward.find("read_value(rcx)"), std::string::npos) << Text;
  EXPECT_NE(Forward.find("runtime target, not followed"), std::string::npos)
      << Text;
}

TEST(FastDecompile, PE64EarlierSwitchExcludesOnlyCasesItDiverts) {
  // The first switch sends 0 and 2 on to a second table indexed by the
  // same register. 1 returns early and its second entry is not code.
  static constexpr uint8_t Code[] = {
      0x83, 0xe1, 3,    0x48, 0x8d, 0x15, 0xf6, 0xef, 0xff, 0xff, 0x8b, 0x84,
      0x8a, 0,    0x20, 0,    0,    0x48, 1,    0xd0, 0xff, 0xe0, 0x83, 0xf9,
      2,    0x77, 0x1b, 0x48, 0x63, 0xc1, 0x8b, 0x84, 0x82, 0x10, 0x20, 0,
      0,    0x48, 1,    0xd0, 0xff, 0xe0, 0xb8, 10,   0,    0,    0,    0xc3,
      0xb8, 20,   0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  uint8_t Tables[] = {0x16, 0x10, 0, 0, 0x36, 0x10, 0, 0, 0x16, 0x10, 0, 0,
                      0x36, 0x10, 0, 0, 0x2a, 0x10, 0, 0, 0,    0,    0, 0,
                      0x30, 0x10, 0, 0};
  const auto Render = [&Tables] {
    auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Tables),
                       std::end(Tables));
    return fasttest::decompile(Image, {{Image.Entry, "nested"}});
  };
  const std::string Text = Render();
  ASSERT_NE(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 1:", Text.find("case 1:") + 1), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return 0x14;"), std::string::npos) << Text;
  Tables[4] = 0x16;
  EXPECT_NE(Render().find("which is not code"), std::string::npos);
}

TEST(FastDecompile, PE64RetainsTheRuntimeExitBeyondKnownCodeOffsets) {
  // The direct branch reaches done. The computed one subtracts rcx*4
  // from done. There is exactly one complete stride after the jump.
  constexpr uint8_t Code[] = {0x48, 0x83, 0xec, 8,    0x48, 0x83, 0xf9, 1,
                              0x76, 0x17, 0x48, 0xc1, 0xe1, 2,    0x48, 0x8d,
                              5,    0x0c, 0,    0,    0,    0x48, 0x29, 0xc8,
                              0xff, 0xe0, 0xcc, 0xcc, 0xcc, 0x83, 0xc2, 4,
                              0x90, 0x89, 0xd0, 0x48, 0x83, 0xc4, 8,    0xc3};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const std::string Text = fasttest::decompile(Image, {{Image.Entry, "run"}});
  EXPECT_NE(Text.find("case 4:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 8:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("default:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("goto *"), std::string::npos) << Text;
  EXPECT_NE(Text.find("runtime target, not followed"), std::string::npos)
      << Text;
}

TEST(FastDecompile, PE64PreservesAContextTransferWithoutInventingACall) {
  // mov rdx,[rcx+8]; mov rsp,[rcx]; jmp rdx
  constexpr uint8_t Code[] = {0x48, 0x8b, 0x51, 8,   0x48,
                              0x8b, 0x21, 0xff, 0xe2};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const std::string Text =
      fasttest::decompile(Image, {{Image.Entry, "resume"}});
  EXPECT_NE(Text.find("resume()"), std::string::npos) << Text;
  EXPECT_NE(Text.find("Prototype unknown"), std::string::npos) << Text;
  EXPECT_NE(Text.find("rsp = "), std::string::npos) << Text;
  EXPECT_NE(Text.find("rcx + 8"), std::string::npos) << Text;
  EXPECT_NE(Text.find("goto *"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;
}

TEST(FastDecompile, SharedScalarOccurrencesKeepTheirOwnAddressesAndLiveness) {
  // CMP feeds SETB (carry) and SETL (sign and overflow) through the
  // same MOV. Earlier comparisons have no live flags. Compare all
  // three contexts with a walk that has no shared operations.
  constexpr uint8_t Code[] = {0x83, 0xf9, 7,    0x83, 0xf9, 7,    0x83, 0xf9,
                              7,    0x83, 0xf9, 7,    0x89, 0xca, 0x0f, 0x92,
                              0xc0, 0x83, 0xf9, 7,    0x89, 0xca, 0x0f, 0x9c,
                              0xc2, 0x08, 0xd0, 0x0f, 0xb6, 0xc0, 0xc3};
  const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
  const ExecutableCodeOwnerIndex Owners(Image);
  const libc::NoReturnTargetIndex NoReturn(Image);
  const va_t Entries[] = {Image.Entry};
  fast::ExploredFunction A, B;
  {
    fast::X64Templates::Table Table;
    fast::FunctionExplorer Reader(Image, Entries, Owners, NoReturn);
    Reader.shareTemplates(Table);
    Reader.explore(Image.Entry, A);
    ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
    Reader.explore(Image.Entry, A);
  }
  fast::FunctionExplorer Plain(Image, Entries, Owners, NoReturn);
  size_t Budget = std::size(Code);
  Plain.setReadBudget(&Budget, nullptr);
  Plain.explore(Image.Entry, B);
  ASSERT_TRUE(A.Refusal.empty()) << A.Refusal;
  ASSERT_TRUE(B.Refusal.empty()) << B.Refusal;
  ASSERT_EQ(A.Instructions.size(), 12u);
  ASSERT_EQ(A.Instructions.size(), B.Instructions.size());
  EXPECT_EQ(A.Ops.size(), B.Ops.size());
  const auto &First = A.Instructions[1], &Last = A.Instructions[3];
  ASSERT_NE(First.Template, 0u);
  EXPECT_EQ(Last.Template, First.Template);
  ASSERT_EQ(A.Instructions[2].Template, First.Template);
  ASSERT_EQ(A.Instructions[6].Template, First.Template);
  ASSERT_NE(A.Instructions[4].Template, 0u);
  EXPECT_EQ(A.Instructions[4].Template, A.Instructions[7].Template);
  ASSERT_EQ(First.Count, A.Ops[First].size());
  const auto Registers = fast::registerModel(Image);
  fast::FunctionGraph Graph;
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  fast::BlockEvaluator Evaluator(Registers, Values);
  std::string Why;
  Graph.build(B, {});
  ASSERT_TRUE(Evaluator.evaluate(B, Graph, nullptr, Body, Why)) << Why;
  const uint64_t ExpectedSeen = Evaluator.seenOperations();
  const uint64_t ExpectedWrites = Evaluator.ownWrites();
  Graph.build(A, {});
  const auto ExpectedValues = Values.size();
  for (unsigned Round = 0; Round < 2; ++Round) {
    fast::BlockEvaluator Worker(Registers, Values);
    Worker.shareLiveness(*A.Ops.templates(), Registers);
    ASSERT_TRUE(Worker.evaluate(A, Graph, nullptr, Body, Why)) << Why;
    EXPECT_EQ(Worker.seenOperations(), ExpectedSeen);
    EXPECT_EQ(Worker.ownWrites(), ExpectedWrites);
    EXPECT_EQ(Values.size(), ExpectedValues);
  }
  EXPECT_EQ(A.Ops[First].data(), A.Ops[Last].data());
  EXPECT_NE(A.Ops.offset(First), A.Ops.offset(Last));
  std::vector<bool> Seen(A.Ops.size());
  for (size_t I = 0; I < A.Instructions.size(); ++I) {
    const auto &Insn = A.Instructions[I];
    const auto Actual = A.Ops[Insn];
    const auto Expected = B.Ops[B.Instructions[I]];
    ASSERT_EQ(Actual.size(), Expected.size());
    for (size_t K = 0; K < Actual.size(); ++K) {
      const size_t At = A.Ops.offset(Insn) + K;
      ASSERT_LT(At, Seen.size());
      EXPECT_FALSE(Seen[At]);
      Seen[At] = true;
      EXPECT_EQ(A.Ops.expand(Insn, Actual[K]),
                B.Ops.expand(B.Instructions[I], Expected[K]));
    }
  }
}

TEST(FastDecompile, PE64KeepsAFarJumpInAssemblyAtItsInstruction) {
  // One arm ends with jmp far [rax+8]. The other still returns normally.
  constexpr uint8_t Code[] = {0x85, 0xc9, 0x74, 3, 0xff, 0x68, 8,
                              0xb8, 42,   0,    0, 0,    0xc3};
  const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
  const std::vector<std::pair<va_t, std::string>> Entries = {
      {Image.Entry, "far_exit"}};
  fast::FastDecompileOutput Out;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, Out)));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &Page = Out.Functions.front();
  EXPECT_NE(Out.Heading.find("unlifted far jumps preserved in assembly: 1"),
            std::string::npos)
      << Out.Heading;
  EXPECT_EQ(Page.Text.find("Partial listing"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("return 0x2a;"), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("jumps there"), std::string::npos) << Page.Text;
  llvm::SmallVector<llvm::StringRef, 16> Lines;
  llvm::StringRef(Page.Text).split(Lines, '\n');
  ASSERT_EQ(Page.Instructions.size(), 5u);
  EXPECT_EQ(Page.Instructions[2].first, Image.Entry + 4);
  ASSERT_LT(Page.Instructions[2].second, Lines.size());
  const auto Line = Lines[Page.Instructions[2].second];
  EXPECT_TRUE(Line.contains_insensitive(".byte 0xff, 0x68, 0x8")) << Line.str();
  EXPECT_TRUE(Line.contains("not lifted")) << Line.str();
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  OS.flush();
  EXPECT_TRUE(llvm::StringRef(Walk).starts_with("X 401000 ")) << Walk;
  const auto Short =
      win64Caller({0xff, 0x68}, 1, "sample.dll", "no_import_used");
  EXPECT_EQ(fasttest::decompile(Short, Entries).find(".byte"),
            std::string::npos);
}

TEST(FastDecompile, PE64SeparatesAnEntryInsideAStoreLiteral) {
  // A listed ret inside the immediate is independent of the mov. The
  // taken path also reaches this function's code beyond the literal.
  uint8_t Code[] = {0x85, 0xd2, 0x75, 0x0d, 0xc7, 0x41, 8,    1,    0,    0xc3,
                    0,    0xb8, 42,   0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  const auto Render = [&](unsigned At) {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(
        Image, {{Image.Entry, "outer_path"}, {Image.Entry + At, "inner_path"}});
  };
  const std::string Text = Render(9);
  EXPECT_NE(Text.find("inside a store immediate"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return 0x2a;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("inner_path("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  EXPECT_NE(Render(7).find("runs into the function"), std::string::npos);
  Code[2] = Code[3] = 0x90;
  EXPECT_NE(Render(9).find("runs into the function"), std::string::npos);
}

TEST(FastDecompile, PE64StoreStreamsRejoinAtTheEndOfASharedLiteral) {
  // From the first entry the store at +2 contains the second entry at +5.
  // From +5 the displacement takes in the addressing bytes at +8. Both
  // stores use the same last four bytes and fall through to +15.
  const std::vector<uint8_t> Code = {
      0x31, 0xc0,                            // xor eax, eax
      0xc7, 0x01, 0x79, 0xc7, 0x82, 0x05,    // mov dword ptr [rcx], 0x0582c779
      0xc7, 0x41, 0x1c, 53,   0,    0,    0, // mov dword ptr [rcx+28], 53
      0xb8, 37,   0,    0,    0,    0xc3};   // mov eax, 37 and ret
  constexpr unsigned Inside = 5;
  const auto Read = [](const BinaryImage &Image, bool Second = false,
                       unsigned Next = 0, llvm::ArrayRef<size_t> Others = {}) {
    std::vector<std::pair<va_t, std::string>> Listed = {
        {Image.Entry, "write_pair"}, {Image.Entry + Inside, "write_one"}};
    if (Next)
      Listed.emplace_back(Image.Entry + Next, "separate");
    for (size_t Offset : Others)
      Listed.emplace_back(Image.Entry + Offset,
                          "other_" + std::to_string(Offset));
    fast::FastDecompileOutput Output;
    if (auto Error = fast::fastDecompileFunction(
            Image, Listed, Second ? Image.Entry + Inside : Image.Entry,
            Output)) {
      ADD_FAILURE() << llvm::toString(std::move(Error));
      return std::string();
    }
    EXPECT_EQ(Output.Functions.size(), 1u);
    return Output.Functions.empty() ? std::string()
                                    : Output.Functions.front().Text;
  };
  const auto Image = win64Caller(Code, 1, "sample.dll", "unused");
  const std::string Both = Read(Image);
  EXPECT_NE(Both.find("inside a store immediate"), std::string::npos) << Both;
  EXPECT_NE(Both.find("0x582c779"), std::string::npos) << Both;
  EXPECT_NE(Both.find("0x35"), std::string::npos) << Both;
  EXPECT_NE(Both.find("return 0x25;"), std::string::npos) << Both;
  EXPECT_EQ(Both.find("Partial listing"), std::string::npos) << Both;

  const std::string One = Read(Image, true);
  EXPECT_EQ(One.find("0x582c779"), std::string::npos) << One;
  EXPECT_NE(One.find("0x35"), std::string::npos) << One;
  EXPECT_NE(One.find("return 0x25;"), std::string::npos) << One;

  const auto Incomplete = [](const std::string &Text) {
    EXPECT_NE(Text.find("runs into the function"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("inside a store immediate"), std::string::npos) << Text;
  };
  // A shorter displacement moves the end of the inner instruction.
  auto Short = Image;
  Short.Segments[0].Data[6] = 0x42;
  Incomplete(Read(Short));
  auto Add = Image;
  Add.Segments[0].Data[5] = 0x81; // same length, adds instead of storing
  Incomplete(Read(Add));
  // A 16-bit store and a 32-bit store can end together but share only
  // the last two bytes of the immediate.
  auto Narrow = Image;
  auto &Bytes = Narrow.Segments[0].Data;
  Bytes[5] = 0x66;
  Bytes[6] = 0xc7;
  Bytes[7] = 0x82;
  Bytes[9] = 0x01;
  Incomplete(Read(Narrow));
  auto Unresolved = Image;
  Unresolved.UnappliedCodeRelocations.emplace(Image.Entry + 11, 4);
  Incomplete(Read(Unresolved));
  Incomplete(Read(Image, false, 10));
  Incomplete(Read(Image, false, 15));
  Incomplete(Read(win64Caller(llvm::ArrayRef(Code).take_front(13), 1,
                              "sample.dll", "unused")));
  auto Mutable = Image;
  Mutable.Sections[0].Flags = Mutable.Segments[0].Flags =
      SegmentFlags::Executable | SegmentFlags::Readable |
      SegmentFlags::Writable;
  Incomplete(Read(Mutable));

  // Prove each crossing separately. A long chain must stop at the
  // per-walk limit even when every individual pair could be read.
  const auto Chain = [&](size_t Pairs) {
    auto Data = Code;
    std::vector<size_t> More;
    for (size_t I = 1; I < Pairs; ++I) {
      const size_t Offset = Data.size() - (Code.size() - 15);
      More.push_back(Offset + Inside - 2);
      Data.insert(Data.begin() + Offset, Code.begin() + 2, Code.begin() + 15);
    }
    return Read(win64Caller(Data, 1, "sample.dll", "unused"), false, 0, More);
  };
  const auto Limit = fast::limits::kMaxStoreEntryChecks;
  const auto AtLimit = Chain(Limit);
  EXPECT_EQ(AtLimit.find("Partial listing"), std::string::npos) << AtLimit;
  EXPECT_NE(AtLimit.find("return 0x25;"), std::string::npos) << AtLimit;
  const auto Beyond = Chain(Limit + 1);
  EXPECT_NE(Beyond.find("runs into the function"), std::string::npos) << Beyond;
  EXPECT_EQ(Beyond.find("return 0x25;"), std::string::npos) << Beyond;
}

TEST(FastDecompile, PE64UsesTheSavedPCForBothTableAndDestination) {
  // pop rcx; movsxd rax,[rcx+rdx*4+16]; add rcx,rax; jmp rcx
  uint8_t Code[] = {0x59, 0x48, 0x63, 0x44, 0x91, 0x10,
                    0x48, 0x01, 0xc1, 0xff, 0xe1};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(Image, {{Image.Entry, "resume_at_offset"}});
  };
  const auto Text = Render();
  EXPECT_NE(Text.find("caller supplies the base"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;
  Code[4] = 0x93; // The base now comes from rbx.
  expectOpenJump(Render());
}

// One of two functions a condition picks is a function all the same: the
// jump to it leaves as any jump to a function does.
TEST(FastDecompile, PE64SelectsBetweenTwoKnownEntries) {
  // lea rax,[first]; lea rdx,[second]; test ecx,ecx; cmovne rax,rdx; jmp rax
  uint8_t Code[] = {0x48, 0x8d, 0x05, 15,   0,    0,    0,    0x48,
                    0x8d, 0x15, 9,    0,    0,    0,    0x85, 0xc9,
                    0x48, 0x0f, 0x45, 0xc2, 0xff, 0xe0, 0xc3, 0xc3};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(Image, {{Image.Entry, "pick_entry"},
                                       {Image.Entry + 22, "path_a"},
                                       {Image.Entry + 23, "path_b"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("return (*((uint32_t)rcx != 0 ? &path_b : &path_a))(rcx, "
                      "&path_b); // jumps there"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  Code[10] = 10;
  expectOpenJump(Render());
}

// A pointer ten joins may each have replaced is one of eleven, each read
// from memory or passed in: what the jump goes to is a function however
// long the way back is.
//   mov rax, r8; ten times: test edx, 1 << n; je 1f; mov rax, [rcx + 8 * n];
//   1:; then jmp rax
TEST(FastDecompile, PE64FollowsAPointerThroughAnyNumberOfJoins) {
  std::vector<uint8_t> Code = {0x4c, 0x89, 0xc0};
  for (unsigned N = 0; N != 10; ++N) {
    const unsigned Bit = 1u << N;
    Code.insert(Code.end(), {0xf7, 0xc2, uint8_t(Bit), uint8_t(Bit >> 8), 0, 0,
                             0x74, 4, 0x48, 0x8b, 0x41, uint8_t(8 * N)});
  }
  Code.insert(Code.end(), {0xff, 0xe0});
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(Image, {{Image.Entry, "picks_last"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("picks_last(void *rcx, uint32_t rdx, uint64_t r8)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return (*rax)("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  // An address one of the ways computes is none of a function.
  Code[3 + 12 * 4 + 9] = 0x8d;
  expectOpenJump(Render());
}

// A C runtime keeps the functions it calls back encoded: exclusive or'd
// with a key it chose when it started, and turned.
//   mov rcx, [key]; mov rax, [kept]; xor rax, rcx; and ecx, 63;
//   ror rax, cl; jmp rax
TEST(FastDecompile, PE64DecodesAPointerKeptUnderAKey) {
  std::vector<uint8_t> Code = {0x48, 0x8b, 0x0d, 0xf9, 0x0f, 0x00, 0x00,
                               0x48, 0x8b, 0x05, 0xfa, 0x0f, 0x00, 0x00,
                               0x48, 0x31, 0xc8, 0x83, 0xe1, 0x3f, 0x48,
                               0xd3, 0xc8, 0xff, 0xe0};
  const auto Render = [&](SegmentFlags Flags) {
    auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    const uint8_t Words[16] = {0x21, 0x43, 0x65, 0x07, 0, 0, 0, 0,
                               0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0};
    fasttest::mapBytes(Image, ".data", Image.Entry + 0x1000, Flags,
                       std::begin(Words), std::end(Words));
    return fasttest::decompile(Image, {{Image.Entry, "runs_kept"}});
  };
  const auto Written = SegmentFlags::Readable | SegmentFlags::Writable;
  const std::string Text = Render(Written);
  EXPECT_NE(Text.find("jumps there"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  // Numbers the image keeps for good are no pointer the program stored.
  expectOpenJump(Render(SegmentFlags::Readable));
  // Nor is a word only turned one kept under a key.
  Code[14] = Code[15] = Code[16] = 0x90;
  expectOpenJump(Render(Written));
}

TEST(FastDecompile, PE64TracksOneLoadedPointerAcrossRepeatedJoins) {
  std::vector<uint8_t> Code = {0x48, 0x8b, 0x01};
  for (unsigned I = 0; I != 10; ++I)
    Code.insert(Code.end(), {0x85, 0xd2, 0x74, 2, 0x90, 0x90});
  Code.insert(Code.end(), {0xff, 0xe0});
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(Image, {{Image.Entry, "carry_forward"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("jumps there"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  Code[7] = 0x31;
  Code[8] = 0xc0; // One path supplies zero instead.
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64RequiresBothSignedBoundsOnWritableRows) {
  // cmp edx,0; jge body; ret; body: cmp edx,3; jge end
  // movsxd rax,edx; lea rcx,[rax+rax*4]; lea rax,[rows]; jmp [rax+rcx*8]
  uint8_t Code[] = {0x83, 0xfa, 0,    0x7d, 1,    0xc3, 0x83, 0xfa, 3,    0x7d,
                    0x11, 0x48, 0x63, 0xc2, 0x48, 0x8d, 0x0c, 0x80, 0x48, 0x8d,
                    0x05, 0xe7, 0x0f, 0,    0,    0xff, 0x24, 0xc8, 0xc3};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    const uint8_t Rows[88] = {};
    fasttest::mapBytes(Image, ".data", Image.Base + 0x2000,
                       SegmentFlags::Readable | SegmentFlags::Writable,
                       std::begin(Rows), std::end(Rows));
    return fasttest::decompile(Image, {{Image.Entry, "by_row"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("a writable record"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case "), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  Code[8] = 4; // The last field would extend beyond the section.
  expectOpenJump(Render());
  Code[8] = 3;
  Code[1] = 0xf9; // The lower bound checks a different register.
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64FollowsOnlyAnImmutableLocalRVA) {
  // lea rax,[image]; mov ecx,[slot]; add rcx,rax; jmp rcx
  constexpr uint8_t Code[] = {0x48, 0x8d, 0x05, 0xf9, 0xef, 0xff, 0xff, 0x8b,
                              0x0d, 0xf3, 0x0f, 0,    0,    0x48, 1,    0xc1,
                              0xff, 0xe1, 0xb8, 42,   0,    0,    0,    0xc3};
  const auto Render = [](llvm::ArrayRef<uint8_t> Bytes, SegmentFlags Flags) {
    auto Image = win64Caller(Bytes, 1, "sample.dll", "no_import_used");
    constexpr uint8_t Slot[] = {0x12, 0x10, 0, 0};
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000, Flags,
                       std::begin(Slot), std::end(Slot));
    return fasttest::decompile(Image, {{Image.Entry, "at_rva"}});
  };
  const std::string Text = Render(Code, SegmentFlags::Readable);
  EXPECT_NE(Text.find("return 0x2a;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  expectOpenJump(Render(Code, SegmentFlags::Readable | SegmentFlags::Writable));
}

TEST(FastDecompile, PE64RequiresZeroUpperBitsOnEveryIncomingPath) {
  // test edx,edx; jz other; mov eax,ecx; jmp join; other: mov eax,edx
  // join: cmp eax,1; ja done; lea rdx,[image]; mov ecx,[rdx+rax*4+0x2000]
  // add rcx,rdx; jmp rcx
  uint8_t Code[] = {0x85, 0xd2, 0x74, 5,    0x40, 0x89, 0xc8, 0xeb, 2,    0x89,
                    0xd0, 0x83, 0xf8, 1,    0x77, 31,   0x48, 0x8d, 0x15, 0xe9,
                    0xef, 0xff, 0xff, 0x8b, 0x8c, 0x82, 0,    0x20, 0,    0,
                    0x48, 1,    0xd1, 0xff, 0xe1, 0xb8, 3,    0,    0,    0,
                    0xc3, 0xb8, 5,    0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    constexpr uint8_t Slots[] = {0x23, 0x10, 0, 0, 0x29, 0x10, 0, 0};
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "bound_join"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 1:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return 5;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  Code[4] = 0x48; // One arm copies the entire register, high bits included.
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64ReadsOneWholeLaneOfAVectorPointer) {
  // movups xmm1,[rcx]; test edx,edx; je done; psrldq xmm1,8
  // movq rax,xmm1; test rax,rax; je done; jmp rax
  uint8_t Code[] = {0x0f, 0x10, 9,    0x85, 0xd2, 0x74, 17,   0x66, 0x0f,
                    0x73, 0xd9, 8,    0x66, 0x48, 0x0f, 0x7e, 0xc8, 0x48,
                    0x85, 0xc0, 0x74, 2,    0xff, 0xe0, 0xc3};
  const auto Render = [&] {
    const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    return fasttest::decompile(Image, {{Image.Entry, "lane_pointer"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("a vector load"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("jumps there"), std::string::npos) << Text;
  Code[11] = 7; // One byte comes from the other lane.
  expectOpenJump(Render());
}

TEST(FastDecompile, PE64CarriesSparseCaseLabelsThroughJoins) {
  // Only 0 and 2 reach the second switch. Neither of the joins
  // between switches changes the selector in ecx.
  uint8_t Code[] = {0x83, 0xf9, 2,    0x77, 21,   0x89, 0xc8, 0x48, 0x8d, 0x15,
                    0xf2, 0xef, 0xff, 0xff, 0x8b, 0x84, 0x82, 0,    0x20, 0,
                    0,    0x48, 1,    0xd0, 0xff, 0xe0, 0xc3, 0x85, 0xdb, 0x74,
                    1,    0x90, 0x85, 0xdb, 0x74, 1,    0x90, 0x89, 0xc8, 0x48,
                    0x8d, 0x15, 0xd2, 0xef, 0xff, 0xff, 0x8b, 0x84, 0x82, 0x10,
                    0x20, 0,    0,    0x48, 1,    0xd0, 0xff, 0xe0, 0xb8, 3,
                    0,    0,    0,    0xc3, 0xb8, 5,    0,    0,    0,    0xc3};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    constexpr uint8_t Slots[] = {
        0x1b, 0x10, 0,    0,    0x1a, 0x10, 0, 0, 0x1b, 0x10, 0,    0,    0, 0,
        0,    0,    0x3a, 0x10, 0,    0,    0, 0, 0,    0,    0x40, 0x10, 0, 0};
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "sparse_joins"}});
  };
  const std::string Text = Render();
  EXPECT_EQ(llvm::StringRef(Text).count("case 0:"), 2u) << Text;
  EXPECT_EQ(llvm::StringRef(Text).count("case 1:"), 1u) << Text;
  EXPECT_EQ(llvm::StringRef(Text).count("case 2:"), 2u) << Text;
  EXPECT_NE(Text.find("return 5;"), std::string::npos) << Text;
  Code[38] = 0xd8; // The second switch now uses ebx.
  EXPECT_NE(Render().find("no guard bounds"), std::string::npos);
}

TEST(FastDecompile, PE64ExcludesOnlyRowsContradictedByAnUnsignedTest) {
  // and ecx,3; cmp ecx,2; ja done. The last masked row is not executable.
  uint8_t Code[] = {0x83, 0xe1, 3,    0x83, 0xf9, 2,    0x77, 19,   0x48, 0x8d,
                    0x15, 0xf1, 0xef, 0xff, 0xff, 0x8b, 0x84, 0x8a, 0,    0x20,
                    0,    0,    0x48, 1,    0xd0, 0xff, 0xe0, 0xc3};
  const auto Render = [&] {
    auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
    constexpr uint8_t Slots[] = {0x1b, 0x10, 0, 0, 0x1b, 0x10, 0, 0,
                                 0x1b, 0x10, 0, 0, 0,    0,    0, 0};
    fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                       SegmentFlags::Readable, std::begin(Slots),
                       std::end(Slots));
    return fasttest::decompile(Image, {{Image.Entry, "filtered_rows"}});
  };
  const std::string Text = Render();
  EXPECT_NE(Text.find("case 2:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("case 3:"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("Partial listing"), std::string::npos) << Text;
  Code[4] = 0xfa;
  EXPECT_NE(Render().find("which is not code"), std::string::npos);
}

TEST(FastDecompile, PaddedCarryChainUsesTheDecodedInstructionLength) {
  constexpr uint8_t Code[] = {0x31, 0xc0, 0x66, 0x66, 0x48, 0x0f, 0x38,
                              0xf6, 0xc1, 0x48, 0x83, 0xd0, 7,    0xc3};
  const auto Image = win64Caller(Code, 1, "sample.dll", "no_import_used");
  fast::FastDecompileOutput Out;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Image.Entry, "add"}}, Out)));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &Page = Out.Functions.front();
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions[2].first, Image.Entry + 9);
  EXPECT_FALSE(Page.Partial);
  EXPECT_EQ(Page.Text.find("Partial listing"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("rcx"), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("__unknown_after"), std::string::npos) << Page.Text;
}

TEST(FastDecompile, PartialListingContinuesPastAnUnliftedScalar) {
  // The decoder accepts the third operand prefix on adcx rax, rcx.
  // The lifter rejects it. Neither the old zero nor the old CF survives.
  constexpr uint8_t Code[] = {0x31, 0xc0, 0x66, 0x66, 0x66, 0x48, 0x0f, 0x38,
                              0xf6, 0xc1, 0x48, 0x83, 0xd0, 7,    0xc3};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const std::vector<std::pair<va_t, std::string>> Entries = {
      {Image.Entry, "step"}};
  const auto Text = fasttest::decompile(Image, Entries);
  EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
  EXPECT_NE(Text.find("Partial listings: 1"), std::string::npos) << Text;
  EXPECT_NE(Text.find("unlifted instruction at 0x401002: adcx rax, rcx"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("__unknown_after(0x401002, rax)"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("__unknown_after(0x401002, cf)"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return "), std::string::npos) << Text;
  EXPECT_EQ(Text.find("return 7;"), std::string::npos) << Text;
  fast::FastDecompileOutput Out;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, Out)));
  ASSERT_EQ(Out.Functions.size(), 1u);
  const auto &Page = Out.Functions.front();
  EXPECT_EQ(Out.Heading + Page.Text, Text);
  EXPECT_TRUE(Page.Partial);
  EXPECT_TRUE(Page.LeftOut.empty());
  ASSERT_EQ(Page.Instructions.size(), 4u);
  llvm::SmallVector<llvm::StringRef, 16> Lines;
  llvm::StringRef(Page.Text).split(Lines, '\n');
  ASSERT_LT(Page.Instructions[1].second, Lines.size());
  EXPECT_TRUE(Lines[Page.Instructions[1].second].contains("adcx"));
  EXPECT_EQ(Page.Instructions[2].first, Image.Entry + 10);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  OS.flush();
  EXPECT_TRUE(
      llvm::StringRef(Walk).starts_with("X 401000 unlifted instruction"))
      << Walk;
}

TEST(FastDecompile, PartialListingReplacesOnlyTheUnknownWrites) {
  // The skipped adcx may change RAX and CF. EDX survives and a subsequent
  // move into EAX establishes a fresh, known return value.
  constexpr uint8_t Code[] = {0xba, 42,   0,    0,    0,    0x66, 0x66, 0x66,
                              0x48, 0x0f, 0x38, 0xf6, 0xc1, 0x89, 0xd0, 0xc3};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "overwrite"}});
  EXPECT_NE(Text.find("adcx"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return 0x2a;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__unknown_after("), std::string::npos) << Text;
}

TEST(FastDecompile, PartialListingDoesNotTreatASkippedWriteAsACall) {
  // jmp rax after an unlifted adcx. There is no call in this body.
  constexpr uint8_t Code[] = {0x66, 0x66, 0x66, 0x48, 0x0f,
                              0x38, 0xf6, 0xc1, 0xff, 0xe0};
  const auto Image = sysvCaller(Code, "unused");
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "open_end"}});
  expectOpenJump(Text);
  EXPECT_NE(Text.find("__unknown_after("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("left by a call"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__left_by_call("), std::string::npos) << Text;
}

TEST(FastDecompile, PartialListingStopsOnlyTheUncertainPath) {
  // The path through the hypercall has no proven successor. The direct
  // branch bypasses it and still returns 42.
  constexpr uint8_t Code[] = {0x85, 0xc9, 0x74, 9, 0x0f, 1,    0xc1,
                              0xb8, 9,    0,    0, 0,    0xc3, 0xb8,
                              42,   0,    0,    0, 0xc3};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "split_path"}});
  EXPECT_NE(Text.find("Partial listings: 1"), std::string::npos) << Text;
  EXPECT_NE(Text.find("vmcall"), std::string::npos) << Text;
  EXPECT_NE(Text.find("path not followed"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return 0x2a;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("return 9;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("execution stops here"), std::string::npos) << Text;
}

TEST(FastDecompile, PartialListingDoesNotGuessADecodeLength) {
  // A branch to a truncated escape byte. The fallthrough returns zero.
  constexpr uint8_t Code[] = {0x85, 0xc9, 0x74, 3, 0x31, 0xc0, 0xc3, 0x0f};
  const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "split_path"}});
  EXPECT_NE(Text.find("4 instructions"), std::string::npos) << Text;
  EXPECT_NE(Text.find("no instruction decodes at 0x401007"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return 0;"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("execution stops here"), std::string::npos) << Text;
}

TEST(FastDecompile, PE64HypercallDoesNotImplyAnABI) {
  for (uint8_t Last : {0xc1, 0xd9}) {
    uint8_t Code[] = {0x0f, 0x01, Last, 0xc3};
    const auto Render = [&] {
      const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
      return fasttest::decompile(Image, {{Image.Entry, "boundary"}});
    };
    const std::string Text = Render();
    EXPECT_NE(Text.find("Assembly-only functions without lifted semantics: 1"),
              std::string::npos)
        << Text;
    EXPECT_NE(Text.find("hypervisor ABI unspecified"), std::string::npos)
        << Text;
    EXPECT_NE(Text.find("__attribute__((naked))"), std::string::npos) << Text;
    EXPECT_NE(Text.find("__asm__("), std::string::npos) << Text;
    EXPECT_EQ(Text.find("return "), std::string::npos) << Text;
    const auto Image = win64Caller(Code, 1, "unused.dll", "unused");
    fast::FastDecompileOutput Output;
    ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
        Image, {{Image.Entry, "boundary"}}, Output)));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Page = Output.Functions.front();
    EXPECT_EQ(Output.Heading + Page.Text, Text);
    ASSERT_EQ(Page.Lines.size(), 2u);
    ASSERT_EQ(Page.Instructions.size(), 2u);
    llvm::SmallVector<llvm::StringRef, 16> Lines;
    llvm::StringRef(Page.Text).split(Lines, '\n');
    for (unsigned I = 0; I < 2; ++I) {
      const auto [Line, Address] = Page.Lines[I];
      ASSERT_LT(Line, Lines.size());
      EXPECT_EQ(Address, Image.Entry + I * 3);
      EXPECT_EQ(Page.Instructions[I].first, Address);
      EXPECT_EQ(Page.Instructions[I].second, Line);
      EXPECT_EQ(Lines[Line].trim(), I              ? "\"ret\");"
                                    : Last == 0xc1 ? "\"vmcall\\n\""
                                                   : "\"vmmcall\\n\"");
    }
    const auto Split = fasttest::decompile(
        Image, {{Image.Entry, "first"}, {Image.Entry + 3, "separate"}});
    EXPECT_EQ(Split.find("__attribute__((naked))"), std::string::npos) << Split;
    Code[3] = 0x90;
    EXPECT_NE(Render().find("unlifted instruction"), std::string::npos);
  }
}

TEST(FastDecompile, PE64AbsoluteTableDispatchesToInteriorCases) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  const va_t Table = Image.Base + 0x2000;
  // cmp rcx, 1; ja default; lea rdx, [rip+table]; jmp [rdx+rcx*8].
  // The two cases return 10 and 20. The default returns zero.
  constexpr uint8_t Body[] = {0x48, 0x83, 0xf9, 0x01, 0x77, 0x16, 0x48, 0x8d,
                              0x15, 0xf3, 0x0f, 0x00, 0x00, 0xff, 0x24, 0xca,
                              0xb8, 10,   0,    0,    0,    0xc3, 0xb8, 20,
                              0,    0,    0,    0xc3, 0x31, 0xc0, 0xc3};
  uint8_t Slots[16];
  writeLE<uint64_t>(Slots, Image.Entry + 16);
  writeLE<uint64_t>(Slots + 8, Image.Entry + 22);
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  fasttest::mapBytes(Image, ".rdata", Table, SegmentFlags::Readable,
                     std::begin(Slots), std::end(Slots));
  Image.CodePtrRelocSlots = {Table, Table + 8};
  for (va_t Slot : Image.CodePtrRelocSlots)
    Image.BaseRelocations.push_back({Slot, llvm::COFF::IMAGE_REL_BASED_DIR64});
  const auto render = [&] {
    return fasttest::decompile(Image, {{Image.Entry, "classify"}});
  };
  std::string Text = render();
  EXPECT_NE(Text.find("switch ("), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 0:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 1:"), std::string::npos) << Text;
  Image.BaseRelocations.pop_back();
  Text = render();
  EXPECT_NE(Text.find("is left out:"), std::string::npos) << Text;
}

// Two switches as MSVC writes them for a signed int: the guard tests the
// 32-bit value, and the index is that value widened with its sign, which
// the guard leaves clear. The table holds offsets from the image's base.
// The second reaches its table through a table of a byte for each value,
// which picks the entry of its case.
//   signed_switch: cmp ecx, 2; ja default; movsxd rax, ecx;
//                  lea rdx, [base]; mov ecx, [rdx + rax*4 + 0x2000];
//                  add rcx, rdx; jmp rcx
//   byte_switch:   cmp ecx, 4; ja default; movsxd rax, ecx;
//                  lea rdx, [base]; movzx eax, byte [rdx + rax + 0x2010];
//                  mov ecx, [rdx + rax*4 + 0x2020]; add rcx, rdx; jmp rcx
// Each returns 10, 20 or 30 by its case and zero by default.
TEST(FastDecompile, ReadsASignedSwitchThroughATableOfIndices) {
  constexpr uint8_t Body[] = {
      0x83, 0xf9, 0x02, 0x77, 0x28, 0x48, 0x63, 0xc1, 0x48, 0x8d, 0x15, 0xf1,
      0xef, 0xff, 0xff, 0x8b, 0x8c, 0x82, 0x00, 0x20, 0x00, 0x00, 0x48, 0x01,
      0xd1, 0xff, 0xe1, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00,
      0x00, 0x00, 0xc3, 0xb8, 0x1e, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3,
      0x83, 0xf9, 0x04, 0x77, 0x30, 0x48, 0x63, 0xc1, 0x48, 0x8d, 0x15, 0xc1,
      0xef, 0xff, 0xff, 0x0f, 0xb6, 0x84, 0x02, 0x10, 0x20, 0x00, 0x00, 0x8b,
      0x8c, 0x82, 0x20, 0x20, 0x00, 0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0xb8,
      0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0xb8,
      0x1e, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3};
  // The offsets of signed_switch's cases; the case of each value of
  // byte_switch, 0, 1, 1, 0, 2; and the offsets of its three cases.
  constexpr uint8_t Tables[] = {
      0x1b, 0x10, 0x00, 0x00, 0x21, 0x10, 0x00, 0x00, 0x27, 0x10, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x10, 0x00, 0x00,
      0x59, 0x10, 0x00, 0x00, 0x5f, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                     SegmentFlags::Readable, std::begin(Tables),
                     std::end(Tables));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "signed_switch"},
                                  {Image.Base + 0x1030, "byte_switch"}});
  EXPECT_NE(Text.find("2 functions, 0 left out"), std::string::npos) << Text;
  const std::string Signed = functionText(Text, "signed_switch");
  EXPECT_NE(Signed.find("case 2:\n        return 0x1e;"), std::string::npos)
      << Signed;
  EXPECT_EQ(Signed.find("case 3:"), std::string::npos) << Signed;
  const std::string Bytes = functionText(Text, "byte_switch");
  for (const char *Cases : {"case 0:\n    case 3:\n        return 0xa;",
                            "case 1:\n    case 2:\n        return 0x14;",
                            "case 4:\n        return 0x1e;"})
    EXPECT_NE(Bytes.find(Cases), std::string::npos) << Cases << "\n" << Bytes;
  EXPECT_EQ(Bytes.find("case 5:"), std::string::npos) << Bytes;
}

// A guard that lets through values past the sign of what the index is
// widened from bounds no index: signed_byte tests its byte against 200, and
// 128 to 200 widen with their sign to numbers no table reaches. A table of
// indices may hold two bytes for each value: word_switch's picks the cases
// 1, 0 and 1.
//   signed_byte: cmp cl, 200; ja default; movsx rax, cl; lea rdx, [base];
//                mov ecx, [rdx + rax*4 + 0x2000]; add rcx, rdx; jmp rcx
//   word_switch: cmp ecx, 2; ja default; movsxd rax, ecx; lea rdx, [base];
//                movzx eax, word [rdx + rax*2 + 0x2010];
//                mov ecx, [rdx + rax*4 + 0x2020]; add rcx, rdx; jmp rcx
TEST(FastDecompile, BoundsAnIndexWidenedWithItsSignOnlyBelowTheSign) {
  constexpr uint8_t Body[] = {
      0x80, 0xf9, 0xc8, 0x77, 0x1d, 0x48, 0x0f, 0xbe, 0xc1, 0x48, 0x8d,
      0x15, 0xf0, 0xef, 0xff, 0xff, 0x8b, 0x8c, 0x82, 0x00, 0x20, 0x00,
      0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0xb8, 0x0a, 0x00, 0x00, 0x00,
      0xc3, 0x31, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x83, 0xf9, 0x02, 0x77, 0x2a, 0x48, 0x63,
      0xc1, 0x48, 0x8d, 0x15, 0xc1, 0xef, 0xff, 0xff, 0x0f, 0xb7, 0x84,
      0x42, 0x10, 0x20, 0x00, 0x00, 0x8b, 0x8c, 0x82, 0x20, 0x20, 0x00,
      0x00, 0x48, 0x01, 0xd1, 0xff, 0xe1, 0xb8, 0x0a, 0x00, 0x00, 0x00,
      0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3};
  // signed_byte's one case; word_switch's indices and its two cases.
  constexpr uint8_t Tables[] = {0x1c, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                0x53, 0x10, 0x00, 0x00, 0x59, 0x10, 0x00, 0x00};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                     SegmentFlags::Readable, std::begin(Tables),
                     std::end(Tables));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "signed_byte"},
                                  {Image.Base + 0x1030, "word_switch"}});
  const auto Open = functionText(Text, "signed_byte");
  expectOpenJump(Open);
  EXPECT_NE(
      Open.find("0x14000101a (no guard bounds the index of its jump table)"),
      std::string::npos)
      << Open;
  const std::string Words = functionText(Text, "word_switch");
  for (const char *Cases : {"case 0:\n    case 2:\n        return 0x14;",
                            "case 1:\n        return 0xa;"})
    EXPECT_NE(Words.find(Cases), std::string::npos) << Cases << "\n" << Words;
}

// The first visit to a dispatch takes a constant index, and the loop that
// reads later values reaches it as the branch `ja next` falls through, which
// bounds the index on that edge. The cases go back to the loop, so the edge
// closes it once their code is read: the guard still bounds the index there,
// and the table stays the same from one reading to the next.
//   xor r9d, r9d; mov eax, 1; mov ecx, eax; cmp eax, 3; jbe dispatch;
//   jmp next
//   next:     mov eax, [r8 + 4]; add r8, 4; mov ecx, eax; cmp eax, 3;
//             ja next
//   dispatch: lea rax, [table]; mov rdx, rax; movsxd rax, [rax + rcx*4];
//             add rax, rdx; jmp rax
//   cases 0 to 2: add r9d, 1 / 2 / 4; jmp next     case 3: mov eax, r9d; ret
TEST(FastDecompile, AGuardOnTheEdgeThatClosesALoopBoundsItsIndex) {
  constexpr uint8_t Body[] = {
      0x45, 0x31, 0xc9, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x89, 0xc1, 0x83,
      0xf8, 0x03, 0x76, 0x11, 0xeb, 0x00, 0x41, 0x8b, 0x40, 0x04, 0x49,
      0x83, 0xc0, 0x04, 0x89, 0xc1, 0x83, 0xf8, 0x03, 0x77, 0xf1, 0x48,
      0x8d, 0x05, 0xd9, 0x0f, 0x00, 0x00, 0x48, 0x89, 0xc2, 0x48, 0x63,
      0x04, 0x88, 0x48, 0x01, 0xd0, 0xff, 0xe0, 0x41, 0x83, 0xc1, 0x01,
      0xeb, 0xd8, 0x41, 0x83, 0xc1, 0x02, 0xeb, 0xd2, 0x41, 0x83, 0xc1,
      0x04, 0x90, 0xeb, 0xcb, 0x44, 0x89, 0xc8, 0xc3};
  // Each case as its offset from the table.
  constexpr uint8_t Table[] = {0x33, 0xf0, 0xff, 0xff, 0x39, 0xf0, 0xff, 0xff,
                               0x3f, 0xf0, 0xff, 0xff, 0x46, 0xf0, 0xff, 0xff};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                     SegmentFlags::Readable, std::begin(Table),
                     std::end(Table));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "counts"}});
  EXPECT_EQ(Text.find("is left out"), std::string::npos) << Text;
  const std::string Counts = functionText(Text, "counts");
  ASSERT_FALSE(Counts.empty()) << Text;
  for (const char *Case : {"case 0:", "case 1:", "case 2:", "case 3:"})
    EXPECT_NE(Counts.find(Case), std::string::npos) << Case << "\n" << Counts;
}

// A dispatch keeps its table's address in a volatile register across the
// loop that reads it. One case keeps a copy in another register and runs a
// loop of two entries whose call loses the first; it puts the address back
// from the copy. Another case loads the address again. The first register is
// given up only where the inner loop starts, and the copy keeps the address
// through that loop, so the dispatch reads its table on every pass.
//   push rbx; lea r8, [table]
//   head:  cmp rcx, rdx; jae done; movzx eax, byte [rcx]; inc rcx;
//          cmp eax, 1; ja head; movsxd rax, [r8 + rax*4]; add rax, r8;
//          jmp rax
//   case 0: mov r14, r8; test r9d, r9d; jnz again
//   call:   call helper
//   again:  dec r9d; jnz call; mov r8, r14; jmp head
//   case 1: xor r8d, r8d; call helper; lea r10, [table]; mov r8, r10;
//           jmp head
//   done:   lea rax, [r8 + r9]; pop rbx; ret
//   helper: xor r8d, r8d; ret
std::string dispatchLoop(std::initializer_list<uint8_t> Helper) {
  std::vector<uint8_t> Body = {
      0x53, 0x4c, 0x8d, 0x05, 0xf8, 0x0f, 0x00, 0x00, 0x48, 0x39, 0xd1, 0x73,
      0x3f, 0x0f, 0xb6, 0x01, 0x48, 0xff, 0xc1, 0x83, 0xf8, 0x01, 0x77, 0xf0,
      0x49, 0x63, 0x04, 0x80, 0x4c, 0x01, 0xc0, 0xff, 0xe0, 0x4d, 0x89, 0xc6,
      0x45, 0x85, 0xc9, 0x75, 0x05, 0xe8, 0x32, 0x00, 0x00, 0x00, 0x41, 0xff,
      0xc9, 0x75, 0xf6, 0x4d, 0x89, 0xf0, 0xeb, 0xd0, 0x45, 0x31, 0xc0, 0xe8,
      0x20, 0x00, 0x00, 0x00, 0x4c, 0x8d, 0x15, 0xb9, 0x0f, 0x00, 0x00, 0x4d,
      0x89, 0xd0, 0xeb, 0xbc, 0x4b, 0x8d, 0x04, 0x08, 0x5b, 0xc3};
  Body.resize(0x60, 0xcc);
  Body.insert(Body.end(), Helper);
  // Each case as its offset from the table.
  constexpr uint8_t Table[] = {0x21, 0xf0, 0xff, 0xff, 0x38, 0xf0, 0xff, 0xff};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Body.data(), Body.data() + Body.size());
  fasttest::mapBytes(Image, ".rdata", Image.Base + 0x2000,
                     SegmentFlags::Readable, std::begin(Table),
                     std::end(Table));
  return fasttest::decompile(
      Image, {{Image.Base + 0x1000, "reads"}, {Image.Base + 0x1060, "helper"}});
}

TEST(FastDecompile, AJumpBaseALoopLosesIsGivenUpAtThatLoopAlone) {
  const std::string Text = dispatchLoop({0x45, 0x31, 0xc0, 0xc3});
  EXPECT_EQ(Text.find("is left out"), std::string::npos) << Text;
  const std::string Reads = functionText(Text, "reads");
  ASSERT_FALSE(Reads.empty()) << Text;
  EXPECT_EQ(Reads.find("runtime target"), std::string::npos) << Reads;
  for (const char *Case : {"case 0:", "case 1:"})
    EXPECT_NE(Reads.find(Case), std::string::npos) << Case << "\n" << Reads;
}

// What the first reading of a function finds a loop to lose holds only
// while nothing is known of the function called there. Once it is known to
// leave the register alone, the loop loses nothing, and the text has the
// table's address itself where the call reads the register.
//   helper: mov eax, [r8]; ret
TEST(FastDecompile, WhatALoopLosesIsAskedAgainOnceItsCalleesAreKnown) {
  const std::string Text = dispatchLoop({0x41, 0x8b, 0x00, 0xc3});
  const std::string Reads = functionText(Text, "reads");
  EXPECT_NE(Reads.find("helper(rcx, rdx, &g_140002000);"), std::string::npos)
      << Text;
  EXPECT_EQ(Reads.find("r8 = "), std::string::npos) << Text;
  for (const char *Case : {"case 0:", "case 1:"})
    EXPECT_NE(Reads.find(Case), std::string::npos) << Case << "\n" << Reads;
}

// Win64 gives each of the first four argument positions one register, an
// integer one or a floating one. int_double(int, double) reads RCX and
// XMM1 and takes no XMM0; double_int(double, int) reads XMM0 and RDX and
// takes no RCX. forwards reads R9 and jumps to int_double with RCX and
// XMM1 as it found them: the XMM1 it passes on takes position 1, where
// it reads no RDX. calls_it passes int_double the two it takes. The heading
// and the call list the arguments by position, whatever their kind.
//   int_double: cvttsd2si eax, xmm1; add eax, ecx; ret
//   double_int: cvttsd2si eax, xmm0; add eax, edx; ret
//   forwards:   mov dword [r9], 0; jmp int_double
//   calls_it:   sub rsp, 0x28; mov ecx, 5; xorps xmm1, xmm1;
//               call int_double; add rsp, 0x28; ret
TEST(FastDecompile, AWin64PositionTakesAnIntegerOrAFloatingArgument) {
  constexpr uint8_t Body[] = {
      0xf2, 0x0f, 0x2c, 0xc1, 0x01, 0xc8, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0xf2, 0x0f, 0x2c, 0xc0, 0x01, 0xd0, 0xc3, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x41, 0xc7, 0x01, 0x00,
      0x00, 0x00, 0x00, 0xe9, 0xd4, 0xff, 0xff, 0xff, 0xcc, 0xcc, 0xcc, 0xcc,
      0x48, 0x83, 0xec, 0x28, 0xb9, 0x05, 0x00, 0x00, 0x00, 0x0f, 0x57, 0xc9,
      0xe8, 0xbf, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x28, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1030;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "int_double"},
                                  {Image.Base + 0x1010, "double_int"},
                                  {Image.Base + 0x1020, "forwards"},
                                  {Image.Base + 0x1030, "calls_it"}});
  for (const char *Heading :
       {"int_double(uint32_t rcx, double xmm1_0)\n",
        "double_int(double xmm0_0, uint32_t rdx)\n",
        "forwards(uint32_t rcx, uint64_t xmm1_0, uint64_t r8, uint32_t *r9)\n"})
    EXPECT_NE(Text.find(Heading), std::string::npos) << Heading << Text;
  const std::string Calls = functionText(Text, "calls_it");
  EXPECT_NE(Calls.find("int_double(5, 0);"), std::string::npos) << Calls;
}

TEST(FastDecompile, KeepsLaterWin64PositionsAcrossForwardingRounds) {
  // The first jump supplies RCX + 1. The next function already reads
  // RCX, but learns of XMM1 only through two more jumps.
  // Repeat with a named stub that must follow the same definition.
  constexpr uint8_t Code[] = {0x48, 0x8d, 0x49, 1,    0xeb, 2,    0xcc, 0xcc,
                              0x48, 0x89, 0x09, 0xeb, 3,    0xcc, 0xcc, 0xcc,
                              0xeb, 6,    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
                              0xf2, 0x0f, 0x2c, 0xc1, 0x01, 0xc8, 0xc3, 0xcc,
                              0xff, 0x25, 0xda, 0x1f, 0,    0};
  const auto Image =
      win64Caller(Code, /*Console=*/3, "nd_fixture_350", "nd_fixture_352");
  std::vector<std::pair<va_t, std::string>> Functions = {
      {0x401000, "nd_fixture_351"},
      {0x401008, "nd_fixture_352"},
      {0x401010, "nd_fixture_353"},
      {0x401018, "nd_fixture_354"}};
  for (bool Stub : {false, true}) {
    if (Stub)
      Functions.emplace_back(0x401020, "nd_fixture_355");
    const std::string Text = fasttest::decompile(Image, Functions);
    EXPECT_NE(Text.find("nd_fixture_351(uint64_t rcx, uint64_t xmm1_0)\n"),
              std::string::npos)
        << Text;
    EXPECT_NE(Text.find("nd_fixture_352(void *rcx, uint64_t xmm1_0)\n"),
              std::string::npos)
        << Text;
    EXPECT_NE(Text.find("nd_fixture_353(rcx, xmm1_0)"), std::string::npos)
        << Text;
    if (Stub)
      EXPECT_NE(Text.find("nd_fixture_355(void *rcx, uint64_t xmm1_0)\n"),
                std::string::npos)
          << Text;
  }
}

TEST(FastDecompile, PropagatesOnlyCountedWin64PositionsAsImplied) {
  // The store through R9 counts four positions. It does not read RDX.
  // When the final conversion reveals XMM1, both earlier jumps must
  // pass it in position 1, including the jump that supplies RCX from R8.
  constexpr uint8_t Code[] = {0x4c, 0x89, 0xc1, 0xeb, 3,    0xcc, 0xcc, 0xcc,
                              0x41, 0x89, 0x09, 0xeb, 3,    0xcc, 0xcc, 0xcc,
                              0xeb, 6,    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
                              0xf2, 0x0f, 0x2c, 0xc1, 0x01, 0xc8, 0xc3};
  const auto Image =
      win64Caller(Code, /*Console=*/3, "nd_fixture_350", "nd_fixture_356");
  const std::string Text =
      fasttest::decompile(Image, {{0x401000, "nd_fixture_357"},
                                  {0x401008, "nd_fixture_358"},
                                  {0x401010, "nd_fixture_359"},
                                  {0x401018, "nd_fixture_360"}});
  for (const char *Heading : {"nd_fixture_357(uint64_t rcx, uint64_t xmm1_0, "
                              "uint64_t r8, uint32_t *r9)\n",
                              "nd_fixture_358(uint32_t rcx, uint64_t xmm1_0, "
                              "uint64_t r8, uint32_t *r9)\n",
                              "return nd_fixture_358(r8, xmm1_0, r8, r9);"})
    EXPECT_NE(Text.find(Heading), std::string::npos) << Heading << Text;
}

// What the Windows headers declare a routine takes outranks what its body
// reads. RtlCaptureContext stores every register to save it, none of them
// as an argument: it takes the address of the record. A caller that leaves
// the other registers as it found them passes that address alone, and does
// not take them itself. A call of KeSetEvent through its slot passes the
// three arguments it declares, though the caller also set a fourth
// register.
//   RtlCaptureContext: mov [rcx+8], rdx; mov [rcx+0x10], r8;
//                      mov [rcx+0x18], r9; movups [rcx+0x20], xmm0; ret
//   captures:          sub rsp, 0x28; call RtlCaptureContext;
//                      add rsp, 0x28; ret
//   sets_event:        sub rsp, 0x28; mov ecx, 1; mov edx, 2; mov r8d, 3;
//                      mov r9d, 4; call [KeSetEvent's slot];
//                      add rsp, 0x28; ret
TEST(FastDecompile, AWindowsPrototypeOutranksWhatTheBodyReads) {
  constexpr uint8_t Body[] = {
      0x48, 0x89, 0x51, 0x08, 0x4c, 0x89, 0x41, 0x10, 0x4c, 0x89, 0x49,
      0x18, 0x0f, 0x11, 0x41, 0x20, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48,
      0x83, 0xec, 0x28, 0xe8, 0xd7, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4,
      0x28, 0xc3, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xb9, 0x01, 0x00,
      0x00, 0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0x41, 0xb8, 0x03, 0x00,
      0x00, 0x00, 0x41, 0xb9, 0x04, 0x00, 0x00, 0x00, 0xff, 0x15, 0xb0,
      0x1f, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x28, 0xc3};
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = 0x140000000;
  Image.Entry = Image.Base + 0x1020;
  fasttest::mapBytes(Image, ".text", Image.Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Body), std::end(Body));
  static constexpr uint8_t Slot[8] = {};
  fasttest::mapBytes(Image, ".idata", Image.Base + 0x3000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "KeSetEvent", Image.Base + 0x3000);
  const std::string Text =
      fasttest::decompile(Image, {{Image.Base + 0x1000, "RtlCaptureContext"},
                                  {Image.Base + 0x1020, "captures"},
                                  {Image.Base + 0x1030, "sets_event"}});
  const std::string Capture = functionText(Text, "RtlCaptureContext");
  EXPECT_NE(Capture.find("RtlCaptureContext(void *rcx)\n"), std::string::npos)
      << Capture;
  const std::string Captures = functionText(Text, "captures");
  EXPECT_NE(Captures.find("captures(uint64_t rcx)\n"), std::string::npos)
      << Captures;
  EXPECT_NE(Captures.find("RtlCaptureContext(rcx);"), std::string::npos)
      << Captures;
  const std::string Sets = functionText(Text, "sets_event");
  EXPECT_NE(Sets.find("KeSetEvent(1, 2, 3)"), std::string::npos) << Sets;
  // The routine still stores the register it does not take.
  EXPECT_NE(Capture.find("= (uint128_t)xmm0_1 << 64 | xmm0_0;"),
            std::string::npos)
      << Capture;
  for (const std::string *Function : {&Captures, &Sets})
    EXPECT_EQ(Function->find("xmm"), std::string::npos) << *Function;
}

// The catalog says __libc_start_main takes seven integer arguments; the
// convention passes six in registers and the seventh in the word at the
// stack pointer, which here holds the address start returns to. A floating
// register that carries no argument of it is no seventh.
TEST(FastDecompile, ACatalogRoutinePassesItsSeventhArgumentOnTheStack) {
  //   start: mov edi, 1; mov esi, 2; mov edx, 3; mov ecx, 4; mov r8d, 5;
  //          mov r9d, 6; call [rip + slot]; ret
  constexpr uint8_t Bytes[] = {0xbf, 0x01, 0x00, 0x00, 0x00, 0xbe, 0x02, 0x00,
                               0x00, 0x00, 0xba, 0x03, 0x00, 0x00, 0x00, 0xb9,
                               0x04, 0x00, 0x00, 0x00, 0x41, 0xb8, 0x05, 0x00,
                               0x00, 0x00, 0x41, 0xb9, 0x06, 0x00, 0x00, 0x00,
                               0xff, 0x15, 0xda, 0x1f, 0x00, 0x00, 0xc3};
  constexpr va_t Start = 0x401000, Slot = 0x403000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Start;
  fasttest::mapBytes(Image, ".text", Start,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  static constexpr uint8_t Got[8] = {};
  fasttest::mapBytes(Image, ".got", Slot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Got), std::end(Got));
  fasttest::bindImport(Image, "__libc_start_main", Slot);
  const std::string Function =
      functionText(fasttest::decompile(Image, {{Start, "start"}}), "start");
  EXPECT_NE(
      Function.find("__libc_start_main(1, 2, 3, 4, 5, 6, return_address)"),
      std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("xmm"), std::string::npos) << Function;
}

} // namespace
