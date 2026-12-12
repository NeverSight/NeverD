#include <stdint.h>



void sub_140001594(int64_t, int64_t);
extern void noisy_dropped(int32_t id);
extern int32_t rust_raise(int32_t value);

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
static const neverd_eh_msvc_unwind inner_eh_unwind[] = {{-1, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_140001594, 0}};
static const neverd_eh_msvc_try inner_eh_tries[] = {};
static const neverd_eh_msvc_function inner_eh = {inner_eh_unwind, 1, 0, 0};
struct inner_eh_call_1 {
    int64_t a0;
};
static void inner_eh_call_1(void *context)
{
    struct inner_eh_call_1 *call = context;
    (void)call;
    rust_raise(call->a0);
}



__attribute__((cdecl)) int32_t inner(int32_t fail) {
    _Alignas(16) struct frame_14000156C {
        uint8_t gap0[16];
        uint64_t var_m10;
        uint8_t gap18[24];
    } stack_storage;
    stack_storage.var_m10 = -2;
    
    {
        {
            struct inner_eh_call_1 neverd_eh_call = {.a0 = fail};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(inner_eh_call_1, &neverd_eh_call, &inner_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 32), &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                }
                __builtin_trap(); 
            }
        }
    }
    noisy_dropped(1);
    return 7;
}



void sub_140001594(int64_t arg0, int64_t arg1) {
    noisy_dropped(1);
    return;
}

