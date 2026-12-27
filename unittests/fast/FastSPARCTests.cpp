//===- FastSPARCTests.cpp - Fast decompile route on SPARC -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled SPARC64 image: what
/// differs there from the other machines. Every transfer runs the
/// instruction after it, in its delay slot, first; an annulled branch runs
/// it only where it is taken; `save` and `restore` shift the register
/// window, and V9's RETURN runs its slot in the caller's window; GCC's
/// get-PC helper adds the address of its call to the register that finds
/// the global offset table; and a PLT entry, which the dynamic linker
/// writes, shares its segment with that table.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr uint32_t Words[] = {
    0x90024008, // 0x401000 add: add %o1, %o0, %o0
    0x81c3e008, //   retl
    0x913a2000, //   sra %o0, 0, %o0
    0x01000000, //   nop
    0x80a22000, // 0x401010 pick: cmp %o0, 0
    0x22480004, //   be,a %icc, taken
    0x92102005, //   mov 5, %o1
    0x81c3e008, //   retl
    0x90100009, //   mov %o1, %o0
    0x81c3e008, // taken: retl
    0x90026001, //   add %o1, 1, %o0
    0x9de3bf50, // 0x40102c callit: save %sp, -176, %sp
    0x90100018, //   mov %i0, %o0
    0x7ffffff3, //   call add
    0x92102007, //   mov 7, %o1
    0xb0022001, //   add %o0, 1, %i0
    0xb13e2000, //   sra %i0, 0, %i0
    0x81c7e008, //   ret
    0x81e80000, //   restore
    0x9de3bf50, // 0x40104c leaves: save %sp, -176, %sp
    0x90100018, //   mov %i0, %o0
    0x7fffffeb, //   call add
    0x92102003, //   mov 3, %o1
    0x81cfe008, //   return %i7 + 8
    0x90022002, //   add %o0, 2, %o0
    0x81c3e008, // 0x401064 thunk: retl
    0xae03c017, //   add %o7, %l7, %l7
    0x9de3bf50, // 0x40106c usesgot: save %sp, -176, %sp
    0x2f000007, //   sethi %hi(0x403000 - 0x401074), %l7
    0x7ffffffc, //   call thunk
    0xae05e38c, //   add %l7, %lo(0x403000 - 0x401074), %l7
    0xd05de008, //   ldx [%l7 + 8], %o0
    0x40000400, //   call 0x402080, fflush's PLT entry
    0xd05a0000, //   ldx [%o0], %o0
    0x81c7e008, //   ret
    0x91ea2000, //   restore %o0, 0, %o0
    0x8143e002, // 0x401090 fence: membar #StoreLoad
    0x81c3e008, //   retl
    0x01000000, //   nop
    0x9de3bf50, // 0x40109c tail: save %sp, -176, %sp
    0x90100018, //   mov %i0, %o0
    0x7fffffd7, //   call add
    0x93ea2003, //   restore %o0, 3, %o1
    0x80a22003, // 0x4010ac dispatch: cmp %o0, 3
    0x1868000f, //   bgu %xcc, other
    0x912a3002, //   sllx %o0, 2, %o0
    0x03001004, //   sethi %hi(table), %g1
    0x821060f4, //   or %g1, %lo(table), %g1
    0xc4404008, //   ldsw [%g1 + %o0], %g2
    0x81c04002, //   jmp %g1 + %g2
    0x01000000, //   nop
    0x81c3e008, // 0x4010cc: retl
    0x9010200a, //   mov 10, %o0
    0x81c3e008, // 0x4010d4: retl
    0x9010200b, //   mov 11, %o0
    0x81c3e008, // 0x4010dc: retl
    0x9010200c, //   mov 12, %o0
    0x81c3e008, // 0x4010e4: retl
    0x9010200d, //   mov 13, %o0
    0x81c3e008, // other: retl
    0x90102000, //   mov 0, %o0
    0xffffffd8, // 0x4010f4 table: the cases less the table's address
    0xffffffe0, //
    0xffffffe8, //
    0xfffffff0, //
};

constexpr va_t Add = 0x401000, Pick = 0x401010, CallIt = 0x40102c,
               Leaves = 0x40104c, Thunk = 0x401064, UsesGOT = 0x40106c,
               Fence = 0x401090, Tail = 0x40109c, Dispatch = 0x4010ac;
