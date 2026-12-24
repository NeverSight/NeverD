# The function seh_x87.c declares for this file.

	.text
	.globl	x87_scopes
	.p2align	4
x87_scopes:
	.seh_proc	x87_scopes
	.seh_handler	__C_specific_handler, @unwind, @except
	movq	%rdx, 0x10(%rsp)
	pushq	%rbx
	.seh_pushreg	%rbx
	subq	$0x30, %rsp
	.seh_stackalloc	0x30
	.seh_endprologue
	movq	%rsp, 0x28(%rsp)
	movq	%rdx, %rbx
	movl	$100, 0x20(%rsp)
	fld1
	fadd	%st(0), %st
	fstpl	(%rbx)
.Lguarded:
	cmpl	$2, %ecx
	jne	.Lcall
	leaq	.Lafter(%rip), %rdx
	movq	0x28(%rsp), %rcx
	callq	_local_unwind
	nop
.Lcall:
	callq	work
	movl	%eax, 0x20(%rsp)
.Lguarded_end:
	fldl	(%rbx)
	fld1
	faddp	%st, %st(1)
	fstpl	(%rbx)
.Lnormal_end:
	jmp	.Lafter
.Lfailed:
	movq	0x48(%rsp), %rbx
	fldl	(%rbx)
	fmull	(%rbx)
	fstpl	(%rbx)
	movl	$200, 0x20(%rsp)
.Lafter:
	movq	0x48(%rsp), %rbx
	fldl	(%rbx)
	faddl	(%rbx)
	fstpl	(%rbx)
	movl	0x20(%rsp), %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	2
	.long	.Lguarded@IMGREL, .Lguarded_end@IMGREL, x87_scopes_fin_0@IMGREL, 0
	.long	.Lguarded@IMGREL, .Lnormal_end@IMGREL, 1, .Lfailed@IMGREL
	.text
	.seh_endproc

	.p2align	4
x87_scopes_fin_0:
	.seh_proc	x87_scopes_fin_0
	pushq	%rbp
	.seh_pushreg	%rbp
	subq	$0x20, %rsp
	.seh_stackalloc	0x20
	.seh_endprologue
	movq	%rdx, %rbp
	movq	0x48(%rbp), %rax
	fldl	(%rax)
	fld1
	faddp	%st, %st(1)
	fstpl	(%rax)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc
