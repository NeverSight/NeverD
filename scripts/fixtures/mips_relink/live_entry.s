    .set noreorder
    .section .text.start,"ax",@progbits
    .globl live_entry
    .ent live_entry
live_entry:
    PTR_ADDIU $sp, $sp, -16
    addiu $8, $zero, 82           # Announce readiness with 'R'.
    sb $8, 0($sp)
    addiu $4, $zero, 1
    move $5, $sp
    addiu $6, $zero, 1
    addiu $2, $zero, WRITE_NR
    syscall
    bnez $7, failed
    addiu $8, $zero, 1
    bne $2, $8, failed
    nop

    move $4, $zero
    move $5, $sp
    addiu $6, $zero, 1
    addiu $2, $zero, READ_NR
    syscall
    bnez $7, failed
    addiu $8, $zero, 1
    bne $2, $8, failed
    nop
    lbu $8, 0($sp)
    addiu $9, $zero, 71           # Only 'G' admits the original startup.
    bne $8, $9, failed
    nop
    j _start
    PTR_ADDIU $sp, $sp, 16
failed:
    addiu $4, $zero, 93
    addiu $2, $zero, EXIT_NR
    syscall
    .end live_entry
