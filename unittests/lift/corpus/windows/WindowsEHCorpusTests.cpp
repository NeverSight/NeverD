//===- WindowsEHCorpusTests.cpp - Windows PE corpus tests ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "WindowsEHCorpusManifest.h"
#include "gtest/gtest.h"

#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsEHMetadataEncoder.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace neverd;
using namespace neverd::test;

namespace {

Expected<std::vector<WindowsEHArtifactExpectation>> loadExpectations() {
  const std::filesystem::path ManifestPath =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "manifests" /
      "windows-eh.json";
  return loadWindowsEHCorpusManifest(ManifestPath.string(), true);
}

std::string diagnosticsFor(const ExceptionInfo &Info) {
  std::string Result;
  for (const std::string &Diagnostic : Info.Diagnostics) {
    if (!Result.empty())
      Result += "; ";
    Result += Diagnostic;
  }
  for (const ExceptionFunction &Function : Info.Functions)
    for (const std::string &Diagnostic : Function.Diagnostics) {
      if (!Result.empty())
        Result += "; ";
      Result += Diagnostic;
    }
  return Result;
}

bool containsString(ArrayRef<std::string> Values, StringRef Needle) {
  return llvm::any_of(
      Values, [&](const std::string &Value) { return Value == Needle; });
}

bool encodingMatchesArchitecture(ExceptionEncoding Encoding, Arch TheArch) {
  if (TheArch == Arch::ARM)
    return Encoding == ExceptionEncoding::ARM32Packed ||
           Encoding == ExceptionEncoding::ARM32PackedFragment ||
           Encoding == ExceptionEncoding::ARM32Unpacked;
  if (TheArch == Arch::AArch64)
    return Encoding == ExceptionEncoding::ARM64Packed ||
           Encoding == ExceptionEncoding::ARM64PackedFragment ||
           Encoding == ExceptionEncoding::ARM64Unpacked;
  return true;
}

TEST(WindowsEHCorpus, DeclaresCompleteMultiToolchainMatrix) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  EXPECT_EQ(ExpectationsOrErr->size(), 384u);

  std::set<std::string> Toolchains;
  std::set<Arch> Architectures;
  std::map<std::pair<std::string, int>, size_t> ArtifactsByToolset;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    Toolchains.insert(Expectation.Toolchain);
    Architectures.insert(Expectation.ExpectedArch);
    ++ArtifactsByToolset[{Expectation.Toolchain, Expectation.VisualStudioYear}];
  }
  EXPECT_EQ(Toolchains, (std::set<std::string>{"msvc", "clang-cl"}));
  EXPECT_EQ(Architectures,
            (std::set<Arch>{Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}));
  EXPECT_EQ(ArtifactsByToolset, (std::map<std::pair<std::string, int>, size_t>{
                                    {{"clang-cl", 2022}, 48},
                                    {{"msvc", 2019}, 120},
                                    {{"msvc", 2022}, 120},
                                    {{"msvc", 2026}, 96},
                                }));
}

TEST(WindowsEHCorpus, RecordsLoadConfigRuntimeCallableSlots) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  const WindowsEHArtifactExpectation *Probe = nullptr;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.Name != "cxx_eh_probe" || Expectation.Toolchain != "msvc" ||
        Expectation.Architecture != "x86_64" ||
        Expectation.CxxFormat != "fh3" || Expectation.SecurityCookie ||
        Expectation.Optimization != "o0" ||
        Expectation.VisualStudioYear != 2022)
      continue;
    ASSERT_EQ(Probe, nullptr) << "duplicate focused ABI probe";
    Probe = &Expectation;
  }
  ASSERT_NE(Probe, nullptr);

  const std::filesystem::path ArtifactPath =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / Probe->Path;
  std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
  ASSERT_NE(ImageLoader, nullptr);
  auto ImageOrErr = ImageLoader->load(ArtifactPath);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << toString(ImageOrErr.takeError());

  // This immutable artifact's modern load-configuration directory names the
  // CastGuard and guarded-memcpy runtime-owned callable slots at these RVAs.
  // CastGuard starts null and therefore has no relocation; guarded memcpy is
  // statically initialized as well as runtime-owned.  Those two facts must
  // remain distinct in the image model.
  const va_t CastGuardSlot = ImageOrErr->Base + 0x3200;
  const va_t GuardMemcpySlot = ImageOrErr->Base + 0x3208;
  EXPECT_TRUE(ImageOrErr->hasRuntimeCallablePointerSlotAt(
      CastGuardSlot,
      RuntimeCallablePointerSlotKind::CastGuardOsDeterminedFailureMode));
  EXPECT_TRUE(ImageOrErr->hasRuntimeCallablePointerSlotAt(
      GuardMemcpySlot, RuntimeCallablePointerSlotKind::GuardMemcpy));
  EXPECT_FALSE(ImageOrErr->hasRelocationProvenanceAt(CastGuardSlot));
  EXPECT_TRUE(ImageOrErr->hasRelocationProvenanceAt(GuardMemcpySlot));
  EXPECT_EQ(ImageOrErr->CodePtrRelocSlots.count(CastGuardSlot), 0u);
  EXPECT_EQ(ImageOrErr->CodePtrRelocSlots.count(GuardMemcpySlot), 1u);

  const std::vector<va_t> CastGuardValues =
      ImageOrErr->readPtrArray(CastGuardSlot, 1);
  const std::vector<va_t> GuardMemcpyValues =
      ImageOrErr->readPtrArray(GuardMemcpySlot, 1);
  ASSERT_EQ(CastGuardValues.size(), 1u);
  ASSERT_EQ(GuardMemcpyValues.size(), 1u);
  EXPECT_EQ(CastGuardValues.front(), 0u);
  EXPECT_EQ(GuardMemcpyValues.front(), ImageOrErr->Base + 0x278b);
}

void expectFocusedX64FH3ProbeLift(StringRef ProbeName, StringRef Toolchain,
                                  bool SingleThread = false) {
  const std::string Trace = ProbeName.str() + "/" + Toolchain.str() +
                            (SingleThread ? "/single-thread" : "/default");
  SCOPED_TRACE(Trace);
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  const WindowsEHArtifactExpectation *Probe = nullptr;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.Name == ProbeName && Expectation.Toolchain == Toolchain &&
        Expectation.Architecture == "x86_64" &&
        Expectation.CxxFormat == "fh3" && !Expectation.SecurityCookie &&
        Expectation.Optimization == "o0" &&
        Expectation.VisualStudioYear == 2022) {
      ASSERT_EQ(Probe, nullptr) << "duplicate focused ABI probe";
      Probe = &Expectation;
    }
  }
  ASSERT_NE(Probe, nullptr);

  const std::filesystem::path Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / Probe->Path;
  ASSERT_TRUE(std::filesystem::exists(Input));

  if (ProbeName == "seh_probe") {
    std::unique_ptr<Loader> ImageLoader = Loader::create(Input);
    ASSERT_NE(ImageLoader, nullptr);
    auto ImageOrErr = ImageLoader->load(Input);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << toString(ImageOrErr.takeError());
    const auto RaiseException =
        llvm::find_if(ImageOrErr->Imports, [](const Import &Imported) {
          return Imported.Name == "RaiseException";
        });
    ASSERT_NE(RaiseException, ImageOrErr->Imports.end());
    const ImportStorageSlotCollection ImportStorage =
        ImageOrErr->collectImportStorageSlots();
    const auto ExactSlot = ImportStorage.Slots.find(RaiseException->IATAddr);
    ASSERT_NE(ExactSlot, ImportStorage.Slots.end());
    EXPECT_EQ(ExactSlot->second.Name, "RaiseException");
    EXPECT_EQ(ExactSlot->second.Evidence,
              ImportStorageEvidence::ImportDirectory);
    EXPECT_EQ(ImportStorage.Conflicts.count(RaiseException->IATAddr), 0u);
  }

  SmallString<128> OutputPath;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-windows-eh", "ll", OutputPath));
  FileRemover RemoveOutput(OutputPath);
  SmallString<128> DiagnosticPath;
  ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-windows-eh", "stderr",
                                            DiagnosticPath));
  FileRemover RemoveDiagnostic(DiagnosticPath);
  SmallString<128> StdoutPath;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-windows-eh", "stdout", StdoutPath));
  FileRemover RemoveStdout(StdoutPath);

  const std::string InputString = Input.string();
  const std::string OutputString = OutputPath.str().str();
  StringRef Program = NEVERD_BINARY;
  SmallVector<StringRef, 12> Args;
  if (SingleThread) {
    Program = NEVERD_CMAKE_COMMAND;
    Args.push_back(Program);
    Args.push_back("-E");
    Args.push_back("env");
    Args.push_back("NEVERD_THREADS=1");
    Args.push_back(NEVERD_BINARY);
  } else {
    Args.push_back(Program);
  }
  Args.push_back("lift");
  Args.push_back("--no-debug");
  Args.push_back("--no-opt");
  Args.push_back("-o");
  Args.push_back(OutputString);
  Args.push_back(InputString);
  std::optional<StringRef> Redirects[] = {std::nullopt, StdoutPath.str(),
                                          DiagnosticPath.str()};
  std::string Error;
  const int Exit = sys::ExecuteAndWait(Program, Args, std::nullopt, Redirects,
                                       120, 0, &Error);
  auto DiagnosticOrErr = MemoryBuffer::getFile(DiagnosticPath.str());
  ASSERT_TRUE(static_cast<bool>(DiagnosticOrErr))
      << DiagnosticOrErr.getError().message();
  ASSERT_EQ(Exit, 0) << Error << '\n' << (*DiagnosticOrErr)->getBuffer().str();

  auto OutputOrErr = MemoryBuffer::getFile(OutputPath.str());
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << OutputOrErr.getError().message();

  LLVMContext Context;
  SMDiagnostic ParseDiagnostic;
  std::unique_ptr<Module> Module =
      parseIRFile(OutputPath.str(), ParseDiagnostic, Context);
  if (!Module) {
    std::string Message;
    raw_string_ostream OS(Message);
    ParseDiagnostic.print("NeverDWindowsEHCorpusTests", OS);
    FAIL() << OS.str();
  }
  std::string Verification;
  raw_string_ostream VerificationOS(Verification);
  EXPECT_FALSE(verifyModule(*Module, &VerificationOS)) << VerificationOS.str();

  NamedMDNode *EHFunctions =
      Module->getNamedMetadata("neverd.windows.eh.functions");
  ASSERT_NE(EHFunctions, nullptr);
  ASSERT_GT(EHFunctions->getNumOperands(), 0u);
  for (unsigned I = 0; I < EHFunctions->getNumOperands(); ++I) {
    MDNode *Record = EHFunctions->getOperand(I);
    ASSERT_NE(Record, nullptr);
    ASSERT_EQ(Record->getNumOperands(), 2u);
    const auto *FunctionMetadata =
        dyn_cast<ValueAsMetadata>(Record->getOperand(0).get());
    const auto *Function =
        FunctionMetadata
            ? dyn_cast<llvm::Function>(FunctionMetadata->getValue())
            : nullptr;
    const auto *Payload = dyn_cast<MDNode>(Record->getOperand(1).get());
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Payload, nullptr);
    EXPECT_EQ(Function->getMetadata("neverd.windows.eh"), Payload);
    ASSERT_EQ(Payload->getNumOperands(), windows_eh_md::OperandCount);
    const auto *VersionMetadata = dyn_cast<ConstantAsMetadata>(
        Payload->getOperand(windows_eh_md::Version));
    const auto *Version =
        VersionMetadata ? dyn_cast<ConstantInt>(VersionMetadata->getValue())
                        : nullptr;
    ASSERT_NE(Version, nullptr);
    EXPECT_EQ(Version->getZExtValue(), windows_eh_md::SchemaVersion);
  }

  bool SawRuntimeOwnedExternalRun = false;
  SmallVector<StringRef, 0> Lines;
  (*OutputOrErr)->getBuffer().split(Lines, '\n');
  for (StringRef Line : Lines) {
    if (!Line.starts_with("@__nd_codeptr_") || !Line.contains(" = external "))
      continue;
    SawRuntimeOwnedExternalRun = true;
    EXPECT_TRUE(Line.contains(" global ")) << Line.str();
    EXPECT_TRUE(Line.contains("dso_local")) << Line.str();
    EXPECT_FALSE(Line.contains(" constant ")) << Line.str();
    EXPECT_FALSE(Line.contains("zeroinitializer")) << Line.str();
  }
  EXPECT_TRUE(SawRuntimeOwnedExternalRun)
      << "runtime-owned pointer storage was not emitted as an external run";
}

