//===- SessionHybridTests.cpp - Default route on ARM64EC images -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The default route on ARM64EC images built by Clang and lld-link
/// (PEHybridFixture): a call through a function pointer goes through the
/// call checker the system fills, which the route reads as nothing, so the
/// call of x11 after it is the pointer's; and a function of the image's x64
/// code, which its export enters, is refused with that reason, never read as
/// AArch64 code.
//===----------------------------------------------------------------------===//

#include "loader/PEHybridFixture.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/Support/JSON.h"

#include <optional>
#include <string>

namespace {

std::string takeText(const char *Value) {
  if (!Value)
    return {};
  std::string Text(Value);
  neverd_free_string(Value);
  return Text;
}

using SessionHybrid = neverd::test::PEHybridFixture;

/// The session's entry of the function named \p Name, after discovery.
std::optional<neverd_va_t> entryOf(neverd_session_t Session, const char *Name) {
  const int Index = neverd_func_find_by_name(Session, Name);
  if (Index < 0)
    return std::nullopt;
  return neverd_func_entry(Session, Index);
}

TEST_F(SessionHybrid, ACallThroughTheCallCheckerIsACallOfThePointer) {
  const auto Path = callingImage();
  ASSERT_TRUE(Path);
  neverd_session_t Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Path->c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const auto Entry = entryOf(Session, "call_ptr");
  ASSERT_TRUE(Entry);
  const std::string Text = takeText(neverd_decompile(Session, *Entry));
  EXPECT_NE(Text.find("call_ptr("), std::string::npos) << Text;
  EXPECT_NE(Text.find("+ 7"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("check_icall"), std::string::npos) << Text;
  neverd_session_destroy(Session);
}

TEST_F(SessionHybrid, AFunctionOfTheX64CodeIsRefusedWithItsReason) {
  const auto Path = mixedImage();
  ASSERT_TRUE(Path);
  neverd_session_t Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Path->c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  EXPECT_LT(neverd_func_find_by_name(Session, "framed_x64"), 0);
  // The export's address, as the session lists the exports.
  std::optional<neverd_va_t> Address;
  auto Exports = llvm::json::parse(takeText(neverd_exports_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Exports))
      << llvm::toString(Exports.takeError());
  if (const llvm::json::Array *List = Exports->getAsArray())
    for (const llvm::json::Value &E : *List)
      if (const llvm::json::Object *O = E.getAsObject();
          O && O->getString("name") == "framed_x64")
        if (const auto At = O->getString("addr"))
          Address = std::stoull(At->str(), nullptr, 0);
  ASSERT_TRUE(Address);
  // No text: the call fails, with the reason as its error.
  EXPECT_TRUE(takeText(neverd_decompile(Session, *Address)).empty());
  EXPECT_NE(takeText(neverd_last_error(Session)).find("x64 code of a hybrid"),
            std::string::npos);
  neverd_session_destroy(Session);
}

TEST_F(SessionHybrid, AVariadicCallOfARM64ECCodeIsRefusedWithItsReason) {
  const auto Path = variadicImage();
  ASSERT_TRUE(Path);
  neverd_session_t Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Path->c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const auto Entry = entryOf(Session, "six");
  ASSERT_TRUE(Entry);
  EXPECT_TRUE(takeText(neverd_decompile(Session, *Entry)).empty());
  EXPECT_NE(takeText(neverd_last_error(Session))
                .find("passes its arguments as ARM64EC does"),
            std::string::npos);
  neverd_session_destroy(Session);
}

} // namespace
