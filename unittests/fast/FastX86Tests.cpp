//===- FastX86Tests.cpp - Fast decompile route on 32-bit x86
//---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled image of 32-bit x86
/// code: what differs there from the 64-bit code of FastDecompileTests.cpp.
/// Arguments are passed on the stack, and a callee may take them off as it
/// returns; a function of the image may be passed some in eax, edx and ecx
/// instead; and position-independent code takes its own address with a
/// call, of the next instruction or of a routine that gives the address
/// back in a register.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x10000:
//
//   add_one:         mov 4(%esp), %eax; add $1, %eax; ret
//   calls:           push $5; call add_one; add $4, %esp; add $2, %eax; ret
//   pops:            mov 4(%esp), %eax; add 8(%esp), %eax; ret $8
//   calls_pops:      push $2; push $1; call pops; ret
//   tail:            jmp add_one
//   takes_registers: lea 1(%eax,%edx), %eax; ret
//   calls_registers: mov $3, %eax; mov $4, %edx; call takes_registers; ret
//   takes_ecx:       lea 1(%ecx), %eax; ret
//   calls_ecx:       mov $7, %ecx; call takes_ecx; ret
//   own_address:     call next; next: pop %eax; add $(word - next), %eax;
//                    mov (%eax), %eax; ret
//   gives_ebx:       mov (%esp), %ebx; ret
//   uses_gives:      push %ebx; call gives_ebx; here: add $(word - here), %ebx;
//                    mov (%ebx), %eax; pop %ebx; ret
//   takes_address:   lea 8(%esp), %eax; push %eax; call add_one;
//                    add $4, %esp; ret
//   unbalanced:      sub $4, %esp; ret
//   disagrees:       test %eax, %eax; je 3f; ret $4; 3: ret
//   calls_disagrees: call disagrees; ret
//   stub_puts:       jmp *4(%ebx)
//   calls_stub:      push $1; call stub_puts; add $4, %esp; ret
//   reg_pops:        push $2; push %eax; call pops; ret
//   calls_reg_pops:  mov $9, %eax; call reg_pops; ret
//   calls_pointer:   mov 4(%esp), %eax; mov $5, %edx; call *%eax; ret
//   tail_pops:       jmp pops
//   calls_tail_pops: push $2; push $1; call tail_pops; ret
//   room:            push %ecx; mov $1, %eax; add $4, %esp; ret
//   guarded:         sub $12, %esp; mov %gs:0x14, %eax; mov %eax, 8(%esp);
//                    mov 16(%esp), %eax; mov %eax, (%esp); call add_one;
//                    mov 8(%esp), %edx; sub %gs:0x14, %edx; jne 4f;
//                    add $12, %esp; ret; 4: call __stack_chk_fail_local
//   __stack_chk_fail_local: ud2
//   keeps_word:      push $5; call add_one; pop %edx; add %edx, %eax; ret
//   stub_pow:        jmp *8(%ebx)
//   calls_pow:       sub $16, %esp; movl $0, (%esp); movl $0x40000000, 4(%esp);
//                    movl $0, 8(%esp); movl $0x40080000, 12(%esp);
//                    call stub_pow; add $16, %esp; ret
//   takes_three:     mov 4(%esp), %eax; add 8(%esp), %eax; add 12(%esp), %eax;
//                    ret
//   calls_with_struct: sub $16, %esp; movl $7, 8(%esp); movl $8, 12(%esp);
//                    lea 8(%esp), %eax; mov %eax, (%esp); movl $9, 4(%esp);
//                    mov 20(%esp), %eax; call *%eax; add $16, %esp; ret
//   passes_address_of_word: sub $12, %esp; lea 4(%esp), %eax;
//                    mov %eax, (%esp); movl $5, 4(%esp); movl $6, 8(%esp);
//                    call takes_three; add $12, %esp; ret
//   stub_llabs:      jmp *12(%ebx)
//   calls_llabs:     push $0; push $5; call stub_llabs; add $8, %esp; ret
//   switch_pic:      call next; next: pop %ecx; add $(word - next), %ecx;
//                    mov 4(%esp), %eax; cmp $2, %eax; ja 9f;
//                    mov (table - word)(%ecx,%eax,4), %edx; add %ecx, %edx;
//                    jmp *%edx; mov $10, %eax; ret; mov $20, %eax; ret;
//                    mov $30, %eax; ret; 9: xor %eax, %eax; ret
//   switch_x87:      the same with two cases, of which the second is
//                    fld1; fstp %st(0); mov $20, %eax; ret
//
// and at 0x20000 a word of data, then the slots the loader binds to puts,
// to pow and to llabs; at 0x30000, in memory that is only read, the two
// jump tables, whose entries count from the word of data.
constexpr uint8_t Code[] = {
    0x8b, 0x44, 0x24, 0x04, 0x83, 0xc0, 0x01, 0xc3, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x05, 0xe8, 0xe9, 0xff, 0xff, 0xff, 0x83,
    0xc4, 0x04, 0x83, 0xc0, 0x02, 0xc3, 0x66, 0x90, 0x8b, 0x44, 0x24, 0x04,
    0x03, 0x44, 0x24, 0x08, 0xc2, 0x08, 0x00, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x6a, 0x02, 0x6a, 0x01, 0xe8, 0xe7, 0xff, 0xff, 0xff, 0xc3, 0x8d, 0xb6,
    0x00, 0x00, 0x00, 0x00, 0xeb, 0xbe, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x8d, 0x44, 0x10, 0x01,
    0xc3, 0x8d, 0x76, 0x00, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0xb8, 0x03, 0x00, 0x00, 0x00, 0xba, 0x04, 0x00, 0x00, 0x00, 0xe8, 0xe1,
    0xff, 0xff, 0xff, 0xc3, 0x8d, 0x41, 0x01, 0xc3, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0xb9, 0x07, 0x00, 0x00,
    0x00, 0xe8, 0xe6, 0xff, 0xff, 0xff, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x58, 0x05, 0x6b, 0xff, 0x00, 0x00, 0x8b,
    0x00, 0xc3, 0x66, 0x90, 0x8b, 0x1c, 0x24, 0xc3, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x53, 0xe8, 0xea, 0xff,
    0xff, 0xff, 0x81, 0xc3, 0x4a, 0xff, 0x00, 0x00, 0x8b, 0x03, 0x5b, 0xc3,
    0x8d, 0x44, 0x24, 0x08, 0x50, 0xe8, 0x36, 0xff, 0xff, 0xff, 0x83, 0xc4,
    0x04, 0xc3, 0x66, 0x90, 0x83, 0xec, 0x04, 0xc3, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x74, 0x03,
    0xc2, 0x04, 0x00, 0xc3, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0xe8, 0xeb, 0xff, 0xff, 0xff, 0xc3, 0x66, 0x90, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0xff, 0x63, 0x04, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x6a, 0x01, 0xe8, 0xe9,
    0xff, 0xff, 0xff, 0x83, 0xc4, 0x04, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x6a, 0x02, 0x50, 0xe8, 0xf8, 0xfe, 0xff, 0xff, 0xc3, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0xb8, 0x09, 0x00, 0x00, 0x00, 0xe8, 0xe6, 0xff,
    0xff, 0xff, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00, 0x8b, 0x44, 0x24, 0x04,
    0xba, 0x05, 0x00, 0x00, 0x00, 0xff, 0xd0, 0xc3, 0x8d, 0x74, 0x26, 0x00,
    0xe9, 0xcb, 0xfe, 0xff, 0xff, 0x8d, 0x76, 0x00, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x02, 0x6a, 0x01, 0xe8, 0xe7, 0xff, 0xff,
    0xff, 0xc3, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00, 0x51, 0xb8, 0x01, 0x00,
    0x00, 0x00, 0x83, 0xc4, 0x04, 0xc3, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00,
    0x83, 0xec, 0x0c, 0x65, 0xa1, 0x14, 0x00, 0x00, 0x00, 0x89, 0x44, 0x24,
    0x08, 0x8b, 0x44, 0x24, 0x10, 0x89, 0x04, 0x24, 0xe8, 0x67, 0xfe, 0xff,
    0xff, 0x8b, 0x54, 0x24, 0x08, 0x65, 0x2b, 0x15, 0x14, 0x00, 0x00, 0x00,
    0x75, 0x04, 0x83, 0xc4, 0x0c, 0xc3, 0xe8, 0x01, 0x00, 0x00, 0x00, 0x90,
    0x0f, 0x0b, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x05, 0xe8, 0x39, 0xfe, 0xff, 0xff, 0x5a,
    0x01, 0xd0, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00, 0xff, 0x63, 0x08, 0x2e,
    0x8d, 0x74, 0x26, 0x00, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0x83, 0xec, 0x10, 0xc7, 0x04, 0x24, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x44,
    0x24, 0x04, 0x00, 0x00, 0x00, 0x40, 0xc7, 0x44, 0x24, 0x08, 0x00, 0x00,
    0x00, 0x00, 0xc7, 0x44, 0x24, 0x0c, 0x00, 0x00, 0x08, 0x40, 0xe8, 0xc9,
    0xff, 0xff, 0xff, 0x83, 0xc4, 0x10, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x8b, 0x44, 0x24, 0x04, 0x03, 0x44, 0x24, 0x08, 0x03, 0x44, 0x24, 0x0c,
    0xc3, 0x8d, 0x76, 0x00, 0x83, 0xec, 0x10, 0xc7, 0x44, 0x24, 0x08, 0x07,
    0x00, 0x00, 0x00, 0xc7, 0x44, 0x24, 0x0c, 0x08, 0x00, 0x00, 0x00, 0x8d,
    0x44, 0x24, 0x08, 0x89, 0x04, 0x24, 0xc7, 0x44, 0x24, 0x04, 0x09, 0x00,
    0x00, 0x00, 0x8b, 0x44, 0x24, 0x14, 0xff, 0xd0, 0x83, 0xc4, 0x10, 0xc3,
    0x8d, 0x74, 0x26, 0x00, 0x83, 0xec, 0x0c, 0x8d, 0x44, 0x24, 0x04, 0x89,
    0x04, 0x24, 0xc7, 0x44, 0x24, 0x04, 0x05, 0x00, 0x00, 0x00, 0xc7, 0x44,
    0x24, 0x08, 0x06, 0x00, 0x00, 0x00, 0xe8, 0xa1, 0xff, 0xff, 0xff, 0x83,
    0xc4, 0x0c, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0xff, 0x63, 0x0c, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x6a, 0x00, 0x6a, 0x05,
    0xe8, 0xe7, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x08, 0xc3, 0x8d, 0x76, 0x00,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x59, 0x81, 0xc1, 0x5b, 0xfd, 0x00, 0x00,
    0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x02, 0x77, 0x1d, 0x8b, 0x94, 0x81,
    0x00, 0x00, 0x01, 0x00, 0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x1e, 0x00, 0x00,
    0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x8d, 0x76, 0x00, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x59, 0x81, 0xc1,
    0x1b, 0xfd, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77,
    0x1b, 0x8b, 0x94, 0x81, 0x0c, 0x00, 0x01, 0x00, 0x01, 0xca, 0xff, 0xe2,
    0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xd9, 0xe8, 0xdd, 0xd8, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3,
};
constexpr uint8_t Data[] = {
    0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
constexpr uint8_t Table[] = {
    0xc0, 0x02, 0xff, 0xff, 0xc6, 0x02, 0xff, 0xff, 0xcc, 0x02,
    0xff, 0xff, 0x00, 0x03, 0xff, 0xff, 0x06, 0x03, 0xff, 0xff,
};

constexpr va_t Text = 0x10000, DataAt = 0x20000, TableAt = 0x30000;
constexpr va_t AddOne = 0x10000, Calls = 0x10010, Pops = 0x10020,
               CallsPops = 0x10030, Tail = 0x10040, TakesRegisters = 0x10050,
               CallsRegisters = 0x10060, TakesECX = 0x10070, CallsECX = 0x10080,
               OwnAddress = 0x10090, GivesEBX = 0x100a0, UsesGives = 0x100b0,
               TakesAddress = 0x100c0, Unbalanced = 0x100d0,
               Disagrees = 0x100e0, CallsDisagrees = 0x100f0,
               StubPuts = 0x10100, CallsStub = 0x10110, RegPops = 0x10120,
               CallsRegPops = 0x10130, CallsPointer = 0x10140,
               TailPops = 0x10150, CallsTailPops = 0x10160, Room = 0x10170,
               Guarded = 0x10180, FailLocal = 0x101b0, KeepsWord = 0x101c0,
               StubPow = 0x101d0, CallsPow = 0x101e0, TakesThree = 0x10210,
               CallsWithStruct = 0x10220, PassesAddressOfWord = 0x10250,
               StubLlabs = 0x10280, CallsLlabs = 0x10290, SwitchPIC = 0x102a0,
               SwitchX87 = 0x102e0;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".data", DataAt,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  fasttest::mapBytes(Image, ".rodata", TableAt, SegmentFlags::Readable,
                     std::begin(Table), std::end(Table));
  // The loader knows the stub of an import by where it stands.
  fasttest::bindImport(Image, "puts", DataAt + 4);
  Image.recordImportStub(StubPuts, 0);
  fasttest::bindImport(Image, "pow", DataAt + 8);
  Image.recordImportStub(StubPow, 1);
  fasttest::bindImport(Image, "llabs", DataAt + 12);
  Image.recordImportStub(StubLlabs, 2);
  return Image;
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(),
                             {{AddOne, "add_one"},
                              {Calls, "calls"},
                              {Pops, "pops"},
                              {CallsPops, "calls_pops"},
                              {Tail, "tail"},
                              {TakesRegisters, "takes_registers"},
                              {CallsRegisters, "calls_registers"},
                              {TakesECX, "takes_ecx"},
                              {CallsECX, "calls_ecx"},
                              {OwnAddress, "own_address"},
                              {GivesEBX, "gives_ebx"},
                              {UsesGives, "uses_gives"},
                              {TakesAddress, "takes_address"},
                              {Unbalanced, "unbalanced"},
                              {Disagrees, "disagrees"},
                              {CallsDisagrees, "calls_disagrees"},
                              {StubPuts, "stub_puts"},
                              {CallsStub, "calls_stub"},
                              {RegPops, "reg_pops"},
                              {CallsRegPops, "calls_reg_pops"},
                              {CallsPointer, "calls_pointer"},
                              {TailPops, "tail_pops"},
                              {CallsTailPops, "calls_tail_pops"},
                              {Room, "room"},
                              {Guarded, "guarded"},
                              {FailLocal, "__stack_chk_fail_local"},
                              {KeepsWord, "keeps_word"},
                              {StubPow, "stub_pow"},
                              {CallsPow, "calls_pow"},
                              {TakesThree, "takes_three"},
                              {CallsWithStruct, "calls_with_struct"},
                              {PassesAddressOfWord, "passes_address_of_word"},
                              {StubLlabs, "stub_llabs"},
                              {CallsLlabs, "calls_llabs"},
                              {SwitchPIC, "switch_pic"},
                              {SwitchX87, "switch_x87"}});
}

