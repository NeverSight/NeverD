//===- RegistrationImportABITests.cpp - PE32 import proof boundaries ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep imported stack cleanup separate from dispatch and memory effects.

#include "../../../lib/ir/low/X86/RegistrationABIPrivate.h"
#include "../../../lib/ir/low/X86/RegistrationCRTFrame.h"
#include "../../../lib/ir/low/X86/RegistrationFrameEffects.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <vector>

using namespace neverd;

namespace {
struct ImportCase {
  const char *Name;
  unsigned Arguments;
};

constexpr ImportCase StartupImports[] = {{"GetStartupInfoW", 1},
                                         {"HeapSetInformation", 4},
                                         {"InterlockedCompareExchange", 3},
                                         {"InterlockedExchange", 2},
                                         {"DecodePointer", 1},
                                         {"EncodePointer", 1},
                                         {"Sleep", 1},
                                         {"IsProcessorFeaturePresent", 1},
                                         {"SetUnhandledExceptionFilter", 1}};

struct ImportImage {
  static constexpr va_t TextVA = 0x401000;
  static constexpr va_t StubVA = TextVA + 0x30;
  static constexpr va_t IATVA = 0x403000;
  BinaryImage Image;
  va_t CallVA;

  ImportImage(const ImportCase &C, bool ThroughStub,
              bool CallerCleanup = false) {
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Image.Base = 0x400000;
    Image.Entry = TextVA;
    Segment Text;
    Text.Name = ".text";
    Text.VA = TextVA;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    for (unsigned I = 0; I != C.Arguments; ++I)
      Text.Data.insert(Text.Data.end(), {0x6a, 0});
    CallVA = TextVA + Text.Data.size();
    if (ThroughStub) {
      Text.Data.push_back(0xe8);
      const size_t Field = Text.Data.size();
      Text.Data.resize(Field + 4);
      writeLE<uint32_t>(Text.Data.data() + Field, StubVA - (CallVA + 5));
    } else {
      Text.Data.insert(Text.Data.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
    }
    if (CallerCleanup)
      Text.Data.insert(Text.Data.end(), {0x83, 0xc4, uint8_t(C.Arguments * 4)});
    Text.Data.insert(Text.Data.end(), {0x31, 0xc0, 0xc3});
    Text.Data.resize(StubVA - TextVA, 0xcc);
    Text.Data.insert(Text.Data.end(), {0xff, 0x25, 0, 0x30, 0x40, 0});
    Text.Size = Text.FileSz = Text.Data.size();
    Image.Segments.push_back(Text);
    Segment Data;
    Data.Name = ".idata";
    Data.VA = IATVA;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(8);
    Data.Size = Data.FileSz = Data.Data.size();
    Image.Segments.push_back(Data);
    for (const auto &Segment : Image.Segments) {
      Section Section;
      Section.Name = Segment.Name;
      Section.VA = Segment.VA;
      Section.Size = Section.FileSz = Segment.Size;
      Section.Flags = Segment.Flags;
      Image.Sections.push_back(Section);
    }
    Import Imported;
    Imported.Name = C.Name;
    Imported.Module = "KERNEL32.dll";
    Imported.IATAddr = IATVA;
    Image.Imports.push_back(Imported);
    EXPECT_TRUE(Image.recordImportStorageSlot(
        IATVA, C.Name, 0, ImportStorageEvidence::ImportDirectory));
  }

  LowFunc caller() const {
    LowFunc Caller;
    Caller.Entry = 0x402000;
    Caller.Blocks.resize(1);
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(NdVar::cst(TextVA, 4));
    Caller.Blocks[0].Ops.push_back(Call);
    return Caller;
  }
};

void checkUCRTCallerCleanup(ImportCase C, const char *API, const char *WrongAPI,
                            bool PreservesBindings = false) {
  for (const char *Provider : {API, "UCRTBASE.DLL", "ucrtbased.dll"})
    for (bool ThroughStub : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << C.Name << ' ' << Provider << ' ' << ThroughStub);
      ImportImage F(C, ThroughStub, true);
      auto &Image = F.Image;
      Image.Imports.front().Module = Provider;
      const auto Pop = [&] {
        return registration_abi::checkedRegistrationImportStackPop(
            Image, ImportImage::IATVA);
      };
      ASSERT_EQ(Pop(), 0u);
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA), 0u);
      const auto Preserves = [&] {
        return registration_abi::preservesRegistrationImportBindings(
            Image, ImportImage::IATVA);
      };
      EXPECT_EQ(Preserves(), PreservesBindings);
      Image.Imports.front().IsDelayImport = true;
      EXPECT_FALSE(Pop());
      EXPECT_FALSE(Preserves());
      Image.Imports.front().IsDelayImport = false;
      Image.Imports.front().Module = WrongAPI;
      EXPECT_FALSE(Pop());
      EXPECT_FALSE(Preserves());
      Image.Imports.front().Module = Provider;
      Image.ConflictingImportStorageSlots.insert(ImportImage::IATVA);
      EXPECT_FALSE(Pop());
      EXPECT_FALSE(Preserves());
    }
}
} // namespace

TEST(RegistrationImportABI, ChecksTheStackCleanupOfStartupDiagnostics) {
  for (ImportCase C : {ImportCase{"IsDebuggerPresent", 0},
                       ImportCase{"UnhandledExceptionFilter", 1}}) {
    SCOPED_TRACE(C.Name);
    ImportImage F(C, false);
    const auto Pop = [&] {
      return registration_abi::checkedRegistrationImportStackPop(
          F.Image, ImportImage::IATVA);
    };
    EXPECT_EQ(Pop(), C.Arguments * 4);
    EXPECT_FALSE(registration_abi::preservesRegistrationImportBindings(
        F.Image, ImportImage::IATVA));
    F.Image.Imports.front().Module = "application.dll";
    EXPECT_FALSE(Pop());
    F.Image.Imports.front().Module = "KERNEL32.dll";
    F.Image.Imports.front().IsDelayImport = true;
    EXPECT_FALSE(Pop());
  }
}

