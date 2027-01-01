// A 64-bit result in r0:r1 that a caller uses only in part, passes on to the
// next call, or returns itself.

        .syntax unified
        .arch armv7-a
        .text
        .arm

// (uint64_t)a << 33: the low half is zero.
        .globl pair_wide
        .type pair_wide, %function
pair_wide:
        lsl r1, r0, #1
        mov r0, #0
        bx lr
        .size pair_wide, .-pair_wide

// The high half of pair_wide's result alone.
        .globl pair_high
        .type pair_high, %function
pair_high:
        push {r11, lr}
        bl pair_wide
        mov r0, r1
        pop {r11, pc}
        .size pair_high, .-pair_high

// a + b, in r0:r1 and r2:r3.
        .globl pair_add
        .type pair_add, %function
pair_add:
        adds r0, r0, r2
        adc r1, r1, r3
        bx lr
        .size pair_add, .-pair_add

// pair_add(pair_add(a, b), c): the first sum reaches the second call in
// r0:r1 untouched, and the second is a tail call.
        .globl pair_sum3
        .type pair_sum3, %function
pair_sum3:
        push {r11, lr}
        bl pair_add
        ldr r2, [sp, #8]
        ldr r3, [sp, #12]
        pop {r11, lr}
        b pair_add
        .size pair_sum3, .-pair_sum3

// The thread pointer, leaving r1 alone as __aeabi_read_tp does.
        .globl pair_read_tp
        .type pair_read_tp, %function
pair_read_tp:
        mrc p15, #0, r0, c13, c0, #3
        bx lr
        .size pair_read_tp, .-pair_read_tp

// A caller that relies on that: the r1 it reads is its own.
        .globl pair_keeps_r1
        .type pair_keeps_r1, %function
pair_keeps_r1:
        push {r11, lr}
        mov r1, #7
        bl pair_read_tp
        add r0, r0, r1
        pop {r11, pc}
        .size pair_keeps_r1, .-pair_keeps_r1

// An int.
        .globl pair_int
        .type pair_int, %function
pair_int:
        add r0, r0, r1
        bx lr
        .size pair_int, .-pair_int

// pair_wide's high half kept in r6 across pair_int: what r6 holds after
// the second call is still the first call's high half.
        .globl pair_kept_high
        .type pair_kept_high, %function
pair_kept_high:
        push {r4, r5, r6, lr}
        bl pair_wide
        mov r5, r0
        mov r6, r1
        mov r0, #2
        mov r1, #3
        bl pair_int
        mov r4, r0
        mvn r0, r6
        add r0, r0, r4
        add r0, r0, r5
        pop {r4, r5, r6, pc}
        .size pair_kept_high, .-pair_kept_high

// An int that leaves a constant in r1 on its way out.
        .globl pair_junk
        .type pair_junk, %function
pair_junk:
        mov r1, #7
        add r0, r0, #1
        bx lr
        .size pair_junk, .-pair_junk

// pair_wide's high half kept in r6 across pair_junk and read after it.
        .globl pair_kept_junk
        .type pair_kept_junk, %function
pair_kept_junk:
        push {r4, r5, r6, lr}
        bl pair_wide
        mov r5, r0
        mov r6, r1
        mov r0, #2
        bl pair_junk
        mov r4, r0
        mvn r0, r6
        add r0, r0, r4
        add r0, r0, r5
        pop {r4, r5, r6, pc}
        .size pair_kept_junk, .-pair_kept_junk

        .thumb
        .globl scalar_loop_step
        .type scalar_loop_step, %function
        .thumb_func
scalar_loop_step:
        adds r0, r0, r1
        movs r1, #7
        bx lr
        .size scalar_loop_step, .-scalar_loop_step

// Neither exit from the call reads the scratch high word.
        .globl scalar_loop
        .type scalar_loop, %function
        .thumb_func
scalar_loop:
        push {r4, lr}
        mov r4, r0
.Lscalar_loop:
        mov r0, r4
        movs r1, #5
        bl scalar_loop_step
        subs r4, r4, #1
        bne .Lscalar_loop
        movs r1, #0
        pop {r4, pc}
        .size scalar_loop, .-scalar_loop

        .globl unused_loop_step
        .type unused_loop_step, %function
        .thumb_func
unused_loop_step:
        movs r0, #3
        movs r1, #7
        bx lr
        .size unused_loop_step, .-unused_loop_step

// A loop header merges both result registers, then overwrites them.
        .globl unused_loop
        .type unused_loop, %function
        .thumb_func
unused_loop:
        push {r4, lr}
        mov r4, r0
        b .Lunused_check
.Lunused_call:
        mov r0, r4
        bl unused_loop_step
.Lunused_check:
        ldr r0, [r4]
        subs r1, r0, #1
        cmp r1, #3
        bhi .Lunused_call
        pop {r4, pc}
        .size unused_loop, .-unused_loop

        .globl pair_loop_step
        .type pair_loop_step, %function
        .thumb_func
pair_loop_step:
        adds r0, r0, #1
        adc r1, r1, #0
        bx lr
        .size pair_loop_step, .-pair_loop_step

// The next call consumes both result words implicitly on the back edge.
        .globl pair_loop
        .type pair_loop, %function
        .thumb_func
pair_loop:
        push {r4, lr}
        mov r4, r2
.Lpair_call:
        bl pair_loop_step
        subs r4, r4, #1
        bne .Lpair_call
        pop {r4, pc}
        .size pair_loop, .-pair_loop

// A caller can discard R0 and consume only the high result in a loop.
        .globl pair_upper_step
        .type pair_upper_step, %function
        .thumb_func
pair_upper_step:
        lsls r1, r0, #1
        movs r0, #0
        bx lr
        .size pair_upper_step, .-pair_upper_step

        .globl pair_upper_loop
        .type pair_upper_loop, %function
        .thumb_func
pair_upper_loop:
        push {r4, r5, r6, lr}
        mov r4, r0
        movs r5, #0
.Lupper_call:
        mov r0, r4
        bl pair_upper_step
        movs r0, #0
        adds r5, r5, r1
        subs r4, r4, #1
        bne .Lupper_call
        mov r0, r5
        pop {r4, r5, r6, pc}
        .size pair_upper_loop, .-pair_upper_loop

// A step called for its effect, on one way around a loop. Its results come
// around in r0 and r1. Nothing takes r0, and the code does not say whether the
// next call, through a pointer, takes r1.
        .globl effect_step
        .type effect_step, %function
        .thumb_func
effect_step:
        mov r1, r0
        movs r0, #0
        str r0, [r1]
        bx lr
        .size effect_step, .-effect_step

        .globl effect_loop
        .type effect_loop, %function
        .thumb_func
effect_loop:
        push {r4, r5, r6, lr}
        mov r4, r0
        mov r5, r1
.Leffect_call:
        mov r0, r4
        blx r5
        cbz r0, .Leffect_next
        mov r0, r4
        bl effect_step
.Leffect_next:
        subs r4, r4, #4
        bne .Leffect_call
        movs r0, #0
        pop {r4, r5, r6, pc}
        .size effect_loop, .-effect_loop

// Only its caller's caller stores the two-word result.
        .globl stored_pair_leaf
        .type stored_pair_leaf, %function
        .thumb_func
stored_pair_leaf:
        adds r0, r0, r2
        adcs r1, r1, r3
        bx lr
        .size stored_pair_leaf, .-stored_pair_leaf

        .globl stored_pair_wrapper
        .type stored_pair_wrapper, %function
        .thumb_func
stored_pair_wrapper:
        cmp r2, #0
        beq .Ltail_to_pair
        mvn r0, r0
        mvn r1, r1
        bx lr
.Ltail_to_pair:
        b stored_pair_leaf
        .size stored_pair_wrapper, .-stored_pair_wrapper

        .globl store_tail_result
        .type store_tail_result, %function
        .thumb_func
store_tail_result:
        push {r4, lr}
        mov r4, r3
        bl stored_pair_wrapper
        strd r0, r1, [r4]
        pop {r4, pc}
        .size store_tail_result, .-store_tail_result

        .globl unproved_tail_scalar
        .type unproved_tail_scalar, %function
        .thumb_func
unproved_tail_scalar:
        add r0, r0, r2
        bx lr
        .size unproved_tail_scalar, .-unproved_tail_scalar

        .globl unproved_tail_scratch
        .type unproved_tail_scratch, %function
        .thumb_func
unproved_tail_scratch:
        movs r1, #7
        adds r0, #1
        bx lr
        .size unproved_tail_scratch, .-unproved_tail_scratch

// One sibling writes scratch to r1, the other leaves it alone. Even though
// the caller stores r0:r1, neither sibling has an established wide contract.
        .globl mixed_tail_wrapper
        .type mixed_tail_wrapper, %function
        .thumb_func
mixed_tail_wrapper:
        cmp r2, #0
        beq .Lbad_sibling
        b unproved_tail_scratch
.Lbad_sibling:
        b unproved_tail_scalar
        .size mixed_tail_wrapper, .-mixed_tail_wrapper

        .globl mixed_tail_store
        .type mixed_tail_store, %function
        .thumb_func
mixed_tail_store:
        push {r4, lr}
        mov r4, r3
        bl mixed_tail_wrapper
        strd r0, r1, [r4]
        pop {r4, pc}
        .size mixed_tail_store, .-mixed_tail_store

// On the next iteration the first call in the step decides whether the
// preceding high word is still observable.
        .macro loop_word name, read
        .globl \name\()_first
        .type \name\()_first, %function
        .thumb_func
\name\()_first:
        .if \read
        adds r0, r0, r1
        .endif
        adds r0, #1
        movs r1, #3
        bx lr
        .size \name\()_first, .-\name\()_first

        .globl \name\()_step
        .type \name\()_step, %function
        .thumb_func
\name\()_step:
        push {r4, lr}
        bl \name\()_first
        adds r0, #2
        movs r1, #7
        pop {r4, pc}
        .size \name\()_step, .-\name\()_step

        .globl \name\()_loop
        .type \name\()_loop, %function
        .thumb_func
\name\()_loop:
        push {r4, lr}
        mov r4, r0
        movs r1, #1
        b .Lcheck\@
.Lcall\@:
        mov r0, r4
        bl \name\()_step
.Lcheck\@:
        subs r4, #1
        bhi .Lcall\@
        movs r1, #0
        pop {r4, pc}
        .size \name\()_loop, .-\name\()_loop
        .endm
        loop_word ignored_high, 0
        loop_word carried_high, 1
