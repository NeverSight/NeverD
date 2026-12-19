// GCC's -pg code: `push {lr}; bl __gnu_mcount_nc` past the prologue.  The
// hook keeps every argument register, and pops the word it was pushed back
// into LR, which a leaf then returns through.  __gnu_mcount_nc is an import
// here.

        .syntax unified
        .arch armv7-a
        .text
        .arm

// int add_scaled(int a, int b) { return a + 4 * b; }
        .globl add_scaled
        .type add_scaled, %function
add_scaled:
        push {lr}
        bl __gnu_mcount_nc
        add r0, r0, r1, lsl #2
        bx lr
        .size add_scaled, .-add_scaled

// int scaled_plus(int a, int b) { return add_scaled(a, b) + a; }
        .globl scaled_plus
        .type scaled_plus, %function
scaled_plus:
        push {r4, lr}
        push {lr}
        bl __gnu_mcount_nc
        mov r4, r0
        bl add_scaled
        add r0, r0, r4
        pop {r4, pc}
        .size scaled_plus, .-scaled_plus

// A multiple push puts r4 at the top. The pop contract has no proof here.
        .globl ordinary_call
        .type ordinary_call, %function
ordinary_call:
        push {r4, lr}
        bl __gnu_mcount_nc
        add r0, r0, #1
        pop {r4, pc}
        .size ordinary_call, .-ordinary_call
