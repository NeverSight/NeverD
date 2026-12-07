//===- SemanticRoundTripFixture.h - Lift roundtrip test fixture --*- C++
//-*-===//
//
// NeverD Decompiler — Semantic Roundtrip Verification Tests
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Test fixture that verifies semantic correctness of the full lift pipeline:
///
///   C wrapper function → clang compile → .o
///                                         ↓
///                 extract .text → Unicorn → expected state
///                                         ↓
///            neverd_lift_to_obj → recompiled .o
///                                         ↓
///                 extract .text → Unicorn → actual state
///                                         ↓
///                              compare states
///
/// C wrapper functions use inline asm to exercise individual instructions
/// while providing standard C ABI entry/exit.  This ensures NeverD's loader
/// can find functions and the ABI is consistent between original and lifted.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_SEMANTIC_SEMANTICROUNDTRIPFIXTURE_H
#define NEVERD_UNITTESTS_SEMANTIC_SEMANTICROUNDTRIPFIXTURE_H

#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unicorn/unicorn.h>
#include <vector>

namespace llvm {
class StringRef;
namespace object {
class ObjectFile;
}
} // namespace llvm

namespace fs = std::filesystem;

// ============================================================================
// Roundtrip test-case descriptor
// ============================================================================
enum class RecoveredSwitchExpectation : uint8_t {
  Unspecified,
  Required,
  Forbidden,
  ByValue,
};

struct RoundTripTC {
  std::string Name;

  /// C source with inline asm.  Must define exactly one function.
  /// Use the placeholder macros LONG/INT for portable types.
  std::string CSrc;

  /// Arguments to pass when calling the function (max 6 for SysV ABI).
  std::vector<uint64_t> Args;

  /// Expected return value (computed at compile time or from Unicorn).
  /// If empty, we compare original-Unicorn vs lifted-Unicorn.
  std::string Category;

  /// Clang optimization level for compiling the C source (0, 1, 2).
  /// SIMD/vector code should use >= 1 for clean instruction output.
  int OptLevel = 0;

  /// Extra clang flags (e.g. "-mfma", "-mssse3", "-march=haswell").
  std::string ExtraFlags;

  /// When true, lift with NeverD optimizer disabled (debug attribution only).
  bool NoOpt = false;

  /// Override the clang -target triple (e.g. "armv8-linux-gnueabihf" for ARM32
  /// crypto, which needs an ARMv8 baseline the default armv7 target rejects).
  /// When set, the default per-arch -mcpu is also skipped (ExtraFlags carries
  /// the -march/-mfpu instead).
  std::string ClangTargetOverride;

  /// Unicorn CPU model to select before emulation (UC_CPU_* enum value), or -1
  /// for the arch default.  Crypto tests need UC_CPU_ARM_MAX to enable AES/SHA.
  int UcCpuModel = -1;

  /// Link a freestanding memcpy/memset/memmove into both the original and
  /// recompiled images so a mem* builtin the source emits (e.g. clang's
  /// `memcpy` for a >=5-entry local computed-goto table, or any stack-array
  /// memset) resolves to real, Unicorn-runnable code instead of the unresolved
  /// -nostdlib placeholder.  Default ON: the helper links into BOTH the
  /// original and the recompiled image, so a test that copies/zeroes a buffer
  /// genuinely executes it on both sides instead of comparing two un-cleared
  /// stack-garbage runs that only happen to match (an "accidental pass").  The
  /// harness gates the actual link on objReferencesMemBuiltins, so a test that
  /// emits no mem* call is unaffected. (External-mem* argument recovery — the
  /// VA-0 arity collision and the i386 cdecl stack-arg order — is fixed in
  /// MedABIPass; see §15.2 arm32-memset-note.)
  bool LinkMemBuiltins = true;

  /// Initial FPCR value for AArch64 emulation.  This lets a test exercise an
  /// instruction under directed rounding without depending on FPCR system-
  /// register lifting, which is a separate semantic concern.
  uint64_t InitialAArch64FPCR = 0;

  /// Structural expectation for the exact target function.  A required
  /// computed-goto switch prevents an indirect-call accidental pass; a
  /// forbidden switch is a fail-closed certificate test and returns after the
  /// IR assertion rather than executing the deliberately unsafe branch shape.
  RecoveredSwitchExpectation RecoveredSwitch =
      RecoveredSwitchExpectation::Unspecified;

  /// Minimum number of switch instructions required in the exact target
  /// function when RecoveredSwitch is Required.  Multi-consumer regressions
  /// use this to prevent one recovered dispatch from hiding a lost sibling.
  uint32_t MinimumRecoveredSwitchCount = 1;

  /// Check the decompiled C by execution in place of the lifted object, on
  /// this route (true: LLVM C, false: HighC), whatever NEVERD_SEMANTIC_HIGHC
  /// and NEVERD_SEMANTIC_LLVMC select. Empty leaves the choice to them.
  std::optional<bool> SourceRoute;
};

