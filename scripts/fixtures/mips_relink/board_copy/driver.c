typedef __UINT64_TYPE__ U64;

extern U64 calc(U64 value);
extern const volatile unsigned rom_words[];
extern volatile unsigned ram_words[];
#if BOARD_MIXED_CPU
extern unsigned board_rotate(unsigned value);
#endif

int board_verify(void) {
    if (ram_words[0] || ram_words[1] || ram_words[2])
        return 116;
    if (rom_words[0] != 0x12345678U || rom_words[1] != 0xffffffe0U ||
        rom_words[2] != 0x13579bdfU)
        return 117;
#if BOARD_MIXED_CPU
    if (board_rotate(rom_words[0]) != 0xc091a2b3U)
        return 120;
#endif
#if COPY_DATA
    for (unsigned i = 0; i < 3; ++i)
        ram_words[i] = rom_words[i];
#endif
    if (ram_words[2] != 0x13579bdfU)
        return 119;
    ram_words[2] ^= 0xffffffffU;
    U64 result = calc(((U64)ram_words[0] << 32) | ram_words[1]);
    if (ram_words[2] != 0xeca86420U || rom_words[2] != 0x13579bdfU ||
        (unsigned)(result >> 32) != 0x12345679U || (unsigned)result > 255)
        return 118;
    return (int)(unsigned)result;
}
