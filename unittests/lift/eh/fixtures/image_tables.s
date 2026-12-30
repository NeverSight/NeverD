# The functions image_tables.c declares for this file. MSVC keeps the base of
# the image in one register and reaches each table at its distance from that
# base, with the index in the same operand or added before the base is.

	.text
	.globl	word_at
	.p2align	4
word_at:
	leaq	__ImageBase(%rip), %r9
	movl	%ecx, %eax
	andl	$15, %eax
	movl	Words@IMGREL(%r9,%rax,4), %eax
	retq

# The distances themselves are in memory. They name interior elements of
# two tables that the linker lays out independently.
	.section	.rdata,"dr"
	.p2align	2
.Lsource:
	.long	Words@IMGREL+20
	.globl	DestinationRVA
DestinationRVA:
.Ldestination:
	.long	Counts@IMGREL+20
	.globl	AlternateRVA
AlternateRVA:
	.long	Counts@IMGREL+36
	.text
	.globl	copy_at_distances
	.p2align	4
copy_at_distances:
	leaq	__ImageBase(%rip), %r9
	movl	.Lsource(%rip), %eax
	movl	(%r9,%rax), %edx
	movl	.Ldestination(%rip), %r8d
	movl	%edx, (%r9,%r8)
	retq

# The DWORD has both a scalar consumer and an address consumer.
	.globl	destination
	.p2align	4
destination:
	movl	.Ldestination(%rip), %eax
	movl	%eax, (%rcx)
	leaq	__ImageBase(%rip), %r9
	addq	%r9, %rax
	retq

# Select the slot first. The selected number still has a scalar reader.
	.globl	chosen_destination
	.p2align	4
chosen_destination:
	leaq	.Ldestination(%rip), %r8
	leaq	AlternateRVA(%rip), %rax
	testl	%ecx, %ecx
	cmovneq	%rax, %r8
	movl	(%r8), %eax
	movl	%eax, (%rdx)
	leaq	__ImageBase(%rip), %r9
	addq	%r9, %rax
	retq

# The distance is added to the index first, and the base last.
	.globl	count_more
	.p2align	4
count_more:
	leaq	__ImageBase(%rip), %r9
	movl	%ecx, %eax
	andl	$15, %eax
	leaq	Counts@IMGREL(,%rax,4), %rax
	addl	%edx, (%rax,%r9)
	movl	(%rax,%r9), %eax
	retq

# A table of bytes takes its index as it is.
	.globl	byte_at
	.p2align	4
byte_at:
	leaq	__ImageBase(%rip), %r9
	andl	$63, %ecx
	movzbl	Bytes@IMGREL(%r9,%rcx), %eax
	retq

	.globl	mix_wide
	.p2align	4
mix_wide:
	leaq	__ImageBase(%rip), %r9
	andl	$7, %ecx
	xorq	%rdx, Wide@IMGREL(%r9,%rcx,8)
	movq	Wide@IMGREL(%r9,%rcx,8), %rax
	retq

# The index doubled by an addition of its own.
	.globl	short_at
	.p2align	4
short_at:
	leaq	__ImageBase(%rip), %r9
	andl	$31, %ecx
	addq	%rcx, %rcx
	movzwl	Shorts@IMGREL(%r9,%rcx), %eax
	retq

# The register is set again on one path, and a loop joins the two settings
# twice: each join carries the other.
	.globl	sum_words
	.p2align	4
sum_words:
	leaq	__ImageBase(%rip), %r9
	xorl	%eax, %eax
	testl	%edx, %edx
	je	.Lsummed
.Lnext_word:
	testb	$1, %cl
	je	.Lheld
	leaq	__ImageBase(%rip), %r9
.Lheld:
	movl	%ecx, %r8d
	andl	$15, %r8d
	addl	Words@IMGREL(%r9,%r8,4), %eax
	incl	%ecx
	decl	%edx
	jne	.Lnext_word
.Lsummed:
	retq

# A switch through two tables at their distances from the base, as MSVC lays
# one out behind the function: a byte for each case and the address of each
# arm.
	.globl	arm_of
	.p2align	4
arm_of:
	cmpl	$7, %ecx
	ja	.Lno_arm
	movslq	%ecx, %rax
	leaq	__ImageBase(%rip), %rdx
	movzbl	.Lcase_arms@IMGREL(%rdx,%rax), %eax
	movl	.Larm_table@IMGREL(%rdx,%rax,4), %ecx
	addq	%rdx, %rcx
	jmpq	*%rcx
.Larm_ten:
	movl	$10, %eax
	retq
.Larm_twenty:
	movl	$20, %eax
	retq
.Larm_thirty:
	movl	$30, %eax
	retq
.Lno_arm:
	xorl	%eax, %eax
	retq
	.p2align	2
.Larm_table:
	.long	.Larm_ten@IMGREL, .Larm_twenty@IMGREL, .Larm_thirty@IMGREL
.Lcase_arms:
	.byte	0, 1, 2, 2, 1, 0, 1, 2
	.p2align	4

# A function with a handler. The register joins two settings ahead of the
# guarded read, and one word is read at its distance from the base alone.
	.globl	guarded_word
	.p2align	4
guarded_word:
	.seh_proc	guarded_word
	.seh_handler	__C_specific_handler, @except
	subq	$0x28, %rsp
	.seh_stackalloc	0x28
	.seh_endprologue
	movl	%edx, %r8d
	andl	$15, %r8d
	testb	$1, %dl
	je	.Leven
	leaq	__ImageBase(%rip), %r9
	jmp	.Ljoined
.Leven:
	leaq	__ImageBase(%rip), %r9
	xorl	$1, %r8d
.Ljoined:
	movl	Words@IMGREL(%r9,%r8,4), %eax
	addl	Words@IMGREL+8(%r9), %eax
.Lread:
	addl	(%rcx), %eax
.Lread_end:
	nop
.Lleave:
	addq	$0x28, %rsp
	retq
.Lfaulted:
	movl	$1000, %eax
	jmp	.Lleave
	.seh_handlerdata
	.long	1
	.long	.Lread@IMGREL, .Lread_end@IMGREL, 1, .Lfaulted@IMGREL
	.text
	.seh_endproc
