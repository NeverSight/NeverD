#include <stdbool.h>
#include <stdint.h>


uint64_t owned_raise(uint64_t);
uint64_t report_drop(uint64_t);
/* neverd.exception: encoding=compact-unwind, status=complete, personality=
 * code=[0x10000437C, 0x1000043A8) */
uint64_t owned_guarded(uint64_t arg0) {
    uint64_t call0;
    uint64_t call471;

    call0 = owned_raise(arg0);
    call471 = report_drop(arg0);
    return (uint64_t)((uint32_t)((arg0 + 7)));
}

