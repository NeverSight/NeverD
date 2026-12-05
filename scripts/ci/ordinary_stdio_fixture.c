#include <stdio.h>

char intro_text[] = "first literal\n";
char value_text[] = "value = %d\n";
char last_text[] = "last literal\n";

int main(void) {
  printf(intro_text);
  printf(value_text, 7);
  printf(last_text);
  return 0;
}
