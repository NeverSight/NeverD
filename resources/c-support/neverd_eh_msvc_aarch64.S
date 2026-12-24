//===- neverd_eh_msvc_aarch64.S - Windows ARM64 C++ calls ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// ARM64 uses the caller's SP for FH3 offsets and restores the parent's X29
// for a catch funclet. The private slots at X29+32 through X29+104 match
// neverd_eh_msvc.c. UnwindHelp is two words below the incoming SP.
//
//===----------------------------------------------------------------------===//

        .text
        .globl neverd_eh_msvc_enter
        .def neverd_eh_msvc_enter; .scl 2; .type 32; .endef
        .p2align 2
neverd_eh_msvc_enter:
        .seh_proc neverd_eh_msvc_enter
        .seh_handler neverd_eh_msvc_frame_handler, @unwind, @except
        stp x29, x30, [sp, #-128]!
        .seh_save_fplr_x 128
        mov x29, sp
        .seh_set_fp
        .seh_endprologue
        stp x2, x3, [x29, #32]
        str x6, [x29, #56]
        stp x5, xzr, [x29, #64]
        stp x4, x7, [x29, #96]
        mov x9, #-2
        str x9, [x29, #112]
        mov x8, x0
        mov x0, x1
.Lcall:
        blr x8
.Lreturned:
        mov w0, wzr
        b .Lleave
        .globl neverd_eh_msvc_caught
neverd_eh_msvc_caught:
        mov w0, #1
.Lleave:
        .seh_startepilogue
        ldp x29, x30, [sp], #128
        .seh_save_fplr_x 128
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_handlerdata
        .rva .Lfunction
        .text
        .seh_endproc

        .p2align 2
.Lcatch:
        .seh_proc .Lcatch
        stp x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        .seh_endprologue
        mov x0, xzr
        mov x1, x29
        bl neverd_eh_msvc_catch
        .seh_startepilogue
        ldp x29, x30, [sp], #16
        .seh_save_fplr_x 16
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_endproc

// Goes to routine(buffer, frame) with the caller's return address and stack,
// which the routine keeps in the buffer, and notes the address in *jump.
        .globl neverd_eh_msvc_setjmp
        .def neverd_eh_msvc_setjmp; .scl 2; .type 32; .endef
        .p2align 2
neverd_eh_msvc_setjmp:
        str x30, [x2]
        br x3

        .section .rdata,"dr"
        .p2align 2
        .globl neverd_eh_msvc_funcinfo
neverd_eh_msvc_funcinfo:
        .rva .Lfunction
.Lfunction:
        .long 0x19930522, 2
        .rva .Lunwind
        .long 1
        .rva .Ltry
        .long 4
        .rva .Lstates
        .long -16, 0, 1
.Lunwind:
        .long -1, 0, -1, 0
.Ltry:
        .long 0, 0, 1, 1
        .rva .Lhandler
.Lhandler:
        .long 0x40, 0, 0
        .rva .Lcatch
        .long 0
.Lstates:
        .rva neverd_eh_msvc_enter
        .long -1
        .rva .Lcall
        .long 0
        .rva .Lreturned
        .long -1
        .rva .Lcatch
        .long 1
