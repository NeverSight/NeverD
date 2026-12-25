# The two functions seh_local_unwinds.c declares for this file, as MSVC
# compiles the C the source shows with /O2: each `goto` out of a `__finally`
# is a call of _local_unwind with the frame the function saved.

	.text

	.globl	leave_enclosing
	.p2align	4
leave_enclosing:
	.seh_proc	leave_enclosing
	.seh_handler	__C_specific_handler, @unwind
	movq	%rbx, 0x8(%rsp)
	movq	%r8, 0x18(%rsp)
	movl	%edx, 0x10(%rsp)
	pushq	%rdi
	.seh_pushreg %rdi
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_savereg %rbx, 64
	.seh_endprologue
	movq	%rsp, 0x28(%rsp)
	movq	%r8, %rbx
	movl	%edx, %edi
	movl	$0x1, 0x20(%rsp)
.Lleave_enclosing_25:
	imull	$0x1f, (%r8), %eax
	incl	%eax
	movl	%eax, (%r8)
	cmpl	$0x1, %ecx
	jne	.Lleave_enclosing_42
	leaq	.Lleave_enclosing_d3(%rip), %rdx
	movq	%rsp, %rcx
	callq	_local_unwind
.Lleave_enclosing_42:
	cmpl	$0x2, %ecx
	jne	.Lleave_enclosing_59
	movl	$0x9, %ecx
	callq	work
	incl	%eax
	movl	%eax, 0x20(%rsp)
	movl	(%rbx), %eax
.Lleave_enclosing_59:
	imull	$0x1f, %eax, %eax
	addl	$0x2, %eax
	movl	%eax, (%rbx)
.Lleave_enclosing_61:
	imull	$0x1f, %eax, %eax
	addl	$0x3, %eax
	movl	%eax, (%rbx)
	cmpl	$0x1, %edi
	jne	.Lleave_enclosing_7f
	leaq	.Lleave_enclosing_f4(%rip), %rdx
	movq	0x28(%rsp), %rcx
	callq	_local_unwind
.Lleave_enclosing_7f:
	cmpl	$0x2, %edi
	je	.Lleave_enclosing_aa
	cmpl	$0x3, %edi
	jne	.Lleave_enclosing_9a
	leaq	.Lleave_enclosing_115(%rip), %rdx
	movq	0x28(%rsp), %rcx
	callq	_local_unwind
.Lleave_enclosing_9a:
	imull	$0x1f, %eax, %eax
	addl	$0x5, %eax
	movl	%eax, (%rbx)
	imull	$0x1f, %eax, %ecx
	addl	$0x6, %ecx
	movl	%ecx, (%rbx)
