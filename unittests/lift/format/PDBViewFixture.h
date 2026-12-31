//===- PDBViewFixture.h - Views of a program with a PDB ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Links a small C++ library with a PDB, decompiles its functions one by one,
/// and has the compiler read every text back or the host run it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_FORMAT_PDBVIEWFIXTURE_H
#define NEVERD_UNITTESTS_LIFT_FORMAT_PDBVIEWFIXTURE_H

#include "../../HostCompiler.h"
#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace neverd::pdb_view_test {
/// The routes that print C.
inline constexpr const char *Routes[] = {"", "--llvm"};

/// The type a PDB states of what an indirect call goes through.
struct StatedCall {
  /// The function of the call.  Its indirect calls have their types in turn.
  std::string Function;
  /// What the type takes, as `(int, float)`.
  std::string Parameters;
  /// The class of a member function's type, and nothing for another's.
  std::string Class;
  /// What it returns, where several types agree in the rest.
  std::string Result;
};

/// Clang's assembly \p Text with the records of \p Calls that Microsoft's
/// compiler writes at the end of each procedure and clang does not write.
inline std::string withStatedCalls(const std::string &Text,
                                   const std::vector<StatedCall> &Calls) {
  // The comments name each type and spell what it refers to.
  static const std::regex TypeLine(
      R"(\s*# (MemberFunction|Procedure) \((0x[0-9A-F]+)\))");
  static const std::regex FieldLine(
      R"(.*# (ReturnType|ClassType|ArgListType): (.*))");
  static const std::regex RecordLine(R"(\s*# \w+ \(0x[0-9A-F]+\))");
  std::map<std::string, std::map<std::string, std::string>> Types;
  std::istringstream Declared(Text);
  std::map<std::string, std::string> *Type = nullptr;
  std::smatch Match;
  for (std::string Line; std::getline(Declared, Line);) {
    if (std::regex_match(Line, Match, TypeLine))
      Type = &Types[Match[2]];
    else if (std::regex_match(Line, RecordLine))
      Type = nullptr;
    else if (Type && std::regex_match(Line, Match, FieldLine))
      (*Type)[Match[1]] = Match[2];
  }
  const auto IndexOf = [&](const StatedCall &Call) -> std::string {
    for (auto &[Index, Fields] : Types)
      if (Fields["ArgListType"] == Call.Parameters &&
          Fields["ClassType"] == Call.Class &&
          (Call.Result.empty() || Fields["ReturnType"] == Call.Result))
        return Index;
    ADD_FAILURE() << "no type " << Call.Result << Call.Class << Call.Parameters;
    return "0";
  };
  static const std::regex FunctionLine(R"(.*# -- Begin function (.*))");
  static const std::regex CallLine(R"(\s+(rex64 )?(callq|jmpq)\s+\*.*)");
  static const std::regex ProcedureLine(
      R"(\s*\.secrel32\s+(\S+)\s+# Function section relative address)");
  std::map<std::string, std::string> Records;
  std::vector<bool> Placed(Calls.size());
  std::string Result, Function, Length;
  std::istringstream Lines(Text);
  for (std::string Line; std::getline(Lines, Line);) {
    if (std::regex_match(Line, Match, FunctionLine) ||
        std::regex_match(Line, Match, ProcedureLine)) {
      Function = Match[1];
    } else if (std::regex_match(Line, CallLine)) {
      size_t Next = 0;
      while (Next < Calls.size() &&
             (Placed[Next] || Calls[Next].Function != Function))
        ++Next;
      if (Next < Calls.size()) {
        Placed[Next] = true;
        const std::string Label = ".Lstated" + std::to_string(Next);
        Result += Label + ":\n";
        Records[Function] += "\t.short 14, 0x1139\n\t.secrel32 " + Label +
                             "\n\t.secidx " + Label + "\n\t.short 0\n\t.long " +
                             IndexOf(Calls[Next]) + "\n";
      }
    } else if (Line.find("Record kind: S_PROC_ID_END") != std::string::npos) {
      // The end's length is on the line before.
      Result.insert(Result.size() - Length.size(), Records[Function]);
    }
    Length = Line + "\n";
    Result += Length;
  }
  EXPECT_EQ(std::count(Placed.begin(), Placed.end(), false), 0);
  return Result;
}

