//===- ExceptionCFGSeedTests.cpp - Handlers as CFG roots ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A handler, filter, or landing pad is entered by the unwinder or by a
/// language runtime, never by a branch the function itself contains.  Recursive
/// descent therefore cannot reach one, and a body that is never decoded is a
/// body the lift silently drops.  These tests pin the addresses each table
/// model contributes as extra decode roots, and pin the cases that must *not*
/// be read as addresses.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t kBase = 0x140000000;
constexpr va_t kEntry = kBase + 0x1000;

/// A function whose entry returns immediately, followed by short `nop; ret`
/// bodies at two-byte spacing.  Nothing falls through into them and nothing
/// branches to them, so any block past the entry can only come from a table.
BinaryImage makeImage(Arch TheArch, BinaryFormat Format) {
  BinaryImage Img;
  Img.Arch = TheArch;
  Img.Bits = TheArch == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
  Img.Format = Format;
  Img.Base = kBase;

  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Size = 0x10;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  Text.Data[0] = 0xc3; // entry: ret
  for (size_t Body = 1; Body + 1 < Text.Size; Body += 2)
    Text.Data[Body + 1] = 0xc3; // nop; ret
  Img.Segments.push_back(std::move(Text));
  return Img;
}

/// A record covering the whole of the text above, so that every address these
/// tests hand to a table falls inside the owning range.
ExceptionFunction makeRecord(ExceptionEncoding Encoding,
                             ExceptionPersonality Personality) {
  ExceptionFunction EH;
  EH.CodeRange = {kEntry, kEntry + 0x10};
  EH.Kind = RuntimeFunctionKind::Primary;
  EH.Encoding = Encoding;
  EH.Personality = Personality;
  return EH;
}

LowFunc buildWith(BinaryImage &Img, ExceptionFunction EH, Arch TheArch) {
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));
  Img.ExceptionMetadata.rebuildIndex();

  Decoder Dec;
  EXPECT_TRUE(Dec.init(TheArch));
  CFGBuilder Builder;
  return Builder.build(Img, Dec, kEntry, "seeded");
}

std::vector<va_t> blockStarts(const LowFunc &Func) {
  std::vector<va_t> Starts;
  Starts.reserve(Func.Blocks.size());
  for (const LowBlock &Block : Func.Blocks)
    Starts.push_back(Block.StartAddr);
  return Starts;
}

//===----------------------------------------------------------------------===//
// Itanium LSDA
//===----------------------------------------------------------------------===//

TEST(ExceptionCFGSeed, DecodesAnItaniumLandingPadNoBranchReaches) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry, kEntry + 1}));
}

TEST(ExceptionCFGSeed, CxxIpMapDoesNotSplitSameStateCallFromArgSetup) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = kBase;
  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Size = 0x20;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  Text.Data.back() = 0xc3;
  Img.Segments.push_back(std::move(Text));

  ExceptionFunction EH;
  EH.CodeRange = {kEntry, kEntry + 0x20};
  EH.Kind = RuntimeFunctionKind::Primary;
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.Personality = ExceptionPersonality::CxxFrameHandler3;
  CxxExceptionInfo Cxx;
  Cxx.MaxState = 1;
  Cxx.UnwindMap = {{-1, 0}};
  Cxx.IPMap = {
      {kEntry + 0x08, -1},
      {kEntry + 0x10, 0},
      {kEntry + 0x18, -1},
  };
  EH.Cxx = std::move(Cxx);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 0x10, kEntry + 0x18}))
      << "first IP at a same-state call must stay with mov rcx, this";
}

std::vector<std::pair<va_t, int32_t>> catchSites(const LowFunc &Func) {
  std::vector<std::pair<va_t, int32_t>> Sites;
  for (const auto &Block : Func.Blocks)
    for (const auto &Edge : Block.ExceptionalSuccs)
      if (Edge.Kind == ExceptionalEdgeKind::CxxCatch)
        for (const auto &Context : Edge.contexts())
          Sites.emplace_back(Edge.SourceVA, Context.State);
  return Sites;
}

TEST(ExceptionCFGSeed, SynchronousCxxUsesEachCallsReturnPC) {
  for (unsigned MarkerOffset : {0u, 1u}) {
    SCOPED_TRACE(MarkerOffset);
    BinaryImage Img = makeImage(Arch::X64, BinaryFormat::COFF);
    auto &Text = Img.Segments.front();
    // call external; mov ecx,1; call external; ret.
    Text.Data = {0xe8, 0xfb, 0,    0,    0, 0xb9, 1, 0,
                 0,    0,    0xe8, 0xf1, 0, 0,    0, 0xc3};
    ExceptionFunction EH = makeRecord(ExceptionEncoding::X64UnwindV1,
                                      ExceptionPersonality::CxxFrameHandler3);
    EH.Cxx.emplace();
    auto &Cxx = *EH.Cxx;
    Cxx.IsSynchronous = true;
    Cxx.MaxState = 3;
    Cxx.UnwindMap = {{-1, 0}, {-1, 0}, {-1, 0}};
    Cxx.IPMap = {{kEntry + MarkerOffset, 0},
                 {kEntry + 5 + MarkerOffset, 1},
                 {kEntry + 16, -1}};
    // With a boundary exactly at a return PC, the new state is active.
    for (int32_t State = 0; State < 2; ++State) {
      CxxTryBlock Try;
      Try.TryLow = Try.TryHigh = State;
      Try.CatchHigh = 2;
      CxxCatchHandler Catch;
      Catch.HandlerVA = kEntry + 0x200 + State * 0x10;
      Try.Handlers.push_back(Catch);
      Cxx.TryBlocks.push_back(Try);
    }
    const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
    EXPECT_EQ(catchSites(Func),
              (std::vector<std::pair<va_t, int32_t>>{
                  {kEntry, MarkerOffset ? 0 : 1}, {kEntry + 10, 1}}));
  }
}

