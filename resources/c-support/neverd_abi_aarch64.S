/*===- neverd_abi_aarch64.S - Machine ABI carriers for AArch64 -----------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * neverd_aarch64_call_with_result(fn, result, a0, ..., a7), for AAPCS64 on
 * ELF (Linux, Android), Mach-O (macOS, iOS) and Windows: calls fn with
 * result in X8, the indirect result location register, and a0 to a7 in X0
 * to X7. a6 and a7 arrive in the first two stack slots, as eight-byte words
 * the caller passes them in. It branches to fn, which returns to the caller:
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
        .globl  NEVERD_SYMBOL(neverd_aarch64_call_with_result)
#if defined(__ELF__)
        .type   neverd_aarch64_call_with_result,%function
#endif
        .p2align 2
NEVERD_SYMBOL(neverd_aarch64_call_with_result):
        mov     x16, x0
        mov     x8, x1
        mov     x0, x2
        mov     x1, x3
        mov     x2, x4
        mov     x3, x5
        mov     x4, x6
        mov     x5, x7
        ldr     x6, [sp]
        ldr     x7, [sp, #8]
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
        .size   neverd_aarch64_call_with_result, . - neverd_aarch64_call_with_result
        .section .note.GNU-stack,"",%progbits
#endif
#endif