TEST(RegistrationImportABI, StartupQueriesKeepOnlyBoundClockOutputs) {
  using registration_abi::checkedRegistrationImportStackPop;
  for (const char *Name :
       {"GetCurrentProcessId", "GetCurrentThreadId", "GetSystemTimeAsFileTime",
        "QueryPerformanceCounter"}) {
    const bool Clock = llvm::StringRef(Name) == "QueryPerformanceCounter" ||
                       llvm::StringRef(Name) == "GetSystemTimeAsFileTime";
    ImportImage F({Name, 0}, false);
    EXPECT_EQ(checkedRegistrationImportStackPop(F.Image, ImportImage::IATVA),
              Clock ? 4u : 0u);
    EXPECT_EQ(registration_abi::preservesRegistrationImportBindings(
                  F.Image, ImportImage::IATVA),
              !Clock);
    F.Image.Imports.front().Module = "application.dll";
    EXPECT_FALSE(
        checkedRegistrationImportStackPop(F.Image, ImportImage::IATVA));
    F.Image.Imports.front().Module = "KERNEL32.dll";
    F.Image.Imports.front().IsDelayImport = true;
    EXPECT_FALSE(
        checkedRegistrationImportStackPop(F.Image, ImportImage::IATVA));
    if (!Clock)
      continue;
    for (bool ThroughStub : {false, true})
      for (int8_t Displacement : {-4, 0, 8, 12, 16}) {
        SCOPED_TRACE(::testing::Message()
                     << Name << '/' << ThroughStub << '/' << int(Displacement));
        ImportImage Call({Name, 0}, ThroughStub);
        // Reserve 16 bytes, take &local, push it, call, then release the frame.
        std::vector<uint8_t> Body = {
            0x83, 0xec, 16, 0x8d, 0x44, 0x24, uint8_t(Displacement), 0x50};
        if (ThroughStub) {
          Body.push_back(0xe8);
          const size_t Field = Body.size();
          Body.resize(Field + 4);
          writeLE<uint32_t>(Body.data() + Field,
                            ImportImage::StubVA -
                                (ImportImage::TextVA + Body.size()));
        } else {
          Body.insert(Body.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
        }
        Body.insert(Body.end(), {0x83, 0xc4, 16, 0xc3});
        auto &Code = Call.Image.Segments.front().Data;
        std::copy(Body.begin(), Body.end(), Code.begin());
        const auto Contract = RegistrationCallCalleeIndex(Call.Image)
                                  .stackContract(ImportImage::TextVA);
        ASSERT_TRUE(Contract);
        EXPECT_EQ(Contract->StackPopBytes, 0u);
        EXPECT_EQ(Contract->PreservesImportBindings,
                  Displacement >= 0 && Displacement + 8 <= 16);
      }
  }
}

TEST(RegistrationImportABI, UCRTStdioReturnsWithCallerCleanup) {
  // The vfprintf options word occupies two PE32 stack slots.
  for (const ImportCase C : {ImportCase{"__acrt_iob_func", 1},
                             ImportCase{"__stdio_common_vfprintf", 6}})
    checkUCRTCallerCleanup(C, "api-ms-win-crt-stdio-l1-1-0.dll",
                           "api-ms-win-crt-runtime-l1-1-0.dll");
}

TEST(RegistrationImportABI, UCRTHeapCallsReturnWithCallerCleanup) {
  for (const ImportCase C : {ImportCase{"malloc", 1}, ImportCase{"calloc", 2},
                             ImportCase{"realloc", 2}, ImportCase{"free", 1}})
    checkUCRTCallerCleanup(C, "api-ms-win-crt-heap-l1-1-0.dll",
                           "api-ms-win-crt-runtime-l1-1-0.dll");
}

TEST(RegistrationImportABI, UCRTInitializerWalkersUseTheRuntimeProvider) {
  for (const ImportCase C :
       {ImportCase{"_initterm", 2}, ImportCase{"_initterm_e", 2}})
    checkUCRTCallerCleanup(C, "api-ms-win-crt-runtime-l1-1-0.dll",
                           "api-ms-win-crt-stdio-l1-1-0.dll");
}

TEST(RegistrationImportABI, StartupModesReturnWithCallerCleanup) {
  checkUCRTCallerCleanup({"_set_app_type", 1},
                         "api-ms-win-crt-runtime-l1-1-0.dll",
                         "api-ms-win-crt-stdio-l1-1-0.dll");
  checkUCRTCallerCleanup({"_set_fmode", 1}, "api-ms-win-crt-stdio-l1-1-0.dll",
                         "api-ms-win-crt-runtime-l1-1-0.dll");
  checkUCRTCallerCleanup({"_set_new_mode", 1}, "api-ms-win-crt-heap-l1-1-0.dll",
                         "api-ms-win-crt-runtime-l1-1-0.dll");
}

TEST(RegistrationImportABI, StartupImportsUseTheirOwnUCRTFamily) {
  const char *Runtime = "api-ms-win-crt-runtime-l1-1-0.dll";
  const char *Locale = "api-ms-win-crt-locale-l1-1-0.dll";
  const char *Math = "api-ms-win-crt-math-l1-1-0.dll";
  for (ImportCase C :
       {ImportCase{"_configure_narrow_argv", 1},
        ImportCase{"_initialize_narrow_environment", 0},
        ImportCase{"_initialize_onexit_table", 1},
        ImportCase{"_register_onexit_function", 2},
        ImportCase{"_crt_atexit", 1}, ImportCase{"_crt_at_quick_exit", 1}})
    checkUCRTCallerCleanup(C, Runtime, Locale);
  checkUCRTCallerCleanup({"_configthreadlocale", 1}, Locale, Math);
  checkUCRTCallerCleanup({"__setusermatherr", 1}, Math, Runtime);
}

TEST(RegistrationImportABI, PushedWordBoundsOnlyTheCurrentCalleeRead) {
  enum class Input { Word, ShortPush, NextByte, NextWord, Write, Rebound };
  for (auto Kind : {Input::Word, Input::ShortPush, Input::NextByte,
                    Input::NextWord, Input::Write, Input::Rebound}) {
    SCOPED_TRACE(int(Kind));
    ImportImage F({"GetCurrentThreadId", 0}, false);
    auto &Text = F.Image.Segments.front();
    auto &Code = Text.Data;
    Code.clear();
    if (Kind == Input::Rebound)
      Code.insert(Code.end(), {0xc6, 0x05, 0, 0x30, 0x40, 0, 0});
    if (Kind == Input::ShortPush)
      Code.push_back(0x66);
    Code.insert(Code.end(), {0x6a, 1, 0xe8});
    const size_t Field = Code.size();
    Code.resize(Field + 4);
    writeLE<uint32_t>(Code.data() + Field,
                      ImportImage::StubVA - (ImportImage::TextVA + Field + 4));
    Code.insert(Code.end(),
                {0x83, 0xc4, uint8_t(Kind == Input::ShortPush ? 2 : 4), 0xc3});
    Code.resize(ImportImage::StubVA - ImportImage::TextVA, 0xcc);
    // The cdecl callee accesses [esp+disp8], then calls the live IAT slot.
    uint8_t Disp = Kind == Input::NextByte   ? 5
                   : Kind == Input::NextWord ? 8
                                             : 4;
    Code.insert(Code.end(), {uint8_t(Kind == Input::Write ? 0x89 : 0x8b), 0x44,
                             0x24, Disp, 0xff, 0x15, 0, 0x30, 0x40, 0, 0xc3});
    Text.FileSz = Text.Size = Code.size();
    F.Image.Sections.front().FileSz = F.Image.Sections.front().Size = Text.Size;
    RegistrationCallCalleeIndex Index(F.Image);
    const auto Caller = Index.stackContract(ImportImage::TextVA);
    EXPECT_EQ(bool(Caller), Kind == Input::Word);
    if (Caller) {
      EXPECT_EQ(Caller->StackPopBytes, 0u);
      EXPECT_TRUE(Caller->PreservesImportBindings);
      EXPECT_EQ(Caller->RequiredImports,
                (std::vector<va_t>{ImportImage::IATVA}));
    }
    EXPECT_FALSE(Index.stackContract(ImportImage::StubVA));
  }
}

TEST(RegistrationImportABI, NestedCdeclReadsOnlyLivePushedArguments) {
  enum class Input {
    FourWords,
    Stream,
    InvalidStream,
    Gap,
    Released,
    ShortCleanup,
    Beyond,
    Write
  };
  for (auto Kind :
       {Input::FourWords, Input::Stream, Input::InvalidStream, Input::Gap,
        Input::Released, Input::ShortCleanup, Input::Beyond, Input::Write}) {
    SCOPED_TRACE(int(Kind));
    ImportImage F({"GetCurrentThreadId", 0}, false);
    const bool Getter = Kind == Input::Stream || Kind == Input::InvalidStream;
    if (Getter) {
      auto Stdio = F.Image.Imports.front();
      Stdio.IATAddr += 4;
      Stdio.Name = "__acrt_iob_func";
      Stdio.Module = "api-ms-win-crt-stdio-l1-1-0.dll";
      F.Image.Imports.push_back(Stdio);
      ASSERT_TRUE(F.Image.recordImportStorageSlot(
          Stdio.IATAddr, Stdio.Name, 0,
          ImportStorageEvidence::ImportDirectory));
    }
    auto &Text = F.Image.Segments.front();
    auto &Code = Text.Data;
    Code.clear();
    if (Kind == Input::Gap)
      Code.insert(Code.end(), {0x83, 0xec, 12}); // Reserve without writes.
    else
      Code.insert(Code.end(), {0x51, 0x52, 0x53});
    if (Kind == Input::Released)
      Code.insert(Code.end(), {0x83, 0xc4, 12, 0x83, 0xec, 12});
    if (Getter)
      Code.insert(Code.end(), {0x6a, uint8_t(Kind == Input::Stream ? 1 : 3),
                               0xff, 0x15, 4, 0x30, 0x40, 0, 0x83, 0xc4, 4});
    Code.insert(Code.end(), {0x50, 0xe8});
    const size_t Field = Code.size();
    Code.resize(Field + 4);
    writeLE<uint32_t>(Code.data() + Field,
                      ImportImage::StubVA - (ImportImage::TextVA + Field + 4));
    Code.insert(Code.end(),
                {0x83, 0xc4, uint8_t(Kind == Input::ShortCleanup ? 4 : 16)});
    if (Kind == Input::ShortCleanup)
      Code.insert(Code.end(), {0x83, 0xc4, 12});
    Code.push_back(0xc3);
    Code.resize(ImportImage::StubVA - ImportImage::TextVA, 0xcc);
    // The separately queried child cannot assume that its fourth word exists.
    Code.insert(Code.end(), {uint8_t(Kind == Input::Write ? 0x89 : 0x8b), 0x44,
                             0x24, uint8_t(Kind == Input::Beyond ? 17 : 16),
                             0xff, 0x15, 0, 0x30, 0x40, 0, 0xc3});
    Text.FileSz = Text.Size = Code.size();
    F.Image.Sections.front().FileSz = F.Image.Sections.front().Size = Text.Size;
    RegistrationCallCalleeIndex Index(F.Image);
    EXPECT_FALSE(Index.stackContract(ImportImage::StubVA));
    const auto Caller = Index.stackContract(ImportImage::TextVA);
    EXPECT_EQ(bool(Caller), Kind == Input::FourWords || Kind == Input::Stream);
    if (Caller) {
      EXPECT_EQ(Caller->StackPopBytes, 0u);
      EXPECT_TRUE(Caller->PreservesImportBindings);
      std::vector<va_t> Slots{ImportImage::IATVA};
      if (Getter)
        Slots.push_back(ImportImage::IATVA + 4);
      EXPECT_EQ(Caller->RequiredImports, Slots);
    }
    EXPECT_FALSE(Index.stackContract(ImportImage::StubVA));
  }
}

TEST(RegistrationImportABI, MainArgumentsUseTheirRuntimeAccessors) {
  for (const char *Name : {"__p___argc", "__p___argv"})
    checkUCRTCallerCleanup({Name, 0}, "api-ms-win-crt-runtime-l1-1-0.dll",
                           "api-ms-win-crt-stdio-l1-1-0.dll", true);
  // Requesting the initial environment can trigger lazy initialization.
  checkUCRTCallerCleanup({"_get_initial_narrow_environment", 0},
                         "api-ms-win-crt-runtime-l1-1-0.dll",
                         "api-ms-win-crt-stdio-l1-1-0.dll");
}

TEST(RegistrationImportABI, RequiredSlotsFollowFeasibleOrdinaryBranches) {
  enum class Branch { Unknown, Skips, Reopens };
  for (Branch Path : {Branch::Unknown, Branch::Skips, Branch::Reopens}) {
    SCOPED_TRACE(int(Path));
    ImportImage F({"GetCurrentThreadId", 0}, false);
    auto Other = F.Image.Imports.front();
    Other.Name = "GetCurrentProcessId";
    Other.IATAddr += 4;
    F.Image.Imports.push_back(Other);
    ASSERT_TRUE(F.Image.recordImportStorageSlot(
        Other.IATAddr, Other.Name, 0, ImportStorageEvidence::ImportDirectory));
    // XOR EAX,EAX fixes the branch. MOV EAX,EAX leaves both paths possible.
    // The second import is reached even when the first call is skipped.
    std::vector<uint8_t> Code = {0x31, 0xc0, 0x85, 0xc0, 0x74, 6,
                                 0xff, 0x15, 0,    0x30, 0x40, 0};
    if (Path == Branch::Unknown)
      Code[0] = 0x89;
    if (Path == Branch::Reopens)
      // An unknown ESI can take INC EAX and revisit TEST EAX,EAX.
      Code.insert(Code.end(), {0x85, 0xf6, 0x74, 3, 0x40, 0xeb, 0xef});
    Code.insert(Code.end(), {0xff, 0x15, 4, 0x30, 0x40, 0, 0xc3});
    std::copy(Code.begin(), Code.end(), F.Image.Segments.front().Data.begin());
    const auto Contract =
        RegistrationCallCalleeIndex(F.Image).stackContract(ImportImage::TextVA);
    ASSERT_TRUE(Contract);
    EXPECT_TRUE(Contract->PreservesImportBindings);
    EXPECT_EQ(Contract->StackPopBytes, 0u);
    std::vector<va_t> Required;
    if (Path != Branch::Skips)
      Required.push_back(ImportImage::IATVA);
    Required.push_back(Other.IATAddr);
    EXPECT_EQ(Contract->RequiredImports, Required);
  }
}

TEST(RegistrationImportABI, MainArgumentGettersBoundOnlyTheirOwnWord) {
  struct Case {
    std::vector<uint8_t> Body;
    bool ReadsArgumentCell;
  };
  const Case Cases[] = {
      {{0x8b, 0x30}, true},              // MOV ESI,[EAX]
      {{0xff, 0x30, 0x59}, true},        // PUSH [EAX]; POP ECX
      {{0x8b, 0x30, 0x8b, 0x08}, true},  // Same cell read twice
      {{0x89, 0xc1, 0x8b, 0x31}, true},  // Copy of its address
      {{0x8b, 0x00, 0x8b, 0x30}, false}, // Follow argv itself
      {{0x8b, 0x30, 0x8b, 0x16}, false}, // Follow the loaded ESI
      {{0x66, 0x8b, 0x30}, false},       // Partial word
      {{0x89, 0x30}, false},             // Store to the cell
      {{0xb0, 1, 0x8b, 0x30}, false},    // Rewritten address
      {{0x8b, 0x70, 4}, false},          // Adjacent word
  };
  for (const char *Name : {"__p___argc", "__p___argv"}) {
    for (bool ThroughStub : {false, true}) {
      for (const auto &C : Cases) {
        SCOPED_TRACE(::testing::Message() << Name << '/' << ThroughStub << '/'
                                          << ::testing::PrintToString(C.Body));
        ImportImage F({Name, 0}, ThroughStub);
        F.Image.Imports.front().Module = "api-ms-win-crt-runtime-l1-1-0.dll";
        auto &Code = F.Image.Segments.front().Data;
        // A fresh direct use of the slot after the read needs a live binding.
        auto Next = std::copy(C.Body.begin(), C.Body.end(),
                              Code.begin() + (ThroughStub ? 5 : 6));
        const uint8_t End[] = {0xff, 0x15, 0, 0x30, 0x40, 0, 0x31, 0xc0, 0xc3};
        std::copy(std::begin(End), std::end(End), Next);
        const auto Contract =
            RegistrationCallCalleeIndex(F.Image).stackContract(
                ImportImage::TextVA);
        EXPECT_EQ(bool(Contract), C.ReadsArgumentCell);
        if (Contract) {
          EXPECT_EQ(Contract->StackPopBytes, 0u);
          EXPECT_TRUE(Contract->PreservesImportBindings);
          EXPECT_EQ(Contract->RequiredImports,
                    (std::vector<va_t>{ImportImage::IATVA}));
        }
      }
    }
  }
}

TEST(RegistrationImportABI, StandardStreamAfterAReadNeedsItsCallerWord) {
  for (const uint8_t Offset : {8, 12})
    for (const uint8_t Stream : {1, 3}) {
      SCOPED_TRACE(::testing::Message()
                   << unsigned(Offset) << ' ' << unsigned(Stream));
      ImportImage F({"__acrt_iob_func", 1}, false, true);
      F.Image.Imports.front().Module = "api-ms-win-crt-stdio-l1-1-0.dll";
      // The wrapper reads a caller argument before looking up the UCRT
      // stream. Its explicit MOV ESP,EBP establishes cleanup independently.
      const uint8_t Body[] = {0x55,   0x8b, 0xec, 0x8b, 0x55, Offset, 0x6a,
                              Stream, 0xff, 0x15, 0,    0x30, 0x40,   0,
                              0x83,   0xc4, 4,    0x8b, 0xe5, 0x5d,   0xc3};
      std::copy(std::begin(Body), std::end(Body),
                F.Image.Segments.front().Data.begin());
      RegistrationCallCalleeIndex Callees(F.Image);
      const auto Contract = Callees.stackContract(ImportImage::TextVA);
      ASSERT_TRUE(Contract);
      EXPECT_EQ(Contract->StackPopBytes, 0u);
      EXPECT_EQ(Contract->RequiredImports,
                (std::vector<va_t>{ImportImage::IATVA}));
      EXPECT_FALSE(Contract->StackPopRequiresCallerWord);
      EXPECT_FALSE(Contract->PreservesImportBindings);
      EXPECT_EQ(Contract->PreservesImportBindingsWithCallerWord,
                Offset == 8 && Stream == 1);
    }
}

TEST(RegistrationImportABI, StandardStreamGetterPreservesLiveBindings) {
  struct Case {
    std::vector<uint8_t> Push;
    bool Standard;
  };
  for (const auto &C : {Case{{0x6a, 0}, true}, Case{{0x6a, 1}, true},
                        Case{{0x68, 2, 0, 0, 0}, true}, Case{{0x6a, 3}, false},
                        Case{{0x6a, 0xff}, false},
                        Case{{0x68, 0, 1, 0, 0}, false}, Case{{0x51}, false}}) {
    for (const bool ThroughStub : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << int(C.Push.front()) << ' ' << int(C.Push.back()) << ' '
                   << ThroughStub);
      ImportImage F({"__acrt_iob_func", 1}, ThroughStub, true);
      F.Image.Imports.front().Module = "api-ms-win-crt-stdio-l1-1-0.dll";
      std::vector<uint8_t> Body = C.Push;
      if (ThroughStub) {
        Body.push_back(0xe8);
        const size_t Field = Body.size();
        Body.resize(Field + 4);
        writeLE<uint32_t>(Body.data() + Field,
                          ImportImage::StubVA -
                              (ImportImage::TextVA + Body.size()));
      } else {
        Body.insert(Body.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
      }
      Body.insert(Body.end(), {0x83, 0xc4, 4, 0x31, 0xc0, 0xc3});
      auto &Text = F.Image.Segments.front().Data;
      std::fill_n(Text.begin(), ImportImage::StubVA - ImportImage::TextVA,
                  0xcc);
      std::copy(Body.begin(), Body.end(), Text.begin());
      RegistrationCallCalleeIndex Callees(F.Image);
      const auto Contract = Callees.stackContract(ImportImage::TextVA);
      ASSERT_TRUE(Contract);
      EXPECT_EQ(Contract->StackPopBytes, 0u);
      EXPECT_EQ(Contract->RequiredImports,
                (std::vector<va_t>{ImportImage::IATVA}));
      EXPECT_EQ(Contract->PreservesImportBindings, C.Standard);
      EXPECT_FALSE(registration_abi::preservesRegistrationImportBindings(
          F.Image, ImportImage::IATVA));
    }
  }
}

TEST(RegistrationImportABI, StandardStreamReturnSelectsItsNonnullPath) {
  struct Comparison {
    std::vector<uint8_t> Bytes;
    bool TestsNull;
  };
  const Comparison Checks[] = {
      {{0x85, 0xc0}, true},     // TEST EAX,EAX
      {{0x83, 0xf8, 0}, true},  // CMP EAX,0
      {{0x84, 0xc0}, false},    // TEST AL,AL
      {{0x83, 0xf8, 1}, false}, // CMP EAX,1
  };
  for (const bool ThroughStub : {false, true})
    for (const uint8_t Index : {0, 1, 2, 3})
      for (const auto &Check : Checks) {
        SCOPED_TRACE(::testing::Message()
                     << ThroughStub << ' ' << unsigned(Index) << ' '
                     << ::testing::PrintToString(Check.Bytes));
        ImportImage F({"__acrt_iob_func", 1}, ThroughStub, true);
        F.Image.Imports.front().Module = "api-ms-win-crt-stdio-l1-1-0.dll";
        auto &Code = F.Image.Segments.front().Data;
        Code[1] = Index;
        // JNZ ordinary. If both exits are feasible their RET cleanups disagree.
        const auto Branch =
            std::copy(Check.Bytes.begin(), Check.Bytes.end(),
                      Code.begin() + 2 + (ThroughStub ? 5 : 6) + 3);
        const uint8_t Returns[] = {0x75, 3, 0xc2, 4, 0, 0xc3};
        std::copy(std::begin(Returns), std::end(Returns), Branch);
        const auto Pop = getCheckedX86CalleeStackPop(F.Image, F.Image.Entry);
        EXPECT_EQ(Pop, Index < 3 && Check.TestsNull ? std::optional<uint32_t>{0}
                                                    : std::nullopt);
      }
}

TEST(RegistrationImportABI, OrdinaryWrappersForwardOnlyACommonStreamReturn) {
  constexpr uint8_t ReturnEAX[] = {0xc3};
  constexpr uint8_t ReplaceAL[] = {0xb0, 0, 0xc3};
  // A caller-saved ECX is unknown after the getter. One exit returns NULL.
  constexpr uint8_t Conditional[] = {0x85, 0xc9, 0x75, 2, 0x31, 0xc0, 0xc3};
  for (bool Stub : {false, true})
    for (llvm::ArrayRef<uint8_t> Tail :
         {llvm::ArrayRef<uint8_t>(ReturnEAX),
          llvm::ArrayRef<uint8_t>(ReplaceAL),
          llvm::ArrayRef<uint8_t>(Conditional)}) {
      SCOPED_TRACE(::testing::Message() << Stub << ' ' << Tail.size());
      ImportImage F({"__acrt_iob_func", 1}, Stub, true);
      auto &Image = F.Image;
      Image.Imports.front().Module = "api-ms-win-crt-stdio-l1-1-0.dll";
      auto &Text = Image.Segments.front();
      auto &Bytes = Text.Data;
      Bytes[1] = 1;
      llvm::copy(Tail, Bytes.begin() + 2 + (Stub ? 5 : 6) + 3);
      const auto appendCall = [&](va_t Target) {
        const va_t Address = Text.VA + Bytes.size();
        Bytes.push_back(0xe8);
        Bytes.resize(Bytes.size() + 4);
        writeLE<uint32_t>(Bytes.data() + Bytes.size() - 4,
                          uint32_t(Target - (Address + 5)));
        return Address;
      };
      const va_t Middle = appendCall(Text.VA);
      Bytes.push_back(0xc3);
      const va_t Caller = appendCall(Middle);
      // Only a nonnull EAX selects the zero-pop return.
      Bytes.insert(Bytes.end(), {0x85, 0xc0, 0x75, 3, 0xc2, 4, 0, 0xc3});
      Text.Size = Text.FileSz = Bytes.size();
      Image.Sections.front().Size = Image.Sections.front().FileSz = Text.Size;
      size_t Work = 0;
      RegistrationCallCalleeIndex Index(Image, &Work);
      const auto Forward = Index.stackContract(Middle);
      ASSERT_TRUE(Forward);
      EXPECT_EQ(Forward->RequiredImports,
                (std::vector<va_t>{ImportImage::IATVA}));
      const bool Same = Tail.data() == ReturnEAX;
      const RegistrationStandardStream Expected{ImportImage::IATVA, 1};
      EXPECT_EQ(Forward->StandardStreamReturn,
                Same ? std::optional{Expected} : std::nullopt);
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Caller),
                Same ? std::optional<uint32_t>{0} : std::nullopt);
    }
}

