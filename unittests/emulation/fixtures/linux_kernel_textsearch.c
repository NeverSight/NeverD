//===- linux_kernel_textsearch.c - Linux text search operations --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_search\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct ts_config;
struct ts_state;
struct ts_ops {
  const char *name;
  struct ts_config *(*init)(const void *, unsigned, unsigned, int);
  unsigned (*find)(struct ts_config *, struct ts_state *);
  void (*destroy)(struct ts_config *);
  void *(*get_pattern)(struct ts_config *);
  unsigned (*get_pattern_len)(struct ts_config *);
  Word *owner;
  void *list[2];
};

extern int textsearch_register(struct ts_ops *);
extern int textsearch_unregister(struct ts_ops *);

static struct ts_config *demo_init(const void *pattern, unsigned size,
                                   unsigned flags, int mode) {
  return (struct ts_config *)pattern;
}
static unsigned demo_find(struct ts_config *cfg, struct ts_state *state) {
  return 11;
}
static void demo_destroy(struct ts_config *cfg) {}
static void *demo_pattern(struct ts_config *cfg) { return cfg; }
static unsigned demo_length(struct ts_config *cfg) { return 3; }

struct ts_ops demo_ops = {"demo",         demo_init,
                          demo_find,      0,
                          demo_pattern,   demo_length,
                          &__this_module, {&demo_ops.list, &demo_ops.list}};
struct ts_ops duplicate_ops = {
    "demo",         demo_init,
    demo_find,      demo_destroy,
    demo_pattern,   demo_length,
    &__this_module, {&duplicate_ops.list, &duplicate_ops.list}};
Word short_ops[8];

Word guest_search(Word mode) {
  if (mode == 1)
    return (Word)textsearch_register(&demo_ops);
  if (mode == 2)
    demo_ops.destroy = demo_destroy;
  if (mode == 5)
    demo_ops.owner = 0;
  if (mode == 6)
    demo_ops.list[0] = &demo_ops;
  if (mode == 7)
    demo_ops.name = "demo_extra";
  int rc = textsearch_register(&demo_ops);
  if (rc)
    return 100;
  if (mode == 3 && textsearch_register(&duplicate_ops) != -17)
    return 101;
  if (mode == 4)
    demo_ops.find = 0;
  if (mode == 8)
    return 8;
  return textsearch_unregister(&demo_ops) ? 102 : 42;
}
