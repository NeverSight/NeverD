//===- SemanticCAPITests.cpp - Public semantic C ABI tests ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../loader/WasmModuleWriter.h"
#include "gtest/gtest.h"

#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPI.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

constexpr size_t kLegacySimplifyOptionsEnd =
    offsetof(neverd_simplify_options, allow_growth) + sizeof(int);
static_assert(offsetof(neverd_simplify_options, exhaustive) ==
                  kLegacySimplifyOptionsEnd,
              "simplify options fields must remain append-only");
#if INTPTR_MAX == INT64_MAX
static_assert(offsetof(neverd_simplify_options, struct_size) == 0);
static_assert(offsetof(neverd_simplify_options, width) == 8);
static_assert(offsetof(neverd_simplify_options, shallow) == 12);
static_assert(offsetof(neverd_simplify_options, max_atoms) == 16);
static_assert(offsetof(neverd_simplify_options, max_work) == 24);
static_assert(offsetof(neverd_simplify_options, verify_samples) == 32);
static_assert(offsetof(neverd_simplify_options, allow_growth) == 36);
static_assert(offsetof(neverd_simplify_options, exhaustive) == 40);
static_assert(sizeof(neverd_simplify_result) == 112,
              "the legacy simplify result layout is frozen");
#endif
static_assert(offsetof(neverd_simplify_result, evidence_name) +
                      sizeof(const char *) ==
                  sizeof(neverd_simplify_result),
              "the legacy MBA result must not acquire new result fields");

llvm::json::Object parseObject(const char *Text) {
  EXPECT_NE(Text, nullptr);
  if (!Text)
    return {};
  llvm::Expected<llvm::json::Value> Parsed = llvm::json::parse(Text);
  EXPECT_TRUE(static_cast<bool>(Parsed));
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return {};
  }
  llvm::json::Object *Object = Parsed->getAsObject();
  EXPECT_NE(Object, nullptr);
  return Object ? std::move(*Object) : llvm::json::Object{};
}

std::string nestedVariable(size_t Depth) {
  std::string Expression(Depth, '(');
  Expression += 'x';
  Expression.append(Depth, ')');
  return Expression;
}

neverd_synthesize_options quickSynthesisOptions() {
  neverd_synthesize_options Options{};
  Options.struct_size = sizeof(Options);
  Options.max_cost = 5;
  Options.max_samples = 32;
  Options.verify_samples = 32;
  Options.max_work = size_t(1) << 18;
  return Options;
}

TEST(NeverDSemanticCAPI, StableEnumsAndNamesArePinned) {
  static_assert(std::is_same_v<neverd_proof_status_t, uint32_t>);
  static_assert(std::is_same_v<neverd_synthesis_outcome_t, uint32_t>);
  static_assert(std::is_same_v<neverd_optimization_stop_t, uint32_t>);
  static_assert(NEVERD_PROOF_NOT_RUN == 0);
  static_assert(NEVERD_PROOF_EQUIVALENT == 1);
  static_assert(NEVERD_PROOF_DIFFERENT == 2);
  static_assert(NEVERD_PROOF_UNKNOWN == 3);
  static_assert(NEVERD_PROOF_INVALID == 4);
  static_assert(NEVERD_SYNTHESIS_NOT_APPLICABLE == 0);
  static_assert(NEVERD_SYNTHESIS_ALREADY_SHORTEST == 1);
  static_assert(NEVERD_SYNTHESIS_TOO_MANY_INPUTS == 2);
  static_assert(NEVERD_SYNTHESIS_SEARCH_BUDGET_EXHAUSTED == 3);
  static_assert(NEVERD_SYNTHESIS_COUNTEREXAMPLE == 4);
  static_assert(NEVERD_SYNTHESIS_PROOF_INCOMPLETE == 5);
  static_assert(NEVERD_SYNTHESIS_REWRITTEN == 6);
  static_assert(NEVERD_OPTIMIZATION_STABLE == 0);
  static_assert(NEVERD_OPTIMIZATION_CYCLE_DETECTED == 1);
  static_assert(NEVERD_OPTIMIZATION_BUDGET_EXHAUSTED == 2);
  static_assert(NEVERD_OPTIMIZATION_VERIFICATION_FAILED == 3);
  static_assert(NEVERD_OPTIMIZATION_INPUT_INVALID == 4);

  EXPECT_STREQ(neverd_proof_status_name(NEVERD_PROOF_NOT_RUN), "not-run");
  EXPECT_STREQ(neverd_proof_status_name(NEVERD_PROOF_EQUIVALENT), "equivalent");
  EXPECT_STREQ(neverd_proof_status_name(NEVERD_PROOF_DIFFERENT), "different");
  EXPECT_STREQ(neverd_proof_status_name(NEVERD_PROOF_UNKNOWN), "unknown");
  EXPECT_STREQ(neverd_proof_status_name(NEVERD_PROOF_INVALID), "invalid");
  EXPECT_STREQ(
      neverd_proof_status_name(static_cast<neverd_proof_status_t>(255)),
      "invalid");

  const char *SynthesisNames[] = {"not-applicable",  "already-shortest",
                                  "too-many-inputs", "search-budget-exhausted",
                                  "counterexample",  "proof-incomplete",
                                  "rewritten"};
  for (unsigned I = 0; I < 7; ++I)
    EXPECT_STREQ(neverd_synthesis_outcome_name(
                     static_cast<neverd_synthesis_outcome_t>(I)),
                 SynthesisNames[I]);
  EXPECT_STREQ(neverd_synthesis_outcome_name(
                   static_cast<neverd_synthesis_outcome_t>(255)),
               "invalid");

  const char *StopNames[] = {"stable", "cycle-detected", "budget-exhausted",
                             "verification-failed", "input-invalid"};
  for (unsigned I = 0; I < 5; ++I)
    EXPECT_STREQ(neverd_optimization_stop_name(
                     static_cast<neverd_optimization_stop_t>(I)),
                 StopNames[I]);
  EXPECT_STREQ(neverd_optimization_stop_name(
                   static_cast<neverd_optimization_stop_t>(255)),
               "invalid");
}

TEST(NeverDSemanticCAPI, EmulationFeaturesMatchLibraryConfiguration) {
  const auto Features = neverd_emulation_features_v1();
  EXPECT_EQ(bool(Features & NEVERD_EMULATION_PROCESS),
            bool(TEST_CPU_EMULATION || TEST_DRIVER_EMULATION));
  EXPECT_EQ(bool(Features & NEVERD_EMULATION_DRIVER),
            bool(TEST_DRIVER_EMULATION));
}

TEST(NeverDSemanticCAPI, ConstraintResultsKeepWidthsAndIncompleteness) {
  auto Solve = [](const char *Expression) {
    const char *JSON = neverd_solve_constraints_json_v1(Expression, 0);
    auto Object = parseObject(JSON);
    neverd_free_string(JSON);
    return Object;
  };
  const auto Sat = Solve("x#64 + 1#64 == 0#64");
  EXPECT_EQ(Sat.getString("status"), "sat");
  const auto *Model = Sat.getArray("model");
  ASSERT_NE(Model, nullptr);
  ASSERT_EQ(Model->size(), 1u);
  const auto *Assignment = Model->front().getAsObject();
  ASSERT_NE(Assignment, nullptr);
  EXPECT_EQ(Assignment->getString("name"), "x");
  EXPECT_EQ(Assignment->getInteger("width"), 64);
  EXPECT_EQ(Assignment->getString("value"), "0xffffffffffffffff");

  const auto Unsat = Solve("x == 0 && x == 1");
  EXPECT_EQ(Unsat.getString("status"), "unsat");
  EXPECT_EQ(Unsat.get("model"), nullptr);
  // Legal syntax beyond the bounded bit-blaster's width is not a proof.
  const auto Unknown = Solve("x#512 == 1#512");
  EXPECT_EQ(Unknown.getString("status"), "unknown");
  EXPECT_EQ(Unknown.get("model"), nullptr);
  for (const char *Text : {static_cast<const char *>(nullptr), "x +"}) {
    const auto Invalid = Solve(Text);
    EXPECT_EQ(Invalid.getBoolean("ok"), false);
    EXPECT_TRUE(Invalid.getString("error"));
    EXPECT_TRUE(Invalid.getInteger("offset"));
    EXPECT_EQ(Invalid.get("status"), nullptr);
  }
}

llvm::json::Object vmDocument(const std::string &Path, const char *Format,
                              neverd_cancel_probe_fn Stop = nullptr,
                              void *Context = nullptr) {
  const char *JSON =
      neverd_vm_document_json_v1(Path.c_str(), Format, Stop, Context);
  auto Report = parseObject(JSON);
  neverd_free_string(JSON);
  return Report;
}

// The carrier initializes the frame at the same address as the first
// instruction. It cannot prove a line for that row. An actual surviving
// computation or return can identify its own line, local to this definition.
void checkVMArithmeticLines(llvm::StringRef Source,
                            const llvm::json::Array &Code, char Operator) {
  EXPECT_FALSE(Code.front().getAsObject()->get("source_line"));
  EXPECT_FALSE(Code.front().getAsObject()->get("source_spans"));
  bool Found = false;
  for (size_t I : {2u, 3u}) {
    const auto &Row = *Code[I].getAsObject();
    const auto Line = Row.getInteger("source_line");
    if (!Line)
      continue;
    ASSERT_GT(*Line, 0);
    auto Tail = Source;
    for (int64_t L = 1; L < *Line; ++L)
      Tail = Tail.split('\n').second;
    const auto Text = Tail.split('\n').first;
    EXPECT_TRUE(I == 2 ? Text.contains(Operator) : Text.contains("return"))
        << Text.str();
    Found = true;
  }
  EXPECT_TRUE(Found) << Source.str();
}