class PDBViewTest : public NeverDLiftTest {
protected:
  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "the PE fixture requires cross-target clang";
    if (!exec("lld-link", {"--version"}).ok())
      GTEST_SKIP() << "lld-link is unavailable";
    // The target has no C library here; a text may name its memory functions.
    fs::create_directory(tmpFile("headers"));
    std::ofstream(tmpFile("headers") / "string.h")
        << "#include <stddef.h>\n"
           "void *memcpy(void *, const void *, size_t);\n"
           "void *memmove(void *, const void *, size_t);\n"
           "void *memset(void *, int, size_t);\n"
           "int memcmp(const void *, const void *, size_t);\n";
  }

  /// Link \p Source, C++ for \p Target, into the library the views read.
  /// \p Folded gives functions of the same code one address, as Microsoft's
  /// linker does.  The PDB states the types of StatedCalls.
  void build(const std::string &Source,
             std::initializer_list<std::string> Extra = {},
             const std::string &Target = "x86_64-pc-windows-msvc",
             const std::string &Machine = "x64", bool Folded = false) {
    Triple = Target;
    std::ofstream(tmpFile("types.cpp")) << Source;
    std::vector<std::string> Arguments = {
        "--target=" + Target, "-std=c++17",      "-g",        "-gcodeview",
        "-fstandalone-debug", "-fno-exceptions", "-fno-rtti", "-O1"};
    Arguments.insert(Arguments.end(), Extra);
    const fs::path Assembly = tmpFile("types.s"), Object = tmpFile("types.obj");
    Arguments.insert(Arguments.end(),
                     {StatedCalls.empty() ? "-c" : "-S",
                      tmpFile("types.cpp").string(), "-o",
                      (StatedCalls.empty() ? Object : Assembly).string()});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Arguments);
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
    if (!StatedCalls.empty()) {
      std::ifstream Input(Assembly);
      const std::string Text((std::istreambuf_iterator<char>(Input)), {});
      Input.close();
      std::ofstream(Assembly) << withStatedCalls(Text, StatedCalls);
      const auto Assembled =
          exec(NEVERD_TEST_CLANG, {"--target=" + Target, "-c",
                                   Assembly.string(), "-o", Object.string()});
      ASSERT_TRUE(Assembled.ok()) << Assembled.err;
    }
    const auto Linked = exec(
        "lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:" + Machine,
                     "/debug", Folded ? "/opt:icf" : "/opt:noicf",
                     "/out:" + tmpFile("types.dll").string(),
                     tmpFile("types.obj").string()});
    ASSERT_TRUE(Linked.ok()) << Linked.err;
    if (!KeepsPDB)
      fs::remove(tmpFile("types.pdb"));
  }

  /// The text of \p Function alone, which the compiler accepts.  Kept as
  /// `Function.c`.
  std::string view(const std::string &Function, const std::string &Route = "") {
    return decompiled({"--func", Function}, Function, Route);
  }

  /// The text of the whole library, which the compiler accepts.
  std::string image(const std::string &Route = "") {
    return decompiled({}, "image", Route);
  }

  /// What the options \p Selected decompile, kept as `Name.c`.
  std::string decompiled(std::initializer_list<std::string> Selected,
                         const std::string &Name, const std::string &Route) {
    const fs::path C = tmpFile(Name + ".c");
    std::vector<std::string> Arguments = {"decompile", "-o", C.string()};
    Arguments.insert(Arguments.end(), Selected);
    if (!Route.empty())
      Arguments.push_back(Route);
    Arguments.push_back(tmpFile("types.dll").string());
    const auto Decompiled = exec(ndBin(), Arguments);
    EXPECT_TRUE(Decompiled.ok()) << Name << Route << Decompiled.err;
    std::ifstream Input(C);
    std::string Text((std::istreambuf_iterator<char>(Input)), {});
    // The compiler's own header of vector types asks a C library for memory
    // of an alignment.
    const auto Checked =
        exec(NEVERD_TEST_CLANG,
             {"--target=" + Triple, "-w", "-fsyntax-only", "-D__MM_MALLOC_H",
              "-idirafter", tmpFile("headers").string(), C.string()});
    EXPECT_TRUE(Checked.ok()) << Name << Route << Checked.err << Text;
    return Text;
  }

  /// Whether the host runs the views of the functions \p Names together with
  /// \p Main, C that calls them and defines what they call; the program's
  /// status says whether they did what they should.  A host the library's
  /// code is not for leaves this out.
  void runViews(const std::vector<std::string> &Names, const std::string &Main,
                const std::string &Route,
                std::initializer_list<std::string> Extra = {}) {
    std::string Texts;
    for (const std::string &Name : Names)
      Texts += view(Name, Route);
    run(Names, Texts, Main, Extra);
  }

  /// The same of the text of the whole library.
  void runImage(const std::string &Main, const std::string &Route,
                std::initializer_list<std::string> Extra = {}) {
    run({"image"}, image(Route), Main, Extra);
  }

