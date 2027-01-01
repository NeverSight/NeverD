//===- ExecutableCodeOwnerIndexTests.cpp - Scoped ownership lookups -------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ARM/LiteralPool.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <set>
#include <thread>
#include <utility>

using namespace neverd;

TEST(ExecutableCodeOwnerIndex, FirstSymbolUsesRawAddressesAndInputOrder) {
  using Lookup = ExecutableCodeOwnerIndex::SymbolLookup;
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Mode = InstructionMode::Thumb;
  Image.addSymbol(".text", 0x3001, 0, false).IsSection = true;
  Image.addSymbol("memcpy", 0x3001, 0, false);
  Image.addSymbol("other", 0x1000, 8, true);
  Image.addSymbol("memset", 0x3001, 8, true);
  Image.addSymbol("even", 0x3000, 8, true);
  Image.addSymbol(".data", 0x5000, 0, false).IsSection = true;
  Image.addSymbol("", 0, 0, false);
  Image.addSymbol("later", 0, 0, true);
  Image.addSymbol("high", InvalidVA, 0, false);

  const ExecutableCodeOwnerIndex Indexed(Image, Lookup::Indexed);
  const ExecutableCodeOwnerIndex Linear(Image);
  BinaryImage Other;
  Other.addSymbol("foreign", 0x3001, 0, true);
  const ExecutableCodeOwnerIndex Foreign(Other, Lookup::Indexed);
  for (va_t Addr : {va_t{0}, va_t{0x1000}, va_t{0x1001}, va_t{0x3000},
                    va_t{0x3001}, va_t{0x4000}, va_t{0x5000}, InvalidVA}) {
    SCOPED_TRACE(Addr);
    const Symbol *Live = Image.findSymbolAt(Addr);
    EXPECT_EQ(indexedSymbolAt(Image, Addr, &Indexed), Live);
    EXPECT_EQ(indexedSymbolAt(Image, Addr, &Linear), Live);
    EXPECT_EQ(indexedSymbolAt(Image, Addr, &Foreign), Live);
    EXPECT_EQ(indexedSymbolAt(Image, Addr, nullptr), Live);
  }
  EXPECT_EQ(indexedSymbolAt(Image, 0x3001, &Indexed), &Image.Symbols[1]);
}

TEST(ExecutableCodeOwnerIndex, KernelRunsKeepFirstAliasAndShortestExtent) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.KnownCodeRanges = {{0x400, 0x408}, {0x100, 0x120}};
  Image.addSymbol("early", 0x300, 0x30, true);
  Image.addSymbol("one", 0x100, 0x40, true);
  Image.addSymbol("two", 0x200, 0x20, true);
  Image.addSymbol("three", 0x300, 0x10, true);
  Image.addSymbol("four", 0x400, 0x20, true);
  Image.addSymbol("late", 0x200, 4, true);
  const ExecutableCodeOwnerIndex Index(
      Image, ExecutableCodeOwnerIndex::SymbolLookup::Indexed);
  EXPECT_EQ(indexedSymbolAt(Image, 0x300, &Index), &Image.Symbols[0]);
  EXPECT_EQ(indexedSymbolAt(Image, 0x200, &Index), &Image.Symbols[2]);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x100, &Index), 0x120u);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x200, &Index), 0x204u);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x300, &Index), 0x310u);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x400, &Index), 0x408u);
  for (va_t At = 0xf0; At < 0x430; At += 4) {
    EXPECT_EQ(Image.hasExecutableCodeOwnerAt(At, &Index),
              Image.hasExecutableCodeOwnerAt(At))
        << At;
    EXPECT_EQ(Image.hasFunctionSymbolAt(At, &Index),
              Image.hasFunctionSymbolAt(At))
        << At;
  }
}

TEST(ExecutableCodeOwnerIndex, OrderedDirectoryBetweenUnsortedAliases) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.KnownCodeRanges = {{0x180, 0x1a0}, {0x300, 0x330}};
  Image.addSymbol("early", 0x300, 0x40, true);
  Image.addSymbol("prefix", 0x600, 0x20, true);
  for (va_t Address = 0x100; Address <= 0x500; Address += 0x80)
    Image.addSymbol("directory", Address, 0x10, true);
  Image.addSymbol("suffix", 0x80, 0x20, true);
  Image.addSymbol("late", 0x300, 4, true);
  Image.addSymbol("other", 0x280, 8, true);

  const ExecutableCodeOwnerIndex Index(
      Image, ExecutableCodeOwnerIndex::SymbolLookup::Indexed);
  EXPECT_EQ(indexedSymbolAt(Image, 0x300, &Index), &Image.Symbols.front());
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x300, &Index), 0x304u);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x180, &Index), 0x190u);
  for (va_t Address = 0x70; Address < 0x630; Address += 4) {
    SCOPED_TRACE(Address);
    EXPECT_EQ(indexedSymbolAt(Image, Address, &Index),
              Image.findSymbolAt(Address));
    EXPECT_EQ(Image.hasFunctionSymbolAt(Address, &Index),
              Image.hasFunctionSymbolAt(Address));
    EXPECT_EQ(Image.getFunctionMetadataEnd(Address, &Index),
              Image.getFunctionMetadataEnd(Address));
    EXPECT_EQ(Image.hasExecutableCodeOwnerAt(Address, &Index),
              Image.hasExecutableCodeOwnerAt(Address));
  }
}

