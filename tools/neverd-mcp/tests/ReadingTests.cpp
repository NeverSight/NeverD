//===- ReadingTests.cpp - The reading view of NeverD C --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Every abbreviation is listed and reversible; literals keep their text.
///
//===----------------------------------------------------------------------===//

#include "../../common/reading/Reading.h"
#include "../../common/reading/StackLayout.h"
#include "Testing.h"

using neverd::binmcp::test::require;
using neverd::reading::readingView;

namespace {
constexpr const char *Image = "unsigned char g_A000_bytes[64];\n";
constexpr const char *Function = R"(int32_t f(int64_t arg0) {
    _Alignas(16) struct frame_1000 {
        uint8_t gap0[8];
        int64_t var_m10;
        uint32_t var_m8;
    } stack_storage;
    int64_t t1_2;
    int64_t t1_3;
    uint8_t t4_5;
    stack_storage.var_m10 = arg0;
    t1_2 = *(int32_t *)(uintptr_t)(&g_A000_bytes[16]);
    *(int32_t *)(uintptr_t)(&g_A000_bytes[16]) = (int32_t)t1_2 + 1;
    puts("int64_t stack_storage.var_m10 /* not code */");
    return (int32_t)(uintptr_t)&stack_storage.var_m8;
}
)";

bool contains(const std::string &Text, const std::string &Part) {
  return Text.find(Part) != std::string::npos;
}
} // namespace

MCP_TEST(OffsetNamesForStandaloneTextPointers) {
  using namespace neverd::reading;
  const std::string S =
      "void label(void) {\n    char* var_m18;\n    var_m18 = 0;\n}\n";
  auto Named = nameStackOffsets(S, {{"var_m18", -24}});
  require(Named && contains(*Named, "char* local_18;") &&
              contains(*Named, "local_18 = 0;"),
          "keep a pointer's proved address");
  require(!nameStackOffsets(S, {{"var_m18", -24, 8}}), "no pointer guard");
  require(!nameStackOffsets(S + "int local_18;\n", {{"var_m18", -24}}),
          "the result must not shadow a file-scope identifier");
  require(!nameStackOffsets(S + "void f(void) {\n    char* var_m18;\n}\n",
                            {{"var_m18", -24}}),
          "do not rename across functions");
}

MCP_TEST(StatusRecordNeedsAProvedSecondArgument) {
  using namespace neverd::reading;
  const std::string Source = R"(#include <stdint.h>
#include <sys/stat.h>
int example(char *path, int id) {
    _Alignas(16) struct frame_1000 {
        uint8_t var_mE8[28];
        int32_t var_mCC;
        uint8_t var_mC8[120];
    } stack_storage;
    int64_t var_m50;
    if (stat(path, (struct stat *)&stack_storage.var_mE8)) return 0;
    return stack_storage.var_mCC == id;
}
)";
  StackProof Proof;
  Proof.Bytes = 152;
  Proof.Objects.push_back({0, "linux_x64_stat"});
  const auto Compact = compactStacks(Source, Proof);
  require(Compact && contains(*Compact, "struct stat var_mE8;") &&
              contains(*Compact, "uint8_t var_mE8_tail[8];") &&
              contains(*Compact, "stat(path, &var_mE8)") &&
              contains(*Compact, "(int32_t)var_mE8.st_uid == id"),
          "the typed status, spare bytes and signed use must survive");
  auto Named =
      nameStackOffsets(*Compact, {{"var_mE8", -232}, {"var_m50", -80, 8}});
  require(Named && contains(*Named, "struct stat local_E8;") &&
              contains(*Named, "int64_t stack_guard_m50;") &&
              contains(*Named, "stat(path, &local_E8)") &&
              contains(*Named, "local_E8.st_uid"),
          "the saved guard must stay distinct from the program local");
  require(!nameStackOffsets(*Compact, {{"var_m50", -80, 4}}),
          "the declaration must match the saved width");
  auto Reject = [&](const std::string &Old, const std::string &New) {
    std::string Text = Source;
    Text.replace(Text.find(Old), Old.size(), New);
    auto Result = compactStacks(Text, Proof);
    require(!Result || !contains(*Result, "struct stat var_mE8;"),
            "only a complete bound status object may be separated");
  };
  Reject("stat(path, ", "read_stat(path, ");
  Reject("stat(path, ", "stat(path, 1, ");
  Reject("stat(path, ", "stat((path, ");
  Reject("return stack_storage", "return (uintptr_t)&stack_storage");
  Reject("_Alignas(16)", "_Alignas(4)");
  Reject("[28]", "[24]");
  Reject(" == id", " + id");
  Reject("#include <sys/stat.h>", "/* no layout */");
  Reject("int64_t var_m50;", "int64_t var_mE8_tail;");
  Proof.Objects.front().Offset = 8;
  auto Result = compactStacks(Source, Proof);
  require(!Result || !contains(*Result, "struct stat var_mE8;"),
          "proof for a different record start cannot move the address");
}

