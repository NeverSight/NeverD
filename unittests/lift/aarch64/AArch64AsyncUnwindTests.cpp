//===- AArch64AsyncUnwindTests.cpp - Interrupted native return signing ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64DarwinFixtureDriver.h"
#include "gtest/gtest.h"

#include "neverd/analysis/AArch64UnwindRecovery.h"
#include "neverd/backend/codegen/MachO/MachOPatch.h"
#include "neverd/backend/codegen/MachO/MachOSigner.h"
#include "neverd/backend/codegen/PatchObject.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/loader/DWARF/AArch64ReturnAddressState.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/MachO/CompactUnwind.h"
#include "neverd/loader/MachO/FunctionBody.h"
#include "neverd/loader/ReturnAddressSigning.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/DwarfEH.h"
#include "neverd/support/TargetCodegenInfo.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugFrame.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace neverd;
#define ASYNC_FRAME_TEXT(Name, Text) constexpr char Name[] = Text;
#define ASYNC_FRAME_VALUE(Type, Name, Value) constexpr Type Name = Value;
#include "AArch64AsyncUnwindFixtures.def"

#if defined(__APPLE__) && defined(__aarch64__)
struct StackRow {
  uint64_t Offset;
  int32_t Depth;
  bool SavedLR;
  bool SavedX19;
  bool operator==(const StackRow &) const = default;
};

// Decode the CFA and return-register locations independently from the signed
// column. Only changes of these two locations matter to this fixture.
void readStackRows(const BinaryImage &Image, va_t Entry,
                   std::vector<StackRow> &Rows) {
  const auto Data = llvm::StringRef(
      reinterpret_cast<const char *>(Image.Raw.data()), Image.Raw.size());
  auto Object = llvm::object::ObjectFile::createObjectFile(
      llvm::MemoryBufferRef(Data, {}));
  ASSERT_TRUE(bool(Object)) << llvm::toString(Object.takeError());
  auto Debug = llvm::DWARFContext::create(
      **Object, llvm::DWARFContext::ProcessDebugRelocations::Ignore);
  auto Frames = Debug->getEHFrame();
  ASSERT_TRUE(bool(Frames)) << llvm::toString(Frames.takeError());
  using Location = llvm::dwarf::UnwindLocation;
  for (const auto &Frame : (*Frames)->entries()) {
    const auto *FDE = llvm::dyn_cast<llvm::dwarf::FDE>(&Frame);
    if (!FDE || FDE->getInitialLocation() != Entry)
      continue;
    ASSERT_TRUE(Rows.empty());
    auto Table = llvm::dwarf::createUnwindTable(FDE);
    ASSERT_TRUE(bool(Table)) << llvm::toString(Table.takeError());
    for (const auto &Row : *Table) {
      const auto &CFA = Row.getCFAValue();
      ASSERT_EQ(
          CFA, Location::createIsRegisterPlusOffset(kDwarfSP, CFA.getOffset()));
      const auto LR = Row.getRegisterLocations().getRegisterLocation(kDwarfLR);
      const bool Saved = LR && LR->getLocation() != Location::Same;
      if (Saved)
        ASSERT_EQ(*LR,
                  Location::createAtCFAPlusOffset(-int32_t(sizeof(uint64_t))));
      const auto X19 = Row.getRegisterLocations().getRegisterLocation(
          NDArm64eFirstPreservedGPR);
      const bool SavedX19 = X19 && X19->getLocation() != Location::Same;
      if (SavedX19)
        ASSERT_EQ(*X19, Location::createAtCFAPlusOffset(-int32_t(kFrameSize)));
      ASSERT_TRUE(Row.hasAddress());
      ASSERT_GE(Row.getAddress(), Entry);
      if (Rows.empty() || Rows.back().Depth != CFA.getOffset() ||
          Rows.back().SavedLR != Saved || Rows.back().SavedX19 != SavedX19)
        Rows.push_back(
            {Row.getAddress() - Entry, CFA.getOffset(), Saved, SavedX19});
    }
  }
  ASSERT_FALSE(Rows.empty());
  ASSERT_EQ(Rows.front().Offset, 0u);
}

void checkFrame(const BinaryImage &Image, va_t Entry,
                const std::filesystem::path &Samples,
                llvm::ArrayRef<StackRow> Rows,
                llvm::ArrayRef<AArch64RecoveredUnwindRow> Recovered = {}) {
  const auto *Frame = Image.ExceptionMetadata.findFunction(Entry);
  ASSERT_NE(Frame, nullptr);
  ASSERT_TRUE(Frame->Dwarf);
  ASSERT_TRUE(Frame->Compact);
  EXPECT_EQ(Frame->Compact->NativeEncoding & macho_unwind::kModeMask,
            macho_unwind::kARM64ModeDwarf);
  const auto &FDE = *Frame->Dwarf;
  ASSERT_EQ(FDE.InitialLocation, Entry);
  const auto *Code = Image.readVA(Entry, FDE.AddressRange);
  ASSERT_NE(Code, nullptr);
  const auto StateAt =
      [&](uint64_t Off) -> std::optional<dwarf_eh::AArch64ReturnAddressState> {
    if (!Recovered.empty())
      return aarch64UnwindRowAt(Recovered, Off).Signing.State;
    const auto At = queryAArch64UnwindSigning(Image, *Frame, Entry + Off);
    return At.DwarfStateAtPC ? At.DwarfStateAtPC->State : std::nullopt;
  };
  bool Signed = false;
  unsigned Signs = 0, Auths = 0;
  for (uint64_t Off = 0; Off < FDE.AddressRange; Off += aarch64::kInsnSize) {
    ASSERT_GE(FDE.AddressRange - Off, aarch64::kInsnSize);
    const auto State = StateAt(Off);
    ASSERT_TRUE(State);
    EXPECT_EQ(State->Kind, Signed ? dwarf_eh::AArch64RASigningKind::SP
                                  : dwarf_eh::AArch64RASigningKind::Unsigned);
    if (Signed)
      EXPECT_EQ(State->Key, dwarf_eh::AArch64RAKey::B);
    const auto Word = readLE<uint32_t>(Code + Off);
    if (Word == kSignLR) {
      ++Signs;
      Signed = true;
    } else if (Word == kAuthenticateLR) {
      ++Auths;
      Signed = false;
    }
  }
  EXPECT_EQ(Signs, 1u);
  EXPECT_EQ(Auths, 1u);
  EXPECT_FALSE(Signed);
  if (Samples.empty())
    return;
  std::ifstream Input(Samples);
  ASSERT_TRUE(Input);
  for (unsigned Stage = 1; Stage <= kStages; ++Stage) {
    uint64_t Off, CFAOffset;
    unsigned IsSigned, StackMatches;
    ASSERT_TRUE(Input >> Off >> IsSigned >> CFAOffset >> StackMatches);
    ASSERT_LT(Off, FDE.AddressRange);
    EXPECT_EQ(Off % aarch64::kInsnSize, 0u);
    const auto State = StateAt(Off);
    ASSERT_TRUE(State);
    EXPECT_EQ(State->Kind, IsSigned ? dwarf_eh::AArch64RASigningKind::SP
                                    : dwarf_eh::AArch64RASigningKind::Unsigned);
    EXPECT_EQ(IsSigned, Stage != 1 && Stage != kStages);
    EXPECT_EQ(CFAOffset, Stage == kSpillStage ? kFrameSize : 0u);
    EXPECT_EQ(StackMatches, Stage == kSpillStage);
    auto Next = std::upper_bound(
        Rows.begin(), Rows.end(), Off,
        [](uint64_t PC, const StackRow &Row) { return PC < Row.Offset; });
    ASSERT_NE(Next, Rows.begin());
    const auto &Row = *std::prev(Next);
    EXPECT_EQ(Row.Depth, CFAOffset);
    EXPECT_EQ(Row.SavedLR, bool(StackMatches));
  }
  EXPECT_TRUE((Input >> std::ws).eof());
}

void checkLanguageLandingPads(
    const BinaryImage &Image, va_t Entry, bool Dwarf, bool StackArgs,
    va_t &TypeSlot,
    ExceptionPersonality Personality = ExceptionPersonality::GxxPersonalityV0) {
  const auto *Frame = Image.ExceptionMetadata.findFunction(Entry);
  ASSERT_NE(Frame, nullptr);
  ASSERT_EQ(bool(Frame->Dwarf), Dwarf);
  if (Dwarf)
    EXPECT_EQ(llvm::any_of(Frame->Dwarf->Instructions,
                           [](const CFIInstruction &I) {
                             return I.Kind == CFIOpKind::GnuArgsSize &&
                                    I.Offset == kCxxCallArgumentBytes;
                           }),
              StackArgs);
  ASSERT_EQ(Frame->Personality, Personality);
  ASSERT_TRUE(Frame->Itanium);
  const auto &Types = Frame->Itanium->TypeTable;
  if (Personality == ExceptionPersonality::GxxPersonalityV0)
    ASSERT_EQ(Types.size(), 1u);
  const auto Typed = [](const auto &Type) { return !Type.IsCatchAll; };
  ASSERT_EQ(llvm::count_if(Types, Typed), 1);
  TypeSlot = llvm::find_if(Types, Typed)->TypeInfoSlotVA;
  ASSERT_NE(TypeSlot, 0u);
  ASSERT_TRUE(Image.DyldBindSlots.contains(TypeSlot));
  EXPECT_FALSE(Image.MachOAuthenticatedPointers.contains(TypeSlot));
  const auto *First = Image.readVA(Entry, aarch64::kInsnSize);
  ASSERT_NE(First, nullptr);
  ASSERT_EQ(readLE<uint32_t>(First), kSignLR);
  auto Rows = recoverDarwinAArch64Unwind(Image, *Frame);
  ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
  for (unsigned I : {0u, 1u, 2u}) {
    const auto At = analyzeAArch64UnwindSigning(Image, *Frame,
                                                Entry + I * aarch64::kInsnSize);
    ASSERT_TRUE(At.InstructionStateAtPC && At.InstructionStateAtPC->State);
    EXPECT_EQ(At.InstructionStateAtPC->State->Kind,
              I ? dwarf_eh::AArch64RASigningKind::SP
                : dwarf_eh::AArch64RASigningKind::Unsigned);
  }
  bool Catch = false, Cleanup = false;
  for (const auto &Site : Frame->Itanium->CallSites) {
    if (!Site.LandingPadVA)
      continue;
    for (const auto PC : {Site.GuardedRange.Begin, Site.LandingPadVA}) {
      SCOPED_TRACE(PC);
      const auto &Row = aarch64UnwindRowAt(*Rows, PC - Entry);
      ASSERT_TRUE(Row.Signing.State);
      EXPECT_EQ(Row.Signing.State->Kind, dwarf_eh::AArch64RASigningKind::SP);
      EXPECT_EQ(Row.Signing.State->Key, dwarf_eh::AArch64RAKey::B);
      const auto Plan =
          prepareDarwinArm64eSystemCaller(Row, Frame->CodeRange, Entry);
      ASSERT_TRUE(Plan);
      if (PC == Site.LandingPadVA)
        EXPECT_TRUE(Plan->Frame.SavedLR);
    }
    if (Site.FirstActionOffset)
      Catch = true;
    else
      Cleanup = true;
  }
  EXPECT_TRUE(Catch);
  EXPECT_TRUE(Cleanup);
}
// Interrupt each distinct unwind row while the fixture's spill frame is live.
// The frame slide is the same for its current and historical numeric addresses.
void checkSpillRows(llvm::ArrayRef<AArch64RecoveredUnwindRow> Rows,
                    ExceptionAddressRange Range, llvm::ArrayRef<va_t> Signs,
                    llvm::ArrayRef<va_t> OldSigns, unsigned &Checked) {
  unsigned LiveRows = 0;
  for (const auto &Row : Rows) {
    if (!Row.StackOffset || *Row.StackOffset >= 0)
      continue;
    SCOPED_TRACE(Row.CodeOffset);
    ++LiveRows;
    if (Row.Signing.State) {
      ASSERT_TRUE(Row.Signing.State->SigningPC);
      ASSERT_TRUE(llvm::is_contained(Signs, *Row.Signing.State->SigningPC));
      const auto Plan = prepareDarwinArm64eSystemCaller(Row, Range, Range.End);
      ASSERT_TRUE(Plan);
      EXPECT_EQ(Plan->Frame.SigningPC,
                *Row.Signing.State->SigningPC + Range.size());
      ++Checked;
      continue;
    }
    ASSERT_TRUE(Row.LiveSigningModifier);
    const auto &Live = *Row.LiveSigningModifier;
    EXPECT_TRUE(llvm::equal(Live.SigningPCs, Signs));
    std::array<va_t, aarch64_unwind::kRegisters> GPRs{};
    std::array<uint8_t, kJoinStackBytes> Stack{};
    const bool HasGPR = Live.Register < GPRs.size();
    ASSERT_TRUE(HasGPR || Live.CFASlot);
    size_t Offset = 0;
    if (Live.CFASlot) {
      ASSERT_GE(*Live.CFASlot, *Row.StackOffset);
      Offset = size_t(*Live.CFASlot - *Row.StackOffset);
      ASSERT_LE(Offset + sizeof(va_t), Stack.size());
    }
    const auto Resolve = [&](va_t PC) {
      if (HasGPR)
        GPRs[Live.Register] = PC + Range.size();
      if (Live.CFASlot)
        writeLE<va_t>(Stack.data() + Offset, PC + Range.size());
      return prepareDarwinArm64eSystemCaller(Row, Range, Range.End, GPRs,
                                             Stack);
    };
    for (va_t PC : Signs) {
      const auto Plan = Resolve(PC);
      ASSERT_TRUE(Plan);
      EXPECT_EQ(Plan->Frame.SigningPC, PC + Range.size());
      ++Checked;
    }
    for (va_t PC : OldSigns)
      if (!llvm::is_contained(Signs, PC))
        EXPECT_FALSE(Resolve(PC));
  }
  EXPECT_GT(LiveRows, 0U);
}
#endif

