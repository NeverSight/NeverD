/*===- neverd_abi_aarch64.S - Machine ABI carriers for AArch64 -----------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * neverd_aarch64_call_with_result(fn, result, a0, ..., a7), for AAPCS64 on
 * ELF (Linux, Android), Mach-O (macOS, iOS) and Windows: calls fn with
 * result in X8, the indirect result location register, and a0 to a7 in X0
 * to X7. a6 and a7, if present, arrive in the first two stack slots. Select
 * the entry for the number of slots actually supplied. A tail caller need
 * not have a frame or even readable memory above SP.
 * The bridge branches to fn, which returns to the caller:
 * no frame of its own is ever on the stack, so an exception fn raises
 * unwinds straight into the caller, and fn's results reach the caller where
 * fn leaves them.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__aarch64__) || defined(_M_ARM64)
#if defined(__APPLE__)
#define NEVERD_SYMBOL(name) _##name
#else
#define NEVERD_SYMBOL(name) name
#endif

        .text
        .macro  route_result name, slots
        .globl  \name
#if defined(__ELF__)
        .type   \name,%function
#endif
        .p2align 2
\name:
        mov     x16, x0
        mov     x8, x1
        mov     x0, x2
        mov     x1, x3
        mov     x2, x4
        mov     x3, x5
        mov     x4, x6
        mov     x5, x7
        .if     \slots == 2
        ldp     x6, x7, [sp]
        .elseif \slots == 1
        ldr     x6, [sp]
        .endif
        br      x16
#if defined(_WIN32)
/* The Windows interlocked dispatcher's feature query. Keep the faulting
   instruction and its language handler in the same assembly unit. An
   ordinary C __try around inline assembly can lose the exception range
   when the compiler assumes only calls can raise.
 */
        .p2align 2
        .globl  neverd_aarch64_windows_lse
        .seh_proc neverd_aarch64_windows_lse
neverd_aarch64_windows_lse:
        .seh_handler .Lneverd_lse_handler, @except
        .seh_endprologue
        mov     x0, xzr
.Lneverd_read_level:
        mrs     x0, CurrentEL
        tst     x0, #12
        b.ne    .Lneverd_read_isar
        mov     x9, #0x7ffe0000
        ldrb    w0, [x9, #0x296]
        ret
.Lneverd_read_isar:
        mrs     x9, ID_AA64ISAR0_EL1
        ubfx    x9, x9, #20, #4
        cmp     x9, #2
        cset    w0, hs
        ret
        .seh_endfunclet
        .seh_handlerdata
        .rva    .Lneverd_read_level
        .text
        .seh_endproc

/* Only an illegal instruction at the CurrentEL read resumes with the
   initial zero. Any other fault keeps searching for a handler. */
        .p2align 2
.Lneverd_lse_handler:
        ldr     w9, [x0]                // EXCEPTION_RECORD.ExceptionCode
        mov     w10, #0x1d
        movk    w10, #0xc000, lsl #16
        mov     w0, #1                  // ExceptionContinueSearch
        cmp     w9, w10
        b.ne    .Lneverd_lse_done
        ldr     x9, [x2, #0x108]        // CONTEXT.Pc
        adr     x10, .Lneverd_read_level
        cmp     x9, x10
        b.ne    .Lneverd_lse_done
        add     x9, x9, #4
        str     x9, [x2, #0x108]
        mov     w0, wzr                 // ExceptionContinueExecution
.Lneverd_lse_done:
        ret
#endif
#if defined(__ELF__)
        .size   \name, . - \name
#endif
        .endm

        route_result NEVERD_SYMBOL(neverd_aarch64_call_with_result_regs), 0
        route_result NEVERD_SYMBOL(neverd_aarch64_call_with_result_one_slot), 1
        route_result NEVERD_SYMBOL(neverd_aarch64_call_with_result), 2

/* With more than eight scalar words the caller passes fn, result, count,
   a3 ... aN, a0, a1, a2. Thus X3..X7 and every stack argument already
   occupy their final locations. Only read the three words at the end. */
        .globl  NEVERD_SYMBOL(neverd_aarch64_call_with_stacked_result)
#if defined(__ELF__)
        .type   neverd_aarch64_call_with_stacked_result,%function
#endif
        .p2align 2
NEVERD_SYMBOL(neverd_aarch64_call_with_stacked_result):
        mov     x16, x0
        mov     x8, x1
        add     x17, sp, x2, lsl #3
        ldp     x0, x1, [x17]
        ldr     x2, [x17, #16]
        br      x16
#if defined(__ELF__)
        .size   neverd_aarch64_call_with_stacked_result, . - neverd_aarch64_call_with_stacked_result
#endif

#if defined(__ELF__) || defined(__APPLE__)
/* A native entry supplies X9 = its local body thunk and X10 = the number
   of ordinary stack words. Keep the transfer local: these are scratch
   registers, not parameters preserved across lazy binding. The original
   argument area may have no space after its last word. Copy it to an
   aligned outgoing frame with one more word for the body's result pointer. */
        .globl  NEVERD_SYMBOL(neverd_aarch64_enter_with_stacked_result)
#if defined(__ELF__)
        .hidden neverd_aarch64_enter_with_stacked_result
        .type   neverd_aarch64_enter_with_stacked_result,%function
#else
        .private_extern NEVERD_SYMBOL(neverd_aarch64_enter_with_stacked_result)
#endif
        .p2align 2
NEVERD_SYMBOL(neverd_aarch64_enter_with_stacked_result):
        .cfi_startproc
        stp     x29, x30, [sp, #-16]!
        .cfi_def_cfa_offset 16
        .cfi_offset x29, -16
        .cfi_offset x30, -8
        mov     x29, sp
        .cfi_def_cfa_register x29
        add     x11, x10, #2
        bic     x11, x11, #1
        sub     sp, sp, x11, lsl #3
        mov     x11, sp
        add     x12, x29, #16
        cbz     x10, 2f
1:      ldr     x13, [x12], #8
        str     x13, [x11], #8
        subs    x10, x10, #1
        b.ne    1b
2:      str     x8, [x11]
        blr     x9
        mov     sp, x29
        .cfi_def_cfa_register sp
        ldp     x29, x30, [sp], #16
        .cfi_def_cfa_offset 0
        .cfi_restore x29
        .cfi_restore x30
        ret
        .cfi_endproc
#if defined(__ELF__)
        .size   neverd_aarch64_enter_with_stacked_result, . - neverd_aarch64_enter_with_stacked_result
#endif
#endif
#if defined(__ELF__)
        .section .note.GNU-stack,"",%progbits
#endif
#endif
