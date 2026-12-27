//===- ELFObjectDebugInfoTests.cpp - DWARF of objects with many sections --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Every section of a relocatable object starts at zero in the file.  What its
/// DWARF states about a function or a variable has to reach the address a load
/// gives the section that holds it.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"

#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace neverd;

const char Source[] = R"(
int counter = 5;
static int hidden[4] = {1, 2, 3, 4};
long wide;
__attribute__((noinline)) int bump(int step) { return counter += step; }
__attribute__((noinline)) int pick(unsigned at) { return hidden[at & 3]; }
__attribute__((noinline)) long grow(long by) { return wide += by; }
__attribute__((section(".init.text"), noinline)) int start(int first,
                                                           int second) {
  hidden[first & 3] = second;
  return bump(second);
}
int shared(int kept, int gone) __asm__("shared.isra.0");
__attribute__((noinline)) int shared(int kept, int gone) { return kept * gone; }
int all(int value) {
  return bump(value) + pick(value) + (int)grow(value) + shared(value, 3);
}
)";

class ELFObjectDebugInfoTest : public NeverDLiftTest {
protected:
  fs::path compile(std::vector<std::string> Options) {
    const auto Input = tmpFile("sections.c"), Object = tmpFile("sections.o");
    std::ofstream(Input) << Source;
    Options.insert(Options.end(),
                   {"-O1", "-c", Input.string(), "-o", Object.string()});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Options);
    EXPECT_TRUE(Compiled.ok()) << Compiled.err;
    return Object;
  }
};

TEST_F(ELFObjectDebugInfoTest, EverySectionHasItsOwnFunctionsAndVariables) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the objects require cross-target clang";
  const std::map<std::string, std::vector<std::string>> Parameters = {
      {"bump", {"step"}},
      {"pick", {"at"}},
      {"grow", {"by"}},
      {"start", {"first", "second"}},
      {"shared.isra.0", {"kept", "gone"}},
      {"all", {"value"}}};
  const std::vector<std::string> Variables = {"counter", "hidden", "wide"};
  // The machines whose objects load without being linked first.
  for (const char *Target :
       {"x86_64-linux-gnu", "i686-linux-gnu", "aarch64-linux-gnu",
        "armv7-linux-gnueabihf", "thumbv7m-none-eabi"})
    // The fourth version keeps the addresses beside the names, the fifth in a
    // table of their own.
    for (const char *Version : {"-gdwarf-4", "-gdwarf-5"})
      for (const char *Sections :
           {"-fno-function-sections", "-ffunction-sections"}) {
        SCOPED_TRACE(std::string(Target) + " " + Version + " " + Sections);
        const fs::path Object =
            compile({"-target", Target, Version, Sections, "-fdata-sections"});
        if (HasFailure())
          return;
        auto Image = loadBinary(Object);
        ASSERT_TRUE(static_cast<bool>(Image))
            << llvm::toString(Image.takeError());
        const DebugInfoResult Debug = loadDebugInfo(Object, *Image);
        ASSERT_TRUE(Debug) << Debug.Error;
        EXPECT_EQ(Debug.Context->allFunctions().size(), Parameters.size());
        size_t Functions = 0, Objects = 0;
        for (const Symbol &Named : Image->Symbols) {
          SCOPED_TRACE(Named.Name);
          if (const auto Wanted = Parameters.find(Named.Name);
              Wanted != Parameters.end()) {
            ++Functions;
            const auto Function = Debug.Context->resolveFunction(Named.Addr);
            ASSERT_TRUE(Function.has_value());
            const bool Copy = Named.Name == "shared.isra.0";
            EXPECT_EQ(Function->Name, Copy ? "shared" : Named.Name);
            // The compiler may have changed what such a copy takes.
            EXPECT_EQ(Function->PlatformConvention, !Copy);
            EXPECT_EQ(Function->Addr, Named.Addr);
            std::vector<std::string> Names;
            for (const auto &Parameter : Function->Params)
              Names.push_back(Parameter.first);
            EXPECT_EQ(Names, Wanted->second);
          } else if (llvm::is_contained(Variables, Named.Name)) {
            ++Objects;
            const auto Variable = Debug.Context->resolveDataObject(Named.Addr);
            ASSERT_TRUE(Variable.has_value());
            EXPECT_EQ(Variable->Name, Named.Name);
            EXPECT_EQ(Variable->Size, Named.Size);
          }
        }
        EXPECT_EQ(Functions, Parameters.size());
        EXPECT_EQ(Objects, Variables.size());
      }
}

TEST_F(ELFObjectDebugInfoTest, AnObjectOfManySectionsReadsWhole) {
#if !defined(__x86_64__) || defined(_WIN32)
  GTEST_SKIP() << "the decompiled object runs beside the original on x86-64";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the object requires cross-target clang";
  const fs::path Object =
      compile({"-target", "x86_64-linux-gnu", "-g", "-ffunction-sections",
               "-fdata-sections", "-fno-pic"});
  if (HasFailure())
    return;
  const auto Read = tmpFile("read.c"), Main = tmpFile("main.c");
  const auto Decompiled =
      exec(ndBin(), {"decompile", "-o", Read.string(), Object.string()});
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ofstream(Main) << R"(
#include <stdio.h>
int all(int), start(int, int);
int main(void) {
  for (int I = -9; I < 30; I += 7)
    printf("%d %d %d\n", all(I), start(I, 3 * I), all(-I));
}
)";
  std::string Printed[2];
  for (const bool Again : {false, true}) {
    const auto Program = tmpFile(Again ? "again" : "original");
    const auto Built =
        exec(NEVERD_TEST_CLANG,
             {"-w", "-O1", "-no-pie", "-fno-strict-aliasing", Main.string(),
              Again ? Read.string() : Object.string(), "-o", Program.string()});
    ASSERT_TRUE(Built.ok()) << Built.err;
    const auto Ran = exec(Program.string(), {});
    ASSERT_EQ(Ran.exitCode, 0) << Ran.err;
    Printed[Again] = Ran.out;
  }
  EXPECT_FALSE(Printed[0].empty());
  EXPECT_EQ(Printed[0], Printed[1]);
#endif
}

} // namespace
