//===- I386CallContractTests.cpp - i386 stack-passed call arguments -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// i386 passes every argument on the stack.  MSVC pushes them; GCC stores
// each at [esp+N] below one adjustment.  Stores to the function's own locals
// in between are no arguments.  An import thunk `jmp dword ptr [slot]`
// reaches its import and passes on the arguments its caller left.  Only a
// Windows import may take ECX and EDX (__fastcall); an ELF import never
// takes a register argument.
//
//===----------------------------------------------------------------------===//

#include "../../../lib/pipeline/PipelineCallAbiDetail.h"
#include "PointerCallText.h"
#include "SourceCallExecution.h"
#include "WindowsQualifiedFixture.h"
#include "WindowsVariadicFixture.h"
#include "gtest/gtest.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

constexpr va_t Text = 0x401000;
constexpr va_t Iat = 0x403000;

/// The slot of import \p Index.
constexpr va_t slot(size_t Index) { return Iat + 4 * Index; }

/// `call dword ptr [Slot]`.
std::vector<uint8_t> callThroughSlot(va_t Slot) {
  return {0xFF,
          0x15,
          static_cast<uint8_t>(Slot),
          static_cast<uint8_t>(Slot >> 8),
          static_cast<uint8_t>(Slot >> 16),
          static_cast<uint8_t>(Slot >> 24)};
}

/// A PE32 image with \p Code at Text, the function `_wrap` there, and the
/// msvcrt.dll imports \p Imports in consecutive slots at Iat.
BinaryImage makeImage(std::vector<uint8_t> Code,
                      const std::vector<const char *> &Imports) {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x400000;
  // With no base relocations the image runs at its preferred base, as the
  // COFF loader decides.
  Img.LoadsAtLinkAddress = true;
  Img.Entry = Text;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = Text;
  Seg.Size = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  Segment Idata;
  Idata.Name = ".idata";
  Idata.VA = Iat;
  Idata.Size = Idata.FileSz = 4 * Imports.size();
  Idata.Data.resize(Idata.Size);
  Idata.Flags = SegmentFlags::Readable;
  Img.Segments.push_back(std::move(Idata));
  for (size_t I = 0; I < Imports.size(); ++I) {
    Import Imp;
    Imp.Module = "msvcrt.dll";
    Imp.Name = Imports[I];
    Imp.IATAddr = slot(I);
    Img.Imports.push_back(std::move(Imp));
  }
  Symbol Function = Symbol::makeFunc(Text);
  Function.Name = "_wrap";
  Img.Symbols.push_back(std::move(Function));
  return Img;
}

// The first word of the record is a cdecl callback. The following words
// are its arguments. ECX holds either the target or the record itself.
TEST(I386CallContract, ACallerCleanedPointerCallStartsWithItsPushedWord) {
  for (bool TwoWords : {false, true})
    for (bool CallECX : {false, true}) {
      std::vector<uint8_t> Code = {0x8b, 0x4c, 0x24, 0x04, // mov ecx, [esp+4]
                                   0x8b, 0x01};            // mov eax, [ecx]
      if (TwoWords)
        Code.insert(Code.end(), {0xff, 0x71, 0x08}); // push [ecx+8]
      Code.insert(Code.end(), {0xff, 0x71, 0x04});   // push [ecx+4]
      if (CallECX)
        Code.insert(Code.end(), {0x89, 0xc1}); // mov ecx, eax
      Code.insert(Code.end(),
                  {0xff, uint8_t(CallECX ? 0xd1 : 0xd0), // call ecx or eax
                   0x83, 0xc4, uint8_t(TwoWords ? 8 : 4),
                   0xc3}); // add esp, N; ret
      const auto Image = makeImage(Code, {});
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << TwoWords << ':' << CallECX << ':'
                                          << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Opts;
          Opts.EmitDumpOutput = false;
          Opts.OnlyFunctionEntries = {Text};
          Opts.LiftMode = LLVM;
          Opts.SourceProjection = true;
          Opts.NoOpt = NoOpt;
          const auto Result = Pipeline().run(Image, Context, Opts);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          CEmitterOptions C;
          C.TheArch = Image.Arch;
          C.Format = Image.Format;
          C.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, C));
          } else {
            ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
          }
          source_call_execution_test::checkSyntax(
              Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
          Source +=
              TwoWords
                  ? "static uint32_t consume(uint32_t n, uint32_t k) { "
                    "return n - k; }\n"
                  : "static uint32_t consume(uint32_t n) { return n - 5; }\n";
          Source += R"(
int main(void) {
  uint32_t record[] = {(uintptr_t)consume, 47, 5};
  return wrap()";
          Source += LLVM ? "(uintptr_t)record" : "(void *)record";
          Source += ") != 42;\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source, {"-m32", Level, "-fno-strict-aliasing"});
#else
          RecordProperty("native_i386_execution", "requires Linux x86");
#endif
        }
    }
}

// Expose the instruction bytes, including stack adjustments folded away
// by the frame reset, through the same file mapping the PE loader supplies.
void addTextSection(BinaryImage &Image) {
  auto &Code = Image.Segments.front();
  Code.FileSz = Code.Size;
  Section S;
  S.Name = Code.Name;
  S.VA = Code.VA;
  S.Size = S.FileSz = Code.Size;
  S.Flags = Code.Flags;
  Image.Sections.push_back(S);
}

// Each scratch register holds one of the pushed words, in the opposite
// order. The byte argument must survive the reload of the function pointer.
TEST(I386CallContract, AFrameSlotCallKeepsAllThreePushedWordsInOrder) {
  auto Image = makeImage(
      {0x55, 0x8b, 0xec,             // push ebp; mov ebp, esp
       0x83, 0xec, 0x08,             // sub esp, 8
       0x8b, 0x45, 0x08,             // mov eax, [ebp+8]
       0x8b, 0x08, 0x89, 0x4d, 0xf8, // mov ecx, [eax]; mov [ebp-8], ecx
       0x83, 0x7d, 0xf8, 0x00,       // cmp dword [ebp-8], 0
       0x75, 0x01, 0xcc,             // jne setup; int3
       0x0f, 0xb6, 0x48, 0x0c, 0x51, // movzx ecx, byte [eax+12]; push ecx
       0x8b, 0x48, 0x08, 0x51,       // mov ecx, [eax+8]; push ecx
       0x8b, 0x50, 0x04, 0x52,       // mov edx, [eax+4]; push edx
       0xff, 0x55, 0xf8,             // call [ebp-8]
       0x83, 0xc4, 0x0c,             // add esp, 12
       0x8b, 0xe5, 0x5d, 0xc3},      // mov esp, ebp; pop ebp; ret
      {});
  addTextSection(Image);
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(testing::Message() << LLVM << ':' << NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Opts;
      Opts.EmitDumpOutput = false;
      Opts.OnlyFunctionEntries = {Text};
      Opts.LiftMode = LLVM;
      Opts.SourceProjection = true;
      Opts.NoOpt = NoOpt;
      const auto Result = Pipeline().run(Image, Context, Opts);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      CEmitterOptions C;
      C.TheArch = Image.Arch;
      C.Format = Image.Format;
      C.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, C));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
      }
      source_call_execution_test::checkSyntax(
          Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
      Source += R"(
static uint32_t consume(uint32_t a, uint32_t b, uint32_t c) {
  return a - 2 * b - c;
}
int main(void) {
  uint32_t record[] = {(uintptr_t)consume, 53, 5, 0x1201};
  return wrap()";
      Source += LLVM ? "(uintptr_t)record" : "(void *)record";
      Source += ") != 42;\n}\n";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source, {"-m32", Level, "-fno-strict-aliasing", "-fms-extensions",
                     "-D_MSC_VER=1930"});
#else
      RecordProperty("native_i386_execution", "requires Linux x86");
#endif
    }
}

TEST(I386CallContract, AFormatArgumentCanBeReloadedFromAnAdjacentLocal) {
  enum Change {
    Unchanged,
    SavedFormat,
    ReloadedTwice,
    ReadBeforeFormat,
    PatchByte,
    PatchHalf,
    PatchTwice,
    PatchThreeBytes,
    ActualExtra,
    PatchAfterReload,
    PatchWithoutReload,
    PatchOverlaps,
    PatchRepeated,
    PatchAcrossSlots,
    PatchAll,
    NoReload,
    Overwrite,
    ShortRead,
    Consumed,
    WideInteger,
    DynamicWidth,
    Repeated,
    EditedCopy,
    ChangedSource,
    ComputedCopy,
    NarrowFormat,
    PatchedFormat,
    StaleFormat,
    EmbeddedFixup,
    UnknownFormat,
    Writable,
    OtherModule,
    Delay,
    Count
  };
  const auto Check = [&](Change Edit, bool ViaThunk) {
    SCOPED_TRACE(static_cast<int>(Edit));
    SCOPED_TRACE(ViaThunk);
    // Align ESP and spill the input just above the two argument words.
    const bool Copied = Edit == ReloadedTwice || Edit == EditedCopy ||
                        Edit == ChangedSource || Edit == ComputedCopy;
    const uint8_t Home = Copied ? 12 : 8;
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x83, 0xe4, 0xf8, 0x83, 0xec,
                              16,   0x8b, 0x45, 8,    0x89, 0x44, 0x24, Home};
    if (Copied) {
      Code.insert(Code.end(), {0x8b, 0x44, 0x24, Home});
      if (Edit == ComputedCopy)
        Code.insert(Code.end(), {0x83, 0xc0, 1});
      Code.insert(Code.end(), {0x89, 0x44, 0x24, 8});
      if (Edit == EditedCopy)
        Code.insert(Code.end(), {0xc6, 0x44, 0x24, 9, 1});
      if (Edit == ChangedSource)
        Code.insert(Code.end(), {0xc7, 0x44, 0x24, Home, 1, 0, 0, 0});
    }
    const auto Reload = [&] {
      if (Edit == ShortRead)
        Code.insert(Code.end(), {0x0f, 0xb7, 0x44, 0x24, 8});
      else if (Edit != NoReload && Edit != PatchWithoutReload)
        Code.insert(Code.end(), {0x8b, 0x44, 0x24, 8});
    };
    if (Edit == Repeated)
      Code.insert(Code.end(), {0x89, 0x44, 0x24, 12});
    const bool Edited = (Edit >= PatchByte && Edit <= PatchThreeBytes) ||
                        (Edit >= PatchAfterReload && Edit <= PatchAll);
    const auto Patch = [&] {
      Code.insert(Code.end(), {0xc6, 0x44, 0x24, 10, 0x7f}); // [esp+10] = 127
    };
    if (Edit == PatchByte || Edit == PatchTwice || Edit == PatchWithoutReload ||
        Edit == PatchOverlaps)
      Patch();
    if (Edit == PatchRepeated) {
      Patch();
      Patch();
    }
    if (Edit == PatchAcrossSlots)
      Code.insert(Code.end(), {0x66, 0xc7, 0x44, 0x24, 7, 0x12, 0x34});
    if (Edit == PatchHalf || Edit == PatchOverlaps || Edit == PatchThreeBytes)
      Code.insert(Code.end(), {0x66, 0xc7, 0x44, 0x24, 9, 0x12, 0x34});
    if (Edit == PatchTwice || Edit == PatchThreeBytes)
      Code.insert(Code.end(), {0xc6, 0x44, 0x24, 8, 0x5a});
    if (Edit == PatchAll)
      for (uint8_t At : {8, 10})
        Code.insert(Code.end(), {0x66, 0xc7, 0x44, 0x24, At, 0x12, 0x34});
    if (Edit == ReadBeforeFormat || Edited)
      Reload();
    if (Edit == PatchAfterReload)
      Patch();
    // The format can itself be a spill. In the last case its slot is
    // reused: only the second argument sees the known address.
    const bool Spilled =
        Edit == SavedFormat || Edit == NarrowFormat || Edit == PatchedFormat;
    if (Edit == StaleFormat)
      Code.insert(Code.end(), {0x8b, 0x4c, 0x24, 8}); // ecx = old format
    if (Spilled)
      Code.insert(Code.end(), {0xc7, 0x44, 0x24, 12});
    else if (Edit == StaleFormat)
      Code.insert(Code.end(), {0xc7, 0x44, 0x24, 8});
    else
      Code.insert(Code.end(), {0xc7, 0x04, 0x24});
    const auto Field = Text + Code.size();
    constexpr va_t Format = 0x402000;
    Code.insert(Code.end(), {0, 0x20, 0x40, 0});
    if (Edit == PatchedFormat)
      Code.insert(Code.end(), {0xc6, 0x44, 0x24, 12, 1});
    if (Edit == NarrowFormat)
      Code.insert(Code.end(), {0x0f, 0xb7, 0x4c, 0x24, 12});
    else if (Spilled)
      Code.insert(Code.end(), {0x8b, 0x4c, 0x24, 12});
    if (Spilled || Edit == StaleFormat)
      Code.insert(Code.end(), {0x89, 0x0c, 0x24}); // [esp] = ecx
    if (Edit != ReadBeforeFormat && !Edited)
      Reload();
    if (Edit == Overwrite)
      Code.insert(Code.end(), {0xc7, 0x44, 0x24, 8, 3, 0, 0, 0});
    if (Edit == ActualExtra)
      Code.insert(Code.end(), {0x83, 0xc0, 1});
    Code.insert(Code.end(), {0x89, 0x44, 0x24, 4}); // mov [esp+4],eax
    auto Call = callThroughSlot(Iat);
    if (ViaThunk)
      Code.insert(Code.end(), {0xe8, 0x04, 0, 0, 0});
    else
      Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(), {0x89, 0xec, 0x5d, 0xc3});
    if (ViaThunk) {
      Call[1] = 0x25;
      Code.insert(Code.end(), Call.begin(), Call.end());
    }
    auto Image = makeImage(std::move(Code), {"printf"});
    addTextSection(Image);
    if (Edit == OtherModule)
      Image.Imports.front().Module = "other.dll";
    Image.Imports.front().IsDelayImport = Edit == Delay;
    ASSERT_TRUE(Image.recordImportStorageSlot(
        Iat, "printf", 0, ImportStorageEvidence::ImportDirectory));
    scanImportThunks(Image);
    Segment Data;
    Data.VA = Format;
    Data.Flags = SegmentFlags::Readable;
    if (Edit == Writable)
      Data.Flags = Data.Flags | SegmentFlags::Writable;
    Data.Data = {'%', 'u'};
    if (Edit == WideInteger)
      Data.Data = {'%', 'l', 'l', 'u'};
    if (Edit == DynamicWidth)
      Data.Data = {'%', '*', 'u'};
    if (Edit == EmbeddedFixup) {
      Data.Data = {'h', 'i', ' ', '%', 'u'};
      Image.BaseRelocations.push_back({Format, 3});
    }
    if (Edit == Consumed)
      Data.Data.insert(Data.Data.end(), {' ', '%', 'u'});
    if (Edit == UnknownFormat)
      Data.Data.insert(Data.Data.end(), {' ', '%', 'f'});
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Section S;
    S.VA = Format;
    S.Size = S.FileSz = Data.Size;
    S.Flags = Data.Flags;
    Image.Segments.push_back(std::move(Data));
    Image.Sections.push_back(S);
    Image.BaseRelocations.push_back({Field, 3});
    Image.DataAddressRelocOperands[Field] = {Format, Format, 4, Format};
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      const auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Calls = Result.MedFuncs.front().CallInfos;
      ASSERT_EQ(Calls.size(), 1u);
      const auto &CI = Calls.front();
      SCOPED_TRACE(CI.TargetName);
      const unsigned Expected = Edit <= PatchThreeBytes                 ? 2
                                : Copied || Spilled || Edit == Repeated ? 4
                                                                        : 3;
      EXPECT_EQ(CI.Args.size(), Expected);
      ASSERT_EQ(CI.StackArgumentOffsets.size(), Expected);
      for (unsigned Slot = 0; Slot < Expected; ++Slot)
        EXPECT_EQ(CI.StackArgumentOffsets[Slot], 4 * Slot);
      if (!LLVM && Expected == 2) {
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions C;
        C.TheArch = Image.Arch;
        C.Format = Image.Format;
        C.Image = &Image;
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
        const auto Start = Source.rfind("printf(");
        ASSERT_NE(Start, std::string::npos) << Source;
        const auto Call =
            llvm::StringRef(Source).drop_front(Start).split(';').first;
        EXPECT_EQ(Call.count(','), 1u) << Call.str();
      }
    }
  };
  for (int I = Unchanged; I < Count; ++I)
    for (bool ViaThunk : {false, true})
      Check(static_cast<Change>(I), ViaThunk);
}

TEST(I386CallContract, ACheckedCallTargetIsNotAnotherPushedWord) {
  for (bool PassTarget : {false, true}) {
    std::vector<uint8_t> Code = {
        0x55, 0x8b, 0xec,             // push ebp; mov ebp, esp
        0x83, 0xec, 0x08,             // sub esp, 8
        0x8b, 0x45, 0x08,             // mov eax, [ebp+8]
        0x8b, 0x08, 0x89, 0x4d, 0xf8, // mov ecx, [eax]; mov [ebp-8], ecx
        0x89, 0x45, 0xfc,             // mov [ebp-4], eax
        0x83, 0x7d, 0xf8, 0x00,       // cmp dword [ebp-8], 0
        0x75, 0x06, 0x31, 0xc0,       // jne setup; xor eax, eax
        0x8b, 0xe5, 0x5d, 0xc3};      // mov esp, ebp; pop ebp; ret
    if (PassTarget)
      Code.push_back(0x51); // push ecx
    Code.insert(
        Code.end(),
        {0x0f, 0xb6, 0x48,
         0x0c, 0x51, // movzx ecx, byte [eax+12]; push ecx
         0x8b, 0x48, 0x08,
         0x51, // mov ecx, [eax+8]; push ecx
         0x8b, 0x50, 0x04,
         0x52,             // mov edx, [eax+4]; push edx
         0xff, 0x55, 0xf8, // call [ebp-8]
         0x83, 0xc4, uint8_t(PassTarget ? 16 : 12), // add esp, pushed bytes
         0x8b, 0xe5, 0x5d,
         0xc3}); // mov esp, ebp; pop ebp; ret
    auto Image = makeImage(std::move(Code), {});
    addTextSection(Image);
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << PassTarget << ':' << LLVM << ':' << NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        const auto &Calls = Result.MedFuncs.front().CallInfos;
        ASSERT_EQ(Calls.size(), 1u);
        EXPECT_EQ(Calls.front().Args.size(), PassTarget ? 4u : 3u);
      }
  }
}

