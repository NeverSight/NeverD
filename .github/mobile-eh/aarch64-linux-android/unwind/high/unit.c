#define _GNU_SOURCE 1
#include <stdint.h>

extern void _Unwind_Resume(void *) __attribute__((noreturn));
extern int32_t owned_raise(int32_t value);
extern void report_drop(int32_t value);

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
static const neverd_eh_pad owned_guarded_eh_pad_15A00 = {3, 0, 0, 1};
struct owned_guarded_eh_call_1 {
    int32_t a0;
};
static void owned_guarded_eh_call_1(void *context)
{
    struct owned_guarded_eh_call_1 *call = context;
    (void)call;
    owned_raise(call->a0);
}
/* neverd.entry: 0x159D4 */
/* neverd.exception: encoding=dwarf-fde, status=complete, personality=rust_eh_personality
 * code=[0x159D4, 0x15A14), unwind=0xEFA0
 * highir.structured_regions=0, fallback_regions=0
 * itanium.lsda=0xFEC, form=call-site, call_sites=2, actions=0, types=0, specs=0
 * itanium.call_site[0]: [0x159E4, 0x159E8) pad=0x15A00
 * itanium.call_site[1]: [0x159E8, 0x15A14) pad=none
 */
/* neverd.debug: return=int32_t params=1 */
int32_t owned_guarded(int32_t value) {
    int64_t eh_exception;

    {
        struct owned_guarded_eh_call_1 neverd_eh_call = {.a0 = value};
        void *neverd_eh_exception;
        intptr_t neverd_eh_selector;
        if (neverd_eh_invoke(owned_guarded_eh_call_1, &neverd_eh_call, &owned_guarded_eh_pad_15A00, &neverd_eh_exception, &neverd_eh_selector)) {
            eh_exception = (intptr_t)neverd_eh_exception;
            goto L_15A00;
        }
    }
    report_drop(value);
    return (uint32_t)value + 7;
L_15A00:
    ;
    report_drop(value);
    _Unwind_Resume((void *)eh_exception);
}
/* neverd.support: neverd_eh.h neverd_eh_aarch64.S neverd_eh_itanium.cpp (NeverD's C support library, resources/c-support: build neverd_eh_itanium.cpp against the program's C++ runtime, and this C with unwind tables) */
