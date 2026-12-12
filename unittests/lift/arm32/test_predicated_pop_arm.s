// Predicated push and pop.  Capstone spells them `popne`/`pushne` (and
// `popne.w` inside a Thumb-2 IT block), whose registers are all transferred
// through sp; none of them is a base register.

    .syntax unified
    .text

// int pred_return_arm(int x) { return x != 0 ? 7 : x + 1; }
    .arm
    .globl pred_return_arm
    .type pred_return_arm, %function
pred_return_arm:
    push {r4, lr}
    mov r4, r0
    cmp r4, #0
    movne r0, #7
    popne {r4, pc}
    add r0, r4, #1
    pop {r4, pc}
    .size pred_return_arm, .-pred_return_arm

// int pred_single_arm(int x) { return x != 0 ? 5 : 9; }, through a
// single-register predicated pop.
    .globl pred_single_arm
    .type pred_single_arm, %function
pred_single_arm:
    push {r4}
    mov r4, #9
    cmp r0, #0
    movne r4, #5
    mov r0, r4
    popne {r4}
    addeq sp, sp, #4
    bx lr
    .size pred_single_arm, .-pred_single_arm

// int pred_return_thumb(int x) { return x != 0 ? 7 : x + 1; }
    .thumb
    .globl pred_return_thumb
    .type pred_return_thumb, %function
    .thumb_func
pred_return_thumb:
    push {r4, r5, lr}
    mov r4, r0
    cmp r4, #0
    itt ne
    movne r0, #7
    popne.w {r4, r5, pc}
    adds r0, r4, #1
    pop {r4, r5, pc}
    .size pred_return_thumb, .-pred_return_thumb

// int pred_it_split_thumb(int x, int y)
// { if (x >= 1) x += 3; return y == x ? 5 : 9; }
// The predicated pop inside the IT block ends a block; the branch target's
// block is decoded before the fall-through, and the two instructions the IT
// governs after the pop are decoded last.
    .globl pred_it_split_thumb
    .type pred_it_split_thumb, %function
    .thumb_func