TEST(I386CallContract, ARegisterCanReloadItsCallTargetAboveTheArguments) {
  enum Setup { Spill, PassTarget, Rewrite, Outgoing, ChangeTarget };
  for (const auto Case : {Spill, PassTarget, Rewrite, Outgoing, ChangeTarget}) {
    const uint8_t Bytes = Case == PassTarget ? 16 : 12;
    std::vector<uint8_t> Code = {0x55, 0x89, 0xe5,  // push ebp; mov ebp,esp
                                 0x83, 0xec, Bytes, // sub esp,Bytes
                                 0x8b, 0x45, 8};    // mov eax,[ebp+8]
    if (Case == Outgoing)
      Code.insert(Code.end(), {0x89, 0x44, 0x24, 8}); // mov [esp+8],eax
    else
      Code.insert(Code.end(), {0x89, 0x45, 0xfc}); // mov [ebp-4],eax
    Code.insert(Code.end(), {0x8b, 0x45, 12, 0x89, 0x04, 0x24}); // first word
    if (Case == Outgoing)
      Code.insert(Code.end(), {0x8b, 0x44, 0x24, 8}); // mov eax,[esp+8]
    else
      Code.insert(Code.end(), {0x8b, 0x45, 0xfc}); // mov eax,[ebp-4]
    Code.insert(Code.end(), {0xc7, 0x44, 0x24, 4, 53, 0, 0, 0}); // second word
    if (Case == PassTarget)
      Code.insert(Code.end(), {0x89, 0x44, 0x24, 8}); // mov [esp+8],eax
    if (Case == Rewrite)
      Code.insert(Code.end(), {0xc7, 0x45, 0xfc, 47, 0, 0, 0});
    if (Case == ChangeTarget)
      Code.insert(Code.end(), {0x8b, 0x45, 16}); // mov eax,[ebp+16]
    Code.insert(Code.end(), {0xff, 0xd0, 0x83, 0xc4, Bytes, 0x5d, 0xc3});
    auto Image = makeImage(std::move(Code), {});
    addTextSection(Image);
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(testing::Message() << Case << ':' << LLVM << ':' << NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        const auto &Calls = Result.MedFuncs.front().CallInfos;
        ASSERT_EQ(Calls.size(), 1u);
        const auto &Call = Calls.front();
        const auto &Args = Call.Args;
        EXPECT_TRUE(Call.IsIndirect);
        const std::vector<int64_t> Offsets =
            Case == Spill ? std::vector<int64_t>{0, 4}
                          : std::vector<int64_t>{0, 4, 8};
        EXPECT_EQ(Call.StackArgumentOffsets, Offsets);
        ASSERT_EQ(Args.size(), Offsets.size());
        EXPECT_TRUE(Args[1].isConst() && Args[1].ConstVal == 53);
        if (Case == Rewrite)
          EXPECT_TRUE(Args.back().isConst() && Args.back().ConstVal == 47);
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        CEmitterOptions C;
        C.TheArch = Image.Arch;
        C.Format = Image.Format;
        C.Image = &Image;
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, C));
        } else {
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
        }
        EXPECT_EQ(pointer_call_text_test::pointerCallArguments(Source),
                  static_cast<int>(Offsets.size()))
            << Source;
      }
  }
}

TEST(I386CallContract, AReservedArgumentAreaCanBeAddressedThroughEBP) {
  for (bool Slot : {false, true}) {
    std::vector<uint8_t> Code = {0x55, 0x8b, 0xec,  // push ebp; mov ebp, esp
                                 0x83, 0xec, 0x0c,  // sub esp, 12
                                 0x8b, 0x45, 0x08}; // mov eax, [ebp+8]
    if (Slot)
      Code.insert(Code.end(), {0x89, 0x45, 0xfc}); // mov [ebp-4], eax
    Code.insert(Code.end(),
                {0xc7, 0x45, 0xf4, 53, 0, 0, 0,   // mov dword [ebp-12], 53
                 0xc7, 0x45, 0xf8, 11, 0, 0, 0}); // mov dword [ebp-8], 11
    if (Slot)
      Code.insert(Code.end(), {0xff, 0x55, 0xfc}); // call [ebp-4]
    else
      Code.insert(Code.end(), {0xff, 0xd0}); // call eax
    Code.insert(Code.end(),
                {0x83, 0xc4, 0x08,         // add esp, 8
                 0x8b, 0xe5, 0x5d, 0xc3}); // mov esp, ebp; pop ebp; ret
    auto Image = makeImage(std::move(Code), {});
    addTextSection(Image);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.SourceProjection = true;
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    const auto &Args = Calls.front().Args;
    EXPECT_EQ(Args.size(), 2u) << Slot;
    if (Args.size() == 2) {
      EXPECT_TRUE(Args[0].isConst() && Args[0].ConstVal == 53);
      EXPECT_TRUE(Args[1].isConst() && Args[1].ConstVal == 11);
    }
  }
}

// Both calls set ECX to ESP and write two words there. One writes the
// EDX input into the second word. The other passes EDX independently,
// along with the address of the two initialized fields.
std::vector<uint8_t> stackAddressCall(uint8_t Bytes, bool Receiver) {
  std::vector<uint8_t> Code = {0x8b, 0x44, 0x24,  4, // mov eax, [esp+4]
                               0x83, 0xec, Bytes,    // sub esp, Bytes
                               0x8b, 0x50, 4,        // mov edx, [eax+4]
                               0x8b, 0x00,           // mov eax, [eax]
                               0x89, 0xe1};          // mov ecx, esp
  if (Receiver)
    Code.insert(Code.end(), {0xc7, 0x41, 4, 11, 0, 0, 0, // mov [ecx+4], 11
                             0xc7, 1, 5, 0, 0, 0});      // mov [ecx], 5
  else
    Code.insert(Code.end(), {0x89, 0x51, 4,          // mov [ecx+4], edx
                             0xc7, 1, 47, 0, 0, 0}); // mov [ecx], 47
  Code.insert(Code.end(), {0xff, 0xd0,               // call eax
                           0x83, 0xc4, Bytes,        // add esp, Bytes
                           0xc3});
  return Code;
}

void checkStackAddressCall(bool Receiver) {
  for (uint8_t Bytes : {8, 16}) {
    const auto Code = stackAddressCall(Bytes, Receiver);
    auto Image = makeImage(Code, {});
    addTextSection(Image);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(Bytes) << ':' << LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Opts;
      Opts.EmitDumpOutput = false;
      Opts.OnlyFunctionEntries = {Text};
      Opts.LiftMode = LLVM;
      Opts.SourceProjection = true;
      const auto Result = Pipeline().run(Image, Context, Opts);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Calls = Result.MedFuncs.front().CallInfos;
      ASSERT_EQ(Calls.size(), 1u);
      const auto &Info = Calls.front();
      EXPECT_TRUE(Info.StackAddressSetup);
      ASSERT_EQ(Info.Args.size(), 2u);
      if (Receiver) {
        EXPECT_TRUE(Info.StackArgumentOffsets.empty());
        EXPECT_EQ(Info.IntegerRegisterArgCount, 2);
      } else {
        EXPECT_EQ(Info.StackArgumentOffsets, (std::vector<int64_t>{0, 4}));
        EXPECT_TRUE(Info.Args.front().isConst() &&
                    Info.Args.front().ConstVal == 47);
      }
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      CEmitterOptions C;
      C.TheArch = Image.Arch;
      C.Format = Image.Format;
      C.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, C));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
      }
      source_call_execution_test::checkSyntax(
          Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
      // Execute the very bytes lifted above with a callback taking the
      // original physical inputs. The C projection uses an ordinary call.
      Out << "\n__asm__(\".text\\nmachine_wrap:\\n.byte ";
      for (size_t I = 0; I < Code.size(); ++I)
        Out << (I ? "," : "") << unsigned(Code[I]);
      Out << "\\n\");\nextern uint32_t machine_wrap(uint32_t *);\n";
      Out << "#define RECEIVER " << unsigned(Receiver) << '\n';
      Out << R"(
static uint32_t consume(uint32_t first, uint32_t n) {
#if RECEIVER
  const uint32_t *self = (const uint32_t *)(uintptr_t)first;
  return self[1] == 11 ? n - self[0] : n;
#else
  return first - n;
#endif
}
#if RECEIVER
__attribute__((fastcall))
#endif
__attribute__((force_align_arg_pointer))
static uint32_t native_consume(uint32_t first, uint32_t n) {
  return consume(first, n);
}
int main(void) {
  const uint32_t inputs[] = {0, 1, 5, 47, 0x80000000u, UINT32_MAX};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    uint32_t n = inputs[i];
    uint32_t record[] = {(uintptr_t)native_consume, n};
    uint32_t expected = machine_wrap(record);
    if (expected != (RECEIVER ? n - 5 : 47 - n)) return 1;
    record[0] = (uintptr_t)consume;
    if ((uint32_t)wrap()"
          << (LLVM ? "(uintptr_t)" : "") << R"(record) != expected)
      return 2;
  }
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source, {"-m32", Level, "-fno-strict-aliasing"});
#else
      testing::Test::RecordProperty("native_i386_execution",
                                    "requires Linux x86");
#endif
    }
  }
}

TEST(I386CallContract, AStackAddressUsedToWriteBothWordsIsNotAReceiver) {
  checkStackAddressCall(false);
}

TEST(I386CallContract, FreeingAStackReceiverKeepsAnIndependentEDX) {
  checkStackAddressCall(true);
}

TEST(I386CallContract, StackAddressSetupRequiresCompleteEvidence) {
  const auto Check = [](std::vector<uint8_t> Load, uint8_t Release,
                        uint8_t CallTarget, bool Narrow = false) {
    std::vector<uint8_t> Code = {0x8b, 0x44, 0x24, 4, // mov eax, [esp+4]
                                 0x83, 0xec, 8};      // sub esp, 8
    Code.insert(Code.end(), Load.begin(), Load.end());
    Code.insert(Code.end(), {0x89, 0xe1}); // mov ecx, esp
    if (Narrow)
      Code.push_back(0x66);
    Code.insert(Code.end(), {0x89, 0x51, 4,        // mov [ecx+4], edx/dx
                             0xc7, 1, 47, 0, 0, 0, // mov [ecx], 47
                             0xff, CallTarget,     // call eax/edx
                             0x83, 0xc4, Release,  // add esp, Release
                             0xc3});
    auto Image = makeImage(Code, {});
    addTextSection(Image);
    llvm::LLVMContext Context;
    PipelineOptions Opts;
    Opts.OnlyFunctionEntries = {Text};
    Opts.EmitDumpOutput = false;
    const auto Result = Pipeline().run(Image, Context, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    EXPECT_FALSE(Calls.front().StackAddressSetup);
  };
  const std::vector<uint8_t> Fields = {0x8b, 0x50, 4, // mov edx, [eax+4]
                                       0x8b, 0x00};   // mov eax, [eax]
  Check(Fields, 4, 0xd0);                      // the callee can pop a word
  Check(Fields, 8, 0xd0, true);                // partial second field
  Check({0x8b, 0x10}, 8, 0xd2);                // EDX is itself the target
  Check({0x8b, 0x50, 4, 0x8b, 0x02}, 8, 0xd0); // EDX addresses the target
}

void checkIndirectReceiver(const BinaryImage &Image) {
  llvm::LLVMContext Context;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  const auto Result = Pipeline().run(Image, Context, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions C;
  C.TheArch = Image.Arch;
  C.Format = Image.Format;
  C.Image = &Image;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
  source_call_execution_test::checkSyntax(
      Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
  Source += R"(
static uint32_t consume(uintptr_t self, uint32_t n) {
  return n - ((const uint32_t *)self)[2];
}
int main(void) {
  uint32_t record[] = {(uintptr_t)consume, 47, 5};
  return wrap((void *)record) != 42;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Source, {"-m32", Level, "-fno-strict-aliasing"});
#else
  testing::Test::RecordProperty("native_i386_execution", "requires Linux x86");
#endif
}

// A member call can pop its argument and leave the caller to free one
// word of padding. The same add esp, 4 now leaves ECX as the receiver.
TEST(I386CallContract, FreeingPaddingKeepsAnIndirectCallsReceiver) {
  auto Image = makeImage({0x8b, 0x4c, 0x24, 0x04, // mov ecx, [esp+4]
                          0x8b, 0x01,             // mov eax, [ecx]
                          0x83, 0xec, 0x04,       // sub esp, 4
                          0xff, 0x71, 0x04,       // push [ecx+4]
                          0xff, 0xd0,             // call eax
                          0x83, 0xc4, 0x04,       // add esp, 4
                          0xc3},
                         {});
  checkIndirectReceiver(Image);
}

TEST(I386CallContract, FreeingTwoLocalsKeepsTheSeparateRegisterInputs) {
  auto Image = makeImage({0x8b, 0x4c, 0x24, 0x04,          // mov ecx, [esp+4]
                          0x83, 0xec, 8,                   // sub esp, 8
                          0x8b, 0x51, 4,                   // mov edx, [ecx+4]
                          0x8b, 0x01,                      // mov eax, [ecx]
                          0x89, 0x54, 0x24, 4,             // mov [esp+4], edx
                          0xc7, 4,    0x24, 9,    0, 0, 0, // mov dword [esp], 9
                          0xff, 0xd0,                      // call eax
                          0x83, 0xc4, 8,                   // add esp, 8
                          0xc3},
                         {});
  addTextSection(Image);
  checkIndirectReceiver(Image);
}

TEST(I386CallContract, AReloadedTargetCanHaveAnIndependentReceiver) {
  auto Image =
      makeImage({0x55, 0x89, 0xe5,             // push ebp; mov ebp,esp
                 0x83, 0xec, 8,                // sub esp,8
                 0x8b, 0x4d, 8,                // mov ecx,[ebp+8]
                 0x8b, 1,    0x89, 0x45, 0xfc, // mov eax,[ecx]; save target
                 0xff, 0x71, 4,                // push record[1]
                 0x8b, 0x45, 0xfc, 0xff, 0xd0, // reload and call eax
                 0x83, 0xc4, 4,    0x89, 0xec, 0x5d, 0xc3},
                {});
  addTextSection(Image);
  checkIndirectReceiver(Image);
}

TEST(I386CallContract, FreeingAFrameSlotKeepsAnIndependentReceiver) {
  auto Image = makeImage({0x55, 0x8b, 0xec, // push ebp; mov ebp, esp
                          0x83, 0xec, 0x08, // sub esp, 8
                          0x8b, 0x4d, 0x08, // mov ecx, [ebp+8]
                          0x8b, 0x01, 0x89, 0x45,
                          0xf8,             // mov eax, [ecx]; mov [ebp-8], eax
                          0xff, 0x71, 0x04, // push [ecx+4]
                          0xff, 0x55, 0xf8, // call [ebp-8]
                          0x83, 0xc4, 0x04, // add esp, 4
                          0x8b, 0xe5, 0x5d, 0xc3}, // mov esp, ebp; pop ebp; ret
                         {});
  addTextSection(Image);
  checkIndirectReceiver(Image);
}

TEST(I386CallContract, PhysicalCallReturnSlotsDoNotKeepOldSourceConstants) {
  for (bool Rewrite : {false, true})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      // PUSH 19 releases exactly the four bytes overwritten by the next CALL.
      std::vector<uint8_t> Code = {0x83, 0xec, 16, 0x6a, 19, 0x83, 0xc4, 4};
      const auto Call = callThroughSlot(Iat);
      Code.insert(Code.end(), Call.begin(), Call.end());
      const va_t ReturnPC = Text + Code.size();
      if (Rewrite)
        Code.insert(Code.end(), {0xc7, 0x44, 0x24, 0xfc, 19, 0, 0, 0});
      Code.insert(Code.end(), {0x8b, 0x44, 0x24, 0xfc, 0x83, 0xc4, 16, 0xc3});
      auto Image = makeImage(Code, {"rand"});
      Image.Format = Format;
      if (Format == BinaryFormat::ELF)
        Image.Symbols.front().Name = "wrap";
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "rand", 0, ImportStorageEvidence::LoaderBind));
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << Rewrite << ':' << unsigned(Format)
                                          << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          const auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Format;
          COptions.Image = &Image;
          COptions.EmitIncludes = false;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          const std::string Standalone =
              "#include <stdint.h>\nint rand(void);\n" + Source;
          source_call_execution_test::checkSyntax(
              Standalone, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
          std::string Oracle;
          llvm::raw_string_ostream Native(Oracle);
          Native << R"(
#include <sys/mman.h>
#include <string.h>
static unsigned calls;
int rand(void) { ++calls; return 13; }
static int check_native(void) {
  static const uint8_t original[] = {)";
          for (uint8_t Byte : Code)
            Native << unsigned(Byte) << ',';
          Native << "};\n  const size_t size = " << Iat - Text + 4 << ";\n"
                 << R"(
  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  // UBSan reads its function-type prefix before an indirect call target.
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  uint32_t target = (uint32_t)(uintptr_t)rand;
)";
          Native << "  uint32_t slot = (uint32_t)(uintptr_t)(code + "
                 << Iat - Text << ");\n"
                 << "  memcpy(code + " << Iat - Text << ", &target, 4);\n"
                 << "  memcpy(code + " << ReturnPC - Text - 4
                 << ", &slot, 4);\n"
                 << "  uint32_t expected = "
                 << (Rewrite ? "19"
                             : "(uint32_t)(uintptr_t)(code + " +
                                   std::to_string(ReturnPC - Text) + ")")
                 << ";\n"
                 << R"(
  calls = 0;
  __builtin___clear_cache((char *)code, (char *)code + size);
  uint32_t actual = ((uint32_t (*)(void))code)();
  int bad = actual != expected || calls != 1;
  if (munmap(mapping, size + 16)) return 1;
  return bad;
}
int main(void) {
  if (check_native()) return 1;
  calls = 0;
  return (uint32_t)wrap() != )"
                 << (Rewrite ? 19 : ReturnPC) << " || calls != 1;\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Standalone + Oracle,
                {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
          RecordProperty("native_i386_execution", "requires Linux x86");
#endif
        }
    }
}

