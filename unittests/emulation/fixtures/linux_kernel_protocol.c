//===- linux_kernel_protocol.c - Protocol registration identities -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_protocol\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern int lowpan_nhc_add(const void *);
extern void lowpan_nhc_del(const void *);
extern unsigned char get_random_u8(void);

struct legacy_nhc {
  Word node[3];
  const char *name;
  unsigned char next;
  Word size;
  unsigned char *id, *mask;
  Word length;
  void (*setup)(struct legacy_nhc *);
  Word operations[2];
};
static unsigned char id_bytes[8];
static volatile Word setup_count, scenario;
static void setup_id(struct legacy_nhc *p) {
  ++setup_count;
  if (scenario == 10)
    lowpan_nhc_add(p);
  if (scenario == 11)
    while (scenario == 11) {
    }
  p->id[0] = get_random_u8();
  p->mask[0] = 0xf8;
  if (scenario == 7)
    p->next = 6;
}
static void unexpected(struct legacy_nhc *p) { p->id[0] = 1; }
static struct legacy_nhc old_header = {
    .name = "demo",
    .next = 17,
    .size = 8,
    .id = id_bytes,
    .mask = id_bytes + 1,
    .length = 1,
    .setup = setup_id,
};
static const Word header[6] = {0, 17, 8, 0xf8f0};
static const Word duplicate_header[6] = {1, 17, 8, 0xf8f0};

Word guest_header(Word mode) {
  if (mode == 1 || mode == 12) {
    int rc = lowpan_nhc_add(header);
    if (rc)
      return -rc;
    if (mode == 12)
      lowpan_nhc_add(duplicate_header);
    lowpan_nhc_del(header);
    return 42;
  }
  scenario = mode;
  if (mode == 3)
    old_header.setup = unexpected;
  if (mode == 4)
    old_header.mask = old_header.id;
  if (mode == 5)
    old_header.length = 2;
  if (mode == 6)
    old_header.next = 1;
  if (mode == 9)
    old_header.id = 0;
  int rc = lowpan_nhc_add(&old_header);
  if (setup_count != 1 || id_bytes[0] != 0xf0 || id_bytes[1] != 0xf8)
    return 99;
  if (rc)
    return -rc;
  lowpan_nhc_del(&old_header);
  return 42;
}

extern int sock_diag_register(const void *);
extern void sock_diag_unregister(const void *);
extern int ppp_register_compressor(void *);
extern void ppp_unregister_compressor(void *);
extern int tty_register_ldisc(void *);
extern void tty_unregister_ldisc(void *);
extern int rtnl_link_register(void *);
extern void rtnl_link_unregister(void *);
extern int ieee80211_rate_control_register(const void *);
extern void ieee80211_rate_control_unregister(const void *);

static const Word old_diag[4] = {30};
static const Word diag[5] = {(Word)&__this_module, 30};
static Word codec[16] = {26, [14] = (Word)&__this_module};
static Word discipline[20] = {(Word) "demo", 17};
static Word link[26];
static const Word rate[4] = {(Word) "demo"};

Word guest_protocols(Word mode) {
  const void *handler = mode == 1 ? (const void *)old_diag : diag;
  if (mode == 2)
    codec[14] = 0;
  if (mode == 3)
    discipline[1] = 0x111;
  int rc = sock_diag_register(handler);
  if (rc)
    return -rc;
  rc = ppp_register_compressor(codec);
  if (rc)
    goto drop_diag;
  rc = tty_register_ldisc(discipline);
  if (rc)
    goto drop_codec;
  rc = rtnl_link_register(link);
  if (rc)
    goto drop_discipline;
  rc = ieee80211_rate_control_register(rate);
  if (!rc)
    ieee80211_rate_control_unregister(rate);
  rtnl_link_unregister(link);
drop_discipline:
  if (mode == 4)
    discipline[1] = 1;
  tty_unregister_ldisc(discipline);
drop_codec:
  ppp_unregister_compressor(codec);
drop_diag:
  sock_diag_unregister(handler);
  return rc ? -rc : 42;
}

// net_proto_family uses an integer key for removal. 9P registers and removes
// p9_trans_module objects by address. None of their create callbacks may run.
extern int sock_register(const void *);
extern void sock_unregister(int);
extern void v9fs_register_trans(void *);
extern void v9fs_unregister_trans(void *);

static volatile Word opened;
static int create_socket(void) { return ++opened; }
static int create_tcp(void) {
  opened += 2;
  return opened;
}
static int create_fd(void) {
  opened += 3;
  return opened;
}
static Word family[3] = {24, (Word)create_socket, (Word)&__this_module};
static const Word other_family[3] = {24, (Word)create_socket,
                                     (Word)&__this_module};
