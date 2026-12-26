/* Functions with scopes that meet at a call's return address.
 * seh_meeting_scopes.s defines them with the scope tables Clang wrote until
 * LLVM 20. Each calls `one`, `two` and `three` in turn. */
extern int printf(const char *Format, ...);
extern void exit(int);

volatile int Zero, Step, At, Declines;

/* An access violation at the call numbered At. */
static __declspec(noinline) void call(const char *Name) {
  if (++Step == At) {
    printf("%s raises\n", Name);
    *(volatile int *)(long long)Zero = 1;
  }
}
__declspec(noinline) void one(void) { call("one"); }
__declspec(noinline) void two(void) { call("two"); }
__declspec(noinline) void three(void) { call("three"); }

__declspec(noinline) void note(const char *What) { printf("%s\n", What); }
int ask_inner(void *Pointers, void *Frame) {
  note(Declines ? "inner declines" : "inner takes it");
  return !Declines;
}
int ask_outer(void *Pointers, void *Frame) {
  note("outer takes it");
  return 1;
}
void ends(unsigned char Abnormal, void *Frame) {
  note(Abnormal ? "ends early" : "ends");
}

/* {
     __try {
       __try { one(); } __except (ask_inner()) { note("inner handler"); }
       two();
       three();
     } __except (ask_outer()) { note("outer handler"); }
   } */
void nested(void);
/* {
     __try { one(); } __except (ask_inner()) { note("inner handler"); }
     __try { two(); } __except (ask_outer()) { note("outer handler"); }
     three();
   } */
void side_by_side(void);
/* {
     __try { one(); } __except (ask_inner()) { note("inner handler"); }
     two();
     three();
   } */
void behind_the_scope(void);
/* {
     __try {
       __try { one(); } __finally { ends(AbnormalTermination()); }
       two();
       three();
     } __except (ask_outer()) { note("outer handler"); }
   } */
void with_finally(void);

static void run(const char *Name, void (*Function)(void)) {
  for (At = 0; At < 4; ++At) {
    Step = 0;
    printf("%s, %d:\n", Name, At);
    __try {
      Function();
    } __except (1) {
      note("the caller's handler");
    }
  }
}

int main(void) {
  run("nested", nested);
  Declines = 1;
  run("nested, declines", nested);
  run("behind, declines", behind_the_scope);
  Declines = 0;
  run("behind", behind_the_scope);
  run("side by side", side_by_side);
  run("finally", with_finally);
  printf("done\n");
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
