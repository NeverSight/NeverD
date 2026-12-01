SECTIONS {
  . = 0x120000000 + SIZEOF_HEADERS;
  .note.ABI-tag : { *(.note.ABI-tag) }
  .text ALIGN(CONSTANT(MAXPAGESIZE)) : { *(.text .text.*) }
  .tdata ALIGN(CONSTANT(MAXPAGESIZE)) : { *(.tdata .tdata.*) }
  .data ALIGN(CONSTANT(MAXPAGESIZE)) : { *(.data) }
}
ASSERT(__start > 0xffffffff && calc > 0xffffffff &&
       ADDR(.eh_frame) > 0xffffffff && ADDR(.gcc_except_table) > 0xffffffff,
       "n64 code and exception tables must be above 4 GiB")
