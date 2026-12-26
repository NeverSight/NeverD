//===- FastSystemInstructionTests.cpp - Results in several registers -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile route writes for x86 instructions that leave
/// their results in several registers: a counter in EDX and EAX is one
/// number, and each other result is called by its register.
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
//   counter:          rdtsc; shlq $32, %rdx; orq %rdx, %rax; ret
//   counter_low:      rdtsc; movl %eax, %eax; ret
//   counter_high:     rdtsc; movl %edx, %eax; ret
//   counter_and_core: movq %rcx, %r8; rdtscp; movl %ecx, (%r8);
//                     shlq $32, %rdx; orq %rdx, %rax; ret
//   enabled_state:    xorl %ecx, %ecx; xgetbv; shlq $32, %rdx;
//                     orq %rdx, %rax; ret
//   identify:         pushq %rbx; movq %rdx, %r8; movl %ecx, %eax;
//                     xorl %ecx, %ecx; cpuid; movl %eax, (%r8);
//                     movl %ebx, 4(%r8); movl %ecx, 8(%r8);
//                     movl %edx, 12(%r8); popq %rbx; ret
//   features:         pushq %rbx; movl $1, %eax; xorl %ecx, %ecx; cpuid;
//                     movl %edx, %eax; popq %rbx; ret
constexpr uint8_t WindowsCode[] = {
    0x0f, 0x31, 0x48, 0xc1, 0xe2, 0x20, 0x48, 0x09, 0xd0, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x31, 0x89, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x31, 0x89, 0xd0,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x49, 0x89, 0xc8, 0x0f, 0x01, 0xf9, 0x41, 0x89, 0x08, 0x48, 0xc1, 0xe2,
    0x20, 0x48, 0x09, 0xd0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x31, 0xc9, 0x0f, 0x01,
    0xd0, 0x48, 0xc1, 0xe2, 0x20, 0x48, 0x09, 0xd0, 0xc3, 0xcc, 0xcc, 0xcc,
    0x53, 0x49, 0x89, 0xd0, 0x89, 0xc8, 0x31, 0xc9, 0x0f, 0xa2, 0x41, 0x89,
    0x00, 0x41, 0x89, 0x58, 0x04, 0x41, 0x89, 0x48, 0x08, 0x41, 0x89, 0x50,
    0x0c, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0xb8, 0x01, 0x00,
    0x00, 0x00, 0x31, 0xc9, 0x0f, 0xa2, 0x89, 0xd0, 0x5b, 0xc3,
};

const std::vector<std::pair<va_t, std::string>> WindowsFunctions = {
    {Base + 0x0, "counter"},        {Base + 0x10, "counter_low"},
    {Base + 0x20, "counter_high"},  {Base + 0x30, "counter_and_core"},
    {Base + 0x50, "enabled_state"}, {Base + 0x60, "identify"},
    {Base + 0x80, "features"}};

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

// The number is what C's function for the instruction returns, whole where
// the code joins its halves and by the half where it takes one.
TEST(FastSystemInstruction, ReadsACounterOfTwoRegistersAsOneNumber) {
  const std::string Text = text();
  expectHas(Text, "counter", {"uint64_t v1 = __rdtsc();", "return v1;"});
  expectHas(Text, "counter_low", {"return (uint32_t)v1;"});
  expectHas(Text, "counter_high", {"return (uint32_t)(v1 >> 32);"});
  expectHas(Text, "enabled_state", {"uint64_t v1 = _xgetbv(0);", "return v1;"});
  EXPECT_EQ(Text.find("__second_result"), std::string::npos) << Text;
}

/// What the variable that is given \p Result's value is called in
/// \p Function.
std::string nameOf(const std::string &Function, const std::string &Result) {
  const size_t At = Function.find(" = " + Result + "(");
  EXPECT_NE(At, std::string::npos) << Result << "\n" << Function;
  if (At == std::string::npos)
    return {};
  const size_t Start = Function.rfind(' ', At - 1) + 1;
  return Function.substr(Start, At - Start);
}

// The third result of RDTSCP is none of the number's halves.
TEST(FastSystemInstruction, KeepsAResultBesideACounterApart) {
  const std::string Text = text();
  const std::string Function = functionText(Text, "counter_and_core");
  const std::string Counter = nameOf(Function, "__rdtscp"),
                    Core = nameOf(Function, "__result_ecx");
  EXPECT_NE(Counter, Core) << Function;
  expectHas(Text, "counter_and_core",
            {("uint64_t " + Counter + " = ").c_str(),
             ("uint32_t " + Core + " = ").c_str(),
             ("*(uint32_t *)rcx = " + Core + ";").c_str(),
             ("return " + Counter + ";").c_str()});
}

// CPUID gives four numbers, each in a register of its own.
TEST(FastSystemInstruction, CallsEachOtherResultByItsRegister) {
  const std::string Text = text();
  const std::string Identify = functionText(Text, "identify");
  const std::string Third = nameOf(Identify, "__result_ecx"),
                    Fourth = nameOf(Identify, "__result_edx");
  expectHas(
      Text, "identify",
      {("*(uint32_t *)rdx = " + nameOf(Identify, "__cpuid") + ";").c_str(),
       ("*(uint32_t *)(rdx + 4) = " + nameOf(Identify, "__result_ebx") + ";")
           .c_str(),
       ("*(uint32_t *)(rdx + 8) = " + Third + ";").c_str(),
       ("*(uint32_t *)(rdx + 0xc) = " + Fourth + ";").c_str()});
  EXPECT_NE(Third, Fourth) << Identify;
  expectHas(Text, "features", {"uint32_t v1 = __result_edx();", "return v1;"});
}
