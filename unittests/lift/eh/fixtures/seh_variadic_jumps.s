# Both jumps leave every unnamed word at its original position. Only five
# has arguments on the stack. Neither function creates a frame.

	.text
	.globl	five
	.p2align	4
five:
	movl	$5, %ecx
	jmp	collect

	.globl	one
	.p2align	4
one:
	movl	$1, %ecx
	jmp	collect
