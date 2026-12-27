//===- COFFIndexedTableTests.cpp - Pointer tables among PE code ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Pins table storage, callable entries and relocated address arithmetic.
//===----------------------------------------------------------------------===//

#include "../../loader/PEHeaderFixture.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <set>
#include <string>
#include <utility>

using namespace neverd;

namespace {

BinaryImage tableImage(Arch A = Arch::X86,
                       BinaryFormat Format = BinaryFormat::COFF) {
  BinaryImage Img;
  Img.Arch = A;
  Img.Format = Format;
  Img.Bits = A == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
  Img.Entry = 0x1000;
  const bool IsMachO = Format == BinaryFormat::MachO;
  for (bool Code : {true, false}) {
    Segment S;
    S.Name = IsMachO ? (Code ? "__TEXT" : "__DATA_CONST")
                     : (Code ? ".text" : ".rdata");
    S.VA = Code ? 0x1000 : 0x2000;
    S.Size = S.FileSz = 0x200;
    S.Flags = Code ? SegmentFlags::Readable | SegmentFlags::Executable
                   : SegmentFlags::Readable;
    S.Data.assign(S.Size, Code ? 0xcc : 0);
    Section Sec;
    Sec.Name = IsMachO ? (Code ? "__text" : "__const") : S.Name;
    Sec.SegmentName = S.Name;
    if (IsMachO && Code)
      Sec.Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
    Sec.VA = S.VA;
    Sec.Size = Sec.FileSz = S.Size;
    Sec.Flags = S.Flags;
    Img.Sections.push_back(Sec);
    Img.Segments.push_back(S);
  }
  return Img;
}

void pointer(BinaryImage &Img, va_t Slot, va_t Target) {
  auto *Bytes = Img.Segments[Slot >= 0x2000].Data.data() + (Slot & 0xfff);
  if (Img.is64Bit())
    writeLE<uint64_t>(Bytes, Target);
  else
    writeLE<uint32_t>(Bytes, Target);
  recordAbsolutePointerRelocations(Img, {{Slot, Target, InvalidVA}});
}

void access(BinaryImage &Img, uint8_t Opcode = 0xff, uint8_t ModRM = 0x14,
            bool Segmented = false, va_t At = 0x1000, va_t Base = 0x1100) {
  auto *Code = Img.Segments[0].Data.data() + At - 0x1000;
  if (Segmented)
    *Code++ = 0x64; // fs: is not an image-relative table.
  *Code++ = Opcode;
  *Code++ = ModRM;
  *Code++ = Img.is64Bit() ? 0xc5 : 0x85; // [rax/eax * pointer size + disp32]
  writeLE<uint32_t>(Code, Base);
  Code[4] = 0xc3;
}

MedVar temporary(Arch A, unsigned Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = A;
  V.Id = Id;
  V.SSAVer = 1;
  V.Size = A == Arch::X86 ? 4 : 8;
  return V;
}

MedFunc addressSource(const BinaryImage &Img, va_t Base, bool Indexed) {
  MedFunc F;
  F.Entry = Img.Entry;
  F.Name = "table_address";
  const unsigned Width = Img.getPointerSize();
  F.ReturnType = NdType::makeInt(Width);
  F.Blocks.emplace_back();
  auto &B = F.Blocks.back();
  B.Id = 0;
  B.StartAddr = F.Entry;
  B.EndAddr = F.Entry + 16;
  MedVar Value =
      MedVar::makeConst(Base, Width,
                        Base < 0x2000 ? ConstantAddressProvenance::CodeAddress
                                      : ConstantAddressProvenance::DataAddress);
  if (Indexed) {
    auto Index = temporary(Img.Arch, 0);
    Index.Kind = MedVar::Param;
    F.Params.push_back(Index);
    MedOp Add;
    Add.Opcode = NdOp::INT_ADD;
    Add.Addr = F.Entry;
    Add.Output = temporary(Img.Arch, 1);
    Add.addInput(Value);
    Add.addInput(Index);
    B.Ops.push_back(Add);
    Value = Add.Output;
  }
  MedOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Addr = F.Entry + 4;
  Copy.Output = temporary(Img.Arch, 2);
  Copy.Output.Kind = MedVar::Reg;
  Copy.Output.RegOff = getTargetRegInfo(Img.Arch).IntReturnReg;
  Copy.addInput(Value);
  B.Ops.push_back(Copy);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = F.Entry + 8;
  Return.addInput(Copy.Output);
  B.Ops.push_back(Return);
  return F;
}

/// An x86 image whose code calls through a two-slot table of relocated
/// pointers in .rdata, then runs through \p Nops one-byte instructions to a
/// return, with a function symbol at each offset in \p Inside of the run,
/// and \p Padding bytes of int3 that nothing reaches after it.
BinaryImage longWalkImage(size_t Nops, std::initializer_list<size_t> Inside,
                          size_t Padding = 0) {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Format = BinaryFormat::COFF;
  Img.Bits = Bitness::Bits32;
  constexpr va_t Text = 0x1000;
  constexpr size_t CallBytes = 7;
  const size_t CodeBytes =
      (CallBytes + Nops + 1 + Padding + 0xfff) & ~size_t(0xfff);
  const va_t Data = Text + CodeBytes;
  Img.Entry = Text;
  for (bool Code : {true, false}) {
    Segment S;
    S.Name = Code ? ".text" : ".rdata";
    S.VA = Code ? Text : Data;
    S.Size = S.FileSz = Code ? CodeBytes : 0x1000;
    S.Flags = Code ? SegmentFlags::Readable | SegmentFlags::Executable
                   : SegmentFlags::Readable;
    S.Data.assign(S.Size, Code ? 0xcc : 0);
    Section Sec;
    Sec.Name = Sec.SegmentName = S.Name;
    Sec.VA = S.VA;
    Sec.Size = Sec.FileSz = S.Size;
    Sec.Flags = S.Flags;
    Img.Sections.push_back(Sec);
    Img.Segments.push_back(S);
  }
  uint8_t *Code = Img.Segments[0].Data.data();
  Code[0] = 0xff; // call [eax * 4 + table]
  Code[1] = 0x14;
  Code[2] = 0x85;
  writeLE<uint32_t>(Code + 3, static_cast<uint32_t>(Data));
  std::fill(Code + CallBytes, Code + CallBytes + Nops, uint8_t(0x90));
  const va_t Return = Text + CallBytes + Nops;
  Code[Return - Text] = 0xc3;
  for (size_t Offset : Inside) {
    Symbol Sym;
    Sym.Name = "inside_" + std::to_string(Offset);
    Sym.Addr = Text + CallBytes + Offset;
    Sym.IsFunc = true;
    Img.Symbols.push_back(Sym);
  }
  for (va_t Slot : {Data, Data + 4}) {
    writeLE<uint32_t>(Img.Segments[1].Data.data() + (Slot - Data),
                      static_cast<uint32_t>(Return));
    recordAbsolutePointerRelocations(Img, {{Slot, Return, InvalidVA}});
  }
  return Img;
}

bool references(const llvm::Value *V, const llvm::Value *Target,
                std::set<const llvm::Value *> &Seen) {
  if (V == Target)
    return true;
  if (!Seen.insert(V).second)
    return false;
  if (const auto *U = llvm::dyn_cast<llvm::User>(V))
    for (const auto &Operand : U->operands())
      if (references(Operand, Target, Seen))
        return true;
  return false;
}

} // namespace

