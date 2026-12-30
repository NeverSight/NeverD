//===- linux_kernel_thunks.S - Register transfers in a guest module ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
.section .modinfo,"a"
.asciz "vermagic=6.12.0-neverd", "name=guest_thunks", "depends="
.section .gnu.linkonce.this_module,"aw"
.quad 0
.data
total: .quad 0
.text
.type add_one,@function
add_one:
  // Every transfer must preserve the carry supplied by its caller.
  adcq $0, total(%rip)
  ret
.size add_one, .-add_one

.macro through reg
  leaq add_one(%rip), %\reg
  stc
  call __x86_indirect_thunk_\reg
  xorq %\reg, %\reg
.endm

.globl call_registers
.type call_registers,@function
call_registers:
  pushq %rbp
  pushq %rbx
  pushq %r12
  pushq %r13
  pushq %r14
  pushq %r15
  subq $8, %rsp
  .irp name,rax,rcx,rdx,rbx,rbp,rsi,rdi,r8,r9,r10,r11,r12,r13,r14,r15
  through \name
  .endr
  addq $8, %rsp
  popq %r15
  popq %r14
  popq %r13
  popq %r12
  popq %rbx
  popq %rbp
  leaq read_total(%rip), %r11
  jmp __x86_indirect_thunk_r11
.size call_registers, .-call_registers

.type read_total,@function
read_total:
  movq total(%rip), %rax
  ret
.size read_total, .-read_total

.globl unknown_register
.type unknown_register,@function
unknown_register:
  jmp __x86_indirect_thunk_r16
.size unknown_register, .-unknown_register

.globl next_cpu_counter
.type next_cpu_counter,@function
next_cpu_counter:
  movq %gs:8, %rax
  addq $1, %rax
  movq %rax, %gs:8
  ret
.size next_cpu_counter, .-next_cpu_counter

.section .note.GNU-stack,"",@progbits
