#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef __neverd_aarch64_code_address
#if defined(__clang__)
#if __has_feature(ptrauth_calls)
#define __neverd_aarch64_code_address(fn) __builtin_ptrauth_strip((void *)(fn), 0)
#endif
#endif
#ifndef __neverd_aarch64_code_address
#define __neverd_aarch64_code_address(fn) (fn)
#endif
#endif
#ifndef __neverd_aarch64_raw_call
#if defined(__clang__)
#if __has_feature(ptrauth_calls)
#define __neverd_aarch64_raw_call(fn) __builtin_ptrauth_sign_unauthenticated((fn), 0, 0)
#endif
#endif
#ifndef __neverd_aarch64_raw_call
#define __neverd_aarch64_raw_call(fn) (fn)
#endif
#endif


/* open_10008E1C0 jumps to the import open,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int open_10008E1C0(const char *arg0, int arg1, ...) {
    __asm__("b _open");
}