TEST(ExecutableCodeOwnerIndex, DenseAddressSetsMatchLiveMetadata) {
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    for (const auto ISA : {Arch::X64, Arch::AArch64, Arch::ARM}) {
      const bool Thumb = ISA == Arch::ARM;
      const va_t Base = Thumb ? 0x100000 : (uint64_t{1} << 63);
      BinaryImage Image;
      Image.Format = Format;
      Image.Arch = ISA;
      Image.Mode = Thumb ? InstructionMode::Thumb : InstructionMode::Default;
      Segment Mapping;
      Mapping.VA = Base;
      Mapping.Size = 0x4000;
      Mapping.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Image.Segments.push_back(Mapping);
      // A non-code section forces the metadata ownership path inside the
      // coarse executable mapping, including the dense import-address index.
      Section Data;
      Data.VA = Base;
      Data.Size = Mapping.Size;
      Data.Flags = SegmentFlags::Readable;
      Image.Sections.push_back(Data);
      for (size_t I = 0; I != 257; ++I) {
        Symbol Sym;
        Sym.Addr = Base + I * 32 + Thumb;
        Sym.IsFunc = true;
        Sym.IsBoundaryGuess = I % 3 == 0;
        Image.Symbols.push_back(Sym);
        Image.ImportStubIndices.emplace(Base + I * 32 + 8,
                                        Image.Imports.size());
        Image.Imports.emplace_back();
      }
      const ExecutableCodeOwnerIndex Index(Image);
      for (size_t I = 0; I != 258; ++I) {
        for (const va_t Offset : {0u, 1u, 2u, 8u, 9u, 10u, 31u}) {
          const va_t Addr = Base + I * 32 + Offset;
          SCOPED_TRACE(::testing::Message() << unsigned(Format) << ' '
                                            << unsigned(ISA) << ' ' << Addr);
          EXPECT_EQ(Image.hasFunctionSymbolAt(Addr, &Index),
                    Image.hasFunctionSymbolAt(Addr));
          EXPECT_EQ(Image.hasFunctionSymbolAt(Addr, &Index, false),
                    Image.hasFunctionSymbolAt(Addr, nullptr, false));
          EXPECT_EQ(Image.hasExecutableCodeOwnerAt(Addr, &Index),
                    Image.hasExecutableCodeOwnerAt(Addr));
          EXPECT_EQ(Image.hasAuthenticatedFunctionEntryAt(Addr, &Index),
                    Image.hasAuthenticatedFunctionEntryAt(Addr));
        }
      }
    }
  }
}

TEST(ExecutableCodeOwnerIndex, ConversionKeepsFunctionRelativeArithmetic) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 0x400;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Image.Segments.push_back(std::move(Text));
  Image.Symbols.push_back(Symbol::makeFunc(0x1100, 8));
  Image.Symbols.push_back(Symbol::makeFunc(0x1120, 8));

  // The new address has its own symbol, but the original expression
  // still follows the first function if the functions move apart.
  LowFunc Func;
  Func.Entry = 0x1000;
  LowBlock Block;
  Block.StartAddr = Func.Entry;
  Block.EndAddr = Func.Entry + 4;
  LowOp Add;
  Add.Addr = Func.Entry;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = NdVar::tmp(1, 8);
  Add.addInput(NdVar::address(0x1100, 8));
  Add.addInput(NdVar::scalar(0x20, 8));
  Block.Ops.push_back(Add);
  LowOp Store;
  Store.Addr = Func.Entry;
  Store.Opcode = NdOp::STORE;
  Store.addInput(NdVar::address(0x3000, 8));
  Store.addInput(Add.Output);
  Block.Ops.push_back(Store);
  Func.Blocks.push_back(std::move(Block));

  LowToMedConverter Converter;
  const auto Check = [&](bool Folded) {
    const MedFunc Med = Converter.convert(Func, Image.Arch, Image.Format);
    ASSERT_EQ(Med.Blocks.size(), 1u);
    const auto &Ops = Med.Blocks.front().Ops;
    const auto It = std::find_if(Ops.begin(), Ops.end(), [](const MedOp &O) {
      return O.Opcode == NdOp::STORE;
    });
    ASSERT_NE(It, Ops.end());
    ASSERT_EQ(It->NumInputs, 2u);
    const MedVar *Value = &It->Inputs[1];
    if (!Value->isConst()) {
      const auto Def =
          std::find_if(Ops.begin(), Ops.end(),
                       [&](const MedOp &O) { return O.Output == *Value; });
      ASSERT_NE(Def, Ops.end());
      if (!Folded) {
        EXPECT_EQ(Def->Opcode, NdOp::INT_ADD);
        return;
      }
      ASSERT_EQ(Def->Opcode, NdOp::COPY);
      ASSERT_EQ(Def->NumInputs, 1u);
      Value = &Def->Inputs[0];
    }
    ASSERT_TRUE(Folded);
    ASSERT_TRUE(Value->isConst());
    EXPECT_EQ(Value->ConstVal, 0x1120u);
  };
  Converter.setBinaryImage(&Image);
  Check(false);
  const ExecutableCodeOwnerIndex Index(Image);
  Converter.setBinaryImage(&Image, nullptr, &Index);
  Check(false);
  // A new binding of the same image must drop the borrowed index.
  Image.Symbols.erase(Image.Symbols.begin());
  Converter.setBinaryImage(&Image);
  Check(true);
  const ExecutableCodeOwnerIndex Updated(Image);
  Converter.setBinaryImage(&Image, nullptr, &Updated);
  Check(true);
}

