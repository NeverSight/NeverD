// Use the same assembled operations in the original leaves and the M-mode
// oracle. The rebuilt leaves execute independently at each optimization level.
// clang-format off
.macro counter_forms action,csr
  \action swap_reg,\csr,csrrw,a0,a0
  \action write_reg,\csr,csrrw,zero,a0
  \action swap_zero,\csr,csrrw,a0,zero
  \action write_zero,\csr,csrrw,zero,zero
  \action set_reg,\csr,csrrs,a0,a0
  \action clear_reg,\csr,csrrc,a0,a0
  \action swap_imm,\csr,csrrwi,a0,17
  \action write_imm,\csr,csrrwi,zero,0
  \action set_imm,\csr,csrrsi,a0,1
  \action clear_imm,\csr,csrrci,a0,31
  \action dead_swap,\csr,csrrw,t0,a0
  \action discard_set,\csr,csrrs,zero,a0
  \action discard_clear,\csr,csrrc,zero,a0
  \action set_zero_mask,\csr,csrrs,zero,t1
  \action clear_zero_mask,\csr,csrrc,a0,t1
.endm

.macro counter_instruction op,rd,csr,src
  .ifc \src,t1
  li t1,0
  .endif
  \op \rd,\csr,\src
.endm

.macro counter_leaf name,csr,op,rd,src
  .globl \name\()_\csr
  .type \name\()_\csr,@function
\name\()_\csr:
  counter_instruction \op,\rd,\csr,\src
  ret
  .size \name\()_\csr,.-\name\()_\csr
.endm