TEST(COFFIndexedTables, ShortCallTableKeepsAdjacentInstructionRelocations) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    auto Img = tableImage(A);
    access(Img);
    pointer(Img, 0x1100, 0x1080);
    pointer(Img, 0x1100 + Img.getPointerSize(), 0x1090);
    pointer(Img, 0x1112, 0x1090); // An unrelated MOV immediate after a gap.
    coff_loader::recordIndexedTableBasesInCode(Img);
    EXPECT_TRUE(Img.CodePtrRelocSlots.count(0x1100));
    EXPECT_TRUE(Img.CodePtrRelocSlots.count(0x1100 + Img.getPointerSize()));
    EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1112));
    EXPECT_FALSE(Img.CodePtrRelocSlots.count(0x1112));
  }
}

// 64-bit code names a table by 32 bits it extends by their sign: one in the
// lowest or the highest two gigabytes, and none in an image linked between.
TEST(COFFIndexedTables, A64BitTableIsNamedByASignExtendedBase) {
  constexpr va_t Between = 0x140000000;
  for (const va_t Base : {va_t(0), Between, va_t(0xffffffff80000000)}) {
    auto Img = tableImage(Arch::X64);
    access(Img, 0xff, 0x14, false, 0x1000, Base + 0x1100);
    Img.Entry += Base;
    for (auto &Seg : Img.Segments)
      Seg.VA += Base;
    for (auto &Sec : Img.Sections)
      Sec.VA += Base;
    const std::pair<va_t, va_t> Slots[] = {{0x1100, 0x1080}, {0x1108, 0x1090}};
    for (const auto &[Slot, Target] : Slots) {
      writeLE<uint64_t>(Img.Segments[0].Data.data() + Slot - 0x1000,
                        Base + Target);
      recordAbsolutePointerRelocations(
          Img, {{Base + Slot, Base + Target, InvalidVA}});
    }
    coff_loader::recordIndexedTableBasesInCode(Img);
    for (const auto &[Slot, Target] : Slots) {
      EXPECT_EQ(Img.CodePtrRelocSlots.count(Base + Slot), Base != Between);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(Base + Slot),
                Base == Between);
    }
  }
}

