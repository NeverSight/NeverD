#include <stdbool.h>
#include <stdint.h>

/* Scalars are read and written through plain pointer casts at any address:
   build for a target with unaligned access, with -fno-strict-aliasing. */


#ifndef NEVERD_C_AGGREGATE_e5fe1fd6a94152b944406bccf437ca7b
#define NEVERD_C_AGGREGATE_e5fe1fd6a94152b944406bccf437ca7b
struct neverd_eh_pad {
    uint64_t field_0;
    void* field_1;
    uint64_t field_2;
    uint64_t field_3;
};
#endif
_Static_assert(sizeof(struct neverd_eh_pad) == 32, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_eh_pad, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_eh_pad, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_eh_pad, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_eh_pad, field_3) == 24, "LLVM aggregate field offset");

uint64_t owned_raise(uint64_t);
uint64_t report_drop(uint64_t);
extern void _Unwind_Resume(void *);
uint32_t neverd_eh_invoke(void*, void*, void*, void*, void*);
static void owned_guarded_eh_call_1(void* context);
static struct neverd_eh_pad eh_pad_100000D98;
static struct neverd_eh_pad eh_pad_100000D98 = (struct neverd_eh_pad){3, ((void*)0), 0, 1};
/* neverd.exception: encoding=compact-unwind, status=complete, personality=_rust_eh_personality
 * code=[0x100000D6C, 0x100000DAC) */
uint64_t owned_guarded(uint64_t arg0) {
    uint64_t call551;
    void* eh_exception_value2;
    uint64_t call863;
    _Alignas(8) uint8_t owned_guarded_eh_call_1_arguments0[16];
    void* eh_exception4;
    uint64_t eh_selector5;

    *(uint64_t *)(uintptr_t)(&owned_guarded_eh_call_1_arguments0) = arg0;
    if (!(neverd_eh_invoke(owned_guarded_eh_call_1, &owned_guarded_eh_call_1_arguments0, &eh_pad_100000D98, &eh_exception4, &eh_selector5))) {
        call551 = report_drop(arg0);
        return (uint64_t)((uint32_t)((arg0 + 7)));
    }
    eh_exception_value2 = eh_exception4;
    call863 = report_drop(arg0);
    _Unwind_Resume((void *)(uintptr_t)((uint64_t)eh_exception_value2));
    __builtin_unreachable();
}

static void owned_guarded_eh_call_1(void* context) {
    uint64_t argument00;

    argument00 = *(uint64_t *)((void*)((uint8_t*)(context)));
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL)) = owned_raise(argument00);
    return;
}

/* neverd.support: neverd_eh.h neverd_eh_aarch64.S neverd_eh_itanium.cpp (NeverD's C support library, resources/c-support: build neverd_eh_itanium.cpp against the program's C++ runtime, and this C with unwind tables) */
