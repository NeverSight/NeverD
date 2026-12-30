//===- linux_kernel_return.S - Direct Linux x86 return sites ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

.text
.globl choose_word
.type choose_word,@function
choose_word:
#ifdef __x86_64__
  test %edi, %edi
#else
  test %eax, %eax
#endif
  jz 1f
  // An ordinary E9 jump and a return site can share the opcode cache.
  .byte 0xe9
  .long 2f - . - 4
  int3
2:
  mov $42, %eax
  jmp __x86_return_thunk
1:
  mov $37, %eax
#ifdef __x86_64__
  .byte 0x2e
#endif
  jmp __x86_return_thunk
.size choose_word, .-choose_word

.globl call_then_write
.type call_then_write,@function
call_then_write:
  call __x86_return_thunk
  mov $73, %eax
  ret
.size call_then_write, .-call_then_write

#ifdef __x86_64__
.globl observed_word
.type observed_word,@function
observed_word:
  call __fentry__
  lea 11(%rdi), %rax
  ret
.size observed_word, .-observed_word

.globl __fentry__
.type __fentry__,@function
__fentry__:
  .fill 9, 1, 0x90
  jmp __x86_return_thunk
.size __fentry__, .-__fentry__

.pushsection .data
.balign 8
.globl __start_mcount_loc
__start_mcount_loc:
  .quad observed_word
.globl __stop_mcount_loc
__stop_mcount_loc:
  .quad 0
.popsection
#else
// A 32-bit kernel can omit the data symbols delimiting __mcount_loc.
.globl observed_word
.type observed_word,@function
observed_word:
  call __fentry__
  lea 11(%eax), %eax
  ret
.size observed_word, .-observed_word

.globl late_probe
.type late_probe,@function
late_probe:
  nop
  call __fentry__
  lea 11(%eax), %eax
  ret
.size late_probe, .-late_probe

.globl __fentry__
.type __fentry__,@function
__fentry__:
  ret
.size __fentry__, .-__fentry__
  .byte 0x8d, 0x76, 0x00

// No st_size on this helper, as in a stripped kernel's export table.
// Its incoming EDX is the high input to the second call below.
.globl __sw_hweight32
.type __sw_hweight32,@function
__sw_hweight32:
  push %edx
  mov %eax, %edx
  shr $1, %edx
  and $0x55555555, %edx
  sub %edx, %eax
  mov %eax, %edx
  and $0x33333333, %eax
  shr $2, %edx
  and $0x33333333, %edx
  add %edx, %eax
  mov %eax, %edx
  shr $4, %edx
  add %edx, %eax
  and $0x0f0f0f0f, %eax
  imul $0x01010101, %eax, %eax
  shr $24, %eax
  pop %edx
  ret

.globl join_counts
.type join_counts,@function
join_counts:
  push %ecx
  call __sw_hweight32
  mov %eax, %ecx
  mov %edx, %eax
  call __sw_hweight32
  add %ecx, %eax
  pop %ecx
  ret
.size join_counts, .-join_counts
#endif

// Force rel32 jumps. A linked SYM_CODE label need not be STT_FUNC.
.balign 256, 0xcc
.globl __x86_return_thunk
__x86_return_thunk:
  ret
  .fill 4, 1, 0x90
  int3

#ifdef __x86_64__
// Two forms of the unsigned guard before a bit scan in kernel arithmetic.
.globl scan_large
.type scan_large,@function
scan_large:
  cmp $2, %rdi
  jae 1f
  mov %rdi, %rax
  ret
1:
  bsr %rdi, %rcx
  lea 1(%rcx), %rax
  ret
.size scan_large, .-scan_large

.globl scan_above_one
.type scan_above_one,@function
scan_above_one:
  cmp $1, %rdi
  jbe 1f
  mov $1, %eax
  xor %edx, %edx
  bsr %rdi, %rcx
  lea 1(%rcx), %rax
  ret
1:
  mov %rdi, %rax
  ret
.size scan_above_one, .-scan_above_one

// Here zero reaches BSR. The incoming destination must remain observable.
.globl scan_small
.type scan_small,@function
scan_small:
  cmp $2, %rdi
  jb 1f
  mov %rdi, %rax
  ret
1:
  bsr %rdi, %rcx
  lea 1(%rcx), %rax
  ret
.size scan_small, .-scan_small

.globl scan_changed
.type scan_changed,@function
scan_changed:
  cmp $2, %rdi
  jb 1f
  mov %sil, %dil
  bsr %rdi, %rcx
  lea 1(%rcx), %rax
  ret
1:
  mov %rdi, %rax
  ret
.size scan_changed, .-scan_changed

// Kernels can spill the guarded value to a private word before BSR.
.macro scan_frame name, value
.globl \name
.type \name,@function
\name:
  cmp $2, %rdi
  jae 1f
  mov %rdi, %rax
  ret
1:
  push %rbp
  mov %rsp, %rbp
  push %rax
  mov \value, -8(%rbp)
  bsr -8(%rbp), %rcx
  add $8, %rsp
  pop %rbp
  lea 1(%rcx), %rax
  ret
.size \name, .-\name
.endm
scan_frame scan_spilled, %rdi
scan_frame scan_unrelated, %rsi

// A push used for storage can also keep live bytes. Distinguish a full
// overwrite from a partial store and a read before replacing the word.
.macro frame_write name, value, peek=0
.globl \name
.type \name,@function
\name:
  push %rdi
.if \peek
  mov (%rsp), %rax
.endif
  mov \value, (%rsp)
.if \peek
  add $8, %rsp
.else
  pop %rax
.endif
  ret
.size \name, .-\name
.endm
frame_write replace_word, %rsi
frame_write replace_half, %esi
frame_write read_first, %rsi, 1

// The software population count on x86-64 saves rdx while using it as a
// scratch register. A saved value read by an expression still counts.
.macro preserve name, mode
.globl \name
.type \name,@function
\name:
  mov %edi, %eax
  push %rdx
  mov %eax, %edx
  shr $1, %edx
  sub %edx, %eax
.if \mode == 1
  add (%rsp), %eax
.endif
  pop %rdx
.if \mode == 2
  add %edx, %eax
.elseif \mode == 3
  mov %rdx, 8(%rsp)
.endif
  jmp __x86_return_thunk
.size \name, .-\name
.endm
preserve preserve_scratch, 0
preserve preserve_read, 1
preserve preserve_reuse, 2
preserve preserve_caller, 3
#endif

.section .init.text,"ax"
.globl boot_only
boot_only:
  ud2
.section __ex_table,"a"
  .long 0
.section .altinstructions,"a"
  .long 0
.data
  .long 0
