//===- FastHybridTests.cpp - Fast route on ARM64EC images -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The fast route on an ARM64EC image built by Clang and lld-link
/// (PEHybridFixture): a call through a function pointer goes through the
/// call checker the system fills, which gives back in x11 what to call and
/// keeps the registers that pass arguments; the route reads it as the call
/// of the pointer.
//===----------------------------------------------------------------------===//

#include "../loader/PEHybridFixture.h"
#include "FastTestImage.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/COFF/COFFLoader.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

using FastHybrid = test::PEHybridFixture;

TEST_F(FastHybrid, ACallThroughTheCallCheckerIsACallOfThePointer) {
  const auto Path = callingImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  std::vector<std::pair<va_t, std::string>> Functions;
  for (const Export &E : Image->Exports)
    Functions.push_back({E.Addr, E.Name});
  const std::string Out = fasttest::decompile(*Image, Functions);
  const std::string Text = functionText(Out, "call_ptr");
  EXPECT_NE(Text.find("call_ptr(uint64_t x0, uint32_t x1)"), std::string::npos)
      << Out;
  EXPECT_EQ(Text.find("__second_result"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("__left_by_call"), std::string::npos) << Out;
  const std::string Import = functionText(Out, "call_ext");
  EXPECT_NE(Import.find("ext_twice("), std::string::npos) << Out;
}

// The x64 view of an ARM64EC image reads its x64 code: the route writes
// the x64 function its export enters, under the Windows x64 convention.
TEST_F(FastHybrid, TheX64ViewReadsTheX64Function) {
  const auto Path = mixedImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  Loader.setHybridView("x64");
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  std::vector<std::pair<va_t, std::string>> Functions;
  for (const Export &E : Image->Exports)
    if (E.Name == "framed_x64")
      Functions.push_back({E.Addr, E.Name});
  ASSERT_EQ(Functions.size(), 1u);
  const std::string Out = fasttest::decompile(*Image, Functions);
  const std::string Text = functionText(Out, "framed_x64");
  EXPECT_NE(Text.find("framed_x64("), std::string::npos) << Out;
  EXPECT_NE(Text.find("rcx"), std::string::npos) << Out;
  EXPECT_NE(Out.find("1 functions, 0 left out"), std::string::npos) << Out;
}

// The x64 view writes each thunk as a tail call of the ARM64EC function it
// stands for, named after the thunk where a table names it, with the `#`
// ARM64EC names its code with; the name a listing gives an unnamed thunk,
// as the image's entry is, is no name of that function.
TEST_F(FastHybrid, TheX64ViewsThunksCallTheirARM64ECCode) {
  const auto Path = enteredImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  Loader.setHybridView("x64");
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const std::optional<va_t> Target = Image->hybridRedirection(Image->Entry);
  ASSERT_TRUE(Target);
  std::vector<std::pair<va_t, std::string>> Functions;
  for (const Export &E : Image->Exports)
    Functions.push_back({E.Addr, E.Name});
  const std::string Unnamed = "sub_" + llvm::utohexstr(Image->Entry);
  Functions.push_back({Image->Entry, Unnamed});
  llvm::sort(Functions);
  const std::string Out = fasttest::decompile(*Image, Functions);
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const std::string Text = functionText(Out, Name);
    EXPECT_NE(Text.find("return #" + std::string(Name) + "("),
              std::string::npos)
        << Out;
    EXPECT_NE(Text.find("goes on in the image's ARM64EC code"),
              std::string::npos)
        << Out;
  }
  const std::string Entry = functionText(Out, Unnamed);
  EXPECT_NE(
      Entry.find("sub_" + llvm::utohexstr(*Target, /*LowerCase=*/true) + "("),
      std::string::npos)
      << Out;
  EXPECT_EQ(Entry.find("#sub_"), std::string::npos) << Out;
}

// ARM64EC code reaches the image's own x64 code through a call checker,
// with the function's exit thunk in x10: the checker gives back that thunk,
// so the jump after it goes on in the x64 function, which the route writes
// as a tail call of it, named as the image exports it.
TEST_F(FastHybrid, AJumpThroughTheCheckerIntoX64CodeIsATailCallOfIt) {
  const auto Path = callingX64Image();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  auto Functions = FuncDetector().detect(*Image, Dec);
  const std::string Out = fasttest::decompile(*Image, Functions);
  EXPECT_NE(Out.find("0 left out"), std::string::npos) << Out;
  EXPECT_NE(Out.find("return framed_x64(); // goes on in the image's x64 "
                     "code through its exit thunk"),
            std::string::npos)
      << Out;
}

// ARM64EC passes a variadic call's arguments in four registers and on the
// stack through x4: the route, which reads calls as Windows ARM64 passes
// them, leaves the function out with that reason.
TEST_F(FastHybrid, AVariadicCallOfARM64ECCodeIsLeftOutWithItsReason) {
  const auto Path = variadicImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  std::vector<std::pair<va_t, std::string>> Functions;
  for (const Export &E : Image->Exports)
    Functions.push_back({E.Addr, E.Name});
  const std::string Out = fasttest::decompile(*Image, Functions);
  EXPECT_NE(Out.find("six at 0x"), std::string::npos) << Out;
  EXPECT_NE(Out.find("passes its arguments as ARM64EC does"), std::string::npos)
      << Out;
}

} // namespace
