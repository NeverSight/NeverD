// The mask selects the final label for the one out-of-range program byte.
// The byte load must use the bit-test counter, within the immutable object.
.macro dispatch name, index, limit, mask, data=program, address=indexed, replace=0
.text
.p2align 2
.globl \name
.type \name, %function
\name:
  adrp x12, \data
  add x12, x12, :lo12:\data
  mov x13, #\mask
  adrp x14, \name\()_labels
  add x14, x14, :lo12:\name\()_labels
  mov w15, #4
  cmp x0, #\limit
  b.hs .Ldefault\@
  // Vary the position of the address add relative to the bit test.
.ifc \address,first
  add x5, x12, \index
.endif
.if \replace
  mov x0, x1
.endif
  lsr x3, x13, x0
.ifc \address,later
  add x5, x12, \index
.endif
.ifc \address,indexed
  ldrb w4, [x12, \index]
.else
  ldrb w4, [x5]
.endif
  tst x3, #1
  csel x3, x4, x15, eq
  ldr x3, [x14, x3, lsl #3]
  br x3
.Lzero\@:
  mov w0, #10
  ret
.Lone\@:
  mov w0, #11
  ret
.Ltwo\@:
  mov w0, #12
  ret
.Lthree\@:
  mov w0, #13
  ret
.Lfour\@:
  mov w0, #14
  ret
.Ldefault\@:
  mov w0, #-1
  ret
.size \name, .-\name

.section .data.rel.ro,"aw",%progbits
.p2align 3
.type \name\()_labels, %object
\name\()_labels:
  .xword .Lzero\@, .Lone\@, .Ltwo\@, .Lthree\@, .Lfour\@
.size \name\()_labels, .-\name\()_labels
.endm

dispatch byte_clamp, x0, 8, 4
dispatch unrelated_counter, x1, 8, 4
dispatch overrun_counter, x0, 9, 4
dispatch wrong_mask, x0, 8, 8
dispatch writable_bytes, x0, 8, 4, mutable_program
dispatch narrowed_counter, "w0, uxtw", 8, 4
dispatch first_add, x0, 8, 4, program, first
dispatch later_add, x0, 8, 4, program, later
dispatch first_unrelated, x1, 8, 4, program, first
dispatch first_overrun, x0, 9, 4, program, first
dispatch replaced_counter, x0, 8, 4, program, first, 1
dispatch first_writable, x0, 8, 4, mutable_program, first
dispatch later_writable, x0, 8, 4, mutable_program, later

.section .rodata,"a",%progbits
.type program, %object
program:
  .byte 0, 2, 9, 3, 1, 0, 3, 1
.size program, .-program

.data
.type mutable_program, %object
mutable_program:
  .byte 0, 2, 9, 3, 1, 0, 3, 1
.size mutable_program, .-mutable_program
