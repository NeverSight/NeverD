//===- neverd.cpp - NeverD decompiler driver ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Main driver for the neverd tool.  This translation unit is deliberately
/// thin: it parses the command line, loads the session, prints the banner, and
/// dispatches to a per-category run* handler.  The subcommands themselves live
/// in NeverDCmd*.cpp and the option table in NeverDCLIOptions.cpp, all behind
/// the shared NeverDCLI.h — see that header for the split rationale.
///
//===----------------------------------------------------------------------===//

#include "../../lib/sdk/capi/FastSessionLoad.h"
#include "../../lib/sdk/capi/StaticLibraryChoice.h"
#include "NeverDCLI.h"
#include "NeverDSignatureFetch.h"
#include "NeverDSymbolDownload.h"

#include "neverd/Common.h"
#include "neverd/loader/ARM/ARMModeCLIStrings.h"
#include "neverd/loader/Archive/MemberChoice.h"
#include "neverd/loader/COFF/HybridView.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/MachO/UniversalSliceLoad.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/ProjectWriteLock.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <utility>

using namespace llvm;
using namespace neverd;
using namespace neverd::cli;

static int realMain(int Argc, char *Argv[]);

int main(int Argc, char *Argv[]) {
  return neverd::runWithLargeStack(realMain, Argc, Argv);
}

// LLVM's default reaction to a failed allocation is "LLVM ERROR: out of memory"
// plus a symbol-less stack trace, which reads like an LLVM bug and tells the
// user nothing about what to do.  Name the levers that lower lift memory.  LLVM
// requires a bad-allocation handler not to allocate and not to return, so keep
// this to raw diagnostic writes and terminate immediately afterwards.
static void reportOutOfMemory(void *, const char *Reason, bool) {
  errs()
      << "error: out of memory: " << (Reason ? Reason : "allocation failed")
      << "\n"
         "  Large binaries retain more IR, and concurrent LLVM emission\n"
         "  adds one working set per worker thread.  To lower the peak:\n"
         "    * NEVERD_THREADS=1 (or 2) to shrink the concurrent working set\n"
         "    * --max-func=N to lift only the first N functions\n"
         "    * --no-opt to skip the LLVM optimization pipeline\n";
  if constexpr (sizeof(void *) == 4)
    errs() << "  This is a 32-bit build; its address space caps usable memory\n"
              "  at 2-4 GB regardless of how much RAM the machine has.  A\n"
              "  64-bit build is the real fix for multi-megabyte inputs.\n";
  errs().flush();
  std::_Exit(1);
}

// These text modes bypass the shared session banner. Opt in rather than
// assuming that lack of --json means text (web, execution, objdump
// capabilities and several inventories have implicit JSON output).
static bool hasStandaloneTextOutput() {
  if (JsonOutput || IsaJson || IrJson || SimplifyJson || DiffJson ||
      OptimizeIRJson)
    return false;
  return IdentifyCmd || NECmd || (PluginsCmd && PluginRun.empty()) ||
         ((WasmCmd || CILCmd) && !WasmInventory) ||
         (JavaCmd && !JavaInventory) || LuaCmd ||
         (PythonCmd && !PythonNative.getNumOccurrences()) ||
         (MobileCmd && !MobileInternalIOSWorker &&
          !MobileFindRefs.getNumOccurrences()) ||
         BytecodeCmd || IsaCmd || IrCmd || SimplifyCmd ||
         (DiffCmd && !DiffStructural) || OptimizeIRCmd;
}

