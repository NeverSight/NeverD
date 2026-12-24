# The two functions seh_split.c declares for this file.  split_scopes is laid
# out as profile-guided optimization places a function: the part it rarely
# runs stands apart, the unwind record of that part is chained to the
# function's, and the function's scope table holds the rows of both parts.

	.text
	.globl	split_scopes
	.p2align	4
split_scopes:
	movq	%r8, 0x18(%rsp)
	pushq	%rbx
.Lsplit_pushed:
	subq	$0x30, %rsp
.Lsplit_prologue_end:
	movl	%ecx, 0x20(%rsp)
	movq	%rdx, 0x28(%rsp)
	movq	%r8, %rbx
	testb	$1, %cl
	jne	.Lapart
.Lload:
	movq	0x28(%rsp), %rax
	movl	(%rax), %eax
	addl	%eax, 0x20(%rsp)
	imull	$31, (%rbx), %eax
	addl	$5, %eax
	movl	%eax, (%rbx)
	jmp	.Lload_done
.Lload_end:
.Lload_failed:
	movq	0x50(%rsp), %rcx
	imull	$31, (%rcx), %eax
	addl	$6, %eax
	movl	%eax, (%rcx)
	addl	$100, 0x20(%rsp)
.Lload_done:
	movl	0x20(%rsp), %eax
	addq	$0x30, %rsp
	popq	%rbx
	retq
.Lsplit_end:

	.section	.text$apart, "xr"
	.p2align	4
.Lapart_begin:
	nop
.Lapart:
	testb	$2, %cl
	movl	$2, %ecx
	movl	$9, %eax
	cmovnel	%eax, %ecx
.Lwork:
	callq	work
	addl	%eax, 0x20(%rsp)
	imull	$31, (%rbx), %eax
	incl	%eax
	movl	%eax, (%rbx)
.Lwork_end:
	imull	$31, %eax, %eax
	addl	$2, %eax
	movl	%eax, (%rbx)
	jmp	.Lload
.Lwork_failed:
	movq	0x50(%rsp), %rbx
	imull	$31, (%rbx), %eax
	addl	$4, %eax
	movl	%eax, (%rbx)
	addl	$50, 0x20(%rsp)
	jmp	.Lload
.Lapart_end:

	.section	.xdata, "dr"
	.p2align	2
.Lsplit_unwind:
	.byte	0x19, .Lsplit_prologue_end - split_scopes, 2, 0
	.byte	.Lsplit_prologue_end - split_scopes, 0x52
	.byte	.Lsplit_pushed - split_scopes, 0x30
	.long	__C_specific_handler@IMGREL
	.long	3
	.long	.Lload@IMGREL, .Lload_end@IMGREL, 1, .Lload_failed@IMGREL
	.long	.Lwork@IMGREL, .Lwork_end@IMGREL, split_scopes_fin_0@IMGREL, 0
	.long	.Lwork@IMGREL, .Lwork_end@IMGREL, 1, .Lwork_failed@IMGREL
.Lapart_unwind:
	.byte	0x21, 0, 0, 0
	.long	split_scopes@IMGREL, .Lsplit_end@IMGREL, .Lsplit_unwind@IMGREL
	.section	.pdata, "dr"
	.p2align	2
	.long	split_scopes@IMGREL, .Lsplit_end@IMGREL, .Lsplit_unwind@IMGREL
	.long	.Lapart_begin@IMGREL, .Lapart_end@IMGREL, .Lapart_unwind@IMGREL

	.text
	.p2align	4
split_scopes_fin_0:
	.seh_proc	split_scopes_fin_0
	pushq	%rbp
	.seh_pushreg	%rbp
	subq	$0x20, %rsp
	.seh_stackalloc	0x20
	.seh_endprologue
	movq	%rdx, %rbp
	movzbl	%cl, %eax
	movq	0x50(%rbp), %rdx
	imull	$31, (%rdx), %ecx
	leal	2(%rcx,%rax), %eax
	movl	%eax, (%rdx)
	addq	$0x20, %rsp
	popq	%rbp
	retq
	int3
	.seh_endproc

	.globl	checked_value
	.p2align	4
checked_value:
	.seh_proc	checked_value
	.seh_handler	__C_specific_handler, @except
	subq	$0x28, %rsp
	.seh_stackalloc	0x28
	.seh_endprologue
.Lchecked:
	movl	(%rcx), %eax
	testl	%eax, %eax
	jns	.Lchecked_done
	movl	$5, %ecx
	int	$0x29
.Lchecked_done:
	jmp	.Lchecked_return
.Lchecked_end:
.Lchecked_failed:
	xorl	%eax, %eax
.Lchecked_return:
	addq	$0x28, %rsp
	retq
	.seh_handlerdata
	.long	1
	.long	.Lchecked@IMGREL, .Lchecked_end@IMGREL, checked_value_filt_0@IMGREL
	.long	.Lchecked_failed@IMGREL
	.text
	.seh_endproc

	.p2align	4
checked_value_filt_0:
	.seh_proc	checked_value_filt_0
	pushq	%rbp
	.seh_pushreg	%rbp
	subq	$0x20, %rsp
	.seh_stackalloc	0x20
	.seh_endprologue
	movq	%rdx, %rbp
	callq	stop
	int3
	.seh_endproc
