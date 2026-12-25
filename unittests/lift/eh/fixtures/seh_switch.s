# The function seh_switch.c declares for this file: its switch reads the index
# from memory a callee wrote, so nothing in the function bounds it any more,
# and jumps through MSVC's table of image-relative addresses.

	.text
	.globl	kept_index
	.p2align	4
kept_index:
	.seh_proc	kept_index
	.seh_handler	__C_specific_handler, @except
	pushq	%rbx
	.seh_pushreg	%rbx
	subq	$0x30, %rsp
	.seh_stackalloc	0x30
	.seh_endprologue
	movl	%edx, %ebx
	movl	%ecx, 0x20(%rsp)
	movl	$0, 0x24(%rsp)
	cmpl	$4, %ecx
	jbe	.Lknown
	movl	$-1, %eax
	jmp	.Lreturn
.Lknown:
	leaq	0x20(%rsp), %rcx
	callq	touch
	leaq	0x20(%rsp), %rcx
	callq	touch
.Lguarded:
	movslq	0x20(%rsp), %rax
	leaq	__ImageBase(%rip), %rdx
	movl	.Ltable@IMGREL(%rdx,%rax,4), %ecx
	addq	%rdx, %rcx
	jmpq	*%rcx
.Lcase0:
	movl	%ebx, %ecx
	callq	work
	jmp	.Lstore
.Lcase1:
	leal	1(%rbx), %ecx
	callq	work
	leal	(%rax,%rax,2), %eax
	jmp	.Lstore
.Lcase2:
	movl	$40, %eax
	jmp	.Lstore
.Lcase3:
	movl	%ebx, %ecx
	orl	$1, %ecx
	callq	work
	subl	$5, %eax
	jmp	.Lstore
.Lcase4:
	imull	$7, %ebx, %eax
.Lstore:
	movl	%eax, 0x24(%rsp)
	jmp	.Ldone
.Lguarded_end:
.Lfailed:
	movl	$-2, %eax
	subl	0x20(%rsp), %eax
	movl	%eax, 0x24(%rsp)
.Ldone:
	movl	0x24(%rsp), %eax
.Lreturn:
	addq	$0x30, %rsp
	popq	%rbx
	retq
	.p2align	2, 0xcc
.Ltable:
	.long	.Lcase0@IMGREL, .Lcase1@IMGREL, .Lcase2@IMGREL
	.long	.Lcase3@IMGREL, .Lcase4@IMGREL
	.seh_handlerdata
	.long	1
	.long	.Lguarded@IMGREL, .Lguarded_end@IMGREL, 1, .Lfailed@IMGREL
	.text
	.seh_endproc
