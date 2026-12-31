/* The caller supplies three distinct words, and a byte count for each. */
typedef unsigned long long Word;

extern void *memcpy(void *, const void *, __SIZE_TYPE__);

void send_three(Word *Out, Word A, Word B, Word C, unsigned N) {
  memcpy(Out, &A, N);
  memcpy(Out + 1, &B, N);
  memcpy(Out + 2, &C, N);
}