TEST(AArch64AsyncUnwind,
     PublishedFrameRecoversCallerAtFiveSignalInterruptions) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kFrameSource).string();
  const auto Wrapper = (Root / kWrapperSource).string();
  const auto Observer = (Root / kDriverSource).string();
  const auto Driver = (Root / kDriver).string();
  const auto Input = (Root / kOriginal).string();
  const auto Output = (Root / kPublished).string();
  const auto Object = (Root / kObject).string();
  const auto OldCompanion = (Root / kOldCompanion).string();
  const auto NewCompanion = (Root / kNewCompanion).string();
  std::ofstream(OldCompanion) << kOriginalCompanion;
  std::ofstream(NewCompanion) << kAssembly << kReplacementCompanion;
  std::ofstream(Source) << kAssembly;
  std::ofstream(Wrapper) << kCaller;
  std::ofstream(Observer) << kObserver;
  ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler,
                                      {kCxxCompiler, kTargetFlag, kTarget,
                                       kDylib, kHeader, kExplicit, Source,
                                       OldCompanion, kOutput, Input}),
            0);
  ASSERT_EQ(llvm::sys::ExecuteAndWait(
                kCompiler, {kCompiler, kTargetFlag, kTarget, kCompile,
                            NewCompanion, kOutput, Object}),
            0);
  const auto *IncludeOverride = std::getenv(kHeaderRoot);
  const auto Include =
      IncludeOverride
          ? std::string(IncludeOverride)
          : (std::filesystem::path(__FILE__).parent_path() / kSourceIncludes)
                .lexically_normal()
                .string();
  ASSERT_EQ(llvm::sys::ExecuteAndWait(kCompiler,
                                      {kCompiler, kTargetFlag, kTarget,
                                       kOptimize, kIncludeFlag, Include,
                                       Observer, Wrapper, kOutput, Driver}),
            0);
  auto Reader = Loader::create(BinaryFormat::MachO);
  auto Original = Reader->load(Input);
  ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
  const auto FindFunction = [&](llvm::StringRef Name) {
    return llvm::find_if(Original->Symbols, [&](const Symbol &S) {
      return S.IsFunc && S.Name == Name;
    });
  };
  const auto Sym = FindFunction(kNativeName);
  ASSERT_NE(Sym, Original->Symbols.end());
  const va_t Entry = Sym->Addr;
  std::vector<StackRow> OriginalRows, PublishedRows;
  ASSERT_NO_FATAL_FAILURE(readStackRows(*Original, Entry, OriginalRows));
  ASSERT_NO_FATAL_FAILURE(checkFrame(*Original, Entry, {}, OriginalRows));
  auto Bytes = llvm::MemoryBuffer::getFile(Object);
  ASSERT_TRUE(bool(Bytes));
  const auto Companion = FindFunction(kCompanionName);
  const auto Language = FindFunction(kLanguageCompanionName);
  ASSERT_NE(Companion, Original->Symbols.end());
  ASSERT_NE(Language, Original->Symbols.end());
  const SourcePatchMapping Mappings[] = {{kStagesMapping, Entry},
                                         {kMapping, Companion->Addr},
                                         {kLanguageMapping, Language->Addr}};
  auto Patch = installMachOObjectPatch((*Bytes)->getBuffer(), *Original,
                                       Mappings, {}, Output, {});
  ASSERT_TRUE(bool(Patch)) << llvm::toString(Patch.takeError());
  ASSERT_EQ(Patch->PatchedFunctions.size(), std::size(Mappings));
  const auto Stages =
      llvm::find_if(Patch->PatchedFunctions,
                    [&](const auto &S) { return S.OriginalVA == Entry; });
  ASSERT_NE(Stages, Patch->PatchedFunctions.end());
  const va_t Owner = Stages->OwnerVA;
  ASSERT_GT(Owner, Entry);
  auto Published = Reader->load(Output);
  ASSERT_TRUE(bool(Published)) << llvm::toString(Published.takeError());
  ASSERT_NO_FATAL_FAILURE(readStackRows(*Published, Owner, PublishedRows));
  ASSERT_EQ(OriginalRows, PublishedRows);
  const auto *OldFrame = Original->ExceptionMetadata.findFunction(Entry);
  const auto *NewFrame = Published->ExceptionMetadata.findFunction(Owner);
  ASSERT_TRUE(OldFrame && OldFrame->Dwarf && NewFrame && NewFrame->Dwarf);
  const uint64_t Size = OldFrame->Dwarf->AddressRange;
  ASSERT_EQ(NewFrame->Dwarf->InitialLocation, Owner);
  ASSERT_EQ(NewFrame->Dwarf->AddressRange, Size);
  const auto *Before = Original->readVA(Entry, Size);
  const auto *After = Published->readVA(Owner, Size);
  ASSERT_TRUE(Before && After);
  ASSERT_EQ(llvm::ArrayRef(Before, Size), llvm::ArrayRef(After, Size));
  const va_t OldEntry = Entry + Patch->OriginalSectionSlide;
  for (const auto Leaf : {Companion, Language}) {
    SCOPED_TRACE(Leaf->Name);
    const auto Old = Leaf->Addr + Patch->OriginalSectionSlide;
    const auto *Before = Original->ExceptionMetadata.findFunction(Leaf->Addr);
    const auto *After = Published->ExceptionMetadata.findFunction(Old);
    ASSERT_TRUE(Before && Before->Compact && !Before->Dwarf);
    ASSERT_TRUE(After && After->Compact && !After->Dwarf);
    const auto Encoding = Before->Compact->NativeEncoding;
    EXPECT_EQ(Encoding &
                  ~(macho_unwind::kPersonalityMask | macho_unwind::kHasLSDA),
              macho_unwind::kARM64ModeFrameless);
    EXPECT_EQ(bool(Encoding & macho_unwind::kPersonalityMask),
              Leaf == Language);
    EXPECT_EQ(Before->Compact->HasLSDA, Leaf == Language);
    EXPECT_EQ(After->Compact->NativeEncoding, Encoding);
    if (Leaf == Language) {
      EXPECT_NE(Before->Compact->LSDAVA, 0u);
      EXPECT_EQ(After->Compact->LSDAVA,
                Before->Compact->LSDAVA + Patch->OriginalSectionSlide);
    }
    const auto Forward = machOLiftedSource(*Published, Old, InvalidVA);
    ASSERT_TRUE(Forward && Forward->ForwardTarget);
  }
  const auto *Trampoline = Published->ExceptionMetadata.findFunction(OldEntry);
  ASSERT_TRUE(Trampoline && Trampoline->Dwarf);
  ASSERT_EQ(Trampoline->CodeRange.Begin, OldEntry);
  auto EntryRows = recoverDarwinAArch64Unwind(*Published, *Trampoline);
  ASSERT_TRUE(bool(EntryRows)) << llvm::toString(EntryRows.takeError());
  const auto &First = EntryRows->front();
  ASSERT_TRUE(First.IsForwardingEntry);
  const auto EntryPlan =
      prepareDarwinArm64eSystemCaller(First, Trampoline->CodeRange, OldEntry);
  ASSERT_TRUE(EntryPlan);
  ASSERT_TRUE(EntryPlan->Vectors.Complete);
  ASSERT_FALSE(EntryPlan->Frame.CFAFromFP || EntryPlan->Frame.SavedFP ||
               EntryPlan->Frame.SavedLR || EntryPlan->Count);
  ASSERT_EQ(EntryPlan->Frame.Signing, NDArm64eUnsigned);
  ASSERT_EQ(EntryPlan->Frame.CFAOffset, 0);
  const auto EntrySite = prepareDarwinArm64eExceptionSite(
      *Published, *Trampoline, *EntryRows, OldEntry, OldEntry);
  ASSERT_TRUE(EntrySite);
  EXPECT_EQ(EntrySite->Begin, OldEntry);
  EXPECT_EQ(EntrySite->End, OldEntry + aarch64::kInsnSize);
  EXPECT_FALSE(EntrySite->AtProtectedCall);
  EXPECT_FALSE(prepareDarwinArm64eExceptionSite(
      *Published, *Trampoline, *EntryRows, EntrySite->End, OldEntry));
  auto Recovered = recoverDarwinAArch64Unwind(*Published, *NewFrame);
  ASSERT_TRUE(bool(Recovered)) << llvm::toString(Recovered.takeError());
  for (uint64_t Off = 0; Off < Size; Off += aarch64::kInsnSize) {
    const auto &Implicit = aarch64UnwindRowAt(*Recovered, Off).Signing;
    const auto Explicit =
        queryAArch64UnwindSigning(*Original, *OldFrame, Entry + Off);
    ASSERT_TRUE(Implicit.State && Explicit.DwarfStateAtPC &&
                Explicit.DwarfStateAtPC->State)
        << Off;
    EXPECT_EQ(Implicit.State->Kind, Explicit.DwarfStateAtPC->State->Kind)
        << Off;
    if (Implicit.State->Kind != dwarf_eh::AArch64RASigningKind::Unsigned)
      EXPECT_EQ(Implicit.State->Key, Explicit.DwarfStateAtPC->State->Key);
  }
  if (std::getenv(kExecute)) {
    const auto WriteRules = [&](const std::filesystem::path &Path,
                                llvm::ArrayRef<StackRow> Rules,
                                bool Installed) {
      std::vector<std::pair<StackRow, bool>> Resolved;
      for (uint64_t Off = 0; Off < Size; Off += aarch64::kInsnSize) {
        dwarf_eh::AArch64RAQueryResult Signing;
        StackRow Row{};
        if (Installed) {
          const auto &Rule = aarch64UnwindRowAt(*Recovered, Off);
          const auto Plan =
              prepareDarwinArm64eSystemCaller(Rule, NewFrame->CodeRange, Owner);
          if (!Plan || Plan->Frame.CFAFromFP || Plan->Frame.SavedFP ||
              (Plan->Frame.SavedLR &&
               Plan->Frame.LROffset != -int(sizeof(uint64_t))) ||
              Plan->Count > 1 ||
              (Plan->Count &&
               (Plan->Saved[0].Register != NDArm64eFirstPreservedGPR ||
                Plan->Saved[0].CFAOffset != -int(kFrameSize))))
            return false;
          Row = {Off, int32_t(Plan->Frame.CFAOffset), Plan->Frame.SavedLR,
                 Plan->Count != 0};
          Signing = Rule.Signing;
        } else {
          const auto At =
              queryAArch64UnwindSigning(*Original, *OldFrame, Entry + Off);
          if (!At.DwarfStateAtPC)
            return false;
          Signing = *At.DwarfStateAtPC;
          Row = *std::prev(
              llvm::upper_bound(Rules, Off, [](uint64_t PC, const StackRow &R) {
                return PC < R.Offset;
              }));
          Row.Offset = Off;
        }
        if (!Signing.State)
          return false;
        const auto &State = *Signing.State;
        const bool Signed = State.Kind == dwarf_eh::AArch64RASigningKind::SP &&
                            State.Key == dwarf_eh::AArch64RAKey::B;
        if (!Signed && State.Kind != dwarf_eh::AArch64RASigningKind::Unsigned)
          return false;
        if (Resolved.empty() || Resolved.back().second != Signed ||
            Resolved.back().first.Depth != Row.Depth ||
            Resolved.back().first.SavedLR != Row.SavedLR ||
            Resolved.back().first.SavedX19 != Row.SavedX19)
          Resolved.emplace_back(Row, Signed);
      }
      std::ofstream Out(Path);
      Out << Resolved.size() << '\n';
      for (const auto &[Row, Signed] : Resolved)
        Out << Row.Offset << ' ' << Row.Depth << ' ' << Row.SavedLR << ' '
            << Signed << ' ' << Row.SavedX19 << '\n';
      Out.close();
      return bool(Out);
    };
    const auto OriginalRules = (Root / kOriginalRules).string();
    const auto InstalledRules = (Root / kPublishedRules).string();
    ASSERT_TRUE(WriteRules(OriginalRules, OriginalRows, false));
    ASSERT_TRUE(WriteRules(InstalledRules, {}, true));
    const auto OriginalSamples = (Root / kOriginalSamples).string();
    const auto InstalledSamples = (Root / kInstalledSamples).string();
    ASSERT_EQ(
        llvm::sys::ExecuteAndWait(Driver, {Driver, Input, std::to_string(0),
                                           std::to_string(kOldValue),
                                           OriginalSamples, OriginalRules}),
        0);
    ASSERT_NO_FATAL_FAILURE(
        checkFrame(*Original, Entry, OriginalSamples, OriginalRows));
    ASSERT_EQ(llvm::sys::ExecuteAndWait(
                  Driver, {Driver, Output, std::to_string(Owner - Entry),
                           std::to_string(kNewValue), InstalledSamples,
                           InstalledRules}),
              0);
    ASSERT_NO_FATAL_FAILURE(checkFrame(*Published, Owner, InstalledSamples,
                                       PublishedRows, *Recovered));
    const auto EntryRules = (Root / kEntryRules).string();
    const auto EntrySamples = (Root / kEntrySamples).string();
    std::ofstream(EntryRules)
        << 1 << '\n'
        << First.CodeOffset << ' ' << EntryPlan->Frame.CFAOffset << ' '
        << EntryPlan->Frame.SavedLR << ' '
        << (EntryPlan->Frame.Signing == NDArm64eSignedIBWithCFA) << ' '
        << EntryPlan->Count << '\n';
    ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver,
                                        {Driver, Output, std::to_string(0),
                                         std::to_string(kNewValue),
                                         EntrySamples, EntryRules, kEntryMode}),
              0);
    std::ifstream Sample(EntrySamples);
    uint64_t Offset, Depth;
    int Signed, Saved;
    ASSERT_TRUE(Sample >> Offset >> Signed >> Depth >> Saved);
    EXPECT_EQ(Offset, 0u);
    EXPECT_EQ(Depth, 0u);
    EXPECT_EQ(Signed, 0);
    EXPECT_EQ(Saved, 0);
    EXPECT_TRUE((Sample >> std::ws).eof());
    RecordProperty(kEntrySteps, 1);
    const auto Fields = [](const CFIInstruction &I) {
      return std::tie(I.Kind, I.CodeOffset, I.Register, I.Register2, I.Offset,
                      I.Expression, I.OperandBytes, I.RAState);
    };
    ASSERT_TRUE(llvm::equal(
        OldFrame->Dwarf->Instructions, Trampoline->Dwarf->Instructions,
        [&](const auto &A, const auto &B) { return Fields(A) == Fields(B); }));
    unsigned AutomaticWalks = 0, DirectWalks = 0, AlternateWalks = 0,
             HandlerVisits = 0, HandlerSP = 0;
    for (const auto &Path : {Input, Output}) {
      SCOPED_TRACE(Path);
      for (llvm::StringRef Mode :
           {kRawEntryMode, kCompactEntryMode, kLanguageEntryMode}) {
        SCOPED_TRACE(Mode.str());
        const auto Value =
            std::to_string(Path == Input ? kOldValue : kNewValue);
        const auto Offset = std::to_string(0);
        llvm::SmallVector<llvm::StringRef> Args{
            Driver, Path, Offset, Value, EntrySamples, Mode, Mode};
        for (bool Alternate : {false, true}) {
          SCOPED_TRACE(Alternate);
          if (Alternate)
            Args.push_back(kAlternateStack);
          ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver, Args), 0);
          std::ifstream Raw(EntrySamples);
          int Visited, Exact, MatchedSP, Direct;
          unsigned Lookup;
          ASSERT_TRUE(Raw >> Visited >> Exact >> MatchedSP >> Lookup >> Direct);
          EXPECT_TRUE((Raw >> std::ws).eof());
          EXPECT_TRUE(Visited == 0 || Visited == 1);
          EXPECT_EQ(Exact, 1);
          AutomaticWalks += Exact;
          EXPECT_EQ(Direct, 1);
          DirectWalks += Direct;
          EXPECT_TRUE(MatchedSP == 0 || MatchedSP == 1);
          EXPECT_LE(Lookup, NDArm64eEntryLookupInteriorByte);
          if (Alternate) {
            AlternateWalks += Exact;
            HandlerVisits += Visited;
            HandlerSP += MatchedSP;
          } else if (Path == Output) {
            if (Mode == kCompactEntryMode)
              RecordProperty(kCompactOldEntry, Exact);
            if (Mode == kLanguageEntryMode)
              RecordProperty(kLanguageOldEntry, Exact);
            if (Mode == kRawEntryMode) {
              RecordProperty(kRawEntryWalk, 1);
              RecordProperty(kRawEntryVisit, Visited);
              RecordProperty(kExactEntryStep, Exact);
              RecordProperty(kRawEntrySP, MatchedSP);
              RecordProperty(kEntryLookupOffset, Lookup);
            }
          }
        }
      }
    }
    RecordProperty(kAutomaticEntryWalks, AutomaticWalks);
    RecordProperty(kDirectHandlerEntryWalks, DirectWalks);
    RecordProperty(kAlternateEntryWalks, AlternateWalks);
    RecordProperty(kAlternateHandlerVisits, HandlerVisits);
    RecordProperty(kAlternateHandlerSP, HandlerSP);
    for (auto [Path, Property] :
         {std::pair(OriginalSamples, kOriginalRows),
          std::pair(InstalledSamples, kPublishedRows)}) {
      auto Rows = llvm::MemoryBuffer::getFile(Path);
      ASSERT_TRUE(bool(Rows));
      RecordProperty(Property, (*Rows)->getBuffer().str());
    }
    RecordProperty(kSamples, 2 * kStages);
    RecordProperty(kParents, 2 * kStages);
    RecordProperty(kTrampolines, 2 * kStages);
    RecordProperty(kSystemSteps, 2 * kStages);
  }
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

TEST(AArch64AsyncUnwind,
     CompilerCompactFramesRecoverTheSavedCallerWithoutDwarf) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kCompactSource).string();
  const auto Dylib = (Root / kOriginal).string();
  std::ofstream(Source) << kCompactBody;
  ASSERT_EQ(llvm::sys::ExecuteAndWait(
                kCompiler, {kCompiler, kTargetFlag, kTarget, kOptimize,
                            kFramePointer, kDylib, Source, kOutput, Dylib}),
            0);
  auto Image = Loader::create(BinaryFormat::MachO)->load(Dylib);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  for (const char *Name : {kCompactParent, kCompactLeaf}) {
    const auto Sym = llvm::find_if(Image->Symbols, [&](const Symbol &S) {
      return S.IsFunc && S.Name == Name;
    });
    ASSERT_NE(Sym, Image->Symbols.end());
    const auto *Frame = Image->ExceptionMetadata.findFunction(Sym->Addr);
    ASSERT_TRUE(Frame && Frame->Compact && !Frame->Dwarf);
    auto Rows = recoverDarwinAArch64Unwind(*Image, *Frame);
    ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
    bool SawSavedLR = false;
    for (const auto &R : *Rows) {
      auto Plan = prepareDarwinArm64eSystemCaller(R, Frame->Compact->CodeRange,
                                                  Sym->Addr);
      ASSERT_TRUE(Plan) << R.CodeOffset;
      if (Plan->Frame.SavedLR) {
        SawSavedLR = true;
        EXPECT_TRUE(Plan->Frame.SavedFP);
        EXPECT_EQ(Plan->Frame.LROffset, -int(sizeof(uint64_t)));
        EXPECT_EQ(Plan->Frame.Signing, NDArm64eSignedIBWithCFA);
      }
    }
    EXPECT_EQ(SawSavedLR, Name == kCompactParent);
    ASSERT_TRUE(Rows->front().Signing.State);
    EXPECT_EQ(Rows->front().Signing.State->Kind,
              dwarf_eh::AArch64RASigningKind::Unsigned);
  }
  if (std::getenv(kExecute)) {
    const auto DriverSource = (Root / kDriverSource).string();
    const auto Driver = (Root / kDriver).string();
    std::ofstream(DriverSource) << kCompactDriver;
    ASSERT_EQ(llvm::sys::ExecuteAndWait(
                  kCompiler, {kCompiler, kTargetFlag, kTarget, kOptimize,
                              DriverSource, kOutput, Driver}),
              0);
    ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver, {Driver, Dylib}), 0);
    RecordProperty(kCompactCalls, kCompactInputs);
  }
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

TEST(AArch64AsyncUnwind, CompilerCatchAndCleanupRecoverTheSavedSignedLR) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kCatchFile).string();
  const auto Provider = (Root / kCatchImports).string();
  const auto ProviderSource = (Root / kCatchImportsFile).string();
  const auto DriverSource = (Root / kCatchDriverFile).string();
  const auto Driver = (Root / kDriver).string();
  const auto Dylib = (Root / kOriginal).string();
  const auto Output = (Root / kPublished).string();
  const auto Object = (Root / kObject).string();
  std::ofstream(Source) << kCatchBody;
  std::ofstream(ProviderSource) << kCatchProvider;
  std::ofstream(DriverSource) << kCatchDriver;
  ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler,
                                      {kCxxCompiler, kTargetFlag, kTarget,
                                       kCXXStandard, kOptimize, kDylib,
                                       ProviderSource, kOutput, Provider}),
            0);
  unsigned Paths = 0, UnwinderTraps = 0;
  struct Profile {
    const char *Opt;
    bool Writable;
    bool Dwarf;
    bool StackArgs = false;
  };
  const Profile Profiles[] = {{kNoOptimize, false, false},
                              {kOptimize, false, false},
                              {kOptimize, true, false},
                              {kOptimize, false, true},
                              {kOptimize, false, true, true}};
  for (const auto &[Opt, Writable, Dwarf, StackArgs] : Profiles) {
    SCOPED_TRACE(Opt);
    SCOPED_TRACE(Writable);
    SCOPED_TRACE(Dwarf);
    SCOPED_TRACE(StackArgs);
    llvm::SmallVector<llvm::StringRef> Compile{
        kCxxCompiler, kTargetFlag, kTarget, kCXXStandard, Opt, kFramePointer};
    if (StackArgs)
      Compile.push_back(kCatchStackArgs);
    else if (Dwarf)
      Compile.push_back(kCatchDwarf);
    auto Link = Compile;
    Link.push_back(kDylib);
    if (Writable)
      Link.push_back(kWritableGOT);
    Link.append({Source, Provider, kOutput, Dylib});
    ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler, Link), 0);
    auto Image = Loader::create(BinaryFormat::MachO)->load(Dylib);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const auto *Sym = Image->findSymbol(kCatchSymbol);
    ASSERT_NE(Sym, nullptr);
    va_t OriginalTypeSlot = 0;
    ASSERT_NO_FATAL_FAILURE(checkLanguageLandingPads(
        *Image, Sym->Addr, Dwarf, StackArgs, OriginalTypeSlot));
    Compile.append({kCatchReplacement, kCompile, Source, kOutput, Object});
    ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler, Compile), 0);
    auto Bytes = llvm::MemoryBuffer::getFile(Object);
    ASSERT_TRUE(bool(Bytes));
    const SourcePatchMapping Mapping{kCatchMapping, Sym->Addr};
    auto Patch = installMachOObjectPatch((*Bytes)->getBuffer(), *Image,
                                         {Mapping}, {}, Output, {});
    ASSERT_TRUE(bool(Patch)) << llvm::toString(Patch.takeError());
    ASSERT_EQ(Patch->PatchedFunctions.size(), 1u);
    const va_t Owner = Patch->PatchedFunctions.front().OwnerVA;
    ASSERT_NE(Owner, Sym->Addr);
    auto Published = Loader::create(BinaryFormat::MachO)->load(Output);
    ASSERT_TRUE(bool(Published)) << llvm::toString(Published.takeError());
    va_t PublishedTypeSlot = 0;
    ASSERT_NO_FATAL_FAILURE(checkLanguageLandingPads(
        *Published, Owner, Dwarf, StackArgs, PublishedTypeSlot));
    const auto SlidTypeSlot = OriginalTypeSlot + Patch->OriginalSectionSlide;
    if (Writable)
      EXPECT_NE(PublishedTypeSlot, SlidTypeSlot);
    else
      EXPECT_EQ(PublishedTypeSlot, SlidTypeSlot);
    if (std::getenv(kExecute)) {
      ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler,
                                          {kCxxCompiler, kTargetFlag, kTarget,
                                           kCXXStandard, Opt, DriverSource,
                                           kOutput, Driver}),
                0);
      const auto Run = [&](const std::string &File, unsigned Adjustment,
                           std::optional<unsigned> Input = std::nullopt) {
        const auto Delta = std::to_string(Adjustment);
        const auto Case = Input ? std::to_string(*Input) : std::string();
        llvm::SmallVector<llvm::StringRef> Args{Driver, File, Delta};
        if (Input)
          Args.push_back(Case);
        return llvm::sys::ExecuteAndWait(Driver, Args);
      };
      if (StackArgs) {
        for (unsigned I = 0; I < kExceptionInputs; ++I) {
          SCOPED_TRACE(I);
          const int Original = Run(Dylib, 0, I);
          ASSERT_TRUE(Original == 0 || (I && Original == kUnwinderPACTrapExit))
              << Original;
          ASSERT_EQ(Run(Output, 1, I), Original);
          if (Original)
            UnwinderTraps += 2;
          else
            Paths += 2;
        }
      } else {
        ASSERT_EQ(Run(Dylib, 0), 0);
        ASSERT_EQ(Run(Output, 1), 0);
        Paths += 2 * kExceptionInputs;
      }
    }
    ASSERT_TRUE(std::filesystem::remove(Output));
  }
  RecordProperty(kCxxPaths, Paths);
  RecordProperty(kCxxTraps, UnwinderTraps);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

TEST(AArch64AsyncUnwind, SignalReturnResumesCallerWithRecoveredVectorLanes) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kFrameSource).string();
  const auto Wrapper = (Root / kWrapperSource).string();
  const auto DriverSource = (Root / kDriverSource).string();
  const auto Driver = (Root / kDriver).string();
  const auto Input = (Root / kOriginal).string();
  const auto Object = (Root / kObject).string();
  const auto Output = (Root / kPublished).string();
  std::ofstream(Source) << kResumeBody;
  std::ofstream(Wrapper) << kResumeWrapper;
  std::ofstream(DriverSource) << kResumeDriver;
  const auto *Override = std::getenv(kHeaderRoot);
  const auto Include =
      Override
          ? std::string(Override)
          : (std::filesystem::path(__FILE__).parent_path() / kSourceIncludes)
                .lexically_normal()
                .string();
  ASSERT_EQ(
      llvm::sys::ExecuteAndWait(kCompiler, {kCompiler, kTargetFlag, kTarget,
                                            kDylib, Source, kOutput, Input}),
      0);
  ASSERT_EQ(llvm::sys::ExecuteAndWait(
                kCompiler, {kCompiler, kTargetFlag, kTarget, kResumeChanged,
                            kCompile, Source, kOutput, Object}),
            0);
  ASSERT_EQ(
      llvm::sys::ExecuteAndWait(
          kCompiler, {kCompiler, kTargetFlag, kTarget, kOptimize, kIncludeFlag,
                      Include, kAllWarnings, kExtraWarnings, kErrorWarnings,
                      DriverSource, Wrapper, kOutput, Driver}),
      0);
  auto Reader = Loader::create(BinaryFormat::MachO);
  auto Original = Reader->load(Input);
  ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
  const auto *Symbol = Original->findSymbol(kResumeSymbol);
  ASSERT_NE(Symbol, nullptr);
  const SourcePatchMapping Map{kResumeMapping, Symbol->Addr};
  const auto Bytes = llvm::MemoryBuffer::getFile(Object);
  ASSERT_TRUE(bool(Bytes));
  auto Patch = installMachOObjectPatch((*Bytes)->getBuffer(), *Original, {Map},
                                       {}, Output, {});
  ASSERT_TRUE(bool(Patch)) << llvm::toString(Patch.takeError());
  ASSERT_EQ(Patch->PatchedFunctions.size(), 1u);
  auto Published = Reader->load(Output);
  ASSERT_TRUE(bool(Published)) << llvm::toString(Published.takeError());

  unsigned Count = 0;
  for (bool Installed : {false, true}) {
    SCOPED_TRACE(Installed);
    const BinaryImage &Image = Installed ? *Published : *Original;
    const auto Entry =
        Installed ? Patch->PatchedFunctions.front().OwnerVA : Symbol->Addr;
    const auto *Frame = Image.ExceptionMetadata.findFunction(Entry);
    ASSERT_NE(Frame, nullptr);
    auto Rows = recoverDarwinAArch64Unwind(Image, *Frame);
    ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
    const auto Rules = (Root / kOriginalRules).string();
    bool Found = false;
    for (const auto &[Index, Row] : llvm::enumerate(*Rows)) {
      const auto Plan =
          prepareDarwinArm64eSystemCaller(Row, Frame->CodeRange, Entry);
      if (!Plan || !Plan->Vectors.Complete ||
          Plan->Vectors.LowMask != (1u << NDArm64ePreservedDCount) - 1)
        continue;
      ASSERT_FALSE(Found);
      Found = true;
      ASSERT_EQ(Plan->Vectors.HighMask,
                (1u << (NDArm64ePreservedDCount / 2)) - 1);
      ASSERT_EQ(Plan->Frame.Signing, NDArm64eSignedIBWithCFA);
      ASSERT_FALSE(Plan->Frame.CFAFromFP || Plan->Frame.SavedFP);
      ASSERT_TRUE(Plan->Frame.SavedLR);
      ASSERT_EQ(Plan->Frame.CFAOffset, kResumeDepth);
      ASSERT_EQ(Plan->Count, 1u);
      ASSERT_EQ(Plan->Saved[0].Register, NDArm64eFirstPreservedGPR);
      std::ofstream Out(Rules);
      const auto End = Index + 1 < Rows->size() ? (*Rows)[Index + 1].CodeOffset
                                                : Frame->CodeRange.size();
      Out << Row.CodeOffset << ' ' << End << ' ' << Plan->Frame.CFAOffset << ' '
          << Plan->Frame.LROffset << ' ' << Plan->Saved[0].CFAOffset << ' '
          << Plan->Vectors.LowMask << ' ' << Plan->Vectors.HighMask << '\n';
      for (unsigned D = 0; D < NDArm64ePreservedDCount; ++D)
        Out << Plan->Vectors.LowOffsets[D] << ' '
            << Plan->Vectors.HighOffsets[D] << '\n';
      Out.close();
      ASSERT_TRUE(Out);
    }
    ASSERT_TRUE(Found);
    if (std::getenv(kExecute)) {
      const auto *Public = Image.findSymbol(kResumeSymbol);
      ASSERT_NE(Public, nullptr);
      ASSERT_EQ(llvm::sys::ExecuteAndWait(
                    Driver, {Driver, Installed ? Output : Input,
                             std::to_string(Entry - Public->Addr),
                             std::to_string(Installed ? 2 : 1), Rules}),
                0);
      Count += kResumeProfiles;
    }
  }
  RecordProperty(kResumeCount, Count);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

#if defined(__APPLE__) && defined(__aarch64__)
// An unused result cannot expose a lost condition or rotate in an unwind row.
// Compare the ordinary instructions of all three repairs after each install.
void checkSigningByteWords(llvm::ArrayRef<uint8_t> Body,
                           std::vector<uint32_t> &Original) {
  std::vector<uint32_t> Words;
  unsigned Repairs = 0;
  bool InRepair = false;
  for (size_t Offset = 0; Offset < Body.size(); Offset += aarch64::kInsnSize) {
    const auto Word = readLE<uint32_t>(Body.data() + Offset);
    if (Word == kSigningByteLoad) {
      ASSERT_FALSE(InRepair);
      InRepair = true;
    }
    if (InRepair)
      Words.push_back(Word);
    if (Word == kSigningByteClear) {
      ASSERT_TRUE(InRepair);
      InRepair = false;
      ++Repairs;
    }
  }
  ASSERT_FALSE(InRepair);
  ASSERT_EQ(Repairs, kCrossExits);
  if (Original.empty())
    Original = std::move(Words);
  else
    EXPECT_EQ(Words, Original);
}
#endif

enum class SigningCases { Joins, LoopExits, ByteTransfers };

