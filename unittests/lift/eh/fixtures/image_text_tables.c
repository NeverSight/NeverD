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

extern const char *root(int Alt);
extern const char *part(int Alt, unsigned Index);

APART void show_part(int Alt, unsigned Index) {
  const char *P = part(Alt, Index);
  printf("part %s %d %d\n", P, P == root(Alt) + Index, P != root(!Alt) + Index);
}

extern const unsigned *grid(void);
extern const unsigned *cell(unsigned, unsigned);
extern const unsigned *back(unsigned, unsigned);

APART void show_cell(unsigned Row, unsigned Col) {
  const unsigned *P = cell(Row, Col);
  const unsigned *Q = back(Row, Col);
  const unsigned *Base = grid() + 4 * Row;
  printf("cell %u %u %d %d\n", *P, *Q, P == Base + Col, Q == Base + 3 - Col);
}

extern void save_readonly(unsigned Index);
extern const char *load_text(void);
extern const unsigned *load_words(void);
extern void publish_readonly(const char **Text, const unsigned **Words);

APART void show_slots(unsigned Index) {
  const char *Text;
  const unsigned *Words;
  save_readonly(Index);
  publish_readonly(&Text, &Words);
  printf("slot %s %u %d %d %s %u %d %d\n", load_text(), *load_words(),
         load_text() == text_at(Index), load_words() == word_at(Index), Text,
         *Words, Text == label() + 1, Words == values() + 1);
}

extern const unsigned *spilled_value(unsigned Index);

APART void show_spilled(void) {
  const unsigned *A = spilled_value(0);
  const unsigned *B = spilled_value(1);
  printf("spilled %u %u %u %u\n", A == values() + 1, *A, B == A + 1, *B);
}

extern const char *optional_text(unsigned Present);
extern unsigned queries(void);
extern const unsigned *optional_values(unsigned Present);

APART void show_optional(unsigned Present) {
  const char *Text = optional_text(Present);
  const unsigned *Word = optional_values(Present);
  printf("optional %s %u %u %u\n", Text ? Text : "none", Word ? *Word : 0,
         Text == label() + 1, Word == values() + 1);
}

APART void show_indirect(const char *(*Read)(unsigned), unsigned Present) {
  const char *Text = Read(Present);
  printf("chosen %s %u\n", Text ? Text : "other", queries());
}

extern const unsigned *default_value(const unsigned *Other);

APART void show_default(void) {
  unsigned Local = 88;
  const unsigned *A = default_value(0);
  const unsigned *B = default_value(&Local);
  Local += 5;
  printf("default %d %u %d %u\n", A == values() + 1, *A, B == &Local, *B);
}

static unsigned Fetched;
static unsigned Last = 9;
APART const unsigned *request_word(void) {
  ++Fetched;
  return &Last;
}
extern const unsigned *requested(unsigned Fetch);

APART void show_requests(void) {
  const unsigned *A = requested(0);
  const unsigned *B = requested(1);
  Last += 7;
  printf("request %d %u %d %u %u %u\n", A == values() + 1, *A, B == &Last, *B,
         Fetched, queries());
}

static unsigned Replacement = 53;
static unsigned Replaced;
APART unsigned replace_word(const unsigned **Slot, unsigned Pick) {
  ++Replaced;
  *Slot = &Replacement;
  return Pick & 1;
}
extern const unsigned *before_replace(const unsigned **Slot, unsigned Pick);

APART void show_replaced(void) {
  unsigned Word = 31;
  const unsigned *Slot = &Word;
  const unsigned *A = before_replace(&Slot, 3);
  const unsigned *B = before_replace(&Slot, 2);
  Word += 4;
  Replacement += 3;
  printf("replace %d %u %d %u %d %u %u\n", A == &Word, *A, B == values() + 1,
         *B, Slot == &Replacement, *Slot, Replaced);
}

extern const unsigned *exchanged(unsigned Pick, const unsigned *Next);
APART void show_exchanged(void) {
  unsigned First = 10, Second = 21;
  const unsigned *A = exchanged(0, &First);
  const unsigned *B = exchanged(1, &Second);
  const unsigned *C = exchanged(1, 0);
  const unsigned *D = exchanged(2, 0);
  First += 7;
  Second += 8;
  printf("exchange %d %u %d %u %d %u %d %u %u\n", A == values() + 1, *A,
         B == &First, *B, C == &Second, *C, D == &Last, *D, Fetched);
}

extern const unsigned *after_request(unsigned UseResult);
APART void show_after_request(void) {
  const unsigned *A = after_request(0);
  const unsigned *B = after_request(1);
  Last += 7;
  printf("after %d %u %d %u %u\n", A == values() + 1, *A, B == &Last, *B,
         Fetched);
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
  show_default();
  show_part(0, 0);
  show_part(0, 2);
  show_part(1, 1);
  show_part(1, 3);
  show_cell(0, 3);
  show_cell(1, 2);
  show_cell(2, 1);
  show_cell(3, 0);
  show_slots(0);
  show_slots(2);
  show_spilled();
  show_optional(0);
  show_optional(3);
  show_indirect(optional_text, 0);
  show_indirect(optional_text, 1);
  printf("queries %u\n", queries());
  show_requests();
  show_replaced();
  show_exchanged();
  show_after_request();
  show_index(0);
  show_index(2);
  show_index(3);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
