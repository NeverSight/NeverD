//===- PowerPCDescriptorEntry.inc - ELFv1 entry-register reads ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

// ld r3,0(r2); ld r4,0(r11); add r3,r3,r4; ld r4,0(r12); add r3,r3,r4;
// blr. A separate function at the end has an independently known descriptor.
constexpr uint32_t DescriptorEntryCode[] = {
    0xe8620000, 0xe88b0000, 0x7c632214, 0xe88c0000,
    0x7c632214, 0x4e800020, 0x4e800020,
};

// GNU ELFv1 caller and PLT veneer, with the descriptor slots at 0(r2)
// and 24(r2). The caller reloads its saved r2, then reads a global at 48(r2).
constexpr uint32_t DescriptorPLTCode[] = {
    0x7c0802a6, 0xf821ff91, 0x38630003, 0xf8010080, // mflr; stdu; addi; std
    0x48000021, 0xe8410028, 0xe8820030, 0x7c641a14, // bl veneer; ld; ld; add
    0x38210070, 0xe8010010, 0x7c0803a6, 0x4e800020, // addi; ld; mtlr; blr
    0xf8410028, 0xe9820000, 0x7d8903a6, 0xe8420008, 0x4e800420, // veneer
};
constexpr size_t DescriptorPLTStubOffset = 12 * sizeof(uint32_t);
constexpr uint32_t ShiftPLTTOC =
    0x38420018; // addi r2,r2,24 instead of addi r3,r3,3

// vsububs v2,v2,v3; blr.
constexpr uint32_t VectorResultCode[] = {0x10421e00, 0x4e800020};
