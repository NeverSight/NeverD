#include <stdbool.h>
#include <stdint.h>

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

#ifndef __neverd_aarch64_x8
#if defined(__aarch64__)
#define __neverd_aarch64_x8 1
#else
#define __neverd_aarch64_x8 0
#endif
#define __neverd_x8_text(x) #x
#define __neverd_x8_label(x) __neverd_x8_text(x)
#define __neverd_x8_symbol(name) __neverd_x8_label(__USER_LABEL_PREFIX__) #name
void neverd_aarch64_call_with_result(void);
#endif




typedef struct core__any__TypeId core__any__TypeId;


#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif

struct tuple___;

#ifndef NEVERD_TYPE_core__any__TypeId
#define NEVERD_TYPE_core__any__TypeId

struct core__any__TypeId
{
    struct tuple___ *data[2];                                   
};
static_assert(sizeof(struct core__any__TypeId) == 0x10, "core::any::TypeId");
static_assert(offsetof(struct core__any__TypeId, data) == 0x0, "core::any::TypeId.data");
#endif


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

#ifndef NEVERD_C_AGGREGATE_b65adb65863b28d03483b82654c34b01
#define NEVERD_C_AGGREGATE_b65adb65863b28d03483b82654c34b01
struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 {
    uint64_t field_0;
    uint64_t field_1;
};
#endif
_Static_assert(sizeof(struct neverd_aggregate_b65adb65863b28d03483b82654c34b01) == 16, "LLVM aggregate size");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_b65adb65863b28d03483b82654c34b01, field_0) == 0, "LLVM aggregate field offset");
_Static_assert(__builtin_offsetof(struct neverd_aggregate_b65adb65863b28d03483b82654c34b01, field_1) == 8, "LLVM aggregate field offset");

void sub_1400016CC(uint64_t arg0, uint64_t arg1);
uint64_t sub_1400016D8(uint64_t arg0, uint64_t arg1);
void sub_140001704(uint64_t arg0, uint64_t arg1);
uint64_t sub_140001710(uint64_t arg0, uint64_t arg1);
void sub_14000173C(uint64_t arg0, uint64_t arg1);
void sub_140001758(uint64_t arg0, uint64_t arg1);
void sub_140001774(uint64_t arg0, uint64_t arg1);
uint64_t inner(uint64_t, ...);
uint64_t noisy_dropped(uint64_t, ...);
uint64_t __rustc___rust_dealloc(uint64_t, uint64_t, uint64_t, ...) __asm__("_RNvCsdBezzDwma51_7___rustc14___rust_dealloc"); 
uint32_t neverd_eh_msvc_invoke(void*, void*, void*, uint64_t, uint64_t, void*, void*);
static void outer_eh_call_1(void* context);
static void outer_eh_call_2(void* context);
static void outer_eh_call_3(void* context);
static void outer_eh_call_4(void* context);
static void outer_eh_call_5(void* context);
uint64_t core_panicking_panic_cannot_unwind() __asm__("_ZN4core9panicking19panic_cannot_unwind17hbdf806c2b5f18daeE"); 
static void sub_1400016CC_eh_call_1(void* context);
struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 std_panicking_catch_unwind_cleanup(uint64_t) __asm__("_ZN3std9panicking12catch_unwind7cleanup17h11af0eb60f70bfccE"); 
static void sub_1400016D8_eh_call_1(void* context);
static void sub_140001704_eh_call_1(void* context);
static void sub_140001710_eh_call_1(void* context);
uint64_t core_ptr_drop_in_place(uint64_t, ...) __asm__("core::ptr::drop_in_place<alloc::boxed::Box<dyn$<core::any::Any,core::marker::Send>,alloc::alloc::Global> >");
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 outer_eh_unwind[9];
static const char neverd_eh_type[11];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_0[2];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_1[1];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_2[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 outer_eh_tries[3];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c outer_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400016CC_eh_unwind[9];
static const char neverd_eh_type_86[11];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_0[2];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_1[1];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_2[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400016CC_eh_tries[3];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400016CC_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400016D8_eh_unwind[9];
static const char neverd_eh_type_114[11];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_0[2];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_1[1];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_2[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400016D8_eh_tries[3];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400016D8_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_140001704_eh_unwind[9];
static const char neverd_eh_type_121[11];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_0[2];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_1[1];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_2[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_140001704_eh_tries[3];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_140001704_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_140001710_eh_unwind[9];
static const char neverd_eh_type_147[11];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_0[2];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_1[1];
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_2[1];
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_140001710_eh_tries[3];
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_140001710_eh;
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 outer_eh_unwind[9] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001758, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_140001774, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_14000173C, 0}};
static const char neverd_eh_type[11] = "rust_panic";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_0[2] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){8, neverd_eh_type, -8, sub_1400016D8, (struct neverd_array_2_i64){{0}}, 0}, (struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001710, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_1[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_1400016CC, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 outer_eh_try_2[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001704, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 outer_eh_tries[3] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 0, 5, outer_eh_try_0, 2}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){2, 2, 3, outer_eh_try_1, 1}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){4, 4, 5, outer_eh_try_2, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c outer_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){outer_eh_unwind, 9, outer_eh_tries, 3};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400016CC_eh_unwind[9] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001758, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_140001774, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_14000173C, 0}};