MCP_TEST(CompactStackPlansBelongToOneFunction) {
  using neverd::reading::compactStacks;
  const std::string First = R"(void f(void) {
    _Alignas(16) struct frame_7 {
        uint8_t var_m50[48];
    } stack_storage;
    pass((uintptr_t)&stack_storage.var_m50);
}
)";
  const std::string Second = R"(void g(void) {
    _Alignas(16) struct {
        uint8_t var_m50[48];
    } frame2;
    pass((uintptr_t)(&frame2.var_m50));
}
)";
  const auto Compact = compactStacks(First + Second);
  require(Compact && contains(*Compact, "_Alignas(16) uint8_t var_m50[48];") &&
              contains(*Compact, "pass((uintptr_t)&var_m50);") &&
              contains(*Compact, "pass((uintptr_t)(&var_m50));"),
          "function-local names do not collide across a translation unit");
  const neverd::reading::StackProof Whole{48, 0, 0, 8, true, 8};
  const auto Words = compactStacks(First, Whole);
  require(Words && contains(*Words, "uint64_t var_m50[6];"),
          "complete word evidence preserves the original byte count");
  require(!compactStacks(First + Second, Whole),
          "never apply one function's proof to a sibling");
  require(!compactStacks(First + "void g(void) {\n"),
          "do not publish edits to a partial translation unit");
  require(!compactStacks(*Compact), "compact output is stable");
}

MCP_TEST(StackFillRequiresWholeOrdinaryFields) {
  using namespace neverd::reading;
  const auto Check = [](std::string Second, std::string Value, unsigned Bytes,
                        std::string Prefix, bool Expand) {
    const std::string Call = "memset(&frame4.var_m18, " + Value + ", " +
                             std::to_string(Bytes) + ");";
    const std::string Source = "void f(int cond) {\n"
                               "    _Alignas(16) struct {\n"
                               "        uint64_t var_m20;\n"
                               "        uint64_t var_m18;\n"
                               "        " +
                               Second +
                               ";\n"
                               "    } frame4;\n" +
                               Prefix + "    " + Call + "\n}\n";
    const auto Begin = int64_t(Source.find(Call));
    StackProof Proof;
    Proof.Bytes = 24;
    Proof.Zeros.push_back({Begin, Begin + int64_t(Call.size()), 8, Bytes});
    const auto Visible = [&](const StackProof &P) {
      return compactStacks(Source, P).value_or(Source);
    };
    const auto Expanded = [](const std::string &Text) {
      return contains(Text, "var_m18 = 0;\n    var_m10 = 0;") &&
             !contains(Text, "} frame;");
    };
    require(Expanded(Visible(Proof)) == Expand, "whole unsigned fields only");
    require(!Expanded(Visible({})), "a real call has no intrinsic evidence");
    Proof.Zeros.front().Offset = 0;
    require(!Expanded(Visible(Proof)), "the fill names another field");
    Proof.Zeros.front().Offset = 8;
    Proof.Zeros.push_back(Proof.Zeros.front());
    require(!Expanded(Visible(Proof)), "overlapping spans cannot be replayed");
  };
  Check("uint64_t var_m10", "0", 16, "", true);
  Check("uint64_t var_m10", "1", 16, "", false);
  Check("uint64_t var_m10", "0", 12, "", false);
  Check("uint64_t var_m10", "0", 8, "", false);
  Check("uint64_t var_m10", "0", 16, "    if (cond)\n", false);
  Check("int64_t var_m10", "0", 16, "", false);
  Check("uint8_t var_m10[8]", "0", 16, "", false);
  Check("uint8_t gap10[8]", "0", 16, "", false);
  Check("volatile uint64_t var_m10", "0", 16, "", false);
  Check("uint64_t *var_m10", "0", 16, "", false);
}

