//===- linux_kernel_user_buffer.c - Guest file and copy helpers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char u8;
typedef long long Offset;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_user_buffer\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

extern long simple_read_from_buffer(void *, Word, Offset *, const void *, Word);
extern long simple_write_to_buffer(void *, Word, Offset *, const void *, Word);
extern long memory_read_from_buffer(void *, Word, Offset *, const void *, Word);
extern Word _copy_to_user(void *, const void *, Word);
extern Word _copy_from_user(void *, const void *, Word);
extern Word __copy_from_user(void *, const void *, Word);
#ifdef __aarch64__
extern Word __arch_copy_from_user(void *, const void *, Word);
extern Word __arch_copy_to_user(void *, const void *, Word);
#endif

Word guest_file_call(Word Mode, void *Dest, Word Limit, Offset *Pos,
                     const void *Source, Word Length) {
  if (Mode == 0)
    return simple_read_from_buffer(Dest, Limit, Pos, Source, Length);
  if (Mode == 1)
    return simple_write_to_buffer(Dest, Limit, Pos, Source, Length);
  if (Mode == 2)
    return memory_read_from_buffer(Dest, Limit, Pos, Source, Length);
  if (Mode == 3)
    return _copy_to_user(Dest, Source, Length);
  if (Mode == 4)
    return _copy_from_user(Dest, Source, Length);
#ifdef __aarch64__
  if (Mode == 6)
    return __arch_copy_to_user(Dest, Source, Length);
  if (Mode == 7)
    return __arch_copy_from_user(Dest, Source, Length);
#endif
  return __copy_from_user(Dest, Source, Length);
}

static const char Data[] = "KERNEL";
Offset guest_pos;
u8 guest_bytes[8] = {0xa5, 1, 2, 3, 4, 5, 6, 0xad};

Word guest_user_buffer(u8 *User, Word Size) {
  Offset Pos = 1;
  if (simple_read_from_buffer(User, 3, &Pos, Data, 6) != 3 || Pos != 4 ||
      simple_read_from_buffer(User + 3, 5, &Pos, Data, 6) != 2 || Pos != 6 ||
      simple_read_from_buffer(User + Size, 1, &Pos, Data, 6) || Pos != 6)
    return 1;
  Pos = 1;
  if (simple_write_to_buffer(guest_bytes, 6, &Pos, User, 7) != 5 || Pos != 6 ||
      guest_bytes[0] != 0xa5 || guest_bytes[1] != 'E' ||
      guest_bytes[2] != 'R' || guest_bytes[3] != 'N' || guest_bytes[4] != 'E' ||
      guest_bytes[5] != 'L' || guest_bytes[6] != 6)
    return 2;
  u8 *End = User + Size;
  if (_copy_to_user(End - 2, Data, 4) != 2 ||
      __copy_from_user(guest_bytes + 1, End - 2, 4) != 2 ||
      guest_bytes[1] != 'K' || guest_bytes[2] != 'E' || guest_bytes[3] != 'N' ||
      guest_bytes[4] != 'E')
    return 3;
  if (_copy_from_user(guest_bytes + 1, End - 2, 4) != 2 ||
      guest_bytes[1] != 'K' || guest_bytes[2] != 'E' || guest_bytes[3] ||
      guest_bytes[4] || guest_bytes[5] != 'L')
    return 4;
  Pos = 3;
  if (simple_write_to_buffer(guest_bytes, 7, &Pos, End - 2, 4) != 2 ||
      Pos != 5 || guest_bytes[3] != 'K' || guest_bytes[4] != 'E' ||
      guest_bytes[5] || guest_bytes[6] || guest_bytes[7] != 0xad)
    return 5;
  Pos = 1;
  if (simple_write_to_buffer(guest_bytes, 7, &Pos, End, 2) != -14 || Pos != 1 ||
      guest_bytes[1] || guest_bytes[2] || guest_bytes[3] != 'K')
    return 6;
  Pos = -1;
  if (simple_read_from_buffer(User, 0, &Pos, Data, 6) != -22 || Pos != -1)
    return 7;
  if (memory_read_from_buffer(guest_bytes + 1, 2, &guest_pos, Data, 6) != 2 ||
      guest_pos != 2 || guest_bytes[1] != 'K' || guest_bytes[2] != 'E')
    return 8;
  return 42;
}

Word guest_file_bad_position(u8 *User) {
  static const Offset ReadOnly = 1;
  return simple_read_from_buffer(User, 5, (Offset *)&ReadOnly, Data, 6);
}
