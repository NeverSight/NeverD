//===- neverd_eh_msvc_arm.S - Windows Thumb C++ calls ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// The dispatcher supplies incoming SP. R7 points to this trampoline's
// private slots below it, at the byte offsets in neverd_eh_msvc.c. The
// two state words at R7+48 and R7+52 belong to the native FH3 handler.
//
//===----------------------------------------------------------------------===//

        .syntax unified
        .text
        .thumb

        .p2align 2
        .globl neverd_eh_msvc_enter
        .def neverd_eh_msvc_enter; .scl 2; .type 32; .endef
        .thumb_func
neverd_eh_msvc_enter:
        .seh_proc neverd_eh_msvc_enter
        .seh_handler neverd_eh_msvc_frame_handler, %unwind, %except
        push.w {r6, r7, r11, lr}
        .seh_save_regs_w {r6-r7, r11, lr}
        add.w r11, sp, #8
        .seh_nop_w
        sub sp, #112
        .seh_stackalloc 112
        .seh_endprologue
        mov r7, sp
        str r2, [r7, #32]
        str r3, [r7, #40]
        mvn r2, #1
        str r2, [r7, #48]
        str r2, [r7, #52]

        // Stack arguments follow the four register arguments.
        ldr r2, [sp, #128]
        str r2, [r7, #96]
        ldr r2, [sp, #132]
        str r2, [r7, #64]
        ldr r2, [sp, #136]
        str r2, [r7, #56]
        ldr r2, [sp, #140]
        str r2, [r7, #104]
        movs r2, #0
        str r2, [r7, #72]
        mov r2, r0
        mov r0, r1
.Lcall:
        blx r2
.Lreturned:
        movs r0, #0
        b .Lleave

        .globl neverd_eh_msvc_caught
        .def neverd_eh_msvc_caught; .scl 2; .type 32; .endef
        .thumb_func
neverd_eh_msvc_caught:
        movs r0, #1
.Lleave:
        .seh_startepilogue
        add sp, #112
        .seh_stackalloc 112
        pop.w {r6, r7, r11, pc}
        .seh_save_regs_w {r6-r7, r11, lr}
        .seh_endepilogue
        .seh_handlerdata
        .rva .Lfunction
        .text
        .seh_endproc

        .p2align 2
        .def catchFunclet; .scl 3; .type 32; .endef
        .thumb_func
catchFunclet:
        .seh_proc catchFunclet
        push {r4, lr}
        .seh_save_regs {r4, lr}
        .seh_endprologue
        movs r0, #0
        mov r1, r7
        bl neverd_eh_msvc_catch
        .seh_startepilogue
        pop {r4, pc}
        .seh_save_regs {r4, lr}
        .seh_endepilogue
        .seh_endproc

        // Preserve the caller's SP and tagged LR. The jump buffer and
        // the state lookup must both identify the call in the parent.
        .p2align 2
        .globl neverd_eh_msvc_setjmp
        .def neverd_eh_msvc_setjmp; .scl 2; .type 32; .endef
        .thumb_func
neverd_eh_msvc_setjmp:
        str.w lr, [r2]
        bx r3

        .section .rdata, "dr"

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
        .long -80, 0, 1
.Lunwind:
        .long -1, 0, -1, 0
.Ltry:
        .long 0, 0, 1, 1
        .rva .Lhandler
.Lhandler:
        .long 0x40, 0, 0
        .rva catchFunclet
.Lstates:
        .rva neverd_eh_msvc_enter
        .long -1
        // The PE linker already sets bit zero on RVAs in Thumb code,
        // including local labels. An extra one would skip the BLX.
        .rva .Lcall
        .long 0
        .rva .Lreturned
        .long -1
        .rva catchFunclet
        .long 1