namespace {

BinaryImage makeMetadataImage(BinaryFormat Format = BinaryFormat::MachO,
                              bool Thumb = false) {
  BinaryImage Image;
  Image.Format = Format;
  Image.Arch = Thumb ? Arch::ARM : Arch::AArch64;
  Image.Mode = Thumb ? InstructionMode::Thumb : InstructionMode::Default;

  auto addMapping = [&](va_t VA, uint64_t Size, bool Executable) {
    Segment Mapping;
    Mapping.VA = VA;
    Mapping.Size = Size;
    Mapping.Flags = SegmentFlags::Readable;
    if (Executable)
      Mapping.Flags = Mapping.Flags | SegmentFlags::Executable;
    Image.Segments.push_back(Mapping);
    Section Data;
    Data.VA = VA;
    Data.Size = Size;
    Data.Flags = SegmentFlags::Readable;
    Image.Sections.push_back(Data);
  };
  addMapping(0, 0x1000, true);
  addMapping(0x2000, 0x100, false);
  addMapping(InvalidVA - 0x100, 0x101, true);

  // The raw Thumb spelling is instruction-owned, while its even address is
  // data-owned. Only legacy Mach-O IAT semantics may use that raw spelling.
  Section Code;
  Code.VA = 0x401;
  Code.Size = 1;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
  Image.Sections.insert(Image.Sections.begin(), Code);

  Image.Entry = 0x50;
  Image.RuntimeFunctionAddrs = {0x61};
  Image.VerifiedFunctionEntries = {0x70};
  Image.KnownCodeRanges = {{0x100, 0x140}, {0x110, 0x120}, {0x140, 0x148},
                           {0x160, 0x168}, {0x180, 0x180}, {0x198, 0x190}};
  Image.Symbols = {Symbol::makeFunc(0),
                   Symbol::makeFunc(0x200),
                   Symbol::makeFunc(0x220, 0x10),
                   Symbol::makeFunc(0x22e, 0x20),
                   Symbol::makeFunc(0x260, InvalidVA),
                   Symbol::makeFunc(InvalidVA),
                   Symbol::makeFunc(InvalidVA - 0x40, 0x20),
                   Symbol::makeFunc(0x2000),
                   Symbol::makeFunc(0x3000)};
  Symbol DataSymbol;
  DataSymbol.Addr = 0x280;
  DataSymbol.Size = 0x20;
  Image.Symbols.push_back(DataSymbol);
  Image.Imports = {{"", "legacy", 0, 0x401}, {"", "data", 0, 0x380}};
  Image.ImportStubIndices = {{0x301, 0}, {0x305, Image.Imports.size()}};
  Image.ImportStubRanges = {{0x311, 0x314}, {0x312, 0x316}, {0x316, 0x318},
                            {0x320, 0x322}, {0x330, 0x330}, {0x340, 0x338}};
  return Image;
}

void expectSame(const BinaryImage &Image,
                const ExecutableCodeOwnerIndex &Index) {
  for (va_t Addr = 0; Addr < 0x1100; ++Addr) {
    EXPECT_EQ(Image.hasExecutableCodeOwnerAt(Addr, &Index),
              Image.hasExecutableCodeOwnerAt(Addr))
        << "address " << Addr;
    EXPECT_EQ(Image.hasKnownFunctionEntryAt(Addr, &Index),
              Image.hasKnownFunctionEntryAt(Addr))
        << "address " << Addr;
  }
  for (va_t Offset = 0; Offset <= 0x110; ++Offset) {
    const va_t Addr = InvalidVA - Offset;
    EXPECT_EQ(Image.hasExecutableCodeOwnerAt(Addr, &Index),
              Image.hasExecutableCodeOwnerAt(Addr))
        << "high address " << Addr;
  }
  EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x2000, &Index));
  EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x3000, &Index));
}

} // namespace

// Unwind data can split one function into ranges that begin inside another.
// Such a start is no function's, however many ranges lie between the two, and
// neither is a range without code.
TEST(ExecutableCodeOwnerIndex, FindsWhereAKnownRangeStartsOutsideTheOthers) {
  BinaryImage Image = makeMetadataImage(BinaryFormat::ELF);
  Image.KnownCodeRanges = {{0x500, 0x600}, {0x510, 0x520}, {0x520, 0x530},
                           {0x5f0, 0x610}, {0x600, 0x608}, {0x610, 0x620},
                           {0x620, 0x620}, {0x620, 0x640}, {0x650, 0x660},
                           {0x650, 0x690}, {0x660, 0x670}, {0x690, 0x698}};
  const ExecutableCodeOwnerIndex Index(Image);
  expectSame(Image, Index);
  for (const va_t Addr : {0x500, 0x610, 0x650, 0x690})
    EXPECT_TRUE(Image.startsKnownCodeRange(Addr, &Index)) << Addr;
  for (const va_t Addr :
       {0x4ff, 0x501, 0x510, 0x520, 0x5f0, 0x600, 0x620, 0x660, 0x698})
    EXPECT_FALSE(Image.startsKnownCodeRange(Addr, &Index)) << Addr;
}

// The ranges and sized symbols that hold one byte.  A live lookup asks the
// range that begins last before the byte and so misses one around that.
TEST(ExecutableCodeOwnerIndex, FindsTheExtentThatHoldsAByte) {
  constexpr std::pair<va_t, va_t> Owned[] = {
      {0x100, 0x148}, {0x160, 0x168}, {0x220, 0x24e},
      {0x311, 0x318}, {0x320, 0x322},
  };
  for (const BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    const BinaryImage Image = makeMetadataImage(Format);
    const BinaryImage Other;
    const ExecutableCodeOwnerIndex Index(Image), Foreign(Other);
    for (va_t Addr = 0; Addr < 0x400; ++Addr) {
      SCOPED_TRACE(Addr);
      const bool Expected =
          std::any_of(std::begin(Owned), std::end(Owned), [&](const auto &R) {
            return R.first <= Addr && Addr < R.second;
          });
      EXPECT_EQ(hasExecutableCodeOwnerRange(Image, Addr, 1, &Index), Expected);
      // Wider extents preserve the nearest preceding unwind record.
      EXPECT_EQ(hasExecutableCodeOwnerRange(Image, Addr, 2, &Index),
                Image.hasExecutableCodeOwnerRange(Addr, 2));
      EXPECT_EQ(hasExecutableCodeOwnerRange(Image, Addr, 1, &Foreign),
                Image.hasExecutableCodeOwnerRange(Addr, 1));
    }
    // Neither writable data nor an unmapped address holds code.
    EXPECT_FALSE(hasExecutableCodeOwnerRange(Image, 0x2000, 1, &Index));
    EXPECT_FALSE(hasExecutableCodeOwnerRange(Image, 0x3000, 1, &Index));
  }
}

