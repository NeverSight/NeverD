//===- SemanticRoundTripFixture.cpp - Semantic roundtrip execution --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SemanticRoundTripFixture.h"

#include "../TestProcess.h"
#include "FailureSnapshotInput.h"
#include "UnicornSemanticFixture.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/object/SectionNames.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>

struct SemanticRoundTripFixture::WorkGuard {
  fs::path P;
  ~WorkGuard() {
    std::error_code EC;
    fs::remove_all(P, EC);
  }
};

struct SemanticRoundTripFixture::ExecResult {
  int Code = -1;
  std::string Out, Err;
  bool ok() const { return Code == 0; }
};

struct SemanticRoundTripFixture::FuncResult {
  uint64_t RetVal = 0;
  std::vector<std::vector<uint8_t>> Outputs;
  std::optional<uint64_t> LastWriter;
  bool OK = false;
  std::string Error;
};

// All routes use the same ABI, data seeds and completion checks. Both images
// already include their allocated sections at the offsets from packSections.
struct SemanticRoundTripFixture::FunctionRun {
  const RoundTripTC &TC;
  const std::vector<uint8_t> &Original;
  uc_arch Arch;
  uc_mode Mode;
  const std::vector<int> &ParamRegs;
  int SPReg, RetReg;
  bool IsARM32;

  FuncResult execute(const std::vector<uint8_t> &Code,
                     std::optional<uint64_t> Watch = std::nullopt) const;
  void compare(const FuncResult &Expected, const std::vector<uint8_t> &Code,
               const std::string &Route, const std::string &Source = {}) const;
};

struct SemanticRoundTripFixture::DataSeg {
  uint64_t Addr = 0;
  std::vector<uint8_t> Bytes;
  uint64_t ZeroFill = 0;
};

struct SemanticRoundTripFixture::SectionData {
  std::vector<uint8_t> Text;
  // A relocatable input may place all code in a split section such as
  // `.text.unlikely.` while leaving the canonical `.text` section empty.
  // Do not concatenate such sections at VMA zero: their relocations and
  // relative layout become valid only after linking.  This bit records that
  // executable input exists and forces the common link-and-extract path.
  bool HasSplitText = false;
  // Every allocated read-only AND writable data section (.rodata*,
  // .data.rel.ro, .data, .bss) at its VMA relative to the text base. Captured
  // as a list — not a single blob — so a function touching several globals (a
  // read-only table plus a mutable .data array plus a .bss buffer)
  // round-trips every section rather than only the first.
  std::vector<DataSeg> Data;

  bool hasData() const {
    for (const auto &D : Data)
      if (!D.Bytes.empty() || D.ZeroFill)
        return true;
    return false;
  }

  bool hasText() const { return !Text.empty() || HasSplitText; }
  bool requiresLink() const { return HasSplitText || hasData(); }
};

enum class SemanticRoundTripFixture::LinkState { Ready, Unavailable, Failed };

struct SemanticRoundTripFixture::LinkOutcome {
  LinkState State = LinkState::Failed;
  SectionData Sections;
  std::optional<ExecResult> Execution;
  std::string Command;
  std::string Error;

  std::string diagnostic() const {
    std::ostringstream OS;
    OS << Error;
    if (!Command.empty())
      OS << "\n  Command: " << Command;
    if (Execution) {
      OS << "\n  Exit status: " << Execution->Code;
      if (!Execution->Out.empty())
        OS << "\n  stdout: " << Execution->Out;
      if (!Execution->Err.empty())
        OS << "\n  stderr: " << Execution->Err;
    }
    return OS.str();
  }
};

struct SemanticRoundTripFixture::ObjectLinkage {
  std::vector<std::string> Externals;
  std::string Entry;
  std::set<std::string> Functions;
};

SemanticRoundTripFixture::SwitchCounts
SemanticRoundTripFixture::functionBodySwitchCounts(
    std::string_view IR, std::string_view FunctionName) {
  const std::string DefinitionName = "@" + std::string(FunctionName) + "(";
  size_t SearchFrom = 0;
  while (true) {
    const size_t NameAt = IR.find(DefinitionName, SearchFrom);
    if (NameAt == std::string_view::npos)
      break;
    const size_t LineBegin = NameAt == 0 ? 0 : IR.rfind('\n', NameAt - 1) + 1;
    const size_t LineEnd = IR.find('\n', NameAt);
    const std::string_view DefinitionLine = IR.substr(
        LineBegin, LineEnd == std::string_view::npos ? IR.size() - LineBegin
                                                     : LineEnd - LineBegin);
    if (DefinitionLine.find("define ") != std::string_view::npos) {
      const size_t BodyBegin = IR.find('{', NameAt + DefinitionName.size());
      if (BodyBegin == std::string_view::npos)
        return {};
      const size_t BodyEnd = IR.find("\n}", BodyBegin + 1);
      if (BodyEnd == std::string_view::npos)
        return {};
      SwitchCounts Counts;
      size_t SwitchAt = BodyBegin + 1;
      while ((SwitchAt = IR.find("switch i", SwitchAt)) !=
                 std::string_view::npos &&
             SwitchAt < BodyEnd) {
        // A dispatch by value compares the jump's target with the labels
        // it may reach. Its marker follows the case list.
        const size_t Close = IR.find(']', SwitchAt);
        const size_t CloseEnd = Close == std::string_view::npos
                                    ? std::string_view::npos
                                    : IR.find('\n', Close);
        const bool ByValue =
            Close != std::string_view::npos && Close < BodyEnd &&
            IR.substr(Close, CloseEnd == std::string_view::npos
                                 ? std::string_view::npos
                                 : CloseEnd - Close)
                    .find("!neverd.value-dispatch") != std::string_view::npos;
        if (ByValue)
          ++Counts.ByValue;
        else
          ++Counts.Tables;
        SwitchAt += std::string_view("switch i").size();
      }
      return Counts;
    }
    SearchFrom = NameAt + DefinitionName.size();
  }
  return {};
}