/// True when LLVM emission refused a guessed table/code address instead of
/// emitting a stale GEP or an unauthenticated switch.
inline bool isFailClosedJumpTableDiagnostic(const std::string &Text) {
  return Text.find("refusing stale-address fallback") != std::string::npos ||
         Text.find("unproved runtime offset") != std::string::npos ||
         Text.find("ambiguous reachable read-only table-base") !=
             std::string::npos ||
         Text.find("no unique lifted function entry") != std::string::npos ||
         Text.find("relocatable code-address") != std::string::npos;
}

/// Mark named cases as Forbidden switch certificates (x64/i386 only).
inline std::vector<RoundTripTC>
withForbiddenSwitch(std::vector<RoundTripTC> Cases,
                    std::initializer_list<const char *> NameNeedles) {
  for (auto &TC : Cases)
    for (const char *Needle : NameNeedles)
      if (TC.Name.find(Needle) != std::string::npos) {
        TC.RecoveredSwitch = RecoveredSwitchExpectation::Forbidden;
        break;
      }
  return Cases;
}

inline std::ostream &operator<<(std::ostream &OS, const RoundTripTC &TC) {
  return OS << TC.Category << "/" << TC.Name;
}

// ============================================================================
// Main roundtrip fixture
// ============================================================================
class SemanticRoundTripFixture : public ::testing::Test {
protected:
  struct SwitchCounts {
    size_t Tables = 0;
    size_t ByValue = 0;
  };
  static SwitchCounts functionBodySwitchCounts(std::string_view IR,
                                               std::string_view FunctionName);

  static void SetUpTestSuite();

  static void TearDownTestSuite();

  // Fixture integrity tests override only the SDK boundary, after successful
  // source compilation and original emulation, to verify failure reporting.
  virtual int liftToObject(neverd_session_t Session, const char *ObjectPath,
                           int NoOpt);

  virtual int roundTripFunctionCount(neverd_session_t Session);

  // --- Architecture-specific roundtrip runners ---

  void roundTripX64(const RoundTripTC &TC);

  // i386 SysV cdecl: arguments arrive on the stack (no parameter registers) and
  // the 32-bit result returns in EAX.  emulateFunction lays out the cdecl frame
  // when it sees UC_ARCH_X86 + UC_MODE_32.
  void roundTripX86(const RoundTripTC &TC);

  void roundTripAArch64(const RoundTripTC &TC);

  void roundTripARM32(const RoundTripTC &TC);

private:
  // Number of times a temp-file action is retried when it fails with no output
  // at all — the signature of a transient fork/redirect failure under the heavy
  // process churn of a full suite run (not a real tool diagnostic).
  static constexpr int kSpawnRetries = 5;

  // Bound retries of a REQUIRED link (ld.lld), including temporary process
  // disruption. Exhausting retries is a failed execution, regardless of its
  // cause. Never use the unlinked object as a fallback: unresolved relocations
  // would masquerade as a semantic failure during emulation.
  static constexpr int kLinkRetries = 5;

  static inline neverd_session_t Sess = nullptr;
  static inline fs::path TmpDir;
  static inline std::atomic<uint64_t> WorkSeq{0};

  /// Per-test working directory (fresh fixture instance per test case).
  fs::path Work;

  /// Path to a freestanding mem* helper object compiled for this test's target,
  /// or "" when the source references no mem* builtin.  Linked into both the
  /// original and recompiled images (see compileMemHelper / linkAndExtract).
  std::string MemHelperObj;

  /// Path to the ARM EABI floating-to-64-bit conversion routines compiled for
  /// this test's target (compileConversionHelper), or "" when no image calls
  /// one.  Linked into both images as the mem* helper is.
  std::string ConversionHelperObj;

  /// The function the link places first in the text, or "" for the inputs'
  /// own order.
  std::string LinkFirst;

  /// Removes the per-test working directory on every exit path of roundTripImpl
  /// (including GTEST_SKIP / ASSERT early returns).
  struct WorkGuard;

  struct ExecResult;

  ExecResult runCmd(const std::string &Cmd) const;

  void roundTripImpl(const RoundTripTC &TC, const char *Triple,
                     const char *ClangTarget, uc_arch UcArch, uc_mode UcMode,
                     int SPReg, std::vector<int> ParamRegs, int RetReg,
                     bool IsARM32 = false);

  /// Decompiles \p ObjPath to C with the HighC route, or the LLVM-C route
  /// when \p LlvmRoute, compiles it for the original target, and compares its
  /// result with \p Expected.
  void sourceRoundTrip(const RoundTripTC &TC, const std::string &ObjPath,
                       const std::string &EffTarget,
                       const std::string &ArchFlags, uc_arch UcArch,
                       uc_mode UcMode, int SPReg,
                       const std::vector<int> &ParamRegs, int RetReg,
                       bool IsARM32, uint64_t Expected, bool LlvmRoute);

  // --- Unicorn emulation of a C function ---

  struct FuncResult;

