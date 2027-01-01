//===- WindowsSourceLane.h - Exported C as Windows programs -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// What the suites share that build a program for Windows with clang
// and lld-link, build it again from the C NeverD prints for it and run both
// under Wine: the tools, the scratch files, and the headers and import
// libraries that stand for an SDK.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_EH_WINDOWSSOURCELANE_H
#define NEVERD_UNITTESTS_LIFT_EH_WINDOWSSOURCELANE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace neverd::windows_source {

/// A scratch directory removed with its files.
struct Scratch {
  llvm::SmallString<128> Path;
  explicit Scratch(llvm::StringRef Prefix) {
    if (llvm::sys::fs::createUniqueDirectory(Prefix, Path))
      Path.clear();
  }
  Scratch(const Scratch &) = delete;
  Scratch &operator=(const Scratch &) = delete;
  ~Scratch() {
    if (!Path.empty())
      (void)llvm::sys::fs::remove_directories(Path);
  }
  std::string file(llvm::StringRef Name) const {
    llvm::SmallString<128> File(Path);
    llvm::sys::path::append(File, Name);
    return File.str().str();
  }
};

inline bool writeFile(const std::string &Path, llvm::StringRef Text) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC)
    return false;
  OS << Text;
  return true;
}

/// Runs \p Program with \p Args; its exit status, with what it printed in
/// \p Output.  Its standard error goes to \p Errors, or to \p Output as well.
inline int run(llvm::StringRef Program, const std::vector<std::string> &Args,
               const Scratch &Dir, std::string &Output,
               std::string *Errors = nullptr) {
  const std::string Captured = Dir.file("output.txt");
  const std::string Reported = Errors ? Dir.file("errors.txt") : Captured;
  (void)llvm::sys::fs::remove(Captured);
  (void)llvm::sys::fs::remove(Reported);
  std::vector<llvm::StringRef> Argv{Program};
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Reported)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Argv, std::nullopt,
                                               Redirects, 240, 0, &Error);
  const auto Take = [](const std::string &Path) {
    const auto Buffer = llvm::MemoryBuffer::getFile(Path);
    return Buffer ? (*Buffer)->getBuffer().str() : std::string();
  };
  Output = Take(Captured);
  if (Errors)
    *Errors = Error + Take(Reported);
  else
    Output = Error + Output;
  return Status;
}

/// A Windows program writes its stdout in text mode: lines end in CR LF.
inline std::string withoutCarriageReturns(const std::string &Printed) {
  std::string Lines;
  for (size_t I = 0; I < Printed.size(); ++I)
    if (Printed[I] != '\r' || I + 1 == Printed.size() || Printed[I + 1] != '\n')
      Lines += Printed[I];
  return Lines;
}

/// The processor a program of the lane is built for.
enum class Machine { X64, X86, Arm64, Arm };

/// What clang takes to compile for \p For. MSVC's 32-bit `long double` is a
/// double, but the C printed for x87 code means the type of its registers.
inline std::vector<std::string> targetArguments(Machine For) {
  if (For == Machine::X64)
    return {"--target=x86_64-pc-windows-msvc"};
  if (For == Machine::Arm64)
    return {"--target=aarch64-pc-windows-msvc"};
  if (For == Machine::Arm)
    return {"--target=thumbv7-pc-windows-msvc"};
  return {"--target=i686-pc-windows-msvc", "-mlong-double-80"};
}

/// The tools the lane builds and runs with.
struct Lane {
  std::string Clang, Link, Env, Wine;
};

/// Find clang and lld-link for a cross-build.
inline std::optional<Lane> findBuildTools(std::string Clang,
                                          std::string &Missing) {
  Lane Tools;
  Tools.Clang = std::move(Clang);
  if (Tools.Clang.empty() || !llvm::sys::fs::can_execute(Tools.Clang)) {
    Missing = "no host clang";
    return std::nullopt;
  }
  llvm::SmallString<256> Real;
  if (llvm::sys::fs::real_path(Tools.Clang, Real))
    Real = Tools.Clang;
  const llvm::StringRef Beside = llvm::sys::path::parent_path(Real);
  if (auto Link = llvm::sys::findProgramByName("lld-link", {Beside}))
    Tools.Link = *Link;
  else if (auto OnPath = llvm::sys::findProgramByName("lld-link"))
    Tools.Link = *OnPath;
  if (Tools.Link.empty()) {
    Missing = "no lld-link";
    return std::nullopt;
  }
  return Tools;
}

inline std::optional<Lane> findLane(std::string Clang, std::string &Missing) {
  auto Tools = findBuildTools(std::move(Clang), Missing);
  if (!Tools)
    return std::nullopt;
  auto Env = llvm::sys::findProgramByName("env");
  auto Wine = llvm::sys::findProgramByName("wine64");
  if (!Wine)
    Wine = llvm::sys::findProgramByName("wine");
  if (!Env || !Wine) {
    Missing = !Wine ? "no Wine" : "no env";
    return std::nullopt;
  }
  Tools->Env = *Env;
  Tools->Wine = *Wine;
  return Tools;
}

