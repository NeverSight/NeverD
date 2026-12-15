/*===- neverd_eh_i386.S - neverd_eh_invoke for i386 System V -------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * One protected call, for the i386 System V ABI on ELF (Linux). The
 * arguments come on the stack; the frame keeps the stack pointer 16-byte
 * aligned at the call, as the ABI asks. The unwinder hands this frame to
 * neverd_eh_personality, which finds the pad in EBX; a landing returns 1
 * after storing EAX and EDX, the exception and the selector the personality
 * set, through the pointers kept in ESI and EDI.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__i386__) && defined(__ELF__)
        .text
        .globl  neverd_eh_invoke
        .type   neverd_eh_invoke,@function
        .p2align 4
neverd_eh_invoke:
        .cfi_startproc
        .cfi_personality 0x9b, DW.ref.neverd_eh_personality
        .cfi_lsda 0x1b, .Lneverd_eh_lsda
        pushl   %ebx
        .cfi_def_cfa_offset 8
        .cfi_offset %ebx, -8
        pushl   %esi
        .cfi_def_cfa_offset 12
        .cfi_offset %esi, -12
        pushl   %edi
        .cfi_def_cfa_offset 16
        .cfi_offset %edi, -16
        /* The caller's call left the stack pointer 4 below a 16-byte
           boundary; three saves and these 16 bytes put it on one again. */
        subl    $16, %esp
        .cfi_def_cfa_offset 32
        movl    40(%esp), %ebx          /* pad */
        movl    44(%esp), %esi          /* exception */
        movl    48(%esp), %edi          /* selector */
        movl    36(%esp), %ecx          /* context */
        movl    %ecx, (%esp)
        movl    32(%esp), %eax          /* thunk */
.Lneverd_eh_call_begin:
        calll   *%eax
.Lneverd_eh_call_end:
        xorl    %eax, %eax
.Lneverd_eh_exit:
        .cfi_remember_state
        addl    $16, %esp
        .cfi_def_cfa_offset 16
        popl    %edi
        .cfi_def_cfa_offset 12
        popl    %esi
        .cfi_def_cfa_offset 8
        popl    %ebx
        .cfi_def_cfa_offset 4
        retl
        .cfi_restore_state
.Lneverd_eh_landing:
        movl    %eax, (%esi)
        movl    %edx, (%edi)
        movl    $1, %eax
        jmp     .Lneverd_eh_exit
        .cfi_endproc
        .size   neverd_eh_invoke, .-neverd_eh_invoke

/* The protected call and its landing, relative to this record. */
        .section .rodata
        .p2align 2
.Lneverd_eh_lsda:
        .long   .Lneverd_eh_call_begin - .Lneverd_eh_lsda
        .long   .Lneverd_eh_call_end - .Lneverd_eh_lsda
        .long   .Lneverd_eh_landing - .Lneverd_eh_lsda

        .hidden DW.ref.neverd_eh_personality
        .weak   DW.ref.neverd_eh_personality
        .section .data.rel.local.DW.ref.neverd_eh_personality,"awG",@progbits,DW.ref.neverd_eh_personality,comdat
        .p2align 2
        .type   DW.ref.neverd_eh_personality,@object
        .size   DW.ref.neverd_eh_personality,4
DW.ref.neverd_eh_personality:
        .long   neverd_eh_personality
#endif

#if defined(__ELF__)
        .section .note.GNU-stack,"",@progbits
#endif
