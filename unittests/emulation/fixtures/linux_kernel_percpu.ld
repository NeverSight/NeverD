ENTRY(boot_only)
PHDRS {
  code PT_LOAD FLAGS(5);
  percpu PT_LOAD FLAGS(6);
  data PT_LOAD FLAGS(6);
}
SECTIONS {
  . = kernel_base;
  .text : AT(0x100000) { *(.text) } :code
  .init.text : { *(.init.text) } :code
  __ex_table : { *(__ex_table) } :code
  __ksymtab : { *(__ksymtab) } :code
  __kcrctab : { *(__kcrctab) } :code
  __ksymtab_strings : { *(__ksymtab_strings) } :code
  .BTF : { *(.BTF) } :code
  .data..percpu per_cpu_base : AT(0x101000) { . += 64; *(.data..percpu) } :percpu
  .data kernel_base + 0x2000 : AT(0x102000) { *(.data) } :data
}