private:
  /// Runs the kept texts \p Names, which are \p Texts, together with \p Main.
  void run(const std::vector<std::string> &Names, const std::string &Texts,
           const std::string &Main, std::initializer_list<std::string> Extra) {
    std::ofstream(tmpFile("main.c")) << Main;
    std::vector<std::string> Host = {"-w", "-O1", "-fno-strict-aliasing",
                                     "-D__fastcall="};
    Host.insert(Host.end(), Extra);
    Host.push_back(tmpFile("main.c").string());
    for (const std::string &Name : Names)
      Host.push_back(tmpFile(Name + ".c").string());
    // The views retain x86 register types and intrinsics. Probe and run
    // the same architecture, including under Rosetta on Apple Silicon.
    std::vector<std::string> Architecture;
#if defined(__APPLE__) && defined(__aarch64__)
    Architecture = {"-arch", "x86_64"};
#endif
    if (HasFailure() || Triple.rfind("x86_64", 0) != 0 ||
        !neverd::test::hostRunsProgramsBuiltWith(NEVERD_TEST_CLANG,
                                                 Architecture))
      return;
    Host.insert(Host.end(), Architecture.begin(), Architecture.end());
    const fs::path Program = tmpExecutable("views");
    Host.insert(Host.end(), {"-o", Program.string()});
    const auto Built = exec(NEVERD_TEST_CLANG, Host);
    ASSERT_TRUE(Built.ok()) << Built.err << Texts;
    EXPECT_EQ(exec(Program.string(), {}).exitCode, 0) << Texts;
  }

protected:
  std::vector<StatedCall> StatedCalls;
  /// The library is read with its PDB, or as one that came without it, whose
  /// functions have the names it exports.
  bool KeepsPDB = true;
  std::string Triple;
};

/// The function \p Text ends with, from its heading on.
inline std::string body(const std::string &Text) {
  size_t Heading = 0;
  for (size_t Line = 0, End; Line < Text.size(); Line = End + 1) {
    End = std::min(Text.find('\n', Line), Text.size());
    if (Text[Line] != ' ' && End - Line > 3 &&
        Text.compare(End - 3, 3, ") {") == 0)
      Heading = Line;
  }
  return Text.substr(Heading);
}

/// The line that declares or defines \p Name in \p Text.
inline std::string declaration(const std::string &Text,
                               const std::string &Name) {
  std::istringstream Lines(Text);
  for (std::string Line; std::getline(Lines, Line);)
    if (!Line.empty() &&
        (Line[0] == '_' || std::isalpha(static_cast<unsigned char>(Line[0]))) &&
        Line.find(" " + Name + "(") != std::string::npos)
      return Line;
  return {};
}
} // namespace neverd::pdb_view_test

#endif // NEVERD_UNITTESTS_LIFT_FORMAT_PDBVIEWFIXTURE_H