TEST(ExceptionCFGSeed, SynchronousArm64CxxUsesTheCallInstruction) {
  BinaryImage Img = makeImage(Arch::AArch64, BinaryFormat::COFF);
  Img.Bits = Bitness::Bits64;
  // Each BL has a new state at its saved return address. The state of
  // the trailing RET must not generate a third dispatch.
  Img.Segments.front().Data = {
      0x1f, 0x20, 0x03, 0xd5, // nop
      0x7f, 0x00, 0x00, 0x94, // bl kEntry+0x200
      0x7e, 0x00, 0x00, 0x94, // bl kEntry+0x200
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  auto EH = makeRecord(ExceptionEncoding::ARM64Unpacked,
                       ExceptionPersonality::CxxFrameHandler3);
  auto &Cxx = EH.Cxx.emplace();
  Cxx.IsSynchronous = true;
  Cxx.MaxState = 3;
  Cxx.UnwindMap = {{-1, 0}, {-1, 0}, {-1, 0}};
  Cxx.IPMap = {{kEntry, 0}, {kEntry + 8, 1}, {kEntry + 12, 0}};
  CxxCatchHandler Catch;
  Catch.HandlerVA = kEntry + 0x100;
  Cxx.TryBlocks = {{0, 1, 2, {Catch}}};
  const LowFunc Func = buildWith(Img, std::move(EH), Arch::AArch64);
  EXPECT_EQ(catchSites(Func), (std::vector<std::pair<va_t, int32_t>>{
                                  {kEntry + 4, 0}, {kEntry + 8, 1}}));
}

TEST(ExceptionCFGSeed, Arm64SeparatedCatchOnlyDispatchesItsOwnTry) {
  BinaryImage Img = makeImage(Arch::AArch64, BinaryFormat::COFF);
  Img.Bits = Bitness::Bits64;
  Img.Segments.front().Data = {
      0x80, 0x00, 0x00, 0x94, // bl kEntry+0x200
      0x7f, 0x00, 0x00, 0x94, // bl kEntry+0x200
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x1f, 0x20, 0x03, 0xd5, // nop
  };
  auto EH = makeRecord(ExceptionEncoding::ARM64Unpacked,
                       ExceptionPersonality::CxxFrameHandler3);
  auto &Cxx = EH.Cxx.emplace();
  Cxx.IsSynchronous = true;
  Cxx.IsCatchFunclet = true;
  Cxx.IsSeparated = true;
  Cxx.MaxState = 5;
  Cxx.UnwindMap = {{-1, 0}, {0, 0}, {0, 0}, {2, 0}, {2, 0}};
  CxxCatchHandler Self, Local;
  Self.HandlerVA = kEntry;
  Local.HandlerVA = kEntry + 0x100;
  Cxx.TryBlocks = {{1, 1, 4, {Self}}, {3, 3, 4, {Local}}};
  // The last entry preceding this catch is a throw in its parent. Only
  // the second call has a local try. The first cannot invoke itself.
  Cxx.IPMap = {{kEntry - 0x20, 1}, {kEntry + 4, 3}};
  const LowFunc Func = buildWith(Img, std::move(EH), Arch::AArch64);
  EXPECT_EQ(catchSites(Func),
            (std::vector<std::pair<va_t, int32_t>>{{kEntry + 4, 3}}));
}

TEST(ExceptionCFGSeed, Arm64AsyncCxxKeepsTheFaultingLoadProtected) {
  BinaryImage Img = makeImage(Arch::AArch64, BinaryFormat::COFF);
  Img.Bits = Bitness::Bits64;
  Img.Segments.front().Data = {
      0x00, 0x00, 0x40, 0xb9, // ldr w0, [x0]
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  Img.Segments.front().Size = Img.Segments.front().Data.size();
  auto EH = makeRecord(ExceptionEncoding::ARM64Unpacked,
                       ExceptionPersonality::CxxFrameHandler3);
  EH.CodeRange.End = kEntry + 8;
  auto &Cxx = EH.Cxx.emplace();
  Cxx.IsSynchronous = false;
  Cxx.MaxState = 2;
  Cxx.UnwindMap = {{-1, 0}, {-1, 0}};
  Cxx.IPMap = {{kEntry, 0}};
  CxxCatchHandler Catch;
  Catch.HandlerVA = kEntry + 0x100;
  Cxx.TryBlocks = {{0, 0, 1, {Catch}}};
  const LowFunc Func = buildWith(Img, std::move(EH), Arch::AArch64);
  EXPECT_EQ(catchSites(Func),
            (std::vector<std::pair<va_t, int32_t>>{{InvalidVA, 0}}));
}

TEST(ExceptionCFGSeed, SkipsAnItaniumCallSiteThatNamesNoLandingPad) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = 0; // the ABI's spelling of "this call may not unwind"
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry}));
}

