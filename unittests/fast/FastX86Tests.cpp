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

#include "llvm/BinaryFormat/ELF.h"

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
//   switch_spilled:  push %ebx; sub $8, %esp; call next; next: pop %ebx;
//                    add $(word - next), %ebx; mov %ebx, 4(%esp);
//                    mov 16(%esp), %eax; cmp $1, %eax; ja 9f;
//                    mov 4(%esp), %ecx;
//                    mov (table - word)(%ecx,%eax,4), %edx; add %ecx, %edx;
//                    jmp *%edx; mov $10, %eax; jmp 9f; mov $20, %eax;
//                    9: add $8, %esp; pop %ebx; ret
//   switch_restored: the same, with test %eax, %eax; jne 2f;
//                    mov %eax, 4(%esp); 2: before the cmp
//   switch_escaped:  the same, with lea (%esp), %edx; push %edx;
//                    call add_one; add $4, %esp before the mov 16(%esp)
//   switch_passed:   the same with the register kept at (%esp), and
//                    call add_one before the mov 16(%esp)
//   switch_loop:     push %esi; call next; next: pop %esi;
//                    add $(word - next), %esi; mov 8(%esp), %eax;
//                    2: lea (%esi), %esi; cmp $1, %eax; ja 9f;
//                    mov (table - word)(%esi,%eax,4), %edx; add %esi, %edx;
//                    jmp *%edx; inc %eax; jmp 2b; mov $20, %eax;
//                    9: pop %esi; ret
//   switch_moving:   the same without the lea, and with add $4, %esi before
//                    the inc
//   switch_sometimes: as switch_spilled, with the register kept only
//                    where the argument is not zero: test %eax, %eax;
//                    je 2f; mov %ebx, 4(%esp); 2:
//   switch_unplaced: push %ebp; mov %esp, %ebp; push %ebx; sub $8, %esp;
//                    call next; next: pop %ebx; add $(word - next), %ebx;
//                    mov %ebx, -12(%ebp); mov 8(%ebp), %eax;
//                    test %eax, %eax; je 2f; push %eax; 2: movl $0, (%esp);
//                    cmp $1, %eax; ja 9f; mov -12(%ebp), %ecx; the table
//                    jump and its cases; 9: lea -4(%ebp), %esp; pop %ebx;
//                    pop %ebp; ret
//
//   switch_abs:      mov 4(%esp), %eax; cmp $1, %eax; ja 9f;
//                    jmp *table(,%eax,4); mov $10, %eax; ret; mov $20, %eax;
//                    ret; 9: xor %eax, %eax; ret
//   switch_abs_written, switch_abs_named, switch_abs_moved,
//   switch_abs_twice, switch_abs_data, switch_abs_symbol: the same, each
//                    with a table of its own
//   loop_pushes_ebx: push %ebx; push %esi; mov 12(%esp), %ebx;
//                    mov 16(%esp), %esi; 1: push %ebx; call *%esi;
//                    add $4, %esp; dec %ebx; jne 1b; pop %esi; pop %ebx;
//                    ret
//
// and at 0x20000 a word of data, then the slots the loader binds to puts,
// to pow and to llabs, and the table of switch_abs_written; at 0x30000, in
// memory that is only read, the other jump tables: those of the first
// functions hold what their cases lie past the word of data, those of the
// switch_abs functions the addresses of their cases, and that of
// switch_abs_data the address of the word of data for its second.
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
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x53, 0x83, 0xec, 0x08,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x81, 0xc3, 0xd7, 0xfc, 0x00, 0x00,
    0x89, 0x5c, 0x24, 0x04, 0x8b, 0x44, 0x24, 0x10, 0x83, 0xf8, 0x01, 0x77,
    0x1b, 0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x94, 0x81, 0x14, 0x00, 0x01, 0x00,
    0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8,
    0x14, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b, 0xc3, 0x8d, 0x76, 0x00,
    0x53, 0x83, 0xec, 0x08, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x81, 0xc3,
    0x97, 0xfc, 0x00, 0x00, 0x89, 0x5c, 0x24, 0x04, 0x8b, 0x44, 0x24, 0x10,
    0x85, 0xc0, 0x75, 0x04, 0x89, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77,
    0x1b, 0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x94, 0x81, 0x1c, 0x00, 0x01, 0x00,
    0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8,
    0x14, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b, 0xc3, 0x8d, 0x76, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x53, 0x83, 0xec, 0x08,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x81, 0xc3, 0x47, 0xfc, 0x00, 0x00,
    0x89, 0x5c, 0x24, 0x04, 0x8d, 0x14, 0x24, 0x52, 0xe8, 0x33, 0xfc, 0xff,
    0xff, 0x83, 0xc4, 0x04, 0x8b, 0x44, 0x24, 0x10, 0x83, 0xf8, 0x01, 0x77,
    0x1b, 0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x94, 0x81, 0x24, 0x00, 0x01, 0x00,
    0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8,
    0x14, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b, 0xc3, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x53, 0x83, 0xec, 0x08, 0xe8, 0x00, 0x00, 0x00,
    0x00, 0x5b, 0x81, 0xc3, 0xf7, 0xfb, 0x00, 0x00, 0x89, 0x1c, 0x24, 0xe8,
    0xe8, 0xfb, 0xff, 0xff, 0x8b, 0x44, 0x24, 0x10, 0x83, 0xf8, 0x01, 0x77,
    0x1a, 0x8b, 0x0c, 0x24, 0x8b, 0x94, 0x81, 0x2c, 0x00, 0x01, 0x00, 0x01,
    0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b, 0xc3, 0x56, 0xe8, 0x00, 0x00,
    0x00, 0x00, 0x5e, 0x81, 0xc6, 0xba, 0xfb, 0x00, 0x00, 0x8b, 0x44, 0x24,
    0x08, 0x8d, 0x36, 0x83, 0xf8, 0x01, 0x77, 0x13, 0x8b, 0x94, 0x86, 0x34,
    0x00, 0x01, 0x00, 0x01, 0xf2, 0xff, 0xe2, 0x40, 0xeb, 0xeb, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0x5e, 0xc3, 0x8d, 0x76, 0x00, 0x56, 0xe8, 0x00, 0x00,
    0x00, 0x00, 0x5e, 0x81, 0xc6, 0x8a, 0xfb, 0x00, 0x00, 0x8b, 0x44, 0x24,
    0x08, 0x83, 0xf8, 0x01, 0x77, 0x16, 0x8b, 0x94, 0x86, 0x3c, 0x00, 0x01,
    0x00, 0x01, 0xf2, 0xff, 0xe2, 0x83, 0xc6, 0x04, 0x40, 0xeb, 0xea, 0xb8,
    0x14, 0x00, 0x00, 0x00, 0x5e, 0xc3, 0x66, 0x90, 0x53, 0x83, 0xec, 0x08,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x81, 0xc3, 0x57, 0xfb, 0x00, 0x00,
    0x8b, 0x44, 0x24, 0x10, 0x85, 0xc0, 0x74, 0x04, 0x89, 0x5c, 0x24, 0x04,
    0x83, 0xf8, 0x01, 0x77, 0x1b, 0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x94, 0x81,
    0x44, 0x00, 0x01, 0x00, 0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00,
    0x00, 0xeb, 0x05, 0xb8, 0x14, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b,
    0xc3, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x55, 0x89, 0xe5, 0x53, 0x83, 0xec, 0x08, 0xe8,
    0x00, 0x00, 0x00, 0x00, 0x5b, 0x81, 0xc3, 0x04, 0xfb, 0x00, 0x00, 0x89,
    0x5d, 0xf4, 0x8b, 0x45, 0x08, 0x85, 0xc0, 0x74, 0x01, 0x50, 0xc7, 0x04,
    0x24, 0x00, 0x00, 0x00, 0x00, 0x83, 0xf8, 0x01, 0x77, 0x1a, 0x8b, 0x4d,
    0xf4, 0x8b, 0x94, 0x81, 0x4c, 0x00, 0x01, 0x00, 0x01, 0xca, 0xff, 0xe2,
    0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05, 0xb8, 0x14, 0x00, 0x00, 0x00,
    0x8d, 0x65, 0xfc, 0x5b, 0x5d, 0xc3, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00,
    0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77, 0x13, 0xff, 0x24, 0x85,
    0x54, 0x00, 0x03, 0x00, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90, 0x8b, 0x44, 0x24, 0x04,
    0x83, 0xf8, 0x01, 0x77, 0x13, 0xff, 0x24, 0x85, 0x10, 0x00, 0x02, 0x00,
    0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3,
    0x31, 0xc0, 0xc3, 0x90, 0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77,
    0x13, 0xff, 0x24, 0x85, 0x5c, 0x00, 0x03, 0x00, 0xb8, 0x0a, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90,
    0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77, 0x13, 0xff, 0x24, 0x85,
    0x64, 0x00, 0x03, 0x00, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90, 0x8b, 0x44, 0x24, 0x04,
    0x83, 0xf8, 0x01, 0x77, 0x13, 0xff, 0x24, 0x85, 0x6c, 0x00, 0x03, 0x00,
    0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3,
    0x31, 0xc0, 0xc3, 0x90, 0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77,
    0x13, 0xff, 0x24, 0x85, 0x74, 0x00, 0x03, 0x00, 0xb8, 0x0a, 0x00, 0x00,
    0x00, 0xc3, 0xb8, 0x14, 0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90,
    0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x01, 0x77, 0x13, 0xff, 0x24, 0x85,
    0x7c, 0x00, 0x03, 0x00, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xc3, 0xb8, 0x14,
    0x00, 0x00, 0x00, 0xc3, 0x31, 0xc0, 0xc3, 0x90, 0x53, 0x56, 0x8b, 0x5c,
    0x24, 0x0c, 0x8b, 0x74, 0x24, 0x10, 0x53, 0xff, 0xd6, 0x83, 0xc4, 0x04,
    0x4b, 0x75, 0xf7, 0x5e, 0x5b, 0xc3,
};
constexpr uint8_t Data[] = {
    0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x70, 0x05, 0x01, 0x00, 0x76, 0x05, 0x01, 0x00,
};
constexpr uint8_t Table[] = {
    0xc0, 0x02, 0xff, 0xff, 0xc6, 0x02, 0xff, 0xff, 0xcc, 0x02, 0xff, 0xff,
    0x00, 0x03, 0xff, 0xff, 0x06, 0x03, 0xff, 0xff, 0x4c, 0x03, 0xff, 0xff,
    0x53, 0x03, 0xff, 0xff, 0x94, 0x03, 0xff, 0xff, 0x9b, 0x03, 0xff, 0xff,
    0xe8, 0x03, 0xff, 0xff, 0xef, 0x03, 0xff, 0xff, 0x2f, 0x04, 0xff, 0xff,
    0x36, 0x04, 0xff, 0xff, 0x63, 0x04, 0xff, 0xff, 0x66, 0x04, 0xff, 0xff,
    0x91, 0x04, 0xff, 0xff, 0x97, 0x04, 0xff, 0xff, 0xd0, 0x04, 0xff, 0xff,
    0xd7, 0x04, 0xff, 0xff, 0x28, 0x05, 0xff, 0xff, 0x2f, 0x05, 0xff, 0xff,
    0x50, 0x05, 0x01, 0x00, 0x56, 0x05, 0x01, 0x00, 0x90, 0x05, 0x01, 0x00,
    0x96, 0x05, 0x01, 0x00, 0xb0, 0x05, 0x01, 0x00, 0xb6, 0x05, 0x01, 0x00,
    0xd0, 0x05, 0x01, 0x00, 0xd6, 0x05, 0x01, 0x00, 0xf0, 0x05, 0x01, 0x00,
    0x00, 0x00, 0x02, 0x00, 0x10, 0x06, 0x01, 0x00, 0x16, 0x06, 0x01, 0x00,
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
               SwitchX87 = 0x102e0, SwitchSpilled = 0x10320,
               SwitchRestored = 0x10360, SwitchEscaped = 0x103b0,
               SwitchPassed = 0x10400, SwitchLoop = 0x10440,
               SwitchMoving = 0x10470, SwitchSometimes = 0x104a0,
               SwitchUnplaced = 0x104f0, SwitchAbs = 0x10540,
               SwitchAbsWritten = 0x10560, SwitchAbsNamed = 0x10580,
               SwitchAbsMoved = 0x105a0, SwitchAbsTwice = 0x105c0,
               SwitchAbsData = 0x105e0, SwitchAbsSymbol = 0x10600,
               LoopPushesEBX = 0x10620;
/// The tables of the switch_abs functions that the loader relocates in the
/// tests: named by a symbol, moved with the image, and both.
constexpr va_t TableNamed = 0x3005c, TableMoved = 0x30064, TableTwice = 0x3006c,
               TableSymbol = 0x3007c;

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
  // What the loader does to four of the tables of addresses: it binds an
  // entry of one to a symbol, moves the entries of another with the image,
  // does both to an entry of the third, and the record that moves an entry
  // of the fourth names a symbol, which such a record does not.
  const auto Relocate = [&](va_t At, uint32_t Type, uint32_t Symbol = 0) {
    RelocationEntry Entry;
    Entry.Address = At;
    Entry.Type = Type;
    Entry.SymbolIndex = Symbol;
    Image.Relocations.push_back(Entry);
  };
  Relocate(TableSymbol, llvm::ELF::R_386_RELATIVE, 1);
  Relocate(TableNamed, llvm::ELF::R_386_32);
  Relocate(TableMoved, llvm::ELF::R_386_RELATIVE);
  Relocate(TableMoved + 4, llvm::ELF::R_386_RELATIVE);
  Relocate(TableTwice, llvm::ELF::R_386_RELATIVE);
  Relocate(TableTwice, llvm::ELF::R_386_32);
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
                              {SwitchX87, "switch_x87"},
                              {SwitchSpilled, "switch_spilled"},
                              {SwitchRestored, "switch_restored"},
                              {SwitchEscaped, "switch_escaped"},
                              {SwitchPassed, "switch_passed"},
                              {SwitchLoop, "switch_loop"},
                              {SwitchMoving, "switch_moving"},
                              {SwitchSometimes, "switch_sometimes"},
                              {SwitchUnplaced, "switch_unplaced"},
                              {SwitchAbs, "switch_abs"},
                              {SwitchAbsWritten, "switch_abs_written"},
                              {SwitchAbsNamed, "switch_abs_named"},
                              {SwitchAbsMoved, "switch_abs_moved"},
                              {SwitchAbsTwice, "switch_abs_twice"},
                              {SwitchAbsData, "switch_abs_data"},
                              {SwitchAbsSymbol, "switch_abs_symbol"},
                              {LoopPushesEBX, "loop_pushes_ebx"}});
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
  EXPECT_NE(Caller.find("return add_one(5) + 2;"), std::string::npos) << Caller;
  EXPECT_FALSE(fasttest::namesFrameSlot(Caller)) << Caller;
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
  EXPECT_NE(Caller.find("return pops(1, 2);"), std::string::npos) << Text;
}

