#include "bits/syscall.h.in"
.text
.globl _start
.type _start,@function
_start:
  .set noreorder
  addiu $sp, $sp, -32
  jal check
  nop
  move $a0, $v0
  li $v0, __NR_exit
  syscall
