// TBB and TBH in an ELF object. The assembler marks each table with a `$d`
// mapping symbol, so the table, which is also the instruction's PC and the
// base of every target, is data.
    .syntax unified
    .text
    .thumb

// clang's dispatch: the selector is copied and its register reused before
// the TBB.
    .globl elf_tbb_copied_index
    .type elf_tbb_copied_index, %function
    .thumb_func
elf_tbb_copied_index:
    push {r4, r5, r6, lr}
    mov r4, r0
    movs r0, #0
    cmp r1, #3
    bhi .Lelf_tbb_default
    mov r5, r1
    movs r1, #0
    tbb [pc, r5]
.Lelf_tbb_table:
    .byte (.Lelf_tbb_case0 - .Lelf_tbb_table) / 2
    .byte (.Lelf_tbb_case1 - .Lelf_tbb_table) / 2
    .byte (.Lelf_tbb_case2 - .Lelf_tbb_table) / 2
    .byte (.Lelf_tbb_case3 - .Lelf_tbb_table) / 2
    .p2align 1
.Lelf_tbb_case0:
    movs r0, #100
    pop {r4, r5, r6, pc}
.Lelf_tbb_case1:
    movs r0, #101
    pop {r4, r5, r6, pc}
.Lelf_tbb_case2:
    movs r0, #102
    pop {r4, r5, r6, pc}
.Lelf_tbb_case3:
    movs r0, #103
    pop {r4, r5, r6, pc}
.Lelf_tbb_default:
    pop {r4, r5, r6, pc}
    .size elf_tbb_copied_index, .-elf_tbb_copied_index

    .globl elf_tbh_index
    .type elf_tbh_index, %function
    .thumb_func
elf_tbh_index:
    cmp r0, #2
    bhs .Lelf_tbh_default
    tbh [pc, r0, lsl #1]
.Lelf_tbh_table:
    .hword (.Lelf_tbh_case0 - .Lelf_tbh_table) / 2
    .hword (.Lelf_tbh_case1 - .Lelf_tbh_table) / 2
.Lelf_tbh_case0:
    movs r0, #200
    bx lr
.Lelf_tbh_case1:
    movs r0, #201
    bx lr
.Lelf_tbh_default:
    movs r0, #0
    bx lr
    .size elf_tbh_index, .-elf_tbh_index

// The first in-range selector would branch into the mapped table itself.
    .globl elf_tbb_data_target
    .type elf_tbb_data_target, %function
    .thumb_func
elf_tbb_data_target:
    cmp r0, #1
    bhi .Lelf_bad_default
    tbb [pc, r0]
.Lelf_bad_table:
    .byte 0
    .byte (.Lelf_bad_case1 - .Lelf_bad_table) / 2
.Lelf_bad_case1:
    movs r0, #1
    bx lr
.Lelf_bad_default:
    movs r0, #0
    bx lr
    .size elf_tbb_data_target, .-elf_tbb_data_target

    .globl elf_bx_tail
    .type elf_bx_tail, %function
    .thumb_func
elf_bx_tail:
    bx r3
    .size elf_bx_tail, .-elf_bx_tail

    .globl elf_mov_pc_tail
    .type elf_mov_pc_tail, %function
    .thumb_func
elf_mov_pc_tail:
    mov pc, r3
    .size elf_mov_pc_tail, .-elf_mov_pc_tail
