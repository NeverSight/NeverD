#include <stdarg.h>
#include <stdint.h>

extern int32_t fcntl_10955D8_1162750(int32_t arg0, int32_t arg1, ...);

/* neverd.image: 0x1000000 (original loaded image storage) */
extern uint8_t unk_1000000[1640464];
/* neverd.entry: 0x10955D8 */
/* fcntl_10955D8 jumps to the import fcntl,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int fcntl_10955D8(int arg0, int arg1, ...) {
    __asm__("jmp _fcntl");
}
