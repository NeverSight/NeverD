/* SPDX-License-Identifier: GPL-2.0 */
/* Small, linked x86 Linux test image. Never include the identification
 * sections in the module built from the original functions. */
#ifdef LINKED_IMAGE
.section .init.text,"ax"
nop
.section __ex_table,"a"
.section __ksymtab,"a"
#endif

.data
.balign 16
.globl nd_key
.type nd_key,@object
nd_key: .zero 64
.size nd_key,.-nd_key

.section .rodata,"a"
.globl nd_file
.type nd_file,@object
nd_file: .asciz "neverd_continuation.c"
.size nd_file,.-nd_file

.text
.macro warning name, line, flags
.balign 16
.globl \name
.type \name,@function
\name:
#ifdef __x86_64__
    test %edi, %edi
#else
    test %eax, %eax
#endif
    je 2f
1:  ud2
    .pushsection __bug_table,"aw"
    .balign 4
#ifdef __x86_64__
    .long 1b - ., nd_file - .
#else
    .long 1b, nd_file
#endif
    .short \line, \flags
    .popsection
    mov $23, %eax
    ret
2:  mov $17, %eax
    ret
.size \name,.-\name
.endm

/* BUGFLAG_WARNING with TAINT_WARN, then the same with BUGFLAG_ONCE. */
warning nd_resume, 101, 0x901
warning nd_once, 102, 0x903

.macro branch name, width, invert
.balign 16
.globl \name
.type \name,@function
\name:
.if \invert
    .if \width == 2
        .byte 0xeb, 1f - . - 1
    .else
        .byte 0xe9
        .long 1f - . - 4
    .endif
.else
    .if \width == 2
#ifdef __x86_64__
        .byte 0x66,0x90
#else
        .byte 0x89,0xf6
#endif
    .else
#ifdef __x86_64__
        .byte 0x0f,0x1f,0x44,0,0
#else
        .byte 0x3e,0x8d,0x74,0x26,0
#endif
    .endif
.endif
    mov $7, %eax
    ret
1:  mov $13, %eax
    ret
    .pushsection __jump_table,"aw"
    .balign __SIZEOF_POINTER__
    .long \name - ., 1b - .
#ifdef __x86_64__
    .quad nd_key + \invert - .
#else
    .long nd_key + \invert - .
#endif
    .popsection
.size \name,.-\name
.endm
branch nd_branch2_0, 2, 0
branch nd_branch2_1, 2, 1
branch nd_branch5_0, 5, 0
branch nd_branch5_1, 5, 1

/* if (arg) first(); else if (key) second(); finish(); return 29;
 * The module supplies the three observation callbacks. */
.balign 16
.globl nd_nested
.type nd_nested,@function
nd_nested:
#ifdef __x86_64__
    push %rbp
    test %edi, %edi
#else
    test %eax, %eax
#endif
    jz 1f
    call nd_first
    jmp 3f
1:
#ifdef __x86_64__
    .byte 0x66,0x90
#else
    .byte 0x89,0xf6
#endif
    jmp 3f
2:  call nd_second
3:  call nd_finish
#ifdef __x86_64__
    pop %rbp
#endif
    mov $29, %eax
    ret
.size nd_nested,.-nd_nested
.pushsection __jump_table,"aw"
.balign __SIZEOF_POINTER__
.long 1b - ., 2b - .
#ifdef __x86_64__
.quad nd_key - .
#else
.long nd_key - .
#endif
.popsection

#ifdef LINKED_IMAGE
.macro callback name
.globl \name
.type \name,@function
\name: ret
.size \name,.-\name
.endm
callback nd_first
callback nd_second
callback nd_finish
#endif

.section .note.GNU-stack,"",@progbits