TEST(NeverDSemanticCAPI, VMDocumentWasmUsesModuleIndicesAndDefinitions) {
  // Import env.f as function 0. Only add and sub have bodies in this file.
  using namespace wasm_test;
  auto Module =
      header() + section(1, vec({Bytes{FuncType, 2, I32, I32, 1, I32}})) +
      section(2, vec({name("env") + name("f") + Bytes{0, 0}})) +
      section(3, vec({Bytes{0}, Bytes{0}})) +
      section(7, vec({name("add") + Bytes{0, 1}, name("sub") + Bytes{0, 2}})) +
      section(10, vec({body({}, {0x20, 0, 0x20, 1, 0x6a, End}),
                       body({}, {0x20, 0, 0x20, 1, 0x6b, End})}));
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("module", "wasm", Path));
  llvm::FileRemover Remove(Path);
  const std::string Input(Path);
  const auto Read = [&] {
    std::error_code Error;
    llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
    EXPECT_FALSE(Error) << Error.message();
    Out.write(reinterpret_cast<const char *>(Module.data()), Module.size());
    Out.close();
    return vmDocument(Input, "wasm");
  };
  const auto Report = Read();
  EXPECT_EQ(Report.getString("schema"), "language-recovery-v1");
  EXPECT_EQ(Report.getString("language"), "WebAssembly");
  EXPECT_EQ(Report.getString("status"), "reconstructed_source");
  EXPECT_EQ(Report.getString("input_sha256"),
            "7da76f5c74102167b5c95ce1d95033d74c33de1b33a14c8c114b9da80b62af0a");
  EXPECT_EQ(Report.getInteger("root"), 1);
  const auto *Functions = Report.getArray("functions");
  ASSERT_TRUE(Functions && Functions->size() == 2);
  for (unsigned K = 0; K < 2; ++K) {
    const auto *F = (*Functions)[K].getAsObject();
    ASSERT_NE(F, nullptr);
    EXPECT_EQ(F->getInteger("id"), K + 1);
    EXPECT_EQ(F->getString("name"), K ? "sub" : "add");
    EXPECT_FALSE(F->get("component"));
    EXPECT_FALSE(F->get("entry"));
    const auto Source = F->getString("source").value_or("");
    EXPECT_TRUE(Source.contains(K ? "int32_t sub(" : "int32_t add("))
        << Source.str();
    EXPECT_FALSE(Source.contains(K ? "int32_t add(" : "int32_t sub("));
    EXPECT_FALSE(Source.contains("#include"));
    EXPECT_FALSE(Source.contains("neverd.entry:"));
    const auto *Code = F->getArray("instructions");
    ASSERT_TRUE(Code && Code->size() == 4);
    // No implicit outer block. PCs are relative to the first instruction.
    const auto &First = *Code->front().getAsObject();
    EXPECT_EQ(First.getString("opcode"), "local.get");
    EXPECT_EQ(First.getInteger("local"), 0);
    EXPECT_EQ(First.getInteger("offset"), 53 + K * 8);
    EXPECT_EQ(First.getInteger("pc"), 0);
    const auto &Op = *(*Code)[2].getAsObject();
    EXPECT_EQ(Op.getString("opcode"), K ? "i32.sub" : "i32.add");
    EXPECT_EQ(Op.getInteger("pc"), 4);
    EXPECT_EQ(Op.getInteger("offset"), 57 + K * 8);
    checkVMArithmeticLines(Source, *Code, K ? '-' : '+');
  }

  // The first definition now contains an unread opcode. The second retains
  // its identity, its own source and the initial selection.
  Module[57] = 0xff;
  const auto Partial = Read();
  EXPECT_EQ(Partial.getString("status"), "partial_reconstruction");
  EXPECT_EQ(Partial.getInteger("root"), 2);
  Functions = Partial.getArray("functions");
  ASSERT_TRUE(Functions && Functions->size() == 2);
  const auto &Refused = *Functions->front().getAsObject();
  EXPECT_FALSE(Refused.get("source"));
  EXPECT_EQ(Refused.getBoolean("decode_complete"), false);
  EXPECT_FALSE(Refused.getArray("diagnostics")->empty());
  EXPECT_EQ(Functions->back().getAsObject()->getString("name"), "sub");
  const auto Malformed = vmDocument(Input, "cil");
  EXPECT_EQ(Malformed.getString("status"), "malformed");
  EXPECT_TRUE(Malformed.getArray("functions")->empty());
  EXPECT_FALSE(Malformed.getArray("diagnostics")->empty());
  const auto Invalid = vmDocument(Input, nullptr);
  EXPECT_EQ(Invalid.getString("status"), "invalid_request");
  EXPECT_FALSE(Invalid.get("language"));
  EXPECT_FALSE(Invalid.get("profile"));
  EXPECT_FALSE(Invalid.get("evidence"));

  // The implicit outer block does not shift the reported catch PCs.
  Module = header() +
           section(1, vec({{FuncType, 0, 1, I32}, {FuncType, 1, I32, 0}})) +
           section(3, vec({{0}})) + section(13, vec({{0, 1}})) +
           section(10, vec({body({}, {0x06, I32, 0x41, 5, 0x08, 0, 0x07, 0, End,
                                      End})}));
  const auto Caught = Read();
  ASSERT_EQ(Caught.getString("status"), "reconstructed_source");
  const auto *CaughtFunctions = Caught.getArray("functions");
  ASSERT_TRUE(CaughtFunctions && CaughtFunctions->size() == 1);
  const auto *Protected =
      CaughtFunctions->front().getAsObject()->getArray("instructions");
  ASSERT_TRUE(Protected && Protected->size() == 6);
  EXPECT_EQ(Protected->front().getAsObject()->getString("argument"),
            "(result i32)");
  EXPECT_EQ((*Protected)[2].getAsObject()->getString("opcode"), "throw");
  EXPECT_EQ((*Protected)[3].getAsObject()->getInteger("operand"), 0);
  EXPECT_EQ((*Protected)[3].getAsObject()->getInteger("pc"), 6);

  // A try opens a label, a delegate closes only its own try, and a catch
  // changes the arm without pushing a label.
  Module =
      header() + section(1, vec({{FuncType, 0, 0}})) + section(3, vec({{0}})) +
      section(10,
              vec({body({}, {0x02, 0x40, 0x06, 0x40, 0x06, 0x40, 0x18, 0, 0x41,
                             0, 0x0e, 1, 0, 1, 0x19, End, End, End})}));
  const auto Delegated = Read();
  const auto *DefsWithTry = Delegated.getArray("functions");
  ASSERT_TRUE(DefsWithTry && DefsWithTry->size() == 1);
  const auto *OpsWithTry =
      DefsWithTry->front().getAsObject()->getArray("instructions");
  ASSERT_TRUE(OpsWithTry && OpsWithTry->size() == 10);
  EXPECT_EQ((*OpsWithTry)[5].getAsObject()->getString("argument"), "0 1");

  // A table contains label depths, not byte offsets or block indices.
  Module =
      header() + section(1, vec({Bytes{FuncType, 1, I32, 1, I32}})) +
      section(3, vec({Bytes{0}})) +
      section(10,
              vec({body({}, {0x02, 0x40, 0x02, 0x40, 0x20, 0x00, 0x0e, 0x02,
                             0x00, 0x01, 0x01, End, End, 0x41, 0x00, End})}));
  const auto Branches = Read();
  const auto *Defs = Branches.getArray("functions");
  ASSERT_TRUE(Defs && Defs->size() == 1);
  const auto *Ops = Defs->front().getAsObject()->getArray("instructions");
  ASSERT_TRUE(Ops && Ops->size() == 8);
  EXPECT_EQ((*Ops)[3].getAsObject()->getString("argument"), "0 1 1");

  // Keep both halves of the constant and the validated lane in the document.
  Module = header() + section(1, vec({{FuncType, 0, 1, I32}})) +
           section(3, vec({Bytes{0}})) +
           section(10, vec({body({}, {0xfd, 0x0c, 0,    1,    2,  3,  4,  5,
                                      6,    7,    8,    9,    10, 11, 12, 13,
                                      14,   15,   0xfd, 0x1b, 3,  End})}));
  const auto Vector = Read();
  const auto *VectorFunctions = Vector.getArray("functions");
  ASSERT_TRUE(VectorFunctions && VectorFunctions->size() == 1);
  const auto *VectorOps =
      VectorFunctions->front().getAsObject()->getArray("instructions");
  ASSERT_TRUE(VectorOps && VectorOps->size() == 3);
  EXPECT_EQ(VectorOps->front().getAsObject()->getString("argument"),
            "0x0f0e0d0c0b0a09080706050403020100");
  EXPECT_EQ((*VectorOps)[1].getAsObject()->getInteger("operand"), 3);
  EXPECT_EQ((*VectorOps)[1].getAsObject()->getInteger("pc"), 18);

  // These two exports would have the same C identifier. Only the document
  // carries their original names; the third, unnamed function keeps its label.
  const auto Zero = body({}, {0x41, 0, End});
  Module =
      header() + section(1, vec({Bytes{FuncType, 0, 1, I32}})) +
      section(3, vec({Bytes{0}, Bytes{0}, Bytes{0}})) +
      section(7, vec({name("a-b") + Bytes{0, 0}, name("a_b") + Bytes{0, 1}})) +
      section(10, vec({Zero, Zero, Zero}));
  const auto Named = Read();
  const auto *Labels = Named.getArray("functions");
  ASSERT_TRUE(Labels && Labels->size() == 3);
  const auto &First = *Labels->front().getAsObject();
  const auto &Second = *(*Labels)[1].getAsObject();
  EXPECT_EQ(First.getInteger("id"), 0);
  EXPECT_EQ(First.getString("name"), "a-b");
  EXPECT_TRUE(First.getString("source").value_or("").contains("int32_t a_b("));
  EXPECT_EQ(Second.getInteger("id"), 1);
  EXPECT_EQ(Second.getString("name"), "a_b");
  EXPECT_TRUE(
      Second.getString("source").value_or("").contains("int32_t a_b_func1("));
  EXPECT_EQ(Labels->back().getAsObject()->getString("name"), "func2");
  const char *JSON = neverd_wasm_recover_json_v1(
      Input.c_str(), R"({"functions":["a_b"]})", nullptr, nullptr);
  const auto Legacy = parseObject(JSON);
  neverd_free_string(JSON);
  ASSERT_EQ(Legacy.getBoolean("ok"), true);
  const auto *Names = Legacy.getArray("functions");
  ASSERT_TRUE(Names && Names->size() == 3);
  EXPECT_EQ(Names->front().getAsObject()->getString("name"), "a_b");
  EXPECT_EQ((*Names)[1].getAsObject()->getString("name"), "a_b_func1");
  EXPECT_EQ((*Names)[1].getAsObject()->getBoolean("selected"), false);

  // A narrow atomic has its own immediate and access width.
  Module = header() + section(1, vec({{FuncType, 1, I32, 1, I32}})) +
           section(3, vec({Bytes{0}})) + section(5, vec({{3, 1, 1}})) +
           section(10, vec({body({}, {0x20, 0, 0xFE, 0x13, 1, 12, End})}));
  const auto Atomic = Read();
  const auto *AtomicFunctions = Atomic.getArray("functions");
  ASSERT_TRUE(AtomicFunctions && AtomicFunctions->size() == 1);
  const auto *AtomicOps =
      AtomicFunctions->front().getAsObject()->getArray("instructions");
  ASSERT_TRUE(AtomicOps && AtomicOps->size() == 3);
  const auto &Access = *(*AtomicOps)[1].getAsObject();
  EXPECT_EQ(Access.getString("opcode"), "i32.atomic.load16_u");
  EXPECT_EQ(Access.getString("argument"), "offset=12 align=2");
  EXPECT_EQ(Access.getString("memory_order"), "seq_cst");
  EXPECT_EQ(Access.getInteger("access_bytes"), 2);

  // A complete, tiny on-disk module can still exceed the unpaged listing.
  // The reader must not hand an oversized body to lowering or publish a
  // prefix of it as a successful document.
  Bytes Code(neverd::sdk::kMaxVMDocumentInstructions, 0x01); // nop
  Code.push_back(End);
  Module = header() + section(1, vec({Bytes{FuncType, 0, 0}})) +
           section(3, vec({Bytes{0}})) + section(10, vec({body({}, Code)}));
  const auto Large = Read();
  EXPECT_EQ(Large.getString("status"), "budget_exceeded");
  EXPECT_TRUE(Large.getString("input_sha256"));
  ASSERT_NE(Large.getArray("functions"), nullptr);
  EXPECT_TRUE(Large.getArray("functions")->empty());
  EXPECT_FALSE(Large.getInteger("root"));
}

