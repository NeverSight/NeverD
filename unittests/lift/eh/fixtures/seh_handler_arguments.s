# The functions seh_handler_arguments.c declares for this file. The C there
# shows what they do. Each handler copies the frame it gets in RDX to RBP and
# finds the arguments above that frame.

	.text

	.globl	read_by_finally
	.p2align	4
read_by_finally:
	.seh_proc	read_by_finally
	.seh_handler	__C_specific_handler, @unwind
	movl	%edx, 0x10(%rsp)
	subq	$0x38, %rsp
	.seh_stackalloc 56
	.seh_endprologue
.Lread_begin:
	callq	risky
	addl	0x68(%rsp), %eax
.Lread_end:
	addl	0x48(%rsp), %eax
	addq	$0x38, %rsp
	retq
	.seh_handlerdata
	.long	1
	.long	.Lread_begin@IMGREL
	.long	.Lread_end@IMGREL
	.long	read_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
read_finally:
	.seh_proc	read_finally
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	testb	%cl, %cl
	je	.Lread_normal
	movl	0x60(%rbp), %ecx
	callq	note
	nop
.Lread_normal:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.globl	beyond_the_others
	.p2align	4
beyond_the_others:
	.seh_proc	beyond_the_others
	.seh_handler	__C_specific_handler, @unwind
	movl	%edx, 0x10(%rsp)
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lbeyond_begin:
	callq	risky
	nop
.Lbeyond_end:
	addl	0x38(%rsp), %eax
	addq	$0x28, %rsp
	retq
	.seh_handlerdata
	.long	1
	.long	.Lbeyond_begin@IMGREL
	.long	.Lbeyond_end@IMGREL
	.long	beyond_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
beyond_finally:
	.seh_proc	beyond_finally
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	0x38(%rsp), %rbp
	testb	%cl, %cl
	je	.Lbeyond_normal
	movl	0x68(%rbp), %ecx
	callq	note
	nop
.Lbeyond_normal:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.globl	told_to_finally
	.p2align	4
told_to_finally:
	.seh_proc	told_to_finally
	.seh_handler	__C_specific_handler, @unwind
	movl	%r9d, 0x20(%rsp)
	movl	%r8d, 0x18(%rsp)
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movl	%edx, 0x50(%rsp)
.Ltold_begin:
	callq	risky
	movl	%eax, %ebx
	movl	0x40(%rsp), %eax
	movl	%eax, 0x50(%rsp)
	movl	0x48(%rsp), %ecx
	callq	risky
	nop
.Ltold_end:
	addl	%ebx, %eax
	addq	$0x20, %rsp
	popq	%rbx
	retq
	.seh_handlerdata
	.long	1
	.long	.Ltold_begin@IMGREL
	.long	.Ltold_end@IMGREL
	.long	told_finally@IMGREL
	.long	0
	.text
	.seh_endproc

	.p2align	4
told_finally:
	.seh_proc	told_finally
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	testb	%cl, %cl
	je	.Ltold_normal
	movl	0x50(%rbp), %ecx
	callq	note
	nop
.Ltold_normal:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.globl	changed_by_finally
	.p2align	4
changed_by_finally:
	.seh_proc	changed_by_finally
	.seh_handler	__C_specific_handler, @unwind, @except
	movl	%r9d, 0x20(%rsp)
	movl	%edx, 0x10(%rsp)
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lchanged_begin:
	callq	risky
	movl	%eax, 0x50(%rsp)
.Lchanged_end:
	jmp	.Lchanged_after
.Lchanged_after:
	movl	0x50(%rsp), %eax
	imull	0x48(%rsp), %eax
	addq	$0x28, %rsp
	retq
	.seh_handlerdata
	.long	2
	.long	.Lchanged_begin@IMGREL
	.long	.Lchanged_end@IMGREL
	.long	changed_finally@IMGREL
	.long	0
	.long	.Lchanged_begin@IMGREL
	.long	.Lchanged_end@IMGREL
	.long	1
	.long	.Lchanged_after@IMGREL
	.text
	.seh_endproc

	.p2align	4
changed_finally:
	.seh_proc	changed_finally
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	testb	%cl, %cl
	je	.Lchanged_normal
	movl	0x38(%rbp), %eax
	addl	%eax, 0x50(%rbp)
.Lchanged_normal:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.globl	changed_by_filter
	.p2align	4
changed_by_filter:
	.seh_proc	changed_by_filter
	.seh_handler	__C_specific_handler, @unwind, @except
	subq	$0x38, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	movl	$0, 0x20(%rsp)
	jmp	.Lfiltered_test
.Lfiltered_loop:
.Lfiltered_begin:
	movl	0x60(%rsp), %ecx
	callq	risky
	addl	%eax, 0x20(%rsp)
.Lfiltered_end:
	jmp	.Lfiltered_test
.Lfiltered_handler:
	movl	0x68(%rsp), %eax
	addl	%eax, 0x20(%rsp)
.Lfiltered_test:
	movl	0x60(%rsp), %eax
	leal	-1(%rax), %ecx
	movl	%ecx, 0x60(%rsp)
	testl	%eax, %eax
	jg	.Lfiltered_loop
	movl	0x20(%rsp), %eax
	addq	$0x38, %rsp
	retq
	.seh_handlerdata
	.long	1
	.long	.Lfiltered_begin@IMGREL
	.long	.Lfiltered_end@IMGREL
	.long	changed_filter@IMGREL
	.long	.Lfiltered_handler@IMGREL
	.text
	.seh_endproc

	.p2align	4
changed_filter:
	.seh_proc	changed_filter
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movq	(%rcx), %rax
	movl	(%rax), %eax
	cmpl	0x70(%rbp), %eax
	jne	.Lfilter_passes
	addl	$0x64, 0x68(%rbp)
	movl	$1, %eax
	jmp	.Lfilter_done
.Lfilter_passes:
	xorl	%eax, %eax
.Lfilter_done:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.globl	changed_in_a_nested_try
	.p2align	4
changed_in_a_nested_try:
	.seh_proc	changed_in_a_nested_try
	.seh_handler	__C_specific_handler, @unwind, @except
	movl	%edx, 0x10(%rsp)
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lnested_begin:
	callq	risky
	nop
.Lnested_end:
	jmp	.Lnested_after
.Lnested_after:
	movl	0x50(%rsp), %eax
	addq	$0x28, %rsp
	retq
	.seh_handlerdata
	.long	2
	.long	.Lnested_begin@IMGREL
	.long	.Lnested_end@IMGREL
	.long	nested_finally@IMGREL
	.long	0
	.long	.Lnested_begin@IMGREL
	.long	.Lnested_end@IMGREL
	.long	1
	.long	.Lnested_after@IMGREL
	.text
	.seh_endproc

	.p2align	4
nested_finally:
	.seh_proc	nested_finally
	.seh_handler	__C_specific_handler, @unwind, @except
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	testb	%cl, %cl
	je	.Linner_after
.Linner_begin:
	movl	0x50(%rbp), %ecx
	callq	risky
	nop
.Linner_end:
	jmp	.Linner_after
.Linner_handler:
	movl	0x38(%rbp), %eax
	addl	%eax, 0x50(%rbp)
.Linner_after:
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_handlerdata
	.long	1
	.long	.Linner_begin@IMGREL
	.long	.Linner_end@IMGREL
	.long	1
	.long	.Linner_handler@IMGREL
	.text
	.seh_endproc