static Word tcp_transport[13] = {
    [2] = (Word) "tcp", [5] = (Word)&__this_module, [6] = (Word)create_tcp};
static Word fd_transport[13] = {
    [2] = (Word) "fd", [5] = (Word)&__this_module, [6] = (Word)create_fd};

static Word compact_fd[12] = {
    [2] = (Word) "fd", [4] = (Word)&__this_module, [5] = (Word)create_fd};

Word guest_p9_family(Word mode) {
  if (mode == 1)
    family[2] = 0;
  if (mode == 2)
    family[1] = (Word)create_tcp;
  int rc = sock_register(family);
  if (rc)
    return -rc;
  if (mode == 3)
    return sock_register(other_family);
  v9fs_register_trans(tcp_transport);
  Word *fd = mode == 10 ? compact_fd : fd_transport;
  v9fs_register_trans(fd);
  if (mode == 4)
    tcp_transport[2] = (Word) "fd";
  if (mode == 5)
    fd_transport[6] = (Word)create_tcp;
  if (mode == 6)
    fd_transport[5] = 0;
  v9fs_unregister_trans(tcp_transport);
  v9fs_unregister_trans(fd);
  if (mode == 7)
    family[0] = 17;
  sock_unregister(mode == 8 ? 17 : 24);
  return 42 + opened;
}

// The module registers its own tables. A successful transaction leaves no
// socket, callback invocation or extra device once the module unwinds.
extern int register_netdevice_notifier(void *);
extern int unregister_netdevice_notifier(void *);
extern int can_proto_register(const void *);
extern void can_proto_unregister(const void *);
extern int proto_register(void *, int);
extern void proto_unregister(void *);
extern void dev_add_pack(void *);
extern void dev_remove_pack(void *);

struct socket_protocol {
  Word prefix[42];
  unsigned object_size;
  unsigned char reserved[44];
  Word *owner;
  char name[32];
  Word tail[3];
};
static struct socket_protocol raw_socket = {
    .object_size = 512, .owner = &__this_module, .name = "CAN_RAW"};
static struct socket_protocol datagram = {
    .object_size = 256, .owner = &__this_module, .name = "datagram"};
static int on_netdev(void) { return ++opened; }
static int receive_frame(void) { return ++opened; }
static Word observer[3] = {(Word)on_netdev};
static Word other_observer[3] = {(Word)on_netdev};
static Word raw_ops[28] = {29};
static Word raw_table[3] = {3 | 1UL << 32, (Word)raw_ops, (Word)&raw_socket};

Word guest_can(Word mode) {
  if (mode == 1)
    observer[0] = (Word)create_tcp;
  if (mode == 2)
    observer[1] = (Word)other_observer;
  int rc = register_netdevice_notifier(observer);
  if (rc)
    return -rc;
  if (mode == 3)
    return register_netdevice_notifier(other_observer);
  if (mode == 4)
    raw_table[0] = 3 | 2UL << 32;
  if (mode == 5)
    raw_table[1] = (Word)observer;
  if (mode == 6)
    raw_table[2] = (Word)&datagram;
  if (mode == 7)
    raw_ops[0] = 24;
  if (mode == 8)
    raw_socket.owner = 0;
  if (mode == 9)
    raw_socket.name[0] = 'X';
  if (mode == 10)
    raw_socket.object_size = 0;
  rc = can_proto_register(raw_table);
  if (!rc) {
    if (mode == 11)
      raw_socket.owner = 0;
    if (mode == 12)
      raw_table[0] = 2 | 1UL << 32;
    if (mode == 13)
      return proto_register(&raw_socket, 0);
    can_proto_unregister(raw_table);
  }
  if (mode == 14)
    observer[0] = (Word)create_tcp;
  if (unregister_netdevice_notifier(mode == 15 ? other_observer : observer))
    return 1;
  return rc ? -rc : 42 + opened;
}

// ETH_P_IEEE802154 (0x00f6) is stored in network byte order.
static Word packet[13] = {0xf600, 0, (Word)receive_frame};
static Word compact_packet[9] = {0xf600, 0, (Word)receive_frame};
Word guest_packet(Word mode) {
  Word *handler = mode == 1 ? compact_packet : packet;
  int rc = proto_register(&datagram, mode == 2 ? 0 : 1);
  if (rc)
    return -rc;
  if (mode == 3)
    handler[0] = 0xf6;
  if (mode == 4)
    handler[1] = (Word)raw_ops;
  if (mode == 5)
    handler[2] = (Word)create_tcp;
  dev_add_pack(handler);
  if (mode == 6)
    handler[2] = (Word)create_tcp;
  dev_remove_pack(mode == 7 ? compact_packet : handler);
  if (mode == 8)
    datagram.name[0] = 'X';
  proto_unregister(&datagram);
  return 42 + opened;
}
