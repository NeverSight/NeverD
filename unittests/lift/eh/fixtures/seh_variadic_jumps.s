# The direct jumps leave every unnamed word at its original position.
# Only five takes stack arguments. Neither function creates a frame.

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

# Both paths meet at bridge, with different numbers of unnamed words.
	.globl	long_chain
	.p2align	4
long_chain:
	movl	$5, %ecx
	jmp	bridge

	.globl	bridge
	.p2align	4
bridge:
	movl	%ecx, %ecx
	jmp	collect

	.globl	short_chain
	.p2align	4
short_chain:
	movl	$1, %ecx
	jmp	bridge

# relay_words is itself called. Its direct caller passes fewer words
# than six does, and the target precedes the outer jump in the image.
	.globl	relay_words
	.p2align	4
relay_words:
	movl	%ecx, %ecx
	jmp	collect

	.globl	six
	.p2align	4
six:
	movl	$6, %ecx
	jmp	relay_words