.Lleave_enclosing_aa:
	movq	0x50(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0x7, %eax
	movl	%eax, (%rcx)
.Lleave_enclosing_b7:
	imull	$0x3c1, %eax, %eax
	addl	$0x102, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	movq	0x40(%rsp), %rbx
	addq	$0x30, %rsp
	popq	%rdi
	retq
.Lleave_enclosing_d3:
	movq	0x50(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0xd, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0xbb8, %eax
	movq	0x40(%rsp), %rbx
	addq	$0x30, %rsp
	popq	%rdi
	retq
.Lleave_enclosing_f4:
	movq	0x50(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0xb, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0x3e8, %eax
	movq	0x40(%rsp), %rbx
	addq	$0x30, %rsp
	popq	%rdi
	retq
.Lleave_enclosing_115:
	movq	0x50(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0xc, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0x7d0, %eax
	movq	0x40(%rsp), %rbx
	addq	$0x30, %rsp
	popq	%rdi
	retq
	.seh_handlerdata
	.long	2
	.long	.Lleave_enclosing_25@IMGREL, .Lleave_enclosing_61@IMGREL, leave_enclosing_fin_0@IMGREL, 0
	.long	.Lleave_enclosing_25@IMGREL, .Lleave_enclosing_b7@IMGREL, leave_enclosing_fin_1@IMGREL, 0
	.text
	.seh_endproc

	.p2align	4
leave_enclosing_fin_0:
	.seh_proc	leave_enclosing_fin_0
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movzbl	%cl, %eax
	xorl	%ecx, %ecx
	testl	%eax, %eax
	setne	%cl
	movq	0x50(%rbp), %rdx
	imull	$0x1f, (%rdx), %r8d
	addl	$0x3, %r8d
	addl	%ecx, %r8d
	movl	%r8d, (%rdx)
	movl	0x48(%rbp), %eax
	cmpl	$0x1, %eax
	jne	.Lleave_enclosing_fin_0_3e
	leaq	.Lleave_enclosing_f4(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_enclosing_fin_0_3e:
	cmpl	$0x2, %eax
	jne	.Lleave_enclosing_fin_0_54
	leaq	.Lleave_enclosing_aa(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_enclosing_fin_0_54:
	cmpl	$0x3, %eax
	jne	.Lleave_enclosing_fin_0_6a
	leaq	.Lleave_enclosing_115(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_enclosing_fin_0_6a:
	imull	$0x1f, %r8d, %eax
	addl	$0x5, %eax
	movl	%eax, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc

	.p2align	4
leave_enclosing_fin_1:
	.seh_proc	leave_enclosing_fin_1
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movzbl	%cl, %eax
	xorl	%ecx, %ecx
	testl	%eax, %eax
	setne	%cl
	movq	0x50(%rbp), %rdx
	imull	$0x1f, (%rdx), %eax
	addl	$0x8, %ecx
	addl	%eax, %ecx
	movl	%ecx, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc

	.globl	leave_nested
	.p2align	4
leave_nested:
	.seh_proc	leave_nested
	.seh_handler	__C_specific_handler, @unwind
	movq	%r9, 0x20(%rsp)
	movl	%r8d, 0x18(%rsp)
	movl	%edx, 0x10(%rsp)
	pushq	%rbx
	.seh_pushreg %rbx
	pushq	%rsi
	.seh_pushreg %rsi
	pushq	%rdi
	.seh_pushreg %rdi
	subq	$0x30, %rsp
	.seh_stackalloc 48
	.seh_endprologue
	movq	%rsp, 0x28(%rsp)
	movq	%r9, %rbx
	movl	%r8d, %esi
	movl	%edx, %edi
	movl	$0x1, %r9d
	movl	%r9d, 0x20(%rsp)
.Lleave_nested_2d:
	imull	$0x1f, (%rbx), %eax
	addl	$0x14, %eax
	movl	%eax, (%rbx)
	cmpl	%r9d, %ecx
	jne	.Lleave_nested_49
	leaq	.Lleave_nested_e7(%rip), %rdx
	movq	%rsp, %rcx
	callq	_local_unwind
.Lleave_nested_49:
	cmpl	$0x2, %ecx
	jne	.Lleave_nested_63
	movl	$0x9, %ecx
	callq	work
	leal	0x1(%rax), %r9d
	movl	%r9d, 0x20(%rsp)
	movl	(%rbx), %eax
.Lleave_nested_63:
	imull	$0x1f, %eax, %eax
	addl	$0x15, %eax
	movl	%eax, (%rbx)
.Lleave_nested_6b:
	imull	$0x1f, %eax, %eax
	addl	$0x16, %eax
	movl	%eax, (%rbx)
.Lleave_nested_73:
	imull	$0x1f, %eax, %eax
	addl	$0x18, %eax
	movl	%eax, (%rbx)
	cmpl	$0x1, %edi
	jne	.Lleave_nested_91
	leaq	.Lleave_nested_123(%rip), %rdx
	movq	0x28(%rsp), %rcx
	callq	_local_unwind
.Lleave_nested_91:
	cmpl	$0x2, %edi
	jne	.Lleave_nested_a7
	leaq	.Lleave_nested_142(%rip), %rdx
	movq	0x28(%rsp), %rcx
	callq	_local_unwind
.Lleave_nested_a7:
	imull	$0x1f, %eax, %eax
	addl	$0x19, %eax
	movl	%eax, (%rbx)
.Lleave_nested_af:
	imull	$0x1f, %eax, %eax
	addl	$0x1a, %eax
	movl	%eax, (%rbx)
	cmpl	$0x1, %esi
	je	.Lleave_nested_123
	cmpl	$0x2, %esi
	je	.Lleave_nested_105
	imull	$0x1f, %eax, %ecx
	addl	$0x1c, %ecx
	movl	%ecx, (%rbx)
	cmpl	$0x3, %edi
	je	.Lleave_nested_105
	imull	$0x3c1, %ecx, %ecx
	addl	$0x3a1, %ecx
	movl	%ecx, (%rbx)
	movl	%r9d, %eax
	addq	$0x30, %rsp
	popq	%rdi
	popq	%rsi
	popq	%rbx
	retq
.Lleave_nested_e7:
	movq	0x68(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0x22, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0xbb8, %eax
	addq	$0x30, %rsp
	popq	%rdi
	popq	%rsi
	popq	%rbx
	retq
.Lleave_nested_105:
	movq	0x68(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0x21, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0xfa0, %eax
	addq	$0x30, %rsp
	popq	%rdi
	popq	%rsi
	popq	%rbx
	retq
.Lleave_nested_123:
	movq	0x68(%rsp), %rcx
	movl	(%rcx), %eax
	incl	%eax
	imull	$0x1f, %eax, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0x3e8, %eax
	addq	$0x30, %rsp
	popq	%rdi
	popq	%rsi
	popq	%rbx
	retq
.Lleave_nested_142:
	movq	0x68(%rsp), %rcx
	imull	$0x1f, (%rcx), %eax
	addl	$0x20, %eax
	movl	%eax, (%rcx)
	movl	0x20(%rsp), %eax
	addl	$0x7d0, %eax
	addq	$0x30, %rsp
	popq	%rdi
	popq	%rsi
	popq	%rbx
	retq
	.seh_handlerdata
	.long	2
	.long	.Lleave_nested_2d@IMGREL, .Lleave_nested_6b@IMGREL, leave_nested_fin_2@IMGREL, 0
	.long	.Lleave_nested_73@IMGREL, .Lleave_nested_af@IMGREL, leave_nested_fin_0@IMGREL, 0
	.text
	.seh_endproc

	.p2align	4
leave_nested_fin_0:
	.seh_proc	leave_nested_fin_0
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movzbl	%cl, %eax
	xorl	%ecx, %ecx
	testl	%eax, %eax
	setne	%cl
	movq	0x68(%rbp), %rdx
	imull	$0x1f, (%rdx), %r8d
	addl	$0x1a, %r8d
	addl	%ecx, %r8d
	movl	%r8d, (%rdx)
	movl	0x60(%rbp), %eax
	cmpl	$0x1, %eax
	jne	.Lleave_nested_fin_0_3e
	leaq	.Lleave_nested_123(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_0_3e:
	cmpl	$0x2, %eax
	jne	.Lleave_nested_fin_0_54
	leaq	.Lleave_nested_105(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_0_54:
	imull	$0x1f, %r8d, %eax
	addl	$0x1c, %eax
	movl	%eax, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc

	.p2align	4
leave_nested_fin_1:
	.seh_proc	leave_nested_fin_1
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movq	0x38(%rbp), %rbp
	movzbl	%cl, %eax
	xorl	%ecx, %ecx
	testl	%eax, %eax
	setne	%cl
	movq	0x68(%rbp), %rdx
	imull	$0x1f, (%rdx), %r8d
	addl	$0x1a, %r8d
	addl	%ecx, %r8d
	movl	%r8d, (%rdx)
	movl	0x60(%rbp), %eax
	cmpl	$0x1, %eax
	jne	.Lleave_nested_fin_1_42
	leaq	.Lleave_nested_123(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_1_42:
	cmpl	$0x2, %eax
	jne	.Lleave_nested_fin_1_58
	leaq	.Lleave_nested_105(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_1_58:
	imull	$0x1f, %r8d, %eax
	addl	$0x1c, %eax
	movl	%eax, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc

	.p2align	4
leave_nested_fin_2:
	.seh_proc	leave_nested_fin_2
	.seh_handler	__C_specific_handler, @unwind
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movq	%rbp, 0x38(%rsp)
	movzbl	%cl, %eax
	xorl	%ecx, %ecx
	testl	%eax, %eax
	setne	%cl
	movq	0x68(%rbp), %rdx
	imull	$0x1f, (%rdx), %r8d
	addl	$0x16, %r8d
	addl	%ecx, %r8d
	movl	%r8d, (%rdx)
.Lleave_nested_fin_2_2a:
	imull	$0x1f, %r8d, %eax
	addl	$0x18, %eax
	movl	%eax, (%rdx)
	movl	0x58(%rbp), %ecx
	cmpl	$0x1, %ecx
	jne	.Lleave_nested_fin_2_4c
	leaq	.Lleave_nested_123(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_2_4c:
	cmpl	$0x2, %ecx
	jne	.Lleave_nested_fin_2_62
	leaq	.Lleave_nested_142(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_2_62:
	imull	$0x1f, %eax, %eax
	addl	$0x19, %eax
	movl	%eax, (%rdx)
.Lleave_nested_fin_2_6a:
	imull	$0x1f, %eax, %r8d
	addl	$0x1a, %r8d
	movl	%r8d, (%rdx)
	movl	0x60(%rbp), %eax
	cmpl	$0x1, %eax
	jne	.Lleave_nested_fin_2_8e
	leaq	.Lleave_nested_123(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_2_8e:
	cmpl	$0x2, %eax
	jne	.Lleave_nested_fin_2_a4
	leaq	.Lleave_nested_105(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_2_a4:
	imull	$0x1f, %r8d, %eax
	addl	$0x1c, %eax
	movl	%eax, (%rdx)
	cmpl	$0x3, %ecx
	jne	.Lleave_nested_fin_2_c3
	leaq	.Lleave_nested_105(%rip), %rdx
	movq	0x28(%rbp), %rcx
	callq	_local_unwind
	nop
.Lleave_nested_fin_2_c3:
	imull	$0x1f, %eax, %eax
	addl	$0x1d, %eax
	movl	%eax, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_handlerdata
	.long	1
	.long	.Lleave_nested_fin_2_2a@IMGREL, .Lleave_nested_fin_2_6a@IMGREL, leave_nested_fin_1@IMGREL, 0
	.text
	.seh_endproc
