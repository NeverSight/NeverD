// The second hart distinguishes mhartid from a zero configuration pointer.
// Each original or rebuilt leaf reads the same CSR as the machine-mode oracle.
// Every discarded read must then trap exactly once in user mode.
#include "machine-ids.inc"

#if __riscv_xlen == 64
#define REG_S sd
#define REG_L ld
#define SZREG 8
#else
#define REG_S sw
#define REG_L lw
#define SZREG 4
#endif

.section .text.boot,"ax"
.globl _start
_start:
  csrr t0, mhartid
  beqz t0, park
  li sp, 0x80400000
  la t0, trap
  csrw mtvec, t0
  .irp csr, MACHINE_IDS
  csrr s0, \csr
  .irp form, csrrs,csrrc,csrrsi,csrrci
  call read_\csr\()_\form
  bne a0, s0, fail
  .endr
  .endr

  li t0, -1
  csrw pmpaddr0, t0
  li t0, 0x0f
  csrw pmpcfg0, t0
  la t0, user_checks
  csrw mepc, t0
  li t0, 0x1800
  csrc mstatus, t0
  li t0, 0xf11             // first expected machine ID CSR
  csrw mscratch, t0
  mret

user_checks:
  .irp csr, MACHINE_IDS
  call discard_\csr
  .endr
  ecall
  j fail

.balign 4
trap:
  // A rebuilt leaf can be using its frame pointer or temporaries at the trap.
  addi sp, sp, -4 * SZREG
  REG_S t0, 0(sp)
  REG_S t1, SZREG(sp)
  REG_S t2, 2 * SZREG(sp)
  csrr t0, mcause
  li t1, 8                 // U-mode ECALL after all five denied reads
  beq t0, t1, done
  li t1, 2                 // illegal instruction
  bne t0, t1, fail
  csrr t1, mepc
#if __riscv_xlen == 64
  lwu t2, 0(t1)
#else
  lw t2, 0(t1)
#endif
  srli t2, t2, 20
  csrr t0, mscratch
  bne t2, t0, fail
  addi t0, t0, 1
  csrw mscratch, t0
  addi t1, t1, 4
  csrw mepc, t1
  REG_L t2, 2 * SZREG(sp)
  REG_L t1, SZREG(sp)
  REG_L t0, 0(sp)
  addi sp, sp, 4 * SZREG
  mret

done:
  li t0, 0xf16
  csrr t1, mscratch
  bne t1, t0, fail
  li t0, 0x5555
  j finish
fail:
  li t0, 0x13333
finish:
  li t1, 0x100000
  sw t0, 0(t1)
park:
  wfi
  j park