TEST(NeverDSemanticCAPI, WasmInspectionSeparatesImportsSlotsAndRuntimeCalls) {
  using namespace wasm_test;
  const auto Module =
      header() + section(1, vec({{FuncType, 1, I32, 1, I32}})) +
      section(2, vec({name("env") + name("tableBase") + Bytes{3, I32, 0},
                      name("env") + name("external") + Bytes{0, 0}})) +
      section(3, vec({{0}})) + section(4, vec({{0x70, 0, 6}})) +
      section(7, vec({name("choose") + Bytes{0, 1}})) +
      section(9, vec({Bytes{0, 0x23, 0, End} + vec({{1}, {0}})})) +
      section(10,
              vec({body({}, {0x20, 0, 0x10, 0, 0x20, 0, 0x11, 0, 0, End})}));
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("inspect", "wasm", Path));
  llvm::FileRemover Remove(Path);
  std::error_code Error;
  llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
  ASSERT_FALSE(Error);
  Out.write(reinterpret_cast<const char *>(Module.data()), Module.size());
  Out.close();
  const auto query = [&](const std::string &Options) {
    const auto *Raw = neverd_wasm_recover_json_v1(Path.c_str(), Options.c_str(),
                                                  nullptr, nullptr);
    auto Report = parseObject(Raw);
    neverd_free_string(Raw);
    return Report;
  };
  const auto Info = query(R"({"inspect":{"part":"summary"}})");
  ASSERT_EQ(Info.getBoolean("ok"), true);
  EXPECT_EQ(Info.getInteger("imported_functions"), 1);
  EXPECT_EQ(Info.getInteger("defined_functions"), 1);
  const auto Calls =
      query(R"({"inspect":{"part":"calls","function_index":1,"limit":1}})");
  ASSERT_EQ(Calls.getInteger("total"), 2);
  EXPECT_EQ(Calls.getInteger("next_offset"), 1);
  const auto &Direct = *Calls.getArray("items")->front().getAsObject();
  EXPECT_EQ(Direct.getInteger("callee_index"), 0);
  EXPECT_EQ(Direct.getBoolean("imported"), true);
  const auto Page =
      query(R"({"inspect":{"part":"calls","function_index":1,"offset":1}})");
  ASSERT_EQ(Page.getBoolean("complete"), true);
  const auto &Indirect = *Page.getArray("items")->front().getAsObject();
  EXPECT_EQ(Indirect.getString("resolution"), "runtime");
  EXPECT_FALSE(Indirect.get("callee_index"));
  EXPECT_EQ(Indirect.getInteger("table"), 0);
  const auto Callers =
      query(R"({"inspect":{"part":"callers","function_index":0}})");
  ASSERT_EQ(Callers.getInteger("total"), 1);
  EXPECT_EQ(Callers.getInteger("indirect_sites"), 1);
  const auto &Edge = *Callers.getArray("items")->front().getAsObject();
  EXPECT_EQ(Edge.getInteger("caller_index"), 1);
  EXPECT_EQ(Edge.getInteger("offset"), Direct.getInteger("offset"));
  const auto Flow = query(R"({"inspect":{"part":"flow","function_index":1}})");
  ASSERT_EQ(Flow.getBoolean("ok"), true);
  EXPECT_EQ(Flow.getInteger("indirect_sites"), 1);
  EXPECT_EQ(Flow.getInteger("import_sites"), 1);
  EXPECT_EQ(Flow.getBoolean("analysis_complete"), false);
  const auto PathToImport = query(
      R"({"inspect":{"part":"path","function_index":1,"target_index":0}})");
  ASSERT_EQ(PathToImport.getBoolean("found"), true);
  ASSERT_EQ(PathToImport.getInteger("total"), 1);
  EXPECT_EQ(
      PathToImport.getArray("items")->front().getAsObject()->getInteger("pc"),
      Direct.getInteger("pc"));
  auto Slot = query(R"({"inspect":{"part":"slot","slot":3,"table_base":3}})");
  EXPECT_EQ(Slot.getString("resolution"), "initial");
  EXPECT_EQ(Slot.getInteger("function_index"), 1);
  Slot = query(R"({"inspect":{"part":"slot","slot":4,"table_base":3}})");
  EXPECT_EQ(Slot.getBoolean("imported"), true);
  EXPECT_EQ(Slot.getString("name"), "external");
  for (const auto *Invalid :
       {R"({"inspect":{"part":"slot","slot":3}})",
        R"({"inspect":{"part":"flow","function_index":0}})",
        R"({"inspect":{"part":"path","function_index":1}})",
        R"({"inspect":{"part":"path","function_index":1,"target_index":2}})",
        R"({"inspect":{"part":"callers","function_index":1,"max_depth":2}})",
        R"({"inspect":{"part":"fields","function_index":1,"max_depth":0}})",
        R"({"inspect":{"part":"slot","slot":2,"table_base":3}})",
        R"({"inspect":{"part":"instructions","function_index":0}})",
        R"({"inspect":{"part":"calls","function_index":2}})",
        R"({"inspect":{"part":"calls","function_index":1,"limit":0}})",
        R"({"inspect":{"part":"tables","ignored":2}})",
        R"({"inspect":{"part":"types"},"source":false})"})
    EXPECT_EQ(query(Invalid).getBoolean("ok"), false) << Invalid;
}

TEST(NeverDSemanticCAPI, WasmPathsAndFieldOriginsRespectCallSites) {
  using namespace wasm_test;
  const auto Module =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32},
                      {FuncType, 2, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {1}, {0}, {0}, {0}, {1}, {0}, {0}, {0}})) +
      section(5, vec({{0, 1}})) +
      section(
          10,
          vec({// 0 reads a nested address. 1 forwards it. 2 calls 1
               // on two different bases.
               body({}, {0x20, 0, 0x28, 2, 8, End}),
               body({}, {0x20, 0, 0x10, 0, End}),
               body({}, {0x20, 0, 0x10, 1, 0x41, 42, 0x36, 2, 16, 0x20, 1, 0x10,
                         1, 0x28, 2, 16, End}),
               // 3 cannot call 0, even inside a new block after return.
               body({}, {0x20, 0, 0x0f, 0x02, 0x40, 0x20, 0, 0x10, 0, 0x1a, End,
                         0x00, End}),
               body({}, {0x20, 0, 0x10, 4, End}), body({}, {0xff, End}),
               // Distinct bases at a join never identify a single parameter.
               body({}, {0x20, 0, 0x04, 0x40, 0x20, 1, 0x21, 0, End, 0x20, 0,
                         0x28, 2, 4, End}),
               // A later local.tee cannot clobber the input before the load.
               body({}, {0x20, 0, 0x04, 0x40, 0x01, End, 0x20, 0, 0x28, 2, 8,
                         0x22, 0, 0x41, 7, 0x71, End}),
               // Repeated calls can share the same large frame summary.
               body({unsignedLEB(49000) + Bytes{I32}}, {0x20, 0, End}),
               body({}, {0x20, 0,    0x10, 8,    0x10, 8, 0x10, 8,
                         0x10, 8,    0x10, 8,    0x10, 8, 0x10, 8,
                         0x1a, 0x20, 0,    0x28, 2,    8, End})}));
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("flow", "wasm", Path));
  llvm::FileRemover Remove(Path);
  std::error_code Error;
  llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
  ASSERT_FALSE(Error);
  Out.write(reinterpret_cast<const char *>(Module.data()), Module.size());
  Out.close();
  const auto query = [&](std::string Fields) {
    auto Options = "{\"inspect\":{" + Fields + "}}";
    auto *Raw = neverd_wasm_recover_json_v1(Path.c_str(), Options.c_str(),
                                            nullptr, nullptr);
    auto Report = parseObject(Raw);
    neverd_free_string(Raw);
    return Report;
  };
  auto Callers = query(R"("part":"callers","function_index":0)");
  ASSERT_EQ(Callers.getInteger("total"), 1);
  EXPECT_EQ(Callers.getBoolean("analysis_complete"), false);
  EXPECT_EQ(Callers.getInteger("skipped_bodies"), 1);
  EXPECT_EQ(Callers.getInteger("first_skipped_index"), 5);
  auto Route = query(R"("part":"path","function_index":2,"target_index":0)");
  ASSERT_EQ(Route.getInteger("total"), 2);
  EXPECT_EQ(Route.getBoolean("found"), true);
  EXPECT_EQ(Route.getBoolean("analysis_complete"), true);
  EXPECT_EQ(Route.getArray("items")->front().getAsObject()->getInteger("pc"),
            2);
  EXPECT_EQ(
      Route.getArray("items")->back().getAsObject()->getInteger("callee_index"),
      0);
  auto Short = query(
      R"("part":"path","function_index":2,"target_index":0,"max_depth":1)");
  EXPECT_EQ(Short.getBoolean("found"), false);
  EXPECT_EQ(Short.getBoolean("analysis_complete"), false);
  EXPECT_EQ(query(R"("part":"path","function_index":4,"target_index":0)")
                .getBoolean("found"),
            false);
  auto Fields = query(R"("part":"fields","function_index":2,"max_depth":2)");
  ASSERT_EQ(Fields.getInteger("total"), 4);
  auto &Items = *Fields.getArray("items");
  for (unsigned N : {0u, 1u}) {
    auto &Inner = *Items[2 * N].getAsObject();
    auto &Outer = *Items[2 * N + 1].getAsObject();
    EXPECT_EQ(Inner.getInteger("displacement"), 8);
    EXPECT_EQ(Outer.getInteger("displacement"), 16);
    EXPECT_EQ(Outer.getString("access"), N ? "read" : "write");
    auto &Address = *Outer.getObject("address");
    EXPECT_EQ(Address.getInteger("parameter"), N);
    ASSERT_NE(Address.getArray("steps"), nullptr);
    auto &Step = *Address.getArray("steps")->back().getAsObject();
    EXPECT_EQ(Step.getInteger("offset"), Inner.getInteger("offset"));
    EXPECT_EQ(Step.getString("opcode"), "i32.load");
  }
  auto Merge = query(R"("part":"fields","function_index":6)");
  ASSERT_EQ(Merge.getInteger("total"), 1);
  EXPECT_EQ(Merge.getArray("items")
                ->front()
                .getAsObject()
                ->getObject("address")
                ->getString("kind"),
            "unknown");
  EXPECT_EQ(Merge.getInteger("unresolved_address_roots"), 1);
  auto Mask = query(R"("part":"flow","function_index":7)");
  ASSERT_EQ(Mask.getInteger("unresolved_address_roots"), 0);
  auto *Origin =
      Mask.getArray("items")->back().getAsObject()->getObject("origin");
  ASSERT_NE(Origin, nullptr);
  EXPECT_EQ(Origin->getInteger("parameter"), 0);
  auto *Steps = Origin->getArray("steps");
  ASSERT_NE(Steps, nullptr);
  ASSERT_EQ(Steps->size(), 2u);
  EXPECT_EQ(Steps->back().getAsObject()->getString("opcode"), "i32.and");
  EXPECT_EQ(Steps->back().getAsObject()->getInteger("operand_bits"), 7);
  auto Bounded = query(R"("part":"fields","function_index":9)");
  ASSERT_EQ(Bounded.getInteger("total"), 1);
  EXPECT_EQ(Bounded.getBoolean("work_limited"), false);
  EXPECT_EQ(Bounded.getBoolean("complete"), true);
  EXPECT_EQ(Bounded.getBoolean("analysis_complete"), true);
  EXPECT_EQ(Bounded.getInteger("summary_hits"), 6);
  EXPECT_EQ(Bounded.getInteger("summaries_built"), 2);
  auto Uncached =
      query(R"("part":"fields","function_index":9,"reuse_summaries":false)");
  EXPECT_EQ(Uncached.getBoolean("work_limited"), true);
  EXPECT_EQ(Uncached.getBoolean("analysis_complete"), false);
  EXPECT_EQ(Uncached.getInteger("total"), 1);
  EXPECT_EQ(Uncached.getInteger("summary_hits"), 0);
  EXPECT_EQ(Fields.getInteger("summary_hits"), 2);
  auto Fresh = query(
      R"("part":"fields","function_index":2,"max_depth":2,"reuse_summaries":false)");
  ASSERT_NE(Fresh.getArray("items"), nullptr);
  EXPECT_EQ(*Fresh.getArray("items"), Items);
  EXPECT_EQ(Bounded.getInteger("unresolved_address_roots"), 0);
  auto Recursive = query(R"("part":"flow","function_index":4)");
  EXPECT_EQ(Recursive.getInteger("recursive_sites"), 1);
  EXPECT_EQ(query(R"("part":"fields","function_index":5)").getBoolean("ok"),
            false);
}

