int calc(int value) { return value + DELTA; }

int old_function(void) { return 3; }
int new_function(void) { return 7; }
int old_data = 11;
int new_data = 19;
#ifndef PAYLOAD_ALIGNMENT
#define PAYLOAD_ALIGNMENT 64
#endif
#ifndef PAYLOAD_PREFIX_SIZE
#define PAYLOAD_PREFIX_SIZE 4
#endif
__attribute__((used, aligned(1), section(".public.prefix")))
static unsigned char prefix[PAYLOAD_PREFIX_SIZE] = {2};
#if defined(READONLY_PAYLOAD)
#define PAYLOAD_STORAGE const
#elif defined(RELRO_PAYLOAD)
#define PAYLOAD_STORAGE __attribute__((section(".data.rel.ro")))
#else
#define PAYLOAD_STORAGE __attribute__((section(".public.value")))
#endif
_Alignas(PAYLOAD_ALIGNMENT) PAYLOAD_STORAGE unsigned char payload[65] = {
    [0] = 3, [64] = 7};
__thread int old_tls = 11;
__thread unsigned char old_scratch[17] = {[0] = 7, [16] = 11};
#ifdef SHIFT_SCRATCH
_Alignas(64) __thread unsigned char private_padding;
#endif
#ifndef SCRATCH_ALIGNMENT
#define SCRATCH_ALIGNMENT 64
#endif
_Alignas(SCRATCH_ALIGNMENT) __thread unsigned char new_scratch[65];
__asm__(".symver old_scratch,scratch@MIPS_1\n.symver new_scratch,scratch@@MIPS_2");
#ifdef GROW_TLS
__thread int new_tls[2] = {19, 29};
#else
__thread int new_tls = 19;
#endif

#ifdef SWAP_FUNCTION
__asm__(".symver old_function,hook@@MIPS_1\n.symver new_function,hook@MIPS_2");
#else
__asm__(".symver old_function,hook@MIPS_1\n.symver new_function,hook@@MIPS_2");
#endif

#ifdef SWAP_DATA
__asm__(".symver old_data,bias@@MIPS_1\n.symver new_data,bias@MIPS_2");
#else
__asm__(".symver old_data,bias@MIPS_1\n.symver new_data,bias@@MIPS_2");
#endif

#ifdef SWAP_TLS
__asm__(".symver old_tls,counter@@MIPS_1\n.symver new_tls,counter@MIPS_2");
#else
__asm__(".symver old_tls,counter@MIPS_1\n.symver new_tls,counter@@MIPS_2");
#endif