void checkJoinedSigningModifiers(SigningCases Suite) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kFrameSource).string();
  const bool LoopExits = Suite != SigningCases::Joins;
  const char *Export = std::getenv(kJoinedModelExport);
  unsigned Published = 0, Refused = 0, ModelCases = 0, VerifiedRows = 0,
           ResolvedPCs = 0, VerifiedIslands = 0, StackPCs = 0, SharedExits = 0,
           RejectedExitRows = 0, SpillSnapshots = 0, CrossSlotSnapshots = 0,
           CrossExitRows = 0, NestedExitRows = 0, NestedBackedges = 0,
           NestedExitSnapshots = 0, NestedModelBodies = 0;
  unsigned LoopRows = 0, EdgeSnapshots = 0, TerminalSnapshots = 0;
  std::string Calls, Bodies;
  constexpr auto Word = aarch64::kInsnSize;
  enum Use { Common, Distinct, Local, Returns, Refuse };
  struct NestedLoop {
    unsigned Slots;
    bool ThirdOnly;
    bool SetsFlags;
  };
  using EdgeSlots = std::array<unsigned, kLoopExitMarkers.size()>;
  struct Case {
    const char *Flag;
    Use Behavior;
    const char *Copy = nullptr;
    const char *Save = nullptr;
    const char *Reload = nullptr;
    std::optional<unsigned> ValidExits = std::nullopt;
    unsigned ValidSlots = 0;
    int Carry = kCrossIgnoreCarry;
    std::optional<NestedLoop> Loop = std::nullopt;
    std::optional<EdgeSlots> SlotsAtEdges = std::nullopt;
    const char *Repair = nullptr;
    const char *ByteTransfer = nullptr;
    int TransferExit = 0;
  };
  constexpr auto ThreeExitCase =
      [](const char *Flag, unsigned Exits, unsigned Slots, int Carry,
         std::optional<NestedLoop> Loop = std::nullopt) {
        return Case{.Flag = Flag,
                    .Behavior = Exits == kCrossAllExits ? Distinct : Refuse,
                    .ValidExits = Exits,
                    .ValidSlots = Slots,
                    .Carry = Carry,
                    .Loop = Loop};
      };
  constexpr Case Cases[] = {
      {kJoinAddZero, Distinct},
      {kJoinSubZero, Distinct},
      {kJoinShiftedZero, Distinct},
      {kJoinKeepLR, Distinct},
      {kJoinTwoCommon, Common},
      {kJoinTwoDistinct, Distinct},
      {kJoinSpill, Distinct},
      {kJoinSpillClear, Distinct},
      {kJoinSpillArms, Distinct},
      {kJoinSpillPartial, Refuse},
      {kJoinSpillAlias, Refuse},
      {kJoinSpillReused, Refuse},
      {kJoinSpillOverwrite, Refuse},
      {kJoinHalfCopy, Refuse},
      {kJoinAdjustedCopy, Refuse},
      {kJoinTwoWrong, Refuse},
      {kJoinForwardStore, Distinct},
      {kJoinForwardReturn, Returns},
      {kJoinFarStore, Distinct},
      {kJoinFarReturn, Returns},
      {kJoinLimitStore, Distinct},
      {kJoinForwardScope, Refuse},
      {kJoinForwardConflict, Refuse},
      {kJoinCommon, Common},
      {kJoinDistinct, Distinct},
      {kJoinCopyPage, Distinct},
      {kJoinLocal, Local},
      {kJoinReturn, Returns},
      {kJoinScratch, Distinct},
      {kJoinPressureStore, Distinct},
      {kJoinPressureReturn, Returns},
      {kJoinPressurePrefix, Distinct},
      {kJoinPressureConflict, Refuse},
      {kJoinPressureScope, Refuse},
      {kJoinUnknown, Refuse},
      {kJoinCrossed, Refuse},
      {kJoinSwapped, Refuse},
      {kJoinOverwrite, Refuse},
      {kJoinClobber, Refuse},
      {kJoinWrongKey, Refuse},
#define COMBINED_SIGNING_CASE(Copy, Slot, Mode, Behavior)                      \
  {kCombined##Mode, Behavior, kCombined##Copy, kCombinedSave##Slot,            \
   kCombinedLoad##Slot},
#include "AArch64CombinedSigningFixtures.def"
#define CROSS_BLOCK_CASE(Name, Flag, Exits, Slots, Carry)                      \
  ThreeExitCase(Flag, Exits, Slots, Carry),
#include "AArch64CrossBlockSigningFixtures.def"
#define NESTED_SIGNING_CASE(Flag, SharedExits, ThirdExits, AtLoop, AtEnd,      \
                            Flags)                                             \
  ThreeExitCase(Flag, SharedExits, AtEnd, kCrossIgnoreCarry,                   \
                NestedLoop{AtLoop, false, Flags}),                             \
      ThreeExitCase(Flag, ThirdExits, AtEnd, kCrossIgnoreCarry,                \
                    NestedLoop{AtLoop, true, Flags}),
#include "AArch64NestedSigningFixtures.def"
  };
  constexpr auto LoopExitCase =
      [](const char *Flag, const char *Repair, unsigned Exits,
         unsigned Terminal, EdgeSlots Slots, const char *ByteTransfer = nullptr,
         int TransferExit = 0) {
        return Case{.Flag = Flag,
                    .Behavior = Exits == kCrossAllExits ? Distinct : Refuse,
                    .ValidExits = Exits,
                    .ValidSlots = Terminal,
                    .SlotsAtEdges = Slots,
                    .Repair = Repair,
                    .ByteTransfer = ByteTransfer,
                    .TransferExit = TransferExit};
      };
  constexpr Case LoopCases[] = {
#define LOOP_EXIT_CASE(Option, Exits, Terminal, ...)                           \
  LoopExitCase(Option, nullptr, Exits, Terminal, {__VA_ARGS__}),
#include "AArch64LoopExitSigningFixtures.def"
#define INDEX_EXIT_CASE(Option, Repair, Exits, Terminal, ...)                  \
  LoopExitCase(Option, Repair, Exits, Terminal, {__VA_ARGS__}),
#include "AArch64JoinedIndexFixtures.def"
#define FRAGMENT_EXIT_CASE(Option, Exits, Terminal, ...)                       \
  LoopExitCase(Option, kFragmentLoop, Exits, Terminal, {__VA_ARGS__}),
#include "AArch64OverlappingSpillFixtures.def"
  };
  constexpr Case ByteCases[] = {
#define SIGNING_BYTE_CASE(Flag, Body, Exit, Exits, Terminal, ...)              \
  LoopExitCase(Flag, kFragmentLoop, Exits, Terminal, {__VA_ARGS__}, Body, Exit),
#include "AArch64SigningByteTransfers.def"
  };
  auto SelectedCases = llvm::ArrayRef(Cases);
  if (Suite == SigningCases::LoopExits)
    SelectedCases = LoopCases;
  else if (Suite == SigningCases::ByteTransfers)
    SelectedCases = ByteCases;
  const auto NestedBody =
      llvm::formatv(kNestedLoopBody, kNestedSnapshotWord).str();
  for (bool KeyB : {false, true})
    for (auto [Flag, Behavior, Copy, Save, Reload, ValidExits, ValidSlots,
               Carry, Loop, SlotsAtEdges, Repair, ByteTransfer, TransferExit] :
         SelectedCases) {
      const bool ThirdOnly = Loop && Loop->ThirdOnly;
      const bool DualExit =
          Copy || Flag == kJoinTwoCommon || Flag == kJoinTwoDistinct;
      const bool Forward =
          Flag == kJoinForwardStore || Flag == kJoinForwardReturn;
      const bool Far = Flag == kJoinFarStore || Flag == kJoinFarReturn;
      const bool Limit = Flag == kJoinLimitStore;
      const bool Pressure =
          Forward || Far || Limit || Flag == kJoinPressureStore ||
          Flag == kJoinPressureReturn || Flag == kJoinPressurePrefix;
      if (ValidExits) {
        const llvm::StringRef Body = SlotsAtEdges
                                         ? llvm::StringRef(kLoopExitBody)
                                     : Loop ? llvm::StringRef(NestedBody)
                                            : llvm::StringRef();
        std::ofstream Out(Source);
        if (ByteTransfer)
          Out << llvm::formatv(kSigningBytePrelude, ByteTransfer, TransferExit)
                     .str();
        if (Repair)
          Out << (Repair == kFragmentLoop ? kFragmentPrelude
                                          : kJoinedIndexPrelude);
        Out << llvm::formatv(kCrossBlockBody, kCrossSnapshotWord,
                             ThirdOnly ? llvm::StringRef() : Body,
                             ThirdOnly ? Body : llvm::StringRef(),
                             (Loop || SlotsAtEdges)
                                 ? llvm::StringRef(kNestedReturnedPair)
                                 : llvm::StringRef())
                   .str();
      } else if (Copy)
        std::ofstream(Source)
            << llvm::formatv(kCombinedBody, Copy, Save, Reload).str();
      else
        std::ofstream(Source) << kJoinedSigningBody;
      SCOPED_TRACE(Copy ? Copy : Flag);
      SCOPED_TRACE(Save ? Save : Flag);
      SCOPED_TRACE(Flag);
      SCOPED_TRACE(Repair ? Repair : Flag);
      SCOPED_TRACE(ByteTransfer ? ByteTransfer : Flag);
      SCOPED_TRACE(TransferExit);
      SCOPED_TRACE(ThirdOnly);
      SCOPED_TRACE(KeyB);
      std::string Input = (Root / kOriginal).string();
      llvm::SmallVector<llvm::StringRef> Args{kCompiler, kTargetFlag, kTarget,
                                              kDylib, Flag};
      if (Repair)
        Args.push_back(Repair);
      if (KeyB)
        Args.push_back(kSigningAddressKeyB);
      Args.append({Source, kOutput, Input});
      ASSERT_EQ(llvm::sys::ExecuteAndWait(kCompiler, Args), 0);
      auto Reader = Loader::create(BinaryFormat::MachO);
      auto Image = Reader->load(Input);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto *Entry = Image->findSymbol(kSignalTickSymbol);
      ASSERT_NE(Entry, nullptr);
      const va_t SourceOwner = Entry->Addr;
      va_t Owner = SourceOwner;
      llvm::SmallVector<va_t, 2> Original, HistoricalSigns;
      std::vector<uint32_t> OriginalByteWords;
      const auto Inspect = [&] {
        const auto *Frame = Image->ExceptionMetadata.findFunction(Owner);
        ASSERT_NE(Frame, nullptr);
        auto Body = machOLiftedSource(*Image, Owner, Frame->CodeRange.End);
        ASSERT_TRUE(Body && !Body->ForwardTarget);
        if (ByteTransfer)
          ASSERT_NO_FATAL_FAILURE(
              checkSigningByteWords(Body->Bytes, OriginalByteWords));
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        llvm::SmallVector<va_t, 2> Signs;
        llvm::SmallVector<va_t, 2> Auths;
        llvm::SmallVector<std::pair<va_t, va_t>> Branches;
        std::optional<va_t> Snapshot, Backedge;
        std::array<std::optional<va_t>, kLoopExitMarkers.size()> Edges{};
        const bool Split = Pressure && !Original.empty();
        for (size_t Offset = 0; Offset < Body->Bytes.size(); Offset += Word) {
          DecodedInsn I{};
          ASSERT_EQ(Decode.decodeOne(Body->Bytes.data() + Offset, Word,
                                     Owner + Offset, I),
                    int(Word));
          if (ValidExits) {
            const auto Bits = readLE<uint32_t>(I.Raw->bytes);
            if (SlotsAtEdges)
              for (auto [Index, Marker] : llvm::enumerate(kLoopExitMarkers))
                if (Bits == Marker) {
                  ASSERT_FALSE(Edges[Index]);
                  Edges[Index] = Owner + Offset;
                }
            if (Bits == kCrossSnapshotWord) {
              ASSERT_FALSE(Snapshot);
              Snapshot = Owner + Offset;
            } else if (Loop && Bits == kNestedSnapshotWord) {
              ASSERT_FALSE(Backedge);
              Backedge = Owner + Offset;
            }
          }
          if (Split && I.Id == AARCH64_INS_B) {
            const auto &D = I.Raw->detail->aarch64;
            if (D.op_count == 1 && D.operands[0].type == AARCH64_OP_IMM)
              Branches.emplace_back(Owner + Offset, va_t(D.operands[0].imm));
          }
          if (I.Id == (KeyB ? AARCH64_INS_PACIBSPPC : AARCH64_INS_PACIASPPC))
            Signs.push_back(Owner + Offset);
          if ((Flag == kCombinedWrongKey &&
               I.Id ==
                   (KeyB ? AARCH64_INS_AUTIASPPC : AARCH64_INS_AUTIBSPPC)) ||
              I.Id == (KeyB ? AARCH64_INS_AUTIBSPPC : AARCH64_INS_AUTIASPPC) ||
              I.Id == (KeyB ? AARCH64_INS_RETABSPPC : AARCH64_INS_RETAASPPC)) {
            ASSERT_NE(I.Raw, nullptr);
            ASSERT_NE(I.Raw->detail, nullptr);
            if (Split)
              EXPECT_EQ(I.Raw->detail->aarch64.operands[0].type,
                        AARCH64_OP_IMM);
            Auths.push_back(Owner + Offset);
          }
        }
        ASSERT_EQ(Auths.size(), ValidExits          ? kCrossExits
                                : Split || DualExit ? 2u
                                                    : 1u);
        if (SlotsAtEdges)
          LoopRows += Auths.size();
        else if (Loop)
          NestedExitRows += Auths.size();
        else if (ValidExits)
          CrossExitRows += Auths.size();
        if (DualExit && Behavior != Refuse)
          SharedExits += Auths.size();
        ASSERT_EQ(Signs.size(), Behavior == Common ? 1u : 2u);
        constexpr auto MaxDistance =
            kAArch64PAuthLRImmMask * kAArch64PAuthLRScale;
        if (Original.empty()) {
          // Mixed-entry fixtures store an identical numerical byte from the
          // wrong signer. Only its provenance can distinguish the two paths.
          if (Repair == kFragmentLoop)
            EXPECT_EQ(Signs.front() >> kFragmentForeignByteShift,
                      Signs.back() >> kFragmentForeignByteShift);
          if (Forward)
            EXPECT_LT(Auths.front(), Signs.front());
          if (Far)
            EXPECT_GT(Auths.front() - Signs.front(), MaxDistance);
          if (Limit)
            EXPECT_EQ(Auths.front() - Signs.front(), MaxDistance);
          Original = Signs;
        }
        auto Rows = recoverDarwinAArch64Unwind(*Image, *Frame);
        ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
        std::optional<unsigned> InstalledModifier;
        if (SlotsAtEdges && Owner != SourceOwner) {
          // Read the physical modifier from the installed instructions,
          // independently of the unwind rows that will consume the snapshot.
          for (va_t PC : Signs) {
            ASSERT_LE(PC - Owner + 2 * Word, Body->Bytes.size());
            const auto Setup =
                readLE<uint32_t>(Body->Bytes.data() + (PC - Owner) + Word);
            ASSERT_EQ(aarch64::decodePCRelativeAddress(Setup, PC + Word), PC);
            const unsigned R = Setup & aarch64::kRdMask;
            ASSERT_LT(R, aarch64_unwind::kRegisters);
            if (InstalledModifier)
              ASSERT_EQ(*InstalledModifier, R);
            InstalledModifier = R;
          }
          for (va_t PC : Auths) {
            const auto Auth =
                readLE<uint32_t>(Body->Bytes.data() + (PC - Owner));
            EXPECT_EQ((Auth >> kAArch64PAuthLRImmShift) &
                          kAArch64PAuthLRRegMask,
                      *InstalledModifier);
          }
        }
        const auto CheckSnapshot = [&](std::optional<va_t> At, unsigned Slots) {
          ASSERT_TRUE(At);
          SCOPED_TRACE(*At);
          const auto Range = Frame->CodeRange;
          const auto &Row = aarch64UnwindRowAt(*Rows, *At - Owner);
          ASSERT_EQ(Row.StackOffset, -int(kJoinStackBytes));
          // The source clears its register copies. Its valid cells retain the
          // original address even after publication. Use the other admissible
          // PC in stale cells, and the relocated PC in the installed register.
          for (auto [Index, Sign] : llvm::enumerate(Signs)) {
            const va_t Slid = Sign + Range.size();
            const va_t Visible = Original[Index] + Range.size();
            const va_t Other =
                (Index ? Original.front() : Original.back()) + Range.size();
            std::array<uint8_t, kJoinStackBytes> Stack{};
            writeLE<va_t>(Stack.data() + kCrossPrimaryOffset,
                          Slots & kCrossPrimarySlot ? Visible : Other);
            writeLE<va_t>(Stack.data() + kCrossBackupOffset,
                          Slots & kCrossBackupSlot ? Visible : Other);
            std::array<va_t, aarch64_unwind::kRegisters> GPRs{};
            if (InstalledModifier) {
              GPRs[*InstalledModifier] = Visible;
              EXPECT_FALSE(prepareDarwinArm64eSystemCaller(
                  Row, Range, Range.End, GPRs, Stack));
              GPRs[*InstalledModifier] = Slid;
            }
            const llvm::ArrayRef<va_t> Available =
                SlotsAtEdges ? llvm::ArrayRef(GPRs) : llvm::ArrayRef<va_t>();
            const auto Plan = prepareDarwinArm64eSystemCaller(
                Row, Range, Range.End, Available, Stack);
            ASSERT_EQ(bool(Plan), Slots != 0);
            if (Plan) {
              EXPECT_EQ(Plan->Frame.SigningPC, Slid);
              EXPECT_EQ(Plan->Frame.Signing, KeyB ? NDArm64eSignedIBWithCFAPC
                                                  : NDArm64eSignedIAWithCFAPC);
            }
          }
        };
        if (SlotsAtEdges) {
          ASSERT_NO_FATAL_FAILURE(CheckSnapshot(Snapshot, ValidSlots));
          TerminalSnapshots += Signs.size();
          for (auto [Edge, Slots] : llvm::zip(Edges, *SlotsAtEdges)) {
            ASSERT_NO_FATAL_FAILURE(CheckSnapshot(Edge, Slots));
            EdgeSnapshots += Signs.size();
          }
        } else if (ValidExits && Owner == SourceOwner) {
          ASSERT_NO_FATAL_FAILURE(CheckSnapshot(Snapshot, ValidSlots));
          if (Loop) {
            NestedExitSnapshots += Signs.size();
            ASSERT_NO_FATAL_FAILURE(CheckSnapshot(Backedge, Loop->Slots));
            NestedBackedges += Signs.size();
          } else {
            CrossSlotSnapshots += Signs.size();
          }
        }
        if (Behavior == Refuse) {
          // A rejected image can still have one independently valid exit.
          for (auto [Index, Auth] : llvm::enumerate(Auths)) {
            const bool FirstValid =
                Flag == kCombinedBadSP || Flag == kCombinedBadCopy ||
                Flag == kCombinedLostLR || Flag == kCombinedCall ||
                Flag == kCombinedResign || Flag == kCombinedWrongKey;
            const bool Unsigned =
                ValidExits ? (*ValidExits & (1u << Index)) != 0
                           : Flag == kCombinedBrokenCFI ||
                                 (Index == 0 && FirstValid) ||
                                 (Index == 1 && Flag == kCombinedBadFirst);
            if (SlotsAtEdges) {
              // At AUT the source frame has already been released. Supply
              // each admissible PC in the actual operand, even for a stale
              // exit, and query the row before it can change the LR.
              const auto Range = Frame->CodeRange;
              const auto &Before =
                  aarch64UnwindRowAt(*Rows, Auth - Range.Begin);
              const auto Bits =
                  readLE<uint32_t>(Body->Bytes.data() + (Auth - Owner));
              const unsigned R =
                  (Bits >> kAArch64PAuthLRImmShift) & kAArch64PAuthLRRegMask;
              ASSERT_LT(R, aarch64_unwind::kRegisters);
              ASSERT_EQ(bool(Before.LiveSigningModifier), Unsigned);
              if (Unsigned) {
                EXPECT_EQ(Before.LiveSigningModifier->Register, R);
                EXPECT_EQ(Before.LiveSigningModifier->SigningPCs, Signs);
              }
              std::array<va_t, aarch64_unwind::kRegisters> GPRs{};
              for (va_t Sign : Signs) {
                GPRs[R] = Range.End + (Sign - Range.Begin);
                const auto Plan = prepareDarwinArm64eSystemCaller(
                    Before, Range, Range.End, GPRs);
                ASSERT_EQ(bool(Plan), Unsigned);
                if (Plan) {
                  EXPECT_EQ(Plan->Frame.SigningPC, GPRs[R]);
                  EXPECT_EQ(Plan->Frame.Signing,
                            KeyB ? NDArm64eSignedIBWithCFAPC
                                 : NDArm64eSignedIAWithCFAPC);
                }
              }
            }
            const auto &After =
                aarch64UnwindRowAt(*Rows, Auth + Word - Frame->CodeRange.Begin)
                    .Signing;
            ASSERT_EQ(After.State.has_value(), Unsigned);
            if (Unsigned)
              EXPECT_EQ(After.State->Kind,
                        dwarf_eh::AArch64RASigningKind::Unsigned);
            else
              EXPECT_EQ(After.Status, dwarf_eh::AArch64RAQueryStatus::Unknown);
            ++RejectedExitRows;
          }
          return;
        }
        if (Copy || ValidExits) {
          ASSERT_NO_FATAL_FAILURE(checkSpillRows(
              *Rows, Frame->CodeRange, Signs, HistoricalSigns, SpillSnapshots));
          HistoricalSigns.append(Signs);
        }
        if (Owner == SourceOwner &&
            (Copy || Flag == kJoinSpillClear || Flag == kJoinSpillArms)) {
          const auto StackOnly = llvm::find_if(*Rows, [](const auto &Row) {
            return Row.LiveSigningModifier &&
                   Row.LiveSigningModifier->CFASlot &&
                   Row.LiveSigningModifier->Register ==
                       aarch64_unwind::kRegisters;
          });
          ASSERT_NE(StackOnly, Rows->end());
          std::array<uint8_t, kJoinStackBytes> Stack{};
          ASSERT_TRUE(StackOnly->StackOffset);
          const auto Offset = *StackOnly->LiveSigningModifier->CFASlot -
                              *StackOnly->StackOffset;
          ASSERT_GE(Offset, 0);
          ASSERT_LE(size_t(Offset) + sizeof(va_t), Stack.size());
          const auto Range = Frame->CodeRange;
          EXPECT_FALSE(
              prepareDarwinArm64eSystemCaller(*StackOnly, Range, Range.End));
          EXPECT_FALSE(prepareDarwinArm64eSystemCaller(*StackOnly, Range,
                                                       Range.End, {}, Stack));
          for (va_t Sign : Signs) {
            const va_t Slid = Range.End + Sign - Range.Begin;
            writeLE<va_t>(Stack.data() + Offset, Slid);
            const auto Plan = prepareDarwinArm64eSystemCaller(
                *StackOnly, Range, Range.End, {}, Stack);
            ASSERT_TRUE(Plan);
            EXPECT_EQ(Plan->Frame.SigningPC, Slid);
            EXPECT_FALSE(prepareDarwinArm64eSystemCaller(
                *StackOnly, Range, Range.End, {},
                llvm::ArrayRef(Stack).take_front(Offset + sizeof(Slid) - 1)));
            ++StackPCs;
          }
        }
        for (auto PC : Signs) {
          const auto &Row =
              aarch64UnwindRowAt(*Rows, PC + Word - Frame->CodeRange.Begin)
                  .Signing;
          ASSERT_TRUE(Row.State);
          EXPECT_EQ(Row.State->SigningPC, PC);
          ++VerifiedRows;
        }
        const auto Range = Frame->CodeRange;
        llvm::SmallVector<va_t, 2> Selected;
        for (va_t Auth : Auths) {
          const auto &Before = aarch64UnwindRowAt(*Rows, Auth - Range.Begin);
          if (Split) {
            ASSERT_TRUE(Before.Signing.State);
            ASSERT_TRUE(Before.Signing.State->SigningPC);
            const auto Signer = *Before.Signing.State->SigningPC;
            Selected.push_back(Signer);
            const auto Bits =
                readLE<uint32_t>(Body->Bytes.data() + (Auth - Owner));
            const auto Distance =
                ((Bits >> kAArch64PAuthLRImmShift) & kAArch64PAuthLRImmMask) *
                kAArch64PAuthLRScale;
            EXPECT_EQ(Auth - Distance, Signer);
            if (Forward || ((Far || Limit) && Signer == Signs.front())) {
              EXPECT_TRUE(llvm::is_contained(
                  Branches,
                  std::pair(Signer + Word,
                            Auth + (Behavior == Returns ? Word : 2 * Word))));
              const auto Incoming = llvm::find_if(
                  Branches, [&](auto Edge) { return Edge.second == Auth; });
              ASSERT_NE(Incoming, Branches.end());
              const auto &Dispatch =
                  aarch64UnwindRowAt(*Rows, Incoming->first - Owner);
              ASSERT_TRUE(Dispatch.Signing.State);
              EXPECT_EQ(Dispatch.Signing.State->SigningPC, Signer);
              if (Behavior != Returns) {
                EXPECT_TRUE(llvm::is_contained(
                    Branches, std::pair(Auth + Word, Incoming->first + Word)));
                const auto &Resume =
                    aarch64UnwindRowAt(*Rows, Incoming->first + Word - Owner);
                ASSERT_TRUE(Resume.Signing.State);
                EXPECT_EQ(Resume.Signing.State->Kind,
                          dwarf_eh::AArch64RASigningKind::Unsigned);
              }
              ++VerifiedIslands;
            }
            const auto Plan =
                prepareDarwinArm64eSystemCaller(Before, Range, Range.End);
            ASSERT_TRUE(Plan);
            EXPECT_EQ(Plan->Frame.SigningPC,
                      Range.End + (Signer - Range.Begin));
            EXPECT_EQ(Plan->Frame.Signing, KeyB ? NDArm64eSignedIBWithCFAPC
                                                : NDArm64eSignedIAWithCFAPC);
          } else if (Signs.size() == 1) {
            ASSERT_TRUE(Before.Signing.State);
            EXPECT_EQ(Before.Signing.State->SigningPC, Signs.front());
          } else {
            EXPECT_EQ(Before.Signing.Status,
                      dwarf_eh::AArch64RAQueryStatus::Unknown);
            ASSERT_TRUE(Before.LiveSigningModifier);
            EXPECT_EQ(Before.LiveSigningModifier->SigningPCs, Signs);
            std::array<va_t, aarch64_unwind::kRegisters> GPRs{};
            const auto R = Before.LiveSigningModifier->Register;
            ASSERT_LT(R, GPRs.size());
            EXPECT_FALSE(
                prepareDarwinArm64eSystemCaller(Before, Range, Range.End));
            for (va_t Sign : Signs) {
              GPRs[R] = Range.End + (Sign - Range.Begin);
              auto Plan = prepareDarwinArm64eSystemCaller(Before, Range,
                                                          Range.End, GPRs);
              ASSERT_TRUE(Plan);
              EXPECT_EQ(Plan->Frame.SigningPC, GPRs[R]);
              EXPECT_EQ(Plan->Frame.Signing, KeyB ? NDArm64eSignedIBWithCFAPC
                                                  : NDArm64eSignedIAWithCFAPC);
              ++ResolvedPCs;
            }
          }
          if (Behavior != Returns) {
            const auto &After =
                aarch64UnwindRowAt(*Rows, Auth + Word - Frame->CodeRange.Begin)
                    .Signing;
            ASSERT_TRUE(After.State);
            EXPECT_EQ(After.State->Kind,
                      dwarf_eh::AArch64RASigningKind::Unsigned);
            ++VerifiedRows;
          }
        }
        if (Split) {
          llvm::sort(Selected);
          EXPECT_EQ(Selected, Signs);
        }
        if (Export) {
          if (SlotsAtEdges) {
            Calls += llvm::formatv(kLoopExitModelCall, ModelCases,
                                   int64_t(Original.front() - Owner),
                                   int64_t(Original.back() - Owner))
                         .str();
          } else if (Loop) {
            Calls +=
                llvm::formatv(kNestedModelCall, ModelCases,
                              int64_t(Original.front() - Owner),
                              int64_t(Original.back() - Owner),
                              unsigned(ThirdOnly), unsigned(Loop->SetsFlags))
                    .str();
            ++NestedModelBodies;
          } else if (ValidExits)
            Calls += llvm::formatv(kCrossModelCall, ModelCases,
                                   int64_t(Original.front() - Owner),
                                   int64_t(Original.back() - Owner), Carry)
                         .str();
          else
            Calls +=
                llvm::formatv(
                    kJoinModelCall, ModelCases,
                    int64_t(Original.front() - Owner),
                    int64_t(Original.back() - Owner),
                    unsigned(Behavior != Local),
                    unsigned(Behavior != Returns && Behavior != Local),
                    unsigned(Pressure), unsigned(Flag == kJoinPressurePrefix),
                    unsigned(DualExit))
                    .str();
          Bodies += llvm::formatv(kSigningModelPage, branch::A64PageBytes,
                                  Owner % branch::A64PageBytes)
                        .str();
          Bodies += llvm::formatv(kSigningModelLabel, ModelCases++).str();
          auto Bytes = Body->Bytes;
          while (!Bytes.empty()) {
            const auto Bits = readLE<uint32_t>(Bytes.data());
            size_t Run = Word;
            while (Run < Bytes.size() &&
                   readLE<uint32_t>(Bytes.data() + Run) == Bits)
              Run += Word;
            if (Run == Word)
              Bodies += llvm::formatv(kSigningModelWord, Bits).str();
            else
              Bodies += llvm::formatv(kSigningModelFill, Run / Word, Word, Bits)
                            .str();
            Bytes = Bytes.drop_front(Run);
          }
        }
      };
      if (Behavior != Refuse || Copy || ValidExits)
        ASSERT_NO_FATAL_FAILURE(Inspect());
      llvm::SmallVector<const char *, 3> Outputs{kPublished,
                                                 kRepublishedSigningImage};
      if (ValidExits)
        Outputs.push_back(kCrossDirectO2);
      for (const char *Name : Outputs) {
        SCOPED_TRACE(Name);
        if (Name == kCrossDirectO2) {
          Input = (Root / kOriginal).string();
          Owner = SourceOwner;
          Image = Reader->load(Input);
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        }
        auto Output = (Root / Name).string();
        std::filesystem::remove(Output);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.PatchMode = true;
        Options.NoOpt = Name == kPublished;
        Options.EmitDumpOutput = false;
        auto Lifted = Pipeline().run(*Image, Context, Options);
        if (!Lifted.Success && Behavior == Refuse) {
          EXPECT_FALSE(std::filesystem::exists(Output));
          ++Refused;
          continue;
        }
        ASSERT_TRUE(Lifted.Success) << Lifted.Error;
        MachOPatcher Patcher;
        Patcher.setImageContext(&*Image);
        const auto Patch =
            Patcher.patch(Input, Output, *Lifted.LlvmModule, Image->Arch);
        if (Behavior == Refuse) {
          EXPECT_FALSE(Patch.Success);
          EXPECT_FALSE(std::filesystem::exists(Output));
          ++Refused;
          continue;
        }
        ASSERT_TRUE(Patch.Success);
        const auto Installed =
            llvm::find_if(Patch.PatchedFunctions,
                          [&](const auto &F) { return F.OriginalVA == Owner; });
        ASSERT_NE(Installed, Patch.PatchedFunctions.end());
        Owner = Installed->OwnerVA;
        Image = Reader->load(Output);
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        Input = Output;
        ASSERT_NO_FATAL_FAILURE(Inspect());
        ++Published;
      }
    }
  if (Export) {
    std::filesystem::create_directories(Export);
    const auto Path = std::filesystem::path(Export) / kSigningModelFile;
    std::ofstream Out(Path);
    Out << kSigningModelBegin;
    if (LoopExits)
      Out << kLoopExitModelMacros;
    Out << Calls << kSigningModelEnd;
    if (LoopExits)
      Out << kLoopExitModelTable;
    Out << Bodies;
    Out.close();
    ASSERT_TRUE(Out);
    testing::Test::RecordProperty(kSigningModelPath, Path.string());
  }
  testing::Test::RecordProperty(kPublishedSigningUses, Published);
  testing::Test::RecordProperty(kSigningRows, VerifiedRows);
  testing::Test::RecordProperty(kSigningRefusals, Refused);
  testing::Test::RecordProperty(kJoinedSnapshotCases, ResolvedPCs);
  testing::Test::RecordProperty(kJoinVerifiedIslands, VerifiedIslands);
  testing::Test::RecordProperty(kJoinedStackCases, StackPCs);
  testing::Test::RecordProperty(kJoinedDualExits, SharedExits);
  testing::Test::RecordProperty(kRejectedExitRows, RejectedExitRows);
  testing::Test::RecordProperty(kSpillSnapshots, SpillSnapshots);
  testing::Test::RecordProperty(kCrossExitRows, CrossExitRows);
  testing::Test::RecordProperty(kCrossSlotSnapshots, CrossSlotSnapshots);
  testing::Test::RecordProperty(kNestedRows, NestedExitRows);
  testing::Test::RecordProperty(kNestedSnapshots, NestedBackedges);
  testing::Test::RecordProperty(kNestedExitSnapshots, NestedExitSnapshots);
  testing::Test::RecordProperty(kNestedBodies, NestedModelBodies);
  if (LoopExits) {
    testing::Test::RecordProperty(kLoopExitRows, LoopRows);
    testing::Test::RecordProperty(kLoopEdgeSnapshots, EdgeSnapshots);
    testing::Test::RecordProperty(kLoopTerminalSnapshots, TerminalSnapshots);
  }
  testing::Test::RecordProperty(kSigningModelCases, ModelCases);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

