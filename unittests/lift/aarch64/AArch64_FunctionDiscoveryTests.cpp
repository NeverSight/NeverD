//===- AArch64_FunctionDiscoveryTests.cpp - AArch64 entry discovery ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/low/FuncDetectorDetail.h"
#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/BinaryFormat/MachO.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

Section makeMachOSection(std::string Name, va_t VA, uint64_t Size,
                         bool ContainsInstructions) {
  Section Sec;
  Sec.Name = std::move(Name);
  Sec.SegmentName = "__TEXT";
  Sec.VA = VA;
  Sec.Size = Size;
  // Linked Mach-O sections inherit their segment's VM protections.  The
  // instruction attributes, not the RX permission, distinguish __text from
  // __const inside __TEXT.
  Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Sec.Type = llvm::MachO::S_REGULAR;
  if (ContainsInstructions)
    Sec.Type |= llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
  return Sec;
}

TEST(AArch64FunctionDiscovery,
     SourceCallbackNeedsTheArgumentAndAnIsolatedExit) {
  constexpr va_t Entry = 0x1000;
  constexpr va_t Target = Entry + 0x20;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = Img.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.VA = Entry;
  Text.Size = 0x30;
  Text.Data.assign(Text.Size, 0);
  Img.Segments.push_back(std::move(Text));
  auto Put = [&](size_t Offset, uint32_t Word) {
    writeLE<uint32_t>(Img.Segments[0].Data.data() + Offset, Word);
  };
  Put(0, 0x90000008);  // adrp x8, 0x1000
  Put(4, 0x91008100);  // add x0, x8, #0x20
  Put(8, 0x94000002);  // bl 0x1010
  Put(12, 0xD65F03C0); // ret
  Put(16, 0xD65F03C0);
  Put(28, 0xD65F03C0);
  Put(32, 0x52800000); // mov w0, #0
  Put(36, 0xD65F03C0);
  ExceptionFunction F;
  F.CodeRange = {Entry, Entry + 16};
  F.ParseStatus = ExceptionParseStatus::Complete;
  F.Kind = RuntimeFunctionKind::Primary;
  Img.ExceptionMetadata.Functions.push_back(F);
  Img.ExceptionMetadata.rebuildIndex();
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  auto Found = [&]() {
    std::vector<std::pair<va_t, std::string>> Functions{{Entry, "caller"}};
    FuncDetector::addWindowsArm64Callbacks(Img, Dec, Functions);
    FuncDetector::addWindowsArm64Callbacks(Img, Dec, Functions);
    return Functions.size() == 2 && Functions.back().first == Target;
  };
  EXPECT_TRUE(Found());
  Img.IsRelocatable = true;
  EXPECT_FALSE(Found());
  Img.IsRelocatable = false;
  Img.DataInCode.insert(Target);
  EXPECT_FALSE(Found());
  Img.DataInCode.clear();
  Img.DataInCode.insert(Entry + 4);
  EXPECT_FALSE(Found());
  Img.DataInCode.clear();
  Put(4, 0x11008100); // add w0, w8, #0x20
  EXPECT_FALSE(Found());
  Put(4, 0x91008120); // another page register
  EXPECT_FALSE(Found());
  Put(4, 0x91008100);
  Put(8, 0xF9400260);  // ldr x0, [x19] overwrites the argument
  Put(12, 0xD63F0100); // blr x8
  EXPECT_FALSE(Found());
  Put(8, 0xF9400268); // ldr x8, [x19]
  EXPECT_TRUE(Found());
  Put(12, 0xD63F0120); // blr x9 does not call the loaded pointer
  EXPECT_FALSE(Found());
  Put(12, 0xD63F0100);
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Entry + 12;
  Img.ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Found());
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Entry + 16;
  Img.ExceptionMetadata.rebuildIndex();
  Put(28, 0x14000001); // b to an internal label
  EXPECT_FALSE(Found());
  Put(28, 0xD503201F); // fallthrough
  EXPECT_FALSE(Found());
  Put(28, 0xD65F03C0);
  Put(36, 0xD4200000); // trap, no callable exit
  EXPECT_FALSE(Found());
  // A tail call may use separate registers for the page and pointer.
  Segment Data;
  Data.VA = 0x2000;
  Data.Size = 8;
  Data.Data.assign(8, 0);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Section Slot;
  Slot.VA = Data.VA;
  Slot.Size = Data.Size;
  Slot.Flags = Data.Flags;
  Img.Segments.push_back(std::move(Data));
  Img.Sections.push_back(std::move(Slot));
  Put(32, 0xB0000008); // adrp x8, 0x2000
  Put(36, 0xF9400100); // ldr x0, [x8]
  Put(40, 0xD61F0000); // br x0
  EXPECT_TRUE(Found());
  Put(40, 0xD61F0100); // br x8
  EXPECT_FALSE(Found());
  Put(40, 0xD61F0000);
  Img.Sections.back().Size = 4;
  EXPECT_FALSE(Found());
  Img.Sections.back().Size = 8;
  Img.Sections.back().Flags = SegmentFlags::Readable;
  EXPECT_FALSE(Found());
  Put(32, 0x52800000);
  Put(36, 0xD65F03C0);
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Target + 8;
  Img.ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Found());
  // The address of the writable slot may be kept separately from both
  // the page register and the register holding its current contents.
  Put(8, 0xB0000009);  // adrp x9, 0x2000
  Put(12, 0x91000136); // add x22, x9, #0
  Put(16, 0xF94002C8); // ldr x8, [x22]
  Put(20, 0xD63F0100); // blr x8
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Entry + 24;
  Img.ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Found());
  Img.Sections.back().Flags = SegmentFlags::Writable;
  EXPECT_FALSE(Found());
  Img.Sections.back().Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  EXPECT_TRUE(Found());
  Img.Sections.back().Size -= 1;
  EXPECT_FALSE(Found());
  Img.Sections.back().Size += 1;
  auto RejectWord = [&](size_t Offset, uint32_t Word, uint32_t Original) {
    SCOPED_TRACE(Word);
    Put(Offset, Word);
    EXPECT_FALSE(Found());
    Put(Offset, Original);
  };
  RejectWord(8, 0xB0000000, 0xB0000009);  // page in x0
  RejectWord(8, 0xB000001F, 0xB0000009);  // page discarded
  RejectWord(12, 0x91000120, 0x91000136); // slot in x0
  RejectWord(12, 0x9100013F, 0x91000136); // slot in sp
  RejectWord(12, 0x91000130, 0x91000136); // writes x16, load uses x22
  RejectWord(12, 0x91000116, 0x91000136); // another page register
  RejectWord(12, 0x91002136, 0x91000136); // slot past .data
  RejectWord(12, 0x11000136, 0x91000136); // add w22, w9, #0
  RejectWord(16, 0xF94002C0, 0xF94002C8); // overwrites callback
  RejectWord(16, 0xF94002DF, 0xF94002C8); // discards load
  RejectWord(16, 0xF94006C8, 0xF94002C8); // nonzero displacement
  RejectWord(20, 0xD63F0120, 0xD63F0100); // calls a different register
  Img.BytePatchRanges.emplace_back(Entry + 12, 4);
  EXPECT_FALSE(Found());
  Img.BytePatchRanges.clear();
  Img.DataInCode.insert(Entry + 20);
  EXPECT_FALSE(Found());
  Img.DataInCode.clear();
  EXPECT_TRUE(Found());
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Entry + 20;
  Img.ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Found());
  Img.ExceptionMetadata.Functions.front().CodeRange.End = Target + 8;
  Img.ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Found());
}

TEST(AArch64FunctionDiscovery, StrictPrologueAcceptsPairPushesBelowSp) {
  // A push stores below sp, so the pre-indexed offset is negative:
  // stp x29, x30, [sp, #-16]! and stp x19, x20, [sp, #-32]!.
  EXPECT_TRUE(isStrictPrologueWordAArch64(0xa9bf7bfd));
  EXPECT_TRUE(isStrictPrologueWordAArch64(0xa9be53f3));
  // stp x0, x1, [x2, #16]! stores through another base register: no push.
  EXPECT_FALSE(isStrictPrologueWordAArch64(0xa9810440));
}

TEST(AArch64FunctionDiscovery, FindsAPackedEntryMarkerAfterABlockEnd) {
  // Functions packed with no padding: a leaf `ret`, then one no call, symbol,
  // unwind row or relocation names, then a shrink-wrapped one.  The marker
  // after the ret begins the second; neither the marker of an in-function
  // landing pad, which its predecessor falls through to, nor the prologue the
  // third function's early-return test branches to past its ret begins one.
  constexpr va_t ImageVA = 0x1000;
  constexpr va_t PackedVA = ImageVA + 0x4;      // after the leaf's ret
  constexpr va_t LandingVA = ImageVA + 0x10;    // a bti c inside PackedVA
  constexpr va_t ShrinkWrapVA = ImageVA + 0x24; // the third's slow path
  constexpr uint64_t TextSize = 0x2C;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;
  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = TextSize;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(TextSize, 0);
  writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u);        // ret (leaf)
  writeLE<uint32_t>(Text.Data.data() + 0x4, 0xD503233Fu);  // paciasp (PackedVA)
  writeLE<uint32_t>(Text.Data.data() + 0x8, 0xD503201Fu);  // nop
  writeLE<uint32_t>(Text.Data.data() + 0xC, 0xB4000020u);  // cbz x0, LandingVA
  writeLE<uint32_t>(Text.Data.data() + 0x10, 0xD503245Fu); // bti c (LandingVA)
  writeLE<uint32_t>(Text.Data.data() + 0x14, 0xD65F03C0u); // ret
  writeLE<uint32_t>(Text.Data.data() + 0x18, 0xB5000060u); // cbnz x0, slow path
  writeLE<uint32_t>(Text.Data.data() + 0x1C, 0xD503201Fu); // nop
  writeLE<uint32_t>(Text.Data.data() + 0x20, 0xD65F03C0u); // ret (early)
  writeLE<uint32_t>(Text.Data.data() + 0x24, 0xD503233Fu); // paciasp: slow path
  writeLE<uint32_t>(Text.Data.data() + 0x28, 0xD65F03C0u); // ret
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(makeMachOSection("__text", ImageVA, TextSize,
                                          /*ContainsInstructions=*/true));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);
  const auto Has = [&](va_t A) {
    return std::any_of(Functions.begin(), Functions.end(),
                       [&](const auto &F) { return F.first == A; });
  };
  EXPECT_TRUE(Has(PackedVA)) << "the packed entry after the ret";
  EXPECT_FALSE(Has(LandingVA)) << "the in-function cbz landing pad";
  EXPECT_FALSE(Has(ShrinkWrapVA)) << "the shrink-wrapped prologue";
}