// Arguments are read from the stack right above the address the call
// returns to: the heading names the slots, and a call lists the words it
// passes, the one at the stack pointer first. The stores that put them
// there are not written beside the call.
TEST(FastX86, ListsArgumentsPassedOnTheStack) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("add_one(uint32_t stack_4)"), std::string::npos)
      << Text;
  EXPECT_NE(Callee.find("return stack_4 + 1;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "calls");
  EXPECT_NE(Caller.find("calls()"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("uint32_t v1 = add_one(5);"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("return v1 + 2;"), std::string::npos) << Caller;
  EXPECT_EQ(Caller.find("local_"), std::string::npos) << Caller;
}

// A word the function reads back after the call is a variable of its
// frame like any other: its store stays in the text.
TEST(FastX86, KeepsTheStoreOfAPassedWordThatIsReadBack) {
  const std::string Function = functionText(decompile(), "keeps_word");
  EXPECT_NE(Function.find("local_4 = 5;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("uint32_t v1 = add_one(5);"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return v1 + local_4;"), std::string::npos)
      << Function;
}

// A return may take the function's arguments off the stack with it. The
// caller's stack pointer is then that much higher after the call, which
// is how its own return finds the stack where it started.
TEST(FastX86, FollowsWhatACalleeTakesOffTheStack) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "pops");
  EXPECT_NE(Callee.find("pops(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Text;
  const std::string Caller = functionText(Text, "calls_pops");
  EXPECT_NE(Caller.find("uint32_t v1 = pops(1, 2);"), std::string::npos)
      << Text;
  EXPECT_NE(Caller.find("return v1;"), std::string::npos) << Caller;
}

// A word a call lists is a value of the program, and its store is left
// out only where nothing else can reach the slot. A call through a
// pointer lists the words it shows, which here run on into a structure
// whose address is passed: every store stays beside the call.
TEST(FastX86, KeepsTheStoresOfShownWordsWhereAFrameAddressIsPassed) {
  const std::string Function = functionText(decompile(), "calls_with_struct");
  EXPECT_NE(Function.find("uint32_t v1 = (*stack_4)(&local_8, 9, 7, 8);"),
            std::string::npos)
      << Function;
  for (const char *Kept :
       {"local_8 = 7;", "local_4 = 8;", "local_10 = &local_8;", "local_c = 9;"})
    EXPECT_NE(Function.find(Kept), std::string::npos) << Kept << "\n"
                                                      << Function;
}

// Where the function called is known to take the words, an address that
// is passed reaches up from where it points: the stores of the words at
// and above it stay, and the store of the one below it is left out.
TEST(FastX86, KeepsTheStoresOfTakenWordsAtAndAboveAnAddressPassed) {
  const std::string Function =
      functionText(decompile(), "passes_address_of_word");
  EXPECT_NE(Function.find("uint32_t v1 = takes_three(&local_8, 5, 6);"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("local_8 = 5;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("local_4 = 6;"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("local_c"), std::string::npos) << Function;
}

// A function is first read before what its callees take off the stack is
// known, and left out where its stack pointer then does not come back. It
// is read again once that is known, in time for its own callers to be
// told what it takes: here an argument in a register, which a call passes
// only to a function known to take it.
TEST(FastX86, ReadsAFunctionAgainOnceItsCalleesStackEffectIsKnown) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "reg_pops");
  EXPECT_NE(Callee.find("reg_pops(uint32_t eax)"), std::string::npos) << Text;
  EXPECT_NE(Callee.find("uint32_t v1 = pops(eax, 2);"), std::string::npos)
      << Callee;
  EXPECT_NE(
      functionText(Text, "calls_reg_pops").find("uint32_t v1 = reg_pops(9);"),
      std::string::npos)
      << Text;
}

// A function whose returns take different amounts off the stack leaves
// its caller's stack pointer unknown, and one that returns with the stack
// pointer moved is not read under what a call was taken to do: both are
// left out with the reason.
TEST(FastX86, LeavesOutWhatMovesTheStackPointerUnknowably) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// unbalanced at 0x100D0 is left out: the stack "
                      "pointer at the return at 0x100D3 is not where the "
                      "function started"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("// calls_disagrees at 0x100F0 is left out: the call "
                      "at 0x100F0: what the function called takes off the "
                      "stack is not known"),
            std::string::npos)
      << Text;
}

// A function that leaves for another by a jump takes off the stack what
// that one does, and is passed what that one takes.
TEST(FastX86, FollowsWhatAFunctionItJumpsToTakesOffTheStack) {
  const std::string Text = decompile();
  const std::string Jumps = functionText(Text, "tail_pops");
  EXPECT_NE(Jumps.find("tail_pops(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Text;
  EXPECT_NE(Jumps.find("return pops(stack_4, stack_8); // jumps there"),
            std::string::npos)
      << Jumps;
  const std::string Caller = functionText(Text, "calls_tail_pops");
  EXPECT_NE(Caller.find("uint32_t v1 = tail_pops(1, 2);"), std::string::npos)
      << Text;
  EXPECT_NE(Caller.find("return v1;"), std::string::npos) << Caller;
}

// A jump to another function leaves it the words this one was passed.
TEST(FastX86, PassesItsOwnStackArgumentsOnAtAJump) {
  const std::string Function = functionText(decompile(), "tail");
  EXPECT_NE(Function.find("tail(uint32_t stack_4)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return add_one(stack_4); // jumps there"),
            std::string::npos)
      << Function;
}

// A function of the image may be passed arguments in eax, edx and ecx:
// whichever its code reads. A call says which register an argument is in
// where an earlier one is not passed.
TEST(FastX86, PassesArgumentsInTheRegistersAFunctionReads) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("\ntakes_registers(uint32_t eax, uint32_t edx)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_registers")
                .find("uint32_t v1 = takes_registers(3, 4);"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\ntakes_ecx(uint32_t ecx)\n"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_ecx")
                .find("uint32_t v1 = takes_ecx(/* ecx */ 7);"),
            std::string::npos)
      << Text;
}

// What a block left in a register is passed only to a function known to
// read it: a call through a pointer lists none.
TEST(FastX86, PassesNoRegisterToAFunctionNothingIsKnownOf) {
  const std::string Function = functionText(decompile(), "calls_pointer");
  EXPECT_NE(Function.find("calls_pointer(uint32_t stack_4)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("uint32_t v1 = (*stack_4)();"), std::string::npos)
      << Function;
}

// A register pushed only to make room on the stack is not read: the
// function does not take it.
TEST(FastX86, DoesNotTakeARegisterPushedForTheRoom) {
  const std::string Function = functionText(decompile(), "room");
  EXPECT_NE(Function.find("room()"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return 1;"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("ecx"), std::string::npos) << Function;
}

// The guard is read at a fixed place past the thread's segment base, and
// position-independent code reports an overwritten one through a routine
// of the image itself.
TEST(FastX86, LeavesOutTheStackProtector) {
  const std::string Function = functionText(decompile(), "guarded");
  EXPECT_NE(Function.find("Its stack protector is left out"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("uint32_t v1 = add_one(stack_4);"), std::string::npos)
      << Function;
  for (const char *Absent : {"__gs_base", "__stack_chk_fail_local", "local_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// Position-independent code takes its own address by calling the next
// instruction and taking the address off the stack: it is an address of
// the image, and what is read through it is read at one. The push itself
// is the call's and is not written.
TEST(FastX86, TakesItsOwnAddressWithACallOfTheNextInstruction) {
  const std::string Function = functionText(decompile(), "own_address");
  EXPECT_NE(Function.find("return *(uint32_t *)&g_20000;"), std::string::npos)
      << Function;
  for (const char *Absent : {"10095", "local_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// Or by calling a routine that only loads the address it was called from
// into a register: the call is that register written, also where a call
// would otherwise keep the register, and the routine itself is left out.
TEST(FastX86, TakesItsOwnAddressFromARoutineThatGivesItBack) {
  const std::string Text = decompile();
  const std::string Function = functionText(Text, "uses_gives");
  EXPECT_NE(Function.find("uses_gives()"), std::string::npos) << Text;
  EXPECT_NE(Function.find("return *(uint32_t *)&g_20000;"), std::string::npos)
      << Function;
  for (const char *Absent : {"gives_ebx", "ebx", "local_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
  EXPECT_NE(Text.find("// gives_ebx at 0x100A0 is left out: it only gives "
                      "its caller the address it was called from, in a "
                      "register"),
            std::string::npos)
      << Text;
}

// A function that takes the address of a word it was passed may reach any
// number of them: it is written taking a variable number.
TEST(FastX86, WritesAFunctionThatTakesAnArgumentsAddressAsVariadic) {
  const std::string Function = functionText(decompile(), "takes_address");
  EXPECT_NE(Function.find("takes_address(...)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("add_one(&stack_8)"), std::string::npos) << Function;
}

// Linkage code that jumps through a slot it finds by the caller's ebx does
// not show which slot; the loader knows the stub of each import by where
// it stands. A call of it is a call of the import, which is passed the
// words the catalog says it takes.
TEST(FastX86, CallsAnImportThroughItsStub) {
  const std::string Function = functionText(decompile(), "calls_stub");
  EXPECT_NE(Function.find("uint32_t v1 = puts(1);"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("stub_puts"), std::string::npos) << Function;
}

// The catalog counts a routine's arguments and does not say how many words
// a floating one takes on the stack: a call of a routine with one lists
// the words the call shows.
TEST(FastX86, PassesARoutineWithFloatingArgumentsWhatTheCallShows) {
  const std::string Function = functionText(decompile(), "calls_pow");
  EXPECT_NE(Function.find("pow(0, 0x40000000, 0, 0x40080000)"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("local_"), std::string::npos) << Function;
}

// The catalog counts a routine's arguments, and an integer of 64 bits is
// two words: the call lists the words it shows where they are more.
TEST(FastX86, PassesACountedRoutineTheFurtherWordsTheCallShows) {
  const std::string Function = functionText(decompile(), "calls_llabs");
  EXPECT_NE(Function.find("uint32_t v1 = llabs(5, 0);"), std::string::npos)
      << Function;
}

// Position-independent code finds a jump table by the register that holds
// its table of addresses, and the entries count from what that register
// holds, which is not where the table lies.
TEST(FastX86, ReadsAJumpTableWhoseEntriesCountFromTheTableRegister) {
  const std::string Function = functionText(decompile(), "switch_pic");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "case 2:", "return 0xa;",
                           "return 0x14;", "return 0x1e;", "return 0;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
  EXPECT_EQ(Function.find("case 3:"), std::string::npos) << Function;
}

// Code that only a jump table leads to is read after the rest of the
// function. Where it uses the x87 register stack, the function is left
// out for that like any other.
TEST(FastX86, LeavesOutX87CodeThatOnlyAJumpTableLeadsTo) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// switch_x87 at 0x102E0 is left out: it uses the x87 "
                      "register stack"),
            std::string::npos)
      << Text;
}

TEST(FastX86, ReadsItsCodeInELFImagesOnly) {
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  BinaryImage Other = fixtureImage();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other),
            std::optional<std::string>(
                "fast decompile reads x86 code in ELF images only"));
}

} // namespace
