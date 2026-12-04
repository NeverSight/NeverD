/* Present in the inputs of garbage-collected executable and DSO links. */
    .section .relink_unused,"a",@progbits
    .byte 0x12, 0x34
    .section .note.GNU-stack,"",@progbits