void SemanticRoundTripFixture::SetUpTestSuite() {
  LLVMMCAssembler::initTargets();
  if (!Sess)
    Sess = neverd_session_create();

  // One root per process; every test gets its own unique subdir under it so
  // suites never share files. Suite teardown must NOT wipe this root (other
  // suites follow it in the same process), only per-test guards clean up.
  if (TmpDir.empty())
    TmpDir = fs::temp_directory_path() /
             ("neverd_rt_" + std::to_string(neverd::test::currentProcessId()));
  std::error_code EC;
  fs::create_directories(TmpDir, EC);
}

void SemanticRoundTripFixture::TearDownTestSuite() {
  if (Sess) {
    neverd_session_destroy(Sess);
    Sess = nullptr;
  }
  // Each test's guard removes its own directory, so the root is empty here
  // unless something outlived its test. Removing only an empty directory
  // leaves that evidence in place; the next suite's setup recreates the root.
  std::error_code EC;
  fs::remove(TmpDir, EC);
}

int SemanticRoundTripFixture::liftToObject(neverd_session_t Session,
                                           const char *ObjectPath, int NoOpt) {
  return neverd_lift_to_obj(Session, ObjectPath, NoOpt, /*MaxFunctions=*/0);
}

int SemanticRoundTripFixture::roundTripFunctionCount(neverd_session_t Session) {
  return neverd_roundtrip_func_count(Session);
}

void SemanticRoundTripFixture::roundTripX64(const RoundTripTC &TC) {
  roundTripImpl(TC, "x86_64-linux-gnu", "x86_64-linux-gnu", UC_ARCH_X86,
                UC_MODE_64, UC_X86_REG_RSP,
                {UC_X86_REG_RDI, UC_X86_REG_RSI, UC_X86_REG_RDX, UC_X86_REG_RCX,
                 UC_X86_REG_R8, UC_X86_REG_R9},
                UC_X86_REG_RAX);
}

void SemanticRoundTripFixture::roundTripX86(const RoundTripTC &TC) {
  roundTripImpl(TC, "i386-linux-gnu", "i386-linux-gnu", UC_ARCH_X86, UC_MODE_32,
                UC_X86_REG_ESP, {}, UC_X86_REG_EAX);
}

void SemanticRoundTripFixture::roundTripAArch64(const RoundTripTC &TC) {
  roundTripImpl(TC, "aarch64-linux-gnu", "aarch64-linux-gnu", UC_ARCH_ARM64,
                static_cast<uc_mode>(0), UC_ARM64_REG_SP,
                {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                 UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5},
                UC_ARM64_REG_X0);
}

void SemanticRoundTripFixture::roundTripARM32(const RoundTripTC &TC) {
  roundTripImpl(TC, "armv7-linux-gnueabi", "armv7-linux-gnueabi", UC_ARCH_ARM,
                UC_MODE_ARM, UC_ARM_REG_SP,
                {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3},
                UC_ARM_REG_R0, true);
}

SemanticRoundTripFixture::ExecResult
SemanticRoundTripFixture::runCmd(const std::string &Cmd) const {
  auto OutF = (Work / "_stdout.txt").string();
  auto ErrF = (Work / "_stderr.txt").string();
  ExecResult R;
  for (int Attempt = 0; Attempt < kSpawnRetries; ++Attempt) {
    std::error_code MkEC;
    fs::create_directories(Work, MkEC);
    int RC = neverd::test::runShellCommand(
        Cmd + neverd::test::redirectOutput(OutF, ErrF));
    R = ExecResult{};
    R.Code = neverd::test::systemExitCode(RC);
    {
      std::ifstream F(OutF);
      R.Out.assign(std::istreambuf_iterator<char>(F), {});
    }
    {
      std::ifstream F(ErrF);
      R.Err.assign(std::istreambuf_iterator<char>(F), {});
    }
    // A genuine tool error always writes a diagnostic; a clean exit is done.
    // Only retry the "nonzero exit with zero output" case (shell/fork could
    // not run, e.g. transient EAGAIN), backing off briefly each time.
    if (R.Code == 0 || !R.Out.empty() || !R.Err.empty())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(20 * (Attempt + 1)));
  }
  return R;
}