TEST(ExceptionCFGSeed, RefusesToReadAnSJLJCallSiteTableAsAddresses) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalitySJ0);
  ItaniumEHInfo Itanium;
  // An SJLJ table's fields are call-site indices.  Read as addresses they would
  // land on whatever byte the index happens to name.
  Itanium.IsCallSiteAddressForm = false;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry}));
}

TEST(ExceptionCFGSeed, LeavesALandingPadOutsideTheOwningRangeToItsOwnRecord) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  EH.CodeRange = {kEntry, kEntry + 2};
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 5; // past the end of this record
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry}));
}

//===----------------------------------------------------------------------===//
// Rust
//===----------------------------------------------------------------------===//

TEST(ExceptionCFGSeed, DecodesRustDropGlueAndCatchUnwindPads) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::RustEhPersonality);
  RustFunctionEH Rust;
  RustLandingPad Drop;
  Drop.GuardedRange = {kEntry, kEntry + 1};
  Drop.PadVA = kEntry + 1;
  Drop.Kind = RustLandingPadKind::DropGlue;
  Rust.LandingPads.push_back(Drop);
  RustLandingPad Catch;
  Catch.GuardedRange = {kEntry, kEntry + 1};
  Catch.PadVA = kEntry + 3;
  Catch.Kind = RustLandingPadKind::CatchUnwind;
  Rust.LandingPads.push_back(Catch);
  EH.Rust = std::move(Rust);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 3}));
}

//===----------------------------------------------------------------------===//
// x86-32 registration chain
//===----------------------------------------------------------------------===//

TEST(ExceptionCFGSeed, DecodesAnExceptFilterAndItsHandlerBody) {
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::X86ScopeTableEH3,
                                    ExceptionPersonality::ExceptHandler3);
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Scope;
  Scope.FilterVA = kEntry + 1;
  Scope.HandlerVA = kEntry + 3;
  Chain.Scopes.push_back(Scope);
  EH.Registration = std::move(Chain);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X86);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 3}));
}

TEST(ExceptionCFGSeed, DecodesRegistrationThunksLabeledAsFunctionEntries) {
  // MSVC labels the in-function filter/except thunks as symbols.  Those
  // labels must not become foreign CFG entries that drop the except body.
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::X86ScopeTableEH3,
                                    ExceptionPersonality::ExceptHandler3);
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Scope;
  Scope.FilterVA = kEntry + 1;
  Scope.HandlerVA = kEntry + 3;
  Chain.Scopes.push_back(Scope);
  EH.Registration = std::move(Chain);
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));
  Img.ExceptionMetadata.rebuildIndex();

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X86));
  CFGBuilder Builder;
  const std::set<va_t> Entries{kEntry, kEntry + 1, kEntry + 3};
  Builder.setKnownFuncEntries(&Entries);
  const LowFunc Func = Builder.build(Img, Dec, kEntry, "seeded");
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 3}));
}

TEST(ExceptionCFGSeed, LeavesAnInstallersScopesToTheInstaller) {
  // An x86 registration record's range runs from the function that installed
  // it to the next function the loader knew of.  A function found later
  // inside that range -- MSVC's optimized `call $finally+3`, or a routine the
  // loader did not know -- runs none of the installer's handlers, which run
  // on the installer's frame.
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::X86ScopeTableEH3,
                                    ExceptionPersonality::ExceptHandler3);
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Except;
  Except.FilterVA = kEntry + 1;
  Except.HandlerVA = kEntry + 3;
  Chain.Scopes.push_back(Except);
  RegistrationScopeRecord Finally;
  Finally.HandlerVA = kEntry + 5;
  Finally.IsFinally = true;
  Chain.Scopes.push_back(Finally);
  EH.Registration = std::move(Chain);
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));
  Img.ExceptionMetadata.rebuildIndex();

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X86));
  const LowFunc Installer = CFGBuilder().build(Img, Dec, kEntry, "installer");
  EXPECT_EQ(blockStarts(Installer),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 3, kEntry + 5}));
  ASSERT_TRUE(Installer.ExceptionMetadata);
  EXPECT_TRUE(Installer.ExceptionMetadata->Registration);

  for (const va_t Inner : {kEntry + 7, kEntry + 9}) {
    SCOPED_TRACE(Inner);
    const LowFunc Func = CFGBuilder().build(Img, Dec, Inner, "inner");
    EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{Inner}));
    EXPECT_FALSE(Func.ExceptionMetadata);
  }
}

