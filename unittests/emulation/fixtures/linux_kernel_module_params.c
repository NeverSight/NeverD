//===- linux_kernel_module_params.c - Standard scalar and array inputs ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_params\0depends=\0"
    "parmtype=port:array of ulong\0parmtype=irq:array of int\0"
    "parmtype=quiet:bool\0parmtype=limit:short\0parmtype=enabled:byte";
section(".gnu.linkonce.this_module") Word __this_module;

struct Parameter {
  const char *name;
  Word *owner;
  const void *ops;
  unsigned short permissions;
  signed char level;
  unsigned char flags;
  const volatile void *argument;
};
struct Array {
  unsigned maximum, width;
  volatile unsigned *count;
  const void *ops;
  const volatile void *elements;
};
extern const char param_ops_byte, param_ops_bool, param_ops_short,
    param_ops_ulong, param_ops_int, param_array_ops;

static volatile Word port[3] = {11, 22, 33};
static volatile int irq[2] = {4, 7};
static volatile short threshold;
static volatile _Bool quiet;
static volatile unsigned char enabled;
static volatile unsigned used;
static const unsigned char fixed = 4;

#define parameter(field, ops, arg)                                             \
  section("__param") static const struct Parameter __param_##field = {         \
      #field, &__this_module, &ops, 0644, -1, 0, arg}

static const struct Array __param_arr_port = {3, sizeof(Word), &used,
                                              &param_ops_ulong, port};
static const struct Array __param_arr_irq = {2, sizeof(int), 0, &param_ops_int,
                                             irq};
parameter(port, param_array_ops, &__param_arr_port);
parameter(irq, param_array_ops, &__param_arr_irq);
parameter(limit, param_ops_short, &threshold);
parameter(quiet, param_ops_bool, &quiet);
parameter(enabled, param_ops_byte, &enabled);
parameter(alias, param_ops_byte, &enabled);
parameter(fixed, param_ops_byte, &fixed);
section("__param") static const struct Parameter __param_flagged = {
    "flagged", &__this_module, &param_ops_byte, 0644, -1, 1, &enabled};
section("__param") static const struct Parameter __param_foreign = {
    "foreign", 0, &param_ops_byte, 0644, -1, 0, &enabled};
section("__param") static const struct Parameter __param_hw = {
    "hw", &__this_module, &param_ops_byte, 0444, -1, 2, &enabled};
extern int security_locked_down(unsigned);

Word guest_observed_check(Word reason) {
  int result = security_locked_down((unsigned)reason);
  return enabled == 5 && result == -1 ? 42 : 1;
}

Word guest_parameters(void) {
  return port[0] == 0x300 && port[1] == ~(Word)0 && port[2] == 33 &&
                 used == 2 && irq[0] == -3 && irq[1] == 7 && threshold == -12 &&
                 quiet && enabled == 255
             ? 42
             : 1;
}

int init_module(void) { return guest_parameters() == 42 ? 0 : -22; }
void cleanup_module(void) { enabled = 0; }
