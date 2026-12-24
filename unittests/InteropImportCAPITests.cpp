//===- InteropImportCAPITests.cpp - Names other tools write as text ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// neverd_interop_import_json on a library Clang builds: the names,
/// comments and functions an IDC script, an nm symbol list, a CSV table and
/// Ghidra's XML export state about it become the user's; a name made up
/// from its address or where nothing is mapped is refused with why; a dry
/// run changes nothing; and a file whose addresses lie where the image maps
/// nothing, as a rebased build's do, is refused.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::string takeString(const char *Value) {
  std::string Text = Value ? Value : "";
  neverd_free_string(Value);
  return Text;
}

std::string hex(uint64_t Value) { return "0x" + llvm::utohexstr(Value); }

class InteropImportCAPI : public ::testing::Test {
protected:
  fs::path Directory;
  neverd_session_t Session = nullptr;
  neverd_va_t Inc = 0, Twice = 0;

  void SetUp() override {
    if (std::string(NEVERD_TEST_CLANG).empty())
      GTEST_SKIP() << "Clang is required for the fixture";
    llvm::SmallString<128> Temp;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-interop", Temp));
    Directory = std::string(Temp.str());
    const fs::path Source = Directory / "pair.c";
    std::ofstream(Source) << "int inc(int x) { return x + 1; }\n"
                             "int twice(int x) { return inc(x) * 2; }\n";
    const fs::path Library = Directory / "pair.so";
    const std::string Clang = NEVERD_TEST_CLANG;
    const std::vector<std::string> Arguments{"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                             "-fuse-ld=lld",
#endif
                                             "-O1",
                                             "-fPIC",
                                             "-shared",
                                             "-nostdlib",
                                             "-o",
                                             Library.string(),
                                             Source.string()};
    std::vector<llvm::StringRef> Line{Clang};
    Line.insert(Line.end(), Arguments.begin(), Arguments.end());
    ASSERT_EQ(llvm::sys::ExecuteAndWait(Clang, Line), 0);
    Session = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Session, Library.string().c_str()), 1);
    const auto Entry = [&](const char *Name) {
      const int Index = neverd_func_find_by_name(Session, Name);
      return Index < 0 ? neverd_va_t(0) : neverd_func_entry(Session, Index);
    };
    Inc = Entry("inc");
    Twice = Entry("twice");
    ASSERT_TRUE(Inc && Twice);
    ASSERT_GE(Twice, Inc + 8);
  }
  void TearDown() override {
    if (Session)
      neverd_session_destroy(Session);
    std::error_code Ignored;
    if (!Directory.empty())
      fs::remove_all(Directory, Ignored);
  }

  std::string write(const std::string &Name, const std::string &Text) {
    const fs::path Path = Directory / Name;
    std::ofstream(Path, std::ios::binary) << Text;
    return Path.string();
  }

  llvm::json::Object import(const std::string &Path,
                            const char *Options = nullptr) {
    auto Parsed = llvm::json::parse(
        takeString(neverd_interop_import_json(Session, Path.c_str(), Options)));
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      ADD_FAILURE() << "no report: " << neverd_last_error(Session);
      return {};
    }
    return std::move(*Parsed->getAsObject());
  }

  std::string nameOf(neverd_va_t Address) {
    const int Index = neverd_func_find_by_addr(Session, Address);
    return Index < 0 ? "" : neverd_func_name(Session, Index);
  }
};

