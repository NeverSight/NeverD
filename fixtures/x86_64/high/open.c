#include <stdarg.h>
#include <stdint.h>

extern int32_t open_1095566_11626B8(char* arg0, int32_t arg1, ...);

/* neverd.image: 0x1000000 (original loaded image storage) */
extern uint8_t unk_1000000[1640464];
/* neverd.entry: 0x1095566 */
/* open_1095566 jumps to the import open,
   which receives every argument passed here, the variadic ones too. */
__attribute__((naked)) int open_1095566(const char *arg0, int arg1, ...) {
    __asm__("jmp _open");
}
