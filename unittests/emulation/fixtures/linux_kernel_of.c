//===- linux_kernel_of.c - Device tree property reads --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char U8;
typedef unsigned short U16;
typedef unsigned U32;
typedef unsigned long long U64;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_of\0depends=\0"
                  "alias=of:N*T*Cboard,v2C*\0alias=of:N*T*Cboard,v1\0"
                  "firmware=fixture/sensor.bin";
section(".gnu.linkonce.this_module") Word descriptor;

#define DEV ((void *)0x5a00)
#define FW ((void *)0x5b00)
#define NODE ((void *)0x5c00)

extern _Bool device_property_present(void *, const char *);
extern _Bool device_property_read_bool(void *, const char *);
extern _Bool fwnode_property_present(void *, const char *);
extern _Bool fwnode_property_read_bool(void *, const char *);
extern _Bool of_property_read_bool(void *, const char *);
extern int of_property_count_elems_of_size(void *, const char *, int);
extern int of_property_read_u32_index(void *, const char *, U32, U32 *);
extern int of_property_read_u64_index(void *, const char *, U32, U64 *);

#define declare(bits)                                                          \
  extern int device_property_read_u##bits##_array(void *, const char *,        \
                                                  U##bits *, Word);            \
  extern int fwnode_property_read_u##bits##_array(void *, const char *,        \
                                                  U##bits *, Word);            \
  extern int of_property_read_variable_u##bits##_array(void *, const char *,   \
                                                       U##bits *, Word, Word)
declare(8);
declare(16);
declare(32);
declare(64);

Word guest_properties(void) {
  U8 b[8];
  U16 h[4] = {0, 0, 0xdead, 0xbeef};
  U32 w[2];
  U64 q;
  if (!device_property_present(DEV, "enabled") ||
      !device_property_read_bool(DEV, "enabled") ||
      !fwnode_property_present(FW, "cells") ||
      !fwnode_property_read_bool(FW, "enabled") ||
      !of_property_read_bool(NODE, "enabled") ||
      device_property_present(DEV, "absent"))
    return 1;
  if (device_property_read_u8_array(DEV, "enabled", 0, 0) ||
      fwnode_property_read_u16_array(FW, "cells", 0, 0) != 4 ||
      device_property_read_u32_array(DEV, "cells", 0, 0) != 2 ||
      fwnode_property_read_u64_array(FW, "cells", 0, 0) != 1 ||
      of_property_count_elems_of_size(NODE, "cells", 2) != 4)
    return 2;
  if (device_property_read_u8_array(DEV, "cells", b, 8) || b[0] != 1 ||
      b[7] != 0x42 || fwnode_property_read_u16_array(FW, "cells", h, 2) ||
      h[0] != 0x0102 || h[1] != 0x0304 || h[2] != 0xdead || h[3] != 0xbeef)
    return 3;
  if (device_property_read_u32_array(DEV, "cells", w, 2) ||
      w[0] != 0x01020304 || w[1] != 0x80ff0042 ||
      fwnode_property_read_u64_array(FW, "cells", &q, 1) ||
      q != 0x0102030480ff0042ULL)
    return 4;
  if (of_property_read_variable_u8_array(NODE, "cells", b, 1, 8) != 8 ||
      of_property_read_variable_u16_array(NODE, "cells", h, 1, 0) != 1 ||
      h[0] != 0x0102 || h[2] != 0xdead ||
      of_property_read_variable_u32_array(NODE, "cells", w, 1, 3) != 2 ||
      w[1] != 0x80ff0042 ||
      of_property_read_variable_u64_array(NODE, "cells", &q, 1, 1) != 1 ||
      q != 0x0102030480ff0042ULL)
    return 5;
  if (of_property_read_u32_index(NODE, "cells", 1, w) || w[0] != 0x80ff0042 ||
      of_property_read_u64_index(NODE, "cells", 0, &q) ||
      q != 0x0102030480ff0042ULL)
    return 6;
  if (device_property_read_u16_array(DEV, "odd", 0, 0) != -22 ||
      of_property_count_elems_of_size(NODE, "odd", 4) != -22 ||
      of_property_read_variable_u16_array(NODE, "odd", h, 1, 3) != 2 ||
      h[0] != 0xff || h[1] != 0x0204 || h[2] != 0xdead)
    return 7;
  if (fwnode_property_read_u8_array(FW, "absent", b, 1) != -22 ||
      device_property_read_u16_array(DEV, "enabled", h, 1) != -75 ||
      fwnode_property_read_u32_array(FW, "cells", w, 3) != -75 ||
      device_property_read_u64_array(DEV, "cells", &q, 2) != -75 ||
      of_property_read_variable_u32_array(NODE, "cells", w, 1, 1) != -75 ||
      of_property_read_u32_index(NODE, "cells", 2, w) != -75 ||
      w[0] != 0x80ff0042 || h[0] != 0xff || q != 0x0102030480ff0042ULL)
    return 8;
  return 42;
}

