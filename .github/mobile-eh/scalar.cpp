
extern "C" int printf(const char *, ...);
extern "C" int puts(const char *);
extern "C" void exit(int);
struct Cleanup {
  ~Cleanup();
};
Cleanup::~Cleanup() { puts("cleanup"); }
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int exception_demo(int fail) {
  try {
    Cleanup local;
    if (fail)
      throw 42;
    return 0;
  } catch (int value) {
    printf("caught %d\n", value);
    return value;
  }
}
#else
extern "C" int exception_demo(int fail);
#endif
int main() {
  printf("normal = %d\n", exception_demo(0));
  printf("exception = %d\n", exception_demo(1));
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
