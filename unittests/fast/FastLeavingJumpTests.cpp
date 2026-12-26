//===- FastLeavingJumpTests.cpp - Jumps to other functions on a test -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile route writes for a conditional jump to another
/// function: a call in tail position on the path the condition takes, with
/// the arguments that function takes and the result it returns, like any
/// jump there.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x140001000;

// Win64 functions, each on a boundary of 16 bytes:
//
//   forwards:      testq %rcx, %rcx; jne takes; xorl %eax, %eax; ret
//   forwards_both: movl $1, %r8d; testq %rcx, %rcx; jne takes;
//                  movq %rdx, %rcx; jmp tells
//   tells:         movq (%rcx), %rax; ret
//   takes:         movq %rdx, (%rcx); movq %r8, 8(%rcx); movl $1, %eax; ret
constexpr uint8_t WindowsCode[] = {
    0x48, 0x85, 0xc9, 0x75, 0x2b, 0x31, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x41, 0xb8, 0x01, 0x00, 0x00, 0x00,
    0x48, 0x85, 0xc9, 0x75, 0x15, 0x48, 0x89, 0xd1, 0xeb, 0x00, 0x48,
    0x8b, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x89, 0x11, 0x4c, 0x89, 0x41, 0x08,
    0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3,
};

const std::vector<std::pair<va_t, std::string>> WindowsFunctions = {
    {Base + 0x0, "forwards"},
    {Base + 0x10, "forwards_both"},
    {Base + 0x20, "tells"},
    {Base + 0x30, "takes"}};

std::string text() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(WindowsCode), std::end(WindowsCode));
  fasttest::setFormat(Image, BinaryFormat::COFF);
  return fasttest::decompile(Image, WindowsFunctions);
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Function;
}

} // namespace

// What the function jumped to takes, the one that jumps there takes too, and
// it returns what that one returns.
TEST(FastLeavingJump, PassesArgumentsAndReturnsTheResult) {
  expectHas(text(), "forwards",
            {"forwards(void *rcx, uint64_t rdx, uint64_t r8)",
             "if (rcx == 0) {\n        return 0;",
             "return takes(rcx, rdx, r8); // jumps there"});
}

// Each way out passes what its own function takes.
TEST(FastLeavingJump, EachWayOutHasItsOwnArguments) {
  const std::string Text = text();
  expectHas(Text, "forwards_both",
            {"forwards_both(void *rcx, void *rdx)",
             "if (rcx == 0) {\n        return tells(rdx); // jumps there",
             "return takes(rcx, rdx, 1); // jumps there"});
  EXPECT_EQ(Text.find("// another function"), std::string::npos) << Text;
}
