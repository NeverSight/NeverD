//===- linux_kernel_fwbuf.c - Driver-owned firmware buffers -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_fwbuf\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct firmware {
  Word size;
  const unsigned char *data;
  void *priv;
};
extern int request_firmware_into_buf(const struct firmware **, const char *,
                                     void *, void *, Word);
extern int request_partial_firmware_into_buf(const struct firmware **,
                                             const char *, void *, void *, Word,
                                             Word);
extern void release_firmware(const struct firmware *);

#define DEVICE ((void *)0x5a00)
int guest_fwbuf(unsigned char *Data) {
  const struct firmware *First, *Chunk;
  if (request_firmware_into_buf(&First, "eeprom", DEVICE, Data + 1, 7) ||
      !First || First->size != 3 || First->priv || First->data != Data + 1 ||
      Data[0] != 0xa5 || Data[1] != 0 || Data[2] != 0x81 || Data[3] != 0xff ||
      Data[4] != 0xa5)
    return 1;
  if (request_partial_firmware_into_buf(&Chunk, "rom", DEVICE, Data + 3, 4,
                                        0x12345678) ||
      !Chunk || Chunk == First || Chunk->size != 2 || Chunk->data != Data + 3 ||
      First->data[2] != 0x0a || Data[4] != 0x80 || Data[5] != 0xa5)
    return 2;
  release_firmware(First);
  Data[3] = 42;
  if (Chunk->data[0] != 42)
    return 3;
  release_firmware(Chunk);
  Chunk = (void *)1;
  if (request_firmware_into_buf(&Chunk, "absent", DEVICE, Data, 8) != -2 ||
      Chunk || Data[7] != 0xa5)
    return 4;
  return Data[3];
}

int guest_fwbuf_request(const struct firmware **Output, unsigned char *Data,
                        Word Size, Word Offset) {
  return request_partial_firmware_into_buf(Output, "rom", DEVICE, Data, Size,
                                           Offset);
}
