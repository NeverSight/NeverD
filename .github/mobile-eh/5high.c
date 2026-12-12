#include <stdint.h>



static int32_t sub_1400010A0(void*);
static int64_t sub_1400021A0(int64_t, void*);
extern int64_t _CxxThrowException(int64_t, int64_t) __attribute__((noreturn));

#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#define __NEVERD_WIN64_OPEN(result, name) extern result name(...)
#elif defined(__clang__)
#define __NEVERD_WIN64_OPEN(result, name) extern result name(...) __attribute__((overloadable, enable_if(1, "")))
#elif defined(__GNUC__) && __GNUC__ >= 13
#define __NEVERD_WIN64_OPEN(result, name) __extension__ extern __typeof__(*(result (*)(...))0) name
#else
#define __NEVERD_WIN64_OPEN(result, name) extern result name()
#endif
#define __NEVERD_WIN64_STR_INNER(x) #x
#define __NEVERD_WIN64_STR(x) __NEVERD_WIN64_STR_INNER(x)
__NEVERD_WIN64_OPEN(int64_t, sub_140001000) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_140001000");
__NEVERD_WIN64_OPEN(int, sub_140001440) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_140001440");
#undef __NEVERD_WIN64_STR
#undef __NEVERD_WIN64_STR_INNER
#undef __NEVERD_WIN64_OPEN


int64_t qword_140005008 = 0x2B992DDFA232;

uint32_t dword_1400050F8;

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
int neverd_eh_msvc_invoke_gs(void (*)(void *), void *, const neverd_eh_msvc_function *, intptr_t, intptr_t, void *, uintptr_t *, const void *, intptr_t, intptr_t);
static const neverd_eh_msvc_catchable sub_1400010F0_eh_throw_140003B98_types[] = {{0x0, ".?AUProbeError@?A0xd48c14b4@@", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw sub_1400010F0_eh_throw_140003B98 = {0x0, 0, sub_1400010F0_eh_throw_140003B98_types, 1, 0};
static const neverd_eh_msvc_unwind sub_1400010F0_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_DESTROY, (void (*)(void))sub_1400010A0, 32}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler sub_1400010F0_eh_try_0[] = {{0x9, ".?AUProbeError@?A0xd48c14b4@@", 40, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400021A0, {0x14000115D, 0}, 1}};
static const neverd_eh_msvc_try sub_1400010F0_eh_tries[] = {{0, 1, 2, sub_1400010F0_eh_try_0, 1}};
static const neverd_eh_msvc_function sub_1400010F0_eh = {sub_1400010F0_eh_unwind, 3, sub_1400010F0_eh_tries, 1};
struct sub_1400010F0_eh_call_1 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_1(void *context)
{
    struct sub_1400010F0_eh_call_1 *call = context;
    (void)call;
    sub_140001000(call->a0, 100);
}
struct sub_1400010F0_eh_call_2 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_2(void *context)
{
    struct sub_1400010F0_eh_call_2 *call = context;
    (void)call;
    sub_140001000(call->a0, 0x25);
}
struct sub_1400010F0_eh_call_3 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_3(void *context)
{
    struct sub_1400010F0_eh_call_3 *call = context;
    (void)call;
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&sub_1400010F0_eh_throw_140003B98));
}
struct sub_1400010F0_eh_call_4 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_4(void *context)
{
    struct sub_1400010F0_eh_call_4 *call = context;
    (void)call;
    sub_140001440(call->a0);
}


int64_t sub_1400010F0(int32_t arg0) {
    _Alignas(16) struct frame_1400010F0 {
        uint8_t gap0[16];
        uint8_t var_m88[32];
        uint32_t var_m68;
        uint8_t var_m64[12];
        unsigned __int128 var_m58;
        unsigned __int128 var_m48;
        unsigned __int128 var_m38;
        unsigned __int128 var_m28;
        int64_t var_m18;
        uint8_t gap88[24];
        int32_t var_8;
        uint8_t gapA4[4];
    } stack_storage;
    uint32_t t40;
    uint64_t v1;

    stack_storage.var_m18 = qword_140005008 ^ (uintptr_t)&stack_storage.var_m88;
    stack_storage.var_m58 = 0;
    stack_storage.var_m48 = 0;
    stack_storage.var_m38 = 0;
    stack_storage.var_m28 = 0;
    v1 = (uint32_t)(arg0 & 0x3F);
    stack_storage.var_8 = v1;
    *(uint8_t *)((uintptr_t)(((uintptr_t)&stack_storage.var_m88 + v1)) + 0x30) = 5;
    {
        struct sub_1400010F0_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m68};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_1, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    {
        struct sub_1400010F0_eh_call_2 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m64};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_2, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    
    {
        
        {
            {
                struct sub_1400010F0_eh_call_3 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m64};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_3, &neverd_eh_call, &sub_1400010F0_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
                    switch (neverd_eh_continuation) {
                    case 0x14000115D: goto L_14000115D;
                    }
                    __builtin_trap(); 
                }
            }
        }
    }
L_14000115D:
    ;
    t40 = stack_storage.var_m68;
    {
        struct sub_1400010F0_eh_call_4 neverd_eh_call = {.a0 = stack_storage.var_m18 ^ (uintptr_t)&stack_storage.var_m88};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_4, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    return (int64_t)t40;
}


static int32_t sub_1400010A0(void* arg0) {
    int64_t v0;

    v0 = (uint32_t)dword_1400050F8 + *(uint32_t *)arg0;
    dword_1400050F8 = v0;
    return v0;
}



static int64_t sub_1400021A0(int64_t arg0, void* arg1) {
    uint8_t t24;

    t24 = *(uint8_t *)((uintptr_t)(((uintptr_t)arg1 + (uint64_t)(*(uint32_t *)(arg1 + 0x90)))) + 0x30);
    *(int32_t *)(arg1 + 0x20) = *(uint32_t *)(*(int64_t *)(arg1 + 0x28)) + (uint32_t)t24;
    return 0;
}