MCP_TEST(CompactStackAlignmentKeepsTheRecordSize) {
  using neverd::reading::compactStacks;
  const std::string Prefix = R"(void f(void) {
    _Alignas(16) struct frame_1 {
        uint32_t var_m18;
        uint8_t gap4[4];
        uint64_t var_m10;
)";
  const std::string Suffix = R"(    } stack_storage;
    stack_storage.var_m18 = 7;
    use(&stack_storage.var_m10);
}
)";
  for (const auto *Tail :
       {"uint64_t var_m8;", "uint16_t var_m8[4];", "uint64_t var_m8[2];"}) {
    const auto Known =
        compactStacks(Prefix + "        " + Tail + "\n" + Suffix);
    require(Known && contains(*Known, "_Alignas(16) struct frame_1") &&
                contains(*Known, "_Alignas(8) uint64_t var_m10;") &&
                contains(*Known, Tail) && !contains(*Known, "gap4"),
            "an eight-byte member alignment keeps both the offset and extent");
  }
  const auto Opaque =
      compactStacks(Prefix + "        Other var_m8;\n" + Suffix);
  require(Opaque && contains(*Opaque, "_Alignas(16) struct frame_1") &&
              contains(*Opaque, "uint8_t gap4[4];"),
          "an unknown tail cannot justify changing the type alignment");
}

MCP_TEST(CompactStackChoosesAlignmentPerGap) {
  const auto Compact = neverd::reading::compactStacks(R"(void f(void) {
    _Alignas(16) struct {
        uint16_t var_m20;
        uint8_t gap2[14];
        uint32_t var_m10;
        uint8_t gap14[4];
        uint64_t var_m8;
    } frame0;
    frame0.var_m20 = 1;
    frame0.var_m10 = 2;
    use(&frame0.var_m8);
}
)");
  require(Compact && contains(*Compact, "_Alignas(16) uint32_t var_m10;") &&
              contains(*Compact, "_Alignas(8) uint64_t var_m8;") &&
              !contains(*Compact, "_Alignas(16) struct") &&
              !contains(*Compact, "gap"),
          "the second alignment must not undo the first one's proof");
}

MCP_TEST(CompactStackKeepsTheProvedObjectAlignment) {
  const auto Source = R"(void f(void) {
    _Alignas(16) struct {
        uint16_t var_m18;
        uint8_t gap2[6];
        uint16_t var_m10;
        uint8_t var_mE[14];
    } frame0;
    frame0.var_m18 = 7;
    use(&frame0.var_m10);
}
)";
  const neverd::reading::StackProof Whole{24, 0, 0, 4, true};
  const auto Compact = neverd::reading::compactStacks(Source, Whole);
  require(Compact && contains(*Compact, "_Alignas(4) struct") &&
              contains(*Compact, "uint16_t var_m18;  uint8_t gap2[6];") &&
              !contains(*Compact, "_Alignas(8)"),
          "member alignment cannot exceed the projected object's alignment");
}

