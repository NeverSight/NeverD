//===- linux_kernel_address.S - x86 external address arithmetic -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
.section .modinfo,"a"
.asciz "vermagic=6.12.0-neverd", "name=guest_address", "depends="
.section .gnu.linkonce.this_module,"aw"
.quad 0

.type external_data,@object
.text
.global compute_address
.type compute_address,@function
compute_address:
#if defined(FORM_IMM)
  movabsq $external_data-1, %r11
  cmpq $-4097, %r11
  ja invalid
  cmpq $2, %rdi
  je indexed
  cmpq $3, %rdi
  je lower_bound
  testq %rdi, %rdi
  jnz read_byte
  movq %r11, %rax
  ret
read_byte:
  movzbl (%r11), %eax
  ret
indexed:
  movabsq $external_data-8, %r9
  movl $1, %ecx
  movq (%r9,%rcx,8), %rax
  ret
lower_bound:
  movabsq $external_data-4096, %rax
  ret
invalid:
  xorl %eax, %eax
#elif defined(FORM_LOAD)
  movabsq external_data-1, %rax
#elif defined(FORM_FAR)
  movabsq $external_data-4097, %rax
#else
  movq pointer(%rip), %rax
#endif
  ret
.size compute_address, .-compute_address

#if defined(FORM_DATA)
.section .rodata,"a"
pointer:
.quad external_data-1
#endif
