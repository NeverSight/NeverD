//===- linux_kernel_gpio.c - GPIO consumer observations ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_gpio\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Chip;
extern void *gpiochip_get_data(struct Chip *);

Word guest_gpio_data(struct Chip *chip) {
  if (gpiochip_get_data(chip))
    return 1;
  return (Word)gpiochip_get_data(chip);
}

struct Device;
struct Line;
extern struct Line *devm_gpiod_get_index_optional(struct Device *, const char *,
                                                  unsigned, int);
extern struct Line *gpiod_get(struct Device *, const char *, int);
extern int gpiod_get_value_cansleep(struct Line *);
extern int gpiod_set_value_cansleep(struct Line *, int);
extern int gpiod_direction_input(struct Line *);
extern int gpiod_direction_output(struct Line *, int);
extern void gpiod_set_value(struct Line *, int);
extern int gpiod_get_value(struct Line *);
extern int gpiod_to_irq(struct Line *);
extern void devm_gpiod_put(struct Device *, struct Line *);
extern void gpiod_put(struct Line *);
Word guest_gpio(struct Device *Dev) {
  struct Line *L = devm_gpiod_get_index_optional(Dev, "reset", 9, 11);
  if ((Word)L >= (Word)-4095)
    return (Word)L == (Word)-517 ? 43 : 1;
  if (!L)
    return (Word)gpiod_get(Dev, 0, 1) == (Word)-2 ? 44 : 2;
  if (gpiod_direction_input(L) || gpiod_get_value_cansleep(L) != 1 ||
      gpiod_direction_output(L, 0) || gpiod_set_value_cansleep(L, 1) != -5 ||
      gpiod_to_irq(L) != 33)
    return 3;
  devm_gpiod_put(Dev, L);
  L = gpiod_get(Dev, 0, 1);
  if ((Word)L >= (Word)-4095 || !L)
    return 4;
  gpiod_set_value(L, 0);
  if (gpiod_get_value(L) != -22)
    return 5;
  gpiod_put(L);
  return 42;
}