enum class WineVCRuntime { Builtin, Native };

/// Runs \p Image under Wine, by default with its own C++ runtime. A program
/// that crashes ends at once rather than wait in winedbg.  \p Printed is what
/// the program wrote to its standard output, and only that: the first program
/// of a session starts Wine's services, which inherit its standard error and
/// report their own faults there.  \p Errors is what stands there.
inline int runUnderWine(const Lane &Tools, const std::string &Image,
                        const Scratch &Dir, std::string &Printed,
                        std::string &Errors,
                        WineVCRuntime Runtime = WineVCRuntime::Builtin) {
  const char *Overrides =
      Runtime == WineVCRuntime::Native
          ? "WINEDLLOVERRIDES=winedbg.exe=d;vcruntime140=n;msvcp140=b"
          : "WINEDLLOVERRIDES=winedbg.exe=d;vcruntime140,msvcp140=b";
  const int Status =
      run(Tools.Env, {"WINEDEBUG=-all", Overrides, Tools.Wine, Image}, Dir,
          Printed, &Errors);
  Printed = withoutCarriageReturns(Printed);
  return Status;
}

/// One import library of the lane: its file name and its module definition.
struct ImportLibrary {
  const char *Name;
  const char *Definition;
};

/// Builds \p Imports in \p Dir and appends their paths to \p Libraries; what
/// the tool printed about the first that fails, or nothing.
inline std::string makeImportLibraries(const Lane &Tools, const Scratch &Dir,
                                       llvm::ArrayRef<ImportLibrary> Imports,
                                       std::vector<std::string> &Libraries,
                                       Machine For = Machine::X64) {
  for (const ImportLibrary &Import : Imports) {
    const std::string Library = Dir.file(Import.Name);
    const std::string Definition = Library + ".def";
    if (!writeFile(Definition, Import.Definition))
      return "cannot write " + Definition;
    std::string Output;
    if (run(Tools.Link,
            {"/lib", "/def:" + Definition,
             For == Machine::X64     ? "/machine:x64"
             : For == Machine::Arm64 ? "/machine:arm64"
             : For == Machine::Arm   ? "/machine:arm"
                                     : "/machine:x86",
             "/out:" + Library},
            Dir, Output))
      return "cannot build " + Library + ": " + Output;
    Libraries.push_back(Library);
  }
  return {};
}

/// The headers translated C includes, declaring what it uses of them.
inline constexpr const char *Headers[][2] = {
    {"stdio.h", "int printf(const char *, ...);\nint puts(const char *);\n"},
    {"stdlib.h", "void abort(void);\nvoid exit(int);\n"
                 "void *malloc(__SIZE_TYPE__);\nvoid free(void *);\n"},
    {"string.h", "void *memcpy(void *, const void *, __SIZE_TYPE__);\n"
                 "void *memset(void *, int, __SIZE_TYPE__);\n"},
    // What clang's mm_malloc.h, which its x86 intrinsic headers include,
    // calls on Windows.
    {"malloc.h", "void *_aligned_malloc(__SIZE_TYPE__, __SIZE_TYPE__);\n"
                 "void _aligned_free(void *);\n"},
    // The jmp_buf clang's intrin.h declares _setjmp with.
    {"setjmp.h", "typedef struct { unsigned long long Part[2]; } "
                 "neverd_jmp_buf_part;\n"
                 "typedef neverd_jmp_buf_part jmp_buf[16];\n"},
    {"excpt.h", "struct _EXCEPTION_RECORD;\nstruct _CONTEXT;\n"
                "struct _DISPATCHER_CONTEXT;\n"
                "typedef enum _EXCEPTION_DISPOSITION {\n"
                "  ExceptionContinueExecution, ExceptionContinueSearch,\n"
                "  ExceptionNestedException, ExceptionCollidedUnwind\n"
                "} EXCEPTION_DISPOSITION;\n"
                "#define EXCEPTION_EXECUTE_HANDLER 1\n"
                "#define EXCEPTION_CONTINUE_SEARCH 0\n"
                "#define EXCEPTION_CONTINUE_EXECUTION (-1)\n"
                "#define GetExceptionCode _exception_code\n"
                "#define GetExceptionInformation() "
                "((struct _EXCEPTION_POINTERS *)_exception_info())\n"
                "#define AbnormalTermination _abnormal_termination\n"},
};

/// Writes Headers to the new directory \p Include.
inline bool writeHeaders(const std::string &Include) {
  if (llvm::sys::fs::create_directories(Include))
    return false;
  for (const auto &[Name, Text] : Headers)
    if (!writeFile(Include + "/" + Name, Text))
      return false;
  return true;
}

} // namespace neverd::windows_source

#endif // NEVERD_UNITTESTS_LIFT_EH_WINDOWSSOURCELANE_H
