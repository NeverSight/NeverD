"""Test Android 12 arm64 source declarations without a kernel build."""

import gzip
from pathlib import Path
import tempfile
import unittest

from scripts.pack_android_gki_headers import (
    declarations, enum_register, header_prototypes, module_versions, name_index, pack,
    public_declarations, source_definitions,
)


class TraceHeaders(unittest.TestCase):
    def test_header_prototype_groups_require_literal_suffixes(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "flags.h"
            h.write_text(r"""
#define STATE(tag) \
    void mark_##tag(struct data *p); \
    int test_##tag(const struct data *p);
STATE(ready);
STATE(busy);
STATE(active + offset);
int test_busy(unsigned value);
#undef STATE
STATE(hidden);
#define TYPE(t) int read_##t(t value);
TYPE(long);
#define BODY(t) void run_##t(void); int check_##t(void) { return 1; }
BODY(work);
#define TWICE(t) int old_##t(void);
TWICE(ambiguous);
#define TWICE(t) void new_##t(void);
TWICE(ambiguous);
""")
            self.assertEqual(header_prototypes([h]), {"test_busy": "ij"})
            regs = {}
            found = header_prototypes([h], registers=regs)
            self.assertEqual(found, {
                "mark_ready": "vP4data", "mark_busy": "vP4data", "test_ready": "iPK4data"
            })
            self.assertIsNone(regs.get("test_busy"))
            self.assertEqual({name for name, sig in regs.items() if sig}, set(found))

    def test_paired_declarations_require_two_literal_suffixes(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "printers.h"
            body = r"""
#define FUNC(k) show_##k
#define FORMAT(k) fmt_##k
#define DECL(t) \
int FUNC(t)(struct output *out, void *data); \
extern const char FORMAT(t)[]
DECL(text);
DECL(tag);
"""
            h.write_text(body + "long show_tag(void);\n", encoding="ascii")
            self.assertEqual(header_prototypes([h]), {"show_tag": "lv"})
            regs = {}
            self.assertEqual(header_prototypes([h], registers=regs),
                             {"show_text": "iP6outputPv"})
            self.assertIsNone(regs["show_tag"])
            for before, after in (
                ("show_##k", "k##_show"),
                ("show_##k", "k##k"),
                ("#define FUNC", "#define show_text other\n#define FUNC"),
                ("#define FUNC", "#define FUNC(k) other_##k\n#define FUNC"),
                ("fmt_##k", "show_##k"),
                ("FORMAT(t)", "OTHER(t)"),
                ("#define DECL", "#undef FUNC\n#define DECL"),
                ("#define DECL", "#ifdef OTHER\n#define DECL"),
                ("void *data", "t *data"),
                ("FORMAT(t)[]", "FORMAT(t)[]; int extra"),
                ("DECL(text);", "#define text other\nDECL(text);"),
                ("DECL(text);", "DECL(tag + 1);"),
                ("FUNC(t)", "FUNC(other)"),
            ):
                with self.subTest(replacement=after):
                    h.write_text(body.replace(before, after), encoding="ascii")
                    self.assertEqual(header_prototypes([h], registers={}), {})

    def test_c_linkage_guard_preserves_top_level_prototypes(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "api.h"
            for language, close, expected in (
                ("C", True, {"get": "ii"}), ("C++", True, {}), ("C", False, {})
            ):
                with self.subTest(language=language, close=close):
                    h.write_text(
                        '#ifdef __cplusplus\nextern "' + language + '" {\n#endif\n'
                        "int get(int index);\n"
                        "struct data { int field(int x); };\n"
                        "static inline int wrap(void) { int inner(void); return inner(); }\n"
                        + ("#ifdef __cplusplus\n}\n#endif\n" if close else "")
                    )
                    self.assertEqual(header_prototypes([h]), expected)

    def test_compiled_libfdt_wrapper_selects_only_its_interface(self):
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder)
            lib = build / "lib"
            wrapper = build / "source/lib/fdt.c"
            headers = build / "source/scripts/dtc/libfdt"
            for path in (lib, wrapper.parent, headers):
                path.mkdir(parents=True)
            (headers / "libfdt.h").write_text("int fdt_main(void);\n")
            (headers / "libfdt_internal.h").write_text("int fdt_helper(int n);\n")
            (headers / "other.h").write_text("int unrelated(void);\n")
            wrapper.write_text('#include "../scripts/dtc/libfdt/fdt.c"\n')
            config = {"CONFIG_LIBFDT=y"}

            def names(options=config):
                return {name for name, *_ in public_declarations(build, options, True)}

            self.assertEqual(names(), set())
            (lib / ".fdt.o.cmd").write_bytes(b"\xff")
            self.assertEqual(names(()), set())
            self.assertEqual(names(), {"fdt_main", "fdt_helper"})
            wrapper.write_text('/* #include "../scripts/dtc/libfdt/fdt.c" */\n')
            self.assertEqual(names(), set())

    def test_name_index_resolves_collisions_and_separate_definitions(self):
        # "a" and "e" have the same low two DJB bits. A third lookup
        # probes through both occupied slots to reach the empty pair.
        self.assertEqual(name_index([], []), [(0, 0, 0)])
        slots = name_index([("a",), ("e",)], [("a",)])
        self.assertEqual(slots, [(0, 0, 0), (0, 0, 0), (1, 1, 177670), (2, 0, 177674)])
        with self.assertRaises(ValueError):
            name_index([], [("a",), ("a",)])

    def test_public_prototypes_preserve_types_and_ambiguity(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "public.h"
            h.write_text(r"""
#define DECL(x) int generated(unsigned int); \
    int macro_body(void);
// int in_comment(void);
extern const struct device *lookup(struct file *, const char *name, loff_t pos);
void enter(void);
extern void enter(void);
ssize_t read_iter(struct kiocb *cb, struct iov_iter *iter);
long long tag(long, unsigned long long);
void **pairs(const struct pair **p);
static inline int local(int n) { return n; }
static void private(void);
void unspecified();
int mismatch(int arg);
int mismatch(long arg);
int mismatch(int arg);
int callback(void *arg);
int callback(void (*fn)(int));
int indirect(struct obj o);
int unsupported(long double);
int unclear(char arg);
int vector(void *args[]);
int variadic(int count, ...);
int stack(int,int,int,int,int,int,int,int,int);
int
#ifdef OPTION
split(int arg);
#endif
struct ops { int (*field)(int arg); };
""", encoding="ascii")
            self.assertEqual(header_prototypes([h]), {
                "lookup": "PK6deviceP4filePKcx", "enter": "vv",
                "read_iter": "lP5kiocbP8iov_iter", "tag": "xly", "pairs": "PPvPPK4pair",
            })

    def test_pointer_shapes_cannot_witness_a_complete_type(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "interface.h"
            h.write_text("""
int notify(opaque_t *data, void (*done)(int status, void *arg));
void __init setup(union config *p, unsigned char bytes[16]);
int invoke(int (*)(int), int n);
opaque_t *find(unsigned id);
int unknown(opaque_t data);
int nested(int (*call)(void (*)(void)));
int ambiguous(item_t *p, int n);
int ambiguous(item_t *p, long n);
int variadic(item_t *p, ...);
int by_value(union config c);
int unspecified();
int many(item_t *,int,int,int,int,int,int,int,int);
static int local(item_t *data);
""", encoding="ascii")
            registers = {}
            self.assertEqual(header_prototypes([h], registers=registers), {})
            self.assertEqual({n: t for n, t in registers.items() if t}, {
                "notify": "iPvPv", "setup": "vPvPh", "invoke": "iPvi", "find": "Pvj",
            })

    def test_section_annotations_and_nested_const_are_register_evidence(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "calls.h"
            h.write_text("""
int __net_init attach(struct context *ctx);
void __net_exit detach(struct context *ctx);
int __meminit populate(unsigned long n);
void __memexit release(void);
void __noreturn stop(void);
int set_names(const char *const *id, int n);
int set_other(unsigned long * const * p);
int __net_initdata data(int n);
int __meminit_unknown other(int n);
int bad(const char *const *unsigned);
""", encoding="ascii")
            registers = {}
            self.assertEqual(header_prototypes([h], registers=registers), {})
            self.assertEqual({n: t for n, t in registers.items() if t}, {
                "attach": "iP7context", "detach": "vP7context", "populate": "im",
                "release": "vv", "stop": "vv", "set_names": "iPvi", "set_other": "iPv",
            })

    def test_register_aliases_require_one_known_layout(self):
        with tempfile.TemporaryDirectory() as folder:
            api = Path(folder) / "calls.h"
            api.write_text("""
status_t open_channel(queue_t queue, enum state mode, notify_t fn);
int reset_channel(enum action op, channel_t id);
void ambiguous(conflicting_t id);
void unresolved(not_defined_t id);
void annotated(enum packed x);
void wide(enum wide x);
void mixed(enum mixed x);
void expression(enum unknown x);
void conditional(enum conditional x);
void aggregate(data_t x);
""", encoding="ascii")
            types = Path(folder) / "types.h"
            types.write_text("""
typedef int status_t;
typedef struct queue *queue_t;
typedef void (*notify_t)(void *, int);
typedef __bitwise unsigned int channel_t;
typedef int conflicting_t;
typedef long conflicting_t;
typedef int conflicting_t;
typedef struct data data_t;
enum state { IDLE, BUSY = 0x10, DONE, };
enum action { ABORT = -1, FINISH = 0 };
enum packed { TINY } __packed;
enum wide { HUGE = 0xffffffff, NEXT };
enum mixed { NEG = -1, LARGE = 0x80000000 };
enum unknown { SIZE = SOME_MACRO };
enum conditional {
#ifdef OPTION
    FIRST,
#endif
    LAST
};
""", encoding="ascii")
            for headers in ([api, types], [types, api]):
                registers = {}
                self.assertEqual(header_prototypes(headers, registers=registers), {})
                self.assertEqual({n: t for n, t in registers.items() if t}, {
                    "open_channel": "iPvjPv", "reset_channel": "iij",
                })

    def test_enum_aliases_and_literal_shifts_only_establish_register_types(self):
        with tempfile.TemporaryDirectory() as folder:
            header = Path(folder) / "states.h"
            header.write_text("""
enum state { FIRST, LIMIT = 0xffffffff, OPEN = FIRST, READY = OPEN, DONE };
enum status { ERROR = -1, FAILURE = ERROR, OK };
enum event { NONE = (0 << 0), START = (1<<0), STOP = (1 << 1), HIGH = (1 << 30) };
typedef enum event event_t;
event_t update(enum state which, enum status what);
int unknown(enum other type);
enum other { BAD = FIRST };
""", encoding="ascii")
            registers = {}
            self.assertEqual(header_prototypes([header], registers=registers), {})
            self.assertEqual({n: t for n, t in registers.items() if t}, {"update": "jji"})

    def test_included_uapi_enums_only_supply_register_shapes(self):
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder)
            include = build / "source/include"
            api = include / "uapi/linux"
            api.mkdir(parents=True)
            kernel = include / "local.h"
            interface = api / "types.h"
            interface.write_text("""
#ifndef _UAPI_LINUX_TYPES_H
#define _UAPI_LINUX_TYPES_H
enum event { FIRST, LAST = 32 };
enum status { OK, ERR = -1 };
typedef unsigned user_id;
int user_only(int a);
#ifndef __KERNEL__
enum internal { Y };
#endif
void local(void) {
  enum inside { X };
}
enum small { A, B } __packed;
enum mixed { ZERO,
#ifdef OPTION
    ONE,
#endif
    TWO };
#endif
""")
            prototypes = """
enum status process(enum event id);
int no_alias(user_id id);
int no_local(enum inside input);
int no_user(enum internal input);
int no_small(enum small input);
int no_mixed(enum mixed input);
"""
            use = "#include <uapi/linux/types.h>\n"
            kernel.write_text("// " + use + prototypes)
            self.assertEqual(list(public_declarations(build, (), True)), [])
            kernel.write_text(use * 2 + prototypes)
            self.assertEqual(list(public_declarations(build, ())), [])
            self.assertEqual(list(public_declarations(build, (), True)),
                             [("process", 0, "ij", True, "")])
            kernel.write_text(use + prototypes + "enum event { CONFLICT = -1 };\n")
            self.assertEqual(list(public_declarations(build, (), True)), [])

    def test_enum_flags_can_only_combine_prior_nonnegative_enumerators(self):
        flags = "DEFAULT = 0, SOFT = 1, REL = 2, CPU = 4, HIGH = 1U << 31, "
        self.assertEqual(enum_register(flags + "BOTH = SOFT | REL, PIN = BOTH|CPU"), "j")
        self.assertEqual(enum_register(flags + "ALL = DEFAULT | SOFT |\n CPU | HIGH"), "j")
        self.assertIsNone(enum_register("LO = 0x7fffffff, HI = 1U << 31, X = LO|HI, NEXT"))
        for expr in ("SOFT | 2", "SOFT || REL", "SOFT |", "SOFT | UNKNOWN",
                     "SOFT | NEG", "SOFT | SOFT + REL", "SOFT | LATER"):
            with self.subTest(expr=expr):
                self.assertIsNone(enum_register(flags.replace("HIGH = 1U << 31", "NEG = -1") +
                                                "X = " + expr + ", LATER"))

    def test_enum_sum_requires_two_nonnegative_local_operands(self):
        self.assertEqual(enum_register("FIRST, NEXT, REPLY = NEXT + FIRST, N"), "j")
        self.assertEqual(enum_register("BAD = -1, A = 4, B = A+A"), "i")
        for values in ("A, B = A + C, C", "A, B = B + A", "A, B = OUTSIDE + A",
                       "A = -1, B, C = A + B", "A = -1, B, C = B + A",
                       "A = 0x40000000, B = A + A", "A, B = A + A + A"):
            with self.subTest(values=values):
                self.assertIsNone(enum_register(values))

    def test_uapi_enum_requires_the_same_register_in_both_endings(self):
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder)
            include = build / "source/include"
            api = include / "uapi/linux"
            api.mkdir(parents=True)
            (include / "local.h").write_text(
                "#include <uapi/linux/types.h>\nint process(enum event id);\n")
            header = api / "types.h"
            text = """
#ifndef _UAPI_LINUX_TYPES_H
#define _UAPI_LINUX_TYPES_H
enum event {
    FIRST, NEXT, REPLY, ANSWER = NEXT + REPLY, LIMIT,
#ifndef __KERNEL__
    EXTRA = LIMIT,
#else
    UNTRACKED = 7,
#endif
};
#endif
"""

            def signatures(source):
                header.write_text(source)
                return list(public_declarations(build, (), True))

            expected = [("process", 0, "ij", True, "")]
            self.assertEqual(signatures(text), expected)
            self.assertEqual(signatures(text.replace("ifndef __KERNEL__", "ifdef __KERNEL__")),
                             expected)
            for old, new in (("= LIMIT", "= -1"), ("= 7", "= -1"), ("= 7", "= LIMIT + OTHER"),
                             ("= 7", "= 0x100000000"), ("#else", "#elif OTHER"),
                             ("#else", "#else\n#if X\n    MAYBE,\n#endif"),
                             ("__KERNEL__", "CONFIG_LOCAL"), ("};", "} __packed;"),
                             ("#endif\n};", "#endif\n    LAST,\n};"),
                             ("UNTRACKED = 7,", "UNTRACKED = EXTRA,")):
                with self.subTest(change=new):
                    self.assertEqual(signatures(text.replace(old, new)), [])

    def test_enum_offsets_require_a_local_base_and_signed_int_range(self):
        self.assertEqual(enum_register("BAD = -1, BASE, LAST = BASE + 20, NEXT"), "i")
        self.assertEqual(enum_register("A, B = A+5, C = B +\n 2147483642"), "j")
        for values in ("A = A + 1", "A = OTHER + 1", "A = -1, B = A + 1",
                       "A, B = A + 01", "A, B = A + 1U", "A, B = A + 1 + 2",
                       "A = 2147483647, B = A + 1", "A = 0x80000000, B = A + 0",
                       "A = -1, B, C = B + 2147483647, NEXT"):
            with self.subTest(values=values):
                self.assertIsNone(enum_register(values))

    def test_enum_literal_type_controls_negation_and_shift_limit(self):
        self.assertEqual(enum_register("A = -0x80000000, B = A"), "j")
        self.assertEqual(enum_register("A = -0xffffffff, B = -1"), "i")
        self.assertEqual(enum_register("A = -2147483648"), "i")
        self.assertEqual(enum_register("A = -2147483648U"), "j")
        self.assertEqual(enum_register("A = 2 << 1, B = (1u << 31)"), "j")
        self.assertEqual(enum_register("A = 1U<<31, B = A"), "j")
        self.assertEqual(enum_register("A = 0x000000001, B = (1U <<\n 5)"), "j")
        for values in ("A = -0X80000000, B = -1", "A = -1u, B",
                       "A = 0x100000000U", "A = -4294967296u", "A = 1 << 31",
                       "A = 2U << 31", "A = (1u << 32)", "A = 1U << 3)",
                       "A = (1U << 3", "A = (1U << 01)", "A = U", "A = 1U + 2"):
            with self.subTest(values=values):
                self.assertIsNone(enum_register(values))

    def test_enum_requires_local_names_and_bounded_int_shifts(self):
        for values in (
            "A = B, B", "A = A", "A, A = 2", "A = FOREIGN",
            "A = 0xffffffff, B = A, C", "A = -1, B = 0x80000000",
            "A = (1 << 31)", "A = (2 << 30)", "A = (1 << -1)",
            "A = (-1 << 2)", "A = (01 << 1)", "A = (1 << 01)",
            "A = (1 << WIDTH)", "A = BIT(3)", "A = (1 << 1) | 2",
            "A = (1 << 999999999999999999)", "A = (4294967296 << 0)",
        ):
            with self.subTest(values=values):
                self.assertIsNone(enum_register(values))

    def test_public_out_parameters_preserve_three_pointer_levels(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "buffers.h"
            h.write_text("""
int buffers(char ***names, void __rcu ***slots);
struct page ***pages(const unsigned int ***items);
long extra(char ****names);
int element(char c);
int different(char **names);
int different(char ***names);
int alias(char *const **names);
""")
            self.assertEqual(header_prototypes([h]), {
                "buffers": "iPPPcPPPv", "pages": "PPP4pagePPPKj",
            })

    def test_compat_registers_need_the_arm64_header_and_unconditional_typedefs(self):
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder)
            root = build / "source/include"
            arch = build / "source/arch/arm64/include/asm"
            arch.mkdir(parents=True)
            generic = root / "asm-generic"
            generic.mkdir(parents=True)
            (generic / "compat.h").write_text("""
#ifndef __ASM_GENERIC_COMPAT_H
#define __ASM_GENERIC_COMPAT_H
typedef s32 compat_long_t;
typedef u32 compat_size_t;
typedef u16 compat_other_t;
#ifdef FLAG
typedef u16 compat_branch_t;
#endif
typedef u8 compat_other_t;
int from_generic(int a);
#endif
""")
            (root / "local.h").write_text("""
int run(compat_long_t arg, compat_size_t len);
void conditional(compat_branch_t other);
void repeated(compat_other_t other);
""")
            config = {"CONFIG_COMPAT=y"}
            header = arch / "compat.h"
            use = "#include <asm-generic/compat.h>\n"
            prefix = "#ifndef __ASM_COMPAT_H\n#define __ASM_COMPAT_H\n"
            header.write_text(prefix + "// " + use + "#endif\n")
            self.assertEqual(list(public_declarations(build, config, True)), [])
            header.write_text(prefix + use + "#endif\n")
            self.assertEqual(list(public_declarations(build, (), True)), [])
            self.assertEqual(list(public_declarations(build, config, True)),
                             [("run", 0, "iij", True, "")])
            (root / "conflict.h").write_text("typedef u64 compat_long_t;\n")
            self.assertEqual(list(public_declarations(build, config, True)), [])

    def test_explicit_integer_specifiers_keep_their_c_types(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "integers.h"
            h.write_text("""
signed short int read_value(signed, short int v, signed short count);
signed long int offset(signed long n, unsigned long int limit);
signed long long int scale(signed long long a, long long int b, unsigned long long int c);
unsigned short int mask(const signed long int *words);
long int offset(long n, unsigned long limit);
long mixed(signed long x);
long mixed(long long int x);
unsigned signed long invalid(void);
int duplicate(signed long int int);
int plain(char c);
""", encoding="ascii")
            self.assertEqual(header_prototypes([h]), {
                "read_value": "siss", "offset": "llm", "scale": "xxxy",
                "mask": "tPKl",
            })

    def test_scalar_aliases_require_their_configured_width(self):
        with tempfile.TemporaryDirectory() as folder:
            header = Path(folder) / "public.h"
            header.write_text("""
int take(const char __user *name, umode_t flags, pid_t pid);
void push(struct page __percpu *page, gfp_t mask, ktime_t timer);
void unsupported(struct sock __other *s);
phys_addr_t address(resource_size_t size);
void buffer(void __iomem *io, dma_addr_t dma);
void variable(blk_status_t status);
""", encoding="ascii")
            fixed = {"take": "iPKcti", "push": "vP4pagejx"}
            self.assertEqual(header_prototypes([header]), fixed)
            physical = {"CONFIG_PHYS_ADDR_T_64BIT=y"}
            dma = {"CONFIG_ARCH_DMA_ADDR_T_64BIT=y"}
            self.assertEqual(header_prototypes([header], physical),
                             fixed | {"address": "yy"})
            self.assertEqual(header_prototypes([header], dma),
                             fixed | {"buffer": "vPvy"})
            header.write_text("""
DECLARE_TRACE(map, TP_PROTO(dma_addr_t from, phys_addr_t to, gfp_t flags),
              TP_ARGS(from, to, flags))
""", encoding="ascii")
            self.assertEqual(declarations([header], dma), [])
            self.assertEqual(declarations([header], physical), [])
            self.assertEqual(declarations([header], dma | physical),
                             [("map", "iPvyyj", 0, False)])

    def test_module_versions_require_unique_nonzero_kernel_exports(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            h = root / "source/include/linux/a.h"
            h.parent.mkdir(parents=True)
            h.write_text("void a(int); void b(int); int c(unsigned); int d(void);")
            path = root / "Module.symvers"
            base = [("a", 0, "vi", False, ""), ("b", 0, "vi", False, "")]
            config = {"CONFIG_MODVERSIONS=y"}
            self.assertEqual(list(public_declarations(root, config)), base)
            valid = "0x0012abcd\tc\tvmlinux\tEXPORT_SYMBOL_GPL\t\n"
            path.write_text(valid + valid.replace("\tc\t", "\td\t") * 2
                            + valid.replace("\tc\t", "\te\t").replace("vmlinux", "drivers/test")
                            + valid.replace("\tc\t", "\tf\t").replace("abcd", "junk")
                            + valid.replace("\tc\t", "\tg\t").replace("0012abcd", "00000000")
                            + valid.replace("\tc\t", "\th\t").replace("\t\n", "\tns\n")
                            + valid.replace("\tc\t", "\ti\t").rstrip() + "\n"
                            + valid.replace("\tc\t", "\tj\t").replace("\t\n", "\tbad-space\n")
                            + valid.replace("\tc\t", "\tk\t")
                            + valid.replace("\tc\t", "\tk\t").replace("\t\n", "\tOTHER\n"))
            self.assertEqual(module_versions(path), {"c": (0x12ABCD, ""),
                                                     "h": (0x12ABCD, "ns")})
            h.write_text(h.read_text() + "int h(int);")
            self.assertEqual(list(public_declarations(root, config)),
                             base + [("c", 0x12ABCD, "ij", False, ""),
                                     ("h", 0x12ABCD, "ii", False, "ns")])
            self.assertEqual(list(public_declarations(root, set())), base)

    def test_explicit_nonconflicting_declarations(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "events.h"
            h.write_text(r"""
// TRACE_EVENT(in_comment, TP_PROTO(int k), TP_ARGS(k))
#define FALSE(x) TRACE_EVENT(in_macro, TP_PROTO(int k), TP_ARGS(k))
TRACE_EVENT(level, TP_PROTO(const char *level), TP_ARGS(level), ...)
DEFINE_EVENT(cls, multi, TP_PROTO(struct task *t, u32 flags, \
 int delta), TP_ARGS(t, flags, delta))
DECLARE_HOOK(stub, TP_PROTO(int v), TP_ARGS(v))
DECLARE_HOOK(stub, TP_PROTO(int v), TP_ARGS(v))
DECLARE_TRACE(order, TP_PROTO(int i, void *p), TP_ARGS(p, i))
TRACE_EVENT(bad, TP_PROTO(long count), TP_ARGS(count), ...)
TRACE_EVENT(bad, TP_PROTO(unsigned count), TP_ARGS(count), ...)
TRACE_EVENT(indirect, TP_PROTO(void (*fn)(int)), TP_ARGS(fn), ...)
TRACE_EVENT(stack, TP_PROTO(int a,int b,int c,int d,int e,int f,int g,int h),
 TP_ARGS(a,b,c,d,e,f,g,h), ...)
TRACE_EVENT(not_scalar, TP_PROTO(struct task t), TP_ARGS(t), ...)
TRACE_EVENT(unspecified, TP_PROTO(char c), TP_ARGS(c), ...)
DECLARE_RESTRICTED_HOOK(restricted, TP_PROTO(int i), TP_ARGS(i), 1)
DECLARE_TRACE(flags, TP_PROTO(bool a, u8 b, bool c), TP_ARGS(a, b, c))
DECLARE_RESTRICTED_HOOK(mixed, TP_PROTO(int i), TP_ARGS(i), 1)
DECLARE_HOOK(mixed, TP_PROTO(int i), TP_ARGS(i))
""", encoding="ascii")
            self.assertEqual(declarations([h]), [
                ("flags", "iPvbhb", 10, False),
                ("level", "iPvPv", 0, False), ("multi", "iPvPvji", 0, False),
                ("restricted", "iPvi", 0, True), ("stub", "iPvi", 0, False)])

    def test_event_filters_leave_the_class_prototype_intact(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "events.h"
            header = r"""
DECLARE_EVENT_CLASS(sample, TP_PROTO(struct task *t, bool ok), TP_ARGS(t, ok), assign);
EARLY(before);
#define EARLY(n) DEFINE_EVENT_CONDITION(sample, n, \
    TP_PROTO(struct task *t, bool ok), TP_ARGS(t, ok), TP_CONDITION(allow(t)))
#define LIMIT(n, cond) DEFINE_EVENT_CONDITION(sample, n, \
    TP_PROTO(struct task *t, bool ok), TP_ARGS(t, ok), TP_CONDITION(allow(t) && (cond)))
#define CHECK(n, cond) DEFINE_EVENT_CONDITION(sample, n, \
    TP_PROTO(struct task *t, bool ok), TP_ARGS(t, ok), TP_CONDITION(cond))
EARLY(simple);
LIMIT(combined, check(t, ok));
CHECK(direct, check(t));
LIMIT(missing);
EARLY(extra, check(t));
CHECK(expression, check(t) && ok);
CHECK(nested, check(other(t)));
"""

            def rows(text):
                h.write_text(text)
                return {name for name, code, mask, _ in declarations([h], (), {})
                        if code == "iPvPvb" and mask == 4}

            self.assertEqual(rows(header), {"simple", "combined", "direct"})
            self.assertEqual(rows(header + "#undef EARLY\n"), {"combined", "direct"})
            for before, after in (("TP_ARGS(t, ok), assign", "TP_ARGS(ok, t), assign"),
                                  ("sample, n,", "sample, n##suffix,"),
                                  ("sample, n,", "other, n,"),
                                  ("TP_CONDITION(", "TP_ARGS("),
                                  ("TP_CONDITION(", "TP_CONDITION(extra(), ")):
                with self.subTest(change=after):
                    self.assertEqual(rows(header.replace(before, after)), set())
            self.assertEqual(rows(header.replace("cond", "ok")), {"simple"})

    def test_trace_parameters_need_matching_names_and_complete_declarators(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "events.h"
            h.write_text(r"""
TRACE_EVENT(install,
    TP_PROTO(unsigned cpu, int (*fn)(unsigned, struct node *), struct node *n),
    TP_ARGS(cpu, fn, n), ...)
TRACE_EVENT(update,
    TP_PROTO(const int prev, const int next, const struct info *const ptr),
    TP_ARGS(prev, next, ptr), ...)
TRACE_EVENT(bad, TP_PROTO(int (*cb)(int), int v), TP_ARGS(v, cb), ...)
TRACE_EVENT(no_name, TP_PROTO(int (*)(unsigned)), TP_ARGS(fn), ...)
TRACE_EVENT(macro, TP_PROTO(int (*cb)(ARG(int))), TP_ARGS(cb), ...)
TRACE_EVENT(expr, TP_PROTO(int (*cb)(int) + value), TP_ARGS(value), ...)
TRACE_EVENT(missing, TP_PROTO(const dma_addr_t addr), TP_ARGS(addr), ...)
TRACE_EVENT(comma, TP_PROTO(int (*cb)(int,)), TP_ARGS(cb), ...)
TRACE_EVENT(empty, TP_PROTO(int (*cb)()), TP_ARGS(cb), ...)
TRACE_EVENT(list, TP_PROTO(int (*cb)(int, , int)), TP_ARGS(cb), ...)
TRACE_EVENT(unknown, TP_PROTO(const data value), TP_ARGS(value), ...)
""")
            self.assertEqual(declarations([h]), [])
            self.assertEqual(declarations([h], (), {}),
                             [("install", "iPvjPvPv", 0, False),
                              ("update", "iPviiPv", 0, False)])

    def test_event_wrappers_repeat_a_class_in_the_same_header(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "events.h"
            h.write_text(r"""
DECLARE_EVENT_CLASS(sample,
    TP_PROTO(struct source *s, bool ready), TP_ARGS(s, ready), ...)
COPY(early);
#define COPY(name) \
DEFINE_EVENT(sample, name, \
    TP_PROTO(struct source *s, bool ready), \
    TP_ARGS(s, ready))
COPY(count);
COPY(8bit);
COPY(many, arguments);
#define EMBEDDED(value) COPY(nested)
#define BAD(n) DEFINE_EVENT(sample, n, TP_PROTO(int x), TP_ARGS(x))
BAD(mismatch);
#define GONE(n) DEFINE_EVENT(unknown, n, TP_PROTO(int x), TP_ARGS(x))
GONE(absent);
#define CHANGED(n) DEFINE_EVENT(sample, n, TP_PROTO(struct source *s, bool ready), TP_ARGS(s, ready))
CHANGED(changed);
#undef CHANGED
#ifdef CONFIG_RCU_TRACE
#define TRACE_EVENT_RCU TRACE_EVENT
#else
#define TRACE_EVENT_RCU TRACE_EVENT_NOP
#endif
TRACE_EVENT_RCU(period, TP_PROTO(long n), TP_ARGS(n), ...)
""", encoding="ascii")
            self.assertEqual(declarations([h]), [])
            rows = [("8bit", "iPvPvb", 4, False), ("count", "iPvPvb", 4, False)]
            self.assertEqual(declarations([h], aliases={}), rows)
            self.assertEqual(declarations([h], {"CONFIG_RCU_TRACE=y"}, {}),
                             rows + [("period", "iPvl", 0, False)])
            conflict = Path(folder) / "conflict.h"
            conflict.write_text("DECLARE_TRACE(count, TP_PROTO(int x), TP_ARGS(x))")
            self.assertEqual(declarations([h, conflict], aliases={}), rows[:1])

    def test_typedef_chains_respect_conflicts_and_cycles(self):
        with tempfile.TemporaryDirectory() as folder:
            a = Path(folder) / "a.h"
            b = Path(folder) / "b.h"
            a.write_text("""
typedef count_t total_t;
typedef total_t quantity_t;
typedef struct work *work_t;
typedef enum { OFF, ON } switch_t;
typedef enum state { NONE = -1, DONE } state_t;
typedef unsigned __bitwise mask_t;
typedef unsigned long int index_t;
typedef next_t prev_t;
typedef conflict_t other_t;
typedef missing_t unbound_t;
typedef enum { SHORT } __packed packed_t;
void set(switch_t enable, state_t state, enum state s, mask_t mask);
asmlinkage index_t submit(quantity_t n, job_t job, const u8 buf[MAX_SIZE]);
void cycle(prev_t n);
void conflict(other_t n);
void unknown(unbound_t n);
void packed(packed_t n);
""", encoding="ascii")
            b.write_text("""
typedef unsigned int count_t;
typedef work_t job_t;
typedef prev_t next_t;
typedef int conflict_t;
typedef long conflict_t;
""", encoding="ascii")
            for headers in ([a, b], [b, a]):
                registers = {}
                self.assertEqual(header_prototypes(headers, registers=registers), {})
                self.assertEqual({n: t for n, t in registers.items() if t}, {
                    "set": "vjiij", "submit": "mjPvPKh",
                })

    def test_row_addresses_prove_only_a_pointer_register(self):
        with tempfile.TemporaryDirectory() as folder:
            h = Path(folder) / "rows.h"
            h.write_text("""
typedef const char (*const labels_t)[LABEL_SIZE];
typedef labels_t rows_t;
typedef unsigned (*tiles_t)[4][8];
typedef unsigned (*bad_t)[4];
typedef int bad_t;
int use(const rows_t rows, tiles_t tiles);
void map(const unsigned (*events)[EVENTS], u8 (*ids)[16]);
void draw(u8 *planes[LAYERS][2], u8 names[][WIDTH]);
void choose(const unsigned (*table) [A] [B] [C]);
void unknown(mystery_t (*values)[4]);
void invalid(void (*values)[4]);
void conflict(bad_t data);
void computed(u8 (*values)[A + B]);
void missing(u8 values[ROWS][]);
void indirect(u8 (*values[2])[COLS]);
""", encoding="ascii")
            registers = {}
            self.assertEqual(header_prototypes([h], registers=registers), {})
            self.assertEqual({n: t for n, t in registers.items() if t}, {
                "use": "iPvPv", "map": "vPvPv", "draw": "vPvPv", "choose": "vPv",
            })

    def test_requires_matching_build_inputs(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            release = root / "include/config/kernel.release"
            release.parent.mkdir(parents=True)
            release.write_text("5.10.210-android12-9-fixture", encoding="ascii")
            output = root / "table.inc"
            with self.assertRaises(ValueError):
                pack(root, output)
            release.write_text("5.10.210-android12-9-gabcdef123456\n", encoding="ascii")
            config = root / ".config"
            config.write_text("CONFIG_ARM64=y\n", encoding="ascii")
            with self.assertRaises(ValueError):
                pack(root, output)
            config.write_text("CONFIG_ARM64=y\nCONFIG_64BIT=y\nCONFIG_CFI_CLANG=y\n"
                              "CONFIG_TRACEPOINTS=y\n", encoding="ascii")
            with self.assertRaises(ValueError):
                pack(root, output)
            header = root / "source/include/trace/events/event.h"
            header.parent.mkdir(parents=True)
            header.write_text("TRACE_EVENT(start, TP_PROTO(void *p), TP_ARGS(p))",
                              encoding="ascii")
            pack(root, output)
            self.assertIn('{"start", "iPvPv", 0, false}', output.read_text())
            self.assertNotIn(folder, output.read_text())
            self.assertIn("ConfigSize = 0", output.read_text())

    def test_helper_register_wrappers(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "kernel").mkdir()
            (root / "kernel/.helpers.o.cmd").touch()
            sources = root / "source/kernel"
            sources.mkdir(parents=True)
            (sources / "helpers.c").write_text("""
BPF_CALL_0(bpf_empty) {}
BPF_CALL_2(bpf_pair, void *, ptr, u64, n) {}
BPF_CALL_5(bpf_full, struct ctx *, p, int, n, u32, i,
           u64, unused, void *, data) {}
BPF_CALL_2(bpf_short, char *, p) {}
BPF_CALL_1(bpf_invalid, int, 0) {}
BPF_CALL_6(bpf_long, int, a) {}
BPF_CALL_1(bpf_repeat, int, n) {}
BPF_CALL_1(bpf_repeat, int, n) {}
BPF_CALL_0(bpf_nobody);
static BPF_CALL_1(bpf_local, int, n) {}
#define COPY(x) BPF_CALL_0(bpf_define) {}
""", encoding="ascii")
            self.assertEqual(list(source_definitions(root, (), {}, [])), [])
            config = {"CONFIG_BPF_SYSCALL=y"}
            rows = list(source_definitions(root, config, {}, []))
            self.assertEqual(rows, [(name, "yyyyyy", 0, False)
                                    for name in ("bpf_empty", "bpf_full", "bpf_pair")])

    def test_object_sources_need_explicit_unique_definitions(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            rules = root / "drivers/example"
            sources = root / "source/drivers/example"
            rules.mkdir(parents=True)
            sources.mkdir(parents=True)
            # No saved commands are decoded. An archive alone selects headers.
            (rules / ".built-in.a.cmd").write_bytes(b"\xff")
            (sources / "part.c").write_text("""
void no_body(int n);
int simple(unsigned value) { return value; }
static void local(long count) { }
static void ignored(int n) { }
static void *ops[] = { local };
static int invalid(opaque_t val) { return 1; }
void __weak __init release(unsigned long p, unsigned long q) {}
void __weak altered(unsigned long p) {}
void __weak hidden(int n) {}
int __weak versioned(int n) { return n; }
int __weak incomplete(int n) { return n; }
int other(int n) { return n; }
#define FUNCTION(x) void fabricated(int n) {}
""", encoding="ascii")
            public = [("release", 0, "vmm", False, ""), ("altered", 0, "vi", False, ""),
                      ("versioned", 1, "ii", False, ""), ("incomplete", 0, "ii", True, ""),
                      ("other", 0, "ii", False, "")]
            (sources / "extra.c").write_text("int simple(unsigned n) { return n; }")
            self.assertEqual(list(source_definitions(root, (), {}, public)), [])
            (rules / ".part.o.cmd").write_bytes(b"\xff")
            internal, owners = [], []
            rows = list(source_definitions(root, (), {}, public, internal, owners))
            self.assertEqual(owners, [("other", "ii", 1)])
            self.assertEqual(internal, [("ignored", "vi", 1)])
            self.assertEqual(rows, [("local", "vl", 1, False), ("release", "vmm", 0, True),
                                    ("simple", "ij", 0, False)])
            (rules / ".extra.o.cmd").write_text("")
            self.assertNotIn("simple", {row[0] for row in source_definitions(root, (), {}, public)})

    def test_configuration_and_arch_headers(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            release = root / "include/config/kernel.release"
            release.parent.mkdir(parents=True)
            release.write_text("5.10.210-android12-9-gabcdef123456\n", encoding="ascii")
            config = root / ".config"
            config.write_text("CONFIG_ARM64=y\nCONFIG_64BIT=y\nCONFIG_CFI_CLANG=y\n"
                              "CONFIG_TRACEPOINTS=y\nCONFIG_IKCONFIG=y\n", encoding="ascii")
            trace = root / "source/include/trace/events/event.h"
            trace.parent.mkdir(parents=True)
            trace.write_text("TRACE_EVENT(start, TP_PROTO(int p), TP_ARGS(p))",
                             encoding="ascii")
            arch = root / "source/arch/arm64/include/asm/example.h"
            arch.parent.mkdir(parents=True)
            arch.write_text("int example(struct task *t);", encoding="ascii")
            local = root / "source/drivers/example/private.h"
            local.parent.mkdir(parents=True)
            local.write_text("""
int submit(opaque_t *obj);
typedef void (*task_t)(int);
TRACE_EVENT(802154_work, TP_PROTO(task_t task), TP_ARGS(task))
""", encoding="ascii")
            rule = root / "drivers/example/.built-in.a.cmd"
            rule.parent.mkdir(parents=True)
            rule.write_bytes(b"\xff")
            output = root / "table.inc"
            pack(root, output)
            self.assertNotIn('"example"', output.read_text())
            self.assertNotIn('"submit"', output.read_text())
            self.assertNotIn('"802154_work"', output.read_text())
            stream = root / "kernel/config_data.gz"
            stream.parent.mkdir()
            stream.write_bytes(gzip.compress(b"wrong build"))
            with self.assertRaisesRegex(ValueError, "does not match"):
                pack(root, output)
            stream.write_bytes(gzip.compress(config.read_bytes()))
            pack(root, output)
            self.assertIn(f"ConfigSize = {stream.stat().st_size}", output.read_text())
            self.assertIn('{"example", 0x00000000u, "iP4task", 0}', output.read_text())
            self.assertIn('{"submit", 0x00000000u, "iPv", 0, true}', output.read_text())
            self.assertIn('{"802154_work", "iPvPv", 0, false, true}', output.read_text())
            rule.unlink()
            marker = rule.with_name(".part.o.cmd")
            marker.write_bytes(b"\xff")
            pack(root, output)
            self.assertIn('"submit"', output.read_text())
            self.assertIn('"802154_work"', output.read_text())
            marker.rename(rule.with_name(".part.cmd"))
            common = root / "source/include/example.h"
            common.write_text("long example(struct task *t);", encoding="ascii")
            pack(root, output)
            self.assertNotIn('"example"', output.read_text())
            self.assertNotIn('"submit"', output.read_text())
            self.assertNotIn('"802154_work"', output.read_text())


if __name__ == "__main__":
    unittest.main()
