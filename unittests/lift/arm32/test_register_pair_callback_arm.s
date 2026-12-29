// A register-pair result passed to the next indirect call on a loop edge.
        .syntax unified
        .arch armv7-a
        .text
        .thumb
        .globl callback_upper
        .type callback_upper, %function
        .thumb_func
callback_upper:
        push {r4, lr}
        bl pair_callback_step
        mov r0, r1
        pop {r4, pc}
        .size callback_upper, .-callback_upper

        .globl pair_callback_step
        .type pair_callback_step, %function
        .thumb_func
pair_callback_step:
        adds r0, r0, #1
        adc r1, r1, #0
        bx lr
        .size pair_callback_step, .-pair_callback_step

        .globl pair_callback_loop
        .type pair_callback_loop, %function
        .thumb_func
pair_callback_loop:
        push {r4, r5, r6, lr}
        mov r4, r2
        ldr r5, .Lpair_callback
.Lcallback_call:
        blx r5
        subs r4, r4, #1
        bne .Lcallback_call
        pop {r4, r5, r6, pc}
        .p2align 2
.Lpair_callback:
        .word pair_callback_step
        .size pair_callback_loop, .-pair_callback_loop

// The pair goes around in registers that a call keeps, and r0 with it unread.
        .globl kept_pair_loop
        .type kept_pair_loop, %function
        .thumb_func
kept_pair_loop:
        push {r4, r5, r6, r7, r8, lr}
        mov r4, r2
        mov r5, r0
        mov r6, r1
        ldr r7, .Lkept_pair_callback
.Lkept_pair_call:
        mov r0, r5
        mov r1, r6
        blx r7
        mov r5, r0
        mov r6, r1
        subs r4, r4, #1
        bne .Lkept_pair_call
        eor r0, r5, r6
        pop {r4, r5, r6, r7, r8, pc}
        .p2align 2
.Lkept_pair_callback:
        .word pair_callback_step
        .size kept_pair_loop, .-kept_pair_loop
