#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */


/* fcntl_10955D8 jumps to the import fcntl,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int fcntl_10955D8(int arg0, int arg1, ...) {
    __asm__("jmp _fcntl");
}