static int realMain(int Argc, char *Argv[]) {
  // Honor ignored signals inherited from the caller. In particular, an
  // ignored SIGXFSZ lets a size-limited write report EFBIG and discard its
  // temporary file without entering LLVM's crash handler.
  InitLLVM X(Argc, Argv, /*InstallPipeSignalExitHandler=*/true,
             /*NeedsPOSIXUtilitySignalHandling=*/true);
  install_bad_alloc_error_handler(reportOutOfMemory);

  // LLVM exits inside the parser for help and version. Recognize only a
  // standalone request, not a flag embedded in a machine-oriented command.
  if (Argc == 1 || Argc == 2 ||
      (Argc == 3 && !StringRef(Argv[1]).starts_with("-"))) {
    const StringRef Last = Argv[Argc - 1];
    if (Argc == 1 || Last == "--version" || Last == "-version" ||
        Last == "--help" || Last == "-help" || Last == "-h")
      maybeShowUpdatedSkill();
  }

  cl::ParseCommandLineOptions(
      Argc, Argv,
      (Twine(ProjectName) + " Decompiler Engine v" + VersionString).str());

  if (Verbose)
    llvm::DebugFlag = true;

  // These are handled before the shared session load, because none of them
  // works from one binary at a path: plugins needs no input at all, diff takes
  // its own -a/-b operands, simplify's input is an expression, and optimize-ir
  // reads textual LLVM IR.
  if (CheckUpdate || UpdateCmd)
    return runUpdate(CheckUpdate || UpdateCheck);
  if (hasStandaloneTextOutput())
    maybeShowUpdatedSkill();
  if (ScanCmd && modelScanRequested())
    return runModelScan();
  if (PluginsCmd)
    return runPlugins(Argv[0]);
  if (WasmCmd || CILCmd)
    return runModuleRecovery();
  if (BytecodeCmd)
    return runBytecodeRecovery();
  if (BytecodeObserveCmd)
    return runBytecodeObserve();
  if (SigmakerCmd)
    return runSigmaker();
  if (BenchCmd)
    return runBench();
  if (JavaCmd)
    return runJavaRecovery();
  if (LuaCmd || PythonCmd)
    return runScriptRecovery();
  // identify reads the input's headers only; a file NeverD cannot load still
  // gets its rows.
  if (IdentifyCmd)
    return runIdentify();
  // ne reads an NE module's tables, which no loader of NeverD lifts.
  if (NECmd)
    return runNEModule();
  if (DebugCmd)
    return runDebug();
  if (ObjdumpCmd) {
    InputFile.setValue(ObjectDumpInput.getValue());
    return runObjdump();
  }
  if (ObjeditCmd)
    return runObjedit();
  if (DiffCmd)
    return runDiff();
  if (LineageCmd)
    return runLineage();
  if (SimplifyCmd)
    return runSimplify();
  if (MergeProjectCmd)
    return runMergeProject();
  if (SetupGitCmd)
    return runSetupGit(Argv[0]);
  if (OptimizeIRCmd)
    return runOptimizeIR();
  if (TranslateObjectCmd)
    return runTranslateObject();
  if (EmulateDriverCmd)
    return runEmulateDriver();
  if (CPUCapabilitiesCmd)
    return runCPUCapabilities();
  if (X87CapabilitiesCmd)
    return runX87Capabilities();
  if (SigsCmd && SigFetch)
    return runSigFetch(Argv[0]);
  if (SigsCmd) {
    if (SigsInput.empty()) {
      WithColor::error() << "sigs requires a binary, or --fetch to download "
                            "the signature library\n";
      return 1;
    }
    InputFile.setValue(SigsInput);
  }
  if (IsaCmd)
    return runIsa();
  if (IrCmd)
    return runIr();
  if (ModulesCmd)
    return runModules();
  if (ExecutionCmd)
    return runExecution();
  if (EmulateProcessCmd)
    return runEmulateProcess();
  if (UnpackCmd)
    return runUnpack();
  if (ConcolicCmd)
    return runConcolic();
  if (MobileCmd)
    return runMobile(Argv[0]);
  if (WebCmd)
    return runWeb();
  // types reads a program's types, or converts declarations without one.
  if (TypesCmd) {
    if (TypesInput.empty())
      return runTypesConvert();
    InputFile.setValue(TypesInput);
  }

  // The active subcommand's registered name feeds the banner below.  Plugins
  // and diff returned already, so exactly one of the remaining named
  // subcommands is active here; the top-level pseudo-subcommands have empty
  // names.
  StringRef Command;
  for (auto *Sub : cl::getRegisteredSubcommands()) {
    if (*Sub && !Sub->getName().empty()) {
      Command = Sub->getName();
      break;
    }
  }
  if (Command.empty())
    return 1;

  auto Path = std::filesystem::u8path(InputFile.getValue());
  if (!std::filesystem::exists(Path)) {
    WithColor::error() << "file not found: " << InputFile.getValue() << "\n";
    return 1;
  }

  // Manifest relinking validates the ELF and its original link inputs directly.
  if (PatchCmd) {
    if (PatchRelink.getNumOccurrences())
      return runRelinkPatch();
    if (PatchLinkerPath.getNumOccurrences() ||
        PatchOriginalLinkerPath.getNumOccurrences()) {
      const auto &Option = PatchLinkerPath.getNumOccurrences()
                               ? PatchLinkerPath
                               : PatchOriginalLinkerPath;
      WithColor::error() << "--" << Option.ArgStr << " requires --relink\n";
      return 1;
    }
  }

  // Protect the complete sidecar read/modify/write transaction, including
  // restoration before the edit. The GUI holds the same project lock.
  std::unique_ptr<ProjectWriteLock> SectionWriter;
  if (AnalysisSectionsCmd &&
      (!AnalysisSectionAdd.empty() || !AnalysisSectionRemove.empty())) {
    SectionWriter = std::make_unique<ProjectWriteLock>(Path);
    if (!*SectionWriter) {
      WithColor::error() << "cannot acquire project writer lock: "
                         << SectionWriter->error() << "\n";
      return 1;
    }
  }
  if (ListCacheImages) {
    const char *Reply =
        neverd_dyld_cache_images_json(InputFile.getValue().c_str());
    const std::string Text = Reply ? Reply : "";
    neverd_free_string(Reply);
    auto Parsed = json::parse(Text);
    if (!Parsed) {
      logAllUnhandledErrors(Parsed.takeError(), errs());
      return 1;
    }
    const auto *Object = Parsed->getAsObject();
    if (JsonOutput) {
      outs() << Text << '\n';
    } else if (Object) {
      if (auto Error = Object->getString(macho_loader::cache_load::kErrorKey))
        errs() << *Error << '\n';
      if (const auto *Images =
              Object->getArray(macho_loader::cache_load::kImagesKey))
        for (const auto &Image : *Images)
          outs() << *Image.getAsObject()->getString(
                        macho_loader::cache_load::kAddressKey)
                 << " "
                 << *Image.getAsObject()->getString(
                        macho_loader::cache_load::kPathKey)
                 << '\n';
    }
    return !Object || Object->get(macho_loader::cache_load::kErrorKey) ? 1 : 0;
  }

  if (PdbUnverified && PdbFile.getValue().empty()) {
    WithColor::error() << "--pdb-unverified needs the PDB named by --pdb\n";
    return 1;
  }
  if (MapUnchecked && MapFile.getValue().empty()) {
    WithColor::error() << "--map-unchecked needs the MAP named by --map\n";
    return 1;
  }

  neverd_session_t Sess = neverd_session_create();
  SessionGuard SessGuard(Sess);

  // The debug-symbol search is part of loading, so its policy has to be in
  // place before the load rather than adjusted afterwards.
  neverd_session_set_debug_info_enabled(Sess, NoDebug ? 0 : 1);
  neverd_session_set_pdb_search(Sess, NoPdb ? 0 : 1);
  neverd_session_set_dwarf_search(Sess, NoDwarf ? 0 : 1);
  neverd_session_set_map_search(Sess, NoMap ? 0 : 1);
  neverd_session_set_symbol_table(Sess, NoSymtab ? 0 : 1);
  if (!PdbFile.getValue().empty())
    neverd_session_set_pdb_path_ex(Sess, PdbFile.getValue().c_str(),
                                   PdbUnverified ? 1 : 0);
  if (!DwarfFile.getValue().empty())
    neverd_session_set_dwarf_path(Sess, DwarfFile.getValue().c_str());
  if (!MapFile.getValue().empty())
    neverd_session_set_map_path_ex(Sess, MapFile.getValue().c_str(),
                                   MapUnchecked ? 1 : 0);
  if (!IDADatabaseFile.getValue().empty())
    neverd_session_set_ida_database_path(Sess,
                                         IDADatabaseFile.getValue().c_str());
  if (SymbolPathOption.getNumOccurrences())
    neverd_session_set_symbol_path(Sess, SymbolPathOption.getValue().c_str());
  // The download goes into a store the load then searches.
  if (DownloadSymbols && !NoDebug && !NoPdb && PdbFile.getValue().empty()) {
    const auto Report = [](const std::string &Line) {
      if (!JsonOutput)
        errs() << "\r" << Line << "                    \n";
    };
    const auto Progress = [](uint64_t Received, uint64_t Total) {
      if (JsonOutput)
        return;
      errs() << "\rDownloading debug symbols " << Received / 1024 << " KiB";
      if (Total)
        errs() << " of " << Total / 1024 << " KiB";
      errs().flush();
    };
    if (!neverd::cli::downloadMissingPDB(
            InputFile.getValue(),
            SymbolPathOption.getNumOccurrences()
                ? SymbolPathOption.getValue().c_str()
                : nullptr,
            Report, Progress))
      WithColor::warning() << "no symbol server provided the PDB; loading "
                              "without it\n";
  }
  std::set<neverd_va_t> SeenARMEntries;
  for (const std::string &Hint : ARMFunctionModeHints) {
    const auto Parts = StringRef(Hint).split(':');
    StringRef Address = Parts.first;
    if (!Address.consume_front("0x") && !Address.consume_front("0X")) {
      WithColor::error() << "invalid --" << arm_mode_cli::Option
                         << " address: " << Hint << "\n";
      return 1;
    }
    neverd_va_t Entry = 0;
    if (Address.empty() || Address.getAsInteger(16, Entry) ||
        (Parts.second != arm_mode_cli::ARM &&
         Parts.second != arm_mode_cli::Thumb) ||
        !SeenARMEntries.insert(Entry).second) {
      WithColor::error() << "invalid or duplicate --" << arm_mode_cli::Option
                         << ": " << Hint << "\n";
      return 1;
    }
    const int Mode = Parts.second == arm_mode_cli::ARM
                         ? NEVERD_ARM_FUNCTION_MODE_ARM
                         : NEVERD_ARM_FUNCTION_MODE_THUMB;
    if (!neverd_session_set_arm_function_mode(Sess, Entry, Mode)) {
      WithColor::error() << "invalid --" << arm_mode_cli::Option << ": "
                         << takeLastError(Sess) << "\n";
      return 1;
    }
  }
  // Resolve an exact PDB public name, when available, before loading for the
  // same one-function PE path as a known hex address.  The hint is checked
  // against the loaded name table below; normal loading remains authoritative.
  neverd_va_t NameHint = 0;
  bool TryPEExport = false;
  // Decompiling one body still needs the image's other function boundaries,
  // exception ranges and relocations, just as a worker's single-function
  // query does. Select the body after loading that inventory.
  const bool NeedsSourceInventory =
      DecompileCmd ||
      (ExportCmd && (ExportFmt == FmtDecompile || ExportFmt == FmtIR));
  // A FAST read of one function takes a restricted load only where that
  // load gives the text the full one does.
  if (!ExportFunc.empty() && !NeedsSourceInventory && !Devirtualize &&
      !DecompileCallees && !X64Continuation.getNumOccurrences() &&
      (!FastDecompileCmd ||
       sdk::fastReadMayRestrictLoad(InputFile.getValue().c_str()))) {
    StringRef FuncRef(ExportFunc.getValue());
    if (FuncRef.consume_front("0x") || FuncRef.consume_front("0X")) {
      uint64_t Addr = 0;
      if (!FuncRef.empty() && !FuncRef.getAsInteger(16, Addr) && Addr != 0)
        neverd_session_restrict_function(Sess, Addr);
    } else {
      NameHint = neverd_session_resolve_function_name_before_load(
          Sess, InputFile.getValue().c_str(), ExportFunc.getValue().c_str());
      if (NameHint)
        neverd_session_restrict_function(Sess, NameHint);
      else if (FastDecompileCmd)
        TryPEExport = true;
    }
  }

  if (!JsonOutput) {
    errs() << "Loading " << pathToUTF8(Path.filename()) << "...\n";
    neverd_session_set_load_progress(
        Sess,
        [](void *, const char *Phase, unsigned long long Done,
           unsigned long long Total, const char *Detail) {
          if (!Phase)
            return;
          llvm::StringRef Name(Phase);
          if (Name == "debug" && Total > 0) {
            errs() << "\rLoading debug symbols " << Done << "/" << Total;
            if (Detail && Detail[0])
              errs() << " (" << Detail << ")";
            errs() << "                    ";
            errs().flush();
            return;
          }
          if (Name == "ready") {
            errs() << "\rLoaded                          \n";
            errs().flush();
            return;
          }
          if (Name == "image" && Done == 0) {
            errs() << "Reading image...\n";
            errs().flush();
          }
        },
        nullptr);
  }
  // A static library of several objects is read as the member that defines
  // the function --func names, as a linker resolves it, unless
  // --archive-member names one.
  std::string ArchiveMember = LoadArchiveMember.getValue();
  if (ArchiveMember.empty() && !ExportFunc.empty() &&
      !StringRef(ExportFunc.getValue()).starts_with_insensitive("0x"))
    ArchiveMember = sdk::staticLibraryMemberDefining(
        InputFile.getValue().c_str(), ExportFunc.getValue().c_str());
  // A binary file reads as --loader and its placement say, a universal
  // Mach-O file as the slice --macho-slice names, and a static library as
  // the member --archive-member names.
  if (!LoadLoader.empty() || !LoadCacheImage.empty() ||
      !LoadMachOSlice.empty() || !ArchiveMember.empty() ||
      !LoadHybridView.empty()) {
    json::Object Options;
    if (!LoadLoader.empty() || !LoadCacheImage.empty())
      Options[macho_loader::cache_load::kLoaderKey] =
          LoadLoader.empty() ? std::string(macho_loader::cache_load::kLoader)
                             : LoadLoader.getValue();
    if (!LoadMachOSlice.empty())
      Options[macho_loader::kSliceKey] = LoadMachOSlice.getValue();
    if (!ArchiveMember.empty())
      Options[archive::kMemberKey] = ArchiveMember;
    if (!LoadHybridView.empty())
      Options[coff_loader::kHybridViewKey] = LoadHybridView.getValue();
    if (!LoadCacheImage.empty())
      Options[macho_loader::cache_load::kImageKey] = LoadCacheImage.getValue();
    if (!LoadProcessor.empty())
      Options["processor"] = LoadProcessor.getValue();
    if (!LoadPlatform.empty())
      Options["platform"] = LoadPlatform.getValue();
    for (const auto &[Key, Flag] :
         {std::pair{"base", &LoadBase}, std::pair{"offset", &LoadOffset},
          std::pair{"size", &LoadSize}, std::pair{"entry", &LoadEntry}})
      if (!Flag->empty())
        Options[Key] = Flag->getValue();
    const std::string Text =
        formatv("{0}", json::Value(std::move(Options))).str();
    if (neverd_session_set_load_options(Sess, Text.c_str()) != 0) {
      WithColor::error() << "invalid load options: " << takeLastError(Sess)
                         << "\n";
      return 1;
    }
  }
  const char *InputPath = InputFile.getValue().c_str();
  std::unique_ptr<const char, decltype(&neverd_free_string)> FastSource(
      TryPEExport
          ? sdk::tryReadFastPEExport(Sess, InputPath, ExportFunc.c_str(),
                                     hasAnalysisSectionState)
          : nullptr,
      neverd_free_string);
  bool Loaded = FastSource || neverd_session_load(Sess, InputPath);
  if (!Loaded && NameHint) {
    // A name hint must never change the success or diagnostic of the normal
    // load.  Retry the unrestricted path if an early restriction was rejected.
    neverd_session_restrict_function(Sess, 0);
    NameHint = 0;
    Loaded = neverd_session_load(Sess, InputFile.getValue().c_str());
  }
  if (!Loaded) {
    if (!JsonOutput)
      errs() << "\n";
    WithColor::error() << "failed to load: " << takeLastError(Sess) << "\n";
    return 1;
  }
  // The input is read this way from now on, as the GUI keeps it.
  if ((!LoadLoader.empty() || !LoadCacheImage.empty() ||
       !LoadMachOSlice.empty() || !LoadArchiveMember.empty() ||
       !LoadHybridView.empty()) &&
      neverd_load_options_save(Sess) != 0)
    WithColor::warning() << "load options were not kept: "
                         << takeLastError(Sess) << "\n";
  if (NameHint) {
    const int Found = neverd_func_find_by_name(Sess, ExportFunc.c_str());
    if (Found < 0 || neverd_func_entry(Sess, Found) != NameHint) {
      neverd_session_restrict_function(Sess, 0);
      if (!neverd_session_load(Sess, InputFile.getValue().c_str())) {
        if (!JsonOutput)
          errs() << "\n";
        WithColor::error() << "failed to load: " << takeLastError(Sess) << "\n";
        return 1;
      }
    }
  }
  // Analysis sections are database overlays, never implicit input to binary
  // rewriting or runtime execution. A prepared FAST result already checked
  // that this input has no analysis section state.
  if (!FastSource && !PatchCmd && !AnnotateCmd && !RenameCmd && !SigsCmd &&
      !loadAnalysisSections(Sess))
    return 1;
  if ((LiftCmd || DecompileCmd || DisasmCmd || CfgCmd || SymbolicCmd ||
       ScanCmd) &&
      !configureAnalysisSession(Sess))
    return 1;

  // Apply requested signatures before resolving callee names.
  if ((ScanCmd || DecompileCmd || FuncsCmd) &&
      (SigAuto || !SigBase.getValue().empty() || !SigFile.getValue().empty() ||
       !SigDir.getValue().empty())) {
    Expected<int> MatchCount = applyRequestedSignatures(Sess, Argv[0]);
    if (!MatchCount) {
      WithColor::error() << toString(MatchCount.takeError()) << "\n";
      return 1;
    }
  }

  if (!PatchBytesCmd && !JsonOutput && !SymbolicCmd && !ScanCmd &&
      !(PatchCmd && PatchReport)) {
    if (!ExportCmd)
      maybeShowUpdatedSkill();
    const char *ArchStr = neverd_session_arch_name(Sess);
    outs() << "=== " << ProjectName << " v" << VersionString << " (" << Command
           << ") ===\n";
    outs() << "File:  " << pathToUTF8(Path.filename()) << "\n";
    outs() << "Arch:  " << ArchStr << "\n";
    neverd_free_string(ArchStr);

    // Which names the run is working from is worth stating up front: it
    // explains why a function reads as `parse_header` in one run and
    // `sub_140001A20` in the next.
    // A MAP read beside a PDB or DWARF follows it.
    const char *DbgFiles = neverd_session_debug_info_json(Sess);
    if (auto Parsed = llvm::json::parse(DbgFiles)) {
      std::string Line;
      if (const auto *Files = Parsed->getAsObject()->getArray("files"))
        for (const auto &File : *Files) {
          const auto *Entry = File.getAsObject();
          if (!Line.empty())
            Line += ", ";
          Line += Entry->getString("kind").value_or("").str() + " (" +
                  pathToUTF8(std::filesystem::u8path(
                                 Entry->getString("path").value_or("").str())
                                 .filename()) +
                  ")";
        }
      if (!Line.empty())
        outs() << "Debug: " << Line << "\n";
    } else {
      consumeError(Parsed.takeError());
    }
    neverd_free_string(DbgFiles);
  }

  // Dispatch to the category handler for the active subcommand.  Each reads its
  // own options and returns the process exit code.
  if (InfoCmd)
    return runInfo(Sess);
  if (HeadersCmd)
    return runHeaders(Sess);
  if (DashboardCmd)
    return runDashboard(Sess);
  if (ImportsCmd)
    return runImports(Sess);
  if (ExportsCmd)
    return runExports(Sess);
  if (SegmentsCmd)
    return runSegments(Sess);
  if (SectionsCmd)
    return runSections(Sess);
  if (AnalysisSectionsCmd)
    return runAnalysisSections(Sess);
  if (SymbolsCmd)
    return runSymbols(Sess);
  if (RelocsCmd)
    return runRelocs(Sess);
  if (EntryPointsCmd)
    return runEntryPoints(Sess);
  if (SwitchesCmd)
    return runSwitches(Sess);
  if (TypesCmd)
    return runTypes(Sess);
  if (StringsCmd)
    return runStrings(Sess);
  if (FuncsCmd)
    return runFuncs(Sess);
  if (FastDecompileCmd)
    return runFastDecompile(Sess, FastSource.release());
  if (DisasmCmd)
    return runDisasm(Sess);
  if (HexCmd)
    return runHex(Sess);
  if (CfgCmd)
    return runCfg(Sess);
  if (SymbolicCmd)
    return runSymbolicExplore(Sess);
  if (ScanCmd)
    return runScan(Sess);
  if (XrefsCmd)
    return runXrefs(Sess);
  if (CallGraphCmd)
    return runCallGraph(Sess);
  if (PathsCmd)
    return runPaths(Sess);
  if (CallTreeCmd)
    return runCallTree(Sess);
  if (BookmarksCmd)
    return runBookmarks();
  if (AnnotateCmd)
    return runAnnotate(Sess);
  if (RenameCmd)
    return runRename(Sess);
  if (FunctionEditsCmd)
    return runFunctionEdits(Sess);
  if (ItemsCmd)
    return runItems(Sess);
  if (OperandsCmd)
    return runOperands(Sess);
  if (SearchCmd)
    return runSearch(Sess);
  if (SigsCmd)
    return runSigs(Sess, Argv[0]);
  if (ExportCmd)
    return runExport(Sess);
  if (LiftCmd)
    return runLift(Sess);
  if (DecompileCmd)
    return runDecompile(Sess);
  if (PatchBytesCmd)
    return runPatchBytes(Sess);
  if (PatchCmd)
    return runPatch(Sess);

  return 0;
}
