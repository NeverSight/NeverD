#include <stdbool.h>
#include <stdint.h>


typedef struct fixture__Guard fixture__Guard;
uint64_t fixture_impl_0_drop(uint64_t, ...) __asm__("fixture::impl$0::drop");
/* core::ptr::drop_in_place<fixture::Guard> */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=
 * code=[0x1400014E0, 0x140001504), unwind=0x14001F3AC */
void core_ptr_drop_in_place(fixture__Guard* arg0) __asm__("core::ptr::drop_in_place<fixture::Guard>");
void core_ptr_drop_in_place(fixture__Guard* arg0) {
    fixture_impl_0_drop(((uint64_t)(uintptr_t)arg0));
    return;
}