TEST(NeverDSemanticCAPI, WasmJoinsRequireAgreementIncludingLoopBackedges) {
  using namespace wasm_test;
  const Bytes Load{0x28, 2, 8, End};
  const auto Module =
      header() + section(1, vec({{FuncType, 2, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}})) +
      section(5, vec({{0, 1}})) +
      section(
          10,
          vec({// The result depends on the actual arguments at each call site.
               body({}, {0x20, 1, 0x04, I32, 0x20, 0, 0x05, 0x20, 1, End, End}),
               body({}, Bytes{0x20, 0, 0x20, 0, 0x10, 0, 0x28, 2, 8, 0x1a, 0x20,
                              0, 0x20, 1, 0x10, 0} +
                            Load),
               // An assignment from the same parameter in both arms.
               body({{1, I32}}, Bytes{0x20, 1, 0x04, 0x40, 0x20, 0, 0x21, 2,
                                      0x05, 0x20, 0, 0x21, 2, End, 0x20, 2} +
                                    Load),
               // A loop restores its initial address on every backedge.
               body({{1, I32}}, {0x20, 0, 0x21, 2,    0x03, 0x40, 0x20, 2,
                                 0x28, 2, 8,    0x1a, 0x20, 0,    0x21, 2,
                                 0x20, 1, 0x0d, 0,    End,  0x20, 2,    End}),
               // Another loop can replace the base.
               body({}, {0x03, 0x40, 0x20, 0, 0x28, 2, 8,   0x1a, 0x20, 1,
                         0x21, 0,    0x20, 1, 0x0d, 0, End, 0x20, 0,    End}),
               // Same address on a taken br_if and the fallthrough.
               body({}, Bytes{0x02, I32, 0x20, 0, 0x20, 1, 0x0d, 0, 0x1a, 0x20,
                              0, End} +
                            Load),
               // The result of a fresh load is never an earlier mutable read.
               body({}, Bytes{0x20, 1, 0x04, I32, 0x20, 0, 0x28, 2, 8, 0x05,
                              0x20, 0, 0x28, 2, 8, End} +
                            Load),
               // Unreachable assignments after a jump are not predecessors.
               body({},
                    Bytes{0x02, 0x40, 0x0c, 0, 0x20, 1, 0x21, 0, End, 0x20, 0} +
                        Load),
               // Dynamic base + (index << 2), then a separate displacement.
               body({}, Bytes{0x20, 0, 0x20, 1, 0x41, 2, 0x74, 0x6a} + Load),
               // 16 + (index & 31) * 4 cannot wrap.
               body({}, Bytes{0x41, 16, 0x20, 1, 0x41, 31, 0x71, 0x41, 4, 0x6c,
                              0x6a} +
                            Load)}));
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("joins", "wasm", Path));
  llvm::FileRemover Remove(Path);
  std::error_code Error;
  llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
  ASSERT_FALSE(Error);
  Out.write(reinterpret_cast<const char *>(Module.data()), Module.size());
  Out.close();
  for (int F = 1; F <= 9; ++F) {
    SCOPED_TRACE(F);
    const auto Options = R"({"inspect":{"part":"fields","function_index":)" +
                         std::to_string(F) + "}}";
    auto *Raw = neverd_wasm_recover_json_v1(Path.c_str(), Options.c_str(),
                                            nullptr, nullptr);
    auto Report = parseObject(Raw);
    neverd_free_string(Raw);
    ASSERT_EQ(Report.getBoolean("ok"), true);
    auto *Rows = Report.getArray("items");
    ASSERT_NE(Rows, nullptr);
    ASSERT_EQ(Rows->size(), F == 1 ? 2u : F == 6 ? 3u : 1u);
    if (F >= 8) {
      const auto *Item = Rows->front().getAsObject();
      const auto *Index = Item->getObject("indexed");
      ASSERT_NE(Index, nullptr);
      EXPECT_EQ(Item->getInteger("displacement"), 8);
      EXPECT_EQ(Index->getInteger("stride"), 4);
      EXPECT_EQ(Index->getBoolean("may_wrap"), F == 8);
      EXPECT_EQ(Index->getObject("index")->getInteger("parameter"), 1);
      if (F == 8)
        EXPECT_EQ(Index->getObject("base")->getInteger("parameter"), 0);
      else
        EXPECT_EQ(Index->getObject("base")->getInteger("bits"), 16);
      continue;
    }
    const auto &First = *Rows->front().getAsObject()->getObject("address");
    if (F == 4)
      EXPECT_EQ(First.getString("kind"), "unknown");
    else
      EXPECT_EQ(First.getInteger("parameter"), 0);
    EXPECT_EQ(Report.getInteger("unresolved_address_roots"),
              F == 1 || F == 4 || F == 6 ? 1 : 0);
  }
}

