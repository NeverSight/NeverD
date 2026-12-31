/* The linked image has no sizes for these tables. Their first bytes alone
   would read as L"A", "ab" and "one". */
#include <stddef.h>

extern int printf(const char *Format, ...);
extern void exit(int);
extern void *memcpy(void *, const void *, size_t);

#define APART __declspec(noinline)
struct Entry {
  char Name[4];
  unsigned Count;
};
static const unsigned Words[] = {65, 66, 67, 68};
static const struct Entry Entries[] = {{"ab", 5}, {"cd", 7}, {"ef", 11}};
static const char Names[][8] = {"one", "two", "three"};

APART unsigned sum(const unsigned *P, int N) {
  unsigned S = 0;
  for (int I = 0; I < N; ++I)
    S = S * 3 + P[I];
  return S;
}

APART unsigned counts(const struct Entry *P, int N) {
  unsigned S = 0;
  for (int I = 0; I < N; ++I)
    S += P[I].Count;
  return S;
}

static const unsigned *volatile Saved;
unsigned (*volatile Indirect)(const unsigned *, int) = sum;

APART unsigned copied(int N) {
  unsigned Local[4];
  memcpy(Local, Words, N * sizeof *Words);
  return sum(Local, N);
}

APART void show(int N) {
  Saved = Words;
  printf("%s %u %u\n", Names[N - 1], sum(Words, N), counts(Entries, N));
  printf("held %u %u %u\n", copied(N), sum(Saved, N), Indirect(Words, N));
}

static char Message[] = "abcd";
/* Reload the saved address as well as consuming the one a call returns. */
static char *volatile Held;

APART char *address(void) { return Message + 1; }

APART void save_address(void) { Held = Message + 1; }

APART void show_address(char *FromCall) {
  Message[1] = 'X';
  printf("via %d %d %s %s\n", FromCall == Message + 1, FromCall == Held,
         FromCall, Held);
}

static char Other[] = "lmno";
static char *const Choices[] = {Message + 1, Other + 1};

APART char *choose(unsigned Index) { return Index ? Other + 1 : Message + 1; }

APART void show_choice(unsigned Index) {
  char *Selected = choose(Index);
  Held = Choices[Index];
  Selected[1] = (char)('Y' + Index);
  printf("pick %d %s %s\n", Selected == Held, Selected, Held);
}

extern const char *label(void);
extern const unsigned *values(void);
extern unsigned *current(void);
extern const unsigned *word_at(unsigned Index);
extern const char *text_at(unsigned Index);

APART void show_returns(void) {
  unsigned *Stored = current();
  *Stored += 5;
  printf("roots %s %u %u %u\n", label(), sum(values(), 3), *current(),
         current()[1]);
}

APART void show_index(unsigned Index) {
  const unsigned *Word = word_at(Index);
  const char *Text = text_at(Index);
  printf("index %u %s %u %d %d\n", Index, Text, *Word,
         Word == values() - 1 + Index, Text == label() + Index);
}

int main(void) {
  for (int N = 1; N <= 3; ++N)
    show(N);
  save_address();
  show_address(address());
  show_choice(0);
  show_choice(1);
  show_returns();
  show_index(0);
  show_index(2);
  show_index(3);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
