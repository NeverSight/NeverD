#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifndef __neverd_aarch64_code_address
#if defined(__clang__)
#if __has_feature(ptrauth_calls)
#define __neverd_aarch64_code_address(fn) __builtin_ptrauth_strip((void *)(fn), 0)
#endif
#endif
#ifndef __neverd_aarch64_code_address
#define __neverd_aarch64_code_address(fn) (fn)
#endif
#endif
#ifndef __neverd_aarch64_raw_call
#if defined(__clang__)
#if __has_feature(ptrauth_calls)
#define __neverd_aarch64_raw_call(fn) __builtin_ptrauth_sign_unauthenticated((fn), 0, 0)
#endif
#endif
#ifndef __neverd_aarch64_raw_call
#define __neverd_aarch64_raw_call(fn) (fn)
#endif
#endif




typedef struct Cleanup Cleanup;


#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif

#ifndef NEVERD_TYPE_Cleanup
#define NEVERD_TYPE_Cleanup

struct Cleanup
{
    uint8_t __filler0[1];                                       
};
static_assert(sizeof(struct Cleanup) == 0x1, "Cleanup");
#endif


#ifndef NEVERD_C_AGGREGATE_cb05ffa9141ec71d54b16a46602d7e2b
#define NEVERD_C_AGGREGATE_cb05ffa9141ec71d54b16a46602d7e2b
struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b {
    uint32_t field_0;
    void* field_1;
    uint32_t field_2;
    uint32_t field_3;
    uint32_t field_4;
    uint32_t field_5;
    void* field_6;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b) == 40, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_3) == 20, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_4) == 24, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_5) == 28, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b, field_6) == 32, "LLVM aggregate field offset");

#ifndef NEVERD_C_AGGREGATE_7acdf418890bdd3608cf12464c7c5f24
#define NEVERD_C_AGGREGATE_7acdf418890bdd3608cf12464c7c5f24
struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24 {
    uint32_t field_0;
    void* field_1;
    void* field_2;
    uint64_t field_3;
    void* field_4;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24) == 40, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24, field_3) == 24, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24, field_4) == 32, "LLVM aggregate field offset");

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

#ifndef NEVERD_C_AGGREGATE_426f6bd6eb46f0eec40b2ac95d871113
#define NEVERD_C_AGGREGATE_426f6bd6eb46f0eec40b2ac95d871113
struct neverd_array_2_i64 {
    uint64_t elements[2];
};
#endif
_Static_assert(sizeof(struct neverd_array_2_i64) == 16, "LLVM aggregate size");

#ifndef NEVERD_C_AGGREGATE_798c63de1a997f6535c58fa128b152b7
#define NEVERD_C_AGGREGATE_798c63de1a997f6535c58fa128b152b7
struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 {
    uint64_t field_0;
    void* field_1;
    uint64_t field_2;
    void* field_3;
    struct neverd_array_2_i64 field_4;
    uint64_t field_5;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7) == 56, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_3) == 24, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_4) == 32, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7, field_5) == 48, "LLVM aggregate field offset");

#ifndef NEVERD_C_AGGREGATE_9ce5c54099077a8c747e8f55a3b8c6f3
#define NEVERD_C_AGGREGATE_9ce5c54099077a8c747e8f55a3b8c6f3
struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 {
    uint64_t field_0;
    uint64_t field_1;
    uint64_t field_2;
    void* field_3;
    uint64_t field_4;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3) == 40, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3, field_1) == 8, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3, field_2) == 16, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3, field_3) == 24, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3, field_4) == 32, "LLVM aggregate field offset");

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

void exception_demo_dtor_0(uint64_t arg0, uint64_t arg1);
uint64_t exception_demo_catch_1(uint64_t arg0, uint64_t arg1);
uint64_t _CxxThrowException(uint64_t, uint64_t);
typedef struct Cleanup Cleanup;
extern void Cleanup_dtor(Cleanup* this) __asm__("??1Cleanup@@QEAA@XZ"); 
void* neverd_eh_msvc_throw_info(void*);
uint32_t neverd_eh_msvc_invoke(void*, void*, void*, uint64_t, uint64_t, void*, void*);
static void exception_demo_eh_call_1(void* context);
static void exception_demo_eh_call_2(void* context);
uint32_t printf_140007700(void*, ...) __asm__("printf");
static void exception_demo_catch_1_eh_call_1(void* context);

_Alignas(4096) extern uint8_t unk_140001000[65940];
static const struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b neverd_eh_throw_14000E3D0_types[1];
static struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24 neverd_eh_throw_14000E3D0;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 exception_demo_eh_unwind[3];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 exception_demo_eh_try_0[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 exception_demo_eh_tries[1];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c exception_demo_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 exception_demo_catch_1_eh_unwind[3];
static const char neverd_eh_type_71[3];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 exception_demo_catch_1_eh_try_0[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 exception_demo_catch_1_eh_tries[1];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c exception_demo_catch_1_eh;
static const struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b neverd_eh_throw_14000E3D0_types[1] = {(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b){1, neverd_eh_type_71, 0, -1, 0, 4, ((void*)0)}};
static struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24 neverd_eh_throw_14000E3D0 = (struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24){0, ((void*)0), neverd_eh_throw_14000E3D0_types, 1, ((void*)0)};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 exception_demo_eh_unwind[3] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){0, 1, exception_demo_dtor_0, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 exception_demo_eh_try_0[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, neverd_eh_type_71, -16, exception_demo_catch_1, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 exception_demo_eh_tries[1] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 1, 2, exception_demo_eh_try_0, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c exception_demo_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){exception_demo_eh_unwind, 3, exception_demo_eh_tries, 1};

static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 exception_demo_catch_1_eh_unwind[3] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){0, 1, exception_demo_dtor_0, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}};

