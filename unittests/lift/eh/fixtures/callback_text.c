/* The two interior addresses may alias. The callback replaces the
   caller's slot and returns either the old or the new pointer. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef char *(*Action)(char **Slot, char *Next, unsigned UseNext);

static char First[] = "one\0alpha";
static char Second[] = "two\0bravo";
static char *const Text[] = {First + 4, Second + 4};

__declspec(noinline) char *replace(char **Slot, char *Next, unsigned UseNext) {
  char *Old = *Slot;
  *Slot = Next;
  return UseNext ? Next : Old;
}

static Action volatile Select = replace;

__declspec(noinline) char *apply(Action Fn, char **Slot, char *Next,
                                 unsigned UseNext, unsigned Tag) {
  char *Old = *Slot;
  char *Chosen = Fn(Slot, Next, UseNext);
  Old[0] = (char)('A' + Tag);
  (*Slot)[2] = (char)('M' + Tag);
  Chosen[1] = (char)('X' + Tag);
  return Chosen;
}

__declspec(noinline) void show(unsigned From, unsigned To, unsigned UseNext,
                               unsigned Tag) {
  char *Old = Text[From & 1];
  char *Next = Text[To & 1];
  char *Active = Old;
  char *Chosen = apply(Select, &Active, Next, UseNext, Tag);
  printf("%d %d %d %s %s %s\n", Chosen == Old, Active == Next, Chosen == Active,
         Old, Active, Chosen);
}

int main(void) {
  show(0, 1, 0, 0);
  show(1, 0, 1, 1);
  show(1, 1, 0, 2);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
