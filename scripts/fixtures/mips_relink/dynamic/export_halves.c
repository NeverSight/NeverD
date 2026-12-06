__attribute__((used, aligned(64), section(EXPORT_SECTION)))
unsigned char payload[128] = {[0] = 3, [64] = 7};
int calc(int value) { return value + DELTA; }
