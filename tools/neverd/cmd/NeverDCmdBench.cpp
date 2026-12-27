//===- NeverDCmdBench.cpp - Benchmark harness for NeverD pipeline ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Runs the NeverD pipeline on a binary and emits JSON benchmark data
/// (functions, imports, strings, lift results, timings).
///
/// All analysis is performed through the NeverD C API (libneverd).
///
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "neverd/sdk/Limits.h"
#include "neverd/support/FilePath.h"

#include "llvm/Support/Format.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <climits>
#include <filesystem>
#include <memory>
#include <string>

#ifndef _WIN32
#include <sys/resource.h>
#endif

using namespace llvm;
namespace neverd::cli {
namespace {
#ifdef __APPLE__
double getRSSMB() {
  rusage RU{};
  if (getrusage(RUSAGE_SELF, &RU) != 0)
    return 0.0;
  return static_cast<double>(RU.ru_maxrss) / (1024.0 * 1024.0);
}
#else
double getRSSMB() {
#ifndef _WIN32
  rusage RU{};
  if (getrusage(RUSAGE_SELF, &RU) != 0)
    return 0.0;
  return static_cast<double>(RU.ru_maxrss) / 1024.0;
#else
  return 0.0;
#endif
}
#endif

} // namespace

int runBench() {
  if (MaxFunc > INT_MAX) {
    WithColor::error() << "--max-func exceeds the supported range\n";
    return 1;
  }
  auto Sess = neverd_session_create();
  if (!Sess) {
    WithColor::error() << "cannot create benchmark session\n";
    return 1;
  }
  SessionGuard Guard(Sess);
  auto T0 = std::chrono::steady_clock::now();
  if (!neverd_session_load(Sess, InputFile.c_str())) {
    WithColor::error() << "load failed: " << takeLastError(Sess) << '\n';
    return 1;
  }
  const auto LoadMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - T0)
                          .count();
  const auto Input = pathFromUTF8(InputFile);
  const auto Dir =
      BenchOutDir.empty() ? Input.parent_path() : pathFromUTF8(BenchOutDir);
  if (!Dir.empty()) {
    std::error_code EC;
    std::filesystem::create_directories(Dir, EC);
    if (EC) {
      WithColor::error() << pathToUTF8(Dir) << ": " << EC.message() << '\n';
      return 1;
    }
  }
  const auto Base = pathToUTF8(Dir / Input.stem());
  const auto Name = pathToUTF8(Input.filename());
  using Owned = std::unique_ptr<const char, decltype(&neverd_free_string)>;
  if (!BenchQuiet) {
    Owned Arch(neverd_session_arch_name(Sess), neverd_free_string);
    Owned Format(neverd_session_format_name(Sess), neverd_free_string);
    outs() << "[" << Name << "] arch=" << Arch.get()
           << " format=" << Format.get() << " loading...\n";
  }

  // Linear decode is not available for mixed instruction modes. That should
  // not prevent a full pipeline measurement on the same input.
  Owned Decode(neverd_bench_decode(Sess), neverd_free_string);
  if (Decode) {
    if (!writeCommandOutput(Base + ".nd.decode.json", Decode.get()))
      return 1;
    if (!BenchQuiet)
      outs() << "  decode bench: " << Decode.get() << '\n';
  } else if (BenchDecodeOnly) {
    WithColor::error() << "decode failed: " << takeLastError(Sess) << '\n';
    return 1;
  } else {
    WithColor::warning() << "decode skipped: " << takeLastError(Sess) << '\n';
  }
  if (BenchDecodeOnly)
    return 0;

  const auto Save = [&](StringRef Suffix, const char *Text) {
    Owned Report(Text, neverd_free_string);
    if (!Report) {
      WithColor::error() << Suffix << ": " << takeLastError(Sess) << '\n';
      return false;
    }
    return writeCommandOutput((Base + Suffix).str(), Report.get());
  };
  if (!Save(".nd.bench.json", neverd_bench_run(Sess, InputFile.c_str(),
                                               static_cast<int>(MaxFunc))) ||
      !Save(".nd.imports.json", neverd_imports_json(Sess)) ||
      !Save(".nd.strings.json",
            neverd_strings_json(Sess, sdk::kDefaultStringMinLength)))
    return 1;

  if (!BenchQuiet)
    outs() << "[" << Name << "] load_ms=" << LoadMs
           << " rss=" << llvm::format("%.1f", getRSSMB()) << "MB\n"
           << "  bench data: " << Base << ".nd.bench.json\n";
  return 0;
}
} // namespace neverd::cli