// A word a call lists is a value of the program, and its store is left
// out only where nothing else can reach the slot. A call through a
// pointer lists the words it shows, which here run on into a structure
// whose address is passed: every store stays beside the call.
TEST(FastX86, KeepsTheStoresOfShownWordsWhereAFrameAddressIsPassed) {
  const std::string Function = functionText(decompile(), "calls_with_struct");
  EXPECT_NE(Function.find("return (*stack_4)(&local_8, 9, 7, 8);"),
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
  EXPECT_NE(Function.find("return takes_three(&local_8, 5, 6);"),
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
  EXPECT_NE(Callee.find("return pops(eax, 2);"), std::string::npos) << Callee;
  EXPECT_NE(functionText(Text, "calls_reg_pops").find("return reg_pops(9);"),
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
  EXPECT_NE(Caller.find("return tail_pops(1, 2);"), std::string::npos) << Text;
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
  EXPECT_NE(
      Text.find("\nuint32_t takes_registers(uint32_t eax, uint32_t edx)\n"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_registers")
                .find("return takes_registers(3, 4);"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("\nuint32_t takes_ecx(uint32_t ecx)\n"),
            std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "calls_ecx").find("return takes_ecx(/* ecx */ 7);"),
      std::string::npos)
      << Text;
}

// Functions that pass on what they were passed in edx and ecx, at 0x10000:
//
//   first:  jmp second
//   second: test %ecx, %ecx; je 1f; mov $7, %edx; 1: jmp third
//   third:  lea (%edx,%ecx), %eax; ret
//   outer:  mov $1, %edx; mov $2, %ecx; call first; ret
constexpr uint8_t PassedOnCode[] = {
    0xeb, 0x0e, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x85, 0xc9, 0x74, 0x05, 0xba, 0x07,
    0x00, 0x00, 0x00, 0xeb, 0x05, 0x90, 0x90, 0x90, 0x90, 0x90, 0x8d,
    0x04, 0x0a, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xba, 0x01, 0x00, 0x00, 0x00, 0xb9, 0x02,
    0x00, 0x00, 0x00, 0xe8, 0xc1, 0xff, 0xff, 0xff, 0xc3,
};

// The registers are not filled in order: a function that takes edx and ecx
// for the ones it leaves for takes no eax, which none of them reads.
TEST(FastX86, TakesNoRegisterBelowTheOnesItPassesOn) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x10000;
  Image.Entry = 0x10030;
  fasttest::mapBytes(Image, ".text", 0x10000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PassedOnCode), std::end(PassedOnCode));
  fast::FastDecompileStats Stats;
  const std::string Text = fasttest::decompile(Image,
                                               {{0x10000, "first"},
                                                {0x10010, "second"},
                                                {0x10020, "third"},
                                                {0x10030, "outer"}},
                                               &Stats);
  for (const char *Heading :
       {"first(uint32_t edx, uint32_t ecx)\n",
        "second(uint32_t edx, uint32_t ecx)\n",
        "third(uint32_t edx, uint32_t ecx)\n", "first(/* edx */ 1, 2)"})
    EXPECT_NE(Text.find(Heading), std::string::npos) << Heading << Text;
  EXPECT_EQ(Stats.Rewritten, 0u) << Text;
}

TEST(FastX86, LinuxBitCountKeepsCallerWordsAcrossBothCalls) {
  // A size-less entry with the helper's register use. The caller saves ECX,
  // calls on EAX and EDX in turn and adds the two counts.
  const uint8_t Bytes[] = {0x52, 0x89, 0xc2, 0xd1, 0xea, 0x29, 0xd0,
                           0x5a, 0xc3, 0x51, 0xe8, 0xf1, 0xff, 0xff,
                           0xff, 0x89, 0xc1, 0x89, 0xd0, 0xe8, 0xe8,
                           0xff, 0xff, 0xff, 0x01, 0xc8, 0x59, 0xc3};
  BinaryImage I;
  I.Arch = Arch::X86;
  I.Bits = Bitness::Bits32;
  I.Format = BinaryFormat::ELF;
  I.Base = Text;
  I.Entry = Text + 9;
  I.ELFMetadata.emplace();
  fasttest::mapBytes(I, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  for (const char *Name : {".init.text", "__ex_table", "__ksymtab"})
    I.Sections.emplace_back().Name = Name;
  I.addSymbol("__sw_hweight32", Text, 0, true);
  I.addSymbol("join_counts", I.Entry, sizeof(Bytes) - 9, true);
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {Text, "__sw_hweight32"}, {I.Entry, "join_counts"}};
  const auto Whole = fasttest::decompile(I, Functions);
  EXPECT_NE(Whole.find("uint32_t __sw_hweight32(uint32_t eax)"),
            std::string::npos)
      << Whole;
  const auto Caller = functionText(Whole, "join_counts");
  EXPECT_NE(Caller.find("join_counts(uint32_t eax, uint32_t edx)"),
            std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("__sw_hweight32(eax)"), std::string::npos) << Caller;
  EXPECT_NE(Caller.find("__sw_hweight32(edx)"), std::string::npos) << Caller;
  EXPECT_EQ(Caller.find("__left_by_call"), std::string::npos) << Caller;

  const auto Single = [&] {
    fast::FastDecompileOutput Output;
    llvm::cantFail(fast::fastDecompileFunction(I, Functions, I.Entry, Output));
    return Output.Functions.front().Text;
  };
  const auto Expected = Single();
  EXPECT_NE(Expected.find("__sw_hweight32(edx)"), std::string::npos);
  {
    const fast::FastViewReader Reader(I, Functions);
    for (unsigned Read = 0; Read < 2; ++Read) {
      fast::FastDecompileOutput Output;
      llvm::cantFail(Reader.readLocal(I.Entry, Output));
      ASSERT_EQ(Output.Functions.size(), 1u);
      EXPECT_EQ(Output.Functions.front().Text, Expected);
    }
  }
  // A false extent, a different input, an intervening memory access and a
  // changed restore must all withhold the register guarantee.
  I.Symbols[0].Size = 7;
  EXPECT_EQ(Single().find("__sw_hweight32(edx)"), std::string::npos);
  I.Symbols[0].Size = 0;
  for (auto [At, Byte] : {std::pair{2, 0xca}, {4, 0x28}, {7, 0x59}}) {
    I.Segments[0].Data[At] = Byte;
    EXPECT_EQ(Single().find("__sw_hweight32(edx)"), std::string::npos) << At;
    I.Segments[0].Data[At] = Bytes[At];
  }
  I.ELFMetadata.reset();
  EXPECT_EQ(Single().find("__sw_hweight32(edx)"), std::string::npos);
}

// What a block left in a register is passed only to a function known to
// read it: a call through a pointer lists none.
TEST(FastX86, PassesNoRegisterToAFunctionNothingIsKnownOf) {
  const std::string Function = functionText(decompile(), "calls_pointer");
  EXPECT_NE(Function.find("calls_pointer(uint32_t stack_4)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return (*stack_4)();"), std::string::npos)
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
  for (const char *Absent :
       {"__gs_base", "__stack_chk_fail_local", "local_", "var_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// Position-independent code takes its own address by calling the next
// instruction and taking the address off the stack: it is an address of
// the image, and what is read through it is read at one. The push itself
// is the call's and is not written.
TEST(FastX86, TakesItsOwnAddressWithACallOfTheNextInstruction) {
  const std::string Function = functionText(decompile(), "own_address");
  EXPECT_NE(Function.find("return dword_20000;"), std::string::npos)
      << Function;
  for (const char *Absent : {"10095", "local_", "var_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// Or by calling a routine that only loads the address it was called from
// into a register: the call is that register written, also where a call
// would otherwise keep the register, and the routine itself is left out.
TEST(FastX86, TakesItsOwnAddressFromARoutineThatGivesItBack) {
  const std::string Text = decompile();
  const std::string Function = functionText(Text, "uses_gives");
  EXPECT_NE(Function.find("uses_gives()"), std::string::npos) << Text;
  EXPECT_NE(Function.find("return dword_20000;"), std::string::npos)
      << Function;
  for (const char *Absent : {"gives_ebx", "ebx", "local_", "var_"})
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
  EXPECT_NE(Function.find("return puts(1);"), std::string::npos) << Function;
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
  EXPECT_FALSE(fasttest::namesFrameSlot(Function)) << Function;
}

// The catalog counts a routine's arguments, and an integer of 64 bits is
// two words: the call lists the words it shows where they are more.
TEST(FastX86, PassesACountedRoutineTheFurtherWordsTheCallShows) {
  const std::string Function = functionText(decompile(), "calls_llabs");
  EXPECT_NE(Function.find("return llabs(5, 0);"), std::string::npos)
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
// function, its x87 registers named in the order control reaches them: the
// one that loads 1.0 and pops it at once leaves nothing on the stack.
TEST(FastX86, ReadsX87CodeThatOnlyAJumpTableLeadsTo) {
  const std::string Function = functionText(decompile(), "switch_x87");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  EXPECT_NE(Function.find("case 1:\n        return 0x14;"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("__neverd_x87"), std::string::npos) << Function;
}

// No validated spill or loop invariant means no cases, even though the
// listing shows the exact instruction where the path becomes unknown.
void expectOpenFrameJump(const char *Name, const char *At) {
  const auto Open = functionText(decompile(), Name);
  EXPECT_NE(Open.find("goto *"), std::string::npos) << Open;
  EXPECT_NE(Open.find(std::string("runtime target, not followed at ") + At +
                      " (it is not a jump table this route reads and its frame "
                      "is still in place)"),
            std::string::npos)
      << Open;
  EXPECT_EQ(Open.find("case "), std::string::npos) << Open;
  EXPECT_EQ(Open.find("jumps there"), std::string::npos) << Open;
}

// Code short of registers keeps the address of its table of addresses in
// a slot of its frame and reads it back in another block. Where every
// store to the slot is of that one constant, a load of it past the block
// that stores it is the constant, and the jump table found by it is
// read.
TEST(FastX86, ReadsAJumpTableByAConstantKeptInAFrameSlot) {
  const std::string Function = functionText(decompile(), "switch_spilled");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "return 0xa;", "return 0x14;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
  // The store that keeps the constant is a store like any other.
  EXPECT_NE(Function.find("local_8 = &g_20000;"), std::string::npos)
      << Function;
}

// A 32-bit image at 0x10000 of one function, its table at 0x30000:
//
//   switch_either: push %ebx; sub $8, %esp; call next; next: pop %ebx;
//                  add $(word - next), %ebx; mov 16(%esp), %eax;
//                  test %eax, %eax; je 2f; mov %ebx, 4(%esp);
//                  movzbl (%eax), %ebx; jmp 3f; 2: mov %ebx, 4(%esp);
//                  xor %ebx, %ebx; 3: cmp $1, %eax; ja 9f;
//                  mov 4(%esp), %ecx; the table jump of switch_spilled and
//                  its cases; 9: add $8, %esp; pop %ebx; ret
//
// with word at 0x20000, as in the image above.
constexpr uint8_t EitherCode[] = {
    0x53, 0x83, 0xec, 0x08, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x81,
    0xc3, 0xf7, 0xff, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x10, 0x85, 0xc0,
    0x74, 0x09, 0x89, 0x5c, 0x24, 0x04, 0x0f, 0xb6, 0x18, 0xeb, 0x06,
    0x89, 0x5c, 0x24, 0x04, 0x31, 0xdb, 0x83, 0xf8, 0x01, 0x77, 0x1b,
    0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x94, 0x81, 0x00, 0x00, 0x01, 0x00,
    0x01, 0xca, 0xff, 0xe2, 0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x05,
    0xb8, 0x14, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x08, 0x5b, 0xc3,
};
constexpr uint8_t EitherTable[] = {
    0x3b, 0x00, 0xff, 0xff, 0x42, 0x00, 0xff, 0xff,
};
constexpr uint8_t EitherWord[4] = {};

std::string decompileEither() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(EitherCode), std::end(EitherCode));
  fasttest::mapBytes(Image, ".data", DataAt,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(EitherWord), std::end(EitherWord));
  fasttest::mapBytes(Image, ".rodata", TableAt, SegmentFlags::Readable,
                     std::begin(EitherTable), std::end(EitherTable));
  return fasttest::decompile(Image, {{Text, "switch_either"}});
}

// push ebp; mov ebp, esp; sub esp, 24; lea eax, [ebp-12]; push eax; call h;
// mov eax, [ebp-12]; leave; ret, and h: mov eax, [esp+4]; mov byte [eax], 1;
// ret
TEST(FastX86, SlotsAreCountedFromWhereTheFramePointerPoints) {
  static constexpr uint8_t Code[] = {
      0x55, 0x89, 0xe5, 0x83, 0xec, 0x18, 0x8d, 0x45, 0xf4, 0x50,
      0xe8, 0x11, 0x00, 0x00, 0x00, 0x8b, 0x45, 0xf4, 0xc9, 0xc3,
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x8b, 0x44, 0x24, 0x04, 0xc6, 0x00, 0x01, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out =
      fasttest::decompile(Image, {{Text, "frame"}, {Text + 0x20, "h"}});
  const std::string Frame = functionText(Out, "frame");
  EXPECT_NE(Frame.find("&var_C"), std::string::npos) << Out;
  EXPECT_NE(Frame.find("return var_C;"), std::string::npos) << Out;
}

// No one store of the constant comes before the load on every path, but
// one of two does: each path keeps the address by a store of its own. The
// load is the constant there all the same, and the table is read.
TEST(FastX86, ReadsAJumpTableByAConstantEveryPathKeepsInAFrameSlot) {
  const std::string Function = functionText(decompileEither(), "switch_either");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "0xa;", "0x14;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
}

// The slot is taken to hold the constant only where the function's own
// values bear it out. Each of these has a jump table that would be read
// with the constant. Without it the jump stays open.
TEST(FastX86, KeepsTheJumpOpenWhereTheSlotIsStoredSomethingElse) {
  // one path stores another value to the slot;
  expectOpenFrameJump("switch_restored", "0x10392");
}

TEST(FastX86, KeepsTheJumpOpenWhereAnAddressBelowTheSlotIsPassedOn) {
  // the address of the word below the slot is passed to a call, and an
  // address reaches up from where it points;
  expectOpenFrameJump("switch_escaped", "0x103e6");
}

TEST(FastX86, KeepsTheJumpOpenWhereTheSlotIsAWordACallIsPassed) {
  // the slot is a word a call lists, which the callee may change;
  expectOpenFrameJump("switch_passed", "0x1042d");
}

TEST(FastX86, KeepsTheJumpOpenWhereTheSlotIsNotStoredOnEveryPath) {
  // the block that stores the constant does not come before the load on
  // every path;
  expectOpenFrameJump("switch_sometimes", "0x104ce");
}

TEST(FastX86, KeepsTheJumpOpenWhereAStoreIsNotPlacedInTheFrame) {
  // a block stores through a stack pointer that is not a known address
  // of the frame there.
  expectOpenFrameJump("switch_unplaced", "0x10526");
}

// A register that holds a constant where a loop starts and is written in
// the loop may be written with the same again, as padding that moves a
// register to itself does: the constant is assumed around the loop and
// checked where the loop closes. The loop is known only once the jump
// table is read, whose cases close it.
TEST(FastX86, ReadsAJumpTableByAConstantWrittenAgainInItsLoop) {
  const std::string Function = functionText(decompile(), "switch_loop");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "while (1)", "return 0x14;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
}

// Where the loop does change the register, the assumption fails its check
// and the listing leaves its target open.
TEST(FastX86, KeepsTheJumpOpenWhereItsLoopChangesTheRegister) {
  expectOpenFrameJump("switch_moving", "0x1048f");
}

// Code linked for fixed addresses jumps through a table of the addresses
// of its cases. The table is read where each entry lies in memory that is
// read-only once the image is loaded and the loader writes nothing over
// it: the file's bytes are the address.
TEST(FastX86, ReadsAJumpTableOfAddresses) {
  const std::string Function = functionText(decompile(), "switch_abs");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case :
       {"case 0:", "case 1:", "return 0xa;", "return 0x14;", "return 0;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
}

// So is one whose entries the loader moves with the image, each by a
// relative relocation of its own: the loaded image holds the addresses.
TEST(FastX86, ReadsAJumpTableOfAddressesTheLoaderMoves) {
  const std::string Function = functionText(decompile(), "switch_abs_moved");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Case : {"case 0:", "case 1:", "return 0xa;", "return 0x14;"})
    EXPECT_NE(Function.find(Case), std::string::npos) << Case << "\n"
                                                      << Function;
}

// An entry the program can write, one the loader binds to a symbol, one
// that two relocations name, and one whose relative relocation names a
// symbol all the same are not known for good: the function is left out,
// with the entry.
TEST(FastX86, LeavesOutAJumpTableOfAddressesThatMayChange) {
  const std::string Text = decompile();
  for (const char *Left :
       {"// switch_abs_written at 0x10560 is left out: the computed jump at "
        "0x10569: an entry of its jump table at 0x20010 is not in memory "
        "that is read-only once loaded",
        "// switch_abs_named at 0x10580 is left out: the computed jump at "
        "0x10589: an entry of its jump table at 0x3005C is not in memory "
        "that is read-only once loaded",
        "// switch_abs_twice at 0x105C0 is left out: the computed jump at "
        "0x105C9: an entry of its jump table at 0x3006C is not in memory "
        "that is read-only once loaded",
        "// switch_abs_symbol at 0x10600 is left out: the computed jump at "
        "0x10609: an entry of its jump table at 0x3007C is not in memory "
        "that is read-only once loaded"})
    EXPECT_NE(Text.find(Left), std::string::npos) << Left << "\n" << Text;
}

// An entry that is the address of something other than code is no case.
TEST(FastX86, LeavesOutAJumpTableWithAnAddressOfData) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// switch_abs_data at 0x105E0 is left out: the "
                      "computed jump at 0x105E9: the entry of its jump table "
                      "at 0x30078 is no address of code"),
            std::string::npos)
      << Text;
}

// A register a call must give back is pushed at the start to be saved,
// but a loop that keeps a value in one pushes it to pass it on: the value
// it pushes there need not be the one the function found. A call through
// a pointer lists what it shows, that word among them.
TEST(FastX86, PassesARegisterTheCallMustGiveBackWhereALoopPushesIt) {
  const std::string Function = functionText(decompile(), "loop_pushes_ebx");
  EXPECT_NE(Function.find("loop_pushes_ebx(uint32_t stack_4, uint32_t "
                          "stack_8)"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("(*esi)(ebx)"), std::string::npos) << Function;
  EXPECT_FALSE(fasttest::namesFrameSlot(Function)) << Function;
}

// Code of 32-bit x86 at 0x40000 that returns values of two registers, and
// code that keeps edx, writes a byte of it or pushes it only for room
// after calls of functions that return an integer, which set edx to what
// nothing reads, or to what they read again:
//
//   widen:   mov eax, [esp+4]; cdq; ret
//   keeps:   push [esp+4]; call widen; add esp, 4;
//            mov [0x30000], eax; mov [0x30004], edx; ret
//   narrow:  mov eax, [esp+4]; mov edx, 7; inc eax; ret
//   part:    push [esp+4]; call narrow; add esp, 4; mov dl, 0x30;
//            test eax, eax; je 1f; mov dl, 0x31; 1: movzx eax, dl; ret
//   narrow2: mov eax, [esp+4]; mov edx, 9; add eax, 2; ret
//   take1:   mov eax, [esp+4]; ret
//   pads:    push [esp+4]; call narrow2; add esp, 4; push edx; push edx;
//            push eax; call take1; add esp, 12; ret
//   widen2:  mov eax, [esp+4]; cdq; ret
//   take2:   mov eax, [esp+4]; xor eax, [esp+8]; ret
//   passes:  push [esp+4]; call widen2; add esp, 4; push edx; push eax;
//            call take2; add esp, 8; ret
//   doubler: mov eax, [esp+4]; mov edx, eax; add eax, edx; ret
//   keeps3:  push [esp+4]; call doubler; add esp, 4; mov [0x30000], edx;
//            ret
//
// each at a multiple of 16 bytes.
constexpr uint8_t PairCode[] = {
    0x8b, 0x44, 0x24, 0x04, 0x99, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xff, 0x74, 0x24, 0x04, 0xe8, 0xe7, 0xff, 0xff,
    0xff, 0x83, 0xc4, 0x04, 0xa3, 0x00, 0x00, 0x03, 0x00, 0x89, 0x15, 0x04,
    0x00, 0x03, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x8b, 0x44, 0x24, 0x04, 0xba, 0x07, 0x00, 0x00, 0x00, 0x40, 0xc3, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xff, 0x74, 0x24, 0x04, 0xe8, 0xe7, 0xff, 0xff,
    0xff, 0x83, 0xc4, 0x04, 0xb2, 0x30, 0x85, 0xc0, 0x74, 0x02, 0xb2, 0x31,
    0x0f, 0xb6, 0xc2, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x8b, 0x44, 0x24, 0x04, 0xba, 0x09, 0x00, 0x00, 0x00, 0x83, 0xc0, 0x02,
    0xc3, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x74, 0x24, 0x04,
    0xe8, 0xd7, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x04, 0x52, 0x52, 0x50, 0xe8,
    0xdc, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x0c, 0xc3, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04, 0x99, 0xc3, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04,
    0x33, 0x44, 0x24, 0x08, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xff, 0x74, 0x24, 0x04, 0xe8, 0xd7, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x04,
    0x52, 0x50, 0xe8, 0xdd, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x08, 0xc3, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04,
    0x89, 0xc2, 0x01, 0xd0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xff, 0x74, 0x24, 0x04, 0xe8, 0xe7, 0xff, 0xff, 0xff, 0x83, 0xc4, 0x04,
    0x89, 0x15, 0x00, 0x00, 0x03, 0x00, 0xc3,
};
constexpr uint8_t PairData[8] = {};
constexpr va_t PairText = 0x40000, PairDataAt = 0x30000;

std::string decompilePairs() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = PairText;
  Image.Entry = PairText;
  fasttest::mapBytes(Image, ".text", PairText,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PairCode), std::end(PairCode));
  fasttest::mapBytes(Image, ".data", PairDataAt,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(PairData), std::end(PairData));
  return fasttest::decompile(Image, {{PairText, "widen"},
                                     {PairText + 0x10, "keeps"},
                                     {PairText + 0x30, "narrow"},
                                     {PairText + 0x40, "part"},
                                     {PairText + 0x60, "narrow2"},
                                     {PairText + 0x70, "take1"},
                                     {PairText + 0x80, "pads"},
                                     {PairText + 0xa0, "widen2"},
                                     {PairText + 0xb0, "take2"},
                                     {PairText + 0xc0, "passes"},
                                     {PairText + 0xe0, "doubler"},
                                     {PairText + 0xf0, "keeps3"}});
}

// A caller that keeps edx after a call reads a result the callee left
// there: the callee returns one value in edx and eax, which a call gives
// whole, and which the callee returns as wide as it is.
TEST(FastX86, ReturnsAValueOfTwoRegistersACallerKeeps) {
  const std::string Text = decompilePairs();
  const std::string Callee = functionText(Text, "widen");
  EXPECT_NE(Callee.find("return (int64_t)(int32_t)stack_4;"), std::string::npos)
      << Callee;
  const std::string Caller = functionText(Text, "keeps");
  EXPECT_NE(Caller.find("uint64_t v1 = widen(stack_4);"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("dword_30004 = (uint32_t)(v1 >> 32);"),
            std::string::npos)
      << Caller;
  EXPECT_EQ(Caller.find("__second_result"), std::string::npos) << Caller;
}

// Words a caller passes on to a callee that takes them are read: what a
// call passes is known once the callee's arguments are.
TEST(FastX86, ReturnsAValueOfTwoRegistersACallerPassesOn) {
  const std::string Text = decompilePairs();
  EXPECT_NE(
      functionText(Text, "widen2").find("return (int64_t)(int32_t)stack_4;"),
      std::string::npos)
      << Text;
  const std::string Caller = functionText(Text, "passes");
  EXPECT_NE(Caller.find("uint64_t v1 = widen2(stack_4);"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("take2((uint32_t)v1, (uint32_t)(v1 >> 32))"),
            std::string::npos)
      << Caller;
}

// What a byte written into edx keeps of the rest, and words pushed past
// those a callee takes, only to keep the stack aligned, are not read; nor
// is a callee's edx a result where it read edx again before returning.
TEST(FastX86, TakesNoValueOfTwoRegistersFromWhatIsNotRead) {
  const std::string Text = decompilePairs();
  EXPECT_NE(functionText(Text, "narrow").find("return stack_4 + 1;"),
            std::string::npos)
      << Text;
  EXPECT_EQ(functionText(Text, "part").find("uint64_t"), std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "narrow2").find("return stack_4 + 2;"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "pads").find("uint32_t v2 = narrow2(stack_4);"),
            std::string::npos)
      << Text;
  const std::string Doubler = functionText(Text, "doubler");
  EXPECT_EQ(Doubler.find("<< 32"), std::string::npos) << Doubler;
  EXPECT_EQ(Doubler.find("int64_t"), std::string::npos) << Doubler;
  EXPECT_NE(functionText(Text, "keeps3").find("__second_result()"),
            std::string::npos)
      << Text;
}

TEST(FastX86, ReadsStackArgumentsInEachLinkedImageFormat) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    BinaryImage Image = fixtureImage();
    fasttest::setFormat(Image, Format);
    SCOPED_TRACE(Image.getFormatName());
    const std::string Text = fasttest::decompile(Image, {{AddOne, "add_one"}});
    EXPECT_NE(Text.find("return stack_4 + 1;"), std::string::npos) << Text;
  }
}

// A result left in a register a later call is not passed in, at 0x40000:
//
//   main:    push $1; call produce; add $4, %esp; mov $2, %edx;
//            mov $3, %ecx; call consume; xor %eax, %eax; ret
//   produce: mov 4(%esp), %ecx; test %ecx, %ecx; je 1f; mov $5, %eax; 1: ret
//   consume: lea (%edx,%ecx), %eax; ret
constexpr uint8_t SkipsCode[] = {
    0x6a, 0x01, 0xe8, 0x19, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x04, 0xba,
    0x02, 0x00, 0x00, 0x00, 0xb9, 0x03, 0x00, 0x00, 0x00, 0xe8, 0x17,
    0x00, 0x00, 0x00, 0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x8b,
    0x4c, 0x24, 0x04, 0x85, 0xc9, 0x74, 0x05, 0xb8, 0x05, 0x00, 0x00,
    0x00, 0xc3, 0x90, 0x90, 0x8d, 0x04, 0x0a, 0xc3,
};

// consume takes the registers after the first, not the first, which holds
// what produce left: no caller reads that, and a path of produce leaves
// the register alone, so produce returns nothing.
TEST(FastX86, ReturnsNothingWhereALaterCallSkipsTheResultRegister) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = PairText;
  Image.Entry = PairText;
  fasttest::mapBytes(Image, ".text", PairText,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SkipsCode), std::end(SkipsCode));
  const std::string Text =
      fasttest::decompile(Image, {{PairText, "main"},
                                  {PairText + 0x20, "produce"},
                                  {PairText + 0x30, "consume"}});
  const std::string Consume = functionText(Text, "consume");
  EXPECT_NE(Consume.find("consume(uint32_t edx, uint32_t ecx)"),
            std::string::npos)
      << Consume;
  const std::string Produce = functionText(Text, "produce");
  ASSERT_FALSE(Produce.empty());
  // Returning nothing, it ends where its text does.
  EXPECT_EQ(Produce.find("return"), std::string::npos) << Produce;
}

// Filler GNU as lengthens with a segment prefix, `lea esi, cs:[esi+eiz*1+0]`,
// after calls of a function found never to return, at 0x40000:
//
//   forever: jmp forever
//   checks:  mov 4(%esp), %eax; test %eax, %eax; je 1f; ret;
//            1: sub $12, %esp; call forever; filler
//   after:   mov $7, %eax; ret
//   joins:   mov 4(%esp), %eax; test %eax, %eax; jne 2f; sub $12, %esp;
//            call forever; nop; filler; 2: add $1, %eax; ret
constexpr uint8_t FillerCode[] = {
    0xeb, 0xfe, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04, 0x85, 0xc0, 0x74, 0x01,
    0xc3, 0x83, 0xec, 0x0c, 0xe8, 0xdf, 0xff, 0xff, 0xff, 0x2e, 0x8d, 0xb4,
    0x26, 0x00, 0x00, 0x00, 0x00, 0x2e, 0x8d, 0x74, 0x26, 0x00, 0x90, 0x90,
    0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x8b, 0x44, 0x24, 0x04, 0x85, 0xc0, 0x75, 0x11,
    0x83, 0xec, 0x0c, 0xe8, 0xb0, 0xff, 0xff, 0xff, 0x90, 0x2e, 0x8d, 0xb4,
    0x26, 0x00, 0x00, 0x00, 0x00, 0x83, 0xc0, 0x01, 0xc3,
};

// The compiler put nothing after the calls: neither goes on into the next
// function, nor into the function's own code past the filler, where the
// stack pointer would be another.
TEST(FastX86, EndsACallThatNeverReturnsAtPrefixedFiller) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = PairText;
  Image.Entry = PairText + 0x10;
  fasttest::mapBytes(Image, ".text", PairText,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FillerCode), std::end(FillerCode));
  const std::string Text =
      fasttest::decompile(Image, {{PairText, "forever"},
                                  {PairText + 0x10, "checks"},
                                  {PairText + 0x30, "after"},
                                  {PairText + 0x40, "joins"}});
  const std::string Checks = functionText(Text, "checks");
  EXPECT_NE(Checks.find("forever(); // does not return"), std::string::npos)
      << Text;
  EXPECT_EQ(Checks.find("after"), std::string::npos) << Checks;
  const std::string Joins = functionText(Text, "joins");
  EXPECT_NE(Joins.find("forever(); // does not return"), std::string::npos)
      << Text;
  EXPECT_NE(Joins.find("return eax + 1;"), std::string::npos) << Joins;
}

} // namespace
