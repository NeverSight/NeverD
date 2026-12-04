__attribute__((used, aligned(1), section(".fixture.prefix")))
static unsigned char prefix[PREFIX_SIZE] = {1};
__attribute__((aligned(64), section(".fixture.value")))
unsigned char payload[65] = {[0] = 3, [64] = 7};
__attribute__((used, aligned(1), section(".fixture.gap")))
static unsigned char gap[GAP_SIZE] = {1};

int calc(int value) { return value + DELTA; }