TEST(WindowsEHCorpus, LiftsFocusedMSVCX64FH3Probe) {
  expectFocusedX64FH3ProbeLift("cxx_eh_probe", "msvc");
}

std::filesystem::path strippedCxxProbe(StringRef Format = "fh4") {
  return std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
         "corpus/windows-eh/msvc/vs2019/x86_64" / Format.str() /
         "gs/o2/abi-probe" /
         ("cxx_eh_probe-msvc-x86_64-" + Format + "-gs-o2.exe").str();
}

void decompileStrippedCxx(const std::string &Input, StringRef Entry, bool LLVM,
                          std::string &Source) {
  ASSERT_TRUE(std::filesystem::is_regular_file(Input));
  SmallString<128> Output;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-fh4-callbacks", "c", Output));
  FileRemover RemoveOutput(Output);
  SmallVector<StringRef> Args = {NEVERD_BINARY, "decompile", "--language=c"};
  if (!Entry.empty())
    Args.append({"--func", Entry});
  Args.append({"-o", Output, Input});
  if (LLVM)
    Args.push_back("--llvm");
  std::string Error;
  ASSERT_EQ(sys::ExecuteAndWait(NEVERD_BINARY, Args, std::nullopt, {}, 120, 0,
                                &Error),
            0)
      << Error;
  auto Text = MemoryBuffer::getFile(Output);
  ASSERT_TRUE(static_cast<bool>(Text)) << Text.getError().message();
  Source = (*Text)->getBuffer().str();
}

TEST(WindowsEHCorpus, LLVMCReusesTheCallRecordAfterEachMSVCInvoke) {
  // The four calls need 32, 32, 16 and 8 bytes. Each invoke has finished
  // with its record before another starts, even on a catch continuation.
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(strippedCxxProbe().string(), {}, true, Source));
  const StringRef Body = StringRef(Source)
                             .split("sub_1400010F0(uint32_t arg0) {")
                             .second.split("\n}")
                             .first;
  ASSERT_EQ(Body.count("neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_"), 4U)
      << Body.str();
  const StringRef Prefix = "_Alignas(8) uint8_t neverd_eh_call";
  ASSERT_EQ(Body.count(Prefix), 1U) << Body.str();
  const auto [Number, Tail] = Body.split(Prefix).second.split('[');
  ASSERT_TRUE(Tail.starts_with("32];")) << Body.str();
  const std::string Argument =
      (", &neverd_eh_call" + Number + ", &sub_1400010F0_eh,").str();
  EXPECT_EQ(Body.count(Argument), 4U) << Body.str();
}

TEST(WindowsEHCorpus, SelectedFH4CatchReturnsItsParentsNumericContinuation) {
  // The nested throw needs an unnamed destructor. Once the source selection
  // includes it, the catch-all with no handler data must still return the
  // literal compared by the parent, even when the parent block is lifted.
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/x86_64/fh4/no-gs/o0/abi-probe/"
                    "cxx_eh_probe-msvc-x86_64-fh4-no-gs-o0.exe";
  if (!std::filesystem::is_regular_file(Path))
    GTEST_SKIP() << Path.string() << " is missing";
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(Path.string(), "0x140001220", true, Source));
  StringRef Text(Source);
  EXPECT_FALSE(Text.contains("neverd.analysis-only"));
  EXPECT_TRUE(Text.contains("static void sub_140001170(uint64_t arg0) {"));
  const StringRef Catch =
      Text.split("sub_140002872(uint64_t arg0, void* arg1) {")
          .second.split("\n}")
          .first;
  EXPECT_TRUE(Catch.contains("return 0x1400012CE;")) << Catch.str();
  EXPECT_FALSE(Catch.contains("unk_140001000"));
}

TEST(WindowsEHCorpus, AnUnnamedFH4DestructorIsLocalToItsSelectedParent) {
  // VS2019's nested-catch probe has two Cleanup destruction states. The
  // nested throw's immutable type table names the ProbeBase and ProbeDerived
  // copy constructors and an exception-object destructor.
  for (bool LLVM : {false, true})
    for (StringRef Entry : {"0x140001180", "0x1400010A0"}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(Entry.str());
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(decompileStrippedCxx(strippedCxxProbe().string(),
                                                   Entry, LLVM, Source));
      SmallVector<StringRef> Lines;
      StringRef(Source).split(Lines, '\n');
      const bool Parent = Entry == "0x140001180";
      for (StringRef Callback : {"sub_1400010A0", "sub_140001010",
                                 "sub_140001050", "sub_1400010B0"}) {
        if (!Parent && Callback != "sub_1400010A0")
          continue;
        const std::string Name = (" " + Callback + "(").str();
        auto Definition = llvm::find_if(Lines, [&](StringRef Line) {
          return Line.contains(Name) && Line.trim().ends_with("{");
        });
        ASSERT_NE(Definition, Lines.end()) << Callback.str();
        EXPECT_EQ(Definition->starts_with("static "), Parent) << Callback.str();
      }
      if (Parent) {
        EXPECT_TRUE(StringRef(Source).contains("neverd_eh_msvc_invoke"));
        EXPECT_TRUE(StringRef(Source).contains("_eh_throw_140003BF0"));
        EXPECT_FALSE(StringRef(Source).contains("neverd.analysis-only"));
      }
    }
}

TEST(WindowsEHCorpus, ASelectedGSWrappedCatchChecksTheLiveCookie) {
  for (StringRef Format : {"fh3", "fh4"})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Format.str());
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(decompileStrippedCxx(
          strippedCxxProbe(Format).string(), "0x1400010F0", LLVM, Source));
      const StringRef C(Source);
      const StringRef Offset = Format == "fh4" ? "112" : "128";
      EXPECT_TRUE(C.contains(
          ("gs.cookie_offset=" + Offset + ", ehandler=1, uhandler=1").str()));
      EXPECT_FALSE(C.contains("neverd.analysis-only"));
      EXPECT_FALSE(C.contains("#error"));
      // Rebuilding a ThrowInfo must not import unrelated CRT addresses
      // from the rest of the original read-only section.
      EXPECT_FALSE(C.contains("neverd_code_sub_"));
      // Both constructor calls precede the try and still need protection.
      EXPECT_EQ(C.count("neverd_eh_msvc_invoke_gs(sub_"), 4u);
      EXPECT_FALSE(C.contains("neverd_eh_msvc_invoke(sub_"));
      const StringRef Slot =
          LLVM ? (Format == "fh4" ? "0x70" : "0x80") : Offset;
      EXPECT_EQ(C.count((", " + Slot + ", 0)").str()), 4u);
      EXPECT_TRUE(
          C.contains(LLVM ? "unk_140001000) + 0x4008" : "&qword_140005008"));
    }
}

