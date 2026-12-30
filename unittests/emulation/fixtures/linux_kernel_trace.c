//===- linux_kernel_trace.c - Guest trace array lifetime ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_trace\0depends=";
section(".gnu.linkonce.this_module") unsigned long __this_module;

struct trace_array;
extern struct trace_array *trace_array_get_by_name(const char *, const char *);
extern struct trace_array *
get_legacy(const char *) __asm__("trace_array_get_by_name");
extern int trace_array_set_clr_event(struct trace_array *, const char *,
                                     const char *, _Bool);
extern void trace_array_put(struct trace_array *);

int guest_trace(unsigned mode) {
  struct trace_array *trace =
      mode == 0 ? get_legacy("demo")
                : trace_array_get_by_name("demo", mode == 2 ? 0 : "guest");
  if (!trace)
    return -12;
  int ret = trace_array_set_clr_event(trace, "guest", 0, 1);
  if (!ret)
    ret = trace_array_set_clr_event(trace, "guest", "idle", 0);
  trace_array_put(trace);
  if (mode == 3)
    trace_array_put(trace);
  return ret ? ret : 42;
}
