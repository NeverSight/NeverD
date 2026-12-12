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
#if defined(__ELF__)
        .size   neverd_aarch64_call_with_result, . - neverd_aarch64_call_with_result
        .section .note.GNU-stack,"",%progbits
#endif
#endif
