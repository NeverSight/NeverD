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

#include "neverd/loader/COFF/COFFLoader.h"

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

} // namespace
