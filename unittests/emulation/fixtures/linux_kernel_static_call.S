//===- linux_kernel_static_call.S - Linux x86 static call sites -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
.section .modinfo,"a"
.asciz "vermagic=6.12.0-neverd", "name=guest_static_call", "depends="
.section .gnu.linkonce.this_module,"aw"
.quad 0

.text
.type jump_site,@function
jump_site:
  jmp __SCT__sample
.size jump_site, .-jump_site

// Read back the original tagged field, including STATIC_CALL_SITE_TAIL.
.global read_tail_key
.type read_tail_key,@function
read_tail_key:
  leaq tail_key(%rip), %rdx
  movslq (%rdx), %rax
  addq %rdx, %rax
  ret
.size read_tail_key, .-read_tail_key

.section .static_call_sites,"aw",@progbits
.long jump_site - .
tail_key:
.long __SCT__sample + 1 - .
