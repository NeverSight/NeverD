//===- linux_kernel_warnings.S - Verbose Linux __bug_table fixtures ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
.section .modinfo,"a"
.asciz "vermagic=6.1.0-neverd", "name=guest_warning", "depends="
.section .gnu.linkonce.this_module,"aw"
.quad 0

.section .rodata,"a"
.Lfile:
  .asciz "drivers/guest/example.c"
.Lmessage:
  .asciz "Example device unavailable\n"

.section __bug_table,"aw"
.balign 4
.Lrecord:
#ifdef WITH_FORMAT
  .long .Lsite - .
  .long .Lmessage - .
  .long .Lfile - .
  .short 42, 0x913
#else
#ifdef __i386__
  .long .Lsite, .Lfile
#else
  .long .Lsite - .
  .long .Lfile - .
#endif
  .short 42, 0x909
#ifdef __i386__
  .long guest_bug, .Lfile
#else
  .long guest_bug - .
  .long .Lfile - .
#endif
  .short 43, 0
#endif

.text
.globl init_module
.type init_module,%function
init_module:
#ifdef WITH_FORMAT
  call .Lonce
  call .Lonce
  cmpw $0x917, .Lrecord+14(%rip)
  jne .Lfail
  jmp get_taint
.Lfail:
  mov $-1, %eax
  ret
.Lonce:
  lea .Lrecord(%rip), %rdi
.Lsite:
  call __SCT__WARN_trap
  ret
#else
#ifdef __aarch64__
  stp x29, x30, [sp, #-16]!
  adrp x0, .Lmessage
  add x0, x0, :lo12:.Lmessage
  bl __warn_printk
.Lsite:
  brk #0x800
  bl get_taint
  ldp x29, x30, [sp], #16
  ret
#else
#ifdef __i386__
  push $.Lmessage
#else
  lea .Lmessage(%rip), %rdi
  xor %eax, %eax
#endif
  call __warn_printk
.Lsite:
  ud2
#ifdef __i386__
  add $4, %esp
#endif
  jmp get_taint
#endif
#endif
.size init_module, .-init_module

#ifndef WITH_FORMAT
// The same opcode at a fatal BUG entry is never an admitted warning.
.globl guest_bug
.type guest_bug,%function
guest_bug:
#ifdef __aarch64__
  brk #0x800
#else
  ud2
#endif
  ret
.size guest_bug, .-guest_bug

.globl guest_unlisted
.type guest_unlisted,%function
guest_unlisted:
#ifdef __aarch64__
  bl __warn_printk
  brk #0x800
#else
  call __warn_printk
  ud2
#endif
  ret
.size guest_unlisted, .-guest_unlisted
#endif