static const char neverd_eh_type_86[11] = "rust_panic";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_0[2] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){8, neverd_eh_type_86, -8, sub_1400016D8, (struct neverd_array_2_i64){{0}}, 0}, (struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001710, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_1[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_1400016CC, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016CC_eh_try_2[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001704, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400016CC_eh_tries[3] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 0, 5, sub_1400016CC_eh_try_0, 2}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){2, 2, 3, sub_1400016CC_eh_try_1, 1}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){4, 4, 5, sub_1400016CC_eh_try_2, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400016CC_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){sub_1400016CC_eh_unwind, 9, sub_1400016CC_eh_tries, 3};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_1400016D8_eh_unwind[9] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001758, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_140001774, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_14000173C, 0}};

static const char neverd_eh_type_114[11] = "rust_panic";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_0[2] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){8, neverd_eh_type_114, -8, sub_1400016D8, (struct neverd_array_2_i64){{0}}, 0}, (struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001710, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_1[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_1400016CC, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_1400016D8_eh_try_2[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001704, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_1400016D8_eh_tries[3] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 0, 5, sub_1400016D8_eh_try_0, 2}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){2, 2, 3, sub_1400016D8_eh_try_1, 1}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){4, 4, 5, sub_1400016D8_eh_try_2, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_1400016D8_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){sub_1400016D8_eh_unwind, 9, sub_1400016D8_eh_tries, 3};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_140001704_eh_unwind[9] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001758, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_140001774, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_14000173C, 0}};

static const char neverd_eh_type_121[11] = "rust_panic";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_0[2] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){8, neverd_eh_type_121, -8, sub_1400016D8, (struct neverd_array_2_i64){{0}}, 0}, (struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001710, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_1[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_1400016CC, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001704_eh_try_2[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001704, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_140001704_eh_tries[3] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 0, 5, sub_140001704_eh_try_0, 2}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){2, 2, 3, sub_140001704_eh_try_1, 1}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){4, 4, 5, sub_140001704_eh_try_2, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_140001704_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){sub_140001704_eh_unwind, 9, sub_140001704_eh_tries, 3};
static const struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134 sub_140001710_eh_unwind[9] = {(struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){1, 0, ((void*)0), 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){-1, 1, sub_140001758, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_140001774, 0}, (struct neverd_aggregate_8fb67614ea7645b3f66ae459af4a4134){6, 1, sub_14000173C, 0}};