TEST(AArch64FunctionDiscovery, ARawImageAtZeroStartsAtItsEntry) {
  // A raw image's entry is its first byte, which loads at zero as a kernel
  // Image does; other formats use zero for no entry.
  constexpr va_t CalleeVA = 0x10;
  constexpr uint64_t TextSize = 0x18;
  for (const auto Format : {BinaryFormat::Raw, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = Format;
    Img.Base = Img.Entry = 0;
    Segment Text;
    Text.VA = 0;
    Text.Size = TextSize;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(TextSize, 0);
    writeLE<uint32_t>(Text.Data.data(), 0x94000004u);            // bl CalleeVA
    writeLE<uint32_t>(Text.Data.data() + 0x4, 0xD65F03C0u);      // ret
    writeLE<uint32_t>(Text.Data.data() + CalleeVA, 0xD2800020u); // mov x0, #1
    writeLE<uint32_t>(Text.Data.data() + CalleeVA + 4, 0xD65F03C0u); // ret
    Img.Segments.push_back(std::move(Text));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::AArch64));
    const auto Functions = FuncDetector().detect(Img, Dec);
    const auto Has = [&](va_t A) {
      return std::any_of(Functions.begin(), Functions.end(),
                         [&](const auto &F) { return F.first == A; });
    };
    const bool Raw = Format == BinaryFormat::Raw;
    EXPECT_EQ(Has(0), Raw) << "the entry";
    EXPECT_EQ(Has(CalleeVA), Raw) << "the entry's callee";
  }
}

TEST(AArch64FunctionDiscovery, ACallIntoRunningCodeNamesNoFunction) {
  // As a constant in an executable section can read as BL: a target the
  // instruction before runs into is within that code, unless it marks an
  // entry of its own.
  constexpr va_t AfterReturnVA = 0x14;
  constexpr va_t WithinCodeVA = 0x24;
  constexpr va_t MarkedVA = 0x30;
  const uint32_t Words[] = {
      0x94000005, // bl AfterReturnVA
      0x94000008, // bl WithinCodeVA
      0x9400000A, // bl MarkedVA
      0xD65F03C0, // ret
      0xD65F03C0, // ret
      0xD2800020, // AfterReturnVA: mov x0, #1
      0xD65F03C0, // ret
      0xD2824688, // mov x8, #0x1234
      0xF2AACF08, // movk x8, #0x5678, lsl #16
      0xF2C00008, // WithinCodeVA: movk x8, #0, lsl #32
      0xD65F03C0, // ret
      0xD2800060, // mov x0, #3
      0xD503245F, // MarkedVA: bti c
      0xD65F03C0, // ret
  };
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Img.Entry = 0;
  Segment Text;
  Text.VA = 0;
  Text.Size = sizeof(Words);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(sizeof(Words));
  for (size_t I = 0; I < std::size(Words); ++I)
    writeLE<uint32_t>(Text.Data.data() + 4 * I, Words[I]);
  Img.Segments.push_back(std::move(Text));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  const auto Functions = FuncDetector().detect(Img, Dec);
  const auto Has = [&](va_t A) {
    return std::any_of(Functions.begin(), Functions.end(),
                       [&](const auto &F) { return F.first == A; });
  };
  EXPECT_TRUE(Has(AfterReturnVA));
  EXPECT_FALSE(Has(WithinCodeVA));
  EXPECT_TRUE(Has(MarkedVA));
}

constexpr uint32_t kRet = 0xD65F03C0;
constexpr uint32_t kPaciasp = 0xD503233F;
constexpr uint32_t kAutiasp = 0xD50323BF;
constexpr uint32_t kNop = 0xD503201F;
constexpr uint32_t kFramePush = 0xA9BF7BFD;  // stp x29, x30, [sp, #-16]!
constexpr uint32_t kFramePop = 0xA8C17BFD;   // ldp x29, x30, [sp], #16
constexpr uint32_t kShadowPush = 0xF800865E; // str x30, [x18], #8
constexpr uint32_t kShadowPop = 0xF85F8E5E;  // ldr x30, [x18, #-8]!
constexpr uint32_t kMovX0One = 0xD2800020;   // mov x0, #1
constexpr uint32_t kAddX0One = 0x91000400;   // add x0, x0, #1

uint32_t bl(va_t From, va_t To) {
  return 0x94000000 | static_cast<uint32_t>(((To - From) / 4) & 0x3FFFFFF);
}

/// The entries detection finds in AArch64 code a raw image loads at zero.
std::set<va_t>
rawImageEntries(const std::vector<uint32_t> &Words, va_t Entry,
                std::shared_ptr<const AArch64LinuxKernelMetadata> Kernel,
                uint64_t FirstSize = 0, std::set<va_t> Data = {}) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = 0;
  Img.Entry = Entry;
  Segment Text;
  Text.VA = 0;
  Text.Size = 4 * Words.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  for (size_t I = 0; I < Words.size(); ++I)
    writeLE<uint32_t>(Text.Data.data() + 4 * I, Words[I]);
  Img.Segments.push_back(std::move(Text));
  Img.AArch64LinuxKernel = std::move(Kernel);
  Img.DataInCode = std::move(Data);
  if (FirstSize)
    Img.addSymbol("dispatch", 0, FirstSize, true);
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Arch::AArch64));
  std::set<va_t> Entries;
  for (const auto &Function : FuncDetector().detect(Img, Dec))
    Entries.insert(Function.first);
  return Entries;
}

std::set<va_t> rawEntries(const std::vector<uint32_t> &Words, va_t Entry = 0,
                          std::vector<va_t> KernelText = {}) {
  if (KernelText.empty())
    return rawImageEntries(Words, Entry, nullptr);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = std::move(KernelText);
  return rawImageEntries(Words, Entry, std::move(Kernel));
}

TEST(AArch64FunctionDiscovery, KernelEntryOwnsItsPrefixBeforePaciasp) {
  // A patchable entry and an argument copy before the return address save.
  // The RET belongs to the preceding function, not to that prefix.
  std::vector<uint32_t> Words = {kRet,     kNop,      kNop,     kMovX0One,
                                 kPaciasp, kAddX0One, kAutiasp, kRet,
                                 kPaciasp, kAutiasp,  kRet};
  constexpr va_t Entry = 4, Save = 16, Next = 32;
  // Start the scan at the preceding RET so nothing calls the prefix.
  const auto Found = rawEntries(Words, 0, {Entry, Next});
  EXPECT_TRUE(Found.contains(Entry));
  EXPECT_FALSE(Found.contains(Save));
  EXPECT_TRUE(Found.contains(Next));

  // An unindexed image has no such bound. A separately labelled marker,
  // a marker after a real terminator, and an actual BL remain independent.
  EXPECT_TRUE(rawEntries(Words, Entry).contains(Save));
  EXPECT_TRUE(rawEntries(Words, Entry, {Entry, Save, Next}).contains(Save));
  EXPECT_TRUE(rawEntries(Words, Entry, {Entry}).contains(Next));
  Words.push_back(bl(Words.size() * 4, Save));
  Words.push_back(kRet);
  EXPECT_TRUE(rawEntries(Words, Entry, {Entry, Next}).contains(Save));
}

TEST(AArch64FunctionDiscovery, KernelMarkerFollowsAFallthroughTest) {
  // cbz x0, 20. The test owns the prologue on the nonzero path even
  // without ftrace. The terminal RET also starts a gap in the index.
  const std::vector<uint32_t> Words = {
      kRet,      0xB4000080, kPaciasp, kAddX0One, kAutiasp,
      kRet,      kPaciasp,   kAutiasp, kRet,      kFramePush,
      kFramePop, kRet,       kPaciasp, kAutiasp,  kRet};
  const auto Found = rawEntries(Words, 0, {4, 48});
  EXPECT_TRUE(Found.contains(4));
  EXPECT_FALSE(Found.contains(8));
  EXPECT_TRUE(Found.contains(24));
  EXPECT_TRUE(Found.contains(36));
  EXPECT_TRUE(Found.contains(48));
}

TEST(AArch64FunctionDiscovery, KernelPrefixAfterANonReturningCall) {
  // The caller ends at a trap helper. One alignment NOP precedes a
  // patchable entry with an early exit before its PACIASP.
  std::vector<uint32_t> Words = {
      kFramePush, bl(4, 40), kNop, kNop, kNop,      0xB4000060 /* cbz x0, 32 */,
      kPaciasp,   kAutiasp,  kRet, 0,    0xD4200020 /* brk #1 */};
  const auto Entries = rawEntries(Words, 0, {12, 40});
  EXPECT_TRUE(Entries.contains(12));
  EXPECT_FALSE(Entries.contains(24));
  Words.back() = kRet;
  const auto Returning = rawEntries(Words, 0, {12, 40});
  EXPECT_FALSE(Returning.contains(12));
  EXPECT_FALSE(Returning.contains(24));
}