TEST(I386CallContract, X87StoredBitsReturnThroughTheIntegerRegister) {
  for (bool Pop : {false, true})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      // sub esp,4; fld dword [esp+8]; fstp dword [esp]. The x87 stack
      // is empty again; POP or MOV now returns the stored bits through EAX.
      std::vector<uint8_t> Code = {0x83, 0xec, 4,    0xd9, 0x44,
                                   0x24, 8,    0xd9, 0x1c, 0x24};
      if (Pop)
        Code.push_back(0x58);
      else
        Code.insert(Code.end(), {0x8b, 0x04, 0x24, 0x83, 0xc4, 4});
      Code.push_back(0xc3);
      auto Image = makeImage(Code, {});
      Image.Format = Format;
      if (Format == BinaryFormat::ELF)
        Image.Symbols.front().Name = "wrap";
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << Pop << ':' << unsigned(Format)
                                          << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), 1u);
          const auto &Function = Result.MedFuncs.front();
          ASSERT_TRUE(Function.ReturnType);
          ASSERT_EQ(Function.ReturnType->Kind, NdTypeKind::Int);
          EXPECT_EQ(Function.ReturnType->Size, 4u);
          EXPECT_FALSE(Function.FPReturnViaX87);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Format;
          COptions.Image = &Image;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions));
          } else
            ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
          std::string Oracle;
          llvm::raw_string_ostream Native(Oracle);
          Native << R"(
#include <string.h>
#include <sys/mman.h>
int main(void) {
  static const uint32_t inputs[] = {
    0, 0x80000000, 1, 0x80000001, 0x7fffff, 0x800000,
    0x3f800001, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000,
    0x7fc12345, 0xffc12345, 0x7f812345, 0xff812345
  };
  static const uint8_t original[] = {)";
          for (uint8_t Byte : Code)
            Native << unsigned(Byte) << ',';
          Native << R"(};
  uint8_t *mapping = mmap(0, sizeof(original) + 16,
                          PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  __builtin___clear_cache((char *)code, (char *)code + sizeof(original));
  int failed = 0;
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
    uint32_t expected = ((uint32_t (*)(uint32_t))code)(inputs[i]);
    uint32_t actual = wrap(inputs[i]);
    failed |= actual != expected;
  }
  return munmap(mapping, sizeof(original) + 16) != 0 || failed;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Source + Oracle,
                {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
          RecordProperty("native_i386_integer_return_execution",
                         "requires Linux x86");
#endif
        }
    }
}

TEST(I386CallContract, X87MemoryConversionsKeepNaNsAndRounding) {
  for (uint16_t InputBytes : {4u, 8u})
    for (uint16_t OutputBytes : {4u, 8u}) {
      // mov ecx,[esp+4]; mov edx,[esp+8]; fld [edx]; fstp [ecx];
      // xor eax,eax; ret. Observe the stored bytes, not a C FP return that
      // could itself quiet the signaling NaN before the comparison.
      const std::vector<uint8_t> Code = {
          0x8b,
          0x4c,
          0x24,
          4,
          0x8b,
          0x54,
          0x24,
          8,
          uint8_t(InputBytes == 4 ? 0xd9 : 0xdd),
          2,
          uint8_t(OutputBytes == 4 ? 0xd9 : 0xdd),
          0x19,
          0x31,
          0xc0,
          0xc3};
      auto Image = makeImage(Code, {});
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << InputBytes << ':' << OutputBytes
                                          << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions));
          } else
            ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
          std::string Oracle;
          llvm::raw_string_ostream Native(Oracle);
          Native << "\n#include <string.h>\n#include <sys/mman.h>\n"
                    "#define SOURCE_ADDRESS(value) "
                 << (LLVM ? "((uintptr_t)(value))" : "((void *)(value))")
                 << "\nstatic const uint64_t inputs[] = {";
          if (InputBytes == 4)
            Native << "0, 0x80000000, 1, 0x80000001, 0x7fffff, 0x800000, "
                      "0x3f800001, 0x7f7fffff, 0xff7fffff, 0x7f800000, "
                      "0xff800000, 0x7fc12345, 0xffc12345, 0x7f812345, "
                      "0xff812345";
          else
            Native << "0, 0x8000000000000000ULL, 1, 0x8000000000000001ULL, "
                      "0xfffffffffffffULL, 0x10000000000000ULL, "
                      "0x3ff0000010000000ULL, 0x7fefffffffffffffULL, "
                      "0xffefffffffffffffULL, 0x7ff0000000000000ULL, "
                      "0xfff0000000000000ULL, 0x7ff8123456789abcULL, "
                      "0xfff8123456789abcULL, 0x7ff0123456789abcULL, "
                      "0xfff0123456789abcULL";
          Native << "};\nint main(void) {\n"
                    "  static const uint8_t original[] = {";
          for (uint8_t Byte : Code)
            Native << unsigned(Byte) << ',';
          Native << R"(};
  uint8_t *mapping = mmap(0, sizeof(original) + 16,
                          PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  __builtin___clear_cache((char *)code, (char *)code + sizeof(original));
  uint16_t saved;
  __asm__ volatile("fnstcw %0" : "=m"(saved));
  int failed = 0;
  for (unsigned mode = 0; mode != 4; ++mode) {
    uint16_t control = (saved & ~0xc00u) | (mode << 10);
    __asm__ volatile("fldcw %0" :: "m"(control));
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
      uint64_t expected = 0xa55aa55aa55aa55aULL;
      uint64_t actual = expected;
      ((uint32_t (*)(uintptr_t, uintptr_t))code)(
          (uintptr_t)&expected, (uintptr_t)&inputs[i]);
      wrap(SOURCE_ADDRESS(&actual), SOURCE_ADDRESS(&inputs[i]));
      failed |= actual != expected;
    }
  }
  __asm__ volatile("fldcw %0" :: "m"(saved));
  return munmap(mapping, sizeof(original) + 16) != 0 || failed;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Source + Oracle,
                {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
          RecordProperty("native_i386_conversion_execution",
                         "requires Linux x86");
#endif
        }
    }
}

TEST(I386CallContract, HeaderFloatingImportsDefineTheNormalizedX87Result) {
  class Header : public NullDebugContext {
  public:
    uint16_t Bytes = 8;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_scalar_fp")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.PrototypeFromHeader = true;
      Function.PrototypeLibrary = "test-header";
      Function.CallConv = DebugCallConv::Cdecl;
      Function.ReturnType = NdType::makeFloat(Bytes);
      Function.Params = {{"left", NdType::makeFloat(Bytes)},
                         {"right", NdType::makeFloat(Bytes)}};
      const std::string Type = Bytes == 4 ? "float" : "double";
      Function.PortablePrototypeDeclaration =
          Type + " fixture_scalar_fp(" + Type + " left, " + Type + " right)";
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function =
          Address == Iat ? resolvePrototype("fixture_scalar_fp") : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  for (uint16_t Bytes : {4u, 8u}) {
    Debug.Bytes = Bytes;
    for (bool StoreResult : {false, true}) {
      std::vector<uint8_t> Code;
      auto Push = [&](uint32_t Value) {
        Code.push_back(0x68);
        for (unsigned Byte = 0; Byte < 4; ++Byte)
          Code.push_back(static_cast<uint8_t>(Value >> (8 * Byte)));
      };
      if (Bytes == 8) {
        Push(0xC01A0000);
        Push(0);
        Push(0x40040000);
        Push(0);
      } else {
        Push(0xC0D00000);
        Push(0x40200000);
      }
      const size_t CallOffset = Code.size();
      const auto Call = callThroughSlot(Iat);
      Code.insert(Code.end(), Call.begin(), Call.end());
      Code.insert(Code.end(), {0x83, 0xC4, uint8_t(2 * Bytes)});
      if (StoreResult) {
        // fstp/fld must see the actual post-call TOP, not a stale entry slot.
        Code.insert(Code.end(), {0x83, 0xEC, uint8_t(Bytes),
                                 uint8_t(Bytes == 8 ? 0xDD : 0xD9), 0x1C, 0x24,
                                 uint8_t(Bytes == 8 ? 0xDD : 0xD9), 0x04, 0x24,
                                 0x83, 0xC4, uint8_t(Bytes)});
      }
      Code.push_back(0xC3);
      auto Image = makeImage(Code, {"fixture_scalar_fp"});
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "fixture_scalar_fp", 0, ImportStorageEvidence::LoaderBind));
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(StoreResult);
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        EXPECT_TRUE(Result.MedFuncs.front().FPReturnViaX87);
        ASSERT_TRUE(Result.MedFuncs.front().ReturnType);
        EXPECT_EQ(Result.MedFuncs.front().ReturnType->Size, Bytes);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out,
                                               COptions, &Debug, &Image)
                         : HighCEmitter().emit(Result.HighFuncs, Out, COptions,
                                               &Debug));
        if (!StoreResult) {
          EXPECT_EQ(Source.find("_BitInt(80)"), std::string::npos) << Source;
          EXPECT_EQ(Source.find("long double"), std::string::npos) << Source;
        }
        const std::string Type = Bytes == 4 ? "float" : "double";
        llvm::SmallVector<llvm::StringRef, 2> TargetFlags;
#if defined(__APPLE__) && defined(__aarch64__)
        // The store/reload path preserves x87 rounding with 80-bit values.
        // Compile and execute that representation as x86-64 through Rosetta.
        if (StoreResult)
          TargetFlags = {"-arch", "x86_64"};
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
        // Win64 Clang defaults to 64-bit long double under the MSVC ABI.
        if (StoreResult)
          TargetFlags = {"-mlong-double-80"};
#endif
        source_call_execution_test::compileAndRun(
            Source + "\n" + Type + " fixture_scalar_fp(" + Type + " left, " +
                Type +
                " right) {\n"
                "  if (left != 2.5 || right != -6.5) __builtin_trap();\n"
                "  return 42.25;\n}\n"
                "int main(void) { return wrap() != 42.25; }\n",
            TargetFlags);
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
        std::string Oracle;
        llvm::raw_string_ostream Native(Oracle);
        Native << "\n#include <stdint.h>\n#include <string.h>\n"
                  "#include <sys/mman.h>\n"
                  "static unsigned calls, sample;\n"
                  "static const uint64_t samples[] = {\n";
        if (Bytes == 4)
          Native << "0, 0x80000000, 1, 0x80000001, 0x7fffff, 0x800000, "
                    "0x3f800001, 0x7f7fffff, 0xff7fffff, 0x7f800000, "
                    "0xff800000, 0x7fc12345, 0xffc12345, 0x7f812345";
        else
          Native << "0, 0x8000000000000000ULL, 1, 0x8000000000000001ULL, "
                    "0xfffffffffffffULL, 0x10000000000000ULL, "
                    "0x3ff0000000000001ULL, 0x7fefffffffffffffULL, "
                    "0xffefffffffffffffULL, 0x7ff0000000000000ULL, "
                    "0xfff0000000000000ULL, 0x7ff8123456789abcULL, "
                    "0xfff8123456789abcULL, 0x7ff0123456789abcULL";
        Native << "};\n"
               << Type << " fixture_scalar_fp(" << Type << " left, " << Type
               << " right) {\n"
                  "  if (left != 2.5 || right != -6.5) __builtin_trap();\n"
                  "  ++calls;\n"
               << "  " << Type
               << " result;\n"
                  "  memcpy(&result, &samples[sample], sizeof(result));\n"
                  "  return result;\n}\n"
                  "int main(void) {\n"
                  "  static const uint8_t original[] = {";
        for (uint8_t Byte : Code)
          Native << unsigned(Byte) << ',';
        Native << "};\n  const size_t size = " << Iat - Text + 4 << ";\n"
               << R"(
  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  uint32_t target = (uint32_t)(uintptr_t)fixture_scalar_fp;
)";
        Native
            << "  uint32_t slot = (uint32_t)(uintptr_t)(code + " << Iat - Text
            << ");\n"
            << "  memcpy(code + " << Iat - Text << ", &target, 4);\n"
            << "  memcpy(code + " << CallOffset + 2
            << ", &slot, 4);\n"
               "  __builtin___clear_cache((char *)code, (char *)code + size);\n"
               "  for (sample = 0; sample < sizeof(samples) / "
               "sizeof(*samples);\n"
               "       ++sample) {\n"
               "    calls = 0;\n"
            << "    " << Type << " expected = ((" << Type
            << " (*)(void))code)();\n"
               "    if (calls != 1) return 2;\n"
               "    calls = 0;\n"
            << "    " << Type
            << " actual = wrap();\n"
               "    if (calls != 1 || memcmp(&actual, &expected, "
               "sizeof(actual)))\n"
               "      return 3;\n"
               "  }\n"
               "  return munmap(mapping, size + 16) != 0;\n}\n";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              "#define _GNU_SOURCE\n" + Source + Oracle,
              {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
        RecordProperty("native_i386_fp_execution", "requires Linux x86");
#endif
      }
    }
  }
}

TEST(I386CallContract, ARegisterHeldImportPopsOnEveryCall) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "receive_word")
        return std::nullopt;
      FunctionSym F;
      F.Name = Name.str();
      F.ReturnType = NdType::makeInt(4, false);
      F.Params = {{"value", F.ReturnType}};
      F.CallConv = DebugCallConv::Stdcall;
      F.PlatformConvention = true;
      F.PrototypeLibrary = "test-windows-header";
      F.PrototypeFromHeader = true;
      return F;
    }
    std::optional<FunctionSym> resolveFunction(va_t VA) const override {
      if (VA != Iat)
        return std::nullopt;
      auto F = resolvePrototype("receive_word");
      F->Addr = VA;
      return F;
    }
  } Debug;

  // Save EDI and load the imported pointer just once. Each push uses
  // the same four bytes, despite three consecutive indirect calls.
  auto Image = makeImage({0x57, 0x8b, 0x3d, 0x00,
                          0x30, 0x40, 0x00,       // push edi; mov edi, [Iat]
                          0x6a, 11,   0xff, 0xd7, // push 11; call edi
                          0x6a, 12,   0xff, 0xd7, // push 12; call edi
                          0x6a, 13,   0xff, 0xd7, // push 13; call edi
                          0x5f, 0xc3},            // pop edi; ret
                         {"receive_word"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "receive_word", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = Options.SourceProjection = LLVM;
    const auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Func = Result.MedFuncs.front();
    EXPECT_EQ(Func.FrameSize, 8);
    ASSERT_EQ(Func.CallInfos.size(), 3u);
    for (const auto &Info : Func.CallInfos) {
      EXPECT_TRUE(Info.ArgumentsFromPrototype);
      EXPECT_EQ(Info.Args.size(), 1u);
    }

    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                      &Image));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
      // A captured target keeps its cleanup even though the call must
      // not be re-spelled as another read of the slot.
      EXPECT_NE(Source.find("stdcall"), Source.rfind("stdcall")) << Source;
    }
    source_call_execution_test::checkSyntax(
        Source + R"(
typedef uint32_t (__attribute__((stdcall)) *Expected)(uint32_t);
_Static_assert(__builtin_types_compatible_p(__typeof__(&receive_word),
                                            Expected), "stack ABI");
)",
        {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
  }
}

TEST(I386CallContract, ASpilledImportSurvivesOnlyDisjointByteCalls) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "RtlMoveMemory")
        return std::nullopt;
      auto Pointer = NdType::makePtr(NdType::makeVoid());
      Pointer->Size = 4;
      FunctionSym F;
      F.Name = Name.str();
      F.ReturnType = NdType::makeVoid();
      F.Params = {{"destination", Pointer},
                  {"source", Pointer},
                  {"count", NdType::makeInt(4, false)}};
      F.CallConv = DebugCallConv::Stdcall;
      F.PlatformConvention = true;
      F.PrototypeLibrary = "test-windows-header";
      F.PrototypeFromHeader = true;
      return F;
    }
    std::optional<FunctionSym> resolveFunction(va_t VA) const override {
      if (VA != Iat)
        return std::nullopt;
      auto F = resolvePrototype("RtlMoveMemory");
      F->Addr = VA;
      return F;
    }
  } Debug;
  enum class Case { Adjacent, Overlap, ByteWrite, DynamicSize };
  for (auto C :
       {Case::Adjacent, Case::Overlap, Case::ByteWrite, Case::DynamicSize}) {
    SCOPED_TRACE(static_cast<int>(C));
    // The spill at esp+12 starts exactly above all outgoing arguments.
    // Each call pops 12 bytes. Recreate the area before the next reload.
    std::vector<uint8_t> Code{0x83, 0xec, 0x28, 0xa1, 0,    0x30,
                              0x40, 0,    0x89, 0x44, 0x24, 12};
    for (int I = 0; I != 3; ++I) {
      if (I) {
        Code.insert(Code.end(), {0x83, 0xec, 12});
        if (I == 1 && C == Case::ByteWrite)
          Code.insert(Code.end(), {0xc6, 0x44, 0x24, 15, 0});
        Code.insert(Code.end(), {0x8b, 0x44, 0x24, 12});
      }
      const uint8_t Dest = !I && C == Case::Overlap ? 15 : 16;
      Code.insert(Code.end(), {0x8d, 0x4c, 0x24, Dest, 0x89, 0x0c, 0x24, 0x8d,
                               0x4c, 0x24, 24, 0x89, 0x4c, 0x24, 4});
      if (!I && C == Case::DynamicSize)
        Code.insert(Code.end(), {0x89, 0x54, 0x24, 8});
      else
        Code.insert(Code.end(), {0xc7, 0x44, 0x24, 8, 8, 0, 0, 0});
      Code.insert(Code.end(), {0xff, 0xd0});
    }
    Code.insert(Code.end(), {0x83, 0xc4, 28, 0xc3});
    auto Image = makeImage(std::move(Code), {"RtlMoveMemory"});
    Image.Imports.front().Module = "ntoskrnl.exe";
    ASSERT_TRUE(Image.recordImportStorageSlot(
        Iat, "RtlMoveMemory", 0, ImportStorageEvidence::LoaderBind));
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    const auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 3u);
    EXPECT_TRUE(Calls.front().ArgumentsFromPrototype);
    for (size_t I : {1u, 2u}) {
      EXPECT_EQ(Calls[I].ArgumentsFromPrototype, C == Case::Adjacent);
      if (C == Case::Adjacent)
        EXPECT_EQ(Calls[I].Args.size(), 3u);
    }
  }
}

