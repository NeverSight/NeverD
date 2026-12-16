/*===- neverd_eh_mingw_x86_64.S - neverd_eh_invoke for MinGW x64 ---------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * One protected call, for x64 Windows code whose C++ exceptions and Rust
 * panics GCC's SEH-based unwinder carries (MinGW-w64's
 * __gxx_personality_seh0, and rust_eh_personality on windows-gnu). The
 * frame's language handler, neverd_eh_seh_handler, reads the pad from the
 * home slot of the register it came in, R8, 80 bytes above the establisher
 * frame (the stack pointer the prologue leaves, the same in the search and
 * in the unwind), and hands the dispatch to libgcc's _GCC_specific_handler
 * with neverd_eh_personality, which takes that pad. A landing returns 1 after
 * storing RAX and RDX,
 * the exception and the selector the personality set, through the pointers
 * kept in RSI and RDI.
 *
 *===----------------------------------------------------------------------===*/

#if defined(__x86_64__) && defined(__SEH__) && defined(__MINGW32__)
        .text
        .globl  neverd_eh_invoke
        .def    neverd_eh_invoke
        .scl    2
        .type   32
        .endef
        .p2align 4
neverd_eh_invoke:
        .seh_proc neverd_eh_invoke
        .seh_handler neverd_eh_seh_handler, @unwind, @except
        pushq   %rsi
        .seh_pushreg %rsi
        pushq   %rdi
        .seh_pushreg %rdi
        /* The caller's call left the stack pointer 8 below a 16-byte
           boundary; two saves and these 40 bytes put it on one again, with
           the callee's home space above it. */
        subq    $40, %rsp
        .seh_stackalloc 40
        .seh_endprologue
        movq    %r8, 80(%rsp)           /* pad, in its home slot */
        movq    %r9, %rsi               /* exception */
        movq    96(%rsp), %rdi          /* selector, the fifth argument */
        movq    %rcx, %rax              /* thunk */
        movq    %rdx, %rcx              /* context */
.Lneverd_eh_call_begin:
        callq   *%rax
.Lneverd_eh_call_end:
        xorl    %eax, %eax
.Lneverd_eh_exit:
        addq    $40, %rsp
        popq    %rdi
        popq    %rsi
        retq
.Lneverd_eh_landing:
        movq    %rax, (%rsi)
        movq    %rdx, (%rdi)
        movl    $1, %eax
        jmp     .Lneverd_eh_exit
/* The protected call and its landing, relative to this record, which the
   unwinder hands the personality as the frame's handler data. */
        .seh_handlerdata
.Lneverd_eh_lsda:
        .long   .Lneverd_eh_call_begin - .Lneverd_eh_lsda
        .long   .Lneverd_eh_call_end - .Lneverd_eh_lsda
        .long   .Lneverd_eh_landing - .Lneverd_eh_lsda
        .text
        .seh_endproc
#endif
