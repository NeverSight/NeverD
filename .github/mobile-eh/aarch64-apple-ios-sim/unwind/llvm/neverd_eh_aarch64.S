/*===- neverd_eh_aarch64.S - neverd_eh_invoke for AArch64 ----------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * One protected call, for AAPCS64 on ELF (Linux, Android) and Mach-O
 * (macOS, iOS). The unwinder hands this frame to neverd_eh_personality,
 * which finds the pad in X19; a landing returns 1 after storing X0 and X1,
 * the exception and the selector the personality set, through the pointers
 * kept in X20 and X21.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__aarch64__)
#if defined(__APPLE__)
#define NEVERD_SYMBOL(name) _##name
#else
#define NEVERD_SYMBOL(name) name
#endif

        .text
        .globl  NEVERD_SYMBOL(neverd_eh_invoke)
#if !defined(__APPLE__)
        .type   neverd_eh_invoke,%function
#endif
        .p2align 2
NEVERD_SYMBOL(neverd_eh_invoke):
        .cfi_startproc
#if defined(__APPLE__)
        .cfi_personality 155, NEVERD_SYMBOL(neverd_eh_personality)
        .cfi_lsda 16, Lneverd_eh_lsda
#else
        .cfi_personality 0x9b, DW.ref.neverd_eh_personality
        .cfi_lsda 0x1b, .Lneverd_eh_lsda
#endif
        stp     x29, x30, [sp, #-48]!
        .cfi_def_cfa_offset 48
        mov     x29, sp
        .cfi_def_cfa w29, 48
        .cfi_offset w30, -40
        .cfi_offset w29, -48
        stp     x19, x20, [sp, #16]
        .cfi_offset w20, -24
        .cfi_offset w19, -32
        str     x21, [sp, #32]
        .cfi_offset w21, -16
        mov     x19, x2
        mov     x20, x3
        mov     x21, x4
        mov     x16, x0
        mov     x0, x1
#if defined(__APPLE__)
Lneverd_eh_call_begin:
#else
.Lneverd_eh_call_begin:
#endif
        blr     x16
#if defined(__APPLE__)
Lneverd_eh_call_end:
#else
.Lneverd_eh_call_end:
#endif
        mov     w0, #0
#if defined(__APPLE__)
Lneverd_eh_exit:
#else
.Lneverd_eh_exit:
#endif
        ldr     x21, [sp, #32]
        ldp     x19, x20, [sp, #16]
        ldp     x29, x30, [sp], #48
        ret
#if defined(__APPLE__)
Lneverd_eh_landing:
#else
.Lneverd_eh_landing:
#endif
        str     x0, [x20]
        str     x1, [x21]
        mov     w0, #1
#if defined(__APPLE__)
        b       Lneverd_eh_exit
#else
        b       .Lneverd_eh_exit
#endif
        .cfi_endproc
#if !defined(__APPLE__)
        .size   neverd_eh_invoke, .-neverd_eh_invoke
#endif

/* The protected call and its landing, relative to this record. */
#if defined(__APPLE__)
        .section __TEXT,__const
        .p2align 2
Lneverd_eh_lsda:
        .long   Lneverd_eh_call_begin - Lneverd_eh_lsda
        .long   Lneverd_eh_call_end - Lneverd_eh_lsda
        .long   Lneverd_eh_landing - Lneverd_eh_lsda
#else
        .section .rodata
        .p2align 2
.Lneverd_eh_lsda:
        .long   .Lneverd_eh_call_begin - .Lneverd_eh_lsda
        .long   .Lneverd_eh_call_end - .Lneverd_eh_lsda
        .long   .Lneverd_eh_landing - .Lneverd_eh_lsda

        .hidden DW.ref.neverd_eh_personality
        .weak   DW.ref.neverd_eh_personality
        .section .data.rel.local.DW.ref.neverd_eh_personality,"awG",@progbits,DW.ref.neverd_eh_personality,comdat
        .p2align 3
        .type   DW.ref.neverd_eh_personality,%object
        .size   DW.ref.neverd_eh_personality,8
DW.ref.neverd_eh_personality:
        .xword  neverd_eh_personality
#endif
#endif

#if defined(__ELF__)
        .section .note.GNU-stack,"",%progbits
#endif