TEST(NeverDSemanticCAPI, WasmRangesAreScopedToEdgesAndActivations) {
  using namespace wasm_test;
  // leaf(i) reads at 1024 + i * 4. Its caller guards just the first
  // invocation. Both calls use the same summary and the same argument.
  const auto Module =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32},
                      {FuncType, 2, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {0}, {0}, {0}, {0}, {1}, {0}, {0}})) +
      section(4, vec({{0x70, 0, 4}})) + section(5, vec({{0, 1}})) +
      section(9, vec({{0, 0x41, 1, End, 3, 0, 1, 6}})) +
      section(
          10,
          vec({body({}, {0x20, 0, 0x41, 2, 0x74, 0x41, 0x80, 8, 0x6a, 0x28, 2,
                         0, End}),
               body({}, {0x20, 0, 0x41, 32, 0x49, 0x04, 0x40, 0x20, 0, 0x10, 0,
                         0x1a, End, 0x20, 0, 0x10, 0, End}),
               // A signed less-than alone still permits negative inputs.
               body({}, {0x20, 0, 0x41, 32, 0x48, 0x04, I32, 0x20, 0, 0x10, 0,
                         0x05, 0x41, 0, End, End}),
               // Increment to a sentinel. A larger step might skip the
               // sentinel.
               body({}, {0x41, 0,    0x21, 0,    0x03, 0x40, 0x20, 0,    0x10,
                         0,    0x1a, 0x20, 0,    0x41, 1,    0x6a, 0x22, 0,
                         0x41, 32,   0x47, 0x0d, 0,    End,  0x20, 0,    End}),
               body({}, {0x41, 0,    0x21, 0,    0x03, 0x40, 0x20, 0,    0x10,
                         0,    0x1a, 0x20, 0,    0x41, 2,    0x6a, 0x22, 0,
                         0x41, 31,   0x47, 0x0d, 0,    End,  0x20, 0,    End}),
               // A dynamic table index in [0,3], with one null and one
               // mismatched slot.
               body({}, {0x20, 0, 0x20, 0, 0x41, 3, 0x71, 0x11, 0, 0, End}),
               // A write to the tested local invalidates the earlier bound.
               body({}, {0x20, 0, 0x41, 32, 0x49, 0x04, I32, 0x20, 1,  0x21, 0,
                         0x20, 0, 0x10, 0,  0x05, 0x41, 0,   End,  End}),
               // Carry old - 1 only when old is nonzero.
               body({{1, I32}},
                    {0x41, 11,   0x21, 0,    0x03, 0x40, 0x20, 0,    0x10, 0,
                     0x1a, 0x20, 0,    0x22, 1,    0x41, 1,    0x6b, 0x21, 0,
                     0x20, 1,    0x0d, 0,    End,  0x20, 0,    End}),
               body({}, {0x20, 0, 0x41, 1, 0x11, 0, 0, End})}));
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("ranges", "wasm", Path));
  llvm::FileRemover Remove(Path);
  std::error_code Error;
  llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
  ASSERT_FALSE(Error);
  Out.write(reinterpret_cast<const char *>(Module.data()), Module.size());
  Out.close();
  for (int F = 1; F <= 8; ++F) {
    SCOPED_TRACE(F);
    const bool Table = F == 5 || F == 8;
    const std::string Query =
        std::string(R"({"inspect":{"part":")") + (Table ? "flow" : "fields") +
        R"(","function_index":)" + std::to_string(F) + "}}";
    const auto *Raw = neverd_wasm_recover_json_v1(Path.c_str(), Query.c_str(),
                                                  nullptr, nullptr);
    auto Report = parseObject(Raw);
    neverd_free_string(Raw);
    ASSERT_EQ(Report.getBoolean("ok"), true);
    auto *Rows = Report.getArray("items");
    ASSERT_NE(Rows, nullptr);
    ASSERT_FALSE(Rows->empty());
    const auto *First = Rows->front().getAsObject();
    if (Table) {
      EXPECT_EQ(First->getString("resolution"), "runtime");
      EXPECT_FALSE(First->get("callee_index"));
      const auto *Targets = First->getArray("initial_candidates");
      ASSERT_NE(Targets, nullptr);
      ASSERT_EQ(Targets->size(), F == 5 ? 2u : 1u);
      EXPECT_EQ(Targets->front().getAsObject()->getInteger("function_index"),
                0);
      EXPECT_EQ(Report.getBoolean("analysis_complete"), false);
      if (F == 5) {
        const auto *Issues = First->getArray("initial_issues");
        ASSERT_NE(Issues, nullptr);
        ASSERT_EQ(Issues->size(), 2u);
        EXPECT_EQ(Issues->back().getAsObject()->getString("reason"),
                  "type_mismatch");
      }
      continue;
    }
    auto *Index = First->getObject("indexed");
    ASSERT_NE(Index, nullptr);
    const bool Guarded = F == 1 || F == 3 || F == 7;
    EXPECT_EQ(Index->getBoolean("may_wrap"), !Guarded);
    EXPECT_EQ(Index->getInteger("index_max"),
              Guarded ? (F == 7 ? 11u : 31u) : UINT32_MAX);
    if (F == 1) {
      EXPECT_EQ(Report.getInteger("summary_hits"), 1);
      ASSERT_EQ(Rows->size(), 2u);
      EXPECT_EQ(Rows->back().getAsObject()->getObject("indexed")->getBoolean(
                    "may_wrap"),
                true);
    }
  }
}

TEST(NeverDSemanticCAPI, VMDocumentCILUsesTokensAndNeverLoadsNeighbors) {
  const auto Directory =
      neverd::pathFromUTF8(__FILE__).parent_path() / "../../Inputs/cil";
  const auto Input = neverd::pathToUTF8(Directory / "Methods.dll");
  const auto Report = vmDocument(Input, "cil");
  EXPECT_EQ(Report.getString("language"), "CIL");
  const auto *Functions = Report.getArray("functions");
  ASSERT_NE(Functions, nullptr);
  bool FoundAdd = false, FoundDeclaration = false;
  uint32_t Token = 0x06000000;
  for (const auto &Value : *Functions) {
    const auto &F = *Value.getAsObject();
    EXPECT_EQ(F.getInteger("id"), ++Token);
    if (F.getBoolean("has_body") == false) {
      FoundDeclaration = true;
      EXPECT_EQ(F.getString("status"), "metadata_only");
      EXPECT_FALSE(F.get("source"));
      EXPECT_TRUE(F.getArray("instructions")->empty());
    }
    if (F.getString("name") != "L::Add")
      continue;
    FoundAdd = true;
    const auto Source = F.getString("source").value_or("");
    EXPECT_TRUE(Source.contains("int32_t L__Add("));
    EXPECT_FALSE(Source.contains("L__AddChecked"));
    EXPECT_FALSE(Source.contains("neverd.entry:"));
    const auto *Code = F.getArray("instructions");
    ASSERT_TRUE(Code && Code->size() == 4);
    const auto &Op = *(*Code)[2].getAsObject();
    EXPECT_EQ(Op.getString("opcode"), "add");
    EXPECT_EQ(Op.getInteger("pc"), 2);
    EXPECT_EQ(Op.getInteger("offset"), 682);
    checkVMArithmeticLines(Source, *Code, '+');
  }
  EXPECT_TRUE(FoundAdd && FoundDeclaration);

  // A prefix and its operand belong to the next instruction. The PC and
  // file offset still identify the prefix, not the following opcode byte.
  const auto CheckPrefix = [&](llvm::StringRef Name, int64_t PC, int64_t Offset,
                               llvm::StringRef Opcode,
                               llvm::StringRef Argument) {
    SCOPED_TRACE(Name.str());
    for (const auto &Value : *Functions) {
      const auto &F = *Value.getAsObject();
      if (F.getString("name") != Name)
        continue;
      const auto *Code = F.getArray("instructions");
      ASSERT_TRUE(Code && Code->size() >= 2);
      const auto &Row = *(*Code)[Code->size() - 2].getAsObject();
      EXPECT_EQ(Row.getInteger("pc"), PC);
      EXPECT_EQ(Row.getInteger("offset"), Offset);
      EXPECT_EQ(Row.getString("opcode"), Opcode);
      EXPECT_EQ(Row.getString("argument"), Argument);
      return;
    }
    FAIL() << "missing method";
  };
  CheckPrefix("L::Ready", 0, 1286, "volatile. ldsfld", "0x0400000e");
  CheckPrefix("L::SetReady", 1, 1296, "volatile. stsfld", "0x0400000e");
  CheckPrefix("L::ModeHash", 5, 2177, "constrained. 0x02000002 callvirt",
              "0x0a00000a");

  // Facade.dll and Core.dll exist beside Uses.dll but no directories were
  // supplied. An unresolved signature does not erase its decoded body.
  const auto Uses =
      vmDocument(neverd::pathToUTF8(Directory / "references/Uses.dll"), "cil");
  Functions = Uses.getArray("functions");
  ASSERT_NE(Functions, nullptr);
  bool FoundUp = false;
  for (const auto &Value : *Functions) {
    const auto &F = *Value.getAsObject();
    if (F.getString("name") != "U::Up")
      continue;
    FoundUp = true;
    EXPECT_FALSE(F.get("source"));
    EXPECT_EQ(F.getBoolean("decode_complete"), true);
    EXPECT_FALSE(F.getArray("instructions")->empty());
    for (const auto &I : *F.getArray("instructions"))
      EXPECT_FALSE(I.getAsObject()->get("source_line"));
    EXPECT_TRUE(F.getArray("diagnostics")
                    ->front()
                    .getAsObject()
                    ->getString("message")
                    .value_or("")
                    .contains("another assembly's value type"));
  }
  EXPECT_TRUE(FoundUp);

  int Probes = 0;
  const auto Stopped = vmDocument(
      Input, "cil",
      [](void *Data) -> int { return ++*static_cast<int *>(Data) == 6; },
      &Probes);
  EXPECT_EQ(Stopped.getString("status"), "cancelled");
  EXPECT_TRUE(Stopped.getArray("functions")->empty());
  EXPECT_EQ(Stopped.getString("input_sha256"),
            Report.getString("input_sha256"));
  EXPECT_EQ(
      vmDocument(neverd::pathToUTF8(Directory), "cil").getString("status"),
      "io_error");
}

TEST(NeverDSemanticCAPI, CILRecoveryReportsMissingAndResolvedReferences) {
  const auto Directory = neverd::pathFromUTF8(__FILE__).parent_path() /
                         "../../Inputs/cil/references";
  const auto Input = neverd::pathToUTF8(Directory / "Uses.dll");
  auto Recover = [&](const char *Options) {
    const char *JSON = neverd_cil_recover_json_v1(Input.c_str(), Options);
    auto Report = parseObject(JSON);
    neverd_free_string(JSON);
    return Report;
  };
  auto Partial = Recover(nullptr);
  ASSERT_EQ(Partial.getBoolean("ok"), true);
  ASSERT_NE(Partial.getArray("methods"), nullptr);
  bool Found = false;
  for (const auto &Value : *Partial.getArray("methods")) {
    const auto *Method = Value.getAsObject();
    ASSERT_NE(Method, nullptr);
    if (Method->getString("full_name") != "U::Up")
      continue;
    Found = true;
    EXPECT_EQ(Method->getString("name"), "U__Up");
    EXPECT_EQ(Method->getBoolean("has_body"), true);
    EXPECT_TRUE(Method->getString("token").value_or("").starts_with("0x06"));
    EXPECT_TRUE(Method->getString("entry").value_or("").starts_with("0x"));
    EXPECT_TRUE(Method->getString("refusal").value_or("").contains(
        "another assembly's value type"));
  }
  EXPECT_TRUE(Found);
  std::string Options;
  llvm::raw_string_ostream(Options) << llvm::json::Value(llvm::json::Object{
      {"references",
       llvm::json::Array{neverd::pathToUTF8(Directory.parent_path()),
                         neverd::pathToUTF8(Directory)}}});
  auto Resolved = Recover(Options.c_str());
  ASSERT_EQ(Resolved.getBoolean("ok"), true);
  EXPECT_TRUE(Resolved.getString("source").value_or("").contains(
      "uint8_t U__Up(uint8_t a0)"));
  for (const char *Bad :
       {"[", "[]", R"({"unknown":true})", R"({"references":"here"})",
        R"({"references":[0]})", R"({"references":[""]})",
        R"({"references":["a\u0000b"]})"}) {
    SCOPED_TRACE(Bad);
    auto Failed = Recover(Bad);
    EXPECT_EQ(Failed.getBoolean("ok"), false);
    EXPECT_TRUE(Failed.getString("error"));
    EXPECT_FALSE(Failed.get("source"));
  }
}