TEST(I386CallContract, AChangedStackOriginInvalidatesTheArgumentArea) {
  auto Image = makeImage({0xc3}, {"RtlMoveMemory"});
  Image.Imports.front().Module = "ntoskrnl.exe";
  for (bool Switch : {false, true}) {
    SCOPED_TRACE(Switch);
    LowFunc F;
    F.Entry = Text;
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = Text;
    const auto Add = [&](NdOp Opcode, NdVar Out,
                         std::initializer_list<NdVar> Args) {
      auto &Op = B.Ops.emplace_back();
      Op.Addr = Text + B.Ops.size();
      Op.Opcode = Opcode;
      Op.Output = Out;
      for (auto Arg : Args)
        Op.addInput(Arg);
    };
    // SP at the start of this block is the outgoing area. EBX keeps
    // the spill address, even when the call uses a different stack.
    const auto SP = NdVar::reg(x86reg::RSP, 4);
    const auto Slot = NdVar::reg(x86reg::RBX, 4);
    const auto Target = NdVar::reg(x86reg::RAX, 4);
    const auto Arg = NdVar::reg(x86reg::RCX, 4);
    Add(NdOp::LOAD, Target, {NdVar::dataAddress(Iat, 4)});
    Add(NdOp::INT_ADD, Slot, {SP, NdVar::cst(12, 4)});
    Add(NdOp::STORE, {}, {Slot, Target});
    Add(NdOp::INT_ADD, Arg, {SP, NdVar::cst(16, 4)});
    Add(NdOp::STORE, {}, {SP, Arg});
    Add(NdOp::INT_ADD, Arg, {SP, NdVar::cst(8, 4)});
    Add(NdOp::STORE, {}, {Arg, NdVar::cst(4, 4)});
    if (Switch)
      Add(NdOp::COPY, SP, {NdVar::reg(x86reg::RDX, 4)});
    Add(NdOp::INDIR_CALL, {}, {Target});
    Add(NdOp::LOAD, Target, {Slot});
    Add(NdOp::INDIR_CALL, {}, {Target});
    const auto Facts = importedCallSlotFacts(
        F, Image, {}, nullptr, [](va_t VA) { return VA == Iat; },
        [](va_t VA) { return VA == Iat ? 12u : 0u; });
    EXPECT_EQ(Facts.Calls.size(), Switch ? 1u : 2u);
    EXPECT_EQ(Facts.Reloads.size(), Switch ? 0u : 1u);
  }
}

TEST(I386CallContract, HeaderWideIntegerKeepsItsWidthAndStackCleanup) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_wide")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeInt(4, false);
      Function.Params = {{"first", NdType::makeInt(4, false)},
                         {"sequence", NdType::makeInt(8, false)},
                         {"last", NdType::makeInt(4, false)}};
      Function.CallConv = DebugCallConv::Stdcall;
      Function.PrototypeLibrary = "test-windows-header";
      Function.PrototypeFromHeader = true;
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Iat)
        return std::nullopt;
      auto Function = resolvePrototype("fixture_wide");
      Function->Addr = Address;
      return Function;
    }
  } Debug;
  // Forward four distinct incoming stack words to three source parameters.
  std::vector<uint8_t> Code;
  for (unsigned I = 0; I < 4; ++I)
    Code.insert(Code.end(), {0xff, 0x74, 0x24, 0x10}); // push [esp + 16]
  const auto Call = callThroughSlot(Iat);
  Code.insert(Code.end(), Call.begin(), Call.end());
  Code.push_back(0xc3);
  auto Image = makeImage(std::move(Code), {"fixture_wide"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_wide", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = Options.SourceProjection = LLVM;
    const auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                      &Image));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    }
    source_call_execution_test::checkSyntax(
        Source + R"(
typedef uint32_t (__attribute__((stdcall)) *Expected)(uint32_t, uint64_t,
                                                      uint32_t);
_Static_assert(__builtin_types_compatible_p(__typeof__(&fixture_wide),
                                            Expected), "stack ABI");
)",
        {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
    source_call_execution_test::compileAndRun(Source + R"(
uint32_t __attribute__((stdcall)) fixture_wide(uint32_t first, uint64_t seq,
                                               uint32_t last) {
    return first == 11 && seq == UINT64_C(0xfedcba9876543210) && last == 29;
}
int main(void) { return wrap(11, 0x76543210, 0xfedcba98, 29) != 1; }
)",
                                              {"-m32"});
#endif
  }
}

TEST(I386CallContract, HeaderQualifiersKeepTheOuterCallingConvention) {
  auto Code = callThroughSlot(Iat);
  Code[1] = 0x25; // jmp [IAT], forwarding the two incoming stack arguments.
  auto Image = makeImage(Code, {"fixture_qualified"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_qualified", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool Stdcall : {false, true})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Stdcall);
      SCOPED_TRACE(LLVM);
      windows_qualified_test::Header Debug;
      Debug.Slot = Iat;
      Debug.PointerBytes = 4;
      Debug.Convention =
          Stdcall ? DebugCallConv::Stdcall : DebugCallConv::Cdecl;
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      Options.OnlyFunctionEntries = {Text};
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      EXPECT_EQ(Result.MedFuncs.front().Params.size(), 2u);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      COptions.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                        &Debug, &Image));
      } else {
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
      }
      const std::string Convention = Stdcall ? "__attribute__((stdcall)) " : "";
      source_call_execution_test::checkSyntax(
          "#include <stdint.h>\n" + Source + "\ntypedef const uint16_t *(" +
              Convention +
              "*Expected)(const uint16_t *, volatile uint32_t *);\n"
              "_Static_assert(__builtin_types_compatible_p("
              "__typeof__(&fixture_qualified), Expected), \"qualified "
              "ABI\");\n",
          {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
    }
}

TEST(I386CallContract, LLVMCCallbackFactoryKeepsBothCallingConventions) {
  class Prototypes : public NullDebugContext {
  public:
    FunctionSym Signature;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      return Name == "SetHandler" ? std::optional(Signature) : std::nullopt;
    }
  } Debug;
  for (bool OuterStdcall : {false, true})
    for (bool InnerStdcall : {false, true}) {
      SCOPED_TRACE(OuterStdcall);
      SCOPED_TRACE(InnerStdcall);
      auto Pointer = NdType::makePtr(NdType::makeVoid());
      Pointer->Size = 4;
      auto Callback = NdType::makePtr(NdType::makeFunc(
          NdType::makeInt(4, true), {Pointer, NdType::makeInt(4, false)},
          InnerStdcall ? types::CallingConvention::Stdcall
                       : types::CallingConvention::Unspecified));
      Callback->Size = 4;
      Debug.Signature.Name = "SetHandler";
      Debug.Signature.PrototypeLibrary = "synthetic-windows";
      Debug.Signature.ReturnType = Callback;
      Debug.Signature.Params = {{"Handler", Callback}};
      Debug.Signature.CallConv =
          OuterStdcall ? DebugCallConv::Stdcall : DebugCallConv::Cdecl;
      llvm::LLVMContext Context;
      llvm::Module Module("callback-factory", Context);
      Module.setDataLayout("e-p:32:32");
      llvm::IRBuilder<> Builder(Context);
      auto *FunctionType = llvm::FunctionType::get(
          Builder.getInt32Ty(), {Builder.getInt32Ty()}, false);
      auto *Factory = llvm::Function::Create(FunctionType,
                                             llvm::GlobalValue::ExternalLinkage,
                                             "_SetHandler", Module);
      Factory->setCallingConv(OuterStdcall ? llvm::CallingConv::X86_StdCall
                                           : llvm::CallingConv::C);
      auto *Wrapper = llvm::Function::Create(
          FunctionType, llvm::GlobalValue::ExternalLinkage, "_wrap", Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Wrapper));
      auto *Call = Builder.CreateCall(Factory, {Wrapper->getArg(0)});
      Call->setCallingConv(Factory->getCallingConv());
      Builder.CreateRet(Call);
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Arch::X86;
      Options.Format = BinaryFormat::COFF;
      Options.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug));
      ASSERT_NE(Source.find("SetHandler("), std::string::npos) << Source;
      const std::string Inner = InnerStdcall ? "__attribute__((stdcall)) " : "";
      const std::string Outer = OuterStdcall ? "__attribute__((stdcall)) " : "";
      source_call_execution_test::checkSyntax(
          "#include <stdint.h>\n" + Source + "\ntypedef int32_t (" + Inner +
              "*ExpectedCallback)(void*, uint32_t);\n"
              "typedef ExpectedCallback (" +
              Outer +
              "*ExpectedFactory)(ExpectedCallback);\n"
              "_Static_assert(__builtin_types_compatible_p("
              "__typeof__(&SetHandler), ExpectedFactory), \"factory ABI\");\n",
          {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
    }
}

TEST(I386CallContract, OmittedImportStackFactsDoNotDependOnTheSelection) {
  constexpr va_t Other = Text + 0x40;
  constexpr va_t Child = Text + 0x80;
  std::vector<uint8_t> Code(0x100, 0xCC);
  auto CallChild = [&](std::vector<uint8_t> &Body, va_t Entry) {
    const uint32_t Displacement =
        static_cast<uint32_t>(Child - (Entry + Body.size() + 5));
    Body.push_back(0xE8);
    for (unsigned Byte = 0; Byte != 4; ++Byte)
      Body.push_back(static_cast<uint8_t>(Displacement >> (8 * Byte)));
  };
  // caller_a(p): child(p). caller_b(p): memcpy(p,p,0); child(p).
  std::vector<uint8_t> First = {0x8B, 0x44, 0x24, 4, 0x50};
  CallChild(First, Text);
  First.insert(First.end(), {0x83, 0xC4, 4, 0xC3});
  std::copy(First.begin(), First.end(), Code.begin());
  std::vector<uint8_t> Second = {0x8B, 0x44, 0x24, 4, 0x6A, 0, 0x50, 0x50};
  const auto ImportCall = callThroughSlot(Iat);
  Second.insert(Second.end(), ImportCall.begin(), ImportCall.end());
  Second.insert(Second.end(), {0x83, 0xC4, 12, 0x8B, 0x44, 0x24, 4, 0x50});
  CallChild(Second, Other);
  Second.insert(Second.end(), {0x83, 0xC4, 4, 0xC3});
  std::copy(Second.begin(), Second.end(), Code.begin() + 0x40);
  // child(p): memcpy(p+4,p,4). Its import is absent from caller_a's body.
  std::vector<uint8_t> Body = {0x8B, 0x44, 0x24, 4,    0x8D, 0x50,
                               4,    0x6A, 4,    0x50, 0x52};
  Body.insert(Body.end(), ImportCall.begin(), ImportCall.end());
  Body.insert(Body.end(), {0x83, 0xC4, 12, 0xC3});
  std::copy(Body.begin(), Body.end(), Code.begin() + 0x80);
  for (const BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (const bool Warm : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(Warm);
      BinaryImage Image = makeImage(Code, {"memcpy"});
      Image.Format = Format;
      for (const auto &[Entry, Name] :
           {std::pair{Other, "caller_b"}, {Child, "child"}}) {
        auto Function = Symbol::makeFunc(Entry);
        Function.Name = Name;
        Image.Symbols.push_back(std::move(Function));
      }
      PipelineAnalysisCache Cache;
      PipelineOptions Options;
      Options.AnalysisCache = &Cache;
      Options.EmitDumpOutput = false;
      if (Warm)
        ASSERT_TRUE(
            Pipeline().warmAnalysisCache(Image, Options, nullptr, {Child}));
      llvm::LLVMContext Context;
      for (const va_t Entry : {Text, Other, Text}) {
        Options.OnlyFunctionEntries = {Entry};
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_TRUE(Result.CalleeSignatureMemo);
        const auto *Read = Result.CalleeSignatureMemo->find(Child);
        ASSERT_TRUE(Read);
        ASSERT_EQ(Read->Conversions.size(), 1u);
        ASSERT_TRUE(Read->Conversions.front().Body);
        EXPECT_EQ(Read->Conversions.front().Body->Params.size(), 1u);
      }
    }
}

/// The call of \p Callee in the HighC of `wrap` in \p Img: the rest of its
/// line from the callee's name.
std::string callIn(const BinaryImage &Img, const std::string &Callee) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  const size_t Body = Source.find(" wrap(");
  const size_t At = Source.find(Callee + "(", Body);
  if (Body == std::string::npos || At == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
  return Source.substr(At, Source.find('\n', At) - At);
}

TEST(I386CallContract, WindowsNonlocalCallsRetainTheirControlFlowContract) {
  for (const char *Name :
       {"_setjmp3", "_setjmpex", "__intrinsic_setjmp", "__intrinsic_setjmpex",
        "__mingw_setjmp", "_longjmpex", "__mingw_longjmp", "opaque_call"})
    for (bool NoOpt : {false, true})
      for (bool RegisterCall : {false, true}) {
        SCOPED_TRACE(Name);
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(RegisterCall);
        const bool NoReturn =
            std::string_view(Name).find("longjmp") != std::string_view::npos;
        const bool ReturnsTwice =
            !NoReturn && std::string_view(Name) != "opaque_call";
        // Two initialized outgoing words, an import call, and an observable
        // ordinary continuation. Only the longjmp entries cut that edge.
        std::vector<uint8_t> Code{0x6a, 0, 0x6a, 0};
        auto Call = callThroughSlot(slot(0));
        if (RegisterCall) {
          Call[0] = 0x8b; // mov ecx,[slot]; call ecx
          Call[1] = 0x0d;
          Call.insert(Call.end(), {0xff, 0xd1});
        }
        Code.insert(Code.end(), Call.begin(), Call.end());
        const va_t Continuation = Text + Code.size();
        Code.insert(Code.end(), {0x83, 0xc4, 8, 0xb8, 7, 0, 0, 0, 0xc3});
        auto Image = makeImage(std::move(Code), {Name});
        ASSERT_TRUE(Image.recordImportStorageSlot(
            slot(0), Name, 0, ImportStorageEvidence::ImportDirectory));
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.LiftMode = Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        Options.OnlyFunctionEntries = {Text};
        const auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        bool SawContinuation = false;
        for (const auto &Function : Result.LowFuncs)
          for (const auto &Block : Function.Blocks)
            for (const auto &Boundary : Block.InstructionBoundaries)
              SawContinuation |= Boundary.Address == Continuation;
        if (!RegisterCall)
          EXPECT_EQ(SawContinuation, !NoReturn);
        const llvm::CallBase *ObservedCall = nullptr;
        for (const auto &Function : *Result.LlvmModule)
          for (const auto &Block : Function)
            for (const auto &Instruction : Block)
              if (const auto *Call =
                      llvm::dyn_cast<llvm::CallBase>(&Instruction)) {
                if (const auto *Target = Call->getCalledFunction();
                    Target && Target->isIntrinsic())
                  continue;
                if (llvm_source_unknown::isValue(Call)) {
                  // The continuation overwrites the actual result and does
                  // not observe any volatile register's remaining state.
                  EXPECT_TRUE(Call->use_empty());
                  EXPECT_FALSE(Call->hasFnAttr(llvm::Attribute::ReturnsTwice));
                  EXPECT_FALSE(Call->hasFnAttr(llvm::Attribute::NoReturn));
                  continue;
                }
                ASSERT_EQ(ObservedCall, nullptr);
                ObservedCall = Call;
              }
        ASSERT_NE(ObservedCall, nullptr);
        EXPECT_EQ(ObservedCall->hasFnAttr(llvm::Attribute::NoReturn), NoReturn);
        EXPECT_EQ(ObservedCall->hasFnAttr(llvm::Attribute::ReturnsTwice),
                  ReturnsTwice);
      }
}

TEST(I386CallContract, AThunkJumpingThroughTheSlotForwardsItsArguments) {
  // `jmp dword ptr [__imp__calloc]`: the thunk calls calloc, not the value
  // it would load from an address, with the two arguments its caller left
  // on the stack.
  std::vector<uint8_t> Code = {0xFF,
                               0x25, // jmp dword ptr [slot]
                               static_cast<uint8_t>(slot(0)),
                               static_cast<uint8_t>(slot(0) >> 8),
                               static_cast<uint8_t>(slot(0) >> 16),
                               static_cast<uint8_t>(slot(0) >> 24)};
  const std::string Call = callIn(makeImage(Code, {"calloc"}), "calloc");
  EXPECT_NE(Call.find("arg0"), std::string::npos) << Call;
  EXPECT_NE(Call.find("arg1"), std::string::npos) << Call;
  EXPECT_EQ(Call.find("unknown value"), std::string::npos) << Call;
}

namespace {
/// \p Code, at most 0x10 bytes at Text, which calls the thunk `_Validate@8`
/// an import library links at Text + 0x10, `jmp dword ptr
/// [__imp__Validate@8]`.
BinaryImage imageWithStdcallThunk(std::vector<uint8_t> Code) {
  EXPECT_LE(Code.size(), 0x10u);
  Code.resize(0x10, 0xCC);
  for (uint8_t B : {0xFF, 0x25, // jmp dword ptr [slot]
                    static_cast<int>(slot(0) & 0xFF),
                    static_cast<int>((slot(0) >> 8) & 0xFF),
                    static_cast<int>((slot(0) >> 16) & 0xFF),
                    static_cast<int>(slot(0) >> 24)})
    Code.push_back(B);
  BinaryImage Img = makeImage(std::move(Code), {"Validate"});
  Img.Imports[0].Module = "kernelbase.dll";
  Symbol Thunk = Symbol::makeFunc(Text + 0x10);
  Thunk.Name = "_Validate@8";
  Img.Symbols.push_back(std::move(Thunk));
  return Img;
}

/// The HighC of `wrap` in \p Img, its declarations included, or its LLVM-C,
/// from a run of the functions at \p Entries.
std::string emitSource(const BinaryImage &Img, bool LLVMC = false,
                       std::set<va_t> Entries = {Text}) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = std::move(Entries);
  Opts.LiftMode = LLVMC;
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  if (!LLVMC)
    EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  else if (!Result.LlvmModule)
    ADD_FAILURE() << "no LLVM module";
  else
    EXPECT_TRUE(
        LLVMCEmitter().emit(*Result.LlvmModule, OS, Options, nullptr, &Img));
  return Source;
}

/// The HighC of `wrap` in \p Img, from a run of the functions at \p Entries.
std::string wrapSource(const BinaryImage &Img,
                       std::set<va_t> Entries = {Text}) {
  const std::string Source = emitSource(Img, false, std::move(Entries));
  return Source.substr(std::min(Source.size(), Source.find(" wrap(")));
}
} // namespace