TEST(RegistrationImportABI, ControlFPBindsCurrentRuntimeProvider) {
  for (const char *Module : {"msvcrt.dll", "MSVCR100.DLL"})
    for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Module << ':' << Mutation);
      ImportImage F({"_controlfp_s", 3}, false, true);
      auto &Image = F.Image;
      Image.Imports[0].Module = Module;
      LowOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Addr = F.CallVA;
      Call.Seq = 0;
      Call.addInput(NdVar::cst(ImportImage::IATVA, 4));
      if (Mutation == 1)
        Image.Imports[0].IsDelayImport = true;
      if (Mutation == 2)
        Image.Imports[0].Module = "application.dll";
      if (Mutation == 3) {
        Image.Imports.push_back(Image.Imports[0]);
        Image.Imports.back().Module = "application.dll";
      }
      if (Mutation == 4)
        Image.Segments[1].FileSz = 3;
      if (Mutation == 5)
        ++Call.Addr;
      if (Mutation == 6)
        Image.ImportStorageSlots.at(ImportImage::IATVA).Name = "different";
      if (Mutation == 7)
        Image.Segments[0].Flags =
            Image.Segments[0].Flags | SegmentFlags::Writable;
      if (Mutation == 8)
        Call.Seq = -1;
      if (Mutation == 9)
        Image.Arch = Arch::X64;
      size_t Work = 0;
      EXPECT_EQ(registration_state::isCheckedControlFPCall(Image, Call, Work),
                Mutation == 0);
      EXPECT_EQ(registration_abi::checkedRegistrationImportStackPop(
                    Image, ImportImage::IATVA),
                Mutation == 0 || Mutation == 5 || Mutation == 7 || Mutation == 8
                    ? std::optional<uint32_t>(0)
                    : std::nullopt);
    }
}

TEST(RegistrationImportABI,
     ControlFPVeneerRequiresBothPhysicalInstructionsAndLiveSlot) {
  for (const char *Module : {"msvcrt.dll", "MSVCR100.DLL"})
    for (unsigned Mutation = 0; Mutation != 20; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Module << ':' << Mutation);
      ImportImage F({"_controlfp_s", 3}, true, true);
      auto &Image = F.Image;
      auto &Text = Image.Segments.front();
      Image.Imports[0].Module = Module;
      constexpr size_t StubOffset = ImportImage::StubVA - ImportImage::TextVA;
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = F.CallVA;
      Call.Seq = 0;
      Call.addInput(NdVar::cst(ImportImage::StubVA, 4));
      if (Mutation == 1)
        ++Call.Addr;
      if (Mutation == 2)
        ++Call.Inputs[0].Offset;
      if (Mutation == 3)
        Text.Data[StubOffset + 1] = 0x15;
      if (Mutation == 4)
        writeLE<uint32_t>(Text.Data.data() + StubOffset + 2,
                          ImportImage::IATVA + 4);
      if (Mutation == 5)
        Text.Flags = Text.Flags | SegmentFlags::Writable;
      if (Mutation == 6)
        Image.Imports[0].IsDelayImport = true;
      if (Mutation == 7)
        Image.Imports[0].Module = "application.dll";
      if (Mutation == 8)
        Image.ConflictingImportStorageSlots.insert(ImportImage::IATVA);
      if (Mutation == 9)
        Text.FileSz = StubOffset + 5;
      if (Mutation == 10)
        Call.Seq = -1;
      if (Mutation == 11)
        Call.addInput(NdVar::cst(0, 4));
      if (Mutation == 12)
        Call.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (Mutation == 13)
        Call.Inputs[0].Offset = uint64_t(UINT32_MAX) + 1;
      if (Mutation == 15)
        Text.Data[StubOffset] = 0xe9;
      if (Mutation == 16)
        Text.Data[F.CallVA - ImportImage::TextVA] = 0x9a;
      if (Mutation == 17)
        Image.Arch = Arch::X64;
      if (Mutation == 18)
        Image.Bits = Bitness::Bits64;
      if (Mutation == 19)
        Image.Format = BinaryFormat::ELF;
      size_t Work = Mutation == 14 ? limits::kMaxRegistrationEHStateWork : 0;
      EXPECT_EQ(registration_state::isCheckedControlFPCall(Image, Call, Work),
                Mutation == 0);
      EXPECT_LE(Work, limits::kMaxRegistrationEHStateWork);
      LowFunc Caller;
      Caller.Entry = ImportImage::TextVA;
      auto &Block = Caller.Blocks.emplace_back();
      Block.StartAddr = Caller.Entry;
      Block.EndAddr = F.CallVA + 5;
      Block.Ops.push_back(Call);
      auto &States = Caller.RegistrationStates.emplace();
      States.Complete = States.CallbackStatesComplete = true;
      States.RegistrationLifetimeComplete = States.HasBoundSEHCallees = true;
      auto &Receipt = States.SEHBoundCalls.emplace_back();
      Receipt.CalleeKind = RegistrationSEHBoundCall::Kind::ControlFP;
      Receipt.Address = Call.Addr;
      Receipt.OpSeq = Call.Seq;
      Receipt.TargetVA = Call.Inputs[0].Offset;
      EXPECT_EQ(hasCallerCleanupRegistrationABI(Caller, Image),
                Mutation == 0 || Mutation == 14);
    }
}