// A WebAssembly module decompiles to C without a session, the module read
// and never run: all of it, the functions named, or only their names. A
// file that is no module, a function it does not define, invalid options
// and a cancelled recovery say why.
TEST(NeverDSemanticCAPI, WasmModuleDecompilesWithoutASession) {
  // add(i32, i32) -> i32 and sub(i32, i32) -> i32, exported, a memory, and
  // "key" placed at 0x400.
  const unsigned char Module[] = {
      0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01,
      0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x03, 0x03, 0x02, 0x00, 0x00,
      0x05, 0x03, 0x01, 0x00, 0x01, 0x07, 0x0d, 0x02, 0x03, 0x61, 0x64,
      0x64, 0x00, 0x00, 0x03, 0x73, 0x75, 0x62, 0x00, 0x01, 0x0a, 0x11,
      0x02, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b, 0x07, 0x00,
      0x20, 0x00, 0x20, 0x01, 0x6b, 0x0b, 0x0b, 0x0a, 0x01, 0x00, 0x41,
      0x80, 0x08, 0x0b, 0x03, 0x6b, 0x65, 0x79};
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("module", "wasm", Path));
  const auto Write = [&](size_t Size) {
    std::error_code Error;
    llvm::raw_fd_ostream Out(Path, Error, llvm::sys::fs::OF_None);
    ASSERT_FALSE(Error) << Error.message();
    Out.write(reinterpret_cast<const char *>(Module), Size);
  };
  Write(sizeof(Module));
  const auto Recover = [&](const std::string &Input, const char *Options,
                           neverd_cancel_probe_fn Stop = nullptr) {
    const char *JSON =
        neverd_wasm_recover_json_v1(Input.c_str(), Options, Stop, nullptr);
    auto Report = parseObject(JSON);
    neverd_free_string(JSON);
    return Report;
  };
  const std::string Input(Path);
  auto Report = Recover(Input, nullptr);
  EXPECT_EQ(Report.getBoolean("ok"), true);
  auto Source = Report.getString("source").value_or("").str();
  EXPECT_NE(Source.find("int32_t add(int32_t a0, int32_t a1)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("int32_t sub(int32_t a0, int32_t a1)"),
            std::string::npos)
      << Source;
  const auto *Functions = Report.getArray("functions");
  ASSERT_NE(Functions, nullptr);
  ASSERT_EQ(Functions->size(), 2u);
  const auto *Add = (*Functions)[0].getAsObject();
  ASSERT_NE(Add, nullptr);
  EXPECT_EQ(Add->getString("name"), "add");
  EXPECT_EQ(Add->getInteger("index"), 0);
  EXPECT_EQ(Add->getInteger("body_size"), 7);
  EXPECT_FALSE(Add->get("refusal"));
  EXPECT_FALSE(Add->get("selected"));
  const auto *Data = Report.getArray("data");
  ASSERT_NE(Data, nullptr);
  ASSERT_EQ(Data->size(), 1u);
  const auto *Key = (*Data)[0].getAsObject();
  ASSERT_NE(Key, nullptr);
  EXPECT_EQ(Key->getString("address"), "0x400");
  EXPECT_EQ(Key->getInteger("size"), 3);
  const auto FileOffset = std::stoull(
      Key->getString("file_offset").value_or("0").str(), nullptr, 16);
  ASSERT_LE(FileOffset + 3, sizeof(Module));
  EXPECT_EQ(std::string(reinterpret_cast<const char *>(Module) + FileOffset, 3),
            "key");

  // A function named by its C name or its index: only it is read.
  for (const char *Options :
       {R"({"functions":["sub"]})", R"({"functions":[1]})"}) {
    SCOPED_TRACE(Options);
    Report = Recover(Input, Options);
    EXPECT_EQ(Report.getBoolean("ok"), true);
    Source = Report.getString("source").value_or("").str();
    EXPECT_NE(Source.find("int32_t sub(int32_t a0, int32_t a1) {"),
              std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("int32_t add(int32_t a0, int32_t a1) {"),
              std::string::npos)
        << Source;
    Functions = Report.getArray("functions");
    ASSERT_NE(Functions, nullptr);
    ASSERT_EQ(Functions->size(), 2u);
    EXPECT_EQ((*Functions)[0].getAsObject()->getBoolean("selected"), false);
    EXPECT_FALSE((*Functions)[1].getAsObject()->get("selected"));
  }
  // Only the names: no code is read and no C written.
  Report = Recover(Input, R"({"source":false})");
  EXPECT_EQ(Report.getBoolean("ok"), true);
  EXPECT_FALSE(Report.get("source"));
  Functions = Report.getArray("functions");
  ASSERT_NE(Functions, nullptr);
  ASSERT_EQ(Functions->size(), 2u);
  EXPECT_EQ((*Functions)[1].getAsObject()->getString("name"), "sub");
  ASSERT_NE(Report.getArray("data"), nullptr);
  EXPECT_EQ(Report.getArray("data")->size(), 1u);

  // What it cannot do, and why.
  Report = Recover(Input, nullptr, [](void *) { return 1; });
  EXPECT_EQ(Report.getBoolean("ok"), false);
  EXPECT_EQ(Report.getBoolean("cancelled"), true);
  for (const char *Options : {R"({"functions":["mul"]})",
                              R"({"functions":[2]})", R"({"functions":[true]})",
                              R"({"source":1})", R"({"pages":1})", "[]", "{"}) {
    SCOPED_TRACE(Options);
    Report = Recover(Input, Options);
    EXPECT_EQ(Report.getBoolean("ok"), false);
    EXPECT_FALSE(Report.getString("error").value_or("").empty());
    EXPECT_FALSE(Report.get("cancelled"));
  }
  Write(4);
  for (const std::string &File : {Input, Input + ".missing"}) {
    SCOPED_TRACE(File);
    Report = Recover(File, nullptr);
    EXPECT_EQ(Report.getBoolean("ok"), false);
    EXPECT_FALSE(Report.getString("error").value_or("").empty());
    EXPECT_FALSE(Report.get("source"));
  }
  llvm::sys::fs::remove(Path);
}

TEST(NeverDSemanticCAPI, ConstraintListsSayWhetherOthersExist) {
  auto Solve = [](const char *Expression, unsigned Width,
                  const neverd_solve_constraints_options_v2 *Options) {
    const char *JSON =
        neverd_solve_constraints_json_v2(Expression, Width, Options);
    auto Object = parseObject(JSON);
    neverd_free_string(JSON);
    return Object;
  };
  auto Values = [](const llvm::json::Object &Report) {
    std::vector<std::string> Found;
    if (const auto *Models = Report.getArray("models"))
      for (const auto &Model : *Models)
        Found.push_back(Model.getAsArray()
                            ->front()
                            .getAsObject()
                            ->getString("value")
                            ->str());
    return Found;
  };
  neverd_solve_constraints_options_v2 Options{};
  Options.struct_size = sizeof(Options);
  // x * x == 4 has exactly eight 8-bit roots, the x equal to 2 or -2
  // modulo 64.
  Options.models = 9;
  const auto All = Solve("x * x == 4", 8, &Options);
  EXPECT_EQ(All.getString("status"), "sat");
  auto Roots = Values(All);
  std::sort(Roots.begin(), Roots.end());
  EXPECT_EQ(Roots, (std::vector<std::string>{"0x2", "0x3e", "0x42", "0x7e",
                                             "0x82", "0xbe", "0xc2", "0xfe"}));
  EXPECT_EQ(All.getBoolean("exhausted"), true);
  EXPECT_EQ(*All.get("model"), All.getArray("models")->front());
  // Asked for fewer, the answer does not claim there are no others.
  Options.models = 2;
  const auto Some = Solve("x * x == 4", 8, &Options);
  EXPECT_EQ(Values(Some).size(), 2u);
  EXPECT_EQ(Some.getBoolean("exhausted"), false);
  // An odd factor is invertible: one root, proved unique.
  const auto Unique = Solve("x * 3 == 7", 8, &Options);
  EXPECT_EQ(Values(Unique), (std::vector<std::string>{"0xad"}));
  EXPECT_EQ(Unique.getBoolean("exhausted"), true);

  // A caller built against a shorter struct is read only that far: budgets
  // beyond it, which would leave the search undecided, are not read.
  Options.max_conflicts = 1;
  Options.max_propagations = 1;
  Options.max_watch_visits = 1;
  Options.struct_size = offsetof(neverd_solve_constraints_options_v2, models) +
                        sizeof(Options.models);
  EXPECT_EQ(Solve("x * x == 4", 8, &Options).getString("status"), "sat");

  // A cancel probe stops a search that needs one.
  Options = {};
  Options.struct_size = sizeof(Options);
  Options.cancel = [](void *) { return 1; };
  const auto Stopped =
      Solve("x * y == 0x7fffffff && x > 1 && y > 1", 32, &Options);
  EXPECT_EQ(Stopped.getString("status"), "unknown");
  EXPECT_EQ(Stopped.getBoolean("stopped"), true);
  EXPECT_TRUE(Stopped.getString("reason"));

  Options.cancel = nullptr;
  Options.models = NEVERD_SOLVE_CONSTRAINTS_MAX_MODELS_V2 + 1;
  EXPECT_EQ(Solve("x == 1", 8, &Options).getBoolean("ok"), false);
  // No options reads as version 1, with the list added.
  const auto Plain = Solve("x == 1", 8, nullptr);
  EXPECT_EQ(Plain.getString("status"), "sat");
  EXPECT_EQ(Values(Plain), (std::vector<std::string>{"0x1"}));
}

TEST(NeverDSemanticCAPI, LegacySimplificationRemainsMBAOnly) {
  // The MBA rules can now reduce b >> b for b = x & 1. Use a distinct
  // shift count: for b = x & 15, b >> (b + 1) is zero and the count stays
  // within the word. Only synthesis finds the one-node candidate here.
  constexpr const char *Expression = "(x & 15) >> ((x & 15) + 1)";
  neverd_simplify_options Options{};
  Options.struct_size = sizeof(Options);
  neverd_simplify_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_simplify_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1);
  EXPECT_EQ(Result.changed, 0);
  EXPECT_NE(Result.outcome, NEVERD_SIMPLIFY_REWRITTEN);
  neverd_simplify_result_dispose(&Result);

  const char *JSON = neverd_simplify_expr_json(Expression, 32, 1);
  llvm::json::Object Object = parseObject(JSON);
  EXPECT_EQ(Object.get("proofStatus"), nullptr);
  EXPECT_EQ(Object.get("stop"), nullptr);
  EXPECT_EQ(Object.get("counterexample"), nullptr);
  neverd_free_string(JSON);

  auto Synthesis = quickSynthesisOptions();
  neverd_synthesize_result Proved{};
  Proved.struct_size = sizeof(Proved);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Synthesis, &Proved), 0);
  EXPECT_EQ(Proved.ok, 1);
  EXPECT_EQ(Proved.changed, 1);
  EXPECT_EQ(Proved.proof_status, NEVERD_PROOF_EQUIVALENT);
  EXPECT_STREQ(Proved.output, "0");
  neverd_synthesize_result_dispose(&Proved);
}

