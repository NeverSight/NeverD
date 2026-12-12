#include <stdint.h>

extern __attribute__((noreturn)) void neverd_darwin__Unwind_Resume(void*) __asm__("__Unwind_Resume");
extern int owned_raise();
extern int64_t report_drop();

/* neverd.image: 0x100000000 (original loaded image storage) */
extern uint8_t unk_100000000[475136];
#ifndef NEVERD_EH_H
#define NEVERD_EH_H
#include <stdint.h>
typedef struct neverd_eh_clause {
    intptr_t kind;
    const void *type;
    intptr_t selector;
} neverd_eh_clause;
typedef struct neverd_eh_pad {
    intptr_t personality;
    const neverd_eh_clause *clauses;
    intptr_t count;
    intptr_t cleanup;
} neverd_eh_pad;
uint32_t neverd_eh_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_pad *pad, void **exception,
                          intptr_t *selector);
#endif
static const neverd_eh_pad owned_guarded_eh_pad_1000045C0 = {3, 0, 0, 1};
struct owned_guarded_eh_call_1 {
    int64_t a0;
};
static void owned_guarded_eh_call_1(void *context)
{
    struct owned_guarded_eh_call_1 *call = context;
    (void)call;
    owned_raise(call->a0);
}
/* neverd.entry: 0x100004594 */
/* neverd.exception: encoding=compact-unwind, status=complete, personality=rust_eh_personality
 * code=[0x100004594, 0x1000045D4)
 * highir.structured_regions=0, fallback_regions=0
 * itanium.lsda=0x1000380D8, form=call-site, call_sites=2, actions=0, types=0, specs=0
 * itanium.call_site[0]: [0x1000045A4, 0x1000045A8) pad=0x1000045C0
 * itanium.call_site[1]: [0x1000045A8, 0x1000045D4) pad=none
 */
int32_t owned_guarded(int64_t arg0) {
    int64_t eh_exception;

    {
        struct owned_guarded_eh_call_1 neverd_eh_call = {.a0 = arg0};
        void *neverd_eh_exception;
        intptr_t neverd_eh_selector;
        if (neverd_eh_invoke(owned_guarded_eh_call_1, &neverd_eh_call, &owned_guarded_eh_pad_1000045C0, &neverd_eh_exception, &neverd_eh_selector)) {
            eh_exception = (intptr_t)neverd_eh_exception;
            goto L_1000045C0;
        }
    }
    report_drop(arg0);
    return (uint32_t)arg0 + 7;
L_1000045C0:
    ;
    report_drop(arg0);
    neverd_darwin__Unwind_Resume((void*)(uintptr_t)(eh_exception));
}
/* neverd.support: neverd_eh.h neverd_eh_aarch64.S neverd_eh_itanium.cpp (NeverD's C support library, resources/c-support: build neverd_eh_itanium.cpp against the program's C++ runtime, and this C with unwind tables) */
