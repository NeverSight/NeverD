/* The interpreter enters with the initial stack and a finalizer in v0.
   PIC C code expects its own address in t9 on all three MIPS ABIs. */
    .set noreorder
    .text
    .globl __start
    .type __start,@function
__start:
#if __mips_isa_rev >= 6
    balc 1f
#else
    bal 1f
     nop
#endif
0:  .word start_main - 0b
1:  lw $25, 0($31)
    move $4, $sp
    move $5, $2
#if __SIZEOF_POINTER__ == 8
    daddu $25, $25, $31
    daddiu $sp, $sp, -32
#else
    addu $25, $25, $31
    addiu $sp, $sp, -32
#endif
    jr $25
     nop
    .size __start, .-__start
    .section .note.GNU-stack,"",@progbits
