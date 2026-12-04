#define API __attribute__((visibility(VIS)))
#if STRONG_DATA
#define DATA_BINDING
#else
#define DATA_BINDING __attribute__((weak))
#endif
#if STRONG_FUNCTION
#define FUNCTION_BINDING
#else
#define FUNCTION_BINDING __attribute__((weak))
#endif
API DATA_BINDING int shared_bias[2] = {91, 3};
API FUNCTION_BINDING __attribute__((noinline)) int shared_apply(int x) { return x + 5; }
static int *volatile selected_data = &shared_bias[1];
static int (*volatile selected_fn)(int) = shared_apply;
int observe(void) { return *selected_data + selected_fn(7); }
