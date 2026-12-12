typedef struct fixture__Guard fixture__Guard;

#include <stdint.h>

// 1 types, from the program's local types.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif

#ifndef NEVERD_TYPE_fixture__Guard
#define NEVERD_TYPE_fixture__Guard
// fixture::Guard: 0x4 (4) bytes
struct fixture__Guard
{
    int32_t __0;                                                // 0x0
};
static_assert(sizeof(struct fixture__Guard) == 0x4, "fixture::Guard");
static_assert(offsetof(struct fixture__Guard, __0) == 0x0, "fixture::Guard.__0");
#endif


/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */

extern void report_drop(int32_t value);

/* neverd.entry: 0x140001E08 */
/* fixture::impl$0::drop */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x140001E08, 0x140001E30), unwind=0x14001F4F8
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=void params=1 */
__attribute__((cdecl)) void fixture_impl_0_drop(fixture__Guard* self) __asm__("fixture::impl$0::drop");
void fixture_impl_0_drop(fixture__Guard* self) {
    report_drop(self->__0);
    return;
}
