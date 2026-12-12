typedef struct Cleanup Cleanup;

#include <stdint.h>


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




uint64_t exception_demo_catch_1(int64_t, int64_t);
void exception_demo_dtor_0(int64_t, int64_t);
typedef struct Cleanup Cleanup;
extern void Cleanup_dtor(Cleanup* this) __asm__("??1Cleanup@@QEAA@XZ"); 
extern uint64_t _CxxThrowException() __attribute__((noreturn));
extern int64_t printf_140007700() __asm__("printf");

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
static const neverd_eh_msvc_catchable exception_demo_eh_throw_14000E3D0_types[] = {{0x1, ".H", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw exception_demo_eh_throw_14000E3D0 = {0x0, 0, exception_demo_eh_throw_14000E3D0_types, 1, 0};
static const neverd_eh_msvc_unwind exception_demo_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))exception_demo_dtor_0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler exception_demo_eh_try_0[] = {{0x0, ".H", -16, (uintptr_t (*)(uintptr_t, uintptr_t))exception_demo_catch_1, {0, 0}, 0}};
static const neverd_eh_msvc_try exception_demo_eh_tries[] = {{0, 1, 2, exception_demo_eh_try_0, 1}};
static const neverd_eh_msvc_function exception_demo_eh = {exception_demo_eh_unwind, 3, exception_demo_eh_tries, 1};
struct exception_demo_eh_call_1 {
    int64_t a0;
};
static void exception_demo_eh_call_1(void *context)
{
    struct exception_demo_eh_call_1 *call = context;
    (void)call;
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&exception_demo_eh_throw_14000E3D0));
}
struct exception_demo_eh_call_2 {
    int64_t a0;
};
static void exception_demo_eh_call_2(void *context)
{
    struct exception_demo_eh_call_2 *call = context;
    (void)call;
    Cleanup_dtor((Cleanup*)(uintptr_t)call->a0);
}



__attribute__((cdecl)) int32_t exception_demo(int32_t arg0) {
    _Alignas(16) struct frame_140003DA0 {
        uint8_t gap0[64];
        Cleanup var_m20;
        uint8_t gap41[3];
        int32_t var_m1C;
        uint32_t var_m18;
        uint32_t var_m14;
        uint8_t gap50[4];
        uint32_t var_mC;
        uint64_t var_m8;
        uint8_t gap60[16];
    } stack_storage;
    int64_t v3;

    stack_storage.var_m8 = -2;
    stack_storage.var_m1C = arg0;
    
    {
        
        {
            if (stack_storage.var_m1C) {
                stack_storage.var_m18 = 0x2A;
                {
                    struct exception_demo_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m18};
                    uintptr_t neverd_eh_continuation;
                    if (neverd_eh_msvc_invoke(exception_demo_eh_call_1, &neverd_eh_call, &exception_demo_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                        switch (neverd_eh_continuation) {
                        case 0x140003DF8: goto L_140003DF8;
                        }
                        __builtin_trap(); 
                    }
                }
            }
            stack_storage.var_m14 = 0;
        }
        {
            struct exception_demo_eh_call_2 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m20};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(exception_demo_eh_call_2, &neverd_eh_call, &exception_demo_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 96), &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                case 0x140003DF8: goto L_140003DF8;
                }
                __builtin_trap(); 
            }
        }
        v3 = stack_storage.var_m14;
        goto L_140003DFC;
    }
L_140003DF8:
    ;
    v3 = stack_storage.var_mC;
L_140003DFC:
    ;
    return v3;
}





void exception_demo_dtor_0(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_14000BA54 {
        uint64_t var_m10;
        uint8_t gap8[24];
    } stack_storage;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x30;
    stack_storage.var_m10 = v3_0;
    Cleanup_dtor((Cleanup*)(uintptr_t)__builtin_bit_cast(int64_t, v3_0 + 0x10));
    return;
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
static const neverd_eh_msvc_unwind exception_demo_catch_1_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))exception_demo_dtor_0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler exception_demo_catch_1_eh_try_0[] = {{0x0, ".H", -16, (uintptr_t (*)(uintptr_t, uintptr_t))exception_demo_catch_1, {0, 0}, 0}};
static const neverd_eh_msvc_try exception_demo_catch_1_eh_tries[] = {{0, 1, 2, exception_demo_catch_1_eh_try_0, 1}};
static const neverd_eh_msvc_function exception_demo_catch_1_eh = {exception_demo_catch_1_eh_unwind, 3, exception_demo_catch_1_eh_tries, 1};
struct exception_demo_catch_1_eh_call_1 {
    int64_t a1;
};
static void exception_demo_catch_1_eh_call_1(void *context)
{
    struct exception_demo_catch_1_eh_call_1 *call = context;
    (void)call;
    printf_140007700("caught %d\n", call->a1);
}




uint64_t exception_demo_catch_1(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_14000BA68 {
        uint64_t var_m10;
        int64_t var_m8;
        uint8_t gap10[16];
    } stack_storage;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x30;
    stack_storage.var_m10 = v3_0;
    stack_storage.var_m8 = (uintptr_t)__builtin_return_address(0);
    {
        struct exception_demo_catch_1_eh_call_1 neverd_eh_call = {.a1 = *(uint32_t *)(v3_0 + 0x20)};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke(exception_demo_catch_1_eh_call_1, &neverd_eh_call, &exception_demo_catch_1_eh, 2, 2, (void *)(uintptr_t)arg1, &neverd_eh_continuation)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    *(int32_t *)(v3_0 + 0x24) = *(int32_t *)(v3_0 + 0x20);
    return stack_storage.var_m8;
}