TEST(AArch64LiftedImage, JoinedSigningModifiersFollowEachIncomingPath) {
  checkJoinedSigningModifiers(SigningCases::Joins);
}

TEST(AArch64LiftedImage, LoopExitSigningModifiersFollowEachPath) {
  checkJoinedSigningModifiers(SigningCases::LoopExits);
}

TEST(AArch64LiftedImage, SigningByteTransfersReachEachExit) {
  checkJoinedSigningModifiers(SigningCases::ByteTransfers);
}

TEST(AArch64LiftedImage, ObservableSigningAddressesKeepBothIdentities) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kFrameSource).string();
  const auto Original = (Root / kOriginal).string();
  std::ofstream(Source) << kSigningAddressBody;
  const char *Export = std::getenv(kSigningModelExport);
  std::string Calls, Bodies;
  unsigned Published = 0, SignedRows = 0, ModelCases = 0, Refused = 0;
  constexpr auto Word = aarch64::kInsnSize;
  for (bool KeyB : {false, true})
    for (const char *Use : {static_cast<const char *>(nullptr),
                            kSigningAddressCopy,
                            kSigningAddressStore,
                            kSigningPairStore,
                            kSigningAddressBoth,
                            kSigningAddressReturn,
                            kSigningBeforeAuth,
                            kSigningPagePair,
                            kSigningForwardReturn,
                            kSigningForwardStore,
                            kBothIPLive,
                            kAllSigningScratchLive,
                            kLiveModifierCopy,
                            kLiveFallthrough,
                            kLivePage,
                            kSigningReturnAliases,
                            kOtherModifierEntry,
                            kLinearSigningSplit,
                            kLinearSigningSpill,
                            kLinearSigningLost}) {
      SCOPED_TRACE(Use ? Use : kOriginal);
      SCOPED_TRACE(KeyB);
      const bool Fallthrough = Use == kLiveFallthrough;
      const auto *Compiler = Fallthrough ? kCxxCompiler : kCompiler;
      llvm::SmallVector<llvm::StringRef> Args{Compiler, kTargetFlag, kTarget,
                                              kDylib};
      if (KeyB)
        Args.push_back(kSigningAddressKeyB);
      if (Use)
        Args.push_back(Use);
      const bool OtherEntry = Use == kOtherModifierEntry;
      const bool Linear = Use == kLinearSigningSplit ||
                          Use == kLinearSigningSpill ||
                          Use == kLinearSigningLost;
      const bool ForwardReturn =
          Use == kSigningForwardReturn || Use == kSigningReturnAliases;
      const bool IPPair = Use == kBothIPLive;
      const bool LiveCopy = Use == kLiveModifierCopy;
      const bool LivePage = Use == kLivePage;
      const bool AllLive =
          Use == kAllSigningScratchLive || LiveCopy || Fallthrough || LivePage;
      const bool Refusal = OtherEntry || Use == kLinearSigningLost;
      const bool ForwardStore =
          Use == kSigningForwardStore || IPPair || AllLive;
      const bool Forward = ForwardReturn || ForwardStore;
      const bool AuthReturn = Use == kSigningAddressReturn || ForwardReturn;
      const bool Before = Use == kSigningBeforeAuth;
      const bool Page = Use == kSigningPagePair || LivePage;
      if (Use == kSigningReturnAliases)
        Args.push_back(kSigningForwardReturn);
      if (OtherEntry)
        Args.push_back(kSigningAddressStore);
      if (Use == kSigningPagePair)
        Args.push_back(kSigningAddressBoth);
      if (AllLive && Use != kAllSigningScratchLive)
        Args.push_back(kAllSigningScratchLive);
      if (IPPair || AllLive)
        Args.push_back(kSigningForwardStore);
      Args.append({Source, kOutput, Original});
      ASSERT_EQ(llvm::sys::ExecuteAndWait(Compiler, Args), 0);
      auto Reader = Loader::create(BinaryFormat::MachO);
      auto Image = Reader->load(Original);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto *Public = Image->findSymbol(kSignalTickSymbol);
      ASSERT_NE(Public, nullptr);
      va_t Owner = Public->Addr;
      const bool Returns = Use == kSigningAddressCopy ||
                           Use == kSigningAddressBoth || AuthReturn || Before ||
                           Page || ForwardStore || Linear;
      const bool Stores =
          Use == kSigningAddressStore || Use == kSigningPairStore ||
          Use == kSigningAddressBoth || Before || Page || ForwardStore;
      const auto ExportBody = [&](const BinaryImage &Candidate, va_t Entry,
                                  va_t Observable) {
        if (!Export || Refusal)
          return;
        const auto *F = Candidate.ExceptionMetadata.findFunction(Entry);
        ASSERT_NE(F, nullptr);
        auto Body = machOLiftedSource(Candidate, Entry, F->CodeRange.End);
        ASSERT_TRUE(Body && !Body->ForwardTarget);
        Calls += llvm::formatv(
                     kSigningModelCall, ModelCases, int64_t(Observable - Entry),
                     unsigned(Returns), unsigned(Stores),
                     unsigned(AuthReturn || Before || ForwardStore || Linear),
                     unsigned(Before || ForwardStore), unsigned(AllLive),
                     unsigned(Fallthrough))
                     .str();
        if (Page || AllLive)
          Bodies += llvm::formatv(kSigningModelPage, branch::A64PageBytes,
                                  Entry % branch::A64PageBytes)
                        .str();
        Bodies += llvm::formatv(kSigningModelLabel, ModelCases++).str();
        for (size_t Offset = 0; Offset < Body->Bytes.size(); Offset += Word)
          Bodies += llvm::formatv(kSigningModelWord,
                                  readLE<uint32_t>(Body->Bytes.data() + Offset))
                        .str();
      };
      // The Apple-linked input determines the three instruction offsets; new
      // instructions and data references are checked against it on each lift.
      const auto *InputFrame = Image->ExceptionMetadata.findFunction(Owner);
      ASSERT_NE(InputFrame, nullptr);
      const auto InputBody =
          machOLiftedSource(*Image, Owner, InputFrame->CodeRange.End);
      ASSERT_TRUE(InputBody);
      Decoder SourceDecode;
      ASSERT_TRUE(SourceDecode.init(*Image));
      std::optional<size_t> SourceSign, SourceAddress, SourceAuth;
      for (size_t Offset = 0; Offset < InputBody->Bytes.size();
           Offset += Word) {
        DecodedInsn I{};
        ASSERT_EQ(SourceDecode.decodeOne(InputBody->Bytes.data() + Offset, Word,
                                         Owner + Offset, I),
                  int(Word));
        if (I.Id == (KeyB ? AARCH64_INS_PACIBSPPC : AARCH64_INS_PACIASPPC)) {
          ASSERT_FALSE(SourceSign);
          SourceSign = Offset;
        } else if (I.Id == AARCH64_INS_ADR || I.Id == AARCH64_INS_ADRP) {
          ASSERT_FALSE(SourceAddress);
          SourceAddress = Offset;
        } else if (I.Id ==
                       (KeyB ? AARCH64_INS_AUTIBSPPC : AARCH64_INS_AUTIASPPC) ||
                   I.Id ==
                       (KeyB ? AARCH64_INS_RETABSPPC : AARCH64_INS_RETAASPPC)) {
          ASSERT_FALSE(SourceAuth);
          SourceAuth = Offset;
        }
      }
      ASSERT_TRUE(SourceSign && SourceAddress && SourceAuth);
      const auto SignOffset = *SourceSign;
      ASSERT_NO_FATAL_FAILURE(ExportBody(*Image, Owner, Owner + SignOffset));
      std::string Input = Original;
      for (auto Name : {kPublished, kRepublishedSigningImage}) {
        SCOPED_TRACE(Name);
        const auto Output = (Root / Name).string();
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.PatchMode = true;
        Options.NoOpt = Name == kPublished;
        Options.EmitDumpOutput = false;
        auto Lifted = Pipeline().run(*Image, Context, Options);
        if (!Lifted.Success && Refusal) {
          EXPECT_FALSE(std::filesystem::exists(Output));
          ++Refused;
          break;
        }
        ASSERT_TRUE(Lifted.Success) << Lifted.Error;
        MachOPatcher Patcher;
        Patcher.setImageContext(&*Image);
        const auto Patch =
            Patcher.patch(Input, Output, *Lifted.LlvmModule, Image->Arch);
        if (Refusal) {
          EXPECT_FALSE(Patch.Success);
          EXPECT_FALSE(std::filesystem::exists(Output));
          ++Refused;
          break;
        }
        ASSERT_TRUE(Patch.Success) << Input;
        const auto It =
            llvm::find_if(Patch.PatchedFunctions,
                          [&](const auto &F) { return F.OriginalVA == Owner; });
        ASSERT_NE(It, Patch.PatchedFunctions.end());
        Owner = It->OwnerVA;
        Input = Output;
        Image = Reader->load(Input);
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        Public = Image->findSymbol(kSignalTickSymbol);
        ASSERT_NE(Public, nullptr);
        const va_t Sign = Owner + SignOffset +
                          (AllLive   ? 3 * Word
                           : Forward ? Word
                                     : 0);
        const va_t OriginalSign = Public->Addr + SignOffset;
        ASSERT_NE(OriginalSign, Sign);
        const va_t AddressPC = Owner + *SourceAddress;
        const va_t AuthPC = Owner + *SourceAuth + (Forward ? Word : 0);
        if (LivePage)
          EXPECT_FALSE(aarch64::encodePCRelativeAddress(
              aarch64::AddressInstruction::ADR, 0, AddressPC, OriginalSign));
        const auto *SignedWord = Image->readVA(Sign, Word);
        const auto *AddressBytes =
            Image->readVA(AddressPC, AuthPC - AddressPC + Word);
        ASSERT_NE(SignedWord, nullptr);
        ASSERT_NE(AddressBytes, nullptr);
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        DecodedInsn I{};
        ASSERT_EQ(Decode.decodeOne(SignedWord, Word, Sign, I), int(Word));
        ASSERT_EQ(I.Id, KeyB ? AARCH64_INS_PACIBSPPC : AARCH64_INS_PACIASPPC);
        const auto AddressWord = readLE<uint32_t>(AddressBytes);
        auto Address =
            aarch64::isPointerLiteralLoad(AddressWord)
                ? machORebasedLiteralAddress(*Image, AddressWord, AddressPC)
                : aarch64::decodePCRelativeAddress(AddressWord, AddressPC);
        if (Page) {
          ASSERT_TRUE(Address);
          ASSERT_EQ(Decode.decodeOne(AddressBytes, Word, AddressPC, I),
                    int(Word));
          ASSERT_EQ(I.Id, AARCH64_INS_ADRP);
          ASSERT_EQ(
              Decode.decodeOne(AddressBytes + Word, Word, AddressPC + Word, I),
              int(Word));
          ASSERT_EQ(I.Id, AARCH64_INS_ADD);
          const auto &Add = I.Raw->detail->aarch64;
          ASSERT_EQ(Add.op_count, 3u);
          EXPECT_EQ(Add.operands[0].reg, AARCH64_REG_X15);
          EXPECT_EQ(Add.operands[1].reg, AARCH64_REG_X15);
          ASSERT_EQ(Add.operands[2].type, AARCH64_OP_IMM);
          *Address += Add.operands[2].imm;
        }
        EXPECT_EQ(Address, Use ? OriginalSign : Sign);
        const auto *AuthWord = AddressBytes + (AuthPC - AddressPC);
        ASSERT_EQ(Decode.decodeOne(AuthWord, Word, AuthPC, I), int(Word));
        ASSERT_EQ(I.Id,
                  AuthReturn
                      ? (KeyB ? AARCH64_INS_RETABSPPC : AARCH64_INS_RETAASPPC)
                      : (KeyB ? AARCH64_INS_AUTIBSPPC : AARCH64_INS_AUTIASPPC));
        const auto &D = I.Raw->detail->aarch64;
        ASSERT_EQ(D.op_count, 1u);
        if (Forward) {
          ASSERT_EQ(D.operands[0].type, AARCH64_OP_REG);
          const auto Scratch = LiveCopy       ? AARCH64_REG_X0
                               : AllLive      ? AARCH64_REG_X15
                               : IPPair       ? AARCH64_REG_X10
                               : ForwardStore ? AARCH64_REG_X17
                                              : AARCH64_REG_X16;
          EXPECT_EQ(D.operands[0].reg, Scratch);
          ASSERT_EQ(Decode.decodeOne(AuthWord - Word, Word, AuthPC - Word, I),
                    int(Word));
          ASSERT_EQ(I.Id, AARCH64_INS_ADR);
          EXPECT_EQ(I.Raw->detail->aarch64.operands[0].reg, Scratch);
          EXPECT_EQ(va_t(I.Raw->detail->aarch64.operands[1].imm), Sign);
        } else if (Use) {
          ASSERT_EQ(D.operands[0].type, AARCH64_OP_IMM);
          const auto Distance =
              ((readLE<uint32_t>(AuthWord) >> kAArch64PAuthLRImmShift) &
               kAArch64PAuthLRImmMask) *
              kAArch64PAuthLRScale;
          EXPECT_EQ(AuthPC - Distance, Sign);
        } else {
          ASSERT_EQ(D.operands[0].type, AARCH64_OP_REG);
          EXPECT_EQ(D.operands[0].reg, AARCH64_REG_X15);
        }
        const auto *Frame = Image->ExceptionMetadata.findFunction(Sign);
        ASSERT_NE(Frame, nullptr);
        if (IPPair || AllLive) {
          ASSERT_TRUE(Frame->Dwarf);
          EXPECT_TRUE(
              llvm::any_of(Frame->Dwarf->Instructions, [&](const auto &CFI) {
                return CFI.Kind == CFIOpKind::SameValue &&
                       CFI.Register == kSigningFrameSameValueRegister &&
                       CFI.CodeOffset == AuthPC - Word - Owner;
              }));
        }
        if (AllLive) {
          EXPECT_TRUE(
              llvm::any_of(Frame->Dwarf->Instructions, [&](const auto &CFI) {
                return CFI.Kind == CFIOpKind::Restore &&
                       CFI.Register == kSigningFrameSameValueRegister &&
                       CFI.CodeOffset == AuthPC + Word - Owner;
              }));
          const auto *Restore = Image->readVA(AuthPC + Word, 2 * Word);
          ASSERT_NE(Restore, nullptr);
          auto Base = aarch64::decodePCRelativeAddress(
              readLE<uint32_t>(Restore), AuthPC + Word);
          ASSERT_TRUE(Base);
          ASSERT_EQ(
              Decode.decodeOne(Restore + Word, Word, AuthPC + 2 * Word, I),
              int(Word));
          ASSERT_EQ(I.Id, AARCH64_INS_ADD);
          const auto &Add = I.Raw->detail->aarch64;
          const auto Reg = LiveCopy ? AARCH64_REG_X0 : AARCH64_REG_X15;
          ASSERT_EQ(Add.operands[0].reg, Reg);
          ASSERT_EQ(Add.operands[1].reg, Reg);
          EXPECT_EQ(*Base + Add.operands[2].imm, OriginalSign);
        }
        if (Fallthrough) {
          ASSERT_TRUE(Frame->Itanium);
          const auto &Sites = Frame->Itanium->CallSites;
          ASSERT_EQ(Sites.size(), 2u);
          EXPECT_EQ(Sites[0].GuardedRange.End, AuthPC + Word);
          EXPECT_EQ(Sites[1].GuardedRange.Begin, AuthPC + Word);
          EXPECT_EQ(Sites[0].LandingPadVA, AuthPC + 3 * Word);
          EXPECT_GT(Sites[1].LandingPadVA, Sites[0].LandingPadVA);
        }
        auto Rows = recoverDarwinAArch64Unwind(*Image, *Frame);
        ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
        const auto &Signed =
            aarch64UnwindRowAt(*Rows, AuthPC - Frame->CodeRange.Begin).Signing;
        ASSERT_TRUE(Signed.State);
        EXPECT_EQ(Signed.State->Key,
                  KeyB ? dwarf_eh::AArch64RAKey::B : dwarf_eh::AArch64RAKey::A);
        EXPECT_EQ(Signed.State->Recipe,
                  dwarf_eh::AArch64RARecipe::NonHintPAuthLR);
        EXPECT_EQ(Signed.State->SigningPC, Sign);
        ++SignedRows;
        if (!AuthReturn) {
          const auto &After =
              aarch64UnwindRowAt(*Rows, AuthPC + Word - Frame->CodeRange.Begin)
                  .Signing;
          ASSERT_TRUE(After.State);
          EXPECT_EQ(After.State->Kind,
                    dwarf_eh::AArch64RASigningKind::Unsigned);
          ++SignedRows;
        }
        ASSERT_NO_FATAL_FAILURE(ExportBody(*Image, Owner, OriginalSign));
        ++Published;
      }
      for (const auto Name : {kPublished, kRepublishedSigningImage})
        std::filesystem::remove(Root / Name);
    }
  if (Export) {
    std::filesystem::create_directories(Export);
    const auto Path = std::filesystem::path(Export) / kSigningModelFile;
    std::ofstream Assembly(Path);
    Assembly << kSigningModelBegin << Calls << kSigningModelEnd << Bodies;
    Assembly.close();
    ASSERT_TRUE(Assembly);
    RecordProperty(kSigningModelPath, Path.string());
  }
  RecordProperty(kSigningModelCases, ModelCases);
  RecordProperty(kPublishedSigningUses, Published);
  RecordProperty(kSigningRows, SignedRows);
  RecordProperty(kSigningRefusals, Refused);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