TEST(RegistrationImportABI, StartupCleanupRequiresCurrentProviderAndStorage) {
  for (const auto &C : StartupImports)
    for (bool ThroughStub : {false, true})
      for (unsigned Mutation = 0; Mutation != 23; ++Mutation) {
        SCOPED_TRACE(::testing::Message()
                     << C.Name << ' ' << ThroughStub << ' ' << Mutation);
        ImportImage F(C, ThroughStub);
        auto &Image = F.Image;
        auto &Text = Image.Segments[0];
        auto &Data = Image.Segments[1];
        if (Mutation == 1)
          Image.Imports[0].Module = "kernel32.DLL";
        if (Mutation == 2)
          Image.Imports[0].Module = "custom.dll";
        if (Mutation == 3)
          Image.Imports[0].IsDelayImport = true;
        if (Mutation == 4)
          Image.ConflictingImportStorageSlots.insert(ImportImage::IATVA);
        if (Mutation == 5)
          Image.ImportStorageSlots.at(ImportImage::IATVA).Addend = 4;
        if (Mutation == 6)
          Data.FileSz = 3;
        if (Mutation == 7)
          Image.Sections.pop_back();
        if (Mutation == 8) {
          Image.Imports.push_back(Image.Imports[0]);
          Image.Imports.back().Module = "custom.dll";
        }
        if (Mutation == 9)
          Image.ImportStorageSlots.at(ImportImage::IATVA).Name = "different";
        if (Mutation == 10)
          Image.ImportStorageSlots.at(ImportImage::IATVA).Evidence =
              ImportStorageEvidence::PointerTable;
        if (Mutation == 11)
          Image.Arch = Arch::X64;
        if (Mutation == 12)
          Image.Bits = Bitness::Bits64;
        if (Mutation == 13)
          Image.Format = BinaryFormat::ELF;
        if (Mutation == 14)
          Text.Data[0] = Text.Data[1] = 0x90; // Missing argument push.
        if (Mutation == 15) {
          const size_t Return = F.CallVA - Text.VA + (ThroughStub ? 5 : 6);
          Text.Data[Return] = 0x83;
          Text.Data[Return + 1] = 0xc4;
          Text.Data[Return + 2] = 4; // Caller also pops one argument.
          Text.Data[Return + 3] = 0xc3;
        }
        if (Mutation == 16) {
          Image.Imports[0].Name += "_unchecked";
          Image.ImportStorageSlots.at(ImportImage::IATVA).Name =
              Image.Imports[0].Name;
        }
        if (Mutation == 17)
          Image.Segments.push_back(Data);
        if (Mutation == 18)
          Image.Imports[0].IATAddr += 4;
        if (Mutation == 19)
          Text.Flags = Text.Flags | SegmentFlags::Writable;
        if (Mutation == 20) {
          Image.Imports.push_back(Image.Imports[0]);
          Image.Imports.back().IsDelayImport = true;
        }
        if (Mutation == 21)
          Image.Imports[0].Module = "ntdll.dll";
        if (Mutation == 22) {
          const size_t Field = ThroughStub ? ImportImage::StubVA - Text.VA + 2
                                           : F.CallVA - Text.VA + 2;
          writeLE<uint32_t>(Text.Data.data() + Field, ImportImage::IATVA + 4);
        }
        EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
                  Mutation < 2 ? std::optional<uint32_t>{0} : std::nullopt);
        EXPECT_EQ(registration_abi::preservesRegistrationImportBindings(
                      Image, ImportImage::IATVA),
                  (llvm::StringRef(C.Name) == "DecodePointer" ||
                   llvm::StringRef(C.Name) == "EncodePointer") &&
                      (Mutation < 2 || Mutation == 14 || Mutation == 15 ||
                       Mutation == 19 || Mutation == 22));
        // Stack balance grants neither a private object borrow nor memory
        // initialization, even when the imported routine writes its arguments.
        EXPECT_FALSE(getCheckedX86RegistrationObjectCalleeABI(
            Image, ImportImage::TextVA));
        EXPECT_FALSE(getCheckedX86RegistrationInitializerCalleeABI(
            Image, ImportImage::TextVA));
      }
}

TEST(RegistrationImportABI, FeatureQueryPreservesItsCurrentBinding) {
  for (bool ThroughStub : {false, true})
    for (uint8_t Feature : {10, 23, 255}) {
      SCOPED_TRACE(::testing::Message() << ThroughStub << ' ' << int(Feature));
      ImportImage F({"IsProcessorFeaturePresent", 1}, ThroughStub);
      F.Image.Segments.front().Data[1] = Feature;
      const va_t Field = (ThroughStub ? ImportImage::StubVA : F.CallVA) + 2;
      F.Image.BaseRelocations = {{Field, 3}};
      auto Effect =
          RegistrationCallCalleeIndex(F.Image).stackContract(F.Image.Entry);
      ASSERT_TRUE(Effect);
      EXPECT_EQ(Effect->StackPopBytes, 0u);
      EXPECT_EQ(Effect->PreservesImportBindings, Feature != 255);
      EXPECT_FALSE(registration_abi::preservesRegistrationImportBindings(
          F.Image, ImportImage::IATVA));
      F.Image.BaseRelocations.clear();
      Effect =
          RegistrationCallCalleeIndex(F.Image).stackContract(F.Image.Entry);
      EXPECT_FALSE(Effect && Effect->PreservesImportBindings);
    }
}

TEST(RegistrationImportABI, CPUQueriesDiscardOverwrittenStackCoordinates) {
  for (const bool Cpuid : {false, true})
    for (const uint8_t Reg : {0, 1, 2, 3, 6}) {
      SCOPED_TRACE(::testing::Message() << Cpuid << ' ' << int(Reg));
      ImportImage F({"GetCurrentThreadId", 0}, false);
      // Save ESP in a GPR, allocate a word, query the CPU, then restore ESP
      // from the saved register. CPUID writes EAX/ECX/EDX/EBX; XGETBV writes
      // EAX/EDX. Both leave ESI intact on ordinary continuation.
      std::vector<uint8_t> Body = {0x8b, uint8_t(0xc4 | Reg << 3), 0x83, 0xec,
                                   4};
      uint8_t Restore = Reg;
      if (Cpuid) {
        Body.insert(Body.end(), {0x53, 0x0f, 0xa2});
        if (Reg == 3) {
          // Consume the CPU's EBX result before restoring the saved EBX.
          Body.insert(Body.end(), {0x89, 0xda});
          Restore = 2;
        }
        Body.push_back(0x5b);
      } else {
        Body.insert(Body.end(), {0x0f, 0x01, 0xd0});
      }
      Body.insert(Body.end(), {0x8b, uint8_t(0xe0 | Restore), 0xc3});
      std::copy(Body.begin(), Body.end(),
                F.Image.Segments.front().Data.begin());
      const auto Effect =
          RegistrationCallCalleeIndex(F.Image).stackContract(F.Image.Entry);
      const bool Preserved = Reg == 6 || (!Cpuid && (Reg == 1 || Reg == 3));
      ASSERT_EQ(bool(Effect), Preserved);
      if (Effect) {
        EXPECT_EQ(Effect->StackPopBytes, 0u);
        EXPECT_FALSE(Effect->PreservesImportBindings);
      }
    }
}

TEST(RegistrationImportABI, StackCleanupCannotAuthorizeDispatchOrObservation) {
  using namespace registration_state;
  for (const auto &C :
       {ImportCase{"RaiseException", 4}, ImportCase{"HeapSetInformation", 4},
        ImportCase{"malloc", 4}, ImportCase{"_initterm", 2},
        ImportCase{"_initterm_e", 2}, ImportCase{"_lock", 1},
        ImportCase{"_unlock", 1}, ImportCase{"_onexit", 1},
        ImportCase{"__set_app_type", 1}, ImportCase{"__setusermatherr", 1},
        ImportCase{"_configthreadlocale", 1},
        ImportCase{"IsProcessorFeaturePresent", 1},
        ImportCase{"SetUnhandledExceptionFilter", 1}}) {
    SCOPED_TRACE(C.Name);
    const bool IsRaise = llvm::StringRef(C.Name) == "RaiseException";
    const bool IsCRT = llvm::StringRef(C.Name) == "malloc" ||
                       llvm::StringRef(C.Name) == "_initterm" ||
                       llvm::StringRef(C.Name) == "_initterm_e" ||
                       llvm::StringRef(C.Name) == "_lock" ||
                       llvm::StringRef(C.Name) == "_unlock" ||
                       llvm::StringRef(C.Name) == "_onexit" ||
                       llvm::StringRef(C.Name) == "__set_app_type" ||
                       llvm::StringRef(C.Name) == "__setusermatherr" ||
                       llvm::StringRef(C.Name) == "_configthreadlocale";
    ImportImage F(C, false, IsCRT);
    if (IsCRT)
      F.Image.Imports[0].Module = "msvcrt.dll";
    EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA),
              std::optional<uint32_t>{0});
    FrameState State;
    State.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(-64);
    for (unsigned I = 0; I != C.Arguments; ++I)
      State.store(-64 + I * 4, 4, FrameValue::constant(0));
    LowOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.Addr = F.CallVA;
    Call.Seq = 0;
    Call.addInput(NdVar::cst(ImportImage::IATVA, 4));
    EXPECT_EQ(
        registration_abi::hasClosedRegistrationRaise(F.Image, Call, State),
        IsRaise);
    EXPECT_EQ(hasCallerCleanupRegistrationABI(F.caller(), F.Image), IsRaise);
  }
}

TEST(RegistrationImportABI, LegacyCRTCallsRetainTheirCallerStackCleanup) {
  for (const auto &C :
       {ImportCase{"_initterm", 2}, ImportCase{"_initterm_e", 2},
        ImportCase{"_lock", 1}, ImportCase{"_unlock", 1},
        ImportCase{"_onexit", 1}, ImportCase{"__set_app_type", 1},
        ImportCase{"__setusermatherr", 1},
        ImportCase{"_configthreadlocale", 1}})
    for (const char *Module : {"msvcrt.dll", "MSVCR100.DLL"})
      for (bool ThroughStub : {false, true})
        for (unsigned Mutation = 0; Mutation != 13; ++Mutation) {
          SCOPED_TRACE(::testing::Message() << C.Name << ' ' << Module << ' '
                                            << ThroughStub << ' ' << Mutation);
          ImportImage F(C, ThroughStub, true);
          auto &Image = F.Image;
          Image.Imports[0].Module = Module;
          if (Mutation == 1)
            Image.Imports[0].Module = "kernel32.dll";
          if (Mutation == 2)
            Image.Imports[0].IsDelayImport = true;
          if (Mutation == 3)
            Image.Segments[1].FileSz = 3;
          if (Mutation == 4)
            Image.ImportStorageSlots.at(ImportImage::IATVA).Evidence =
                ImportStorageEvidence::PointerTable;
          if (Mutation == 5) {
            Image.Imports.push_back(Image.Imports[0]);
            Image.Imports.back().Module = "unproved.dll";
          }
          if (Mutation == 6)
            Image.Segments[0].Flags =
                Image.Segments[0].Flags | SegmentFlags::Writable;
          if (Mutation == 7) {
            const va_t Address = ThroughStub ? ImportImage::StubVA : F.CallVA;
            writeLE<uint32_t>(Image.Segments[0].Data.data() + Address -
                                  ImportImage::TextVA + 2,
                              ImportImage::IATVA + 4);
          }
          if (Mutation == 8) {
            Image.Imports[0].Name += "@" + std::to_string(C.Arguments * 4);
            Image.ImportStorageSlots.at(ImportImage::IATVA).Name =
                Image.Imports[0].Name;
          }
          if (Mutation == 9 || Mutation == 10) {
            const size_t Cleanup =
                F.CallVA - ImportImage::TextVA + (ThroughStub ? 5 : 6);
            // Missing or partial caller cleanup must not become stdcall.
            Image.Segments[0].Data[Cleanup + 2] =
                Mutation == 9 ? 0 : uint8_t(C.Arguments * 2);
          }
          if (Mutation == 11)
            Image.Arch = Arch::X64;
          if (Mutation == 12) {
            Image.Imports[0].Name += "_m";
            Image.ImportStorageSlots.at(ImportImage::IATVA).Name =
                Image.Imports[0].Name;
          }
          EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
                    Mutation == 0 ? std::optional<uint32_t>{0} : std::nullopt);
          // CRT locks and callback registration are not private constructor
          // borrows. Stack balance grants no callback or unwind effect.
          EXPECT_FALSE(getCheckedX86RegistrationObjectCalleeABI(
              Image, ImportImage::TextVA));
          EXPECT_FALSE(getCheckedX86RegistrationInitializerCalleeABI(
              Image, ImportImage::TextVA));
          EXPECT_FALSE(registration_abi::isCheckedRegistrationRaiseSlot(
              Image, ImportImage::IATVA));
          if (Mutation == 0) {
            Decoder Dec;
            ASSERT_TRUE(Dec.init(Image));
            const auto Function = CFGBuilder().buildIntegerFrameProof(
                Image, Dec, ImportImage::TextVA, "legacy-crt-call");
            RegistrationCallCalleeIndex Index(Image);
            const auto Contracts = Index.stackContracts(Function);
            ASSERT_TRUE(Contracts);
            ASSERT_EQ(Contracts->size(), 1u);
            EXPECT_EQ(Contracts->front().StackPopBytes, 0u);
            EXPECT_EQ(Contracts->front().Indirect, !ThroughStub);
          }
        }
}