TEST(COFFIndexedTables, LongCallTableKeepsEveryContiguousSlot) {
  auto Img = tableImage();
  access(Img);
  for (unsigned I = 0; I != 12; ++I)
    pointer(Img, 0x1100 + 4 * I, 0x1080);
  coff_loader::recordIndexedTableBasesInCode(Img);
  EXPECT_EQ(Img.CodePtrRelocSlots.size(), 12u);
}

TEST(COFFIndexedTables, ConstructorSentinelDoesNotBecomeACallableSlot) {
  for (uint32_t Sentinel : {0u, 0xffffffffu}) {
    auto Img = tableImage();
    access(Img);
    writeLE<uint32_t>(Img.Segments[0].Data.data() + 0x100, Sentinel);
    pointer(Img, 0x1104, 0x1080);
    pointer(Img, 0x1108, 0x1090);
    coff_loader::recordIndexedTableBasesInCode(Img);
    EXPECT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x1104, 0x1108}));
    EXPECT_TRUE(Img.DataInCode.count(0x1100));
  }
}

TEST(COFFIndexedTables, LinkedPELoaderAndDiscoveryRetainBothCallbacks) {
  using namespace llvm::COFF;
  auto Fixture = test::peImageBaseWalker(IMAGE_FILE_MACHINE_I386, false);
  auto *Bytes = reinterpret_cast<uint8_t *>(Fixture.Bytes.data());
  auto PE = locatePEHeaders(Bytes, Fixture.Bytes.size());
  auto *Text = reinterpret_cast<llvm::object::coff_section *>(PE.SectionTable);
  Text->VirtualSize = 0x200;
  uint8_t *Code = Bytes + Text->PointerToRawData;
  std::fill_n(Code, 0x200, 0xcc);
  // and eax,1; call [eax*4 + table]; ret
  const uint8_t Entry[] = {0x83, 0xe0, 0x01, 0xff, 0x14, 0x85};
  std::copy(std::begin(Entry), std::end(Entry), Code);
  writeLE<uint32_t>(Code + 6, Fixture.Entry + 0x100);
  Code[10] = 0xc3;
  Code[0x80] = Code[0x90] = 0xc3;
  writeLE<uint32_t>(Code + 0x100, Fixture.Entry + 0x80);
  writeLE<uint32_t>(Code + 0x104, Fixture.Entry + 0x90);
  const uint16_t Offsets[] = {6, 0x100, 0x104};
  for (unsigned I = 0; I != std::size(Offsets); ++I)
    writeLE<uint16_t>(Bytes + 0x408 + 2 * I,
                      (IMAGE_REL_BASED_HIGHLOW << 12) | Offsets[I]);
  auto Img = COFFLoader().loadBuffer(
      llvm::MemoryBufferRef(Fixture.Bytes, "indexed-callbacks.exe"));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  for (unsigned Offset : {0x100, 0x104})
    ASSERT_TRUE(Img->CodePtrRelocSlots.count(Fixture.Entry + Offset));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Img));
  const auto Entries = FuncDetector().detect(*Img, Dec);
  for (unsigned Offset : {0x80, 0x90}) {
    const va_t Callback = Fixture.Entry + Offset;
    EXPECT_TRUE(std::any_of(Entries.begin(), Entries.end(), [&](const auto &E) {
      return E.first == Callback;
    }));
    EXPECT_TRUE(Img->VerifiedFunctionEntries.count(Callback));
  }
}

