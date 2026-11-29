#include <libunwind.h>
#include <stdint.h>

extern unsigned calc(unsigned input);
unsigned driver(void);

__attribute__((noinline)) unsigned probe(const volatile unsigned *words,
                                         unsigned count) {
  if ((count != 8 && count != 16) || words[0] != 10 || words[count - 1] != 12)
    return 131;

  unw_context_t context;
  unw_cursor_t cursor;
  if (unw_getcontext(&context) || unw_init_local(&cursor, &context))
    return 132;
  const uintptr_t entries[] = {(uintptr_t)probe, (uintptr_t)calc,
                               (uintptr_t)driver};
  unw_word_t previous_sp = 0;
  for (unsigned i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
    unw_word_t ip, sp;
    unw_proc_info_t info;
    if (unw_get_reg(&cursor, UNW_REG_IP, &ip) ||
        unw_get_reg(&cursor, UNW_REG_SP, &sp) ||
        unw_get_proc_info(&cursor, &info))
      return 140 + i;
    const uintptr_t address_mask = ~(uintptr_t)1;
    if ((info.start_ip & address_mask) != (entries[i] & address_mask) ||
        (ip & address_mask) <= (info.start_ip & address_mask) ||
        (ip & address_mask) >= (info.end_ip & address_mask))
      return 150 + i;
    if (sp <= previous_sp)
      return 160 + i;
    previous_sp = sp;
    if (i + 1 < sizeof(entries) / sizeof(entries[0]) && unw_step(&cursor) != 1)
      return 170 + i;
  }
  return 0;
}

__attribute__((noinline)) unsigned driver(void) { return calc(7); }