TEST(WindowsEHCorpus, GuardedDispatchRequiresACompleteBoundedFrame) {
  const auto Input = strippedCxxProbe().string();
  auto Reader = Loader::create(Input);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  auto *Owner = Image->ExceptionMetadata.findFunction(0x1400010F0);
  ASSERT_NE(Owner, nullptr);
  ASSERT_TRUE(Owner->GSCookie);
  auto Refused = [&](const ExceptionFunction &EH) {
    return !coff_loader::msvcCxxBridgeRefusal(Image->Arch, EH, &*Image).empty();
  };
  EXPECT_FALSE(Refused(*Owner));
  EXPECT_FALSE(
      coff_loader::msvcCxxBridgeRefusal(Image->Arch, *Owner, nullptr).empty());
  for (bool Search : {false, true}) {
    ExceptionFunction EH = *Owner;
    EH.GSCookie->HasExceptionHandler = Search;
    EH.GSCookie->HasUnwindHandler = !Search;
    EH.GSCookie->Payload[0] = EH.GSCookie->CookieOffset | (Search ? 1 : 2);
    EXPECT_TRUE(Refused(EH));
  }
  // A frame with destructors alone has nothing for the search to find, and
  // its record leaves the handler out of that phase.  One that catches, or
  // ends the program for a `noexcept` function, needs both; the unwind is
  // what runs the destructors.
  for (bool Unwind : {true, false})
    for (bool NoExcept : {false, true}) {
      SCOPED_TRACE(Unwind);
      SCOPED_TRACE(NoExcept);
      ExceptionFunction EH = *Owner;
      EH.Cxx->TryBlocks.clear();
      EH.Cxx->IsNoExcept = NoExcept;
      EH.GSCookie->HasExceptionHandler = false;
      EH.GSCookie->HasUnwindHandler = Unwind;
      EH.GSCookie->Payload[0] = EH.GSCookie->CookieOffset | (Unwind ? 2 : 0);
      EXPECT_EQ(Refused(EH), !Unwind || NoExcept);
      // The record's bits are what its flags are read from.
      EH.GSCookie->Payload[0] |= 1;
      EXPECT_TRUE(Refused(EH));
    }
  ExceptionFunction EH = *Owner;
  EH.GSCookie->Payload.clear();
  EXPECT_TRUE(Refused(EH));
  EH = *Owner;
  EH.GSCookie->HasAlignment = true;
  EXPECT_TRUE(Refused(EH));
  EH = *Owner;
  EH.GSCookie->CookieOffset = 256;
  EH.GSCookie->Payload = {3, 1, 0, 0};
  ASSERT_TRUE(coff_loader::hasExactBoundedX64GSCookie(EH));
  EXPECT_TRUE(Refused(EH));
  Image->DynInfo.SecurityCookieRVA = 0;
  EXPECT_TRUE(Refused(*Owner));
}

TEST(WindowsEHCorpus, AnArm64CatchRestoresTheParentsStackAndFramePointers) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/"
                     "abi-probe/cxx_eh_probe-clang-cl-aarch64-native-gs-o2.exe";
  // This FH3 function restores the result via X29 and the saved register
  // pair via SP. Leaving SP at its entry value invents stack parameters.
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Probe.string(), "0x14000123C", LLVM, Source));
    const StringRef C(Source);
    EXPECT_FALSE(C.contains("neverd.analysis-only"));
    EXPECT_FALSE(C.contains("#error"));
    EXPECT_TRUE(
        C.contains(LLVM ? "sub_14000123C() {" : "sub_14000123C(void) {"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_14000123C_eh_call_"));
    EXPECT_TRUE(C.contains("return 0x1400012A4;"));
    EXPECT_EQ(C.count("__builtin_trap"), 1u);
  }
}

TEST(WindowsEHCorpus, Arm64SharedImportUsesOnlyTheNamedCallsInLLVMC) {
  const auto Probe =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/"
      "windows-seh-tests/nested_collided-clang-cl-aarch64-native-gs-o2.exe";
  // The two success paths reuse a single IAT load. Emitting its cast after
  // both calls have been named would read an uninitialized load temporary.
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(Probe.string(), {}, true, Source));
  const auto Body =
      StringRef(Source).split("sub_140001190() {").second.split("\n}").first;
  ASSERT_EQ(Body.count(" = puts("), 2u) << Body.str();
  EXPECT_FALSE(Body.contains(" = (void*)ld")) << Body.str();
}

TEST(WindowsEHCorpus, Arm64CatchResumesInWholeImageLLVMC) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/"
                     "abi-probe/cxx_eh_probe-clang-cl-aarch64-native-gs-o2.exe";
  // Whole-image LLVMC runs the lift pipeline with source projection enabled.
  // Both the rethrow and the ordinary catch need their original parent frame
  // and a reachable continuation, even without a selected function.
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(Probe.string(), {}, true, Source));
  const StringRef C(Source);
  EXPECT_FALSE(C.contains("requires an ARM64 funclet bridge"));
  EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_1400011C8_eh_call_"));
  EXPECT_TRUE(C.contains("return 0x1400011F8;"));
  EXPECT_TRUE(C.contains("sub_14000123C() {"));
  EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_14000123C_eh_call_"));
  EXPECT_TRUE(C.contains("return 0x1400012A4;"));
}

TEST(WindowsEHCorpus, Arm64CatchAfterTheLastSynchronousStateReturnsX0) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/no-gs/o2/"
                     "abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o2.exe";
  // The only IP-map entry is at the throw in the parent. The catch itself
  // makes no call. An edge back to its own entry would make the address
  // formed in X0 appear to have an exceptional predecessor.
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Probe.string(), "0x1400010D0", LLVM, Source));
    const StringRef C(Source);
    EXPECT_FALSE(C.contains("neverd.analysis-only"));
    EXPECT_FALSE(C.contains("#error"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_1400010D0_eh_call_"));
    EXPECT_TRUE(C.contains("return 0x140001138;"));
  }
}

TEST(WindowsEHCorpus, Arm64RethrowUsesTheCallStatesAndTheOuterCatchResult) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019/aarch64/native/no-gs";
  struct Rethrow {
    const char *File;
    StringRef Entry;
    StringRef Invoke;
    StringRef Resume;
  };
  // /Od records states around the catch prologue and epilogue. /O2 only
  // lists the throw and rethrow. The outer catch calls nobody in either.
  for (const auto &Probe :
       {Rethrow{"o0/abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o0.exe",
                "0x1400012D8", "neverd_eh_msvc_invoke(sub_140002970_eh_call_",
                "return 0x140001310;"},
        Rethrow{"o2/abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o2.exe",
                "0x1400011F8", "neverd_eh_msvc_invoke(sub_140001F98_eh_call_",
                "return 0x140001228;"}}) {
    SCOPED_TRACE(Probe.File);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(decompileStrippedCxx((Root / Probe.File).string(),
                                                   Probe.Entry, LLVM, Source));
      const StringRef C(Source);
      EXPECT_FALSE(C.contains("neverd.analysis-only"));
      EXPECT_FALSE(C.contains("#error"));
      EXPECT_TRUE(C.contains(Probe.Invoke));
      EXPECT_TRUE(C.contains(Probe.Resume));
    }
  }
}

TEST(WindowsEHCorpus, Arm64CatchThrowsFromParentAndResumesInsideCatch) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/clang-cl/aarch64/native";
  for (bool GS : {false, true}) {
    SCOPED_TRACE(GS);
    const auto Probe =
        Root /
        (GS ? "gs/o2/abi-probe/cxx_eh_probe-clang-cl-aarch64-native-gs-o2.exe"
            : "no-gs/o2/abi-probe/"
              "cxx_eh_probe-clang-cl-aarch64-native-no-gs-o2.exe");
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(
          decompileStrippedCxx(Probe.string(), "0x1400010A8", LLVM, Source));
      const StringRef C(Source);
      EXPECT_FALSE(C.contains("neverd.analysis-only"));
      EXPECT_FALSE(C.contains("no recovered"));
      EXPECT_FALSE(C.contains("#error"));
      EXPECT_EQ(C.count("neverd_eh_msvc_invoke(sub_140001128_eh_call_"), 2U);
      EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_1400010A8_eh_call_1"));
      EXPECT_TRUE(C.contains("return 0x140001144;"));
      EXPECT_TRUE(C.contains("return 0x1400010F8;"));
      EXPECT_TRUE(C.contains("return 0x140001104;"));
      EXPECT_TRUE(C.contains("ProbeDerived@"));
      EXPECT_TRUE(C.contains("ProbeBase@"));
      EXPECT_TRUE(C.contains(GS ? "sub_1400013B8" : "sub_14000138C"));
      EXPECT_TRUE(C.contains(GS ? "throw_140003BC0" : "throw_140003BB0"));
    }
  }
}

TEST(WindowsEHCorpus, Arm64CatchRejectsClobberedObjectRegister) {
  const auto Input =
      (std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
       "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/abi-probe/"
       "cxx_eh_probe-clang-cl-aarch64-native-gs-o2.exe")
          .string();
  auto Reader = Loader::create(Input);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  const auto Offset = Image->vaToFileOffset(0x1400013C8);
  auto File = MemoryBuffer::getFile(Input);
  ASSERT_TRUE(File);
  auto Bytes = (*File)->getBuffer().str();
  // MOV W0, #11 in place of MOV W8, #11 in the base constructor.
  ASSERT_EQ(StringRef(Bytes).substr(Offset, 4),
            StringRef("\x68\x01\x80\x52", 4));
  Bytes[Offset] = 0x60;
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-arm64-ctor", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Path.str().str(), "0x1400010A8", LLVM, Source));
    EXPECT_TRUE(StringRef(Source).contains("neverd.analysis-only"));
    EXPECT_FALSE(
        StringRef(Source).contains("neverd_eh_msvc_invoke(sub_140001128"));
  }
  std::string Whole;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(Path.str().str(), {}, true, Whole));
  EXPECT_FALSE(
      StringRef(Whole).contains("neverd_eh_msvc_invoke(sub_140001128"));
  EXPECT_TRUE(StringRef(Whole).contains("neverd_eh_msvc_invoke(sub_14000123C"));
}

// MSVC's optimized __local_stdio_printf_options returns the address whose
// two halves a MOV32T fixes up. Recompilation moves the options object.
TEST(WindowsEHCorpus, ThumbStdioOptionsFollowTheirDataObject) {
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs/o2/abi-probe/"
                    "seh_probe-msvc-arm-native-gs-o2.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Path.string(), {}, LLVM, Source));
    const StringRef C(Source);
    const auto Body = C.split(LLVM ? "sub_401000() {" : "sub_401000(void) {")
                          .second.split('}')
                          .first;
    ASSERT_TRUE(Body.contains("return ")) << Body.str();
    EXPECT_FALSE(Body.contains_insensitive("0x4030c8")) << Body.str();
    if (LLVM) {
      EXPECT_TRUE(Body.contains("unk_403000")) << Body.str();
      EXPECT_TRUE(Body.contains_insensitive("+ 0xc8")) << Body.str();
    } else {
      EXPECT_TRUE(Body.contains("&g_403000_bytes[200]")) << Body.str();
    }
  }
}