TEST(COFFIndexedTables, AddressCalculationAndSegmentedAccessDoNotProveStorage) {
  for (unsigned Kind = 0; Kind != 4; ++Kind) {
    SCOPED_TRACE(Kind);
    auto Img = tableImage();
    if (Kind == 0)
      access(Img, 0x8d, 0x04); // lea eax, [eax*4 + base]
    else if (Kind == 1)
      access(Img, 0xff, 0x14, true);
    else if (Kind == 2)
      access(Img, 0x8a, 0x04); // A byte read proves no pointer-wide table.
    else
      access(Img, 0x89, 0x04); // A write is not a pointer table read.
    pointer(Img, 0x1100, 0x1080);
    coff_loader::recordIndexedTableBasesInCode(Img);
    EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1100));
    EXPECT_FALSE(Img.DataInCode.count(0x1100));
  }
}

TEST(COFFIndexedTables, UnreachableInstructionShapedBytesDoNotProveStorage) {
  auto Img = tableImage();
  Img.Segments[0].Data[0] = 0xc3;
  access(Img, 0xff, 0x14, false, 0x1020);
  pointer(Img, 0x1100, 0x1080);
  coff_loader::recordIndexedTableBasesInCode(Img);
  EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1100));
  EXPECT_FALSE(Img.DataInCode.count(0x1100));
}

TEST(COFFIndexedTables, ReachedInstructionOperandCannotBecomeATableSlot) {
  auto Img = tableImage();
  access(Img);
  pointer(Img, 0x1100, 0x1080);
  Img.Segments[0].Data[0xff] = 0xb8; // mov eax, pointer; ret
  Img.Segments[0].Data[0x104] = 0xc3;
  Symbol Owner;
  Owner.Name = "operand_owner";
  Owner.Addr = 0x10ff;
  Owner.Size = 6;
  Owner.IsFunc = true;
  Img.Symbols.push_back(Owner);
  coff_loader::recordIndexedTableBasesInCode(Img);
  EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1100));
  EXPECT_FALSE(Img.CodePtrRelocSlots.count(0x1100));
  EXPECT_FALSE(Img.DataInCode.count(0x1100));
}

