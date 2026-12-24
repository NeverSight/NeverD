# _local_unwind as the C runtime of every x64 image holds it: an image linked
# with this file has the routine itself and imports the unwinder only.

	.text
	.globl	_local_unwind
	.p2align	4
_local_unwind:
	.seh_proc	_local_unwind
	movq	%rdx, 0x10(%rsp)
	movq	%rcx, 0x8(%rsp)
	subq	$0x28, %rsp
	.seh_stackalloc	0x28
	.seh_endprologue
	.byte	0x45, 0x33, 0xc9	# xorl %r9d, %r9d
	.byte	0x45, 0x33, 0xc0	# xorl %r8d, %r8d
	movq	0x38(%rsp), %rdx
	movq	0x30(%rsp), %rcx
	callq	RtlUnwind
	addq	$0x28, %rsp
	retq
	.seh_endproc