TEST(NeverDSemanticCAPI, ShortSimplifyOptionsDoNotReadAppendedFields) {
  neverd_simplify_options Options{};
  Options.struct_size = kLegacySimplifyOptionsEnd;
  Options.width = 65537;
  // This models non-owned storage immediately after the old struct.  A newer
  // library must use struct_size rather than observing it as an appended flag.
  Options.exhaustive = 1;
  neverd_simplify_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_simplify_expr("x", &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  ASSERT_NE(Result.error, nullptr);
  EXPECT_NE(std::string(Result.error).find("width"), std::string::npos);
  neverd_simplify_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, ExhaustiveSimplificationRemovesParserPolicyCeilings) {
  const std::string Deep = nestedVariable(520);
  neverd_simplify_options Options{};
  Options.struct_size = sizeof(Options);
  neverd_simplify_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_simplify_expr(Deep.c_str(), &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  ASSERT_NE(Result.error, nullptr);
  EXPECT_NE(std::string(Result.error).find("nests too deeply"),
            std::string::npos);
  neverd_simplify_result_dispose(&Result);

  Options.exhaustive = 1;
  Result = {};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_simplify_expr(Deep.c_str(), &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  neverd_simplify_result_dispose(&Result);

  Options.width = 65537;
  Options.exhaustive = 0;
  Result = {};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_simplify_expr("x", &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  neverd_simplify_result_dispose(&Result);

  Options.exhaustive = 1;
  Result = {};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_simplify_expr("x", &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  neverd_simplify_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, ExhaustiveSimplificationOverridesLegacyCeilings) {
  neverd_simplify_options Options{};
  Options.struct_size = sizeof(Options);
  Options.max_atoms = 1;
  Options.max_work = 1;
  Options.exhaustive = 1;
  neverd_simplify_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_simplify_expr("(x ^ y) + 2 * (x & y)", &Options, &Result),
            0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.outcome, NEVERD_SIMPLIFY_REWRITTEN);
  EXPECT_EQ(Result.changed, 1);
  ASSERT_NE(Result.output, nullptr);
  EXPECT_STREQ(Result.output, "x + y");
  neverd_simplify_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, ExhaustiveSynthesisRemovesParserPolicyCeilings) {
  const std::string Deep = nestedVariable(520);
  neverd_synthesize_options Options{};
  Options.struct_size = sizeof(Options);
  Options.width = 65537;
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_synthesize_expr(Deep.c_str(), &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  neverd_synthesize_result_dispose(&Result);

  Options.exhaustive = 1;
  Result = {};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_synthesize_expr(Deep.c_str(), &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.changed, 0);
  neverd_synthesize_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, ExhaustiveSynthesisRemovesBitBlastPolicyCeilings) {
  constexpr const char *Expression = "(x >> 4) + ((x >> 2) >> 2)";
  neverd_synthesize_options Options = quickSynthesisOptions();
  Options.width = 257;
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.changed, 0);
  EXPECT_EQ(Result.outcome, NEVERD_SYNTHESIS_PROOF_INCOMPLETE);
  EXPECT_EQ(Result.proof_status, NEVERD_PROOF_UNKNOWN);
  neverd_synthesize_result_dispose(&Result);

  Options.exhaustive = 1;
  Result = {};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.changed, 1);
  EXPECT_EQ(Result.outcome, NEVERD_SYNTHESIS_REWRITTEN);
  EXPECT_EQ(Result.proof_status, NEVERD_PROOF_EQUIVALENT);
  neverd_synthesize_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, SynthesisRewriteRequiresAnEquivalentProof) {
  constexpr const char *Expression = "(x >> 4) + ((x >> 2) >> 2)";
  neverd_synthesize_options Options = quickSynthesisOptions();
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.changed, 1);
  EXPECT_EQ(Result.outcome, NEVERD_SYNTHESIS_REWRITTEN);
  EXPECT_EQ(Result.proof_status, NEVERD_PROOF_EQUIVALENT);
  EXPECT_LT(Result.cost_after, Result.cost_before);
  EXPECT_GT(Result.search_work, 0u);
  EXPECT_GT(Result.proof_queries, 0u);
  EXPECT_EQ(Result.counterexample_json, nullptr);
  ASSERT_NE(Result.input, nullptr);
  ASSERT_NE(Result.output, nullptr);
  EXPECT_STRNE(Result.input, Result.output);
  neverd_synthesize_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, SynthesisBackendSelectionIsExplicitAndSizeBounded) {
  EXPECT_EQ(neverd_solver_backend_available(NEVERD_SOLVER_BUILTIN), 1);
  EXPECT_EQ(neverd_solver_backend_available(255), 0);
#if INTPTR_MAX == INT64_MAX
  static_assert(offsetof(neverd_synthesize_options, solver_backend) == 104);
#endif
  constexpr const char *Expression = "(x >> 4) + ((x >> 2) >> 2)";
  neverd_synthesize_options Options = quickSynthesisOptions();
  Options.solver_backend = 255;
  Options.struct_size = offsetof(neverd_synthesize_options, solver_backend);
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.proof_status, NEVERD_PROOF_EQUIVALENT);
  neverd_synthesize_result_dispose(&Result);

  Options.struct_size = sizeof(Options);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_EQ(Result.changed, 0);
  EXPECT_STREQ(Result.error, "invalid solver backend");
  neverd_synthesize_result_dispose(&Result);

  Options.solver_backend = NEVERD_SOLVER_Z3;
  Options.solver_timeout_ms = 1000;
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  if (neverd_solver_backend_available(NEVERD_SOLVER_Z3)) {
    ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
    EXPECT_EQ(Result.changed, 1);
    EXPECT_EQ(Result.proof_status, NEVERD_PROOF_EQUIVALENT);
    EXPECT_GT(Result.proof_queries, 0u);
  } else {
    EXPECT_EQ(Result.ok, 0);
    EXPECT_EQ(Result.changed, 0);
    EXPECT_STREQ(Result.error, "Z3 backend is not enabled in this build");
  }
  neverd_synthesize_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, SynthesisRejectsResourcesForTheWrongBackend) {
  neverd_synthesize_options Options = quickSynthesisOptions();
  Options.solver_timeout_ms = 1;
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_synthesize_expr("x + x", &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_STREQ(Result.error, "solver_timeout_ms requires the Z3 backend");
  neverd_synthesize_result_dispose(&Result);
  if (neverd_solver_backend_available(NEVERD_SOLVER_Z3)) {
    Options.solver_backend = NEVERD_SOLVER_Z3;
    Options.solver_max_conflicts = 1;
    ASSERT_EQ(neverd_synthesize_expr("x + x", &Options, &Result), 0);
    EXPECT_EQ(Result.ok, 0);
    EXPECT_STREQ(Result.error, "SAT work limits require the built-in backend");
    neverd_synthesize_result_dispose(&Result);
  }
}

TEST(NeverDSemanticCAPI, SolverUnknownAndSearchBudgetAreDistinct) {
  // The carry-save spelling reaches real SAT propagation when the candidate
  // is `x + y`; unlike a shift identity, it cannot be discharged before the
  // watched-clause budget is observed.
  constexpr const char *Expression = "(x ^ y) + 2 * (x & y)";
  neverd_synthesize_options UnknownOptions = quickSynthesisOptions();
  UnknownOptions.solver_max_watch_visits = 1;
  neverd_synthesize_result Unknown{};
  Unknown.struct_size = sizeof(Unknown);

  ASSERT_EQ(neverd_synthesize_expr(Expression, &UnknownOptions, &Unknown), 0);
  ASSERT_EQ(Unknown.ok, 1);
  EXPECT_EQ(Unknown.changed, 0);
  EXPECT_EQ(Unknown.outcome, NEVERD_SYNTHESIS_PROOF_INCOMPLETE);
  EXPECT_EQ(Unknown.proof_status, NEVERD_PROOF_UNKNOWN);
  EXPECT_EQ(Unknown.proof_queries, 1u);
  EXPECT_EQ(Unknown.proof_watch_visits, 1u);
  EXPECT_EQ(Unknown.counterexample_json, nullptr);
  ASSERT_NE(Unknown.input, nullptr);
  ASSERT_NE(Unknown.output, nullptr);
  EXPECT_STREQ(Unknown.input, Unknown.output);
  neverd_synthesize_result_dispose(&Unknown);

  neverd_synthesize_options BudgetOptions = quickSynthesisOptions();
  BudgetOptions.max_work = 1;
  neverd_synthesize_result Budget{};
  Budget.struct_size = sizeof(Budget);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &BudgetOptions, &Budget), 0);
  ASSERT_EQ(Budget.ok, 1);
  EXPECT_EQ(Budget.changed, 0);
  EXPECT_EQ(Budget.outcome, NEVERD_SYNTHESIS_SEARCH_BUDGET_EXHAUSTED);
  EXPECT_EQ(Budget.proof_status, NEVERD_PROOF_NOT_RUN);
  EXPECT_EQ(Budget.proof_queries, 0u);
  EXPECT_EQ(Budget.counterexample_json, nullptr);
  neverd_synthesize_result_dispose(&Budget);
}

