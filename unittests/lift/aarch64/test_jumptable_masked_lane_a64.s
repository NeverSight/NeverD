// The bound comes from a compare of the masked 32-bit register; the index is
// the mask of the whole 64-bit register, computed again for the table read,
// as in libc++abi's readEncodedPointer.
	.text
	.globl	masked_lane_dispatch
	.p2align	2
	.type	masked_lane_dispatch,@function
masked_lane_dispatch:
	and	w8, w1, #0xf
	cmp	w8, #0xc
	b.hi	.Ldefault
	adrp	x9, .Ltable
	and	x8, x1, #0xf
	add	x9, x9, :lo12:.Ltable
	ldrsw	x8, [x9, x8, lsl #2]
	add	x8, x8, x9
	br	x8
.Lc0:
	mov	w0, #10
	ret
.Lc1:
	mov	w0, #11
	ret
.Lc2:
	mov	w0, #12
	ret
.Lc3:
	mov	w0, #13
	ret
.Lc4:
	mov	w0, #14
	ret
.Lc5:
	mov	w0, #15
	ret
.Lc6:
	mov	w0, #16
	ret
.Lc7:
	mov	w0, #17
	ret
.Lc8:
	mov	w0, #18
	ret
.Lc9:
	mov	w0, #19
	ret
.Lc10:
	mov	w0, #20
	ret
.Lc11:
	mov	w0, #21
	ret
.Lc12:
	mov	w0, #22
	ret
.Ldefault:
	mov	w0, wzr
	ret
	.size	masked_lane_dispatch, .-masked_lane_dispatch

	.section	.rodata
	.p2align	2
.Ltable:
	.word	.Lc0-.Ltable
	.word	.Lc1-.Ltable
	.word	.Lc2-.Ltable
	.word	.Lc3-.Ltable
	.word	.Lc4-.Ltable
	.word	.Lc5-.Ltable
	.word	.Lc6-.Ltable
	.word	.Lc7-.Ltable
	.word	.Lc8-.Ltable
	.word	.Lc9-.Ltable
	.word	.Lc10-.Ltable
	.word	.Lc11-.Ltable
	.word	.Lc12-.Ltable
// The words after the table are no entries: read as entries, they would
// name addresses far outside the code.
	.word	0x40000000
	.word	0x40000000
	.word	0x40000000

// The compare destination is reused after the guard. The table load uses
// a fresh mask in another register, not the overwritten compare result.
	.macro recompute_lane name, clobber, bits, saved
	.text
	.globl \name
	.p2align 2
	.type \name,@function
\name:
	.ifnb \saved
	mov w8, \saved
	and w9, w1, #0xff
	.else
	and w9, w8, #0xff
	.endif
	cmp w9, #2
	b.hi .Lout\@
	sub x9, x0, #4
	ldr \clobber, [x9]
	and x11, x8, #\bits
	adrp x12, .Ltable\@
	add x12, x12, :lo12:.Ltable\@
	ldrsw x9, [x12, x11, lsl #2]
	add x9, x9, x12
	br x9
.Lrestore_c0\@:
	mov w0, #3
	ret
.Lrestore_c1\@:
	mov w0, #6
	ret
.Lrestore_c2\@:
	mov w0, #9
	ret
.Lout\@:
	mov w0, wzr
	ret
	.size \name, .-\name
	.section .rodata
	.p2align 2
.Ltable\@:
	.word .Lrestore_c0\@-.Ltable\@
	.word .Lrestore_c1\@-.Ltable\@
	.word .Lrestore_c2\@-.Ltable\@
	.word 0x40000000
	.endm
	recompute_lane other_lane_dispatch, x10, 0xff
	recompute_lane changed_source_dispatch, x8, 0xff
	recompute_lane changed_mask_dispatch, x10, 0x1ff
	recompute_lane saved_source_dispatch, x10, 0xff, w1
	recompute_lane wrong_source_dispatch, x10, 0xff, w2
	recompute_lane changed_copy_dispatch, x8, 0xff, w1

// A selector assembled from flags across a join. The comparisons only name
// zero; the table must be sized from the exact value set at the load.
	.macro joined_flags name, extra, omit
	.text
	.globl \name
	.p2align 2
	.type \name,@function
\name:
	cmp w0, #0
	cset w8, ne
	cmp w1, #0
	cset w9, ne
	lsl w9, w9, #2
	cmp w2, #0
	cset w10, ne
	.if !\omit
	bfi w9, w10, #1, #1
	.endif
	orr w8, w9, w8
	cbz w3, .Luse\@
	.if \extra
	orr w8, w8, w4
	.else
	mov w8, wzr
	.endif
.Luse\@:
	adr x9, .Lflags_table\@
	ldrsw x10, [x9, x8, lsl #2]
	add x10, x9, x10
	br x10
.La\@:
	mov w0, #11
	ret
.Lb\@:
	mov w0, #22
	ret
	.size \name, .-\name

	.p2align 2
.Lflags_table\@:
	.rept 4
	.word .La\@-.Lflags_table\@
	.word .Lb\@-.Lflags_table\@
	.endr
	.word 0x40000000
	.endm
	joined_flags dense_flags_dispatch, 0, 0
	joined_flags wide_flags_dispatch, 1, 0
	joined_flags sparse_flags_dispatch, 0, 1
	.section	.note.GNU-stack,"",@progbits
