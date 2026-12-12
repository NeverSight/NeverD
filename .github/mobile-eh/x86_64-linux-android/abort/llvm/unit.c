#define _GNU_SOURCE 1
#include <stdbool.h>
#include <stdint.h>


uint64_t owned_raise(uint32_t);
uint64_t report_drop(uint32_t);
/* neverd.exception: encoding=dwarf-fde, status=complete, personality=
 * code=[0x14D90, 0x14DAD), unwind=0xB0E0 */
uint32_t owned_guarded(uint32_t value) {
    uint64_t call0;
    uint64_t call261;

    call0 = owned_raise(value);
    call261 = report_drop(value);
    return (value + 7);
}

