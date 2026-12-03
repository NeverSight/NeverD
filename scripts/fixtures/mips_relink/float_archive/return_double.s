# Freestanding o32 MIPS16 double-return helper. The caller supplies the two
# words in memory order in v0 and v1. Use only Release 1 instructions so
# this archive member can be selected by either an R1 or an R2 program.
.set noreorder
.set nomips16
.text
.globl __mips16_ret_df
.ent __mips16_ret_df
__mips16_ret_df:
  addiu $sp, $sp, -8
  sw $2, 0($sp)
  sw $3, 4($sp)
  ldc1 $f0, 0($sp)
  jr $ra
  addiu $sp, $sp, 8
.end __mips16_ret_df