enum class LanguageFrame {
  Call,
  IndexedNonCall,
  CompactNonCall,
  FramelessNonCall,
  LiveLRNonCall,
  LiveLRCatch,
  CompactLiveLR,
  CompactLiveLRCatch,
  ExplicitLPStart,
  TypedExplicitLPStart,
  BackwardLandingPad,
  EntryLandingPad
};

#if defined(__APPLE__) && defined(__aarch64__)
// Inspect the installed instruction stream as well as its unwind row. A
// register authentication and a return each have to use the relocated signer.
static void checkExplicitSigningAddress(const BinaryImage &Image, va_t Owner,
                                        bool KeyB, bool Return) {
  const auto *Frame = Image.ExceptionMetadata.findFunction(Owner);
  ASSERT_NE(Frame, nullptr);
  const va_t Sign = Owner + (Return ? 0 : kSignalSigningOffset);
  constexpr auto Word = NDArm64eInstructionAlignment;
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Image));
  DecodedInsn I{};
  const auto Read = [&](va_t PC) {
    const auto *Bytes = Image.readVA(PC, Word);
    return Bytes && Decode.decodeOne(Bytes, Word, PC, I) == Word && I.Raw &&
           I.Raw->detail;
  };
  ASSERT_TRUE(Read(Sign));
  ASSERT_EQ(I.Id, KeyB ? AARCH64_INS_PACIBSPPC : AARCH64_INS_PACIASPPC);
  const unsigned Consumer =
      Return ? (KeyB ? AARCH64_INS_RETABSPPC : AARCH64_INS_RETAASPPC)
             : (KeyB ? AARCH64_INS_AUTIBSPPC : AARCH64_INS_AUTIASPPC);
  ASSERT_TRUE(Return || (Frame->Itanium && !Frame->Itanium->CallSites.empty()));
  const auto Begin =
      Return ? Sign + Word : Frame->Itanium->CallSites.front().LandingPadVA;
  const auto End = Return ? Begin + 2 * Word : Frame->CodeRange.End;
  unsigned Matches = 0;
  for (auto PC = Begin + Word; PC < End; PC += Word) {
    ASSERT_TRUE(Read(PC));
    if (I.Id != Consumer)
      continue;
    const auto &D = I.Raw->detail->aarch64;
    ASSERT_EQ(D.op_count, 1u);
    ASSERT_EQ(D.operands[0].type, AARCH64_OP_REG);
    const auto Modifier = D.operands[0].reg;
    ASSERT_TRUE(Read(PC - Word));
    ASSERT_EQ(I.Id, AARCH64_INS_ADR);
    const auto &Address = I.Raw->detail->aarch64;
    ASSERT_EQ(Address.op_count, 2u);
    EXPECT_EQ(Address.operands[0].reg, Modifier);
    EXPECT_EQ(Address.operands[1].type, AARCH64_OP_IMM);
    EXPECT_EQ(va_t(Address.operands[1].imm), Sign);
    ++Matches;
  }
  EXPECT_EQ(Matches, 1u);
}

struct PersonalityObservations {
  unsigned Images = 0;
  unsigned Samples = 0;
  unsigned PhasePairs = 0;
};

static void checkDarwinPersonality(const std::filesystem::path &Root,
                                   const std::string &Path,
                                   const ExceptionFunction &Frame, va_t Export,
                                   va_t Interrupted, bool ObjectiveC,
                                   bool LocalCatch,
                                   PersonalityObservations &Total) {
  ASSERT_TRUE(Frame.Itanium);
  const auto &Table = *Frame.Itanium;
  ASSERT_EQ(Table.CallSites.size(), kPersonalityCallSites);
  const auto &Guard = Table.CallSites.front();
  const auto &Resume = Table.CallSites.back();
  ASSERT_NE(Guard.LandingPadVA, 0u);
  ASSERT_EQ(Resume.LandingPadVA, 0u);
  ASSERT_TRUE(Guard.GuardedRange.contains(Interrupted));
  const auto Owner = Frame.CodeRange.Begin;
  const auto Observer = (Root / kPersonalityDriver).string();
  const auto Request = (Root / kPersonalityInput).string();
  const auto Report = (Root / kPersonalityResult).string();
  std::ofstream Plan(Request);
  Plan << ObjectiveC << ' ' << LocalCatch << ' ' << Owner - Export << ' '
       << int64_t(Table.LSDAVA) - int64_t(Owner) << ' '
       << Guard.GuardedRange.Begin - Owner << ' '
       << Guard.GuardedRange.End - Owner << ' ' << Guard.LandingPadVA - Owner
       << ' ' << Resume.GuardedRange.Begin - Owner;
  Plan.close();
  ASSERT_TRUE(Plan);
  ASSERT_EQ(llvm::sys::ExecuteAndWait(Observer,
                                      {Observer, Path, Request, Report},
                                      std::nullopt, {}, kSignalDeliverySeconds),
            0);
  unsigned Samples = 0, Pairs = 0;
  std::ifstream Observed(Report);
  ASSERT_TRUE(Observed >> Samples >> Pairs);
  ASSERT_EQ(Samples, 1u + unsigned(ObjectiveC));
  ASSERT_EQ(Pairs, Samples * (kPersonalityCallSites +
                              unsigned(Guard.GuardedRange.size() >
                                       NDArm64eInstructionAlignment)));
  ASSERT_TRUE(std::filesystem::remove(Report));
  ++Total.Images;
  Total.Samples += Samples;
  Total.PhasePairs += Pairs;
}
#endif