TEST(ExceptionCFGSeed, DecodesAFinallyBodyThatDeclaresNoFilter) {
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::X86ScopeTableEH4,
                                    ExceptionPersonality::ExceptHandler4);
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Scope;
  Scope.FilterVA = 0; // zero filter is how a __finally is spelled
  Scope.HandlerVA = kEntry + 5;
  Scope.IsFinally = true;
  Chain.Scopes.push_back(Scope);
  EH.Registration = std::move(Chain);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X86);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry, kEntry + 5}));
}

//===----------------------------------------------------------------------===//
// Delphi
//===----------------------------------------------------------------------===//

TEST(ExceptionCFGSeed, DecodesDelphiExceptAndFinallyBodies) {
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DelphiX86Chain,
                                    ExceptionPersonality::DelphiX86Handler);
  DelphiFrameInfo Delphi;
  Delphi.Kind = DelphiHandlerKind::Finally;
  Delphi.FinallyBodyVA = kEntry + 1;
  Delphi.ExceptBodyVA = kEntry + 3;
  EH.Delphi = std::move(Delphi);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X86);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 3}));
}

TEST(ExceptionCFGSeed, DecodesEveryDelphiOnExceptionArm) {
  BinaryImage Img = makeImage(Arch::X86, BinaryFormat::COFF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DelphiX86Chain,
                                    ExceptionPersonality::DelphiX86Handler);
  DelphiFrameInfo Delphi;
  Delphi.Kind = DelphiHandlerKind::OnException;
  DelphiOnExceptionEntry First;
  First.ClassVA = 0x140004000;
  First.HandlerVA = kEntry + 1;
  Delphi.OnExceptions.push_back(First);
  DelphiOnExceptionEntry Else;
  Else.IsCatchAll = true;
  Else.HandlerVA = kEntry + 5;
  Delphi.OnExceptions.push_back(Else);
  EH.Delphi = std::move(Delphi);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X86);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 1, kEntry + 5}));
}

//===----------------------------------------------------------------------===//
// Go
//===----------------------------------------------------------------------===//

TEST(ExceptionCFGSeed, DecodesTheGoDeferReturnResumptionPoint) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH =
      makeRecord(ExceptionEncoding::GoFuncTable, ExceptionPersonality::None);
  GoFunctionEH Go;
  Go.EntryVA = kEntry;
  Go.DeferReturnOffset = 3;
  EH.Go = std::move(Go);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry, kEntry + 3}));
}

TEST(ExceptionCFGSeed, AddsNoRootForAGoFunctionThatDefersNothing) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH =
      makeRecord(ExceptionEncoding::GoFuncTable, ExceptionPersonality::None);
  GoFunctionEH Go;
  Go.EntryVA = kEntry;
  EH.Go = std::move(Go);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(blockStarts(Func), (std::vector<va_t>{kEntry}));
}

//===----------------------------------------------------------------------===//
// Exceptional edges
//
// Reaching a handler's body is only half of what a table says.  The other half
// is which blocks can transfer there, which is what these pin.  Edges are kept
// out of `Succs` on purpose, so an analysis that ignores them still sees the
// ordinary control flow it expects.
//===----------------------------------------------------------------------===//

/// Every (kind, target) an edge list names, for a block, in encounter order.
std::vector<std::pair<ExceptionalEdgeKind, va_t>> edgesFrom(const LowFunc &Func,
                                                            va_t BlockStart) {
  std::vector<std::pair<ExceptionalEdgeKind, va_t>> Edges;
  for (const LowBlock &Block : Func.Blocks) {
    if (Block.StartAddr != BlockStart)
      continue;
    for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
      Edges.emplace_back(Edge.Kind, Edge.TargetVA);
  }
  return Edges;
}

TEST(ExceptionCFGEdge,
     NormalizesLegacyAArch64SEHEndBeforeSplittingProtectedBlocks) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = kBase;

  // Four protected NOPs, one unprotected RET, and a separately rooted handler
  // RET.  The raw End at entry+0xd covers the NOP at entry+0xc and is
  // semantically the aligned boundary at entry+0x10.
  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {
      0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5, 0x1f, 0x20, 0x03, 0xd5,
      0x1f, 0x20, 0x03, 0xd5, 0xc0, 0x03, 0x5f, 0xd6, 0xc0, 0x03, 0x5f, 0xd6,
  };
  Text.Size = Text.Data.size();
  Img.Segments.push_back(std::move(Text));

  ExceptionFunction EH = makeRecord(ExceptionEncoding::ARM64Unpacked,
                                    ExceptionPersonality::CSpecificHandler);
  EH.CodeRange = {kEntry, kEntry + 0x18};
  EH.PersonalityVA = kBase + 0x3000;
  EH.SEH.emplace();
  SEHScopeRecord Scope;
  Scope.GuardedRange = {kEntry, kEntry + 0x0d};
  Scope.Kind = SEHScopeKind::CatchAll;
  Scope.HandlerVA = kEntry + 0x14;
  Scope.ContinuationVA = Scope.HandlerVA;
  EH.SEH->Scopes.push_back(Scope);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::AArch64);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 0x10, kEntry + 0x14}));
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::SEHHandler, kEntry + 0x14}}));
  EXPECT_TRUE(edgesFrom(Func, kEntry + 0x10).empty());
}

TEST(ExceptionCFGEdge, AnX64ScopeLeavesOutACallThatReturnsPastItsEnd) {
  // Three calls, a return and the handler.  The unwinder looks a frame below a
  // call up by its return address.
  constexpr va_t Second = kEntry + 5, Third = kEntry + 0xa,
                 Return = kEntry + 0xf, Handler = kEntry + 0x10;
  const std::vector<uint8_t> Code = {
      0xe8, 0x1b, 0x00, 0x00, 0x00, // call entry + 0x20
      0xe8, 0x16, 0x00, 0x00, 0x00, //
      0xe8, 0x11, 0x00, 0x00, 0x00, //
      0xc3,                         // ret
      0xc3,                         // the handler: ret
  };
  struct Shape {
    const char *Name;
    ExceptionAddressRange Range;
    va_t End;
    std::vector<va_t> Starts, Guarded;
  };
  const Shape Shapes[] = {
      {"one byte past the second call's return address, as Clang ended it",
       {kEntry, Third + 1},
       Third,
       {kEntry, Third, Return, Handler},
       {kEntry}},
      {"at the third call's return address",
       {kEntry, Return},
       Third,
       {kEntry, Third, Return, Handler},
       {kEntry}},
      {"behind the instruction that follows the last call",
       {kEntry, Handler},
       Handler,
       {kEntry, Handler},
       {kEntry}},
      {"one call alone",
       {Second, Third},
       Third,
       {kEntry, Second, Third, Handler},
       {Second}},
  };
  for (const Shape &S : Shapes) {
    SCOPED_TRACE(S.Name);
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = kBase;
    Segment Text;
    Text.Name = ".text";
    Text.VA = kEntry;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data = Code;
    Text.Data.resize(0x21, 0xc3);
    Text.Size = Text.Data.size();
    Img.Segments.push_back(std::move(Text));
    ExceptionFunction EH = makeRecord(ExceptionEncoding::X64UnwindV1,
                                      ExceptionPersonality::CSpecificHandler);
    EH.CodeRange = {kEntry, kEntry + 0x11};
    SEHScopeRecord Scope;
    Scope.GuardedRange = S.Range;
    Scope.Kind = SEHScopeKind::CatchAll;
    Scope.HandlerVA = Handler;
    EH.SEH.emplace().Scopes.push_back(Scope);
    const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
    EXPECT_EQ(blockStarts(Func), S.Starts);
    // The record keeps the range the image gives.
    const SEHScopeRecord &Kept = Func.ExceptionMetadata->SEH->Scopes.front();
    EXPECT_EQ(Kept.GuardedRange.End, S.Range.End);
    const auto Guards =
        getSemanticSEHGuardedRange(Kept, Arch::X64, *Func.ExceptionMetadata);
    ASSERT_TRUE(Guards);
    EXPECT_EQ(Guards->End, S.End);
    for (const va_t Start : S.Starts)
      EXPECT_EQ(edgesFrom(Func, Start).size(),
                llvm::is_contained(S.Guarded, Start))
          << std::hex << Start;
  }
}

TEST(ExceptionCFGEdge, AnARM64ScopeKeepsACallThatReturnsAtItsEnd) {
  // There the unwinder looks a frame up by the instruction before the return
  // address: the call itself.
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = kBase;
  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {
      0x04, 0x00, 0x00, 0x94, // bl entry + 0x10
      0x03, 0x00, 0x00, 0x94, // bl entry + 0x10
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0xc0, 0x03, 0x5f, 0xd6, // the handler: ret
      0xc0, 0x03, 0x5f, 0xd6, // the callee: ret
  };
  Text.Size = Text.Data.size();
  Img.Segments.push_back(std::move(Text));
  ExceptionFunction EH = makeRecord(ExceptionEncoding::ARM64Unpacked,
                                    ExceptionPersonality::CSpecificHandler);
  SEHScopeRecord Scope;
  Scope.GuardedRange = {kEntry, kEntry + 8};
  Scope.Kind = SEHScopeKind::CatchAll;
  Scope.HandlerVA = kEntry + 0xc;
  EH.SEH.emplace().Scopes.push_back(Scope);
  const LowFunc Func = buildWith(Img, std::move(EH), Arch::AArch64);
  EXPECT_EQ(blockStarts(Func),
            (std::vector<va_t>{kEntry, kEntry + 8, kEntry + 0xc}));
  EXPECT_EQ(edgesFrom(Func, kEntry).size(), 1u);
}

TEST(ExceptionCFGEdge, ReadsACallSiteWithNoActionAsAnUnconditionalCleanup) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::ItaniumCleanupPad, kEntry + 1}}));
}

TEST(ExceptionCFGEdge, TellsItaniumCatchCleanupAndSpecActionsApart) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  // A chain of three: catch type 1, then an exception specification, then the
  // cleanup that always runs.
  ItaniumAction Catch;
  Catch.TableOffset = 0;
  Catch.TypeFilter = 1;
  Catch.NextActionOffset = 8;
  ItaniumAction Spec;
  Spec.TableOffset = 8;
  Spec.TypeFilter = -1;
  Spec.NextActionOffset = 16;
  ItaniumAction Cleanup;
  Cleanup.TableOffset = 16;
  Cleanup.TypeFilter = 0;
  Itanium.Actions = {Catch, Spec, Cleanup};

  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Site.FirstActionOffset = 0;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::ItaniumCatchPad, kEntry + 1},
                {ExceptionalEdgeKind::ItaniumSpecPad, kEntry + 1},
                {ExceptionalEdgeKind::ItaniumCleanupPad, kEntry + 1}}));
}

TEST(ExceptionCFGEdge, TerminatesOnAnActionChainThatPointsAtItself) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumAction Loop;
  Loop.TableOffset = 0;
  Loop.TypeFilter = 1;
  Loop.NextActionOffset = 0;
  Itanium.Actions = {Loop};

  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Site.FirstActionOffset = 0;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  // A cycle names one clause however many times it is walked.
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::ItaniumCatchPad, kEntry + 1}}));
}

/// The blocks that raise into the one landing pad of an x86-64 function whose
/// call-site row covers [\p Begin, \p End) of this code, by offset:
///   0  push rbx; mov rbx, rdi
///   4  call the routine at 0x40
///   9  test eax, eax; jle 0x11
///   d  mov [rbx], eax; pop rbx; ret
///   11 call the routine at 0x40
///   16 \p Exit
std::vector<va_t> raisingBlocks(ExceptionPersonality Personality,
                                const std::vector<uint8_t> &Exit, va_t Begin,
                                va_t End, std::vector<va_t> *Ends = nullptr) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  std::vector<uint8_t> &Text = Img.Segments.front().Data;
  Text = {0x53, 0x48, 0x89, 0xfb, 0xe8, 0x37, 0,    0,    0, 0x85, 0xc0,
          0x7e, 0x04, 0x89, 0x03, 0x5b, 0xc3, 0xe8, 0x2a, 0, 0,    0};
  Text.insert(Text.end(), Exit.begin(), Exit.end());
  const va_t Pad = kEntry + Text.size();
  Text.insert(Text.end(), {0x89, 0x03, 0xc3}); // mov [rbx], eax; ret
  const va_t CodeEnd = kEntry + Text.size();
  Text.resize(0x41, 0x90);
  Text.back() = 0xc3;
  Img.Segments.front().Size = Text.size();

  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE, Personality);
  EH.CodeRange = {kEntry, CodeEnd};
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry + Begin, End ? kEntry + End : Pad};
  Site.LandingPadVA = Pad;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  std::vector<va_t> Sources;
  for (const LowBlock &Block : Func.Blocks) {
    const auto Edges = edgesFrom(Func, Block.StartAddr);
    if (Edges.empty())
      continue;
    EXPECT_EQ(Edges, (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                         {ExceptionalEdgeKind::ItaniumCleanupPad, Pad}}));
    Sources.push_back(Block.StartAddr - kEntry);
    if (Ends)
      Ends->push_back(Block.EndAddr - kEntry);
  }
  std::sort(Sources.begin(), Sources.end());
  return Sources;
}

TEST(ExceptionCFGEdge, AnItaniumRowRetainsFaultsBesideCalls) {
  // GCC -fnon-call-exceptions places a load or division in the same
  // protected range as a later call. A separate block containing only a
  // register restore and return cannot transfer to its landing pad.
  const std::vector<uint8_t> Pop{0x5b, 0xc3};
  constexpr auto P = ExceptionPersonality::GxxPersonalityV0;
  EXPECT_EQ(raisingBlocks(P, Pop, 4, 0), (std::vector<va_t>{4, 0xd, 0x11}));
  // A row without a call still says what its pad belongs to: to what may fault
  // in it, or else to all of it.
  EXPECT_EQ(raisingBlocks(P, Pop, 9, 0x11), (std::vector<va_t>{0xd}));
  EXPECT_EQ(raisingBlocks(P, Pop, 9, 0xd), (std::vector<va_t>{9}));
}

TEST(ExceptionCFGEdge, AGuardedFaultKeepsTheFrameBeforeItsReturn) {
  constexpr auto P = ExceptionPersonality::GxxPersonalityV0;
  for (const std::vector<uint8_t> &Fault :
       {std::vector<uint8_t>{0x89, 0x03},    // mov [rbx], eax
        std::vector<uint8_t>{0x8b, 0x03},    // mov eax, [rbx]
        std::vector<uint8_t>{0xf7, 0xf1}}) { // div ecx
    std::vector<uint8_t> Exit = Fault;
    Exit.insert(Exit.end(),
                {0x89, 0xf0, 0x5b, 0xc3}); // mov eax, esi; pop rbx; ret
    std::vector<va_t> Ends;
    EXPECT_EQ(raisingBlocks(P, Exit, 0x16, 0, &Ends),
              (std::vector<va_t>{0x16}));
    EXPECT_EQ(Ends, (std::vector<va_t>{0x18}));
  }
}

TEST(ExceptionCFGEdge, OnlyTheReleasedBytesLeaveTheProtectedBlock) {
  constexpr auto P = ExceptionPersonality::GxxPersonalityV0;
  for (uint8_t Offset : {0, 1}) {
    SCOPED_TRACE(Offset);
    // mov [rbx], eax; mov rsi, [rsp + Offset]; pop rbx; ret
    // Only the first read fits in the eight bytes released by pop.
    const std::vector<uint8_t> Exit{0x89, 0x03,   0x48, 0x8b, 0x74,
                                    0x24, Offset, 0x5b, 0xc3};
    std::vector<va_t> Ends;
    EXPECT_EQ(raisingBlocks(P, Exit, 0x16, 0, &Ends),
              (std::vector<va_t>{0x16}));
    EXPECT_EQ(Ends, (std::vector<va_t>{Offset ? 0x1du : 0x18u}));
  }
}

TEST(ExceptionCFGEdge, LinksWhatMayFaultWhereAFaultRaises) {
  // A language identity alone cannot rule out a fault in this row.
  struct {
    const char *Text;
    std::vector<uint8_t> Exit;
    bool Raises;
  } const Exits[] = {
      {"pop rbx; ret", {0x5b, 0xc3}, false},
      {"mov rbx, [rsp + 8]; add rsp, 16; ret",
       {0x48, 0x8b, 0x5c, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x10, 0xc3},
       false},
      {"mov rbx, [rsp + 9]; add rsp, 16; ret",
       {0x48, 0x8b, 0x5c, 0x24, 0x09, 0x48, 0x83, 0xc4, 0x10, 0xc3},
       true},
      {"mov rbx, [rsp - 8]; add rsp, 16; ret",
       {0x48, 0x8b, 0x5c, 0x24, 0xf8, 0x48, 0x83, 0xc4, 0x10, 0xc3},
       true},
      {"mov [rsp], rbx; add rsp, 8; ret",
       {0x48, 0x89, 0x1c, 0x24, 0x48, 0x83, 0xc4, 0x08, 0xc3},
       true},
      {"pop rbx; pop r12; ret", {0x5b, 0x41, 0x5c, 0xc3}, false},
      {"mov rcx, [rsp + 8]; mov eax, [rcx]; ret",
       {0x48, 0x8b, 0x4c, 0x24, 0x08, 0x8b, 0x01, 0xc3},
       true},
      {"mov rax, fs:[rsp + 8]; ret",
       {0x64, 0x48, 0x8b, 0x44, 0x24, 0x08, 0xc3},
       true},
      {"mov eax, [esp]; ret", {0x67, 0x8b, 0x04, 0x24, 0xc3}, true},
      {"div ecx; ret", {0xf7, 0xf1, 0xc3}, true},
  };
  for (const ExceptionPersonality Personality :
       {ExceptionPersonality::GnatPersonalityV0, ExceptionPersonality::Unknown,
        ExceptionPersonality::GxxPersonalityV0,
        ExceptionPersonality::GccPersonalityV0,
        ExceptionPersonality::ObjCPersonalityV0,
        ExceptionPersonality::DRuntimeEhPersonality,
        ExceptionPersonality::RustEhPersonality})
    for (const auto &[Text, Exit, Raises] : Exits) {
      std::vector<va_t> Sources{4, 0xd, 0x11};
      if (Raises)
        Sources.push_back(0x16);
      EXPECT_EQ(raisingBlocks(Personality, Exit, 4, 0), Sources) << Text;
    }
}

TEST(ExceptionCFGEdge, LeavesACallSiteWithNoLandingPadUnlinked) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  EXPECT_TRUE(edgesFrom(Func, kEntry).empty());
}

TEST(ExceptionCFGEdge, LinksEachDelphiX64ScopeOverTheRangeItGuards) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::COFF);
  ExceptionFunction EH =
      makeRecord(ExceptionEncoding::X64UnwindV1,
                 ExceptionPersonality::DelphiExceptionHandler);
  DelphiScopeTable Table;
  DelphiScopeRecord Cleanup;
  Cleanup.GuardedRange = {kEntry, kEntry + 1};
  Cleanup.Kind = DelphiScopeKind::Finally;
  Cleanup.TargetVA = kEntry + 1;
  Table.Scopes.push_back(std::move(Cleanup));
  // Guarding the cleanup the first scope names is what puts this scope over a
  // block that exists: nothing branches into the middle of the text, so a
  // range no root reaches would select nothing and prove nothing.
  DelphiScopeRecord Arms;
  Arms.GuardedRange = {kEntry + 1, kEntry + 3};
  Arms.Kind = DelphiScopeKind::OnException;
  DelphiOnExceptionEntry Arm;
  Arm.HandlerVA = kEntry + 7;
  Arms.OnExceptions.push_back(Arm);
  Table.Scopes.push_back(std::move(Arms));
  EH.DelphiScopes = std::move(Table);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  // A scope's range is what selects the blocks it applies to, so neither edge
  // reaches the other scope's block.
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::DelphiFinally, kEntry + 1}}));
  EXPECT_EQ(edgesFrom(Func, kEntry + 1),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::DelphiOnException, kEntry + 7}}));
}

TEST(ExceptionCFGEdge, LinksGoPanicAndDeferSitesToDeferReturn) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH =
      makeRecord(ExceptionEncoding::GoFuncTable, ExceptionPersonality::None);
  GoFunctionEH Go;
  Go.EntryVA = kEntry;
  Go.DeferReturnOffset = 3;
  GoDeferSite Defer;
  Defer.CallVA = kEntry;
  Go.Defers.push_back(Defer);
  GoPanicSite Panic;
  Panic.CallVA = kEntry;
  Panic.RuntimeName = "runtime.gopanic";
  Go.Panics.push_back(Panic);
  EH.Go = std::move(Go);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  // Both sites sit in the entry block and name the same resumption point, so
  // they describe one edge rather than two.
  EXPECT_EQ(edgesFrom(Func, kEntry),
            (std::vector<std::pair<ExceptionalEdgeKind, va_t>>{
                {ExceptionalEdgeKind::GoDeferReturn, kEntry + 3}}));
}

TEST(ExceptionCFGEdge, KeepsExceptionalEdgesOutOfOrdinarySuccessors) {
  BinaryImage Img = makeImage(Arch::X64, BinaryFormat::ELF);
  ExceptionFunction EH = makeRecord(ExceptionEncoding::DwarfFDE,
                                    ExceptionPersonality::GxxPersonalityV0);
  ItaniumEHInfo Itanium;
  ItaniumCallSite Site;
  Site.GuardedRange = {kEntry, kEntry + 1};
  Site.LandingPadVA = kEntry + 1;
  Itanium.CallSites.push_back(Site);
  EH.Itanium = std::move(Itanium);

  const LowFunc Func = buildWith(Img, std::move(EH), Arch::X64);
  for (const LowBlock &Block : Func.Blocks)
    if (Block.StartAddr == kEntry) {
      EXPECT_TRUE(Block.Succs.empty());
      EXPECT_EQ(Block.ExceptionalSuccs.size(), 1u);
    }
}

TEST(ExceptionCFGEdge, LinksAScopeInAChainedColdFragment) {
  // MSVC moves cold code, __except bodies included, to chained fragments far
  // from the hot path.  A scope there is live: unwinding a fault in the
  // fragment follows its chain to this record's scope table.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = kBase;
  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Size = 0x60;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const uint8_t Hot[] = {0x85, 0xc9,                          // test ecx, ecx
                         0x0f, 0x85, 0x38, 0x00, 0x00, 0x00,  // jne cold
                         0xc3};                               // ret
  const uint8_t Cold[] = {0xc7, 0x02, 0x01, 0x00, 0x00, 0x00, // mov [rdx], 1
                          0xe9, 0xbd, 0xff, 0xff, 0xff};      // jmp ret
  const uint8_t Handler[] = {0x31, 0xc0,                      // xor eax, eax
                             0xe9, 0xb1, 0xff, 0xff, 0xff};   // jmp ret
  std::copy(std::begin(Hot), std::end(Hot), Text.Data.begin());
  std::copy(std::begin(Cold), std::end(Cold), Text.Data.begin() + 0x40);
  std::copy(std::begin(Handler), std::end(Handler), Text.Data.begin() + 0x50);
  Img.Segments.push_back(std::move(Text));

  ExceptionFunction EH = makeRecord(ExceptionEncoding::X64UnwindV1,
                                    ExceptionPersonality::CSpecificHandler);
  SEHExceptionInfo SEH;
  SEHScopeRecord Scope;
  Scope.GuardedRange = {kEntry + 0x40, kEntry + 0x46};
  Scope.Kind = SEHScopeKind::CatchAll;
  Scope.HandlerVA = kEntry + 0x50;
  SEH.Scopes.push_back(Scope);
  EH.SEH = std::move(SEH);

  for (bool Chained : {false, true}) {
    SCOPED_TRACE(Chained);
    BinaryImage Copy = Img;
    ExceptionFunction Record = EH;
    if (Chained)
      Record.FragmentRanges = {{kEntry + 0x40, kEntry + 0x60}};
    const LowFunc Func = buildWith(Copy, std::move(Record), Arch::X64);
    const std::vector<va_t> Starts = blockStarts(Func);
    EXPECT_EQ(std::count(Starts.begin(), Starts.end(), kEntry + 0x50),
              Chained ? 1 : 0);
    using Edges = std::vector<std::pair<ExceptionalEdgeKind, va_t>>;
    const Edges Expected =
        Chained ? Edges{{ExceptionalEdgeKind::SEHHandler, kEntry + 0x50}}
                : Edges{};
    EXPECT_EQ(edgesFrom(Func, kEntry + 0x40), Expected);
  }
}

} // namespace
