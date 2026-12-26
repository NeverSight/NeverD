//===- FastCallArgumentTests.cpp - What a call of an unknown function passes -//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast route lists as the arguments of a call through a pointer,
/// where nothing says what the function called takes: which of the argument
/// registers the code set for the call, and which only hold what they were
/// used for before it.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x140001000;

// Windows x64 functions, each on a boundary of 16 bytes:
//
//   keeps_and_passes: mov (%rcx), %rax; mov 8(%rcx), %edx;
//                     mov %edx, 0x10(%rcx); jmp *0x20(%rax)
//   tests_and_passes: mov 8(%rcx), %rdx; test %rdx, %rdx; je done;
//                     mov (%rcx), %rax; jmp *0x28(%rax); done: ret
//   uses_before:      mov 8(%rcx), %rdx; mov %rdx, 0x10(%rcx);
//                     cmpl $0, 0x18(%rcx); je done; mov (%rcx), %rax;
//                     jmp *0x30(%rax); done: ret
//   sets_before:      mov 8(%rcx), %edx; mov 0xc(%rcx), %r8d;
//                     mov 0x10(%rcx), %r9; test %r9, %r9; je done;
//                     mov (%rcx), %rax; jmp *0x38(%rax); done: ret
//   picks_float:      mov 8(%rcx), %rdx; movss 4(%rdx), %xmm1;
//                     mov (%rcx), %rax; jmp *0x40(%rax)
//   calls_twice:      push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                     call *8(%rcx); test %eax, %eax; je done;
//                     call *0x10(%rbx); done: add $0x20, %rsp; pop %rbx; ret
//   leaves_a_gap:     push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                     call *8(%rcx); xor %r8d, %r8d; mov %rbx, %rcx;
//                     call *0x18(%rbx); add $0x20, %rsp; pop %rbx; ret
//   keeps_registers:  mov (%rcx), %eax; ret
//   starts_over:      push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                     xor %edx, %edx; call keeps_registers; mov %rbx, %rcx;
//                     call *0x20(%rbx); add $0x20, %rsp; pop %rbx; ret
//   sets_a_byte:      push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                     mov $1, %dl; call *8(%rcx); mov 0x10(%rbx), %rcx;
//                     add $0x20, %rsp; pop %rbx; jmp reads_two
//   reads_two:        mov (%rcx), %rax; add (%rdx), %rax; ret
constexpr uint8_t WindowsCode[] = {
    0x48, 0x8b, 0x01, 0x8b, 0x51, 0x08, 0x89, 0x51, 0x10, 0xff, 0x60, 0x20,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x51, 0x08, 0x48, 0x85, 0xd2, 0x74,
    0x06, 0x48, 0x8b, 0x01, 0xff, 0x60, 0x28, 0xc3, 0x48, 0x8b, 0x51, 0x08,
    0x48, 0x89, 0x51, 0x10, 0x83, 0x79, 0x18, 0x00, 0x74, 0x06, 0x48, 0x8b,
    0x01, 0xff, 0x60, 0x30, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x8b, 0x51, 0x08, 0x44, 0x8b, 0x41, 0x0c, 0x4c,
    0x8b, 0x49, 0x10, 0x4d, 0x85, 0xc9, 0x74, 0x06, 0x48, 0x8b, 0x01, 0xff,
    0x60, 0x38, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x8b, 0x51, 0x08, 0xf3, 0x0f, 0x10, 0x4a, 0x04, 0x48, 0x8b, 0x01,
    0xff, 0x60, 0x40, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb,
    0xff, 0x51, 0x08, 0x85, 0xc0, 0x74, 0x03, 0xff, 0x53, 0x10, 0x48, 0x83,
    0xc4, 0x20, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb, 0xff, 0x51, 0x08, 0x45,
    0x31, 0xc0, 0x48, 0x89, 0xd9, 0xff, 0x53, 0x18, 0x48, 0x83, 0xc4, 0x20,
    0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x8b, 0x01, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb, 0x31, 0xd2, 0xe8, 0xe1,
    0xff, 0xff, 0xff, 0x48, 0x89, 0xd9, 0xff, 0x53, 0x20, 0x48, 0x83, 0xc4,
    0x20, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec,
    0x20, 0x48, 0x89, 0xcb, 0xb2, 0x01, 0xff, 0x51, 0x08, 0x48, 0x8b, 0x4b,
    0x10, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xe9, 0x05, 0x00, 0x00, 0x00, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x01, 0x48, 0x03, 0x02, 0xc3,
};