TEST(AArch64FunctionDiscovery, KernelGuardsShareTheSignedExitAfterBTI) {
  // Two arms jump to the same PACIASP. The second crosses it before
  // returning to it. A BRK next to the join is not a new function end.
  std::vector<uint32_t> Words = {kRet,
                                 0xd503245f /* bti c */,
                                 0x7100083f /* cmp w1, #2 */,
                                 0x54000062 /* b.hs 24 */,
                                 kMovX0One,
                                 0x14000003 /* b 32 */,
                                 0x540000a1 /* b.ne 44 */,
                                 0xd4210000 /* brk #0x800 */,
                                 kPaciasp,
                                 kAutiasp,
                                 kRet,
                                 kMovX0One,
                                 0xd4210000,
                                 0x17fffffb /* b 32 */,
                                 kPaciasp,
                                 kAutiasp,
                                 kRet};
  const auto Found = rawEntries(Words, 0, {4, 56});
  EXPECT_TRUE(Found.contains(4));
  EXPECT_FALSE(Found.contains(32));
  EXPECT_TRUE(Found.contains(56));

  Words.push_back(bl(68, 32));
  Words.push_back(kRet);
  EXPECT_TRUE(rawEntries(Words, 0, {4, 56}).contains(32));
}

TEST(AArch64FunctionDiscovery, UnindexedFrameRequiresAnAdjacentReturn) {
  // A region missing from the index can contain complete adjacent functions.
  // A gap, padding or a fallthrough alone cannot prove an entry.
  std::vector<uint32_t> Words = {kNop, kRet,     kFramePush, kFramePop,
                                 kRet, kPaciasp, kAutiasp,   kRet};
  const auto Found = [&] { return rawEntries(Words, 0, {0, 20}).contains(8); };
  for (uint32_t Return : {kRet, 0xd65f0bffu, 0xd65f0fffu}) {
    Words[1] = Return; // ret, retaa, retab
    EXPECT_TRUE(Found());
  }
  for (uint32_t Other : {0u, kNop, kMovX0One, 0xd4200000u, 0x14000001u}) {
    Words[1] = Other; // UDF, nop, setup, brk, branch to the save
    EXPECT_FALSE(Found());
  }
  Words[1] = kRet;
  Words[0] = 0xb4000040; // cbz x0,8 keeps the save in its caller
  EXPECT_FALSE(Found());
}

TEST(AArch64FunctionDiscovery, KernelInteriorFrameNeedsIndependentEvidence) {
  std::vector<uint32_t> Words = {kRet, 0, kFramePush, kMovX0One, kRet};
  EXPECT_FALSE(rawEntries(Words, 0, {0, 12}).contains(8));
  EXPECT_TRUE(rawEntries(Words, 0, {0, 8, 12}).contains(8));
  Words.push_back(bl(20, 8));
  Words.push_back(kRet);
  EXPECT_TRUE(rawEntries(Words, 0, {0, 12}).contains(8));
}

TEST(AArch64FunctionDiscovery, KernelConstantsCannotSupplyCallsOrLandingPads) {
  // Both halves of the mapping contain real entry evidence. Only the
  // constants between 8 and 24 resemble a second caller and a third pad.
  const std::vector<uint32_t> Words{bl(0, 40), kRet, kPaciasp,  bl(12, 32),
                                    kAutiasp,  kRet, kPaciasp,  kRet,
                                    kMovX0One, kRet, kAddX0One, kRet};
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = {0, 24};
  const auto Baseline = rawImageEntries(Words, 0, Kernel);
  EXPECT_TRUE(Baseline.contains(8));
  EXPECT_TRUE(Baseline.contains(32));
  Kernel->ReadOnlyData = {8, 24};
  const auto Found = rawImageEntries(Words, 0, Kernel);
  EXPECT_FALSE(Found.contains(8));
  EXPECT_FALSE(Found.contains(32));
  EXPECT_TRUE(Found.contains(0));
  EXPECT_TRUE(Found.contains(24));
  EXPECT_TRUE(Found.contains(40));
  // A contradictory text start prevents suppressing this part of a
  // mixed mapping. Invalid interval ends supply no proof either.
  for (va_t Contradiction : {8u, 12u}) {
    Kernel->EmbeddedTextStarts = {0, Contradiction, 24};
    EXPECT_TRUE(rawImageEntries(Words, 0, Kernel).contains(32));
  }
  Kernel->EmbeddedTextStarts = {0, 24};
  for (const auto Range : {std::pair<va_t, va_t>{8, 23}, {24, 8}, {0, 24}}) {
    Kernel->ReadOnlyData = Range;
    EXPECT_EQ(Baseline, rawImageEntries(Words, 0, Kernel));
  }
}

TEST(AArch64FunctionDiscovery, KernelTypeWordIsNotACallSite) {
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  for (size_t Words : {8u, 64u, 67u, 130u}) {
    SCOPED_TRACE(Words);
    std::vector<uint32_t> Code(Words, kNop);
    Code[0] = kRet;
    Code[1] = kMovX0One;
    Code[2] = kRet;
    const auto Site = (Words - 2) * 4;
    Code[Words - 2] = bl(Site, 4);
    Code.back() = kRet;
    EXPECT_TRUE(rawImageEntries(Code, 0, Kernel).contains(4));
    EXPECT_FALSE(rawImageEntries(Code, 0, Kernel, 0, {Site}).contains(4));
    Code[3] = bl(12, 4);
    EXPECT_TRUE(rawImageEntries(Code, 0, Kernel, 0, {Site}).contains(4));
  }
}

TEST(AArch64FunctionDiscovery, KernelTestOfLoadedArgumentOwnsTheFrameSave) {
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Detect = [&](uint32_t Read, uint32_t Test,
                          uint32_t Second = kNop) {
    return rawImageEntries({bl(0, 12), Second, kRet, Read, Test, kPaciasp,
                            kMovX0One, kAutiasp, kRet},
                           0, Kernel);
  };
  constexpr uint32_t Load = 0x39400008; // ldrb w8, [x0]
  constexpr uint32_t Skip = 0x34000088; // cbz w8, 0x20
  const auto Entries = Detect(Load, Skip);
  EXPECT_TRUE(Entries.contains(12));
  EXPECT_FALSE(Entries.contains(20));
  EXPECT_FALSE(Detect(Load, 0x35000088).contains(20)); // cbnz
  EXPECT_TRUE(Detect(Load, Skip, bl(4, 20)).contains(20));
  EXPECT_TRUE(Detect(Load, Skip + 1).contains(20));   // tests w9
  EXPECT_TRUE(Detect(0x39400108, Skip).contains(20)); // reads x8
  EXPECT_TRUE(Detect(0x39400408, Skip).contains(20)); // offset 1
  EXPECT_TRUE(Detect(kNop, Skip).contains(20));
  EXPECT_TRUE(Detect(Load, 0xB4000088).contains(20)); // tests x8
  EXPECT_TRUE(Detect(Load, 0x34001008).contains(20)); // beyond mapping
}

TEST(AArch64FunctionDiscovery, KernelCalledLoadBeforeAnIncomingArgumentTest) {
  // The load uses an argument but does not define the tested register.
  // The other exit returns directly, without signing the link.
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Detect = [&](uint32_t Load, uint32_t Test, uint32_t Exit = kRet,
                          uint32_t Second = kNop) {
    return rawImageEntries({bl(0, 12), Second, kRet, Load, Test, kPaciasp,
                            kMovX0One, kAutiasp, Exit, kRet},
                           0, Kernel);
  };
  constexpr uint32_t Load = 0x39400008; // ldrb w8, [x0]
  constexpr uint32_t Test = 0x34000081; // cbz w1, 32
  const auto Entries = Detect(Load, Test);
  EXPECT_TRUE(Entries.contains(12));
  EXPECT_FALSE(Entries.contains(20));
  EXPECT_FALSE(Detect(Load, 0xB5000087).contains(20)); // cbnz x7
  EXPECT_TRUE(Detect(Load, Test, kNop).contains(20));
  EXPECT_TRUE(Detect(Load, Test, kRet, bl(4, 20)).contains(20));
  EXPECT_TRUE(Detect(0x39400001, 0xB4000081).contains(20)); // writes w1
  EXPECT_TRUE(Detect(0x3940001E, Test).contains(20));       // overwrites LR
  EXPECT_TRUE(Detect(0x39400408, Test).contains(20));       // offset 1
  Kernel->EmbeddedTextStarts = {20};
  EXPECT_TRUE(Detect(Load, Test).contains(20));
}

TEST(AArch64FunctionDiscovery, KernelCalledOutputClearGuardsTheFrameSave) {
  // A flat EFI entry can clear an output parameter before testing a
  // different input. The taken path returns without signing the link.
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Detect = [&](uint32_t Clear, uint32_t Test, uint32_t Exit = kRet,
                          uint32_t Second = kNop) {
    return rawImageEntries({bl(0, 12), Second, kRet, Clear, Test, kPaciasp,
                            kMovX0One, kAutiasp, Exit, kRet},
                           0, Kernel);
  };
  constexpr uint32_t Clear = 0xB90000DF; // str wzr, [x6]
  constexpr uint32_t Test = 0xB4000082;  // cbz x2, 32
  const auto Entries = Detect(Clear, Test);
  EXPECT_TRUE(Entries.contains(12));
  EXPECT_FALSE(Entries.contains(20));
  EXPECT_FALSE(Detect(0xF900001F, 0x35000087).contains(20)); // str xzr; cbnz
  EXPECT_TRUE(Detect(0xB90000C2, Test).contains(20));        // stores w2
  EXPECT_TRUE(Detect(0xB900011F, Test).contains(20));        // clears [x8]
  EXPECT_TRUE(Detect(Clear, Test + 6).contains(20));         // tests x8
  EXPECT_TRUE(Detect(Clear, Test, kNop).contains(20));
  EXPECT_TRUE(Detect(Clear, Test, kRet, bl(4, 20)).contains(20));
  Kernel->EmbeddedTextStarts = {20};
  EXPECT_TRUE(Detect(Clear, Test).contains(20));
}

