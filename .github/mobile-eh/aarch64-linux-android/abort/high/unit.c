#define _GNU_SOURCE 1
#include <stdint.h>

extern int32_t owned_raise(int32_t value);
extern void report_drop(int32_t value);

/* neverd.entry: 0x15440 */
/* neverd.exception: encoding=dwarf-fde, status=complete, personality=none
 * code=[0x15440, 0x1546C), unwind=0x961C
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=int32_t params=1 */
int32_t owned_guarded(int32_t value) {
    owned_raise(value);
    report_drop(value);
    return (uint32_t)value + 7;
}