void SemanticRoundTripFixture::sourceRoundTrip(const FunctionRun &Run,
                                               const std::string &ObjPath,
                                               const std::string &EffTarget,
                                               const std::string &ArchFlags,
                                               const FuncResult &Expected,
                                               bool LlvmRoute) {
  const RoundTripTC &TC = Run.TC;
  const std::string Route = LlvmRoute ? "LLVM-C" : "HighC";
  const std::string Tag = LlvmRoute ? "_llvmc" : "_highc";
  const char *Raw =
      neverd_decompile_all(Sess, ObjPath.c_str(),
                           /*UseLlvmRoute=*/LlvmRoute ? 1 : 0, TC.NoOpt ? 1 : 0,
                           /*MaxFunctions=*/0);
  std::string Source = Raw ? Raw : "";
  neverd_free_string(Raw);
  if (Source.empty()) {
    const char *Err = neverd_last_error(Sess);
    const std::string Diagnostic = Err ? Err : "unknown";
    neverd_free_string(Err);
    FAIL() << Route << " decompile failed: " << Diagnostic
           << "\n  Test: " << TC.Name;
  }
  const auto CPath = (Work / (TC.Name + Tag + ".c")).string();
  const auto SourceObj = (Work / (TC.Name + Tag + ".o")).string();
  {
    std::ofstream F(CPath);
    F << Source;
    F.close();
    ASSERT_TRUE(static_cast<bool>(F)) << "could not write " << CPath;
  }
  // The output's build contract: plain pointer casts at any address.
  const std::string CompileCmd =
      "clang -target " + EffTarget + " -nostdlib -c -O2 -w" +
      " -ffunction-sections" +
      " -fno-strict-aliasing -fno-stack-protector -fno-exceptions"
      " -fno-unwind-tables -fno-asynchronous-unwind-tables" +
      ArchFlags + " -o " + neverd::test::shellQuote(SourceObj) + " " +
      neverd::test::shellQuote(CPath);
  const auto CR = runCmd(CompileCmd);
  ASSERT_TRUE(CR.ok()) << Route << " compilation failed: " << CR.Err
                       << "\n  Test: " << TC.Name << "\n"
                       << Source;
  // A library routine the C calls (a rounding instruction printed as
  // nearbyint) has no code to link in this freestanding image, and
  // emulation starts at the first code of the section.
  const ObjectLinkage Linkage = objectLinkage(SourceObj);
  if (!Linkage.Externals.empty())
    GTEST_SKIP() << Route << " output calls " << Linkage.Externals.front()
                 << ", which the test does not link\n  Test: " << TC.Name;
  // Each function has its own section; the link puts the tested one
  // first, where emulation starts.
  const std::string Entry = objectLinkage(ObjPath).Entry;
  if (Entry.empty() || !Linkage.Functions.count(Entry))
    GTEST_SKIP() << Route << " output does not define " << Entry
                 << "\n  Test: " << TC.Name;
  LinkFirst = Entry;
  if (MemHelperObj.empty() && objReferencesMemBuiltins(SourceObj))
    MemHelperObj =
        compileMemHelper(EffTarget, Run.IsARM32, TC.ClangTargetOverride);
  if (ConversionHelperObj.empty() &&
      objReferences(SourceObj, isLinkedConversionName))
    ConversionHelperObj =
        compileConversionHelper(EffTarget, Run.IsARM32, TC.ClangTargetOverride);
  auto Buffer = llvm::MemoryBuffer::getFile(SourceObj);
  ASSERT_TRUE(static_cast<bool>(Buffer)) << "could not read " << SourceObj;
  auto Recompiled = extractSectionsWithLink(
      reinterpret_cast<const unsigned char *>((*Buffer)->getBufferStart()),
      (*Buffer)->getBufferSize(), TC.Name + Tag);
  if (Recompiled.State == LinkState::Unavailable)
    GTEST_SKIP() << Route << " link unavailable: " << Recompiled.diagnostic()
                 << "\n  Test: " << TC.Name;
  ASSERT_EQ(Recompiled.State, LinkState::Ready)
      << Route << " object preparation failed: " << Recompiled.diagnostic()
      << "\n  Test: " << TC.Name << "\n"
      << Source;
  auto Sections = std::move(Recompiled.Sections);
  packSections(Sections);
  Run.compare(Expected, Sections.Text, Route, Source);
}

