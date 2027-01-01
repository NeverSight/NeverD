//===- NeverDCLIOptions.cpp - neverd command-line option table -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The single definition point for every neverd subcommand and option.  The
/// handlers in NeverDCmd*.cpp only reference these through NeverDCLI.h, so
/// there is one authoritative place to see (and edit) the tool's CLI surface.
/// SubCommands are defined before the options that reference them via
/// cl::sub(), matching cl's construction-order requirement within a TU.
///
//===----------------------------------------------------------------------===//

#include "NeverDCLI.h"
#include "ResourceLimits.h"
#include "UnwindQuery.h"

#include "neverd/dalvik/Budget.h"
#include "neverd/diff/Limits.h"
#include "neverd/emulation/DriverProfile.h"
#include "neverd/emulation/ExecutionBackend.h"
#include "neverd/emulation/ExecutionCLIStrings.h"
#include "neverd/emulation/ExecutionReportFields.h"
#include "neverd/emulation/ProcessCLIStrings.h"
#include "neverd/emulation/ProcessReportFields.h"
#include "neverd/loader/ARM/ARMModeCLIStrings.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/pass/Limits.h"
#include "neverd/remote/Limits.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sigs/PatternGenerator.h"
#include "neverd/support/Limits.h"
#include "neverd/unpack/UnpackCLIStrings.h"
#include "neverd/unpack/UnpackStrings.h"

#include "llvm/ADT/StringExtras.h"

using namespace llvm;