namespace {
/// The HighC of `wrap` at Text: \p Setup, `call g`, then \p Push (a
/// one-byte `push <reg>`), `call [__imp_free]`, `add esp, 4`, `ret`; with
/// `g` at Text + 0x40: \p Callee. The run decompiles both: i386 summarizes
/// the bodies of a run's own functions.
std::string registerAcrossCall(std::vector<uint8_t> Setup, uint8_t Push,
                               const std::vector<uint8_t> &Callee) {
  constexpr va_t G = Text + 0x40;
  std::vector<uint8_t> Code(0x60, 0xCC);
  std::vector<uint8_t> Wrap = std::move(Setup);
  const uint32_t Delta = static_cast<uint32_t>(G - (Text + Wrap.size() + 5));
  Wrap.insert(Wrap.end(), {0xE8, static_cast<uint8_t>(Delta),
                           static_cast<uint8_t>(Delta >> 8),
                           static_cast<uint8_t>(Delta >> 16),
                           static_cast<uint8_t>(Delta >> 24), Push});
  for (uint8_t B : callThroughSlot(slot(0)))
    Wrap.push_back(B);
  Wrap.insert(Wrap.end(), {0x83, 0xC4, 0x04, 0xC3});
  std::copy(Wrap.begin(), Wrap.end(), Code.begin());
  std::copy(Callee.begin(), Callee.end(), Code.begin() + (G - Text));
  BinaryImage Img = makeImage(Code, {"free"});
  Symbol Function = Symbol::makeFunc(G);
  Function.Name = "_g";
  Img.Symbols.push_back(std::move(Function));
  return wrapSource(Img, {Text, G});
}
} // namespace

namespace {
/// An ELF image of \p Code, the function `wrap`, which calls \p Imports
/// through their slots.
BinaryImage makeELFImage(std::vector<uint8_t> Code,
                         const std::vector<const char *> &Imports) {
  BinaryImage Img = makeImage(std::move(Code), Imports);
  Img.Format = BinaryFormat::ELF;
  Img.Symbols.front().Name = "wrap";
  for (Import &Imp : Img.Imports)
    Imp.Module = "libm.so.6";
  return Img;
}

/// Runs the C both routes give `wrap` in \p Img between \p Prelude and
/// \p Driver on i386, after \p Check has read it. \p Entries selects the
/// functions to decompile, all of the image where it is empty.
void runOnI386(const BinaryImage &Img, const std::string &Prelude,
               const std::string &Driver,
               llvm::function_ref<void(const std::string &)> Check,
               const std::set<va_t> &Entries = {Text}) {
  for (const bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    const std::string Source = emitSource(Img, LLVMC, Entries);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    Check(Source);
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun("#define _GNU_SOURCE 1\n" +
                                                    Prelude + Source + Driver,
                                                {"-m32", Level});
#else
    testing::Test::RecordProperty("native_i386_execution",
                                  "requires Linux x86");
#endif
  }
}

/// Runs \p Code, which calls its math \p Imports, as runOnI386 does: from an
/// ELF image, whose headers declare them, and from a PE one, where only their
/// names say what they take; alone, and with the whole image.
void runMathOnI386(const std::vector<uint8_t> &Code,
                   const std::vector<const char *> &Imports,
                   const std::string &Prelude, const std::string &Driver,
                   llvm::function_ref<void(const std::string &)> Check) {
  BinaryImage Windows = makeImage(Code, Imports);
  for (Import &Imp : Windows.Imports) {
    Imp.Module = "ucrtbase.dll";
    // As the PE loader does for each slot of the import address table.
    ASSERT_TRUE(Windows.recordImportStorageSlot(
        Imp.IATAddr, Imp.Name, 0, ImportStorageEvidence::ImportDirectory));
  }
  const BinaryImage Linux = makeELFImage(Code, Imports);
  for (const BinaryImage *Img : {&Linux, &std::as_const(Windows)})
    for (const bool Alone : {true, false}) {
      SCOPED_TRACE(Img == &Linux ? "ELF" : "PE");
      SCOPED_TRACE(Alone ? "one function" : "whole image");
      runOnI386(*Img, Prelude, Driver, Check,
                Alone ? std::set<va_t>{Text} : std::set<va_t>{});
    }
}
} // namespace

TEST(I386CallContract, MathImportsReturnWhatTheirHeadersDeclare) {
  // void wrap(double x, long long *sum) {
  //   unsigned e = ilogb(x); e += lrint(x); *sum = llrint(x) + e; }
  // An int and a long come back in EAX and a long long in EDX:EAX, none of
  // them on the x87 stack.
  std::vector<uint8_t> Code = {0x83, 0xEC, 0x2C}; // sub esp, 0x2c
  const auto Call = [&](size_t Index) {
    // fld qword ptr [esp+0x30]; fstp qword ptr [esp]; call [slot]
    Code.insert(Code.end(), {0xDD, 0x44, 0x24, 0x30, 0xDD, 0x1C, 0x24});
    const std::vector<uint8_t> Through = callThroughSlot(slot(Index));
    Code.insert(Code.end(), Through.begin(), Through.end());
  };
  Call(0);
  Code.insert(Code.end(), {0x89, 0x44, 0x24, 0x20}); // mov [esp+0x20], eax
  Call(1);
  Code.insert(Code.end(), {0x01, 0x44, 0x24, 0x20}); // add [esp+0x20], eax
  Call(2);
  Code.insert(Code.end(), {0x03, 0x44, 0x24, 0x20,   // add eax, [esp+0x20]
                           0x83, 0xD2, 0x00,         // adc edx, 0
                           0x8B, 0x4C, 0x24, 0x38,   // mov ecx, [esp+0x38]
                           0x89, 0x01,               // mov [ecx], eax
                           0x89, 0x51, 0x04,         // mov [ecx+4], edx
                           0x83, 0xC4, 0x2C, 0xC3}); // add esp, 0x2c; ret
  runMathOnI386(Code, {"ilogb", "lrint", "llrint"},
                R"(#include <math.h>
#define ilogb neverd_test_ilogb
#define lrint neverd_test_lrint
#define llrint neverd_test_llrint
int ilogb(double);
long lrint(double);
long long llrint(double);
)",
                R"(
int ilogb(double value) { return value == 2.5 ? 3 : -1000; }
long lrint(double value) { return value == 2.5 ? 40 : -1000; }
long long llrint(double value) {
  return value == 2.5 ? 0x5fffffff0LL : -1000;
}
int main(void) {
  long long sum = 0;
  ((void (*)(double, long long *))wrap)(2.5, &sum);
  return sum != 0x5fffffff0LL + 43;
}
)",
                [](const std::string &) {});
}

TEST(I386CallContract, AFloatResultLeavesNoResultInEAX) {
  // void wrap(float *v, float a) {
  //   float s = sinf(a), x = v[0]; v[0] = x * s; v[1] = x + s; }
  // sinf returns in ST0, and wrap pops each value it computes there. What
  // sinf happened to leave in EAX is no result either.
  std::vector<uint8_t> Code = {0x53,                    // push ebx
                               0x83, 0xEC, 0x14,        // sub esp, 0x14
                               0x8B, 0x5C, 0x24, 0x1C,  // mov ebx, [esp+0x1c]
                               0xFF, 0x74, 0x24, 0x20}; // push [esp+0x20]
  const std::vector<uint8_t> Call = callThroughSlot(slot(0));
  Code.insert(Code.end(), Call.begin(), Call.end());
  Code.insert(Code.end(), {0xD9, 0x03,       // fld dword ptr [ebx]
                           0xD9, 0xC1,       // fld st(1)
                           0xD8, 0xC9,       // fmul st, st(1)
                           0xD9, 0x1B,       // fstp dword ptr [ebx]
                           0xDE, 0xC1,       // faddp st(1), st
                           0xD9, 0x5B, 0x04, // fstp dword ptr [ebx+4]
                           0x83, 0xC4, 0x18, // add esp, 0x18
                           0x5B, 0xC3});     // pop ebx; ret
  runMathOnI386(Code, {"sinf"},
                "#include <math.h>\n#define sinf neverd_test_sinf\n"
                "float sinf(float);\n",
                R"(
float sinf(float value) { return value == 0.5f ? 4.0f : -100.0f; }
int main(void) {
  float v[2] = {3.0f, 0.0f};
  ((void (*)(float *, float))wrap)(v, 0.5f);
  return v[0] != 12.0f || v[1] != 7.0f;
}
)",
                [](const std::string &Source) {
                  EXPECT_NE(Source.find("void wrap("), std::string::npos)
                      << Source;
                });
}

TEST(I386CallContract, AFunctionThatPopsItsX87ValueReturnsNoFloat) {
  // void wrap(double *p, void (*call)(void)) { call(); *p += *p; }
  // It returns the sum only where it leaves it in ST0. A callee behind a
  // pointer hides how deep the x87 stack is after it, and with it the depth
  // at the return.
  for (const bool CallsUnknown : {false, true})
    for (const bool Returns : {false, true}) {
      SCOPED_TRACE(CallsUnknown);
      SCOPED_TRACE(Returns);
      std::vector<uint8_t> Code;
      if (CallsUnknown)
        Code = {0xFF, 0x54, 0x24, 0x08}; // call dword ptr [esp+8]
      // mov ecx, [esp+4]; fld qword ptr [ecx]; fadd st, st(0)
      Code.insert(Code.end(), {0x8B, 0x4C, 0x24, 0x04, 0xDD, 0x01, 0xD8, 0xC0});
      // fst or fstp qword ptr [ecx]; ret
      Code.insert(Code.end(), {0xDD, uint8_t(Returns ? 0x11 : 0x19), 0xC3});
      runOnI386(
          makeELFImage(Code, {}), "",
          std::string(R"(
static int called;
static void call(void) { ++called; }
int main(void) {
  double value = 1.5;
)") +
              (Returns ? "  if (((double (*)(double *, void "
                         "(*)(void)))wrap)(&value, call)"
                         " != 3.0)\n    return 1;\n"
                       : "  ((void (*)(double *, void (*)(void)))wrap)(&value, "
                         "call);\n") +
              "  return value != 3.0 || called != " +
              (CallsUnknown ? "1" : "0") + ";\n}\n",
          [&](const std::string &Source) {
            EXPECT_EQ(Source.find("double wrap(") != std::string::npos, Returns)
                << Source;
            if (!Returns && !CallsUnknown)
              EXPECT_NE(Source.find("void wrap("), std::string::npos) << Source;
          });
    }
}

TEST(I386CallContract, AFloatPushedOnEachWayOutIsTheResult) {
  // double wrap(double *p, void (*call)(void)) {
  //   call(); return signbit(*p) ? -*p : *p; }
  // The callee behind the pointer hides how deep the x87 stack is, but each
  // return leaves a value its own block pushed after the call.
  const std::vector<uint8_t> Code = {
      0xFF, 0x54, 0x24, 0x08, // call dword ptr [esp+8]
      0x8B, 0x4C, 0x24, 0x04, // mov ecx, [esp+4]
      0x83, 0x79, 0x04, 0x00, // cmp dword ptr [ecx+4], 0
      0x78, 0x03,             // js to the negation
      0xDD, 0x01, 0xC3,       // fld qword ptr [ecx]; ret
      0xDD, 0x01, 0xD9, 0xE0, // fld qword ptr [ecx]; fchs
      0xC3};                  // ret
  runOnI386(makeELFImage(Code, {}), "", R"(
static int called;
static void call(void) { ++called; }
int main(void) {
  double (*magnitude)(double *, void (*)(void)) =
      (double (*)(double *, void (*)(void)))wrap;
  double values[] = {-1.5, 2.5};
  return magnitude(&values[0], call) != 1.5 ||
         magnitude(&values[1], call) != 2.5 || called != 2;
}
)",
            [](const std::string &Source) {
              EXPECT_NE(Source.find("double wrap("), std::string::npos)
                  << Source;
            });
}

TEST(I386CallContract, AStoredDoubleFillsBothOfItsArgumentWords) {
  // void wrap(FILE *f, double d) {
  //   fwrite("%d %g", 1, 2, f); printf("%d %g", 1, d); }
  // The double's store covers the words that held fwrite's count and stream.
  // The older store of the stream is no high word of the double.
  constexpr va_t Format = 0x404000;
  std::vector<uint8_t> Code = {0x83, 0xEC, 0x1C,       // sub esp, 0x1c
                               0x8B, 0x44, 0x24, 0x20, // mov eax, [esp+0x20]
                               0x89, 0x44, 0x24, 0x0C, // mov [esp+0xc], eax
                               0xC7, 0x44, 0x24, 0x08, // mov [esp+8], 2
                               0x02, 0x00, 0x00, 0x00};
  const auto Begin = [&](size_t Import) {
    // mov [esp+4], 1; mov [esp], Format; call [slot]
    Code.insert(Code.end(),
                {0xC7, 0x44, 0x24, 0x04, 0x01, 0x00, 0x00, 0x00, 0xC7, 0x04,
                 0x24, uint8_t(Format), uint8_t(Format >> 8),
                 uint8_t(Format >> 16), uint8_t(Format >> 24)});
    const std::vector<uint8_t> Call = callThroughSlot(slot(Import));
    Code.insert(Code.end(), Call.begin(), Call.end());
  };
  Begin(0);
  // fld qword ptr [esp+0x24]; fstp qword ptr [esp+8]
  Code.insert(Code.end(), {0xDD, 0x44, 0x24, 0x24, 0xDD, 0x5C, 0x24, 0x08});
  Begin(1);
  Code.insert(Code.end(), {0x83, 0xC4, 0x1C, 0xC3}); // add esp, 0x1c; ret
  BinaryImage Img = makeELFImage(Code, {"fwrite", "printf"});
  const llvm::StringRef Text = "%d %g";
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = Format;
  Data.Data.assign(Text.begin(), Text.end());
  Data.Data.push_back(0);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Img.Segments.push_back(std::move(Data));
  runOnI386(Img,
            R"(#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define fwrite neverd_test_fwrite
#define printf neverd_test_printf
size_t fwrite(const void *, size_t, size_t, FILE *);
int printf(const char *, ...);
)",
            R"(
static int written, printed;
size_t fwrite(const void *data, size_t size, size_t count, FILE *stream) {
  written = !memcmp(data, "%d %g", 6) && size == 1 && count == 2 &&
            stream == (FILE *)&written;
  return count;
}
int printf(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  const int number = va_arg(arguments, int);
  const double value = va_arg(arguments, double);
  va_end(arguments);
  printed = !strcmp(format, "%d %g") && number == 1 && value == 2.71828;
  return 0;
}
int main(void) {
  ((void (*)(void *, double))wrap)(&written, 2.71828);
  return !written || !printed;
}
)",
            [](const std::string &) {});
}

TEST(I386CallContract, ARealignedFrameReadsItsArgumentPastCalls) {
  // int wrap(int count) {
  //   int total = count;
  //   for (int i = 0; i < count; ++i) total += lrint(i);
  //   ... total += lrint(count), as often as Calls says ...
  //   return total + count; }
  // GCC code that realigns the stack keeps where its arguments are in EBX,
  // and every use of count reads it there again. No call writes its return
  // address over it: each is made below the frame, where
  // `lea esp, [esp-8]` made room for its double.
  for (const unsigned Calls : {0u, 40u}) {
    SCOPED_TRACE(Calls);
    std::vector<uint8_t> Code = {
        0x8D, 0x4C, 0x24, 0x04,                   // lea ecx, [esp+4]
        0x83, 0xE4, 0xF0,                         // and esp, -16
        0xFF, 0x71, 0xFC,                         // push [ecx-4]
        0x55, 0x89, 0xE5,                         // push ebp; mov ebp, esp
        0x53, 0x51,                               // push ebx; push ecx
        0x83, 0xEC, 0x10,                         // sub esp, 0x10
        0x89, 0xCB,                               // mov ebx, ecx
        0x8B, 0x03, 0x89, 0x45, 0xF4,             // mov eax, [ebx]
                                                  // mov [ebp-0xc], eax
        0xC7, 0x45, 0xF0, 0x00, 0x00, 0x00, 0x00, // mov [ebp-0x10], 0
        0xEB, 0x1D};                              // jmp test
    const std::vector<uint8_t> Through = callThroughSlot(slot(0));
    // sub esp, 8; fild dword ptr [ebp-0x10]; lea esp, [esp-8]
    // fstp qword ptr [esp]; call [slot]; add esp, 0x10; add [ebp-0xc], eax
    std::vector<uint8_t> Call = {0x83, 0xEC, 0x08, 0xDB, 0x45, 0xF0, 0x8D,
                                 0x64, 0x24, 0xF8, 0xDD, 0x1C, 0x24};
    Call.insert(Call.end(), Through.begin(), Through.end());
    Call.insert(Call.end(), {0x83, 0xC4, 0x10, 0x01, 0x45, 0xF4});
    Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(), {0x83, 0x45, 0xF0, 0x01, // add [ebp-0x10], 1
                             0x8B, 0x03,             // test: mov eax, [ebx]
                             0x39, 0x45, 0xF0,       // cmp [ebp-0x10], eax
                             0x7C, 0xDC});           // jl to the call
    for (unsigned I = 0; I < Calls; ++I)
      Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(), {0x8B, 0x03,       // mov eax, [ebx]
                             0x03, 0x45, 0xF4, // add eax, [ebp-0xc]
                             0x8D, 0x65, 0xF8, // lea esp, [ebp-8]
                             0x59, 0x5B, 0x5D, // pop ecx; pop ebx; pop ebp
                             0x8D, 0x61, 0xFC, // lea esp, [ecx-4]
                             0xC3});           // ret
    runOnI386(makeELFImage(Code, {"lrint"}),
              R"(#include <math.h>
#define lrint neverd_test_lrint
long lrint(double);
)",
              R"(
