#include <stdarg.h>
#include <stdint.h>

extern int32_t fcntl_10008E2B0_1001528C0(int32_t arg0, int32_t arg1, ...);

/* neverd.image: 0x100000000 (original loaded image storage) */
extern uint8_t unk_100000000[1759458];
/* neverd.entry: 0x10008E2B0 */
/* fcntl_10008E2B0 jumps to the import fcntl,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int fcntl_10008E2B0(int arg0, int arg1, ...) {
    __asm__("b _fcntl");
}
