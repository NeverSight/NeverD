// QEMU virt machine-mode harness. User-mode callees sample frozen hardware
// counters with different high and low words. The second user-mode run must
// trap on a discarded read after the machine withdraws counter access.
.section .text.boot,"ax"
.globl _start
_start:
  li sp, 0x80400000
  la t0, trap
  csrw mtvec, t0
  csrw mscratch, zero
  li t0, -1
  csrw mcountinhibit, t0
  csrw mcounteren, t0
  csrw scounteren, t0
  csrw pmpaddr0, t0
  li t0, 0x0f
  csrw pmpcfg0, t0

.macro seed n
  csrw mhpmevent\n, zero
#if __riscv_xlen == 64
  li t0, ((0x87654000 + \n) << 32) | (0xfedc0000 + \n)
#else
  li t0, 0x87654000 + \n
  csrw mhpmcounter\n\()h, t0
  li t0, 0xfedc0000 + \n
#endif
  csrw mhpmcounter\n, t0
.endm
#include "hpm-indices.inc"
  .irp n, HPM_INDICES
  seed \n
  .endr
  la t0, user_checks
  csrw mepc, t0
  li t0, 0x1800
  csrc mstatus, t0
  mret

.macro check n, form
  call read_\n\()_\form
#if __riscv_xlen == 64
  li t0, ((0x87654000 + \n) << 32) | (0xfedc0000 + \n)
#else
  li t0, 0xfedc0000 + \n
#endif
  bne a0, t0, fail
#if __riscv_xlen == 32
  call high_\n\()_\form
  li t0, 0x87654000 + \n
  bne a0, t0, fail
#endif
.endm
user_checks:
  .irp n, HPM_INDICES
  .irp form, csrrs,csrrc,csrrsi,csrrci
  check \n,\form
  .endr
  .endr
#if __riscv_xlen == 32
  call wide_counter
  li t0, 0xfedc0003
  bne a0, t0, fail
  li t0, 0x87654003
  bne a1, t0, fail
#endif
  ecall
  call discard_counter
  j fail

.balign 4
trap:
  csrr t0, mcause
  csrr t1, mscratch
  bnez t1, expect_denied
  li t1, 8                 // user ECALL after all result comparisons
  bne t0, t1, fail
  li t1, 1
  csrw mscratch, t1
  csrw mcounteren, zero
  csrr t0, mepc
  addi t0, t0, 4
  csrw mepc, t0
  mret
expect_denied:
  li t1, 2                 // illegal instruction on hpmcounter3
  bne t0, t1, fail
  csrr t1, mepc
#if __riscv_xlen == 64
  lwu t1, 0(t1)
#else
  lw t1, 0(t1)
#endif
  srli t1, t1, 20
  li t0, 0xc03
  bne t0, t1, fail
  li t0, 0x5555            // SiFive test device PASS
  j finish
fail:
  li t0, 0x13333           // FAIL, exit status 1
finish:
  li t1, 0x100000
  sw t0, 0(t1)
  j finish
