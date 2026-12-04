#define API __attribute__((visibility(VIS)))
API int shared_bias = 3;
API __attribute__((noinline)) int shared_apply(int x) { return x + 5; }
static int *volatile selected_data = &shared_bias;
static int (*volatile selected_fn)(int) = shared_apply;
int observe(void) { return *selected_data + selected_fn(7); }
