// Three leaf functions whose unwind recipes are equal, which the linker
// writes as one compact unwind row with the functions after them, and a
// dispatcher that tail-calls one of them through a table of their
// addresses.  The table names other functions, not labels of the
// dispatcher's own, although the coalesced row covers all of them.
.section __TEXT,__text,regular,pure_instructions
.p2align 2
_triple_plus_one:
  .cfi_startproc
  add w0, w0, w0, lsl #1
  add w0, w0, #1
  ret
  .cfi_endproc

.p2align 2
_flip_bits:
  .cfi_startproc
  eor w0, w0, #0xff
  ret
  .cfi_endproc

.p2align 2
_minus_seventy_seven:
  .cfi_startproc
  sub w0, w0, #77
  ret
  .cfi_endproc

.globl _dispatch
.p2align 2
_dispatch:
  .cfi_startproc
  adrp x9, _handlers@PAGE
  add x9, x9, _handlers@PAGEOFF
  ldr x2, [x9, w0, uxtw #3]
  mov x0, x1
  br x2
  .cfi_endproc

.globl _main
.p2align 2
_main:
  .cfi_startproc
  mov w0, #1
  mov w1, #5
  b _dispatch
  .cfi_endproc

.section __DATA,__data
.p2align 3
_handlers:
  .quad _triple_plus_one
  .quad _flip_bits
  .quad _minus_seventy_seven
