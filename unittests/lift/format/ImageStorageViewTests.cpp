//===- ImageStorageViewTests.cpp - Data whose extent nothing states -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// Without symbols a data section is one stretch of bytes.  The view of a
// function that passes on an address in it defines the stretch where it is
// short, and refers to the image's own storage where it is long: nothing says
// which of its bytes belong to the object.
//
//===----------------------------------------------------------------------===//

#include "PDBViewFixture.h"
#include "gtest/gtest.h"

#include <string>

using namespace neverd::pdb_view_test;

namespace {
class ImageStorageViewTest : public PDBViewTest {
protected:
  /// A function that passes on an address between the ends of data of
  /// \p Words words, declared with \p Linkage, and writes a number beside it.
  void buildWith(const std::string &Words, const std::string &Linkage) {
    build(R"(
#define API extern "C" __declspec(dllexport) __declspec(noinline)
struct Store { int First; int Room[)" +
          Words + "]; int Last; };\n" + Linkage + R"(Store Held = {1, {}, 2};
static int Count = 3;
API int last(void) { return Held.Last + Count; }
API int first(void) { return Held.First; }
API void change(int N) { Held.First = Held.Last = N; }
API void passes(void (*Use)(int *), int N) {
  Count = N;
  Use(Held.Room);
}
)");
  }

  static bool refersToImage(const std::string &Text) {
    return Text.find("/* original image, unknown extent */") !=
           std::string::npos;
  }
};
} // namespace

TEST_F(ImageStorageViewTest, ALongStretchStaysInTheImage) {
  KeepsPDB = false;
  buildWith("2000", "static ");
  const std::string Text = view("passes");
  EXPECT_TRUE(refersToImage(Text)) << Text;
  // The number may lie among what the pointer reaches.
  EXPECT_EQ(Text.find("neverd.image"), std::string::npos) << Text;
  EXPECT_LT(Text.size(), 8000u);
}

TEST_F(ImageStorageViewTest, AShortStretchIsDefined) {
  KeepsPDB = false;
  buildWith("8", "static ");
  const std::string Text = view("passes");
  EXPECT_FALSE(refersToImage(Text)) << Text;
}

TEST_F(ImageStorageViewTest, ASymbolBoundsItsObject) {
  buildWith("2000", "");
  const std::string Text = view("passes");
  EXPECT_FALSE(refersToImage(Text)) << Text;
}