MCP_TEST(CompactStackChecksBothEndsBeforeMovingAlignment) {
  const auto view = [](const std::string &Tail) {
    return neverd::reading::compactStacks(R"(void f(void) {
    _Alignas(32) struct {
        uint16_t var_m50;
        uint8_t gap2[30];
        uint32_t var_m30;
        )" + Tail + R"(;
    } frame0;
    use(&frame0.var_m30);
}
)");
  };
  for (const auto *Tail : {"uint8_t var_m2C[28]", "int32_t var_m2C[7]"}) {
    const auto Compact = view(Tail);
    require(Compact && contains(*Compact, "_Alignas(32) uint32_t var_m30;") &&
                contains(*Compact, Tail) && !contains(*Compact, "gap2"),
            "a known 64-byte record needs no explicit inner padding");
  }
  for (const auto *Tail :
       {"uint8_t var_m2C[24]", "int32_t var_m2C[6]", "Opaque var_m2C",
        "uint64_t var_m2C[3]", "uint8_t var_m2C[034]"}) {
    const auto Compact = view(Tail);
    require(Compact && contains(*Compact, "_Alignas(32) struct") &&
                contains(*Compact, "uint16_t var_m50;  uint8_t gap2[30];") &&
                contains(*Compact, Tail),
            "keep padding when the record would grow or its end is unknown");
  }
}

MCP_TEST(CompactStackKeepsDeclarationRunsLocal) {
  const auto Compact = neverd::reading::compactStacks(R"(#define PTR uint64_t *
void f(void) {
    _Alignas(16) struct frame_1 {
        uint64_t var_mF0;
        uint64_t var_mE8;
        uint64_t var_mE0;
        uint64_t var_mD8;
        uint64_t var_mD0;
        uint64_t var_mC8;
        uint64_t var_mC0;
        uint64_t var_mB8;
        uint64_t var_mB0;
        uint64_t var_mA8;
        PTR var_mA0;
        PTR var_m98;
        uint64_t var_m90;
    } stack_storage;
    pass(&stack_storage.var_mF0);
}
)");
  require(Compact &&
              contains(*Compact,
                       "var_mC0, var_mB8;\n        uint64_t var_mB0, var_mA8;"),
          "start a new declaration before the joined line gets too long");
  require(contains(*Compact, "PTR var_mA0;\n        PTR var_m98;\n"
                             "        uint64_t var_m90;"),
          "opaque type spellings can hide pointer stars and interrupt a run");
}

MCP_TEST(CompactCLeavesOtherIdentifiersAndNonCodeAlone) {
  using neverd::reading::compactStacks;
  const std::string Prelude = R"c(/* 中文 } stack_storage; */
const char *s = "} frame0; stack_storage.var_4";
)c";
  const std::string Body = R"(    struct frame_12 {
        uint32_t var_4;
    } stack_storage;
    // Keep stack_storage.var_4; and gap2.
    return stack_storage.var_4;
}
)";
  const auto Plain = compactStacks(Prelude + "unsigned f(void) {\n" + Body);
  require(Plain && Plain->starts_with(Prelude) &&
              contains(*Plain, "// Keep stack_storage.var_4; and gap2.") &&
              contains(*Plain, "return var_4;"),
          "only generated tokens are projected");
  require(!compactStacks("unsigned f(unsigned var_4) {\n" + Body),
          "an existing parameter would shadow the generated local");
}

MCP_TEST(AbbreviationsAreListedAndReversible) {
  const auto View = readingView(std::string(Image) + Function);
  require(View.Text.starts_with(std::string(Image) + "i32 f(i64 arg0) {\n"),
          "types are abbreviated in a signature");
  require(contains(View.Text, "_Alignas(16) struct frame_1000 { u8 gap0[8]; "
                              "i64 s10; u32 s8; } stack_storage;"),
          "a frame is declared on one line, its slots named sN");
  require(contains(View.Text, "    i64 t1_2, t1_3;\n    u8 t4_5;\n"),
          "declarations of one type merge");
  require(contains(View.Text, "    s10 = arg0;\n"),
          "frame members drop stack_storage.");
  require(
      contains(View.Text, "    t1_2 = g_A010;\n    g_A010 = (i32)t1_2 + 1;\n"),
      "a typed global access is named by its address");
  require(contains(View.Text, "return (i32)(uptr)&s8;"),
          "uintptr_t is abbreviated");
  require(View.Legend == "iN/uN: intN_t/uintN_t, uptr: uintptr_t; "
                         "sN/gapN: stack_storage members var_mN/gapN, sN the "
                         "slot at -0xN; globals: i32 g_A010",
          "the legend lists each abbreviation: " + View.Legend);
}