TEST(AArch64FunctionDiscovery, DirectCallToInteriorSwitchPrologue) {
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = {0, 16};
  Kernel->EmbeddedSwitchMarkers = {4};
  const auto Detect = [&](uint32_t Word) {
    return rawImageEntries({kRet, kPaciasp, kAutiasp, kRet, Word, kRet}, 0,
                           Kernel, 16);
  };
  EXPECT_FALSE(Detect(kNop).contains(4));
  EXPECT_FALSE(Detect(0x17FFFFFD).contains(4)); // B, not BL
  EXPECT_TRUE(Detect(bl(16, 4)).contains(4));
  Kernel->EmbeddedSwitchMarkers.clear();
  EXPECT_FALSE(Detect(bl(16, 4)).contains(4));
}

TEST(AArch64FunctionDiscovery, KernelCallToEarlyTestOwnsFrameSave) {
  // No label for the body at 0xc. An early test can bypass the frame
  // entirely. The end of the preceding function belongs to neither path.
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Detect = [&](uint32_t Head, uint32_t Save, uint32_t Second,
                          bool HasCall = true) {
    const uint32_t Restore = Save == kPaciasp     ? kAutiasp
                             : Save == kFramePush ? kFramePop
                                                  : kNop;
    return rawImageEntries({HasCall ? bl(0, 12) : kNop, Second, kRet, Head,
                            Save, kMovX0One, Restore, kRet},
                           0, Kernel);
  };
  constexpr uint32_t Early = 0xB4000080; // cbz x0, 0x1c
  for (const uint32_t Head : {Early, 0x37F80082U}) {
    for (const auto Save : {kFramePush, kPaciasp}) {
      const auto Entries = Detect(Head, Save, kNop);
      EXPECT_TRUE(Entries.contains(12));
      EXPECT_FALSE(Entries.contains(16));
      // A direct call to the save itself supplies independent evidence.
      EXPECT_TRUE(Detect(Head, Save, bl(4, 16)).contains(16));
      EXPECT_TRUE(Detect(Head, Save, kNop, false).contains(16));
    }
  }
  // Keep an independent label at the save, even without a second call.
  Kernel->EmbeddedTextStarts = {16};
  EXPECT_TRUE(Detect(Early, kPaciasp, kNop).contains(16));
  // A label at the test can own the complete prefix. Its direct call
  // alone would be discarded because the preceding word falls through.
  Kernel->EmbeddedTextStarts = {12};
  const auto Named = rawImageEntries(
      {bl(0, 12), kRet, kMovX0One, Early, kPaciasp, kMovX0One, kAutiasp, kRet},
      0, Kernel);
  EXPECT_TRUE(Named.contains(12));
  EXPECT_FALSE(Named.contains(16));
  Kernel->EmbeddedTextStarts.clear();
  EXPECT_TRUE(Detect(kRet, kFramePush, kNop).contains(16));
  EXPECT_TRUE(Detect(Early, 0xD503245F, kNop).contains(16)); // BTI c
  EXPECT_TRUE(Detect(0xB4001000, kPaciasp, kNop).contains(16));
}

TEST(AArch64FunctionDiscovery, SplitRangesMustEachContainTheWholeCall) {
  // A sectionless image splits the scan at its entry. Only the second BL
  // remains complete when the split falls inside the first one.
  const std::vector<uint32_t> Words{bl(0, 16), bl(4, 24), kRet,      kRet,
                                    kMovX0One, kRet,      kAddX0One, kRet};
  for (va_t Entry : {0u, 2u, 4u}) {
    const auto Found = rawEntries(Words, Entry);
    EXPECT_EQ(Found.count(16), Entry != 2) << Entry;
    EXPECT_TRUE(Found.count(24)) << Entry;
  }
}

TEST(AArch64FunctionDiscovery, HonorsBranchTargetsAcrossWordGroups) {
  constexpr size_t Marker = 65;
  std::vector<uint32_t> Words(Marker + 3, kNop);
  Words[1] = kRet;
  Words[Marker] = kPaciasp;
  Words[Marker + 1] = kAutiasp;
  Words[Marker + 2] = kRet;
  // The earlier branch lands after the return, in the previous word group
  // from the marker. A target after the marker cannot cut off its proof.
  for (const auto &[Target, IsEntry] :
       {std::pair{Marker - 2, false}, std::pair{Marker + 1, true}}) {
    Words[0] = 0xB4000000u | (static_cast<uint32_t>(Target) << 5); // cbz x0
    EXPECT_EQ(rawEntries(Words).count(4 * Marker) != 0, IsEntry) << Target;
  }
}

TEST(AArch64FunctionDiscovery,
     AMarkerAfterAnAlternativesReplacementsBeginsOne) {
  // A leaf, the replacements an ALTERNATIVE places after it, then a function
  // nothing calls whose body runs past the bounded probe before it returns.
  std::vector<uint32_t> Words = {kRet, 0xF8BFC108 /* ldapr x8, [x8] */,
                                 0xB8BFC108 /* ldapr w8, [x8] */, kPaciasp};
  Words.insert(Words.end(), 300, kAddX0One);
  Words.insert(Words.end(), {kAutiasp, kRet});
  const auto Entries = rawEntries(Words);
  EXPECT_TRUE(Entries.count(0xC));
  EXPECT_FALSE(Entries.count(0x4));
  // A kernel's alternatives run a few dozen words.
  std::vector<uint32_t> Long = {kRet};
  Long.insert(Long.end(), 30, 0xF8BFC108);
  Long.insert(Long.end(), {kPaciasp, kAddX0One, kAutiasp, kRet});
  EXPECT_TRUE(rawEntries(Long).count(4 * 31));
}

TEST(AArch64FunctionDiscovery, AMarkerWhereTheCodeStartsBeginsOne) {
  // An image's headers come before its code: nothing runs into the marker
  // the executable bytes open with.
  constexpr va_t CodeVA = 0x1000;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = 0;
  Img.Entry = CodeVA + 0x10;
  Segment Headers;
  Headers.VA = 0;
  Headers.Size = CodeVA;
  Headers.Flags = SegmentFlags::Readable;
  Headers.Data.assign(CodeVA, 0x11);
  Segment Text;
  Text.VA = CodeVA;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  for (const uint32_t Word :
       {kPaciasp, kAddX0One, kAutiasp, kRet, kMovX0One, kRet}) {
    Text.Data.resize(Text.Data.size() + 4);
    writeLE<uint32_t>(Text.Data.data() + Text.Data.size() - 4, Word);
  }
  Text.Size = Text.Data.size();
  Img.Segments.push_back(std::move(Headers));
  Img.Segments.push_back(std::move(Text));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  const auto Functions = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(std::any_of(Functions.begin(), Functions.end(),
                          [&](const auto &F) { return F.first == CodeVA; }));
}

TEST(AArch64FunctionDiscovery, AMarkerAfterACallBeginsOne) {
  // The entry's last call does not return; the next function follows it.
  const auto Entries = rawEntries({kFramePush, bl(0x4, 0x14), kPaciasp,
                                   kAutiasp, kRet, 0xD4200020 /* brk #1 */});
  EXPECT_TRUE(Entries.count(0x8));
  EXPECT_TRUE(Entries.count(0x14));
}

TEST(AArch64FunctionDiscovery, AReturningCallDoesNotEndItsFunction) {
  const auto Entries =
      rawEntries({bl(0, 0x10), kPaciasp, kAutiasp, kRet, kRet});
  EXPECT_FALSE(Entries.count(4));
  EXPECT_TRUE(Entries.count(0x10));
}

TEST(AArch64FunctionDiscovery, DistantBranchesIntoFillerKeepThePrologueLocal) {
  // Cross the scanner's chunk boundary as well as the former look-behind
  // window. The conditional edge enters the filler, then the frame marker.
  constexpr va_t Filler = 0x12004;
  std::vector<uint32_t> Words(0x24000 / 4, kNop);
  Words[0] = 0xB4000000 | static_cast<uint32_t>((Filler / 4) << 5);
  Words[1] = kRet;
  Words[Filler / 4 - 1] = kRet;
  Words[Filler / 4] = kMovX0One;
  Words[Filler / 4 + 1] = kPaciasp;
  Words[Filler / 4 + 2] = kAutiasp;
  Words[Filler / 4 + 3] = kRet;
  EXPECT_FALSE(rawEntries(Words).count(Filler + 4));
}

TEST(AArch64FunctionDiscovery, AShrinkWrappedPrologueAfterOtherCodeBeginsNone) {
  // cbz x0 to the slow path, whose first instruction runs into the prologue
  // shrink-wrapping moved past the early return.
  const auto Entries =
      rawEntries({0xB4000060 /* cbz x0, 0xc */, 0xD2800000 /* mov x0, #0 */,
                  kRet, 0xAA0003E1 /* mov x1, x0 */, kPaciasp, kShadowPush,
                  kFramePush, kFramePop, kShadowPop, kAutiasp, kRet});
  EXPECT_TRUE(Entries.count(0));
  EXPECT_FALSE(Entries.count(0x10));
}

TEST(AArch64FunctionDiscovery, ACallToAProloguesFramePushNamesNoFunction) {
  // As a constant that reads as BL can: the frame push follows PACIASP and
  // a shadow stack push within the prologue of the function at 0xc.
  const auto Entries =
      rawEntries({bl(0, 0x14), kRet, kRet, kPaciasp, kShadowPush, kFramePush,
                  kFramePop, kShadowPop, kAutiasp, kRet});
  EXPECT_TRUE(Entries.count(0xC));
  EXPECT_FALSE(Entries.count(0x14));
}

TEST(AArch64FunctionDiscovery, NoFunctionBeginsWithUDF) {
  const auto Entries =
      rawEntries({bl(0, 0xC), kRet, kRet, 0x00000123 /* udf #0x123 */, kRet});
  EXPECT_FALSE(Entries.count(0xC));
}

TEST(AArch64FunctionDiscovery, PaddingEndsAtAWholeZeroWord) {
  // A constant whose high byte is zero, before a word that reads as BL, ends
  // no padding; a zero word before a frame push does, unless the page holds
  // small constants, which read as UDF: data.
  constexpr va_t AfterConstantVA = 0x8;
  constexpr va_t AfterZeroVA = 0x10;
  for (const bool Constants : {false, true}) {
    SCOPED_TRACE(Constants);
    std::vector<uint32_t> Words = {kRet, 0x0079316E, 0x95293832,
                                   0,    kFramePush, kRet};
    while (Words.size() < 0x400)
      Words.push_back(Constants ? 0x100 + static_cast<uint32_t>(Words.size())
                                : kNop);
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::Raw;
    Img.Base = Img.Entry = 0;
    Segment Text;
    Text.VA = 0;
    Text.Size = 4 * Words.size();
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.resize(Text.Size);
    for (size_t I = 0; I < Words.size(); ++I)
      writeLE<uint32_t>(Text.Data.data() + 4 * I, Words[I]);
    Img.Segments.push_back(std::move(Text));
    scanPaddingBoundaries(Img);
    const auto Guessed = [&](va_t A) {
      return std::any_of(Img.Symbols.begin(), Img.Symbols.end(),
                         [&](const Symbol &S) { return S.Addr == A; });
    };
    EXPECT_FALSE(Guessed(AfterConstantVA));
    EXPECT_EQ(Guessed(AfterZeroVA), !Constants);
  }
}

TEST(AArch64FunctionDiscovery, KernelDataPointersKeepRelocationEvidence) {
  for (auto Format : {BinaryFormat::Raw, BinaryFormat::COFF}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = Format;
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->EmbeddedTextStarts = {0x1000, 0x1008, 0x1010, 0x1030};
    Img.AArch64LinuxKernel = Kernel;
    Segment Text;
    Text.VA = 0x1000;
    Text.Size = 0x38;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.resize(Text.Size);
    for (size_t I = 0; I < Text.Size; I += 8) {
      writeLE<uint32_t>(Text.Data.data() + I, kFramePush);
      writeLE<uint32_t>(Text.Data.data() + I + 4, kRet);
    }
    Img.Segments.push_back(std::move(Text));
    Img.Symbols.push_back(Symbol::makeFunc(0x1000, 16));

    // A raw slot needs a text label. A later relocation can confirm an
    // earlier guess, but cannot claim the interior of the sized function.
    const std::vector<va_t> Pointers{0x1018, 0x1008, 0x1010, 0x1020,
                                     0x1010, 0x1028, 0x1030, 0x1030};
    Segment Data;
    Data.VA = 0x2000;
    Data.Size = Pointers.size() * 8;
    Data.Flags = SegmentFlags::Readable;
    Data.Data.resize(Data.Size);
    for (size_t I = 0; I < Pointers.size(); ++I)
      writeLE<uint64_t>(Data.Data.data() + I * 8, Pointers[I]);
    Img.Segments.push_back(std::move(Data));
    Img.CodePtrRelocSlots = {0x2008, 0x2018, 0x2020, 0x2028};
    Img.JumpDispatchTableSources[0x2028].insert(0x1004);

    scanDataFuncPointers(Img);
    ASSERT_EQ(Img.Symbols.size(), 4u);
    EXPECT_EQ(Img.Symbols[1].Addr, 0x1010u);
    EXPECT_FALSE(Img.Symbols[1].IsBoundaryGuess);
    EXPECT_EQ(Img.Symbols[2].Addr, 0x1020u);
    EXPECT_FALSE(Img.Symbols[2].IsBoundaryGuess);
    EXPECT_EQ(Img.Symbols[3].Addr, 0x1030u);
    EXPECT_TRUE(Img.Symbols[3].IsBoundaryGuess);
  }
}

TEST(AArch64FunctionDiscovery, KernelPaddingStillRequiresAFreeCodeBoundary) {
  for (auto Format : {BinaryFormat::Raw, BinaryFormat::COFF}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = Format;
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->EmbeddedTextStarts = {0xffc,  0x1008, 0x1010, 0x1011, 0x1020,
                                  0x1028, 0x1030, 0x2010, 0x3000};
    Img.AArch64LinuxKernel = Kernel;
    Segment Text;
    Text.VA = 0x1001;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Size = 0x1033 - Text.VA;
    Text.Data.resize(Text.Size);
    // The first marker follows leading padding. The one at 0x1018 has
    // no kallsyms entry. The last indexed word is truncated.
    for (va_t Addr : {0x1008, 0x1010, 0x1018, 0x1020, 0x1028})
      writeLE<uint32_t>(Text.Data.data() + (Addr - Text.VA), kFramePush);
    Img.Segments.push_back(std::move(Text));
    Img.KnownCodeRanges.emplace_back(0x101c, 0x1024);
    Img.Symbols.push_back(Symbol::makeFunc(0x1028));

    Segment Data;
    Data.VA = 0x2000;
    Data.Size = 0x1000;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Data.Data.resize(Data.Size);
    for (size_t I = 0; I < Data.Size; I += 4)
      writeLE<uint32_t>(Data.Data.data() + I, I == 12 ? 0 : 0x123);
    writeLE<uint32_t>(Data.Data.data() + 16, kFramePush);
    Img.Segments.push_back(std::move(Data));

    LoadProgress Progress;
    size_t Checks = 0;
    Progress.StopUser = &Checks;
    Progress.Stop = [](void *User) -> int {
      return ++*static_cast<size_t *>(User) == 5;
    };
    EXPECT_THROW(scanPaddingBoundaries(Img, Progress), LoadCancelled);
    EXPECT_EQ(Checks, 5u);
    scanPaddingBoundaries(Img);
    ASSERT_EQ(Img.Symbols.size(), 2u);
    EXPECT_EQ(Img.Symbols.back().Addr, 0x1010u);
    EXPECT_TRUE(Img.Symbols.back().IsBoundaryGuess);
  }
}

TEST(AArch64FunctionDiscovery, ACallAmongConstantsNamesNoFunction) {
  // A page of small constants, which read as UDF, holds a word that reads as
  // BL to code after the entry's return; from a page of code, it is a call.
  for (const bool Constants : {true, false}) {
    SCOPED_TRACE(Constants);
    std::vector<uint32_t> Words = {kRet, kRet, kMovX0One, kRet};
    Words.resize(0x400, kNop);
    for (uint32_t I = 0; I < 0x400; ++I)
      Words.push_back(Constants ? 0x100 + I : kNop);
    Words[0x600] = bl(0x1800, 0x8);
    EXPECT_EQ(rawEntries(Words).count(0x8), Constants ? 0u : 1u);
  }
}

TEST(AArch64FunctionDiscovery,
     IgnoresDirectCallBitPatternsInMachONonInstructionSections) {
  constexpr va_t ImageVA = 0x1000;
  constexpr va_t RealCodeVA = ImageVA + 0x8;
  constexpr va_t DataVA = ImageVA + 0x10;
  constexpr va_t HiddenCodeVA = ImageVA + 0x20;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x24;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0x94000002u);     // bl RealCodeVA
  writeLE<uint32_t>(Text.Data.data() + 4, 0xD65F03C0u); // ret
  writeLE<uint32_t>(Text.Data.data() + (RealCodeVA - ImageVA),
                    0xD65F03C0u); // ret
  // Data bytes in __TEXT,__const that decode as `bl HiddenCodeVA`.
  writeLE<uint32_t>(Text.Data.data() + (DataVA - ImageVA), 0x94000004u);
  writeLE<uint32_t>(Text.Data.data() + (HiddenCodeVA - ImageVA),
                    0xD65F03C0u); // ret
  Img.Segments.push_back(std::move(Text));

  Img.Sections.push_back(
      makeMachOSection("__text", ImageVA, 12, /*ContainsInstructions=*/true));
  Img.Sections.push_back(
      makeMachOSection("__const", DataVA, 4, /*ContainsInstructions=*/false));
  Img.Sections.push_back(makeMachOSection("__hidden", HiddenCodeVA, 4,
                                          /*ContainsInstructions=*/true));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  ASSERT_EQ(Functions.size(), 2u);
  EXPECT_EQ(Functions.front().first, ImageVA);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == RealCodeVA; }),
            1u);
  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == HiddenCodeVA; }),
      0u);
}

TEST(AArch64FunctionDiscovery,
     VerifiesZeroSizedTypedFunctionStartInsideKnownRange) {
  constexpr va_t ImageVA = 0x5000;
  constexpr va_t TypedStartVA = ImageVA + 0x8;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x10;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u);
  writeLE<uint32_t>(Text.Data.data() + (TypedStartVA - ImageVA), 0xD65F03C0u);
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(
      makeMachOSection("__text", ImageVA, 0x10, /*ContainsInstructions=*/true));
  Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + 0x10);
  Img.Symbols.push_back(Symbol::makeFunc(TypedStartVA));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == TypedStartVA; }),
      1u);
}

TEST(AArch64FunctionDiscovery, RejectsZeroSizedTypedFunctionStartWithBadCode) {
  constexpr va_t ImageVA = 0x6000;
  constexpr va_t TypedStartVA = ImageVA + 0x8;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x10;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u);
  // Zero is the valid UDF #0 instruction, so use an unallocated encoding.
  writeLE<uint32_t>(Text.Data.data() + (TypedStartVA - ImageVA), 0xFFFFFFFFu);
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(
      makeMachOSection("__text", ImageVA, 0x10, /*ContainsInstructions=*/true));
  Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + 0x10);
  Img.Symbols.push_back(Symbol::makeFunc(TypedStartVA));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == TypedStartVA; }),
      0u);
}

