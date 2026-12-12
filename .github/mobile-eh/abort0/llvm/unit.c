#include <stdbool.h>
#include <stdint.h>

/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */


typedef struct fixture__Guard fixture__Guard;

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


uint64_t owned_raise(uint32_t, ...);
uint64_t core_ptr_drop_in_place(uint64_t, ...) __asm__("core::ptr::drop_in_place<fixture::Guard>");
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=
 * code=[0x140002CE4, 0x140002D28), unwind=0x14001F648 */
uint64_t owned_guarded(uint32_t value) {
    void* v0;
    uint64_t call1;
    uint64_t ld2;
    uint64_t call893;
    _Alignas(16) struct {
        uint8_t gap0[20];
        uint32_t var_m1C;
        uint32_t var_m18;
        uint32_t var_m14;
        uint8_t gap20[8];
        fixture__Guard _guard;
        uint8_t gap2C[84];
    } frame0;

    v0 = __builtin_return_address(0);
    *(uint64_t *)(uintptr_t)(&frame0._guard) = (uint64_t)v0;
    frame0.var_m14 = value;
    *(uint64_t *)((char*)&frame0 + 8) = (uint64_t)(uintptr_t)(&frame0.var_m18);
    frame0.var_m18 = value;
    call1 = owned_raise(value);
    ld2 = *(uint64_t *)((char*)&frame0 + 8);
    frame0.var_m1C = ((uint32_t)(call1) + 7);
    call893 = core_ptr_drop_in_place(ld2);
    return (uint64_t)((uint32_t)(frame0.var_m1C));
}

