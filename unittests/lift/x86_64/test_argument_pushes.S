// The first parameter travels in RDI, the other five in a stack record.
// Start at the last field and copy backwards in an inner push loop.
        .text
        .globl copy_words
        .type copy_words,@function
copy_words:
        pushq %rbp
        movq %rsp, %rbp
        subq $96, %rsp
        movq %rdi, -8(%rbp)
        movq %rdi, -16(%rbp)
        movq $22, -24(%rbp)
        leaq 33(%rdi), %rax
        movq %rax, -32(%rbp)
        movq $44, -40(%rbp)
        movq $55, -48(%rbp)
.Louter:
        subq $8, %rsp
        leaq -16(%rbp), %rsi
        movl $5, %ecx
.Lpush:
        pushq (%rsi)
        subq $8, %rsi
        decl %ecx
        jne .Lpush
        movq -8(%rbp), %rdi
        call take_words
        addq $48, %rsp
        subq $1, -8(%rbp)
        jne .Louter
        leave
        ret
        .size copy_words,.-copy_words

// Weight the fields differently to detect reversed or duplicated words.
        .type take_words,@function
take_words:
        pushq %rbp
        movq %rsp, %rbp
        movq %rdi, %rax
        addq 16(%rbp), %rax
        imulq $7, %rax, %rax
        addq 24(%rbp), %rax
        imulq $7, %rax, %rax
        addq 32(%rbp), %rax
        imulq $7, %rax, %rax
        addq 40(%rbp), %rax
        imulq $7, %rax, %rax
        addq 48(%rbp), %rax
        popq %rbp
        ret
        .size take_words,.-take_words
        .section .note.GNU-stack,"",@progbits
