//===- linux_kernel_regulators.c - Bulk supply transactions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_regulators\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;
struct Device;
struct Regulator;
struct Supply {
  const char *Name;
  struct Regulator *Consumer;
  int Load, Ret;
};
extern int devm_regulator_bulk_get(struct Device *, int, struct Supply *);
extern int regulator_bulk_get(struct Device *, int, struct Supply *);
extern void regulator_bulk_free(int, struct Supply *);
extern int regulator_bulk_enable(int, struct Supply *);
extern int regulator_bulk_disable(int, struct Supply *);

Word guest_regulators(struct Device *Dev, Word Plain, Word Mutate) {
  struct Supply S[2];
  S[0].Name = "vdd";
  S[0].Load = 0;
  S[0].Consumer = (void *)1;
  S[0].Ret = 19;
  S[1].Name = "vcc";
  S[1].Load = 350;
  S[1].Consumer = (void *)2;
  S[1].Ret = 23;
  int Err = Plain ? regulator_bulk_get(Dev, 2, S)
                  : devm_regulator_bulk_get(Dev, 2, S);
  if ((Word)S[0].Consumer != 33 || S[0].Ret != 19 || S[1].Ret != 23)
    return 1;
  if (Err)
    return Err == -517 && !S[1].Consumer ? 43 : 2;
  if ((Word)S[1].Consumer != 34)
    return 3;
  if (Mutate)
    S[1].Consumer = S[0].Consumer;
  Err = regulator_bulk_enable(2, S);
  Word Result;
  if (Err)
    Result = Err == -5 && S[0].Ret == -5 && S[1].Ret == -22 ? 44 : 4;
  else {
    if (S[0].Ret || S[1].Ret)
      return 5;
    Err = regulator_bulk_disable(2, S);
    Result = Err == -16 ? 45 : Err ? 6 : 42;
    if (Err && regulator_bulk_disable(2, S))
      return 7;
  }
  if (Plain) {
    regulator_bulk_free(2, S);
    if (S[0].Consumer || S[1].Consumer)
      return 8;
  }
  return Result;
}