TEST(COFFIndexedTables, BackwardEdgesRetainAdjacentAndSeparatedCodeCoverage) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    for (bool TableInGap : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(TableInGap);
      auto Img = tableImage(A);
      auto &Code = Img.Segments[0].Data;
      std::fill_n(Code.begin(), 0x42, 0x90);
      Code[0] = 0xeb; // jmp 0x1040: visit the right-hand interval first.
      Code[1] = 0x3e;
      Code[0x40] = 0x75; // jne 0x1002: fill between two visited intervals.
      Code[0x41] = 0xc0;
      const va_t Base = TableInGap ? 0x1010 : 0x1100;
      if (TableInGap) {
        Code[2] = 0xeb; // jmp 0x1020: the skipped bytes remain data.
        Code[3] = 0x1c;
      }
      access(Img, 0xff, 0x14, false, 0x1042, Base);
      pointer(Img, Base, 0x1080);
      pointer(Img, Base + Img.getPointerSize(), 0x1090);
      Code[0x80] = Code[0x90] = 0xc3;
      coff_loader::recordIndexedTableBasesInCode(Img);
      EXPECT_EQ(Img.CodePtrRelocSlots,
                (std::set<va_t>{Base, Base + Img.getPointerSize()}));
      EXPECT_EQ(Img.CallDispatchRelocSlots, Img.CodePtrRelocSlots);
      EXPECT_EQ(Img.DataInCode, (std::set<va_t>{Base}));
    }
  }
}

TEST(COFFIndexedTables, ConflictingStartsRejectEvidenceInEitherVisitOrder) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    for (bool OperandFirst : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(OperandFirst);
      auto Img = tableImage(A);
      auto &Code = Img.Segments[0].Data;
      std::fill_n(Code.begin(), 0x42, 0x90);
      Code[0] = 0xeb;
      Code[1] = 0x3e;    // jmp 0x1040
      Code[0x20] = 0xb8; // mov eax, 0x90909090
      Code[0x40] = 0x75;
      Code[0x41] = 0xc0; // jne 0x1002
      access(Img, 0xff, 0x14, false, 0x1042);
      pointer(Img, 0x1100, 0x1080);
      Code[0x80] = 0xc3;
      if (OperandFirst) {
        Img.RuntimeFunctionAddrs.insert(0x1022);
      } else {
        Code[0x49] = 0xeb;
        Code[0x4a] = 0xd7; // jmp 0x1022 after reading the table
      }
      Img.DataInCode.insert(0x1190);
      coff_loader::recordIndexedTableBasesInCode(Img);
      EXPECT_EQ(Img.DataInCode, (std::set<va_t>{0x1190}));
      EXPECT_TRUE(Img.CodePtrRelocSlots.empty());
      EXPECT_TRUE(Img.CallDispatchRelocSlots.empty());
      EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1100));
    }
  }
}

TEST(COFFIndexedTables, ExistingPointerRunStillSuppliesCallableEvidence) {
  auto Img = tableImage();
  access(Img);
  for (unsigned I = 0; I != 12; ++I) {
    pointer(Img, 0x1100 + 4 * I, 0x1080);
  }
  Img.Segments[0].Data[0x80] = 0xc3;
  coff_loader::recordRelocatedPointerRunsInCode(Img);
  ASSERT_TRUE(Img.CodeAddressRelocOperands.empty());
  coff_loader::recordIndexedTableBasesInCode(Img);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Entries = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(std::any_of(Entries.begin(), Entries.end(),
                          [](const auto &E) { return E.first == 0x1080; }));
  EXPECT_TRUE(Img.VerifiedFunctionEntries.count(0x1080));
}

TEST(COFFIndexedTables, UnreadDataCallbackIsNotAnEntryFunctionsLabel) {
  auto Img = tableImage();
  Img.Segments[0].Data[0] = 0xc3;
  Img.Segments[0].Data[0x80] = 0xc3;
  pointer(Img, 0x2000, 0x1080);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Entries = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(std::any_of(Entries.begin(), Entries.end(),
                          [](const auto &E) { return E.first == 0x1080; }));
  EXPECT_TRUE(Img.VerifiedFunctionEntries.count(0x1080));
}