TEST(ExecutableCodeOwnerIndex, RequiresOneOwnerForTheEntireInstruction) {
  for (bool Thumb : {false, true}) {
    auto Image = makeMetadataImage(BinaryFormat::ELF, Thumb);
    Image.ImportStubRanges = {
        {0x500, 0x510}, {0x508, 0x50a}, {0x50e, 0x51c}, {0x51c, 0x520}};
    for (const auto &[Start, End] : Image.ImportStubRanges)
      Image.Symbols.push_back(
          Symbol::makeFunc(Start + 0x100 + Thumb, End - Start));
    const ExecutableCodeOwnerIndex Index(Image);
    const BinaryImage Other;
    const ExecutableCodeOwnerIndex Foreign(Other);
    auto Check = [&](va_t Address, uint64_t Size, bool Expected) {
      SCOPED_TRACE(Address);
      SCOPED_TRACE(Size);
      EXPECT_EQ(Image.hasExecutableCodeOwnerRange(Address, Size), Expected);
      for (const auto *I : {&Index, &Foreign})
        EXPECT_EQ(hasExecutableCodeOwnerRange(Image, Address, Size, I),
                  Expected);
    };
    for (va_t Base : {0x500, 0x600}) {
      // An enclosing owner survives the shorter nested interval. Neither
      // intersecting nor adjacent owners can be stitched together.
      Check(Base + 8 + Thumb, 8, true);
      Check(Base + 12, 8, false);
      Check(Base + 14, 14, true);
      Check(Base + 26, 4, false);
      Check(Base + 28, 4, true);
    }
    Check(0x11e, 4, false);
    Check(0x110, 16, true);
    Check(0x220, 0, false);
    Check(InvalidVA - 1, 4, false);
    Check(0x2000, 4, false);
  }
}

TEST(ExecutableCodeOwnerIndex, COFFCodeContentsDoNotRequireExecutePermission) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool DeclaredCode : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(DeclaredCode);
      BinaryImage Image;
      Image.Format = Format;
      Image.Arch = Arch::X64;
      Segment Mapping;
      Mapping.VA = 0x1000;
      Mapping.Size = 16;
      Mapping.Data = {0x0F, 0x0D, 0x09, 0xC3}; // prefetchw [rcx]; ret
      Mapping.Data.resize(Mapping.Size, 0xCC);
      Mapping.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Segments.push_back(Mapping);
      Section Code;
      Code.VA = Mapping.VA;
      Code.Size = 4;
      Code.Flags = Mapping.Flags;
      Code.Type = DeclaredCode ? llvm::COFF::IMAGE_SCN_CNT_CODE : 0;
      Image.Sections.push_back(Code);
      Image.Symbols.push_back(Symbol::makeFunc(Code.VA, Code.Size));
      const ExecutableCodeOwnerIndex Index(Image);
      const bool Expected = Format == BinaryFormat::COFF && DeclaredCode;
      EXPECT_EQ(Image.isCodeAddress(0x1000), Expected);
      EXPECT_EQ(Image.hasExecutableCodeOwnerAt(0x1000), Expected);
      EXPECT_EQ(Image.hasExecutableCodeOwnerAt(0x1000, &Index), Expected);
      EXPECT_EQ(Image.hasExecutableCodeOwnerRange(0x1000, 4), Expected);
      EXPECT_EQ(Image.isFunctionEntryCandidateAt(0x1000), Expected);
      EXPECT_FALSE(Image.hasExecutableCodeOwnerRange(0x1000, 5));
      EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x1004, &Index));
      EXPECT_FALSE(Image.Segments.front().isExecutable());
      EXPECT_FALSE(Image.Sections.front().isExecutable());
      if (Expected) {
        Decoder Decoder;
        ASSERT_TRUE(Decoder.init(Image));
        const auto Function = CFGBuilder().build(Image, Decoder, 0x1000);
        ASSERT_EQ(Function.Blocks.size(), 1u);
        EXPECT_EQ(Function.computedSize(), 4u);
        for (bool LLVM : {false, true}) {
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {0x1000};
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          const auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          EXPECT_EQ(Result.LowFuncs.size(), 1u);
          EXPECT_EQ(Result.MedFuncs.size(), 1u);
          if (LLVM)
            EXPECT_TRUE(Result.LlvmModule);
          else
            EXPECT_EQ(Result.HighFuncs.size(), 1u);
        }
      }
    }
}

TEST(ExecutableCodeOwnerIndex, PreservesMetadataBoundariesAndRawThumbSpelling) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool Thumb : {false, true}) {
      SCOPED_TRACE(::testing::Message() << "format " << static_cast<int>(Format)
                                        << " thumb " << Thumb);
      const BinaryImage Image = makeMetadataImage(Format, Thumb);
      const ExecutableCodeOwnerIndex Index(Image);
      expectSame(Image, Index);
      for (va_t Addr : {0ull, 0x50ull, 0x61ull, 0x70ull, 0x100ull, 0x146ull,
                        0x160ull, 0x200ull, 0x220ull, 0x240ull, 0x260ull,
                        0x301ull, 0x311ull, 0x316ull, 0x320ull})
        EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(Addr, &Index)) << Addr;
      for (va_t Addr :
           {0x80ull, 0x148ull, 0x158ull, 0x168ull, 0x180ull, 0x190ull, 0x202ull,
            0x24eull, 0x262ull, 0x280ull, 0x300ull, 0x305ull, 0x310ull,
            0x318ull, 0x330ull, 0x338ull, 0x380ull})
        EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(Addr, &Index)) << Addr;
      EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(InvalidVA, &Index));
      EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(InvalidVA - 0x20, &Index));
      if (Thumb) {
        EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x400, &Index));
        EXPECT_EQ(Image.hasExecutableCodeOwnerAt(0x401, &Index),
                  Format == BinaryFormat::MachO);
        // Known ranges retain raw endpoints; typed symbol starts normalize.
        BinaryImage Odd = makeMetadataImage(Format, true);
        Odd.KnownCodeRanges = {{0x801, 0x805}};
        Odd.Symbols = {Symbol::makeFunc(0x901, 3)};
        const ExecutableCodeOwnerIndex OddIndex(Odd);
        EXPECT_FALSE(Odd.hasExecutableCodeOwnerAt(0x801, &OddIndex));
        EXPECT_TRUE(Odd.hasExecutableCodeOwnerAt(0x803, &OddIndex));
        EXPECT_TRUE(Odd.hasExecutableCodeOwnerAt(0x900, &OddIndex));
        EXPECT_TRUE(Odd.hasExecutableCodeOwnerAt(0x902, &OddIndex));
        EXPECT_FALSE(Odd.hasExecutableCodeOwnerAt(0x904, &OddIndex));
        expectSame(Odd, OddIndex);
      }
    }
}