static const char neverd_eh_type_147[11] = "rust_panic";
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_0[2] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){8, neverd_eh_type_147, -8, sub_1400016D8, (struct neverd_array_2_i64){{0}}, 0}, (struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001710, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_1[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_1400016CC, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7 sub_140001710_eh_try_2[1] = {(struct neverd_aggregate_798c63de1a997f6535c58fa128b152b7){0, ((void*)0), 0, sub_140001704, (struct neverd_array_2_i64){{0}}, 0}};
static const struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3 sub_140001710_eh_tries[3] = {(struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){0, 0, 5, sub_140001710_eh_try_0, 2}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){2, 2, 3, sub_140001710_eh_try_1, 1}, (struct neverd_aggregate_9ce5c54099077a8c747e8f55a3b8c6f3){4, 4, 5, sub_140001710_eh_try_2, 1}};
static const struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c sub_140001710_eh = (struct neverd_aggregate_a05f74ddb5eca304e2dc435786a04c3c){sub_140001710_eh_unwind, 9, sub_140001710_eh_tries, 3};

uint64_t outer(uint64_t fail) {
    void* v3;
    uint64_t v4;
    uint32_t W19_1_05;
    uint64_t v6;
    uint64_t ld1187;
    uint64_t ld1238;
    uint64_t ld1279;
    uint64_t ld15810;
    uint64_t ld16311;
    uint64_t ld17412;
    uint32_t ld17713;
    uint64_t ld20014;
    uint64_t ld20815;
    uint64_t ld2311;
    uint64_t ld2440;
    uint64_t ld2492;
    uint64_t call25916;
    uint64_t neverd_eh_continuation17;
    _Alignas(8) uint8_t neverd_eh_call18[24];
    _Alignas(8) uint8_t neverd_eh_call27419[16];
    _Alignas(8) uint8_t neverd_eh_call27820[32];
    _Alignas(8) uint8_t neverd_eh_call28221[24];
    _Alignas(8) uint8_t neverd_eh_call28622[24];
    _Alignas(16) struct {
        uint8_t gap0[72];
        core__any__TypeId concrete;
        uint8_t gap58[8];
        uint64_t var_0;
        uint8_t gap68[72];
    } frame0;

    v3 = __builtin_return_address(0);
    *(uint64_t *)((char*)&frame0 + 64) = (uint64_t)v3;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call18) = (uint64_t)(void*)fail;
    { void* memory_value23 = inner;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call18 + 8)), &memory_value23, 8);
    }
    if (neverd_eh_msvc_invoke(outer_eh_call_1, &neverd_eh_call18, &outer_eh, 0, -1, &frame0.var_0, &neverd_eh_continuation17)) {
        goto L_neverd_eh_caught;
    } else {
        W19_1_05 = 7;
        goto L_bb_2;
    }
L_neverd_eh_caught:
    v4 = neverd_eh_continuation17;
    if ((uint64_t)(v4) == 0x140001630) {
        goto L_bb_3;
    }
    __builtin_trap();
    __builtin_unreachable();
L_bb_2:
    { void* memory_value24 = noisy_dropped;
        __builtin_memcpy((void *)(uintptr_t)(&neverd_eh_call27419), &memory_value24, 8);
    }
    if (neverd_eh_msvc_invoke(outer_eh_call_2, &neverd_eh_call27419, &outer_eh, 0, -1, &frame0.var_0, &neverd_eh_continuation17)) {
        goto L_neverd_eh_caught276;
    } else {
        goto L_neverd_eh_returned275;
    }
L_neverd_eh_caught276:
    v6 = neverd_eh_continuation17;
    if ((uint64_t)(v6) == 0x140001630) {
        goto L_bb_3;
    }
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned275:
    return (uint64_t)((uint32_t)(W19_1_05));
