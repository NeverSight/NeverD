#include <stdbool.h>
#include <stdint.h>




#ifndef NEVERD_C_AGGREGATE_8fb67614ea7645b3f66ae459af4a4134
#define NEVERD_C_AGGREGATE_8fb67614ea7645b3f66ae459af4a4134
struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 {
    uint64_t field_0;
    uint64_t field_1;
    void* field_2;
    uint64_t field_3;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134) == 32, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134, field_3) == 24, "LLVM aggregate field offset");

#ifndef NEVERD_C_AGGREGATE_a05f74ddb5eca304e2dc435786a04c3c
#define NEVERD_C_AGGREGATE_a05f74ddb5eca304e2dc435786a04c3c
struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c {
    void* field_0;
    uint64_t field_1;
    void* field_2;
    uint64_t field_3;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c) == 32, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c, field_3) == 24, "LLVM aggregate field offset");

void sub_140001594(uint64_t arg0, uint64_t arg1);
uint64_t rust_raise(uint64_t, ...);
uint64_t noisy_dropped(uint64_t, ...);
uint32_t neverd_eh_msvc_invoke(void*, void*, void*, uint64_t, uint64_t, void*, void*);
static void inner_eh_call_1(void* context);
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 inner_eh_unwind[1];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c inner_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 inner_eh_unwind[1] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001594, 0}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c inner_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){inner_eh_unwind, 1, ((void*)0), 0};

uint64_t inner(uint64_t fail) {
    void* v0;
    uint64_t call151;
    uint64_t neverd_eh_continuation2;
    _Alignas(8) uint8_t neverd_eh_call3[8];
    _Alignas(16) uint8_t frame0[112];

    v0 = __builtin_return_address(0);
    *(uint64_t *)((char*)&frame0 + 8) = (uint64_t)v0;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call3) = fail;
    if (!(neverd_eh_msvc_invoke(inner_eh_call_1, &neverd_eh_call3, &inner_eh, 0, -1, ((char*)&frame0 + 32), &neverd_eh_continuation2))) {
        call151 = noisy_dropped(1);
        return 7;
    }
    __builtin_trap();
    __builtin_unreachable();
}


void sub_140001594(uint64_t arg0, uint64_t arg1) {
    noisy_dropped(1);
    return;
}

static void inner_eh_call_1(void* context) {
    uint64_t v0;

    v0 = *(uint64_t *)context;
    rust_raise(v0);
    return;
}