// An IDC script as IDA dumps a database: its function, names, comments and
// a declaration; a name made up from an address, and one where the image
// maps nothing, are refused with why.
TEST_F(InteropImportCAPI, AnIDCScriptGivesNamesCommentsAndFunctions) {
  // inc's four bytes end where the padding before twice begins.
  const neverd_va_t Padding = Inc + 4;
  const std::string Path = write(
      "pair.idc", "#include <idc.idc>\n"
                  "static Functions(void) {\n"
                  "  add_func(" +
                      hex(Padding) +
                      ", BADADDR);\n"
                      "  add_func(" +
                      hex(Twice) + ", " + hex(Twice + 4) +
                      ");\n"
                      "  apply_type(" +
                      hex(Twice) +
                      ", parse_decl(\"int double_it(int x);\", 0), 1);\n"
                      "}\n"
                      "static Names(void) {\n"
                      "  set_name(" +
                      hex(Inc) +
                      ", \"plus_one\");\n"
                      "  MakeName(" +
                      hex(Twice) +
                      ", \"double_it\");\n"
                      "  set_name(0X7FFF0000, \"nowhere\");\n"
                      "  set_name(" +
                      hex(Padding) + ", \"sub_" + llvm::utohexstr(Padding) +
                      "\");\n"
                      "  set_cmt(" +
                      hex(Inc) +
                      ", \"adds \\\"one\\\"\", 0);\n"
                      "  set_cmt(" +
                      hex(Inc) +
                      ", \"seen by callers\", 1);\n"
                      "}\n"
                      "static main(void) { Functions(); Names(); }\n");
  const auto Report = import(Path);
  EXPECT_EQ(Report.getString("format"), "idc");
  const auto *Names = Report.getObject("names");
  ASSERT_TRUE(Names);
  EXPECT_EQ(Names->getInteger("applied"), 2);
  ASSERT_TRUE(Names->getArray("refused"));
  EXPECT_EQ(Names->getArray("refused")->size(), 2u);
  EXPECT_EQ(Report.getObject("comments")->getInteger("applied"), 1);
  const auto *Functions = Report.getObject("functions");
  ASSERT_TRUE(Functions);
  EXPECT_EQ(Functions->getInteger("created"), 1);
  EXPECT_EQ(Functions->getInteger("stated"), 1);
  EXPECT_EQ(nameOf(Inc), "plus_one");
  EXPECT_EQ(nameOf(Twice), "double_it");
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Inc)),
            "adds \"one\"\nseen by callers");
  const int Created = neverd_func_find_by_addr(Session, Padding);
  ASSERT_GE(Created, 0);
  EXPECT_EQ(neverd_func_entry(Session, Created), Padding);
  auto Attributes = llvm::json::parse(
      takeString(neverd_func_attributes_json(Session, Twice)));
  ASSERT_TRUE(bool(Attributes)) << llvm::toString(Attributes.takeError());
  EXPECT_NE(Attributes->getAsObject()->getString("type").value_or("").find(
                "double_it"),
            llvm::StringRef::npos);
}

// nm's symbol list, a CSV table and Ghidra's XML export give names too.
TEST_F(InteropImportCAPI, SymbolListsTablesAndGhidraExportsGiveNames) {
  const auto Check = [&](const std::string &Path, llvm::StringRef Format,
                         const char *IncName, const char *TwiceName) {
    const auto Report = import(Path);
    EXPECT_EQ(Report.getString("format"), Format) << Path;
    EXPECT_EQ(nameOf(Inc), IncName) << Path;
    EXPECT_EQ(nameOf(Twice), TwiceName) << Path;
  };
  Check(write("pair.nm", llvm::utohexstr(Inc, true, 16) + " T nm_inc\n" +
                             llvm::utohexstr(Twice, true, 16) +
                             " T nm_twice\n" +
                             "                 U undefined_thing\n"),
        "nm", "nm_inc", "nm_twice");
  Check(write("pair.csv", "Name,Address,Comment\n"
                          "csv_inc," +
                              hex(Inc) +
                              ",\"from a, table\"\n"
                              "csv_twice," +
                              llvm::utohexstr(Twice) + ",\n"),
        "csv", "csv_inc", "csv_twice");
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Inc)), "from a, table");
  Check(write("pair.xml",
              "<?xml version=\"1.0\" standalone=\"yes\"?>\n"
              "<PROGRAM NAME=\"pair.so\">\n"
              " <SYMBOL_TABLE>\n"
              "  <SYMBOL ADDRESS=\"" +
                  llvm::utohexstr(Inc) +
                  "\" NAME=\"gh_inc\" NAMESPACE=\"\" TYPE=\"global\" "
                  "SOURCE_TYPE=\"USER_DEFINED\" PRIMARY=\"y\" />\n"
                  "  <SYMBOL ADDRESS=\"ram:" +
                  llvm::utohexstr(Twice) + "\" NAME=\"FUN_" +
                  llvm::utohexstr(Twice) +
                  "\" SOURCE_TYPE=\"DEFAULT\" PRIMARY=\"y\" />\n"
                  " </SYMBOL_TABLE>\n"
                  " <FUNCTIONS>\n"
                  "  <FUNCTION ENTRY_POINT=\"" +
                  llvm::utohexstr(Twice) +
                  "\" NAME=\"gh_twice\" LIBRARY_FUNCTION=\"n\">\n"
                  "   <ADDRESS_RANGE START=\"" +
                  llvm::utohexstr(Twice) + "\" END=\"" +
                  llvm::utohexstr(Twice + 3) +
                  "\" />\n"
                  "  </FUNCTION>\n"
                  " </FUNCTIONS>\n"
                  " <COMMENTS>\n"
                  "  <COMMENT ADDRESS=\"" +
                  llvm::utohexstr(Twice) +
                  "\" TYPE=\"end-of-line\">doubles &amp; returns</COMMENT>\n"
                  " </COMMENTS>\n"
                  "</PROGRAM>\n"),
        "ghidra-xml", "gh_inc", "gh_twice");
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Twice)),
            "doubles & returns");
}

// A dry run reports what it would give and gives nothing; a file of another
// build is refused, as is one of no known format.
TEST_F(InteropImportCAPI, ADryRunAndAnotherBuildChangeNothing) {
  const std::string Names =
      write("names.csv", hex(Inc) + ",dry_inc\n" + hex(Twice) + ",dry_twice\n");
  const auto Report = import(Names, R"({"dry_run":true})");
  EXPECT_EQ(Report.getObject("names")->getInteger("applied"), 2);
  EXPECT_EQ(nameOf(Inc), "inc");
  const std::string Rebased =
      write("rebased.csv", hex(Inc + 0x40000000) + ",far_inc\n" +
                               hex(Twice + 0x40000000) + ",far_twice\n");
  EXPECT_EQ(neverd_interop_import_json(Session, Rebased.c_str(), nullptr),
            nullptr);
  EXPECT_NE(std::string(neverd_last_error(Session)).find("another build"),
            std::string::npos);
  const std::string Prose = write("notes.txt", "these are no names\n");
  EXPECT_EQ(neverd_interop_import_json(Session, Prose.c_str(), nullptr),
            nullptr);
  EXPECT_NE(std::string(neverd_last_error(Session)).find("name one"),
            std::string::npos);
  EXPECT_EQ(nameOf(Inc), "inc");
}

// What one session exports reads back into another: an IDC script and
// Ghidra's XML give names, comments and declarations, nm names and CSV
// names and comments; a map reads as a MAP beside its image; the IDAPython
// and Java scripts state the same.
TEST_F(InteropImportCAPI, AnExportReadsBackAsAnImport) {
  ASSERT_EQ(neverd_rename_addr(Session, Inc, "increment"), 0);
  const std::string Note = "doubles \"it\"\nthen returns";
  neverd_annotation_set(Session, Twice + 4, Note.c_str());
  ASSERT_EQ(
      neverd_func_edit(Session, Twice, R"j({"type":"int twice(int x)"})j"), 0)
      << neverd_last_error(Session);
  const auto Export = [&](const std::string &Format) {
    const std::string Options = R"({"format":")" + Format + "\"}";
    auto Parsed = llvm::json::parse(
        takeString(neverd_interop_export_json(Session, Options.c_str())));
    if (!Parsed || !Parsed->getAsObject()) {
      if (!Parsed)
        llvm::consumeError(Parsed.takeError());
      ADD_FAILURE() << Format << ": " << neverd_last_error(Session);
      return llvm::json::Object();
    }
    return std::move(*Parsed->getAsObject());
  };
  // A copy of the library carries none of the first session's statements.
  const fs::path Copy = Directory / "copy.so";
  fs::copy_file(Directory / "pair.so", Copy);
  neverd_session_t Other = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Other, Copy.string().c_str()), 1);
  for (const std::string Format : {"idc", "ghidra-xml", "nm", "csv"}) {
    const auto Report = Export(Format);
    EXPECT_EQ(Report.getInteger("dropped"), Format == "nm" ? 1 : 0) << Format;
    const std::string Path =
        write("export." + Format, Report.getString("text").value_or("").str());
    const std::string Options =
        R"({"persist":false,"format":")" + Format + "\"}";
    const char *Imported =
        neverd_interop_import_json(Other, Path.c_str(), Options.c_str());
    ASSERT_NE(Imported, nullptr) << Format << ": " << neverd_last_error(Other);
    neverd_free_string(Imported);
    const int Index = neverd_func_find_by_addr(Other, Inc);
    ASSERT_GE(Index, 0);
    EXPECT_EQ(takeString(neverd_func_name(Other, Index)), "increment")
        << Format;
    if (Format != "nm")
      EXPECT_EQ(takeString(neverd_annotation_get(Other, Twice + 4)), Note)
          << Format;
    if (Format == "idc" || Format == "ghidra-xml") {
      auto Attributes = llvm::json::parse(
          takeString(neverd_func_attributes_json(Other, Twice)));
      ASSERT_TRUE(bool(Attributes)) << Format;
      EXPECT_EQ(Attributes->getAsObject()->getString("type"),
                "int twice(int x)")
          << Format;
    }
    neverd_annotation_remove(Other, Twice + 4);
  }
  neverd_session_destroy(Other);
  const std::string Script =
      Export("idapython").getString("text").value_or("").str();
  EXPECT_NE(Script.find("(" + hex(Inc) + ", \"increment\")"),
            std::string::npos);
  EXPECT_NE(Script.find("\"doubles \\\"it\\\"\\nthen returns\""),
            std::string::npos);
  // Java reads its Unicode escapes before its literals: a control character
  // goes by its escape or in octal.
  neverd_annotation_set(Session, Inc + 2, "tab\there\rcr\001x");
  const std::string Java =
      Export("ghidra-java").getString("text").value_or("").str();
  EXPECT_NE(
      Java.find("comment(" + hex(Inc + 2) + "L, \"tab\\there\\rcr\\001x\");"),
      std::string::npos);
  EXPECT_EQ(Java.find("\\u000"), std::string::npos);
  EXPECT_NE(Java.find("public class NeverDNames extends GhidraScript"),
            std::string::npos);
  EXPECT_NE(Java.find("name(" + hex(Inc) + "L, \"increment\");"),
            std::string::npos);
  // The map, beside the copy, is the MAP a load of it reads.
  write("copy.map", Export("map").getString("text").value_or("").str());
  auto Map = llvm::json::parse(
      takeString(neverd_map_reference_json(Copy.string().c_str())));
  ASSERT_TRUE(bool(Map));
  const auto *Found = Map->getAsObject()->getObject("map");
  ASSERT_NE(Found, nullptr);
  EXPECT_EQ(Found->getInteger("functions"), 2);
  const auto *Names = Found->getArray("names");
  ASSERT_NE(Names, nullptr);
  std::vector<std::string> Listed;
  for (const auto &N : *Names)
    Listed.push_back(N.getAsString().value_or("").str());
  EXPECT_NE(std::find(Listed.begin(), Listed.end(), "increment"), Listed.end());
}

} // namespace
