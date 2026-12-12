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

extern void fixture_impl_0_drop(fixture__Guard* self) __asm__("fixture::impl$0::drop");

/* neverd.entry: 0x1400014E0 */
/* core::ptr::drop_in_place<fixture::Guard> */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x1400014E0, 0x140001504), unwind=0x14001F3AC
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=void params=1 */
__attribute__((cdecl)) void core_ptr_drop_in_place(fixture__Guard* arg0) __asm__("core::ptr::drop_in_place<fixture::Guard>");
void core_ptr_drop_in_place(fixture__Guard* arg0) {
    fixture_impl_0_drop(arg0);
    return;
}
