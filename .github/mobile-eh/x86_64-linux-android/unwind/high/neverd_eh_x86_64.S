/*===- neverd_eh_x86_64.S - neverd_eh_invoke for x86-64 System V ---------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * One protected call, for the System V ABI on ELF (Linux) and Mach-O
 * (macOS). The unwinder hands this frame to neverd_eh_personality, which
 * finds the pad in RBX; a landing returns 1 after storing RAX and RDX, the
 * exception and the selector the personality set, through the pointers kept
 * in R12 and R13.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__x86_64__) && (defined(__ELF__) || defined(__APPLE__))
#if defined(__APPLE__)
#define NEVERD_SYMBOL(name) _##name
#define NEVERD_LOCAL(name) L##name
/* Mach-O SUBTRACTOR relocations need a symbol-table entry for the LSDA. */
#define NEVERD_LSDA _neverd_eh_lsda
#else
#define NEVERD_SYMBOL(name) name
#define NEVERD_LOCAL(name) .L##name
#define NEVERD_LSDA NEVERD_LOCAL(neverd_eh_lsda)
#endif
        .text
        .globl  NEVERD_SYMBOL(neverd_eh_invoke)
#if !defined(__APPLE__)
        .type   neverd_eh_invoke,@function
#endif
        .p2align 4
NEVERD_SYMBOL(neverd_eh_invoke):
        .cfi_startproc
#if defined(__APPLE__)
        .cfi_personality 155, NEVERD_SYMBOL(neverd_eh_personality)
        .cfi_lsda 16, NEVERD_LSDA
#else
        .cfi_personality 0x9b, DW.ref.neverd_eh_personality
        .cfi_lsda 0x1b, NEVERD_LSDA
#endif
        pushq   %rbx
        .cfi_def_cfa_offset 16
        .cfi_offset %rbx, -16
        pushq   %r12
        .cfi_def_cfa_offset 24
        .cfi_offset %r12, -24
        pushq   %r13
        .cfi_def_cfa_offset 32
        .cfi_offset %r13, -32
        movq    %rdx, %rbx
        movq    %rcx, %r12
        movq    %r8, %r13
        movq    %rdi, %rax
        movq    %rsi, %rdi
NEVERD_LOCAL(neverd_eh_call_begin):
        callq   *%rax
NEVERD_LOCAL(neverd_eh_call_end):
        xorl    %eax, %eax
NEVERD_LOCAL(neverd_eh_exit):
        .cfi_remember_state
        popq    %r13
        .cfi_def_cfa_offset 24
        popq    %r12
        .cfi_def_cfa_offset 16
        popq    %rbx
        .cfi_def_cfa_offset 8
        retq
        .cfi_restore_state
NEVERD_LOCAL(neverd_eh_landing):
        movq    %rax, (%r12)
        movq    %rdx, (%r13)
        movl    $1, %eax
        jmp     NEVERD_LOCAL(neverd_eh_exit)
        .cfi_endproc
#if !defined(__APPLE__)
        .size   neverd_eh_invoke, .-neverd_eh_invoke
#endif

/* The protected call and its landing, relative to this record. */
#if defined(__APPLE__)
        .section __TEXT,__const
#else
        .section .rodata
#endif
        .p2align 2
NEVERD_LSDA:
        .long   NEVERD_LOCAL(neverd_eh_call_begin) - NEVERD_LSDA
        .long   NEVERD_LOCAL(neverd_eh_call_end) - NEVERD_LSDA
        .long   NEVERD_LOCAL(neverd_eh_landing) - NEVERD_LSDA

#if !defined(__APPLE__)
        .hidden DW.ref.neverd_eh_personality
        .weak   DW.ref.neverd_eh_personality
        .section .data.rel.local.DW.ref.neverd_eh_personality,"awG",@progbits,DW.ref.neverd_eh_personality,comdat
        .p2align 3
        .type   DW.ref.neverd_eh_personality,@object
        .size   DW.ref.neverd_eh_personality,8
DW.ref.neverd_eh_personality:
        .quad   neverd_eh_personality
#endif
#endif

#if defined(__ELF__)
        .section .note.GNU-stack,"",@progbits
#endif