TEST(AArch64FunctionDiscovery, RejectsMisalignedCandidatesBeforeTrialLifting) {
  constexpr va_t ImageVA = 0x7000;
  constexpr va_t MisalignedVA = ImageVA + 0xb;
  constexpr va_t LeafVA = ImageVA + 0x20;
  constexpr va_t SlotsVA = 0x8000;

  for (bool FromRelocation : {false, true}) {
    SCOPED_TRACE(FromRelocation ? "relocation" : "zero-sized symbol");
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::MachO;
    Img.Base = ImageVA;
    Img.Entry = ImageVA;

    Segment Text;
    Text.Name = "__TEXT";
    Text.VA = ImageVA;
    Text.Size = 0x28;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0);
    writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u); // ret
    // These four bytes were observed at an unaligned candidate in a real
    // image. Trial lifting them reached an invalid integer-width extension.
    // A following ret makes the preliminary linear probe accept the bytes.
    writeLE<uint32_t>(Text.Data.data() + (MisalignedVA - ImageVA), 0x04606DA9u);
    writeLE<uint32_t>(Text.Data.data() + (MisalignedVA - ImageVA) + 4,
                      0xD65F03C0u);
    writeLE<uint32_t>(Text.Data.data() + (LeafVA - ImageVA), 0x52800540u);
    writeLE<uint32_t>(Text.Data.data() + (LeafVA - ImageVA) + 4, 0xD65F03C0u);
    Img.Segments.push_back(std::move(Text));
    Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x28,
                                            /*ContainsInstructions=*/true));

    if (FromRelocation) {
      Segment Data;
      Data.Name = "__DATA";
      Data.VA = SlotsVA;
      Data.Size = 16;
      Data.Flags = SegmentFlags::Readable;
      Data.Data.assign(Data.Size, 0);
      writeLE<uint64_t>(Data.Data.data(), MisalignedVA);
      writeLE<uint64_t>(Data.Data.data() + 8, LeafVA);
      Img.Segments.push_back(std::move(Data));
      Img.CodePtrRelocSlots.insert(SlotsVA);
      Img.CodePtrRelocSlots.insert(SlotsVA + 8);
    } else {
      Img.Symbols.push_back(Symbol::makeFunc(MisalignedVA));
      Img.Symbols.push_back(Symbol::makeFunc(LeafVA));
    }

    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::AArch64));
    FuncDetector Detector;
    const auto Functions = Detector.detect(Img, Dec);

    ASSERT_EQ(Functions.size(), 2u);
    EXPECT_EQ(Functions[0].first, ImageVA);
    EXPECT_EQ(Functions[1].first, LeafVA);
    EXPECT_EQ(Img.VerifiedFunctionEntries.count(MisalignedVA), 0u);
    EXPECT_EQ(Img.VerifiedFunctionEntries.count(LeafVA), 1u);
  }
}

TEST(AArch64FunctionDiscovery,
     RejectsMisalignedTrustedMetadataWithAndWithoutAnEntryPoint) {
  constexpr va_t ImageVA = 0x9000;
  constexpr va_t EntryVA = ImageVA + 0x3;
  constexpr va_t SizedVA = ImageVA + 0xb;
  constexpr va_t ExportVA = ImageVA + 0x13;
  constexpr va_t LeafVA = ImageVA + 0x20;

  for (bool HasEntry : {false, true}) {
    SCOPED_TRACE(HasEntry ? "linked entry" : "relocatable without entry");
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::MachO;
    Img.Base = ImageVA;
    Img.Entry = HasEntry ? EntryVA : 0;
    Img.IsRelocatable = !HasEntry;

    Segment Text;
    Text.Name = "__TEXT";
    Text.VA = ImageVA;
    Text.Size = 0x24;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0);
    for (va_t Addr : {EntryVA, SizedVA, ExportVA, LeafVA})
      writeLE<uint32_t>(Text.Data.data() + (Addr - ImageVA), 0xD65F03C0u);
    Img.Segments.push_back(std::move(Text));
    Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x24,
                                            /*ContainsInstructions=*/true));
    Img.Symbols.push_back(Symbol::makeFunc(EntryVA, 4));
    Img.Symbols.push_back(Symbol::makeFunc(SizedVA, 4));
    Img.Symbols.push_back(Symbol::makeFunc(LeafVA, 4));
    Img.Exports.push_back({"_misaligned", 0, ExportVA});

    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::AArch64));
    FuncDetector Detector;
    const auto Functions = Detector.detect(Img, Dec);

    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions.front().first, LeafVA);
    for (va_t Addr : {EntryVA, SizedVA, ExportVA})
      EXPECT_EQ(Img.VerifiedFunctionEntries.count(Addr), 0u);
  }
}

TEST(AArch64FunctionDiscovery,
     X64CallScanRejectsDataAndCodeToDataBoundaryPatterns) {
  constexpr va_t ImageVA = 0x3000;
  constexpr va_t RealCodeVA = ImageVA + 0x10;
  constexpr va_t SplitCallVA = ImageVA + 0x20;
  constexpr va_t DataCallVA = ImageVA + 0x30;
  constexpr va_t SplitTargetVA = ImageVA + 0x40;
  constexpr va_t DataTargetVA = ImageVA + 0x48;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x49;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  auto WriteCall = [&](va_t From, va_t To) {
    const size_t Off = static_cast<size_t>(From - ImageVA);
    Text.Data[Off] = 0xE8;
    writeLE<int32_t>(Text.Data.data() + Off + 1,
                     static_cast<int32_t>(To - (From + 5)));
  };
  WriteCall(ImageVA, RealCodeVA);
  Text.Data[5] = 0xC3;
  Text.Data[RealCodeVA - ImageVA] = 0xC3;
  // The opcode is the final byte of __text; its displacement belongs to
  // __const. A segment-wide decoder must not join the two owners.
  WriteCall(SplitCallVA, SplitTargetVA);
  // A complete CALL-shaped byte sequence entirely inside __const.
  WriteCall(DataCallVA, DataTargetVA);
  Text.Data[SplitTargetVA - ImageVA] = 0xC3;
  Text.Data[DataTargetVA - ImageVA] = 0xC3;
  Img.Segments.push_back(std::move(Text));

  Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x21,
                                          /*ContainsInstructions=*/true));
  Img.Sections.push_back(makeMachOSection("__const_tail", ImageVA + 0x21, 4,
                                          /*ContainsInstructions=*/false));
  Img.Sections.push_back(makeMachOSection("__const", DataCallVA, 5,
                                          /*ContainsInstructions=*/false));
  Img.Sections.push_back(makeMachOSection("__hidden", SplitTargetVA, 9,
                                          /*ContainsInstructions=*/true));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == RealCodeVA; }),
            1u);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) {
                            return F.first == SplitTargetVA ||
                                   F.first == DataTargetVA;
                          }),
            0u);
}

TEST(AArch64FunctionDiscovery,
     ARMCallScanRejectsMachONonInstructionSectionPatterns) {
  constexpr va_t ImageVA = 0x4000;
  constexpr va_t RealCodeVA = ImageVA + 0x10;
  constexpr va_t DataCallVA = ImageVA + 0x20;
  constexpr va_t HiddenCodeVA = ImageVA + 0x30;

  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Mode = InstructionMode::ARM;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x34;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  // ARM BL uses PC+8 as its base: both calls reach 0x10 bytes ahead.
  writeLE<uint32_t>(Text.Data.data(), 0xEB000002u);
  writeLE<uint32_t>(Text.Data.data() + 4, 0xE12FFF1Eu); // bx lr
  writeLE<uint32_t>(Text.Data.data() + (RealCodeVA - ImageVA), 0xE12FFF1Eu);
  writeLE<uint32_t>(Text.Data.data() + (DataCallVA - ImageVA), 0xEB000002u);
  writeLE<uint32_t>(Text.Data.data() + (HiddenCodeVA - ImageVA), 0xE12FFF1Eu);
  Img.Segments.push_back(std::move(Text));

  Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x14,
                                          /*ContainsInstructions=*/true));
  Img.Sections.push_back(makeMachOSection("__const", DataCallVA, 4,
                                          /*ContainsInstructions=*/false));
  Img.Sections.push_back(makeMachOSection("__hidden", HiddenCodeVA, 4,
                                          /*ContainsInstructions=*/true));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::ARM));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == RealCodeVA; }),
            1u);
  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == HiddenCodeVA; }),
      0u);
}

TEST(AArch64FunctionDiscovery,
     DistinguishesMachOConstExportsFromInstructionSectionExports) {
  constexpr va_t ImageVA = 0x1800;
  constexpr va_t TextExportVA = ImageVA + 0x4;
  constexpr va_t ConstExportVA = ImageVA + 0x8;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0xc;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u); // ret
  writeLE<uint32_t>(Text.Data.data() + (TextExportVA - ImageVA),
                    0xD65F03C0u); // ret
  // Deliberately valid instruction bytes: section identity, rather than
  // speculative decoding, must keep this exported constant out of the
  // discovered function set.
  writeLE<uint32_t>(Text.Data.data() + (ConstExportVA - ImageVA),
                    0xD65F03C0u); // ret-shaped data
  Img.Segments.push_back(std::move(Text));

  Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x8,
                                          /*ContainsInstructions=*/true));
  Img.Sections.push_back(makeMachOSection("__const", ConstExportVA, 0x4,
                                          /*ContainsInstructions=*/false));

  Img.Exports.push_back({"_text_export", 0, TextExportVA});
  Img.Exports.push_back({"_const_export", 0, ConstExportVA});

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == TextExportVA; }),
      1u);
  EXPECT_EQ(
      std::count_if(Functions.begin(), Functions.end(),
                    [](const auto &F) { return F.first == ConstExportVA; }),
      0u);
}

