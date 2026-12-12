#include <stdint.h>

extern int owned_raise();
extern int64_t report_drop();

/* neverd.image: 0x100000000 (original loaded image storage) */
extern uint8_t unk_100000000[458752];
/* neverd.entry: 0x100000B54 */
/* neverd.exception: encoding=compact-unwind, status=complete, personality=none
 * code=[0x100000B54, 0x100000B80)
 * highir.structured_regions=0, fallback_regions=0
 */
int32_t owned_guarded(int64_t arg0) {
    owned_raise(arg0);
    report_drop(arg0);
    return (uint32_t)arg0 + 7;
}
