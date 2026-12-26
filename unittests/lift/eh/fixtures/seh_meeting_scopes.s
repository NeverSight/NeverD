# The functions seh_meeting_scopes.c declares for this file. The C there shows
# what they do. A range ends one byte past the return address of its last call:
# the runtime finds the scopes of a caller by its return address. The next call
# stands at that address, and its own return address is outside.

	.text

	.globl	nested
	.p2align	4
nested:
	.seh_proc	nested
	.seh_handler	__C_specific_handler, @unwind, @except
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lnested_one:
	callq	one
.Lnested_two:
	callq	two
	callq	three
.Lnested_end:
	nop
	addq	$0x28, %rsp
	retq
.Lnested_inner:
	leaq	.Linner_handler(%rip), %rcx
	callq	note
.Lnested_inner_end:
	jmp	.Lnested_two
.Lnested_outer:
	leaq	.Louter_handler(%rip), %rcx
	callq	note
	jmp	.Lnested_end
	.seh_handlerdata
	.long	4
	.long	.Lnested_one@IMGREL
	.long	.Lnested_two@IMGREL+1
	.long	ask_inner@IMGREL
	.long	.Lnested_inner@IMGREL
	.long	.Lnested_one@IMGREL
	.long	.Lnested_two@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lnested_outer@IMGREL
	.long	.Lnested_two@IMGREL
	.long	.Lnested_end@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lnested_outer@IMGREL
	.long	.Lnested_inner@IMGREL
	.long	.Lnested_inner_end@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lnested_outer@IMGREL
	.text
	.seh_endproc

	.globl	side_by_side
	.p2align	4
side_by_side:
	.seh_proc	side_by_side
	.seh_handler	__C_specific_handler, @unwind, @except
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lside_one:
	callq	one
.Lside_two:
	callq	two
.Lside_three:
	callq	three
	nop
	addq	$0x28, %rsp
	retq
.Lside_inner:
	leaq	.Linner_handler(%rip), %rcx
	callq	note
	jmp	.Lside_two
.Lside_outer:
	leaq	.Louter_handler(%rip), %rcx
	callq	note
	jmp	.Lside_three
	.seh_handlerdata
	.long	2
	.long	.Lside_one@IMGREL
	.long	.Lside_two@IMGREL+1
	.long	ask_inner@IMGREL
	.long	.Lside_inner@IMGREL
	.long	.Lside_two@IMGREL
	.long	.Lside_three@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lside_outer@IMGREL
	.text
	.seh_endproc

	.globl	behind_the_scope
	.p2align	4
behind_the_scope:
	.seh_proc	behind_the_scope
	.seh_handler	__C_specific_handler, @unwind, @except
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lbehind_one:
	callq	one
.Lbehind_two:
	callq	two
	callq	three
	nop
	addq	$0x28, %rsp
	retq
.Lbehind_inner:
	leaq	.Linner_handler(%rip), %rcx
	callq	note
	jmp	.Lbehind_two
	.seh_handlerdata
	.long	1
	.long	.Lbehind_one@IMGREL
	.long	.Lbehind_two@IMGREL+1
	.long	ask_inner@IMGREL
	.long	.Lbehind_inner@IMGREL
	.text
	.seh_endproc

	.globl	with_finally
	.p2align	4
with_finally:
	.seh_proc	with_finally
	.seh_handler	__C_specific_handler, @unwind, @except
	subq	$0x28, %rsp
	.seh_stackalloc 40
	.seh_endprologue
.Lfinally_one:
	callq	one
.Lfinally_normal:
	xorl	%ecx, %ecx
	movq	%rsp, %rdx
	callq	ends
	callq	two
	callq	three
.Lfinally_end:
	nop
	addq	$0x28, %rsp
	retq
.Lfinally_outer:
	leaq	.Louter_handler(%rip), %rcx
	callq	note
	jmp	.Lfinally_end
	.seh_handlerdata
	.long	3
	.long	.Lfinally_one@IMGREL
	.long	.Lfinally_normal@IMGREL+1
	.long	ends@IMGREL
	.long	0
	.long	.Lfinally_one@IMGREL
	.long	.Lfinally_normal@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lfinally_outer@IMGREL
	.long	.Lfinally_normal@IMGREL
	.long	.Lfinally_end@IMGREL+1
	.long	ask_outer@IMGREL
	.long	.Lfinally_outer@IMGREL
	.text
	.seh_endproc

	.section	.rdata,"dr"
.Linner_handler:
	.asciz	"inner handler"
.Louter_handler:
	.asciz	"outer handler"
