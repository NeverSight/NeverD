// Common Linux kernel layouts, not user-space libc declarations. No build-
// dependent task, MM, device, register frame or lock layout belongs here.
// Keep target long and pointer widths: this source is also used for i386.
#pragma once

typedef signed char s8;
typedef unsigned char u8;
typedef short s16;
typedef unsigned short u16;
typedef int s32;
typedef unsigned int u32;
typedef long long s64;
typedef unsigned long long u64;
typedef s32 pid_t;
typedef u32 uid_t;
typedef u32 gid_t;
typedef unsigned long irq_hw_number_t;
typedef s64 time64_t;
typedef u64 timeu64_t;
typedef s64 ktime_t;

typedef struct {
  uid_t val;
} kuid_t;
typedef struct {
  gid_t val;
} kgid_t;

struct list_head {
  struct list_head *next;
  struct list_head *prev;
};

struct hlist_node {
  struct hlist_node *next;
  struct hlist_node **pprev;
};
struct hlist_head {
  struct hlist_node *first;
};

struct llist_node {
  struct llist_node *next;
};
struct llist_head {
  struct llist_node *first;
};

struct rb_node {
  unsigned long __rb_parent_color;
  struct rb_node *rb_right;
  struct rb_node *rb_left;
};
struct rb_root {
  struct rb_node *rb_node;
};
struct rb_root_cached {
  struct rb_root rb_root;
  struct rb_node *rb_leftmost;
};

struct callback_head {
  struct callback_head *next;
  void (*func)(struct callback_head *);
};
typedef void (*rcu_callback_t)(struct callback_head *);
typedef void (*call_rcu_func_t)(struct callback_head *, rcu_callback_t);

typedef struct {
  int counter;
} atomic_t;
typedef struct refcount_struct {
  atomic_t refs;
} refcount_t;
struct kref {
  refcount_t refcount;
};

struct timespec64 {
  time64_t tv_sec;
  long tv_nsec;
};
struct itimerspec64 {
  struct timespec64 it_interval;
  struct timespec64 it_value;
};

struct iovec {
  void *iov_base;
  unsigned long iov_len;
};
struct kvec {
  void *iov_base;
  unsigned long iov_len;
};

typedef struct {
  u8 b[16];
} guid_t;
typedef struct {
  u8 b[16];
} uuid_t;