TEST(ExecutableCodeOwnerIndex,
     FreshScopeObservesEditsAndMismatchUsesLiveImage) {
  BinaryImage Image = makeMetadataImage();
  {
    const ExecutableCodeOwnerIndex Index(Image);
    expectSame(Image, Index);
    BinaryImage Other = Image;
    Other.ImportStubRanges = {{0x700, 0x710}};
    Other.Symbols = {Symbol::makeFunc(0x720, 4)};
    EXPECT_TRUE(Other.hasExecutableCodeOwnerAt(0x700, &Index));
    EXPECT_TRUE(Other.hasExecutableCodeOwnerAt(0x720, &Index));
    EXPECT_FALSE(Other.hasExecutableCodeOwnerAt(0x220, &Index));
    expectSame(Other, Index);
  }
  Image.ImportStubIndices.clear();
  Image.ImportStubRanges = {{0x750, 0x760}};
  Image.KnownCodeRanges = {{0x770, 0x780}};
  Image.Symbols = {Symbol::makeFunc(0x790, 4)};
  {
    const ExecutableCodeOwnerIndex Index(Image);
    expectSame(Image, Index);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x301, &Index));
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x220, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x750, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x770, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x790, &Index));
  }
  // Legacy import preclassification depends on the exact mapping, format
  // and mode. Every mutation below begins a new operation and index.
  Image.Arch = Arch::ARM;
  Image.Mode = InstructionMode::Thumb;
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x401, &Index));
  }
  Image.Sections.front().Type = 0;
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x401, &Index));
  }
  Image.Sections.front().Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
  Image.Format = BinaryFormat::ELF;
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x401, &Index));
  }
  Image.Format = BinaryFormat::MachO;
  Image.Imports.clear();
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x401, &Index));
  }
}

TEST(ExecutableCodeOwnerIndex,
     FunctionSymbolStartsAreScopedAndSafeForParallelQueries) {
  BinaryImage Image = makeMetadataImage(BinaryFormat::ELF);
  for (va_t Addr = 0x500; Addr < 0x900; Addr += 4)
    Image.Symbols.push_back(Symbol::makeFunc(Addr));
  const ExecutableCodeOwnerIndex Index(Image);
  const BinaryImage &ReadOnlyImage = Image;
  std::atomic<bool> Start{false};
  std::atomic<unsigned> Mismatches{0};
  std::vector<std::thread> Workers;
  for (unsigned Worker = 0; Worker < 8; ++Worker)
    Workers.emplace_back([&] {
      while (!Start.load(std::memory_order_acquire))
        std::this_thread::yield();
      for (unsigned Pass = 0; Pass < 4; ++Pass)
        for (va_t Addr = 0x500; Addr < 0x900; ++Addr) {
          const bool Expected = Addr % 4 == 0;
          if (ReadOnlyImage.hasFunctionSymbolAt(Addr, &Index) != Expected ||
              ReadOnlyImage.hasFunctionSymbolAt(Addr) != Expected)
            Mismatches.fetch_add(1, std::memory_order_relaxed);
        }
    });
  Start.store(true, std::memory_order_release);
  for (std::thread &Worker : Workers)
    Worker.join();
  EXPECT_EQ(Mismatches.load(), 0u);

  BinaryImage Other = Image;
  Other.Symbols = {Symbol::makeFunc(0xa00)};
  EXPECT_TRUE(Other.hasFunctionSymbolAt(0xa00, &Index));
  EXPECT_FALSE(Other.hasFunctionSymbolAt(0x500, &Index));
  Image.Symbols = {Symbol::makeFunc(0xb00)};
  EXPECT_TRUE(Image.hasFunctionSymbolAt(0xb00));
  EXPECT_FALSE(Image.hasFunctionSymbolAt(0x500));
  const ExecutableCodeOwnerIndex Updated(Image);
  EXPECT_TRUE(Image.hasFunctionSymbolAt(0xb00, &Updated));
  EXPECT_FALSE(Image.hasFunctionSymbolAt(0x500, &Updated));
}

TEST(ExecutableCodeOwnerIndex, KeepsMappingPrecedenceAndLiveEntryEvidence) {
  BinaryImage Image = makeMetadataImage();
  // First matching mapping wins even when a later RX mapping and typed
  // function cover the same address.
  Segment Data;
  Data.VA = 0x220;
  Data.Size = 0x10;
  Data.Flags = SegmentFlags::Readable;
  Image.Segments.insert(Image.Segments.begin(), Data);
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x220, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x230, &Index));
    expectSame(Image, Index);
    // These sets are read by the canonical predicate, never snapshotted.
    Image.Entry = 0x800;
    Image.RuntimeFunctionAddrs.insert(0x810);
    Image.VerifiedFunctionEntries.insert(0x820);
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x800, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x810, &Index));
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x820, &Index));
  }
  Image.Segments.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable;
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x220, &Index));
  }
  // An overlapping first data section hides the later instruction section.
  Section FirstData = Image.Sections[1];
  Image.Sections.insert(Image.Sections.begin(), FirstData);
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(0x401, &Index));
    expectSame(Image, Index);
  }
}

