# Each helper updates the caller's counter. The first need not set RAX.
	.text
	.globl	touch
	.p2align	4
touch:
	.seh_proc touch
	.seh_endprologue
	incl	(%rdx)
	testl	%ecx, %ecx
	jz	.Ldone
	movabsq	$0x300000700, %rax
.Ldone:
	retq
	.seh_endproc

	.globl	narrow
	.p2align	4
narrow:
	.seh_proc narrow
	subq	$40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	callq	touch
	movb	$13, %al
	addq	$40, %rsp
	retq
	.seh_endproc

	.globl	choose_word
	.p2align	4
choose_word:
	.seh_proc choose_word
	.seh_endprologue
	incl	(%rdx)
	movabsq	$0x300000700, %rax
	testl	%ecx, %ecx
	jz	.Lout
	movabsq	$0x500000b00, %rax
.Lout:
	retq
	.seh_endproc

	.globl	wide
	.p2align	4
wide:
	.seh_proc wide
	subq	$40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	callq	choose_word
	movb	$13, %al
	addq	$40, %rsp
	retq
	.seh_endproc