L_bb_3:
    ld1187 = *(uint64_t *)&frame0.concrete;
    ld1238 = *(uint64_t *)((char*)&frame0 + 8);
    ld1279 = *(uint64_t *)((void*)(ld1187 + 0x18));
    *(uint64_t *)((char*)&frame0 + 16) = ld1238;
    *(uint64_t *)((char*)&frame0 + 24) = ld1187;
    *(uint64_t *)(uintptr_t)(&neverd_eh_call27820) = (uint64_t)(void*)ld1238;
    *(uint64_t *)((char*)&neverd_eh_call27820 + 8) = (uint64_t)(uintptr_t)(((char*)&frame0 + 32));
    { void* memory_value25 = (void*)ld1279;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call27820 + 16)), &memory_value25, 8);
    }
    if (neverd_eh_msvc_invoke(outer_eh_call_3, &neverd_eh_call27820, &outer_eh, 8, -1, &frame0.var_0, &neverd_eh_continuation17)) {
        goto L_neverd_eh_unknown_continuation281;
    } else {
        goto L_neverd_eh_returned279;
    }
L_neverd_eh_unknown_continuation281:
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned279:
    ld15810 = *(uint64_t *)((char*)&frame0 + 32);
    ld16311 = *(uint64_t *)((char*)&frame0 + 40);
    if ((uint8_t)((((uint8_t)(((uint64_t)(ld16311) == 0x56CED5E4A15BD890)) != (uint8_t)(0)) ? (uint8_t)(((uint8_t)(((uint64_t)(ld15810 - 0x50BB9674FA2DF013) == 0)) & 0x1)) : 0)) == (uint8_t)(0)) {
        goto L_bb_6;
    }
    ld17412 = *(uint64_t *)((char*)&frame0 + 8);
    ld17713 = *(uint32_t *)((void*)ld17412);
    *(uint64_t *)(uintptr_t)(&neverd_eh_call28221) = (uint64_t)(void*)ld17412;
    { void* memory_value26 = __rustc___rust_dealloc;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call28221 + 8)), &memory_value26, 8);
    }
    if (neverd_eh_msvc_invoke(outer_eh_call_4, &neverd_eh_call28221, &outer_eh, 8, -1, &frame0.var_0, &neverd_eh_continuation17)) {
        goto L_neverd_eh_unknown_continuation285;
    } else {
        W19_1_05 = (0 - ld17713);
        goto L_bb_2;
    }
L_neverd_eh_unknown_continuation285:
    __builtin_trap();
    __builtin_unreachable();
L_bb_6:
    ld20014 = *(uint64_t *)((void*)(*(uint64_t *)&frame0.concrete));
    if (ld20014) {
        ld20815 = *(uint64_t *)((char*)&frame0 + 8);
        *(uint64_t *)(uintptr_t)(&neverd_eh_call28622) = (uint64_t)(void*)ld20815;
        { void* memory_value27 = (void*)ld20014;
            __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call28622 + 8)), &memory_value27, 8);
        }
        if (neverd_eh_msvc_invoke(outer_eh_call_5, &neverd_eh_call28622, &outer_eh, 7, -1, &frame0.var_0, &neverd_eh_continuation17)) {
            goto L_neverd_eh_unknown_continuation289;
        } else {
            goto L_bb_8;
        }
L_neverd_eh_unknown_continuation289:
        __builtin_trap();
        __builtin_unreachable();
    }
L_bb_8:
    ld2311 = *(uint64_t *)((void*)(*(uint64_t *)&frame0.concrete + 8));
    if (!(ld2311)) {
        W19_1_05 = -1000;
        goto L_bb_2;
    }
    ld2440 = *(uint64_t *)((char*)&frame0 + 8);
    ld2492 = *(uint64_t *)((void*)(*(uint64_t *)&frame0.concrete + 0x10));
    call25916 = __rustc___rust_dealloc((uint64_t)(void*)ld2440, (uint64_t)(void*)ld2311, (uint64_t)(void*)ld2492);
    W19_1_05 = -1000;
    goto L_bb_2;
}


void sub_1400016CC(uint64_t arg0, uint64_t arg1) {
    uint64_t neverd_eh_continuation0;
    uint8_t neverd_eh_call1[1];

    if (neverd_eh_msvc_invoke(sub_1400016CC_eh_call_1, &neverd_eh_call1, &sub_1400016CC_eh, 3, 3, (void*)arg1, &neverd_eh_continuation0)) {
        goto L_neverd_eh_unknown_continuation;
    } else {
        goto L_neverd_eh_returned;
    }
L_neverd_eh_unknown_continuation:
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned:
    __builtin_unreachable();
}


uint64_t sub_1400016D8(uint64_t arg0, uint64_t arg1) {
    uint64_t sub0;
    uint64_t ld1;
    struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 v2;
    uint64_t v3;
    uint64_t v4;
    uint64_t neverd_eh_continuation5;
    _Alignas(8) uint8_t neverd_eh_call6[32];

    sub0 = arg1 - 0x28;
    ld1 = *(uint64_t *)((void*)(sub0 + 0x20));
    *(uint64_t *)(uintptr_t)(&neverd_eh_call6) = (uint64_t)(void*)ld1;
    { void* memory_value7 = std_panicking_catch_unwind_cleanup;
        __builtin_memcpy((void *)(uintptr_t)(((char*)&neverd_eh_call6 + 8)), &memory_value7, 8);
    }
    if (neverd_eh_msvc_invoke(sub_1400016D8_eh_call_1, &neverd_eh_call6, &sub_1400016D8_eh, 2, 1, (void*)arg1, &neverd_eh_continuation5)) {
        goto L_neverd_eh_unknown_continuation;
    } else {
        goto L_neverd_eh_returned;
    }
L_neverd_eh_unknown_continuation:
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned:
    __builtin_memcpy(&v2, ((char*)&neverd_eh_call6 + 16), 16);
    v3 = (v2).field_0;
    v4 = (v2).field_1;
    *(uint64_t *)((void*)(sub0 + -48)) = v3;
    *(uint64_t *)((void*)(sub0 + 0x10)) = v4;
    return 0x140001630;
}


void sub_140001704(uint64_t arg0, uint64_t arg1) {
    uint64_t neverd_eh_continuation0;
    uint8_t neverd_eh_call1[1];

    if (neverd_eh_msvc_invoke(sub_140001704_eh_call_1, &neverd_eh_call1, &sub_140001704_eh, 5, 5, (void*)arg1, &neverd_eh_continuation0)) {
        goto L_neverd_eh_unknown_continuation;
    } else {
        goto L_neverd_eh_returned;
    }
L_neverd_eh_unknown_continuation:
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned:
    __builtin_unreachable();
}


uint64_t sub_140001710(uint64_t arg0, uint64_t arg1) {
    uint64_t sub0;
    struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 v1;
    uint64_t v2;
    uint64_t v3;
    uint64_t neverd_eh_continuation4;
    _Alignas(8) uint8_t neverd_eh_call5[24];

    sub0 = arg1 - 0x28;
    { void* memory_value6 = std_panicking_catch_unwind_cleanup;
        __builtin_memcpy((void *)(uintptr_t)(&neverd_eh_call5), &memory_value6, 8);
    }
    if (neverd_eh_msvc_invoke(sub_140001710_eh_call_1, &neverd_eh_call5, &sub_140001710_eh, 4, 1, (void*)arg1, &neverd_eh_continuation4)) {
        goto L_neverd_eh_unknown_continuation;
    } else {
        goto L_neverd_eh_returned;
    }
L_neverd_eh_unknown_continuation:
    __builtin_trap();
    __builtin_unreachable();
L_neverd_eh_returned:
    __builtin_memcpy(&v1, ((char*)&neverd_eh_call5 + 8), 16);
    v2 = (v1).field_0;
    v3 = (v1).field_1;
    *(uint64_t *)((void*)(sub0 + -48)) = v2;
    *(uint64_t *)((void*)(sub0 + 0x10)) = v3;
    return 0x140001630;
}


