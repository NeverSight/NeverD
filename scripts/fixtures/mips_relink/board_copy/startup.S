.set noreorder
.option pic0
.section .text.start,"ax",@progbits
.globl _start
.ent _start
_start:
    lui $sp, 0x4e
    addiu $sp, $sp, -16
    jal board_verify
    nop
    move $a0, $v0
    /* MIPS UHI exit returns the status in $a0 to the simulator. */
    li $25, 1
    sdbbp 1
1:  b 1b
    nop
.end _start

.section .data.image,"aw",@progbits
.balign 4
.globl ram_words
.type ram_words,@object
ram_words:
    .word 0x12345678, 0xffffffe0, 0x13579bdf
.size ram_words, .-ram_words