namespace neverd::cli {

std::optional<uint64_t> parseAddrArg(StringRef Ref) {
  if (Ref.empty() || Ref.front() == '-')
    return std::nullopt;
  if (Ref.consume_front("0x") || Ref.consume_front("0X")) {
    if (Ref.empty())
      return std::nullopt;
  }
  uint64_t Addr = 0;
  if (Ref.getAsInteger(16, Addr))
    return std::nullopt;
  return Addr;
}

//===----------------------------------------------------------------------===//
// Subcommands
//===----------------------------------------------------------------------===//

cl::SubCommand LiftCmd("lift", "Lift binary to LLVM IR");
cl::SubCommand UpdateCmd("update", "Check for or install a NeverD update");
cl::SubCommand WebCmd("web", "Inspect offline web artifacts");
cl::list<std::string> WebArguments(
    cl::Positional,
    cl::desc(
        "capabilities | inspect <input> | bun|map <file> | "
        "bun-map <file> <module-index> | "
        "archive-bun-export <root> <tar|tgz|zip> <artifact-index> "
        "<member-index> <new-output-directory> | "
        "package-assessment <root> <manifest-index> <input-kind> "
        "[-- selections] | archive-assessment <root> <format> <archive-index> "
        "<manifest-member-index> <input-kind> [-- selections] | "
        "source|bindings|semantics|modules|bundles|view|navigate <file> "
        "<script|module|commonjs> | anchor <file> <source-type> "
        "<byte-offset> <byte-length> | bun-view|bun-navigate <file> "
        "<module-index> <source-type> | "
        "bun-anchor <file> <module-index> <source-type> <byte-offset> "
        "<byte-length> | native|native-analyze <file> | "
        "bun-native|bun-native-analyze <file> <module-index> | "
        "asar <file-or-root> [archive-index [unpacked-index|-]] | "
        "electron-manifest <file-or-root> [manifest-index] | "
        "electron-source <file> <source-type> | "
        "electron-ipc <root> <manifest-index> <source-index:source-type>... | "
        "asar-ipc <root> <archive-index> <unpacked-index|-> "
        "<manifest-member-index> <source-member-index:source-type>... | "
        "bun-electron <file> <module-index> <source-type> | "
        "asar-manifest <root> <archive-index> "
        "<unpacked-directory-index|-> <member-index> | "
        "asar-source|asar-view|asar-navigate|asar-electron <root> "
        "<archive-index> "
        "<unpacked-index|-> <member-index> <source-type> | "
        "asar-anchor <root> <archive-index> <unpacked-index|-> "
        "<member-index> <source-type> <byte-offset> <byte-length> | "
        "asar-map|asar-native|asar-native-analyze <root> <archive-index> "
        "<unpacked-index|-> <member-index>"),
    cl::ZeroOrMore, cl::sub(WebCmd));
cl::SubCommand
    MobileCmd("mobile",
              "Recover Android Java and iOS native sources and metadata");

cl::opt<std::string> MobilePlatform("platform",
                                    cl::desc("auto, android, or ios"),
                                    cl::init("auto"), cl::sub(MobileCmd));
cl::opt<std::string>
    MobileArch("arch", cl::desc("iOS slice: auto, arm64, arm, x86_64, or i386"),
               cl::init("auto"), cl::sub(MobileCmd));
cl::opt<std::string>
    MobileArtifact("artifact",
                   cl::desc("iOS executable path relative to the app bundle"),
                   cl::init(""), cl::sub(MobileCmd));
cl::opt<bool> MobileMetadataOnly(
    "metadata-only",
    cl::desc("Export iOS metadata without native C decompilation"),
    cl::sub(MobileCmd));
cl::opt<bool> MobileListClasses(
    "list-classes", cl::desc("List APK/DEX class descriptors without recovery"),
    cl::sub(MobileCmd));
cl::opt<std::string> MobileClassPrefix(
    "class-prefix",
    cl::desc("Class descriptor or dotted prefix for --list-classes"),
    cl::init(""), cl::sub(MobileCmd));
cl::opt<std::string> MobileFindRefs(
    "find-refs",
    cl::desc("Find APK/DEX code references: string, type, method, field"),
    cl::init(""), cl::sub(MobileCmd));
cl::opt<std::string>
    MobileReferenceQuery("query",
                         cl::desc("Literal target text for --find-refs"),
                         cl::init(""), cl::sub(MobileCmd));
cl::opt<bool> MobileReferenceExact(
    "exact", cl::desc("Match the complete target identity for --find-refs"),
    cl::sub(MobileCmd));
cl::opt<std::string> MobileReferenceOwner(
    "owner",
    cl::desc("Exact target owner descriptor for method/field references"),
    cl::init(""), cl::sub(MobileCmd));
cl::opt<bool> MobileInternalIOSWorker("internal-ios-worker", cl::Hidden,
                                      cl::init(false), cl::sub(MobileCmd));
cl::opt<unsigned> MobileTimeout(
    "timeout", cl::desc("Seconds for builtin analysis or each backend process"),
    cl::init(static_cast<int>(neverd::mobile::Limits{}.timeout)),
    cl::sub(MobileCmd));
cl::opt<unsigned> MobileMaxFiles(
    "max-files", cl::desc("Maximum mobile input/output file count"),
    cl::init(static_cast<int>(neverd::mobile::Limits{}.max_files)),
    cl::sub(MobileCmd));
cl::opt<uint64_t> MobileMaxBytes("max-bytes",
                                 cl::desc("Maximum mobile input/output bytes"),
                                 cl::init(static_cast<unsigned long long>(
                                     neverd::mobile::Limits{}.max_bytes)),
                                 cl::sub(MobileCmd));
cl::SubCommand
    DecompileCmd("decompile",
                 "Decompile to source or read native inline assembly");
cl::SubCommand PatchBytesCmd("patch-bytes",
                             "Preview, apply, revert and export byte patches");
cl::SubCommand PatchCmd("patch", "Patch binary with modified IR");
cl::SubCommand InfoCmd("info", "Show binary metadata summary");
cl::SubCommand WasmCmd("wasm", "List WebAssembly functions or recover C");
cl::SubCommand CILCmd("cil", "Recover C from a .NET assembly's CIL methods");
cl::SubCommand
    BytecodeCmd("bytecode",
                "Check or recover C from bytecode with an external profile");
cl::SubCommand
    BytecodeObserveCmd("bytecode-observe",
                       "Collect bounded bytecode observations or annotate C");
cl::SubCommand SigmakerCmd("sigmaker",
                           "Generate or verify library signature patterns");
cl::SubCommand BenchCmd("bench",
                        "Measure decode and analysis and write JSON reports");

cl::opt<bool> WasmInferFields(
    "infer-fields",
    cl::desc("Project proven wasm32 address paths as candidate record fields"),
    cl::sub(WasmCmd));
cl::opt<bool> WasmInventory(
    "inventory",
    cl::desc("List functions and data as JSON without reading code"),
    cl::sub(WasmCmd));
cl::opt<std::string> WasmInspect(
    "inspect", cl::value_desc("JSON object"),
    cl::desc(
        "Query module metadata, instructions, callers, path, flow or fields"),
    cl::sub(WasmCmd));
cl::list<std::string>
    WasmFunctions("function",
                  cl::desc("Recover only this function (repeatable)"),
                  cl::value_desc("name or decimal index"), cl::sub(WasmCmd));
cl::list<std::string> CILReferences(
    "reference", cl::value_desc("dir"), cl::sub(CILCmd),
    cl::desc("Look up referenced assemblies as Name.dll in this directory "
             "(repeatable, in search order)"));

cl::opt<std::string>
    BytecodeProfilePath("profile", cl::Required,
                        cl::desc("External decoder profile JSON"),
                        cl::sub(BytecodeCmd));
cl::opt<std::string> BytecodeFunctionsPath("functions", cl::Required,
                                           cl::desc("Function ranges JSON"),
                                           cl::sub(BytecodeCmd));
cl::opt<std::string>
    BytecodeBindingsPath("bindings", cl::init(""),
                         cl::desc("External state-call declarations JSON"),
                         cl::sub(BytecodeCmd));
cl::opt<std::string> BytecodeObservationsPath(
    "observations", cl::init(""),
    cl::desc("Input-bound observations to associate with C call sites"),
    cl::sub(BytecodeCmd));
cl::opt<std::string> BytecodeSourceContractsPath(
    "source-contracts", cl::init(""),
    cl::desc("Explicit isolated-state and imported-call source contracts"),
    cl::sub(BytecodeCmd));
cl::opt<uint64_t> BytecodeBase("base", cl::init(0),
                               cl::desc("Logical address of the first byte"),
                               cl::sub(BytecodeCmd));
cl::opt<bool> BytecodeOptimize(
    "optimize",
    cl::desc("Optimize LLVM IR before C emission (requires --llvm)"),
    cl::sub(BytecodeCmd));
cl::opt<bool> BytecodeUnalignedPointers(
    "unaligned-pointers",
    cl::desc("Use Clang/GCC unaligned aliasing scalar pointers in C"),
    cl::sub(BytecodeCmd));
cl::opt<bool> BytecodeWithContext(
    "with-context",
    cl::desc(
        "Pass an opaque context pointer through source functions and calls"),
    cl::sub(BytecodeCmd));
cl::opt<bool> BytecodeCheck("check",
                            cl::desc("Check CFG decoding without emitting C"),
                            cl::sub(BytecodeCmd));

cl::opt<bool> BytecodeObserveAnnotateC(
    "annotate-c", cl::sub(BytecodeObserveCmd),
    cl::desc("Annotate C instead: source.c observations.json annotated.c"));
cl::list<std::string> BytecodeObserveFiles(
    cl::Positional, cl::ZeroOrMore,
    cl::desc("code.bin profile.json functions.json inputs.json output.json"),
    cl::sub(BytecodeObserveCmd));

cl::list<std::string> SigmakerInputs(cl::Positional,
                                     cl::desc("<library|object|pattern>..."),
                                     cl::OneOrMore, cl::sub(SigmakerCmd));
cl::opt<std::string>
    SigmakerLibName("name", cl::desc("Library name for the generation summary"),
                    cl::init(""), cl::sub(SigmakerCmd));
cl::opt<unsigned>
    SigmakerLeadingLen("leading", cl::desc("Leading pattern bytes"),
                       cl::init(sigs::PatternGeneratorOptions().LeadingLen),
                       cl::sub(SigmakerCmd));
cl::opt<unsigned>
    SigmakerMinFuncSize("min-size", cl::desc("Minimum function size"),
                        cl::init(sigs::PatternGeneratorOptions().MinFuncSize),
                        cl::sub(SigmakerCmd));
cl::opt<unsigned> SigmakerTailLen(
    "tail",
    cl::desc("Trailing pattern bytes to emit after the CRC span; "
             "0 emits none, a value at least as large as the function "
             "covers it to its end"),
    cl::init(sigs::PatternGeneratorOptions().TailLen), cl::sub(SigmakerCmd));
/// The names --machine takes, as its help and its diagnostic list them.
const std::string SigmakerMachineNames = join(sigs::targetMachineNames(), ", ");
static const std::string SigmakerMachineHelp =
    "Keep only COFF, ELF and Mach-O objects for this architecture (" +
    SigmakerMachineNames + "); others are skipped and counted";
cl::opt<std::string> SigmakerMachine("machine", cl::desc(SigmakerMachineHelp),
                                     cl::init(""), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerReferences(
    "references",
    cl::desc("State direct branch targets and canonical COFF import pointers "
             "as ^offset name references, which matching checks "
             "against the image; loaders older than the references reject "
             "such lines"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerContextual(
    "contextual",
    cl::desc("Require verified references for referenced functions, "
             "including short functions; emits whole-function "
             "NeverD !refs patterns and implies --references"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerCallerContext(
    "caller-context",
    cl::desc("Emit whole-function patterns with !caller; only a verified "
             "caller may request them by name; implies --references"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerCollisionEvidence(
    "collision-evidence",
    cl::desc("Emit complete offline collision evidence, including short and "
             "unreferenced functions; !evidence records cannot be loaded as "
             "signatures and imply --references"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerCodeLayoutEvidence(
    "code-layout-evidence",
    cl::desc("Emit offline complete non-COMDAT COFF x64 code contributions"),
    cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerVTableEvidence(
    "vtable-evidence",
    cl::desc(
        "Emit offline JSONL primary x64 COFF table declarations, including "
        "incomplete counterclaims; this is not a signature pack"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerRuntimePointerEvidence(
    "runtime-pointer-evidence",
    cl::desc("Emit offline JSONL load-configuration and "
             "selected source definitions"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::list<std::string> SigmakerEvidenceSymbols(
    "evidence-symbol",
    cl::desc("Exact pointer or function definition to audit"),
    cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerDataReferences(
    "data-references",
    cl::desc("Include typed external-data operands in contextual or collision "
             "evidence output; requires a complete contextual output mode"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::list<std::string> SigmakerLocalDataAnchors(
    "local-data-anchor",
    cl::desc("Typed function anchoring same-object static data operands; "
             "repeat as needed; requires --data-references"),
    cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerLocalDataLayout(
    "local-data-layout",
    cl::desc("Include checked address deltas within one non-COMDAT data "
             "section; requires --local-data-anchor"),
    cl::init(false), cl::sub(SigmakerCmd));
cl::opt<bool> SigmakerVerify(
    "verify",
    cl::desc("Parse the positional .pat files with the signature "
             "loader's parser instead of generating"),
    cl::init(false), cl::sub(SigmakerCmd));

cl::opt<std::string>
    BenchOutDir("out-dir",
                cl::desc("Output directory (default: alongside binary)"),
                cl::sub(BenchCmd));
cl::opt<bool> BenchQuiet("q", cl::desc("Quiet (warnings only)"),
                         cl::sub(BenchCmd));
cl::opt<bool> BenchDecodeOnly(
    "decode-only",
    cl::desc("Only measure raw decode throughput (skip lift and decompile)"),
    cl::sub(BenchCmd));

cl::SubCommand JavaCmd("java", "Inspect JVM classes and multi-release JARs");
cl::opt<unsigned>
    JavaRelease("release",
                cl::desc("Java runtime release (0 selects the JAR base)"),
                cl::sub(JavaCmd));
cl::opt<int> JavaComponent("component",
                           cl::desc("Select a physical component ID"),
                           cl::init(-1), cl::sub(JavaCmd));
cl::opt<bool> JavaPreview("enable-preview",
                          cl::desc("Admit preview for the selected release"),
                          cl::sub(JavaCmd));
cl::opt<bool>
    JavaInventory("inventory",
                  cl::desc("Index classes and methods without decoding bodies"),
                  cl::sub(JavaCmd));
cl::opt<std::string> JavaClass("class",
                               cl::desc("Select an internal class name"),
                               cl::sub(JavaCmd));
cl::opt<std::string>
    JavaMethod("method", cl::desc("Select a method by name and JVM descriptor"),
               cl::sub(JavaCmd));
cl::opt<std::string> JavaView("view", cl::desc("Export java, bytecode, or ir"),
                              cl::init("java"), cl::sub(JavaCmd));
cl::list<std::string>
    JavaDependencies("dependency",
                     cl::desc("Ordered local class or JAR dependency"),
                     cl::ZeroOrMore, cl::sub(JavaCmd));
cl::SubCommand PythonCmd("python",
                         "Recover Python source, bytecode and packages");
cl::opt<std::string> PythonProfile(
    "profile", cl::desc("Python profile (auto, cpython-MAJOR.MINOR or renpy)"),
    cl::init("auto"), cl::sub(PythonCmd));
cl::opt<unsigned> PythonFunction("function",
                                 cl::desc("Export one recovered function ID"),
                                 cl::sub(PythonCmd));
cl::opt<unsigned> PythonComponent("component",
                                  cl::desc("Recover a package component ID"),
                                  cl::sub(PythonCmd));
cl::opt<unsigned> PythonNative("native",
                               cl::desc("Export a native component to -o and "
                                        "analyze it with the native loader"),
                               cl::sub(PythonCmd));
cl::SubCommand LuaCmd("lua", "Recover Lua-family source and bytecode");
cl::opt<std::string>
    LuaProfile("profile",
               cl::desc("Lua recovery profile: auto, puc, luajit, luajit-1.0, "
                        "luajit-1.1, luau-upstream, luau-0.659"),
               cl::init("auto"), cl::sub(LuaCmd));
cl::opt<unsigned> LuaPrototype("prototype",
                               cl::desc("Show one prototype by report ID"),
                               cl::sub(LuaCmd));
cl::SubCommand IdentifyCmd("identify",
                           "List the ways NeverD can load a file, as the load "
                           "dialog does");
cl::SubCommand NECmd("ne", "List a 16-bit NE module or recover the AX result "
                           "of a word routine as C");
cl::opt<bool> NEWordC("c",
                      cl::desc("Emit portable C for the AX result of the "
                               "module entry or one exported routine"),
                      cl::sub(NECmd));
cl::opt<unsigned> NEOrdinal("ordinal",
                            cl::desc("Select an exported entry for --c"),
                            cl::value_desc("number"), cl::sub(NECmd));
cl::opt<bool> NECode("code",
                     cl::desc("List the module's 16-bit code as well, decoded "
                              "from its entry points"),
                     cl::sub(NECmd));
cl::SubCommand StringsCmd("strings", "Scan binary for strings");
cl::SubCommand XrefsCmd("xrefs", "Show cross-references for address");
cl::SubCommand FuncsCmd("funcs", "List discovered functions");
cl::SubCommand DebugCmd("debug",
                        "Drive a program under a GDB remote stub (gdbserver, "
                        "lldb-server, QEMU's gdbstub)");
cl::SubCommand
    FastDecompileCmd("fast-decompile",
                     "Write fast pseudocode for reading; not recompilable");
cl::SubCommand DisasmCmd("disasm", "Disassemble a function");
cl::SubCommand CfgCmd("cfg", "Show control flow graph");
cl::SubCommand HexCmd("hex", "Hex dump bytes at address");
cl::SubCommand ImportsCmd("imports", "List imported symbols");
cl::SubCommand ExportsCmd("exports", "List exported symbols");
cl::SubCommand SegmentsCmd("segments", "List binary segments");
cl::SubCommand PluginsCmd("plugins", "List or run loaded plugins");
cl::SubCommand ArchitectureCmd(
    "arch",
    "Inspect or decompile raw input with a trusted architecture plugin");
cl::SubCommand ExportCmd("export", "Export analysis results to file");
cl::SubCommand BookmarksCmd("bookmarks", "Manage address bookmarks");
cl::SubCommand AnnotateCmd("annotate", "Manage per-address annotations");
cl::SubCommand DiffCmd("diff", "Compare two binaries");
cl::SubCommand CallGraphCmd("callgraph", "Show function call graph");
cl::SubCommand PathsCmd("paths",
                        "Find the call paths between functions through "
                        "waypoints, as a path finder does");
cl::SubCommand CallTreeCmd("calltree",
                           "Show the functions a function calls, or that "
                           "call it, to a depth");
cl::SubCommand RenameCmd("rename", "Rename a function symbol");
cl::SubCommand FunctionEditsCmd("function-edits",
                                "Create or delete functions, or list those "
                                "edits");
cl::SubCommand ItemsCmd("items", "Define data items, or list them");
cl::SubCommand OperandsCmd("operands",
                           "Show instruction operands' numbers in a base, or "
                           "list those formats");
cl::SubCommand SearchCmd("search", "Search bytes/strings in binary");
cl::SubCommand SectionsCmd("sections", "List binary sections");
cl::SubCommand
    AnalysisSectionsCmd("analysis-sections",
                        "List, add or remove analysis image sections");
cl::opt<std::string>
    AnalysisSectionAdd("add",
                       cl::desc("Add a section described by this JSON file"),
                       cl::sub(AnalysisSectionsCmd));
cl::opt<std::string>
    AnalysisSectionData("data",
                        cl::desc("Raw machine-code/data file for --add"),
                        cl::sub(AnalysisSectionsCmd));
cl::opt<std::string> AnalysisSectionRemove(
    "remove", cl::desc("Remove a previously added analysis section by name"),
    cl::sub(AnalysisSectionsCmd));
cl::SubCommand SymbolsCmd("symbols", "List all symbols");
cl::SubCommand RelocsCmd("relocs", "List relocations");
cl::SubCommand HeadersCmd("headers", "Show comprehensive binary headers");
cl::opt<bool> HeaderKernelConfig("kernel-config",
                                 cl::desc("Extract the embedded Linux .config"),
                                 cl::sub(HeadersCmd));
cl::opt<bool> HeaderKernelExports(
    "kernel-exports",
    cl::desc("List Linux kernel exports with available CRCs and namespaces"),
    cl::sub(HeadersCmd));
cl::opt<bool>
    HeaderModuleInfo("modinfo",
                     cl::desc("List the Linux module's .modinfo records"),
                     cl::sub(HeadersCmd));
cl::opt<bool> HeaderModuleImports(
    "module-imports",
    cl::desc("List Linux module imports, versions and local exports"),
    cl::sub(HeadersCmd));
cl::SubCommand ObjdumpCmd("objdump", "Inspect on-disk artifact structures");
cl::SubCommand ObjeditCmd("objedit", "Preview or apply a structured edit plan");
cl::opt<std::string> ObjectDumpInput(cl::Positional, cl::desc("[file]"),
                                     cl::sub(ObjdumpCmd));
cl::SubCommand EntryPointsCmd("entrypoints", "List binary entry points");
cl::SubCommand SwitchesCmd("switches",
                           "List the switch jump tables analysis recovers");
cl::SubCommand TypesCmd("types",
                        "List the program's local types, lay one out, or "
                        "render them as C, C++, Rust, Go, Python, "
                        "JavaScript or Lua");
cl::SubCommand DashboardCmd("dashboard", "Show binary overview dashboard");
cl::SubCommand SigsCmd("sigs", "Apply FLIRT signatures to binary");
cl::SubCommand SymbolicCmd("sym-explore",
                           "Explore bounded symbolic paths through a function");
cl::SubCommand ScanCmd(
    "scan",
    "Scan native memory safety, data references or local model artifacts");
cl::SubCommand
    ConcolicCmd("concolic",
                "Generate replay-verified LowIR conditional-branch seeds");
// Takes text rather than a binary, so it is not among the subcommands that
// register the positional input file below.
cl::SubCommand SimplifyCmd("simplify", "Simplify a bitvector expression");
// A project's files under version control; neither takes a binary.
cl::SubCommand MergeProjectCmd("merge-project",
                               "Merge a project file three ways, as git's "
                               "merge driver for NeverD projects");
cl::SubCommand SetupGitCmd("setup-git",
                           "Set up a git repository to share NeverD "
                           "projects");
cl::SubCommand OptimizeIRCmd("optimize-ir",
                             "Optimize textual LLVM IR transactionally");
cl::SubCommand
    EmulateDriverCmd("emulate-driver",
                     "Run bounded x64 WDM driver initialization and emit JSON");
cl::SubCommand CPUCapabilitiesCmd(execution_cli::CapabilitiesCommand,
                                  execution_cli::CapabilitiesHelp);
cl::SubCommand X87CapabilitiesCmd("x87-capabilities",
                                  "Report scoped x87 semantic capabilities");
// Takes an instruction rather than a binary, and reads libneverd's built-in
// reference: no model and no input file.
cl::SubCommand IsaCmd("isa",
                      "Explain what an instruction does, in your language, "
                      "from the built-in instruction reference");
// Takes an operation of the intermediate representation rather than a binary,
// and reads libneverd's built-in reference: no model and no input file.
cl::SubCommand IrCmd("ir",
                     "Explain what a LowIR or MedIR operation does, in your "
                     "language, from the built-in IR reference");
cl::SubCommand EmulateProcessCmd(process_cli::Command, process_cli::Help);
cl::SubCommand
    ModulesCmd("modules",
               "Inspect or validate explicit binary/debug resources");
cl::opt<std::string> ModulesAction(cl::Positional,
                                   cl::desc("validate|inspect|lookup"),
                                   cl::Required, cl::sub(ModulesCmd));
cl::opt<std::string> ModulesConfiguration(cl::Positional,
                                          cl::desc("configuration.json"),
                                          cl::Required, cl::sub(ModulesCmd));
cl::opt<std::string> ModulesID("module", cl::desc("Resource ID for lookup"),
                               cl::sub(ModulesCmd));
cl::opt<std::string> ModulesSymbol("symbol",
                                   cl::desc("Exact symbol name for lookup"),
                                   cl::sub(ModulesCmd));
cl::SubCommand
    ExecutionCmd("execution",
                 "Control one persistent workload with JSON lines on stdin");
cl::opt<std::string> ExecutionConfiguration(cl::Positional,
                                            cl::desc("execution.json"),
                                            cl::Required,
                                            cl::sub(ExecutionCmd));
cl::opt<std::string>
    ExecutionModules("modules",
                     cl::desc("Explicit module resource configuration"),
                     cl::sub(ExecutionCmd));
cl::SubCommand UnpackCmd(unpack_cli::Command, unpack_cli::Help);
cl::SubCommand TranslateObjectCmd(
    "translate-object",
    "Compile canonical legacy-prefix-free x86-64 v1 REX.W full-width GPR MOV, "
    "ADD/SUB, register/immediate AND/OR/XOR, full-width register-only CMP "
    "39/3B, "
    "register/immediate CMP 81/7, 83/7, and 3D, full-width register-only TEST "
    "85, and "
    "register/immediate TEST F7/0 and A9 forms (logical and TEST flags "
    "preserve AF in the NeverD state model), terminated by C3 RET, C2 iw "
    "RET-imm16, direct-relative EB "
    "cb/E9 cd JMP, or schema-9 legacy-prefix-free traditional Jcc: JO/JNO "
    "70/71 cb or "
    "0F 80/81 cd, JB/JAE 72/73 cb or 0F 82/83 cd, JE/JNE 74/75 cb or 0F "
    "84/85 cd, JBE/JA 76/77 cb or 0F 86/87 cd, JS/JNS 78/79 cb or 0F 88/89 "
    "cd, JP/JNP 7A/7B cb or 0F 8A/8B cd, JL/JGE 7C/7D cb or 0F 8C/8D cd, "
    "and JLE/JG 7E/7F cb or 0F 8E/8F cd. Reserved F7 /1, guest memory, "
    "partial registers, legacy prefixes, redundant REX bits, "
    "JRCXZ/JECXZ/JCXZ, and LOOP/LOOPE/LOOPNE remain unpublished and fail "
    "closed. Emits an audited "
    "AArch64 relocatable object");

//===----------------------------------------------------------------------===//
// Common options (registered with all subcommands)
//===----------------------------------------------------------------------===//

cl::opt<std::string> InputFile(
    cl::Positional, cl::desc("<binary>"), cl::Required, cl::sub(PatchBytesCmd),
    cl::sub(ObjeditCmd), cl::sub(LiftCmd), cl::sub(DecompileCmd),
    cl::sub(PatchCmd), cl::sub(InfoCmd), cl::sub(LuaCmd), cl::sub(PythonCmd),
    cl::sub(WasmCmd), cl::sub(CILCmd), cl::sub(BytecodeCmd), cl::sub(BenchCmd),
    cl::sub(JavaCmd), cl::sub(IdentifyCmd), cl::sub(NECmd), cl::sub(StringsCmd),
    cl::sub(XrefsCmd), cl::sub(PathsCmd), cl::sub(CallTreeCmd),
    cl::sub(FuncsCmd), cl::sub(DisasmCmd), cl::sub(CfgCmd), cl::sub(HexCmd),
    cl::sub(ImportsCmd), cl::sub(ExportsCmd), cl::sub(SegmentsCmd),
    cl::sub(ExportCmd), cl::sub(BookmarksCmd), cl::sub(AnnotateCmd),
    cl::sub(CallGraphCmd), cl::sub(RenameCmd), cl::sub(FunctionEditsCmd),
    cl::sub(ItemsCmd), cl::sub(OperandsCmd), cl::sub(SearchCmd),
    cl::sub(SectionsCmd), cl::sub(SymbolsCmd), cl::sub(RelocsCmd),
    cl::sub(HeadersCmd), cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd),
    cl::sub(DashboardCmd), cl::sub(SymbolicCmd), cl::sub(ScanCmd),
    cl::sub(MobileCmd), cl::sub(AnalysisSectionsCmd),
    cl::sub(FastDecompileCmd));

cl::opt<std::string> SigsInput(cl::Positional, cl::desc("[binary]"),
                               cl::Optional, cl::sub(SigsCmd));

cl::opt<std::string>
    OutputFile("o", cl::sub(ObjdumpCmd), cl::sub(ObjeditCmd), cl::sub(WasmCmd),
               cl::sub(CILCmd), cl::sub(BytecodeCmd), cl::sub(SigmakerCmd),
               cl::sub(EmulateProcessCmd), cl::sub(LuaCmd), cl::sub(PythonCmd),
               cl::sub(JavaCmd), cl::desc("Output file"), cl::init(""),
               cl::sub(PatchBytesCmd), cl::sub(LiftCmd), cl::sub(DecompileCmd),
               cl::sub(PatchCmd), cl::sub(ScanCmd), cl::sub(MobileCmd),
               cl::sub(TypesCmd), cl::sub(ArchitectureCmd),
               cl::sub(FastDecompileCmd));

cl::opt<bool>
    Verbose("v", cl::desc("Verbose output"), cl::sub(LiftCmd),
            cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
            cl::sub(StringsCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
            cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
            cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
            cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
            cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
            cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
            cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
            cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd),
            cl::sub(DashboardCmd), cl::sub(SigsCmd), cl::sub(SymbolicCmd));

cl::opt<bool> InjectHello("hello",
                          cl::desc("Inject hello_world() test function"),
                          cl::sub(LiftCmd), cl::sub(DecompileCmd),
                          cl::sub(PatchCmd));

cl::opt<bool> RunNop("nop", cl::desc("Run NOP MIR pass (test pass)"),
                     cl::sub(PatchCmd));

cl::opt<bool>
    InstSubst("subst",
              cl::desc("Replace integer arithmetic with equivalent instruction "
                       "sequences (instruction substitution pass)"),
              cl::sub(PatchCmd));

cl::opt<unsigned> InstSubstRounds(
    "subst-rounds", cl::desc("Instruction substitution rounds"),
    cl::init(static_cast<int>(
        ::neverd::limits::pass::kDefaultInstructionSubstitutionRounds)),
    cl::sub(PatchCmd));

cl::opt<bool>
    ConstEnc("const-enc",
             cl::desc("Encrypt integer constants, decrypting them at run time "
                      "(constant encryption pass)"),
             cl::sub(PatchCmd));

cl::opt<bool>
    OpaquePred("opaque",
               cl::desc("Guard basic blocks behind always-true predicates "
                        "(opaque predicate pass)"),
               cl::sub(PatchCmd));

cl::opt<bool> Flatten("flatten",
                      cl::desc("Flatten control flow into a dispatcher loop "
                               "(control-flow flattening pass)"),
                      cl::sub(PatchCmd));

cl::opt<bool> BogusCF(
    "bogus",
    cl::desc("Add dead, opaque-guarded fake control-flow around each block "
             "(bogus control flow pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> IndirectBr(
    "indirect",
    cl::desc("Rewrite conditional branches into position-independent indirect "
             "branches (indirect branch pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> IndirectCall(
    "ind-call",
    cl::desc("Rewrite direct calls to defined functions into position-"
             "independent indirect calls (indirect call pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> Mba(
    "mba",
    cl::desc("Inject provably-zero mixed-boolean-arithmetic terms into integer "
             "operator results (MBA pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> IndirectGv(
    "ind-gv",
    cl::desc("Rewrite direct references to defined globals into position-"
             "independent indirect addresses (indirect global pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> ValueLaunder(
    "launder",
    cl::desc(
        "Route integer (scalar / integer-vector) values through a volatile "
        "stack slot (value-laundering pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> ConstPool(
    "const-pool",
    cl::desc(
        "Move integer constants into a read-only global pool, fetching "
        "them at run time through an opaque index (constant-pooling pass)"),
    cl::sub(PatchCmd));

cl::opt<bool> BitMask(
    "bit-mask",
    cl::desc(
        "Replace integer (scalar / integer-vector) values with the bitwise "
        "identity (x & m) | (x & ~m) using opaque masks (bit-masking pass)"),
    cl::sub(PatchCmd));

//===----------------------------------------------------------------------===//
// Debug-symbol options
//
// Registered with every subcommand that opens a binary: debug symbols name the
// functions each of them reports, not just the ones that decompile.
//===----------------------------------------------------------------------===//

cl::opt<bool> NoDebug(
    "no-debug",
    cl::desc("Ignore debug symbols and read the image alone.  Use when a "
             "companion .pdb/.map is stale or belongs to a sibling build"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd),
    cl::sub(TypesCmd));

cl::opt<bool> NoDwarf(
    "no-dwarf",
    cl::desc("Read an ELF or Mach-O image without its DWARF, from its own "
             "sections or a .dSYM or .debug file, as declining it in the "
             "workbench does.  Other debug information is still read"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));

cl::opt<bool> NoPdb(
    "no-pdb",
    cl::desc("Read a PE without the PDB it names, as declining it in the "
             "workbench does: no copy is searched for or downloaded.  A --pdb "
             "file still loads, and other debug information is still read"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));

cl::opt<bool> NoSymtab(
    "no-symtab",
    cl::desc("Read the image without its static symbol table, as if it had "
             "been stripped, as declining it in the workbench does: ELF "
             ".symtab, a PE's COFF symbol table, or the symbols a Mach-O "
             "image does not export.  The symbols dynamic linking needs are "
             "still read; an object file cannot be read so"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));

cl::opt<std::string> LoadLoader(
    "loader", cl::desc(macho_loader::cache_load::kLoaderHelp), cl::init(""),
    cl::value_desc("loader"), cl::sub(LiftCmd), cl::sub(DecompileCmd),
    cl::sub(PatchCmd), cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd),
    cl::sub(PathsCmd), cl::sub(CallTreeCmd), cl::sub(FuncsCmd),
    cl::sub(DisasmCmd), cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
    cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
    cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
    cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
    cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
    cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
    cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd), cl::sub(DashboardCmd),
    cl::sub(SigsCmd), cl::sub(SymbolicCmd), cl::sub(ScanCmd),
    cl::sub(FastDecompileCmd));
cl::opt<bool> ListCacheImages(macho_loader::cache_load::kImagesOption,
                              cl::desc(macho_loader::cache_load::kImagesHelp),
                              cl::sub(InfoCmd));

cl::opt<std::string> LoadCacheImage(
    macho_loader::cache_load::kImageOption,
    cl::desc(macho_loader::cache_load::kImageHelp),
    cl::value_desc(macho_loader::cache_load::kImageValue), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadMachOSlice(
    "macho-slice",
    cl::desc("Slice of a universal Mach-O file to read, by the architecture "
             "its header names (arm64, arm64e, x86_64); the default reads the "
             "host's, else the first that reads"),
    cl::init(""), cl::value_desc("arch"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadArchiveMember(
    "archive-member",
    cl::desc("Member of a static library to read, by its name, or by its id "
             "(ar.member.0x...) where two members share a name; the default "
             "reads the library's only object file. For a Mach-O file set, "
             "as a kernel collection is, also in an Image4 payload, the image "
             "to read, by its id"),
    cl::init(""), cl::value_desc("member"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadHybridView(
    "hybrid-view",
    cl::desc("View of a hybrid PE image, ARM64EC or ARM64X, to read: x64 "
             "reads the code an x64 process runs; the default reads its "
             "ARM64 and ARM64EC code"),
    cl::init(""), cl::value_desc("view"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadProcessor(
    "processor", cl::desc(kRawProcessorHelp), cl::init(""),
    cl::value_desc("processor"), cl::sub(LiftCmd), cl::sub(DecompileCmd),
    cl::sub(PatchCmd), cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd),
    cl::sub(PathsCmd), cl::sub(CallTreeCmd), cl::sub(FuncsCmd),
    cl::sub(DisasmCmd), cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
    cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
    cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
    cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
    cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
    cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
    cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd), cl::sub(DashboardCmd),
    cl::sub(SigsCmd), cl::sub(SymbolicCmd), cl::sub(ScanCmd),
    cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadPlatform(
    "platform",
    cl::desc("Platform whose conventions a binary file's code follows: "
             "\"auto\" reads it from the code, or \"sysv\", \"windows\" or "
             "\"darwin\""),
    cl::init(""), cl::value_desc("platform"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string>
    LoadBase("load-base", cl::desc("Address a binary file maps at (hex)"),
             cl::init(""), cl::value_desc("address"), cl::sub(LiftCmd),
             cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
             cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
             cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
             cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
             cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
             cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
             cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
             cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
             cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
             cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd),
             cl::sub(DashboardCmd), cl::sub(SigsCmd), cl::sub(SymbolicCmd),
             cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string> LoadOffset(
    "load-offset",
    cl::desc("Where in a binary file the mapped bytes start (hex)"),
    cl::init(""), cl::value_desc("offset"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::opt<std::string>
    LoadSize("load-size",
             cl::desc("How many bytes of a binary file to map (hex; the rest "
                      "of the file when absent)"),
             cl::init(""), cl::value_desc("size"), cl::sub(LiftCmd),
             cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
             cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
             cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
             cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
             cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
             cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
             cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
             cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
             cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
             cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd),
             cl::sub(DashboardCmd), cl::sub(SigsCmd), cl::sub(SymbolicCmd),
             cl::sub(ScanCmd), cl::sub(FastDecompileCmd));
cl::list<std::string> LoadEntries(
    "load-entry",
    cl::desc("Entry address of a binary file (hex). Repeat for additional "
             "68000 functions. The first is the execution start"),
    cl::value_desc("address"), cl::sub(LiftCmd), cl::sub(DecompileCmd),
    cl::sub(PatchCmd), cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd),
    cl::sub(PathsCmd), cl::sub(CallTreeCmd), cl::sub(FuncsCmd),
    cl::sub(DisasmCmd), cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
    cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
    cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
    cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
    cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
    cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
    cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd), cl::sub(DashboardCmd),
    cl::sub(SigsCmd), cl::sub(SymbolicCmd), cl::sub(ScanCmd),
    cl::sub(FastDecompileCmd));

cl::opt<bool> LoadVectors(
    "load-vectors",
    cl::desc("Read an initial 68000 system vector table with --loader=binary "
             "--processor=m68k. Use its reset PC unless --load-entry is given"),
    cl::init(false), cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(FastDecompileCmd));

cl::list<std::string> ARMFunctionModeHints(
    arm_mode_cli::Option, cl::desc(arm_mode_cli::Description),
    cl::value_desc(arm_mode_cli::ValueDescription), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<std::string> PdbFile(
    "pdb",
    cl::desc("Load symbols from this .pdb instead of searching beside the "
             "binary.  Failing to read it is an error, not a fallback"),
    cl::init(""), cl::value_desc("file"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(TypesCmd));

cl::opt<bool> PdbUnverified(
    "pdb-unverified",
    cl::desc("Use the --pdb file for analysis when the PE records no CodeView "
             "identity to verify it against.  Its machine, section layout and "
             "any identity the PE does record must still match"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(TypesCmd));

cl::opt<std::string> SymbolPathOption(
    "symbol-path",
    cl::desc("Search these directories and symbol stores for the PDB a PE "
             "names, in _NT_SYMBOL_PATH syntax (srv*<store>*<server>;<dir>), "
             "instead of _NT_SYMBOL_PATH or the user's symbol cache.  Servers "
             "are not contacted"),
    cl::value_desc("path"), cl::sub(LiftCmd), cl::sub(DecompileCmd),
    cl::sub(PatchCmd), cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd),
    cl::sub(PathsCmd), cl::sub(CallTreeCmd), cl::sub(FuncsCmd),
    cl::sub(DisasmCmd), cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd),
    cl::sub(ExportsCmd), cl::sub(SegmentsCmd), cl::sub(ExportCmd),
    cl::sub(BookmarksCmd), cl::sub(AnnotateCmd), cl::sub(CallGraphCmd),
    cl::sub(RenameCmd), cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd),
    cl::sub(OperandsCmd), cl::sub(SearchCmd), cl::sub(SectionsCmd),
    cl::sub(SymbolsCmd), cl::sub(RelocsCmd), cl::sub(HeadersCmd),
    cl::sub(EntryPointsCmd), cl::sub(SwitchesCmd), cl::sub(DashboardCmd),
    cl::sub(SigsCmd), cl::sub(SymbolicCmd), cl::sub(ScanCmd),
    cl::sub(TypesCmd));

cl::opt<bool> DownloadSymbols(
    "download-symbols",
    cl::desc("Download the PDB a PE names from the symbol servers of the "
             "search path (--symbol-path, _NT_SYMBOL_PATH, or Microsoft's "
             "public server) into their store when no copy here matches.  "
             "Only the PDB's name and build identity are sent"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd), cl::sub(TypesCmd));

cl::opt<std::string> MapFile(
    "map",
    cl::desc("Load symbols from this linker .map (MSVC, lld, GNU ld, or "
             "ld64) instead of the one beside the binary.  A PDB or DWARF "
             "outranks its names, which fill only what they leave unnamed, "
             "unless --no-pdb or --no-dwarf declines it; a MAP of another "
             "build is refused"),
    cl::init(""), cl::value_desc("file"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<std::string> IDADatabaseFile(
    "ida-database",
    cl::desc("Name functions from this IDA 9 database (.i64), read without "
             "IDA, once its record of its input's SHA-256 is this file's.  A "
             "PDB, DWARF or MAP outranks its names, which fill only what they "
             "leave unnamed; nothing is saved"),
    cl::init(""), cl::value_desc("file"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<bool> MapUnchecked(
    "map-unchecked",
    cl::desc("Load the --map file even when what it records contradicts the "
             "image: another build stamp, a section placed elsewhere, or "
             "functions outside the image's code"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<bool> NoMap(
    "no-map",
    cl::desc("Read the image without the linker MAP beside it, as declining "
             "it in the workbench does.  A --map file still loads"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
    cl::sub(InfoCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<std::string> DwarfFile(
    "dwarf",
    cl::desc("Read the DWARF of an ELF or Mach-O image from this file instead "
             "of finding it: a split .debug file, an unstripped copy of the "
             "image, or a .dSYM bundle.  Its machine and any build ID or UUID "
             "must be the image's"),
    cl::init(""), cl::value_desc("file"), cl::sub(LiftCmd),
    cl::sub(DecompileCmd), cl::sub(PatchCmd), cl::sub(InfoCmd),
    cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd), cl::sub(HexCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(ExportCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(SymbolicCmd), cl::sub(ScanCmd));

cl::opt<bool> NoOpt("no-opt", cl::desc("Skip LLVM optimization passes"),
                    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(PatchCmd),
                    cl::sub(CfgCmd));

cl::opt<size_t> MaxFunc("max-func", cl::desc("Limit to first N functions"),
                        cl::init(::neverd::limits::cli::kDefaultMaxFunc),
                        cl::sub(LiftCmd), cl::sub(DecompileCmd),
                        cl::sub(PatchCmd), cl::sub(MobileCmd),
                        cl::sub(ExportCmd), cl::sub(BenchCmd));

//===----------------------------------------------------------------------===//
// Lift-specific options
//===----------------------------------------------------------------------===//

cl::opt<bool> DumpLow("dump-low", cl::desc("Dump LowIR"), cl::sub(LiftCmd));
cl::opt<bool> DumpMed("dump-med", cl::desc("Dump MedIR"), cl::sub(LiftCmd));
cl::opt<bool> DumpHigh("dump-high", cl::desc("Dump HighIR"), cl::sub(LiftCmd));

//===----------------------------------------------------------------------===//
// Decompile-specific options
//===----------------------------------------------------------------------===//

cl::opt<bool> LlvmRoute("llvm",
                        cl::desc("Emit C from LLVM IR instead of HighIR"),
                        cl::sub(DecompileCmd), cl::sub(ExportCmd),
                        cl::sub(BytecodeCmd));

cl::opt<std::string> SupportDir(
    "support-dir",
    cl::desc("Write the files of NeverD's C support library that the "
             "output's neverd.support note names into this directory"),
    cl::value_desc("dir"), cl::sub(DecompileCmd));

cl::opt<std::string> X64Continuation(
    "x64-continuation",
    cl::desc("Export explicit x64 state C from a request JSON; --func selects "
             "one paged return-stack entry"),
    cl::value_desc("path"), cl::sub(DecompileCmd));
cl::opt<std::string> X64XbeginObservation(
    "x64-xbegin-observation",
    cl::desc(
        "Use a saved GDB or QEMU XBEGIN observation with --x64-continuation"),
    cl::value_desc("path"), cl::sub(DecompileCmd));
cl::opt<std::string> X86LegacySource(
    "x86-legacy-source",
    cl::desc(
        "Export protected i386 original-byte C dispatch using a request JSON"),
    cl::value_desc("path"), cl::sub(DecompileCmd));
cl::opt<std::string>
    ContinuationReport("continuation-report",
                       cl::desc("Write the exact instruction and state "
                                "manifest for explicit state source"),
                       cl::value_desc("path"), cl::sub(DecompileCmd));

cl::opt<bool> Devirtualize(
    "devirtualize",
    cl::desc("Recover an x64 interpreter (experimental; requires --func)"),
    cl::sub(DecompileCmd));
cl::opt<std::string> OriginalCallState(
    "original-call-state",
    cl::desc("Read one original Win64 stack operand from pre-CALL V6 state"),
    cl::value_desc("v6|v6-window"), cl::sub(DecompileCmd), cl::sub(ExportCmd));
cl::opt<bool> SourceSymbolic(
    "symbolic-simplify",
    cl::desc("Symbolically simplify the source: the function --func selects, "
             "or else every function"),
    cl::sub(DecompileCmd));
cl::opt<bool>
    StackLayout("stack-layout",
                cl::desc("Show the complete generated stack layout in C text "
                         "(default: compact locals, also with --llvm)"),
                cl::sub(DecompileCmd));
cl::opt<bool> StackOffsetNames(
    "stack-offset-names",
    cl::desc("Name standalone stack locals by entry-SP displacement "
             "(local_HEX below, entry_HEX at or above; requires --func)"),
    cl::sub(DecompileCmd));
cl::opt<bool> StackFrameInfo(
    "stack-frame-info",
    cl::desc("Inspect entry-relative stack offsets and emit a reusable JSON "
             "policy (requires --func)"),
    cl::sub(DecompileCmd));
cl::opt<std::string> StackFrameFile(
    "stack-frame",
    cl::desc("Apply stack variables and SP corrections from a JSON policy "
             "(requires --func and C output)"),
    cl::value_desc("path"), cl::sub(DecompileCmd));
cl::opt<std::string>
    SourceLLVMLevel("llvm-opt",
                    cl::desc("LLVM C optimization: basic, O0, O1, O2, O3 or "
                             "custom (default O2; requires --func --llvm)"),
                    cl::init("O2"), cl::sub(DecompileCmd));
cl::opt<bool> SourceLLVMControlFlow(
    "llvm-control-flow",
    cl::desc("Recover LLVM source control flow (default true; requires --func "
             "--llvm)"),
    cl::init(true), cl::sub(DecompileCmd));
cl::list<std::string> SourceLLVMPasses(
    "llvm-passes",
    cl::desc("Custom scalar passes: instcombine,early-cse,simplifycfg,dce"),
    cl::CommaSeparated, cl::sub(DecompileCmd));
cl::opt<bool> VMMachineState(
    "vm-machine-state",
    cl::desc(
        "Explicit x64 state ABI; normal nonfaulting CPL3 execution, CET off"),
    cl::sub(DecompileCmd));
cl::opt<std::string> VMMachineSourceABI(
    "vm-source-abi",
    cl::desc("Machine source storage: scalar, queries or xmm (requires "
             "--vm-machine-state)"),
    cl::init("scalar"), cl::sub(DecompileCmd));
cl::list<std::string> VMControlRegisters(
    "vm-control",
    cl::desc("Full GPR used to separate interpreter contexts (repeatable)"),
    cl::ZeroOrMore, cl::sub(DecompileCmd));
cl::list<std::string> VMControlFrameSlots(
    "vm-control-stack",
    cl::desc("Entry-RSP-relative context slot offset:bytes (repeatable)"),
    cl::ZeroOrMore, cl::sub(DecompileCmd));
cl::list<std::string> VMProducerHints(
    "vm-producer-hint",
    cl::desc("Candidate address:r|s:offset:bytes:bit-mask (repeatable; "
             "does not assume a value or path)"),
    cl::ZeroOrMore, cl::sub(DecompileCmd));
cl::list<std::string> VMPartitionHints(
    "vm-partition-hint",
    cl::desc("Candidate address:register-bank-offset:bytes (repeatable; "
             "each incoming edge proves every case)"),
    cl::ZeroOrMore, cl::sub(DecompileCmd));
cl::opt<unsigned>
    VMMaxNodes("vm-max-nodes", cl::desc("Recovery node budget"),
               cl::init(::neverd::limits::cli::kDefaultVMMaxNodes),
               cl::sub(DecompileCmd));
cl::opt<unsigned>
    VMMaxContexts("vm-max-contexts", cl::desc("Contexts per native address"),
                  cl::init(::neverd::limits::cli::kDefaultVMMaxContexts),
                  cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxRefinements(
    "vm-max-refinements",
    cl::desc("Control-state refinement rounds (positive; default: 16)"),
    cl::value_desc("count"), cl::init("16"), cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxFields(
    "vm-max-fields",
    cl::desc(
        "Total manual and discovered control fields (positive; default: 16)"),
    cl::value_desc("count"), cl::init("16"), cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxQueries(
    "vm-max-queries",
    cl::desc("Cumulative recovery solver queries (positive; default: 4096)"),
    cl::value_desc("count"), cl::init("4096"), cl::sub(DecompileCmd));
cl::opt<std::string> VMChainTransfers(
    "vm-chain-transfers",
    cl::desc("Proved singleton transfers per recovery node (0 disables)"),
    cl::value_desc("count"), cl::init("0"), cl::sub(DecompileCmd));
cl::opt<std::string> VMChainVisits(
    "vm-chain-visits",
    cl::desc("Visits per native destination in a chain (0 adds no cap; "
             "stop-at-repeat takes precedence)"),
    cl::value_desc("count"), cl::init("0"), cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxEvaluations(
    "vm-max-evaluations",
    cl::desc("Cumulative recovery node evaluations (positive; default: 16384)"),
    cl::value_desc("count"), cl::init("16384"), cl::sub(DecompileCmd));
cl::opt<bool> VMChainStopAtRepeat(
    "vm-chain-stop-at-repeat",
    cl::desc("End chains at repeated destinations (may lose correlations)"),
    cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxDiscoveryVisits(
    "vm-max-discovery-visits",
    cl::desc("Cumulative control dependency visits (positive; default: 65536)"),
    cl::value_desc("count"), cl::init("65536"), cl::sub(DecompileCmd));
cl::opt<std::string> VMEntryFrame(
    "vm-entry-frame",
    cl::desc(
        "Unchecked nonwrapping entry-RSP offsets for machine-state recovery"),
    cl::value_desc("begin:end"), cl::sub(DecompileCmd));
cl::opt<std::string> VMMaxSymbolicNodes(
    "vm-max-symbolic-nodes",
    cl::desc("Per-node recovery symbolic DAG budget (default: 262144)"),
    cl::value_desc("count"), cl::init("262144"), cl::sub(DecompileCmd));
cl::opt<std::string> VMEntryAlignment(
    "vm-entry-alignment",
    cl::desc("Checked entry-RSP congruence for machine-state recovery"),
    cl::value_desc("alignment:residue"), cl::sub(DecompileCmd));
cl::opt<bool> VMExternalStoresDisjointFrame(
    "vm-external-stores-disjoint-frame",
    cl::desc(
        "Assume external STORE extents avoid --vm-entry-frame (unchecked)"),
    cl::init(false), cl::sub(DecompileCmd));
cl::opt<bool> VMNoControlDiscovery(
    "vm-no-control-discovery",
    cl::desc("Disable automatic recovery control-state discovery"),
    cl::init(false), cl::sub(DecompileCmd));
cl::opt<bool> VMProveStoreReturnSeparation(
    "vm-prove-store-return-separation",
    cl::desc("Prove each store avoids return and retained frame cells"),
    cl::sub(DecompileCmd));
cl::opt<bool> VMProveStoreFrameSeparation(
    "vm-prove-store-frame-separation",
    cl::desc("Prove store separation from declared frame and absolute cells"),
    cl::sub(DecompileCmd));
cl::opt<uint64_t>
    VMMaxOperations("vm-max-operations", cl::desc("Recovery operation budget"),
                    cl::init(::neverd::limits::cli::kDefaultVMMaxOperations),
                    cl::sub(DecompileCmd));
cl::opt<std::string>
    VMRecoveryReport("recovery-report",
                     cl::desc("Write local recovery evidence JSON"),
                     cl::sub(DecompileCmd));

cl::opt<neverd_output_language_t>
    OutputLanguage("language", cl::desc("Output source language"),
                   cl::ValuesClass({
#define NEVERD_OUTPUT_LANGUAGE(NAME, VALUE, SPELLING, DISPLAY_NAME)            \
  clEnumValN(NEVERD_OUTPUT_##NAME, SPELLING, DISPLAY_NAME " source"),
#include "neverd/OutputLanguages.def"
                   }),
                   cl::init(NEVERD_OUTPUT_C), cl::sub(DecompileCmd));

cl::opt<bool> InlineAssembly(
    "inline-asm",
    cl::desc("Read native instructions inside the function signature (Go: "
             "comment block). Defaults to the function's language; use "
             "--language=c to force C. Not for recompilation"),
    cl::sub(DecompileCmd));
cl::opt<std::string> AssemblySyntax(
    "asm-syntax",
    cl::desc("x86 spelling for --inline-asm (auto: AT&T for ELF and Mach-O, "
             "Intel otherwise)"),
    cl::init("auto"), cl::value_desc("auto|intel|att"), cl::sub(DecompileCmd));

cl::opt<evm::Hardfork> EVMHardfork("evm-hardfork", cl::desc("EVM hardfork"),
                                   cl::ValuesClass({
#define EVM_HARDFORK(NAME, SPELLING)                                           \
  clEnumValN(evm::Hardfork::NAME, SPELLING, SPELLING),
#define EVM_HARDFORK_ALIAS(SPELLING, NAME)                                     \
  clEnumValN(evm::Hardfork::NAME, SPELLING, SPELLING),
#define EVM_HARDFORK_LATEST(NAME, SPELLING)                                    \
  clEnumValN(evm::Hardfork::NAME, SPELLING, SPELLING),
#include "neverd/evm/bytecode/EVMHardforks.def"
                                   }),
                                   cl::init(evm::Hardfork::Latest),
                                   cl::sub(LiftCmd), cl::sub(DecompileCmd),
                                   cl::sub(DisasmCmd), cl::sub(CfgCmd));

cl::opt<bool> EVMRelaxed(
    "evm-relaxed",
    cl::desc("Keep unknown/inactive EVM opcodes as explicit fault nodes"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd), cl::sub(DisasmCmd),
    cl::sub(CfgCmd));

cl::opt<sbf::Version> SBFVersion("sbf-version", cl::desc("Solana SBF version"),
                                 cl::ValuesClass({
#define SBF_VERSION_AUTO(NAME, SPELLING, DISPLAY_NAME)                         \
  clEnumValN(sbf::Version::NAME, SPELLING, DISPLAY_NAME),
#define SBF_VERSION(NAME, ELF_FLAGS, SPELLING, DISPLAY_NAME, FEATURES, STATUS) \
  clEnumValN(sbf::Version::NAME, SPELLING, DISPLAY_NAME),
#include "neverd/sbf/image/SBFVersions.def"
                                 }),
                                 cl::init(sbf::Version::Auto), cl::sub(LiftCmd),
                                 cl::sub(DecompileCmd));

cl::opt<bool> SBFRelaxed(
    "sbf-relaxed",
    cl::desc(
        "Keep invalid or version-inactive SBF instructions as fault nodes"),
    cl::sub(LiftCmd), cl::sub(DecompileCmd));

cl::opt<std::string>
    SBFIdl("sbf-idl",
           cl::desc("Anchor IDL JSON file naming this program's instructions"),
           cl::value_desc("path"), cl::sub(LiftCmd), cl::sub(DecompileCmd));

// Which chain, when, under which loader, and for what. None of these are in
// the program file, and each of them changes the answer: a gate that is on for
// one cluster is off for another, a loader decides the shape of the input
// buffer, and a syscall the runtime keeps honouring can be one no new program
// may use.
cl::opt<sbf::Cluster> SBFCluster("sbf-cluster",
                                 cl::desc("Solana cluster to describe against"),
                                 cl::ValuesClass({
#define SBF_CLUSTER(ID, NAME, ACTIVATES_EVERYTHING, SUMMARY)                   \
  clEnumValN(sbf::Cluster::ID, NAME, SUMMARY),
#include "neverd/sbf/runtime/SBFRuntimeFeatures.def"
                                 }),
                                 cl::init(sbf::Cluster::MainnetBeta),
                                 cl::sub(LiftCmd), cl::sub(DecompileCmd));

cl::opt<uint64_t> SBFSlot(
    "sbf-slot",
    cl::desc("Slot to describe against; gates activated after it count as off"),
    cl::value_desc("slot"), cl::init(sbf::kCurrentSlot), cl::sub(LiftCmd),
    cl::sub(DecompileCmd));

cl::opt<sbf::Loader> SBFLoader("sbf-loader",
                               cl::desc("Loader that owns the program"),
                               cl::ValuesClass({
#define SBF_LOADER(ID, NAME, KNOWN_ADDRESS, ACCOUNT_ABI, DEPLOYS, EXECUTES,    \
                   SUMMARY)                                                    \
  clEnumValN(sbf::Loader::ID, NAME, SUMMARY),
#include "neverd/sbf/runtime/SBFLoaders.def"
                               }),
                               cl::init(sbf::Loader::V3), cl::sub(LiftCmd),
                               cl::sub(DecompileCmd));

cl::opt<sbf::RuntimePurpose>
    SBFPurpose("sbf-purpose",
               cl::desc("Whether to answer for running or for deploying"),
               cl::ValuesClass({
#define SBF_RUNTIME_PURPOSE(ID, NAME, SUMMARY)                                 \
  clEnumValN(sbf::RuntimePurpose::ID, NAME, SUMMARY),
#include "neverd/sbf/runtime/SBFRuntimeFeatures.def"
               }),
               cl::init(sbf::RuntimePurpose::Execution), cl::sub(LiftCmd),
               cl::sub(DecompileCmd));

//===----------------------------------------------------------------------===//
// Strings-specific options
//===----------------------------------------------------------------------===//

cl::opt<unsigned>
    MinStrLen("min-len",
              cl::desc("Minimum string length in display "
                       "columns; a wide East Asian character "
                       "counts two"),
              cl::init(static_cast<int>(
                  ::neverd::limits::support::kDefaultStringMinLength)),
              cl::sub(StringsCmd));
cl::list<std::string> StringEncodings(
    "encodings",
    cl::desc("Encodings to search, comma separated: ascii, utf-8, utf-16le, "
             "utf-16be, utf-32le, utf-32be and code pages (default ascii, "
             "utf-8, utf-16le, utf-32le, gbk, big5, shift_jis, euc-kr and "
             "windows-1252)"),
    cl::CommaSeparated, cl::value_desc("names"), cl::sub(StringsCmd));
cl::opt<std::string> StringCodePage(
    "code-page",
    cl::desc("Read C strings that are not UTF-8 in this code page first, so "
             "that it wins where other code pages read them too: gbk, big5, "
             "shift_jis, euc-kr, windows-1250 to windows-1258, iso-8859-2, "
             "iso-8859-5, iso-8859-7, koi8-r, koi8-u or ibm866"),
    cl::init(""), cl::value_desc("name"), cl::sub(StringsCmd));
cl::opt<bool> StringRefs(
    "refs",
    cl::desc("List the instructions that refer to the strings, reading a "
             "reference into a string from the character it reaches"),
    cl::sub(StringsCmd));
cl::opt<std::string> StringFilter(
    "filter",
    cl::desc("Keep the strings or references whose text contains this, "
             "ignoring the case of ASCII letters"),
    cl::init(""), cl::value_desc("text"), cl::sub(StringsCmd));

//===----------------------------------------------------------------------===//
// Types-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    TypesInput(cl::Positional,
               cl::desc("<binary>: the program whose types to show; without "
                        "one, --data-model converts --declare files alone"),
               cl::init(""), cl::sub(TypesCmd));
cl::opt<std::string> TypesDataModel(
    "data-model",
    cl::desc("Without a binary, lay the --declare files out for LLP64 "
             "(Windows x64), LP64 or ILP32"),
    cl::init(""), cl::value_desc("model"), cl::sub(TypesCmd));
cl::opt<std::string> TypesRecordABI(
    "record-abi",
    cl::desc("With --data-model, lay records out as microsoft, mingw-x64, "
             "mingw-x86, itanium, apple-arm64, i386-sysv, android-i386 or "
             "aapcs32 compilers do (default: the data model's: Itanium's for "
             "LP64, Microsoft's otherwise)"),
    cl::init(""), cl::value_desc("abi"), cl::sub(TypesCmd));
cl::opt<bool> TypesKeepGoing(
    "keep-going",
    cl::desc("Keep the C and C++ declarations that read when others do not, "
             "each problem reported as a warning"),
    cl::sub(TypesCmd));
cl::opt<bool> TypesPrototypes(
    "prototypes",
    cl::desc("With --all, follow the types with the function prototypes "
             "(C and C++)"),
    cl::sub(TypesCmd));
cl::list<std::string>
    TypeNames("type",
              cl::desc("Render this local type, with every type it needs "
                       "unless --alone; repeat for more.  Without --type or "
                       "--all, list the types"),
              cl::value_desc("name"), cl::sub(TypesCmd));
cl::opt<bool> TypesAll("all",
                       cl::desc("Render every local type as one unit that "
                                "compiles"),
                       cl::sub(TypesCmd));
cl::opt<bool> TypesAlone("alone",
                         cl::desc("Render each --type alone, for reading"),
                         cl::sub(TypesCmd));
cl::opt<bool> TypesLayout(
    "layout",
    cl::desc("Lay each --type out member by member: offsets, sizes, bits and "
             "the padding between"),
    cl::sub(TypesCmd));
cl::opt<std::string> TypesBTFBase(
    "btf-base",
    cl::desc("Read a Linux module's split BTF with its exact build kernel"),
    cl::value_desc("kernel"), cl::sub(TypesCmd));
cl::opt<std::string>
    TypesFilter("filter",
                cl::desc("List the types whose name contains this, ignoring "
                         "the case of ASCII letters"),
                cl::init(""), cl::value_desc("text"), cl::sub(TypesCmd));
cl::opt<std::string> TypesOrigin(
    "origin",
    cl::desc("List the types of one origin: pdb, dwarf, btf, header "
             "(a header library NeverD ships) or user "
             "(--declare)"),
    cl::init(""), cl::value_desc("origin"), cl::sub(TypesCmd));
cl::opt<std::string>
    TypesLanguage("lang",
                  cl::desc("Render as c, cpp, rust, go, python, javascript "
                           "or lua (default c)"),
                  cl::init("c"), cl::value_desc("language"), cl::sub(TypesCmd));
cl::opt<std::string> TypesSpelling(
    "spelling",
    cl::desc("Spell builtins as portable, exact widths (uint32_t, u32, "
             "uint32, ctypes.c_uint32, number), every language's default; as "
             "windows (ULONG; in Rust, Go, Python, JavaScript and Lua aliases "
             "of exact widths, as wdk-sys declares them), or in C and C++ as "
             "keywords (unsigned long)"),
    cl::init(""), cl::value_desc("style"), cl::sub(TypesCmd));
cl::opt<bool> TypesAsserts(
    "asserts",
    cl::desc("Follow each record with checks of its size and offsets the "
             "compiler verifies, that Python's ctypes do as the module runs, "
             "or that each JavaScript or Lua accessor stays within its "
             "record"),
    cl::sub(TypesCmd));
cl::opt<std::string> TypesSystemLibrary(
    "system-library",
    cl::desc("In C and C++, take the types and prototypes of this library of "
             "a system's headers (linux-x64, android-arm, musl-x86, ...) from "
             "those headers where the compiler has them, and define them only "
             "where it does not, or none; by default a program's own, and "
             "none for --declare files"),
    cl::init(""), cl::value_desc("library"), cl::sub(TypesCmd));
cl::opt<bool> TypesHeaderPragmas(
    "header-pragmas",
    cl::desc("In C and C++, put each type after the system header that "
             "declares it (#pragma neverd_header), as the libraries NeverD "
             "ships keep it"),
    cl::sub(TypesCmd));
cl::opt<bool> TypesLibraries(
    "libraries",
    cl::desc("List the type libraries the program's types join, in the order "
             "they join, then the others whose records lay out as the "
             "program's, as the workbench's Type libraries window (Shift+F11) "
             "does"),
    cl::sub(TypesCmd));
cl::list<std::string> TypesAddLibrary(
    "add-library",
    cl::desc("Join this type library to the program's types, one whose "
             "records lay out as the program's, or take back one of the "
             "program's left out; the project keeps the choice"),
    cl::value_desc("library"), cl::sub(TypesCmd));
cl::list<std::string> TypesRemoveLibrary(
    "remove-library",
    cl::desc("Leave this type library out of the program's types, or take "
             "back one added; the project keeps the choice"),
    cl::value_desc("library"), cl::sub(TypesCmd));
cl::opt<bool>
    TypesDecimalOffsets("decimal-offsets",
                        cl::desc("Show offsets in decimal rather than hex"),
                        cl::sub(TypesCmd));
cl::list<std::string> TypesDeclare(
    "declare",
    cl::desc("Add the types this file declares first: C (.h, .c), C++ (.hpp, "
             ".cpp), Rust (.rs) or Go (.go); repeat for more"),
    cl::value_desc("file"), cl::sub(TypesCmd));
cl::opt<bool> TypesMergePrototypes(
    "merge-prototypes",
    cl::desc("Convert independent --declare providers: import only missing "
             "prototypes from later files and prefix conflicting types with "
             "their file stems; requires --data-model without a binary"),
    cl::sub(TypesCmd));
cl::list<std::string> TypesImportPrototypes(
    "import-prototype",
    cl::desc("With --merge-prototypes and exactly two --declare files, import "
             "only this prototype from the second file; repeat for more"),
    cl::value_desc("name"), cl::sub(TypesCmd));
cl::opt<bool>
    TypesSave("save",
              cl::desc("Persist --declare types in the binary's project for "
                       "later CLI commands and the GUI"),
              cl::sub(TypesCmd));
cl::opt<bool>
    TypesSaveDeclarations("save-declarations",
                          cl::desc("Same as --save: persist --declare types"),
                          cl::sub(TypesCmd));
cl::opt<bool> TypesNoOffsets("no-offsets",
                             cl::desc("Leave out the offset comments"),
                             cl::sub(TypesCmd));
cl::opt<bool> TypesFit(
    "fit",
    cl::desc("Rank the structures and unions a pointer may point at by how "
             "the accesses through it land on their members: those the "
             "instruction --at makes through its pointer in --func, or "
             "--func makes through its parameter --param, and each --access"),
    cl::sub(TypesCmd));
cl::opt<std::string>
    TypesFunc("func",
              cl::desc("With --fit --at or --param, the function the "
                       "instruction is in or the parameter is of: its name or "
                       "entry address (hex)"),
              cl::init(""), cl::value_desc("function"), cl::sub(TypesCmd));
cl::opt<int> TypesParam(
    "param",
    cl::desc("With --fit, the parameter of --func, from 0 as its declaration "
             "lists it, whose accesses the types are ranked by"),
    cl::init(::neverd::limits::cli::kDefaultTypesParam),
    cl::value_desc("index"), cl::sub(TypesCmd));
cl::opt<std::string>
    TypesAt("at",
            cl::desc("With --fit, the instruction (hex) whose memory "
                     "operand's pointer the accesses go through"),
            cl::init(""), cl::value_desc("address"), cl::sub(TypesCmd));
cl::list<std::string> TypesAccess(
    "access",
    cl::desc("With --fit, an access through the pointer: offset:size or "
             "offset:size:read|write|address (size 0), numbers in hex with "
             "0x or decimal; repeat for more"),
    cl::value_desc("access"), cl::sub(TypesCmd));
cl::opt<std::string> TypesMatch(
    "match",
    cl::desc("With --fit, keep the types whose name, or a typedef's, "
             "matches this as an editor's quick open matches; Type.member "
             "and .member match member paths too"),
    cl::init(""), cl::value_desc("text"), cl::sub(TypesCmd));
cl::opt<unsigned>
    TypesLimit("limit",
               cl::desc("With --fit, show at most this many "
                        "types (default 10)"),
               cl::init(::neverd::limits::cli::kDefaultTypesLimit),
               cl::sub(TypesCmd));
cl::opt<std::string> TypesMember(
    "member",
    cl::desc("With one --type, where an access of offset[:size] bytes lands "
             "among its members, as a structure offset names it"),
    cl::init(""), cl::value_desc("offset[:size]"), cl::sub(TypesCmd));

//===----------------------------------------------------------------------===//
// Xrefs-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    XrefAddr("addr",
             cl::desc("Target: a function or import name, or a hex address"),
             cl::Required, cl::sub(XrefsCmd));
cl::opt<XrefSourceKind> XrefSource(
    "source", cl::desc("Where the references come from"),
    cl::values(clEnumValN(XrefSourceKind::Direct, "direct",
                          "What each instruction states, without analysis, "
                          "as the GUI lists them (default)"),
               clEnumValN(XrefSourceKind::IR, "ir",
                          "The constants of the analyzed IR")),
    cl::init(XrefSourceKind::Direct), cl::sub(XrefsCmd));

//===----------------------------------------------------------------------===//
// Funcs/Disasm/Cfg/Hex options
//===----------------------------------------------------------------------===//

cl::opt<std::string> DisasmFunc("func",
                                cl::desc("Function name or address (hex)"),
                                cl::sub(DisasmCmd), cl::sub(CfgCmd),
                                cl::sub(SymbolicCmd));

cl::opt<bool>
    DisasmAnnotate("annotate",
                   cl::desc("Show resolved address references as comments"),
                   cl::sub(DisasmCmd));

cl::opt<std::string>
    HexAddr("addr",
            cl::desc("Start: a function or import name, or a hex address"),
            cl::init(""), cl::sub(HexCmd));

cl::opt<unsigned> HexSize("size", cl::desc("Number of bytes"),
                          cl::init(::neverd::limits::cli::kDefaultHexSize),
                          cl::sub(HexCmd));
cl::opt<std::string> HexTextEncoding(
    "text-encoding",
    cl::desc("Read the text column in this encoding, such as utf-8, "
             "utf-16le or gbk (default ASCII)"),
    cl::init(""), cl::value_desc("name"), cl::sub(HexCmd));

cl::opt<bool> CfgDot("dot", cl::desc("Output in DOT format"), cl::sub(CfgCmd));

cl::opt<std::string> CfgSvg("svg", cl::desc("Output CFG as SVG file"),
                            cl::init(""), cl::sub(CfgCmd));

cl::opt<unsigned>
    SymbolicMaxPaths("max-paths", cl::desc("Maximum reachable paths to report"),
                     cl::init(::neverd::limits::cli::kDefaultSymbolicMaxPaths),
                     cl::sub(SymbolicCmd));

cl::opt<unsigned>
    SymbolicMaxSteps("max-steps",
                     cl::desc("Maximum operations along each path"),
                     cl::init(::neverd::limits::cli::kDefaultSymbolicMaxSteps),
                     cl::sub(SymbolicCmd));

cl::opt<unsigned> SymbolicMaxBlockVisits(
    "max-block-visits", cl::desc("Maximum visits to one block per path"),
    cl::init(::neverd::limits::cli::kDefaultSymbolicMaxBlockVisits),
    cl::sub(SymbolicCmd));

cl::opt<bool> SymbolicExpressions(
    "expressions", cl::desc("Include path predicates and unresolved targets"),
    cl::sub(SymbolicCmd));

//===----------------------------------------------------------------------===//
// Memory-safety scan options
//===----------------------------------------------------------------------===//

cl::opt<bool> ModelGGUF(
    "gguf", cl::desc("Inspect local GGUF models, model packages and templates"),
    cl::sub(ScanCmd));
cl::opt<std::string> ModelBaseline(
    "baseline", cl::desc("Compare against an explicitly selected local model"),
    cl::sub(ScanCmd));
cl::opt<uint64_t> ModelGap("gap-bytes",
                           cl::desc("Byte budget for unreferenced GGUF ranges"),
                           cl::sub(ScanCmd));
cl::opt<std::string>
    ModelOptions("model-options",
                 cl::desc("Advanced local model options as a JSON object"),
                 cl::value_desc("json"), cl::sub(ScanCmd));
cl::opt<bool>
    ModelExternalData("onnx-external-data",
                      cl::desc("Admit validated local external initializer "
                               "ranges for model inspection"),
                      cl::sub(ScanCmd));
cl::opt<uint64_t> ModelScales(
    "scale-bytes",
    cl::desc("Inspect supported quantization blocks up to this byte budget"),
    cl::sub(ScanCmd));
cl::opt<uint64_t>
    ModelCompare("compare-bytes",
                 cl::desc("Total weight bytes to read across both inputs"),
                 cl::sub(ScanCmd));
cl::opt<uint64_t> ModelOffset("model-offset",
                              cl::desc("First tensor or graph node to report"),
                              cl::sub(ScanCmd));
cl::opt<unsigned> ModelLimit("model-limit",
                             cl::desc("Maximum rows per model view"),
                             cl::sub(ScanCmd));

cl::opt<bool>
    ScanDataPtr("data-ptr",
                cl::desc("Count code references to the data section and "
                         "its relocated pointers to non-executable data"),
                cl::sub(ScanCmd));

cl::opt<neverd_scan_analyzers>
    ScanAnalyzers("analyzer", cl::desc("Memory-safety analyses to run"),
                  cl::values(clEnumValN(NEVERD_SCAN_BOTH, "both",
                                        "Run both analyses (default)"),
                             clEnumValN(NEVERD_SCAN_AUDIT, "audit",
                                        "Object lifetime and initialization"),
                             clEnumValN(NEVERD_SCAN_HUNT, "hunt",
                                        "Bounds and format checks")),
                  cl::init(NEVERD_SCAN_BOTH), cl::sub(ScanCmd));

cl::opt<std::string>
    SafetySinks("sinks",
                cl::desc("Extend the sink catalog from a specification file"),
                cl::init(""), cl::value_desc("file"), cl::sub(ScanCmd));

cl::opt<std::string>
    SafetySources("sources",
                  cl::desc("Extend the input-source catalog from a file"),
                  cl::init(""), cl::value_desc("file"), cl::sub(ScanCmd));

cl::opt<unsigned>
    SafetyMaxPaths("max-paths", cl::desc("Maximum reachable paths to explore"),
                   cl::init(::neverd::limits::cli::kDefaultSafetyMaxPaths),
                   cl::sub(ScanCmd));

cl::opt<unsigned>
    SafetyMaxSteps("max-steps", cl::desc("Maximum operations along each path"),
                   cl::init(::neverd::limits::cli::kDefaultSafetyMaxSteps),
                   cl::sub(ScanCmd));

cl::opt<unsigned>
    SafetyMaxLoop("max-loop", cl::desc("Maximum iterations of one loop header"),
                  cl::init(::neverd::limits::cli::kDefaultSafetyMaxLoop),
                  cl::sub(ScanCmd));

cl::opt<unsigned> SafetyMaxCallDepth(
    "max-call-depth",
    cl::desc("Maximum internal call edges from a known entry (0 = default)"),
    cl::init(::neverd::limits::cli::kDefaultSafetyMaxCallDepth),
    cl::sub(ScanCmd));

cl::opt<unsigned> SafetyMaxSummaryIterations(
    "max-summary-iterations",
    cl::desc("Maximum interprocedural attacker-summary rounds (0 = default)"),
    cl::init(::neverd::limits::cli::kDefaultSafetyMaxSummaryIterations),
    cl::sub(ScanCmd));

cl::opt<unsigned long long> SafetySolverConflicts(
    "solver-conflicts", cl::desc("Solver conflict budget (0 = default)"),
    cl::init(::neverd::limits::cli::kDefaultSafetySolverConflicts),
    cl::sub(ScanCmd));

//===----------------------------------------------------------------------===//
// LowIR concolic options
//===----------------------------------------------------------------------===//

cl::list<std::string> ConcolicInputFiles(cl::Positional, cl::desc("<binary>"),
                                         cl::ZeroOrMore, cl::sub(ConcolicCmd));

ConcolicStringList
    ConcolicOutputFiles("o", cl::desc("Write the JSON report to this file"),
                        cl::ZeroOrMore, cl::ValueOptional,
                        cl::value_desc("file"), cl::sub(ConcolicCmd));

ConcolicStringList
    ConcolicFunctions("func",
                      cl::desc("Function name or hexadecimal entry address"),
                      cl::ZeroOrMore, cl::ValueOptional,
                      cl::value_desc("name|hex-va"), cl::sub(ConcolicCmd));

ConcolicStringList ConcolicSeeds(
    "seed",
    cl::desc("Entry register seed: offset-or-ABI-alias:bytes=value; decimal "
             "and 0x-prefixed numbers are accepted"),
    cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("location:bytes=value"),
    cl::sub(ConcolicCmd));

ConcolicStringList
    ConcolicMaxSteps("max-steps",
                     cl::desc("Maximum operations along the concrete trace"),
                     cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("count"),
                     cl::sub(ConcolicCmd));

ConcolicStringList ConcolicMaxBlockVisits(
    "max-block-visits", cl::desc("Maximum visits to one block"), cl::ZeroOrMore,
    cl::ValueOptional, cl::value_desc("count"), cl::sub(ConcolicCmd));

ConcolicStringList
    ConcolicMaxLoopIterations("max-loop-iterations",
                              cl::desc("Maximum visits to one loop header"),
                              cl::ZeroOrMore, cl::ValueOptional,
                              cl::value_desc("count"), cl::sub(ConcolicCmd));

ConcolicStringList ConcolicMaxFlipAttempts(
    "max-flip-attempts", cl::desc("Maximum conditional-decision solver checks"),
    cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("count"),
    cl::sub(ConcolicCmd));

ConcolicStringList
    ConcolicMaxCandidates("max-candidates",
                          cl::desc("Maximum distinct replay-verified seeds"),
                          cl::ZeroOrMore, cl::ValueOptional,
                          cl::value_desc("count"), cl::sub(ConcolicCmd));

ConcolicStringList ConcolicSolverConflicts(
    "solver-conflicts", cl::desc("SAT conflict budget (0 = bounded default)"),
    cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("count"),
    cl::sub(ConcolicCmd));

ConcolicStringList ConcolicSolverPropagations(
    "solver-propagations",
    cl::desc("SAT propagation budget (0 = bounded default)"), cl::ZeroOrMore,
    cl::ValueOptional, cl::value_desc("count"), cl::sub(ConcolicCmd));

ConcolicStringList ConcolicSolverWatchVisits(
    "solver-watch-visits",
    cl::desc("SAT watched-clause visit budget (0 = bounded default)"),
    cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("count"),
    cl::sub(ConcolicCmd));

ConcolicStringList ConcolicSolverGates(
    "solver-gates", cl::desc("Bit-blasting gate budget (0 = bounded default)"),
    cl::ZeroOrMore, cl::ValueOptional, cl::value_desc("count"),
    cl::sub(ConcolicCmd));

//===----------------------------------------------------------------------===//
// JSON output option (shared)
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    InfoUnwindFrame(unwind_query::kOption, cl::desc(unwind_query::kDescription),
                    cl::value_desc(unwind_query::kAddressValue),
                    cl::sub(InfoCmd));

cl::opt<bool> JsonOutput(
    "json", cl::desc("Output as JSON"), cl::sub(DebugCmd), cl::sub(ObjdumpCmd),
    cl::sub(WasmCmd), cl::sub(CILCmd), cl::sub(BytecodeCmd), cl::sub(InfoCmd),
    cl::sub(LuaCmd), cl::sub(PythonCmd), cl::sub(JavaCmd), cl::sub(IdentifyCmd),
    cl::sub(NECmd), cl::sub(FuncsCmd), cl::sub(DisasmCmd), cl::sub(CfgCmd),
    cl::sub(HexCmd), cl::sub(StringsCmd), cl::sub(XrefsCmd), cl::sub(PathsCmd),
    cl::sub(CallTreeCmd), cl::sub(ImportsCmd), cl::sub(ExportsCmd),
    cl::sub(SegmentsCmd), cl::sub(PluginsCmd), cl::sub(BookmarksCmd),
    cl::sub(AnnotateCmd), cl::sub(CallGraphCmd), cl::sub(RenameCmd),
    cl::sub(FunctionEditsCmd), cl::sub(ItemsCmd), cl::sub(OperandsCmd),
    cl::sub(SearchCmd), cl::sub(SectionsCmd), cl::sub(SymbolsCmd),
    cl::sub(RelocsCmd), cl::sub(HeadersCmd), cl::sub(EntryPointsCmd),
    cl::sub(SwitchesCmd), cl::sub(DashboardCmd), cl::sub(SigsCmd),
    cl::sub(ScanCmd), cl::sub(MobileCmd), cl::sub(DecompileCmd),
    cl::sub(TypesCmd), cl::sub(PathsCmd), cl::sub(CallTreeCmd),
    cl::sub(AnalysisSectionsCmd), cl::sub(ArchitectureCmd));

//===----------------------------------------------------------------------===//
// Plugins-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> ArchitectureFile(cl::Positional, cl::desc("[input]"),
                                      cl::sub(ArchitectureCmd));
cl::opt<std::string> ArchitecturePlugin(
    "plugin",
    cl::desc("Trust and run one processor (.py) instead of bundled Zenella"),
    cl::sub(ArchitectureCmd));
cl::opt<std::string> ArchitectureName(
    "arch",
    cl::desc("Select a registered architecture (default: plugin detection)"),
    cl::sub(ArchitectureCmd));
cl::opt<std::string> ArchitectureView(
    "view",
    cl::desc(
        "info, disasm, lowir, cfg, xrefs, check, pseudocode (default), highc, "
        "llvmc or report (combined JSON)"),
    cl::init("pseudocode"), cl::sub(ArchitectureCmd));
cl::opt<bool>
    ArchitectureList("list",
                     cl::desc("List architectures without opening an input"),
                     cl::sub(ArchitectureCmd));
cl::opt<bool>
    ArchitectureOptimize("optimize",
                         cl::desc("Optimize LLVM before --view llvmc"),
                         cl::sub(ArchitectureCmd));
AddressOption
    ArchitectureOffset("offset",
                       cl::desc("Container file offset (decimal or 0x hex)"),
                       cl::sub(ArchitectureCmd));
AddressOption
    ArchitectureEntry("entry",
                      cl::desc("Logical entry address (decimal or 0x hex)"),
                      cl::sub(ArchitectureCmd));

cl::opt<bool> PluginList("list", cl::desc("List loaded plugins"),
                         cl::sub(PluginsCmd));

cl::opt<std::string> PluginRun("run", cl::desc("Run a plugin by name"),
                               cl::init(""), cl::sub(PluginsCmd));

cl::opt<std::string> PluginBinary("binary",
                                  cl::desc("Binary file to load (for --run)"),
                                  cl::init(""), cl::sub(PluginsCmd));

cl::opt<std::string> PluginDir("plugin-dir",
                               cl::desc("Additional plugin directory to scan"),
                               cl::init(""), cl::sub(PluginsCmd));

//===----------------------------------------------------------------------===//
// Bookmarks-specific options
//===----------------------------------------------------------------------===//

cl::opt<bool> BookmarkList("list", cl::desc("List all bookmarks"),
                           cl::sub(BookmarksCmd));

cl::opt<std::string> BookmarkAdd("add",
                                 cl::desc("Add bookmark at address (hex)"),
                                 cl::init(""), cl::sub(BookmarksCmd));

cl::opt<std::string> BookmarkName("name", cl::desc("Bookmark name (for --add)"),
                                  cl::init(""), cl::sub(BookmarksCmd));

cl::opt<std::string>
    BookmarkRemove("remove", cl::desc("Remove bookmark at address (hex)"),
                   cl::init(""), cl::sub(BookmarksCmd));

//===----------------------------------------------------------------------===//
// Diff-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> DiffFileA("a", cl::desc("First binary"), cl::Required,
                               cl::sub(DiffCmd));

cl::opt<std::string> DiffFileB("b", cl::desc("Second binary"), cl::Required,
                               cl::sub(DiffCmd));

cl::opt<std::string> DiffFunc("func",
                              cl::desc("Compare specific function (by name)"),
                              cl::init(""), cl::sub(DiffCmd));

cl::opt<bool> DiffJson("json", cl::desc("Output as JSON"), cl::sub(DiffCmd));

cl::opt<bool>
    DiffStructural("structural",
                   cl::desc("Compare decoded instructions and control flow"),
                   cl::sub(DiffCmd));
cl::opt<std::string> DiffProfile("profile",
                                 cl::desc("Structural comparison profile"),
                                 cl::init(limits::diff::kDefaultNativeProfile),
                                 cl::sub(DiffCmd));
cl::opt<std::string>
    DiffOptions("options", cl::desc("Structural comparison options JSON file"),
                cl::sub(DiffCmd));
cl::opt<std::string> DiffSave("save",
                              cl::desc("Save versioned .nddiff comparison"),
                              cl::sub(DiffCmd));
cl::opt<std::string>
    DiffReopen("reopen",
               cl::desc("Restore .nddiff against both current inputs"),
               cl::sub(DiffCmd));
cl::opt<std::string>
    DiffOverrides("overrides",
                  cl::desc("Apply JSON array of match/unmatch/confirm edits"),
                  cl::sub(DiffCmd));
cl::opt<bool> DiffIgnoreNames("ignore-names",
                              cl::desc("Do not use symbol names to match"),
                              cl::sub(DiffCmd));
cl::opt<bool> DiffRegions(
    "regions",
    cl::desc("Analyze overlapping native region and transformation hypotheses"),
    cl::sub(DiffCmd));
cl::opt<bool> DiffRegionCalls(
    "region-calls",
    cl::desc(
        "Include direct calls using current function pairs (enables regions; "
        "not semantic validation)"),
    cl::sub(DiffCmd));
cl::opt<bool>
    DiffDataFlow("dataflow",
                 cl::desc("Capture bounded native SSA dependency evidence"),
                 cl::sub(DiffCmd));
cl::opt<std::string> DiffDataFlowProfile(
    "dataflow-profile",
    cl::desc("SSA evidence profile: med-ssa-v2 (default) "
             "or llvm-ssa-v1 (optimized) or "
             "llvm-parameter-ssa-v1 (native low-bit views) or "
             "llvm-progress-ssa-v1 (self-loop progress), "
             "llvm-progress-ssa-v2 (multi-block loop progress), "
             "llvm-progress-ssa-v3 (nested loop progress), "
             "llvm-progress-ssa-v4 (branching loop progress), "
             "llvm-progress-ssa-v5 (wrapping counter progress), "
             "llvm-progress-ssa-v6 (parameter-bound loop progress), "
             "llvm-progress-ssa-v7 (expression-bound loop progress)"),
    cl::sub(DiffCmd));
cl::opt<bool>
    DiffFlowFragments("flow-fragments",
                      cl::desc("Match finite SSA fragments with explicit "
                               "external inputs (enables flow regions)"),
                      cl::sub(DiffCmd));
cl::opt<bool>
    DiffFlowRegions("flow-regions",
                    cl::desc("Analyze verified finite SSA region hypotheses"),
                    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffFlowRegion("flow-region",
                   cl::desc("Page anchors of an SSA region hypothesis ID"),
                   cl::sub(DiffCmd));
cl::opt<unsigned> DiffFlowRegionAnchor(
    "flow-region-anchor",
    cl::desc("Page paired SSA nodes of a global anchor index"),
    cl::sub(DiffCmd));
cl::opt<std::string> DiffFlowRegionCoordinates(
    "flow-region-coordinates",
    cl::desc("SSA anchor page: nodes, phi_blocks or frontier"),
    cl::init("nodes"), cl::sub(DiffCmd));
cl::opt<std::string>
    DiffFlowFunction("flow-function",
                     cl::desc("Page SSA evidence at a function entry address"),
                     cl::sub(DiffCmd));
cl::opt<std::string>
    DiffFlowSide("flow-side",
                 cl::desc("SSA evidence side: primary or secondary"),
                 cl::init("primary"), cl::sub(DiffCmd));
cl::opt<std::string> DiffFlowKind("flow-kind",
                                  cl::desc("SSA page kind: nodes or blocks"),
                                  cl::init("nodes"), cl::sub(DiffCmd));
cl::opt<unsigned> DiffArgumentAccessCall(
    "argument-access-call",
    cl::desc("Review address uses of a recovered call in --flow-function"),
    cl::sub(DiffCmd));
cl::opt<unsigned>
    DiffSliceNode("slice-node",
                  cl::desc("Slice dependencies of a node in --flow-function"),
                  cl::sub(DiffCmd));
cl::opt<std::string>
    DiffSliceDirection("slice-direction",
                       cl::desc("Dependency slice: backward or forward"),
                       cl::init("backward"), cl::sub(DiffCmd));
cl::opt<bool> DiffSliceDataOnly(
    "slice-data-only",
    cl::desc("Exclude control dependencies from the SSA slice"),
    cl::sub(DiffCmd));
cl::opt<std::string> DiffReviewRecord(
    "review-record",
    cl::desc("Append an explicit analyst record from JSON; requires --save"),
    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffReviewCase("review-case",
                   cl::desc("Filter --list reviews by exact case identifier"),
                   cl::sub(DiffCmd));
cl::opt<std::string>
    DiffReviewFunction("review-function",
                       cl::desc("Filter --list reviews by function entry"),
                       cl::sub(DiffCmd));
cl::opt<std::string>
    DiffReviewSide("review-side",
                   cl::desc("Review function input: primary or secondary"),
                   cl::init("primary"), cl::sub(DiffCmd));
cl::opt<bool> DiffReviewLatest(
    "review-latest",
    cl::desc("Show latest analyst assessment per case/function pair"),
    cl::sub(DiffCmd));
cl::opt<std::string> DiffSourceFunction(
    "source-function",
    cl::desc("Inspect a comparison function's paged source by entry address"),
    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffSourceSide("source-side",
                   cl::desc("Source input: primary or secondary"),
                   cl::init("primary"), cl::sub(DiffCmd));
cl::opt<std::string> DiffSourceRepresentation(
    "source-representation",
    cl::desc("Source representation: c, llvmc, source, cpp, rust or go"),
    cl::init("c"), cl::sub(DiffCmd));
cl::opt<unsigned> DiffSourceInstructions(
    "source-max-instructions",
    cl::desc(
        "Source analysis instruction allowance (0 removes this allowance)"),
    cl::init(::neverd::limits::diff::kDefaultSourceNativeInstructions),
    cl::sub(DiffCmd));
cl::opt<bool> DiffSourceDifference(
    "source-difference",
    cl::desc("Align complete source renderings of the accepted function pair"),
    cl::sub(DiffCmd));
cl::opt<bool>
    DiffSourcePrelude("source-include-prelude",
                      cl::desc("Include declarations in source line alignment"),
                      cl::sub(DiffCmd));
cl::opt<unsigned long long> DiffSourceWork(
    "source-max-work",
    cl::desc("Source alignment work allowance (0 removes this allowance)"),
    cl::init(::neverd::limits::diff::kDefaultSourceAlignmentWork),
    cl::sub(DiffCmd));
cl::opt<unsigned long long> DiffSourceBytes(
    "source-max-bytes",
    cl::desc("Source pair evidence byte allowance (0 removes this allowance)"),
    cl::init(::neverd::limits::diff::kDefaultSourceAlignmentBytes),
    cl::sub(DiffCmd));
cl::opt<std::string> DiffValidationFunction(
    "validate-function",
    cl::desc("Check bounded lifted scalar returns of an accepted pair"),
    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffValidationSide("validation-side",
                       cl::desc("Validation input: primary or secondary"),
                       cl::init("primary"), cl::sub(DiffCmd));
cl::opt<unsigned> DiffValidationInstructions(
    "validation-max-instructions",
    cl::desc("Native admission limit per validated function"),
    cl::init(::neverd::limits::diff::kDefaultValidationNativeInstructions),
    cl::sub(DiffCmd));
cl::opt<unsigned long long>
    DiffValidationWork("validation-max-work",
                       cl::desc("Maximum scalar proof work"), cl::sub(DiffCmd));
cl::opt<std::string> DiffChangesFunction(
    "changes-function",
    cl::desc(
        "Review local changes in an accepted function pair by entry address"),
    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffChangesSide("changes-side",
                    cl::desc("Change review input: primary or secondary"),
                    cl::init("primary"), cl::sub(DiffCmd));
cl::opt<std::string> DiffChangesContext(
    "changes-context",
    cl::desc("Filter review: all, predicate_dependency, return_dependency, "
             "call_argument_dependency or memory_write_dependency"),
    cl::init("all"), cl::sub(DiffCmd));
cl::opt<unsigned>
    DiffChangesRows("changes-max-rows",
                    cl::desc("Maximum inspected native alignment rows"),
                    cl::init(::neverd::limits::diff::kDefaultObservationRows),
                    cl::sub(DiffCmd));
cl::opt<unsigned>
    DiffChangesCount("changes-max-observations",
                     cl::desc("Maximum retained local change observations"),
                     cl::init(::neverd::limits::diff::kDefaultObservations),
                     cl::sub(DiffCmd));
cl::opt<unsigned long long>
    DiffChangesWork("changes-max-work",
                    cl::desc("Maximum change review graph and row work"),
                    cl::init(::neverd::limits::diff::kDefaultObservationWork),
                    cl::sub(DiffCmd));
cl::opt<std::string> DiffImpactFunction(
    "impact-function",
    cl::desc("Trace native call paths from comma-separated function entries"),
    cl::sub(DiffCmd));
cl::opt<std::string>
    DiffImpactSide("impact-side",
                   cl::desc("Call path input: primary or secondary"),
                   cl::init("primary"), cl::sub(DiffCmd));
cl::opt<std::string>
    DiffImpactDirection("impact-direction",
                        cl::desc("Call path direction: callers or callees"),
                        cl::init("callers"), cl::sub(DiffCmd));
cl::opt<std::string>
    DiffImpactKind("impact-kind",
                   cl::desc("Call path page: functions, entrypoints, sites, "
                            "boundaries, frontier, path or effects"),
                   cl::init("functions"), cl::sub(DiffCmd));
cl::opt<unsigned>
    DiffImpactWitness("impact-witness",
                      cl::desc("Retained function row for --impact-kind path"),
                      cl::sub(DiffCmd));
cl::opt<unsigned> DiffImpactDepth(
    "impact-depth", cl::desc("Maximum call path depth (0: seeds only)"),
    cl::init(::neverd::limits::diff::kDefaultImpactDepth), cl::sub(DiffCmd));
cl::opt<unsigned> DiffImpactFunctions(
    "impact-max-functions", cl::desc("Maximum retained call path functions"),
    cl::init(::neverd::limits::diff::kDefaultImpactFunctions),
    cl::sub(DiffCmd));
cl::opt<unsigned> DiffImpactSites(
    "impact-max-sites", cl::desc("Maximum indexed call and boundary sites"),
    cl::init(::neverd::limits::diff::kDefaultImpactSites), cl::sub(DiffCmd));
cl::opt<unsigned long long>
    DiffImpactWork("impact-max-work",
                   cl::desc("Maximum call path indexing and traversal work"),
                   cl::init(::neverd::limits::diff::kDefaultImpactWork),
                   cl::sub(DiffCmd));
cl::opt<unsigned> DiffEffectRecords(
    "effect-max-records", cl::desc("Maximum --impact-kind effects records"),
    cl::init(::neverd::limits::diff::kDefaultEffectRecords), cl::sub(DiffCmd));
cl::opt<unsigned long long> DiffEffectWork(
    "effect-max-work", cl::desc("Maximum import-call contract review work"),
    cl::init(::neverd::limits::diff::kDefaultEffectWork), cl::sub(DiffCmd));
cl::opt<std::string>
    DiffRegion("region", cl::desc("Page anchors of a region hypothesis ID"),
               cl::sub(DiffCmd));
cl::opt<std::string>
    DiffRegionKind("region-kind",
                   cl::desc("Filter region hypotheses by explanation"),
                   cl::init("all"), cl::sub(DiffCmd));
cl::opt<unsigned> DiffRegionAnchor(
    "region-anchor",
    cl::desc("Page original instructions of a global region anchor index"),
    cl::sub(DiffCmd));
cl::opt<double> DiffMinSimilarity(
    "min-similarity", cl::desc("Minimum heuristic similarity"),
    cl::init(::neverd::limits::diff::kDefaultMinimumSimilarity),
    cl::sub(DiffCmd));
cl::opt<unsigned long long>
    DiffTimeout("timeout-ms",
                cl::desc("Comparison timeout in milliseconds (0: no deadline)"),
                cl::init(0), cl::sub(DiffCmd));
cl::opt<std::string> DiffList(
    "list",
    cl::desc("Page all/matched/changed/uncertain/ambiguous/unmatched "
             "functions, regions or "
             "region-anchors, dataflow, flow-regions, flow-region-anchors or "
             "reviews"),
    cl::sub(DiffCmd));
cl::opt<unsigned> DiffOffset("offset", cl::desc("Inventory page offset"),
                             cl::init(0), cl::sub(DiffCmd));
cl::opt<unsigned> DiffLimit("limit", cl::desc("Inventory page size"),
                            cl::init(::neverd::limits::diff::kDefaultPageSize),
                            cl::sub(DiffCmd));
cl::opt<std::string>
    DiffListSide("list-side",
                 cl::desc("Function inventory side: primary or secondary"),
                 cl::init("primary"), cl::sub(DiffCmd));
cl::opt<std::string>
    DiffListSearch("list-search",
                   cl::desc("Filter function names or hexadecimal addresses"),
                   cl::sub(DiffCmd));
cl::opt<std::string>
    DiffListSort("list-sort",
                 cl::desc("Sort functions: address, name, size, similarity, "
                          "confidence or changes"),
                 cl::init("address"), cl::sub(DiffCmd));
cl::opt<bool>
    DiffListDescending("list-descending",
                       cl::desc("Reverse the function inventory sort order"),
                       cl::sub(DiffCmd));
cl::opt<std::string>
    DiffAmbiguousWith("ambiguous-with",
                      cl::desc("Page all retained candidates for this "
                               "opposite-side function entry (hex)"),
                      cl::sub(DiffCmd));

//===----------------------------------------------------------------------===//
// Annotate-specific options
//===----------------------------------------------------------------------===//

cl::opt<bool> AnnotateList("list", cl::desc("List all annotations"),
                           cl::sub(AnnotateCmd));

cl::opt<std::string> AnnotateAdd("add",
                                 cl::desc("Add annotation at address (hex)"),
                                 cl::init(""), cl::sub(AnnotateCmd));

cl::opt<std::string> AnnotateText("text",
                                  cl::desc("Annotation text (for --add)"),
                                  cl::init(""), cl::sub(AnnotateCmd));

cl::opt<std::string>
    AnnotateRemove("remove", cl::desc("Remove annotation at address (hex)"),
                   cl::init(""), cl::sub(AnnotateCmd));

//===----------------------------------------------------------------------===//
// Debug options
//===----------------------------------------------------------------------===//

cl::opt<std::string> DebugConnect(
    "connect",
    cl::desc("The stub: host:port, or unix:path on a POSIX host; or give "
             "the stub's command after --"),
    cl::init(""), cl::value_desc("stub"), cl::sub(DebugCmd));
cl::list<std::string> DebugCommand(
    cl::Positional,
    cl::desc("[-- <stub command>...]: a stub that serves the protocol on "
             "its standard input and output (gdbserver - PROGRAM), on a "
             "POSIX host"),
    cl::sub(DebugCmd));
cl::opt<std::string> DebugBinary(
    "binary",
    cl::desc("The program's file: its functions and symbols name addresses"),
    cl::init(""), cl::value_desc("file"), cl::sub(DebugCmd));
cl::opt<std::string> DebugLoadBias(
    "load-bias",
    cl::desc("How far past its link addresses the file of --binary lies"),
    cl::init(""), cl::value_desc("offset"), cl::sub(DebugCmd));
cl::opt<std::string> DebugLoadAddress(
    "load-address",
    cl::desc("Where the lowest address of the file of --binary lies"),
    cl::init(""), cl::value_desc("address"), cl::sub(DebugCmd));
cl::opt<std::string> DebugModule(
    "module",
    cl::desc("The file of --binary is this shared library of the process, "
             "by its name there or its file's name"),
    cl::init(""), cl::value_desc("name"), cl::sub(DebugCmd));
cl::opt<bool> DebugAdvance(
    "advance",
    cl::desc("With --module: run the program to its entry first where the "
             "library is not mapped yet"),
    cl::sub(DebugCmd));
cl::opt<bool> DebugNoPseudocode(
    "no-pseudocode",
    cl::desc("Report stops without their line of the function's pseudocode"),
    cl::sub(DebugCmd));
cl::opt<std::string> DebugOperations(
    "do",
    cl::desc("Operations, parted by ';': features, state, regs [all], reg "
             "NAME, wreg NAME VALUE, mem ADDR SIZE, wmem ADDR HEX, break ADDR "
             "[KIND], clear ADDR [KIND], hbreak ADDR [KIND], hclear ADDR "
             "[KIND], watch|rwatch|awatch ADDR SIZE, unwatch|unrwatch|"
             "unawatch ADDR SIZE, breakpoints, continue, step, go, wait, "
             "interrupt, threads, thread ID, libraries, detach, kill; an "
             "address is a number, link: and a number as the file links it, "
             "or a function or a symbol of --binary"),
    cl::Required, cl::value_desc("operations"), cl::sub(DebugCmd));
cl::opt<std::string> DebugByteOrder(
    "byte-order",
    cl::desc("The target's byte order, little or big; without it the "
             "stub's own word, the program file's header, or the order GDB "
             "takes for the architecture"),
    cl::init(""), cl::value_desc("order"), cl::sub(DebugCmd));
cl::opt<unsigned>
    DebugReplyMs("reply-ms", cl::desc("How long the stub may take to answer"),
                 cl::init(::neverd::limits::remote::kDefaultReplyMilliseconds),
                 cl::sub(DebugCmd));
cl::opt<unsigned>
    DebugRunMs("run-ms",
               cl::desc("How long a continue may run before it is interrupted"),
               cl::init(::neverd::limits::remote::kDefaultRunMilliseconds),
               cl::sub(DebugCmd));

//===----------------------------------------------------------------------===//
// Export-specific options
//===----------------------------------------------------------------------===//

cl::opt<ExportFormat> ExportFmt(
    "format", cl::desc("What to export"), cl::Required,
    cl::values(
        clEnumValN(FmtDecompile, "decompile",
                   "Decompiled C (HighC; add --llvm for LLVM-to-C)"),
        clEnumValN(FmtIR, "ir", "LLVM IR"),
        clEnumValN(FmtFuncs, "funcs", "Function list (JSON)"),
        clEnumValN(FmtImports, "imports", "Import table (JSON)"),
        clEnumValN(FmtExports, "exports", "Export table (JSON)"),
        clEnumValN(FmtStrings, "strings", "String table (JSON)"),
        clEnumValN(FmtObjCMethods, "objc-methods",
                   "Mach-O native source and Objective-C methods (JSON)"),
        clEnumValN(
            FmtObjCMethodsSummary, "objc-methods-summary",
            "Objective-C coverage and diagnostics without source text (JSON)"),
        clEnumValN(FmtSwiftMethods, "swift-methods",
                   "Mach-O Swift method source and coverage (JSON)"),
        clEnumValN(FmtIDC, "idc",
                   "Functions, names and comments as an IDC script"),
        clEnumValN(FmtIDAPython, "idapython",
                   "Functions, names and comments as an IDAPython script"),
        clEnumValN(FmtGhidraXML, "ghidra-xml",
                   "Functions, names and comments as Ghidra's XML"),
        clEnumValN(FmtGhidraJava, "ghidra-java",
                   "Functions, names and comments as a Ghidra script"),
        clEnumValN(FmtMap, "map", "Names as a segment:offset map"),
        clEnumValN(FmtNm, "nm", "Names as an nm symbol list"),
        clEnumValN(FmtCSV, "csv", "Names and comments as CSV")),
    cl::sub(ExportCmd));

cl::opt<std::string> ExportSourceSignatures(
    "source-signatures", cl::desc("Structured Swift source signature JSON"),
    cl::value_desc("file"), cl::init(""), cl::sub(ExportCmd));

cl::opt<std::string> ExportOutput("o", cl::desc("Output file path"),
                                  cl::Required, cl::sub(ExportCmd));

//===----------------------------------------------------------------------===//
// Paths and call tree options
//===----------------------------------------------------------------------===//

cl::opt<std::string> PathsFrom("from",
                               cl::desc("Function or import the paths start "
                                        "at, by name or address"),
                               cl::init(""), cl::sub(PathsCmd));
cl::opt<std::string> PathsTo("to",
                             cl::desc("Function or import the paths end at"),
                             cl::init(""), cl::sub(PathsCmd));
cl::list<std::string> PathsVia("via",
                               cl::desc("A waypoint the paths visit between "
                                        "--from and --to, in order "
                                        "(repeatable)"),
                               cl::sub(PathsCmd));
cl::opt<bool> PathsShortest("shortest",
                            cl::desc("List only the shortest paths"),
                            cl::sub(PathsCmd));
cl::opt<unsigned>
    PathsMaxPaths("max-paths",
                  cl::desc("Paths to list per segment, 0 to "
                           "1000 (default 32)"),
                  cl::init(::neverd::limits::cli::kDefaultPathsMaxPaths),
                  cl::sub(PathsCmd));
cl::list<std::string> GraphExclude("exclude",
                                   cl::desc("A function or import no path or "
                                            "tree passes (repeatable)"),
                                   cl::sub(PathsCmd), cl::sub(CallTreeCmd));
cl::opt<unsigned> GraphMaxDepth("max-depth",
                                cl::desc("Edges per path segment, 1 to 64 "
                                         "(default 16), or tree levels "
                                         "(default 1)"),
                                cl::sub(PathsCmd), cl::sub(CallTreeCmd));
cl::opt<bool> GraphDataRefs("data-refs",
                            cl::desc("Also follow instructions that take, "
                                     "read or write a function's address"),
                            cl::sub(PathsCmd), cl::sub(CallTreeCmd));
cl::opt<std::string> CallTreeFunc("func",
                                  cl::desc("Function or import at the root "
                                           "of the tree"),
                                  cl::init(""), cl::sub(CallTreeCmd));
cl::opt<bool> CallTreeCallers("callers",
                              cl::desc("List the functions that call --func "
                                       "instead of its callees"),
                              cl::sub(CallTreeCmd));
cl::opt<bool> CallTreeExpandLibrary("expand-library",
                                    cl::desc("Also list what library "
                                             "functions, which byte "
                                             "signatures name, call"),
                                    cl::sub(CallTreeCmd));

cl::opt<std::string>
    ExportFunc("func", cl::desc("Function name or address (for decompile/ir)"),
               cl::init(""), cl::sub(ExportCmd), cl::sub(DecompileCmd),
               cl::sub(FastDecompileCmd));
cl::opt<bool> DecompileExact(
    "exact",
    cl::desc("Keep stack layout and x87 call boundaries expanded in C output"),
    cl::sub(DecompileCmd));
cl::opt<bool> DecompileCallees(
    "callees",
    cl::desc("With --func, also decompile every function it calls, directly "
             "or not, into one C file; imports and library functions stay "
             "declarations, and a callee that is not decompiled is named in "
             "a note at the top"),
    cl::sub(DecompileCmd));
cl::opt<bool> DecompileCheckAll(
    "check-all",
    cl::desc("Decompile every loaded function on the default C route, drop "
             "each body, and print failure and phrase counts"),
    cl::sub(DecompileCmd));

//===----------------------------------------------------------------------===//
// Rename-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> RenameFrom("func", cl::desc("Function name to rename"),
                                cl::init(""), cl::sub(RenameCmd));

cl::opt<std::string> RenameTo("to", cl::desc("New name"), cl::init(""),
                              cl::sub(RenameCmd));

cl::opt<std::string>
    RenameAddr("addr",
               cl::desc("Address (hex) to name: a function, data or a label"),
               cl::init(""), cl::value_desc("address"), cl::sub(RenameCmd));

cl::opt<bool> RenameClear("clear",
                          cl::desc("Take the user's name away from --addr"),
                          cl::sub(RenameCmd));

cl::opt<bool> RenameList("list", cl::desc("List all renames"),
                         cl::sub(RenameCmd));

//===----------------------------------------------------------------------===//
// Function edit options
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    FunctionCreate("create",
                   cl::desc("Start a function at this address (hex), or "
                            "restore the deleted function there"),
                   cl::init(""), cl::value_desc("address"),
                   cl::sub(FunctionEditsCmd));

cl::opt<std::string>
    FunctionDelete("delete",
                   cl::desc("Stop treating the function at this address (hex) "
                            "as one"),
                   cl::init(""), cl::value_desc("address"),
                   cl::sub(FunctionEditsCmd));

cl::opt<std::string>
    FunctionEdit("edit",
                 cl::desc("State what the function at this address (hex) "
                          "is, by --set"),
                 cl::init(""), cl::value_desc("address"),
                 cl::sub(FunctionEditsCmd));

cl::list<std::string> FunctionSet(
    "set",
    cl::desc("An attribute --edit states: noreturn, library or static "
             "=true|false, color=#RRGGBB, type=<C declaration> as IDA's Y "
             "sets it; =default hands it back to analysis"),
    cl::value_desc("key=value"), cl::sub(FunctionEditsCmd));

cl::opt<std::string> FunctionDeclaration(
    "declaration",
    cl::desc("Show the C declaration of the function at this address (hex) "
             "as IDA's Y edits it, the user's or the one the decompiler "
             "prints, and where each parameter arrives"),
    cl::init(""), cl::value_desc("address"), cl::sub(FunctionEditsCmd));

cl::opt<std::string> FunctionCheck(
    "check",
    cl::desc("With --declaration, read this declaration instead, as the "
             "function's type would read, changing nothing"),
    cl::init(""), cl::value_desc("declaration"), cl::sub(FunctionEditsCmd));

cl::opt<std::string> FunctionRetype(
    "retype",
    cl::desc("With --declaration, the declaration with one parameter's type "
             "changed, as Convert to struct * makes it: index=type, the type "
             "naming the parameter too if it likes (0='struct _KAPC *Apc')"),
    cl::init(""), cl::value_desc("index=type"), cl::sub(FunctionEditsCmd));

cl::opt<bool> FunctionApply(
    "apply",
    cl::desc("With --declaration and --check or --retype, state the "
             "declaration as the function's type"),
    cl::sub(FunctionEditsCmd));

cl::opt<std::string>
    FunctionShow("show",
                 cl::desc("Show what the function at this address (hex) is, "
                          "as the Edit function dialog does"),
                 cl::init(""), cl::value_desc("address"),
                 cl::sub(FunctionEditsCmd));

cl::opt<bool> FunctionEditsList("list",
                                cl::desc("List the function edits (default)"),
                                cl::sub(FunctionEditsCmd));

//===----------------------------------------------------------------------===//
// Data item options
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    ItemData("data",
             cl::desc("Make the bytes at this address (hex) a value of "
                      "--size bytes: 1, 2, 4 or 8"),
             cl::init(""), cl::value_desc("address"), cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemString("string",
               cl::desc("Make the string that starts at this address (hex) "
                        "an item"),
               cl::init(""), cl::value_desc("address"), cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemUndefine("undefine",
                 cl::desc("Show --size bytes at this address (hex) as bytes"),
                 cl::init(""), cl::value_desc("address"), cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemClear("clear", cl::desc("Forget the user's item at this address (hex)"),
              cl::init(""), cl::value_desc("address"), cl::sub(ItemsCmd));
UnsignedNumericOption
    ItemSize("size",
             cl::desc("Bytes of a value, an array element, or "
                      "undefined bytes"),
             cl::init(::neverd::limits::cli::kDefaultItemSize),
             cl::sub(ItemsCmd));
UnsignedNumericOption
    ItemElementSize("element-size",
                    cl::desc("Array element width in bytes (same as --size)"),
                    cl::init(::neverd::limits::cli::kDefaultItemElementSize),
                    cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemArray("array",
              cl::desc("Define an array at this address (hex), with --size "
                       "bytes per element and --count elements"),
              cl::value_desc("address"), cl::sub(ItemsCmd));
UnsignedNumericOption
    ItemCount("count", cl::desc("Number of array elements"),
              cl::init(::neverd::limits::cli::kDefaultItemCount),
              cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemType("type",
             cl::desc("Local type of each array element; its layout must "
                      "match --size"),
             cl::value_desc("name"), cl::sub(ItemsCmd));
cl::opt<std::string>
    ItemAlignment("alignment",
                  cl::desc("Mark padding at this address (hex) through the "
                           "next --boundary"),
                  cl::value_desc("address"), cl::sub(ItemsCmd));
UnsignedNumericOption ItemBoundary(
    "boundary", cl::desc("Power-of-two alignment boundary, from 2 to 1048576"),
    cl::init(::neverd::limits::cli::kDefaultItemBoundary), cl::sub(ItemsCmd));
cl::opt<std::string> OperandAddr("addr",
                                 cl::desc("Address (hex) of the instruction"),
                                 cl::init(""), cl::value_desc("address"),
                                 cl::sub(OperandsCmd));
UnsignedNumericOption
    OperandIndex("operand", cl::desc("Operand of the instruction, from 0"),
                 cl::init(::neverd::limits::cli::kDefaultOperandIndex),
                 cl::sub(OperandsCmd));
cl::opt<std::string>
    OperandBase("base",
                cl::desc("number, hex, decimal, binary, char or offset"),
                cl::init("number"), cl::sub(OperandsCmd));
cl::opt<bool> OperandNegate("negate", cl::desc("Change the number's sign"),
                            cl::sub(OperandsCmd));
cl::opt<bool> OperandInvert("invert", cl::desc("Invert the number's bits"),
                            cl::sub(OperandsCmd));
cl::opt<bool> OperandClear("clear", cl::desc("Forget the operand's format"),
                           cl::sub(OperandsCmd));
cl::opt<std::string> OperandStruct(
    "struct",
    cl::desc("Show the number as a structure offset into this local type, "
             "the member it lands on (IDA's T)"),
    cl::init(""), cl::value_desc("type"), cl::sub(OperandsCmd));
cl::opt<std::string> OperandEnum(
    "enum", cl::desc("Show a decoded immediate using this local enumeration"),
    cl::value_desc("type"), cl::sub(OperandsCmd));
cl::opt<bool> OperandFlags(
    "flags",
    cl::desc("With --enum, combine flag names and retain unknown bits"),
    cl::sub(OperandsCmd));
SignedNumericOption OperandDelta(
    "delta",
    cl::desc("With --struct, how many bytes into the type the register "
             "points: the number lands that much further in"),
    cl::init(::neverd::limits::cli::kDefaultOperandDelta),
    cl::sub(OperandsCmd));
cl::opt<std::string>
    ItemEncoding("encoding",
                 cl::desc("The encoding --string reads, as `neverd strings` "
                          "names encodings"),
                 cl::init(""), cl::sub(ItemsCmd));

//===----------------------------------------------------------------------===//
// Search-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> SearchText("text", cl::desc("Search for text string"),
                                cl::init(""), cl::sub(SearchCmd));

cl::opt<std::string>
    SearchHex("hex", cl::desc("Search for hex byte pattern (e.g. 48 8b 05)"),
              cl::init(""), cl::sub(SearchCmd));

cl::opt<bool> SearchCaseSensitive("case-sensitive",
                                  cl::desc("Case-sensitive text search"),
                                  cl::sub(SearchCmd));

cl::opt<unsigned> SearchMaxResults(
    "max-results", cl::desc("Maximum results"),
    cl::init(static_cast<int>(::neverd::sdk::kDefaultSearchResults)),
    cl::sub(SearchCmd));

//===----------------------------------------------------------------------===//
// CallGraph-specific options
//===----------------------------------------------------------------------===//

cl::opt<bool> CgDot("dot", cl::desc("Output in DOT format"),
                    cl::sub(CallGraphCmd));

cl::opt<std::string> CgSvg("svg", cl::desc("Output call graph as SVG file"),
                           cl::init(""), cl::sub(CallGraphCmd));

//===----------------------------------------------------------------------===//
// Patch from external file options
//===----------------------------------------------------------------------===//

cl::opt<std::string>
    PatchRelink("relink", cl::desc("Rebuild a MIPS ELF from a link manifest"),
                cl::value_desc("manifest.json"), cl::sub(PatchCmd));
cl::opt<std::string> PatchLinkerPath("linker-path",
                                     cl::desc("ELF LLD driver for --relink"),
                                     cl::init("ld.lld"), cl::sub(PatchCmd));
cl::opt<std::string> PatchOriginalLinkerPath(
    "original-linker-path",
    cl::desc("LLD driver that reproduces the original --relink input"),
    cl::value_desc("path"), cl::sub(PatchCmd));

cl::opt<std::string>
    PatchFromIR("from-ir", cl::desc("Patch from external LLVM IR file (.ll)"),
                cl::init(""), cl::sub(PatchCmd));

cl::opt<std::string> PatchFromC("from-c", cl::desc("Patch from C source file"),
                                cl::init(""), cl::sub(PatchCmd));

cl::opt<std::string> PatchFromSource(
    "from-source",
    cl::desc("Patch from C/C++ source using a selected compiler"), cl::init(""),
    cl::sub(PatchCmd));
cl::opt<std::string>
    PatchFromObject("from-object",
                    cl::desc("Patch from a native relocatable object"),
                    cl::init(""), cl::sub(PatchCmd));
cl::opt<std::string>
    PatchCompiler("compiler",
                  cl::desc("Source compiler: clang, neverc, or gcc"),
                  cl::init("clang"), cl::sub(PatchCmd));
cl::opt<std::string>
    PatchCompilerPath("compiler-path",
                      cl::desc("Executable for the selected source compiler"),
                      cl::init(""), cl::sub(PatchCmd));
cl::opt<std::string> PatchLanguage("language",
                                   cl::desc("Source language: c or c++"),
                                   cl::init("c"), cl::sub(PatchCmd));
cl::opt<std::string> PatchArtifact("artifact",
                                   cl::desc("Compiler output: ir or object"),
                                   cl::init("ir"), cl::sub(PatchCmd));
cl::opt<std::string>
    PatchCompileMode("compile-mode",
                     cl::desc("Compiler mode: normal or dyncode"),
                     cl::init("normal"), cl::sub(PatchCmd));
cl::opt<std::string> PatchEntry("entry",
                                cl::desc("Exact replacement symbol for --func"),
                                cl::init(""), cl::sub(PatchCmd));
cl::list<std::string> PatchBindings(
    "bind",
    cl::desc(
        "Original reference: function|original|const|data:SYMBOL=VA[:SIZE]"),
    cl::ZeroOrMore, cl::sub(PatchCmd));
cl::list<std::string> PatchDependencies(
    "dependency",
    cl::desc("New loader import: function|data:SYMBOL=LIBRARY (repeatable)"),
    cl::ZeroOrMore, cl::sub(PatchCmd));
cl::list<std::string>
    PatchCompilerArgs("compiler-arg",
                      cl::desc("Source compiler argument (repeatable)"),
                      cl::ZeroOrMore, cl::sub(PatchCmd));
cl::opt<unsigned> PatchCompilerTimeout(
    "compiler-timeout", cl::desc("Compiler timeout in seconds (1-3600)"),
    cl::init(::neverd::sdk::kDefaultSourcePatchTimeoutSeconds),
    cl::sub(PatchCmd));
cl::opt<bool> PatchReport("patch-report",
                          cl::desc("Print the source patch result as JSON"),
                          cl::init(false), cl::sub(PatchCmd));

cl::opt<std::string>
    PatchFuncAddr("func", cl::desc("Original function address for replacement"),
                  cl::init(""), cl::sub(PatchCmd));

OptionalStringList PatchSanitize(
    "sanitize",
    cl::desc("Patch the loaded binary with strict runtime bounds guards"),
    cl::ZeroOrMore, cl::ValueOptional,
    cl::value_desc(PatchSanitizeRequiredValue), cl::sub(PatchCmd));

//===----------------------------------------------------------------------===//
// Patch-specific options
//===----------------------------------------------------------------------===//

cl::opt<PatchStrategy> PatchStrat(
    "mode", cl::desc("Patch mode"), cl::init(SectionMode),
    cl::values(clEnumValN(SectionMode, "section",
                          "Place replacement code in a separate section"),
               clEnumValN(InplaceMode, "inplace", "In-place binary rewriting")),
    cl::sub(PatchCmd));

cl::opt<std::string> TextSection(
    "text-section",
    cl::desc("Name of the original code section to patch when it is not the "
             "canonical .text/__text — e.g. a binary processed by a "
             "packer/protector that renamed it (.vmp0, UPX1, .themida). "
             "Default: format-specific .text/__text."),
    cl::init(""), cl::sub(PatchCmd));

//===----------------------------------------------------------------------===//
// Sigs-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> SigDir("sig-dir",
                            cl::desc("Directory containing .pat files"),
                            cl::init(""), cl::sub(SigsCmd), cl::sub(ScanCmd));

cl::opt<std::string>
    SigFile("sig-file",
            cl::desc("Byte signature (.pat) or library feature pack (.json)"),
            cl::init(""), cl::sub(SigsCmd), cl::sub(ScanCmd),
            cl::sub(DecompileCmd), cl::sub(FuncsCmd));

cl::opt<bool>
    SigAuto("auto", cl::desc("Auto-detect arch/format and load matching sigs"),
            cl::sub(SigsCmd), cl::sub(ScanCmd), cl::sub(DecompileCmd),
            cl::sub(FuncsCmd));

cl::opt<std::string>
    SigBase("sig-base",
            cl::desc("Signature tree to select from as --auto does (default: "
                     "signature/ beside neverd, then legacy signatures/ "
                     "beside neverd or in the current directory, then "
                     "NEVERD_SIGNATURE_DIR; signed macOS packages also "
                     "check Application Support)"),
            cl::init(""), cl::sub(SigsCmd), cl::sub(ScanCmd),
            cl::sub(DecompileCmd), cl::sub(FuncsCmd));

cl::opt<bool>
    SigFetch("fetch",
             cl::desc("Download the signature library beside NeverD "
                      "(Application Support for signed macOS packages)"),
             cl::sub(SigsCmd));

cl::opt<bool> SigFetchYes(
    "yes",
    cl::desc("Download the signature library without asking; without it, "
             "--fetch shows the download size and asks on a terminal, and "
             "refuses when standard input is not a terminal"),
    cl::sub(SigsCmd));

//===----------------------------------------------------------------------===//
// merge-project and setup-git
//===----------------------------------------------------------------------===//

cl::list<std::string> MergeProjectFiles(cl::Positional,
                                        cl::desc("<base> <ours> <theirs>"),
                                        cl::sub(MergeProjectCmd));
cl::opt<std::string> MergeProjectPath(
    "path", cl::desc("The merged file's path, for messages (git's %P)"),
    cl::init(""), cl::sub(MergeProjectCmd));
cl::opt<std::string> SetupGitFolder(cl::Positional,
                                    cl::desc("[<folder in the repository>]"),
                                    cl::init(""), cl::sub(SetupGitCmd));

//===----------------------------------------------------------------------===//
// Instruction-reference options
//===----------------------------------------------------------------------===//

cl::list<std::string> IsaMnemonics(cl::Positional, cl::desc("<mnemonic>..."),
                                   cl::ZeroOrMore, cl::sub(IsaCmd));

cl::opt<std::string> IsaArchitecture(
    "arch",
    cl::desc("Instruction set: x86_64, x86, aarch64, arm, mips, riscv64, "
             "powerpc, evm or sbf"),
    cl::value_desc("name"), cl::init(""), cl::sub(IsaCmd));

cl::opt<std::string> IsaLanguage(
    "lang",
    cl::desc("Language of the text: en, zh-CN, zh-TW, ja, ko, fr, de, es, it, "
             "ru or ar (default: from LC_ALL, LC_MESSAGES or LANG)"),
    cl::value_desc("code"), cl::init(""), cl::sub(IsaCmd));

cl::opt<bool> IsaList("list",
                      cl::desc("List the instructions the reference documents "
                               "for --arch instead of explaining one"),
                      cl::sub(IsaCmd));

cl::opt<bool> IsaJson("json", cl::desc("Print the reply as JSON"),
                      cl::sub(IsaCmd));

//===----------------------------------------------------------------------===//
// IR-reference options
//===----------------------------------------------------------------------===//

cl::list<std::string> IrNames(cl::Positional, cl::desc("<operation|topic>..."),
                              cl::ZeroOrMore, cl::sub(IrCmd));

cl::opt<std::string> IrLanguage(
    "lang",
    cl::desc("Language of the text: en, zh-CN, zh-TW, ja, ko, fr, de, es, it, "
             "ru or ar (default: from LC_ALL, LC_MESSAGES or LANG)"),
    cl::value_desc("code"), cl::init(""), cl::sub(IrCmd));

cl::opt<bool> IrList("list",
                     cl::desc("List the operations and topics the reference "
                              "documents instead of explaining one"),
                     cl::sub(IrCmd));

cl::opt<bool> IrJson("json", cl::desc("Print the reply as JSON"),
                     cl::sub(IrCmd));

//===----------------------------------------------------------------------===//
// Simplify-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> SimplifyExpr(cl::Positional, cl::desc("<expression>"),
                                  cl::init(""), cl::sub(SimplifyCmd));

cl::opt<std::string> SimplifyFile(
    "f", cl::desc("Read one expression per line from a file, or '-' for stdin"),
    cl::init(""), cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyWidth(
    "width",
    cl::desc("Bit width of every leaf without an explicit '#bits' suffix "
             "(default 32)"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyWidth),
    cl::sub(SimplifyCmd));

cl::opt<bool> SimplifyShallow(
    "shallow",
    cl::desc("Measure the expression as one region instead of walking into "
             "the subterms a single measurement has to treat as opaque"),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyMaxAtoms(
    "max-atoms",
    cl::desc(
        "Most distinct inputs one measurement may span; the cost is 2^n, "
        "so this is the dial between reach and time (0 keeps the default)"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxAtoms),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifyMaxWork(
    "max-work",
    cl::desc("Work budget for the layered walk and combinatorial polynomial "
             "search (0 keeps the default)"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxWork),
    cl::sub(SimplifyCmd));

cl::opt<bool> SimplifyExhaustive(
    "exhaustive",
    cl::desc(
        "Remove parser and active simplification/search resource ceilings"),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyVerifySamples(
    "verify-samples",
    cl::desc("Random assignments each rewrite is checked against before it is "
             "returned (0 keeps the default)"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyVerifySamples),
    cl::sub(SimplifyCmd));

cl::opt<bool> SimplifyAllowGrowth(
    "allow-growth",
    cl::desc("Return a rewrite even when it reads worse than what it "
             "replaces; for measuring the engine, not for using it"),
    cl::sub(SimplifyCmd));

cl::opt<bool> SimplifyStats(
    "stats",
    cl::desc("Print the work each expression cost and why any was left alone"),
    cl::sub(SimplifyCmd));

cl::opt<bool> SimplifyJson("json", cl::desc("Output as JSON"),
                           cl::sub(SimplifyCmd));

cl::opt<bool> SimplifySynthesize(
    "synthesize",
    cl::desc(
        "Search for a shorter expression and require an equivalence proof"),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long>
    SimplifyMaxCost("max-cost",
                    cl::desc("Largest synthesis candidate in grammar nodes"),
                    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxCost),
                    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifyMaxSamples(
    "max-samples", cl::desc("Discovery samples used to distinguish candidates"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxSamples),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyMaxLeaves(
    "max-leaves", cl::desc("Maximum independent synthesis leaves"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxLeaves),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyMaxConstants(
    "max-constants", cl::desc("Maximum synthesis literals"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyMaxConstants),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyStochasticSlots(
    "stochastic-slots", cl::desc("Straight-line stochastic search slots"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyStochasticSlots),
    cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifyStochasticRestarts(
    "stochastic-restarts", cl::desc("Independent stochastic search attempts"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyStochasticRestarts),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifyStochasticIterations(
    "stochastic-iterations", cl::desc("Mutations per stochastic restart"),
    cl::init(::neverd::limits::cli::kDefaultSimplifyStochasticIterations),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifySolverMaxConflicts(
    "solver-max-conflicts", cl::desc("SAT conflict budget"),
    cl::init(::neverd::limits::cli::kDefaultSimplifySolverMaxConflicts),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifySolverMaxPropagations(
    "solver-max-propagations", cl::desc("SAT propagation budget"),
    cl::init(::neverd::limits::cli::kDefaultSimplifySolverMaxPropagations),
    cl::sub(SimplifyCmd));

cl::opt<unsigned long long> SimplifySolverMaxWatchVisits(
    "solver-max-watch-visits", cl::desc("SAT watched-clause visit budget"),
    cl::init(::neverd::limits::cli::kDefaultSimplifySolverMaxWatchVisits),
    cl::sub(SimplifyCmd));

cl::opt<std::string> SimplifySolver(
    "solver", cl::desc("Proof backend: builtin or z3 (optional build feature)"),
    cl::init("builtin"), cl::sub(SimplifyCmd));

cl::opt<unsigned> SimplifySolverTimeoutMs(
    "solver-timeout-ms", cl::desc("Z3 per-check timeout (default 1000 ms)"),
    cl::init(::neverd::limits::cli::kDefaultSimplifySolverTimeoutMs),
    cl::sub(SimplifyCmd));

//===----------------------------------------------------------------------===//
// Optimize-IR-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> OptimizeIRInput(cl::Positional, cl::desc("<llvm-ir>"),
                                     cl::Required, cl::sub(OptimizeIRCmd));

cl::opt<std::string>
    OptimizeIROutput("o", cl::desc("Write committed LLVM IR to this file"),
                     cl::init(""), cl::sub(OptimizeIRCmd));

cl::opt<neverd_optimization_mode_t> OptimizeIRMode(
    "mode", cl::desc("Optimization pipeline mode"),
    cl::values(
        clEnumValN(NEVERD_OPTIMIZATION_MODE_CONSERVATIVE, "conservative",
                   "Standard LLVM optimization without semantic rewriting"),
        clEnumValN(NEVERD_OPTIMIZATION_MODE_THIN, "thin",
                   "Thin standard LLVM pipeline with semantic convergence"),
        clEnumValN(NEVERD_OPTIMIZATION_MODE_DEEP, "deep",
                   "Deep standard LLVM pipeline with semantic convergence")),
    cl::init(NEVERD_OPTIMIZATION_MODE_DEEP), cl::sub(OptimizeIRCmd));

cl::opt<neverd_llvm_optimization_level_t> OptimizeIRLevel(
    "llvm-level", cl::desc("Standard LLVM optimization level"),
    cl::values(clEnumValN(NEVERD_LLVM_OPTIMIZATION_O0, "O0", "LLVM O0"),
               clEnumValN(NEVERD_LLVM_OPTIMIZATION_O1, "O1", "LLVM O1"),
               clEnumValN(NEVERD_LLVM_OPTIMIZATION_O2, "O2", "LLVM O2"),
               clEnumValN(NEVERD_LLVM_OPTIMIZATION_O3, "O3", "LLVM O3")),
    cl::init(NEVERD_LLVM_OPTIMIZATION_O2), cl::sub(OptimizeIRCmd));

cl::opt<unsigned> OptimizeIRMaxRounds(
    "max-rounds", cl::desc("Semantic rounds per pass invocation"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRMaxRounds),
    cl::sub(OptimizeIRCmd));

cl::opt<bool>
    OptimizeIRSynthesize("synthesize",
                         cl::desc("Enable proof-gated expression synthesis"),
                         cl::sub(OptimizeIRCmd));

cl::opt<unsigned long long> OptimizeIRSynthesisMaxCost(
    "synthesis-max-cost",
    cl::desc("Largest synthesis candidate in grammar nodes"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisMaxCost),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSynthesisMaxSamples(
    "synthesis-max-samples", cl::desc("Synthesis discovery sample count"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisMaxSamples),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned> OptimizeIRSynthesisVerifySamples(
    "synthesis-verify-samples", cl::desc("Synthesis pre-proof sample count"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisVerifySamples),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSynthesisMaxWork(
    "synthesis-max-work", cl::desc("Synthesis search-work budget"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisMaxWork),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned> OptimizeIRSynthesisMaxLeaves(
    "synthesis-max-leaves", cl::desc("Maximum independent synthesis leaves"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisMaxLeaves),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned> OptimizeIRSynthesisMaxConstants(
    "synthesis-max-constants", cl::desc("Maximum synthesis literals"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisMaxConstants),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned> OptimizeIRSynthesisStochasticSlots(
    "synthesis-stochastic-slots", cl::desc("Stochastic search slots"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSynthesisStochasticSlots),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned> OptimizeIRSynthesisStochasticRestarts(
    "synthesis-stochastic-restarts", cl::desc("Stochastic search restarts"),
    cl::init(
        ::neverd::limits::cli::kDefaultOptimizeIRSynthesisStochasticRestarts),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSynthesisStochasticIterations(
    "synthesis-stochastic-iterations", cl::desc("Mutations per restart"),
    cl::init(
        ::neverd::limits::cli::kDefaultOptimizeIRSynthesisStochasticIterations),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSolverMaxConflicts(
    "solver-max-conflicts", cl::desc("SAT conflict budget"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSolverMaxConflicts),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSolverMaxPropagations(
    "solver-max-propagations", cl::desc("SAT propagation budget"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSolverMaxPropagations),
    cl::sub(OptimizeIRCmd));
cl::opt<unsigned long long> OptimizeIRSolverMaxWatchVisits(
    "solver-max-watch-visits", cl::desc("SAT watched-clause visit budget"),
    cl::init(::neverd::limits::cli::kDefaultOptimizeIRSolverMaxWatchVisits),
    cl::sub(OptimizeIRCmd));
cl::opt<bool> OptimizeIRExhaustive(
    "exhaustive", cl::desc("Remove convergence, search, and solver budgets"),
    cl::sub(OptimizeIRCmd));
cl::opt<bool> OptimizeIRJson("json",
                             cl::desc("Output result and telemetry as JSON"),
                             cl::sub(OptimizeIRCmd));

//===----------------------------------------------------------------------===//
// Driver-emulation-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> EmulateDriverInput(cl::Positional,
                                        cl::desc("<driver.sys>"), cl::Required,
                                        cl::sub(EmulateDriverCmd));
cl::opt<unsigned long long> DriverInstructionLimit(
    "instruction-limit",
    cl::desc("Maximum guest instructions (must be positive)"),
    cl::init(emulation::profile::DefaultInstructionLimit),
    cl::sub(EmulateDriverCmd));
cl::opt<std::string> DriverBackend(execution_cli::BackendOption,
                                   cl::desc(execution_cli::BackendHelp),
                                   cl::init(emulation::execution::Auto),
                                   cl::sub(EmulateDriverCmd));
cl::opt<std::string> DriverExecutionContract(
    execution_cli::ContractOption, cl::desc(execution_cli::ContractHelp),
    cl::init(emulation::execution::Legacy), cl::sub(EmulateDriverCmd));
cl::opt<std::string> DriverScenarioFile(
    "scenario", cl::desc("Strict driver lifecycle scenario JSON file"),
    cl::value_desc("path"), cl::init(""), cl::sub(EmulateDriverCmd));

cl::opt<std::string>
    CPUConfiguration(execution_cli::ConfigurationOption,
                     cl::desc(execution_cli::ConfigurationHelp),
                     cl::value_desc(execution_cli::ConfigurationValue),
                     cl::init(emulation::execution_report::EmptyConfiguration),
                     cl::sub(CPUCapabilitiesCmd));
cl::opt<bool> CPUProbeHost(execution_cli::ProbeHostOption,
                           cl::desc(execution_cli::ProbeHostHelp),
                           cl::init(false), cl::sub(CPUCapabilitiesCmd));

cl::opt<std::string> ProcessInput(cl::Positional, cl::desc(process_cli::Input),
                                  cl::Required, cl::sub(EmulateProcessCmd));
cl::opt<std::string> ProcessProfile(process_cli::ProfileOption,
                                    cl::desc(process_cli::ProfileHelp),
                                    cl::value_desc(process_cli::ProfileValue),
                                    cl::Required, cl::sub(EmulateProcessCmd));
cl::opt<std::string>
    ProcessOptions(process_cli::OptionsOption,
                   cl::desc(process_cli::OptionsHelp),
                   cl::value_desc(process_cli::OptionsValue),
                   cl::init(emulation::process_report::EmptyOptions),
                   cl::sub(EmulateProcessCmd));
cl::opt<std::string> ProcessOptionsFile(process_cli::OptionsFileOption,
                                        cl::desc(process_cli::OptionsFileHelp),
                                        cl::value_desc("path"),
                                        cl::sub(EmulateProcessCmd));
cl::opt<std::string> UnpackInput(cl::Positional, cl::desc(unpack_cli::Input),
                                 cl::Required, cl::sub(UnpackCmd));
cl::opt<std::string> UnpackOutput(unpack_cli::OutputOption,
                                  cl::desc(unpack_cli::OutputHelp),
                                  cl::value_desc(unpack_cli::OutputValue),
                                  cl::Required, cl::sub(UnpackCmd));
cl::opt<std::string> UnpackOptions(unpack_cli::OptionsOption,
                                   cl::desc(unpack_cli::OptionsHelp),
                                   cl::value_desc(unpack_cli::OptionsValue),
                                   cl::init(unpack::strings::EmptyOptions),
                                   cl::sub(UnpackCmd));

//===----------------------------------------------------------------------===//
// Translate-object-specific options
//===----------------------------------------------------------------------===//

cl::opt<std::string> TranslateObjectInput(cl::Positional,
                                          cl::desc("<exact-raw-x86-64-block>"),
                                          cl::Required,
                                          cl::sub(TranslateObjectCmd));

cl::opt<std::string> TranslateObjectOutput(
    "o", cl::desc("Write the AArch64 relocatable object to this file"),
    cl::value_desc("path"), cl::Required, cl::sub(TranslateObjectCmd));

cl::opt<TranslateObjectContainer> TranslateObjectFormat(
    "format", cl::desc("AArch64 object container"),
    cl::values(clEnumValN(TranslateObjectContainer::ELF, "elf", "ELF"),
               clEnumValN(TranslateObjectContainer::MachO, "macho", "Mach-O")),
    cl::init(TranslateObjectContainer::ELF), cl::sub(TranslateObjectCmd));

cl::opt<std::string> TranslateObjectEntry(
    "entry", cl::desc("Guest block entry address (hexadecimal)"),
    cl::value_desc("address"), cl::init("0"), cl::sub(TranslateObjectCmd));

cl::opt<unsigned long long> TranslateObjectGeneration(
    "generation",
    cl::desc("Executable-memory generation in the cache identity"),
    cl::value_desc("number"),
    cl::init(::neverd::limits::cli::kDefaultTranslateObjectGeneration),
    cl::sub(TranslateObjectCmd));

//===----------------------------------------------------------------------===//
// Update
//===----------------------------------------------------------------------===//

cl::opt<bool> CheckUpdate("check-update",
                          cl::desc("Report whether a newer NeverD release is "
                                   "available"),
                          cl::sub(cl::SubCommand::getTopLevel()));

cl::opt<bool> UpdateCheck("check",
                          cl::desc("Report whether a newer NeverD release is "
                                   "available"),
                          cl::sub(UpdateCmd));

cl::opt<std::string>
    UpdateChannel("channel", cl::desc("Update channel: stable or nightly"),
                  cl::value_desc("channel"), cl::init(""), cl::sub(UpdateCmd),
                  cl::sub(cl::SubCommand::getTopLevel()));

cl::opt<bool> UpdateYes("yes",
                        cl::desc("Download and apply the update without "
                                 "prompting"),
                        cl::sub(UpdateCmd));

cl::opt<bool> UpdateApply("apply",
                          cl::desc("Download and apply the update without "
                                   "prompting"),
                          cl::sub(UpdateCmd));

} // namespace neverd::cli
