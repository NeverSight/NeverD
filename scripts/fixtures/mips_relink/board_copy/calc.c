typedef __UINT64_TYPE__ U64;

#define STRINGIFY_LITERAL(x) #x
#define STRINGIFY(x) STRINGIFY_LITERAL(x)
__asm__(".globl table_lma\n.set table_lma, " STRINGIFY(ROM_ORIGIN));

__attribute__((noinline, section(".text.calc"))) U64 calc(U64 value) {
    return value + DELTA;
}
