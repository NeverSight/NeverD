#define _GNU_SOURCE 1
#include <stdint.h>

extern int32_t owned_raise(int32_t value);
extern void report_drop(int32_t value);

/* neverd.entry: 0x14D90 */
/* neverd.exception: encoding=dwarf-fde, status=complete, personality=none
 * code=[0x14D90, 0x14DAD), unwind=0xB0E0
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=int32_t params=1 */
int32_t owned_guarded(int32_t value) {
    uint64_t v0;

    v0 = (uint32_t)value;
    owned_raise(value);
    report_drop(v0);
    return v0 + 7;
}