TEST(RegistrationImportABI, CachedImportTargetsKeepOnlyTheirReturningStackABI) {
  for (uint8_t Register : {0, 1, 2, 3, 6, 7})
    for (bool CallerCleanup : {false, true})
      for (unsigned Mutation = 0; Mutation != 22; ++Mutation) {
        SCOPED_TRACE(::testing::Message() << unsigned(Register) << ' '
                                          << CallerCleanup << ' ' << Mutation);
        ImportImage F({CallerCleanup ? "_initterm_e" : "DecodePointer",
                       CallerCleanup ? 2u : 1u},
                      false, CallerCleanup);
        auto &Image = F.Image;
        if (CallerCleanup)
          Image.Imports[0].Module = "msvcr100.dll";
        auto &Text = Image.Segments[0];
        auto &Bytes = Text.Data;
        Bytes.clear();
        const auto StoreSlot = [&] {
          Bytes.insert(Bytes.end(), {0xc7, 0x05, 0, 0x30, 0x40, 0, 0, 0, 0, 0});
        };
        const auto OpaqueCall = [&] {
          Bytes.push_back(0xe8);
          const size_t Field = Bytes.size();
          Bytes.resize(Field + 4);
          writeLE<uint32_t>(Bytes.data() + Field,
                            ImportImage::StubVA - (Text.VA + Field + 4));
        };
        const auto ImportCall = [&] {
          for (unsigned I = 0; I != (CallerCleanup ? 2u : 1u); ++I)
            Bytes.insert(Bytes.end(), {0x6a, 0});
          Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
          if (CallerCleanup)
            Bytes.insert(Bytes.end(), {0x83, 0xc4, 8});
        };
        if (Mutation == 6)
          StoreSlot();
        if (Mutation == 16)
          ImportCall();
        if (Mutation == 8)
          Bytes.insert(Bytes.end(), {0x89, 0x01}); // Unknown memory alias.
        if (Mutation == 9)
          OpaqueCall();
        if (Mutation == 19)
          Bytes.insert(Bytes.end(), {0x64, 0x89, 0x01});
        if (Mutation == 21)
          Bytes.push_back(0x66);
        if (Mutation == 20 || Mutation == 21)
          Bytes.insert(Bytes.end(), {0x64, 0x89, 0x15, 0, 0, 0, 0});
        if (Mutation == 3)
          Bytes.push_back(0x66); // A partial target load is not a pointer.
        Bytes.insert(Bytes.end(),
                     {0x8b, uint8_t(0x05 + Register * 8),
                      uint8_t(Mutation == 5 ? 4 : 0), 0x30, 0x40, 0});
        if (Mutation == 4)
          Bytes.insert(Bytes.end(), {0x66, uint8_t(0xb8 + Register), 0, 0});
        if (Mutation == 7)
          StoreSlot(); // The cached pointer remains the earlier value.
        if (Mutation == 10 || Mutation == 14)
          OpaqueCall();
        if (Mutation == 17)
          StoreSlot();
        if (Mutation == 18)
          ImportCall();
        if (Mutation == 13 || Mutation == 17 || Mutation == 18)
          ImportCall();
        uint8_t CallRegister = Register;
        if (Mutation == 15) {
          CallRegister = Register == 3 ? 6 : 3;
          Bytes.insert(Bytes.end(),
                       {0x89, uint8_t(0xc0 + Register * 8 + CallRegister)});
        }
        if (Mutation == 11 || Mutation == 12) {
          Bytes.insert(Bytes.end(), {0x85, 0xc0, 0x74, 0x02});
          Bytes.insert(Bytes.end(),
                       Mutation == 11
                           ? std::initializer_list<uint8_t>{0x90, 0x90}
                           : std::initializer_list<uint8_t>{
                                 0x31, uint8_t(0xc0 + Register * 9)});
        }
        for (unsigned I = 0; I != (CallerCleanup ? 2u : 1u); ++I)
          Bytes.insert(Bytes.end(), {0x6a, 0});
        Bytes.insert(Bytes.end(), {0xff, uint8_t(0xd0 + CallRegister)});
        if (CallerCleanup)
          Bytes.insert(Bytes.end(), {0x83, 0xc4, 8});
        Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
        ASSERT_LT(Bytes.size(), ImportImage::StubVA - Text.VA);
        Bytes.resize(ImportImage::StubVA - Text.VA, 0xcc);
        if (Mutation == 14)
          Bytes.insert(Bytes.end(), {0x31, uint8_t(0xc0 + Register * 9)});
        // A plain RET now has its own binding-preservation proof. Keep this
        // helper opaque through an actual unknown memory read instead.
        if (Mutation == 9 || Mutation == 10)
          Bytes.insert(Bytes.end(), {0x8b, 0x00});
        Bytes.push_back(0xc3);
        Text.Size = Text.FileSz = Bytes.size();
        Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
        if (Mutation == 1)
          Image.Imports[0].Module = "unproved.dll";
        if (Mutation == 2)
          Image.Imports[0].IsDelayImport = true;
        const bool Valid =
            Mutation == 0 || Mutation == 7 || Mutation == 11 ||
            Mutation == 15 || Mutation == 20 ||
            (Mutation == 13 && Register >= 3) ||
            (!CallerCleanup &&
             (Mutation == 16 || (Mutation == 18 && Register >= 3)));
        EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
                  Valid ? std::optional<uint32_t>{0} : std::nullopt);
        EXPECT_FALSE(getCheckedX86RegistrationObjectCalleeABI(
            Image, ImportImage::TextVA));
        EXPECT_FALSE(getCheckedX86RegistrationInitializerCalleeABI(
            Image, ImportImage::TextVA));
      }
}

TEST(RegistrationImportABI, CachedImportsNeedEveryInvokedSlotBinding) {
  for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
    SCOPED_TRACE(Mutation);
    ImportImage F({"DecodePointer", 1}, false);
    auto &Image = F.Image;
    auto Second = Image.Imports[0];
    Second.Name = "Sleep";
    Second.IATAddr += 4;
    Image.Imports.push_back(Second);
    ASSERT_TRUE(
        Image.recordImportStorageSlot(Second.IATAddr, Second.Name, 0,
                                      ImportStorageEvidence::ImportDirectory));
    Image.Segments[1].Data.resize(12);
    Image.Segments[1].Size = Image.Segments[1].FileSz = 12;
    Image.Sections[1].Size = Image.Sections[1].FileSz = 12;
    auto &Text = Image.Segments[0];
    auto &Bytes = Text.Data;
    Bytes.clear();
    const auto ComputedStore = [&] {
      // Build 0x403004 from immutable scalar immediates rather than an
      // absolute relocatable operand; the stack proof retains this address.
      Bytes.insert(Bytes.end(), {0x31, 0xd2, 0x83, 0xc2, 0x40, 0xc1, 0xe2, 8,
                                 0x83, 0xc2, 0x30, 0xc1, 0xe2, 8,    0x83, 0xc2,
                                 4,    0xc7, 2,    0,    0,    0,    0});
    };
    const auto Store = [&] {
      Bytes.insert(Bytes.end(), {0xc7, 0x05, uint8_t(Mutation == 4 ? 8 : 4),
                                 0x30, 0x40, 0, 0, 0, 0, 0});
    };
    if (Mutation == 1)
      Store();
    if (Mutation == 5)
      ComputedStore();
    Bytes.insert(Bytes.end(), {0x8b, 0x35, 0, 0x30, 0x40, 0});
    if (Mutation == 2 || Mutation == 4)
      Store();
    if (Mutation == 6)
      ComputedStore();
    Bytes.insert(Bytes.end(), {0x6a, 0, 0xff, 0x15, 4, 0x30, 0x40, 0});
    if (Mutation == 3)
      Store();
    Bytes.insert(Bytes.end(), {0x6a, 0, 0xff, 0xd6, 0x31, 0xc0, 0xc3});
    Text.Size = Text.FileSz = Bytes.size();
    Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
    EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
              Mutation == 0 || Mutation == 3 || Mutation == 4
                  ? std::optional<uint32_t>{0}
                  : std::nullopt);
  }
}

TEST(RegistrationImportABI, RelocatedStoresRetainExactImportAliasBounds) {
  for (uint32_t Slide : {0u, 0x17c00000u})
    for (unsigned Form = 0; Form != 3; ++Form)
      for (unsigned Offset : {0u, 1u, 3u, 4u, 8u})
        for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
          SCOPED_TRACE(::testing::Message() << Slide << ' ' << Form << ' '
                                            << Offset << ' ' << Mutation);
          ImportImage F({"Sleep", 1}, false);
          auto &Image = F.Image;
          Image.Base += Slide;
          Image.Entry += Slide;
          for (auto &Segment : Image.Segments)
            Segment.VA += Slide;
          for (auto &Section : Image.Sections)
            Section.VA += Slide;
          const va_t Slot = ImportImage::IATVA + Slide;
          Image.Imports[0].IATAddr = Slot;
          Image.ImportStorageSlots.clear();
          ASSERT_TRUE(Image.recordImportStorageSlot(
              Slot, "Sleep", 0, ImportStorageEvidence::ImportDirectory));
          auto &Data = Image.Segments[1];
          Data.Data.resize(16);
          Data.Size = Data.FileSz = Data.Data.size();
          Image.Sections[1].Size = Image.Sections[1].FileSz = Data.Size;
          auto &Text = Image.Segments[0];
          auto &Bytes = Text.Data;
          Bytes.clear();
          if (Form == 0)
            Bytes.insert(Bytes.end(), {0xc7, 0x05}); // mov [address], 0
          else
            Bytes.push_back(0xba); // mov edx, address
          const size_t Field = Bytes.size();
          Bytes.resize(Field + 4);
          const uint32_t Address = Slot + Offset - (Form == 2 ? 4 : 0);
          writeLE<uint32_t>(Bytes.data() + Field, Address);
          if (Form == 2)
            Bytes.insert(Bytes.end(), {0x83, 0xc2, 4});
          if (Form != 0)
            Bytes.insert(Bytes.end(), {0xc7, 2}); // mov [edx], 0
          Bytes.insert(Bytes.end(), {0, 0, 0, 0, 0x6a, 0, 0xff, 0x15});
          const size_t CallField = Bytes.size();
          Bytes.resize(CallField + 4);
          writeLE<uint32_t>(Bytes.data() + CallField, Slot);
          Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
          Text.Size = Text.FileSz = Bytes.size();
          Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
          Image.BaseRelocations = {{Text.VA + Field, 3}};
          Image.DataAddressRelocOperands[Text.VA + Field] = {Address, Address,
                                                             4, Data.VA};
          if (Mutation == 1)
            Image.BaseRelocations.push_back(Image.BaseRelocations.front());
          if (Mutation == 2)
            Image.BaseRelocations[0].Type = 10;
          if (Mutation == 3)
            Image.DataAddressRelocOperands.at(Text.VA + Field).TargetVA += 4;
          EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Text.VA),
                    Mutation == 0 && Offset >= 4 ? std::optional<uint32_t>{0}
                                                 : std::nullopt);
        }
}

