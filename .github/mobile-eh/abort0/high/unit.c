typedef struct fixture__Guard fixture__Guard;

#include <stdint.h>

/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */

extern void core_ptr_drop_in_place(fixture__Guard* arg0) __asm__("core::ptr::drop_in_place<fixture::Guard>");
extern int32_t owned_raise(int32_t value);

/* neverd.entry: 0x140002CE4 */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=none
 * code=[0x140002CE4, 0x140002D28), unwind=0x14001F648
 * highir.structured_regions=0, fallback_regions=0
 */
/* neverd.debug: return=int32_t params=1 */
__attribute__((cdecl)) int32_t owned_guarded(int32_t value) {
    _Alignas(16) struct frame_140002CE4 {
        uint8_t gap0[8];
        int64_t var_m28;
        uint8_t gap10[4];
        uint32_t var_m1C;
        int32_t var_m18;
        int32_t var_m14;
        uint8_t gap20[32];
    } stack_storage;
    int64_t v19_0;

    stack_storage.var_m14 = value;
    stack_storage.var_m28 = (uintptr_t)&stack_storage.var_m18;
    stack_storage.var_m18 = value;
    v19_0 = (uint32_t)((uint64_t)((uint32_t)owned_raise(value)));
    stack_storage.var_m1C = (uint32_t)v19_0 + 7;
    core_ptr_drop_in_place((fixture__Guard*)(uintptr_t)stack_storage.var_m28);
    return stack_storage.var_m1C;
}
