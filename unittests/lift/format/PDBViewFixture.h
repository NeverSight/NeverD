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
#include <sstream>
#include <string>
#include <vector>

namespace neverd::pdb_view_test {
/// The routes that print C.
inline constexpr const char *Routes[] = {"", "--llvm"};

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
  /// linker does.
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
    Arguments.insert(Arguments.end(), {"-c", tmpFile("types.cpp").string(),
                                       "-o", tmpFile("types.obj").string()});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Arguments);
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
    const auto Linked = exec(
        "lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:" + Machine,
                     "/debug", Folded ? "/opt:icf" : "/opt:noicf",
                     "/out:" + tmpFile("types.dll").string(),
                     tmpFile("types.obj").string()});
    ASSERT_TRUE(Linked.ok()) << Linked.err;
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
    std::ofstream(tmpFile("main.c")) << Main;
    std::vector<std::string> Host = {"-w", "-O1", "-fno-strict-aliasing",
                                     "-D__fastcall="};
    Host.insert(Host.end(), Extra);
    Host.push_back(tmpFile("main.c").string());
    for (const std::string &Name : Names) {
      Texts += view(Name, Route);
      Host.push_back(tmpFile(Name + ".c").string());
    }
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
    if (!Line.empty() && std::isalpha(static_cast<unsigned char>(Line[0])) &&
        Line.find(" " + Name + "(") != std::string::npos)
      return Line;
  return {};
}
} // namespace neverd::pdb_view_test

#endif // NEVERD_UNITTESTS_LIFT_FORMAT_PDBVIEWFIXTURE_H