SemanticRoundTripFixture::FuncResult
SemanticRoundTripFixture::FunctionRun::execute(
    const std::vector<uint8_t> &Code, std::optional<uint64_t> Watch) const {
  const auto &Args = TC.Args;
  FuncResult R;
  uc_engine *UC = nullptr;
  uc_err Err = uc_open(Arch, Mode, &UC);
  if (Err != UC_ERR_OK) {
    R.Error = std::string("uc_open: ") + uc_strerror(Err);
    return R;
  }

  // Select a non-default CPU model (e.g. MAX for crypto) before any other
  // call.  uc_ctl_set_cpu_model must run immediately after uc_open.
  const std::unique_ptr<uc_engine, decltype(&uc_close)> Engine(UC, uc_close);
  auto Failed = [&](uc_err Status, const char *Operation) {
    if (Status == UC_ERR_OK)
      return false;
    R.Error = std::string(Operation) + ": " + uc_strerror(Status);
    return true;
  };
  if (TC.UcCpuModel >= 0 &&
      Failed(uc_ctl_set_cpu_model(UC, TC.UcCpuModel), "uc_ctl_set_cpu_model"))
    return R;
  // A process starts with the x87 control word the System V psABI gives
  // it, 0x037F: every exception masked, round to nearest, 64-bit
  // precision.  Unicorn resets the word to zero, which code that saves it
  // with fnstcw and restores it with fldcw turns into 24-bit precision.
  if (Arch == UC_ARCH_X86) {
    uint64_t ControlWord = 0x037F;
    if (Failed(uc_reg_write(UC, UC_X86_REG_FPCW, &ControlWord), "write FPCW"))
      return R;
  }

  // The function returns to (and emulation stops at) the address just past
  // the code image.  ARM `bx`/`pop {pc}` treats the low bit of a loaded PC as
  // a Thumb-mode select, so an ODD landing address (e.g. when packed .rodata
  // makes the image an odd length) silently switches to Thumb at addr&~1 —
  // the PC then never equals the `until` value and runs into unmapped memory.
  // Align the landing address up to 4 bytes so it stays ARM-mode and matches.
  uint64_t RetLanding = (Code.size() + 3) & ~3ULL;
  uint64_t CodeMapSize = (RetLanding + 0x1000) & ~0xFFFULL;
  if (CodeMapSize < 0x10000)
    CodeMapSize = 0x10000;
  if (Failed(uc_mem_map(UC, CODE_BASE, CodeMapSize, UC_PROT_ALL), "map code") ||
      Failed(uc_mem_map(UC, STACK_BASE, STACK_SIZE, UC_PROT_ALL),
             "map stack") ||
      Failed(uc_mem_map(UC, DATA_BASE, DATA_SIZE, UC_PROT_ALL), "map data"))
    return R;
  if ((IsARM32 || Arch == UC_ARCH_ARM64) &&
      (Failed(uc_mem_map(UC, 0xFFFF0000ULL, 0x10000, UC_PROT_ALL),
              "map high RAM") ||
       Failed(uc_mem_map(UC, 0, 0x10000, UC_PROT_ALL), "map low RAM")))
    return R;
  if (Failed(uc_mem_write(UC, CODE_BASE, Code.data(), Code.size()),
             "write code"))
    return R;
  for (const auto &Out : TC.Outputs)
    if (Failed(uc_mem_write(UC, Args[Out.Argument] + Out.Offset,
                            Out.Initial.data(), Out.Initial.size()),
               "seed output"))
      return R;

  uint64_t SP = STACK_BASE + STACK_SIZE - 0x100;

  if (IsARM32) {
    uint32_t CPACR = 0x00F00000;
    uint32_t FPEXC = 0x40000000;
    uint32_t LR = CODE_BASE + RetLanding;
    if (Failed(uc_reg_write(UC, UC_ARM_REG_C1_C0_2, &CPACR), "write CPACR") ||
        Failed(uc_reg_write(UC, UC_ARM_REG_FPEXC, &FPEXC), "write FPEXC") ||
        Failed(uc_reg_write(UC, UC_ARM_REG_LR, &LR), "write LR"))
      return R;
  }

  if (Arch == UC_ARCH_ARM64) {
    uint64_t FPCR = TC.InitialAArch64FPCR;
    uint64_t LR = CODE_BASE + RetLanding;
    if (Failed(uc_reg_write(UC, UC_ARM64_REG_FPCR, &FPCR), "write FPCR") ||
        Failed(uc_reg_write(UC, UC_ARM64_REG_X30, &LR), "write LR"))
      return R;
  }

  if (Arch == UC_ARCH_X86 && Mode == UC_MODE_64) {
    uint64_t RetAddr = CODE_BASE + RetLanding;
    SP -= 8;
    if (Failed(uc_mem_write(UC, SP, &RetAddr, 8), "write return address"))
      return R;
  }

  // i386 cdecl: the caller pushes args right-to-left then the return address,
  // so the callee reads arg i at [esp + 4 + 4*i].  esp+4 is kept 16-byte
  // aligned (the post-call invariant clang's SSE spill code assumes).
  if (Arch == UC_ARCH_X86 && Mode == UC_MODE_32) {
    uint64_t Base = (SP & ~0xFULL) - 4;
    uint32_t Ret32 = static_cast<uint32_t>(CODE_BASE + RetLanding);
    if (Failed(uc_mem_write(UC, Base, &Ret32, 4), "write return address"))
      return R;
    for (size_t I = 0; I < Args.size(); ++I) {
      uint32_t V = static_cast<uint32_t>(Args[I]);
      if (Failed(uc_mem_write(UC, Base + 4 + 4 * I, &V, 4), "write argument"))
        return R;
    }
    SP = Base;
  }

  if (Failed(uc_reg_write(UC, SPReg, &SP), "write SP"))
    return R;
  for (size_t I = 0; I < Args.size() && I < ParamRegs.size(); ++I) {
    uint64_t V = Args[I];
    if (Failed(uc_reg_write(UC, ParamRegs[I], &V), "write argument"))
      return R;
  }

  // Diagnostic replays only. A bounded Unicorn hook matches the start of
  // a store, so check the whole committed span here, including wide stores.
  struct Trace {
    uint64_t Address;
    std::optional<uint64_t> Instruction, Writer;
  } Writes{Watch.value_or(0), {}, {}};
  if (Watch) {
    auto Instruction = +[](uc_engine *, uint64_t PC, uint32_t, void *Data) {
      static_cast<Trace *>(Data)->Instruction = PC;
    };
    auto Store = +[](uc_engine *, uc_mem_type, uint64_t Address, int Size,
                     int64_t, void *Data) {
      auto &T = *static_cast<Trace *>(Data);
      if (Size > 0 && Address <= T.Address &&
          T.Address - Address < static_cast<uint64_t>(Size))
        T.Writer = T.Instruction;
    };
    uc_hook CodeHook, WriteHook;
    if (Failed(uc_hook_add(UC, &CodeHook, UC_HOOK_CODE,
                           reinterpret_cast<void *>(Instruction), &Writes, 1,
                           0),
               "observe instructions") ||
        Failed(uc_hook_add(UC, &WriteHook, UC_HOOK_MEM_WRITE_AFTER,
                           reinterpret_cast<void *>(Store), &Writes, 1, 0),
               "observe committed stores"))
      return R;
  }

  const uint64_t EndAddr = CODE_BASE + RetLanding;
  Err = uc_emu_start(UC, CODE_BASE, EndAddr, TC.TimeoutMicroseconds,
                     kInstructionBudget);
  // A timeout or HLT can return UC_ERR_OK with a plausible return register.
  const int PCReg = Arch == UC_ARCH_X86
                        ? (Mode == UC_MODE_64 ? UC_X86_REG_RIP : UC_X86_REG_EIP)
                        : (IsARM32 ? int(UC_ARM_REG_PC) : int(UC_ARM64_REG_PC));
  size_t TimedOut = 0;
  uint64_t PC = 0;
  const uc_err ReadPC = uc_reg_read(UC, PCReg, &PC);
  if (Err == UC_ERR_OK &&
      (Failed(uc_query(UC, UC_QUERY_TIMEOUT, &TimedOut), "query timeout") ||
       Failed(ReadPC, "read PC")))
    return R;
  if (Err != UC_ERR_OK || TimedOut || PC != EndAddr) {
    std::ostringstream OS;
    OS << "uc_emu_start: "
       << (Err != UC_ERR_OK ? uc_strerror(Err)
           : TimedOut       ? "timed out"
                            : "stopped before return");
    if (ReadPC == UC_ERR_OK)
      OS << " (pc=0x" << std::hex << PC << " off=0x"
         << (PC >= CODE_BASE ? PC - CODE_BASE : PC) << " expected=0x" << EndAddr
         << ")";
    R.Error = OS.str();
    return R;
  }
  if (Failed(uc_reg_read(UC, RetReg, &R.RetVal), "read return register"))
    return R;
  for (const auto &Out : TC.Outputs) {
    auto &Bytes = R.Outputs.emplace_back(Out.Initial.size());
    if (Failed(uc_mem_read(UC, Args[Out.Argument] + Out.Offset, Bytes.data(),
                           Bytes.size()),
               "read output"))
      return R;
  }
  R.LastWriter = Writes.Writer;
  R.OK = true;
  return R;
}

