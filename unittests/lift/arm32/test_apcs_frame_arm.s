// GCC's -mapcs-frame code: an APCS frame (`mov ip, sp; push {fp, ip, lr,
// pc}; sub fp, ip, #4`) left by `ldmdb fp, {fp, sp, pc}`, which restores the
// stack pointer the function was entered with and returns through the saved
// LR.

        .syntax unified
        .arch armv7-a
        .text
        .arm

// int add_scaled(int a, int b) { return a + 4 * b; }
        .globl add_scaled
        .type add_scaled, %function
add_scaled:
        mov ip, sp
        stmdb sp!, {fp, ip, lr, pc}
        sub fp, ip, #4
        add r0, r0, r1, lsl #2
        ldmdb fp, {fp, sp, pc}
        .size add_scaled, .-add_scaled

// int twice_scaled(int a) { return add_scaled(a, a) * 2; }
        .globl twice_scaled
        .type twice_scaled, %function
twice_scaled:
        mov ip, sp
        stmdb sp!, {fp, ip, lr, pc}
        sub fp, ip, #4
        mov r1, r0
        bl add_scaled
        lsl r0, r0, #1
        ldmdb fp, {fp, sp, pc}
        .size twice_scaled, .-twice_scaled