long lrint(double value) { return value * value; }
int main(void) { return wrap(5) != 40 + 25 * )" +
                  std::to_string(Calls) + ";\n}\n",
              [](const std::string &) {});
  }
}

TEST(I386CallContract, ACallKeepsTheVolatileRegistersItsCalleeNeverWrites) {
  // MSVC /O2 passes a value in ECX across a local callee that never writes
  // it, as a throw passes the object a constructor left there: every i386
  // convention lets a callee write EAX, ECX and EDX, but a call keeps those
  // its callee's body never writes.
  //   wrap: mov ecx, 0x1234; call g; push ecx; call [__imp_free];
  //         add esp, 4; ret
  //   g:    mov eax, 7; ret
  const std::string Wrap =
      registerAcrossCall({0xB9, 0x34, 0x12, 0x00, 0x00}, 0x51,
                         {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3});
  const size_t Free = Wrap.find("free(");
  ASSERT_NE(Free, std::string::npos) << Wrap;
  const std::string Call = Wrap.substr(Free, Wrap.find('\n', Free) - Free);
  EXPECT_NE(Call.find("0x1234"), std::string::npos) << Wrap;
  EXPECT_EQ(Wrap.find("no recovered"), std::string::npos) << Wrap;
}

TEST(I386CallContract, ACallerReadsItsOwnEAXAcrossACalleeThatNeverWritesIt) {
  // A callee that never writes EAX leaves the caller's own value there,
  // which the caller then reads as its own: the call gives no result.
  //   wrap: mov eax, 0x539; call g; push eax; call [__imp_free];
  //         add esp, 4; ret
  //   g:    mov ecx, 1; ret
  const std::string Wrap =
      registerAcrossCall({0xB8, 0x39, 0x05, 0x00, 0x00}, 0x50,
                         {0xB9, 0x01, 0x00, 0x00, 0x00, 0xC3});
  const size_t Free = Wrap.find("free(");
  ASSERT_NE(Free, std::string::npos) << Wrap;
  const std::string Call = Wrap.substr(Free, Wrap.find('\n', Free) - Free);
  EXPECT_NE(Call.find("0x539"), std::string::npos) << Wrap;
  EXPECT_EQ(Call.find("g("), std::string::npos) << Wrap;
  EXPECT_EQ(Wrap.find("no recovered"), std::string::npos) << Wrap;
}

TEST(I386CallContract, AnImportTakesNoRegisterThatOnlyOutlivedACall) {
  // MSVC's _except_handler4 passes its ECX to a local helper that reads it
  // and never writes it, then calls _except_handler4_common through its
  // stub with arguments on the stack. A Windows import may be __fastcall,
  // but ECX only outlived the earlier call: the import takes the two stack
  // words alone.
  //   wrap: push 7; call g; push 1; push 2; call stub; add esp, 12; ret
  //   g:    mov eax, ecx; add eax, [esp+4]; ret
  //   stub: jmp [__imp_TakesTwo]
  constexpr va_t G = Text + 0x40, Stub = Text + 0x60;
  std::vector<uint8_t> Code(0x80, 0xCC);
  const auto Rel = [](va_t Next, va_t To) {
    const uint32_t Delta = static_cast<uint32_t>(To - Next);
    return std::vector<uint8_t>{
        static_cast<uint8_t>(Delta), static_cast<uint8_t>(Delta >> 8),
        static_cast<uint8_t>(Delta >> 16), static_cast<uint8_t>(Delta >> 24)};
  };
  std::vector<uint8_t> Wrap = {0x6A, 0x07, 0xE8};
  for (uint8_t B : Rel(Text + 7, G))
    Wrap.push_back(B);
  Wrap.insert(Wrap.end(), {0x6A, 0x01, 0x6A, 0x02, 0xE8});
  for (uint8_t B : Rel(Text + 16, Stub))
    Wrap.push_back(B);
  Wrap.insert(Wrap.end(), {0x83, 0xC4, 0x0C, 0xC3});
  std::copy(Wrap.begin(), Wrap.end(), Code.begin());
  const std::vector<uint8_t> Helper = {0x8B, 0xC1, 0x03, 0x44,
                                       0x24, 0x04, 0xC3};
  std::copy(Helper.begin(), Helper.end(), Code.begin() + (G - Text));
  std::vector<uint8_t> Jump = {0xFF, 0x25};
  for (unsigned Shift = 0; Shift < 32; Shift += 8)
    Jump.push_back(static_cast<uint8_t>(slot(0) >> Shift));
  std::copy(Jump.begin(), Jump.end(), Code.begin() + (Stub - Text));
  BinaryImage Img = makeImage(Code, {"TakesTwo"});
  ASSERT_TRUE(Img.recordImportStub(Stub, 0));
  Symbol Function = Symbol::makeFunc(G);
  Function.Name = "_g";
  Img.Symbols.push_back(std::move(Function));
  const std::string Source = wrapSource(Img, {Text, G});
  const size_t Call = Source.find("TakesTwo(");
  ASSERT_NE(Call, std::string::npos) << Source;
  const std::string Arguments =
      Source.substr(Call, Source.find(')', Call) - Call);
  EXPECT_EQ(std::count(Arguments.begin(), Arguments.end(), ','), 1) << Source;
  EXPECT_NE(Arguments.find("(2, 1"), std::string::npos) << Source;
}

TEST(I386CallContract, AStdcallThunkTakesTheSlotsItsNameSpells) {
  // GCC loads an argument into EDX before it stores it, as MinGW's kernel32
  // calls kernelbase's undocumented NlsValidateLocale: no header declares
  // Validate, but its thunk's decoration says it pops two slots, so the
  // call passes those and no register.
  const std::string Call =
      callIn(imageWithStdcallThunk({0x8B, 0x54, 0x24, 0x04, // mov edx, [esp+4]
                                    0x6A, 0x00,             // push 0
                                    0x52,                   // push edx
                                    0xE8, 0x04, 0x00, 0x00,
                                    0x00,   // call Text + 0x10
                                    0xC3}), // ret
             "Validate");
  EXPECT_NE(Call.find("Validate(arg0, 0)"), std::string::npos) << Call;
}

TEST(I386CallContract, AStdcallImportPopsItsArguments) {
  // The caller reads its own argument at [esp+4] after the call: the stack
  // pointer is where it was before the pushes, since Validate popped them.
  const std::string Source = wrapSource(
      imageWithStdcallThunk({0x6A, 0x07,             // push 7
                             0xFF, 0x74, 0x24, 0x08, // push [esp+8]
                             0xE8, 0x05, 0x00, 0x00,
                             0x00,                   // call Text + 0x10
                             0x03, 0x44, 0x24, 0x04, // add eax, [esp+4]
                             0xC3}));                // ret
  EXPECT_NE(Source.find("Validate(arg0, 7)"), std::string::npos) << Source;
  const size_t Return = Source.find("return ");
  ASSERT_NE(Return, std::string::npos) << Source;
  const std::string Result =
      Source.substr(Return, Source.find(';', Return) - Return);
  // Without the pop the read lands on the pushed 7.
  EXPECT_NE(Result.find("arg0"), std::string::npos) << Source;
  EXPECT_EQ(Result.find("+ 7"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
}

TEST(I386CallContract, HeaderRecordStdcallKeepsItsStackCleanup) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "RecordStatus")
        return std::nullopt;
      auto Record = NdType::makeNamedRecord("Record", 8);
      Record->Alignment = 8;
      Record->Passing = NdRecordPassing::ByValue;
      Record->ScalarLeaves = {{0, 4, false}, {4, 4, false}};
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeInt(4, true);
      Function.Params = {{"Value", Record}};
      Function.CallConv = DebugCallConv::Stdcall;
      Function.PrototypeLibrary = "test-windows-header";
      Function.PrototypeFromHeader = true;
      return Function;
    }
  } Debug;
  // The record is two stack words. The load after the call must read the
  // wrapper's original argument, not the record word left at the old SP.
  std::vector<uint8_t> Code = {0x6A, 7, 0x6A, 3};
  const auto Call = callThroughSlot(Iat);
  Code.insert(Code.end(), Call.begin(), Call.end());
  Code.insert(Code.end(), {0x8B, 0x44, 0x24, 4, 0xC3});
  BinaryImage Image = makeImage(Code, {"RecordStatus"});
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  const auto Result = Pipeline().run(Image, Context, Options, &Debug);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.CallEntryStackPops.count(Iat));
  EXPECT_EQ(Result.CallEntryStackPops.at(Iat), 8);
  CEmitterOptions COptions;
  COptions.TheArch = Image.Arch;
  COptions.Format = Image.Format;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
  EXPECT_NE(Source.find("return arg0;"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
}

TEST(I386CallContract, AStdcallImportIsDeclaredToPopItsArguments) {
  // C compiled from the output leaves the two slots Validate pops to it
  // only by a stdcall declaration: HighC's counts the slots its thunk's
  // name spells, LLVM-C's types them as its call passes them.
  const BinaryImage Img =
      imageWithStdcallThunk({0x6A, 0x07,             // push 7
                             0xFF, 0x74, 0x24, 0x08, // push [esp+8]
                             0xE8, 0x05, 0x00, 0x00,
                             0x00,                   // call Text + 0x10
                             0x03, 0x44, 0x24, 0x04, // add eax, [esp+4]
                             0xC3});                 // ret
  const std::string HighC = emitSource(Img);
  EXPECT_NE(HighC.find("extern __attribute__((stdcall)) int "
                       "Validate(int32_t, int32_t);"),
            std::string::npos)
      << HighC;
  const std::string LLVMC = emitSource(Img, /*LLVMC=*/true);
  EXPECT_NE(LLVMC.find("__attribute__((stdcall)) uint32_t "
                       "Validate(uint32_t, uint32_t);"),
            std::string::npos)
      << LLVMC;
}

TEST(I386CallContract,
     MicrosoftAllocationImportsUseTheirDeclaredStackArgument) {
  for (const char *Name :
       {"??2@YAPAXI@Z", "??_U@YAPAXI@Z", "??3@YAXPAX@Z", "??_V@YAXPAX@Z"})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(LLVM);
      // ECX and EDX are scratch. The exact runtime declaration, rather than
      // nearby register writes, decides the import's one cdecl argument.
      std::vector<uint8_t> Code{0xb9, 99, 0, 0, 0, 0xba, 17, 0, 0, 0, 0x6a, 7};
      const auto Call = callThroughSlot(slot(0));
      Code.insert(Code.end(), Call.begin(), Call.end());
      Code.insert(Code.end(), {0x83, 0xc4, 4, 0xb8, 13, 0, 0, 0, 0xc3});
      const BinaryImage Img = makeImage(std::move(Code), {Name});
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.OnlyFunctionEntries = {Text};
      const PipelineResult Result = Pipeline().run(Img, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
      const auto &Info = Result.MedFuncs.front().CallInfos.front();
      EXPECT_TRUE(Info.ArgumentsFromPrototype);
      const auto &Args = Info.Args;
      ASSERT_EQ(Args.size(), 1u);
      EXPECT_TRUE(Args.front().isConst());
      EXPECT_EQ(Args.front().ConstVal, 7u);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      } else {
        unsigned Calls = 0;
        auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
          if (!E)
            return;
          if (E->Kind == ExprKind::Call && E->CallAddr == slot(0)) {
            ++Calls;
            EXPECT_EQ(E->Operands.size(), 1u) << E->str();
            if (E->Operands.size() == 1) {
              EXPECT_EQ(E->Operands.front()->Kind, ExprKind::Const);
              EXPECT_EQ(E->Operands.front()->ConstVal, 7u);
            }
          }
          E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
        };
        for (const HighFunc &F : Result.HighFuncs)
          for (const HighStmt &S : F.Body)
            forEachExpr(S, [&](const ExprPtr &E) { Visit(Visit, E); });
        EXPECT_EQ(Calls, 1u);
      }
    }
}

TEST(I386CallContract, FixedZeroArgumentImportsDoNotAcquireScratchRegisters) {
  for (bool Declared : {false, true}) {
    SCOPED_TRACE(Declared);
    std::vector<uint8_t> Code{0xb9, 99, 0, 0, 0, 0xba, 17, 0, 0, 0};
    const auto Call = callThroughSlot(slot(0));
    Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(), {0xb8, 13, 0, 0, 0, 0xc3});
    const BinaryImage Img =
        makeImage(std::move(Code), {Declared ? "_errno" : "opaque_call"});
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries = {Text};
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().CallInfos.front().ArgumentsFromPrototype,
              Declared);
    // The unknown Windows routine may be fastcall. A fixed zero-argument
    // declaration instead rules out both incidental register writes.
    unsigned Calls = 0;
    auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
      if (!E)
        return;
      if (E->Kind == ExprKind::Call && E->CallAddr == slot(0)) {
        ++Calls;
        EXPECT_EQ(E->Operands.size(), Declared ? 0u : 2u) << E->str();
      }
      E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
    };
    for (const HighFunc &F : Result.HighFuncs)
      for (const HighStmt &S : F.Body)
        forEachExpr(S, [&](const ExprPtr &E) { Visit(Visit, E); });
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(I386CallContract, PrivateRegisterArgumentsOnTheStackAreNotPrologueSaves) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Direct : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Direct);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(LLVM);
          // EBX is only saved/restored. ESI and EDI are real incoming values:
          // the returned loads read them, and memcpy takes them on the stack.
          std::vector<uint8_t> Code{0x53, 0x6a, 7, 0x57, 0x56};
          if (Direct)
            Code.insert(Code.end(), {0xe8, 0x36, 0, 0, 0});
          else {
            const auto Call = callThroughSlot(slot(0));
            Code.insert(Code.end(), Call.begin(), Call.end());
          }
          Code.insert(Code.end(),
                      {0x83, 0xc4, 12, 0x8b, 0x07, 0x33, 0x06, 0x5b, 0xc3});
          Code.resize(0x40, 0xcc);
          Code.insert(Code.end(), {0xff, 0x25, 0, 0x30, 0x40, 0});
          BinaryImage Img = makeImage(std::move(Code), {"memcpy"});
          Img.Format = Format;
          Img.Symbols.push_back(Symbol::makeFunc(Text + 0x40));
          scanImportThunks(Img);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.NoOpt = NoOpt;
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.OnlyFunctionEntries = {Text};
          const PipelineResult Result = Pipeline().run(Img, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), 1u);
          const MedFunc &F = Result.MedFuncs.front();
          ASSERT_EQ(F.Params.size(), 2u);
          EXPECT_EQ(F.Params[0].RegOff, x86reg::RSI);
          EXPECT_EQ(F.Params[1].RegOff, x86reg::RDI);
          ASSERT_EQ(F.CallInfos.size(), 1u);
          EXPECT_TRUE(F.CallInfos.front().ArgumentsFromPrototype);
          const auto &Args = F.CallInfos.front().Args;
          ASSERT_EQ(Args.size(), 3u);
          EXPECT_EQ(Args[0].RegOff, x86reg::RSI);
          EXPECT_EQ(Args[1].RegOff, x86reg::RDI);
          EXPECT_TRUE(Args[2].isConst());
          EXPECT_EQ(Args[2].ConstVal, 7u);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          } else {
            std::string Source;
            llvm::raw_string_ostream Stream(Source);
            CEmitterOptions Emit;
            Emit.TheArch = Img.Arch;
            Emit.Format = Img.Format;
            Emit.Image = &Img;
            ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Stream, Emit));
            EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
          }
        }
}

TEST(I386CallContract, ArgumentsStoredBelowOneAdjustmentAreAllPassed) {
  // MinGW's __getmainargs wrapper: GCC stores its fifth parameter for the
  // call first, then zeroes a local, and computes the other four arguments
  // in more ops than a fixed window of them reaches.
  std::vector<uint8_t> Code = {
      0x55,                                     // push ebp
      0x89, 0xE5,                               // mov ebp, esp
      0x53,                                     // push ebx
      0x83, 0xEC, 0x34,                         // sub esp, 0x34
      0x8B, 0x45, 0x18,                         // mov eax, [ebp+0x18]
      0xC7, 0x45, 0xEC, 0xFF, 0xFF, 0xFF, 0xFF, // mov [ebp-0x14], -1
      0xC7, 0x45, 0xF0, 0x00, 0x00, 0x00, 0x00, // mov [ebp-0x10], 0
      0x89, 0x44, 0x24, 0x10,                   // mov [esp+0x10], eax
      0x8B, 0x45, 0x14,                         // mov eax, [ebp+0x14]
      0xC7, 0x45, 0xF4, 0x00, 0x00, 0x00, 0x00, // mov [ebp-0xc], 0
      0x89, 0x44, 0x24, 0x0C,                   // mov [esp+0xc], eax
      0x8D, 0x45, 0xF4,                         // lea eax, [ebp-0xc]
      0x89, 0x44, 0x24, 0x08,                   // mov [esp+8], eax
      0x8D, 0x45, 0xF0,                         // lea eax, [ebp-0x10]
      0x89, 0x44, 0x24, 0x04,                   // mov [esp+4], eax
      0x8D, 0x45, 0xEC,                         // lea eax, [ebp-0x14]
      0x89, 0x04, 0x24,                         // mov [esp], eax
  };
  for (uint8_t B : callThroughSlot(slot(0)))
    Code.push_back(B);
  for (uint8_t B : {0x8B, 0x45, 0xEC, // mov eax, [ebp-0x14]
                    0x8B, 0x5D, 0xFC, // mov ebx, [ebp-4]
                    0xC9,             // leave
                    0xC3})            // ret
    Code.push_back(B);
  const std::string Call =
      callIn(makeImage(Code, {"__getmainargs"}), "__getmainargs");
  EXPECT_NE(Call.find("arg3, "), std::string::npos) << Call;
  EXPECT_NE(Call.find("arg4)"), std::string::npos) << Call;
}