void SemanticRoundTripFixture::FunctionRun::compare(
    const FuncResult &Expected, const std::vector<uint8_t> &Code,
    const std::string &Route, const std::string &Source) const {
  const auto Actual = execute(Code);
  ASSERT_TRUE(Actual.OK) << Route << " emulation failed: " << Actual.Error
                         << "\n  Test: " << TC.Name << "\n"
                         << Source;
  EXPECT_EQ(Expected.RetVal, Actual.RetVal)
      << "Return value mismatch after " << (Source.empty() ? "" : Route + " ")
      << "roundtrip\n  Test: " << TC.Name << "\n  Original: 0x" << std::hex
      << Expected.RetVal << "\n  " << Route << ": 0x" << Actual.RetVal
      << std::dec << "\n"
      << Source;

  for (size_t I = 0; I < TC.Outputs.size(); ++I) {
    const auto &A = Expected.Outputs[I], &B = Actual.Outputs[I];
    const auto [Left, Right] = std::mismatch(A.begin(), A.end(), B.begin());
    if (Left == A.end())
      continue;
    const auto &Out = TC.Outputs[I];
    const uint64_t Offset = Out.Offset + (Left - A.begin());
    const uint64_t Address = TC.Args[Out.Argument] + Offset;
    auto Writer = [&](const std::vector<uint8_t> &Image,
                      const FuncResult &First) -> std::string {
      const auto Replay = execute(Image, Address);
      if (!Replay.OK)
        return "replay failed: " + Replay.Error;
      if (Replay.RetVal != First.RetVal || Replay.Outputs != First.Outputs)
        return "replay diverged";
      if (!Replay.LastWriter)
        return "no store observed";
      std::ostringstream OS;
      OS << "pc=0x" << std::hex << *Replay.LastWriter;
      return OS.str();
    };
    ADD_FAILURE() << Route << " output mismatch at arg[" << Out.Argument
                  << "]+0x" << std::hex << Offset << " (test " << TC.Name << ")"
                  << "\n  Original: 0x" << unsigned(*Left)
                  << ", last writer: " << Writer(Original, Expected) << "\n  "
                  << Route << ": 0x" << unsigned(*Right)
                  << ", last writer: " << Writer(Code, Actual) << "\n"
                  << Source;
    return;
  }
}

void SemanticRoundTripFixture::captureSections(
    const llvm::object::ObjectFile &Obj, SectionData &SD, uint64_t AddrBias) {
  for (const auto &Sec : Obj.sections()) {
    auto NameOrErr = Sec.getName();
    if (!NameOrErr)
      continue;
    llvm::StringRef Name = *NameOrErr;
    if (neverd::section_names::isTextSectionName(Name)) {
      auto C = Sec.getContents();
      if (!C || C->empty())
        continue;
      if (Name == neverd::section_names::elf::Text)
        SD.Text = {C->begin(), C->end()};
      else
        SD.HasSplitText = true;
      continue;
    }
    bool IsData = neverd::section_names::isElfImageDataSectionName(Name);
    if (!IsData)
      continue;
    DataSeg Seg;
    Seg.Addr = Sec.getAddress() - AddrBias;
    if (Sec.isBSS()) {
      Seg.ZeroFill = Sec.getSize();
    } else if (auto C = Sec.getContents()) {
      Seg.Bytes = {C->begin(), C->end()};
    }
    if (!Seg.Bytes.empty() || Seg.ZeroFill)
      SD.Data.push_back(std::move(Seg));
  }
}

void SemanticRoundTripFixture::packSections(SectionData &SD) {
  if (SD.Data.empty())
    return;
  uint64_t Span = SD.Text.size();
  for (const auto &D : SD.Data) {
    uint64_t End = D.Addr + std::max<uint64_t>(D.Bytes.size(), D.ZeroFill);
    if (End > Span)
      Span = End;
  }
  std::vector<uint8_t> Buf(Span, 0);
  if (!SD.Text.empty())
    std::memcpy(Buf.data(), SD.Text.data(), SD.Text.size());
  for (const auto &D : SD.Data)
    if (!D.Bytes.empty() && D.Addr + D.Bytes.size() <= Span)
      std::memcpy(Buf.data() + D.Addr, D.Bytes.data(), D.Bytes.size());
  SD.Text = std::move(Buf);
  SD.Data.clear();
}

bool SemanticRoundTripFixture::objectNeedsLink(
    const llvm::object::ObjectFile &Obj) {
  for (const auto &Sec : Obj.sections()) {
    auto NameOrErr = Sec.getName();
    if (!NameOrErr)
      continue;
    if (NameOrErr->starts_with(".rel"))
      return true;
  }
  return false;
}

bool SemanticRoundTripFixture::objReferencesMemBuiltins(
    const std::string &Path) {
  return objReferences(Path, [](llvm::StringRef N) {
    return neverd::libc::isMemCopyName(N) || neverd::libc::isMemSetName(N);
  });
}

bool SemanticRoundTripFixture::objReferences(const std::string &Path,
                                             bool (*Wanted)(llvm::StringRef)) {
  auto BufOrErr = llvm::MemoryBuffer::getFile(Path);
  if (!BufOrErr)
    return false;
  auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(
      (*BufOrErr)->getMemBufferRef());
  if (!ObjOrErr)
    return false;
  for (const auto &Sym : (*ObjOrErr)->symbols()) {
    auto FlagsOrErr = Sym.getFlags();
    if (!FlagsOrErr)
      continue;
    if (!(*FlagsOrErr & llvm::object::SymbolRef::SF_Undefined))
      continue;
    auto NameOrErr = Sym.getName();
    if (!NameOrErr)
      continue;
    if (Wanted(*NameOrErr))
      return true;
  }
  return false;
}