TEST(ExecutableCodeOwnerIndex,
     ArmELFMappingDataBeatsExecutableSectionAndFunctionExtent) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::ARM;
  Image.Mode = InstructionMode::ARM;
  Segment Text;
  Text.VA = 0x100;
  Text.Size = 0x80;
  Text.Data.resize(0x80);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Segments.push_back(Text);
  Section TextSection;
  TextSection.VA = Text.VA;
  TextSection.Size = Text.Size;
  TextSection.Flags = Text.Flags;
  Image.Sections.push_back(TextSection);
  Image.Symbols = {Symbol::makeFunc(0x100, 0x80)};

  // Without mapping symbols the section remains the only code evidence.
  EXPECT_TRUE(Image.isCodeAddress(0x148));
  Image.ARMCodeRegions = {{0x100, 0x140, ARMCodeRegionKind::ARM},
                          {0x140, 0x160, ARMCodeRegionKind::Data},
                          {0x160, 0x180, ARMCodeRegionKind::ARM}};
  Image.Segments[0].Data[0x40] = 0x78;
  Image.Segments[0].Data[0x41] = 0x56;
  Image.Segments[0].Data[0x42] = 0x34;
  Image.Segments[0].Data[0x43] = 0x12;
  EXPECT_EQ(Image.readImmutableARMLiteral(0x140, 4), 0x12345678u);
  EXPECT_FALSE(Image.readImmutableARMLiteral(0x13c, 4));
  EXPECT_FALSE(Image.readImmutableARMLiteral(0x15e, 4));
  Image.Relocations.push_back(RelocationEntry{.Address = 0x140});
  EXPECT_FALSE(Image.readImmutableARMLiteral(0x140, 4));
  Image.Relocations.clear();
  const ExecutableCodeOwnerIndex Index(Image);
  EXPECT_TRUE(Image.isCodeRange(0x130, 4));
  EXPECT_FALSE(Image.isCodeRange(0x130, 0x38));
  EXPECT_FALSE(Image.isCodeRange(0x13c, 8));
  EXPECT_TRUE(Image.isCodeRange(0x160, 4));
  for (va_t Addr : {0x140ull, 0x148ull, 0x15full}) {
    EXPECT_FALSE(Image.isCodeAddress(Addr));
    EXPECT_TRUE(Image.isDataAddress(Addr));
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(Addr));
    EXPECT_FALSE(Image.hasExecutableCodeOwnerAt(Addr, &Index));
    EXPECT_EQ(Image.mappedObjectOwnerEnd(Addr), 0x160u);
  }
  EXPECT_TRUE(Image.hasExecutableCodeOwnerAt(0x160, &Index));
}

// A linked file without mapping symbols says nowhere which bytes among its code
// are data. Whoever loads some gets what the file holds, save what a relocation
// may write.
TEST(ExecutableCodeOwnerIndex, ArmLiteralsNeedNoMappingSymbols) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::ARM;
  Image.Mode = InstructionMode::MixedARMThumb;
  Segment Text;
  Text.VA = 0x100;
  Text.Size = 0x80;
  Text.Data.resize(0x80);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Segments.push_back(Text);
  Image.addSection(".text", Text.VA, Text.Size, Text.Flags);
  const uint8_t Word[] = {0x78, 0x56, 0x34, 0x12};
  std::copy(std::begin(Word), std::end(Word),
            Image.Segments[0].Data.begin() + 0x40);

  const auto Reads = [&](va_t At, uint16_t Size) {
    indexARMRelocations(Image);
    return Image.readImmutableARMLiteral(At, Size);
  };
  EXPECT_EQ(Reads(0x140, 4), 0x12345678u);
  EXPECT_EQ(Reads(0x141, 2), 0x3456u);
  // A relocation writes a word, or in a PE image both moves of an address.
  for (const auto &[Format, Before] :
       {std::pair(BinaryFormat::ELF, 4u), std::pair(BinaryFormat::COFF, 8u)}) {
    Image.Format = Format;
    for (va_t Field = 0x140 - Before; Field <= 0x144; ++Field) {
      SCOPED_TRACE(Field);
      Image.Relocations = {RelocationEntry{.Address = Field}};
      EXPECT_EQ(Reads(0x140, 4).has_value(),
                Field == 0x140 - Before || Field == 0x144);
    }
    Image.Relocations.clear();
  }
  // Nor are the bytes behind a word that holds an address a pair of moves.
  llvm::support::endian::write32le(Image.Segments[0].Data.data() + 0x3C, 0x120);
  Image.BaseRelocations = {{0x13C, 0}};
  EXPECT_FALSE(Reads(0x140, 4));
  Image.DataPtrRelocSlots.insert(0x13C);
  Image.DataPtrRelocTargetOwners[0x13C] = Text.VA;
  EXPECT_EQ(Reads(0x140, 4), 0x12345678u);
  EXPECT_FALSE(Reads(0x13C, 4));
  Image.BaseRelocations.clear();
  Image.DataPtrRelocSlots.clear();
  Image.DataPtrRelocTargetOwners.clear();
  Image.Format = BinaryFormat::ELF;
  // Its relocations say of an object file what a linker has yet to do.
  Image.IsRelocatable = true;
  EXPECT_FALSE(Reads(0x140, 4));
  Image.IsRelocatable = false;
  // Nor does a word last that the program may write.
  Image.Segments[0].Flags = Text.Flags | SegmentFlags::Writable;
  EXPECT_FALSE(Reads(0x140, 4));
}

