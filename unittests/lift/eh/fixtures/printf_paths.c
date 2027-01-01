/* The fifth printf argument exists only on the path that reads Next.
   The other path deliberately has no readable word there. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef unsigned long long Word;

__declspec(noinline) int show(unsigned Wide, int Width, long Tag, unsigned Code,
                              const volatile Word *Next) {
  int Count;
  if (Wide) {
    Word Value = *Next;
    ((unsigned char *)&Value)[6] = (unsigned char)(Tag + Code);
    Count = printf("wide %*ld %u %llx\n", Width, Tag, Code, Value);
  } else {
    Count = printf("short %*ld %u\n", Width, Tag, Code);
  }
  return Count + Width;
}

int main(void) {
  volatile Word Value = 0x1122334455667788ULL;
  int A = show(1, 5, -31, 42, &Value);
  int B = show(0, 4, -7, 23, (const volatile Word *)0);
  int C = show(1, 3, 81, 127, &Value);
  printf("counts %d %d %d\n", A, B, C);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