// The Thumb linker already tags &function. A second +1 made a CRT
// initializer land in the second halfword of its prologue.
TEST(WindowsEHCorpus, ThumbInitializersUseTheCompilersCallablePointer) {
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs/o2/abi-probe/"
                    "seh_probe-msvc-arm-native-gs-o2.exe";
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(
      decompileStrippedCxx(Path.string(), {}, false, Source));
  const StringRef C(Source);
  EXPECT_TRUE(C.contains("(uintptr_t)&sub_401188,"));
  EXPECT_TRUE(C.contains("(uintptr_t)&sub_401210,"));
  EXPECT_FALSE(C.contains("(uintptr_t)&sub_401188 + 1"));
  EXPECT_FALSE(C.contains("(uintptr_t)&sub_401210 + 1"));
}

// This callback has neither a direct caller nor its own unwind directory
// entry. The program assigns the global it dispatches through at runtime.
TEST(WindowsEHCorpus, ThumbCrossModuleCallbackLoadsItsRuntimeDestination) {
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs/o2/windows-seh-tests/"
                    "xframe_eh_exe-msvc-arm-native-gs-o2.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Path.string(), {}, LLVM, Source));
    const StringRef C(Source);
    EXPECT_FALSE(C.contains("neverd.not-decompiled"));
    EXPECT_FALSE(C.contains_insensitive("0x4017e1"));
    EXPECT_TRUE(
        C.contains(LLVM ? "(void*)sub_4017E0," : "(uintptr_t)sub_4017E0,"));
    const auto Body = C.split(LLVM ? "sub_4017E0() {" : "sub_4017E0(void) {")
                          .second.split("\n}")
                          .first;
    ASSERT_TRUE(Body.contains("return ")) << Body.str();
    EXPECT_TRUE(Body.contains(LLVM ? "+ 0xE0U" : ".b[224]")) << Body.str();
    EXPECT_TRUE(Body.contains("(*)(")) << Body.str();
  }
}

TEST(WindowsEHCorpus, ThumbFH3DisplacementsAreRelativeToIncomingSP) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs";
  struct Layout {
    va_t Entry;
    unsigned Stack;
    unsigned Local;
    bool Guard = false;
  };
  for (bool Opt : {false, true}) {
    const auto Input =
        Root / (Opt ? "o2/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o2.exe"
                    : "o0/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o0.exe");
    auto Reader = Loader::create(Input);
    ASSERT_TRUE(Reader);
    auto Image = Reader->load(Input);
    ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
    const auto &Info = Image->ExceptionMetadata;
    const std::vector<Layout> Frames =
        Opt ? std::vector<Layout>{{0x4010bc, 104, 88},
                                  {0x401124, 48, 40},
                                  {0x4011a0, 32, 24}}
            : std::vector<Layout>{{0x40122c, 88, 68},
                                  {0x4012d0, 40, 28},
                                  {0x401308, 120, 96, true}};
    for (const auto &Layout : Frames) {
      SCOPED_TRACE(Layout.Entry);
      const auto *F = Info.findFunction(Layout.Entry);
      ASSERT_TRUE(F && F->Cxx);
      const auto Frame = coff_loader::thumbFH3Frame(*Image, *F);
      ASSERT_TRUE(Frame);
      ASSERT_TRUE(coff_loader::thumbFH3SourceFrame(*Image, *F));
      EXPECT_EQ(Frame->StackBytes, Layout.Stack);
      EXPECT_EQ(Frame->LocalBytes, Layout.Local);
      EXPECT_EQ(Frame->SaveGuard != 0, Layout.Guard);
      EXPECT_EQ(Frame->CheckGuard != 0, Layout.Guard);
      for (const auto &Try : F->Cxx->TryBlocks)
        for (const auto &Handler : Try.Handlers) {
          const auto *H =
              coff_loader::armFH3Catch(*Image, *F, Handler.HandlerVA);
          ASSERT_TRUE(H);
          EXPECT_EQ(coff_loader::armFH3Parent(*Image, *H), F);
          EXPECT_FALSE(coff_loader::thumbFH3Frame(*Image, *H));
          if (Handler.CatchObjectOffset) {
            const auto Offset =
                int64_t(Layout.Stack) + Handler.CatchObjectOffset;
            EXPECT_GE(Offset, 0);
            EXPECT_LE(Offset + 4, Layout.Local);
          }
          auto Foreign = *H;
          Foreign.Cxx->NativeFuncInfoVA += sizeof(uint32_t);
          EXPECT_FALSE(coff_loader::armFH3Parent(*Image, Foreign));
        }
      auto Wrong = *F;
      Wrong.Cxx->UnwindHelpOffset += sizeof(uint32_t);
      EXPECT_FALSE(coff_loader::thumbFH3Frame(*Image, Wrong));
      Wrong = *F;
      ASSERT_GE(Wrong.UnwindOperations.size(), 2u);
      Wrong.UnwindOperations[0].RegisterMask = 1u << 6;
      EXPECT_FALSE(coff_loader::thumbFH3Frame(*Image, Wrong));
      Wrong = *F;
      Wrong.UnwindOperations[1].StackOffset += sizeof(uint32_t);
      EXPECT_FALSE(coff_loader::thumbFH3Frame(*Image, Wrong));
      Wrong = *F;
      auto &Handler = Wrong.Cxx->TryBlocks.front().Handlers.front();
      Handler.CatchObjectOffset = Wrong.Cxx->UnwindHelpOffset;
      EXPECT_FALSE(coff_loader::thumbFH3SourceFrame(*Image, Wrong));
      if (Layout.Guard) {
        Wrong = *F;
        ASSERT_TRUE(Wrong.GSCookie);
        Wrong.GSCookie->CookieOffset -= sizeof(uint32_t);
        EXPECT_FALSE(coff_loader::thumbFH3Frame(*Image, Wrong));
      }
    }
    const auto *Parent = Info.findFunction(Opt ? 0x401124 : 0x40122c);
    const auto *Catch = Info.findFunction(Opt ? 0x401b3e : 0x402570);
    const auto *Inner = Info.findFunction(Opt ? 0x401b28 : 0x402550);
    ASSERT_TRUE(Parent && Catch && Inner);
    const va_t LocalResume = Opt ? 0x401b64 : 0x402590;
    const va_t Exit = Opt ? 0x40116c : 0x4012a2;
    EXPECT_TRUE(
        coff_loader::thumbFH3Continuation(*Image, *Catch, *Inner, LocalResume));
    EXPECT_TRUE(
        coff_loader::thumbFH3Continuation(*Image, *Parent, *Catch, Exit));
    EXPECT_FALSE(
        coff_loader::thumbFH3Continuation(*Image, *Parent, *Inner, Exit));
    EXPECT_FALSE(
        coff_loader::thumbFH3Continuation(*Image, *Parent, *Catch, Exit + 4));
    EXPECT_FALSE(coff_loader::thumbFH3Continuation(*Image, *Catch, *Inner,
                                                   LocalResume + 1));
    // An IP-state fence may name the end of a range. The dispatcher
    // cannot resume there.
    EXPECT_FALSE(coff_loader::thumbFH3Continuation(*Image, *Parent, *Catch,
                                                   Parent->CodeRange.End));
    const auto Throw =
        coff_loader::readMsvcThrowInfo(*Image, Opt ? 0x402a70 : 0x403d70);
    ASSERT_TRUE(Throw);
    ASSERT_EQ(Throw->CatchableTypes.size(), 2u);
    EXPECT_TRUE(Throw->CatchableTypes[0].DecoratedName.starts_with(
        ".?AUProbeDerived@"));
    EXPECT_TRUE(
        Throw->CatchableTypes[1].DecoratedName.starts_with(".?AUProbeBase@"));
    EXPECT_EQ(Throw->Destructor, Opt ? 0x4010a0 : 0x4011b8);
    EXPECT_EQ(Throw->CatchableTypes[0].CopyFunction, Opt ? 0x401050 : 0x4011d0);
    EXPECT_EQ(Throw->CatchableTypes[1].CopyFunction, Opt ? 0x401020 : 0x40112c);
  }
}

TEST(WindowsEHCorpus, ThumbFH3StateChangesNeedBoundariesInTheirOwnGroup) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o2/abi-probe/"
                     "cxx_eh_probe-msvc-arm-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(bool(Image)) << toString(Image.takeError());
  auto &Table = Image->ExceptionMetadata;
  const auto *Parent = Table.findFunctionEntry(0x401124);
  ASSERT_TRUE(Parent && Parent->Cxx);
  const auto Group = Parent->Cxx->NativeFuncInfoVA;
  ASSERT_NE(Group, 0u);
  const auto Valid = [&] {
    return coff_loader::thumbFH3SourceFrame(*Image, *Parent).has_value();
  };
  ASSERT_TRUE(Valid());
  // Mutate every copy of the same FuncInfo. A comparison against the
  // catch's copy alone cannot rule out these malformed records.
  auto Move = [&](size_t I, va_t From, va_t To) {
    unsigned Count = 0;
    for (auto &F : Table.Functions) {
      if (!F.Cxx || F.Cxx->NativeFuncInfoVA != Group)
        continue;
      ASSERT_LT(I, F.Cxx->IPMap.size());
      auto &IP = F.Cxx->IPMap[I].IP;
      ASSERT_EQ(IP, From);
      IP = To;
      ASSERT_TRUE(F.Cxx->hasValidStateGraph());
      ++Count;
    }
    EXPECT_EQ(Count, 4u);
  };
  Move(1, 0x401140, 0x401146); // the second half of a BL
  EXPECT_FALSE(Valid());
  Move(1, 0x401146, 0x401140);
  Move(9, 0x401b28, 0x4011a0); // start of an unrelated function
  EXPECT_FALSE(Valid());
  Move(9, 0x4011a0, 0x401b28);
  EXPECT_TRUE(Valid());
}