const std::vector<std::pair<va_t, std::string>> WindowsFunctions = {
    {Base + 0x0, "keeps_and_passes"}, {Base + 0x10, "tests_and_passes"},
    {Base + 0x20, "uses_before"},     {Base + 0x40, "sets_before"},
    {Base + 0x60, "picks_float"},     {Base + 0x70, "calls_twice"},
    {Base + 0x90, "leaves_a_gap"},    {Base + 0xb0, "keeps_registers"},
    {Base + 0xc0, "starts_over"},     {Base + 0xe0, "sets_a_byte"},
    {Base + 0x100, "reads_two"}};

// The same, where the eighth instruction of the first two is the only one that
// reads an argument register, for a store in one and for a jump in the other.
// The largest function is read first:
//
//   stores_two:       mov $1, %eax; imul $3, %eax, %eax, and by 5, 7, 9, 11
//                     and 13; mov %rdx, (%rcx); add $0x1234567, %eax, three
//                     times; ret
//   jumps_by_table:   sub $0x28, %rsp; call finds; test %rax, %rax;
//                     je none; mov (%rax), %rdx; mov %rax, %rcx;
//                     add $0x28, %rsp; jmp *0x18(%rdx);
//                     none: xor %eax, %eax; add $0x28, %rsp; ret
//   finds:            mov (%rcx), %rax; ret
constexpr uint8_t InTurnCode[] = {
    0xb8, 0x01, 0x00, 0x00, 0x00, 0x6b, 0xc0, 0x03, 0x6b, 0xc0, 0x05, 0x6b,
    0xc0, 0x07, 0x6b, 0xc0, 0x09, 0x6b, 0xc0, 0x0b, 0x6b, 0xc0, 0x0d, 0x48,
    0x89, 0x11, 0x05, 0x67, 0x45, 0x23, 0x01, 0x05, 0x67, 0x45, 0x23, 0x01,
    0x05, 0x67, 0x45, 0x23, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0xe8, 0x27, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0,
    0x74, 0x0d, 0x48, 0x8b, 0x10, 0x48, 0x89, 0xc1, 0x48, 0x83, 0xc4, 0x28,
    0xff, 0x62, 0x18, 0x31, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x8b, 0x01, 0xc3};

const std::vector<std::pair<va_t, std::string>> InTurnFunctions = {
    {Base + 0x0, "stores_two"},
    {Base + 0x30, "jumps_by_table"},
    {Base + 0x60, "finds"}};

// System V x86-64 functions, laid out alike:
//
//   calls_twice:      push %rbx; mov %rdi, %rbx; call *8(%rdi);
//                     test %eax, %eax; je done; call *0x10(%rbx);
//                     done: pop %rbx; ret
//   calls_and_jumps:  push %rbx; mov %rdi, %rbx; call *8(%rdi);
//                     test %eax, %eax; je done; mov 0x10(%rbx), %rdi;
//                     pop %rbx; jmp takes_two; done: pop %rbx; ret
//   takes_two:        mov (%rdi), %rax; add (%rsi), %rax; ret
constexpr uint8_t SystemVCode[] = {
    0x53, 0x48, 0x89, 0xfb, 0xff, 0x57, 0x08, 0x85, 0xc0, 0x74, 0x03,
    0xff, 0x53, 0x10, 0x5b, 0xc3, 0x53, 0x48, 0x89, 0xfb, 0xff, 0x57,
    0x08, 0x85, 0xc0, 0x74, 0x0a, 0x48, 0x8b, 0x7b, 0x10, 0x5b, 0xe9,
    0x0b, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x07, 0x48, 0x03, 0x06, 0xc3,
};