bool SemanticRoundTripFixture::isLinkedConversionName(llvm::StringRef N) {
  return N == "__aeabi_d2lz" || N == "__aeabi_d2ulz" || N == "__aeabi_f2lz" ||
         N == "__aeabi_f2ulz";
}

SemanticRoundTripFixture::ObjectLinkage
SemanticRoundTripFixture::objectLinkage(const std::string &Path) {
  ObjectLinkage Result;
  auto BufOrErr = llvm::MemoryBuffer::getFile(Path);
  if (!BufOrErr)
    return Result;
  auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(
      (*BufOrErr)->getMemBufferRef());
  if (!ObjOrErr)
    return Result;
  std::optional<llvm::object::SectionRef> FirstText;
  for (const auto &Section : (*ObjOrErr)->sections())
    if (Section.isText() && Section.getSize()) {
      FirstText = Section;
      break;
    }
  for (const auto &Sym : (*ObjOrErr)->symbols()) {
    auto FlagsOrErr = Sym.getFlags();
    auto NameOrErr = Sym.getName();
    if (!FlagsOrErr || !NameOrErr || NameOrErr->empty())
      continue;
    const llvm::StringRef N = *NameOrErr;
    if (*FlagsOrErr & llvm::object::SymbolRef::SF_Undefined) {
      // The linker defines the GOT position-independent i386 code names.
      if (!neverd::libc::isMemCopyName(N) && !neverd::libc::isMemSetName(N) &&
          !isLinkedConversionName(N) && N != "_GLOBAL_OFFSET_TABLE_")
        Result.Externals.push_back(N.str());
      continue;
    }
    auto Type = Sym.getType();
    auto Value = Sym.getValue();
    auto Section = Sym.getSection();
    if (Type && *Type == llvm::object::SymbolRef::ST_Function)
      Result.Functions.insert(N.str());
    if (FirstText && Type && *Type == llvm::object::SymbolRef::ST_Function &&
        Value && *Value == 0 && Section &&
        *Section != (*ObjOrErr)->section_end() && **Section == *FirstText)
      Result.Entry = N.str();
  }
  return Result;
}

std::string SemanticRoundTripFixture::compileMemHelper(
    const std::string &EffTarget, bool IsARM32,
    const std::string &ClangTargetOverride) {
  return compileFreestandingHelper(
      "_memhelper",
      "void *memcpy(void *d,const void *s,unsigned long n){\n"
      "  unsigned char *a=(unsigned char*)d;\n"
      "  const unsigned char *b=(const unsigned char*)s;\n"
      "  for(unsigned long i=0;i<n;i++)a[i]=b[i];return d;}\n"
      "void *memmove(void *d,const void *s,unsigned long n){\n"
      "  unsigned char *a=(unsigned char*)d;\n"
      "  const unsigned char *b=(const unsigned char*)s;\n"
      "  if(a<b){for(unsigned long i=0;i<n;i++)a[i]=b[i];}\n"
      "  else{for(unsigned long i=n;i>0;i--)a[i-1]=b[i-1];}return d;}\n"
      "void *memset(void *d,int c,unsigned long n){\n"
      "  unsigned char *a=(unsigned char*)d;\n"
      "  for(unsigned long i=0;i<n;i++)a[i]=(unsigned char)c;return d;}\n",
      EffTarget, IsARM32, ClangTargetOverride);
}

std::string SemanticRoundTripFixture::compileConversionHelper(
    const std::string &EffTarget, bool IsARM32,
    const std::string &ClangTargetOverride) {
  return compileFreestandingHelper(
      "_conversionhelper",
      "typedef unsigned long long u64;\n"
      "static u64 nd_fix(u64 m,int shift){\n"
      "  while(shift>0){m<<=1;--shift;}\n"
      "  while(shift<0){m>>=1;++shift;}\n"
      "  return m;}\n"
      "static u64 nd_double(double x){union{double d;u64 u;}v;v.d=x;"
      "return v.u;}\n"
      "static unsigned nd_float(float x){union{float f;unsigned u;}v;v.f=x;"
      "return v.u;}\n"
      "long long __aeabi_d2lz(double x){\n"
      "  u64 b=nd_double(x);int e=(int)((b>>52)&0x7ff)-1023;\n"
      "  int neg=(int)(b>>63);\n"
      "  if(e<0)return 0;\n"
      "  if(e>=63)return neg?(long long)(1ULL<<63):(long long)~(1ULL<<63);\n"
      "  u64 r=nd_fix((b&0xfffffffffffffULL)|0x10000000000000ULL,e-52);\n"
      "  return neg?(long long)(0-r):(long long)r;}\n"
      "u64 __aeabi_d2ulz(double x){\n"
      "  u64 b=nd_double(x);int e=(int)((b>>52)&0x7ff)-1023;\n"
      "  if(e<0||(b>>63))return 0;\n"
      "  if(e>=64)return ~0ULL;\n"
      "  return nd_fix((b&0xfffffffffffffULL)|0x10000000000000ULL,e-52);}\n"
      "long long __aeabi_f2lz(float x){\n"
      "  unsigned b=nd_float(x);int e=(int)((b>>23)&0xff)-127;\n"
      "  int neg=(int)(b>>31);\n"
      "  if(e<0)return 0;\n"
      "  if(e>=63)return neg?(long long)(1ULL<<63):(long long)~(1ULL<<63);\n"
      "  u64 r=nd_fix((u64)((b&0x7fffff)|0x800000),e-23);\n"
      "  return neg?(long long)(0-r):(long long)r;}\n"
      "u64 __aeabi_f2ulz(float x){\n"
      "  unsigned b=nd_float(x);int e=(int)((b>>23)&0xff)-127;\n"
      "  if(e<0||(b>>31))return 0;\n"
      "  if(e>=64)return ~0ULL;\n"
      "  return nd_fix((u64)((b&0x7fffff)|0x800000),e-23);}\n",
      EffTarget, IsARM32, ClangTargetOverride);
}

