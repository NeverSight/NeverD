//===- RISCVMISACodeGen.inc - Code generation with variable IALIGN -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

// Zcb, Zcd and Zcf imply Zca. Leaving one enabled still lets the compiler
// shorten an ordinary instruction after the hart disables compressed fetch.
inline constexpr char MISAModuleFlag[] = "neverd.riscv.misa-write";
#define NEVERD_MISA_FEATURES "+zicsr,-c,-zca,-zcb,-zcd,-zcf"
inline constexpr char MISAFeatures[] = NEVERD_MISA_FEATURES;
// GCC 13 has no RISC-V target pragma. GAS makes the compression and linker
// relaxation decisions for its output, including ordinary sibling functions.
inline constexpr char MISACBegin[] =
    "#if defined(__clang__)\n"
    "#pragma clang attribute "
    "push(__attribute__((target(\"arch=" NEVERD_MISA_FEATURES
    "\"))), apply_to = function)\n"
    "#else\n__asm__(\".option norvc\\n\\t.option norelax\");\n#endif\n";
inline constexpr char MISACEnd[] =
    "#if defined(__clang__)\n#pragma clang attribute pop\n#endif\n";
#undef NEVERD_MISA_FEATURES