TEST(WindowsEHCorpus, ThumbCxxCatchesResumeAtEvenAddressesInTheOwningFrame) {
  const auto Directory = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                         "corpus/windows-eh/msvc/arm/native/gs/o0/abi-probe";
  const auto Cxx = Directory / "cxx_eh_probe-msvc-arm-native-gs-o0.exe";
  const auto Seh = Directory / "seh_probe-msvc-arm-native-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Cxx.string(), {}, LLVM, Source));
    const StringRef C(Source);
    EXPECT_TRUE(C.contains("encoding=arm32-unpacked"));
    EXPECT_TRUE(C.contains("cxx.format=fh3, states=8, try_blocks=3"));
    EXPECT_FALSE(C.contains("#error"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_40122C_"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_402570_"));
    EXPECT_TRUE(C.contains("return 0x402590;"));
    EXPECT_FALSE(C.contains("return 0x402591;"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke_gs(sub_401308_"));
    EXPECT_TRUE(C.contains("sub_40263C, -120}"));
    EXPECT_TRUE(C.contains("sub_401308(0xD, 0)"));
    EXPECT_FALSE(C.contains("no recovered"));
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Seh.string(), "0x4010D8", LLVM, Source));
    const StringRef Plain(Source);
    EXPECT_TRUE(Plain.contains("__try {"));
    EXPECT_TRUE(Plain.contains("} __except ("));
    EXPECT_FALSE(Plain.contains("#error"));
  }
}

// A restricted projection needs the direct leaf's register effects, even
// when its definition is outside the requested unit. The constructor is
// just STR R1,[R0] and BX LR. The caller keeps its first parameter in R2
// across two calls, then compares it with 7.
TEST(WindowsEHCorpus, ThumbCxxSelectionChecksAnOmittedLeafBeforeKeepingR2) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o2/abi-probe/"
                     "cxx_eh_probe-msvc-arm-native-gs-o2.exe";
  auto Reader = Loader::create(Probe);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(bool(Image)) << toString(Image.takeError());
  auto File = MemoryBuffer::getFile(Probe.string());
  ASSERT_TRUE(File);
  auto Bytes = (*File)->getBuffer().str();
  const auto Offset = Image->vaToFileOffset(0x401000);
  ASSERT_GE(Bytes.size(), 2u);
  ASSERT_LE(Offset, Bytes.size() - 2);
  ASSERT_EQ(Bytes[Offset], 1);
  ASSERT_EQ(Bytes[Offset + 1], 0x60);
  Bytes[Offset] = 0;
  Bytes[Offset + 1] = 0x22; // MOVS R2,#0
  SmallString<128> Changed;
  int FD;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-thumb-leaf", "exe", FD, Changed));
  FileRemover Remove(Changed);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Probe.string(), "0x401124", LLVM, Source));
    const auto Comparison = LLVM ? "arg0 == 7" : "arg0 != 7";
    EXPECT_TRUE(StringRef(Source).contains(Comparison));
    // Both the parent and the catch hold the descriptor in a copy of R1.
    // The nested throw also needs three otherwise unselected callbacks.
    EXPECT_TRUE(StringRef(Source).contains("sub_4010A0("));
    EXPECT_EQ(StringRef(Source).count("neverd_eh_msvc_throw_info(&"), 2u);
    EXPECT_TRUE(StringRef(Source).contains("_eh_throw_402A70"));
    EXPECT_TRUE(StringRef(Source).contains("return 0x401B64;"));
    EXPECT_FALSE(StringRef(Source).contains("#error"));
    EXPECT_FALSE(StringRef(Source).contains("no recovered"));
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Changed.str().str(), "0x401124", LLVM, Source));
    EXPECT_TRUE(StringRef(Source).contains("return 0x401B64;"));
    EXPECT_FALSE(StringRef(Source).contains(Comparison));
  }
}

TEST(WindowsEHCorpus, ThumbCxxDoesNotAssumeAnUnreadHomeOrAFrameBase) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-arm-native-gs-o0.exe";
  auto Reader = Loader::create(Probe);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(bool(Image)) << toString(Image.takeError());
  auto File = MemoryBuffer::getFile(Probe.string());
  ASSERT_TRUE(File);
  // LDR R2,[R7,#112] now reads the saved R1 at +116. Separately, put
  // SP in R6 instead of R7 in the prologue, leaving stale unwind data.
  for (bool ReadHome : {true, false}) {
    SCOPED_TRACE(ReadHome);
    auto Bytes = (*File)->getBuffer().str();
    const auto Offset = Image->vaToFileOffset(ReadHome ? 0x402614 : 0x401318);
    ASSERT_LT(Offset, Bytes.size());
    ASSERT_EQ(Bytes[Offset], ReadHome ? 0x3a : 0x6f);
    Bytes[Offset] ^= ReadHome ? 0x40 : 1;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-thumb-cxx", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(
          decompileStrippedCxx(Path.str().str(), {}, LLVM, Source));
      const StringRef C(Source);
      if (ReadHome) {
        EXPECT_FALSE(C.contains("sub_401308(0xD, 0)"));
        EXPECT_TRUE(C.contains("sub_401308(0xD, (__builtin_trap()"));
      } else {
        EXPECT_TRUE(C.contains("neverd.analysis-only"));
        EXPECT_TRUE(
            C.contains("#error \"Microsoft C++ exception dispatch requires "
                       "an ARM32 funclet bridge\""));
        EXPECT_FALSE(C.contains("neverd_eh_msvc_invoke_gs(sub_401308_"));
      }
    }
  }
}

// The optimized prologue pushes R0 and R1 as a pair. The caller only
// supplies R0. Check the saved index, its byte offset and the catch's
// reload before treating the other incoming word as padding.
TEST(WindowsEHCorpus, ThumbCxxOptimizedGuardedIndexStaysBelowTheLastHome) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/arm/native/gs/o2/abi-probe/"
                     "cxx_eh_probe-msvc-arm-native-gs-o2.exe";
  auto Reader = Loader::create(Probe);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(bool(Image)) << toString(Image.takeError());
  auto File = MemoryBuffer::getFile(Probe.string());
  ASSERT_TRUE(File);
  const auto Mask = Image->vaToFileOffset(0x401198);
  const auto Reload = Image->vaToFileOffset(0x401C00);
  const auto Original = (*File)->getBuffer();
  ASSERT_LT(Mask, Original.size());
  ASSERT_LT(Reload, Original.size());
  ASSERT_EQ(uint8_t(Original[Mask]), 0x3F);
  ASSERT_EQ(uint8_t(Original[Reload]), 0xBB);
  for (auto [Limit, ReadsHome] :
       {std::pair{0x3F, false}, std::pair{0x1F, false}, std::pair{0x7F, false},
        std::pair{0x3F, true}}) {
    SCOPED_TRACE(Limit);
    SCOPED_TRACE(ReadsHome);
    auto Bytes = Original.str();
    Bytes[Mask] = char(Limit);
    if (ReadsHome)
      Bytes[Reload] ^= 0x40; // ldr r3, [r7, #108] in place of #104
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-guarded-index", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(
          decompileStrippedCxx(Path.str().str(), {}, LLVM, Source));
      const StringRef C(Source);
      const bool Padding = !ReadsHome && Limit <= 0x3F;
      EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke_gs(sub_40115C_"));
      EXPECT_FALSE(C.contains("#error"));
      EXPECT_EQ(C.contains("sub_40115C(0xD, 0)"), Padding);
      EXPECT_EQ(C.contains("sub_40115C(0xD, (__builtin_trap()"), !Padding);
    }
  }
}

TEST(WindowsEHCorpus, Arm64NestedThrowsReloadTheirObjectsFromTheParent) {
  const auto Probe =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/no-gs/o0/"
      "abi-probe/cxx_eh_probe-clang-cl-aarch64-native-no-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Probe.string(), "0x140001104", LLVM, Source));
    const StringRef C(Source);
    EXPECT_FALSE(C.contains("neverd.analysis-only"));
    EXPECT_FALSE(C.contains("#error"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_140001104_"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke(sub_1400011DC_"));
    EXPECT_TRUE(C.contains("return 0x140001218;"));
    EXPECT_TRUE(C.contains("return 0x140001190;"));
    EXPECT_TRUE(C.contains("return 0x1400011B0;"));
  }

  auto Reader = Loader::create(Probe);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  const auto *Owner = Image->ExceptionMetadata.findFunction(0x140001104);
  ASSERT_NE(Owner, nullptr);
  ASSERT_TRUE(coff_loader::arm64ExplicitNestedCatch(*Image, *Owner));
  // Retarget both halves of the STUR/LDUR pair from FP - 72 to FP - 32.
  // They still agree, but now overwrite the outer catch reference.
  for (va_t IP : {0x1400011F8ULL, 0x140001204ULL}) {
    unsigned Changed = 0;
    for (auto &Segment : Image->Segments)
      if (Segment.contains(IP)) {
        const auto Offset = IP - Segment.VA;
        ASSERT_GT(Segment.Data.size(), Offset + 2);
        Segment.Data[Offset + 1] ^= 0x80;
        Segment.Data[Offset + 2] ^= 0x05;
        ++Changed;
      }
    ASSERT_EQ(Changed, 1u);
  }
  EXPECT_FALSE(coff_loader::arm64ExplicitNestedCatch(*Image, *Owner));
}

TEST(WindowsEHCorpus, Arm64CatchReturningThroughOneEpilogueKeepsBothPaths) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019/aarch64/native/no-gs";
  for (bool Opt : {false, true}) {
    SCOPED_TRACE(Opt);
    const auto Probe =
        Root /
        (Opt ? "o2/abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o2.exe"
             : "o0/abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o0.exe");
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(decompileStrippedCxx(
          Probe.string(), Opt ? "0x140001148" : "0x140001208", LLVM, Source));
      const StringRef C(Source);
      EXPECT_TRUE(C.contains("encoding=arm64-unpacked"));
      EXPECT_TRUE(C.contains("cxx.format=fh3, states=8, try_blocks=3"));
      EXPECT_FALSE(C.contains("neverd.analysis-only"));
      EXPECT_FALSE(C.contains("#error"));
      EXPECT_TRUE(C.contains(Opt ? "neverd_eh_msvc_invoke(sub_140001EE8_"
                                 : "neverd_eh_msvc_invoke(sub_140002898_"));
      EXPECT_TRUE(
          C.contains(Opt ? "return 0x140001F1C;" : "return 0x1400028D0;"));
      // The ordinary arm and the inner catch return different addresses
      // from one RET. Never substitute one of these for the other.
      EXPECT_TRUE(C.contains_insensitive(Opt ? "0x140001190" : "0x1400012AC"));
      EXPECT_TRUE(C.contains_insensitive(Opt ? "0x1400011A0" : "0x140001298"));
    }
  }
}

