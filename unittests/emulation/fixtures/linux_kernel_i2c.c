//===- linux_kernel_i2c.c - Synchronous I2C adapter and client calls ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char u8;
typedef unsigned short u16;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_i2c\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct i2c_msg {
  u16 addr, flags, len;
  u8 *buf;
};
struct i2c_adapter;
struct i2c_client;
extern int i2c_transfer(struct i2c_adapter *, struct i2c_msg *, int);
extern int __i2c_transfer(struct i2c_adapter *, struct i2c_msg *, int);
extern int i2c_transfer_buffer_flags(const struct i2c_client *, u8 *, int, u16);

Word guest_i2c(struct i2c_adapter *Bus, const struct i2c_client *Client) {
  u8 Data[36];
  Data[0] = 0x98;
  Data[1] = 0xe1;
  Data[3] = 0xad;
  struct i2c_msg Msg[2] = {{0x4a, 0, 1, Data + 1}, {0x4a, 1, 2, Data + 1}};
  if (i2c_transfer(Bus, Msg, 2) != 2 || Data[1] != 0x80 || Data[2] != 0x21 ||
      Data[0] != 0x98 || Data[3] != 0xad)
    return 1;
  u8 Flag = 0;
  Msg[0] = (struct i2c_msg){0x312, 0x211, 1, &Flag};
  Msg[1] = (struct i2c_msg){0x312, 0x8411, 2, Data + 1};
  Data[6] = 0x7b;
  if (__i2c_transfer(Bus, Msg, 2) != 2 || Flag != 0x81 || Msg[0].len != 1 ||
      Msg[1].len != 5 || Data[0] != 0x98 || Data[1] != 3 || Data[2] != 0xff ||
      Data[3] != 0x12 || Data[4] != 0x25 || Data[5] != 0x40 || Data[6] != 0x7b)
    return 2;
  if (i2c_transfer_buffer_flags(Client, Data + 2, 3, 0x200) != 3 ||
      i2c_transfer_buffer_flags(Client, Data + 2, 3, 1) != 3 ||
      Data[2] != 0xab || Data[3] != 0x52 || Data[4] != 0 || Data[5] != 0x40)
    return 3;
  Msg[1].len = 2;
  if (i2c_transfer(Bus, Msg, 2) != 1 || Flag != 0x75 || Data[2] != 0xab ||
      Msg[1].len != 2)
    return 4;
  if (i2c_transfer_buffer_flags(Client, Data + 2, 3, 1) != -121 ||
      i2c_transfer_buffer_flags(Client, Data + 2, 3, 1) || Data[2] != 0xab ||
      Data[3] != 0x52 || Data[4])
    return 5;
  Msg[0] = (struct i2c_msg){0x4a, 0, 0, (u8 *)0};
  if (i2c_transfer(Bus, Msg, 1) != 1 || i2c_transfer(Bus, Msg, 1) != -6)
    return 6;
  return 42;
}

Word guest_i2c_array(struct i2c_adapter *Bus, struct i2c_msg *Msgs, int N) {
  return i2c_transfer(Bus, Msgs, N);
}

Word guest_i2c_buffer(const struct i2c_client *Client, u8 *Buf, int N,
                      u16 Flags) {
  return i2c_transfer_buffer_flags(Client, Buf, N, Flags);
}

u8 i2c_result[40] = {0xab, 0xcd};
Word guest_i2c_pair(struct i2c_adapter *Bus, Word Mode) {
  struct i2c_msg Msg[2] = {{0x20, 1, 2, i2c_result},
                           {0x21, 1, 2, i2c_result + 2}};
  if (Mode == 1)
    Msg[1].buf = (u8 *)1;
  if (Mode == 2)
    Msg[1].buf = i2c_result + 1;
  if (Mode == 3 || Mode == 4)
    Msg[1].flags = 0;
  if (Mode == 3)
    Msg[1].buf = i2c_result;
  if (Mode == 5)
    Msg[1].buf = (u8 *)Msg;
  return i2c_transfer(Bus, Msg, 2);
}
