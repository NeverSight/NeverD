    .text
    .set noreorder
    .globl add_nine
    .type add_nine, @function
    .ent add_nine
add_nine:
    ADJUST $sp, $sp, -32
    SAVE $ra, 24($sp)
    bal twice_plus_two
    nop
    move $4, $2
    bal half_plus_eight
    nop
    RESTORE $ra, 24($sp)
    jr $ra
    ADJUST $sp, $sp, 32
    .end add_nine
