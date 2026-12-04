int calc(int value) { return value + DELTA; }

int old_function(void) { return 3; }
int new_function(void) { return 7; }
int old_data = 11;
int new_data = 19;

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
