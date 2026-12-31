/*===- neverd_abi.h - Machine ABI carriers for translated C ---------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * What C that NeverD translates calls where a call carries a value in a
 * register C has no syntax for. AArch64 hands a callee the storage of a
 * result it returns in memory in X8, the indirect result location register
 * of AAPCS64, which C passes only for a record wider than two registers;
 * C++ and Rust also return smaller values of some types so. The C takes that
 * storage as a function's last parameter. Built for AArch64, a call
 *
 *     fn(a, b) returning its result through X8 into r
 *
 * becomes
 *
 *     ((uint64_t (*)(void *, void *, uint64_t, uint64_t))
 *          neverd_aarch64_call_with_result_regs)(fn, &r, a, b);
 *
 * which calls fn with &r in X8 and a and b in X0 and X1, and a function the
 * C defines that takes such storage keeps its symbol for a native entry,
 * which moves X8 to the parameter its C takes the storage in and branches to
 * its body (neverd_x8_body_ and the function's name), so that native code
 * calls it as it calls the original. Built for another target, which runs no
 * native AArch64 code, the C passes the storage as the last argument and
 * calls nothing here (__neverd_aarch64_x8).
 *
 * Assemble neverd_abi_aarch64.S with the C; built for another target, it
 * holds nothing.
 *
 *===----------------------------------------------------------------------===*/

#ifndef NEVERD_ABI_H
#define NEVERD_ABI_H

#ifdef __cplusplus
extern "C" {
#endif

/* Calls fn with result in X8 and the integer arguments that follow in X0 to
   X7, leaving the floating-point arguments where they are (V0 to V7);
   returns from fn to its caller, with what fn returns. At most eight integer
   words: the seventh and eighth reach it on the stack and fn in X6 and X7.
   Select the entry for exactly the number of supplied slots. A vector or
   floating-point argument uses none. C calls it through a pointer to its own
   type, fn and the storage first: R (*)(void *, void *, A...). */
void neverd_aarch64_call_with_result_regs(void);     /* 0..6 integer words */
void neverd_aarch64_call_with_result_one_slot(void); /* 7 integer words */
void neverd_aarch64_call_with_result(void);

/* Fixed, all-scalar calls with N additional 64-bit stack words use
   (fn, result, N, a3, ..., a7, stack..., a0, a1, a2). The routine reads
   the final three words into X0..X2 and leaves the stack untouched.
   Entries with eight or more scalar arguments use a private frame to
   append the result pointer; they need the same assembly support file. */
void neverd_aarch64_call_with_stacked_result(void);

#if defined(_WIN32) && (defined(__aarch64__) || defined(_M_ARM64))
/* The Windows ARM64 interlocked helper's feature value. The caller owns the
   shared state word and both stores that publish it. */
unsigned int neverd_aarch64_windows_lse(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