static void verifySignalLanguageCleanup(
    bool ObjectiveC, LanguageFrame Kind = LanguageFrame::Call,
    bool Lifted = false,
    NDDarwinArm64eSigning Signing = NDArm64eSignedIBWithCFA) {
#if defined(__APPLE__) && defined(__aarch64__)
  const bool ExplicitPC = Signing == NDArm64eSignedIAWithCFAPC ||
                          Signing == NDArm64eSignedIBWithCFAPC;
  const bool PACM = Signing == NDArm64eSignedIAWithCFAPACM ||
                    Signing == NDArm64eSignedIBWithCFAPACM;
  const bool PCSigning = ExplicitPC || PACM;
  const bool NonCall = Kind != LanguageFrame::Call;
  const bool EntryPad = Kind == LanguageFrame::EntryLandingPad;
  const bool BackwardPad = Kind == LanguageFrame::BackwardLandingPad;
  const bool Explicit = Kind == LanguageFrame::ExplicitLPStart ||
                        Kind == LanguageFrame::TypedExplicitLPStart ||
                        BackwardPad || EntryPad;
  const bool Typed = Kind == LanguageFrame::TypedExplicitLPStart;
  const bool CompactLiveLR = Kind == LanguageFrame::CompactLiveLR ||
                             Kind == LanguageFrame::CompactLiveLRCatch;
  const bool LocalCatch = Kind == LanguageFrame::LiveLRCatch ||
                          Kind == LanguageFrame::CompactLiveLRCatch;
  const bool LiveLR =
      Kind == LanguageFrame::LiveLRNonCall || LocalCatch || CompactLiveLR;
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / (NonCall      ? kSignalNonCallSource
                               : ObjectiveC ? kSignalObjCSource
                                            : kSignalScopeSource))
                          .string();
  const auto DriverSource =
      (Root / (ObjectiveC ? kSignalObjCDriver : kSignalScopeDriverFile))
          .string();
  const auto Driver = (Root / kDriver).string();
  const auto Input = (Root / kOriginal).string();
  const auto Object = (Root / kObject).string();
  const auto Output = (Root / kPublished).string();
  const auto Rules = (Root / kOriginalRules).string();
  std::ofstream(Source) << (NonCall      ? kSignalNonCallBody
                            : ObjectiveC ? kSignalObjCBody
                                         : kSignalScopeBody);
  if (EntryPad) {
    ASSERT_NO_FATAL_FAILURE(
        test::buildDarwinFixtureDriver(Driver, kEntryPadCaller));
  } else {
    std::ofstream(DriverSource) << kSignalScopeDriver;
    const auto *Override = std::getenv(kHeaderRoot);
    const auto Include =
        Override
            ? std::string(Override)
            : (std::filesystem::path(__FILE__).parent_path() / kSourceIncludes)
                  .lexically_normal()
                  .string();
    llvm::SmallVector<llvm::StringRef> DriverArgs{
        kCxxCompiler, kTargetFlag, kTarget,      kCXXStandard,   kOptimize,
        kIncludeFlag, Include,     kAllWarnings, kExtraWarnings, kErrorWarnings,
        DriverSource, kOutput,     Driver};
    if (ObjectiveC)
      DriverArgs.append({kObjCExceptions, kObjCFramework, kFoundation});
    if (NonCall)
      DriverArgs.push_back(kSignalNonCallDriver);
    if (LocalCatch)
      DriverArgs.push_back(kSignalLocalCatch);
    ASSERT_EQ(llvm::sys::ExecuteAndWait(kCxxCompiler, DriverArgs), 0);
  }
  auto Reader = Loader::create(BinaryFormat::MachO);
  if (LiveLR) {
    auto DriverImage = Reader->load(Driver);
    ASSERT_TRUE(bool(DriverImage)) << llvm::toString(DriverImage.takeError());
    const auto *Bridge = DriverImage->findSymbol(kSignalLiveLRBridge);
    ASSERT_NE(Bridge, nullptr);
    const auto *Frame =
        DriverImage->ExceptionMetadata.findFunction(Bridge->Addr);
    ASSERT_TRUE(Frame && Frame->Dwarf);
    const auto *CIE =
        DriverImage->ExceptionMetadata.findCIE(Frame->Dwarf->CIESectionOffset);
    ASSERT_NE(CIE, nullptr);
    EXPECT_EQ(CIE->ReturnAddressRegister, NDArm64eVirtualReturnRegister);
    for (unsigned Reg : {unsigned(NDArm64eVirtualReturnRegister), kDwarfLR,
                         unsigned(NDArm64eCallerLRRegister)}) {
      EXPECT_TRUE(llvm::any_of(Frame->Dwarf->Instructions, [&](const auto &I) {
        return I.Kind == CFIOpKind::Offset && I.Register == Reg &&
               I.Offset == -int(NDArm64eLiveLRBridgeBytes) +
                               (Reg == NDArm64eVirtualReturnRegister
                                    ? 0
                                    : int(sizeof(uintptr_t)) *
                                          (Reg == kDwarfLR ? 1 : 2));
      }));
    }
    const auto *Resume = DriverImage->findSymbol(kSignalLiveLRResume);
    ASSERT_NE(Resume, nullptr);
    const auto *ResumeFrame =
        DriverImage->ExceptionMetadata.findFunction(Resume->Addr);
    ASSERT_TRUE(ResumeFrame && ResumeFrame->Dwarf);
    const auto *ResumeCIE = DriverImage->ExceptionMetadata.findCIE(
        ResumeFrame->Dwarf->CIESectionOffset);
    ASSERT_NE(ResumeCIE, nullptr);
    EXPECT_EQ(ResumeCIE->ReturnAddressRegister, NDArm64eResumeReturnRegister);
    EXPECT_TRUE(
        llvm::any_of(ResumeFrame->Dwarf->Instructions, [](const auto &I) {
          return I.Kind == CFIOpKind::DefCFA &&
                 I.Register == NDArm64eInterruptedSPRegister && I.Offset == 0;
        }));
    EXPECT_TRUE(
        llvm::any_of(ResumeFrame->Dwarf->Instructions, [](const auto &I) {
          return I.Kind == CFIOpKind::Register && I.Register == kDwarfLR &&
                 I.Register2 == NDArm64eSystemLRRegister;
        }));
  }
  unsigned Delivered = 0, StructuralImages = 0, RegisterImages = 0;
  PersonalityObservations Observations;
  bool Execute = std::getenv(kExecute);
  const bool ObservePersonality =
      ExplicitPC && (Execute || std::getenv(kPersonalityNative));
  const auto Observer = (Root / kPersonalityDriver).string();
  if (ObservePersonality)
    ASSERT_NO_FATAL_FAILURE(test::buildDarwinFixtureDriver(
        Observer, kPersonalityBody,
        {kLanguageFlag, kPersonalityLanguage, kObjCFramework, kFoundation}));
  if (Execute && ExplicitPC) {
    const int Probe =
        llvm::sys::ExecuteAndWait(Driver, {Driver, kSignalExplicitProbe},
                                  std::nullopt, {}, kSignalDeliverySeconds);
    ASSERT_TRUE(Probe == 0 || Probe == kUnavailableCode);
    Execute = Probe == 0;
  }
  llvm::SmallVector<std::pair<const char *, bool>, 3> Profiles{
      {kNoOptimize, false}, {kOptimize, false}};
  if (ExplicitPC)
    Profiles.emplace_back(kOptimize, true);
  for (const auto &[Opt, RegisterModifier] : Profiles) {
    SCOPED_TRACE(Opt);
    SCOPED_TRACE(RegisterModifier);
    const auto Compile = [&](llvm::ArrayRef<llvm::StringRef> Args) {
      const auto *Compiler = ObjectiveC ? kCompiler : kCxxCompiler;
      llvm::SmallVector<llvm::StringRef> Command{Compiler, kTargetFlag, kTarget,
                                                 kFramePointer, Opt};
      if (!NonCall)
        Command.push_back(ObjectiveC ? kObjCExceptions : kCXXStandard);
      Command.append(Args.begin(), Args.end());
      if (NonCall && ObjectiveC)
        Command.push_back(kSignalObjCPersonality);
      if (Kind == LanguageFrame::CompactNonCall || Explicit)
        Command.push_back(kSignalCompactFrame);
      if (Explicit)
        Command.push_back(kSignalExplicitLPStart);
      if (BackwardPad)
        Command.push_back(kSignalBackwardLandingPad);
      if (Typed)
        Command.push_back(kSignalTypedLSDA);
      if (EntryPad)
        Command.push_back(kSignalEntryPad);
      if (Kind == LanguageFrame::FramelessNonCall)
        Command.push_back(kSignalFramelessFrame);
      if (LiveLR)
        Command.push_back(kSignalLiveLR);
      if (CompactLiveLR)
        Command.push_back(kSignalCompactLiveLR);
      if (Signing == NDArm64eUnsigned)
        Command.push_back(kSignalUnsignedLR);
      if (Signing == NDArm64eSignedIAWithCFA ||
          Signing == NDArm64eSignedIAWithCFAPC ||
          Signing == NDArm64eSignedIAWithCFAPACM)
        Command.push_back(kSignalIALR);
      if (PACM)
        Command.push_back(kSignalPACMLR);
      if (ExplicitPC)
        Command.push_back(kSignalExplicitLR);
      if (RegisterModifier)
        Command.push_back(kRegisterSigningFlag);
      if (LocalCatch)
        Command.push_back(kSignalLocalCatch);
      if (ObjectiveC && llvm::is_contained(Args, kDylib))
        Command.append({kObjCFramework, kFoundation});
      return llvm::sys::ExecuteAndWait(Compiler, Command);
    };
    ASSERT_EQ(Compile({kDylib, Source, kOutput, Input}), 0);
    if (!Lifted)
      ASSERT_EQ(Compile({kCompile, kResumeChanged, Source, kOutput, Object}),
                0);
    auto Original = Reader->load(Input);
    ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
    const auto *Scope = Original->findSymbol(kSignalScopeSymbol);
    const auto *Tick = Original->findSymbol(kSignalTickSymbol);
    ASSERT_TRUE(Scope && Tick);
    const auto *SourceFrame =
        Original->ExceptionMetadata.findFunction(Scope->Addr);
    ASSERT_TRUE(SourceFrame && SourceFrame->Itanium);
    if (CompactLiveLR) {
      ASSERT_TRUE(SourceFrame->Compact);
      EXPECT_EQ(SourceFrame->Compact->Kind,
                CompactUnwindKind::FramelessImmediate);
      ASSERT_FALSE(SourceFrame->Dwarf);
    }
    if (Kind == LanguageFrame::CompactNonCall || Explicit) {
      ASSERT_TRUE(SourceFrame->Compact);
      ASSERT_EQ(SourceFrame->Compact->Kind, CompactUnwindKind::FramePointer);
      ASSERT_FALSE(SourceFrame->Dwarf);
    }
    if (Explicit)
      ASSERT_NE(SourceFrame->Itanium->LandingPadBase,
                SourceFrame->CodeRange.Begin);
    if (EntryPad) {
      ASSERT_TRUE(
          llvm::any_of(SourceFrame->Itanium->CallSites, [&](const auto &Site) {
            return Site.LandingPadVA == Scope->Addr;
          }));
    }
    if (BackwardPad) {
      const auto &Table = *SourceFrame->Itanium;
      ASSERT_EQ(SourceFrame->ParseStatus, ExceptionParseStatus::Complete);
      ASSERT_EQ(Table.CallSiteEncoding, dweh::Sdata4);
      ASSERT_FALSE(Table.CallSites.empty());
      const auto &Site = Table.CallSites.front();
      ASSERT_LT(Site.LandingPadVA, Table.LandingPadBase);
      EXPECT_EQ(Site.NativeLandingPad,
                Site.LandingPadVA - Table.LandingPadBase);
    }
    if (Kind == LanguageFrame::FramelessNonCall) {
      ASSERT_TRUE(SourceFrame->Dwarf);
      EXPECT_TRUE(
          llvm::none_of(SourceFrame->Dwarf->Instructions, [](const auto &Row) {
            return Row.Kind == CFIOpKind::DefCFARegister &&
                   Row.Register == aarch64_unwind::kFP;
          }));
    }
    if (Typed) {
      ASSERT_EQ(SourceFrame->Itanium->TypeTable.size(), kSignalTypeCount);
      ASSERT_EQ(SourceFrame->Itanium->Actions.size(), kSignalActionCount);
      ASSERT_EQ(SourceFrame->Itanium->ExceptionSpecs.size(), 1u);
      EXPECT_EQ(SourceFrame->Itanium->ExceptionSpecs.front().TypeIndices,
                std::vector<uint64_t>({kSignalSpecType}));
    }
    llvm::SmallVector<SourcePatchMapping> Maps{
        {kSignalScopeMapping, Scope->Addr}, {kSignalTickMapping, Tick->Addr}};
    if (CompactLiveLR && LocalCatch) {
      const auto *Catch = Original->findSymbol(kSignalCatchSymbol);
      ASSERT_NE(Catch, nullptr);
      Maps.push_back({kSignalCatchMapping, Catch->Addr});
    }
    llvm::Expected<PatchResult> Patch = [&]() -> llvm::Expected<PatchResult> {
      if (!Lifted) {
        auto Bytes = llvm::MemoryBuffer::getFile(Object);
        if (!Bytes)
          return llvm::errorCodeToError(Bytes.getError());
        return installMachOObjectPatch((*Bytes)->getBuffer(), *Original, Maps,
                                       {}, Output, {});
      }
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.PatchMode = true;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Original, Context, Options);
      if (!Result.Success)
        return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                       Result.Error);
      MachOPatcher Patcher;
      Patcher.setImageContext(&*Original);
      auto Changed = llvm::CloneModule(*Result.LlvmModule);
      bool Corrupted = false;
      if (Explicit) {
        for (auto &Function : *Changed)
          for (auto &Block : Function)
            for (auto &Instruction : Block) {
              auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction);
              auto *Assembly = Call ? llvm::dyn_cast<llvm::InlineAsm>(
                                          Call->getCalledOperand())
                                    : nullptr;
              if (!Assembly)
                continue;
              auto Text = Assembly->getAsmString().str();
              const auto Marker =
                  llvm::StringRef(EntryPad ? kSignalGeneratedExplicitLSDA
                                           : kSignalGeneratedLSDA);
              const auto Offset = Text.find(Marker.str());
              if (Offset == std::string::npos)
                continue;
              Text.replace(Offset, Marker.size(), kSignalInvalidLSDA);
              Call->setCalledOperand(llvm::InlineAsm::get(
                  Assembly->getFunctionType(), Text,
                  Assembly->getConstraintString(), Assembly->hasSideEffects(),
                  Assembly->isAlignStack(), Assembly->getDialect(),
                  Assembly->canThrow()));
              Corrupted = true;
            }
      } else if (auto *Table = Changed->getNamedGlobal(
                     makeNdDataSymbol(SourceFrame->Itanium->LSDAVA))) {
        Table->replaceAllUsesWith(
            llvm::ConstantPointerNull::get(llvm::PointerType::get(Context, 0)));
        Corrupted = true;
      }
      EXPECT_TRUE(Corrupted);
      const auto Rejected = (Root / kRejectedLanguageImage).string();
      EXPECT_FALSE(
          Patcher.patch(Input, Rejected, *Changed, Original->Arch).Success);
      EXPECT_FALSE(std::filesystem::exists(Rejected));
      auto Installed =
          Patcher.patch(Input, Output, *Result.LlvmModule, Original->Arch);
      return Installed;
    }();
    ASSERT_TRUE(bool(Patch)) << llvm::toString(Patch.takeError());
    ASSERT_TRUE(Patch->Success);
    auto Published = Reader->load(Output);
    ASSERT_TRUE(bool(Published)) << llvm::toString(Published.takeError());
    if (Lifted && Explicit) {
      const auto *Rebuilt = Published->ExceptionMetadata.findFunction(
          Patch->PatchedFunctions.front().OwnerVA);
      ASSERT_TRUE(Rebuilt && Rebuilt->Itanium);
      EXPECT_EQ(Rebuilt->Itanium->LandingPadBase,
                Rebuilt->CodeRange.Begin -
                    (EntryPad ? NDArm64eInstructionAlignment : 0));
      EXPECT_NE(Rebuilt->Itanium->LSDAVA, SourceFrame->Itanium->LSDAVA);
      ASSERT_EQ(Rebuilt->Itanium->CallSites.size(),
                SourceFrame->Itanium->CallSites.size());
      for (size_t I = 0; I < Rebuilt->Itanium->CallSites.size(); ++I) {
        const auto &Before = SourceFrame->Itanium->CallSites[I];
        const auto &After = Rebuilt->Itanium->CallSites[I];
        EXPECT_EQ(Before.GuardedRange.Begin - SourceFrame->CodeRange.Begin,
                  After.GuardedRange.Begin - Rebuilt->CodeRange.Begin);
        EXPECT_EQ(Before.GuardedRange.size(), After.GuardedRange.size());
        if (Before.LandingPadVA)
          EXPECT_EQ(Before.LandingPadVA - SourceFrame->CodeRange.Begin,
                    After.LandingPadVA - Rebuilt->CodeRange.Begin);
        else
          EXPECT_EQ(After.LandingPadVA, 0u);
      }
    }
    if (EntryPad) {
      if (Execute) {
        for (const auto &Path : {Input, Output}) {
          SCOPED_TRACE(Path);
          auto Verified = macho_signing::verifyStrict(Path);
          ASSERT_FALSE(bool(Verified)) << llvm::toString(std::move(Verified));
          ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver, {Driver, Path}), 0);
          ++Delivered;
        }
      }
      ASSERT_TRUE(std::filesystem::remove(Output));
      continue;
    }
    for (bool Installed : {false, true}) {
      const auto &Image = Installed ? *Published : *Original;
      if (RegisterModifier) {
        const bool KeyB = Signing == NDArm64eSignedIBWithCFAPC;
        ASSERT_NO_FATAL_FAILURE(checkExplicitSigningAddress(
            Image, Installed ? Patch->PatchedFunctions[0].OwnerVA : Scope->Addr,
            KeyB, false));
        ASSERT_NO_FATAL_FAILURE(checkExplicitSigningAddress(
            Image, Installed ? Patch->PatchedFunctions[1].OwnerVA : Tick->Addr,
            KeyB, true));
      }
      enum class InterruptedSite { Leaf, Call, Prefix, NonCall };
      llvm::SmallVector<InterruptedSite> Modes{InterruptedSite::Leaf,
                                               InterruptedSite::Call,
                                               InterruptedSite::Prefix};
      if (NonCall)
        Modes = {InterruptedSite::NonCall};
      Decoder Decode;
      ASSERT_TRUE(Decode.init(Image));
      for (auto Mode : Modes) {
        const bool Protected = Mode != InterruptedSite::Leaf;
        SCOPED_TRACE(static_cast<unsigned>(Mode));
        SCOPED_TRACE(Installed);
        SCOPED_TRACE(Protected);
        const auto &Map = Maps[Protected ? 0 : 1];
        const auto *Public = Image.findSymbol(Protected ? kSignalScopeSymbol
                                                        : kSignalTickSymbol);
        ASSERT_NE(Public, nullptr);
        const auto Owner =
            Installed ? Patch->PatchedFunctions[Protected ? 0 : 1].OwnerVA
                      : Map.OriginalVA;
        const auto *Frame = Image.ExceptionMetadata.findFunction(Owner);
        ASSERT_NE(Frame, nullptr);
        auto Rows = recoverDarwinAArch64Unwind(Image, *Frame);
        ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
        std::optional<NDDarwinArm64eExceptionSite> Site;
        std::optional<AArch64SystemCallerPlan> Plan;
        for (auto PC = Owner; PC < Frame->CodeRange.End;
             PC += NDArm64eInstructionAlignment) {
          auto Candidate =
              prepareDarwinArm64eExceptionSite(Image, *Frame, *Rows, PC, 0);
          if (!Candidate || Candidate->AtProtectedCall != Protected ||
              bool(Candidate->ProtectedReturn) !=
                  (Mode == InterruptedSite::Prefix))
            continue;
          const auto *Code = Image.readVA(PC, NDArm64eInstructionAlignment);
          ASSERT_NE(Code, nullptr);
          DecodedInsn Instruction{};
          ASSERT_EQ(Decode.decodeOne(Code, NDArm64eInstructionAlignment, PC,
                                     Instruction),
                    NDArm64eInstructionAlignment);
          if (Mode == InterruptedSite::Call &&
              !cs_insn_group(Decode.getHandle(), Instruction.Raw, CS_GRP_CALL))
            continue;
          if (NonCall && Instruction.Id != AARCH64_INS_LDR)
            continue;
          Site = Candidate;
          Plan = prepareDarwinArm64eSystemCaller(
              aarch64UnwindRowAt(*Rows, PC - Owner), Frame->CodeRange, 0);
          if (PCSigning) {
            auto Loaded = prepareDarwinArm64eSystemCaller(
                aarch64UnwindRowAt(*Rows, PC - Owner), Frame->CodeRange, Owner);
            ASSERT_TRUE(Loaded);
            EXPECT_EQ(Loaded->Frame.SigningPC, Owner + kSignalSigningOffset);
          }
          break;
        }
        ASSERT_TRUE(Site && Plan);
        if (NonCall)
          EXPECT_EQ(Plan->Frame.SavedLR, !LiveLR);
        if (LiveLR)
          EXPECT_EQ(Plan->Frame.Signing, Signing);
        if (PCSigning) {
          EXPECT_EQ(Plan->Frame.SigningPC, kSignalSigningOffset);
          ++StructuralImages;
          RegisterImages += RegisterModifier;
        }
        if (ObservePersonality)
          ASSERT_NO_FATAL_FAILURE(checkDarwinPersonality(
              Root, Installed ? Output : Input, *Frame, Public->Addr,
              Owner + Site->Begin, ObjectiveC, LocalCatch, Observations));
        std::ofstream Out(Rules, std::ios::binary);
        const auto Write = [&](const auto &Value) {
          Out.write(reinterpret_cast<const char *>(&Value), sizeof(Value));
        };
        Write(*Site);
        Write(Plan->Frame);
        Write(Plan->Vectors);
        Write(Plan->Count);
        for (size_t I = 0; I < Plan->Count; ++I)
          Write(Plan->Saved[I]);
        Out.close();
        ASSERT_TRUE(Out);
        if (Execute)
          for (bool Alternate : {false, true}) {
            SCOPED_TRACE(Alternate);
            std::string Error;
            ASSERT_EQ(llvm::sys::ExecuteAndWait(
                          Driver,
                          {Driver, Installed ? Output : Input, Rules,
                           std::to_string(Owner - Public->Addr),
                           std::to_string(Alternate),
                           std::to_string(Installed && !Lifted ? 3 : 1)},
                          std::nullopt, {}, kSignalDeliverySeconds, 0, &Error),
                      0)
                << Error;
            ++Delivered;
          }
      }
    }
    ASSERT_TRUE(std::filesystem::remove(Output));
  }
  ::testing::Test::RecordProperty(
      EntryPad  ? kEntryPadCleanups
      : NonCall ? (ObjectiveC ? kSignalNonCallObjCExceptions
                              : kSignalNonCallExceptions)
                : (ObjectiveC ? kSignalObjCExceptions : kSignalExceptions),
      Delivered);
  if (PCSigning) {
    ::testing::Test::RecordProperty(kSignalPCImages, StructuralImages);
    ::testing::Test::RecordProperty(kSignalPCNative, Delivered);
  }
  if (ExplicitPC) {
    ::testing::Test::RecordProperty(kRegisterSigningImages, RegisterImages);
    ::testing::Test::RecordProperty(kPersonalityImages, Observations.Images);
    ::testing::Test::RecordProperty(kPersonalityExceptions,
                                    Observations.Samples);
    ::testing::Test::RecordProperty(kPersonalityPhasePairs,
                                    Observations.PhasePairs);
  }
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

