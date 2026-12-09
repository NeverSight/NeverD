# Mach-O keeps a function's switch tables in __text, right after its code.
# Rust compiles a `match` on an enum it trusts to `movzbl %sil, %eax; lea
# table(%rip), %rcx; movslq (%rcx,%rax,4), %rax; add %rcx, %rax; jmp *%rax`
# with no compare, so the `lea` is the only reference to the table, and it
# names an address inside the function's own code.
#
# mo_enum's table names five labels; decoded as code, its first slot is a
# `loopne` followed by 0xff 0xff, which is no instruction.  mo_guarded
# masks and bounds its index first and moves a register between the add and
# the jump, as rust_eh_personality does.  mo_kept's guarded table resolves
# as an ordinary table, and it also stores the slot it read, so that read
# stays in the output.  mo_callback hands an address in its own code to a
# callee: that is code, a root of the function.

  .section __TEXT,__text,regular,pure_instructions
  .globl _mo_enum
  .p2align 4, 0x90
_mo_enum:
  movzbl %sil, %eax
  leaq LMoE_table(%rip), %rcx
  movslq (%rcx,%rax,4), %rax
  addq %rcx, %rax
  jmpq *%rax
LMoE_0:
  movl $10, %eax
  retq
LMoE_1:
  movl $11, %eax
  retq
LMoE_2:
  movl $12, %eax
  retq
LMoE_3:
  movl $13, %eax
  retq
LMoE_4:
  movl $14, %eax
  retq
  .p2align 2, 0x90
LMoE_table:
  .long LMoE_0-LMoE_table
  .long LMoE_1-LMoE_table
  .long LMoE_2-LMoE_table
  .long LMoE_3-LMoE_table
  .long LMoE_4-LMoE_table

  .globl _mo_guarded
  .p2align 4, 0x90
_mo_guarded:
  movl %edi, %eax
  andl $7, %eax
  cmpl $5, %eax
  ja LMoG_default
  leaq LMoG_table(%rip), %rcx
  movslq (%rcx,%rax,4), %rax
  addq %rcx, %rax
  movq %rsi, %r8
  jmpq *%rax
LMoG_0:
  leal 1(%r8), %eax
  retq
LMoG_1:
  leal 2(%r8), %eax
  retq
LMoG_2:
  leal 3(%r8), %eax
  retq
LMoG_3:
  leal 4(%r8), %eax
  retq
LMoG_4:
  leal 5(%r8), %eax
  retq
LMoG_5:
  leal 6(%r8), %eax
  retq
LMoG_default:
  xorl %eax, %eax
  retq
  .p2align 2, 0x90
LMoG_table:
  .long LMoG_0-LMoG_table
  .long LMoG_1-LMoG_table
  .long LMoG_2-LMoG_table
  .long LMoG_3-LMoG_table
  .long LMoG_4-LMoG_table
  .long LMoG_5-LMoG_table

  .globl _mo_kept
  .p2align 4, 0x90
_mo_kept:
  cmpl $3, %edi
  ja LMoK_default
  movl %edi, %eax
  leaq LMoK_table(%rip), %rcx
  movslq (%rcx,%rax,4), %rax
  movq %rax, (%rsi)
  addq %rcx, %rax
  jmpq *%rax
LMoK_0:
  movl $20, %eax
  retq
LMoK_1:
  movl $21, %eax
  retq
LMoK_2:
  movl $22, %eax
  retq
LMoK_3:
  movl $23, %eax
  retq
LMoK_default:
  xorl %eax, %eax
  retq
  .p2align 2, 0x90
LMoK_table:
  .long LMoK_0-LMoK_table
  .long LMoK_1-LMoK_table
  .long LMoK_2-LMoK_table
  .long LMoK_3-LMoK_table

  .globl _mo_callback
  .p2align 4, 0x90
_mo_callback:
  pushq %rax
  leaq LMoC_handler(%rip), %rdi
  callq _mo_register
  popq %rcx
  retq
LMoC_handler:
  movl $7, %eax
  retq

  .globl _mo_register
  .p2align 4, 0x90
_mo_register:
  movq %rdi, %rax
  retq
