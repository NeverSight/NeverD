    .set noreorder
    .section .text.start,"ax",@progbits
    .globl _start
    .ent _start
_start:
    .cfi_startproc
    .cfi_undefined 31
#if _MIPS_SIM == _ABI64
    dla $sp, private_stack_end
#else
    la $sp, private_stack_end
#endif
#if __mips == 64
    daddiu $sp,$sp,-32
#else
    addiu $sp,$sp,-32
#endif
    jal driver
    nop
    move $4,$2
    .globl halt
halt:
    addiu $2,$zero,EXIT_NR
    syscall
    .cfi_endproc
    .end _start

    .bss
    .balign 16
private_stack:
    .space 131072
private_stack_end:
