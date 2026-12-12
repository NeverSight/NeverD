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

typedef struct Box Box;

#include <stdint.h>



_Noreturn void sub_1400016CC(int64_t, int64_t);
uint64_t sub_1400016D8(int64_t, int64_t);
_Noreturn void sub_140001704(int64_t, int64_t);
uint64_t sub_140001710(int64_t, int64_t);
void sub_14000173C(int64_t, int64_t);
void sub_140001758(int64_t, int64_t);
void sub_140001774(int64_t, int64_t);
extern uint64_t __rustc___rust_dealloc() __asm__("_RNvCsdBezzDwma51_7___rustc14___rust_dealloc"); 
extern void core_panicking_panic_cannot_unwind() __asm__("_ZN4core9panicking19panic_cannot_unwind17hbdf806c2b5f18daeE") __attribute__((noreturn)); 
extern void core_ptr_drop_in_place(Box* self) __asm__("core::ptr::drop_in_place<alloc::boxed::Box<dyn$<core::any::Any,core::marker::Send>,alloc::alloc::Global> >");
extern int32_t inner(int32_t fail);
extern void noisy_dropped(int32_t id);
extern unsigned __int128 std_panicking_catch_unwind_cleanup(uint64_t) __asm__("_ZN3std9panicking12catch_unwind7cleanup17h11af0eb60f70bfccE"); 

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
static const neverd_eh_msvc_unwind outer_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001758, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001774, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_14000173C, 0}};
static const neverd_eh_msvc_handler outer_eh_try_0[] = {{0x8, "rust_panic", -8, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016D8, {0, 0}, 0}, {0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001710, {0, 0}, 0}};
static const neverd_eh_msvc_handler outer_eh_try_1[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016CC, {0, 0}, 0}};
static const neverd_eh_msvc_handler outer_eh_try_2[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001704, {0, 0}, 0}};
static const neverd_eh_msvc_try outer_eh_tries[] = {{0, 0, 5, outer_eh_try_0, 2}, {2, 2, 3, outer_eh_try_1, 1}, {4, 4, 5, outer_eh_try_2, 1}};
static const neverd_eh_msvc_function outer_eh = {outer_eh_unwind, 9, outer_eh_tries, 3};
struct outer_eh_call_1 {
    int64_t a0;
};
static void outer_eh_call_1(void *context)
{
    struct outer_eh_call_1 *call = context;
    (void)call;
    inner(call->a0);
}
struct outer_eh_call_2 {
    char unused;
};
static void outer_eh_call_2(void *context)
{
    struct outer_eh_call_2 *call = context;
    (void)call;
    noisy_dropped(2);
}
struct outer_eh_call_3 {
    int64_t a0;
    int64_t a1;
    int64_t target;
};
static void outer_eh_call_3(void *context)
{
    struct outer_eh_call_3 *call = context;
    (void)call;
    __builtin_choose_expr(__neverd_aarch64_x8, ((uint64_t (*)(void *, void *, uint64_t))neverd_aarch64_call_with_result)((void *)(__neverd_aarch64_raw_call(((uint64_t (*)())(uintptr_t)(call->target)))), (void *)((uintptr_t)(call->a1)), (uint64_t)(call->a0)), ((uint64_t (*)(uint64_t, void *))(__neverd_aarch64_raw_call(((uint64_t (*)())(uintptr_t)(call->target)))))((uint64_t)(call->a0), (void *)((uintptr_t)(call->a1))));
}
struct outer_eh_call_4 {
    int64_t a0;
};
static void outer_eh_call_4(void *context)
{
    struct outer_eh_call_4 *call = context;
    (void)call;
    __rustc___rust_dealloc(call->a0, (uint64_t)4, (uint64_t)4);
}
struct outer_eh_call_5 {
    int64_t a0;
    int64_t target;
};
static void outer_eh_call_5(void *context)
{
    struct outer_eh_call_5 *call = context;
    (void)call;
    __neverd_aarch64_raw_call(((uint64_t (*)())(uintptr_t)(call->target)))(call->a0);
}
struct outer_eh_call_6 {
    char unused;
};
static void outer_eh_call_6(void *context)
{
    struct outer_eh_call_6 *call = context;
    (void)call;
    noisy_dropped(2);
}



