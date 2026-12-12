#include <stdint.h>



void sub_1400012B8(int64_t, int64_t);
uint64_t sub_1400012CC(int64_t, int64_t);
extern int64_t _CxxThrowException(int64_t, int64_t) __attribute__((noreturn));
extern int sub_140001348();
extern int sub_140001350();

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
static const neverd_eh_msvc_catchable sub_14000123C_eh_throw_140003B58_types[] = {{0x0, ".?AUProbeError@?A0xC08A1B2F@@", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw sub_14000123C_eh_throw_140003B58 = {0x0, 0, sub_14000123C_eh_throw_140003B58_types, 1, 0};
static const neverd_eh_msvc_unwind sub_14000123C_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_1400012B8, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler sub_14000123C_eh_try_0[] = {{0x8, ".?AUProbeError@?A0xC08A1B2F@@", -128, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400012CC, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_14000123C_eh_tries[] = {{0, 1, 2, sub_14000123C_eh_try_0, 1}};
static const neverd_eh_msvc_function sub_14000123C_eh = {sub_14000123C_eh_unwind, 3, sub_14000123C_eh_tries, 1};
struct sub_14000123C_eh_call_1 {
    uint64_t a0;
};
static void sub_14000123C_eh_call_1(void *context)
{
    struct sub_14000123C_eh_call_1 *call = context;
    (void)call;
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&sub_14000123C_eh_throw_140003B58));
}


int32_t sub_14000123C(void) {
    _Alignas(16) struct frame_14000123C {
        uint8_t gap0[152];
        uint32_t var_m88;
        uint32_t var_m84;
        uint8_t gapA0[8];
        uint8_t var_m78[4];
        uint8_t var_m74[4];
        __int128 var_m70;
        __int128 var_m60;
        __int128 var_m50;
        uint16_t var_m40;
        uint8_t gapE2[13];
        uint8_t var_m31;
        uint64_t var_m30;
        uint32_t var_m28;
        uint8_t var_m24;
        uint8_t gapFD[19];
        uint64_t var_m10;
        uint8_t gap118[8];
    } stack_storage;
    int64_t t28_4;
    __int128 t34;

    t28_4 = 0;
    t34 = ((unsigned __int128)((uint64_t)(t28_4)) << 64 | (unsigned __int128)((uint64_t)(t28_4)));
    stack_storage.var_m10 = -2;
    stack_storage.var_m30 = 0;
    stack_storage.var_m28 = 0;
    stack_storage.var_m24 = 0;
    stack_storage.var_m40 = 0;
    stack_storage.var_m50 = t34;
    stack_storage.var_m60 = t34;
    stack_storage.var_m70 = t34;
    stack_storage.var_m31 = 5;
    sub_140001348((uintptr_t)&stack_storage.var_m74, (uint64_t)100, t34);
    sub_140001348((uintptr_t)&stack_storage.var_m78, (uint64_t)0x25);
    
    {
        
        {
            {
                struct sub_14000123C_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m78};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke(sub_14000123C_eh_call_1, &neverd_eh_call, &sub_14000123C_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 288), &neverd_eh_continuation)) {
                    switch (neverd_eh_continuation) {
                    case 0x1400012A4: goto L_1400012A4;
                    }
                    __builtin_trap(); 
                }
            }
        }
    }
L_1400012A4:
    ;
    return stack_storage.var_m84 + stack_storage.var_m88;
}



void sub_1400012B8(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_1400012B8 {
        uint64_t var_m10;
        uint8_t gap8[24];
    } stack_storage;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x20;
    stack_storage.var_m10 = v3_0;
    sub_140001350(v3_0 - 0x54, arg1);
    return;
}



uint64_t sub_1400012CC(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_1400012CC {
        uint64_t var_m10;
        uint8_t gap8[24];
    } stack_storage;
    int32_t t11_1;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x20;
    stack_storage.var_m10 = v3_0;
    t11_1 = *(int32_t *)(*(int64_t *)(v3_0 - 0x60));
    *(int32_t *)(v3_0 - 0x68) = *(uint8_t *)(v3_0 - 0x11);
    *(int32_t *)(v3_0 - 100) = t11_1;
    return 0x1400012A4;
}