TEST(RegistrationImportABI, DirectCleanupNeedsTheInvokedImportBinding) {
  for (unsigned Form = 0; Form != 3; ++Form)
    for (bool Overwrite : {false, true}) {
      SCOPED_TRACE(Form);
      SCOPED_TRACE(Overwrite);
      ImportImage F({"Sleep", 1}, Form != 0);
      auto &Image = F.Image;
      auto &Text = Image.Segments[0];
      auto &Bytes = Text.Data;
      Bytes.clear();
      if (Overwrite)
        Bytes.insert(Bytes.end(),
                     {0xc7, 0x05, 0, 0x30, 0x40, 0, 0x36, 0x10, 0x40, 0});
      // A replacement RET leaves the argument in place. Copying the caller
      // PC here makes the wrapper return with the wrong ESP, not just fault.
      Bytes.insert(Bytes.end(), {0xff, 0x34, 0x24});
      if (Form) {
        const auto CallVA = Text.VA + Bytes.size();
        Bytes.push_back(0xe8);
        const auto Field = Bytes.size();
        Bytes.resize(Field + 4);
        writeLE<uint32_t>(Bytes.data() + Field, ImportImage::StubVA +
                                                    (Form == 2 ? 16 : 0) -
                                                    (CallVA + 5));
      } else
        Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
      Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
      Bytes.resize(ImportImage::StubVA - Text.VA, 0xcc);
      Bytes.insert(Bytes.end(), {0xff, 0x25, 0, 0x30, 0x40, 0, 0xc3});
      if (Form == 2) {
        Bytes.resize(ImportImage::StubVA + 16 - Text.VA, 0xcc);
        Bytes.insert(Bytes.end(), {0xff, 0x74, 0x24, 4, 0xe8});
        const auto Field = Bytes.size();
        Bytes.resize(Field + 4);
        writeLE<uint32_t>(Bytes.data() + Field,
                          ImportImage::StubVA - (Text.VA + Field + 4));
        Bytes.insert(Bytes.end(), {0xc2, 4, 0});
      }
      Text.Size = Text.FileSz = Bytes.size();
      Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
                Overwrite ? std::nullopt : std::optional<uint32_t>{0});
      RegistrationCallCalleeIndex Index(Image);
      const auto Contracts = Index.stackContracts(F.caller());
      ASSERT_TRUE(Contracts);
      if (Overwrite)
        EXPECT_TRUE(Contracts->empty());
      else {
        ASSERT_EQ(Contracts->size(), 1u);
        EXPECT_EQ(Contracts->front().RequiredImports,
                  (std::vector<va_t>{ImportImage::IATVA}));
      }
    }
}

TEST(RegistrationImportABI, PointerTransformsRetainOnlyLiveImportBindings) {
  for (const auto *Name : {"DecodePointer", "EncodePointer", "Sleep"})
    for (unsigned Form = 0; Form != 3; ++Form)
      for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
        SCOPED_TRACE(::testing::Message()
                     << Name << ' ' << Form << ' ' << Mutation);
        ImportImage F({Name, 1}, false);
        auto &Image = F.Image;
        auto &Text = Image.Segments[0];
        auto &Bytes = Text.Data;
        Bytes.clear();
        const auto Store = [&] {
          Bytes.insert(Bytes.end(), {0xc7, 0x05, 0, 0x30, 0x40, 0, 0, 0, 0, 0});
        };
        const auto Invoke = [&] {
          Bytes.insert(Bytes.end(), {0x6a, 0});
          if (Form == 2) {
            const auto CallVA = Text.VA + Bytes.size();
            Bytes.push_back(0xe8);
            const auto Field = Bytes.size();
            Bytes.resize(Field + 4);
            writeLE<uint32_t>(Bytes.data() + Field,
                              ImportImage::StubVA - (CallVA + 5));
          } else
            Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
        };
        if (Mutation == 1)
          Store();
        Invoke();
        if (Mutation == 2)
          Store();
        if (Mutation == 3) {
          const auto CallVA = Text.VA + Bytes.size();
          Bytes.push_back(0xe8);
          const auto Field = Bytes.size();
          Bytes.resize(Field + 4);
          writeLE<uint32_t>(Bytes.data() + Field,
                            ImportImage::StubVA + 6 - (CallVA + 5));
        }
        if (Form == 1)
          Bytes.insert(Bytes.end(),
                       {0x8b, 0x35, 0, 0x30, 0x40, 0, 0x6a, 0, 0xff, 0xd6});
        else
          Invoke();
        Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
        ASSERT_LE(Bytes.size(), ImportImage::StubVA - Text.VA);
        Bytes.resize(ImportImage::StubVA - Text.VA, 0xcc);
        Bytes.insert(Bytes.end(),
                     {0xff, 0x25, 0, 0x30, 0x40, 0, 0x8b, 0x00, 0xc3});
        Text.Size = Text.FileSz = Bytes.size();
        Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
        if (Mutation == 4)
          Image.Imports[0].Module = "unproved.dll";
        if (Mutation == 5)
          Image.Imports[0].IsDelayImport = true;
        const bool Valid = Mutation == 0 && llvm::StringRef(Name) != "Sleep";
        EXPECT_EQ(getCheckedX86CalleeStackPop(Image, ImportImage::TextVA),
                  Valid ? std::optional<uint32_t>{0} : std::nullopt);
        Decoder Dec;
        ASSERT_TRUE(Dec.init(Image));
        const auto Function = CFGBuilder().buildIntegerFrameProof(
            Image, Dec, ImportImage::TextVA, "import-effects");
        RegistrationCallCalleeIndex Index(Image);
        const auto Contracts = Index.stackContracts(Function);
        ASSERT_TRUE(Contracts);
        for (const auto &Contract : *Contracts) {
          if (Contract.Target !=
              (Form == 2 ? ImportImage::StubVA : ImportImage::IATVA))
            continue;
          EXPECT_EQ(Contract.ImportVeneer, Form == 2);
          EXPECT_EQ(Contract.PreservesImportBindings,
                    llvm::StringRef(Name) != "Sleep");
        }
        EXPECT_FALSE(getCheckedX86RegistrationObjectCalleeABI(
            Image, ImportImage::TextVA));
        EXPECT_FALSE(getCheckedX86RegistrationInitializerCalleeABI(
            Image, ImportImage::TextVA));
      }
}

TEST(RegistrationImportABI, ImportVeneersPreserveCachedNonvolatileTargets) {
  for (const auto *Name : {"DecodePointer", "Sleep", "_lock"})
    for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Name << ' ' << Mutation);
      const bool CallerCleanup = llvm::StringRef(Name) == "_lock";
      ImportImage F({Name, 1}, false, CallerCleanup);
      if (CallerCleanup)
        F.Image.Imports[0].Module = "msvcr100.dll";
      auto &Text = F.Image.Segments[0];
      auto &Bytes = Text.Data;
      Bytes = {0x8b, 0x35, 0, 0x30, 0x40, 0};
      if (Mutation == 1)
        Bytes.insert(Bytes.end(), {0xc7, 0x05, 0, 0x30, 0x40, 0, 0, 0, 0, 0});
      Bytes.insert(Bytes.end(), {0x6a, 0, 0xe8});
      const auto Field = Bytes.size();
      Bytes.resize(Field + 4);
      writeLE<uint32_t>(Bytes.data() + Field,
                        ImportImage::StubVA - (Text.VA + Field + 4));
      if (CallerCleanup)
        Bytes.insert(Bytes.end(), {0x83, 0xc4, 4});
      Bytes.insert(Bytes.end(), {0x6a, 0, 0xff, 0xd6});
      if (CallerCleanup)
        Bytes.insert(Bytes.end(), {0x83, 0xc4, 4});
      Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
      Bytes.resize(ImportImage::StubVA - Text.VA, 0xcc);
      if (Mutation == 2)
        Bytes.insert(Bytes.end(), {0x31, 0xf6, 0xc2, 4, 0});
      else
        Bytes.insert(Bytes.end(), {0xff, 0x25, 0, 0x30, 0x40, 0});
      Text.Size = Text.FileSz = Bytes.size();
      F.Image.Sections[0].Size = F.Image.Sections[0].FileSz = Text.Size;
      if (Mutation == 3)
        Text.Flags = Text.Flags | SegmentFlags::Writable;
      EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA),
                Mutation == 0 ? std::optional<uint32_t>{0} : std::nullopt);
    }
}

TEST(RegistrationImportABI, CachedLoadReceiptsBindCurrentBytesAndLowIR) {
  for (bool AccumulatorForm : {false, true})
    for (unsigned Mutation = 0; Mutation != 24; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << AccumulatorForm << ' ' << Mutation);
      ImportImage F({"DecodePointer", 1}, false);
      auto &Image = F.Image;
      auto &Text = Image.Segments[0];
      Text.Data = AccumulatorForm
                      ? std::vector<uint8_t>{0xa1, 0, 0x30, 0x40, 0}
                      : std::vector<uint8_t>{0x8b, 0x35, 0, 0x30, 0x40, 0};
      Text.Data.insert(Text.Data.end(),
                       {0x6a, 0, 0xff, uint8_t(AccumulatorForm ? 0xd0 : 0xd6),
                        0x31, 0xc0, 0xc3});
      Text.Size = Text.FileSz = Text.Data.size();
      Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Image));
      auto Function = CFGBuilder().buildIntegerFrameProof(
          Image, Dec, ImportImage::TextVA, "cached-import");
      ASSERT_FALSE(Function.Blocks.empty());
      auto &Block = Function.Blocks.front();
      auto &Boundary = Block.InstructionBoundaries.front();
      ASSERT_EQ(Boundary.OpCount, 3u);
      ASSERT_GE(Block.Ops.size(), Boundary.OpCount);
      auto &Load = Block.Ops[1];
      auto &Destination = Block.Ops[2];
      if (Mutation == 1)
        Text.Data[0] = 0x90;
      if (Mutation == 2)
        Text.Data[AccumulatorForm ? 1 : 2] = 4;
      if (Mutation == 3)
        Text.Flags = Text.Flags | SegmentFlags::Writable;
      if (Mutation == 4)
        Block.Ops[0].Inputs[0].Offset += 4;
      if (Mutation == 5)
        Destination.Output = NdVar::reg(x86reg::RDI, 4);
      if (Mutation == 6)
        Load.Output.Size = 2;
      if (Mutation == 7)
        Load.Opcode = NdOp::COPY;
      if (Mutation == 8)
        Load.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      if (Mutation == 9)
        Load.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (Mutation == 10)
        --Boundary.OpCount;
      if (Mutation == 11)
        Block.InstructionBoundaries.push_back(Boundary);
      if (Mutation == 12)
        Image.Imports[0].IsDelayImport = true;
      if (Mutation == 13)
        Image.Imports[0].Module = "unproved.dll";
      if (Mutation == 14)
        Image.ImportStorageSlots.clear();
      if (Mutation == 15)
        Image.ImportStorageSlots.at(ImportImage::IATVA).Name = "Sleep";
      if (Mutation == 16)
        Destination.Inputs[0] = NdVar::tmp(0x1234, 4);
      if (Mutation == 17)
        ++Load.Seq;
      if (Mutation == 18)
        Boundary.ControlFlags = LowInstructionControlFlag::Conditional;
      if (Mutation == 19)
        Image.Bits = Bitness::Bits64;
      if (Mutation == 20)
        Block.Ops[0].Inputs[0].Offset += uint64_t{1} << 32;
      if (Mutation == 21)
        Block.Ops[0].Inputs[0].Provenance = ConstantAddressProvenance::Scalar;
      if (Mutation == 22)
        Block.Ops[0].Inputs[0].Size = 4;
      if (Mutation == 23)
        Block.Ops[0].Inputs[0].Provenance =
            ConstantAddressProvenance::AddressFragment;
      RegistrationCallCalleeIndex Index(Image);
      const auto Contracts = Index.stackContracts(Function);
      ASSERT_TRUE(Contracts);
      ASSERT_EQ(Contracts->size(), Mutation == 0 ? 1u : 0u);
      if (Mutation == 0) {
        EXPECT_EQ(Contracts->front().Target, ImportImage::IATVA);
        EXPECT_EQ(Contracts->front().StackPopBytes, 4u);
        EXPECT_TRUE(Contracts->front().Indirect);
        EXPECT_EQ(Contracts->front().Loads, (std::vector<std::pair<va_t, int>>{
                                                {ImportImage::TextVA, 1}}));
      }
    }
}

