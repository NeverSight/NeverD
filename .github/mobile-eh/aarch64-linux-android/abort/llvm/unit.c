#define _GNU_SOURCE 1
#include <stdbool.h>
#include <stdint.h>


uint64_t owned_raise(uint32_t);
uint64_t report_drop(uint32_t);
/* neverd.exception: encoding=dwarf-fde, status=complete, personality=
 * code=[0x15440, 0x1546C), unwind=0x961C */
uint64_t owned_guarded(uint32_t value) {
    uint64_t call0;
    uint64_t call391;

    call0 = owned_raise(value);
    call391 = report_drop(value);
    return (uint64_t)((uint32_t)((value + 7)));
}

