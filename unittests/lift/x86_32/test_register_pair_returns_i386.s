// A 64-bit result in edx:eax that a caller uses only in part, or returns
// itself after its epilogue.

        .text

// (uint64_t)a << 33: the low half is zero.
        .globl pair_wide
        .type pair_wide, @function
pair_wide:
        movl 4(%esp), %edx
        addl %edx, %edx
        xorl %eax, %eax
        ret
        .size pair_wide, .-pair_wide

// The high half of pair_wide's result alone.
        .globl pair_high
        .type pair_high, @function
pair_high:
        pushl 4(%esp)
        call pair_wide
        addl $4, %esp
        movl %edx, %eax
        ret
        .size pair_high, .-pair_high

// a + b.
        .globl pair_add
        .type pair_add, @function
pair_add:
        movl 4(%esp), %eax
        movl 8(%esp), %edx
        addl 12(%esp), %eax
        adcl 16(%esp), %edx
        ret
        .size pair_add, .-pair_add

// pair_add(pair_add(a, b), c): the second sum is the result, after the
// call's stack adjustment.
        .globl pair_sum3
        .type pair_sum3, @function
pair_sum3:
        pushl 16(%esp)
        pushl 16(%esp)
        pushl 16(%esp)
        pushl 16(%esp)
        call pair_add
        addl $16, %esp
        pushl 24(%esp)
        pushl 24(%esp)
        pushl %edx
        pushl %eax
        call pair_add
        addl $16, %esp
        ret
        .size pair_sum3, .-pair_sum3

// A helper that leaves edx alone, as one a register allocator sees may.
        .globl pair_keeps_edx_callee
        .type pair_keeps_edx_callee, @function
pair_keeps_edx_callee:
        movl $5, %eax
        ret
        .size pair_keeps_edx_callee, .-pair_keeps_edx_callee

// A caller that relies on that: the edx it reads is its own.
        .globl pair_keeps_edx
        .type pair_keeps_edx, @function
pair_keeps_edx:
        movl $7, %edx
        call pair_keeps_edx_callee
        addl %edx, %eax
        ret
        .size pair_keeps_edx, .-pair_keeps_edx

// An int.
        .globl pair_int
        .type pair_int, @function
pair_int:
        movl 4(%esp), %eax
        addl 8(%esp), %eax
        ret
        .size pair_int, .-pair_int

// pair_wide's high half kept in esi across pair_int.
        .globl pair_kept_high
        .type pair_kept_high, @function
pair_kept_high:
        pushl %esi
        pushl %edi
        pushl 12(%esp)
        call pair_wide
        addl $4, %esp
        movl %eax, %edi
        movl %edx, %esi
        pushl $3
        pushl $2
        call pair_int
        addl $8, %esp
        movl %esi, %ecx
        notl %ecx
        addl %ecx, %eax
        addl %edi, %eax
        popl %edi
        popl %esi
        ret
        .size pair_kept_high, .-pair_kept_high

// An int that leaves a constant in edx on its way out.
        .globl pair_junk
        .type pair_junk, @function
pair_junk:
        movl $7, %edx
        movl 4(%esp), %eax
        addl $1, %eax
        ret
        .size pair_junk, .-pair_junk

// pair_wide's high half kept in esi across pair_junk and read after it.
        .globl pair_kept_junk
        .type pair_kept_junk, @function
pair_kept_junk:
        pushl %esi
        pushl %edi
        pushl 12(%esp)
        call pair_wide
        addl $4, %esp
        movl %eax, %edi
        movl %edx, %esi
        pushl $2
        call pair_junk
        addl $4, %esp
        movl %esi, %ecx
        notl %ecx
        addl %ecx, %eax
        addl %edi, %eax
        popl %edi
        popl %esi
        ret
        .size pair_kept_junk, .-pair_kept_junk

// A step called for its effect, on one way around a loop. Its results come
// around in eax and edx. Nothing takes eax, and the code does not say whether
// the next call, through a pointer, takes edx.
        .globl effect_step
        .type effect_step, @function
effect_step:
        movl 4(%esp), %edx
        xorl %eax, %eax
        movl %eax, (%edx)
        ret
        .size effect_step, .-effect_step

        .globl effect_loop
        .type effect_loop, @function
effect_loop:
        pushl %esi
        pushl %edi
        movl 12(%esp), %esi
        movl 16(%esp), %edi
.Leffect_call:
        movl (%esi), %eax
        pushl %eax
        call *%edi
        addl $4, %esp
        testl %eax, %eax
        je .Leffect_next
        pushl %esi
        call effect_step
        addl $4, %esp
.Leffect_next:
        subl $4, %esi
        jne .Leffect_call
        xorl %eax, %eax
        popl %edi
        popl %esi
        ret
        .size effect_loop, .-effect_loop
