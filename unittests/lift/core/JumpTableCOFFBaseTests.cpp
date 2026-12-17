//===- JumpTableCOFFBaseTests.cpp - Exact PE table-base uses -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
constexpr va_t ImageBase = 0x140000000;
constexpr va_t Entry = ImageBase + 0x1000;

struct Writer {
  std::vector<uint8_t> Code;
  void put(std::initializer_list<uint8_t> Bytes) {
    Code.insert(Code.end(), Bytes);
  }
  size_t u32(uint32_t Value) {
    size_t At = Code.size();
    for (unsigned I = 0; I < 4; ++I)
      Code.push_back(static_cast<uint8_t>(Value >> (8 * I)));
    return At;
  }
  void patch(size_t At, uint32_t Value) {
    for (unsigned I = 0; I < 4; ++I)
      Code[At + I] = static_cast<uint8_t>(Value >> (8 * I));
  }
  void branch(size_t At, size_t To) {
    patch(At, static_cast<uint32_t>(To - At - 4));
  }
  void baseLEA(va_t Value) {
    put({0x4c, 0x8d, 0x1d}); // lea r11, [rip + disp32]
    u32(static_cast<uint32_t>(Value - (Entry + Code.size() + 4)));
  }
};

struct Fixture {
  BinaryImage Image;
  std::vector<va_t> Targets;
  va_t Branch = InvalidVA;
  /// signedTwoLevel's signed offsets and then its index bytes.
  std::pair<va_t, va_t> Tables{InvalidVA, InvalidVA};
};

BinaryImage textImage(const std::vector<uint8_t> &Code, size_t FunctionEnd) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = ImageBase;
  Image.Entry = Entry;
  Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = Text.FileSz = Code.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = Code;
  Image.Segments.push_back(std::move(Text));
  Section Sec;
  Sec.Name = ".text";
  Sec.VA = Entry;
  Sec.Size = Code.size();
  Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Sections.push_back(std::move(Sec));
  Image.Symbols.push_back(Symbol::makeFunc(Entry, FunctionEnd));
  Image.Symbols.front().Name = "table_base_fixture";
  Image.KnownCodeRanges.emplace_back(Entry, Entry + FunctionEnd);
  return Image;
}

// Three separate RIP-relative LEAs: byte selectors, signed displacements,
// and a code anchor in the middle of the cases. Both tables are among the
// code, with the function's recorded end partway through the index bytes.
// Slot zero begins with 1e (invalid in long mode), so the LEA of the offsets
// takes them as data (CFGBuilder::codeRefDecodesAsCode). With RetFirstSlot
// the last case moves until slot zero begins with c3 (`ret`): that LEA then
// roots code among the offsets, which only a proved dispatch removes.
Fixture signedTwoLevel(const std::string &Variant, bool RetFirstSlot = false) {
  Writer W;
  W.put({0x85, 0xd2, 0x0f, 0x85}); // test edx, edx; jne default
  const size_t Side = W.u32(0);
  W.put({0x89, 0xc8, 0x83, 0xf8, 0x05}); // mov eax, ecx; cmp eax, 5
  W.put({0x0f, 0x87});                   // ja default
  const size_t Above = W.u32(0);
  if (Variant == "signed-guard")
    W.Code[Above - 1] = 0x8f; // jg does not exclude negative selectors
  W.put({0x48, 0x8d, 0x0d});
  const size_t IndexRef = W.u32(0);
  W.put({0x48, 0x0f, 0xb6, 0x04, 0x01}); // movzx rax, byte [rcx+rax]
  W.put({0x48, 0x8d, 0x0d});
  const size_t TableRef = W.u32(0);
  if (Variant == "unsigned")
    W.put({0x8b, 0x04, 0x81}); // mov eax, [rcx+rax*4]
  else
    W.put({0x48, 0x63, 0x04, 0x81}); // movsxd rax, [rcx+rax*4]
  W.put({0x48, 0x8d, 0x0d});
  const size_t AnchorRef = W.u32(0);
  W.put({0x48, 0x03, 0xc1}); // add rax, rcx
  const va_t Branch = Entry + W.Code.size();
  W.put({0xff, 0xe0}); // jmp rax
  std::vector<va_t> Cases;
  for (unsigned I = 0; I < 6; ++I) {
    if (RetFirstSlot && I == 5)
      W.Code.resize(Cases[2] - Entry + 0xc3, 0xcc);
    Cases.push_back(Entry + W.Code.size());
    W.put({0xb8});
    W.u32(10 + I);
    W.put({0xc3, 0xcc, 0xcc, 0xcc, 0xcc});
  }
  const va_t Anchor = Cases[2];
  W.branch(AnchorRef, Anchor - Entry);
  const size_t Default = W.Code.size();
  W.branch(Above, Default);
  W.put({0x31, 0xc0, 0xc3});
  const size_t Table = W.Code.size();
  W.branch(TableRef, Table);
  for (auto It = Cases.rbegin(); It != Cases.rend(); ++It)
    W.u32(static_cast<uint32_t>(*It - Anchor));
  W.branch(Side, Variant == "edge" ? W.Code.size() : Default);
  W.branch(IndexRef, W.Code.size());
  W.put({5, 4, 3, 2, 1, 0});
  if (Variant == "bad-index")
    W.Code.back() = 6;
  if (Variant == "repeated") {
    W.Code[W.Code.size() - 2] = 2;
    Cases[4] = Cases[3];
  }
  auto Image = textImage(W.Code, W.Code.size() - 1);
  if (Variant == "relocated")
    Image.DataPtrRelocSlots.insert(Entry + Table);
  return {std::move(Image),
          std::move(Cases),
          Branch,
          {Entry + Table, Entry + W.Code.size()}};
}

// Whether an instruction \p Low decodes begins in [Range.first, Range.second).
bool decodesIn(const LowFunc &Low, std::pair<va_t, va_t> Range) {
  for (const auto &Block : Low.Blocks)
    for (const auto &Insn : Block.InstructionBoundaries)
      if (Insn.Address >= Range.first && Insn.Address < Range.second)
        return true;
  return false;
}

Fixture makeFixture(unsigned FillerBlocks, const std::string &Variant) {
  const std::string Kind =
      Variant.starts_with("composite-") ? Variant.substr(10) : Variant;
  const va_t RuntimeBase = Kind == "otherbase" ? Entry : ImageBase;
  Writer W;
  W.put({0x85, 0xd2, 0x0f, 0x85}); // test edx; jne side path
  size_t SideBranch = W.u32(0);
  if (Kind == "scalar") {
    W.put({0x49, 0xbb}); // movabs r11, imagebase (no address provenance)
    W.u32(static_cast<uint32_t>(ImageBase));
    W.u32(static_cast<uint32_t>(ImageBase >> 32));
  } else {
    W.baseLEA(RuntimeBase);
  }
  W.put({0xe9});
  size_t ToDispatch = W.u32(0);
  size_t Side = W.Code.size();
  W.branch(SideBranch, Side);
  for (unsigned I = 0; I < FillerBlocks; ++I)
    W.put({0x83, 0xc0, 0x01, 0xeb, 0x00}); // add eax,1; jmp next
  if (Kind == "decoy" || Kind == "divergent")
    W.baseLEA(Entry);
  size_t SideToDispatch = 0;
  if (Kind == "divergent") {
    W.put({0xe9});
    SideToDispatch = W.u32(0);
  } else {
    W.put({0xc3});
  }
  size_t Dispatch = W.Code.size();
  W.branch(ToDispatch, Dispatch);
  if (SideToDispatch)
    W.branch(SideToDispatch, Dispatch);
  if (Kind == "partial")
    W.put({0x41, 0xb3, 0x01}); // mov r11b, 1
  if (Kind == "full")
    W.put({0x45, 0x31, 0xdb}); // xor r11d, r11d
  size_t CallSlot = 0;
  if (Kind.starts_with("call")) {
    W.put({0xe8});
    CallSlot = W.u32(0);
  }
  W.put({0x89, 0xc9, 0x83, 0xf9, 0x05, 0x0f, 0x87});
  size_t DefaultBranch = W.u32(0);
  size_t IndexTableSlot = 0;
  const bool Composite = Variant.starts_with("composite");
  if (Composite) {
    W.put({0x41, 0x0f, 0xb6, 0x84, 0x0b});
    IndexTableSlot = W.u32(0); // movzx eax,byte[r11+rcx+outer RVA]
  }
  W.put({0x41, 0x8b, 0x8c, Composite ? uint8_t{0x83} : uint8_t{0x8b}});
  size_t TableSlot = W.u32(0);
  if (Kind == "postload")
    W.put({0x41, 0xb3, 0x01}); // clobber anchor after the LOAD
  W.put({0x4c, 0x01, 0xd9});   // add rcx,r11
  const va_t Branch = Entry + W.Code.size();
  W.put({0xff, 0xe1});
  std::vector<va_t> Targets;
  std::vector<size_t> ReturnJumps;
  for (int I = 0; I < 6; ++I) {
    Targets.push_back(Entry + W.Code.size());
    W.put({0xb8}); // mov eax, independently expected case result
    W.u32(10 + I);
    if (Kind == "shared-return") {
      W.put({0xe9});
      ReturnJumps.push_back(W.u32(0));
    } else {
      W.put({0xc3, 0xcc});
    }
  }
  size_t Default = W.Code.size();
  W.put({0xc3, 0xcc, 0xcc, 0xcc});
  W.branch(DefaultBranch, Default);
  for (size_t Jump : ReturnJumps)
    W.branch(Jump, Default);
  const size_t FunctionEnd = W.Code.size();
  const size_t Helper = W.Code.size();
  size_t NestedCall = 0;
  if (Kind == "call")
    W.put({0x41, 0xb3, 0x01}); // an actual partial write to the table base
  if (Kind == "call-unknown")
    W.put({0xff, 0xd0}); // an opaque callee may change the base
  if (Kind == "call-transitive" || Kind == "call-transitive-clobber") {
    W.put({0xe8});
    NestedCall = W.u32(0);
  }
  W.put({0xc3, 0xcc, 0xcc, 0xcc});
  const size_t HelperEnd = W.Code.size();
  const size_t Leaf = W.Code.size();
  if (NestedCall) {
    W.branch(NestedCall, Leaf);
    if (Kind == "call-transitive-clobber")
      W.put({0x45, 0x31, 0xdb}); // xor r11d,r11d, including the high half
    W.put({0x31, 0xc0, 0xc3});   // modifies only the result and flags
  }
  const size_t LeafEnd = W.Code.size();
  if (CallSlot)
    W.branch(CallSlot, Helper);
  const size_t Table = W.Code.size();
  W.patch(TableSlot, static_cast<uint32_t>(Entry + Table - RuntimeBase));
  for (va_t Target : Targets)
    W.u32(static_cast<uint32_t>(Target - RuntimeBase));
  W.u32(static_cast<uint32_t>(Targets.back() - RuntimeBase));
  if (Composite) {
    W.patch(IndexTableSlot,
            static_cast<uint32_t>(Entry + W.Code.size() - ImageBase));
    W.put({0, 1, 2, 3, 4, 5});
  }
  BinaryImage Image = textImage(W.Code, FunctionEnd);
  Image.Symbols.push_back(Symbol::makeFunc(Entry + Helper, HelperEnd - Helper));
  Image.KnownCodeRanges.emplace_back(Entry + Helper, Entry + HelperEnd);
  if (NestedCall) {
    Image.Symbols.push_back(Symbol::makeFunc(Entry + Leaf, LeafEnd - Leaf));
    Image.KnownCodeRanges.emplace_back(Entry + Leaf, Entry + LeafEnd);
  }
  return {std::move(Image), std::move(Targets), Branch};
}

LowFunc recover(const Fixture &F, std::optional<size_t> Budget = std::nullopt) {
  Decoder D;
  EXPECT_TRUE(D.init(F.Image.Arch, F.Image.Mode));
  CFGBuilder Builder;
  std::set<va_t> Entries{Entry};
  Builder.setKnownFuncEntries(&Entries);
  if (Budget)
    Builder.setMaskFixedPointEvidenceBudgetForTesting(*Budget);
  return Builder.build(F.Image, D, Entry, "table_base_fixture");
}

void expectExact(const Fixture &F, const LowFunc &Low) {
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().InsnAddr, F.Branch);
  EXPECT_EQ(Low.JumpTables.front().Targets, F.Targets);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_TRUE(Low.DecodeFailureAddresses.empty());
  EXPECT_TRUE(Low.UnsupportedInstructionAddresses.empty());
}

TEST(COFFTableBase, UsesControlFlowInsteadOfLexicalDistance) {
  for (unsigned Count : {0u, 32u, 160u})
    for (const std::string Variant : {"valid", "composite", "decoy"}) {
      SCOPED_TRACE(Variant + " blocks=" + std::to_string(Count));
      const auto F = makeFixture(Count, Variant);
      expectExact(F, recover(F));
    }
}

TEST(COFFTableBase, RejectsConflictingOrNonAddressDefinitions) {
  for (const std::string Variant :
       {"divergent", "partial", "full", "call", "call-unknown",
        "call-transitive-clobber", "postload", "scalar"})
    for (bool Composite : {false, true}) {
      const std::string Kind = Composite ? "composite-" + Variant : Variant;
      SCOPED_TRACE(Kind);
      const auto F = makeFixture(32, Kind);
      EXPECT_TRUE(recover(F).JumpTables.empty());
    }
}

TEST(COFFTableBase, DecodedCallTreeKeepsUntouchedVolatileBase) {
  for (const std::string Variant : {"call-preserved", "call-transitive"})
    for (bool Composite : {false, true}) {
      const std::string Kind = Composite ? "composite-" + Variant : Variant;
      SCOPED_TRACE(Kind);
      const auto F = makeFixture(32, Kind);
      expectExact(F, recover(F));
      // An exhausted proof cannot borrow the facts of a previous build.
      EXPECT_TRUE(recover(F, size_t{0}).JumpTables.empty());
      expectExact(F, recover(F));
    }
}

TEST(COFFTableBase, KeepsOtherRelativeAnchors) {
  for (unsigned Count : {0u, 32u, 160u}) {
    SCOPED_TRACE(Count);
    const auto F = makeFixture(Count, "otherbase");
    expectExact(F, recover(F));
  }
}

TEST(COFFTableBase, SignedTwoLevelUsesCodeAnchorAndKeepsTablesOutOfCode) {
  for (bool RetFirstSlot : {false, true}) {
    SCOPED_TRACE(RetFirstSlot ? "c3 first" : "1e first");
    const auto F = signedTwoLevel("signed", RetFirstSlot);
    const auto Low = recover(F);
    ASSERT_NO_FATAL_FAILURE(expectExact(F, Low));
    const auto &Table = Low.JumpTables.front();
    EXPECT_TRUE(Table.TwoLevelIndex);
    EXPECT_TRUE(Table.IsRelative);
    EXPECT_TRUE(Table.IsSigned);
    EXPECT_FALSE(Table.IsPEImageRelativeRVA);
    EXPECT_TRUE(Table.HasTargetBase);
    EXPECT_EQ(Table.TargetBase, F.Targets[2]);
    ASSERT_TRUE(Table.TwoLevelIndexRange);
    EXPECT_EQ(Table.TwoLevelIndexRange->PhysicalSlotCount, 6u);
    for (const auto &Block : Low.Blocks)
      for (const auto &Insn : Block.InstructionBoundaries)
        EXPECT_FALSE(Table.ownsStorageAddress(Insn.Address));
    for (va_t Address : Low.CodeRefTargets)
      EXPECT_FALSE(Table.ownsStorageAddress(Address));
    EXPECT_FALSE(decodesIn(Low, F.Tables));
    EXPECT_TRUE(Low.TruncatedPathAddresses.empty());
    const auto Repeated = signedTwoLevel("repeated", RetFirstSlot);
    expectExact(Repeated, recover(Repeated));
    EXPECT_TRUE(recover(F, size_t{0}).JumpTables.empty());
  }
}

TEST(COFFTableBase, SignedTwoLevelRequiresExactTargetsAndDisjointCode) {
  for (bool RetFirstSlot : {false, true})
    for (const std::string Variant :
         {"unsigned", "bad-index", "signed-guard", "edge", "relocated"}) {
      SCOPED_TRACE(Variant + (RetFirstSlot ? ", c3 first" : ", 1e first"));
      const auto F = signedTwoLevel(Variant, RetFirstSlot);
      const auto Low = recover(F);
      EXPECT_TRUE(Low.JumpTables.empty());
      EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(F.Branch), 0u);
      if (Variant == "edge") {
        // A real branch decodes the index bytes, which end mid-instruction.
        EXPECT_FALSE(Low.DecodeFailureAddresses.empty());
        for (va_t Address : Low.DecodeFailureAddresses) {
          EXPECT_GE(Address, F.Tables.first);
          EXPECT_LT(Address, F.Tables.second);
        }
        continue;
      }
      // A refused dispatch claims no table bytes. The LEA of the offsets
      // roots code in them when slot zero decodes as `ret`, and leaves them
      // data when it decodes as no instruction.
      EXPECT_EQ(decodesIn(Low, F.Tables), RetFirstSlot);
      EXPECT_TRUE(Low.DecodeFailureAddresses.empty());
    }
}

TEST(COFFTableBase, ExhaustionCannotPublishAPartialTable) {
  for (const std::string Variant : {"valid", "composite"}) {
    const auto F = makeFixture(160, Variant);
    for (size_t Budget : {size_t{0}, size_t{1}, size_t{2048}}) {
      SCOPED_TRACE(Variant + " budget=" + std::to_string(Budget));
      EXPECT_TRUE(recover(F, Budget).JumpTables.empty());
    }
    expectExact(F, recover(F));
  }
}

TEST(COFFTableBase, ReplaysBothTablesAfterDiscoveringAnotherDispatch) {
  auto F = makeFixture(0, "composite");
  auto &Code = F.Image.Segments.front().Data;
  Writer W;
  W.Code = Code;
  // The first table's cases discover a common successor containing 32 new
  // block starts and a second switch. None is decoded before the first table.
  const size_t Growth = W.Code.size();
  for (va_t Case : F.Targets) {
    const size_t Offset = Case - Entry;
    ASSERT_LT(Growth - Offset - 2, 128u);
    W.Code[Offset] = 0xeb;
    W.Code[Offset + 1] = static_cast<uint8_t>(Growth - Offset - 2);
  }
  for (unsigned I = 0; I < 32; ++I)
    W.put({0x83, 0xc0, 0x01, 0xeb, 0x00});
  W.put({0x44, 0x89, 0xc1, // mov ecx,r8d: independent Win64 selector
         0x83, 0xf9, 0x05, 0x0f, 0x87});
  const size_t ToDefault = W.u32(0);
  W.put({0x41, 0x8b, 0x8c, 0x8b});
  const size_t TableSlot = W.u32(0);
  W.put({0x4c, 0x01, 0xd9});
  const va_t SecondBranch = Entry + W.Code.size();
  W.put({0xff, 0xe1});
  std::vector<va_t> SecondTargets;
  for (unsigned I = 0; I < 6; ++I) {
    SecondTargets.push_back(Entry + W.Code.size());
    W.put({0xc3, 0xcc});
  }
  W.branch(ToDefault, W.Code.size());
  W.put({0xc3, 0xcc, 0xcc, 0xcc});
  const size_t FunctionEnd = W.Code.size();
  W.patch(TableSlot, static_cast<uint32_t>(Entry + W.Code.size() - ImageBase));
  for (va_t Target : SecondTargets)
    W.u32(static_cast<uint32_t>(Target - ImageBase));
  Code = std::move(W.Code);
  F.Image.Segments.front().Size = F.Image.Segments.front().FileSz = Code.size();
  F.Image.Sections.front().Size = Code.size();
  F.Image.Symbols.front().Size = FunctionEnd;
  const va_t Handler = SecondTargets.back();
  F.Image.Symbols.resize(1);
  F.Image.KnownCodeRanges = {{Entry, Entry + FunctionEnd}};
  // Exercise the same downstream frame-CFG gate used during source
  // preparation, with a zero-size fixed frame and a handler that also has an
  // ordinary case entry. The caller explicitly supplies that ordinary role.
  ExceptionFunction EH;
  EH.CodeRange = {Entry, Entry + FunctionEnd};
  EH.Kind = RuntimeFunctionKind::Primary;
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.UnwindVersion = 1;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.SEH.emplace();
  SEHScopeRecord Scope;
  Scope.Kind = SEHScopeKind::CatchAll;
  Scope.GuardedRange = {Entry, F.Branch};
  Scope.HandlerVA = Handler;
  EH.SEH->Scopes.push_back(Scope);
  LowFunc Low = recover(F);
  Low.ExceptionMetadata = std::move(EH);
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  for (const auto &Table : Low.JumpTables) {
    if (Table.InsnAddr == F.Branch)
      EXPECT_EQ(Table.Targets, F.Targets);
    else {
      EXPECT_EQ(Table.InsnAddr, SecondBranch);
      EXPECT_EQ(Table.Targets, SecondTargets);
    }
  }
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  size_t Work = 1u << 20;
  auto Proof = proveLowSEHEstablisherFrame(
      Low, Handler, getTargetRegInfo(Arch::X64), true, Work, {}, false,
      LowSEHFrameUse::SourceProjection);
  ASSERT_TRUE(static_cast<bool>(Proof)) << llvm::toString(Proof.takeError());
}

// A minimal linked PE keeps this CLI contract independent of a host linker.
// Its only section is the fixture's exact byte inventory, at the same VA.
void writePE(const Fixture &F, const fs::path &Path) {
  const auto &Code = F.Image.Segments.front().Data;
  const size_t RawSize = (Code.size() + 511) & ~size_t{511};
  std::vector<uint8_t> PE(512 + RawSize);
  auto Put = [&](size_t At, uint64_t Value, unsigned Width) {
    for (unsigned I = 0; I < Width; ++I)
      PE[At + I] = static_cast<uint8_t>(Value >> (I * 8));
  };
  PE[0] = 'M';
  PE[1] = 'Z';
  Put(0x3c, 0x80, 4);
  PE[0x80] = 'P';
  PE[0x81] = 'E';
  Put(0x84, 0x8664, 2);
  Put(0x86, 1, 2);
  Put(0x94, 240, 2);
  Put(0x96, 0x22, 2);
  constexpr size_t Opt = 0x98;
  Put(Opt, 0x20b, 2);
  Put(Opt + 4, RawSize, 4);
  Put(Opt + 16, 0x1000, 4);
  Put(Opt + 20, 0x1000, 4);
  Put(Opt + 24, ImageBase, 8);
  Put(Opt + 32, 0x1000, 4);
  Put(Opt + 36, 0x200, 4);
  Put(Opt + 40, 6, 2);
  Put(Opt + 48, 6, 2);
  Put(Opt + 56, (0x1000 + Code.size() + 4095) & ~size_t{4095}, 4);
  Put(Opt + 60, 512, 4);
  Put(Opt + 68, 3, 2);
  Put(Opt + 72, 0x100000, 8);
  Put(Opt + 80, 0x1000, 8);
  Put(Opt + 88, 0x100000, 8);
  Put(Opt + 96, 0x1000, 8);
  Put(Opt + 108, 16, 4);
  constexpr size_t Section = Opt + 240;
  const std::string Name = ".text";
  std::copy(Name.begin(), Name.end(), PE.begin() + Section);
  Put(Section + 8, Code.size(), 4);
  Put(Section + 12, 0x1000, 4);
  Put(Section + 16, RawSize, 4);
  Put(Section + 20, 512, 4);
  Put(Section + 36, 0x60000020, 4);
  std::copy(Code.begin(), Code.end(), PE.begin() + 512);
  std::ofstream Out(Path, std::ios::binary);
  Out.write(reinterpret_cast<const char *>(PE.data()), PE.size());
  ASSERT_TRUE(Out.good());
}

class COFFTableBaseCLI : public NeverDLiftTest {};

TEST_F(COFFTableBaseCLI, BothSourceRoutesUseTheSharedBaseProof) {
  for (const std::string Variant :
       {"decoy", "composite", "composite-shared-return", "signed"}) {
    SCOPED_TRACE(Variant);
    const auto F = Variant == "signed" ? signedTwoLevel(Variant)
                                       : makeFixture(160, Variant);
    const fs::path Input = tmpFile(Variant + ".exe");
    writePE(F, Input);
    auto Image = loadBinary(Input.string());
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    Fixture Loaded{std::move(*Image), F.Targets, F.Branch};
    ASSERT_NO_FATAL_FAILURE(expectExact(Loaded, recover(Loaded)));
    for (bool LLVM : {false, true}) {
      const fs::path Output = tmpFile(Variant + (LLVM ? "-llvm.c" : "-high.c"));
      std::vector<std::string> Args{"decompile",   Input.string(), "--func",
                                    "0x140001000", "--language",   "c",
                                    "-o",          Output.string()};
      if (LLVM)
        Args.push_back("--llvm");
      const auto Result = exec(ndBin(), Args);
      ASSERT_TRUE(Result.ok()) << Result.err;
      ASSERT_TRUE(fs::exists(Output));
      std::ifstream Source(Output);
      const std::string Text((std::istreambuf_iterator<char>(Source)), {});
      EXPECT_NE(Text.find("sub_140001000("), std::string::npos);
      EXPECT_NE(Text.find("return"), std::string::npos);
      if (hasCrossTargetClang()) {
        const fs::path Program =
            tmpFile(Variant + (LLVM ? "-llvm.exe" : "-high.exe"));
        const fs::path Harness =
            tmpFile(Variant + (LLVM ? "-llvm-run.c" : "-high-run.c"));
        std::ofstream RunSource(Harness);
        RunSource << Text << R"(
int main(void) {
    for (uintptr_t i = 0; i < 6; ++i)
        if (sub_140001000((SELECTOR_TYPE)i, 0) != 10 + i)
            return 1;
    return 0;
}
)";
        RunSource.close();
        // Both an integer and a pointer can carry this fixture's selector.
        // Let the C compiler check the call against the recovered prototype.
        auto Build = [&](const char *Type) {
          return exec(NEVERD_TEST_CLANG,
                      {"-O0", "-Werror=int-conversion",
                       std::string("-DSELECTOR_TYPE=") + Type, Harness.string(),
                       "-o", Program.string()});
        };
        const auto Integer = Build("uintptr_t");
        if (!Integer.ok()) {
          const auto Pointer = Build("void *");
          ASSERT_TRUE(Pointer.ok()) << Integer.err << Pointer.err;
        }
        const auto Ran = exec(Program.string(), {});
        EXPECT_TRUE(Ran.ok()) << Ran.err;
      }
    }
  }
}

} // namespace
