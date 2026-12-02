__attribute__((noinline, section(".text.board_rotate")))
unsigned board_rotate(unsigned value) {
    return (value >> 5) | (value << 27);
}
