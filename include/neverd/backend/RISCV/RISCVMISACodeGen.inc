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
inline constexpr char MISACBegin[] =
    "#if defined(__clang__)\n"
    "#pragma clang attribute "
    "push(__attribute__((target(\"arch=" NEVERD_MISA_FEATURES
    "\"))), apply_to = function)\n"
    "#else\n#pragma GCC push_options\n#pragma GCC "
    "target(\"arch=" NEVERD_MISA_FEATURES "\")\n#endif\n";
inline constexpr char MISACEnd[] =
    "#if defined(__clang__)\n#pragma clang attribute pop\n"
    "#else\n#pragma GCC pop_options\n#endif\n";
#undef NEVERD_MISA_FEATURES
