//===- FastTestImage.cpp - Images for the fast route's tests --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast decompile tests run the route.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "../../lib/fast/FastKept.h"

#include <optional>

using namespace neverd;

std::string
fasttest::decompile(const BinaryImage &Image,
                    const std::vector<std::pair<va_t, std::string>> &Functions,
                    fast::FastDecompileStats *Stats) {
  const auto Write = [&](fast::FastDecompileStats *Counted) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    llvm::Error Failure = fast::fastDecompile(Image, Functions, OS, Counted);
    EXPECT_FALSE(static_cast<bool>(Failure));
    llvm::consumeError(std::move(Failure));
    return Text;
  };
  std::string Text = Write(Stats);
  // The writer marks the addresses of stack objects until it knows how each
  // is declared: no mark stays in the text.
  EXPECT_EQ(Text.find('\1'), std::string::npos) << Text;
  fast::setKeptBound(0);
  EXPECT_EQ(Write(nullptr), Text);
  fast::setKeptBound(std::nullopt);
  return Text;
}