  FuncResult emulateFunction(uc_arch Arch, uc_mode Mode,
                             const std::vector<uint8_t> &Code,
                             const std::vector<uint64_t> &Args,
                             const std::vector<int> &ParamRegs, int SPReg,
                             int RetReg, bool IsARM32 = false,
                             const std::vector<uint8_t> &Rodata = {},
                             uint64_t RodataAddr = 0, int UcCpuModel = -1,
                             uint64_t InitialAArch64FPCR = 0);

  // --- Section types ---

  // One allocated non-.text section captured from the (linked) object: its
  // address relative to the text base plus its bytes.  A zero-init section
  // (.bss / SHT_NOBITS) carries no Bytes and a nonzero ZeroFill extent instead.
  struct DataSeg;

  struct SectionData;

  enum class LinkState;

  // Own execution evidence alongside the sections it produced. Execution is
  // absent when linking was unnecessary or no linker could be found; this is
  // distinct from a tool that ran and returned a nonzero status.
  struct LinkOutcome;

  // Collect .text and every allocated data section (read-only and writable)
  // from an object/linked file.  \p AddrBias is subtracted from each section
  // VMA so the result is relative to the text base (0 for a relocatable .o,
  // CODE_BASE for a linked image).
  static void captureSections(const llvm::object::ObjectFile &Obj,
                              SectionData &SD, uint64_t AddrBias);

  /// Lay every captured data section into the .text image at its VMA so Unicorn
  /// sees one contiguous image at CODE_BASE (matches the linked VMA layout).  A
  /// zero-init (.bss) section only extends the image; its bytes stay zero.
  static void packSections(SectionData &SD);

  static bool objectNeedsLink(const llvm::object::ObjectFile &Obj);

  // True when the object carries an *undefined* reference to a mem* builtin
  // that clang emits for aggregate/array initialisation (e.g. a >=5-entry local
  // computed-goto table copied with `memcpy`).  The roundtrip links -nostdlib,
  // so such a reference is otherwise unresolved and the function would call an
  // unmapped address under Unicorn; when present a freestanding mem* helper is
  // linked in (compileMemHelper).  Tests with no such reference never trigger
  // this, so their link is byte-for-byte unchanged.
  static bool objReferencesMemBuiltins(const std::string &Path);

  /// Whether the object at \p Path leaves a symbol \p Wanted accepts
  /// undefined.
  static bool objReferences(const std::string &Path,
                            bool (*Wanted)(llvm::StringRef));

  /// The ARM EABI routines that convert a float or a double to a 64-bit
  /// integer, which the test can link (compileConversionHelper).
  static bool isLinkedConversionName(llvm::StringRef N);

  /// The functions \p Path calls without defining them, besides the mem* and
  /// conversion routines the test can link, and the function at the start of
  /// its first executable section, where emulation starts.
  struct ObjectLinkage;
  static ObjectLinkage objectLinkage(const std::string &Path);

  // Compile a freestanding memcpy/memset/memmove (plain byte loops;
  // -fno-builtin so clang does not lower the loop back into a mem* call) for
  // the test target. Returns the object path, or "" on failure (the caller
  // links without it).
  std::string compileMemHelper(const std::string &EffTarget, bool IsARM32,
                               const std::string &ClangTargetOverride);

  // Compile the ARM EABI conversions of a float or a double to a signed or
  // unsigned 64-bit integer, as compiler-rt defines them: truncation toward
  // zero, the nearest bound for a value out of range.  Integer operations
  // with constant shifts only, so the routines call no other run-time
  // routine and convert nothing themselves.
  std::string compileConversionHelper(const std::string &EffTarget,
                                      bool IsARM32,
                                      const std::string &ClangTargetOverride);

  // Compile \p Source for the test target as a freestanding object named
  // \p Stem. Returns the object path, or "" on failure.
  std::string compileFreestandingHelper(const char *Stem,
                                        const std::string &Source,
                                        const std::string &EffTarget,
                                        bool IsARM32,
                                        const std::string &ClangTargetOverride);

  // --- .text extraction ---

  static SectionData extractSectionsFromFile(const std::string &Path);

  LinkOutcome linkAndExtract(const std::string &ObjPath, const std::string &Tag,
                             uc_arch Arch, uc_mode Mode = UC_MODE_64);

  // Parse the SDK's owned bytes before deciding whether linking is required.
  // A failed write, parse or required link never falls back to relocatable
  // sections whose unresolved addresses cannot be emulated correctly.
  LinkOutcome extractSectionsWithLink(const unsigned char *Data, size_t Len,
                                      const std::string &Name);
};

// ============================================================================
// Parameterized test base classes
// ============================================================================
class X64RoundTrip : public SemanticRoundTripFixture,
                     public ::testing::WithParamInterface<RoundTripTC> {};

class AArch64RoundTrip : public SemanticRoundTripFixture,
                         public ::testing::WithParamInterface<RoundTripTC> {};

class ARM32RoundTrip : public SemanticRoundTripFixture,
                       public ::testing::WithParamInterface<RoundTripTC> {};

inline auto rtTCName = [](const ::testing::TestParamInfo<RoundTripTC> &Info) {
  return Info.param.Name;
};

#endif // NEVERD_UNITTESTS_SEMANTIC_SEMANTICROUNDTRIPFIXTURE_H
