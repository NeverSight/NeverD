#include <stdint.h>

extern int32_t owned_raise(int32_t value);
extern void report_drop(int32_t value);

/* neverd.entry: 0x140001360 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x140001360, 0x14000138C), unwind=0x14001D918
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=int32_t params=1 */
__attribute__((cdecl)) int32_t owned_guarded(int32_t value) {
    owned_raise(value);
    report_drop(value);
    return (uint32_t)value + 7;
}
