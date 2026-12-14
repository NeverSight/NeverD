// SPDX-License-Identifier: GPL-2.0
/* A private QEMU guest only. Drive the four jump labels through Linux's
 * static-key API. Observe the two nonfatal bug-table records separately. */
#include <linux/init.h>
#include <linux/module.h>
#include <linux/jump_label.h>

extern struct static_key_false nd_key;
extern unsigned long nd_resume(unsigned int);
extern unsigned long nd_once(unsigned int);
extern unsigned long nd_branch2_0(void);
extern unsigned long nd_branch2_1(void);
extern unsigned long nd_branch5_0(void);
extern unsigned long nd_branch5_1(void);

extern unsigned long nd_nested(unsigned int);
unsigned long nd_first(void);
unsigned long nd_second(void);
unsigned long nd_finish(void);

static unsigned long trace;

unsigned long nd_first(void) { return trace = trace * 10 + 1; }
unsigned long nd_second(void) { return trace = trace * 10 + 2; }
unsigned long nd_finish(void) { return trace = trace * 10 + 3; }

static bool nested(unsigned int arg, unsigned long expected)
{
  trace = 0;
  return nd_nested(arg) == 29 && trace == expected;
}

static noinline bool observe(int phase, bool enabled)
{
  unsigned long a = nd_branch2_0(), b = nd_branch2_1();
  unsigned long c = nd_branch5_0(), d = nd_branch5_1();
  pr_info("ND_TEST phase=%d enabled=%u branches=%lu,%lu,%lu,%lu\n",
          phase, static_key_enabled(&nd_key), a, b, c, d);
  return nested(1, 13) && nested(0, enabled ? 23 : 3) &&
         static_key_enabled(&nd_key) == enabled &&
         a == (enabled ? 13 : 7) && b == (enabled ? 7 : 13) && c == a && d == b;
}

static int __init nd_begin(void)
{
  unsigned long v;
  BUILD_BUG_ON(sizeof(nd_key) > 64);
  if (!observe(0, false))
    return -EINVAL;
  if (nd_resume(0) != 17 || nd_once(0) != 17)
    return -EINVAL;
  pr_info("ND_TEST regular begin\n");
  v = nd_resume(1);
  pr_info("ND_TEST regular resumed=%lu\n", v);
  if (v != 23)
    return -EINVAL;
  pr_info("ND_TEST once begin\n");
  if (nd_once(1) != 23 || nd_once(1) != 23)
    return -EINVAL;
  pr_info("ND_TEST once continued twice\n");
  static_branch_enable(&nd_key);
  if (!observe(1, true))
    return -EINVAL;
  static_branch_disable(&nd_key);
  if (!observe(2, false))
    return -EINVAL;
  static_branch_enable(&nd_key);
  if (!observe(3, true))
    return -EINVAL;
  static_branch_disable(&nd_key);
  if (!observe(4, false))
    return -EINVAL;
  pr_info("ND_TEST ok\n");
  return 0;
}

static void __exit nd_end(void) {}
module_init(nd_begin);
module_exit(nd_end);
MODULE_LICENSE("GPL");
