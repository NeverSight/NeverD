// Compare every leaf with the same operation on this hart, including its WARL
// readback. The harness runs entirely in RV32I/RV64I after changing misa.
#if __riscv_xlen == 64
#define REG_S sd
#define REG_L ld
#define SZREG 8
#else
#define REG_S sw
#define REG_L lw
#define SZREG 4
#endif
.option norvc
.section .text.boot,"ax"
.globl _start
_start:
  li sp, 0x80400000
  la t0, fail
  csrw mtvec, t0
  csrr s0, misa
  li s1, 0x1004             // M and C
  not t0, s1
  and s2, s0, t0

.macro check leaf, insn, src, arg, result=1
  csrw misa, s0
  mv a0, \arg
  \insn t2, misa, \src
  csrr s3, misa
  mv s4, t2
  csrw misa, s0
  mv a0, \arg
  call \leaf
  csrr t1, misa
  bne t1, s3, fail
  .if \result
  bne a0, s4, fail
  .endif
.endm
  check swap_reg, csrrw, a0, s2
  check write_reg, csrrw, a0, s2, 0
  check set_reg, csrrs, a0, zero
  check clear_reg, csrrc, a0, s1
#ifdef MISA_WRITABLE
  and t0, t1, s1
  bnez t0, fail
#else
  bne t1, s0, fail
#endif
  // The hart has returned with C disabled on Spike. An ordinary sibling
  // whose original body uses word instructions must still be callable.
  li a0, 5
  call sibling
  li t0, 6
  bne a0, t0, fail
  csrw misa, s0
  li a0, 1
  call clear_difference
  csrr t1, misa
  xor t0, s0, t1
  bne a0, t0, fail
  check swap_imm, csrrwi, 4, zero
  check write_imm, csrrwi, 4, zero, 0
  check set_imm, csrrsi, 1, zero
  check clear_imm, csrrci, 1, zero
  check discard_set, csrrs, a0, zero, 0
  check dead_swap, csrrw, a0, s2, 0

  csrw misa, s0
  and t0, s0, s1
  bne t0, s1, fail
  mv a0, s1
  call half_clear
  bne a0, s0, fail
  csrr t1, misa
  bne t1, s0, fail          // suppress both bit changes

  // Each unprivileged leaf must fault on the CSR itself. Verify that the
  // write-only form has rd=x0 and that a dead exchange still reads the CSR.
  la t0, trap
  csrw mtvec, t0
  li t0, -1
  csrw pmpaddr0, t0
  li t0, 0x0f
  csrw pmpcfg0, t0
  la t0, user
  csrw mepc, t0
  li t0, 0x1800
  csrc mstatus, t0
  li s5, 0
  mret
user:
  li a0, 0
  call write_reg
  call dead_swap
  call discard_set
  ecall
  j fail

.balign 4
trap:
  addi sp, sp, -4 * SZREG
  REG_S t0, 0(sp)
  REG_S t1, SZREG(sp)
  REG_S t2, 2 * SZREG(sp)
  csrr t0, mcause
  li t1, 8
  beq t0, t1, done
  li t1, 2
  bne t0, t1, fail
  csrr t0, mepc
  lhu t1, 0(t0)
  lhu t2, 2(t0)
  srli t0, t2, 4
  li t2, 0x301
  bne t0, t2, fail
  srli t0, t1, 7
  andi t0, t0, 31
  beqz s5, write_only
  li t2, 1
  beq s5, t2, exchange
  // A writable GPR containing zero still requests CSRRS write effects.
  srli t0, t1, 12
  andi t0, t0, 7
  li t2, 2
  bne t0, t2, fail
  csrr t0, mepc
  lhu t2, 2(t0)
  andi t2, t2, 15
  srli t1, t1, 15
  or t1, t1, t2
  beqz t1, fail
  j next
exchange:
  beqz t0, fail
  j next
write_only:
  bnez t0, fail
next:
  addi s5, s5, 1
  csrr t0, mepc
  addi t0, t0, 4
  csrw mepc, t0
  REG_L t2, 2 * SZREG(sp)
  REG_L t1, SZREG(sp)
  REG_L t0, 0(sp)
  addi sp, sp, 4 * SZREG
  mret
done:
  li t0, 3
  bne t0, s5, fail
  li a0, 0
  j finish
fail:
  li a0, 1
finish:
#ifdef MISA_WRITABLE
  slli a0, a0, 1
  ori a0, a0, 1
  la t0, tohost
  sw a0, 0(t0)
#else
  li t0, 0x5555
  beqz a0, 1f
  li t0, 0x13333
1:
  li t1, 0x100000
  sw t0, 0(t1)
#endif
  j .
#ifdef MISA_WRITABLE
.data
.balign 64
.globl tohost, fromhost
tohost: .dword 0
fromhost: .dword 0
#endif