TEST(COFFIndexedTables, OutOfLineJumpTableCasesRemainInTheirDispatcher) {
  auto Img = tableImage();
  access(Img, 0xff, 0x24, false, 0x1000, 0x2000); // jmp [eax*4 + .rdata]
  for (unsigned Offset : {0x20, 0x40, 0x80})
    Img.Segments[0].Data[Offset] = 0xc3;
  Symbol Following;
  Following.Addr = 0x1080;
  Following.Size = 1;
  Following.IsFunc = true;
  Following.Name = "following";
  Img.Symbols.push_back(Following);
  pointer(Img, 0x2000, 0x1020);
  pointer(Img, 0x2004, 0x1040);
  coff_loader::recordIndexedTableBasesInCode(Img);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Entries = FuncDetector().detect(Img, Dec);
  for (va_t Label : {0x1020, 0x1040})
    EXPECT_FALSE(std::any_of(Entries.begin(), Entries.end(),
                             [&](const auto &E) { return E.first == Label; }));
}

TEST(COFFIndexedTables, UnresolvedCodePointersNeverBecomeRawAddressConstants) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      auto Img = tableImage(A, Format);
      pointer(Img, 0x2000, 0x1080);
      ASSERT_TRUE(Img.CodePtrRelocSlots.count(0x2000));
      // An unemitted continuation has neither callable nor block identity.
      Img.ContinuationCodeStarts.insert(0x1080);
      llvm::LLVMContext Context;
      auto M =
          MedLLVMEmitter().emit({addressSource(Img, 0x2000, false)}, Context,
                                "unresolved", A, {}, &Img, Format);
      EXPECT_EQ(M.get(), nullptr) << static_cast<int>(A) << ':' << int(Format);
    }
}

TEST(COFFIndexedTables, UnclaimedCodeCannotBorrowAnUnrelatedTableMirror) {
  auto Img = tableImage();
  pointer(Img, 0x1100, 0x2000);
  coff_loader::recordIndexedTableBasesInCode(Img);
  // The table has independently proven data storage, the other address does
  // not.
  Img.DataPtrRelocSlots.insert(0x1100);
  Img.DataInCode.insert(0x1100);
  Img.DataAddressRelocOperands.erase(0x1100);
  llvm::LLVMContext Context;
  auto M =
      MedLLVMEmitter().emit({addressSource(Img, 0x1080, false)}, Context,
                            "unclaimed-code", Img.Arch, {}, &Img, Img.Format);
  EXPECT_EQ(M.get(), nullptr);
}

TEST(COFFIndexedTables, EscapedTableAddressPreservesRuntimeIndex) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Large : {false, true}) {
      SCOPED_TRACE(::testing::Message() << int(A) << ':' << Large);
      auto Img = tableImage(A);
      if (Large) {
        Img.Segments[0].Size = Img.Segments[0].FileSz = 0x110000;
        Img.Segments[0].Data.resize(0x110000, 0xcc);
        Img.Sections[0].Size = Img.Sections[0].FileSz = 0x110000;
        Img.Segments[1].VA = Img.Sections[1].VA = 0x200000;
      }
      pointer(Img, 0x1100, Img.Segments[1].VA);
      Img.DataPtrRelocSlots.insert(0x1100);
      Img.DataAddressRelocOperands.erase(0x1100);
      Img.DataInCode.insert(0x1100);
      llvm::LLVMContext Context;
      auto M =
          MedLLVMEmitter().emit({addressSource(Img, 0x1100, true)}, Context,
                                "indexed-address", A, {}, &Img, Img.Format);
      ASSERT_NE(M, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*M, &llvm::errs()));
      auto *F = M->getFunction("table_address");
      ASSERT_NE(F, nullptr);
      ASSERT_EQ(F->arg_size(), 1u);
      for (const auto &B : *F)
        if (const auto *Return =
                llvm::dyn_cast<llvm::ReturnInst>(B.getTerminator())) {
          std::set<const llvm::Value *> Seen;
          EXPECT_TRUE(references(Return->getReturnValue(), F->getArg(0), Seen));
        }
    }
}

