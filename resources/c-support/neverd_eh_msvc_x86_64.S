//===- neverd_eh_msvc_x86_64.S - neverd_eh_msvc_enter on x64 Windows -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// int neverd_eh_msvc_enter(void (*thunk)(void *), void *context,
//                           const neverd_eh_msvc_function *function,
//                           intptr_t state, intptr_t floor, void *frame,
//                           uintptr_t *continuation, const void *guard);
//
// Calls thunk(context) in a frame whose language handler is
// neverd_eh_msvc_frame_handler (neverd_eh_msvc.c). The frame keeps what the
// handler reads at fixed offsets from its establisher frame:
//
//   [32] function   [40] state         [48] unwind help (-2)
//   [56] continuation pointer           [64] the translated frame
//   [72] the try whose catch runs, + 1   [80] the chosen try
//   [88] the chosen handler              [96] the floor
//   [104] optional guard for the translated frame
//
// neverd_eh_msvc_funcinfo is the FuncInfo the handler gives
// __CxxFrameHandler3 once a catch of the function takes an exception: one
// try around the call, with a catch of anything whose funclet,
// neverd_eh_msvc_catch, runs the chosen catch and resumes at
// neverd_eh_msvc_caught, which returns 1.
//
//===----------------------------------------------------------------------===//

	.intel_syntax noprefix
	.text
	.globl	neverd_eh_msvc_enter
	.def	neverd_eh_msvc_enter; .scl 2; .type 32; .endef
	.p2align 4
neverd_eh_msvc_enter:
	.seh_proc neverd_eh_msvc_enter
	.seh_handler neverd_eh_msvc_frame_handler, @unwind, @except
	push	rbx
	.seh_pushreg rbx
	sub	rsp, 112
	.seh_stackalloc 112
	.seh_endprologue
	mov	qword ptr [rsp+32], r8
	mov	qword ptr [rsp+40], r9
	mov	qword ptr [rsp+48], -2
	mov	rax, qword ptr [rsp+160]
	mov	qword ptr [rsp+96], rax
	mov	rax, qword ptr [rsp+168]
	mov	qword ptr [rsp+64], rax
	mov	rax, qword ptr [rsp+176]
	mov	qword ptr [rsp+56], rax
	mov	rax, qword ptr [rsp+184]
	mov	qword ptr [rsp+104], rax
	mov	qword ptr [rsp+72], 0
	mov	rax, rcx
	mov	rcx, rdx
neverd_eh_msvc_call:
	call	rax
neverd_eh_msvc_returned:
	xor	eax, eax
neverd_eh_msvc_leave:
	add	rsp, 112
	pop	rbx
	ret
	.globl	neverd_eh_msvc_caught
neverd_eh_msvc_caught:
	mov	eax, 1
	jmp	neverd_eh_msvc_leave
	.seh_endproc

// intptr_t neverd_eh_msvc_setjmp(void *buffer, void *frame,
//                                neverd_eh_msvc_jump *jump, void *routine);
//
// Goes to routine(buffer, frame) with the caller's return address and stack,
// which the routine keeps in the buffer, and notes the address in *jump.
	.globl	neverd_eh_msvc_setjmp
	.def	neverd_eh_msvc_setjmp; .scl 2; .type 32; .endef
	.p2align 4
neverd_eh_msvc_setjmp:
	mov	rax, qword ptr [rsp]
	mov	qword ptr [r8], rax
	jmp	r9

	.section .rdata,"dr"
	.p2align 2
	.globl	neverd_eh_msvc_funcinfo
neverd_eh_msvc_funcinfo:
	.rva	neverd_eh_msvc_funcinfo_record
neverd_eh_msvc_funcinfo_record:
	.long	0x19930522          // magicNumber
	.long	2                   // maxState
	.rva	neverd_eh_msvc_unwind_map
	.long	1                   // nTryBlocks
	.rva	neverd_eh_msvc_try_map
	.long	3                   // nIPMapEntries
	.rva	neverd_eh_msvc_ip_map
	.long	48                  // dispUnwindHelp
	.long	0                   // dispESTypeList
	.long	1                   // EHFlags: synchronous
neverd_eh_msvc_unwind_map:
	.long	-1, 0
	.long	-1, 0
neverd_eh_msvc_try_map:
	.long	0, 0, 1, 1          // tryLow, tryHigh, catchHigh, nCatches
	.rva	neverd_eh_msvc_handler_map
neverd_eh_msvc_handler_map:
	.long	0x40                // adjectives: catch(...)
	.long	0                   // pType
	.long	0                   // dispCatchObj
	.rva	neverd_eh_msvc_catch
	.long	0                   // dispFrame
neverd_eh_msvc_ip_map:
	.rva	neverd_eh_msvc_enter
	.long	-1
	.rva	neverd_eh_msvc_call
	.long	0
	.rva	neverd_eh_msvc_returned + 1
	.long	-1