TEST(I386CallContract, AStoreToALocalBetweenPushesIsNoArgument) {
  // calloc(n, size) pushed from the parameters, with a local written
  // between the two pushes.
  std::vector<uint8_t> Code = {
      0x55,                                     // push ebp
      0x89, 0xE5,                               // mov ebp, esp
      0x83, 0xEC, 0x08,                         // sub esp, 8
      0xFF, 0x75, 0x0C,                         // push [ebp+0xc]
      0xC7, 0x45, 0xF8, 0x07, 0x00, 0x00, 0x00, // mov [ebp-8], 7
      0xFF, 0x75, 0x08,                         // push [ebp+8]
  };
  for (uint8_t B : callThroughSlot(slot(0)))
    Code.push_back(B);
  for (uint8_t B : {0x83, 0xC4, 0x08, // add esp, 8
                    0xC9,             // leave
                    0xC3})            // ret
    Code.push_back(B);
  const std::string Call = callIn(makeImage(Code, {"calloc"}), "calloc");
  EXPECT_NE(Call.find("(arg0, arg1)"), std::string::npos) << Call;
  EXPECT_EQ(Call.find('7'), std::string::npos) << Call;
}

TEST(I386CallContract, APoppedPushIsNoArgument) {
  // clang's get-PC `call $+5; pop ebx` pushes the return address and pops
  // it, and `push eax` reserves a slot: a regparm callee that takes ECX gets
  // neither as its argument.
  std::vector<uint8_t> Code = {0x53,                         // push ebx
                               0x50,                         // push eax
                               0xE8, 0x00, 0x00, 0x00, 0x00, // call $+5
                               0x5B,                         // pop ebx
                               0x8D, 0x4C, 0x49, 0x01, // lea ecx, [ecx+ecx*2+1]
                               0xE8, 0x08, 0x00, 0x00, 0x00, // call helper
                               0x83, 0xC4, 0x04,             // add esp, 4
                               0x5B,                         // pop ebx
                               0xC3,                         // ret
                               0xCC, 0xCC, 0xCC,             // padding
                               0x8D, 0x04, 0x09, // helper: lea eax, [ecx+ecx]
                               0xC3};            // ret
  BinaryImage Img = makeImage(Code, {});
  Symbol Helper = Symbol::makeFunc(Text + 0x19);
  Helper.Name = "_helper";
  Img.Symbols.push_back(std::move(Helper));
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text, Text + 0x19};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  const size_t Call = Source.find("helper(", Source.find(" wrap("));
  ASSERT_NE(Call, std::string::npos) << Source;
  const std::string Line = Source.substr(Call, Source.find('\n', Call) - Call);
  // 0x401007 is the address `call $+5` pushes.
  EXPECT_EQ(Line.find("0x401007"), std::string::npos) << Source;
  EXPECT_EQ(Line.find("4198407"), std::string::npos) << Source;
  EXPECT_NE(Line.find("arg0"), std::string::npos) << Source;
}

TEST(I386CallContract, SelectingTheCallerPreservesTheCalleeArgumentContract) {
  enum class Inputs { Stack, Regparm, PreservedRegisters };
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Guessed : {false, true})
      for (Inputs Input :
           {Inputs::Stack, Inputs::Regparm, Inputs::PreservedRegisters})
        for (bool Forwarder : {false, true})
          for (bool Selected : {false, true})
            for (bool NoOpt : {false, true})
              for (bool LLVM : {false, true}) {
                SCOPED_TRACE(
                    std::to_string(static_cast<int>(Format)) + "/" +
                    std::to_string(Guessed) + "/" +
                    std::to_string(static_cast<int>(Input)) + "/" +
                    std::to_string(Forwarder) + "/" + std::to_string(Selected) +
                    "/" + std::to_string(NoOpt) + "/" + std::to_string(LLVM));
                const bool Regparm = Input != Inputs::Stack;
                // Both register and stack setup are present. The callee's
                // actual reads decide which two values the call passes. ECX
                // is scratch, despite being first in the default register
                // order.
                std::vector<uint8_t> Code = {
                    0xb8, 7,    0,    0,   0, // mov eax,7
                    0xba, 11,   0,    0,   0, // mov edx,11
                    0xb9, 99,   0,    0,   0, // mov ecx,99
                    0x6a, 47,   0x6a, 31,     // push 47; push 31
                    0xeb, 0,                  // jmp call_block
                    0xe8, 0x26, 0,    0,   0, // call helper at +0x40
                    0x83, 0xc4, 8,    0xc3};  // add esp,8; ret
                if (Input == Inputs::PreservedRegisters) {
                  Code[0] = 0xbe; // mov esi,7
                  Code[5] = 0xbf; // mov edi,11
                }
                Code.resize(0x40, 0xcc);
                if (Forwarder) {
                  Code.insert(Code.end(), {0xe9, 0x1b, 0, 0, 0});
                  Code.resize(0x60, 0xcc);
                }
                std::vector<uint8_t> Leaf =
                    Regparm ? std::vector<uint8_t>{0x8d, 0x04, 0x10, 0xc3}
                            : std::vector<uint8_t>{0x8b, 0x44, 0x24, 4,   0x03,
                                                   0x44, 0x24, 8,    0xc3};
                if (Input == Inputs::PreservedRegisters)
                  Leaf = {0x8d, 0x04, 0x3e, 0xc3}; // lea eax,[esi+edi]; ret
                Code.insert(Code.end(), Leaf.begin(), Leaf.end());
                // A guessed entry never called is no support body.
                Code.resize(0x80, 0xcc);
                Code.insert(Code.end(), {0x31, 0xc0, 0xc3});
                BinaryImage Img = makeImage(std::move(Code), {});
                Img.Format = Format;
                for (va_t Entry : {Text + 0x40, Text + 0x60}) {
                  if (Entry == Text + 0x60 && !Forwarder)
                    continue;
                  Symbol S = Symbol::makeFunc(Entry);
                  S.Name = Entry == Text + 0x40 ? "helper" : "leaf";
                  S.IsBoundaryGuess = Guessed;
                  Img.Symbols.push_back(std::move(S));
                }
                Symbol Uncalled = Symbol::makeFunc(Text + 0x80);
                Uncalled.IsBoundaryGuess = true;
                Img.Symbols.push_back(std::move(Uncalled));
                llvm::LLVMContext Ctx;
                PipelineOptions Opts;
                Opts.EmitDumpOutput = false;
                Opts.NoOpt = NoOpt;
                Opts.LiftMode = LLVM;
                Opts.SourceProjection = true;
                Opts.OnlyFunctionEntries = {Text};
                if (!Selected) {
                  Opts.OnlyFunctionEntries.insert(Text + 0x40);
                  if (Forwarder)
                    Opts.OnlyFunctionEntries.insert(Text + 0x60);
                }
                const PipelineResult R = Pipeline().run(Img, Ctx, Opts);
                ASSERT_TRUE(R.Success) << R.Error;
                if (R.OmittedCallees)
                  for (const auto &Body : R.OmittedCallees->Bodies)
                    EXPECT_NE(Body->Entry, Text + 0x80);
                ASSERT_EQ(R.MedFuncs.size(), Selected    ? 1u
                                             : Forwarder ? 3u
                                                         : 2u);
                const MedFunc *Caller = nullptr;
                for (const MedFunc &F : R.MedFuncs)
                  if (F.Entry == Text)
                    Caller = &F;
                ASSERT_NE(Caller, nullptr);
                const MedCallInfo *Call = nullptr;
                for (const MedCallInfo &CI : Caller->CallInfos)
                  if (CI.TargetAddr == Text + 0x40)
                    Call = &CI;
                ASSERT_NE(Call, nullptr);
                if (Selected || !LLVM)
                  ASSERT_EQ(Call->Args.size(), 2u);
                else
                  ASSERT_GE(Call->Args.size(), 2u);
                // Follow only representation copies of the two literal inputs;
                // this oracle does not recover register or stack arguments.
                auto literal = [&](MedVar V) -> std::optional<uint64_t> {
                  for (unsigned Depth = 0; Depth != 16; ++Depth) {
                    if (V.isConst())
                      return V.ConstVal;
                    const MedOp *Def = nullptr;
                    for (const MedBlock &B : Caller->Blocks)
                      for (const MedOp &O : B.Ops)
                        if (O.Output.Kind == V.Kind && O.Output.Id == V.Id &&
                            O.Output.SSAVer == V.SSAVer && O.Output.Size &&
                            (O.Opcode == NdOp::COPY ||
                             O.Opcode == NdOp::INT_ZEXT))
                          Def = &O;
                    if (!Def || Def->NumInputs != 1)
                      return std::nullopt;
                    V = Def->Inputs[0];
                  }
                  return std::nullopt;
                };
                EXPECT_EQ(literal(Call->Args[0]), Regparm ? 7u : 31u);
                EXPECT_EQ(literal(Call->Args[1]), Regparm ? 11u : 47u);
                if (LLVM) {
                  ASSERT_NE(R.LlvmModule, nullptr);
                  EXPECT_FALSE(
                      llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
                }
              }
}

TEST(I386CallContract, StoresThroughACopyOfESPAreArgumentsByOffset) {
  // clang -O0 addresses the outgoing area through a copy of ESP and stores
  // in any order, and keeps a computed argument in a callee-saved register.
  std::vector<uint8_t> Code = {
      0x55,             // push ebp
      0x89, 0xE5,       // mov ebp, esp
      0x56,             // push esi
      0x83, 0xEC, 0x14, // sub esp, 0x14
      0x8B, 0x45, 0x08, // mov eax, [ebp+8]
      0x8B, 0x75, 0x0C, // mov esi, [ebp+0xc]
      0x89, 0xE2,       // mov edx, esp
      0x89, 0x02,       // mov [edx], eax
      0x89, 0x72, 0x04, // mov [edx+4], esi
  };
  for (uint8_t B : callThroughSlot(slot(0)))
    Code.push_back(B);
  for (uint8_t B : {0x83, 0xC4, 0x14, // add esp, 0x14
                    0x5E,             // pop esi
                    0x5D,             // pop ebp
                    0xC3})            // ret
    Code.push_back(B);
  const std::string Call = callIn(makeImage(Code, {"calloc"}), "calloc");
  EXPECT_NE(Call.find("(arg0, arg1)"), std::string::npos) << Call;
}

TEST(I386CallContract, AStoreWiderThanASlotFillsEachSlotItCovers) {
  for (bool RegisterTarget : {false, true})
    for (int Overwrite : {-1, 0, 1}) {
      // The MOVSD is a transport of two size_t arguments, not a double
      // argument. A later word store changes only its own argument.
      std::vector<uint8_t> Code = {
          0x55,                         // push ebp
          0x89, 0xE5,                   // mov ebp, esp
          0x83, 0xEC, 0x18,             // sub esp, 0x18
          0xF2, 0x0F, 0x10, 0x45, 0x08, // movsd xmm0, [ebp+8]
          0x89, 0xE0,                   // mov eax, esp
          0xF2, 0x0F, 0x11, 0x00,       // movsd [eax], xmm0
      };
      if (Overwrite >= 0)
        Code.insert(Code.end(), {0xC7, 0x40, uint8_t(Overwrite * 4), 0xEF, 0xBE,
                                 0xAD, 0xDE});
      auto Call = callThroughSlot(slot(0));
      if (RegisterTarget) {
        Call.erase(Call.begin(), Call.begin() + 2);
        Call.insert(Call.begin(), 0xa1);       // mov eax, [Iat]
        Call.insert(Call.end(), {0xff, 0xd0}); // call eax
      }
      Code.insert(Code.end(), Call.begin(), Call.end());
      Code.insert(Code.end(), {0x83, 0xC4, 0x18, 0x5D, 0xC3});
      auto Image = makeImage(Code, {"calloc"});
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "calloc", 0, ImportStorageEvidence::LoaderBind));
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << RegisterTarget << ':' << Overwrite
                                          << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          const auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), 1u);
          const auto &Function = Result.MedFuncs.front();
          ASSERT_EQ(Function.CallInfos.size(), 1u);
          const auto &Arguments = Function.CallInfos.front().Args;
          ASSERT_EQ(Arguments.size(), 2u);
          for (const auto &Argument : Arguments)
            EXPECT_EQ(Argument.Size, 4u);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          COptions.EmitIncludes = false;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          Source = "#include <stdint.h>\n#include <stddef.h>\n"
                   "void *calloc(size_t, size_t);\n" +
                   Source;
          EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
          source_call_execution_test::checkSyntax(
              Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
          const std::string Oracle =
              "\n#undef calloc\nstatic unsigned calls;\n"
              "void *fixture_pair(size_t first, size_t second) {\n"
              "  ++calls;\n"
              "  return (void *)(uintptr_t)(first == " +
              std::string(Overwrite == 0 ? "0xDEADBEEFu" : "0x12345678u") +
              " && second == " +
              std::string(Overwrite == 1 ? "0xDEADBEEFu" : "0x76543210u") +
              " ? 37 : 41);\n}\n"
              "int main(void) { return wrap(0x12345678, 0x76543210) != 37 || "
              "calls != 1; }\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define calloc fixture_pair\n" + Source + Oracle,
                {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
          RecordProperty("native_i386_execution", "requires Linux x86");
#endif
        }
    }
}

/// The HighC signature of the function at Text of \p Img, decompiled alone.
std::string signatureOf(const BinaryImage &Img, const std::string &Name) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  const size_t At = Source.find(" " + Name + "(");
  if (At == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
  const size_t Line = Source.rfind('\n', At) + 1;
  return Source.substr(Line, Source.find('\n', At) - Line);
}

TEST(I386CallContract, ARuntimeDoubleWordRoutineReturnsThePairAlone) {
  // libgcc's __udivdi3 returns its quotient in EDX:EAX.  Decompiled alone no
  // caller reads EDX after it, and its name says it returns the pair.
  const std::vector<uint8_t> Code = {0x8B, 0x44, 0x24, 0x04, // mov eax, [esp+4]
                                     0x8B, 0x54, 0x24, 0x08, // mov edx, [esp+8]
                                     0xC3};                  // ret
  BinaryImage Img = makeImage(Code, {});
  Img.Symbols.front().Name = "___udivdi3";
  const std::string Signature = signatureOf(Img, "__udivdi3");
  EXPECT_NE(Signature.find("64_t __udivdi3("), std::string::npos) << Signature;
  // Without that name nothing shows the high half is a result.
  const std::string Wrap = signatureOf(makeImage(Code, {}), "wrap");
  EXPECT_EQ(Wrap.find("64_t wrap("), std::string::npos) << Wrap;
}