void sub_14000173C(uint64_t arg0, uint64_t arg1) {
    core_ptr_drop_in_place((arg1 + -80));
    return;
}


void sub_140001758(uint64_t arg0, uint64_t arg1) {
    noisy_dropped(2);
    return;
}


void sub_140001774(uint64_t arg0, uint64_t arg1) {
    uint64_t ld3;
    uint64_t ld541;
    uint64_t ld670;
    uint64_t ld732;

    ld3 = *(uint64_t *)((void*)(arg1 + -24));
    ld541 = *(uint64_t *)((void*)(ld3 + 8));
    if (!(ld541)) {
        goto L_bb_2;
    }
    ld670 = *(uint64_t *)((void*)(arg1 + -88));
    ld732 = *(uint64_t *)((void*)(ld3 + 0x10));
    __rustc___rust_dealloc(ld670, ld541, ld732);
L_bb_2:
    return;
}

static void outer_eh_call_1(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, ...))(v1)))(v0);
    return;
}

static void outer_eh_call_2(void* context) {
    void* v0;

    __builtin_memcpy(&v0, (const void *)(uintptr_t)(context), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, ...))(v0)))(2);
    return;
}

static void outer_eh_call_3(void* context) {
    uint64_t v0;
    uint64_t v1;
    void* v2;

    v0 = *(uint64_t *)context;
    v1 = *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL));
    __builtin_memcpy(&v2, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x10ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x18ULL)) = __builtin_choose_expr(__neverd_aarch64_x8, ((uint64_t (*)(void *, void *, uint64_t))neverd_aarch64_call_with_result)((void *)(__neverd_aarch64_raw_call(v2)), (void *)(v1), (uint64_t)(v0)), ((uint64_t (*)(uint64_t, void *))(__neverd_aarch64_raw_call(v2)))((uint64_t)(v0), (void *)(v1)));
    return;
}

static void outer_eh_call_4(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t, uint64_t, uint64_t, ...))(v1)))(v0, 4, 4);
    return;
}

static void outer_eh_call_5(void* context) {
    uint64_t v0;
    void* v1;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = __neverd_aarch64_raw_call(((uint64_t (*)(uint64_t))(v1)))(v0);
    return;
}

static void sub_1400016CC_eh_call_1(void* context) {
    core_panicking_panic_cannot_unwind();
    __builtin_unreachable();
}

static void sub_1400016D8_eh_call_1(void* context) {
    uint64_t v0;
    void* v1;
    struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 v2;
    uint64_t _elt3;
    uint64_t _elt24;

    v0 = *(uint64_t *)context;
    __builtin_memcpy(&v1, (const void *)(uintptr_t)((void*)((uint8_t*)(context) + 0x8ULL)), 8);
    v2 = __neverd_aarch64_raw_call(((struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 (*)(uint64_t))(v1)))(v0);
    _elt3 = (v2).field_0;
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = _elt3;
    _elt24 = (v2).field_1;
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x18ULL)) = _elt24;
    return;
}

static void sub_140001704_eh_call_1(void* context) {
    core_panicking_panic_cannot_unwind();
    __builtin_unreachable();
}

static void sub_140001710_eh_call_1(void* context) {
    void* v0;
    struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 v1;
    uint64_t _elt2;
    uint64_t _elt23;

    __builtin_memcpy(&v0, (const void *)(uintptr_t)(context), 8);
    v1 = __neverd_aarch64_raw_call(((struct neverd_aggregate_b65adb65863b28d03483b82654c34b01 (*)(uint64_t))(v0)))(0);
    _elt2 = (v1).field_0;
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x8ULL)) = _elt2;
    _elt23 = (v1).field_1;
    *(uint64_t *)((void*)((uint8_t*)(context) + 0x10ULL)) = _elt23;
    return;
}