__attribute__((cdecl)) int32_t outer(int32_t fail) {
    _Alignas(16) struct frame_1400015F4 {
        uint8_t gap0[8];
        int64_t var_m58;
        int64_t var_m50;
        uint64_t var_m48;
        int64_t var_m40;
        int64_t var_m38;
        uint8_t gap30[24];
        uint64_t concrete;
        uint64_t var_m10;
        uint8_t gap58[24];
    } stack_storage;
    uint32_t t14_4;
    int64_t t17_13;
    int64_t t17_16;
    uint64_t t17_3;
    int64_t t17_4;
    int64_t t17_8;
    uint32_t v2;

    stack_storage.var_m10 = -2;
    {
        struct outer_eh_call_1 neverd_eh_call = {.a0 = fail};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke(outer_eh_call_1, &neverd_eh_call, &outer_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
            switch (neverd_eh_continuation) {
            case 0x140001630: goto L_140001630;
            }
            __builtin_trap(); 
        }
    }
    v2 = 7;
    while (1) {
        {
            struct outer_eh_call_2 neverd_eh_call = {};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(outer_eh_call_2, &neverd_eh_call, &outer_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                case 0x140001630: goto L_140001630;
                }
                __builtin_trap(); 
            }
        }
        return v2;
L_140001630: 
        ;
        t17_3 = stack_storage.concrete;
        t17_4 = stack_storage.var_m58;
        stack_storage.var_m50 = t17_4;
        stack_storage.var_m48 = t17_3;
        
        {
            
            {
                {
                    struct outer_eh_call_3 neverd_eh_call = {.a0 = t17_4, .a1 = (uintptr_t)&stack_storage.var_m40, .target = *(int64_t *)(t17_3 + 0x18)};
                    uintptr_t neverd_eh_continuation;
                    if (neverd_eh_msvc_invoke(outer_eh_call_3, &neverd_eh_call, &outer_eh, 8, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                        switch (neverd_eh_continuation) {
                        }
                        __builtin_trap(); 
                    }
                }
                if ((stack_storage.var_m38 == 0x56CED5E4A15BD890 ? (int8_t)(stack_storage.var_m40 == 0x50BB9674FA2DF013) : (int8_t)0)) {
                    t17_8 = stack_storage.var_m58;
                    t14_4 = *(uint32_t *)t17_8;
                    {
                        struct outer_eh_call_4 neverd_eh_call = {.a0 = t17_8};
                        uintptr_t neverd_eh_continuation;
                        if (neverd_eh_msvc_invoke(outer_eh_call_4, &neverd_eh_call, &outer_eh, 8, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                            switch (neverd_eh_continuation) {
                            }
                            __builtin_trap(); 
                        }
                    }
                    v2 = 0 - t14_4;
                    continue;
                }
                if (*(int64_t *)((int64_t)stack_storage.concrete) == 0) {
                    goto L_1400016A8;
                }
            }
            
            {
                {
                    struct outer_eh_call_5 neverd_eh_call = {.a0 = stack_storage.var_m58, .target = *(int64_t *)((int64_t)stack_storage.concrete)};
                    uintptr_t neverd_eh_continuation;
                    if (neverd_eh_msvc_invoke(outer_eh_call_5, &neverd_eh_call, &outer_eh, 7, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                        switch (neverd_eh_continuation) {
                        }
                        __builtin_trap(); 
                    }
                }
            }
        }
        break;
    }
L_1400016A8:
    ;
    t17_13 = *(int64_t *)((uintptr_t)(stack_storage.concrete) + 8);
    if (t17_13) {
        t17_16 = *(int64_t *)((uintptr_t)(stack_storage.concrete) + 0x10);
        __rustc___rust_dealloc(stack_storage.var_m58, t17_13, t17_16);
    }
    v2 = 0xFFFFFC18;
    {
        struct outer_eh_call_6 neverd_eh_call = {};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke(outer_eh_call_6, &neverd_eh_call, &outer_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
            switch (neverd_eh_continuation) {
            case 0x140001630: goto L_140001630;
            }
            __builtin_trap(); 
        }
    }
    return v2;
}

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
static const neverd_eh_msvc_unwind sub_1400016CC_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001758, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001774, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_14000173C, 0}};
static const neverd_eh_msvc_handler sub_1400016CC_eh_try_0[] = {{0x8, "rust_panic", -8, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016D8, {0, 0}, 0}, {0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001710, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_1400016CC_eh_try_1[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016CC, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_1400016CC_eh_try_2[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001704, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_1400016CC_eh_tries[] = {{0, 0, 5, sub_1400016CC_eh_try_0, 2}, {2, 2, 3, sub_1400016CC_eh_try_1, 1}, {4, 4, 5, sub_1400016CC_eh_try_2, 1}};
static const neverd_eh_msvc_function sub_1400016CC_eh = {sub_1400016CC_eh_unwind, 9, sub_1400016CC_eh_tries, 3};
struct sub_1400016CC_eh_call_1 {
    char unused;
};
static void sub_1400016CC_eh_call_1(void *context)
{
    struct sub_1400016CC_eh_call_1 *call = context;
    (void)call;
    core_panicking_panic_cannot_unwind();
}


_Noreturn void sub_1400016CC(int64_t arg0, int64_t arg1) {
    {
        struct sub_1400016CC_eh_call_1 neverd_eh_call = {};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke(sub_1400016CC_eh_call_1, &neverd_eh_call, &sub_1400016CC_eh, 3, 3, (void *)(uintptr_t)arg1, &neverd_eh_continuation)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
}

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
static const neverd_eh_msvc_unwind sub_1400016D8_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001758, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001774, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_14000173C, 0}};
static const neverd_eh_msvc_handler sub_1400016D8_eh_try_0[] = {{0x8, "rust_panic", -8, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016D8, {0, 0}, 0}, {0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001710, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_1400016D8_eh_try_1[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016CC, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_1400016D8_eh_try_2[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001704, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_1400016D8_eh_tries[] = {{0, 0, 5, sub_1400016D8_eh_try_0, 2}, {2, 2, 3, sub_1400016D8_eh_try_1, 1}, {4, 4, 5, sub_1400016D8_eh_try_2, 1}};
static const neverd_eh_msvc_function sub_1400016D8_eh = {sub_1400016D8_eh_unwind, 9, sub_1400016D8_eh_tries, 3};
struct sub_1400016D8_eh_call_1 {
    int64_t a0;
    unsigned __int128 result;
};
static void sub_1400016D8_eh_call_1(void *context)
{
    struct sub_1400016D8_eh_call_1 *call = context;
    (void)call;
    call->result = std_panicking_catch_unwind_cleanup((uint64_t)(call->a0));
}


uint64_t sub_1400016D8(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_1400016D8 {
        uint8_t gap0[8];
        uint64_t var_m18;
        uint8_t gap10[32];
    } stack_storage;
    __int128 t15;
    int64_t t9_1;
    uint64_t v4_0;

    v4_0 = (uint64_t)arg1 - 0x28;
    stack_storage.var_m18 = v4_0;
    t9_1 = *(int64_t *)(v4_0 + 0x20);
    
    {
        {
            struct sub_1400016D8_eh_call_1 neverd_eh_call = {.a0 = t9_1};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(sub_1400016D8_eh_call_1, &neverd_eh_call, &sub_1400016D8_eh, 2, 1, (void *)(uintptr_t)arg1, &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                }
                __builtin_trap(); 
            }
            t15 = neverd_eh_call.result;
        }
        *(int64_t *)(v4_0 - 0x30) = (int64_t)t15;
        *(int64_t *)(v4_0 + 0x10) = (int64_t)((unsigned __int128)t15 >> 64);
    }
    return 0x140001630;
}

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
static const neverd_eh_msvc_unwind sub_140001704_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001758, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001774, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_14000173C, 0}};
static const neverd_eh_msvc_handler sub_140001704_eh_try_0[] = {{0x8, "rust_panic", -8, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016D8, {0, 0}, 0}, {0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001710, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_140001704_eh_try_1[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016CC, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_140001704_eh_try_2[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001704, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_140001704_eh_tries[] = {{0, 0, 5, sub_140001704_eh_try_0, 2}, {2, 2, 3, sub_140001704_eh_try_1, 1}, {4, 4, 5, sub_140001704_eh_try_2, 1}};
static const neverd_eh_msvc_function sub_140001704_eh = {sub_140001704_eh_unwind, 9, sub_140001704_eh_tries, 3};
struct sub_140001704_eh_call_1 {
    char unused;
};
static void sub_140001704_eh_call_1(void *context)
{
    struct sub_140001704_eh_call_1 *call = context;
    (void)call;
    core_panicking_panic_cannot_unwind();
}


_Noreturn void sub_140001704(int64_t arg0, int64_t arg1) {
    {
        struct sub_140001704_eh_call_1 neverd_eh_call = {};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke(sub_140001704_eh_call_1, &neverd_eh_call, &sub_140001704_eh, 5, 5, (void *)(uintptr_t)arg1, &neverd_eh_continuation)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
}

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
static const neverd_eh_msvc_unwind sub_140001710_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {1, NEVERD_EH_MSVC_NONE, 0, 0}, {-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001758, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001774, 0}, {6, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_14000173C, 0}};
static const neverd_eh_msvc_handler sub_140001710_eh_try_0[] = {{0x8, "rust_panic", -8, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016D8, {0, 0}, 0}, {0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001710, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_140001710_eh_try_1[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400016CC, {0, 0}, 0}};
static const neverd_eh_msvc_handler sub_140001710_eh_try_2[] = {{0x0, 0, 0, (uintptr_t (*)(uintptr_t, uintptr_t))sub_140001704, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_140001710_eh_tries[] = {{0, 0, 5, sub_140001710_eh_try_0, 2}, {2, 2, 3, sub_140001710_eh_try_1, 1}, {4, 4, 5, sub_140001710_eh_try_2, 1}};
static const neverd_eh_msvc_function sub_140001710_eh = {sub_140001710_eh_unwind, 9, sub_140001710_eh_tries, 3};
struct sub_140001710_eh_call_1 {
    unsigned __int128 result;
};
static void sub_140001710_eh_call_1(void *context)
{
    struct sub_140001710_eh_call_1 *call = context;
    (void)call;
    call->result = std_panicking_catch_unwind_cleanup((uint64_t)(0));
}


uint64_t sub_140001710(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_140001710 {
        uint8_t gap0[8];
        uint64_t var_m18;
        uint8_t gap10[32];
    } stack_storage;
    __int128 t15;
    uint64_t v4_0;

    v4_0 = (uint64_t)arg1 - 0x28;
    stack_storage.var_m18 = v4_0;
    
    {
        {
            struct sub_140001710_eh_call_1 neverd_eh_call = {};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(sub_140001710_eh_call_1, &neverd_eh_call, &sub_140001710_eh, 4, 1, (void *)(uintptr_t)arg1, &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                }
                __builtin_trap(); 
            }
            t15 = neverd_eh_call.result;
        }
        *(int64_t *)(v4_0 - 0x30) = (int64_t)t15;
        *(int64_t *)(v4_0 + 0x10) = (int64_t)((unsigned __int128)t15 >> 64);
    }
    return 0x140001630;
}



void sub_14000173C(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_14000173C {
        uint8_t gap0[8];
        uint64_t var_m18;
        uint8_t gap10[32];
    } stack_storage;
    uint64_t v4_0;

    v4_0 = (uint64_t)arg1 - 0x28;
    stack_storage.var_m18 = v4_0;
    core_ptr_drop_in_place((Box*)(uintptr_t)__builtin_bit_cast(int64_t, v4_0 - 0x28));
    return;
}



void sub_140001758(int64_t arg0, int64_t arg1) {
    noisy_dropped(2);
    return;
}



void sub_140001774(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_140001774 {
        uint8_t gap0[8];
        uint64_t var_m18;
        uint8_t gap10[32];
    } stack_storage;
    int64_t t9_2;
    uint64_t v4_0;

    v4_0 = (uint64_t)arg1 - 0x28;
    stack_storage.var_m18 = v4_0;
    t9_2 = *(int64_t *)((uintptr_t)(*(uint64_t *)(v4_0 + 0x10)) + 8);
    if (t9_2) {
        __rustc___rust_dealloc(*(int64_t *)(v4_0 - 0x30), t9_2, *(int64_t *)((uintptr_t)(*(uint64_t *)(v4_0 + 0x10)) + 0x10));
    }
    return;
}

