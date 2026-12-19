// A legacy Go frame with a saved caller stack and two vDSO dispatch slots.
// Link the data records so all pointers have their final, file-backed values.
        .text
        .globl _start
_start:
        ret
        .globl runtime.nanotime1
        .type runtime.nanotime1,@function
runtime.nanotime1:
        subq $24, %rsp
        movq %rbp, 16(%rsp)
        movq %rsp, %rbp
        movq %fs:-8, %rax
        movq 48(%rax), %rbx
        movq 808(%rbx), %rcx
        movq 800(%rbx), %rdx
        movq %rcx, (%rsp)
        movq %rdx, 8(%rsp)
        cmpq 192(%rbx), %rax
        jne .Lready
        movq (%rbx), %rdx
        movq 56(%rdx), %rsp
.Lready:
        subq $16, %rsp
        andq $-16, %rsp
        movq clock_slot(%rip), %rax
        testq %rax, %rax
        je .Lwall
        movl $1, %edi
        movq %rsp, %rsi
        call *%rax
        movq 8(%rsp), %rdx
        jmp .Lrestore
.Lwall:
        movq %rsp, %rdi
        movl $0, %esi
        movq wall_slot(%rip), %rax
        call *%rax
        imulq $1000, 8(%rsp), %rdx
.Lrestore:
        imulq $1000000000, (%rsp), %rax
        addq %rdx, %rax
        movq %rbp, %rsp
        movq 8(%rsp), %rcx
        movq %rcx, 800(%rbx)
        movq (%rsp), %rcx
        movq %rcx, 808(%rbx)
        movq %rax, 32(%rsp)
        movq 16(%rsp), %rbp
        addq $24, %rsp
        ret
        .size runtime.nanotime1,.-runtime.nanotime1

        .section .rodata
wall_name:
        .ascii "__vdso_gettimeofday"
clock_name:
        .ascii "__vdso_clock_gettime"
        .data
        .balign 8
        .quad keys, 2, 2
keys:
        .quad wall_name, 19
        .long 0x0315ca59, 0xb01bca00
        .quad wall_slot
        .quad clock_name, 20
        .long 0x0d35ec75, 0x6e43a318
        .quad clock_slot
        .bss
        .balign 8
wall_slot:
        .zero 8
clock_slot:
        .zero 8