std::string SemanticRoundTripFixture::compileFreestandingHelper(
    const char *Stem, const std::string &Source, const std::string &EffTarget,
    bool IsARM32, const std::string &ClangTargetOverride) {
  auto SrcPath = (Work / (std::string(Stem) + ".c")).string();
  auto ObjPath = (Work / (std::string(Stem) + ".o")).string();
  {
    std::ofstream F(SrcPath);
    F << Source;
  }
  std::string Cmd =
      "clang -target " + EffTarget +
      " -nostdlib -c -O0 -fno-builtin -fno-stack-protector -fno-exceptions"
      " -fno-unwind-tables -fno-asynchronous-unwind-tables";
  if (IsARM32 && ClangTargetOverride.empty())
    Cmd += " -mcpu=cortex-a15 -mfloat-abi=softfp";
  else if (llvm::StringRef(EffTarget).starts_with("i386-") &&
           ClangTargetOverride.empty())
    Cmd += " -march=pentium4";
  Cmd += " -o " + neverd::test::shellQuote(ObjPath) + " " +
         neverd::test::shellQuote(SrcPath);
  auto R = runCmd(Cmd);
  if (!R.ok() || !fs::exists(ObjPath))
    return "";
  return ObjPath;
}

SemanticRoundTripFixture::SectionData
SemanticRoundTripFixture::extractSectionsFromFile(const std::string &Path) {
  SectionData SD;
  auto BufOrErr = llvm::MemoryBuffer::getFile(Path);
  if (!BufOrErr)
    return SD;
  auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(
      (*BufOrErr)->getMemBufferRef());
  if (!ObjOrErr)
    return SD;
  captureSections(**ObjOrErr, SD, /*AddrBias=*/0);
  return SD;
}

SemanticRoundTripFixture::LinkOutcome
SemanticRoundTripFixture::linkAndExtract(const std::string &ObjPath,
                                         const std::string &Tag, uc_arch Arch,
                                         uc_mode Mode) {
  LinkOutcome Result;
  // Resolve lazily: some originals need no link while their recompiled
  // objects do. Cache per process, without launching a probe for each case.
  // A found tool's execution failure is never evidence that it is absent.
  static const auto Linker = []() -> llvm::ErrorOr<std::string> {
    const char *SearchPath = std::getenv("PATH");
    if (!SearchPath)
      return std::make_error_code(std::errc::no_such_file_or_directory);
    llvm::SmallVector<llvm::StringRef, 16> Paths;
    llvm::StringRef(SearchPath).split(Paths, llvm::sys::EnvPathSeparator);
    for (auto &Path : Paths)
      if (Path.empty())
        Path = ".";
    // Explicit paths avoid Windows' additional implicit executable search
    // locations and keep availability tied to the configured tool PATH.
    return llvm::sys::findProgramByName("ld.lld", Paths);
  }();
  if (!Linker) {
    Result.State = LinkState::Unavailable;
    Result.Error =
        "ld.lld executable unavailable: " + Linker.getError().message();
    return Result;
  }
  auto LinkedFile = (Work / (Tag + "_linked.elf")).string();

  std::string Emul;
  if (Arch == UC_ARCH_ARM)
    Emul = "armelf_linux_eabi";
  else if (Arch == UC_ARCH_ARM64)
    Emul = "aarch64linux";
  else if (Arch == UC_ARCH_X86 && Mode == UC_MODE_32)
    Emul = "elf_i386";
  else
    Emul = "elf_x86_64";

  char HexBuf[32];
  snprintf(HexBuf, sizeof(HexBuf), "0x%llx", (unsigned long long)CODE_BASE);
  // The main object is linked first so its function lands at CODE_BASE (the
  // emulation entry); the mem* helper, when present, follows and is reached
  // only via call.
  std::string LinkCmd = neverd::test::shellQuote(*Linker) + " -m " + Emul +
                        " --image-base=" + HexBuf + " -Ttext=" + HexBuf +
                        " --oformat=elf -nostdlib --no-dynamic-linker"
                        " --noinhibit-exec -o " +
                        neverd::test::shellQuote(LinkedFile) + " " +
                        neverd::test::shellQuote(ObjPath);
  if (!MemHelperObj.empty())
    LinkCmd += " " + neverd::test::shellQuote(MemHelperObj);
  if (!ConversionHelperObj.empty())
    LinkCmd += " " + neverd::test::shellQuote(ConversionHelperObj);
  if (!LinkFirst.empty()) {
    const auto Order = (Work / (Tag + "_order.txt")).string();
    std::ofstream(Order) << LinkFirst << "\n";
    LinkCmd += " --symbol-ordering-file=" + neverd::test::shellQuote(Order);
  }
  Result.Command = LinkCmd;
  // Preserve bounded recovery from temporary process disruption, but retain
  // the final command result rather than assuming any failure is transient.
  for (int Attempt = 0; Attempt < kLinkRetries; ++Attempt) {
    Result.Execution = runCmd(LinkCmd);
    if (Result.Execution->ok())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(30 * (Attempt + 1)));
  }
  if (!Result.Execution->ok()) {
    Result.Error =
        "linker failed after " + std::to_string(kLinkRetries) + " attempts";
    return Result;
  }

  auto LinkedBufOrErr = llvm::MemoryBuffer::getFile(LinkedFile);
  if (!LinkedBufOrErr) {
    Result.Error = "could not read linked image " + LinkedFile + ": " +
                   LinkedBufOrErr.getError().message();
    return Result;
  }
  auto LinkedObjOrErr = llvm::object::ObjectFile::createObjectFile(
      (*LinkedBufOrErr)->getMemBufferRef());
  if (!LinkedObjOrErr) {
    Result.Error = "could not parse linked image " + LinkedFile + ": " +
                   llvm::toString(LinkedObjOrErr.takeError());
    return Result;
  }

  captureSections(**LinkedObjOrErr, Result.Sections, /*AddrBias=*/CODE_BASE);
  if (Result.Sections.Text.empty()) {
    Result.Sections = {};
    Result.Error = "linked image has no executable text: " + LinkedFile;
    return Result;
  }
  Result.State = LinkState::Ready;
  return Result;
}