int guest_property_buffer(void *device, U32 *out, Word count) {
  return device_property_read_u32_array(device, "cells", out, count);
}

int guest_property_name(void *device, const char *name) {
  return device_property_present(device, name);
}

int guest_property_index(U32 index, U64 *out) {
  return of_property_read_u64_index(NODE, "cells", index, out);
}

int guest_property_count(int size) {
  return of_property_count_elems_of_size(NODE, "cells", size);
}

int guest_sensor(void *device) {
  U32 gain;
  if (!device_property_read_bool(device, "enabled"))
    return -19;
  int result = device_property_read_u32_array(device, "gain", &gain, 1);
  return result ? result : (int)gain;
}

extern const void *of_get_property(void *, const char *, int *);
extern int of_property_read_string(void *, const char *, const char **);
extern int of_property_read_string_helper(void *, const char *, const char **,
                                          Word, int);
extern int of_property_match_string(void *, const char *, const char *);
#define STRING_HELPERS(api)                                                    \
  extern int api##_property_read_string(void *, const char *, const char **);  \
  extern int api##_property_read_string_array(void *, const char *,            \
                                              const char **, Word);            \
  extern int api##_property_match_string(void *, const char *, const char *)
STRING_HELPERS(device);
STRING_HELPERS(fwnode);

int guest_tree_strings(void) {
  int length = -1;
  const char *data = of_get_property(NODE, "colors", &length);
  if (!data || length != 14 || data[5] != 'b' || data[13] != 0 ||
      of_get_property(NODE, "missing", &length) || length != 14 ||
      !of_get_property(NODE, "flag", &length) || length ||
      of_get_property(NODE, "colors", 0) != data)
    return 1;
  const char *s = 0, *values[4] = {0};
  if (of_property_read_string(NODE, "colors", &s) || s != data ||
      of_property_read_string(NODE, "missing", &s) != -22 || s != data ||
      of_property_read_string_helper(NODE, "colors", 0, 0, 1) != 3 ||
      of_property_read_string_helper(NODE, "colors", values, 2, 1) != 2 ||
      values[0] != data + 4 || *values[0] || values[1] != data + 5 ||
      values[1][3] != 'e' || values[2] ||
      of_property_read_string_helper(NODE, "colors", &s, 1, 4) != -61 ||
      s != data)
    return 2;
  if (device_property_read_string(DEV, "colors", &s) || s != data ||
      fwnode_property_read_string(FW, "colors", &s) || s != data ||
      fwnode_property_read_string_array(FW, "colors", 0, 0) != 4 ||
      device_property_read_string_array(DEV, "colors", values, 4) != 4 ||
      values[0] != data || values[1] != data + 4 || values[2] != data + 5 ||
      values[3] != data + 10 ||
      device_property_read_string_array(DEV, "colors", &s, 0) != -61 ||
      s != data)
    return 3;
  if (of_property_match_string(NODE, "colors", "red") != 0 ||
      fwnode_property_match_string(FW, "colors", "") != 1 ||
      device_property_match_string(DEV, "colors", "blue") != 2 ||
      device_property_match_string(DEV, "colors", "Blue") != -61 ||
      of_property_match_string(NODE, "missing", "red") != -22)
    return 4;
  return 42;
}

int guest_partial_strings(void) {
  const char *s = 0, *values[2] = {0};
  if (of_property_read_string(NODE, "broken", &s) || s[0] != 'a' || s[1] ||
      of_property_match_string(NODE, "broken", "a") != 0 ||
      of_property_match_string(NODE, "broken", "b") != -84 ||
      device_property_match_string(DEV, "broken", "a") != -84 ||
      fwnode_property_read_string_array(FW, "broken", 0, 1) != -84)
    return 1;
  if (of_property_read_string_helper(NODE, "broken", values, 1, 0) != 1 ||
      values[0] != s || values[1])
    return 2;
  values[0] = 0;
  if (fwnode_property_read_string_array(FW, "broken", values, 2) != -84 ||
      values[0] != s || values[1] ||
      of_property_read_string(NODE, "unterminated", &s) != -84 ||
      values[0] != s)
    return 3;
  return 42;
}

int guest_flag_string(void) {
  const char *s = 0;
  if (of_property_read_string_helper(NODE, "flag", &s, 1, 0) != -61 ||
      device_property_read_string(DEV, "flag", &s) != -61 || s)
    return 1;
  return -of_property_read_string(NODE, "flag", &s);
}

int guest_overwrite_property(void) {
  void *p = (void *)of_get_property(NODE, "colors", 0);
  return device_property_read_u8_array(DEV, "colors", p, 1);
}

int guest_string_range(const char **out, Word count, int skip) {
  return of_property_read_string_helper(NODE, "colors", out, count, skip);
}