static const char neverd_eh_type_71[3] = ".H";

static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 exception_demo_catch_1_eh_try_0[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, neverd_eh_type_71, -16, exception_demo_catch_1, (struct neverd_array_2_i64){{0}}, 0}};

static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 exception_demo_catch_1_eh_tries[1] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 1, 2, exception_demo_catch_1_eh_try_0, 1}};

static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c exception_demo_catch_1_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){exception_demo_catch_1_eh_unwind, 3, exception_demo_catch_1_eh_tries, 1};

uint64_t exception_demo(uint32_t arg0) {
    void* v0;
    void* v1;
    uint32_t v2;
    uint64_t v3;
    uint64_t v4;
    uint32_t ld725;
    uint32_t ld796;
    uint32_t X0_6_0_in7;
    uint64_t neverd_eh_continuation8;
    _Alignas(8) uint8_t neverd_eh_call9[16];
    _Alignas(8) uint8_t neverd_eh_call9110[24];
    _Alignas(16) struct {
        uint8_t gap0[20];
        uint32_t var_m1C;
        uint32_t var_m18;
        uint32_t var_m14;
        uint8_t gap20[16];
        uint64_t var_0;
        uint8_t gap38[72];
    } frame0;

    v0 = __builtin_return_address(0);
    *(uint64_t *)((char*)&frame0 + 8) = (uint64_t)v0;
    frame0.var_m1C = arg0;
    if (arg0) {
        frame0.var_m18 = 0x2A;
        v1 = neverd_eh_msvc_throw_info(&neverd_eh_throw_14000E3D0);
        *(uint64_t *)(uintptr_t)(&neverd_eh_call9) = (uint64_t)(uintptr_t)(&frame0.var_m18);
        *(uint64_t *)((char*)&neverd_eh_call9 + 8) = (uint64_t)v1;
        v2 = neverd_eh_msvc_invoke(exception_demo_eh_call_1, &neverd_eh_call9, &exception_demo_eh, 1, -1, &frame0.var_0, &neverd_eh_continuation8);
        v3 = neverd_eh_continuation8;
        if ((uint64_t)(v3) == 0x140003DF8) {
            goto L_bb_5;
        }
        __builtin_trap();
        __builtin_unreachable();
    }
    frame0.var_m14 = 0;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call9110) = (uint64_t)(uintptr_t)(((char*)&frame0 + 16));
    { void* memory_value11 = Cleanup_dtor;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call9110 + 8)), &memory_value11, 8);
    }
    if (!(neverd_eh_msvc_invoke(exception_demo_eh_call_2, &neverd_eh_call9110, &exception_demo_eh, 0, -1, &frame0.var_0, &neverd_eh_continuation8))) {
        ld725 = frame0.var_m14;
        X0_6_0_in7 = ld725;
        goto L_bb_6;
    }
    v4 = neverd_eh_continuation8;
    if ((uint64_t)(v4) == 0x140003DF8) {
        goto L_bb_5;
    }
    __builtin_trap();
    __builtin_unreachable();
L_bb_5:
    ld796 = *(uint32_t *)((char*)&frame0 + 36);
    X0_6_0_in7 = ld796;
L_bb_6:
    return (uint64_t)((uint32_t)(X0_6_0_in7));
}



void exception_demo_dtor_0(uint64_t arg0, uint64_t arg1) {
    Cleanup_dtor((void *)(uintptr_t)((arg1 + -32)));
    return;
}



uint64_t exception_demo_catch_1(uint64_t arg0, uint64_t arg1) {
    void* memptr391;
    uint32_t ld2;
    uint32_t ld483;
    uint64_t neverd_eh_continuation4;
    _Alignas(8) uint8_t neverd_eh_call0[16];

    memptr391 = (void*)(arg1 + -16);
    ld2 = *(uint32_t *)memptr391;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call0) = (uint64_t)((uint32_t)(ld2));
    if (!(neverd_eh_msvc_invoke(exception_demo_catch_1_eh_call_1, &neverd_eh_call0, &exception_demo_catch_1_eh, 2, 2, (void*)arg1, &neverd_eh_continuation4))) {
        ld483 = *(uint32_t *)memptr391;
        *(uint32_t *)((void*)(arg1 + -12)) = ld483;
        return 0x140003DF8;
    }
    __builtin_trap();
    __builtin_unreachable();
}

static void exception_demo_eh_call_1(void* context) {
    uint64_t v0;
    uint64_t v1;

    v0 = *(uint64_t *)context;
    v1 = *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL));
    _CxxThrowException(v0, v1);
    __builtin_unreachable();
}

static void exception_demo_eh_call_2(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, ...))(v1)))(v0);
    return;
}


static void exception_demo_catch_1_eh_call_1(void* context) {
    uint64_t v0;

    v0 = *(uint64_t *)context;
    *(uint32_t *)((void*)((uint8_t*)(context) + 0x8ULL)) = printf_140007700((void*)(uintptr_t)((uint64_t)(uintptr_t)(unk_140001000) + 0xB328ULL) , v0);
    return;
}