MCP_TEST(LiteralsAndCommentsKeepTheirText) {
  require(contains(readingView(Function).Text,
                   "puts(\"int64_t stack_storage.var_m10 /* not code */\");"),
          "a string literal keeps its text");
  require(readingView("/* int64_t stays */\nint64_t x;\n").Text ==
              "/* int64_t stays */\ni64 x;\n",
          "a comment keeps its text");
}

MCP_TEST(AnAddressReadWithTwoTypesIsDeclaredWithTheCommonerOne) {
  const auto View =
      readingView(std::string(Image) +
                  "void f(void) {\n    t = *(int32_t "
                  "*)(uintptr_t)(&g_A000_bytes[4]);\n    u = *(uint32_t "
                  "*)(uintptr_t)(&g_A000_bytes[4]);\n    *(uint32_t "
                  "*)(uintptr_t)(&g_A000_bytes[4]) = 2;\n}\n");
  require(contains(View.Text, "    t = *(i32 *)&g_A004;\n    u = g_A004;\n"
                              "    g_A004 = 2;\n"),
          "the other type keeps its cast: " + View.Text);
  require(contains(View.Legend, "globals: u32 g_A004"),
          "the name has the commoner type: " + View.Legend);
}

MCP_TEST(AnAddressTakenAsAnIntegerIsNamed) {
  const auto View = readingView(
      std::string(Image) +
      "void f(void) {\n    p = (uintptr_t)&g_A000_bytes[8];\n    q = "
      "(uintptr_t)(&g_A000_bytes[8]);\n    x = *(int64_t "
      "*)(uintptr_t)(&g_A000_bytes[16]);\n    r = (uintptr_t)&g_A000_bytes[16];"
      "\n    s = &g_A000_bytes[8] + 1;\n}\n");
  require(contains(View.Text, "    p = (uptr)&g_A008;\n    q = (uptr)&g_A008;\n"
                              "    x = g_A010;\n    r = (uptr)&g_A010;\n"),
          "an address taken as an integer is named: " + View.Text);
  require(contains(View.Text, "    s = &g_A000_bytes[8] + 1;\n"),
          "pointer arithmetic on the array keeps its spelling");
  require(contains(View.Legend, "globals: u8 g_A008[]; i64 g_A010"),
          "an address only taken is a byte array: " + View.Legend);
}

MCP_TEST(AlignedImageBytesUseImageOffsetsAcrossPages) {
  const std::string Head = "_Alignas(16) unsigned char g_1006_bytes[32];\n"
                           "_Alignas(8) extern unsigned char g_2000_bytes[8];\n"
                           "void f(void) {\n";
  const std::string First = "    p = (uintptr_t)&g_1006_bytes[8];\n";
  const std::string Last =
      "    x = *(uint32_t *)(uintptr_t)(&g_1006_bytes[8]);\n"
      "    q = (uintptr_t)&g_2000_bytes[3];\n}\n";
  const auto Whole = Head + First + Last;
  const auto Page = readingView(Last, Whole);
  require(contains(readingView(First, Whole).Text, "(uptr)&g_1008;"),
          "the global address excludes the six padding bytes");
  require(contains(Page.Text, "x = g_1008;") &&
              contains(Page.Legend, "u32 g_1008"),
          "a later page and its legend name the same image address");
  require(contains(Page.Text, "(uptr)&g_2003;"),
          "aligned storage at an aligned base has no padding");
}