TEST(COFFIndexedTables, RejectedTableCannotAuthorizeNestedDispatch) {
  for (bool MetadataVeto : {false, true}) {
    SCOPED_TRACE(MetadataVeto);
    auto Img = tableImage();
    access(Img);
    // A reached RET's immediate overlaps the table's zero header. A sentinel
    // cannot exempt those bytes from the same instruction-overlap check.
    auto &Code = Img.Segments[0].Data;
    if (MetadataVeto) {
      // An authoritative code extent can veto the header without decoding it.
      Img.KnownCodeRanges.emplace_back(0x10f0, 0x1104);
    } else {
      Code[7] = 0xe8;
      writeLE<uint32_t>(Code.data() + 8, 0x10ff - 0x100c);
      Code[12] = 0xc3;
      Code[0xff] = 0xc2;
    }
    writeLE<uint32_t>(Code.data() + 0x100, 0);
    pointer(Img, 0x1104, 0x1080);
    access(Img, 0xff, 0x14, false, 0x1080, 0x1180);
    pointer(Img, 0x1180, 0x1090);
    Code[0x90] = 0xc3;
    Img.DataInCode.insert(0x1190); // Preserve evidence predating this walk.
    coff_loader::recordIndexedTableBasesInCode(Img);
    EXPECT_EQ(Img.DataInCode, (std::set<va_t>{0x1190}));
    EXPECT_TRUE(Img.CodePtrRelocSlots.empty());
    EXPECT_TRUE(Img.CallDispatchRelocSlots.empty());
    EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1104));
    EXPECT_TRUE(Img.CodeAddressRelocOperands.count(0x1180));
  }
}

TEST(COFFIndexedTables, AWalkThatRunsOutOfStepsPublishesNothing) {
  // Every instruction of the run is a step of the walk; there are more of
  // them than steps, so the table read before them proves nothing.
  const size_t Steps = limits::loader::kCOFFIndexedTableEvidenceWork;
  auto Img = longWalkImage(Steps + 64, {});
  coff_loader::recordIndexedTableBasesInCode(Img);
  EXPECT_TRUE(Img.CallDispatchRelocSlots.empty());
}

TEST(COFFIndexedTables, StartsInsideOneRunShareItsSteps) {
  // The run is shorter than the steps, though the instructions each start
  // reaches by running on to the return add up to more than them: the walk
  // takes each instruction once, finishes and publishes the table. The
  // padding makes the code larger than the steps, as an image the walk may
  // run out on is.
  const size_t Steps = limits::loader::kCOFFIndexedTableEvidenceWork;
  const size_t Nops = Steps / 5 * 3;
  auto Img = longWalkImage(Nops, {Nops / 4, Nops / 2, Nops / 4 * 3}, Steps / 2);
  coff_loader::recordIndexedTableBasesInCode(Img);
  const va_t Table = Img.Segments[1].VA;
  EXPECT_TRUE(Img.CallDispatchRelocSlots.count(Table));
  EXPECT_TRUE(Img.CallDispatchRelocSlots.count(Table + 4));
}

TEST(COFFIndexedTables, ParallelStartsCountOnlyDistinctInstructions) {
  // Give the precheck enough starts for several workers. Each can reach
  // the same return, with a partial batch left at the end of its walk.
  constexpr size_t Steps = limits::loader::kCOFFIndexedTableEvidenceWork;
  constexpr size_t Starts = limits::kMinParallelIRWorkItems;
  for (const size_t Nops : {Steps / 2 + 1, Steps + 1}) {
    auto Img = longWalkImage(Nops, {}, Steps / 2);
    for (size_t I = 1; I <= Starts; ++I)
      Img.RuntimeFunctionAddrs.insert(Img.Entry + I * Nops / (Starts + 1));
    coff_loader::recordIndexedTableBasesInCode(Img);
    const va_t Table = Img.Segments[1].VA;
    EXPECT_EQ(Img.CallDispatchRelocSlots.count(Table), Nops < Steps);
    EXPECT_EQ(Img.CallDispatchRelocSlots.count(Table + 4), Nops < Steps);
  }
}