constexpr va_t PLT = 0x402000, FflushEntry = 0x402080, GOT = 0x403000,
               StdoutSlot = 0x403008;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::SPARC64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Add;
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 4; K-- > 0;)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  // The dynamic linker writes the PLT's instructions, so it lies in a
  // segment the image can write and run, with the GOT. Its entry for
  // fflush holds the lazy binding's `sethi (. - PLT), %g1; ba,a PLT + 32`.
  Segment Data;
  Data.Name = ".plt";
  Data.VA = PLT;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable |
               SegmentFlags::Executable;
  Data.Data.assign(GOT + 16 - PLT, 0);
  constexpr uint32_t Lazy[] = {0x03000080, 0x306fffe7};
  for (size_t I = 0; I < std::size(Lazy); ++I)
    for (unsigned K = 4; K-- > 0;)
      Data.Data[FflushEntry - PLT + 4 * I + (3 - K)] =
          static_cast<uint8_t>(Lazy[I] >> (8 * K));
  Data.Size = Data.FileSz = Data.Data.size();
  Data.FileOff = PLT - Image.Base;
  Image.Segments.push_back(Data);
  const auto AddSection = [&](const char *Name, va_t VA, uint64_t Size,
                              SegmentFlags Flags) {
    Section Sec;
    Sec.Name = Name;
    Sec.VA = VA;
    Sec.Size = Sec.FileSz = Size;
    Sec.FileOff = VA - Image.Base;
    Sec.Flags = Flags;
    Image.Sections.push_back(Sec);
  };
  AddSection(".plt", PLT, 0x100, Data.Flags);
  AddSection(".got", GOT, 16, SegmentFlags::Readable | SegmentFlags::Writable);
  Image.Imports.push_back({"libc.so.6", "fflush", 0, 0});
  EXPECT_TRUE(Image.recordImportStub(FflushEntry, Image.Imports.size() - 1));
  // A slot of the GOT is storage, though its segment also holds code.
  EXPECT_TRUE(Image.recordImportStorageSlot(StdoutSlot, "stdout", 0,
                                            ImportStorageEvidence::LoaderBind));
  return Image;
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(), {{Add, "add"},
                                              {Pick, "pick"},
                                              {CallIt, "callit"},
                                              {Leaves, "leaves"},
                                              {Thunk, "thunk"},
                                              {UsesGOT, "usesgot"},
                                              {Fence, "fence"},
                                              {Tail, "tail"},
                                              {Dispatch, "dispatch"}});
}

// A leaf function returns with `retl`, whose delay slot runs first: here
// it extends the low word of the sum.
TEST(FastSPARC, ALeafRunsTheDelaySlotOfItsReturn) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "add");
  EXPECT_NE(Text.find("return (uint32_t)(o1 + o0);"), std::string::npos) << Out;
}

// An annulled branch runs its slot only where it is taken: the path that
// goes on returns the second argument as it came.
TEST(FastSPARC, AnAnnulledBranchRunsItsSlotOnlyWhereItIsTaken) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "pick");
  EXPECT_NE(Text.find("return 6;"), std::string::npos) << Out;
  EXPECT_NE(Text.find("return o1;"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("return 5;"), std::string::npos) << Out;
}

// A call passes the outgoing registers its delay slot sets too, and the
// result `restore` hands back is the caller's %o0.
TEST(FastSPARC, ACallPassesTheArgumentItsDelaySlotSets) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "callit");
  EXPECT_NE(Text.find("return (uint32_t)(add(o0, 7) + 1);"), std::string::npos)
      << Out;
}

// V9's RETURN goes back to the caller's window before its slot runs: the
// slot adds to the caller's %o0, the incoming argument, and the callee's
// result is lost with its window.
TEST(FastSPARC, ReturnRunsItsSlotInTheCallersWindow) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "leaves");
  EXPECT_NE(Text.find("add(o0, 3);"), std::string::npos) << Out;
  EXPECT_NE(Text.find("return o0 + 2;"), std::string::npos) << Out;
}

// A call of the get-PC helper adds its own address to %l7, which then
// holds the GOT's: the slot read from there is the one bound to stdout,
// and the call of the PLT entry calls fflush. The helper itself is left
// out.
TEST(FastSPARC, TheGetPCHelperFindsTheGlobalOffsetTable) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "usesgot");
  EXPECT_NE(Text.find("return fflush(*(uint64_t *)&stdout);"),
            std::string::npos)
      << Out;
  EXPECT_EQ(Text.find("thunk"), std::string::npos) << Out;
  EXPECT_NE(Out.find("thunk at 0x401064 is left out: it only adds the "
                     "address it was called from to a register"),
            std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("sub_402080"), std::string::npos) << Out;
}

// A call whose delay slot is `restore` enters the callee in the caller's
// window, so the callee returns for this function: a tail call, whose
// arguments the restore leaves in the caller's registers.
TEST(FastSPARC, ACallThatRestoresIsATailCall) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "tail");
  EXPECT_NE(Text.find("return add(o0, o0 + 3); // jumps there"),
            std::string::npos)
      << Out;
}

// GCC keeps a table of offsets from it in .text, and the delay slot of the
// branch that guards it scales the index: the jump's block adds the offset
// alone. The table is read with the index the guard bounds.
TEST(FastSPARC, ReadsATableOfOffsetsWhoseIndexADelaySlotScales) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "dispatch");
  EXPECT_NE(Text.find("switch (o0 >> 2) {"), std::string::npos) << Out;
  EXPECT_NE(Text.find("case 3:\n        return 0xd;"), std::string::npos)
      << Out;
  EXPECT_EQ(Text.find("runtime target"), std::string::npos) << Out;
}

// MEMBAR orders memory: it is written, not dropped.
TEST(FastSPARC, ABarrierIsKept) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "fence");
  EXPECT_NE(Text.find("neverd_sparc_barrier"), std::string::npos) << Out;
}

} // namespace
