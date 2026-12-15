/*===- neverd_eh_arm.S - neverd_eh_invoke for ARM's EHABI ----------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * One protected call, for 32-bit ARM ELF (Linux, Android) with the
 * exception handling ABI for the ARM architecture (EHABI), whose index
 * table names neverd_eh_personality as this frame's personality routine
 * and holds the record below as its handler data. The personality finds the
 * pad in R4 and unwinds this frame itself where it takes nothing; a landing
 * returns 1 after storing R0 and R1, the exception and the selector the
 * personality set, through the pointers kept in R5 and R6. The code is ARM
 * state, which calls a thunk of either state.
 *
 * EHABI's _Unwind_Resume continues the unwind from the frame the unwinder
 * entered the landing pad in, by the call site and personality it kept for
 * it, with the registers of whatever frame calls it. The C a pad runs in is
 * its function's own frame, so a cleanup resumes through neverd_eh_resume
 * (for _Unwind_Resume) or neverd_eh_end_cleanup (for a C++ cleanup's
 * __cxa_end_cleanup), which make the call from a frame laid out as this
 * one at its protected call, within its unwind entry.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__arm__) && defined(__ELF__) && defined(__ARM_EABI__)
        .syntax unified
        .arm
        .text
        .globl  neverd_eh_invoke
        .type   neverd_eh_invoke, %function
        .p2align 2
neverd_eh_invoke:
        .fnstart
        push    {r4, r5, r6, lr}
        .save   {r4, r5, r6, lr}
        mov     r4, r2                  @ pad
        mov     r5, r3                  @ exception
        ldr     r6, [sp, #16]           @ selector, the fifth argument
        mov     r12, r0                 @ thunk
        mov     r0, r1                  @ context
.Lneverd_eh_call_begin:
        blx     r12
.Lneverd_eh_call_end:
        mov     r0, #0
.Lneverd_eh_exit:
        pop     {r4, r5, r6, pc}
.Lneverd_eh_landing:
        str     r0, [r5]
        str     r1, [r6]
        mov     r0, #1
        b       .Lneverd_eh_exit
        .globl  neverd_eh_resume
        .type   neverd_eh_resume, %function
neverd_eh_resume:
        push    {r4, r5, r6, lr}
        bl      _Unwind_Resume
        .globl  neverd_eh_end_cleanup
        .type   neverd_eh_end_cleanup, %function
neverd_eh_end_cleanup:
        push    {r4, r5, r6, lr}
        bl      __cxa_end_cleanup
        .personality neverd_eh_personality
/* The protected call and its landing, relative to this record. */
        .handlerdata
.Lneverd_eh_lsda:
        .long   .Lneverd_eh_call_begin - .Lneverd_eh_lsda
        .long   .Lneverd_eh_call_end - .Lneverd_eh_lsda
        .long   .Lneverd_eh_landing - .Lneverd_eh_lsda
        .fnend
        .size   neverd_eh_invoke, .-neverd_eh_invoke
#endif

#if defined(__ELF__)
        .section .note.GNU-stack,"",%progbits
#endif