TEST(WindowsEHCorpus, Arm64SharedCleanupReceivesItsOwnParentsFramePointer) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/no-gs/o2/"
                     "abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o2.exe";
  auto Reader = Loader::create(Probe);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  const auto &Info = Image->ExceptionMetadata;
  const auto *First = Info.findFunction(0x1400010D0);
  const auto *Second = Info.findFunction(0x140001148);
  const auto *Catch = Info.findFunction(0x140001EE8);
  ASSERT_TRUE(First && Second && Catch && Catch->Cxx);
  const auto Offset = [&](const ExceptionFunction &EH) {
    return coff_loader::msvcCxxFuncletOffset(EH, &*Image);
  };
  EXPECT_EQ(Offset(*First), -112);
  EXPECT_EQ(Offset(*Second), -80);
  EXPECT_EQ(Offset(*Catch), -80);
  EXPECT_FALSE(coff_loader::msvcCxxFuncletOffset(*Catch, nullptr));
  auto Wrong = *Catch;
  ASSERT_FALSE(Wrong.Cxx->IPMap.empty());
  Wrong.Cxx->IPMap.front().IP = First->CodeRange.Begin;
  EXPECT_FALSE(Offset(Wrong));
  Wrong = *Catch;
  Wrong.Cxx->TryBlocks.clear();
  EXPECT_FALSE(Offset(Wrong));
  Wrong = *Second;
  Wrong.UnwindOperations.clear();
  EXPECT_FALSE(Offset(Wrong));
  Wrong = *Catch;
  auto Duplicate = *Second;
  Image->ExceptionMetadata.Functions.push_back(std::move(Duplicate));
  Image->ExceptionMetadata.rebuildIndex();
  EXPECT_FALSE(Offset(Wrong));

  // Both parents call sub_140001ED4, which uses X29 + 24. The catch
  // shares only the second parent's unwind table.
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Probe.string(), {}, LLVM, Source));
    const StringRef C(Source);
    EXPECT_FALSE(C.contains("#error"));
    const auto Actions = [&](StringRef Start) {
      return C.split(Start).second.split(';').first;
    };
    EXPECT_TRUE(
        Actions("sub_1400010D0_eh_unwind[").contains("sub_140001ED4, -112}"));
    EXPECT_TRUE(
        Actions("sub_140001148_eh_unwind[").contains("sub_140001ED4, -80}"));
    EXPECT_TRUE(
        Actions("sub_140001EE8_eh_unwind[").contains("sub_140001ED4, -80}"));
  }
}

TEST(WindowsEHCorpus, Arm64NestedCatchRefusesIncompleteAddressEvidence) {
  const auto Probe = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/no-gs/o0/"
                     "abi-probe/cxx_eh_probe-msvc-aarch64-native-no-gs-o0.exe";
  auto Reader = Loader::create(Probe);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Probe);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  auto File = MemoryBuffer::getFile(Probe.string());
  ASSERT_TRUE(File);
  // Select a different object after the constructor, make one of two
  // returning branches assign X1, or skip the page materialization when
  // returning from the inner catch.
  struct Change {
    va_t Address;
    unsigned Byte;
    unsigned Mask;
  };
  for (const auto [Address, Byte, Mask] :
       {Change{0x1400028C0, 1, 0x20}, Change{0x1400028E8, 0, 1},
        Change{0x140002928, 1, 0x10}}) {
    SCOPED_TRACE(Address);
    auto Bytes = (*File)->getBuffer().str();
    const auto Offset = Image->vaToFileOffset(Address);
    ASSERT_GE(Bytes.size(), 4u);
    ASSERT_LE(Offset, Bytes.size() - 4);
    Bytes[Offset + Byte] ^= Mask;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-arm64-catch", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      ASSERT_NO_FATAL_FAILURE(
          decompileStrippedCxx(Path.str().str(), "0x140001208", LLVM, Source));
      const StringRef C(Source);
      EXPECT_TRUE(C.contains("neverd.analysis-only"));
      EXPECT_TRUE(C.contains("#error"));
      EXPECT_FALSE(C.contains("neverd_eh_msvc_invoke(sub_140002898_"));
    }
  }
}

TEST(WindowsEHCorpus, AThrowTableCannotUseTheInteriorOfAnotherFunction) {
  const auto Input = strippedCxxProbe().string();
  auto Reader = Loader::create(Input);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  const uint64_t Offset = Image->vaToFileOffset(0x140003BF4);
  auto Original = MemoryBuffer::getFile(Input);
  ASSERT_TRUE(static_cast<bool>(Original));
  std::string Bytes = (*Original)->getBuffer().str();
  ASSERT_LT(Offset, Bytes.size());
  ASSERT_GE(Bytes.size() - Offset, 4u);
  ASSERT_EQ(StringRef(Bytes).substr(Offset, 4), StringRef("\xb0\x10\0\0", 4));
  Bytes.replace(Offset, 4, "\x51\x10\0\0", 4);
  SmallString<128> Path;
  int File;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-fh4-interior", "exe", File, Path));
  FileRemover RemoveFile(Path);
  {
    raw_fd_ostream Stream(File, true);
    Stream << Bytes;
  }
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    ASSERT_NO_FATAL_FAILURE(
        decompileStrippedCxx(Path.str().str(), "0x140001180", LLVM, Source));
    EXPECT_TRUE(StringRef(Source).contains("neverd.analysis-only"));
    EXPECT_TRUE(StringRef(Source).contains("callback at 0x140001051"));
  }
}

TEST(WindowsEHCorpus, PreservesSharedFH3NativeFunctionGroupIdentity) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  const WindowsEHArtifactExpectation *Probe = nullptr;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.Name != "cxx_eh_probe" || Expectation.Toolchain != "msvc" ||
        Expectation.Architecture != "x86_64" ||
        Expectation.CxxFormat != "fh3" || Expectation.SecurityCookie ||
        Expectation.Optimization != "o0" ||
        Expectation.VisualStudioYear != 2022)
      continue;
    ASSERT_EQ(Probe, nullptr) << "duplicate focused ABI probe";
    Probe = &Expectation;
  }
  ASSERT_NE(Probe, nullptr);

  const std::filesystem::path Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / Probe->Path;
  std::unique_ptr<Loader> ImageLoader = Loader::create(Input);
  ASSERT_NE(ImageLoader, nullptr);
  auto ImageOrErr = ImageLoader->load(Input);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << toString(ImageOrErr.takeError());

  std::map<va_t, std::vector<const ExceptionFunction *>> Groups;
  for (const ExceptionFunction &Function :
       ImageOrErr->ExceptionMetadata.Functions) {
    if (!Function.Cxx ||
        Function.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
        !Function.Cxx->IsSeparated)
      continue;
    ASSERT_NE(Function.Cxx->NativeFuncInfoVA, 0u);
    Groups[Function.Cxx->NativeFuncInfoVA].push_back(&Function);
  }

  bool SawParentAndCatchGroup = false;
  llvm::LLVMContext Context;
  for (const auto &[GroupVA, Members] : Groups) {
    bool SawParent = false;
    bool SawCatch = false;
    for (const ExceptionFunction *Member : Members) {
      ASSERT_NE(Member, nullptr);
      SawCatch |= Member->Cxx->IsCatchFunclet;
      SawParent |= !Member->Cxx->IsCatchFunclet;

      llvm::MDNode *Payload = windows_eh_md::getCanonicalFunctionMetadata(
          Context, *Member, ImageOrErr->Arch, ImageOrErr->Format);
      ASSERT_NE(Payload, nullptr);
      const auto *Header = llvm::dyn_cast<llvm::MDNode>(
          Payload->getOperand(windows_eh_md::CxxHeader).get());
      ASSERT_NE(Header, nullptr);
      ASSERT_EQ(Header->getNumOperands(), windows_eh_md::CxxHeaderOperandCount);
      const auto *GroupMetadata = llvm::dyn_cast<llvm::ConstantAsMetadata>(
          Header->getOperand(windows_eh_md::CxxNativeFuncInfoVA).get());
      const auto *EncodedGroup =
          GroupMetadata
              ? llvm::dyn_cast<llvm::ConstantInt>(GroupMetadata->getValue())
              : nullptr;
      ASSERT_NE(EncodedGroup, nullptr);
      EXPECT_EQ(EncodedGroup->getZExtValue(), GroupVA);
    }
    SawParentAndCatchGroup |= Members.size() >= 2 && SawParent && SawCatch;
  }
  EXPECT_TRUE(SawParentAndCatchGroup)
      << "focused FH3 image exposed no complete parent/catch function group";
}

TEST(WindowsEHCorpus, FocusedLoadsDecodeTheirWholeFH3FunctionGroup) {
  // An FH3 FuncInfo serves its function and each funclet the compiler
  // emitted apart, and its IP-to-state map covers them all.  Decompiling one
  // of them alone loads only its own pdata record, yet must decode the same
  // C++ tables as the whole image does, not a map that leaves its group.
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  size_t Functions = 0, Separated = 0;
  std::set<std::string> Toolchains;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.Architecture != "x86_64" || Expectation.CxxFormat != "fh3")
      continue;
    SCOPED_TRACE(Expectation.Path);
    const std::filesystem::path Input =
        std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / Expectation.Path;
    std::unique_ptr<Loader> WholeLoader = Loader::create(Input);
    ASSERT_NE(WholeLoader, nullptr);
    auto WholeOrErr = WholeLoader->load(Input);
    ASSERT_TRUE(static_cast<bool>(WholeOrErr))
        << toString(WholeOrErr.takeError());
    for (const ExceptionFunction &Whole :
         WholeOrErr->ExceptionMetadata.Functions) {
      if (Whole.Kind != RuntimeFunctionKind::Primary || !Whole.Cxx ||
          Whole.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH3 ||
          Whole.ParseStatus != ExceptionParseStatus::Complete)
        continue;
      const va_t Entry = Whole.CodeRange.Begin;
      SCOPED_TRACE("0x" + llvm::utohexstr(Entry));
      std::unique_ptr<Loader> FocusedLoader = Loader::create(Input);
      ASSERT_NE(FocusedLoader, nullptr);
      FocusedLoader->restrictFunctions({Entry});
      auto FocusedOrErr = FocusedLoader->load(Input);
      ASSERT_TRUE(static_cast<bool>(FocusedOrErr))
          << toString(FocusedOrErr.takeError());
      const ExceptionFunction *Focused =
          FocusedOrErr->ExceptionMetadata.findFunction(Entry);
      ASSERT_NE(Focused, nullptr);
      EXPECT_EQ(Focused->ParseStatus, ExceptionParseStatus::Complete);
      ASSERT_TRUE(Focused->Cxx);
      EXPECT_TRUE(*Focused->Cxx == *Whole.Cxx);
      ++Functions;
      Separated += Whole.Cxx->IsSeparated;
      Toolchains.insert(Expectation.Toolchain);
    }
  }
  // Both compilers' parents and separated catch funclets.
  EXPECT_GE(Functions, 100u);
  EXPECT_GE(Separated, 100u);
  EXPECT_EQ(Toolchains, (std::set<std::string>{"clang-cl", "msvc"}));
}