MCP_TEST(OnlyMappedImageBytesGetAnAddress) {
  const std::string Text =
      "_Alignas(4) unsigned char g_3002_bytes[8];\n"
      "/* unsigned char g_4000_bytes[8]; */\n"
      "#define g_5003_bytes ((unsigned char *)(uintptr_t)0x5003ULL)\n"
      "unsigned char g_FFFFFFFFFFFFFFFE_bytes[4];\n"
      "void f(void) {\n"
      "    a = (uintptr_t)&g_3002_bytes[1];\n"
      "    b = (uintptr_t)&g_3002_bytes[8];\n"
      "    c = (uintptr_t)&g_4000_bytes[2];\n"
      "    d = (uintptr_t)&g_3002_bytes[2];\n"
      "    e = (uintptr_t)&g_5003_bytes[1];\n"
      "    z = (uintptr_t)&g_FFFFFFFFFFFFFFFE_bytes[3];\n}\n";
  const auto View = readingView(Text);
  require(contains(View.Text, "&g_3002_bytes[1]") &&
              contains(View.Text, "&g_3002_bytes[8]") &&
              contains(View.Text, "&g_4000_bytes[2]"),
          "padding, one-past and missing declarations keep their indices");
  require(contains(View.Text, "&g_5003_bytes[1]") &&
              contains(View.Text, "&g_FFFFFFFFFFFFFFFE_bytes[3]"),
          "original image macros and overflowing offsets remain explicit");
  require(contains(View.Text, "d = (uptr)&g_3002;"),
          "the first mapped byte names the image base");
}

MCP_TEST(NamesTheTextAlreadyUsesAreNotReused) {
  const auto View = readingView(
      std::string(Image) +
      "void f(int64_t i64) {\n    int32_t g_A004 = 0;\n    var_m8 = 1;\n"
      "    stack_storage.var_m8 = *(int32_t "
      "*)(uintptr_t)(&g_A000_bytes[4]);\n}\n");
  require(contains(View.Text, "void f(int64_t i64)"),
          "a type keeps its name where the short one is taken");
  require(contains(View.Text, "stack_storage.var_m8"),
          "a frame member keeps its prefix where its bare name is taken");
  require(contains(View.Text, "&g_A000_bytes[4]"),
          "an access keeps its spelling where its name is taken");
  require(!contains(View.Legend, "var_mN"), "no frame note");
}

MCP_TEST(SlotsKeepTheirNamesWhereAShortNameIsTaken) {
  const auto View =
      readingView("void f(int64_t s8) {\n    stack_storage.var_m8 = s8;\n}\n");
  require(contains(View.Text, "    var_m8 = s8;\n"),
          "a slot keeps var_mN where sN names something else: " + View.Text);
  require(contains(View.Legend, "var_mN/gapN: stack_storage members"),
          "the legend says so: " + View.Legend);
}

MCP_TEST(TemporariesAreNumberedAcrossTheWholeFunction) {
  const std::string First = "int32_t f(int32_t t1) {\n    int32_t t9_4;\n"
                            "    int32_t t3_2;\n    t9_4 = t1;\n";
  const std::string Second = "    t3_2 = t9_4 + 1;\n    return t3_2;\n}\n";
  const std::string Whole = First + Second;
  // t1 is taken, so the first temporary is t2 on every page.
  const auto Head = readingView(First, Whole);
  require(contains(Head.Text, "    i32 t2, t3;\n    t2 = t1;\n"),
          "the first page: " + Head.Text);
  const auto Tail = readingView(Second, Whole);
  require(Tail.Text == "    t3 = t2 + 1;\n    return t3;\n}\n",
          "the second page numbers them as the first does: " + Tail.Text);
  require(contains(Tail.Legend, "tN: the temporaries tB_I, numbered in order"),
          "the legend says so: " + Tail.Legend);
  require(contains(readingView(Second).Text, "t3_2 = t9_4 + 1;"),
          "a page alone keeps the engine's names");
}

