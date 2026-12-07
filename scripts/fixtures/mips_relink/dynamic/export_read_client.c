extern const unsigned char payload[];
extern int calc(int);

int main(void) {
  return payload[0] == 3 && payload[64] == 7 ? calc(1) : 85;
}
