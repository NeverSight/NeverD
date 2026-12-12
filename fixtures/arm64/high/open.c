#include <stdarg.h>
#include <stdint.h>

extern int32_t open_10008E1C0_100152820(char* arg0, int32_t arg1, ...);

/* neverd.image: 0x100000000 (original loaded image storage) */
extern uint8_t unk_100000000[1759458];
/* neverd.entry: 0x10008E1C0 */
/* open_10008E1C0 jumps to the import open,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int open_10008E1C0(const char *arg0, int arg1, ...) {
    __asm__("b _open");
}