MCP_TEST(X87CallTransportFoldsOnlyMatchingCompletePairs) {
  const std::string Before =
      "    neverd_x87_export_context((uint64_t)(ctx));\n";
  const std::string Call = "    value = get_value();\n";
  const std::string After =
      "    neverd_x87_refresh_context((uint64_t)(ctx));\n";
  const auto View = readingView(Before + Call + After);
  const auto Macro = neverd::reading::compactX87Calls(Before + Call + After);
  require(Macro &&
              contains(*Macro, "NEVERD_X87_CALL(ctx, value = get_value());") &&
              contains(*Macro,
                       "neverd_x87_export_context((uint64_t)(h)); __VA_ARGS__; "
                       "neverd_x87_refresh_context((uint64_t)(h))"),
          "the CLI spelling preserves both boundary operations");
  require(!neverd::reading::compactX87Calls(Before + Call),
          "incomplete synchronization stays expanded");
  const auto Collision = neverd::reading::compactX87Calls(
      "int NEVERD_X87_CALL;\n" + Before + Call + After);
  require(Collision && contains(*Collision, "#define NEVERD_X87_CALL_("),
          "a source identifier keeps its name");
  const auto Suffixes = neverd::reading::compactX87Calls(
      "int NEVERD_X87_CALL__, NEVERD_X87_CALL;\n" + Before + Call + After +
      "// NEVERD_X87_CALL____");
  require(Suffixes && contains(*Suffixes, "#define NEVERD_X87_CALL_____("),
          "the longest existing suffix also counts at the end of the source");
  const std::string Pair = Before + Call + After;
  const std::string Between = "/*\n" + Pair + "*/\nputs(\"keep\");\n";
  const std::string Folded = "    NEVERD_X87_CALL(ctx, value = get_value());\n";
  const auto Separated = neverd::reading::compactX87Calls(
      "start();\n" + Pair + Between + Pair + "end();");
  require(
      Separated && contains(*Separated, "start();\n" + Folded + Between +
                                            Folded + "end();\n#undef"),
      "two folds preserve the intervening comment, literal and trailing code");
  require(contains(View.Text, "get_value(); /* x87 sync ctx */"), View.Text);
  require(!contains(View.Text, "neverd_x87_") &&
              contains(View.Legend, "export"),
          View.Legend);
  const auto Partial = readingView(Before + Call);
  require(contains(Partial.Text, "neverd_x87_export_context"), Partial.Text);
  const auto Different = readingView(
      Before + Call + "    neverd_x87_refresh_context((uint64_t)(other));\n");
  require(!contains(Different.Text, "x87 sync"), Different.Text);
}

MCP_TEST(TextWithoutAbbreviationsHasNoLegend) {
  const std::string Text = "int main(void) {\n    return 0;\n}\n";
  const auto View = readingView(Text);
  require(View.Text == Text && View.Legend.empty(),
          "the view is the text itself");
}

MCP_TEST(OneWordStatementsAreNoDeclarations) {
  const std::string Text = "void f(int32_t x) {\n    for (;;) {\n        "
                           "continue;\n        break;\n    }\n    x;\n    "
                           "return;\n}\n";
  require(readingView(Text).Text ==
              "void f(i32 x) {\n    for (;;) {\n        continue;\n        "
              "break;\n    }\n    x;\n    return;\n}\n",
          "a statement of one word is no type and name");
}

MCP_TEST(ARunOfDeclarationsMergesByTypeAndKeepsPointers) {
  const auto View = readingView("void f(void) {\n    char* a;\n    int64_t "
                                "b;\n    char* c;\n    int64_t d;\n    "
                                "servent** e;\n    a = 0;\n    char* g;\n}\n");
  require(contains(View.Text, "    char *a, *c;\n    i64 b, d;\n    servent** "
                              "e;\n    a = 0;\n    char* g;\n"),
          "each pointer name keeps its star: " + View.Text);
}
