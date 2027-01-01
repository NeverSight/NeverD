//===- linux_kernel_list.c - Guest-owned list updates --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_list\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct node {
  struct node *next, *prev;
  Word guard;
};
extern _Bool __list_add_valid(struct node *, struct node *, struct node *);
extern _Bool __list_del_entry_valid(struct node *);
extern _Bool __list_add_valid_or_report(struct node *, struct node *,
                                        struct node *);
extern _Bool __list_del_entry_valid_or_report(struct node *);

Word guest_list(Word mode) {
  struct node head = {&head, &head, 11}, first = {0, 0, 13}, last = {0, 0, 18};
  if (mode == 1)
    return __list_add_valid(&head, &head, &head);
  if (mode == 2) {
    head.next = &first;
    return __list_add_valid_or_report(&last, &head, &head);
  }
  if (mode == 3) {
    head.prev = &first;
    return __list_add_valid(&last, &head, &head);
  }
  if (mode == 4)
    return __list_del_entry_valid(&first);
  if (mode == 5)
    return __list_del_entry_valid_or_report((struct node *)~7UL);
  if (mode == 6)
    return __list_del_entry_valid((struct node *)0x1000UL);
  if (mode == 7)
    return __list_add_valid(&last, &head, (struct node *)1UL);

  if (!__list_add_valid(&first, &head, &head) || head.next != &head ||
      head.prev != &head || first.next || first.prev)
    return 1;
  first.prev = first.next = &head;
  head.prev = head.next = &first;
  if (!__list_add_valid_or_report(&last, &first, &head))
    return 2;
  last.prev = &first;
  last.next = &head;
  first.next = head.prev = &last;
  if (mode == 8)
    head.next = &last;
  if (mode == 9)
    last.prev = &head;
  if (!__list_del_entry_valid(&first) || first.next != &last ||
      first.prev != &head || head.next != &first || last.prev != &first)
    return 3;
  first.prev->next = first.next;
  first.next->prev = first.prev;
  if (!__list_del_entry_valid_or_report(&last))
    return 4;
  last.prev->next = last.next;
  last.next->prev = last.prev;
  if (head.next != &head || head.prev != &head)
    return 5;
  return head.guard + first.guard + last.guard;
}
