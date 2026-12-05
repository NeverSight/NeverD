// The second hart distinguishes mhartid from a zero configuration pointer.
// Each original or rebuilt leaf reads the same CSR as the machine-mode oracle.
// Counter writes must preserve other views and trap exactly once in user mode.
#include "machine-csrs.inc"
#include "machine-counter-writes.inc"

#if __riscv_xlen == 64
#define REG_S sd
#define REG_L ld
#define INSN_L lwu
#define SZREG 8
#else
#define REG_S sw
#define REG_L lw
#define INSN_L lw
#define SZREG 4
#endif

// Distinct halves make a selector mix-up observable in the rebuilt leaves.
.macro seed_counter csr,value
  li t0, \value
  csrw \csr, t0
  csrr t1, \csr
  bne t0, t1, fail
.endm

// Run the native instruction, save the complete counter bank, restore the
// original selector, and compare the leaf on identical inputs.
.macro check_write name,csr,op,rd,src
  csrr s0, \csr
  mv a0, s7
  counter_instruction \op,\rd,\csr,\src
  mv s1, a0
  csrr s2, mcycle
  csrr s3, minstret
#if __riscv_xlen == 32
  csrr s4, mcycleh
  csrr s5, minstreth
#endif
  csrw \csr, s0
  mv a0, s7
  call \name\()_\csr
  .ifc \rd,a0
  bne a0, s1, fail
  .endif
  csrr t0, mcycle
  bne t0, s2, fail
  csrr t0, cycle
  bne t0, s2, fail
  csrr t0, minstret
  bne t0, s3, fail
  csrr t0, instret
  bne t0, s3, fail
#if __riscv_xlen == 32
  csrr t0, mcycleh
  bne t0, s4, fail
  csrr t0, cycleh
  bne t0, s4, fail
  csrr t0, minstreth
  bne t0, s5, fail
  csrr t0, instreth
  bne t0, s5, fail
#endif
  csrw \csr, s0
.endm

.macro denied_write name,csr,op,rd,src
  call \name\()_\csr
.endm
.macro expected_write name,csr,op,rd,src
  \op \rd,\csr,\src
.endm

.section .text.boot,"ax"
.globl _start
_start:
  csrr t0, mhartid
  beqz t0, park
  li sp, 0x80400000
  la t0, trap
  csrw mtvec, t0
  // Freeze both counters so the hardware oracle and each leaf see one value.
  csrsi mcountinhibit, 5
#if __riscv_xlen == 64
  seed_counter mcycle, 0xfedcba9880000071
  seed_counter minstret, 0x8123456723456789
#else
  seed_counter mcycleh, 0xfedcba98
  seed_counter minstreth, 0x81234567
  seed_counter mcycle, 0x80000071
  seed_counter minstret, 0x23456789
#endif
  .irp csr, MACHINE_CSRS
  csrr s0, \csr
  .irp form, csrrs,csrrc,csrrsi,csrrci
  call read_\csr\()_\form
  bne a0, s0, fail
  .endr
  .endr

  .irp csr, MACHINE_COUNTERS
  // A non-x0 source containing zero still requests a write on CSRRS/CSRRC.
  li s7, 0
  counter_forms check_write,\csr
  li s7, -1597
  counter_forms check_write,\csr
  .endr

  li t0, -1
  csrw pmpaddr0, t0
  li t0, 0x0f
  csrw pmpcfg0, t0
  // Permit the user counter shadows. The machine selectors must still trap.
  csrsi mcounteren, 5
  csrsi scounteren, 5
  la t0, user_checks
  csrw mepc, t0
  li t0, 0x1800
  csrc mstatus, t0
  la t0, expected_reads
  csrw mscratch, t0
  mret

user_checks:
  csrr t0, cycle
  csrr t0, instret
#if __riscv_xlen == 32
  csrr t0, cycleh
  csrr t0, instreth
#endif
  .irp csr, MACHINE_CSRS
  .irp form, csrrs,csrrc,csrrsi,csrrci
  call discard_\csr\()_\form
  .endr
  .endr
  .irp csr, MACHINE_COUNTERS
  counter_forms denied_write,\csr
  .endr
  ecall
  j fail

.balign 4
trap:
  // A rebuilt leaf can be using its frame pointer or temporaries at the trap.
  addi sp, sp, -8 * SZREG
  REG_S t0, 0(sp)
  REG_S t1, SZREG(sp)
  REG_S t2, 2 * SZREG(sp)
  REG_S t3, 3 * SZREG(sp)
  REG_S t4, 4 * SZREG(sp)
  csrr t0, mcause
  li t1, 8                 // U-mode ECALL after all denied reads
  beq t0, t1, done
  li t1, 2                 // illegal instruction
  bne t0, t1, fail
  csrr t1, mepc
  INSN_L t2, 0(t1)
  csrr t0, mscratch
  INSN_L t1, 0(t0)
  xor t3, t1, t2
  srli t4, t3, 20           // same CSR
  bnez t4, fail
  la t4, expected_writes
  bltu t0, t4, advance
  srli t4, t3, 12
  andi t4, t4, 3            // same swap/set/clear action
  bnez t4, fail
  srli t4, t1, 12
  andi t4, t4, 3
  li t3, 1
  bne t4, t3, modify
  srli t1, t1, 7            // CSRRW reads exactly when rd is nonzero
  andi t1, t1, 31
  snez t1, t1
  srli t2, t2, 7
  andi t2, t2, 31
  snez t2, t2
  bne t1, t2, fail
  j advance
modify:
  srli t2, t2, 15           // a zero rs1/uimm would suppress the write
  andi t2, t2, 31
  beqz t2, fail
advance:
  csrr t1, mepc
  addi t0, t0, 4
  csrw mscratch, t0
  addi t1, t1, 4
  csrw mepc, t1
  REG_L t4, 4 * SZREG(sp)
  REG_L t3, 3 * SZREG(sp)
  REG_L t2, 2 * SZREG(sp)
  REG_L t1, SZREG(sp)
  REG_L t0, 0(sp)
  addi sp, sp, 8 * SZREG
  mret

done:
  la t0, expected_end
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

.balign 4
expected_reads:
  .irp csr, MACHINE_CSRS
  .rept 4
  csrr zero, \csr
  .endr
  .endr
expected_writes:
  .irp csr, MACHINE_COUNTERS
  counter_forms expected_write,\csr
  .endr
expected_end:
