// The C++ classes run-time type information describes, with no symbols.
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::string takeString(const char *Value) {
  std::string Text = Value ? Value : "";
  neverd_free_string(Value);
  return Text;
}

/// The classes of the image at \p Path, by name.
std::map<std::string, llvm::json::Object> classesOf(const fs::path &Path) {
  std::map<std::string, llvm::json::Object> Classes;
  neverd_session_t Session = neverd_session_create();
  if (!Session || neverd_session_load(Session, Path.string().c_str()) != 1) {
    ADD_FAILURE() << "cannot load " << Path.string();
    neverd_session_destroy(Session);
    return Classes;
  }
  auto Parsed = llvm::json::parse(takeString(neverd_cxx_classes_json(Session)));
  neverd_session_destroy(Session);
  if (!Parsed) {
    ADD_FAILURE() << llvm::toString(Parsed.takeError());
    return Classes;
  }
  for (const auto &Class : *Parsed->getAsObject()->getArray("classes"))
    Classes.emplace(Class.getAsObject()->getString("name")->str(),
                    *Class.getAsObject());
  return Classes;
}

/// Each table's offset and what its slots hold: a function's name, where
/// \p Names and the function list has one, else its address, else the
/// symbol bound to the slot.
std::vector<std::pair<int64_t, std::vector<std::string>>>
tablesOf(const llvm::json::Object &Class, bool Names) {
  std::vector<std::pair<int64_t, std::vector<std::string>>> Tables;
  for (const auto &Table : *Class.getArray("vtables")) {
    const auto &Row = *Table.getAsObject();
    std::vector<std::string> Slots;
    for (const auto &Slot : *Row.getArray("slots")) {
      const auto &Held = *Slot.getAsObject();
      const auto Name = Held.getString("name");
      const auto Function = Held.getString("function");
      Slots.push_back(Names && Name ? Name->str()
                      : Function    ? Function->str()
                                    : Held.getString("symbol")->str());
    }
    Tables.emplace_back(*Row.getInteger("offset"), std::move(Slots));
  }
  return Tables;
}

std::vector<std::string> basesOf(const llvm::json::Object &Class) {
  std::vector<std::string> Bases;
  for (const auto &Base : *Class.getArray("bases")) {
    const auto &Row = *Base.getAsObject();
    Bases.push_back(Row.getString("name")->str() + "@" +
                    std::to_string(*Row.getInteger("offset")));
  }
  return Bases;
}

class CxxClassesCAPI : public ::testing::Test {
protected:
  fs::path Directory;

  void SetUp() override {
    if (std::string(NEVERD_TEST_CLANG).empty())
      GTEST_SKIP() << "Clang is required for the fixtures";
    llvm::SmallString<128> Temp;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-classes", Temp));
    Directory = std::string(Temp.str());
  }
  void TearDown() override {
    std::error_code Ignored;
    if (!Directory.empty())
      fs::remove_all(Directory, Ignored);
  }
  /// Runs \p Program, its own arguments owning their text.
  static int run(const std::string &Program,
                 const std::vector<std::string> &Arguments) {
    std::vector<llvm::StringRef> Line{Program};
    Line.insert(Line.end(), Arguments.begin(), Arguments.end());
    return llvm::sys::ExecuteAndWait(Program, Line);
  }
};

constexpr const char *Shapes = R"src(
struct Shape { virtual int area() const; virtual int sides() const; int tag = 1; };
struct Square : Shape { int area() const override; int side = 2; };
struct Named { virtual const char *name() const; };
struct Tile : Square, Named {
  int area() const override;
  const char *name() const override;
};
int Shape::area() const { return tag; }
int Shape::sides() const { return 4; }
int Square::area() const { return side * side; }
const char *Named::name() const { return "named"; }
int Tile::area() const { return side; }
const char *Tile::name() const { return "tile"; }
)src";

TEST_F(CxxClassesCAPI, ItaniumClassesNeedNoSymbols) {
#if !(defined(__linux__) && defined(__x86_64__))
  GTEST_SKIP() << "the fixture links an x86-64 ELF shared object";
#endif
  const fs::path Source = Directory / "shapes.cpp";
  std::ofstream(Source) << Shapes << R"src(
struct Abstract { virtual int pure() const = 0; virtual int kept() const; };
int Abstract::kept() const { return 3; }
)src";
  const fs::path Object = Directory / "shapes.o";
  const std::string Clang = NEVERD_TEST_CLANG;
  ASSERT_EQ(run(Clang, {"--target=x86_64-linux-gnu", "-O1", "-fPIC",
                        "-fvisibility=hidden", "-c", "-o", Object.string(),
                        Source.string()}),
            0);
  const fs::path Full = Directory / "full.so", Stripped = Directory / "bare.so";
  for (const auto &[Out, Strip] :
       {std::pair{Full, false}, std::pair{Stripped, true}}) {
    std::vector<std::string> Link{"--target=x86_64-linux-gnu",
                                  "-shared",
                                  "-nostdlib",
                                  "-o",
                                  Out.string(),
                                  Object.string()};
    if (Strip)
      Link.push_back("-Wl,-s");
    ASSERT_EQ(run(Clang, Link), 0);
  }
  const auto Named = classesOf(Full), Bare = classesOf(Stripped);
  for (const char *Name : {"Shape", "Square", "Named", "Tile", "Abstract"}) {
    SCOPED_TRACE(Name);
    ASSERT_TRUE(Named.count(Name));
    ASSERT_TRUE(Bare.count(Name));
    const auto &Class = Bare.at(Name);
    EXPECT_EQ(Class.getString("abi"), "itanium");
    // The stripped image's run-time type information says it all.
    EXPECT_EQ(Class.getString("typeinfo"),
              Named.at(Name).getString("typeinfo"));
    EXPECT_EQ(basesOf(Class), basesOf(Named.at(Name)));
    EXPECT_EQ(tablesOf(Class, false), tablesOf(Named.at(Name), false));
  }
  EXPECT_EQ(basesOf(Bare.at("Square")), std::vector<std::string>{"Shape@0"});
  const auto TileBases = basesOf(Bare.at("Tile"));
  ASSERT_EQ(TileBases.size(), 2u);
  EXPECT_EQ(TileBases[0], "Square@0");
  EXPECT_EQ(TileBases[1].rfind("Named@", 0), 0u);
  EXPECT_NE(TileBases[1], "Named@0");
  // Square overrides area and inherits sides.
  using Tables = std::vector<std::pair<int64_t, std::vector<std::string>>>;
  EXPECT_EQ(tablesOf(Named.at("Square"), true),
            (Tables{{0, {"Square::area() const", "Shape::sides() const"}}}));
  // Tile's primary table, and the one its Named part points to.
  const auto TileTables = tablesOf(Named.at("Tile"), true);
  ASSERT_EQ(TileTables.size(), 2u);
  EXPECT_EQ(TileTables[0].first, 0);
  EXPECT_EQ(TileTables[0].second.front(), "Tile::area() const");
  EXPECT_EQ("Named@" + std::to_string(TileTables[1].first), TileBases[1]);
  // A pure virtual slot binds the ABI's handler, in another module.
  const auto *AbstractTables = Bare.at("Abstract").getArray("vtables");
  ASSERT_EQ(AbstractTables->size(), 1u);
  const auto *Slots = (*AbstractTables)[0].getAsObject()->getArray("slots");
  ASSERT_EQ(Slots->size(), 2u);
  EXPECT_EQ((*Slots)[0].getAsObject()->getString("symbol"),
            "__cxa_pure_virtual");
}

TEST_F(CxxClassesCAPI, MappedGlobalInDialectDoesNotChangeStandaloneExport) {
  auto Linker = llvm::sys::findProgramByName("lld-link");
  if (!Linker)
    GTEST_SKIP() << "lld-link is unavailable";
  const auto Source = Directory / "address.cpp";
  const auto Object = Directory / "address.obj";
  const auto Library = Directory / "address.dll";
  // The last nonzero byte puts the initializer past the single-function
  // bound. Nothing states a smaller extent for the escaped address.
  std::ofstream(Source) << R"src(
struct Storage { unsigned char bytes[2*1024*1024]; unsigned char last; };
Storage storage = {{11, 7, 19}, 0x5a};
extern "C" __declspec(dllexport) unsigned char *escaped_data() { return storage.bytes; }
__declspec(dllexport) int CxxWitness(int a) { return a + 3; }
)src";
  ASSERT_EQ(
      run(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-O1", "-c",
                              "-o", Object.string(), Source.string()}),
      0);
  ASSERT_EQ(run(*Linker, {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                          "/out:" + Library.string(), Object.string()}),
            0);
  auto Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  ASSERT_EQ(neverd_session_load(Session, Library.string().c_str()), 1);
  auto Exports = llvm::json::parse(takeString(neverd_exports_json(Session)));
  ASSERT_TRUE(bool(Exports)) << llvm::toString(Exports.takeError());
  neverd_va_t Entry = 0;
  for (const auto &Row : *Exports->getAsArray()) {
    if (Row.getAsObject()->getString("name") == "escaped_data") {
      ASSERT_FALSE(
          Row.getAsObject()->getString("addr")->getAsInteger(0, Entry));
    }
  }
  ASSERT_NE(Entry, 0u);
  for (const char *Route : {"source", "c", "cpp"}) {
    const auto Page =
        takeString(neverd_ir_view_json(Session, Entry, Route, 0, 256));
    EXPECT_NE(Page.find("original image, unknown extent"), std::string::npos)
        << Route << " " << neverd_last_error(Session) << Page;
    EXPECT_NE(Page.find("return "), std::string::npos) << Page;
  }
  EXPECT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_NE(std::string(neverd_last_error(Session))
                .find("no materializable storage extent"),
            std::string::npos);
  neverd_session_destroy(Session);
}

TEST_F(CxxClassesCAPI, MicrosoftClassesNeedNoSymbols) {
  std::string Linker;
  if (auto Found = llvm::sys::findProgramByName("lld-link"))
    Linker = *Found;
  if (Linker.empty())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = Directory / "shapes.cpp";
  std::ofstream(Source) << Shapes << R"src(
Shape AShape;
Square ASquare;
Named ANamed;
Tile ATile;
extern "C" __declspec(dllexport) const void *pick(int Which) {
  return Which == 0 ? (const void *)&AShape
         : Which == 1 ? (const void *)&ASquare
         : Which == 2 ? (const void *)&ANamed
                      : (const void *)&ATile;
}
)src";
  const fs::path Object = Directory / "shapes.obj",
                 Library = Directory / "shapes.dll";
  ASSERT_EQ(
      run(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-O1", "-c",
                              "-o", Object.string(), Source.string()}),
      0);
  // type_info's own table is the run time's: nothing reads it here.
  ASSERT_EQ(run(Linker, {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                         "/force:unresolved", "/out:" + Library.string(),
                         Object.string()}),
            0);
  const auto Classes = classesOf(Library);
  for (const char *Name : {"Shape", "Square", "Named", "Tile"}) {
    SCOPED_TRACE(Name);
    ASSERT_TRUE(Classes.count(Name));
    EXPECT_EQ(Classes.at(Name).getString("abi"), "microsoft");
    for (const auto &[Offset, Slots] : tablesOf(Classes.at(Name), false)) {
      EXPECT_FALSE(Slots.empty());
      for (const auto &Slot : Slots)
        EXPECT_EQ(Slot.rfind("0x", 0), 0u) << Slot;
    }
  }
  // The hierarchy lists every base, with where it lies.
  const auto TileBases = basesOf(Classes.at("Tile"));
  ASSERT_EQ(TileBases.size(), 3u);
  EXPECT_EQ(TileBases[0], "Square@0");
  EXPECT_EQ(TileBases[1], "Shape@0");
  EXPECT_EQ(TileBases[2].rfind("Named@", 0), 0u);
  // Each subobject's table is its own object, wherever the linker puts it.
  auto TileTables = tablesOf(Classes.at("Tile"), false);
  llvm::sort(TileTables);
  ASSERT_EQ(TileTables.size(), 2u);
  EXPECT_EQ(TileTables[0].first, 0);
  EXPECT_EQ("Named@" + std::to_string(TileTables[1].first), TileBases[2]);
  ASSERT_EQ(tablesOf(Classes.at("Square"), false).size(), 1u);
  EXPECT_EQ(tablesOf(Classes.at("Square"), false)[0].second.size(), 2u);
}

} // namespace
