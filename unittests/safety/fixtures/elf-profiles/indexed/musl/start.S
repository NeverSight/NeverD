#include "bits/syscall.h.in"
.text
.globl _start
.type _start,@function
_start:
#if defined(__riscv)
  call check
  li a7, __NR_exit
  ecall
#elif defined(__powerpc__)
  stwu 1, -32(1)
  bl check
  li 0, __NR_exit
  sc
#else
  .set noreorder
  addiu $sp, $sp, -32
  jal check
  nop
  move $a0, $v0
  li $v0, __NR_exit
  syscall
#endif