TEST(NeverDSemanticCAPI, SolverCounterexampleIsCanonicalAndFinal) {
  constexpr const char *Expression = "x + ((1 << y) & 16)";
  neverd_synthesize_options Options{};
  Options.struct_size = sizeof(Options);
  Options.max_cost = 1;
  Options.max_samples = 1;
  Options.verify_samples = 1;
  Options.max_work = 20000;
  Options.stochastic_slots = 1;
  Options.stochastic_restarts = 1;
  Options.stochastic_iterations = 1;
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Result), 0);
  ASSERT_EQ(Result.ok, 1);
  EXPECT_EQ(Result.changed, 0);
  EXPECT_EQ(Result.outcome, NEVERD_SYNTHESIS_COUNTEREXAMPLE);
  EXPECT_EQ(Result.proof_status, NEVERD_PROOF_DIFFERENT);
  EXPECT_GT(Result.proof_queries, 0u);
  ASSERT_NE(Result.input, nullptr);
  ASSERT_NE(Result.output, nullptr);
  EXPECT_STREQ(Result.input, Result.output);
  ASSERT_NE(Result.counterexample_json, nullptr);

  llvm::json::Object Counterexample = parseObject(Result.counterexample_json);
  EXPECT_EQ(Counterexample.getString("candidate"), "x");
  const llvm::json::Array *Variables = Counterexample.getArray("variables");
  ASSERT_NE(Variables, nullptr);
  // x cancels out of the difference, so a model need not give it a value. y is
  // what tells the two apart.
  const llvm::json::Object *Y = nullptr;
  for (const llvm::json::Value &Variable : *Variables)
    if (const llvm::json::Object *Object = Variable.getAsObject();
        Object && Object->getString("name") == "y")
      Y = Object;
  ASSERT_NE(Y, nullptr) << Result.counterexample_json;
  EXPECT_EQ(Y->getString("value"), "0x00000004");

  const char *JSON = neverd_synthesize_expr_json_v1(Expression, &Options);
  llvm::json::Object Adapter = parseObject(JSON);
  EXPECT_EQ(Adapter.getString("proofStatus"), "different");
  ASSERT_NE(Adapter.getObject("counterexample"), nullptr);
  EXPECT_EQ(Adapter.getObject("counterexample")->getString("candidate"), "x");
  neverd_free_string(JSON);
  neverd_synthesize_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, SynthesisErrorsAreDisposableAndSizeBounded) {
  neverd_synthesize_result Result{};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_synthesize_expr("(x +", nullptr, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_NE(Result.error, nullptr);
  EXPECT_EQ(Result.input, nullptr);
  EXPECT_EQ(Result.output, nullptr);
  EXPECT_EQ(Result.counterexample_json, nullptr);
  neverd_synthesize_result_dispose(&Result);
  neverd_synthesize_result_dispose(&Result);
  EXPECT_EQ(Result.error, nullptr);

  struct ShortResult {
    size_t struct_size;
    int ok;
    uint32_t canary;
  } Short{offsetof(ShortResult, canary), -1, 0x7a11c0deu};
  ASSERT_EQ(neverd_synthesize_expr(
                "(x +", nullptr,
                reinterpret_cast<neverd_synthesize_result *>(&Short)),
            0);
  EXPECT_EQ(Short.ok, 0);
  EXPECT_EQ(Short.canary, 0x7a11c0deu);
}

TEST(NeverDSemanticCAPI, SynthesisJSONV1MatchesTheTypedResult) {
  constexpr const char *Expression = "(x >> 4) + ((x >> 2) >> 2)";
  neverd_synthesize_options Options = quickSynthesisOptions();
  neverd_synthesize_result Typed{};
  Typed.struct_size = sizeof(Typed);
  ASSERT_EQ(neverd_synthesize_expr(Expression, &Options, &Typed), 0);
  ASSERT_EQ(Typed.ok, 1);

  const char *JSON = neverd_synthesize_expr_json_v1(Expression, &Options);
  llvm::json::Object Object = parseObject(JSON);
  EXPECT_EQ(Object.getInteger("schemaVersion"), 1);
  EXPECT_EQ(Object.getBoolean("ok"), true);
  EXPECT_EQ(Object.getBoolean("changed"), Typed.changed != 0);
  EXPECT_EQ(Object.getString("outcome"),
            neverd_synthesis_outcome_name(Typed.outcome));
  EXPECT_EQ(Object.getString("proofStatus"),
            neverd_proof_status_name(Typed.proof_status));
  EXPECT_EQ(Object.getInteger("proofQueries"),
            static_cast<int64_t>(Typed.proof_queries));
  EXPECT_EQ(Object.get("counterexample"), nullptr);
  neverd_free_string(JSON);
  neverd_synthesize_result_dispose(&Typed);
}

TEST(NeverDSemanticCAPI, LLVMParseFailureReturnsInputInvalidWithoutIR) {
  neverd_optimize_llvm_ir_result Result{};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_optimize_llvm_ir("define i32 @broken( {", nullptr, &Result),
            0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_EQ(Result.stop, NEVERD_OPTIMIZATION_INPUT_INVALID);
  EXPECT_NE(Result.error, nullptr);
  EXPECT_EQ(Result.output_ir, nullptr);
  neverd_optimize_llvm_ir_result_dispose(&Result);
  neverd_optimize_llvm_ir_result_dispose(&Result);

  const char *JSON =
      neverd_optimize_llvm_ir_json_v1("define i32 @broken( {", nullptr);
  llvm::json::Object Object = parseObject(JSON);
  EXPECT_EQ(Object.getInteger("schemaVersion"), 1);
  EXPECT_EQ(Object.getBoolean("ok"), false);
  EXPECT_EQ(Object.getString("stop"), "input-invalid");
  EXPECT_EQ(Object.getString("outputIR"), std::nullopt);
  neverd_free_string(JSON);
}

TEST(NeverDSemanticCAPI, LLVMConservativeModeRejectsSynthesis) {
  constexpr const char *IR = "define void @f() { ret void }";
  neverd_optimize_llvm_ir_options Options{};
  Options.struct_size = sizeof(Options);
  Options.mode = NEVERD_OPTIMIZATION_MODE_CONSERVATIVE;
  Options.enable_synthesis = 1;
  neverd_optimize_llvm_ir_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_optimize_llvm_ir(IR, &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_EQ(Result.stop, NEVERD_OPTIMIZATION_INPUT_INVALID);
  ASSERT_NE(Result.error, nullptr);
  EXPECT_NE(std::string(Result.error).find("conservative"), std::string::npos);
  EXPECT_EQ(Result.output_ir, nullptr);
  neverd_optimize_llvm_ir_result_dispose(&Result);

  const char *JSON = neverd_optimize_llvm_ir_json_v1(IR, &Options);
  llvm::json::Object Object = parseObject(JSON);
  EXPECT_EQ(Object.getBoolean("ok"), false);
  EXPECT_EQ(Object.getString("stop"), "input-invalid");
  EXPECT_EQ(Object.getString("outputIR"), std::nullopt);
  ASSERT_TRUE(Object.getString("error").has_value());
  EXPECT_TRUE(Object.getString("error")->contains("conservative"));
  neverd_free_string(JSON);
}

TEST(NeverDSemanticCAPI, LLVMContractFailureRetainsFunctionAndReason) {
  constexpr const char *IR = R"(
    define void @missing_native_contract() { ret void }
    !neverd.exception.rewrite.schema = !{!0}
    !0 = !{i32 1}
  )";
  neverd_optimize_llvm_ir_result Result{};
  Result.struct_size = sizeof(Result);
  ASSERT_EQ(neverd_optimize_llvm_ir(IR, nullptr, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_EQ(Result.stop, NEVERD_OPTIMIZATION_INPUT_INVALID);
  EXPECT_EQ(Result.changed, 0);
  ASSERT_NE(Result.error, nullptr);
  const std::string Error = Result.error;
  EXPECT_NE(Error.find("missing_native_contract"), std::string::npos);
  EXPECT_NE(Error.find("missing per-function contract"), std::string::npos);
  ASSERT_NE(Result.output_ir, nullptr);
  EXPECT_NE(std::string(Result.output_ir).find("ret void"), std::string::npos);
  neverd_optimize_llvm_ir_result_dispose(&Result);

  const char *JSON = neverd_optimize_llvm_ir_json_v1(IR, nullptr);
  const auto Object = parseObject(JSON);
  EXPECT_EQ(Object.getBoolean("ok"), false);
  EXPECT_EQ(Object.getString("stop"), "input-invalid");
  EXPECT_EQ(Object.getString("error"), Error);
  EXPECT_TRUE(Object.getString("outputIR").has_value());
  neverd_free_string(JSON);
}

TEST(NeverDSemanticCAPI, LLVMSynthesisOptionsRequireSynthesis) {
  constexpr const char *IR = "define void @f() { ret void }";
  neverd_optimize_llvm_ir_options Options{};
  Options.struct_size = sizeof(Options);
  Options.solver_max_conflicts = 1;
  neverd_optimize_llvm_ir_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_optimize_llvm_ir(IR, &Options, &Result), 0);
  EXPECT_EQ(Result.ok, 0);
  EXPECT_EQ(Result.stop, NEVERD_OPTIMIZATION_INPUT_INVALID);
  ASSERT_NE(Result.error, nullptr);
  EXPECT_NE(std::string(Result.error).find("enable_synthesis"),
            std::string::npos);
  EXPECT_EQ(Result.output_ir, nullptr);
  neverd_optimize_llvm_ir_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, LLVMOptimizationUsesTheTransactionalDeepPipeline) {
  constexpr const char *IR = R"(
    define internal i32 @helper() {
    entry:
      ret i32 42
    }
    define i32 @entry() {
    entry:
      %value = call i32 @helper()
      ret i32 %value
    }
  )";
  neverd_optimize_llvm_ir_result Result{};
  Result.struct_size = sizeof(Result);

  ASSERT_EQ(neverd_optimize_llvm_ir(IR, nullptr, &Result), 0);
  ASSERT_EQ(Result.ok, 1) << (Result.error ? Result.error : "");
  EXPECT_EQ(Result.changed, 1);
  EXPECT_EQ(Result.stop, NEVERD_OPTIMIZATION_STABLE);
  EXPECT_EQ(Result.functions_visited, 2u);
  ASSERT_NE(Result.output_ir, nullptr);
  EXPECT_NE(std::string(Result.output_ir).find("ret i32 42"),
            std::string::npos);
  neverd_optimize_llvm_ir_result_dispose(&Result);
}

TEST(NeverDSemanticCAPI, LLVMResultHonorsAnOlderStructSize) {
  struct ShortResult {
    size_t struct_size;
    int ok;
    uint32_t canary;
  } Short{offsetof(ShortResult, canary), -1, 0x51a7e55u};

  ASSERT_EQ(neverd_optimize_llvm_ir(
                "define i32 @broken( {", nullptr,
                reinterpret_cast<neverd_optimize_llvm_ir_result *>(&Short)),
            0);
  EXPECT_EQ(Short.ok, 0);
  EXPECT_EQ(Short.canary, 0x51a7e55u);
}

} // namespace
