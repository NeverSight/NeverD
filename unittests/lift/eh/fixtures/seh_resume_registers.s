# The functions seh_resume_registers.c declares for this file. The C there
# shows what they do; the kept numbers stay in RBX.

	.text

	.globl	joined
	.p2align	4
joined:
	.seh_proc	joined
	.seh_handler	__C_specific_handler, @unwind
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_endprologue
	movl	$0x5, %ebx
.Ljoined_begin:
	callq	work
	nop
.Ljoined_end:
	movl	$0x9, %ebx
.Ljoined_place:
	imull	$0x64, %eax, %eax
	addl	%ebx, %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	1
	.long	.Ljoined_begin@IMGREL
	.long	.Ljoined_end@IMGREL
	.long	joined_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
joined_finally:
	.seh_proc	joined_finally
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movq	%rdx, %rcx
	leaq	.Ljoined_place(%rip), %rdx
	callq	_local_unwind
	nop
	addq	$0x28, %rsp
	retq
	.seh_endproc

	.globl	alone
	.p2align	4
alone:
	.seh_proc	alone
	.seh_handler	__C_specific_handler, @unwind
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_endprologue
	movl	$0x5, %ebx
.Lalone_begin:
	callq	work
	nop
.Lalone_end:
	addq	$0x30, %rsp
	popq	%rbx
	retq
.Lalone_place:
	imull	$0x64, %eax, %eax
	leal	0x3e8(%rax,%rbx), %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	1
	.long	.Lalone_begin@IMGREL
	.long	.Lalone_end@IMGREL
	.long	alone_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
alone_finally:
	.seh_proc	alone_finally
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movq	%rdx, %rcx
	leaq	.Lalone_place(%rip), %rdx
	callq	_local_unwind
	nop
	addq	$0x28, %rsp
	retq
	.seh_endproc

	.globl	kept
	.p2align	4
kept:
	.seh_proc	kept
	.seh_handler	__C_specific_handler, @unwind
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_endprologue
	movl	%ecx, %ebx
.Lkept_begin:
	callq	work
	nop
.Lkept_end:
.Lkept_place:
	imull	$0x64, %eax, %eax
	addl	%ebx, %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	1
	.long	.Lkept_begin@IMGREL
	.long	.Lkept_end@IMGREL
	.long	kept_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
kept_finally:
	.seh_proc	kept_finally
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movq	%rdx, %rcx
	leaq	.Lkept_place(%rip), %rdx
	callq	_local_unwind
	nop
	addq	$0x28, %rsp
	retq
	.seh_endproc

	.globl	returned
	.p2align	4
returned:
	.seh_proc	returned
	.seh_handler	__C_specific_handler, @unwind
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lreturned_begin:
	callq	work
	nop
.Lreturned_end:
.Lreturned_place:
	addq	$0x28, %rsp
	retq
	.seh_handlerdata
	.long	1
	.long	.Lreturned_begin@IMGREL
	.long	.Lreturned_end@IMGREL
	.long	returned_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
returned_finally:
	.seh_proc	returned_finally
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movq	%rdx, %rcx
	leaq	.Lreturned_place(%rip), %rdx
	callq	_local_unwind
	nop
	addq	$0x28, %rsp
	retq
	.seh_endproc

	.globl	handled
	.p2align	4
handled:
	.seh_proc	handled
	.seh_handler	__C_specific_handler, @unwind, @except
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_endprologue
	movl	%edx, 0x28(%rsp)
	leal	0x28(%rdx), %ebx
.Lhandled_begin:
	callq	work
	nop
.Lhandled_end:
	addq	$0x30, %rsp
	popq	%rbx
	retq
.Lhandled_place:
	movzbl	%al, %eax
	imull	$0x64, %eax, %eax
	addl	%ebx, %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	2
	.long	.Lhandled_begin@IMGREL
	.long	.Lhandled_end@IMGREL
	.long	handled_finally@IMGREL
	.long	0
	.long	.Lhandled_begin@IMGREL
	.long	.Lhandled_end@IMGREL
	.long	1
	.long	.Lhandled_place@IMGREL
	.text
	.seh_endproc

	.p2align	4
handled_finally:
	.seh_proc	handled_finally
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	cmpl	$0x0, 0x28(%rdx)
	je	.Lhandled_finally_end
	movq	%rdx, %rcx
	leaq	.Lhandled_place(%rip), %rdx
	callq	_local_unwind
	nop
.Lhandled_finally_end:
	addq	$0x28, %rsp
	retq
	.seh_endproc
