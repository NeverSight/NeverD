//===- linux_kernel_dmi.c - LP64 guest machine identification ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_dmi\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

enum { Date = 3, Vendor = 6, Product = 7, Board = 14, OEM = 24 };
struct Match {
  unsigned char slot : 7;
  unsigned char exact : 1;
  char text[79];
};
struct ID {
  int (*callback)(const struct ID *);
  const char *name;
  struct Match matches[4];
  void *data;
};
_Static_assert(sizeof(struct Match) == 80, "dmi_strmatch");
_Static_assert(sizeof(struct ID) == 320 + 3 * sizeof(Word), "dmi_system_id");
extern const char *dmi_get_system_info(int);
extern _Bool dmi_match(unsigned, const char *);
extern const struct ID *dmi_first_match(const struct ID *);
extern int dmi_check_system(const struct ID *);

static const struct ID systems[] = {
    {.matches = {{Vendor, 1, "NeverD"}}},
    {.matches = {{Vendor, 0, "NeverD"}, {Product, 1, "Beam 7"}}},
    {.matches = {{Vendor, 0, "neverd"}}},
    {.matches = {{OEM, 0, "panel"}}},
    {.matches = {{Board, 1, "K1"},
                 {Vendor, 0, "Labs"},
                 {Product, 0, "eam"},
                 {OEM, 0, "panel-la"}}},
    {0}};
static int callback(const struct ID *id) { return id != 0; }
static const struct ID with_callback[] = {
    {.callback = callback, .matches = {{Board, 1, "K1"}}}, {0}};

Word guest_dmi(void) {
  const char *name = dmi_get_system_info(Product);
  if (!name || name[0] != 'B' || name != dmi_get_system_info(Product))
    return 1;
  if (!dmi_match(Vendor, "NeverD Labs") || dmi_match(Vendor, "NeverD") ||
      dmi_match(Vendor, 0) || !dmi_match(Date, "") || !dmi_match(1, 0))
    return 2;
  if (dmi_check_system(systems) != 2 ||
      dmi_first_match(systems) != systems + 1 ||
      dmi_first_match(with_callback) != with_callback)
    return 3;
  return (Word)name;
}

Word guest_dmi_absent(void) {
  return !dmi_get_system_info(Product) && dmi_match(Product, 0) &&
         !dmi_match(Product, "") && !dmi_first_match(systems) &&
         !dmi_check_system(with_callback);
}

// Mutate a later match from the callback. Reading ahead or repeating a
// serviced gate would change the count or visit order.
static int observe(const struct ID *);
static struct ID chain[] = {
    {.callback = observe, .matches = {{Board, 1, "K1"}}},
    {.matches = {{Board, 1, "K1"}}},
    {.callback = observe, .matches = {{Board, 1, "K2"}}},
    {.callback = observe, .matches = {{Board, 1, "K1"}}},
    {0}};
volatile Word visit_order;
static Word action;

static int observe(const struct ID *id) {
  if (!dmi_match(Board, "K1") || dmi_first_match(chain) != chain)
    return -1;
  if (id == chain) {
    visit_order = visit_order * 10 + 1;
    if (action == 2)
      return dmi_check_system(with_callback);
    chain[2].matches[0].text[1] = '1';
    return 0;
  }
  if (id == chain + 2) {
    visit_order = visit_order * 10 + 2;
    return action ? 0 : -7;
  }
  if (id == chain + 3) {
    visit_order = visit_order * 10 + 3;
    return 0;
  }
  return -1;
}

Word guest_dmi_callbacks(Word mode) {
  action = mode;
  visit_order = 0;
  chain[2].matches[0].text[1] = '2';
  return dmi_check_system(chain);
}

Word guest_dmi_invalid(Word mode) {
  static const struct ID data_callback[] = {
      {.callback = (int (*)(const struct ID *))&__this_module,
       .matches = {{Board, 1, "K1"}}},
      {0}};
  static const struct ID invalid[] = {{.matches = {{25, 0, "bad"}}}, {0}};
  static const struct ID unterminated[] = {
      {.matches = {{Vendor, 0,
                    "0123456789012345678901234567890123456789"
                    "012345678901234567890123456789012345678"}}},
      {0}};
  if (mode == 0)
    return dmi_check_system(data_callback);
  if (mode == 1)
    return (Word)dmi_first_match(invalid);
  if (mode == 2)
    return dmi_check_system(unterminated);
  if (mode == 3)
    return (Word)dmi_get_system_info(OEM);
  if (mode == 4)
    return dmi_check_system((const struct ID *)1);
  *(volatile char *)dmi_get_system_info(Product) = 'x';
  return 42;
}
