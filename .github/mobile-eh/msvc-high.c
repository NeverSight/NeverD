#include <stdint.h>



void sub_1400050E4(int64_t, int64_t);
uint64_t sub_1400050F8(int64_t, int64_t);
extern int64_t _CxxThrowException(int64_t, int64_t) __attribute__((noreturn));
extern int64_t sub_1400035A8();
extern int sub_1400035D0();
extern int64_t sub_140003600();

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
static const neverd_eh_msvc_catchable sub_1400038E0_eh_throw_140007388_types[] = {{0x0, ".?AUProbeError@?A0x45f15ae2@@", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw sub_1400038E0_eh_throw_140007388 = {0x0, 0, sub_1400038E0_eh_throw_140007388_types, 1, 0};
static const neverd_eh_msvc_unwind sub_1400038E0_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_1400050E4, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler sub_1400038E0_eh_try_0[] = {{0x9, ".?AUProbeError@?A0x45f15ae2@@", -72, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400050F8, {0, 0}, 0}};
static const neverd_eh_msvc_try sub_1400038E0_eh_tries[] = {{0, 1, 2, sub_1400038E0_eh_try_0, 1}};
static const neverd_eh_msvc_function sub_1400038E0_eh = {sub_1400038E0_eh_unwind, 3, sub_1400038E0_eh_tries, 1};
struct sub_1400038E0_eh_call_1 {
    int64_t a0;
};
static void sub_1400038E0_eh_call_1(void *context)
{
    struct sub_1400038E0_eh_call_1 *call = context;
    (void)call;
    sub_1400035A8(call->a0, (uint64_t)100);
}
struct sub_1400038E0_eh_call_2 {
    int64_t a0;
};
static void sub_1400038E0_eh_call_2(void *context)
{
    struct sub_1400038E0_eh_call_2 *call = context;
    (void)call;
    sub_140003600(call->a0, (uint64_t)0x25);
}
struct sub_1400038E0_eh_call_3 {
    int64_t a0;
};
static void sub_1400038E0_eh_call_3(void *context)
{
    struct sub_1400038E0_eh_call_3 *call = context;
    (void)call;
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&sub_1400038E0_eh_throw_140007388));
}


int32_t sub_1400038E0(int32_t arg0) {
    _Alignas(16) struct frame_1400038E0 {
        uint8_t gap0[128];
        uint32_t var_m60;
        uint8_t var_m5C[4];
        uint8_t var_m58[4];
        uint32_t var_m54;
        uint64_t var_m50;
        uint8_t gap98[8];
        __int128 var_m40;
        __int128 var_m30;
        __int128 var_m20;
        __int128 var_m10;
    } stack_storage;
    int8_t t29;
    __int128 t44;

    stack_storage.var_m50 = -2;
    stack_storage.var_m60 = arg0;
    t29 = 0;
    t44 = ((unsigned __int128)((uint8_t)(t29)) << 120 | (unsigned __int128)((unsigned _BitInt(120))(((unsigned _BitInt(120))((uint8_t)(t29)) << 112 | (unsigned _BitInt(120))((unsigned _BitInt(112))(((unsigned _BitInt(112))((uint8_t)(t29)) << 104 | (unsigned _BitInt(112))((unsigned _BitInt(104))(((unsigned _BitInt(104))((uint8_t)(t29)) << 96 | (unsigned _BitInt(104))((unsigned _BitInt(96))(((unsigned _BitInt(96))((uint8_t)(t29)) << 88 | (unsigned _BitInt(96))((unsigned _BitInt(88))(((unsigned _BitInt(88))((uint8_t)(t29)) << 80 | (unsigned _BitInt(88))((unsigned _BitInt(80))(((unsigned _BitInt(80))((uint8_t)(t29)) << 72 | (unsigned _BitInt(80))((unsigned _BitInt(72))(((unsigned _BitInt(72))((uint8_t)(t29)) << 64 | (unsigned _BitInt(72))((uint64_t)(((uint64_t)((uint8_t)(t29)) << 56 | (uint64_t)((unsigned _BitInt(56))(((unsigned _BitInt(56))((uint8_t)(t29)) << 48 | (unsigned _BitInt(56))((unsigned _BitInt(48))(((unsigned _BitInt(48))((uint8_t)(t29)) << 40 | (unsigned _BitInt(48))((unsigned _BitInt(40))(((unsigned _BitInt(40))((uint8_t)(t29)) << 32 | (unsigned _BitInt(40))((uint32_t)(((uint32_t)((uint8_t)(t29)) << 24 | (uint32_t)((unsigned _BitInt(24))(((unsigned _BitInt(24))((uint8_t)(t29)) << 16 | (unsigned _BitInt(24))((uint16_t)(((uint16_t)((uint8_t)(t29)) << 8 | (uint16_t)((uint8_t)(t29)))))))))))))))))))))))))))))))))))))))))))));
    stack_storage.var_m40 = t44;
    stack_storage.var_m30 = t44;
    stack_storage.var_m20 = t44;
    stack_storage.var_m10 = t44;
    stack_storage.var_m60 = (*(int32_t *)&stack_storage.var_m60) & 0x3F;
    *(uint8_t *)((uintptr_t)&stack_storage.var_m40 + (uint64_t)stack_storage.var_m60) = 5;
    
    {
        {
            struct sub_1400038E0_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m58};
            uintptr_t neverd_eh_continuation;
            if (neverd_eh_msvc_invoke(sub_1400038E0_eh_call_1, &neverd_eh_call, &sub_1400038E0_eh, 0, -1, (void *)((uint8_t *)&stack_storage + 224), &neverd_eh_continuation)) {
                switch (neverd_eh_continuation) {
                case 0x140003970: goto L_140003970;
                }
                __builtin_trap(); 
            }
        }
        
        {
            {
                struct sub_1400038E0_eh_call_2 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m5C};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke(sub_1400038E0_eh_call_2, &neverd_eh_call, &sub_1400038E0_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 224), &neverd_eh_continuation)) {
                    switch (neverd_eh_continuation) {
                    case 0x140003970: goto L_140003970;
                    }
                    __builtin_trap(); 
                }
            }
            {
                struct sub_1400038E0_eh_call_3 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m5C};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke(sub_1400038E0_eh_call_3, &neverd_eh_call, &sub_1400038E0_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 224), &neverd_eh_continuation)) {
                    switch (neverd_eh_continuation) {
                    case 0x140003970: goto L_140003970;
                    }
                    __builtin_trap(); 
                }
            }
        }
    }
L_140003970:
    ;
    return stack_storage.var_m54;
}



void sub_1400050E4(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_1400050E4 {
        uint64_t var_m10;
        uint8_t gap8[24];
    } stack_storage;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x70;
    stack_storage.var_m10 = v3_0;
    sub_1400035D0(v3_0 + 0x18);
    return;
}



uint64_t sub_1400050F8(int64_t arg0, int64_t arg1) {
    _Alignas(16) struct frame_1400050F8 {
        uint64_t var_m10;
        uint8_t gap8[24];
    } stack_storage;
    uint8_t t13;
    uint32_t t9_2;
    uint64_t v3_0;

    v3_0 = (uint64_t)arg1 - 0x70;
    stack_storage.var_m10 = v3_0;
    t13 = *(uint8_t *)((v3_0 + 0x30) + (uint64_t)(*(uint32_t *)(v3_0 + 0x10)));
    t9_2 = *(uint32_t *)(*(int64_t *)(v3_0 + 0x28));
    *(int32_t *)(v3_0 + 0x1C) = t9_2 + (uint32_t)t13;
    return 0x140003970;
}