// The word a relocation makes an address is that one for good, and what it
// names has to lie in the image.
TEST(ExecutableCodeOwnerIndex, ArmLiteralsThatAreAddressesNameTheirOwner) {
  constexpr va_t Code = 0x100, Data = 0x200, Pool = 0x140;
  const auto Make = [&](uint32_t Word) {
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Arch::ARM;
    Image.Bits = Bitness::Bits32;
    Image.Mode = InstructionMode::MixedARMThumb;
    for (const va_t VA : {Code, Data}) {
      Segment Seg;
      Seg.VA = VA;
      Seg.Size = 0x80;
      Seg.Data.resize(0x80);
      Seg.Flags = VA == Code ? SegmentFlags::Readable | SegmentFlags::Executable
                             : SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Segments.push_back(Seg);
      Image.addSection(VA == Code ? ".text" : ".data", VA, 0x80, Seg.Flags);
    }
    llvm::support::endian::write32le(
        Image.Segments[0].Data.data() + (Pool - Code), Word);
    return Image;
  };

  // A variable, and the end of all of them.
  for (const uint32_t Word : {0x204u, 0x280u}) {
    BinaryImage Image = Make(Word);
    Image.DataPtrRelocSlots.insert(Pool);
    Image.DataPtrRelocTargetOwners[Pool] = Data;
    const auto Literal = readARMAddressLiteral(Image, Pool);
    ASSERT_TRUE(Literal);
    EXPECT_EQ(Literal->Word, Word);
    EXPECT_EQ(Literal->OwnerVA, Data);
    EXPECT_FALSE(Literal->IsCode);
    // The loader calls it both only where the file contradicts itself.
    Image.CodePtrRelocSlots.insert(Pool);
    EXPECT_FALSE(readARMAddressLiteral(Image, Pool));
  }

  // A Thumb function, with the bit that says so.
  BinaryImage Image = Make(0x121);
  EXPECT_FALSE(readARMAddressLiteral(Image, Pool));
  Image.CodePtrRelocSlots.insert(Pool);
  const auto Literal = readARMAddressLiteral(Image, Pool);
  ASSERT_TRUE(Literal);
  EXPECT_EQ(Literal->Word, 0x121u);
  EXPECT_EQ(Literal->OwnerVA, Code);
  EXPECT_TRUE(Literal->IsCode);

  // The program may write another address there.
  Image.Segments[0].Flags = Image.Segments[1].Flags;
  EXPECT_FALSE(readARMAddressLiteral(Image, Pool));
}

TEST(ExecutableCodeOwnerIndex, FunctionEndsKeepExactRawEntriesAndSmallestEnd) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool Thumb : {false, true}) {
      BinaryImage Image = makeMetadataImage(Format, Thumb);
      Image.KnownCodeRanges = {
          {0x100, 0x140},     {0x100, 0x120}, {0x110, 0x150},
          {0x140, 0x180},     {0x180, 0x180}, {0x190, 0x188},
          {0x200, InvalidVA}, {0x300, 0x340}, {0x300, 0x310},
          {0x401, 0x411},     {0, 0x10},      {InvalidVA - 8, InvalidVA}};
      Image.Symbols = {Symbol::makeFunc(0, 4),
                       Symbol::makeFunc(0x100, 0x18),
                       Symbol::makeFunc(0x200, 0x20),
                       Symbol::makeFunc(0x220),
                       Symbol::makeFunc(0x230, InvalidVA),
                       Symbol::makeFunc(0x240, InvalidVA - 0x240),
                       Symbol::makeFunc(0x300, 0x20),
                       Symbol::makeFunc(0x401, 4),
                       Symbol::makeFunc(InvalidVA - 16, 8),
                       Symbol::makeFunc(InvalidVA, 1)};
      Symbol Data;
      Data.Addr = 0x500;
      Data.Size = 4;
      Image.Symbols.push_back(Data);
      const std::pair<va_t, va_t> Expected[] = {{0, 4},
                                                {1, InvalidVA},
                                                {0x100, 0x118},
                                                {0x108, InvalidVA},
                                                {0x110, 0x150},
                                                {0x140, 0x180},
                                                {0x180, InvalidVA},
                                                {0x190, InvalidVA},
                                                {0x200, 0x220},
                                                {0x220, InvalidVA},
                                                {0x230, InvalidVA},
                                                {0x240, InvalidVA},
                                                {0x300, 0x310},
                                                {0x400, InvalidVA},
                                                {0x401, 0x405},
                                                {0x402, InvalidVA},
                                                {0x500, InvalidVA},
                                                {InvalidVA - 16, InvalidVA - 8},
                                                {InvalidVA - 8, InvalidVA},
                                                {InvalidVA, InvalidVA}};
      const auto CheckOrder = [&] {
        const ExecutableCodeOwnerIndex Index(Image);
        for (const auto &[Entry, End] : Expected) {
          EXPECT_EQ(Image.getFunctionMetadataEnd(Entry), End) << Entry;
          EXPECT_EQ(Image.getFunctionMetadataEnd(Entry, &Index), End) << Entry;
        }
      };
      CheckOrder();
      std::reverse(Image.KnownCodeRanges.begin(), Image.KnownCodeRanges.end());
      std::reverse(Image.Symbols.begin(), Image.Symbols.end());
      CheckOrder();
      std::sort(Image.KnownCodeRanges.begin(), Image.KnownCodeRanges.end());
      std::sort(
          Image.Symbols.begin(), Image.Symbols.end(),
          [](const Symbol &A, const Symbol &B) { return A.Addr < B.Addr; });
      CheckOrder();
    }
}

