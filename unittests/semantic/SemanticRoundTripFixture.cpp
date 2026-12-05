//===- SemanticRoundTripFixture.cpp - Semantic roundtrip execution --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SemanticRoundTripFixture.h"

void SemanticRoundTripFixture::roundTripImpl(
    const RoundTripTC &TC, const char *Triple, const char *ClangTarget,
    uc_arch UcArch, uc_mode UcMode, int SPReg, std::vector<int> ParamRegs,
    int RetReg, bool IsARM32) {
  std::error_code MkEC;
  Work = TmpDir / ("t" + std::to_string(WorkSeq.fetch_add(1)));
  fs::create_directories(Work, MkEC);
  WorkGuard Guard{Work};
  // ---- Step 1: Write C source to temp file ----
  auto CPath = (Work / (TC.Name + ".c")).string();
  auto ObjPath = (Work / (TC.Name + ".o")).string();
  // Verify the source actually lands; retry on transient write failure so a
  // missing input never masquerades as a compile error in a full-suite run.
  for (int Attempt = 0; Attempt < kSpawnRetries; ++Attempt) {
    fs::create_directories(Work, MkEC);
    std::ofstream F(CPath);
    F << TC.CSrc;
    F.close();
    if (fs::exists(CPath))
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(20 * (Attempt + 1)));
  }

  // ---- Step 2: Compile with clang ----
  std::string OptFlag = "-O" + std::to_string(TC.OptLevel);
  std::string EffTarget =
      TC.ClangTargetOverride.empty() ? ClangTarget : TC.ClangTargetOverride;
  std::string CompileCmd =
      "clang -target " + EffTarget + " -nostdlib -nostdlibinc -c " + OptFlag +
      " -fno-stack-protector -fno-exceptions"
      " -fno-unwind-tables -fno-asynchronous-unwind-tables";
  // The target options the decompiled C builds with too.
  std::string ArchFlags;
  // Use Clang's target intrinsic headers without falling through to the
  // host libc. Keep hosted builtin optimization semantics unchanged.
  // Normalize cross-target defaults across Clang distributions.  Apple Clang
  // enables Cortex-A15 FP/NEON instructions for gnueabi and selects Pentium 4
  // (SSE2) for i386, while Ubuntu Clang defaults those targets to soft-float
  // and i686/x87 respectively.  The semantic grid tests NeverD, so keep its
  // generated input stable instead of testing host-driver policy.  Explicit
  // per-case flags follow these defaults and can still override them.
  if (IsARM32 && TC.ClangTargetOverride.empty())
    ArchFlags += " -mcpu=cortex-a15 -mfloat-abi=softfp";
  else if (UcArch == UC_ARCH_X86 && UcMode == UC_MODE_32 &&
           TC.ClangTargetOverride.empty())
    ArchFlags += " -march=pentium4";
  if (!TC.ExtraFlags.empty())
    ArchFlags += " " + TC.ExtraFlags;
  CompileCmd += ArchFlags + " -o " + neverd::test::shellQuote(ObjPath) + " " +
                neverd::test::shellQuote(CPath);
  auto CR = runCmd(CompileCmd);
  if (!CR.ok()) {
    GTEST_SKIP() << "clang compilation failed: " << CR.Err;
    return;
  }
  neverd::test::retainFailureSnapshotInput(TC.Name, CPath, ObjPath, CompileCmd);

  // When LinkMemBuiltins is on (the default) and the source actually emits a
  // mem* builtin (clang lowers a runtime-size __builtin_mem* / a large local
  // computed-goto table copy to a real memcpy/memset/memmove call), compile a
  // freestanding implementation to link into both the original and recompiled
  // images so the call resolves to real, Unicorn-runnable code on each side.
  // The gate on objReferencesMemBuiltins keeps a test that emits no mem* call
  // byte-for-byte unchanged.  The 32-bit external-mem* argument recovery (the
  // VA-0 arity collision on ARM32 and the i386 cdecl stack-arg order) is
  // fixed in MedABIPass and regression-covered by
  // AllPlatform_MemBuiltinLiveRTTests (see §15.2 arm32-memset-note).
  if (TC.LinkMemBuiltins && objReferencesMemBuiltins(ObjPath))
    MemHelperObj = compileMemHelper(EffTarget, IsARM32, TC.ClangTargetOverride);
  // A conversion of a floating value to a 64-bit integer is a call to the
  // compiler's run-time routine on AArch32.  Unlinked, the call does
  // nothing and each image returns what its registers happened to hold.
  if (objReferences(ObjPath, isLinkedConversionName))
    ConversionHelperObj =
        compileConversionHelper(EffTarget, IsARM32, TC.ClangTargetOverride);

  // ---- Step 3: Extract original .text (+ link if relocations / rodata) ----
  SectionData OrigSections;
  {
    auto PlainSD = extractSectionsFromFile(ObjPath);
    bool NeedLink = PlainSD.requiresLink();
    if (!NeedLink) {
      auto BufOrErr = llvm::MemoryBuffer::getFile(ObjPath);
      if (BufOrErr) {
        auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(
            (*BufOrErr)->getMemBufferRef());
        if (ObjOrErr)
          NeedLink = objectNeedsLink(**ObjOrErr);
      }
    }
    if (NeedLink) {
      auto Linked = linkAndExtract(ObjPath, TC.Name + "_orig", UcArch, UcMode);
      // The object has relocations/data or split text — only the LINKED image
      // has correct addresses and section layout.  Do NOT fall back to the
      // unlinked object: unresolved relocations emulate to wrong/unmapped
      // memory and would surface as a bogus semantic failure.
      if (Linked.State == LinkState::Unavailable)
        GTEST_SKIP() << "original link unavailable: " << Linked.diagnostic()
                     << "\n  Test: " << TC.Name;
      ASSERT_EQ(Linked.State, LinkState::Ready)
          << "original link failed: " << Linked.diagnostic()
          << "\n  Test: " << TC.Name;
      OrigSections = std::move(Linked.Sections);
    } else {
      OrigSections = std::move(PlainSD);
    }
  }
  ASSERT_FALSE(OrigSections.Text.empty())
      << "Could not extract executable text from original object"
      << "\n  Test: " << TC.Name;
  packSections(OrigSections);

  // ---- Step 4: Run original in Unicorn ----
  auto OrigState = emulateFunction(UcArch, UcMode, OrigSections.Text, TC.Args,
                                   ParamRegs, SPReg, RetReg, IsARM32, {}, 0,
                                   TC.UcCpuModel, TC.InitialAArch64FPCR);
  ASSERT_TRUE(OrigState.OK) << "Original emulation failed: " << OrigState.Error
                            << "\n  Test: " << TC.Name;

  // ---- Step 5 (NEVERD_SEMANTIC_HIGHC / _LLVMC): decompile to C, build it
  // The same comparison then checks the decompiled C by execution: the
  // module is compiled for the original target, linked and run.
  if (TC.SourceRoute) {
    sourceRoundTrip(TC, ObjPath, EffTarget, ArchFlags, UcArch, UcMode, SPReg,
                    ParamRegs, RetReg, IsARM32, OrigState.RetVal,
                    *TC.SourceRoute);
    return;
  }
  for (const auto &[Variable, LlvmRoute] :
       {std::pair{"NEVERD_SEMANTIC_HIGHC", false},
        std::pair{"NEVERD_SEMANTIC_LLVMC", true}})
    if (const char *Value = std::getenv(Variable); Value && *Value) {
      sourceRoundTrip(TC, ObjPath, EffTarget, ArchFlags, UcArch, UcMode, SPReg,
                      ParamRegs, RetReg, IsARM32, OrigState.RetVal, LlvmRoute);
      return;
    }

  // ---- Step 5: Lift and recompile with NeverD ----
  const bool ExpectFailClosedSwitch =
      TC.RecoveredSwitch == RecoveredSwitchExpectation::Forbidden;
  if (ExpectFailClosedSwitch)
    testing::internal::CaptureStderr();
  int Ret = liftToObject(Sess, ObjPath.c_str(), /*NoOpt=*/TC.NoOpt ? 1 : 0);
  const std::string ClosedStderr = ExpectFailClosedSwitch
                                       ? testing::internal::GetCapturedStderr()
                                       : std::string();
  if (Ret != 0) {
    const char *Err = neverd_last_error(Sess);
    const std::string Diagnostic = Err ? Err : "unknown";
    neverd_free_string(Err);
    if (ExpectFailClosedSwitch &&
        isFailClosedJumpTableDiagnostic(ClosedStderr + Diagnostic))
      return;
    FAIL() << "Lift-to-obj failed: " << Diagnostic << "\n  Status: " << Ret
           << "\n  Test: " << TC.Name << "\n  Object: " << ObjPath
           << (ClosedStderr.empty() ? "" : "\n  Stderr: " + ClosedStderr);
  }

  if (TC.RecoveredSwitch != RecoveredSwitchExpectation::Unspecified) {
    const char *RawIR = neverd_roundtrip_ir(Sess);
    ASSERT_NE(RawIR, nullptr) << "No roundtrip IR for " << TC.Name;
    const std::string RoundTripIR(RawIR);
    neverd_free_string(RawIR);
    const auto Counts = functionBodySwitchCounts(RoundTripIR, TC.Name);
    if (TC.RecoveredSwitch == RecoveredSwitchExpectation::ByValue) {
      ASSERT_EQ(Counts.Tables, 0u) << TC.Name;
      ASSERT_GE(Counts.ByValue, 1u) << TC.Name;
    } else if (TC.RecoveredSwitch == RecoveredSwitchExpectation::Required) {
      ASSERT_GT(TC.MinimumRecoveredSwitchCount, 0u)
          << "required switch count must be positive"
          << "\n  Test: " << TC.Name;
      ASSERT_GE(Counts.Tables,
                static_cast<size_t>(TC.MinimumRecoveredSwitchCount))
          << "not every required computed-goto dispatch was recovered as a "
             "switch in the target function"
          << "\n  Test: " << TC.Name;
    } else {
      ASSERT_EQ(Counts.Tables, 0u)
          << "unauthenticated computed-goto frame storage was recovered as "
             "a switch in the target function"
          << "\n  Test: " << TC.Name;
      return;
    }
  }

  int FuncCount = roundTripFunctionCount(Sess);
  ASSERT_GT(FuncCount, 0) << "No functions in roundtrip result"
                          << "\n  Test: " << TC.Name
                          << "\n  Object: " << ObjPath;

  // ---- Step 6: Extract recompiled .text + .rodata ----
  unsigned long long ObjLen = 0;
  const unsigned char *ObjData = neverd_roundtrip_obj(Sess, &ObjLen);
  ASSERT_NE(ObjData, nullptr) << "No recompiled object data";

  auto Recompiled = extractSectionsWithLink(ObjData, ObjLen, TC.Name);
  if (Recompiled.State == LinkState::Unavailable)
    GTEST_SKIP() << "recompiled link unavailable: " << Recompiled.diagnostic()
                 << "\n  Test: " << TC.Name;
  ASSERT_EQ(Recompiled.State, LinkState::Ready)
      << "recompiled object preparation failed: " << Recompiled.diagnostic()
      << "\n  Test: " << TC.Name;
  auto RecompSections = std::move(Recompiled.Sections);
  ASSERT_FALSE(RecompSections.Text.empty())
      << "Could not extract executable text from recompiled object"
      << "\n  Test: " << TC.Name;
  packSections(RecompSections);

  // ---- Step 7: Run recompiled in Unicorn (same ABI) ----
  auto RecompState = emulateFunction(
      UcArch, UcMode, RecompSections.Text, TC.Args, ParamRegs, SPReg, RetReg,
      IsARM32, {}, 0, TC.UcCpuModel, TC.InitialAArch64FPCR);
  ASSERT_TRUE(RecompState.OK)
      << "Recompiled emulation failed: " << RecompState.Error
      << "\n  Test: " << TC.Name;

  // ---- Step 8: Compare return values ----
  EXPECT_EQ(OrigState.RetVal, RecompState.RetVal)
      << "Return value mismatch after roundtrip"
      << "\n  Test: " << TC.Name << "\n  Original:   0x" << std::hex
      << OrigState.RetVal << "\n  Recompiled: 0x" << RecompState.RetVal
      << std::dec;
}