TEST(AArch64AsyncUnwind, SignalExceptionRunsInterruptedAndOuterCleanups) {
  verifySignalLanguageCleanup(false);
}
TEST(AArch64AsyncUnwind, SignalExceptionRunsInterruptedAndOuterObjCCleanups) {
  verifySignalLanguageCleanup(true);
}

TEST(AArch64AsyncUnwind, ProtectedNonCallRunsInterruptedAndOuterCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::IndexedNonCall);
}

TEST(AArch64AsyncUnwind, ProtectedNonCallRunsInterruptedAndOuterObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::IndexedNonCall);
}

TEST(AArch64AsyncUnwind, LiftedNonCallRunsInterruptedAndOuterCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::IndexedNonCall, true);
}

TEST(AArch64AsyncUnwind, LiftedNonCallRunsInterruptedAndOuterObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::IndexedNonCall, true);
}

TEST(AArch64AsyncUnwind, CompactNonCallRunsInterruptedAndOuterCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactNonCall);
}

TEST(AArch64AsyncUnwind, CompactNonCallRunsInterruptedAndOuterObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactNonCall);
}

TEST(AArch64AsyncUnwind, LiftedCompactNonCallRunsInterruptedAndOuterCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactNonCall, true);
}

TEST(AArch64AsyncUnwind,
     LiftedCompactNonCallRunsInterruptedAndOuterObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactNonCall, true);
}

TEST(AArch64AsyncUnwind, NativeLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall);
}
TEST(AArch64AsyncUnwind, NativeLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall);
}
TEST(AArch64AsyncUnwind, LiftedLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true);
}
TEST(AArch64AsyncUnwind, LiftedLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true);
}

TEST(AArch64AsyncUnwind, NativeLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch);
}
TEST(AArch64AsyncUnwind, NativeLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch);
}
TEST(AArch64AsyncUnwind, LiftedLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true);
}
TEST(AArch64AsyncUnwind, LiftedLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true);
}

TEST(AArch64AsyncUnwind, NativeCompactLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false);
}

TEST(AArch64AsyncUnwind, NativeCompactLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false);
}

TEST(AArch64AsyncUnwind, NativeCompactLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false);
}

TEST(AArch64AsyncUnwind, NativeCompactLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false);
}

TEST(AArch64AsyncUnwind, LiftedCompactLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true);
}

TEST(AArch64AsyncUnwind, LiftedCompactLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true);
}

TEST(AArch64AsyncUnwind, LiftedCompactLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true);
}

TEST(AArch64AsyncUnwind, LiftedCompactLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true);
}

TEST(AArch64AsyncUnwind, NativeUnsignedLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeUnsignedLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeUnsignedLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeUnsignedLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedUnsignedLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedUnsignedLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedUnsignedLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedUnsignedLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeCompactUnsignedLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeCompactUnsignedLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeCompactUnsignedLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeCompactUnsignedLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedCompactUnsignedLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedCompactUnsignedLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedCompactUnsignedLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, LiftedCompactUnsignedLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eUnsigned);
}

TEST(AArch64AsyncUnwind, NativeCompactIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeCompactIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeCompactIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativeCompactIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedCompactIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedCompactIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedCompactIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, LiftedCompactIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFA);
}

TEST(AArch64AsyncUnwind, NativePACMIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativePACMIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedPACMIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeCompactPACMIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, LiftedCompactPACMIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPACM);
}

TEST(AArch64AsyncUnwind, NativeExplicitIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind,
     NativeCompactExplicitIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIALiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind,
     LiftedCompactExplicitIALiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIALiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIALiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIAWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeExplicitIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRNonCall, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedExplicitIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::LiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind,
     NativeCompactExplicitIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeCompactExplicitIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, false,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIBLiveLRRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind,
     LiftedCompactExplicitIBLiveLRCatchesLanguageException) {
  verifySignalLanguageCleanup(false, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIBLiveLRRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLR, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, LiftedCompactExplicitIBLiveLRCatchesObjCException) {
  verifySignalLanguageCleanup(true, LanguageFrame::CompactLiveLRCatch, true,
                              NDArm64eSignedIBWithCFAPC);
}

TEST(AArch64AsyncUnwind, NativeFramelessRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::FramelessNonCall);
}
TEST(AArch64AsyncUnwind, NativeFramelessRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::FramelessNonCall);
}
TEST(AArch64AsyncUnwind, LiftedFramelessRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::FramelessNonCall, true);
}
TEST(AArch64AsyncUnwind, LiftedFramelessRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::FramelessNonCall, true);
}
TEST(AArch64AsyncUnwind, NativeExplicitLPStartPreservesTypedActions) {
  verifySignalLanguageCleanup(false, LanguageFrame::TypedExplicitLPStart);
}
TEST(AArch64AsyncUnwind, LiftedExplicitLPStartPreservesTypedActions) {
  verifySignalLanguageCleanup(false, LanguageFrame::TypedExplicitLPStart, true);
}

TEST(AArch64AsyncUnwind, PublishesExplicitLPStartWithEntryLandingPad) {
  verifySignalLanguageCleanup(false, LanguageFrame::EntryLandingPad, true);
}

TEST(AArch64AsyncUnwind, NativeExplicitLPStartRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::ExplicitLPStart);
}

TEST(AArch64AsyncUnwind, NativeExplicitLPStartRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::ExplicitLPStart);
}

TEST(AArch64AsyncUnwind, LiftedExplicitLPStartRunsLanguageCleanups) {
  verifySignalLanguageCleanup(false, LanguageFrame::ExplicitLPStart, true);
}

TEST(AArch64AsyncUnwind, LiftedExplicitLPStartRunsObjCCleanups) {
  verifySignalLanguageCleanup(true, LanguageFrame::ExplicitLPStart, true);
}

TEST(AArch64AsyncUnwind, NativeBackwardLandingPadRunsCleanups) {
  for (bool ObjectiveC : {false, true}) {
    SCOPED_TRACE(ObjectiveC);
    ASSERT_NO_FATAL_FAILURE(verifySignalLanguageCleanup(
        ObjectiveC, LanguageFrame::BackwardLandingPad));
  }
}

TEST(AArch64AsyncUnwind, LiftedBackwardLandingPadRunsCleanups) {
  for (bool ObjectiveC : {false, true}) {
    SCOPED_TRACE(ObjectiveC);
    ASSERT_NO_FATAL_FAILURE(verifySignalLanguageCleanup(
        ObjectiveC, LanguageFrame::BackwardLandingPad, true));
  }
}

TEST(AArch64AsyncUnwind, InstructionAddressRecipesUseTheActualSigningPC) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto *IncludeOverride = std::getenv(kHeaderRoot);
  const auto Include =
      IncludeOverride
          ? std::string(IncludeOverride)
          : (std::filesystem::path(__FILE__).parent_path() / kSourceIncludes)
                .lexically_normal()
                .string();
  const auto Source =
      (std::filesystem::path(Include).parent_path() / kCursorSource).string();
  const auto Driver = (Root / kDriver).string();
  unsigned PACMProfiles = 0, ExplicitProfiles = 0;
  for (const auto &[Language, Standard] :
       {std::pair(kCLanguage, kCStandard),
        std::pair(kCXXLanguage, kCXXStandard)}) {
    for (const char *Optimize : {kNoOptimize, kOptimize}) {
      ASSERT_EQ(llvm::sys::ExecuteAndWait(
                    kCompiler, {kCompiler, kTargetFlag, kTarget, Standard,
                                kAllWarnings, kExtraWarnings, kErrorWarnings,
                                Optimize, kIncludeFlag, Include, kLanguageFlag,
                                Language, Source, kOutput, Driver}),
                0);
      if (!std::getenv(kExecute))
        continue;
      ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver, {Driver, kPACMMode}), 0);
      ++PACMProfiles;
      const int Explicit =
          llvm::sys::ExecuteAndWait(Driver, {Driver, kExplicitMode});
      ASSERT_TRUE(Explicit == 0 || Explicit == kUnavailableCode);
      ExplicitProfiles += Explicit == 0;
    }
  }
  RecordProperty(kCursorPACMProfiles, PACMProfiles);
  RecordProperty(kCursorExplicitProfiles, ExplicitProfiles);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}
TEST(AArch64AsyncUnwind, ObjectiveCCatchesAndFinallyPreserveSignedCallers) {
#if defined(__APPLE__) && defined(__aarch64__)
  llvm::SmallString<128> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(kDirectory, Dir));
  const std::filesystem::path Root(Dir.str().str());
  auto Cleanup = llvm::scope_exit([&] { std::filesystem::remove_all(Root); });
  const auto Source = (Root / kObjCFile).string();
  const auto ProviderSource = (Root / kObjCProviderFile).string();
  const auto DriverSource = (Root / kObjCDriverFile).string();
  const auto Provider = (Root / kCatchImports).string();
  const auto Object = (Root / kObject).string();
  const auto Output = (Root / kPublished).string();
  const auto Driver = (Root / kDriver).string();
  std::ofstream(Source) << kObjCBody;
  std::ofstream(ProviderSource) << kObjCProvider;
  std::ofstream(DriverSource) << kObjCDriver;

  unsigned Paths = 0;
  auto Reader = Loader::create(BinaryFormat::MachO);
  for (const auto *Opt : {kNoOptimize, kOptimize}) {
    for (bool Weak : {false, true}) {
      SCOPED_TRACE(Opt);
      SCOPED_TRACE(Weak);
      const auto Input =
          (Root / (Weak ? kObjCWeakImage : kObjCStrongImage)).string();
      const auto Compile = [&](llvm::ArrayRef<llvm::StringRef> Flags) {
        llvm::SmallVector<llvm::StringRef> Args{kCompiler,     kTargetFlag,
                                                kTarget,       Opt,
                                                kFramePointer, kObjCExceptions};
        if (Weak)
          Args.push_back(kObjCWeakClass);
        Args.append(Flags.begin(), Flags.end());
        return llvm::sys::ExecuteAndWait(kCompiler, Args);
      };
      ASSERT_EQ(Compile({kDylib, ProviderSource, kObjCFramework, kFoundation,
                         kOutput, Provider}),
                0);
      ASSERT_EQ(Compile({kDylib, Source, Provider, kObjCFramework, kFoundation,
                         kOutput, Input}),
                0);
      ASSERT_EQ(Compile({kCatchReplacement, kCompile, Source, kOutput, Object}),
                0);
      auto Original = Reader->load(Input);
      ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
      const auto *Entry = Original->findSymbol(kCatchSymbol);
      ASSERT_NE(Entry, nullptr);
      const auto *Frame = Original->ExceptionMetadata.findFunction(Entry->Addr);
      ASSERT_NE(Frame, nullptr);
      const bool Dwarf = Frame->Dwarf.has_value();
      va_t Slot = 0;
      ASSERT_NO_FATAL_FAILURE(
          checkLanguageLandingPads(*Original, Entry->Addr, Dwarf, false, Slot,
                                   ExceptionPersonality::ObjCPersonalityV0));
      const auto Bytes = llvm::MemoryBuffer::getFile(Object);
      ASSERT_TRUE(bool(Bytes));
      const SourcePatchMapping Map{kCatchMapping, Entry->Addr};
      auto Patch = installMachOObjectPatch((*Bytes)->getBuffer(), *Original,
                                           {Map}, {}, Output, {});
      ASSERT_TRUE(bool(Patch)) << llvm::toString(Patch.takeError());
      ASSERT_EQ(Patch->PatchedFunctions.size(), 1u);
      const auto Owner = Patch->PatchedFunctions.front().OwnerVA;
      ASSERT_NE(Owner, Entry->Addr);
      auto Published = Reader->load(Output);
      ASSERT_TRUE(bool(Published)) << llvm::toString(Published.takeError());
      va_t NewSlot = 0;
      ASSERT_NO_FATAL_FAILURE(
          checkLanguageLandingPads(*Published, Owner, Dwarf, false, NewSlot,
                                   ExceptionPersonality::ObjCPersonalityV0));
      EXPECT_EQ(NewSlot, Slot + Patch->OriginalSectionSlide);
      if (std::getenv(kExecute)) {
        ASSERT_EQ(Compile({DriverSource, Provider, kObjCFramework, kFoundation,
                           kOutput, Driver}),
                  0);
        ASSERT_EQ(llvm::sys::ExecuteAndWait(Driver, {Driver, Input}), 0);
        ASSERT_EQ(
            llvm::sys::ExecuteAndWait(Driver, {Driver, Output, kPublished}), 0);
        Paths += 2 * kExceptionInputs;
      }
      ASSERT_TRUE(std::filesystem::remove(Output));
      const auto Reject = [&](llvm::StringRef Contents,
                              const BinaryImage &Image, va_t Address) {
        SourcePatchMapping Mapping{kCatchMapping, Address};
        auto Rejected =
            installMachOObjectPatch(Contents, Image, {Mapping}, {}, Output, {});
        ASSERT_FALSE(bool(Rejected));
        llvm::consumeError(Rejected.takeError());
        EXPECT_FALSE(std::filesystem::exists(Output));
      };
      if (Weak) {
        auto Strong = Reader->load((Root / kObjCStrongImage).string());
        ASSERT_TRUE(bool(Strong)) << llvm::toString(Strong.takeError());
        const auto *Other = Strong->findSymbol(kCatchSymbol);
        ASSERT_NE(Other, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            Reject((*Bytes)->getBuffer(), *Strong, Other->Addr));
        ASSERT_EQ(
            Compile({kObjCWeakDifference, kCompile, Source, kOutput, Object}),
            0);
        auto Difference = llvm::MemoryBuffer::getFile(Object);
        ASSERT_TRUE(bool(Difference));
        ASSERT_NO_FATAL_FAILURE(
            Reject((*Difference)->getBuffer(), *Original, Entry->Addr));
      } else {
        std::string Changed = (*Bytes)->getBuffer().str();
        auto File = llvm::object::ObjectFile::createObjectFile(
            llvm::MemoryBufferRef(Changed, {}));
        ASSERT_TRUE(bool(File)) << llvm::toString(File.takeError());
        bool Found = false;
        for (const auto &Section : (*File)->sections()) {
          auto Name = Section.getName();
          ASSERT_TRUE(bool(Name)) << llvm::toString(Name.takeError());
          if (*Name != kObjCFlagsSection)
            continue;
          auto Data = Section.getContents();
          ASSERT_TRUE(bool(Data)) << llvm::toString(Data.takeError());
          ASSERT_FALSE(Data->empty());
          Changed[Data->data() - Changed.data()] ^= 1;
          Found = true;
        }
        ASSERT_TRUE(Found);
        ASSERT_NO_FATAL_FAILURE(Reject(Changed, *Original, Entry->Addr));
      }
    }
  }
  RecordProperty(kObjCPaths, Paths);
#else
  GTEST_SKIP() << kUnavailable;
#endif
}

} // namespace