TEST(WindowsEHCorpus, LiftsFocusedClangCLX64FH3Probe) {
  expectFocusedX64FH3ProbeLift("cxx_eh_probe", "clang-cl");
}

TEST(WindowsEHCorpus, LiftsFocusedClangCLX64FH3SEHProbe) {
  expectFocusedX64FH3ProbeLift("seh_probe", "clang-cl");
}

TEST(WindowsEHCorpus, LiftsFocusedClangCLX64FH3SEHProbeSingleThread) {
  expectFocusedX64FH3ProbeLift("seh_probe", "clang-cl",
                               /*SingleThread=*/true);
}

// ARM32 spells every code pointer in a language table with the Thumb
// interworking bit set.  The runtime masks it before use, so a decoder that
// keeps it yields guarded ranges that overrun their function by a byte and
// handler addresses that name no instruction — a failure that looks like
// corrupt metadata rather than a decoding bug.  Requiring every recovered
// code address to be even pins the masking directly.
TEST(WindowsEHCorpus, MasksThumbBitInARM32LanguageTables) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);

  unsigned Images = 0;
  unsigned CxxRecords = 0;
  unsigned TryBlocks = 0;
  unsigned Scopes = 0;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.ExpectedArch != Arch::ARM)
      continue;
    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    if (!ImageLoader)
      continue;
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    if (!ImageOrErr) {
      consumeError(ImageOrErr.takeError());
      ADD_FAILURE() << "cannot load " << Expectation.Path;
      continue;
    }
    ++Images;
    SCOPED_TRACE(Expectation.Path);
    const ExceptionInfo &Info = ImageOrErr->ExceptionMetadata;
    const std::string Diagnostics = diagnosticsFor(Info);
    for (const ExceptionFunction &Function : Info.Functions) {
      EXPECT_NE(Function.ParseStatus, ExceptionParseStatus::Malformed)
          << Diagnostics;
      if (Function.SEH)
        for (const SEHScopeRecord &Scope : Function.SEH->Scopes) {
          ++Scopes;
          EXPECT_EQ(Scope.GuardedRange.Begin & 1u, 0u);
          EXPECT_EQ(Scope.GuardedRange.End & 1u, 0u);
          EXPECT_EQ(Scope.FilterOrFinallyVA & 1u, 0u);
          EXPECT_EQ(Scope.HandlerVA & 1u, 0u);
          EXPECT_TRUE(Scope.GuardedRange.Begin == 0 ||
                      Function.CodeRange.isValid());
        }
      if (!Function.Cxx)
        continue;
      ++CxxRecords;
      TryBlocks += Function.Cxx->TryBlocks.size();
      EXPECT_TRUE(Function.Cxx->hasValidStateGraph());
      for (const CxxUnwindAction &Action : Function.Cxx->UnwindMap)
        EXPECT_EQ(Action.ActionVA & 1u, 0u);
      for (const CxxIPState &State : Function.Cxx->IPMap)
        EXPECT_EQ(State.IP & 1u, 0u);
      for (const CxxTryBlock &Try : Function.Cxx->TryBlocks)
        for (const CxxCatchHandler &Catch : Try.Handlers)
          EXPECT_EQ(Catch.HandlerVA & 1u, 0u);
    }
  }

  // VS 2019 v142 and VS 2022 each contribute 24 ARM32 images.
  EXPECT_EQ(Images, 48u);
  EXPECT_GE(CxxRecords, 30u);
  EXPECT_GE(TryBlocks, 70u);
  EXPECT_GE(Scopes, 700u);
}

// `__GSHandlerData` packs its flags into the low bits of the cookie's frame
// offset, so a 32-bit target has one fewer of them than a 64-bit one and drops
// the aligned-frame pair that a 64-bit record stores behind the word.  Decoding
// the wide shape out of a narrow record misreads the offset and then reads two
// words of whatever .xdata follows, which is how the ARM32 GS images used to
// come back partial.
TEST(WindowsEHCorpus, DecodesGSHandlerDataAtTheTargetsPointerWidth) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);

  unsigned NarrowCookies = 0;
  unsigned WideCookies = 0;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    if (!ImageLoader) {
      ADD_FAILURE() << "NeverD did not recognize the GS corpus artifact";
      continue;
    }
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    if (!ImageOrErr) {
      ADD_FAILURE() << "NeverD failed to load the GS corpus artifact: "
                    << toString(ImageOrErr.takeError());
      continue;
    }
    SCOPED_TRACE(Expectation.Path);
    const bool Wide = ImageOrErr->is64Bit();
    for (const ExceptionFunction &Function :
         ImageOrErr->ExceptionMetadata.Functions) {
      if (!Function.GSCookie)
        continue;
      const GSCookieInfo &Cookie = *Function.GSCookie;
      EXPECT_EQ(Cookie.ParseStatus, ExceptionParseStatus::Complete)
          << diagnosticsFor(ImageOrErr->ExceptionMetadata);
      // The masked-off bits are exactly the ones the offset cannot use, so a
      // correctly masked offset is aligned to the target's pointer size.
      const int32_t Alignment = Wide ? 8 : 4;
      EXPECT_EQ(Cookie.CookieOffset % Alignment, 0)
          << "cookie offset " << Cookie.CookieOffset << " keeps a flag bit";
      if (Wide) {
        ++WideCookies;
        EXPECT_EQ(Cookie.Payload.size(), Cookie.HasAlignment ? 12u : 4u);
      } else {
        ++NarrowCookies;
        // A 32-bit CRT derives the aligned-frame adjustment arithmetically, so
        // it stores nothing for it however the flag reads.
        EXPECT_EQ(Cookie.Payload.size(), 4u);
        EXPECT_EQ(Cookie.AlignmentBaseOffset, 0);
        EXPECT_EQ(Cookie.Alignment, 0u);
        EXPECT_FALSE(Cookie.HasExceptionHandler);
        EXPECT_FALSE(Cookie.HasUnwindHandler);
      }
    }
  }

  EXPECT_GT(NarrowCookies, 0u) << "no 32-bit GS record was exercised";
  EXPECT_GT(WideCookies, 0u) << "no 64-bit GS record was exercised";
}

// x86-32 carries no exception directory, so the manifest can only require the
// image to load.  What NeverD recovers from the FS:[0] registration chain is
// still a contract worth pinning: every record must name a classified handler,
// sit inside real code, and — for the two dialects that own a table — decode
// one.  Anchoring on the corpus totals catches a scan that silently stops
// finding frames, which a per-artifact "at least one" check would not.
//
// The scope-table entry array is unsized, so the decisive invariant is that no
// two functions claim overlapping table bytes.  The compiler emits these
// tables consecutively, which means a walk that stops only when an entry fails
// validation runs into the next function's table and reports its handlers as
// this function's; the entries it invents are individually well-formed, so
// nothing but disjointness catches it.
TEST(WindowsEHCorpus, RecoversX86RegistrationChains) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);

  unsigned Images = 0;
  unsigned Records = 0;
  unsigned ScopeEntries = 0;
  unsigned CxxRecords = 0;
  unsigned EH4Records = 0;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.ExpectedArch != Arch::X86)
      continue;
    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    if (!ImageLoader)
      continue;
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    if (!ImageOrErr) {
      consumeError(ImageOrErr.takeError());
      ADD_FAILURE() << "cannot load " << Expectation.Path;
      continue;
    }
    ++Images;
    SCOPED_TRACE(Expectation.Path);
    const ExceptionInfo &Info = ImageOrErr->ExceptionMetadata;

    // Byte span each recovered scope table occupies, in table order.
    std::vector<std::pair<va_t, va_t>> TableSpans;
    for (const ExceptionFunction &Function : Info.Functions) {
      if (Function.model() != ExceptionModel::WindowsRegistration)
        continue;
      ++Records;
      EXPECT_TRUE(Function.CodeRange.isValid());
      EXPECT_NE(Function.ParseStatus, ExceptionParseStatus::Malformed);
      ASSERT_TRUE(Function.Registration.has_value());
      const RegistrationChainInfo &Chain = *Function.Registration;
      EXPECT_TRUE(Function.CodeRange.contains(Chain.ChainInstallVA));
      EXPECT_NE(Chain.HandlerVA, 0u);
      for (const RegistrationScopeRecord &Scope : Chain.Scopes) {
        ++ScopeEntries;
        EXPECT_NE(Scope.HandlerVA, 0u);
        EXPECT_EQ(Scope.IsFinally, Scope.FilterVA == 0);
      }
      const bool IsEH4 =
          Function.Encoding == ExceptionEncoding::X86ScopeTableEH4;
      EH4Records += IsEH4;
      if (!Chain.Scopes.empty() && Chain.ScopeTableVA != 0 &&
          Function.Encoding != ExceptionEncoding::X86CxxFuncInfo) {
        const va_t ArrayVA = Chain.ScopeTableVA + (IsEH4 ? 16 : 0);
        TableSpans.emplace_back(ArrayVA, ArrayVA + Chain.Scopes.size() * 12);
      }
      if (Function.Encoding == ExceptionEncoding::X86CxxFuncInfo) {
        ++CxxRecords;
        ASSERT_TRUE(Function.Cxx.has_value());
        EXPECT_NE(Function.Cxx->NativeFuncInfoVA, 0u);
        EXPECT_EQ(Function.Cxx->NativeFuncInfoVA, Chain.ScopeTableVA);
        EXPECT_TRUE(Function.Cxx->hasValidStateGraph());
        // x86 keeps the current state in the frame, never in a table.
        EXPECT_TRUE(Function.Cxx->IPMap.empty());
      }
    }

    std::sort(TableSpans.begin(), TableSpans.end());
    for (size_t I = 1; I < TableSpans.size(); ++I)
      EXPECT_LE(TableSpans[I - 1].second, TableSpans[I].first)
          << "scope table at 0x" << llvm::utohexstr(TableSpans[I - 1].first)
          << " runs into the one at 0x" << llvm::utohexstr(TableSpans[I].first);
  }

  // VS 2019 v142 adds 24 MSVC x86 images to the VS 2022 and VS 2026 cells.
  EXPECT_EQ(Images, 84u);
  EXPECT_GE(Records, 200u);
  EXPECT_GE(ScopeEntries, 900u);
  EXPECT_GE(CxxRecords, 12u);
  // Half the x86 matrix is built with /GS, whose frames install the local
  // `_except_handler4` wrapper rather than an importable routine.  Requiring
  // the dialect to appear keeps that identification from silently lapsing back
  // into "unknown handler, no table".
  EXPECT_GE(EH4Records, 80u);
}

