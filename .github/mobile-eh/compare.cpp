#include <stdint.h>
#include <new>
#define main original_program
#include "probe.cpp"
#undef main

// The two source builds fold or separate these simple member functions.
extern "C" {
uint64_t sub_1400035A8(uintptr_t target, unsigned value) {
  new(reinterpret_cast<void *>(target)) Cleanup(value);
  return target;
}
uint64_t sub_140003600(uintptr_t target, unsigned value) {
  new(reinterpret_cast<void *>(target)) ProbeError(value);
  return target;
}
uint64_t sub_1400035D0(uintptr_t target) {
  reinterpret_cast<Cleanup *>(target)->~Cleanup();
  return target;
}
uint64_t sub_140001348(uintptr_t target, unsigned value, ...) {
  return value == 100 ? sub_1400035A8(target, value) : sub_140003600(target, value);
}
uint64_t sub_140001350(uintptr_t target, ...) {
  return sub_1400035D0(target);
}
#ifdef LLVM_C
uint64_t sub_1400038E0(uint32_t);
uint64_t sub_14000123C();
#else
int32_t sub_1400038E0(int32_t);
int32_t sub_14000123C();
#endif
}
int main() {
  if (original_program()!=0) return 8;
  for (unsigned n = 0; n < 128; ++n) {
    // Clang specializes the one call in main at index 13.
#ifdef CLANG_IMAGE
    unsigned index = 13;
#else
    unsigned index = n;
#endif
    CleanupCount = 0;
    int expected = probe_gs_buffered_catch(index);
    long count = CleanupCount;
    CleanupCount = 0;
#ifdef CLANG_IMAGE
    int actual = (int)sub_14000123C();
#else
    int actual = (int)sub_1400038E0(index);
#endif
    if (expected != 42 || count != 100 || actual != expected || CleanupCount != count) {
      std::printf("case %u expected %d %ld actual %d %ld\n", n, expected, count, actual, CleanupCount);
      return 9;
    }
  }
  std::puts("128 results and cleanups match");
}