TEST(RegistrationImportABI, OpaqueReadsCannotCertifyLaterImportBindings) {
  for (unsigned Form = 0; Form != 6; ++Form)
    for (unsigned Memory = 0; Memory != 3; ++Memory) {
      SCOPED_TRACE(::testing::Message() << Form << ':' << Memory);
      ImportImage F({"Sleep", 1}, false);
      auto &Image = F.Image;
      auto &Text = Image.Segments.front();
      auto &Bytes = Text.Data;
      Bytes.clear();
      const auto LoadTarget = [&] {
        Bytes.insert(Bytes.end(), {0x8b, 0x35, 0, 0x30, 0x40, 0});
      };
      if (Form >= 3)
        LoadTarget();
      if (Form) {
        if (!Memory)
          Bytes.insert(Bytes.end(), {0x8b, 0x01});
        else
          Bytes.insert(Bytes.end(), {0xa1, 0, uint8_t(Memory == 1 ? 0 : 0x30),
                                     uint8_t(Memory == 1 ? 0 : 0x40),
                                     uint8_t(Memory == 1 ? 0x70 : 0)});
      }
      if (Form == 2 || Form == 4)
        LoadTarget();
      Bytes.insert(Bytes.end(), {0x6a, 0});
      if (Form == 2 || Form == 3 || Form == 4)
        Bytes.insert(Bytes.end(), {0xff, 0xd6});
      else
        Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
      Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
      Text.Size = Text.FileSz = Bytes.size();
      Image.Sections.front().Size = Image.Sections.front().FileSz = Text.Size;
      const bool Valid = Form == 0 || Form == 3 || Memory == 2;
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Image.Entry),
                Valid ? std::optional<uint32_t>{0} : std::nullopt);
    }
}

TEST(RegistrationImportABI, DisjointStoresNeedCurrentWritePermission) {
  for (unsigned Form = 0; Form != 6; ++Form)
    for (unsigned Memory = 0; Memory != 8; ++Memory)
      for (unsigned Width : {1u, 2u, 4u}) {
        SCOPED_TRACE(::testing::Message()
                     << Form << ':' << Memory << ':' << Width);
        ImportImage F({"Sleep", 1}, false);
        auto &Image = F.Image;
        Segment Data;
        Data.Name = ".data";
        Data.VA = 0x404000;
        Data.Size = Data.FileSz = 4;
        Data.Data.resize(4);
        Data.Flags = SegmentFlags::Readable;
        if (Memory != 1 && Memory != 3)
          Data.Flags = Data.Flags | SegmentFlags::Writable;
        Data.ReadOnlyAfterRelocations = Memory == 4;
        if (Memory == 7)
          // The loader materializes zero-fill bytes independently of FileSz.
          Data.FileSz = 0;
        Section Storage;
        Storage.Name = Data.Name;
        Storage.VA = Data.VA;
        Storage.Size = Data.Size;
        Storage.FileSz = Data.FileSz;
        Storage.Flags = Data.Flags;
        if (Memory == 3)
          Storage.Flags = Storage.Flags | SegmentFlags::Writable;
        Image.Segments.push_back(Data);
        Image.Sections.push_back(Storage);
        const uint32_t Address = Memory == 0   ? 0x70000000
                                 : Memory == 5 ? Data.VA + 5 - Width
                                 : Memory == 6 ? Data.VA + 4 - Width
                                               : Data.VA;
        auto &Text = Image.Segments[0];
        auto &Bytes = Text.Data;
        Bytes.clear();
        const auto LoadTarget = [&] {
          Bytes.insert(Bytes.end(), {0x8b, 0x35, 0, 0x30, 0x40, 0});
        };
        if (Form >= 3)
          LoadTarget();
        if (Form) {
          if (Width == 2)
            Bytes.push_back(0x66);
          Bytes.insert(Bytes.end(), {uint8_t(Width == 1 ? 0xc6 : 0xc7), 5});
          const size_t Field = Bytes.size();
          Bytes.resize(Field + 4);
          writeLE<uint32_t>(Bytes.data() + Field, Address);
          Bytes.push_back(7);
          Bytes.insert(Bytes.end(), Width - 1, 0);
        }
        if (Form == 2 || Form == 4)
          LoadTarget();
        Bytes.insert(Bytes.end(), {0x6a, 0});
        if (Form == 2 || Form == 3 || Form == 4)
          Bytes.insert(Bytes.end(), {0xff, 0xd6});
        else
          Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
        Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xc3});
        Text.Size = Text.FileSz = Bytes.size();
        Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
        const bool Valid =
            Form == 0 || Form == 3 || Memory == 2 || Memory == 6 || Memory == 7;
        EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Text.VA),
                  Valid ? std::optional<uint32_t>{0} : std::nullopt);
      }
}

TEST(RegistrationImportABI, TransitiveImportDependenciesRespectCumulativeWork) {
  ImportImage F({"Sleep", 1}, true);
  size_t Used = 0;
  ASSERT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA, &Used),
            std::optional<uint32_t>{0});
  ASSERT_GT(Used, 0u);
  ASSERT_LT(Used, limits::kMaxRegistrationEHStateWork);
  for (bool Fits : {false, true}) {
    SCOPED_TRACE(Fits);
    size_t Work = limits::kMaxRegistrationEHStateWork - Used + !Fits;
    EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA, &Work),
              Fits ? std::optional<uint32_t>{0} : std::nullopt);
    EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
  }
}

TEST(RegistrationImportABI, CachedImportsRespectCumulativeWork) {
  ImportImage F({"DecodePointer", 1}, false);
  auto &Text = F.Image.Segments[0];
  Text.Data = {0x8b, 0x35, 0,    0x30, 0x40, 0,   0x6a,
               0,    0xff, 0xd6, 0x31, 0xc0, 0xc3};
  Text.Size = Text.FileSz = Text.Data.size();
  F.Image.Sections[0].Size = F.Image.Sections[0].FileSz = Text.Size;
  size_t Used = 0;
  ASSERT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA, &Used),
            std::optional<uint32_t>{0});
  ASSERT_GT(Used, 0u);
  ASSERT_LT(Used, limits::kMaxRegistrationEHStateWork);
  for (bool Exhausted : {false, true}) {
    size_t Work = limits::kMaxRegistrationEHStateWork - Used + Exhausted;
    EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA, &Work),
              Exhausted ? std::nullopt : std::optional<uint32_t>{0});
    EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
  }
  Decoder Dec;
  ASSERT_TRUE(Dec.init(F.Image));
  const auto Function = CFGBuilder().buildIntegerFrameProof(
      F.Image, Dec, ImportImage::TextVA, "cached-import-budget");
  size_t Work = limits::kMaxRegistrationEHStateWork - 1;
  RegistrationCallCalleeIndex Index(F.Image, &Work);
  EXPECT_FALSE(Index.stackContracts(Function));
  EXPECT_EQ(Work, limits::kMaxRegistrationEHStateWork);
}

TEST(RegistrationImportABI, RaiseCleanupRequiresRealImportDirectoryStorage) {
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    ImportImage F({"RaiseException", 4}, false);
    if (Mutation == 1)
      F.Image.Imports[0].Module = "KernelBase.DLL";
    if (Mutation == 2)
      F.Image.Imports[0].IsDelayImport = true;
    if (Mutation == 3)
      F.Image.Segments[1].FileSz = 3;
    if (Mutation == 4)
      F.Image.ImportStorageSlots.at(ImportImage::IATVA).Evidence =
          ImportStorageEvidence::PointerTable;
    if (Mutation == 5)
      F.Image.Sections.pop_back();
    if (Mutation == 6) {
      F.Image.Imports.push_back(F.Image.Imports[0]);
      F.Image.Imports.back().IsDelayImport = true;
    }
    if (Mutation == 7)
      F.Image.Imports[0].Module = "custom.dll";
    EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA),
              Mutation < 2 ? std::optional<uint32_t>{0} : std::nullopt);
  }
}

TEST(RegistrationImportABI, ImportAliasesCannotReplaceCurrentVeneerBytes) {
  for (const auto &C :
       {ImportCase{"RaiseException", 4}, ImportCase{"HeapSetInformation", 4},
        ImportCase{"GetStartupInfoW", 1}, ImportCase{"_initterm_e", 2}}) {
    SCOPED_TRACE(C.Name);
    const bool CallerCleanup = llvm::StringRef(C.Name) == "_initterm_e";
    ImportImage F(C, true, CallerCleanup);
    if (CallerCleanup)
      F.Image.Imports[0].Module = "msvcr100.dll";
    const unsigned StackPop = CallerCleanup ? 0 : C.Arguments * 4;
    ASSERT_TRUE(F.Image.recordImportStub(ImportImage::StubVA, 0));
    EXPECT_EQ(registration_abi::checkedRegistrationImportStackPop(
                  F.Image, ImportImage::IATVA),
              StackPop);
    EXPECT_FALSE(registration_abi::checkedRegistrationImportStackPop(
        F.Image, ImportImage::StubVA));
    EXPECT_FALSE(registration_abi::isCheckedRegistrationRaiseSlot(
        F.Image, ImportImage::StubVA));
    EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::StubVA),
              StackPop);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(F.Image));
    const auto Function = CFGBuilder().buildIntegerFrameProof(
        F.Image, Dec, ImportImage::TextVA, "import-wrapper");
    RegistrationCallCalleeIndex Index(F.Image);
    const auto Contracts = Index.stackContracts(Function);
    ASSERT_TRUE(Contracts);
    ASSERT_EQ(Contracts->size(), 1u);
    EXPECT_EQ(Contracts->front().Target, ImportImage::StubVA);
    EXPECT_EQ(Contracts->front().StackPopBytes, StackPop);
    EXPECT_FALSE(Contracts->front().Indirect);
    // A stale registered alias cannot restore the old slot's contract after
    // the current veneer was redirected to an unrelated address.
    writeLE<uint32_t>(F.Image.Segments[0].Data.data() + ImportImage::StubVA -
                          ImportImage::TextVA + 2,
                      ImportImage::IATVA + 4);
    EXPECT_FALSE(getCheckedX86CalleeStackPop(F.Image, ImportImage::StubVA));
    EXPECT_FALSE(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA));
  }
}

TEST(RegistrationImportABI,
     PrivateRuntimeEffectsRequireTheExactPhysicalInvocation) {
  const ImportCase Cases[] = {{"GetStartupInfoW", 1},
                              {"HeapSetInformation", 4},
                              {"InterlockedCompareExchange", 3},
                              {"Sleep", 1}};
  using Check = bool (*)(const BinaryImage &, const LowOp &, size_t &);
  const Check Checks[] = {
      registration_abi::isCheckedRegistrationStartupInfoCall,
      registration_abi::isCheckedRegistrationHeapTerminationCall,
      registration_abi::isCheckedRegistrationInterlockedCall,
      registration_abi::isCheckedRegistrationSleepCall};
  for (unsigned Provider = 0; Provider != 4; ++Provider)
    for (unsigned Mutation = 0; Mutation != 13; ++Mutation) {
      SCOPED_TRACE(Mutation);
      SCOPED_TRACE(Provider);
      ImportImage F(Cases[Provider], false);
      LowOp Call;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Addr = F.CallVA;
      Call.Seq = 0;
      Call.addInput(NdVar::cst(ImportImage::IATVA, 4));
      size_t Work = 0;
      if (Mutation == 1)
        Call.Opcode = NdOp::CALL;
      if (Mutation == 2)
        Call.Seq = -1;
      if (Mutation == 3)
        Call.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      if (Mutation == 4)
        Call.Inputs[0].Size = 8;
      if (Mutation == 5)
        Call.NumInputs = 0;
      if (Mutation == 6)
        F.Image.Segments[0].Data[Call.Addr - ImportImage::TextVA] = 0x90;
      if (Mutation == 7)
        writeLE<uint32_t>(F.Image.Segments[0].Data.data() + Call.Addr -
                              ImportImage::TextVA + 2,
                          ImportImage::IATVA + 4);
      if (Mutation == 8)
        F.Image.Segments[0].Flags =
            F.Image.Segments[0].Flags | SegmentFlags::Writable;
      if (Mutation == 9)
        F.Image.Imports[0].Module = "custom.dll";
      if (Mutation == 10)
        F.Image.Imports[0].IsDelayImport = true;
      if (Mutation == 11) {
        F.Image.Imports[0].Name = "DecodePointer";
        F.Image.ImportStorageSlots.at(ImportImage::IATVA).Name =
            "DecodePointer";
      }
      if (Mutation == 12)
        Work = limits::kMaxRegistrationEHStateWork;
      EXPECT_EQ(Checks[Provider](F.Image, Call, Work), Mutation == 0);
      EXPECT_LE(Work, limits::kMaxRegistrationEHStateWork);
    }
}

