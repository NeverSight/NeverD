//===- linux_kernel_supplies.c - Single regulator consumer calls --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_supplies\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;
struct Device;
struct Regulator;
extern struct Regulator *devm_regulator_get_optional(struct Device *,
                                                     const char *);
extern struct Regulator *regulator_get_exclusive(struct Device *, const char *);
extern int devm_regulator_get_enable_read_voltage(struct Device *,
                                                  const char *);
extern int regulator_set_voltage(struct Regulator *, int, int);
extern int regulator_get_voltage(struct Regulator *);
extern int regulator_set_load(struct Regulator *, int);
extern int regulator_set_current_limit(struct Regulator *, int, int);
extern int regulator_get_current_limit(struct Regulator *);
extern int regulator_enable(struct Regulator *);
extern int regulator_disable(struct Regulator *);
extern int regulator_is_enabled(struct Regulator *);
extern void devm_regulator_put(struct Regulator *);
extern void regulator_put(struct Regulator *);

Word guest_supplies(struct Device *Dev) {
  struct Regulator *R = devm_regulator_get_optional(Dev, "vdd");
  if ((Word)R >= (Word)-4095)
    return (Word)R == (Word)-517 ? 43 : 1;
  if (regulator_set_voltage(R, 1780000, 1820000) || regulator_set_load(R, 8000))
    return 2;
  int Err = regulator_enable(R);
  if (!Err) {
    if (regulator_get_voltage(R) != 1800000 || regulator_disable(R))
      return 3;
  }
  devm_regulator_put(R);
  return Err == -5 ? 44 : Err ? 4 : 42;
}

Word guest_supply_limit(struct Device *Dev, struct Regulator *Borrowed) {
  struct Regulator *R = regulator_get_exclusive(Dev, "io");
  if ((Word)R >= (Word)-4095 || regulator_is_enabled(R) != 1 ||
      regulator_set_current_limit(R, 1000, 2000) ||
      regulator_get_current_limit(R) != 1500 || regulator_disable(R))
    return 1;
  regulator_put(R);
  if (regulator_disable(Borrowed) != -16 || regulator_disable(Borrowed))
    return 2;
  return devm_regulator_get_enable_read_voltage(Dev, "adc") == 3300000 ? 42 : 3;
}