// An ARM `.pdata` entry describes a frame in one of two forms, and neither is
// readable as a frame layout without being decoded: the packed form is a set
// of counts standing for a prologue that is never written down, and the
// unpacked form is a byte string of unwind codes.  Keeping the raw bytes and
// stopping there leaves every ARM frame with no recovered saves at all, which
// reads downstream as a function that saves nothing rather than as one whose
// description was not decoded.  Requiring the whole corpus to yield operations
// -- and requiring the register saves among them to name real callee-saved
// registers -- is what keeps that from silently returning.
TEST(WindowsEHCorpus, DecodesARMUnwindOperations) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);

  unsigned Images = 0;
  unsigned Frames = 0;
  unsigned FramesWithOperations = 0;
  unsigned PackedFrames = 0;
  unsigned UnpackedFrames = 0;
  unsigned RegisterSaves = 0;
  unsigned Epilogues = 0;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    const bool IsARM = Expectation.ExpectedArch == Arch::ARM ||
                       Expectation.ExpectedArch == Arch::AArch64;
    if (!IsARM)
      continue;
    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    if (!ImageLoader)
      continue;
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    if (!ImageOrErr) {
      consumeError(ImageOrErr.takeError());
      ADD_FAILURE() << "cannot load " << Expectation.Path;
      continue;
    }
    ++Images;
    SCOPED_TRACE(Expectation.Path);
    const bool IsAArch64 = ImageOrErr->Arch == Arch::AArch64;

    for (const ExceptionFunction &Function :
         ImageOrErr->ExceptionMetadata.Functions) {
      if (Function.model() != ExceptionModel::WindowsTable)
        continue;
      ++Frames;
      const bool Packed =
          Function.Encoding == ExceptionEncoding::ARM32Packed ||
          Function.Encoding == ExceptionEncoding::ARM32PackedFragment ||
          Function.Encoding == ExceptionEncoding::ARM64Packed ||
          Function.Encoding == ExceptionEncoding::ARM64PackedFragment;
      if (Function.UnwindOperations.empty())
        continue;
      ++FramesWithOperations;
      if (Packed)
        ++PackedFrames;
      else
        ++UnpackedFrames;
      Epilogues += static_cast<unsigned>(Function.Epilogs.size());

      // The prologue length is the span of the instructions the operations
      // stand against, so it can never exceed the function they belong to.
      EXPECT_LE(Function.PrologueSize, Function.CodeRange.size());

      for (const UnwindOperation &Op : Function.UnwindOperations) {
        if (Op.RegisterClass == UnwindRegisterClass::None) {
          EXPECT_EQ(Op.RegisterMask, 0u);
          continue;
        }
        ++RegisterSaves;
        // Every named register must appear in the mask, and the mask must
        // start at the register the operation reports as its lowest.
        ASSERT_NE(Op.RegisterMask, 0u);
        EXPECT_EQ(Op.Register,
                  static_cast<uint16_t>(llvm::countr_zero(Op.RegisterMask)));
        // A callee-saved integer save on ARM64 can only name x19 upward, the
        // frame pointer, or the link register; on ARM32 it can only name a
        // register that exists.  A decode that drifts out of the file is how
        // a misread offset field first shows itself.
        if (Op.RegisterClass == UnwindRegisterClass::GeneralPurpose)
          EXPECT_LT(Op.Register, IsAArch64 ? 31u : 16u);
        else
          EXPECT_LT(Op.Register, 32u);
      }
    }
  }

  // VS 2019 v142 adds 48 ARM images to the VS 2022 (72) and VS 2026 (24)
  // cells. VS 2026 ARM32 is skipped.
  EXPECT_EQ(Images, 144u);
  EXPECT_GT(Frames, 0u);
  // Both forms are present across the corpus: a leaf function that only
  // allocates gets packed data, while anything with an exception handler or an
  // unusual prologue gets a full record.
  EXPECT_GT(PackedFrames, 0u);
  EXPECT_GT(UnpackedFrames, 0u);
  EXPECT_GT(Epilogues, 0u);
  EXPECT_GT(RegisterSaves, 0u);
  // A frame that yields no operations at all is one whose description was
  // rejected rather than read; a handful may legitimately be fragments that
  // declare no prologue, but the bulk must decode.
  EXPECT_GT(FramesWithOperations * 10, Frames * 9);
}

TEST(WindowsEHCorpus, ParsesDeclaredExceptionMetadata) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);

  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    SCOPED_TRACE(Expectation.Path + " [" + Expectation.Toolchain + ", " +
                 Expectation.Architecture + ", " + Expectation.CxxFormat +
                 ", " + (Expectation.SecurityCookie ? "gs" : "no-gs") + ", " +
                 Expectation.Optimization + "]");

    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    auto BufferOrErr = MemoryBuffer::getFile(ArtifactPath.string());
    if (!BufferOrErr) {
      ADD_FAILURE() << "cannot read artifact: "
                    << BufferOrErr.getError().message();
      continue;
    }
    StringRef Bytes = (*BufferOrErr)->getBuffer();
    if (Bytes.size() != Expectation.Size) {
      ADD_FAILURE() << "artifact size does not match the manifest";
      continue;
    }
    std::array<uint8_t, 32> Digest = SHA256::hash(arrayRefFromStringRef(Bytes));
    if (toHex(ArrayRef<uint8_t>(Digest), true) != Expectation.SHA256) {
      ADD_FAILURE() << "artifact SHA-256 does not match the manifest";
      continue;
    }

    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    if (!ImageLoader) {
      ADD_FAILURE() << "NeverD did not recognize the PE artifact";
      continue;
    }
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    if (!ImageOrErr) {
      ADD_FAILURE() << "NeverD failed to load the PE artifact: "
                    << toString(ImageOrErr.takeError());
      continue;
    }
    const BinaryImage &Image = *ImageOrErr;
    EXPECT_EQ(Image.Format, BinaryFormat::COFF);
    EXPECT_EQ(Image.Arch, Expectation.ExpectedArch);

    const ExceptionInfo &Info = Image.ExceptionMetadata;
    const std::string Diagnostics = diagnosticsFor(Info);
    if (Expectation.ValidationLevel == CorpusValidationLevel::LoadOnly)
      continue;

    EXPECT_NE(Info.ParseStatus, ExceptionParseStatus::Malformed) << Diagnostics;
    EXPECT_TRUE(containsString(Expectation.AllowedParseStatuses,
                               getExceptionParseStatusName(Info.ParseStatus)))
        << "unexpected image exception parse status: "
        << getExceptionParseStatusName(Info.ParseStatus) << "; " << Diagnostics;
    for (const ExceptionFunction &Function : Info.Functions)
      EXPECT_NE(Function.ParseStatus, ExceptionParseStatus::Malformed)
          << Diagnostics;

    EXPECT_GE(Info.Functions.size(), Expectation.MinExceptionFunctions);
    if (Expectation.ValidationLevel == CorpusValidationLevel::UnwindOnly) {
      for (const ExceptionFunction &Function : Info.Functions) {
        EXPECT_TRUE(Function.CodeRange.isValid());
        EXPECT_TRUE(encodingMatchesArchitecture(Function.Encoding, Image.Arch));
      }
      continue;
    }

    uint64_t CxxFunctions = 0;
    uint64_t TryBlocks = 0;
    uint64_t SEHScopes = 0;
    std::set<std::string> Personalities;
    for (const ExceptionFunction &Function : Info.Functions) {
      if (Function.Personality != ExceptionPersonality::None &&
          Function.Personality != ExceptionPersonality::Unknown)
        Personalities.insert(getExceptionPersonalityName(Function.Personality));
      if (Function.SEH) {
        SEHScopes += Function.SEH->Scopes.size();
        for (const SEHScopeRecord &Scope : Function.SEH->Scopes) {
          EXPECT_TRUE(Scope.GuardedRange.isValid());
          EXPECT_NE(Scope.ParseStatus, ExceptionParseStatus::Malformed);
        }
      }
      if (Function.Cxx) {
        ++CxxFunctions;
        TryBlocks += Function.Cxx->TryBlocks.size();
        EXPECT_TRUE(Function.Cxx->hasValidStateGraph());
      }
    }

    EXPECT_GE(CxxFunctions, Expectation.MinCxxFunctions);
    EXPECT_GE(TryBlocks, Expectation.MinTryBlocks);
    EXPECT_GE(SEHScopes, Expectation.MinSEHScopes);
    const bool PersonalityMatched =
        Expectation.Personalities.empty() ||
        llvm::any_of(Expectation.Personalities, [&](const std::string &Name) {
          return Personalities.contains(Name);
        });
    EXPECT_TRUE(PersonalityMatched)
        << "parsed personalities did not include any manifest alternative";
  }
}

} // namespace