TEST(ExecutableCodeOwnerIndex, FunctionEndScopeObservesEditsAndImageMismatch) {
  BinaryImage Image = makeMetadataImage();
  Image.KnownCodeRanges = {{0x100, 0x140}};
  Image.Symbols = {Symbol::makeFunc(0x200, 0x20)};
  {
    const ExecutableCodeOwnerIndex Index(Image);
    EXPECT_EQ(Image.getFunctionMetadataEnd(0x100, &Index), 0x140u);
    EXPECT_EQ(Image.getFunctionMetadataEnd(0x200, &Index), 0x220u);
    EXPECT_EQ(Image.getFunctionMetadataEnd(0x300, &Index), InvalidVA);
    BinaryImage Other = Image;
    Other.KnownCodeRanges = {{0x100, 0x110}, {0x300, 0x340}};
    Other.Symbols.clear();
    EXPECT_EQ(Other.getFunctionMetadataEnd(0x100, &Index), 0x110u);
    EXPECT_EQ(Other.getFunctionMetadataEnd(0x200, &Index), InvalidVA);
    EXPECT_EQ(Other.getFunctionMetadataEnd(0x300, &Index), 0x340u);
  }
  Image.KnownCodeRanges = {{0x300, 0x310}};
  Image.Symbols = {Symbol::makeFunc(0x100, 8)};
  const ExecutableCodeOwnerIndex Updated(Image);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x100, &Updated), 0x108u);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x200, &Updated), InvalidVA);
  EXPECT_EQ(Image.getFunctionMetadataEnd(0x300, &Updated), 0x310u);
}

TEST(ExecutableCodeOwnerIndex, IndexedFunctionEndsPreserveNativeInteriorRoots) {
  enum class Bound {
    Metadata,
    Exception,
    NextEntry,
    NextOnly,
    Containing,
    None
  };
  constexpr va_t Entry = 0x1000;
  for (Arch TargetArch : {Arch::AArch64, Arch::X64})
    for (Bound Kind : {Bound::Metadata, Bound::Exception, Bound::NextEntry,
                       Bound::NextOnly, Bound::Containing, Bound::None}) {
      SCOPED_TRACE(static_cast<int>(TargetArch));
      SCOPED_TRACE(static_cast<int>(Kind));
      BinaryImage Image;
      Image.Format = BinaryFormat::MachO;
      Image.Arch = TargetArch;
      Image.Bits = Bitness::Bits64;
      Image.Entry = Entry;
      Segment Text;
      Text.VA = Entry;
      Text.Size = Text.FileSz = 0x40;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(Text.Size);
      for (size_t Offset = 0; Offset < Text.Size; Offset += 0x10) {
        if (TargetArch == Arch::AArch64) {
          Text.Data[Offset] = 0xc0;
          Text.Data[Offset + 1] = 0x03;
          Text.Data[Offset + 2] = 0x5f;
          Text.Data[Offset + 3] = 0xd6; // ret
        } else {
          Text.Data[Offset] = 0xc3; // ret
        }
      }
      Image.Segments.push_back(std::move(Text));
      Segment Data;
      Data.VA = 0x8000;
      Data.Size = Data.FileSz = 3 * sizeof(uint64_t);
      Data.Flags = SegmentFlags::Readable;
      Data.Data.resize(Data.Size);
      for (size_t I = 0; I < 3; ++I) {
        const va_t Target = Entry + (I + 1) * 0x10;
        for (unsigned Byte = 0; Byte < sizeof(uint64_t); ++Byte)
          Data.Data[I * sizeof(uint64_t) + Byte] =
              static_cast<uint8_t>(Target >> (8 * Byte));
        Image.CodePtrRelocSlots.insert(Data.VA + I * sizeof(uint64_t));
      }
      Image.Segments.push_back(std::move(Data));
      Image.KnownCodeRanges = {{Entry, Entry + 0x40},
                               {Entry + 0x10, Entry + 0x40}};
      Image.Symbols = {Symbol::makeFunc(Entry, 0x30)};
      std::set<va_t> Entries{Entry};
      std::set<va_t> Expected{Entry, Entry + 0x10, Entry + 0x20};
      if (Kind == Bound::Exception || Kind == Bound::Containing) {
        ExceptionFunction Metadata;
        Metadata.Kind = RuntimeFunctionKind::Primary;
        Metadata.CodeRange = {Kind == Bound::Exception ? Entry : Entry - 0x10,
                              Entry + 0x20};
        Image.ExceptionMetadata.Functions.push_back(Metadata);
        if (Kind == Bound::Exception)
          Expected.erase(Entry + 0x20);
      }
      if (Kind == Bound::NextEntry) {
        Entries.insert(Entry + 0x20);
        Expected.erase(Entry + 0x20);
      }
      if (Kind == Bound::NextOnly || Kind == Bound::None) {
        Image.KnownCodeRanges = {{Entry, InvalidVA}};
        Image.Symbols = {Symbol::makeFunc(Entry, InvalidVA - Entry)};
        if (Kind == Bound::NextOnly)
          Entries.insert(Entry + 0x30);
        else
          Expected = {Entry};
      }

      const ExecutableCodeOwnerIndex Index(Image);
      BinaryImage Other = Image;
      Other.KnownCodeRanges = {{Entry, Entry + 0x10}};
      Other.Symbols.clear();
      const ExecutableCodeOwnerIndex ForeignIndex(Other);
      Decoder Dec;
      ASSERT_TRUE(Dec.init(TargetArch));
      CFGBuilder Builder;
      Builder.setKnownFuncEntries(&Entries);
      std::set<va_t> LiveRoots;
      for (const ExecutableCodeOwnerIndex *Owners :
           {static_cast<const ExecutableCodeOwnerIndex *>(nullptr), &Index,
            &ForeignIndex}) {
        Builder.setExecutableCodeOwnerIndex(Owners);
        const LowFunc Func = Builder.build(Image, Dec, Entry);
        std::set<va_t> Starts;
        for (const auto &Block : Func.Blocks)
          Starts.insert(Block.StartAddr);
        EXPECT_EQ(Starts, Expected);
        EXPECT_EQ(Func.DecodedInstructionCount, Expected.size());
        EXPECT_EQ(Func.LiftedInstructionCount, Expected.size());
        if (!Owners)
          LiveRoots = Func.ModuleAnalysisRoots;
        else
          EXPECT_EQ(Func.ModuleAnalysisRoots, LiveRoots);
      }
    }
}
