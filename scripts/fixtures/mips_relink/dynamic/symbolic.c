int strong_data[2] = {1, 2};
__attribute__((weak)) int weak_data[2] = {3, 4};

int strong_function(int value) { return value + 1; }
__attribute__((weak)) int weak_function(int value) { return value + 2; }

int *data_refs[] = {&strong_data[1], &weak_data[1]};
int (*function_refs[])(int) = {strong_function, weak_function};
