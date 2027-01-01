ENTRY(boot_only)
PHDRS {
  code PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}
SECTIONS {
  . = kernel_base;
  .text : { *(.text) } :code
  .init.text : { *(.init.text) } :code
  __ex_table : { *(__ex_table) } :code
  .altinstructions : { *(.altinstructions) } :code
  __ksymtab : { *(__ksymtab) } :code
  __kcrctab : { *(__kcrctab) } :code
  __ksymtab_strings : { *(__ksymtab_strings) } :code
  . = ALIGN(4096);
  .data : { *(.data) } :data
  .bss : { *(.bss) } :data
}
