/* AArch64 FEAT_MTE allocation-tag store/load probe. */

#define ADDRESS_MASK 0x00ffffffffffffffUL
#define STORE_TAG 0x0500000000000000UL
#define QUERY_TAG 0x0a00000000000000UL

__attribute__((noinline)) unsigned long
test_addg_immediates_a64(unsigned long address) {
  unsigned long result;
  __asm__ volatile("addg %0, %1, #48, #5" : "=r"(result) : "r"(address));
  return result;
}

__attribute__((noinline)) unsigned long
test_subg_immediates_a64(unsigned long address) {
  unsigned long result;
  __asm__ volatile("subg %0, %1, #112, #9" : "=r"(result) : "r"(address));
  return result;
}

__attribute__((noinline)) unsigned long
test_ldg_after_stg_a64(unsigned long address) {
  unsigned long tagged_store = (address & ADDRESS_MASK) | STORE_TAG;
  unsigned long tagged_query = (address & ADDRESS_MASK) | QUERY_TAG;
  unsigned long result;

  __asm__ volatile("stg %0, [%0]" : : "r"(tagged_store) : "memory");
  __asm__ volatile("ldg %0, [%1]" : "=r"(result) : "r"(tagged_query));
  return result;
}

/* The old tag source is distinct from the updated address. The last store
 * aliases both, as in the kernel's page-clearing loop. */
__attribute__((noinline)) unsigned long
test_tag_writeback_a64(unsigned long address, unsigned long source) {
  __asm__ volatile("stg %1, [%0], #16\n"
                   "stzg %1, [%0, #-32]!\n"
                   "st2g %1, [%0, #48]\n"
                   "stz2g %0, [%0], #32"
                   : "+&r"(address)
                   : "r"(source)
                   : "memory");
  return address;
}

__attribute__((noinline)) unsigned long test_tag_block_a64(unsigned long dest,
                                                           unsigned long source,
                                                           unsigned long tag) {
  unsigned long packed;
  __asm__ volatile("ldgm %0, [%2]\n"
                   "stgm %0, [%1]\n"
                   "stzgm %3, [%2]"
                   : "=&r"(packed)
                   : "r"(dest), "r"(source), "r"(tag)
                   : "memory");
  return packed;
}

/* Each IRG obtains a fresh tag, even if the first result is discarded. */
__attribute__((naked)) unsigned long test_irg_full_a64(unsigned long address,
                                                       unsigned long mask) {
  __asm__("irg x8, x0\n"
          "irg x0, x0, x1\n"
          "ret");
}

/* The OR overwrites all retained bits. Neither X8 nor X11 is an argument. */
__attribute__((naked)) unsigned long test_irg_tag_a64(void) {
  __asm__("irg x8, x8\n"
          "lsr x11, x8, #56\n"
          "mov x8, xzr\n"
          "orr w0, w11, #0xfffffff0\n"
          "mov x11, xzr\n"
          "ret");
}

/* One successor also uses the upper nibble inherited from the input. */
__attribute__((naked)) unsigned long test_irg_reuse_a64(unsigned long address) {
  __asm__("mov x8, x0\n"
          "irg x8, x8\n"
          "lsr x8, x8, #56\n"
          "orr w9, w8, #0xfffffff0\n"
          "cbz x0, 1f\n"
          "eor w9, w9, w8\n"
          "1: mov w0, w9\n"
          "ret");
}