TEST(AArch64FunctionDiscovery,
     VerifiesZeroSizedTypedSymbolsInsideBroadCompactUnwindRange) {
  constexpr va_t ImageVA = 0x2000;
  constexpr va_t LeafVA = ImageVA + 0x8;
  constexpr va_t InvalidVA = ImageVA + 0x10;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x14;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0xD65F03C0u); // ret
  writeLE<uint32_t>(Text.Data.data() + (LeafVA - ImageVA),
                    0xD65F03C0u); // ret
  writeLE<uint32_t>(Text.Data.data() + (InvalidVA - ImageVA),
                    0xFFFFFFFFu); // undecodable
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(
      makeMachOSection("__text", ImageVA, 0x14, /*ContainsInstructions=*/true));

  Symbol Covering = Symbol::makeFunc(ImageVA, 0x14);
  Covering.Name = "_covering";
  Img.Symbols.push_back(std::move(Covering));
  Symbol Leaf = Symbol::makeFunc(LeafVA);
  Leaf.Name = "_leaf";
  Img.Symbols.push_back(std::move(Leaf));
  Symbol Invalid = Symbol::makeFunc(InvalidVA);
  Invalid.Name = "_invalid";
  Img.Symbols.push_back(std::move(Invalid));
  Img.Exports.push_back({"_covering", 0, ImageVA});
  Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + 0x14);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == ImageVA; }),
            1u);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == LeafVA; }),
            1u);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == InvalidVA; }),
            0u);
  EXPECT_EQ(Img.VerifiedFunctionEntries.count(LeafVA), 1u);
  EXPECT_EQ(Img.VerifiedFunctionEntries.count(InvalidVA), 0u);
}

TEST(AArch64FunctionDiscovery,
     PreservesVerifiedDirectCallInsideBroadCompactUnwindRange) {
  for (bool EndsBeforePadding : {true, false}) {
    SCOPED_TRACE(EndsBeforePadding);
    constexpr va_t ImageVA = 0x3000;
    constexpr va_t HelperVA = ImageVA + 0x10;
    constexpr va_t InvalidVA = ImageVA + 0x18;

    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::MachO;
    Img.Base = ImageVA;
    Img.Entry = ImageVA;

    Segment Text;
    Text.Name = "__TEXT";
    Text.VA = ImageVA;
    Text.Size = 0x1c;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0);
    writeLE<uint32_t>(Text.Data.data(), 0x94000004u);     // bl HelperVA
    writeLE<uint32_t>(Text.Data.data() + 4, 0x94000005u); // bl InvalidVA
    writeLE<uint32_t>(Text.Data.data() + 8,
                      EndsBeforePadding ? 0xD65F03C0u
                                        : 0x52800021u);    // ret / mov w1, #1
    writeLE<uint32_t>(Text.Data.data() + 12, 0xD503201Fu); // nop
    writeLE<uint32_t>(Text.Data.data() + 16, 0x52800540u); // mov w0, #42
    writeLE<uint32_t>(Text.Data.data() + 20, 0xD65F03C0u); // ret
    writeLE<uint32_t>(Text.Data.data() + 24, 0xFFFFFFFFu); // undecodable
    Img.Segments.push_back(std::move(Text));
    Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x1c,
                                            /*ContainsInstructions=*/true));

    Symbol Covering = Symbol::makeFunc(ImageVA, 0x1c);
    Covering.Name = "_main";
    Img.Symbols.push_back(std::move(Covering));
    Img.Exports.push_back({"_main", 0, ImageVA});
    Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + 0x1c);

    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::AArch64));
    FuncDetector Detector;
    auto Functions = Detector.detect(Img, Dec);

    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [](const auto &F) { return F.first == ImageVA; }),
              1u);
    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [](const auto &F) { return F.first == HelperVA; }),
              EndsBeforePadding ? 1u : 0u);
    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [](const auto &F) { return F.first == InvalidVA; }),
              0u);
  }
}

TEST(AArch64FunctionDiscovery,
     PreservesCompactRangeCalleeEndingInNoReturnImport) {
  constexpr va_t ImageVA = 0x3000;
  constexpr va_t HelperVA = ImageVA + 0x8;
  constexpr va_t AbortStubVA = ImageVA + 0x150;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = ImageVA;
  Text.Size = 0x154;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data(), 0x94000002u);      // bl HelperVA
  writeLE<uint32_t>(Text.Data.data() + 4, 0xD65F03C0u);  // ret
  writeLE<uint32_t>(Text.Data.data() + 8, 0x52800000u);  // mov w0, #0
  writeLE<uint32_t>(Text.Data.data() + 12, 0x94000051u); // bl AbortStubVA
  for (size_t Off = 0x10; Off < 0x150; Off += sizeof(uint32_t))
    writeLE<uint32_t>(Text.Data.data() + Off, 0xD503201Fu); // nop
  writeLE<uint32_t>(Text.Data.data() + 0x150, 0xD61F0200u); // br x16
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(makeMachOSection("__text", ImageVA, 0x150,
                                          /*ContainsInstructions=*/true));

  Symbol Covering = Symbol::makeFunc(ImageVA, 0x150);
  Covering.Name = "_main";
  Img.Symbols.push_back(std::move(Covering));
  Img.Exports.push_back({"_main", 0, ImageVA});
  Img.KnownCodeRanges.emplace_back(ImageVA, AbortStubVA);
  Img.Imports.push_back({"libSystem.B.dylib", "_abort", 0, 0});
  ASSERT_TRUE(Img.recordImportStub(AbortStubVA, 0));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == HelperVA; }),
            1u);
}

TEST(AArch64FunctionDiscovery, SectionlessPLTHeaderIsLoaderMachinery) {
  for (bool Bti : {false, true})
    for (bool HasBinding : {false, true}) {
      SCOPED_TRACE(Bti);
      SCOPED_TRACE(HasBinding);
      constexpr va_t Entry = 0x10CC0;
      constexpr va_t Slot = 0x30EB0;
      BinaryImage Img;
      Img.Arch = Arch::AArch64;
      Img.Bits = Bitness::Bits64;
      Img.Format = BinaryFormat::ELF;
      // Padding gives the ordinary discovery scan its false prologue seed.
      std::vector<uint32_t> Words = {0, 0, 0, 0};
      if (Bti)
        Words.push_back(0xD503245Fu);
      Words.insert(Words.end(), {0xa9bf7bf0u, 0x90000110u, 0xF9475A11u,
                                 0x913AC210u, 0xD61F0220u});
      Segment Text;
      Text.VA = Entry - 16;
      Text.Size = Words.size() * 4;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(Text.Size);
      for (size_t I = 0; I < Words.size(); ++I)
        writeLE<uint32_t>(Text.Data.data() + I * 4, Words[I]);
      Img.Segments.push_back(std::move(Text));
      Segment Data;
      Data.VA = Slot;
      Data.Size = 8;
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Data.Data.resize(8);
      Img.Segments.push_back(std::move(Data));
      if (HasBinding)
        ASSERT_TRUE(Img.recordRuntimeCallablePointerSlot(
            Slot, RuntimeCallablePointerSlotKind::ELFLazyResolver));
      scanImportThunks(Img);
      EXPECT_EQ(Img.isImportStubAt(Entry), HasBinding);
      EXPECT_EQ(Img.findImportAt(Entry), nullptr);
      scanPaddingBoundaries(Img);
      if (HasBinding) {
        EXPECT_EQ(Img.findSymbolAt(Entry), nullptr);
        EXPECT_EQ(Img.findSymbolAt(Entry + (Bti ? 4 : 0)), nullptr);
      }
    }
}

TEST(AArch64FunctionDiscovery, RecognizesCanonicalELFPLTVeneer) {
  constexpr va_t StubVA = 0x10CC0;
  constexpr va_t IATAddr = 0x30EB0;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;

  Segment Text;
  Text.Name = ".plt";
  Text.VA = StubVA;
  Text.Size = 16;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  writeLE<uint32_t>(Text.Data.data(), 0x90000110u); // adrp x16, 0x30000
  writeLE<uint32_t>(Text.Data.data() + 4,
                    0xF9475A11u); // ldr x17, [x16, #0xeb0]
  writeLE<uint32_t>(Text.Data.data() + 8, 0x913AC210u);  // add x16, x16, #0xeb0
  writeLE<uint32_t>(Text.Data.data() + 12, 0xD61F0220u); // br x17
  Img.Segments.push_back(std::move(Text));
  Img.Imports.push_back({"extern", "getenv", 0, IATAddr});

  scanImportThunks(Img);

  const Import *Resolved = Img.findImportAt(StubVA);
  ASSERT_NE(Resolved, nullptr);
  EXPECT_EQ(Resolved->Name, "getenv");
  const Symbol *Stub = Img.findSymbolAt(StubVA);
  ASSERT_NE(Stub, nullptr);
  EXPECT_TRUE(Stub->IsFunc);
  EXPECT_EQ(Stub->Size, 16u);
}