pred_it_split_thumb:
    push {r4, lr}
    sub sp, #8
    str r1, [sp, #4]
    cmp r0, #1
    blt 1f
    mov r1, r0
    adds r1, r1, #3
    mov r0, r1
1:
    ldr r1, [sp, #4]
    cmp r1, r0
    itttt eq
    addeq sp, #8
    popeq.w {r4, lr}
    moveq r0, #5
    bxeq lr
    movs r0, #9
    add sp, #8
    pop {r4, pc}
    .size pred_it_split_thumb, .-pred_it_split_thumb

// int pred_it_skip_select_thumb(int *p, int x)
// { return x != 0 ? *p : (int)p + 12; }
// R3 is 5 on one way into the IT block and what it was on entry on the
// other.  Where the load's guard skips it, the next instruction selects
// p + 12: neither is ever read, so R3 is no parameter.
    .globl pred_it_skip_select_thumb
    .type pred_it_skip_select_thumb, %function
    .thumb_func
pred_it_skip_select_thumb:
    cmp r1, #1
    beq 1f
    movs r3, #5
1:
    cmp r1, #0
    ite ne
    ldrne r3, [r0]
    addeq.w r3, r0, #12
    mov r0, r3
    bx lr
    .size pred_it_skip_select_thumb, .-pred_it_skip_select_thumb

// unsigned aeabi_divmod_thumb(unsigned a, unsigned b) { return a / b + a % b; }
// The run-time ABI's divmod helper takes a and b alone, whatever R2 and R3
// hold at the call, and returns the quotient in R0 and the remainder in R1.
    .globl aeabi_divmod_thumb
    .type aeabi_divmod_thumb, %function
    .thumb_func
aeabi_divmod_thumb:
    push {r4, lr}
    bl __aeabi_uidivmod
    add r0, r0, r1
    pop {r4, pc}
    .size aeabi_divmod_thumb, .-aeabi_divmod_thumb

// unsigned long long aeabi_ulmod_thumb(unsigned long long a,
//                                      unsigned long long b) { return a % b; }
// The 64-bit divmod helper returns the quotient in R1:R0 and the remainder
// in R3:R2.
    .globl aeabi_ulmod_thumb
    .type aeabi_ulmod_thumb, %function
    .thumb_func
aeabi_ulmod_thumb:
    push {r4, lr}
    bl __aeabi_uldivmod
    mov r0, r2
    mov r1, r3
    pop {r4, pc}
    .size aeabi_ulmod_thumb, .-aeabi_ulmod_thumb

// The same remainder after a store to the first outgoing stack slot, which
// takes no part in the call: the helper reads its four argument words alone.
    .globl aeabi_ulmod_stack_thumb
    .type aeabi_ulmod_stack_thumb, %function
    .thumb_func
aeabi_ulmod_stack_thumb:
    push {r4, lr}
    sub sp, #8
    str r0, [sp]
    bl __aeabi_uldivmod
    mov r0, r2
    mov r1, r3
    add sp, #8
    pop {r4, pc}
    .size aeabi_ulmod_stack_thumb, .-aeabi_ulmod_stack_thumb

// Thumb IT blocks whose skipped way drops what a register held: the
// caller's value there is no argument.
    .thumb
    .globl it_skip_test_callee_thumb
    .type it_skip_test_callee_thumb, %function
    .thumb_func
it_skip_test_callee_thumb:
    ldrb r0, [r1, #4]
    bx lr
    .size it_skip_test_callee_thumb, .-it_skip_test_callee_thumb

// `itt ne; ldrbne r3; tstne r3` tests r3 only where the load ran.
    .globl it_skip_test_thumb
    .type it_skip_test_thumb, %function
    .thumb_func
it_skip_test_thumb:
    push {r4, lr}
    ldr r1, [r0, #12]
    cmp r1, #0
    itt ne
    ldrbne r3, [r1, #5]
    tstne r3, #0x18
    beq 1f
    bl it_skip_test_callee_thumb
1:  pop {r4, pc}
    .size it_skip_test_thumb, .-it_skip_test_thumb

    .globl it_skip_test_caller_thumb
    .type it_skip_test_caller_thumb, %function
    .thumb_func
it_skip_test_caller_thumb:
    push {r4, lr}
    bl it_skip_test_thumb
    pop {r4, pc}
    .size it_skip_test_caller_thumb, .-it_skip_test_caller_thumb

// The same test in a loop: what r3 held is merged only round the loop.
    .globl it_skip_loop_thumb
    .type it_skip_loop_thumb, %function
    .thumb_func
it_skip_loop_thumb:
    push {r4, lr}
1:  ldr r1, [r0, #12]
    cmp r1, #0
    itt ne
    ldrbne r3, [r1, #5]
    tstne r3, #0x18
    beq 2f
    ldr r0, [r0, #16]
    bl it_skip_test_callee_thumb
    b 3f
2:  ldr r0, [r0, #20]
3:  cmp r0, #0
    bne 1b
    pop {r4, pc}
    .size it_skip_loop_thumb, .-it_skip_loop_thumb

// A way that never touches r3 brings what it held to the exit as well.
    .globl it_skip_exit_thumb
    .type it_skip_exit_thumb, %function
    .thumb_func
it_skip_exit_thumb:
    cmp r1, #0
    beq 1f
    cmp r0, #0
    itt ne
    ldrbne r3, [r0, #5]
    tstne r3, #0x18
    beq 1f
    movs r0, #1
1:  bx lr
    .size it_skip_exit_thumb, .-it_skip_exit_thumb

// lua_getlocal's `ite ne; ldrne r3; addeq r3, r0, #12`.
    .globl ite_load_select_thumb
    .type ite_load_select_thumb, %function
    .thumb_func
ite_load_select_thumb:
    cmp r1, #0
    ite ne
    ldrne r3, [r1, #12]
    addeq r3, r0, #12
    ldr r0, [r3]
    bx lr
    .size ite_load_select_thumb, .-ite_load_select_thumb

// Where the load is skipped the caller's r3 is returned: an argument.
    .globl it_skip_keeps_r3_thumb
    .type it_skip_keeps_r3_thumb, %function
    .thumb_func
it_skip_keeps_r3_thumb:
    cmp r0, #0
    it ne
    ldrne r3, [r0, #5]
    mov r0, r3
    bx lr
    .size it_skip_keeps_r3_thumb, .-it_skip_keeps_r3_thumb

// One path overwrites R3 with an IT pair. On the other path a direct
// sibling call receives the original register. Whether it observes R3
// depends on the instructions reached inside the callee.
.macro ite_tail name, target
    .globl \name
    .type \name, %function
    .thumb_func
\name:
    cmp r1, #0
    beq 1f
    cmp r2, #0
    ite ne
    ldrne r3, [r1, #12]
    addeq r3, r0, #12
    ldr r0, [r3]
    bx lr
1:  b.w \target
    .size \name, .-\name
.endm

    ite_tail ite_tail_unread_thumb, tail_overwrites_thumb
    ite_tail ite_tail_read_thumb, tail_reads_thumb
    ite_tail ite_tail_unknown_thumb, tail_external

    .globl tail_overwrites_thumb
    .type tail_overwrites_thumb, %function
    .thumb_func
tail_overwrites_thumb:
    cmp r2, #0
    beq 1f
    ldr r3, [r0]
    adds r0, r1, r3
1:  bx lr
    .size tail_overwrites_thumb, .-tail_overwrites_thumb

    .globl tail_reads_thumb
    .type tail_reads_thumb, %function
    .thumb_func
tail_reads_thumb:
    cmp r2, #0
    it ne
    ldrne r3, [r0]
    adds r0, r1, r3
    bx lr
    .size tail_reads_thumb, .-tail_reads_thumb

.macro join_mod name, helper
.global \name
.type \name, %function
.thumb_func
\name:
  push {r4, lr}
  cmp r2, #0
  beq 1f
  bl \helper
  b 2f
1: movs r1, #7
2: mov r0, r1
  pop {r4, pc}
.size \name, .-\name
.endm
join_mod joined_srem_thumb, __aeabi_idivmod
join_mod joined_urem_thumb, __aeabi_uidivmod
join_mod joined_no_rem_thumb, __aeabi_uidiv
