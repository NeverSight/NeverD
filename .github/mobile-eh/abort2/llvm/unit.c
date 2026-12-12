#include <stdbool.h>
#include <stdint.h>


uint64_t owned_raise(uint32_t, ...);
uint64_t report_drop(uint64_t, ...);
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=
 * code=[0x140001360, 0x14000138C), unwind=0x14001D918 */
uint64_t owned_guarded(uint32_t value) {
    uint64_t call0;
    uint64_t call421;

    call0 = owned_raise(value);
    call421 = report_drop((uint64_t)((uint32_t)(value)));
    return (uint64_t)((uint32_t)((value + 7)));
}