// A BTI build (`-z force-bti`) starts each PLT entry with the landing pad its
// callers branch to, and a PAC one (`-z pac-plt`) authenticates x17 before
// the branch.  The veneer, and the import a call to it reaches, start at the
// landing pad.
TEST(AArch64FunctionDiscovery, RecognizesBTIAndPACELFPLTVeneers) {
  constexpr va_t StubVA = 0x10CC0;
  constexpr va_t IATAddr = 0x30EB0;
  for (const bool Authenticates : {false, true}) {
    SCOPED_TRACE(Authenticates ? "bti c ... autia1716" : "bti c");
    std::vector<uint32_t> Words = {
        0xD503245Fu, // bti c
        0x90000110u, // adrp x16, 0x30000
        0xF9475A11u, // ldr x17, [x16, #0xeb0]
        0x913AC210u, // add x16, x16, #0xeb0
    };
    if (Authenticates)
      Words.push_back(0xD503219Fu); // autia1716
    Words.push_back(0xD61F0220u);   // br x17

    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::ELF;
    Segment Text;
    Text.Name = ".plt";
    Text.VA = StubVA;
    Text.Size = Words.size() * sizeof(uint32_t);
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.resize(Text.Size);
    for (size_t I = 0; I < Words.size(); ++I)
      writeLE<uint32_t>(Text.Data.data() + I * sizeof(uint32_t), Words[I]);
    const uint64_t VeneerSize = Text.Size;
    Img.Segments.push_back(std::move(Text));
    Img.Imports.push_back({"extern", "getenv", 0, IATAddr});

    scanImportThunks(Img);

    const Import *Resolved = Img.findImportAt(StubVA);
    ASSERT_NE(Resolved, nullptr);
    EXPECT_EQ(Resolved->Name, "getenv");
    EXPECT_EQ(Img.findImportAt(StubVA + sizeof(uint32_t)), nullptr);
    const Symbol *Stub = Img.findSymbolAt(StubVA);
    ASSERT_NE(Stub, nullptr);
    EXPECT_TRUE(Stub->IsFunc);
    EXPECT_EQ(Stub->Size, VeneerSize);
    EXPECT_EQ(Img.findSymbolAt(StubVA + sizeof(uint32_t)), nullptr);
  }
}

TEST(AArch64FunctionDiscovery,
     IgnoresImportThunkPatternCrossingIntoMachONonInstructionSection) {
  constexpr va_t StubVA = 0x10CC0;
  constexpr va_t IATAddr = 0x30EB0;

  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = StubVA;
  Text.Size = 16;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  writeLE<uint32_t>(Text.Data.data(), 0x90000110u); // adrp x16, 0x30000
  writeLE<uint32_t>(Text.Data.data() + 4,
                    0xF9475A11u); // ldr x17, [x16, #0xeb0]
  writeLE<uint32_t>(Text.Data.data() + 8,
                    0x913AC210u);                        // add x16, x16, #0xeb0
  writeLE<uint32_t>(Text.Data.data() + 12, 0xD61F0220u); // br x17
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(
      makeMachOSection("__text", StubVA, 4, /*ContainsInstructions=*/true));
  Img.Sections.push_back(makeMachOSection("__const", StubVA + 4, 12,
                                          /*ContainsInstructions=*/false));
  Img.Imports.push_back({"extern", "getenv", 0, IATAddr});

  ASSERT_TRUE(Img.isCodeAddress(StubVA));
  ASSERT_FALSE(Img.isCodeRange(StubVA, 16));
  scanImportThunks(Img);

  EXPECT_EQ(Img.findSymbolAt(StubVA), nullptr);
  EXPECT_FALSE(Img.isImportStubAt(StubVA));
}

} // namespace

// bionic's AArch64 assembly opens each frame after the `bti c` that starts the
// function.  The loader records where the function begins; the detector
// reports that, and not the frame's first address as a function of its own.
TEST(AArch64FunctionDiscovery, StartsAFrameAfterALandingPadAtThePad) {
  constexpr va_t StubVA = 0x7000;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Base = StubVA;

  Segment Text;
  Text.Name = "LOAD";
  Text.VA = StubVA;
  Text.Size = 0x10;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  writeLE<uint32_t>(Text.Data.data() + 0, 0xD503245Fu);  // bti c
  writeLE<uint32_t>(Text.Data.data() + 4, 0xD2800408u);  // mov x8, #32
  writeLE<uint32_t>(Text.Data.data() + 8, 0xD4000001u);  // svc #0
  writeLE<uint32_t>(Text.Data.data() + 12, 0xD65F03C0u); // ret
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = ".text";
  Code.VA = StubVA;
  Code.Size = 0x10;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Img.Symbols.push_back(Symbol::makeFunc(StubVA));
  ExceptionFunction Frame;
  Frame.CodeRange = {StubVA + 4, StubVA + 0x10};
  Frame.FunctionEntry = StubVA;
  Img.ExceptionMetadata.Functions.push_back(std::move(Frame));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);

  const auto At = [&](va_t VA) {
    return std::count_if(Functions.begin(), Functions.end(),
                         [&](const auto &F) { return F.first == VA; });
  };
  EXPECT_EQ(At(StubVA), 1);
  EXPECT_EQ(At(StubVA + 4), 0);
}

TEST(AArch64FunctionDiscovery,
     DistantConditionalTargetsKeepTheirFrameInTheCaller) {
  constexpr va_t Base = 0x1000;
  constexpr size_t FrameOffset = 0x1014;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Entry = Img.Base = Base;
  Segment Text;
  Text.VA = Base;
  Text.Size = FrameOffset + 8;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  for (size_t I = 0; I < Text.Data.size(); I += 4)
    writeLE<uint32_t>(Text.Data.data() + I, 0xd503201fu);
  // cbnz x0, slow_path; ...; ret; slow_path: paciasp; ret
  writeLE<uint32_t>(Text.Data.data(),
                    0xb5000000u | (uint32_t(FrameOffset / 4) << 5));
  writeLE<uint32_t>(Text.Data.data() + FrameOffset - 4, 0xd65f03c0u);
  writeLE<uint32_t>(Text.Data.data() + FrameOffset, 0xd503233fu);
  writeLE<uint32_t>(Text.Data.data() + FrameOffset + 4, 0xd65f03c0u);
  Img.Segments.push_back(std::move(Text));
  Img.Sections.push_back(
      makeMachOSection("__text", Base, FrameOffset + 8, true));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::AArch64));
  const auto Functions = FuncDetector().detect(Img, Dec);
  EXPECT_FALSE(
      std::any_of(Functions.begin(), Functions.end(),
                  [](const auto &F) { return F.first == Base + FrameOffset; }));
}

TEST(AArch64FunctionDiscovery, KernelScanPreservesCrossGroupTargetsAndPolling) {
  using namespace func_detect_detail;
  constexpr va_t Base = 0x1000;
  constexpr size_t Words = 2056;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Entry = Img.Base = Base;
  auto &Text = Img.Segments.emplace_back();
  Text.VA = Base;
  Text.Size = Words * 4 + 2;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  const auto Put = [&](size_t I, uint32_t Word) {
    writeLE<uint32_t>(Text.Data.data() + 4 * I, Word);
  };
  for (size_t I = 0; I < Words; ++I)
    Put(I, 0xd503201f);  // nop
  Put(0, 0xd503233f);    // before the rounded start
  Put(1, 0xd503245f);    // bti c
  Put(63, 0xb5000040);   // cbnz x0, word 65
  Put(64, 0x94000003);   // bl word 67
  Put(65, 0xd503233f);   // paciasp
  Put(2048, 0x54000080); // b.eq word 2052
  Put(2049, 0xd503237f); // pacibsp in the tail
  Put(2053, 0x94000001); // bl word 2054
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  size_t Checks = 0;
  size_t Stop = 0;
  const std::function<bool()> Probe = [&] { return ++Checks == Stop; };
  const auto Scan = [&](AArch64EntryScan &Found) {
    Cancellation Control{Probe};
    scanSegmentCallsAArch64(Img, &Text, Base + 1, Base + Text.Size, Found,
                            &Control);
  };
  AArch64EntryScan Found;
  Scan(Found);
  EXPECT_EQ(Checks, Words - 1);
  EXPECT_EQ(Found.EntryCandidates,
            (std::vector<va_t>{Base + 4, Base + 65 * 4, Base + 2049 * 4}));
  EXPECT_EQ(Found.DirectTargets.size(), 2u);
  EXPECT_TRUE(Found.DirectTargets.contains(Base + 67 * 4));
  EXPECT_TRUE(Found.DirectTargets.contains(Base + 2054 * 4));
  for (size_t Word : {65, 2052})
    EXPECT_EQ(Found.lastConditionalTarget(Base + Word * 4), Base + Word * 4);
  for (size_t Limit : {1, 64, 65, 2048, 2049}) {
    Stop = Limit;
    Checks = 0;
    AArch64EntryScan Partial;
    EXPECT_THROW(Scan(Partial), DiscoveryCancelled);
    EXPECT_EQ(Checks, Stop);
  }
}

TEST(AArch64FunctionDiscovery, MarkersAndBlockEndsAreOnlyBoundaryCandidates) {
  EXPECT_TRUE(isAArch64FramePushWord(0xa9bf7bfdu));
  EXPECT_FALSE(isAArch64FramePushWord(0xa9817bfdu));
  EXPECT_FALSE(isAArch64FramePushWord(0xa9807bfdu));
  EXPECT_TRUE(isFunctionEntryMarkerWordAArch64(0xa9bf7bfdu));  // push -16
  EXPECT_FALSE(isFunctionEntryMarkerWordAArch64(0xa9817bfdu)); // store at +16
  EXPECT_FALSE(isAArch64BlockEndWord(0xd503201fu)); // nop falls through
  EXPECT_FALSE(isAArch64BlockEndWord(0x94000001u)); // bl falls through
  EXPECT_TRUE(isAArch64BlockEndWord(0xd65f03c0u));  // ret
  for (uint32_t Word : {0x54000100u, 0x54000110u, 0xb4000100u, 0xb5000100u,
                        0x36000100u, 0x37000100u})
    EXPECT_EQ(branch::a64ConditionalBranchDisplacement(Word), 32);
  EXPECT_EQ(branch::a64ConditionalBranchDisplacement(0x54ffffe0u), -4);
  EXPECT_EQ(branch::a64ConditionalBranchDisplacement(0x3607ffe0u), -4);
  EXPECT_FALSE(branch::a64ConditionalBranchDisplacement(0xd503201fu));
}