TEST(RegistrationImportABI, ReturningHelperMayReplaceRuntimeSlot) {
  ImportImage F({"GetStartupInfoW", 1}, false);
  auto &Text = F.Image.Segments[0];
  Text.Data = {0xc7, 0x05, 0x00, 0x30, 0x40, 0x00, 0x30,
               0x10, 0x40, 0x00, 0x31, 0xc0, 0xc3};
  Text.Data.resize(0x30, 0xcc);
  Text.Data.push_back(0xc3);
  Text.Size = Text.FileSz = Text.Data.size();
  F.Image.Sections[0].Size = F.Image.Sections[0].FileSz = Text.Size;
  EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, ImportImage::TextVA),
            std::optional<uint32_t>{0});
  RegistrationCallCalleeIndex Index(F.Image);
  const auto Stacks = Index.stackContracts(F.caller());
  ASSERT_TRUE(Stacks);
  ASSERT_EQ(Stacks->size(), 1u);
  EXPECT_FALSE(Stacks->front().PreservesImportBindings);
  const auto Contracts = Index.contracts(F.caller());
  ASSERT_TRUE(Contracts);
  ASSERT_EQ(Contracts->size(), 1u);
  ASSERT_EQ(Contracts->front().ImageWrites.size(), 1u);
  EXPECT_EQ(Contracts->front().ImageWrites.front().Begin, ImportImage::IATVA);
  EXPECT_EQ(Contracts->front().ImageWrites.front().End, ImportImage::IATVA + 4);
}

TEST(RegistrationImportABI, OrdinaryHelpersNeedIndependentBindingEffects) {
  struct Case {
    const char *Name;
    std::vector<uint8_t> Code;
    bool Preserves;
  };
  const Case Cases[] = {
      {"integer", {0x31, 0xc0, 0xc3}, true},
      {"private-push", {0x50, 0x58, 0xc3}, true},
      {"private-write",
       {0x83, 0xec, 8, 0x89, 0x04, 0x24, 0x8b, 0x04, 0x24, 0x83, 0xc4, 8, 0xc3},
       true},
      {"mapped-read", {0xa1, 4, 0x30, 0x40, 0, 0xc3}, true},
      {"unreached-call",
       {0x31, 0xc0, 0x85, 0xc0, 0x74, 2, 0xff, 0xd2, 0xc3},
       true},
      {"unmapped-read", {0xa1, 0, 0, 0x90, 0, 0xc3}, false},
      {"unknown-read", {0x8b, 0x00, 0xc3}, false},
      {"iat-write", {0xa3, 0, 0x30, 0x40, 0, 0xc3}, false},
      {"other-image-write", {0xa3, 4, 0x30, 0x40, 0, 0xc3}, false},
      {"caller-pc-write", {0x89, 0x04, 0x24, 0xc3}, false},
      {"caller-argument-write", {0x89, 0x44, 0x24, 4, 0xc3}, false},
      {"below-sp-write", {0x89, 0x44, 0x24, 0xfc, 0xc3}, false},
      {"divide", {0xf7, 0xf1, 0xc3}, false},
      {"fp-wait", {0x9b, 0xc3}, false},
      {"opaque-call",
       {0x55, 0x8b, 0xec, 0xff, 0xd2, 0x8b, 0xe5, 0x5d, 0xc3},
       false},
      {"unknown-branch",
       {0x85, 0xc0, 0x74, 5, 0xa1, 0, 0, 0x90, 0, 0xc3},
       false},
      {"reopened-backedge",
       {0x31, 0xc9, 0x85, 0xc9, 0x74, 2, 0x8b, 0x00, 0x85, 0xd2, 0x74, 3, 0x41,
        0xeb, 0xf3, 0xc3},
       false},
  };
  for (const auto &C : Cases)
    for (bool BindingsLive : {false, true}) {
      SCOPED_TRACE(::testing::Message() << C.Name << ':' << BindingsLive);
      ImportImage F({"EncodePointer", 1}, false);
      auto &Image = F.Image;
      auto &Text = Image.Segments[0];
      Text.Data = C.Code;
      Text.Data.resize(0x40, 0xcc);
      const va_t Wrapper = Text.VA + Text.Data.size();
      if (!BindingsLive)
        Text.Data.insert(Text.Data.end(), {0xa3, 0, 0x30, 0x40, 0});
      const size_t Call = Text.Data.size();
      Text.Data.insert(Text.Data.end(), {0xe8, 0, 0, 0, 0});
      writeLE<uint32_t>(Text.Data.data() + Call + 1,
                        uint32_t(-int64_t(Call + 5)));
      Text.Data.insert(Text.Data.end(),
                       {0x6a, 0, 0xff, 0x15, 0, 0x30, 0x40, 0, 0xc3});
      Text.Size = Text.FileSz = Text.Data.size();
      Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
      Image.Symbols.push_back(Symbol::makeFunc(Text.VA, C.Code.size()));
      Image.Symbols.push_back(Symbol::makeFunc(Wrapper, Text.Size - 0x40));
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Text.VA), 0u);
      RegistrationCallCalleeIndex Index(Image);
      const auto Stacks = Index.stackContracts(F.caller());
      ASSERT_TRUE(Stacks);
      ASSERT_EQ(Stacks->size(), 1u);
      EXPECT_EQ(Stacks->front().PreservesImportBindings, C.Preserves);
      EXPECT_TRUE(Stacks->front().RequiredImports.empty());
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Wrapper),
                C.Preserves && BindingsLive ? std::optional<uint32_t>{0}
                                            : std::nullopt);

      // Insert a second ordinary helper. Its summary must compose the exact
      // nested effect, including a withdrawal discovered on a later backedge.
      constexpr size_t NestedOffset = 0x20;
      ASSERT_LE(C.Code.size(), NestedOffset);
      const std::vector<uint8_t> Nested = {0xe8, 0xdb, 0xff, 0xff, 0xff, 0xc3};
      std::copy(Nested.begin(), Nested.end(), Text.Data.begin() + NestedOffset);
      writeLE<uint32_t>(Text.Data.data() + Call + 1,
                        uint32_t(int64_t(NestedOffset) - int64_t(Call + 5)));
      Image.Symbols.push_back(
          Symbol::makeFunc(Text.VA + NestedOffset, Nested.size()));
      auto NestedCaller = F.caller();
      NestedCaller.Blocks[0].Ops[0].Inputs[0].Offset += NestedOffset;
      RegistrationCallCalleeIndex NestedIndex(Image);
      const auto NestedStacks = NestedIndex.stackContracts(NestedCaller);
      ASSERT_TRUE(NestedStacks);
      ASSERT_EQ(NestedStacks->size(), 1u);
      EXPECT_EQ(NestedStacks->front().PreservesImportBindings, C.Preserves);
      EXPECT_TRUE(NestedStacks->front().RequiredImports.empty());
      EXPECT_EQ(getCheckedX86CalleeStackPop(Image, Wrapper),
                C.Preserves && BindingsLive ? std::optional<uint32_t>{0}
                                            : std::nullopt);
    }
}

TEST(RegistrationImportABI, DivideFaultCannotCertifyLaterImportBindings) {
  for (unsigned Form = 0; Form != 6; ++Form)
    for (bool Signed : {false, true})
      for (bool Memory : {false, true})
        for (unsigned Width : {1u, 2u, 4u}) {
          SCOPED_TRACE(::testing::Message() << Form << ':' << Signed << ':'
                                            << Memory << ':' << Width);
          ImportImage F({"Sleep", 1}, false);
          auto &Text = F.Image.Segments[0];
          auto &Bytes = Text.Data;
          Bytes.clear();
          const auto LoadTarget = [&] {
            Bytes.insert(Bytes.end(), {0x8b, 0x35, 0, 0x30, 0x40, 0});
          };
          if (Form >= 3)
            LoadTarget();
          if (Form) {
            if (Width == 2)
              Bytes.push_back(0x66);
            Bytes.push_back(Width == 1 ? 0xf6 : 0xf7);
            Bytes.push_back((Memory ? 0x74 : 0xf1) + (Signed ? 8 : 0));
            if (Memory)
              Bytes.insert(Bytes.end(), {0x24, 4});
          }
          if (Form == 2 || Form == 4)
            LoadTarget();
          Bytes.insert(Bytes.end(), {0x6a, 0});
          if (Form == 2 || Form == 3 || Form == 4)
            Bytes.insert(Bytes.end(), {0xff, 0xd6});
          else
            Bytes.insert(Bytes.end(), {0xff, 0x15, 0, 0x30, 0x40, 0});
          Bytes.insert(Bytes.end(), {0xc2, 4, 0});
          Text.Size = Text.FileSz = Bytes.size();
          F.Image.Sections[0].Size = F.Image.Sections[0].FileSz = Text.Size;
          EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, Text.VA),
                    Form == 0 || Form == 3 ? std::optional<uint32_t>{4}
                                           : std::nullopt);
        }
}

TEST(RegistrationImportABI, DivideGuardKeepsOnlyTheNormalReturnStack) {
  for (bool Signed : {false, true})
    for (bool Memory : {false, true})
      for (unsigned Width : {1u, 2u, 4u})
        for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
          SCOPED_TRACE(::testing::Message() << Signed << "/" << Memory << "/"
                                            << Width << "/" << Mutation);
          ImportImage F({"Sleep", 1}, false);
          auto &Text = F.Image.Segments[0];
          Text.Data.clear();
          if (Mutation == 2)
            Text.Data = {0xc6, 0x05, 0, 0x30, 0x40, 0, 0};
          if (Mutation == 3)
            Text.Data.insert(Text.Data.end(), {0x0f, 0xa2}); // CPUID.
          else {
            if (Width == 2)
              Text.Data.push_back(0x66);
            Text.Data.push_back(Width == 1 ? 0xf6 : 0xf7);
            Text.Data.push_back((Memory ? 0x74 : 0xf1) + (Signed ? 8 : 0));
            if (Memory)
              Text.Data.insert(Text.Data.end(), {0x24, 4}); // [ESP + 4].
          }
          if (Mutation == 2)
            Text.Data.insert(Text.Data.end(),
                             {0x6a, 0, 0xff, 0x15, 0, 0x30, 0x40, 0});
          if (Mutation == 1)
            Text.Data.push_back(0x50); // An unmatched push still rejects.
          Text.Data.insert(Text.Data.end(), {0xc2, 4, 0});
          Text.Size = Text.FileSz = Text.Data.size();
          F.Image.Sections[0].Size = F.Image.Sections[0].FileSz = Text.Size;
          Decoder Decode;
          ASSERT_TRUE(Decode.init(F.Image));
          const auto Low = CFGBuilder().buildIntegerFrameProof(
              F.Image, Decode, Text.VA, "divide-stack");
          ASSERT_TRUE(Low.hasCompleteLiftCoverage());
          unsigned Guards = 0;
          for (const auto &Block : Low.Blocks)
            for (const auto &Op : Block.Ops)
              if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                  Op.Inputs[0] ==
                      NdVar::cst(static_cast<uint64_t>(
                                     Intrinsic::X86RequireDivPrecondition),
                                 2)) {
                ++Guards;
                EXPECT_TRUE(intrinsicX86DivPreconditionShapeIsValid(
                    Intrinsic::X86RequireDivPrecondition,
                    x86DivPreconditionLowShape(Op, Arch::X86)));
                EXPECT_FALSE(
                    registration_state::isFramePreservingIntrinsic(Op));
                EXPECT_TRUE(registration_state::isRegisterDivideCheck(Op));
                auto Bad = Op;
                Bad.MemoryOrdering = NdMemoryOrdering::Acquire;
                EXPECT_FALSE(registration_state::isRegisterDivideCheck(Bad));
                Bad = Op;
                Bad.Inputs[2].Size = Op.Inputs[1].Size;
                EXPECT_FALSE(registration_state::isRegisterDivideCheck(Bad));
                Bad = Op;
                Bad.Inputs[3].Offset = 2;
                EXPECT_FALSE(registration_state::isRegisterDivideCheck(Bad));
              }
          EXPECT_EQ(Guards, Mutation == 3 ? 0u : 1u);
          EXPECT_EQ(getCheckedX86CalleeStackPop(F.Image, Text.VA),
                    Mutation ? std::nullopt : std::optional<uint32_t>{4});
          RegistrationCallCalleeIndex Index(F.Image);
          const auto Contracts = Index.stackContracts(F.caller());
          ASSERT_TRUE(Contracts);
          ASSERT_EQ(Contracts->size(), Mutation ? 0u : 1u);
          if (!Mutation) {
            EXPECT_EQ(Contracts->front().StackPopBytes, 4u);
            EXPECT_TRUE(Contracts->front().RequiredImports.empty());
          }
        }
}
