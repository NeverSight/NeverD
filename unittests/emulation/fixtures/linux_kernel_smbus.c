//===- linux_kernel_smbus.c - Standalone driver bus observations ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char u8;
typedef unsigned short u16;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_bus\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct i2c_client;
typedef const struct i2c_client *Client;
extern int i2c_smbus_read_byte(Client);
extern int i2c_smbus_write_byte(Client, u8);
extern int i2c_smbus_read_byte_data(Client, u8);
extern int i2c_smbus_write_byte_data(Client, u8, u8);
extern int i2c_smbus_read_word_data(Client, u8);
extern int i2c_smbus_write_word_data(Client, u8, u16);
extern int i2c_smbus_read_block_data(Client, u8, u8 *);
extern int i2c_smbus_write_block_data(Client, u8, u8, const u8 *);
extern int i2c_smbus_read_i2c_block_data(Client, u8, u8, u8 *);
extern int i2c_smbus_write_i2c_block_data(Client, u8, u8, const u8 *);

Word guest_sensor(Client Bus, u8 Command) {
  int Value = i2c_smbus_read_word_data(Bus, Command);
  if (Value < 0)
    return Value;
  return __builtin_bswap16((u16)Value);
}

Word guest_receive(Client Bus, u8 *Buffer) {
  return i2c_smbus_read_block_data(Bus, 1, Buffer);
}

Word guest_transmit(Client Bus, u8 *Buffer) {
  return i2c_smbus_write_i2c_block_data(Bus, 1, 2, Buffer);
}

Word guest_bus(Client Bus) {
  int Byte = i2c_smbus_read_byte(Bus);
  if (Byte != 0xeb || i2c_smbus_write_byte(Bus, Byte))
    return 1;
  int Config = i2c_smbus_read_byte_data(Bus, 0x88);
  if (Config != 0xf3 || i2c_smbus_write_byte_data(Bus, 0x89, Config & 0x7f))
    return 2;
  Word Sample = guest_sensor(Bus, 2);
  if (Sample != 0x80ff || i2c_smbus_write_word_data(Bus, 3, Sample))
    return 3;
  u8 Bytes[34];
  Bytes[0] = 0xa5;
  Bytes[4] = 0xb6;
  Bytes[33] = 0xc7;
  if (i2c_smbus_read_block_data(Bus, 4, Bytes + 1) != 3 || Bytes[1] != 0x81 ||
      Bytes[2] != 0xfe || Bytes[3] != 0x23 || Bytes[0] != 0xa5 ||
      Bytes[4] != 0xb6 ||
      i2c_smbus_write_block_data(Bus, 5, 3, Bytes + 1) != -121)
    return 4;
  if (i2c_smbus_read_i2c_block_data(Bus, 6, 6, Bytes + 1) != 3 ||
      Bytes[1] != 0xff || Bytes[2] != 0xdc || Bytes[3] != 0x7c ||
      Bytes[4] != 0xb6 || i2c_smbus_write_i2c_block_data(Bus, 7, 3, Bytes + 1))
    return 5;
  if (guest_sensor(Bus, 8) != (Word)-5 ||
      i2c_smbus_read_block_data(Bus, 9, Bytes + 1) != -6 || Bytes[1] != 0xff ||
      Bytes[2] != 0xdc || Bytes[3] != 0x7c || Bytes[4] != 0xb6)
    return 6;
  if (i2c_smbus_read_i2c_block_data(Bus, 10, 255, Bytes + 1) != 32 ||
      Bytes[0] != 0xa5 || Bytes[1] || Bytes[32] != 31 || Bytes[33] != 0xc7 ||
      i2c_smbus_write_block_data(Bus, 11, 101, Bytes + 1))
    return 7;
  if (i2c_smbus_read_byte_data(Bus, 12) != -121 ||
      i2c_smbus_write_word_data(Bus, 13, 0xfedf) != -6)
    return 8;
  return 42;
}
