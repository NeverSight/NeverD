#include <stdbool.h>
#include <stdint.h>
#include <string.h>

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

void sub_1400050E4(uint64_t arg0, uint64_t arg1);
uint64_t sub_1400050F8(uint64_t arg0, uint64_t arg1);
uint64_t sub_1400035A8(uint64_t, uint64_t);
uint64_t sub_140003600(uint64_t, uint64_t);
uint64_t _CxxThrowException(uint64_t, uint64_t);
void* neverd_eh_msvc_throw_info(void*);
uint32_t neverd_eh_msvc_invoke(void*, void*, void*, uint64_t, uint64_t, void*, void*);
static void sub_1400038E0_eh_call_1(void* context);
static void sub_1400038E0_eh_call_2(void* context);
static void sub_1400038E0_eh_call_3(void* context);
uint64_t sub_1400035D0(uint64_t);
static const struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b neverd_eh_throw_140007388_types[1];
static struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24 neverd_eh_throw_140007388;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400038E0_eh_unwind[3];
static const char neverd_eh_type_43[30];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400038E0_eh_try_0[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400038E0_eh_tries[1];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400038E0_eh;
static const struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b neverd_eh_throw_140007388_types[1] = {(struct neverd_aggregate_cb05ffa9141ec71d54b16a46602d7e2b){0, neverd_eh_type_43, 0, -1, 0, 4, ((void*)0)}};
static struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24 neverd_eh_throw_140007388 = (struct neverd_aggregate_7acdf418890bdd3608cf12464c7c5f24){0, ((void*)0), neverd_eh_throw_140007388_types, 1, ((void*)0)};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400038E0_eh_unwind[3] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){0, 1, sub_1400050E4, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}};

static const char neverd_eh_type_43[30] = ".\?AUProbeError@\?A0x45f15ae2@@";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400038E0_eh_try_0[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){9, neverd_eh_type_43, -72, sub_1400050F8, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400038E0_eh_tries[1] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 1, 2, sub_1400038E0_eh_try_0, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400038E0_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){sub_1400038E0_eh_unwind, 3, sub_1400038E0_eh_tries, 1};

uint64_t sub_1400038E0(uint32_t arg0) {
    void* v0;
    uint64_t v1;
    uint64_t v2;
    void* v3;
    uint32_t v4;
    uint64_t v5;
    uint32_t ld1486;
    uint64_t neverd_eh_continuation7;
    _Alignas(8) uint8_t neverd_eh_call8[24];
    _Alignas(8) uint8_t neverd_eh_call1569[24];
    _Alignas(8) uint8_t neverd_eh_call16010[16];
    _Alignas(16) struct {
        uint8_t gap0[128];
        uint32_t var_m60;
        uint8_t gap84[28];
        uint64_t var_m40;
        uint8_t gapA8[56];
    } frame0;

    v0 = __builtin_return_address(0);
    *(uint64_t *)((char*)&frame0 + 120) = (uint64_t)v0;
    memset(&frame0.var_m40, 0, 0x40);
    frame0.var_m60 = (arg0 & 0x3F);
    *(uint8_t *)((void*)(((uint64_t)((uint32_t)(arg0)) | -64) + (uint64_t)(uintptr_t)(((char*)&frame0 + 224)))) = 5;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call8) = (uint64_t)(uintptr_t)(((char*)&frame0 + 136));
    { void* memory_value11 = sub_1400035A8;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call8 + 8)), &memory_value11, 8);
    }
    if (!(neverd_eh_msvc_invoke(sub_1400038E0_eh_call_1, &neverd_eh_call8, &sub_1400038E0_eh, 0, -1, ((char*)&frame0 + 224), &neverd_eh_continuation7))) {
        goto L_neverd_eh_returned;
    }
    v1 = neverd_eh_continuation7;
    if ((uint64_t)(v1) == 0x140003970) {
        goto L_bb_3;
    }
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned:
    *(uint64_t *)(uintptr_t)(&neverd_eh_call1569) = (uint64_t)(uintptr_t)(((char*)&frame0 + 132));
    { void* memory_value12 = sub_140003600;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call1569 + 8)), &memory_value12, 8);
    }
    if (!(neverd_eh_msvc_invoke(sub_1400038E0_eh_call_2, &neverd_eh_call1569, &sub_1400038E0_eh, 1, -1, ((char*)&frame0 + 224), &neverd_eh_continuation7))) {
        goto L_neverd_eh_returned157;
    }
    v2 = neverd_eh_continuation7;
    if ((uint64_t)(v2) == 0x140003970) {
        goto L_bb_3;
    }
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned157:
    v3 = neverd_eh_msvc_throw_info(&neverd_eh_throw_140007388);
    *(uint64_t *)(uintptr_t)(&neverd_eh_call16010) = (uint64_t)(uintptr_t)(((char*)&frame0 + 132));
    *(uint64_t *)((char*)&neverd_eh_call16010 + 8) = (uint64_t)v3;
    v4 = neverd_eh_msvc_invoke(sub_1400038E0_eh_call_3, &neverd_eh_call16010, &sub_1400038E0_eh, 1, -1, ((char*)&frame0 + 224), &neverd_eh_continuation7);
    v5 = neverd_eh_continuation7;
    if ((uint64_t)(v5) == 0x140003970) {
        goto L_bb_3;
    }
    __builtin_trap();
    __builtin_unreachable();
L_bb_3:
    ld1486 = *(uint32_t *)((char*)&frame0 + 140);
    return (uint64_t)((uint32_t)(ld1486));
}


void sub_1400050E4(uint64_t arg0, uint64_t arg1) {
    uint64_t add180;

    add180 = arg1 + -88;
    sub_1400035D0(add180);
    return;
}


uint64_t sub_1400050F8(uint64_t arg0, uint64_t arg1) {
    uint32_t ld0;
    uint8_t ld691;
    uint64_t ld792;
    uint32_t ld833;

    ld0 = *(uint32_t *)((void*)(arg1 + -96));
    ld691 = *(uint8_t *)((void*)((arg1 + -64) + (uint64_t)((uint32_t)(ld0))));
    ld792 = *(uint64_t *)((void*)(arg1 + -72));
    ld833 = *(uint32_t *)((void*)ld792);
    *(uint32_t *)((void*)(arg1 + -84)) = (ld833 + (uint32_t)((uint8_t)(ld691)));
    return 0x140003970;
}

static void sub_1400038E0_eh_call_1(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, uint64_t))(v1)))(v0, 100);
    return;
}

static void sub_1400038E0_eh_call_2(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, uint64_t))(v1)))(v0, 0x25);
    return;
}

static void sub_1400038E0_eh_call_3(void* context) {
    uint64_t v0;
    uint64_t v1;

    v0 = *(uint64_t *)context;
    v1 = *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL));
    _CxxThrowException(v0, v1);
    __builtin_unreachable();
}