SemanticRoundTripFixture::LinkOutcome
SemanticRoundTripFixture::extractSectionsWithLink(const unsigned char *Data,
                                                  size_t Len,
                                                  const std::string &Name) {
  LinkOutcome Result;
  auto Buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(Data), Len), "", false);
  auto ObjOrErr =
      llvm::object::ObjectFile::createObjectFile(Buffer->getMemBufferRef());
  if (!ObjOrErr) {
    Result.Error = "could not parse recompiled object: " +
                   llvm::toString(ObjOrErr.takeError());
    return Result;
  }
  SectionData PlainSD;
  captureSections(**ObjOrErr, PlainSD, /*AddrBias=*/0);
  if (!PlainSD.hasText()) {
    Result.Error = "recompiled object has no executable text";
    return Result;
  }

  uc_arch Arch = UC_ARCH_X86;
  uc_mode Mode = UC_MODE_64;
  auto ObjArch = (*ObjOrErr)->getArch();
  if (ObjArch == llvm::Triple::arm || ObjArch == llvm::Triple::armeb)
    Arch = UC_ARCH_ARM;
  else if (ObjArch == llvm::Triple::aarch64)
    Arch = UC_ARCH_ARM64;
  else if (ObjArch == llvm::Triple::x86)
    Mode = UC_MODE_32;

  if (PlainSD.requiresLink() || objectNeedsLink(**ObjOrErr)) {
    // Split `.text.*` is a required-link input even without data or explicit
    // relocations: only the linker owns its placement relative to the entry
    // image.  A successful link that still exposes no executable text is an
    // invalid roundtrip result, not a reason to skip execution.
    auto ObjFile = (Work / (Name + "_recomp.o")).string();
    {
      std::ofstream F(ObjFile, std::ios::binary);
      F.write(reinterpret_cast<const char *>(Data), Len);
      F.close();
      if (!F) {
        Result.Error = "could not write recompiled object: " + ObjFile;
        return Result;
      }
    }
    return linkAndExtract(ObjFile, Name + "_recomp", Arch, Mode);
  }
  Result.State = LinkState::Ready;
  Result.Sections = std::move(PlainSD);
  return Result;
}

void SemanticRoundTripFixture::roundTripImpl(
    const RoundTripTC &TC, const char *Triple, const char *ClangTarget,
    uc_arch UcArch, uc_mode UcMode, int SPReg, std::vector<int> ParamRegs,
    int RetReg, bool IsARM32) {
  ASSERT_NE(TC.TimeoutMicroseconds, 0u) << TC.Name << ": unbounded emulation";
  // A range must have one unambiguous seed and a real ABI argument.
  const bool CDecl = UcArch == UC_ARCH_X86 && UcMode == UC_MODE_32;
  for (size_t I = 0; I < TC.Outputs.size(); ++I) {
    const auto &Out = TC.Outputs[I];
    ASSERT_TRUE(Out.Argument < TC.Args.size() &&
                (CDecl || Out.Argument < ParamRegs.size()))
        << TC.Name << ": missing output argument " << Out.Argument;
    const uint64_t Base = TC.Args[Out.Argument];
    const uint64_t End = DATA_BASE + DATA_SIZE;
    ASSERT_TRUE(Base >= DATA_BASE && Base < End && Out.Offset < End - Base &&
                !Out.Initial.empty() &&
                Out.Initial.size() <= End - Base - Out.Offset)
        << TC.Name << ": output " << I << " outside guest data or empty";
    const uint64_t Begin = Base + Out.Offset;
    for (size_t J = 0; J < I; ++J) {
      const auto &Other = TC.Outputs[J];
      const uint64_t Start = TC.Args[Other.Argument] + Other.Offset;
      ASSERT_TRUE(Begin + Out.Initial.size() <= Start ||
                  Start + Other.Initial.size() <= Begin)
          << TC.Name << ": overlapping output ranges " << J << " and " << I;
    }
  }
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
  const FunctionRun Run{
      TC, OrigSections.Text, UcArch, UcMode, ParamRegs, SPReg, RetReg, IsARM32};
  const auto OrigState = Run.execute(OrigSections.Text);
  ASSERT_TRUE(OrigState.OK) << "Original emulation failed: " << OrigState.Error
                            << "\n  Test: " << TC.Name;

  // ---- Step 5 (NEVERD_SEMANTIC_HIGHC / _LLVMC): decompile to C, build it
  // The same comparison then checks the decompiled C by execution: the
  // module is compiled for the original target, linked and run.
  if (TC.SourceRoute) {
    sourceRoundTrip(Run, ObjPath, EffTarget, ArchFlags, OrigState,
                    *TC.SourceRoute);
    return;
  }
  for (const auto &[Variable, LlvmRoute] :
       {std::pair{"NEVERD_SEMANTIC_HIGHC", false},
        std::pair{"NEVERD_SEMANTIC_LLVMC", true}})
    if (const char *Value = std::getenv(Variable); Value && *Value) {
      sourceRoundTrip(Run, ObjPath, EffTarget, ArchFlags, OrigState, LlvmRoute);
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

  // ---- Steps 7–8: Run with the same ABI and compare observable results. ----
  Run.compare(OrigState, RecompSections.Text, "Recompiled");
}
