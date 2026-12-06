//===- RegistrationStdioFrameTests.cpp - PE32 variadic frame transport ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise both original formatter wrappers and alterations to their source.

#include "../../../lib/ir/low/X86/RegistrationCallFault.h"
#include "../../../lib/ir/low/X86/RegistrationConditionalFrame.h"
#include "../../../lib/ir/low/X86/RegistrationFrame.h"
#include "../../../lib/ir/low/X86/RegistrationOpaqueStack.h"
#include "../../../lib/ir/low/X86/RegistrationOriginalImage.h"
#include "../../../lib/ir/low/X86/RegistrationProcessEffects.h"
#include "../../../lib/ir/low/X86/RegistrationProcessFrames.h"
#include "../../../lib/ir/low/X86/RegistrationProcessGraph.h"
#include "../../../lib/ir/low/X86/RegistrationProcessStorage.h"
#include "../../../lib/ir/low/X86/RegistrationSEHPrivateCall.h"
#include "../../../lib/ir/low/X86/RegistrationStdioStartup.h"
#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/COFF/PEProcessEntry.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#ifdef NEVERD_BINARY_CORPUS_ROOT
namespace {
using namespace neverd;
using namespace neverd::registration_state;
constexpr char Path[] = NEVERD_BINARY_CORPUS_ROOT
    "/corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o0/windows-seh-tests/"
    "xcpt4-msvc-x86-native-no-gs-o0.exe";

TEST(RegistrationConditionalCallee, CleanupOnlyRaiseNeedsItsEnclosingSearch) {
  COFFLoader Loader;
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x401b1a;
  Call.Seq = 0;
  Call.addInput(NdVar::cst(0x401090, 4));
  FrameState Parent;
  Parent.ImportBindingsIntact = false;
  Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
      FrameValue::frame(-308);
  Parent.store(-308, 4, FrameValue::constant(0xc0000005));
  Parent.store(-304, 4, FrameValue::frame(-28));
  Parent.store(-28, 4, FrameValue::constant(0));
  std::set<va_t> Live;
  for (const auto &Import : Image->Imports)
    Live.insert(Import.IATAddr);
  size_t Work = 0;
  const auto Effect = proveBoundSEHCallee(*Image, Call, Parent, Work, nullptr,
                                          nullptr, &Live, true);
  ASSERT_TRUE(Effect);
  ASSERT_EQ(Effect->EnclosingSearches.size(), 1u);
  const auto &Origin = *Effect->EnclosingSearches.begin();
  EXPECT_EQ(Origin.Address, 0x40103du);
  EXPECT_EQ(Origin.Code, 0xc0000005u);
  EXPECT_FALSE(Effect->NativeCall);
  EXPECT_TRUE(
      llvm::is_contained(Effect->Writes, RegistrationObjectExtent{-28, -24}));
  Live.erase(0x408000);
  EXPECT_FALSE(proveBoundSEHCallee(*Image, Call, Parent, Work, nullptr, nullptr,
                                   &Live, true));
}

TEST(RegistrationConditionalCallee, CleanupOnlyReadFaultHasNoOrdinaryReturn) {
  COFFLoader Loader;
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x401bba;
  Call.Seq = 0;
  Call.addInput(NdVar::cst(0x401110, 4));
  FrameState Parent;
  Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
      FrameValue::frame(-312);
  Parent.store(-312, 4, FrameValue::frame(-28));
  Parent.store(-308, 4, FrameValue::constant(0));
  Parent.store(-304, 4, FrameValue::frame(-28));
  Parent.store(-28, 4, FrameValue::constant(0));
  size_t Work = 0;
  auto Effect = proveBoundSEHCallee(*Image, Call, Parent, Work, nullptr,
                                    nullptr, nullptr, true);
  ASSERT_TRUE(Effect);
  ASSERT_EQ(Effect->EnclosingSearches.size(), 1u);
  EXPECT_EQ(Effect->EnclosingSearches.begin()->Address, 0x40107du);
  EXPECT_EQ(Effect->EnclosingSearches.begin()->Code, 0xc0000005u);
  EXPECT_FALSE(Effect->HasOrdinaryReturn);
  EXPECT_FALSE(Effect->NativeCall);
  EXPECT_TRUE(
      llvm::is_contained(Effect->Reads, RegistrationObjectExtent{-28, -24}));
  EXPECT_TRUE(
      llvm::is_contained(Effect->Writes, RegistrationObjectExtent{-28, -24}));
  EXPECT_FALSE(proveBoundSEHCallee(*Image, Call, Parent, Work));
  Parent.Cells.erase(-28);
  EXPECT_FALSE(proveBoundSEHCallee(*Image, Call, Parent, Work, nullptr, nullptr,
                                   nullptr, true));
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationStdioFrame, BindsTheOriginalFormatterArgumentsToEachCaller) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  struct Edit {
    va_t Address;
    uint8_t From, To;
  };
  for (const auto Change :
       {Edit{0, 0, 0}, Edit{0x4045dau, 4, 0}, // high options word aliases low
        Edit{0x404601u, 0, 1},                // nonnull locale
        Edit{0x4045f8u, 12, 8},               // va_list points to format
        Edit{0x404626u, 0xf8, 0xfc}}) {       // result from the wrong spill
    SCOPED_TRACE(Change.Address);
    auto Bytes = (*Original)->getBuffer().str();
    if (Change.Address) {
      auto Offset = Loaded->vaToFileOffset(Change.Address);
      ASSERT_LT(Offset, Bytes.size());
      ASSERT_EQ(uint8_t(Bytes.at(Offset)), Change.From);
      Bytes[Offset] = char(Change.To);
    }
    auto Img = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Img));
    auto Func =
        CFGBuilder().buildIntegerFrameProof(*Img, Dec, 0x401580, "main");
    SEHPrivateCallProof Calls(*Img, Func);
    unsigned Count = 0;
    size_t Work = 0;
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL ||
            (Op.Addr != 0x4015b5 && Op.Addr != 0x4015e1))
          continue;
        ++Count;
        FrameState Parent;
        Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
            FrameValue::frame(-304);
        const uint32_t Format = Op.Addr == 0x4015b5 ? 0x40a000 : 0x40a01c;
        Parent.store(-304, 4, FrameValue::imageAddress(Format));
        std::set<int32_t> Live{-304, -303, -302, -301};
        const auto Args = Calls.stdioInvocation(Op, Parent, &Live, Work);
        if (Change.Address) {
          EXPECT_FALSE(Args);
          continue;
        }
        ASSERT_TRUE(Args);
        EXPECT_EQ(
            Args->Forwarding,
            (StdioForwarding{0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}));
        EXPECT_EQ(Args->Format, Format);
        EXPECT_EQ(Args->VariadicArguments, -300);
        const LowOp Detached = Op;
        EXPECT_FALSE(Calls.stdioInvocation(Detached, Parent, &Live, Work));
        const std::set<int32_t> Partial{-304, -303, -301};
        EXPECT_FALSE(Calls.stdioInvocation(Op, Parent, &Partial, Work));
        Parent.ImportBindingsIntact = false;
        EXPECT_FALSE(Calls.stdioInvocation(Op, Parent, &Live, Work));
      }
    EXPECT_EQ(Count, 2u);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, CapturesTheFirstFormatFromTheLiveParent) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  auto Parent =
      CFGBuilder().buildIntegerFrameProof(*Image, Dec, 0x401580, "main");
  size_t Work = 0;
  auto Proof = analyzeOriginalImageSEHCaller(*Image, Parent, Work);
  const auto First = Proof.Stdio.find({0x4015b5, 0});
  ASSERT_NE(First, Proof.Stdio.end());
  ASSERT_TRUE(First->second);
  EXPECT_EQ(*First->second,
            (StdioInvocation{{0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}},
                             0x40a000,
                             -300}));
  ASSERT_TRUE(Proof.FirstStdioReturn) << Work;
  EXPECT_EQ(Proof.FirstStdioReturn->Address, 0x4015bau);
  EXPECT_EQ(Proof.FirstStdioReturn->Slot, 0x408000u);
  const auto Second = Proof.Stdio.find({0x4015e1, 0});
  ASSERT_NE(Second, Proof.Stdio.end());
  ASSERT_TRUE(Second->second);
  EXPECT_EQ(Second->second->Format, 0x40a01cu);
  ASSERT_TRUE(Proof.StdioPrefix) << Work;
  EXPECT_EQ(Proof.StdioPrefix->Raise, 0x4016f0u);
  EXPECT_EQ(Proof.StdioPrefix->Slot, 0x408000u);
  EXPECT_EQ(Proof.StdioPrefix->Code, 0xc0000095u);
  EXPECT_EQ(Proof.StdioPrefix->RaiseLevel, 2);
  ASSERT_TRUE(Proof.StdioPrefix->LocalFilter);
  EXPECT_EQ(Proof.StdioPrefix->LocalFilter->Filter, 0x401700u);
  EXPECT_EQ(Proof.StdioPrefix->LocalFilter->Disposition, -1);
  ASSERT_EQ(Proof.StdioPrefix->Calls.size(), 6u);
  EXPECT_EQ(Proof.StdioPrefix->Calls.at(0x4015e1).Arguments, *Second->second);
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationStdioFrame, ProcessGraphIncludesColdUnwindsAndGuardedCases) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  size_t Work = 0;
  const auto Graph = buildPE32ProcessGraph(*Image, {0x401580, 0x407497}, Work);
  ASSERT_TRUE(Graph) << Work;
  EXPECT_EQ(Graph->Code.at(0x4045df).ImportSlot, 0x4080f8u);
  EXPECT_EQ(Graph->Code.at(0x4016f0).ImportSlot, 0x408000u);
  EXPECT_EQ(Graph->Code.at(0x401700).Owner, 0x401580u);
  EXPECT_TRUE(Graph->Callbacks.at(0x406a40).contains(0x407e50));
  EXPECT_TRUE(Graph->Callbacks.at(0x406a40).contains(0x407e58));
  EXPECT_EQ(Graph->Code.at(0x406972).Successors.size(), 6u);
  EXPECT_FALSE(Graph->Code.contains(0x406a24));
  auto Frames = checkPE32ProcessFrames(*Image, *Graph, Work);
  ASSERT_TRUE(Frames);
  EXPECT_TRUE(Frames->privateObject(0x401580, -28, 4));
  EXPECT_FALSE(Frames->privateObject(0x401580, -24, 4));
  ProcessPointerOrigins Origins(*Image, *Graph, Work);
  EXPECT_EQ(Origins.reg(0x40101d, X86_REG_ECX),
            (ProcessPointers{{ProcessPointer::Frame, 0x401580, -28}}));
  EXPECT_EQ(Origins.reg(0x4017ec, X86_REG_EAX),
            (ProcessPointers{{ProcessPointer::Frame, 0x401580, -28}}));
  EXPECT_EQ(Origins.reg(0x4074db, X86_REG_EAX),
            (ProcessPointers{{ProcessPointer::CRTThreadWord, 0x408050, 0}}));
  for (const auto &[PC, N] : Graph->Code)
    for (const auto &Op : N.Operands)
      if (Op.type == X86_OP_MEM && (Op.access & CS_AC_WRITE) && Op.mem.base &&
          Op.mem.base != X86_REG_EBP && Op.mem.base != X86_REG_ESP &&
          !Op.mem.segment) {
        const auto Pointers = Origins.address(PC, Op);
        ASSERT_TRUE(Pointers) << std::hex << PC;
        for (const auto &P : *Pointers)
          EXPECT_TRUE(P.Storage == ProcessPointer::Frame ||
                      P.Storage == ProcessPointer::CRTThreadWord ||
                      (P.Storage == ProcessPointer::Scalar && P.Offset == 0))
              << std::hex << PC;
      }
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationStdioFrame,
     OriginalProcessBindsFormatterAndFaultingHelperWrites) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  size_t Work = 0;
  const StdioInvocation Args{
      {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
  std::optional<StdioProcessStart> Start;
  ASSERT_TRUE(checkFirstStdioReturn(*Image, 0x4015b5, Args, 0x408000, Work,
                                    nullptr, &Start));
  ASSERT_TRUE(Start);
  EXPECT_EQ(Start->Parent, 0x401580u);
  EXPECT_EQ(Start->UnhandledFilter, 0x407497u);
  const auto Effects =
      checkPE32ProcessImportEffects(*Image, *Start, 0x4045f0, Args, Work);
  ASSERT_TRUE(Effects) << Work;
  EXPECT_EQ(Effects->Calls.at(0x4015b5), 0x4045f0u);
  EXPECT_EQ(Effects->Calls.at(0x4028d0), 0x401000u);
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationStdioFrame, RequiresIntactFormatStorageFramesAndCaptureOrder) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  struct Mutation {
    va_t Address;
    llvm::StringRef Before, After;
    bool Binds;
  };
  using namespace std::string_view_literals;
  for (const auto &Change :
       {// An ordinary change of literal text retains the same word ABI.
        Mutation{0x40a01c, "  "sv, " +"sv, true},
        Mutation{0x40a01c, "  "sv, "%n"sv, false},
        // Redirect a physical data store to the formatter options.
        Mutation{0x4059c5, "\x54"sv, "\x58"sv, false},
        // The outer CRT frame would overwrite its active state instead.
        Mutation{0x406d87, "\xe0"sv, "\xfc"sv, false},
        // The first buffer pointer now goes to the options getter. Later
        // captures of the same frame word cannot supply this activation.
        Mutation{0x40223d, "\x3d\x5a\x00\x00"sv, "\x6f\x23\x00\x00"sv, false},
        // A write into the saved registration chain cannot be private.
        Mutation{0x4015ab, "\xd4"sv, "\xf0"sv, false}}) {
    SCOPED_TRACE(::testing::Message() << std::hex << Change.Address);
    auto Bytes = (*Original)->getBuffer().str();
    auto Offset = Loaded->vaToFileOffset(Change.Address);
    ASSERT_EQ(llvm::StringRef(Bytes).substr(Offset, Change.Before.size()),
              Change.Before);
    Bytes.replace(Offset, Change.Before.size(), Change.After.str());
    auto Image = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const StdioInvocation Args{
        {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
    std::optional<StdioProcessStart> Start;
    size_t Work = 0;
    checkFirstStdioReturn(*Image, 0x4015b5, Args, 0x408000, Work, nullptr,
                          &Start);
    EXPECT_EQ(bool(Start && checkPE32ProcessImportEffects(
                                *Image, *Start, 0x4045f0, Args, Work)),
              Change.Binds);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, TheLocalFilterReadsTheReachingScalar) {
  COFFLoader Loader;
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const StdioInvocation Args{
      {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
  // Seed two before DEC, or make the filter load SavedESP instead of a LONG.
  for (const auto &[VA, Old, New] :
       {std::tuple{0x4016d0u, 0u, 2u}, std::tuple{0x401702u, 0xe4u, 0xe8u}}) {
    SCOPED_TRACE(VA);
    auto Bytes = (*Original)->getBuffer().str();
    const auto At = Loaded->vaToFileOffset(VA);
    ASSERT_EQ(uint8_t(Bytes.at(At)), Old);
    Bytes[At] = char(New);
    auto Image = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    std::optional<StartupStdioPrefix> Prefix;
    size_t Work = 0;
    ASSERT_TRUE(
        checkFirstStdioReturn(*Image, 0x4015b5, Args, 0x408000, Work, &Prefix));
    ASSERT_TRUE(Prefix);
    EXPECT_EQ(Prefix->RaiseLevel, 2);
    if (VA == 0x4016d0) {
      ASSERT_TRUE(Prefix->LocalFilter);
      EXPECT_EQ(Prefix->LocalFilter->Disposition, 1);
    } else
      EXPECT_FALSE(Prefix->LocalFilter);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, CallbackCapableFormatDoesNotBindTheNextCall) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  auto Bytes = (*Original)->getBuffer().str();
  auto Offset = Loaded->vaToFileOffset(0x40a000);
  ASSERT_LT(Offset + 2, Bytes.size());
  Bytes.replace(Offset, 3, "%n", 3);
  auto Image = Loader.loadBuffer({Bytes, Path});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  auto Parent = CFGBuilder().buildIntegerFrameProof(*Image, Dec, 0x401580, "");
  size_t Work = 0;
  const auto Proof = analyzeOriginalImageSEHCaller(*Image, Parent, Work);
  ASSERT_TRUE(Proof.Stdio.contains({0x4015b5, 0}));
  EXPECT_TRUE(Proof.Stdio.at({0x4015b5, 0}));
  EXPECT_FALSE(Proof.FirstStdioReturn);
  const auto Second = Proof.Stdio.find({0x4015e1, 0});
  EXPECT_TRUE(Second == Proof.Stdio.end() || !Second->second);
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationStdioFrame, ACheckedFirstReturnDoesNotEstablishALaterRaise) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  for (const auto &[Address, Before, After] :
       {std::tuple{0x40a01cu, ' ', '%'},
        std::tuple{0x4016e8u, char(0), char(1)}}) {
    SCOPED_TRACE(Address);
    auto Bytes = (*Original)->getBuffer().str();
    auto Offset = Loaded->vaToFileOffset(Address);
    ASSERT_EQ(Bytes.at(Offset), Before);
    Bytes[Offset] = After;
    auto Image = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const StdioInvocation First{
        {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
    std::optional<StartupStdioPrefix> Prefix;
    size_t Work = 0;
    const auto Returned =
        checkFirstStdioReturn(*Image, 0x4015b5, First, 0x408000, Work, &Prefix);
    ASSERT_TRUE(Returned);
    EXPECT_EQ(Returned->Address, 0x4015bau);
    EXPECT_FALSE(Prefix);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame,
     FollowsFileAndZeroFillThroughProcessInitialization) {
  constexpr size_t Limit = limits::kMaxRegistrationEHStateWork;
  for (bool Selected : {false, true}) {
    SCOPED_TRACE(Selected);
    COFFLoader Loader;
    if (Selected)
      Loader.restrictFunctions({0x401580});
    auto Image = Loader.load(Path);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    size_t Work = 0;
    auto Initial = coff_loader::PE32ProcessEntryData::open(*Image, Work, Limit);
    ASSERT_TRUE(Initial);
    constexpr char Format[] = "Start of exception test\n";
    EXPECT_EQ(Initial->read(0x40a000, sizeof(Format), Work, Limit),
              (std::vector<uint8_t>(Format, Format + sizeof(Format))));
    EXPECT_EQ(Initial->read(0x40b1f4, 4, Work, Limit),
              (std::vector<uint8_t>(4, 0)));
    EXPECT_EQ(Initial->read(0x40b558, 8, Work, Limit),
              (std::vector<uint8_t>(8, 0)));
    ASSERT_NE(Image->DynInfo.SecurityCookieRVA, 0u);
    EXPECT_FALSE(Initial->read(
        Image->Base + Image->DynInfo.SecurityCookieRVA - 1, 2, Work, Limit));
    EXPECT_FALSE(Initial->read(0x408002, 1, Work, Limit));
    EXPECT_FALSE(Initial->read(0x4015b1, 4, Work, Limit));
    EXPECT_FALSE(Initial->read(Image->Base, 2, Work, Limit));
    EXPECT_LT(Work, Limit);
    size_t Used = 0;
    EXPECT_FALSE(coff_loader::PE32ProcessEntryData::open(*Image, Used, 1));
    EXPECT_EQ(Used, 1u);
  }
}

TEST(RegistrationStdioFrame, AppliesTheReachableInitializerBeforeTheFirstCall) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  // An authored entry calls the original MSVC initializer, then transfers to
  // the unmodified parent. The second row changes the original OR operand.
  for (uint8_t Mask : {0x24, 0x28}) {
    auto Bytes = (*Original)->getBuffer().str();
    const auto Entry = Loaded->Entry;
    auto Stub = Bytes.data() + Loaded->vaToFileOffset(Entry);
    ASSERT_EQ(uint8_t(Stub[0]), 0xe8);
    ASSERT_EQ(uint8_t(Stub[5]), 0xe9);
    llvm::support::endian::write32le(Stub + 1,
                                     uint32_t(0x406c33 - (Entry + 5)));
    llvm::support::endian::write32le(Stub + 6,
                                     uint32_t(0x401580 - (Entry + 10)));
    auto &Operand = Bytes.at(Loaded->vaToFileOffset(0x4072c6));
    ASSERT_EQ(uint8_t(Operand), 0x24);
    Operand = char(Mask);
    auto Image = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    size_t Work = 0;
    StdioInvocation Call{
        {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
    const auto Storage =
        readStdioStorageAtFirstVisit(*Image, 0x4015b5, Call, Work);
    ASSERT_TRUE(Storage) << unsigned(Mask) << ' ' << Work;
    EXPECT_EQ(Storage->Format, "Start of exception test\n");
    EXPECT_EQ(Storage->Options, Mask);
    Call.Format += 4;
    EXPECT_FALSE(readStdioStorageAtFirstVisit(*Image, 0x4015b5, Call, Work));
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, ReadsTheFirstFormatAfterOriginalCRTStartup) {
  for (bool Selected : {false, true}) {
    SCOPED_TRACE(Selected);
    COFFLoader Loader;
    if (Selected)
      Loader.restrictFunctions({0x401580});
    auto Image = Loader.load(Path);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const StdioInvocation Call{
        {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
    size_t Work = 0;
    const auto Storage =
        readStdioStorageAtFirstVisit(*Image, 0x4015b5, Call, Work);
    ASSERT_TRUE(Storage) << Work;
    EXPECT_EQ(Storage->Format, "Start of exception test\n");
    EXPECT_EQ(Storage->Options, 0x24u);
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame,
     FollowsTheOriginalFormatterBackToTheLiveRaiseSlot) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  struct Edit {
    va_t Address;
    uint8_t Before, After;
    bool Returns;
  };
  for (auto Change :
       {Edit{0, 0, 0, true}, Edit{0x40a000, 'S', 's', true},
        Edit{0x40a000, 'S', '%', false}, Edit{0x404607, 1, 0, false},
        Edit{0x404601, 0, 1, false}, Edit{0x4045f8, 12, 8, false}}) {
    auto Bytes = (*Original)->getBuffer().str();
    SCOPED_TRACE(Change.Address);
    if (Change.Address) {
      auto &Byte = Bytes.at(Loaded->vaToFileOffset(Change.Address));
      ASSERT_EQ(uint8_t(Byte), Change.Before);
      Byte = char(Change.After);
    }
    auto Image = Loader.loadBuffer({Bytes, Path});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const StdioInvocation Call{
        {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
    size_t Work = 0;
    const auto Ret =
        checkFirstStdioReturn(*Image, 0x4015b5, Call, 0x408000, Work);
    ASSERT_EQ(bool(Ret), Change.Returns) << Work;
    if (Ret) {
      EXPECT_EQ(Ret->Address, 0x4015bau);
      EXPECT_EQ(Ret->Slot, 0x408000u);
      EXPECT_EQ(Ret->Storage.Format, Change.Address
                                         ? "start of exception test\n"
                                         : "Start of exception test\n");
      EXPECT_EQ(Ret->Storage.Options, 0x24u);
    }
    EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationStdioFrame, ActiveParentScopeRequiresItsFilterAtTheFormatter) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  auto Bytes = (*Original)->getBuffer().str();
  // The initial local assignment now activates the first except scope.
  const auto Offset = Loaded->vaToFileOffset(0x4015ab);
  ASSERT_EQ(uint8_t(Bytes.at(Offset)), 0xd4);
  Bytes[Offset] = char(0xfc);
  auto Image = Loader.loadBuffer({Bytes, Path});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  const StdioInvocation Args{
      {0x4045df, 0x4080f8, 0x40b558, {0x4080fc, 1}}, 0x40a000, -300};
  size_t Work = 0;
  const auto Storage =
      readStdioStorageAtFirstVisit(*Image, 0x4015b5, Args, Work);
  ASSERT_TRUE(Storage);
  EXPECT_EQ(Storage->Format, "Start of exception test\n");
  EXPECT_FALSE(checkFirstStdioReturn(*Image, 0x4015b5, Args, 0x408000, Work));
  EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationOpaqueStack,
     OriginalEH3ParentAndExceptBodiesRestoreTheSameESP) {
  COFFLoader Loader;
  auto Original = llvm::MemoryBuffer::getFile(Path);
  ASSERT_TRUE(bool(Original));
  auto Loaded = Loader.load(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  for (const auto &[Entry, Restore] :
       {std::pair{0x4053e0u, 0x4058c0u}, std::pair{0x4065c0u, 0x4068e8u}}) {
    for (const bool Mutate : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Entry << ' ' << Mutate);
      auto Bytes = (*Original)->getBuffer().str();
      auto Offset = Loaded->vaToFileOffset(Restore);
      ASSERT_EQ(uint8_t(Bytes.at(Offset)), 0x8b);
      ASSERT_EQ(uint8_t(Bytes.at(Offset + 1)), 0xe5);
      if (Mutate)
        Bytes[Offset + 1] = char(0xe0); // ESP from volatile EAX.
      auto Image = Loader.loadBuffer({Bytes, Path});
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      size_t Work = 0;
      auto Pop =
          registration_abi::projectOpaqueCallReturnStack(*Image, Entry, Work);
      EXPECT_EQ(Pop, Mutate ? std::nullopt : std::optional<uint32_t>(0));
      EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
    }
  }
}

TEST(RegistrationCallFault, ChecksTheParentReadBeforeTheFaultingInstruction) {
  COFFLoader Loader;
  Loader.restrictFunctions({0x401580});
  auto Image = Loader.load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto Caller =
      CFGBuilder().buildIntegerFrameProof(*Image, Dec, 0x401580, "");
  unsigned Sites = 0;
  for (const auto &B : Caller.Blocks)
    for (const auto &Op : B.Ops) {
      if (Op.Opcode != NdOp::CALL || Op.Addr != 0x401a7d)
        continue;
      ++Sites;
      for (unsigned Change = 0; Change != 5; ++Change) {
        SCOPED_TRACE(Change);
        FrameState Parent;
        const int32_t Top = -312, Counter = -28;
        Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
            FrameValue::frame(Top);
        Parent.store(Top, 4,
                     Change == 4 ? FrameValue{} : FrameValue::frame(Counter));
        Parent.store(Top + 4, 4,
                     Change == 2 ? FrameValue::frame(Counter)
                                 : FrameValue::constant(0));
        Parent.store(Top + 8, 4, FrameValue::constant(Change == 3));
        Parent.store(Counter, 4, FrameValue::constant(1));
        std::set<int32_t> Initialized;
        for (int I = 0; I < 12; ++I)
          Initialized.insert(Top + I);
        for (int I = 0; I < (Change == 1 ? 3 : 4); ++I)
          Initialized.insert(Counter + I);
        size_t Work = 0;
        const auto Fault = checkedPlainCallReadFault(*Image, Caller, Op, Parent,
                                                     Initialized, Work);
        ASSERT_EQ(bool(Fault), Change == 0);
        if (Fault) {
          EXPECT_EQ(Fault->Address, 0x40107du);
          EXPECT_EQ(Fault->Code, 0xc0000005u);
        }
        EXPECT_LT(Work, limits::kMaxRegistrationEHStateWork);
      }
    }
  EXPECT_EQ(Sites, 1u);
}
} // namespace
#endif