const std::vector<std::pair<va_t, std::string>> SystemVFunctions = {
    {Base + 0x0, "calls_twice"},
    {Base + 0x10, "calls_and_jumps"},
    {Base + 0x30, "takes_two"}};

std::string decompile(BinaryFormat Format, llvm::ArrayRef<uint8_t> Code,
                      const std::vector<std::pair<va_t, std::string>> &Listed) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = Format;
  Image.Base = 0x140000000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  return fasttest::decompile(Image, Listed);
}

std::string windowsText() {
  return decompile(BinaryFormat::COFF, WindowsCode, WindowsFunctions);
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<llvm::StringRef> Parts) {
  const std::string Function = functionText(Text, Name);
  for (llvm::StringRef Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part.str() << '\n'
        << Function;
}

// A value the code both stores and leaves in the next argument register is
// passed, and so is one it only compared before the call.
TEST(FastCallArguments, AValueKeptOrTestedIsPassed) {
  const std::string Text = windowsText();
  expectHas(Text, "keeps_and_passes",
            {"v1 = *(uint32_t *)(rcx + 8);", "0x20))(rcx, v1)"});
  expectHas(Text, "tests_and_passes", {"0x28))(rcx, rdx)"});
}

// Registers set before a branch are passed where nothing read them since;
// one whose value was put to use is not, nor, in the last position, one that
// was compared.
TEST(FastCallArguments, WhatWasSetForAnotherUseIsNotPassed) {
  const std::string Text = windowsText();
  expectHas(Text, "uses_before", {"0x30))(rcx)"});
  expectHas(Text, "sets_before", {"0x38))(rcx, rdx, r8)"});
}

// Of a position's two registers, the one set for the call has the argument;
// where neither was, the integer one the function was itself passed.
TEST(FastCallArguments, APositionIsReadFromTheRegisterSetForIt) {
  const std::string Text = windowsText();
  expectHas(Text, "picks_float", {"0x40))(rcx, *(uint32_t *)(*(uint64_t *)"});
  expectHas(Text, "calls_twice", {"(rcx + 8))(rcx);"});
}

// A register past an empty position is passed where nothing else reads what
// was set there.
TEST(FastCallArguments, AnEmptyPositionHidesNoneAfterIt) {
  expectHas(windowsText(), "leaves_a_gap", {"0x18))(rcx, /* r8 */ 0)"});
}

// A call takes what was set for it: what the code set before an earlier one
// is not passed again, though that call leaves the register alone.
TEST(FastCallArguments, WhatWasSetForAnEarlierCallIsNotPassed) {
  expectHas(windowsText(), "starts_over", {"0x20))(rcx)"});
}

// A register a call on the way may have changed does not hold what the
// function was passed: it is no argument of a later call, nor a parameter
// of the function where the one called reads it.
TEST(FastCallArguments, WhatACallMayHaveChangedIsNotPassedOn) {
  expectHas(windowsText(), "calls_twice", {"0x10))();"});
  const std::string Text =
      decompile(BinaryFormat::ELF, SystemVCode, SystemVFunctions);
  expectHas(Text, "calls_twice", {"calls_twice(void *rdi)", "0x10))();"});
  expectHas(Text, "calls_and_jumps",
            {"calls_and_jumps(void *rdi)",
             "takes_two(*(uint64_t *)(rbx + 0x10), __left_by_call(rsi))"});
}

// What a function passes does not depend on the one read before it: the table
// of the object it calls through is no argument of the call, whatever the
// instruction in the same place of the last function did.
TEST(FastCallArguments, NothingIsLeftOfTheFunctionReadBefore) {
  const std::string Text =
      decompile(BinaryFormat::COFF, InTurnCode, InTurnFunctions);
  expectHas(Text, "jumps_by_table", {"0x18))(rax); // jumps there"});
}

// Nor does the low byte the code set for that call, which was all of a
// narrow argument there. The register holds what the call left.
TEST(FastCallArguments, AByteSetForAnEarlierCallIsNotPassedOn) {
  expectHas(windowsText(), "sets_a_byte",
            {"(rcx + 8))(rcx, 1);", "v1 = __second_result();",
             "reads_two(*(uint64_t *)(rcx + 0x10), v1)"});
}

} // namespace
