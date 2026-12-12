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

extern void core_ptr_drop_in_place(fixture__Guard* arg0) __asm__("core::ptr::drop_in_place<fixture::Guard>");
extern int32_t owned_raise(int32_t value);

#error "Microsoft C++ exception dispatch requires an ARM64 funclet bridge"
/* neverd.analysis-only: recovered Windows SEH/C++ as readable C. */
/* neverd.entry: 0x140003024 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=__CxxFrameHandler3
 * code=[0x140003024, 0x140003070), unwind=0x140020D1C
 * highir.structured_regions=1, fallback_regions=0
 * cxx.format=fh3, states=1, try_blocks=0, ip_states=3
 * cxx.unwind[0]: to_state=-1, kind=direct, action=0x140003070
 * cxx.ip_state[0]: ip=0x140003024, state=-1
 * cxx.ip_state[1]: ip=0x140003040, state=0
 * cxx.ip_state[2]: ip=0x140003044, state=-1
 */
/* neverd.debug: return=int32_t params=1 */
__attribute__((cdecl)) int32_t owned_guarded(int32_t value) {
    _Alignas(16) struct frame_140003024 {
        uint32_t var_m30;
        uint32_t var_m2C;
        int32_t var_m28;
        int32_t var_m24;
        uint8_t gap10[16];
        uint64_t var_m10;
        uint8_t gap28[24];
    } stack_storage;
    int64_t v20_0;

    stack_storage.var_m10 = -2;
    stack_storage.var_m24 = value;
    stack_storage.var_m28 = value;
    /* C++ unwind-table region [0x140003040, 0x140003044): dispatch is supplied by the image's exception runtime.
     * cleanup @ 0x0, action @ 0x140003070, type descriptor @ 0x0, state=0, catch-object offset=0, parent-frame offset=0, adjectives=0x0, status=complete, kind=direct, object offset=0
     */
    {
        v20_0 = (uint32_t)((uint64_t)((uint32_t)owned_raise(value)));
    }
    stack_storage.var_m2C = v20_0;
    stack_storage.var_m30 = stack_storage.var_m2C + 7;
    core_ptr_drop_in_place((fixture__Guard*)&stack_storage.var_m28);
    return stack_storage.var_m30;
}

/* neverd.entry: 0x140003070 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x140003070, 0x140003084), unwind=0x140020D30
 * highir.structured_regions=0, fallback_regions=0
 */
void sub_140003070(void) {
    _Alignas(16) uint8_t stack_storage[32];
    core_ptr_drop_in_place((fixture__Guard*)(uintptr_t)__builtin_bit_cast(int64_t, (uint64_t)(__builtin_trap(), 0 /* incoming register has no definition at 0x140003078 */) - 8));
    return;
}