TEST(I386CallContract, AStubOfAVariadicImportPassesItsArgumentsOn) {
  // `jmp dword ptr [__imp__fprintf]` passes every argument on, the variadic
  // ones too.  C passes no `...` on, so the stub hands them to vfprintf, which
  // takes them as fprintf does.
  const std::vector<uint8_t> Code = {0xFF,
                                     0x25, // jmp dword ptr [slot]
                                     static_cast<uint8_t>(slot(0)),
                                     static_cast<uint8_t>(slot(0) >> 8),
                                     static_cast<uint8_t>(slot(0) >> 16),
                                     static_cast<uint8_t>(slot(0) >> 24)};
  const BinaryImage Img = makeImage(Code, {"fprintf"});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  EXPECT_NE(Source.find("wrap jumps to the import fprintf"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("#include <stdarg.h>"), std::string::npos) << Source;
  EXPECT_NE(Source.find("int wrap(FILE *arg0, const char *format, ...) {"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("vfprintf(arg0, format, arguments);"),
            std::string::npos)
      << Source;
}

} // namespace

namespace {

MedVar register32(uint64_t Offset, int Version) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = static_cast<int>(Offset);
  V.SSAVer = Version;
  V.Size = 4;
  V.RegOff = Offset;
  V.TheArch = Arch::X86;
  return V;
}

MedVar temporary32(int Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 4;
  V.TheArch = Arch::X86;
  return V;
}

void copyInto(MedBlock &Block, MedVar Output, MedVar Input) {
  MedOp Op;
  Op.Opcode = NdOp::COPY;
  Op.Output = Output;
  Op.addInput(Input);
  Block.Ops.push_back(Op);
}

/// The call-site arguments of a caller that leaves EDX set in the block of a
/// call to the import `routine` at \p Slot, an import whose signature no
/// table knows, and ECX set in the block before it, with \p Format; and
/// whether the caller gained a parameter.
std::pair<std::vector<MedVar>, bool> importCallArguments(BinaryFormat Format,
                                                         bool SetECX) {
  constexpr va_t Slot = 0x5000;
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "caller";
  Func.Blocks.resize(2);
  Func.Blocks[0].Id = 0;
  Func.Blocks[0].Succs = {1};
  Func.Blocks[1].Id = 1;
  Func.Blocks[1].Preds = {0};
  if (SetECX)
    copyInto(Func.Blocks[0], register32(x86reg::RCX, 1), temporary32(1));
  copyInto(Func.Blocks[1], register32(x86reg::RDX, 1), temporary32(2));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Output = register32(x86reg::RAX, 1);
  Call.addInput(MedVar::makeConst(Slot, 4));
  Func.Blocks[1].Ops.push_back(Call);

  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Format = Format;
  Img.Imports.push_back({"libroutine", "routine", 0, Slot});
  const std::map<va_t, std::string> Names{{Slot, "routine"}};
  recoverCallAbi(Func, Arch::X86, Names, &Img);
  EXPECT_EQ(Func.CallInfos.size(), 1u);
  return {Func.CallInfos.empty() ? std::vector<MedVar>{}
                                 : Func.CallInfos[0].Args,
          !Func.Params.empty()};
}

TEST(I386CallContract, APICPLTEntryJumpsByTheGOTItsCallerHolds) {
  // A shared object's PLT entries, `jmp *name@GOT(%ebx)`, jump by the GOT
  // address the psABI has their caller hold in EBX, which the dynamic section
  // names (DT_PLTGOT).  Each passes its caller's argument on: islower's to
  // islower, and g's to the g the object defines, where the loader starts
  // g's slot.
  constexpr va_t G = 0x320, Plt = 0x3C0, GotPlt = 0x2000;
  constexpr va_t GSlot = GotPlt + 0xC, LowerSlot = GotPlt + 0x10;
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::ELF;
  Img.DynInfo.PltGotAddr = GotPlt;
  const auto AddCode = [&](const char *Name, va_t VA,
                           std::vector<uint8_t> Bytes) {
    Segment Code;
    Code.Name = Name;
    Code.VA = VA;
    Code.Data = std::move(Bytes);
    Code.Size = Code.FileSz = Code.Data.size();
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Segments.push_back(std::move(Code));
  };
  AddCode(".text", G, {0x8B, 0x44, 0x24, 0x04, 0xC3}); // mov eax, [esp+4]; ret
  std::vector<uint8_t> Entries = {0xFF, 0xA3, 0x0C, 0x00, 0x00, 0x00};
  Entries.resize(0x10, 0xCC);                            // jmp *0xc(%ebx)
  for (uint8_t B : {0xFF, 0xA3, 0x10, 0x00, 0x00, 0x00}) // jmp *0x10(%ebx)
    Entries.push_back(B);
  Entries.resize(0x20, 0xCC);
  AddCode(".plt", Plt, std::move(Entries));
  Segment Got;
  Got.Name = ".got.plt";
  Got.VA = GotPlt;
  Got.Size = Got.FileSz = 0x18;
  Got.Data.assign(Got.Size, 0);
  Got.Data[GSlot - GotPlt] = static_cast<uint8_t>(G);
  Got.Data[GSlot - GotPlt + 1] = static_cast<uint8_t>(G >> 8);
  Got.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Got));
  Img.Imports.push_back({"libc.so.6", "g", 0, GSlot});
  Img.Imports.push_back({"libc.so.6", "islower", 0, LowerSlot});
  Img.CodePtrRelocSlots.insert(GSlot);
  ASSERT_TRUE(Img.recordImportStorageSlot(LowerSlot, "islower", 0,
                                          ImportStorageEvidence::LoaderBind));
  Symbol Function = Symbol::makeFunc(G);
  Function.Name = "g";
  Img.Symbols.push_back(std::move(Function));
  scanImportThunks(Img);
  ASSERT_NE(Img.findImportStubAt(Plt), nullptr);
  ASSERT_NE(Img.findImportStubAt(Plt + 0x10), nullptr);

  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {G, Plt, Plt + 0x10};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  for (const char *Call : {"sub_3C0(int32_t arg0) {\n    return g(arg0);",
                           "sub_3D0(int32_t arg0) {\n    return "
                           "(int32_t)islower(arg0);"})
    EXPECT_NE(Source.find(Call), std::string::npos) << Call << "\n" << Source;
  EXPECT_EQ(Source.find("unknown register"), std::string::npos) << Source;
}

// _setjmp3's count describes its variadic DWORDs. Scratch ECX/EDX are not
// extra arguments, including when a direct CALL reaches an import veneer.
// The provider observes argument transport only, not Windows nonlocal unwind.
TEST(I386CallContract, RuntimeVariadicImportsKeepTheirStackPrefixAndTail) {
  for (unsigned Route : {0u, 1u, 2u})
    for (unsigned Tail : {0u, 1u, 3u}) {
      const bool Thunk = Route == 1;
      std::vector<uint8_t> Code{0xb9, 99, 0, 0, 0, 0xba, 17, 0, 0, 0};
      for (unsigned I = Tail; I > 0; --I)
        Code.insert(Code.end(),
                    {0x68, static_cast<uint8_t>(11 * I), 0, 0, 0x80});
      Code.insert(Code.end(), {0x6a, static_cast<uint8_t>(Tail)});
      Code.insert(Code.end(),
                  {0xff, 0x74, 0x24, static_cast<uint8_t>(4 * (Tail + 2))});
      size_t SlotOperand;
      if (Thunk) {
        const auto Relative = static_cast<uint8_t>(0x80 - Code.size() - 5);
        Code.insert(Code.end(), {0xe8, Relative, 0, 0, 0});
        SlotOperand = 0x82;
      } else if (Route == 2) {
        SlotOperand = Code.size() + 1;
        const auto Call = callThroughSlot(Iat);
        Code.push_back(0xa1); // mov eax, [Iat]; call eax
        Code.insert(Code.end(), Call.begin() + 2, Call.end());
        Code.insert(Code.end(), {0xff, 0xd0});
      } else {
        SlotOperand = Code.size() + 2;
        const auto Call = callThroughSlot(Iat);
        Code.insert(Code.end(), Call.begin(), Call.end());
      }
      Code.insert(Code.end(), {0x83, 0xc4, static_cast<uint8_t>(4 * (Tail + 2)),
                               0x83, 0xc0, 1, 0xc3});
      if (Thunk) {
        Code.resize(0x80, 0xcc);
        auto Jump = callThroughSlot(Iat);
        Jump[1] = 0x25;
        Code.insert(Code.end(), Jump.begin(), Jump.end());
      }
      auto Image = makeImage(Code, {"_setjmp3"});
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "_setjmp3", 0, ImportStorageEvidence::ImportDirectory));
      scanImportThunks(Image);
      if (Thunk)
        ASSERT_NE(Image.findImportStubAt(Text + 0x80), nullptr);
      for (bool Whole : {false, true})
        for (bool LLVM : {false, true})
          for (bool NoOpt : {false, true}) {
            SCOPED_TRACE(testing::Message()
                         << Route << ':' << Tail << ':' << LLVM << ':' << NoOpt
                         << ':' << Whole);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            if (!Whole)
              Options.OnlyFunctionEntries = {Text};
            Options.LiftMode = LLVM;
            Options.SourceProjection = true;
            Options.NoOpt = NoOpt;
            const auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            COptions.EmitIncludes = false;
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              ASSERT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
              ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                              COptions, nullptr, &Image));
            } else
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Output, COptions));
            EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos)
                << Source;
            EXPECT_NE(Source.find("__attribute__((returns_twice))"),
                      std::string::npos)
                << Source;
            const std::string Standalone =
                "#include <stdint.h>\ntypedef int jmp_buf[16];\n"
                "int _setjmp3(jmp_buf, int, ...);\n" +
                Source;
            source_call_execution_test::checkSyntax(
                Standalone,
                {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
            std::string Oracle;
            llvm::raw_string_ostream Native(Oracle);
            Native << R"(
#include <stdarg.h>
#include <sys/mman.h>
#include <string.h>
static int buffer[16];
static unsigned calls;
int _setjmp3(int *env, int count, ...) {
  if (env != buffer || count != )"
                   << Tail << R"() __builtin_trap();
  va_list args;
  va_start(args, count);
  uint32_t value = 7;
  for (int i = 0; i < count; ++i) {
    uint32_t word = va_arg(args, uint32_t);
    if (word != (0x80000000u | (11u * (i + 1)))) __builtin_trap();
    value = value * 31u + word;
  }
  va_end(args);
  env[0] = (int)value;
  ++calls;
  return -19;
}
int main(void) {
  static const uint8_t original[] = {)";
            for (uint8_t Byte : Code)
              Native << unsigned(Byte) << ',';
            Native << "};\n  const size_t size = " << Iat - Text + 4 << ";\n"
                   << R"(
  uint8_t *code = mmap(0, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (code == MAP_FAILED) return 1;
  memcpy(code, original, sizeof(original));
  uint32_t target = (uint32_t)(uintptr_t)_setjmp3;
)";
            Native << "  uint32_t slot = (uint32_t)(uintptr_t)(code + "
                   << Iat - Text << ");\n"
                   << "  memcpy(code + " << Iat - Text << ", &target, 4);\n"
                   << "  memcpy(code + " << SlotOperand << ", &slot, 4);\n"
                   << R"(
  __builtin___clear_cache((char *)code, (char *)code + size);
  int expected = ((int (*)(int *))code)(buffer);
  int saved = buffer[0];
  if (expected != -18 || calls != 1) return 1;
  memset(buffer, 0, sizeof(buffer));
  int actual = (int32_t)wrap((uint32_t)(uintptr_t)buffer);
  if (munmap(code, size)) return 1;
  return actual != expected || buffer[0] != saved || calls != 2;
}
)";
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  "#define _GNU_SOURCE\n" + Standalone + Oracle,
                  {"-m32", Level, "-fsanitize=undefined",
                   "-fsanitize-trap=all"});
#else
            RecordProperty("native_i386_execution", "requires Linux x86");
#endif
          }
    }
}

TEST(I386CallContract, NonlocalJumpBufferAgreesWithItsRuntimeHeader) {
  std::vector<uint8_t> Code{0xb9, 99, 0,    0,    0,    0xba, 17,   0,
                            0,    0,  0x6a, 0xf9, 0xff, 0x74, 0x24, 8};
  const auto Call = callThroughSlot(Iat);
  Code.insert(Code.end(), Call.begin(), Call.end());
  Code.push_back(0xc3);
  auto Image = makeImage(Code, {"_longjmpex"});
  ASSERT_TRUE(Image.recordImportStorageSlot(
      Iat, "_longjmpex", 0, ImportStorageEvidence::ImportDirectory));
  for (bool LLVM : {false, true}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    COptions.EmitIncludes = false;
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                      nullptr, &Image));
    } else
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
    // Independent i386 CRT declarations; no runtime unwinding is executed.
    source_call_execution_test::checkSyntax(
        "#include <stdint.h>\ntypedef int jmp_buf[16];\n"
        "__attribute__((noreturn)) void _longjmpex(jmp_buf, int);\n" +
            Source,
        {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
  }
}

TEST(I386CallContract, HeaderVariadicStackPrefixKeepsTheOpenTail) {
  windows_variadic_test::Header Debug;
  Debug.Slot = Iat;
  for (unsigned Tail : {0u, 1u, 3u}) {
    std::vector<uint8_t> Code;
    for (unsigned I = Tail; I > 0; --I)
      Code.insert(Code.end(), {0x6A, static_cast<uint8_t>(11 * I)});
    Code.insert(Code.end(), {0x6A, static_cast<uint8_t>(Tail)});
    Code.insert(Code.end(),
                {0xFF, 0x74, 0x24, static_cast<uint8_t>(4 * (Tail + 2))});
    const auto Call = callThroughSlot(Iat);
    Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(),
                {0x83, 0xC4, static_cast<uint8_t>(4 * (Tail + 2)), 0xC3});
    auto Image = makeImage(Code, {"fixture_variadic"});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Tail);
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      Options.OnlyFunctionEntries = {Text};
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                        &Debug, &Image));
      } else {
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
      }
      source_call_execution_test::compileAndRun(
          Source + windows_variadic_test::oracle(Tail, "wrap"));
    }
  }
}

TEST(I386CallContract, HeaderVariadicTailJumpRetainsItsFixedStackInputs) {
  windows_variadic_test::Header Debug;
  Debug.Slot = Iat;
  auto Code = callThroughSlot(Iat);
  Code[1] = 0x25; // jmp [Iat], forwarding the incoming fixed stack prefix
  auto Image = makeImage(Code, {"fixture_variadic"});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    Options.OnlyFunctionEntries = {Text};
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().Params.size(), 2u);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                      &Image));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    }
    std::string Oracle = windows_variadic_test::oracle(0, "wrap");
    const auto Call = Oracle.find("wrap(-7)");
    ASSERT_NE(Call, std::string::npos);
    Oracle.replace(Call, std::string("wrap(-7)").size(), "wrap(-7, 0)");
    source_call_execution_test::compileAndRun(Source + Oracle);
  }
}

} // namespace

// An ELF import takes every argument on the stack, whether or not its
// signature is known: the ECX and EDX its caller left are no arguments, and
// a live-in ECX below them is no parameter the caller passes on.
TEST(I386CallContract, AnELFImportTakesNoRegisterArgument) {
  const auto [Arguments, GainedParameter] =
      importCallArguments(BinaryFormat::ELF, /*SetECX=*/true);
  EXPECT_TRUE(Arguments.empty());
  const auto [Forwarded, Promoted] =
      importCallArguments(BinaryFormat::ELF, /*SetECX=*/false);
  EXPECT_TRUE(Forwarded.empty());
  EXPECT_FALSE(Promoted);
}

// A Windows import of unknown signature may be __fastcall, so the ECX and
// EDX set before it remain its arguments.
TEST(I386CallContract, AWindowsImportMayTakeECXAndEDX) {
  const auto [Arguments, GainedParameter] =
      importCallArguments(BinaryFormat::COFF, /*SetECX=*/true);
  ASSERT_EQ(Arguments.size(), 2u);
  EXPECT_EQ(Arguments[0], temporary32(1));
  EXPECT_EQ(Arguments[1], temporary32(2));
}

// A register argument a block's entry PHI holds reaches a call only where no
// earlier call in the block changes the register.  Here EDX joins a stored
// callback's address with what an import call left, the join block calls the
// import again, and then a routine reading ECX and EDX: EDX holds that call's
// leftover there, not the join, whose code-address arm the LLVM emitter could
// not give one identity.
TEST(I386CallContract, ABlockPhiIsNoArgumentPastAnEarlierCallInItsBlock) {
  std::vector<uint8_t> Code = {
      0x55,                         // push ebp
      0x8B, 0xEC,                   // mov ebp, esp
      0x53,                         // push ebx
      0x8B, 0x5D, 0x08,             // mov ebx, [ebp+8]
      0x85, 0xDB,                   // test ebx, ebx
      0x74, 0x07,                   // je 0x401012
      0xBA, 0x60, 0x10, 0x40, 0x00, // mov edx, offset callback
      0xEB, 0x0B,                   // jmp 0x40101D
      0xBA, 0x07, 0x00, 0x00, 0x00, // 0x401012: mov edx, 7
  };
  for (uint8_t Byte : callThroughSlot(slot(0))) // call dword ptr [rand]
    Code.push_back(Byte);
  for (uint8_t Byte : callThroughSlot(slot(0))) // 0x40101D: the join
    Code.push_back(Byte);
  for (uint8_t Byte : {0x8B, 0xCB,                   // mov ecx, ebx
                       0xE8, 0x26, 0x00, 0x00, 0x00, // call reads_two
                       0x5B, 0x5D, 0xC3})            // pop; pop; ret
    Code.push_back(Byte);
  Code.resize(0x50, 0xCC);
  for (uint8_t Byte : {0x8D, 0x04, 0x11, 0xC3}) // 0x401050: reads_two
    Code.push_back(Byte);                       // lea eax, [ecx+edx]; ret
  Code.resize(0x60, 0xCC);
  for (uint8_t Byte : {0x33, 0xC0, 0xC3}) // 0x401060: callback
    Code.push_back(Byte);                 // xor eax, eax; ret
  BinaryImage Img = makeImage(Code, {"rand"});
  const std::pair<va_t, const char *> Routines[] = {{Text + 0x50, "_reads_two"},
                                                    {Text + 0x60, "_callback"}};
  for (const auto &[Address, Name] : Routines) {
    Symbol Routine = Symbol::makeFunc(Address);
    Routine.Name = Name;
    Img.Symbols.push_back(std::move(Routine));
  }
  // The base relocation of the mov's imm32 at 0x40100C.
  Img.CodeAddressRelocOperands.emplace(
      Text + 0x0C, RelocatedAddressField{.EncodedValue = Text + 0x60,
                                         .TargetVA = Text + 0x60,
                                         .Width = 4,
                                         .TargetOwnerVA = Text + 0x60});
  const std::set<va_t> Entries = {Text, Text + 0x50, Text + 0x60};

  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = Entries;
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Wrap =
      std::find_if(Result.MedFuncs.begin(), Result.MedFuncs.end(),
                   [](const MedFunc &F) { return F.Entry == Text; });
  ASSERT_NE(Wrap, Result.MedFuncs.end());
  const MedCallInfo *Call = nullptr;
  const MedBlock *CallBlock = nullptr;
  for (const MedBlock &Block : Wrap->Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Text + 0x50) {
        Call = Wrap->findCall(Block.Id, static_cast<int>(I));
        CallBlock = &Block;
      }
    }
  ASSERT_NE(Call, nullptr);
  ASSERT_GE(Call->Args.size(), 2u);
  for (const PhiNode &Phi : CallBlock->Phis)
    EXPECT_FALSE(Call->Args[1].Kind == Phi.Output.Kind &&
                 Call->Args[1].Id == Phi.Output.Id &&
                 Call->Args[1].SSAVer == Phi.Output.SSAVer)
        << "EDX holds what the call before it left, not the block's join";

  llvm::LLVMContext LiftCtx;
  PipelineOptions Lift;
  Lift.EmitDumpOutput = false;
  Lift.LiftMode = true;
  Lift.OnlyFunctionEntries = Entries;
  const PipelineResult Lifted = Pipeline().run(Img, LiftCtx, Lift);
  ASSERT_TRUE(Lifted.Success) << Lifted.Error;
  ASSERT_NE(Lifted.LlvmModule, nullptr);
  EXPECT_FALSE(llvm::verifyModule(*Lifted.LlvmModule, &llvm::errs()));
}
