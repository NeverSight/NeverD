#include <excpt.h>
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
#error "Microsoft C++ exception dispatch requires an ARM64 funclet bridge"
/* neverd.analysis-only: recovered Windows SEH/C++ as readable C; Microsoft C++ exception dispatch requires an ARM64 funclet bridge. */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=__CxxFrameHandler3
 * code=[0x140003024, 0x140003070), unwind=0x140020D1C
 * cxx.format=fh3, states=1, try_blocks=0, ip_states=3
 * cxx.unwind[0]: to_state=-1, kind=direct, action=0x140003070
 * cxx.ip_state[0]: ip=0x140003024, state=-1
 * cxx.ip_state[1]: ip=0x140003040, state=0
 * cxx.ip_state[2]: ip=0x140003044, state=-1
 */
uint64_t owned_guarded(uint32_t value) {
    void* v0;
    uint64_t call1;
    uint32_t v2;
    uint64_t call943;
    uint32_t var_m30;
    uint32_t var_m2C;
    fixture__Guard var_m28;
    uint32_t var_m24;
    _Alignas(16) uint8_t frame0[128];

    try {
        v0 = __builtin_return_address(0);
        *(uint64_t *)((char*)&frame0 + 24) = (uint64_t)v0;
        var_m24 = value;
        var_m28.__0 = value;
        call1 = owned_raise(value);
        v2 = (uint32_t)(call1);
        var_m2C = v2;
        var_m30 = (v2 + 7);
        call943 = core_ptr_drop_in_place((uint64_t)(uintptr_t)(&var_m28));
        return (uint64_t)((uint32_t)(var_m30));
    } /* unwind cleanup */
}

