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

# The caller prepares the three register words in the preceding block.
	.globl	split_setup
	.p2align	4
split_setup:
	.seh_proc split_setup
	subq	$40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movl	$11, %edx
	movl	$13, %r8d
	movl	$17, %r9d
	jmp	.Lsetup
	.p2align	4
.Lsetup:
	movq	$19, 32(%rsp)
	xorl	%ecx, %ecx
	call	adjust
	addq	$40, %rsp
	retq
	.seh_endproc

# Here the wrapper itself spans two blocks.
	.globl	split_wrap
	.p2align	4
split_wrap:
	.seh_proc split_wrap
	subq	$40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movq	80(%rsp), %rax
	incq	%rax
	movq	%rax, 32(%rsp)
	movl	$4, %ecx
	jmp	.Lsend
	.p2align	4
.Lsend:
	call	collect
	addq	$7, %rax
	addq	$40, %rsp
	retq
	.seh_endproc

# Replace a byte without changing the other bits of the entry word.
	.globl	low_byte
	.p2align	4
low_byte:
	movb	$90, %dl
	movl	$3, %ecx
	jmp	collect

	.globl	next_byte
	.p2align	4
next_byte:
	movb	$90, %r8b
	movl	$5, %ecx
	jmp	collect

# The updated register reaches the jump from an earlier block. The two
# stack words still occupy their original positions.
	.globl	split_word
	.p2align	4
split_word:
	.seh_proc split_word
	.seh_endprologue
	movw	$0x125a, %r8w
	jmp	.Lcount
	.p2align	4
.Lcount:
	movl	$5, %ecx
	jmp	collect
	.seh_endproc

# Two distinct functions. The outer jump sets only the count. The
# inner jump changes one byte of the second unnamed word.
	.globl	outer_words
	.p2align	4
outer_words:
	.seh_proc outer_words
	.seh_endprologue
	movl	$5, %ecx
	jmp	inner_words
	.seh_endproc

	.globl	inner_words
	.p2align	4
inner_words:
	.seh_proc inner_words
	.seh_endprologue
	movb	$90, %r8b
	jmp	collect
	.seh_endproc

# Each side prepares the entire register suffix and both stack words.
# A later jump changes only R8B.
	.globl	branch_words
	.p2align	4
branch_words:
	.seh_proc branch_words
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	testl	%ecx, %ecx
	jz	.Lother
	movl	$2, %edx
	movabsq	$0x300000207, %r8
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	movq	$29, 40(%rsp)
	jmp	.Lboth
.Lother:
	movl	$13, %edx
	movabsq	$0x700000411, %r8
	movl	$19, %r9d
	movq	$23, 32(%rsp)
	movq	$31, 40(%rsp)
.Lboth:
	movl	$0, %ecx
	callq	outer_words
	addq	$56, %rsp
	retq
	.seh_endproc

# The last word is already present. One path overwrites it before the call.
	.globl	overwriting
	.p2align	4
overwriting:
	.seh_proc overwriting
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	movq	$31, 40(%rsp)
	testl	%ecx, %ecx
	jz	.Lfour
	movl	$5, %ecx
	movl	$2, %edx
	movabsq	$0x300000005, %r8
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	movq	$29, 40(%rsp)
	jmp	.Lsendwords
.Lfour:
	movl	$5, %ecx
	movl	$13, %edx
	movabsq	$0x700000007, %r8
	movl	$19, %r9d
	movq	$23, 32(%rsp)
.Lsendwords:
	callq	collect
	addq	$56, %rsp
	retq
	.seh_endproc

# The left call passes five words. The right call needs only four.
# Both reach exactly the same physical instruction.
	.globl	varying
	.p2align	4
varying:
	.seh_proc varying
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	testl	%ecx, %ecx
	jz	.Lshort
	movl	$5, %ecx
	movl	$2, %edx
	movabsq	$0x300000005, %r8
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	movq	$29, 40(%rsp)
	jmp	.Lsendvarying
.Lshort:
	movl	$4, %ecx
	movl	$13, %edx
	movabsq	$0x700000007, %r8
	movl	$19, %r9d
	movq	$23, 32(%rsp)
.Lsendvarying:
	callq	collect
	addq	$56, %rsp
	retq
	.seh_endproc

	.globl	joined_word
	.p2align	4
joined_word:
	.seh_proc joined_word
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	testl	%ecx, %ecx
	jz	.Lshort_common
	movl	$5, %ecx
	movl	$2, %edx
	movabsq	$0x300000005, %r8
	movq	$29, 40(%rsp)
	jmp	.Lsend_common
.Lshort_common:
	movl	$4, %ecx
	movl	$13, %edx
	movabsq	$0x700000007, %r8
.Lsend_common:
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	callq	collect
	addq	$56, %rsp
	retq
	.seh_endproc

# Only one edge replaces byte five of the last unnamed word. The other
# seven bytes on that edge and all eight on the bypass come from RDX.
	.globl	patch_word
	.p2align	4
patch_word:
	.seh_proc patch_word
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	movq	%rdx, 40(%rsp)
	testl	%ecx, %ecx
	jz	.Lpass_word
	movb	$0x2b, 45(%rsp)
.Lpass_word:
	movl	$5, %ecx
	movl	$2, %edx
	movl	$5, %r8d
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	callq	collect
	addq	$56, %rsp
	retq
	.seh_endproc

# Each edge initializes the last unnamed word. After the join DX
# replaces its middle two bytes, one on each side of the dword boundary.
	.globl	merge_patch
	.p2align	4
merge_patch:
	.seh_proc merge_patch
	subq	$56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	testl	%ecx, %ecx
	jz	.Lright_word
	movabsq	$0x123456781122331d, %rax
	movq	%rax, 40(%rsp)
	jmp	.Lpatch_both
.Lright_word:
	movabsq	$0x04556677ff00ee1f, %rax
	movq	%rax, 40(%rsp)
.Lpatch_both:
	movw	%dx, 43(%rsp)
	movl	$5, %ecx
	movl	$2, %edx
	movl	$5, %r8d
	movl	$11, %r9d
	movq	$17, 32(%rsp)
	callq	collect
	addq	$56, %rsp
	retq
	.seh_endproc
