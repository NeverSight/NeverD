#include <stdint.h>

/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */

extern int32_t owned_raise(int32_t value);
extern void report_drop(int32_t value);

#error "Microsoft C++ exception dispatch requires an ARM64 funclet bridge"
/* neverd.analysis-only: recovered Windows SEH/C++ as readable C. */
/* neverd.entry: 0x140001600 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=__CxxFrameHandler3
 * code=[0x140001600, 0x140001638), unwind=0x14001DC84
 * highir.structured_regions=1, fallback_regions=0
 * cxx.format=fh3, states=1, try_blocks=0, ip_states=3
 * cxx.unwind[0]: to_state=-1, kind=direct, action=0x140001638
 * cxx.ip_state[0]: ip=0x140001600, state=-1
 * cxx.ip_state[1]: ip=0x140001614, state=0
 * cxx.ip_state[2]: ip=0x14000161C, state=-1
 */
/* neverd.debug: return=int32_t params=1 */
__attribute__((cdecl)) int32_t owned_guarded(int32_t value) {
    int32_t var_m4;
    uint32_t t13_1;

    /* C++ unwind-table region [0x140001614, 0x14000161C): dispatch is supplied by the image's exception runtime.
     * cleanup @ 0x0, action @ 0x140001638, type descriptor @ 0x0, state=0, catch-object offset=0, parent-frame offset=0, adjectives=0x0, status=complete, kind=direct, object offset=0
     */
    {
        var_m4 = value;
        owned_raise(value);
    }
    t13_1 = var_m4;
    report_drop(t13_1);
    return t13_1 + 7;
}

/* neverd.entry: 0x140001638 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x140001638, 0x140001654), unwind=0x14001DC98
 * highir.structured_regions=0, fallback_regions=0
 */
void sub_140001638(void) {
    uint32_t var_24;
    report_drop(var_24);
    return;
}
