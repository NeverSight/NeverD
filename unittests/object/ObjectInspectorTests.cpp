//===- ObjectInspectorTests.cpp - Artifact inspection and edit gates -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Pin on-disk coordinates, stale-plan rejection and transactional exports.
//
//===----------------------------------------------------------------------===//

#include "../loader/Img4Fixture.h"
#include "../loader/RPXModuleFixture.h"
#include "../loader/VitaModuleFixture.h"
#include "../sbf/SBFFixtureBuilder.h"
#include "ObjectInspectorFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/ELF/SBFELFLoader.h"
#include "neverd/object/Limits.h"
#include "neverd/object/ObjectInspector.h"
#include "neverd/object/PEChecksum.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CRC.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace llvm;

namespace neverd::object {
namespace {

class ObjectInspector : public testing::Test {
protected:
  SmallString<128> Temp;
  void SetUp() override {
    ASSERT_FALSE(sys::fs::createUniqueDirectory("neverd-object", Temp));
  }
  void TearDown() override { EXPECT_FALSE(sys::fs::remove_directories(Temp)); }
  std::string path(StringRef Name) { return (Twine(Temp) + "/" + Name).str(); }
  /// A tool beside the Clang the build names, or beside the file that name
  /// links to, or on the path; empty when there is none.
  static std::string tool(StringRef Name) {
    std::string Clang;
#ifdef NEVERD_TEST_CLANG
    Clang = NEVERD_TEST_CLANG;
#endif
    if (Clang.empty())
      return {};
    SmallString<128> Real;
    for (StringRef Clangs :
         {StringRef(Clang),
          sys::fs::real_path(Clang, Real) ? StringRef() : StringRef(Real)}) {
      if (Clangs.empty())
        continue;
      SmallString<128> P(sys::path::parent_path(Clangs));
      sys::path::append(P, Name);
      if (sys::fs::can_execute(P))
        return std::string(P);
    }
    if (auto Found = sys::findProgramByName(Name))
      return *Found;
    return {};
  }
  /// Compiles resource script \p Script with llvm-rc and links it alone into
  /// x64 DLL \p DLL.
  ::testing::AssertionResult resourceDLL(StringRef Script, StringRef DLL) {
    const std::string RC = tool("llvm-rc"), Linker = tool("lld-link");
    const auto Run = [](const std::string &Program,
                        ArrayRef<std::string> Args) {
      SmallVector<StringRef, 8> Argv{Program};
      for (const std::string &A : Args)
        Argv.push_back(A);
      return sys::ExecuteAndWait(Program, Argv, std::nullopt, {}, 60) == 0;
    };
    const std::string Res = path(DLL) + ".res";
    if (!Run(RC, {"-no-preprocess", "-fo", Res, path(Script)}))
      return ::testing::AssertionFailure()
             << "llvm-rc failed on " << Script.str();
    if (!Run(Linker,
             {"-dll", "-noentry", "-machine:x64", "-out:" + path(DLL), Res}))
      return ::testing::AssertionFailure()
             << "lld-link failed on " << DLL.str();
    return ::testing::AssertionSuccess();
  }
  void write(StringRef Name, StringRef Bytes) {
    std::error_code EC;
    raw_fd_ostream File(path(Name), EC);
    ASSERT_FALSE(EC);
    File << Bytes;
  }
  json::Object query(
      StringRef Name, const json::Object &Request,
      StopProbe Stop = [] { return false; }) {
    const auto Path = path(Name);
    return inspect(
        std::filesystem::path(std::u8string(Path.begin(), Path.end())), Request,
        Stop);
  }
  static const json::Object &row(const json::Object &Document,
                                 size_t Index = 0) {
    return *(*Document.getArray("rows"))[Index].getAsObject();
  }
  static StringRef code(const json::Object &Document) {
    if (const auto *Issue = Document.getObject("diagnostic"))
      return Issue->getString("code").value_or("");
    return "";
  }
};

TEST_F(ObjectInspector, CertificateAndRvaHaveDifferentAddressSpaces) {
  write("artifact.exe", test::certificatePE());
  const auto Report =
      query("artifact.exe", json::Object{{"table", "directories"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  const auto &Certificate = row(Report, 4);
  EXPECT_EQ(Certificate.getString("name"), "Certificate table");
  EXPECT_EQ(Certificate.getString("value"), "0x400");
  EXPECT_EQ(Certificate.getBoolean("editable"), false);
  EXPECT_EQ(Certificate.getBoolean("disassembly"), false);
  const auto &Target = *Certificate.getArray("target");
  ASSERT_EQ(Target.size(), 1u);
  EXPECT_EQ(
      *Target.front().getAsObject(),
      (json::Object{{"kind", "file"}, {"start", "0x400"}, {"size", "0x10"}}));
  const auto Bytes = query(
      "artifact.exe", json::Object{{"action", "bytes"}, {"range", Target[0]}});
  EXPECT_EQ(Bytes.getString("bytes"), "10000000000202004345525444415441");
  const auto &Other = row(Report, 7);
  EXPECT_EQ(Other.getArray("target")->size(), 3u);
  EXPECT_EQ((*Other.getArray("target"))[0].getAsObject()->getString("kind"),
            "rva");
  EXPECT_EQ((*Other.getArray("target"))[1].getAsObject()->getString("start"),
            "0x202");
  EXPECT_EQ((*Other.getArray("target"))[2].getAsObject()->getString("start"),
            "0x140001002");
}

TEST_F(ObjectInspector, BuildManifestDoesNotDependOnJSONWhitespace) {
  constexpr StringLiteral Manifest =
      R"({"MajorVersion":5,"MinorVersion":3,"PatchVersion":4,"Changelist":21,"BranchName":"sample"})";
  for (StringRef Prefix : {"", " \n", "\xef\xbb\xbf"}) {
    write("Build.version", (Prefix + Manifest).str());
    const auto Report = query("Build.version", json::Object{});
    const auto *Summary = Report.getObject("summary");
    ASSERT_NE(Summary, nullptr);
    EXPECT_EQ(Summary->getString("format"), "unreal");
    const auto *Version = Summary->getObject("unreal_build");
    ASSERT_NE(Version, nullptr);
    EXPECT_EQ(Version->getString("version"), "5.3.4");
    EXPECT_EQ(Version->getInteger("changelist"), 21);
    EXPECT_EQ(Version->getString("branch"), "sample");
    EXPECT_FALSE(Version->getString("build_id"));
  }

  write("other.version", Manifest);
  EXPECT_FALSE(query("other.version", json::Object{}).getObject("summary"));
  write(
      "Build.version",
      R"({"BranchName":"sample","MajorVersion":5,"MinorVersion":3,"PatchVersion":4,"Changelist":-1})");
  EXPECT_EQ(code(query("Build.version", json::Object{})), "malformed");
}

TEST_F(ObjectInspector, BuildManifestReportsDeclaredModuleIdentity) {
  write("Build.version",
        R"({"BranchName":"sample","MajorVersion":5,"MinorVersion":3,"PatchVersion":4,"Changelist":0,"BuildId":"example-build-id"})");
  const auto Report = query("Build.version", json::Object{});
  const auto *Summary = Report.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const auto *Version = Summary->getObject("unreal_build");
  ASSERT_NE(Version, nullptr);
  EXPECT_EQ(Version->getString("version"), "5.3.4");
  EXPECT_EQ(Version->getString("branch"), "sample");
  EXPECT_EQ(Version->getString("build_id"), "example-build-id");
  EXPECT_FALSE(Version->getInteger("changelist"));

  for (StringRef Id : {"null", "123", "\"\""}) {
    write("Build.version",
          (Twine(R"({"BranchName":"sample","MajorVersion":5,"MinorVersion":3,"PatchVersion":4,"Changelist":0,"BuildId":)") +
           Id + "}").str());
    const auto Invalid = query("Build.version", json::Object{});
    const auto *InvalidSummary = Invalid.getObject("summary");
    ASSERT_NE(InvalidSummary, nullptr);
    const auto *InvalidBuild = InvalidSummary->getObject("unreal_build");
    ASSERT_NE(InvalidBuild, nullptr);
    EXPECT_FALSE(InvalidBuild->getString("build_id"));
  }
}

TEST_F(ObjectInspector, NativeStubKeepsItsReaderUnderAManifestName) {
  constexpr StringLiteral Stub =
      R"({"tapi_tbd_version":5,"main_library":{"target_info":[{"target":"x86_64-macos","min_deployment":"13.0"}],"install_names":[{"name":"/usr/lib/libSample.dylib"}]}})";
  write("sample.tbd", Stub);
  write("Build.version", Stub);
  const auto Original = query("sample.tbd", json::Object{});
  const auto Renamed = query("Build.version", json::Object{});
  EXPECT_EQ(Original, Renamed);
}

TEST_F(ObjectInspector, UnrealModuleRequiresConsistentVersionEvidence) {
  if (tool("llvm-rc").empty() || tool("lld-link").empty())
    GTEST_SKIP() << "llvm-rc or lld-link is unavailable";
  write(
      "Build.version",
      R"({"MajorVersion":5,"MinorVersion":2,"PatchVersion":0,"Changelist":0,"BranchName":"UE5"})");
  const auto Manifest = query("Build.version", json::Object{});
  const auto *Summary = Manifest.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const bool Database = Summary->getBoolean("unreal_database").value_or(false);
  const auto Check = [&](StringRef Product, StringRef Expected) {
    write("version.rc", "1 VERSIONINFO\nFILEVERSION 5,2,1,0\n"
                        "BEGIN\n BLOCK \"StringFileInfo\"\n BEGIN\n"
                        " BLOCK \"040904B0\"\n BEGIN\n"
                        " VALUE \"ProductVersion\", \"" +
                            Product.str() + "\"\n END\n END\nEND\n");
    ASSERT_TRUE(resourceDLL("version.rc", "version.dll"));
    const auto Page = query("version.dll", json::Object{{"table", "version"}});
    const auto *Info = Page.getObject("summary");
    ASSERT_NE(Info, nullptr);
    const auto *Evidence = Info->getObject("unreal_module");
    if (Expected.empty() || !Database) {
      EXPECT_EQ(Evidence, nullptr);
      return;
    }
    ASSERT_NE(Evidence, nullptr);
    EXPECT_EQ(Evidence->getString("status"), Expected);
    EXPECT_EQ(Evidence->getString("file_series"), "5.2");
  };
  Check("++UE5+Release-5.2-CL-26001984", "module_declaration");
  Check("++UE5+Release-5.1-CL-12", "conflict");
  Check("5.2.1", "");
}

TEST_F(ObjectInspector, UnrealImportSymbolEvidenceIsRowEvidence) {
  write(
      "Build.version",
      R"({"MajorVersion":5,"MinorVersion":2,"PatchVersion":0,"Changelist":0,"BranchName":"UE5"})");
  const auto Manifest = query("Build.version", json::Object{});
  const auto *Summary = Manifest.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const bool Database = Summary->getBoolean("unreal_database").value_or(false);
  write("import.dll", test::unrealImportPE());
  const auto Page = query("import.dll", json::Object{{"table", "imports"}});
  ASSERT_EQ(Page.getString("status"), "ok");
  ASSERT_EQ(Page.getArray("rows")->size(), 2u);
  const auto &Import = row(Page);
  EXPECT_EQ(Import.getString("name"),
            "UE5Mock.dll!?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z");
  const auto *Evidence = Import.getObject("evidence");
  if (!Database) {
    EXPECT_EQ(Evidence, nullptr);
    return;
  }
  ASSERT_NE(Evidence, nullptr);
  const auto *Symbol = Evidence->getObject("unreal_symbol");
  ASSERT_NE(Symbol, nullptr);
  EXPECT_EQ(Symbol->getString("id"), "uobject_process_event");
  EXPECT_EQ(Symbol->getString("qualified_name"), "UObject::ProcessEvent");
  EXPECT_EQ(Symbol->getString("feature"), "event_dispatch");
  EXPECT_EQ(Symbol->getString("match"), "import_prefix");
  const auto &Global = row(Page, 1);
  EXPECT_EQ(Global.getString("name"),
            "UE5Mock.dll!?GEngine@@3PEAVUEngine@@EA");
  const auto *GlobalEvidence = Global.getObject("evidence");
  ASSERT_NE(GlobalEvidence, nullptr);
  const auto *GlobalSymbol = GlobalEvidence->getObject("unreal_symbol");
  ASSERT_NE(GlobalSymbol, nullptr);
  EXPECT_EQ(GlobalSymbol->getString("id"), "gengine");
  EXPECT_EQ(GlobalSymbol->getString("qualified_name"), "GEngine");
  EXPECT_EQ(GlobalSymbol->getString("feature"), "engine_global");
  EXPECT_EQ(GlobalSymbol->getString("symbol_kind"), "global");
  EXPECT_EQ(GlobalSymbol->getString("type"), "UEngine*");
  EXPECT_EQ(GlobalSymbol->getString("match"), "import_symbol");
}

TEST_F(ObjectInspector, UnrealExportSymbolEvidenceIsRowEvidence) {
  write(
      "Build.version",
      R"({"MajorVersion":5,"MinorVersion":2,"PatchVersion":0,"Changelist":0,"BranchName":"UE5"})");
  const auto Manifest = query("Build.version", json::Object{});
  const auto *Summary = Manifest.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const bool Database = Summary->getBoolean("unreal_database").value_or(false);
  write("export.dll", test::unrealExportPE());
  const auto Page = query("export.dll", json::Object{{"table", "exports"}});
  ASSERT_EQ(Page.getString("status"), "ok");
  ASSERT_EQ(Page.getArray("rows")->size(), 2u);
  const auto &Export = row(Page);
  EXPECT_EQ(Export.getString("name"),
            "?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z");
  const auto *Evidence = Export.getObject("evidence");
  if (!Database) {
    EXPECT_EQ(Evidence, nullptr);
    return;
  }
  ASSERT_NE(Evidence, nullptr);
  const auto *Symbols = Evidence->getArray("unreal_symbols");
  ASSERT_NE(Symbols, nullptr);
  ASSERT_EQ(Symbols->size(), 1u);
  const auto *Symbol = Symbols->front().getAsObject();
  ASSERT_NE(Symbol, nullptr);
  EXPECT_EQ(Symbol->getString("id"), "uobject_process_event");
  EXPECT_EQ(Symbol->getString("qualified_name"), "UObject::ProcessEvent");
  EXPECT_EQ(Symbol->getString("feature"), "event_dispatch");
  EXPECT_EQ(Symbol->getString("match"), "export_prefix");
  const auto &Global = row(Page, 1);
  EXPECT_EQ(Global.getString("name"), "?GEngine@@3PEAVUEngine@@EA");
  const auto *GlobalEvidence = Global.getObject("evidence");
  ASSERT_NE(GlobalEvidence, nullptr);
  const auto *GlobalSymbols = GlobalEvidence->getArray("unreal_symbols");
  ASSERT_NE(GlobalSymbols, nullptr);
  ASSERT_EQ(GlobalSymbols->size(), 1u);
  const auto *GlobalSymbol = GlobalSymbols->front().getAsObject();
  ASSERT_NE(GlobalSymbol, nullptr);
  EXPECT_EQ(GlobalSymbol->getString("id"), "gengine");
  EXPECT_EQ(GlobalSymbol->getString("qualified_name"), "GEngine");
  EXPECT_EQ(GlobalSymbol->getString("feature"), "engine_global");
  EXPECT_EQ(GlobalSymbol->getString("symbol_kind"), "global");
  EXPECT_EQ(GlobalSymbol->getString("type"), "UEngine*");
  EXPECT_EQ(GlobalSymbol->getString("match"), "export_symbol");
}

// A PE image's resources, as llvm-rc compiles them and lld-link links them:
// the resource tree, and the text of its version information, string
// tables, message table and manifest.
TEST_F(ObjectInspector, APEsResourcesGiveTheirText) {
  if (tool("llvm-rc").empty() || tool("lld-link").empty())
    GTEST_SKIP() << "llvm-rc or lld-link is unavailable";
  write("probe.rc", "1 VERSIONINFO\n"
                    "FILEVERSION 1,2,3,4\n"
                    "PRODUCTVERSION 5,6,7,8\n"
                    "BEGIN\n"
                    "  BLOCK \"StringFileInfo\"\n"
                    "  BEGIN\n"
                    "    BLOCK \"040904B0\"\n"
                    "    BEGIN\n"
                    "      VALUE \"CompanyName\", \"Example Works\"\n"
                    "    END\n"
                    "  END\n"
                    "  BLOCK \"VarFileInfo\"\n"
                    "  BEGIN\n"
                    "    VALUE \"Translation\", 0x409, 1200\n"
                    "  END\n"
                    "END\n"
                    "STRINGTABLE\n"
                    "BEGIN\n"
                    "  101 \"First string\"\n"
                    "  300 \"Far string\"\n"
                    "END\n"
                    "1 24 \"probe.manifest\"\n"
                    "2 11 \"messages.bin\"\n"
                    "101 DIALOGEX 0, 0, 200, 100\n"
                    "STYLE 0x80C800C0\n"
                    "CAPTION \"Probe dialog\"\n"
                    "FONT 8, \"MS Shell Dlg\"\n"
                    "BEGIN\n"
                    "  PUSHBUTTON \"OK\", 1, 10, 10, 50, 14\n"
                    "  EDITTEXT 1001, 10, 30, 100, 14\n"
                    "END\n"
                    "1 MENU\n"
                    "BEGIN\n"
                    "  POPUP \"&File\"\n"
                    "  BEGIN\n"
                    "    MENUITEM \"&Open\", 100\n"
                    "    MENUITEM SEPARATOR\n"
                    "    MENUITEM \"E&xit\", 101\n"
                    "  END\n"
                    "END\n"
                    "1 ACCELERATORS\n"
                    "BEGIN\n"
                    "  \"O\", 100, VIRTKEY, CONTROL\n"
                    "  \"x\", 101\n"
                    "END\n");
  write("probe.manifest", "<assembly manifestVersion=\"1.0\"/>");
  // MESSAGE_RESOURCE_DATA: one block of ids 0x1000 and 0x1001, the first
  // UTF-16, the second ANSI.
  std::string Messages;
  const auto Put32 = [&](uint32_t V) {
    for (int K = 0; K < 4; ++K)
      Messages.push_back(char(V >> (8 * K)));
  };
  const auto Put16 = [&](uint16_t V) {
    Messages.push_back(char(V));
    Messages.push_back(char(V >> 8));
  };
  Put32(1);
  Put32(0x1000);
  Put32(0x1001);
  Put32(16);
  const std::string One = "Message one";
  Put16(uint16_t(4 + (One.size() + 1) * 2));
  Put16(1);
  for (char C : One)
    Put16(uint8_t(C));
  Put16(0);
  Put16(8);
  Put16(0);
  Messages += "Two";
  Messages.push_back('\0');
  write("messages.bin", Messages);
  ASSERT_TRUE(resourceDLL("probe.rc", "probe.dll"));

  const auto Names = [&](StringRef Table) {
    std::vector<std::pair<std::string, std::string>> Out;
    const auto Report = query("probe.dll", json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Table.str();
    if (const auto *Rows = Report.getArray("rows"))
      for (const auto &R : *Rows)
        Out.push_back({R.getAsObject()->getString("name").value_or("").str(),
                       R.getAsObject()->getString("value").value_or("").str()});
    return Out;
  };
  const auto Resources = Names("resources");
  ASSERT_EQ(Resources.size(), 8u);
  std::vector<std::string> Paths;
  for (const auto &[Name, Size] : Resources)
    Paths.push_back(Name);
  for (const char *Expected :
       {"VERSION/1/1033", "STRING/7/1033", "STRING/19/1033", "MANIFEST/1/1033",
        "MESSAGETABLE/2/1033", "DIALOG/101/1033", "MENU/1/1033",
        "ACCELERATOR/1/1033"})
    EXPECT_NE(std::find(Paths.begin(), Paths.end(), Expected), Paths.end())
        << Expected;
  const auto Version = Names("version");
  EXPECT_NE(
      std::find(Version.begin(), Version.end(),
                std::pair<std::string, std::string>("FileVersion", "1.2.3.4")),
      Version.end());
  EXPECT_NE(std::find(Version.begin(), Version.end(),
                      std::pair<std::string, std::string>("CompanyName",
                                                          "Example Works")),
            Version.end());
  const auto Strings = Names("strings");
  ASSERT_EQ(Strings.size(), 2u);
  EXPECT_EQ(Strings[0],
            (std::pair<std::string, std::string>("101", "First string")));
  EXPECT_EQ(Strings[1],
            (std::pair<std::string, std::string>("300", "Far string")));
  const auto Text = Names("messages");
  ASSERT_EQ(Text.size(), 2u);
  EXPECT_EQ(Text[0],
            (std::pair<std::string, std::string>("0x1000", "Message one")));
  EXPECT_EQ(Text[1], (std::pair<std::string, std::string>("0x1001", "Two")));
  const auto Manifests = Names("manifests");
  ASSERT_EQ(Manifests.size(), 1u);
  EXPECT_EQ(Manifests[0].second, "<assembly manifestVersion=\"1.0\"/>");
  using Row = std::pair<std::string, std::string>;
  EXPECT_EQ(Names("dialogs"),
            (std::vector<Row>{
                {"101", "Probe dialog"}, {"101/1", "OK"}, {"101/1001", ""}}));
  EXPECT_EQ(Names("menus"), (std::vector<Row>{{"&File", ""},
                                              {"&File > &Open", "100"},
                                              {"&File > (separator)", "0"},
                                              {"&File > E&xit", "101"}}));
  EXPECT_EQ(Names("accelerators"),
            (std::vector<Row>{{"Ctrl+VK 0x4f", "100"}, {"'x'", "101"}}));
}

TEST_F(ObjectInspector, APEsDialogsAndMenusReadInEitherForm) {
  if (tool("llvm-rc").empty() || tool("lld-link").empty())
    GTEST_SKIP() << "llvm-rc or lld-link is unavailable";
  // A DLGTEMPLATE dialog with a control of a class named by text, one whose
  // text is an ordinal, and a MENUEX menu with a separator and a submenu in
  // a submenu; then a dialog, a menu and an accelerator table that end too
  // soon.
  write("forms.rc", "200 DIALOG 10, 20, 150, 80\n"
                    "STYLE 0x80C80040\n"
                    "CAPTION \"Old dialog\"\n"
                    "FONT 9, \"Tahoma\"\n"
                    "BEGIN\n"
                    "  CONTROL \"\", 300, \"SysListView32\", 0x50010001, "
                    "5, 5, 100, 40\n"
                    "  ICON 7, 301, 110, 5, 20, 20\n"
                    "  LTEXT \"Name:\", 302, 5, 50, 30, 8\n"
                    "END\n"
                    "2 MENUEX\n"
                    "BEGIN\n"
                    "  POPUP \"&Edit\", 40, 0, 0\n"
                    "  BEGIN\n"
                    "    MENUITEM \"&Copy\", 41\n"
                    "    MENUITEM \"\", 0, 0x800\n"
                    "    POPUP \"&More\", 42\n"
                    "    BEGIN\n"
                    "      MENUITEM \"&Paste\", 43\n"
                    "    END\n"
                    "  END\n"
                    "END\n"
                    "201 5 \"dialog.bin\"\n"
                    "202 5 \"classic.bin\"\n"
                    "203 5 \"extended.bin\"\n"
                    "3 4 \"menu.bin\"\n"
                    "4 9 \"keys.bin\"\n");
  // A DLGTEMPLATE header that counts one control and holds none; a MENUEX
  // header whose item stops in its text; an entry with no end flag.
  write("dialog.bin", StringRef("\0\0\0\0\0\0\0\0\1\0\0\0\0\0"
                                "\x10\0\x10\0\0\0\0\0\0\0",
                                24));
  write("menu.bin", StringRef("\1\0\4\0\0\0\0\0\0\0\0\0\0\0\0\0\x07\0\0\0\x80\0"
                              "A\0",
                              24));
  write("keys.bin", StringRef("\1\0\x41\0\x64\0\0\0", 8));
  // Two dialogs of two controls, the first with four bytes of creation data,
  // its size word counting the bytes after it in either form.
  struct Bytes {
    std::string S;
    Bytes &w(uint16_t V) {
      S.push_back(char(V));
      S.push_back(char(V >> 8));
      return *this;
    }
    Bytes &d(uint32_t V) { return w(uint16_t(V)).w(uint16_t(V >> 16)); }
    Bytes &text(StringRef T) {
      for (char C : T)
        w(uint8_t(C));
      return w(0);
    }
    Bytes &align() {
      while (S.size() % 4)
        S.push_back('\0');
      return *this;
    }
  };
  Bytes Classic;
  Classic.d(0).d(0).w(2).w(0).w(0).w(0x20).w(0x20).w(0).w(0).text("T");
  Classic.align().d(0x50000000).d(0).w(1).w(2).w(3).w(4).w(0x10);
  Classic.w(0xFFFF).w(0x80).text("A").w(4).d(0xDEADBEEF);
  Classic.align().d(0x50000000).d(0).w(5).w(6).w(7).w(8).w(0x11);
  Classic.w(0xFFFF).w(0x82).text("B").w(0);
  write("classic.bin", Classic.S);
  Bytes Extended;
  Extended.w(1).w(0xFFFF).d(0).d(0).d(0).w(2).w(0).w(0).w(0x20).w(0x20);
  Extended.w(0).w(0).text("T");
  Extended.align().d(0).d(0).d(0x50000000).w(1).w(2).w(3).w(4).d(0x10);
  Extended.w(0xFFFF).w(0x80).text("A").w(4).d(0xDEADBEEF);
  Extended.align().d(0).d(0).d(0x50000000).w(5).w(6).w(7).w(8).d(0x11);
  Extended.w(0xFFFF).w(0x82).text("B").w(0);
  write("extended.bin", Extended.S);
  ASSERT_TRUE(resourceDLL("forms.rc", "forms.dll"));
  using Row = std::pair<std::string, std::string>;
  const auto Rows = [&](StringRef Table, std::vector<std::string> *Codes,
                        std::vector<std::string> *Descriptions = nullptr) {
    std::vector<Row> Out;
    const auto Report = query("forms.dll", json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Table.str();
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found) {
        const auto *O = R.getAsObject();
        Out.push_back({O->getString("name").value_or("").str(),
                       O->getString("value").value_or("").str()});
        if (Descriptions)
          Descriptions->push_back(
              O->getString("description").value_or("").str());
      }
    if (const auto *Found = Report.getArray("diagnostics"))
      for (const auto &D : *Found)
        Codes->push_back(D.getAsObject()->getString("code").value_or("").str());
    return Out;
  };
  std::vector<std::string> Codes, Descriptions;
  EXPECT_EQ(Rows("dialogs", &Codes, &Descriptions),
            (std::vector<Row>{{"200", "Old dialog"},
                              {"200/300", ""},
                              {"200/301", "#7"},
                              {"200/302", "Name:"},
                              {"202", "T"},
                              {"202/16", "A"},
                              {"202/17", "B"},
                              {"203", "T"},
                              {"203/16", "A"},
                              {"203/17", "B"}}));
  EXPECT_EQ(Descriptions,
            (std::vector<std::string>{
                "Dialog 200, 150 by 80 units, 3 controls, font Tahoma",
                "SysListView32 control of dialog 200 at 5,5",
                "Static control of dialog 200 at 110,5",
                "Static control of dialog 200 at 5,50",
                "Dialog 202, 32 by 32 units, 2 controls",
                "Button control of dialog 202 at 1,2",
                "Static control of dialog 202 at 5,6",
                "Dialog 203, 32 by 32 units, 2 controls",
                "Button control of dialog 203 at 1,2",
                "Static control of dialog 203 at 5,6"}));
  EXPECT_EQ(Codes, (std::vector<std::string>{"pe.dialog_invalid"}));
  Codes.clear();
  EXPECT_EQ(Rows("menus", &Codes),
            (std::vector<Row>{{"&Edit", "40"},
                              {"&Edit > &Copy", "41"},
                              {"&Edit > (separator)", ""},
                              {"&Edit > &More", "42"},
                              {"&Edit > &More > &Paste", "43"}}));
  EXPECT_EQ(Codes, (std::vector<std::string>{"pe.menu_invalid"}));
  Codes.clear();
  EXPECT_TRUE(Rows("accelerators", &Codes).empty());
  EXPECT_EQ(Codes, (std::vector<std::string>{"pe.accelerators_invalid"}));
}
TEST_F(ObjectInspector, UnrealElfSymbolEvidenceIsRowEvidence) {
  write("Build.version",
        R"({"MajorVersion":5,"MinorVersion":2,"PatchVersion":0,"Changelist":0,"BranchName":"UE5"})");
  const auto Manifest = query("Build.version", json::Object{});
  const auto *Summary = Manifest.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const bool Database = Summary->getBoolean("unreal_database").value_or(false);
  write("object.o", test::unrealELF());
  const auto Page = query("object.o", json::Object{{"table", "symbols"}});
  ASSERT_EQ(Page.getString("status"), "ok");
  ASSERT_EQ(Page.getArray("rows")->size(), 3u);
  const auto &SymbolRow = row(Page, 1);
  EXPECT_EQ(SymbolRow.getString("name"),
            "_ZNK17APlayerController28ProjectWorldLocationToScreenEN2UE4Math7TVectorIdEE"
            "RNS1_8TVector2IdEEb");
  const auto *Evidence = SymbolRow.getObject("evidence");
  if (!Database) {
    EXPECT_EQ(Evidence, nullptr);
    return;
  }
  ASSERT_NE(Evidence, nullptr);
  const auto *Symbol = Evidence->getObject("unreal_symbol");
  ASSERT_NE(Symbol, nullptr);
  EXPECT_EQ(Symbol->getString("id"),
            "aplayercontroller_project_world_location_to_screen");
  EXPECT_EQ(Symbol->getString("qualified_name"),
            "APlayerController::ProjectWorldLocationToScreen");
  EXPECT_EQ(Symbol->getString("feature"), "world_to_screen");
  EXPECT_EQ(Symbol->getString("match"), "itanium_symbol_prefix");
  const auto &GlobalRow = row(Page, 2);
  EXPECT_EQ(GlobalRow.getString("name"), "GEngine");
  const auto *GlobalEvidence = GlobalRow.getObject("evidence");
  ASSERT_NE(GlobalEvidence, nullptr);
  const auto *GlobalSymbol = GlobalEvidence->getObject("unreal_symbol");
  ASSERT_NE(GlobalSymbol, nullptr);
  EXPECT_EQ(GlobalSymbol->getString("id"), "gengine");
  EXPECT_EQ(GlobalSymbol->getString("symbol_kind"), "global");
  EXPECT_EQ(GlobalSymbol->getString("type"), "UEngine*");
  EXPECT_EQ(GlobalSymbol->getString("match"), "itanium_symbol");
}

TEST_F(ObjectInspector, UnrealMachOSymbolEvidenceIsRowEvidence) {
  write("Build.version",
        R"({"MajorVersion":5,"MinorVersion":2,"PatchVersion":0,"Changelist":0,"BranchName":"UE5"})");
  const auto Manifest = query("Build.version", json::Object{});
  const auto *Summary = Manifest.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  const bool Database = Summary->getBoolean("unreal_database").value_or(false);
  write("object-macho.o", test::unrealMachO());
  const auto Page = query("object-macho.o", json::Object{{"table", "symbols"}});
  ASSERT_EQ(Page.getString("status"), "ok");
  ASSERT_EQ(Page.getArray("rows")->size(), 2u);
  const auto &SymbolRow = row(Page, 0);
  EXPECT_EQ(SymbolRow.getString("name"),
            "__ZNK17APlayerController28ProjectWorldLocationToScreenEN2UE4Math7TVectorIdEE"
            "RNS1_8TVector2IdEEb");
  const auto *Evidence = SymbolRow.getObject("evidence");
  if (!Database) {
    EXPECT_EQ(Evidence, nullptr);
    return;
  }
  ASSERT_NE(Evidence, nullptr);
  const auto *Symbol = Evidence->getObject("unreal_symbol");
  ASSERT_NE(Symbol, nullptr);
  EXPECT_EQ(Symbol->getString("id"),
            "aplayercontroller_project_world_location_to_screen");
  EXPECT_EQ(Symbol->getString("qualified_name"),
            "APlayerController::ProjectWorldLocationToScreen");
  EXPECT_EQ(Symbol->getString("feature"), "world_to_screen");
  EXPECT_EQ(Symbol->getString("match"), "itanium_symbol_prefix");
  const auto &GlobalRow = row(Page, 1);
  EXPECT_EQ(GlobalRow.getString("name"), "_GEngine");
  const auto *GlobalEvidence = GlobalRow.getObject("evidence");
  ASSERT_NE(GlobalEvidence, nullptr);
  const auto *GlobalSymbol = GlobalEvidence->getObject("unreal_symbol");
  ASSERT_NE(GlobalSymbol, nullptr);
  EXPECT_EQ(GlobalSymbol->getString("id"), "gengine");
  EXPECT_EQ(GlobalSymbol->getString("symbol_kind"), "global");
  EXPECT_EQ(GlobalSymbol->getString("type"), "UEngine*");
  EXPECT_EQ(GlobalSymbol->getString("match"), "itanium_symbol");
}

TEST_F(ObjectInspector, SectionlessElfShowsZeroFillWithoutFileBytes) {
  write("program", test::elfWithoutSections());
  const auto Sections = query("program", json::Object{{"table", "sections"}});
  ASSERT_EQ(Sections.getString("status"), "ok");
  EXPECT_TRUE(Sections.getArray("rows")->empty());
  const auto Programs = query("program", json::Object{{"table", "segments"}});
  ASSERT_EQ(Programs.getString("status"), "ok");
  ASSERT_EQ(Programs.getArray("rows")->size(), 2u);
  const auto &Tail = row(Programs, 1);
  EXPECT_EQ(Tail.getString("status"), "memory_only");
  EXPECT_TRUE(Tail.getArray("encoding")->empty());
  ASSERT_EQ(Tail.getArray("target")->size(), 1u);
  EXPECT_EQ(Tail.getArray("target")->front().getAsObject()->getString("kind"),
            "va");
}

TEST_F(ObjectInspector, NativeRangesDoNotPromoteZeroFillOrAmbiguity) {
  auto PE = test::certificatePE();
  test::nativePut(PE, 0x86, 2, 2);
  PE.replace(0x1b0, 40, PE.substr(0x188, 40));
  write("ambiguous.exe", PE);
  const auto Directory =
      query("ambiguous.exe", json::Object{{"table", "directories"},
                                          {"field", "pe.directory.7"}});
  ASSERT_EQ(Directory.getString("status"), "ok");
  ASSERT_EQ(Directory.getArray("rows")->size(), 1u);
  const auto &Ambiguous = row(Directory);
  EXPECT_EQ(Ambiguous.getString("status"), "ambiguous");
  EXPECT_EQ(Ambiguous.getArray("target")->size(), 1u);

  auto ELF = test::elfWithoutSections();
  ELF.resize(0x300, '\0');
  test::nativePut(ELF, 40, 0x200, 8);
  test::nativePut(ELF, 60, 4, 2);
  test::nativePut(ELF, 62, 1, 2);
  constexpr char NameBytes[] = "\0.shstrtab\0.text\0.bss\0";
  const StringRef Names(NameBytes, sizeof(NameBytes) - 1);
  ELF.replace(0x180, Names.size(), Names.str());
  const auto WriteSection = [&](size_t At, uint32_t Name, uint32_t Type,
                                uint64_t Flags, uint64_t VA, uint64_t Offset,
                                uint64_t Size) {
    test::nativePut(ELF, At, Name, 4);
    test::nativePut(ELF, At + 4, Type, 4);
    test::nativePut(ELF, At + 8, Flags, 8);
    test::nativePut(ELF, At + 16, VA, 8);
    test::nativePut(ELF, At + 24, Offset, 8);
    test::nativePut(ELF, At + 32, Size, 8);
    test::nativePut(ELF, At + 48, 1, 8);
  };
  WriteSection(0x240, 1, ELF::SHT_STRTAB, 0, 0, 0x180, Names.size());
  WriteSection(0x280, 11, ELF::SHT_PROGBITS,
               ELF::SHF_ALLOC | ELF::SHF_EXECINSTR, 0x400100, 0x100, 6);
  WriteSection(0x2c0, 17, ELF::SHT_NOBITS, ELF::SHF_ALLOC | ELF::SHF_WRITE,
               0x400200, 0x200, 64);
  write("zero-fill.elf", ELF);
  const auto Report =
      query("zero-fill.elf", json::Object{{"table", "sections"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  const auto &BSS = row(Report, 3);
  EXPECT_EQ(BSS.getString("name"), ".bss");
  EXPECT_EQ(BSS.getString("status"), "memory_only");
  ASSERT_EQ(BSS.getArray("encoding")->size(), 1u);
  EXPECT_EQ(BSS.getArray("encoding")->front().getAsObject()->getString("start"),
            "0x2c0");
  ASSERT_EQ(BSS.getArray("target")->size(), 1u);
  EXPECT_EQ(BSS.getArray("target")->front().getAsObject()->getString("kind"),
            "va");
  const auto Bound =
      query("zero-fill.elf", json::Object{{"action", "prepare"}});
  auto Plan = *Bound.getObject("plan");
  Plan["operations"] = json::Array{json::Object{{"kind", "mapped_bytes"},
                                                {"va", "0x400200"},
                                                {"old_bytes", "00"},
                                                {"new_bytes", "01"}}};
  const auto Refused =
      query("zero-fill.elf", json::Object{{"action", "apply"},
                                          {"plan", std::move(Plan)},
                                          {"output", path("nocopy.elf")}});
  EXPECT_EQ(Refused.getString("status"), "error");
  EXPECT_FALSE(sys::fs::exists(path("nocopy.elf")));
}

TEST_F(ObjectInspector, FatSliceOffsetsStayDistinct) {
  write("fat", test::universalMachO());
  const auto First =
      query("fat", json::Object{{"table", "sections"}, {"slice", 0}});
  const auto Second =
      query("fat", json::Object{{"table", "sections"}, {"slice", 1}});
  ASSERT_EQ(First.getString("status"), "ok");
  ASSERT_EQ(Second.getString("status"), "ok");
  const auto &A = *row(First).getArray("target");
  const auto &B = *row(Second).getArray("target");
  EXPECT_EQ(A[0].getAsObject()->getString("start"), "0x1100");
  EXPECT_EQ(B[0].getAsObject()->getString("start"), "0x2100");
  EXPECT_EQ(A[1].getAsObject()->getString("start"), "0x100");
  EXPECT_EQ(B[1].getAsObject()->getString("start"), "0x100");
}

TEST_F(ObjectInspector, NotePlanReparsesAndPreservesTheRestOfTheFile) {
  const auto Original = test::elfUserNote();
  write("note.o", Original);
  const auto Notes = query("note.o", json::Object{{"table", "notes"}});
  ASSERT_EQ(Notes.getString("status"), "ok");
  const auto &Note = row(Notes);
  ASSERT_EQ(Note.getBoolean("editable"), true);
  auto Prepared = query("note.o", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Prepared.getString("status"), "ok");
  auto Plan = *Prepared.getObject("plan");
  auto &Operations = *Plan.getArray("operations");
  Operations.push_back(json::Object{{"field", *Note.get("id")},
                                    {"old_bytes", "4f726967696e616c"},
                                    {"new_bytes", "5265766973656421"}});
  auto Options =
      json::Object{{"action", "preview"}, {"plan", json::Object(Plan)}};
  const auto Preview = query("note.o", Options);
  ASSERT_EQ(Preview.getString("status"), "ok");
  EXPECT_FALSE(sys::fs::exists(path("copy.o")));
  auto Overlap = Options;
  Overlap.getObject("plan")->getArray("operations")->push_back(Operations[0]);
  EXPECT_EQ(code(query("note.o", Overlap)), "conflicting_edits");
  Options["action"] = "apply";
  Options["output"] = path("copy.o");
  const auto Result = query("note.o", Options);
  ASSERT_EQ(Result.getString("status"), "ok");
  EXPECT_EQ(Result.getBoolean("published"), true);
  EXPECT_EQ(*Preview.getArray("changes"), *Result.getArray("changes"));
  auto Actual = MemoryBuffer::getFile(path("copy.o"));
  ASSERT_TRUE(Actual);
  auto Expected = Original;
  Expected.replace(0x94, 8, "Revised!");
  EXPECT_EQ((*Actual)->getBuffer(), Expected);
  EXPECT_EQ(code(query("note.o", Options)), "destination_exists");
  Options["output"] = path("note.o");
  EXPECT_EQ(code(query("note.o", Options)), "destination_exists");
  Options["action"] = "preview";
  write("note.o", Expected);
  EXPECT_EQ(code(query("note.o", Options)), "stale_plan");
}

TEST_F(ObjectInspector,
       ImageVersionEditsUseTheFieldWidthAndRefreshTheChecksum) {
  auto Original = web::test::nativePE();
  constexpr uint64_t Optional = 0x98;
  test::nativePut(Original, Optional + 64, 1, 4);
  write("version.exe", Original);
  write("signed.exe", test::certificatePE());
  auto Prepared = query("version.exe", json::Object{{"action", "prepare"}});
  ASSERT_TRUE(Prepared.getObject("plan"));
  auto Plan = *Prepared.getObject("plan");
  const auto Field = [this](StringRef File, StringRef ID) {
    return query(File, json::Object{{"table", "headers"}, {"field", ID}});
  };
  for (const auto ID :
       {"pe.optional.MajorImageVersion", "pe.optional.MinorImageVersion"}) {
    const auto Report = Field("version.exe", ID);
    ASSERT_EQ(Report.getInteger("total"), 1);
    const auto &Version = row(Report);
    ASSERT_EQ(Version.getBoolean("editable"), true) << ID;
    EXPECT_EQ(Version.getString("bytes"), "0000");
    EXPECT_EQ(Version.getString("byte_order"), "little");
    const auto Signed = Field("signed.exe", ID);
    ASSERT_EQ(Signed.getInteger("total"), 1);
    EXPECT_EQ(row(Signed).getBoolean("editable"), false);
    Plan.getArray("operations")
        ->push_back(json::Object{
            {"field", ID},
            {"old_bytes", "0000"},
            {"new_bytes", StringRef(ID).contains("Major") ? "2a00" : "3401"}});
  }
  for (const auto ID : {"pe.optional.Magic", "pe.optional.CheckSum",
                        "pe.optional.MajorOperatingSystemVersion"}) {
    const auto Report = Field("version.exe", ID);
    ASSERT_EQ(Report.getInteger("total"), 1);
    EXPECT_EQ(row(Report).getBoolean("editable"), false);
  }
  const auto Result =
      query("version.exe", json::Object{{"action", "apply"},
                                        {"plan", json::Object(Plan)},
                                        {"output", path("copy.exe")}});
  ASSERT_EQ(Result.getBoolean("published"), true) << code(Result).str();
  auto Expected = Original;
  test::nativePut(Expected, Optional + 44, 42, 2);
  test::nativePut(Expected, Optional + 46, 0x134, 2);
  const auto Check =
      computePEChecksum(arrayRefFromStringRef(Expected), Optional + 64);
  ASSERT_TRUE(Check);
  test::nativePut(Expected, Optional + 64, *Check, 4);
  auto Copy = MemoryBuffer::getFile(path("copy.exe"));
  auto Input = MemoryBuffer::getFile(path("version.exe"));
  ASSERT_TRUE(Copy && Input);
  EXPECT_EQ((*Copy)->getBuffer(), Expected);
  EXPECT_EQ((*Input)->getBuffer(), Original);
  auto &Op = *Plan.getArray("operations")->front().getAsObject();
  Op["field"] = "pe.optional.Magic";
  EXPECT_EQ(
      code(query("version.exe", json::Object{{"action", "preview"},
                                             {"plan", json::Object(Plan)}})),
      "read_only");
}

TEST_F(ObjectInspector, StoredFieldsResolveOnDiskAndRequireSignatureConsent) {
  const auto Source = test::certificatePE();
  write("signed.exe", Source);
  const auto Headers = query("signed.exe", json::Object{{"table", "headers"}});
  ASSERT_GT(Headers.getInteger("total").value_or(0), 30);
  for (const auto &Value : *Headers.getArray("rows")) {
    const auto &Header = *Value.getAsObject();
    EXPECT_EQ(Header.getBoolean("editable"), false);
    const auto *Copy = Header.getObject("copy_edit");
    ASSERT_NE(Copy, nullptr) << Header.getString("name")->str();
    EXPECT_EQ(Copy->getString("table"), "headers");
    EXPECT_EQ(Copy->getString("format"), "uint");
  }
  const auto Dirs = query("signed.exe", json::Object{{"table", "directories"}});
  EXPECT_FALSE(row(Dirs, 4).get("copy_edit"));
  const auto Prepared =
      query("signed.exe", json::Object{{"action", "prepare"}});
  ASSERT_TRUE(Prepared.getObject("plan"));
  auto Plan = *Prepared.getObject("plan");
  auto *Ops = Plan.getArray("operations");
  const auto Add = [&](StringRef ID, StringRef New) {
    const auto Report =
        query("signed.exe", json::Object{{"table", "headers"}, {"field", ID}});
    ASSERT_EQ(Report.getInteger("total"), 1);
    Ops->push_back(json::Object{{"kind", "stored_field"},
                                {"table", "headers"},
                                {"field", ID},
                                {"old_bytes", *row(Report).get("bytes")},
                                {"new_bytes", New}});
  };
  Add("pe.optional.MajorLinkerVersion", "0c");
  Add("pe.optional.MajorOperatingSystemVersion", "0a00");
  Add("coff.header.TimeDateStamp", "04030201");
  Add("pe.optional.ImageBase", "0000008001000000");
  const auto Apply = [&](bool Confirm) {
    return query("signed.exe",
                 json::Object{{"action", "apply"},
                              {"plan", json::Object(Plan)},
                              {"acknowledge_signature_impact", Confirm},
                              {"output", path("copy.exe")}});
  };
  EXPECT_EQ(code(Apply(false)), "input_signed");
  EXPECT_FALSE(sys::fs::exists(path("copy.exe")));
  auto &Op = *Ops->front().getAsObject();
  Op["kind"] = "field";
  EXPECT_EQ(code(Apply(true)), "input_signed");
  Op["kind"] = "stored_field";
  Op["table"] = "sections";
  EXPECT_EQ(code(Apply(true)), "read_only");
  Op["table"] = "headers";
  Op["old_bytes"] = "ff";
  EXPECT_EQ(code(Apply(true)), "stale_plan");
  Op["old_bytes"] = "00";
  Op["new_bytes"] = "0100";
  EXPECT_EQ(code(Apply(true)), "invalid_plan");
  Op["new_bytes"] = "0c";
  EXPECT_FALSE(sys::fs::exists(path("copy.exe")));
  auto Result = Apply(true);
  ASSERT_EQ(Result.getBoolean("published"), true) << code(Result).str();
  EXPECT_EQ(Result.getString("signature_impact"), "may_be_invalid");
  auto Expected = Source;
  test::nativePut(Expected, 0x98 + 2, 12, 1);
  test::nativePut(Expected, 0x98 + 40, 10, 2);
  test::nativePut(Expected, 0x88, 0x1020304, 4);
  test::nativePut(Expected, 0x98 + 24, 0x180000000, 8);
  auto Copy = MemoryBuffer::getFile(path("copy.exe"));
  auto Original = MemoryBuffer::getFile(path("signed.exe"));
  ASSERT_TRUE(Copy && Original);
  EXPECT_EQ((*Copy)->getBuffer(), Expected);
  EXPECT_EQ((*Original)->getBuffer(), Source);
  EXPECT_EQ(code(Apply(true)), "destination_exists");
}

TEST_F(ObjectInspector, ExplicitChecksumWinsAndInvalidHeadersDoNotPublish) {
  const auto Source = test::peUserMetadata();
  write("input.exe", Source);
  const auto Prepared = query("input.exe", json::Object{{"action", "prepare"}});
  ASSERT_TRUE(Prepared.getObject("plan"));
  auto Plan = *Prepared.getObject("plan");
  auto *Ops = Plan.getArray("operations");
  Ops->push_back(json::Object{{"kind", "stored_field"},
                              {"table", "headers"},
                              {"field", "pe.optional.CheckSum"},
                              {"old_bytes", "01000000"},
                              {"new_bytes", "34120000"}});
  const auto Apply = [&] {
    return query("input.exe", json::Object{{"action", "apply"},
                                           {"plan", json::Object(Plan)},
                                           {"output", path("output.exe")}});
  };
  Ops->push_back(json::Object{{"kind", "stored_field"},
                              {"table", "headers"},
                              {"field", "pe.optional.Magic"},
                              {"old_bytes", "0b02"},
                              {"new_bytes", "ffff"}});
  EXPECT_NE(Apply().getString("status"), "ok");
  EXPECT_FALSE(sys::fs::exists(path("output.exe")));
  Ops->pop_back();
  Ops->push_back(json::Object{{"field", "pe.optional.MinorImageVersion"},
                              {"old_bytes", "0000"},
                              {"new_bytes", "0c00"}});
  const auto Result = Apply();
  ASSERT_EQ(Result.getBoolean("published"), true) << code(Result).str();
  auto Expected = Source;
  test::nativePut(Expected, 0x98 + 64, 0x1234, 4);
  test::nativePut(Expected, 0x98 + 46, 12, 2);
  auto Copy = MemoryBuffer::getFile(path("output.exe"));
  ASSERT_TRUE(Copy);
  EXPECT_EQ((*Copy)->getBuffer(), Expected);
}

TEST_F(ObjectInspector, OnlyTheFixedPEVersionValuesChange) {
  if (tool("llvm-rc").empty() || tool("lld-link").empty())
    GTEST_SKIP() << "llvm-rc or lld-link is unavailable";
  write("ver.rc", "1 VERSIONINFO\nFILEVERSION 1,2,3,4\n"
                  "PRODUCTVERSION 5,6,7,8\nBEGIN\nEND\n");
  ASSERT_TRUE(resourceDLL("ver.rc", "ver.dll"));
  const auto Versions = query("ver.dll", json::Object{{"table", "version"}});
  ASSERT_EQ(Versions.getString("status"), "ok");
  ASSERT_GE(Versions.getInteger("total").value_or(0), 3);
  const auto &File = row(Versions);
  const auto &Product = row(Versions, 1);
  ASSERT_EQ(File.getBoolean("editable"), true);
  ASSERT_EQ(Product.getBoolean("editable"), true);
  EXPECT_EQ(row(Versions, 2).getBoolean("editable"), false);
  EXPECT_EQ(File.getString("bytes"), "0200010004000300");
  EXPECT_EQ(Product.getString("bytes"), "0600050008000700");
  auto Prepared = query("ver.dll", json::Object{{"action", "prepare"}});
  auto &Plan = *Prepared.getObject("plan");
  Plan.getArray("operations")
      ->push_back(json::Object{{"field", *Product.get("id")},
                               {"old_bytes", *Product.get("bytes")},
                               {"new_bytes", "0a0009000c000b00"}});
  const auto Saved =
      query("ver.dll", json::Object{{"action", "apply"},
                                    {"plan", std::move(Plan)},
                                    {"output", path("copy.dll")}});
  ASSERT_EQ(Saved.getBoolean("published"), true) << code(Saved).str();
  const auto Copy = query("copy.dll", json::Object{{"table", "version"}});
  ASSERT_EQ(Copy.getString("status"), "ok");
  EXPECT_EQ(row(Copy).getString("value"), "1.2.3.4");
  EXPECT_EQ(row(Copy, 1).getString("value"), "9.10.11.12");
}

TEST_F(ObjectInspector, NativeWritersUseOnlyDeclaredUserFields) {
  struct Fixture {
    StringRef Name;
    std::string Bytes;
    StringRef Table;
    int Slice = -1;
    uint64_t Checksum = 0;
  };
  const Fixture Samples[] = {
      {"unsigned.exe", test::peUserMetadata(), "metadata", -1, 0x98 + 64},
      {"object.obj", test::coffUserMetadata(), "metadata"},
      {"thin.macho", test::machoUserNote(), "notes"},
      {"fat.macho", test::universalMachO(true), "notes", 0}};
  for (const auto &Sample : Samples) {
    SCOPED_TRACE(Sample.Name.str());
    write(Sample.Name, Sample.Bytes);
    json::Object Options;
    if (Sample.Slice >= 0)
      Options["slice"] = Sample.Slice;
    Options["table"] = Sample.Table;
    const auto Fields = query(Sample.Name, Options);
    ASSERT_EQ(Fields.getString("status"), "ok");
    const json::Object *Editable = nullptr;
    for (const auto &V : *Fields.getArray("rows"))
      if (const auto *Row = V.getAsObject();
          Row && Row->getBoolean("editable") == true)
        Editable = Row;
    ASSERT_NE(Editable, nullptr);
    Options.erase("table");
    Options["action"] = "prepare";
    auto Prepared = query(Sample.Name, Options);
    ASSERT_EQ(Prepared.getString("status"), "ok");
    auto Plan = *Prepared.getObject("plan");
    Plan.getArray("operations")
        ->push_back(json::Object{{"field", *Editable->get("id")},
                                 {"old_bytes", *Editable->get("bytes")},
                                 {"new_bytes", "5265766973656421"}});
    Options["action"] = "preview";
    Options["plan"] = std::move(Plan);
    const auto Preview = query(Sample.Name, Options);
    ASSERT_EQ(Preview.getString("status"), "ok");
    Options["action"] = "apply";
    Options["output"] = path((Sample.Name + ".copy").str());
    const auto Result = query(Sample.Name, Options);
    ASSERT_EQ(Result.getString("status"), "ok");
    EXPECT_EQ(*Result.getArray("changes"), *Preview.getArray("changes"));
    auto File = MemoryBuffer::getFile(*Options.getString("output"));
    ASSERT_TRUE(File);
    auto Expected = Sample.Bytes;
    const auto Raw = Editable->getArray("encoding")->front().getAsObject();
    uint64_t At = 0;
    ASSERT_FALSE(Raw->getString("start")->getAsInteger(0, At));
    Expected.replace(At, 8, "Revised!");
    if (Sample.Checksum) {
      const auto Check =
          computePEChecksum(arrayRefFromStringRef(Expected), Sample.Checksum);
      ASSERT_TRUE(Check);
      test::nativePut(Expected, Sample.Checksum, *Check, 4);
    }
    EXPECT_EQ((*File)->getBuffer(), Expected);
  }
}

TEST_F(ObjectInspector, RawMappingRequiresAnExplicitSupportedAddressSpace) {
  write("bytes", "raw payload");
  auto Wrong = query("bytes", json::Object{{"input_kind", "raw"}});
  EXPECT_EQ(code(Wrong), "invalid_mapping");
  const auto Report = query(
      "bytes", json::Object{{"input_kind", "raw"},
                            {"table", "segments"},
                            {"mapping", json::Object{{"architecture", "x86_64"},
                                                     {"base", "0x8000"},
                                                     {"file_offset", "2"},
                                                     {"size", "4"}}}});
  ASSERT_EQ(Report.getString("status"), "ok");
  const auto &Target = *row(Report).getArray("target");
  EXPECT_EQ(Target[0].getAsObject()->getString("start"), "0x2");
  EXPECT_EQ(Target[1].getAsObject()->getString("start"), "0x8000");
}

static std::string cartridgeBytes(StringRef Trailer = {}) {
  std::string Bytes(0xd8, '\0');
  llvm::support::endian::write32le(Bytes.data(), 0xea000032); // b 0x080000d0
  Bytes.replace(0xa0, 6, "SAMPLE");
  Bytes.replace(0xac, 6, "NNN101");
  Bytes[0xb2] = static_cast<char>(0x96);
  Bytes[0xbc] = 3;
  uint8_t Sum = 0x19;
  for (unsigned I = 0xa0; I < 0xbd; ++I)
    Sum += static_cast<uint8_t>(Bytes[I]);
  Bytes[0xbd] = static_cast<char>(-Sum);
  llvm::support::endian::write32le(Bytes.data() + 0xd0, 0xe2800007);
  llvm::support::endian::write32le(Bytes.data() + 0xd4, 0xe12fff1e);
  Bytes += Trailer.str();
  return Bytes;
}

TEST_F(ObjectInspector, CartridgeHeaderUsesTheActualResetTarget) {
  // Exercise a file backed by a mapping. The query result must keep
  // the text fields alive after the file buffer goes away.
  auto Bytes = cartridgeBytes("SRAM_V110");
  Bytes.resize(128 * 1024 + 1);
  write("cart.bin", Bytes);
  const auto Header = query("cart.bin", json::Object{{"table", "headers"}});
  ASSERT_EQ(Header.getString("status"), "ok");
  const auto *Summary = Header.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  EXPECT_EQ(Summary->getString("format"), "gba");
  EXPECT_EQ(Summary->getString("architecture"), "arm");
  EXPECT_EQ(Summary->getString("entry_va"), "0x8000000");
  EXPECT_EQ(Summary->getString("reset_target_va"), "0x80000d0");
  EXPECT_EQ(Summary->getString("title"), "SAMPLE");
  EXPECT_EQ(Summary->getString("game_code"), "NNN1");
  EXPECT_EQ(Summary->getString("maker_code"), "01");
  EXPECT_EQ(Summary->getInteger("version"), 3);
  EXPECT_EQ(Summary->getString("save_type"), "sram");
  const auto *Rows = Header.getArray("rows");
  ASSERT_NE(Rows, nullptr);
  ASSERT_GE(Rows->size(), 2u);
  EXPECT_EQ(row(Header, 1).getString("value"), "SAMPLE");
  const auto *Branch = row(Header).getArray("target");
  ASSERT_NE(Branch, nullptr);
  ASSERT_EQ(Branch->size(), 2u);
  EXPECT_EQ((*Branch)[0].getAsObject()->getString("start"), "0x0");
  EXPECT_EQ((*Branch)[1].getAsObject()->getString("start"), "0x80000d0");

  const auto Segments = query("cart.bin", json::Object{{"table", "segments"}});
  ASSERT_EQ(Segments.getString("status"), "ok");
  ASSERT_EQ(Segments.getArray("rows")->size(), 3u);
  const auto *ROM = row(Segments, 2).getArray("target");
  ASSERT_NE(ROM, nullptr);
  ASSERT_EQ(ROM->size(), 2u);
  EXPECT_EQ((*ROM)[0].getAsObject()->getString("start"), "0xc0");
  EXPECT_EQ((*ROM)[1].getAsObject()->getString("start"), "0x80000c0");
}

TEST_F(ObjectInspector, CartridgeSaveMarkersNeedEvidenceAndAgreement) {
  const auto Check = [&](StringRef Trailer, StringRef Type, size_t Count) {
    write("cart.gba", cartridgeBytes(Trailer));
    const auto Saves =
        query("cart.gba", json::Object{{"table", "save_libraries"}});
    ASSERT_EQ(Saves.getString("status"), "ok");
    ASSERT_NE(Saves.getObject("summary"), nullptr);
    EXPECT_EQ(Saves.getObject("summary")->getString("save_type"), Type);
    ASSERT_NE(Saves.getArray("rows"), nullptr);
    ASSERT_EQ(Saves.getArray("rows")->size(), Count);
    if (Count) {
      const auto *Ranges = row(Saves).getArray("target");
      ASSERT_NE(Ranges, nullptr);
      ASSERT_FALSE(Ranges->empty());
      EXPECT_EQ((*Ranges)[0].getAsObject()->getString("start"), "0xd8");
    }
  };
  Check("", "unknown", 0);
  Check("SRAM_V1", "unknown", 0);
  Check("SRAM_V1100", "unknown", 0);
  Check(" SRAM_V110", "unknown", 0);
  Check("FLASH_V1X0", "unknown", 0);
  Check("EEPROM_V124", "eeprom", 1);
  Check("FLASH1M_V103", "flash128", 1);
  Check(StringRef("SRAM_V110\0\0\0SRAM_V111", 21), "sram", 1);
  Check("FLASH512_Vnnn", "flash64", 1);
  Check(StringRef("FLASH_V120\0\0FLASH512_V130", 25), "flash64", 2);
  Check(StringRef("SRAM_V110\0\0\0FLASH1M_V102", 24), "conflicting", 2);
}

TEST_F(ObjectInspector, CartridgeMarkersCrossBlocksAndEndAtEOF) {
  auto Bytes = cartridgeBytes();
  Bytes.resize(0x1bc, 'A');
  Bytes += "FLASH_V122"; // Starts in the last word of a block.
  Bytes.resize(0x2c0);
  Bytes += "FLASH512_V133";
  Bytes.resize(0x100bc);
  Bytes += "FLASH1M_V103"; // Straddles the cancellation check.
  Bytes.resize(0x101c0);
  Bytes += "SRAM_V110"; // No trailing NUL.
  write("cart.gba", Bytes);
  const auto Saves =
      query("cart.gba", json::Object{{"table", "save_libraries"}});
  ASSERT_EQ(Saves.getString("status"), "ok");
  ASSERT_NE(Saves.getObject("summary"), nullptr);
  EXPECT_EQ(Saves.getObject("summary")->getString("save_type"), "conflicting");
  ASSERT_NE(Saves.getArray("rows"), nullptr);
  ASSERT_EQ(Saves.getArray("rows")->size(), 4u);
  EXPECT_EQ(row(Saves, 0).getString("value"), "FLASH_V122");
  EXPECT_EQ(row(Saves, 1).getString("value"), "FLASH512_V133");
  EXPECT_EQ(row(Saves, 2).getString("value"), "FLASH1M_V103");
  EXPECT_EQ(row(Saves, 3).getString("value"), "SRAM_V110");
}

TEST_F(ObjectInspector, CartridgePagesScanTheProgramOnlyOnce) {
  // Count the extra cancellation probes for a larger program. This
  // leaves the number of probes for setup and individual rows free
  // to change independently.
  const auto Count = [&](size_t Extra, const json::Object &Request) {
    auto Bytes = cartridgeBytes();
    Bytes.resize(Bytes.size() + Extra);
    write("cart.gba", Bytes);
    size_t Probes = 0;
    const auto Result = query("cart.gba", Request, [&] {
      ++Probes;
      return false;
    });
    EXPECT_EQ(Result.getString("status"), "ok");
    return Probes;
  };
  const json::Object Single{{"table", "headers"}};
  const json::Object Batch{
      {"tables", json::Array{"headers", "save_libraries", "segments"}}};
  constexpr size_t Extra = 512 * 1024;
  const auto One = Count(Extra, Single) - Count(0, Single);
  EXPECT_GT(One, 0u);
  EXPECT_EQ(Count(Extra, Batch) - Count(0, Batch), One);
}

TEST_F(ObjectInspector, TablePagesMatchIndividualCartridgeQueries) {
  auto Bytes = cartridgeBytes("EEPROM_V110");
  Bytes.resize(0x100c0);
  Bytes += "FLASH512_V121";
  write("cart.gba", Bytes);
  json::Object Options{
      {"sort", "name"}, {"descending", true}, {"limit", 2}, {"offset", 1}};
  auto Request = Options;
  Request["tables"] = json::Array{"segments", "save_libraries", "headers"};
  const auto Batch = query("cart.gba", Request);
  ASSERT_EQ(Batch.getString("status"), "ok");
  const auto *Pages = Batch.getArray("pages");
  ASSERT_NE(Pages, nullptr);
  ASSERT_EQ(Pages->size(), 3u);
  size_t Index = 0;
  for (StringRef ID : {"segments", "save_libraries", "headers"}) {
    Options["table"] = ID;
    auto Single = query("cart.gba", Options);
    ASSERT_EQ(Single.getString("status"), "ok");
    ASSERT_NE(Batch.get("summary"), nullptr);
    ASSERT_NE(Batch.get("tables"), nullptr);
    EXPECT_EQ(*Batch.get("summary"), *Single.get("summary"));
    EXPECT_EQ(*Batch.get("tables"), *Single.get("tables"));
    Single.erase("summary");
    Single.erase("tables");
    EXPECT_EQ((*Pages)[Index++], json::Value(std::move(Single)));
  }

  // A second request for the same path must use the new bytes.
  write("cart.gba", cartridgeBytes("SRAM_V110"));
  const auto Replaced = query("cart.gba", Request);
  ASSERT_NE(Replaced.getObject("summary"), nullptr);
  EXPECT_EQ(Replaced.getObject("summary")->getString("save_type"), "sram");
}

TEST_F(ObjectInspector, TablePagesRejectInvalidSelectionsWithoutPartialOutput) {
  write("cart.gba", cartridgeBytes());
  const auto Check = [&](json::Object Request, StringRef Expected) {
    const auto Result = query("cart.gba", Request);
    EXPECT_EQ(code(Result), Expected);
    EXPECT_FALSE(Result.get("pages"));
  };
  Check(json::Object{{"tables", json::Array{}}}, "invalid_request");
  Check(json::Object{{"tables", "headers"}}, "invalid_request");
  Check(json::Object{{"tables", json::Array{"headers", 12}}},
        "invalid_request");
  Check(json::Object{{"tables", json::Array{"headers", ""}}},
        "invalid_request");
  Check(json::Object{{"tables", json::Array{"headers", "headers"}}},
        "invalid_request");
  Check(json::Object{{"tables", json::Array{"headers"}}, {"table", "segments"}},
        "invalid_request");
  Check(json::Object{{"tables", json::Array{"headers", "bogus"}}},
        "unsupported_table");
  Check(json::Object{{"tables", json::Array{"headers"}}, {"action", "prepare"}},
        "invalid_request");
  json::Array IDs;
  for (unsigned I = 0; I <= neverd::object::limits::kMaxTablePages; ++I)
    IDs.push_back(std::to_string(I));
  Check(json::Object{{"tables", std::move(IDs)}}, "invalid_request");
  unsigned Probes = 0;
  const auto Cancelled = query(
      "cart.gba", json::Object{{"tables", json::Array{"segments", "headers"}}},
      [&] { return ++Probes >= 3; });
  EXPECT_EQ(code(Cancelled), "cancelled");
  EXPECT_FALSE(Cancelled.get("pages"));
}

TEST_F(ObjectInspector, CartridgeBranchCanStartWithACoffMachineNumber) {
  auto Bytes = cartridgeBytes();
  Bytes.resize(0x53c);
  llvm::support::endian::write32le(Bytes.data(), 0xea00014c); // b 0x08000538
  llvm::support::endian::write32le(Bytes.data() + 0x538, 0xe12fff1e);
  write("cart", Bytes);
  const auto Report = query("cart", json::Object{});
  ASSERT_EQ(Report.getString("status"), "ok");
  ASSERT_NE(Report.getObject("summary"), nullptr);
  EXPECT_EQ(Report.getObject("summary")->getString("format"), "gba");
  EXPECT_EQ(Report.getObject("summary")->getString("reset_target_va"),
            "0x8000538");
}

TEST_F(ObjectInspector, CartridgeDetectionHonorsValidationAndExplicitMapping) {
  auto Bytes = cartridgeBytes();
  Bytes[0xbd] ^= 1;
  write("bad.gba", Bytes);
  const auto Invalid = query("bad.gba", json::Object{});
  EXPECT_EQ(code(Invalid), "unsupported_input");
  write("raw.gba", cartridgeBytes());
  const auto Raw =
      query("raw.gba",
            json::Object{{"input_kind", "raw"},
                         {"mapping", json::Object{{"architecture", "arm"},
                                                  {"base", "0x2000000"}}}});
  ASSERT_EQ(Raw.getString("status"), "ok");
  ASSERT_NE(Raw.getObject("summary"), nullptr);
  EXPECT_EQ(Raw.getObject("summary")->getString("format"), "raw");
  EXPECT_EQ(Raw.getObject("summary")->getString("entry_va"), "0x2000000");
}

TEST_F(ObjectInspector, RawGameBoyAdvanceMappingUsesTheSelectedWindow) {
  auto Program = cartridgeBytes();
  Program.resize(0x100);
  const auto Branch = [&](size_t At, uint32_t Word) {
    llvm::support::endian::write32le(Program.data() + At, Word);
  };
  Branch(0, 0xea00003a);    // b 0xf0
  Branch(0xc0, 0xea00000a); // b 0xf0
  Branch(0xe0, 0xea000002); // b 0xf0
  write("download", "prefix" + Program + "suffix");
  const auto Inspect = [&](StringRef Base, StringRef Entry = {}) {
    json::Object Mapping{{"architecture", "arm"},
                         {"base", Base},
                         {"file_offset", 6},
                         {"size", 0x100}};
    if (!Entry.empty())
      Mapping["entry"] = Entry;
    return query("download", json::Object{{"input_kind", "raw"},
                                          {"table", "segments"},
                                          {"mapping", std::move(Mapping)}});
  };
  const auto RAM = Inspect("0x2000000");
  ASSERT_EQ(RAM.getString("status"), "ok");
  const auto *Summary = RAM.getObject("summary");
  ASSERT_NE(Summary, nullptr);
  EXPECT_EQ(Summary->getString("format"), "raw");
  EXPECT_EQ(Summary->getString("mapping_kind"), "gba-multiboot");
  EXPECT_EQ(Summary->getString("entry_va"), "0x20000c0");
  ASSERT_NE(RAM.getArray("rows"), nullptr);
  ASSERT_EQ(RAM.getArray("rows")->size(), 4u);
  EXPECT_EQ(row(RAM).getString("id"), "gba.segment.cartridge_header");
  EXPECT_EQ(row(RAM, 1).getString("id"), "gba.segment.multiboot_entry");
  EXPECT_EQ(row(RAM, 2).getString("id"), "gba.segment.boot_info");
  EXPECT_EQ(row(RAM, 3).getString("id"), "gba.segment.ewram");
  const auto *Spans = row(RAM, 3).getArray("target");
  ASSERT_NE(Spans, nullptr);
  ASSERT_EQ(Spans->size(), 2u);
  EXPECT_EQ((*Spans)[0].getAsObject()->getString("start"), "0xe6");
  EXPECT_EQ((*Spans)[1].getAsObject()->getString("start"), "0x20000e0");
  EXPECT_EQ((*Spans)[1].getAsObject()->getString("size"), "0x20");
  for (unsigned I = 0; I < 4; ++I) {
    const auto *Access = row(RAM, I).getObject("evidence");
    ASSERT_NE(Access, nullptr);
    EXPECT_EQ(Access->getBoolean("writable"), true);
    EXPECT_EQ(Access->getBoolean("executable"), I == 1 || I == 3);
  }
  const auto Joybus = Inspect("0x2000000", "0x20000e0");
  ASSERT_EQ(Joybus.getString("status"), "ok");
  EXPECT_EQ(Joybus.getObject("summary")->getString("entry_va"), "0x20000e0");
  const auto *Boot = row(Joybus, 1).getObject("evidence");
  ASSERT_NE(Boot, nullptr);
  EXPECT_EQ(Boot->getBoolean("executable"), false);
  EXPECT_EQ(code(Inspect("0x2000000", "0x20000c4")), "invalid_mapping");

  const auto ROM = Inspect("0x8000000");
  ASSERT_EQ(ROM.getString("status"), "ok");
  ASSERT_NE(ROM.getArray("rows"), nullptr);
  ASSERT_EQ(ROM.getArray("rows")->size(), 3u);
  EXPECT_EQ(ROM.getObject("summary")->getString("mapping_kind"), "gba-rom");
  const auto *Reset = row(ROM).getObject("evidence");
  ASSERT_NE(Reset, nullptr);
  EXPECT_EQ(Reset->getBoolean("writable"), false);
  EXPECT_EQ(Reset->getBoolean("executable"), true);
  const auto Other = Inspect("0x3000000");
  ASSERT_EQ(Other.getString("status"), "ok");
  EXPECT_EQ(row(Other).getString("id"), "raw.mapping");
}

TEST_F(ObjectInspector, RawM68KMappingUsesTheSelectedVectorTable) {
  std::string Bytes(3 + 0x104, '\0');
  llvm::support::endian::write32be(Bytes.data() + 3, 0xfffe00);
  llvm::support::endian::write32be(Bytes.data() + 7, 0x800102);
  llvm::support::endian::write16be(Bytes.data() + 3 + 0x102, 0x4e75);
  write("vector-table", Bytes);
  const auto Inspect = [&](json::Value Vectors, json::Array Entries) {
    return query(
        "vector-table",
        json::Object{{"input_kind", "raw"},
                     {"table", "segments"},
                     {"mapping", json::Object{{"architecture", "m68k"},
                                              {"file_offset", 3},
                                              {"base", "0x800000"},
                                              {"vectors", std::move(Vectors)},
                                              {"additional_entries",
                                               std::move(Entries)}}}});
  };
  const auto Report = Inspect(true, json::Array{"0x800100"});
  ASSERT_EQ(Report.getString("status"), "ok");
  ASSERT_NE(Report.getObject("summary"), nullptr);
  EXPECT_EQ(Report.getObject("summary")->getString("entry_va"), "0x800102");
  EXPECT_EQ(Report.getObject("summary")->getString("code_start_va"),
            "0x800100");
  EXPECT_EQ(code(Inspect("true", {})), "invalid_mapping");
  EXPECT_EQ(code(Inspect(true, json::Array{"0x8000fe"})), "invalid_mapping");
  EXPECT_EQ(code(Inspect(true, json::Array{"0x800101"})), "invalid_mapping");
  EXPECT_EQ(code(Inspect(true, json::Array{"0x800104"})), "invalid_mapping");
}

TEST_F(ObjectInspector, SBFReportsRawRelocationsAndSectionlessStrictImages) {
  const auto Strict = sbf::test::buildStrictELF();
  write("strict.so", toStringRef(Strict));
  const auto StrictMap =
      query("strict.so", json::Object{{"table", "vm_regions"}});
  ASSERT_EQ(StrictMap.getString("status"), "ok");
  EXPECT_EQ(StrictMap.getObject("summary")->getString("layout"),
            "strict_program_headers");
  EXPECT_TRUE(
      StrictMap.getObject("summary")->getString("entry_vm").has_value());
  const auto StrictSections =
      query("strict.so", json::Object{{"table", "sections"}});
  ASSERT_EQ(StrictSections.getString("status"), "ok");
  EXPECT_TRUE(StrictSections.getArray("rows")->empty());

  sbf::test::LegacyDynamicELFOptions Options;
  Options.Relocations.push_back({0, sbf::Relocation::Call32,
                                 sbf::test::kLegacyFixtureDynamicSymbolIndex});
  const auto Legacy = sbf::test::buildLegacyDynamicELF(Options);
  BinaryImage Source;
  Source.Raw = Legacy;
  auto Admitted = loadSBFELF(Source);
  ASSERT_TRUE(static_cast<bool>(Admitted)) << toString(Admitted.takeError());
  ASSERT_TRUE(*Admitted);
  write("legacy.so", toStringRef(Legacy));
  const auto Relocations =
      query("legacy.so", json::Object{{"table", "sbf_relocations"}});
  ASSERT_EQ(Relocations.getString("status"), "ok")
      << (Relocations.getObject("diagnostic")
              ? Relocations.getObject("diagnostic")
                    ->getString("message")
                    .value_or("")
                    .str()
              : "missing diagnostic");
  EXPECT_EQ(Relocations.getObject("summary")->getString("layout"),
            "legacy_sections");
  ASSERT_FALSE(Relocations.getArray("rows")->empty());
  const auto &Reloc = row(Relocations);
  ASSERT_EQ(Reloc.getArray("encoding")->size(), 1u);
  EXPECT_EQ(
      Reloc.getArray("encoding")->front().getAsObject()->getString("kind"),
      "file");
  EXPECT_EQ(Reloc.getArray("target")->front().getAsObject()->getString("kind"),
            "vm");
}

TEST_F(ObjectInspector, RegisteredLoaderRowsHaveAnInspectorDisposition) {
  constexpr const char *Loaders[] = {
#define NEVERD_LOAD_ROW(Id, Loader, Text) Loader,
#include "neverd/loader/LoadRows.def"
  };
  const auto Matrix = query("", json::Object{{"action", "capabilities"}});
  const auto *Rows = Matrix.getArray("capabilities");
  ASSERT_TRUE(Rows);
  for (StringRef Loader : Loaders) {
    EXPECT_TRUE(llvm::any_of(*Rows, [&](const json::Value &Value) {
      const auto &Row = *Value.getAsObject();
      if (Loader == "binary")
        return Row.getString("container") == "raw";
      if (Loader == "evm")
        return Row.getString("input_kind") == "evm";
      return Row.getString("container") == Loader;
    })) << Loader.str();
  }
}

TEST_F(ObjectInspector, LinuxPayloadLoadersDoNotAdvertiseInspectorActions) {
  // The ELF profile still applies to an unpacked ELF file.
  const auto Matrix = query("", json::Object{{"action", "capabilities"}});
  const auto *Rows = Matrix.getArray("capabilities");
  ASSERT_TRUE(Rows);
  for (StringRef Loader : {"linux-boot", "linux-module"}) {
    const auto It =
        std::find_if(Rows->begin(), Rows->end(), [&](const json::Value &Value) {
          return Value.getAsObject()->getString("container") == Loader;
        });
    ASSERT_NE(It, Rows->end()) << Loader.str();
    const auto &Row = *It->getAsObject();
    EXPECT_EQ(Row.getString("input_kind"), "native");
    for (StringRef Action : {"inspect", "extract", "edit-preview", "write"})
      EXPECT_EQ(Row.getBoolean(Action), false)
          << Loader.str() << " " << Action.str();
  }
}

TEST_F(ObjectInspector, ConsoleAndChipImagesAreLeftToTheDecompiler) {
  // Each format's own magic names an XBE and a PS-X EXE.
  std::string Xbox(0x200, '\0');
  Xbox.replace(0, 4, "XBEH");
  std::string Station(0x800, '\0');
  Station.replace(0, 8, "PS-X EXE");
  // An ESP32 app image is one only where its checks hold: a segment of
  // code that holds the entry, and the checksum of the segment's bytes in
  // the last byte of a 16-byte unit.
  const char Entry[] = {'\x00', '\x04', '\x08', '\x40'};
  std::string Chip(24, '\0');
  Chip[0] = '\xE9';
  Chip[1] = 1;
  Chip[2] = 2;
  Chip[3] = 0x20;
  Chip.replace(4, 4, Entry, 4);
  Chip[8] = '\xEE';
  Chip.append(Entry, 4);
  Chip.append("\x04\x00\x00\x00", 4);
  Chip.append("\x36\x41\x00\x00", 4);
  Chip.resize(Chip.size() | 15, '\0');
  Chip.push_back(static_cast<char>(0xEF ^ 0x36 ^ 0x41));
  for (const auto &[Name, Bytes, Format] :
       {std::tuple<StringRef, StringRef, StringRef>{"default.xbe", Xbox,
                                                    "(XBE)"},
        {"main.exe", Station, "(PS-X EXE)"},
        {"app.bin", Chip, "ESP app image"}}) {
    write(Name, Bytes);
    const auto Report = query(Name, json::Object{});
    EXPECT_EQ(code(Report), "unsupported_input") << Name.str();
    const auto *Diagnostic = Report.getObject("diagnostic");
    ASSERT_TRUE(Diagnostic) << Name.str();
    const StringRef Message = Diagnostic->getString("message").value_or("");
    EXPECT_TRUE(Message.contains(Format) &&
                Message.contains("neverd decompile"))
        << Message.str();
  }
}

TEST_F(ObjectInspector, AnNEModuleIsLeftToItsCommand) {
  // A DOS stub whose new header is NE: what a segmented module begins with.
  std::string Module(0x80, '\0');
  Module[0] = 'M';
  Module[1] = 'Z';
  Module[0x3C] = 0x40;
  Module[0x40] = 'N';
  Module[0x41] = 'E';
  write("module.exe", Module);
  const auto Report = query("module.exe", json::Object{});
  EXPECT_EQ(Report.getString("status"), "error");
  EXPECT_EQ(code(Report), "unsupported_input");
  ASSERT_TRUE(Report.getObject("diagnostic"));
  EXPECT_TRUE(Report.getObject("diagnostic")
                  ->getString("message")
                  .value_or("")
                  .contains("neverd ne"))
      << Report.getObject("diagnostic")
             ->getString("message")
             .value_or("")
             .str();
}

TEST_F(ObjectInspector, SBFProfilesUseTheirLoaderLayouts) {
  for (const auto Version :
       {sbf::Version::V0, sbf::Version::V1, sbf::Version::V2, sbf::Version::V3,
        sbf::Version::V4}) {
    const auto Profile = sbf::versionName(Version);
    SCOPED_TRACE(Profile.str());
    const bool Strict =
        sbf::versionHasFeature(Version, sbf::VersionFeature::StrictELF);
    const auto Input = Strict
                           ? sbf::test::buildStrictELF({.TheVersion = Version})
                           : sbf::test::buildLegacyELF({.TheVersion = Version});
    write("profiles.so", toStringRef(Input));
    const auto Report =
        query("profiles.so",
              json::Object{{"profile", Profile}, {"table", "vm_regions"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    EXPECT_EQ(Report.getObject("summary")->getString("profile"), Profile);
    EXPECT_EQ(Report.getObject("summary")->getString("layout"),
              Strict ? "strict_program_headers" : "legacy_sections");
    EXPECT_FALSE(Report.getArray("rows")->empty());
  }
}

TEST_F(ObjectInspector, SBFNoteWriterPreservesResolvedLegacyProgram) {
  using namespace llvm::support::endian;
  sbf::test::LegacyDynamicELFOptions Options;
  Options.Relocations.push_back({0, sbf::Relocation::Call32,
                                 sbf::test::kLegacyFixtureDynamicSymbolIndex});
  const auto Example = sbf::test::buildLegacyDynamicELF(Options);
  auto Legacy = toStringRef(Example).str();
  const auto Table = read64le(Legacy.data() + 40);
  const auto Count = read16le(Legacy.data() + 60);
  const auto Str = read16le(Legacy.data() + 62);
  auto Headers = Legacy.substr(Table, Count * 64);
  const auto NamesAt = read64le(Headers.data() + Str * 64 + 24);
  const auto NameSize = read64le(Headers.data() + Str * 64 + 32);
  auto Names = Legacy.substr(NamesAt, NameSize);
  Names.append(".note.neverd", 13);
  const auto NewNamesAt = Legacy.size();
  Legacy += Names;
  Legacy.resize(alignTo(Legacy.size(), 4), '\0');
  const auto NoteAt = Legacy.size();
  Legacy += test::elfUserNote().substr(0x80, 28);
  Legacy.resize(alignTo(Legacy.size(), 8), '\0');
  const auto NewTable = Legacy.size();
  write64le(Legacy.data() + 40, NewTable);
  write16le(Legacy.data() + 60, Count + 1);
  write64le(Headers.data() + Str * 64 + 24, NewNamesAt);
  write64le(Headers.data() + Str * 64 + 32, Names.size());
  Headers.resize(Headers.size() + 64, '\0');
  auto *Header = Headers.data() + Count * 64;
  write32le(Header, NameSize);
  write32le(Header + 4, ELF::SHT_NOTE);
  write64le(Header + 24, NoteAt);
  write64le(Header + 32, 28);
  write64le(Header + 48, 4);
  Legacy += Headers;
  write("legacy-note.so", Legacy);

  const auto Fields = query("legacy-note.so", json::Object{{"table", "notes"}});
  ASSERT_EQ(Fields.getString("status"), "ok");
  ASSERT_EQ(row(Fields).getBoolean("editable"), true);
  auto Bound = query("legacy-note.so", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Bound.getString("status"), "ok");
  auto Plan = *Bound.getObject("plan");
  Plan["operations"] =
      json::Array{json::Object{{"field", *row(Fields).get("id")},
                               {"old_bytes", *row(Fields).get("bytes")},
                               {"new_bytes", "5265766973656421"}}};
  const auto Export =
      query("legacy-note.so", json::Object{{"action", "apply"},
                                           {"plan", json::Object(Plan)},
                                           {"output", path("legacy-copy.so")}});
  ASSERT_EQ(Export.getString("status"), "ok")
      << (Export.getObject("diagnostic") ? Export.getObject("diagnostic")
                                               ->getString("message")
                                               .value_or("")
                                               .str()
                                         : "");
  EXPECT_EQ(Export.getBoolean("published"), true);
  const auto Reopened =
      query("legacy-copy.so", json::Object{{"verify_sbf_layout", true}});
  EXPECT_EQ(*Reopened.getObject("summary")->get("sbf_invariants"),
            *Export.getObject("summary")->get("sbf_invariants"));
  auto Copy = MemoryBuffer::getFile(path("legacy-copy.so"));
  ASSERT_TRUE(Copy);
  Legacy.replace(NoteAt + 20, 8, "Revised!");
  EXPECT_EQ((*Copy)->getBuffer(), Legacy);
}

TEST_F(ObjectInspector, MappedEditUsesTheExistingByteOverlay) {
  auto Original = test::elfWithoutSections();
  write("mapped.elf", Original);
  auto Bound = query("mapped.elf", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Bound.getString("status"), "ok");
  auto Plan = *Bound.getObject("plan");
  Plan["operations"] = json::Array{json::Object{{"kind", "mapped_bytes"},
                                                {"va", "0x400140"},
                                                {"old_bytes", "4e"},
                                                {"new_bytes", "6e"}}};
  const auto Preview =
      query("mapped.elf",
            json::Object{{"action", "preview"}, {"plan", json::Object(Plan)}});
  ASSERT_EQ(Preview.getString("status"), "ok")
      << (Preview.getObject("diagnostic") ? Preview.getObject("diagnostic")
                                                ->getString("message")
                                                .value_or("")
                                                .str()
                                          : "");
  const auto &Delta = *Preview.getArray("changes")->front().getAsObject();
  EXPECT_EQ(Delta.getObject("range")->getString("start"), "0x140");
  const auto Export =
      query("mapped.elf", json::Object{{"action", "apply"},
                                       {"plan", json::Object(Plan)},
                                       {"output", path("mapped-copy.elf")}});
  ASSERT_EQ(Export.getBoolean("published"), true);
  auto Copy = MemoryBuffer::getFile(path("mapped-copy.elf"));
  ASSERT_TRUE(Copy);
  Original[0x140] = 'n';
  EXPECT_EQ((*Copy)->getBuffer(), Original);
  (*Plan.getArray("operations")->front().getAsObject())["va"] = "0x400000";
  const auto Refused =
      query("mapped.elf",
            json::Object{{"action", "preview"}, {"plan", std::move(Plan)}});
  ASSERT_EQ(Refused.getString("status"), "error");
  EXPECT_EQ(Refused.getObject("diagnostic")->getString("code"), "read_only");
}

TEST_F(ObjectInspector, CancelledPlanLeavesDestinationAbsent) {
  write("note.o", test::elfUserNote());
  auto Ready = query("note.o", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Ready.getString("status"), "ok");
  const auto Request = json::Object{{"action", "apply"},
                                    {"plan", *Ready.get("plan")},
                                    {"output", path("cancelled.o")}};
  unsigned Checks = 0;
  const auto Cancelled =
      query("note.o", Request, [&] { return ++Checks >= 4; });
  EXPECT_EQ(Cancelled.getString("status"), "cancelled");
  EXPECT_FALSE(sys::fs::exists(path("cancelled.o")));
}

TEST_F(ObjectInspector,
       FailedPublicationLeavesTheInputAndDestinationUntouched) {
  const auto Original = test::elfUserNote();
  write("note.o", Original);
  const auto Bound = query("note.o", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Bound.getString("status"), "ok");
  const auto Missing = query(
      "note.o", json::Object{{"action", "apply"},
                             {"plan", *Bound.get("plan")},
                             {"output", path("missing/subdirectory/copy.o")}});
  ASSERT_EQ(Missing.getString("status"), "error");
  EXPECT_EQ(Missing.getObject("diagnostic")->getString("code"),
            "export_failed");
  EXPECT_FALSE(sys::fs::exists(path("missing")));
  const auto Existing =
      query("note.o", json::Object{{"action", "apply"},
                                   {"plan", *Bound.get("plan")},
                                   {"output", path("note.o")}});
  ASSERT_EQ(Existing.getString("status"), "error");
  EXPECT_EQ(Existing.getObject("diagnostic")->getString("code"),
            "destination_exists");
  auto File = MemoryBuffer::getFile(path("note.o"));
  ASSERT_TRUE(File);
  EXPECT_EQ((*File)->getBuffer(), Original);
}

TEST_F(ObjectInspector, NoOpExportAndSignedWriteRefusal) {
  const auto Original = test::certificatePE();
  write("certificate.exe", Original);
  auto Ready = query("certificate.exe", json::Object{{"action", "prepare"}});
  ASSERT_EQ(Ready.getString("status"), "ok");
  auto Plan = *Ready.getObject("plan");
  const auto NoOp =
      query("certificate.exe", json::Object{{"action", "apply"},
                                            {"plan", json::Object(Plan)},
                                            {"output", path("copy.exe")}});
  ASSERT_EQ(NoOp.getString("status"), "ok");
  auto Copy = MemoryBuffer::getFile(path("copy.exe"));
  ASSERT_TRUE(Copy);
  EXPECT_EQ((*Copy)->getBuffer(), Original);
  Plan.getArray("operations")
      ->push_back(json::Object{{"field", "pe.directory.4"},
                               {"old_bytes", "00"},
                               {"new_bytes", "11"}});
  const auto Denied =
      query("certificate.exe",
            json::Object{{"action", "preview"}, {"plan", std::move(Plan)}});
  EXPECT_EQ(code(Denied), "input_signed");
}

// Disc images the tests lay out sector by sector. ISO 9660 writes a number
// in both byte orders, the little-endian first.
constexpr size_t kDiscSector = 2048;

struct DiscBytes {
  std::vector<uint8_t> B;
  explicit DiscBytes(size_t Size) : B(Size, 0) {}
  void put16(size_t At, uint16_t V) {
    B[At] = uint8_t(V);
    B[At + 1] = uint8_t(V >> 8);
  }
  void put32(size_t At, uint32_t V) {
    for (unsigned I = 0; I < 4; ++I)
      B[At + I] = uint8_t(V >> (8 * I));
  }
  void both16(size_t At, uint16_t V) {
    put16(At, V);
    B[At + 2] = uint8_t(V >> 8);
    B[At + 3] = uint8_t(V);
  }
  void both32(size_t At, uint32_t V) {
    put32(At, V);
    for (unsigned I = 0; I < 4; ++I)
      B[At + 4 + I] = uint8_t(V >> (8 * (3 - I)));
  }
  void text(size_t At, StringRef T) {
    std::copy(T.begin(), T.end(), B.begin() + At);
  }
};

// A directory record naming \p Name at sector \p Extent, with the CD-ROM XA
// attributes \p XA in its system use area when given.
std::vector<uint8_t> isoRecord(StringRef Name, uint32_t Extent, uint32_t Size,
                               uint8_t Flags,
                               std::optional<uint16_t> XA = std::nullopt) {
  const size_t NameEnd = 33 + Name.size() + (Name.size() % 2 == 0);
  DiscBytes R(NameEnd + (XA ? 14 : 0));
  R.B[0] = uint8_t(R.B.size());
  R.both32(2, Extent);
  R.both32(10, Size);
  R.B[25] = Flags;
  R.both16(28, 1);
  R.B[32] = uint8_t(Name.size());
  R.text(33, Name);
  if (XA) {
    R.B[NameEnd + 4] = uint8_t(*XA >> 8);
    R.B[NameEnd + 5] = uint8_t(*XA);
    R.text(NameEnd + 6, "XA");
  }
  return R.B;
}

// A cooked image of a PlayStation disc: SYSTEM.CNF and the boot file it
// names in the root, and a directory MOVIES that holds a stream in Form 2
// sectors, a record LOOP naming MOVIES again, a file in two records and a
// CD-DA track.
std::vector<uint8_t> playStationImage(StringRef System = "PLAYSTATION") {
  DiscBytes Image(28 * kDiscSector);
  const size_t PVD = 16 * kDiscSector;
  Image.B[PVD] = 1;
  Image.text(PVD + 1, "CD001");
  Image.B[PVD + 6] = 1;
  std::fill_n(Image.B.begin() + PVD + 8, 64, ' ');
  Image.text(PVD + 8, System);
  Image.text(PVD + 40, "SLUS_00770");
  Image.both32(PVD + 80, 28);
  Image.both16(PVD + 128, kDiscSector);
  const auto Root = isoRecord(StringRef("\0", 1), 18, kDiscSector, 0x02);
  std::copy(Root.begin(), Root.end(), Image.B.begin() + PVD + 156);
  Image.B[17 * kDiscSector] = 255;
  Image.text(17 * kDiscSector + 1, "CD001");
  const auto Directory = [&](uint32_t Sector, uint32_t Parent,
                             std::vector<std::vector<uint8_t>> Records) {
    Records.insert(Records.begin(),
                   {isoRecord(StringRef("\0", 1), Sector, kDiscSector, 0x02),
                    isoRecord(StringRef("\1", 1), Parent, kDiscSector, 0x02)});
    size_t At = Sector * kDiscSector;
    for (const auto &R : Records) {
      std::copy(R.begin(), R.end(), Image.B.begin() + At);
      At += R.size();
    }
  };
  const std::string Config = "BOOT = cdrom:\\SLUS_007.70;1\r\n";
  Directory(18, 18,
            {isoRecord("MOVIES", 19, kDiscSector, 0x02),
             isoRecord("SLUS_007.70;1", 21, 3000, 0),
             isoRecord("SYSTEM.CNF;1", 20, uint32_t(Config.size()), 0)});
  Directory(19, 18,
            {isoRecord("INTRO.STR;1", 23, kDiscSector, 0, 0x3D55),
             isoRecord("LOOP", 19, kDiscSector, 0x02),
             isoRecord("PART.BIN;1", 25, kDiscSector, 0x80),
             isoRecord("PART.BIN;1", 26, 100, 0),
             isoRecord("TRACK.DA;1", 24, kDiscSector, 0, 0x4555)});
  Image.text(20 * kDiscSector, Config);
  for (size_t K = 0; K < 3000; ++K)
    Image.B[21 * kDiscSector + K] = uint8_t(K * 7);
  return Image.B;
}

// The same volume in raw sectors of Mode 2 Form 1, as a CD holds it.
std::vector<uint8_t> rawImage(const std::vector<uint8_t> &Cooked) {
  const auto BCD = [](uint32_t V) { return uint8_t((V / 10) << 4 | V % 10); };
  const size_t Sectors = Cooked.size() / kDiscSector;
  std::vector<uint8_t> Image(Sectors * 2352, 0);
  for (size_t N = 0; N < Sectors; ++N) {
    uint8_t *S = Image.data() + N * 2352;
    std::fill_n(S + 1, 10, 0xFF);
    const uint32_t Address = uint32_t(N) + 150;
    S[12] = BCD(Address / 4500);
    S[13] = BCD(Address / 75 % 60);
    S[14] = BCD(Address % 75);
    S[15] = 2;
    S[18] = S[22] = 0x08;
    std::copy_n(Cooked.data() + N * kDiscSector, kDiscSector, S + 24);
    uint32_t Code = 0;
    for (size_t I = 16; I < 2072; ++I) {
      Code ^= S[I];
      for (unsigned Bit = 0; Bit < 8; ++Bit)
        Code = (Code >> 1) ^ (Code & 1 ? 0xD8018001u : 0);
    }
    for (unsigned I = 0; I < 4; ++I)
      S[2072 + I] = uint8_t(Code >> (8 * I));
  }
  return Image;
}

TEST_F(ObjectInspector, ADiscImageListsItsTreeAndGivesItsFiles) {
  const auto Cooked = playStationImage();
  write("disc.iso", toStringRef(Cooked));
  write("disc.bin", toStringRef(rawImage(Cooked)));
  write("other.iso", toStringRef(playStationImage("LINUX")));
  using Row = std::tuple<std::string, std::string, std::string>;
  const auto Files = [&](StringRef Name, std::vector<std::string> *Codes,
                         json::Object *Summary = nullptr) {
    std::vector<Row> Out;
    const auto Report = query(Name, json::Object{{"table", "files"}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (Summary)
      if (const auto *S = Report.getObject("summary"))
        *Summary = *S;
    if (const auto *Rows = Report.getArray("rows"))
      for (const auto &R : *Rows) {
        const auto *O = R.getAsObject();
        Out.push_back({O->getString("name").value_or("").str(),
                       O->getString("value").value_or("").str(),
                       O->getString("description").value_or("").str()});
      }
    if (const auto *Found = Report.getArray("diagnostics"))
      for (const auto &D : *Found)
        Codes->push_back(
            D.getAsObject()->getString("message").value_or("").str());
    return Out;
  };
  const std::vector<Row> Tree{
      {"/MOVIES", "", "Directory, sector 19"},
      {"/SLUS_007.70", "0xbb8", "File, sector 21"},
      {"/SYSTEM.CNF", "0x1d", "File, sector 20"},
      {"/MOVIES/INTRO.STR", "0x800",
       "Interleaved CD-ROM XA Form 2 file (audio or video), sector 23"},
      {"/MOVIES/LOOP", "", "Directory, sector 19"},
      {"/MOVIES/PART.BIN", "0x800",
       "File whose data goes on in the next record, sector 25"},
      {"/MOVIES/PART.BIN", "0x64",
       "Later part of a file an earlier record begins, sector 26"},
      {"/MOVIES/TRACK.DA", "0x800", "CD-DA audio track, sector 24"}};
  const std::vector<std::string> Loop{
      "/MOVIES/LOOP at sector 19 is a directory listed before; it is not "
      "listed again"};
  for (StringRef Name : {"disc.iso", "disc.bin"}) {
    std::vector<std::string> Problems;
    json::Object Summary;
    EXPECT_EQ(Files(Name, &Problems, &Summary), Tree) << Name.str();
    EXPECT_EQ(Problems, Loop) << Name.str();
    EXPECT_EQ(Summary.getString("format"), "psx-disc");
    EXPECT_EQ(Summary.getString("profile"),
              Name == "disc.iso" ? "iso9660" : "raw-mode2");
    EXPECT_EQ(Summary.getString("boot"), "SLUS_007.70");
    EXPECT_EQ(Summary.getString("console"), "playstation");
    EXPECT_EQ(Summary.getString("volume"), "SLUS_00770");
    // A file by its path, as SYSTEM.CNF spells it, and by its index.
    std::vector<uint8_t> Boot(Cooked.begin() + 21 * kDiscSector,
                              Cooked.begin() + 21 * kDiscSector + 3000);
    unsigned Out = 0;
    for (json::Value Member : {json::Value("/SLUS_007.70"),
                               json::Value("slus_007.70;1"), json::Value(1)}) {
      const std::string Output = path((Name + ".out" + Twine(Out++)).str());
      const auto Done = query(Name, json::Object{{"action", "extract"},
                                                 {"member", Member},
                                                 {"output", Output}});
      ASSERT_EQ(Done.getString("status"), "ok") << Name.str();
      auto Written = MemoryBuffer::getFile(Output);
      ASSERT_TRUE(Written);
      EXPECT_EQ((*Written)->getBuffer(), toStringRef(Boot)) << Name.str();
    }
    // What is no run of data sectors is refused by name; a stream of CD-ROM
    // XA sectors only where the image keeps them raw.
    if (Name == "disc.bin") {
      const auto Done =
          query(Name, json::Object{{"action", "extract"},
                                   {"member", "/MOVIES/INTRO.STR"},
                                   {"output", path("intro.xa")}});
      ASSERT_EQ(Done.getString("status"), "ok");
      auto Written = MemoryBuffer::getFile(path("intro.xa"));
      ASSERT_TRUE(Written);
      const auto Raw = rawImage(Cooked);
      EXPECT_EQ((*Written)->getBuffer(),
                toStringRef(ArrayRef(Raw).slice(23 * 2352 + 16, 2336)));
    }
    for (auto [Member, Why] :
         {std::pair<StringRef, StringRef>{
              "/MOVIES/INTRO.STR",
              Name == "disc.iso" ? "CD-ROM XA sectors" : ""},
          {"/MOVIES/TRACK.DA", "CD-DA audio track"},
          {"/MOVIES/PART.BIN", "recorded in more than one record"},
          {"/MOVIES", "is a directory"},
          {"/MOVIES/NONE.BIN", "no NONE.BIN"}}) {
      if (Why.empty())
        continue;
      const auto Refused =
          query(Name, json::Object{{"action", "extract"},
                                   {"member", Member},
                                   {"output", path("refused.out")}});
      EXPECT_EQ(code(Refused), "invalid_selection") << Member.str();
      EXPECT_TRUE(
          StringRef(*Refused.getObject("diagnostic")->getString("message"))
              .contains(Why))
          << Member.str();
      EXPECT_FALSE(sys::fs::exists(path("refused.out")));
    }
    // The file's last record, by its index, is no file of its own either.
    EXPECT_EQ(code(query(Name, json::Object{{"action", "extract"},
                                            {"member", 6},
                                            {"output", path("tail.out")}})),
              "invalid_selection");
  }
  // A file's bytes lie in one run of a cooked image only.
  const auto Rows = query("disc.iso", json::Object{{"table", "files"}});
  EXPECT_FALSE(row(Rows, 1).getArray("encoding")->empty());
  EXPECT_TRUE(row(query("disc.bin", json::Object{{"table", "files"}}), 1)
                  .getArray("encoding")
                  ->empty());
  // Any other volume is read the same way.
  std::vector<std::string> Problems;
  json::Object Summary;
  EXPECT_EQ(Files("other.iso", &Problems, &Summary), Tree);
  EXPECT_EQ(Summary.getString("format"), "iso9660");
  EXPECT_FALSE(Summary.get("boot"));
  EXPECT_EQ(code(query("disc.iso", json::Object{{"member", "/SYSTEM.CNF"}})),
            "invalid_selection");
}

TEST_F(ObjectInspector, AnXboxDiscListsItsTreeAndGivesItsFiles) {
  // The volume's descriptor, the root's table of default.xbe and media,
  // and media's table of intro.xmv and loop, which names the root again.
  DiscBytes Volume(38 * kDiscSector);
  const size_t Descriptor = 32 * kDiscSector;
  for (size_t At : {Descriptor, Descriptor + 0x7EC})
    Volume.text(At, "MICROSOFT*XBOX*MEDIA");
  Volume.put32(Descriptor + 0x14, 33);
  Volume.put32(Descriptor + 0x18, kDiscSector);
  const auto Entry = [&](size_t At, uint16_t Left, uint16_t Right,
                         uint32_t Sector, uint32_t Size, uint8_t Attributes,
                         StringRef Name) {
    Volume.put16(At, Left);
    Volume.put16(At + 2, Right);
    Volume.put32(At + 4, Sector);
    Volume.put32(At + 8, Size);
    Volume.B[At + 12] = Attributes;
    Volume.B[At + 13] = uint8_t(Name.size());
    Volume.text(At + 14, Name);
  };
  Entry(33 * kDiscSector, 5, 0, 34, kDiscSector, 0x10, "media");
  Entry(33 * kDiscSector + 20, 0, 12, 35, 100, 0x20, "default.xbe");
  // Two empty directories, which name no table.
  Entry(33 * kDiscSector + 48, 0, 16, 0, 0, 0x10, "e1");
  Entry(33 * kDiscSector + 64, 0, 0, 0, 0, 0x10, "e2");
  Entry(34 * kDiscSector, 0, 7, 36, 50, 0x20, "intro.xmv");
  Entry(34 * kDiscSector + 28, 0, 0, 33, kDiscSector, 0x10, "loop");
  for (size_t K = 0; K < 50; ++K)
    Volume.B[36 * kDiscSector + K] = uint8_t(0x40 + K);
  write("xbox.iso", toStringRef(Volume.B));
  const auto Report = query("xbox.iso", json::Object{{"table", "files"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  EXPECT_EQ(Report.getObject("summary")->getString("format"), "xbox-disc");
  std::vector<std::pair<std::string, std::string>> Rows;
  for (const auto &R : *Report.getArray("rows"))
    Rows.push_back({R.getAsObject()->getString("name").value_or("").str(),
                    R.getAsObject()->getString("value").value_or("").str()});
  EXPECT_EQ(Rows, (std::vector<std::pair<std::string, std::string>>{
                      {"/default.xbe", "0x64"},
                      {"/e1", ""},
                      {"/e2", ""},
                      {"/media", ""},
                      {"/media/intro.xmv", "0x32"},
                      {"/media/loop", ""}}));
  ASSERT_EQ(Report.getArray("diagnostics")->size(), 1u);
  EXPECT_EQ(
      (*Report.getArray("diagnostics"))[0].getAsObject()->getString("message"),
      "/media/loop at sector 33 is a directory listed before; it is "
      "not listed again");
  unsigned Out = 0;
  for (json::Value Member : {json::Value("/MEDIA/INTRO.XMV"),
                             json::Value("media\\intro.xmv"), json::Value(4)}) {
    const std::string Output = path(("xbox.out" + Twine(Out++)).str());
    const auto Done = query("xbox.iso", json::Object{{"action", "extract"},
                                                     {"member", Member},
                                                     {"output", Output}});
    ASSERT_EQ(Done.getString("status"), "ok");
    auto Written = MemoryBuffer::getFile(Output);
    ASSERT_TRUE(Written);
    EXPECT_EQ((*Written)->getBuffer(),
              toStringRef(ArrayRef(Volume.B).slice(36 * kDiscSector, 50)));
  }
  EXPECT_EQ(code(query("xbox.iso", json::Object{{"action", "extract"},
                                                {"member", "/media"},
                                                {"output", path("dir.out")}})),
            "invalid_selection");
}

// Bytes of the PlayStation formats, little-endian for PARAM.SFO and
// big-endian for packages.
struct PSBytes {
  std::string S;
  PSBytes &le16(uint16_t V) {
    S.push_back(char(V));
    S.push_back(char(V >> 8));
    return *this;
  }
  PSBytes &le32(uint32_t V) {
    return le16(uint16_t(V)).le16(uint16_t(V >> 16));
  }
  PSBytes &be16(uint16_t V) {
    S.push_back(char(V >> 8));
    S.push_back(char(V));
    return *this;
  }
  PSBytes &be32(uint32_t V) {
    return be16(uint16_t(V >> 16)).be16(uint16_t(V));
  }
  PSBytes &be64(uint64_t V) {
    return be32(uint32_t(V >> 32)).be32(uint32_t(V));
  }
  PSBytes &raw(StringRef T) {
    S.append(T.begin(), T.end());
    return *this;
  }
  PSBytes &padTo(size_t Size) {
    S.resize(Size, '\0');
    return *this;
  }
};

// A PARAM.SFO of text, a number and bytes of the special form.
std::string paramSFO() {
  struct Value {
    StringRef Key;
    uint16_t Format;
    std::string Data;
    uint32_t Room;
  };
  const std::vector<Value> Values{
      {"ACCOUNT_ID", 0x0004, std::string("\1\2\3\4\5\6\7\x8", 8), 8},
      {"APP_VER", 0x0204, std::string("01.00\0", 6), 8},
      {"ATTRIBUTE", 0x0404, std::string("\x20\0\0\0", 4), 4},
      {"TITLE", 0x0204, std::string("Probe Title\0", 12), 128}};
  PSBytes Index, Keys, Data;
  for (const Value &V : Values) {
    Index.le16(uint16_t(Keys.S.size())).le16(V.Format);
    Index.le32(uint32_t(V.Data.size())).le32(V.Room);
    Index.le32(uint32_t(Data.S.size()));
    Keys.raw(V.Key).raw(StringRef("\0", 1));
    Data.raw(V.Data).padTo(Data.S.size() + V.Room - V.Data.size());
  }
  Keys.padTo((Keys.S.size() + 3) & ~size_t(3));
  const uint32_t KeyTable = 0x14 + uint32_t(Index.S.size());
  PSBytes File;
  File.raw(StringRef("\0PSF", 4)).le32(0x101).le32(KeyTable);
  File.le32(KeyTable + uint32_t(Keys.S.size())).le32(uint32_t(Values.size()));
  return File.S + Index.S + Keys.S + Data.S;
}

// A PlayStation 3 package of a directory and a file; a debug package's data
// area is encrypted with the key stream its QA digest gives.
std::string ps3Package(bool Debug) {
  PSBytes Meta;
  Meta.be32(1).be32(4).be32(3);
  Meta.be32(2).be32(4).be32(5);
  Meta.be32(3).be32(4).be32(0x0E);
  Meta.be32(6).be32(12).raw(StringRef("NPXX00001\0\0\0", 12));
  const uint64_t DataOffset = 0x100;
  PSBytes Data;
  Data.be32(0x40).be32(6).be64(0).be64(0).be32(4).be32(0);
  Data.be32(0x50).be32(16).be64(0x80).be64(40).be32(3).be32(0);
  Data.raw("USRDIR").padTo(0x50).raw("USRDIR/EBOOT.BIN").padTo(0x80);
  for (unsigned K = 0; K < 40; ++K)
    Data.S.push_back(char(0x30 + K));
  PSBytes Header;
  Header.raw(StringRef("\x7FPKG", 4)).be16(Debug ? 0x0000 : 0x8000).be16(1);
  Header.be32(0xC0).be32(4).be32(uint32_t(Meta.S.size())).be32(2);
  Header.be64(DataOffset + Data.S.size()).be64(DataOffset);
  Header.be64(Data.S.size());
  Header.raw("UP0001-NPXX00001_00-0000000000000001").padTo(0x60);
  for (unsigned K = 0; K < 16; ++K)
    Header.S.push_back(char(0xA0 + K));
  Header.padTo(0xC0).raw(Meta.S).padTo(DataOffset);
  if (Debug)
    for (size_t Block = 0; Block * 16 < Data.S.size(); ++Block) {
      std::array<uint8_t, 64> Input{};
      std::copy_n(Header.S.data() + 0x60, 8, Input.data());
      std::copy_n(Header.S.data() + 0x60, 8, Input.data() + 8);
      std::copy_n(Header.S.data() + 0x68, 8, Input.data() + 16);
      std::copy_n(Header.S.data() + 0x68, 8, Input.data() + 24);
      support::endian::write64be(Input.data() + 56, Block);
      const auto Stream = SHA1::hash(Input);
      for (size_t B = 0; B < 16 && Block * 16 + B < Data.S.size(); ++B)
        Data.S[Block * 16 + B] ^= char(Stream[B]);
    }
  return Header.S + Data.S;
}

// A PlayStation 4 package whose ENTRY_NAMES, PARAM.SFO and digests are
// stored in the clear, and whose icon is encrypted.
std::string ps4Package() {
  const std::string SFO = paramSFO();
  const std::string Names("\0param.sfo\0icon0.png\0", 21);
  PSBytes Table;
  Table.be32(0x200).be32(0).be32(0).be32(0).be32(0x600).be32(21).be64(0);
  Table.be32(0x1000).be32(1).be32(0).be32(0).be32(0x700);
  Table.be32(uint32_t(SFO.size())).be64(0);
  Table.be32(0x1200).be32(11).be32(0x80000000u).be32(0x3000).be32(0x900);
  Table.be32(16).be64(0);
  Table.be32(0x1).be32(0).be32(0).be32(0).be32(0x920).be32(32).be64(0);
  PSBytes File;
  File.raw(StringRef("\x7F"
                     "CNT",
                     4))
      .be32(0x80000000u)
      .be32(0)
      .be32(0);
  File.be32(4).be16(0).be16(4).be32(0x500).be32(0);
  File.padTo(0x40).raw("EP0001-CUSA00001_00-0000000000000001").padTo(0x70);
  File.be32(0xF).be32(0x1A).padTo(0x500).raw(Table.S).padTo(0x600);
  File.raw(Names).padTo(0x700).raw(SFO).padTo(0x900);
  for (unsigned K = 0; K < 48; ++K)
    File.S.push_back(char(0x60 + K));
  return File.S;
}

TEST_F(ObjectInspector, AWiiUModuleGivesItsTablesAndItsExpandedSections) {
  namespace wiiu = rpx_test;
  const auto Write = [&](StringRef Name, const wiiu::Bytes &File) {
    write(Name, toStringRef(File));
  };
  const wiiu::Bytes Program = wiiu::program().file();
  wiiu::TestModule Library = wiiu::program();
  Library.Flags = 0;
  // One bit of the constants, which the file keeps as they are.
  wiiu::Bytes Damaged = Program;
  const std::string Greeting = "Hello from a module";
  const auto At = std::search(Damaged.begin(), Damaged.end(), Greeting.begin(),
                              Greeting.end());
  ASSERT_NE(At, Damaged.end());
  *At ^= 1;
  Write("program.rpx", Program);
  Write("library.rpl", Library.file());
  Write("damaged.rpx", Damaged);
  using Row = std::tuple<std::string, std::string, std::string>;
  const auto Rows = [&](StringRef Name, StringRef Table,
                        json::Object *Summary = nullptr) {
    std::vector<Row> Out;
    const auto Report = query(Name, json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (Summary)
      if (const auto *S = Report.getObject("summary"))
        *Summary = *S;
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found) {
        const auto *O = R.getAsObject();
        Out.push_back({O->getString("name").value_or("").str(),
                       O->getString("value").value_or("").str(),
                       O->getString("description").value_or("").str()});
      }
    return Out;
  };
  json::Object Summary;
  EXPECT_EQ(Rows("program.rpx", "imports", &Summary),
            (std::vector<Row>{
                {"report", "0xc0000118", "Function of coreinit"},
                {"finish", "0xc0000120", "Function of coreinit"},
                {"counter", "0xc0000218", "Variable of gx2"},
            }));
  EXPECT_EQ(Summary.getString("format"), "rpx");
  EXPECT_EQ(Summary.getString("profile"), "rpx");
  EXPECT_EQ(Summary.getString("entry_va"), "0x2000000");
  EXPECT_EQ(Rows("library.rpl", "exports", &Summary),
            (std::vector<Row>{
                {"twice", "0x2000030", "Function"},
                {"table", "0x10000100", "Variable"},
                {"slot", "0x8", "Offset into the thread-local storage"},
            }));
  EXPECT_EQ(Summary.getString("profile"), "rpl");
  const std::vector<Row> Headers = Rows("program.rpx", "headers");
  EXPECT_TRUE(is_contained(
      Headers, Row("e_entry", "0x2000000", "Address the module starts at")));
  EXPECT_TRUE(
      is_contained(Headers, Row("stack_size", "0x10000",
                                "Stack of the program's first thread")));
  const std::vector<Row> Relocations = Rows("program.rpx", "relocations");
  ASSERT_FALSE(Relocations.empty());
  EXPECT_EQ(Relocations.front(),
            Row("R_PPC_REL24", "0x200000c",
                "Address changed. Symbol: twice. Addend: 0x0"));

  // A section gives the size its bytes expand to, and says where they are
  // not those of the checksum.
  const auto Sections =
      query("damaged.rpx", json::Object{{"table", "sections"}});
  ASSERT_EQ(Sections.getString("status"), "ok");
  std::vector<std::string> Broken;
  std::string TextSize;
  for (const auto &R : *Sections.getArray("rows")) {
    const auto *O = R.getAsObject();
    if (O->getString("name") == ".text")
      TextSize = O->getString("value").value_or("").str();
    if (O->getString("status") == "damaged")
      Broken.push_back(O->getString("name").value_or("").str());
  }
  EXPECT_EQ(TextSize, "0x5c");
  EXPECT_EQ(Broken, (std::vector<std::string>{".rodata"}));
  ASSERT_EQ(Sections.getArray("diagnostics")->size(), 1u);
  EXPECT_EQ(Sections.getArray("diagnostics")
                ->front()
                .getAsObject()
                ->getString("code"),
            "rpx.checksum");

  // A section extracts expanded, by its name or by its index.
  const wiiu::Bytes Code = wiiu::program().Sections[wiiu::Text].Data;
  unsigned Out = 0;
  for (json::Value Member :
       {json::Value(".text"), json::Value(int64_t(wiiu::Text))}) {
    const std::string Output = path(("text.out" + Twine(Out++)).str());
    const auto Done = query("program.rpx", json::Object{{"action", "extract"},
                                                        {"member", Member},
                                                        {"output", Output}});
    ASSERT_EQ(Done.getString("status"), "ok");
    auto Written = MemoryBuffer::getFile(Output);
    ASSERT_TRUE(Written);
    EXPECT_EQ((*Written)->getBuffer(), toStringRef(Code));
  }
  for (json::Value Member : {json::Value(".bss"), json::Value(".nowhere"),
                             json::Value(int64_t(wiiu::SectionCount))})
    EXPECT_EQ(
        code(query("program.rpx", json::Object{{"action", "extract"},
                                               {"member", Member},
                                               {"output", path("none.out")}})),
        "invalid_selection");
}

TEST_F(ObjectInspector, AVitaModuleGivesItsTablesAndItsSegments) {
  namespace vita = vita_test;
  using Row = std::tuple<std::string, std::string, std::string>;
  const auto Rows = [&](StringRef Name, StringRef Table,
                        json::Object *Summary = nullptr) {
    std::vector<Row> Out;
    const auto Report = query(Name, json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (Summary)
      if (const auto *S = Report.getObject("summary"))
        *Summary = *S;
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found) {
        const auto *O = R.getAsObject();
        Out.push_back({O->getString("name").value_or("").str(),
                       O->getString("value").value_or("").str(),
                       O->getString("description").value_or("").str()});
      }
    return Out;
  };
  const vita::TestModule Module = vita::program();
  write("module.velf", toStringRef(Module.file()));
  write("module.self", toStringRef(Module.signedFile()));
  write("packed.self", toStringRef(Module.signedFile(/*IsCompressed=*/true)));
  write("locked.self", toStringRef(Module.signedFile(/*IsCompressed=*/false,
                                                     /*IsEncrypted=*/true)));
  // The ELF file says the same on its own and inside a signed one.
  for (const char *Name : {"module.velf", "module.self", "packed.self"}) {
    SCOPED_TRACE(Name);
    json::Object Summary;
    EXPECT_EQ(Rows(Name, "imports", &Summary),
              (std::vector<Row>{
                  {"sceClibPrintf", "0x81000058",
                   "Function of SceLibKernel. Number: 0xfa26bc62"},
                  {"SceLibKernel_0000ABBA", "0x81000068",
                   "Function of SceLibKernel. Number: 0xabba"},
                  {"SceKernelStackChkGuard", "",
                   "Variable of SceLibKernel. Number: 0x4458bcf3. Relocated "
                   "uses: 2"},
              }));
    EXPECT_EQ(Summary.getString("format"), "vita");
    EXPECT_EQ(Summary.getString("profile"),
              StringRef(Name).ends_with(".velf") ? "elf" : "self");
    EXPECT_EQ(Summary.getString("entry_va"), "0x81000000");
    const std::vector<Row> Exports = Rows(Name, "exports");
    ASSERT_EQ(Exports.size(), 5u);
    EXPECT_EQ(Exports[0],
              Row("module_start", "0x81000000",
                  "Function the system asks for. Number: 0x935cd196"));
    EXPECT_EQ(Exports[3], Row("sample_000000A5", "0x81000030",
                              "Function of sample. Number: 0xa5"));
    const std::vector<Row> Headers = Rows(Name, "headers");
    for (const Row &Wanted :
         {Row("e_type", "0xfe04", "Object file type"),
          Row("name", "sample", "Name of the module"),
          Row("version", "1.2", "Version of the module"),
          Row("stop", "0x81000028", "Where it stops, in Thumb code"),
          Row("unwind_index", "0x28",
              "Bytes of the index of how to unwind its functions")})
      EXPECT_TRUE(is_contained(Headers, Wanted)) << std::get<0>(Wanted);
    const std::vector<Row> Relocations = Rows(Name, "relocations");
    ASSERT_FALSE(Relocations.empty());
    EXPECT_EQ(Relocations.front(), Row("R_ARM_THM_MOVW_ABS_NC", "0x81000004",
                                       "Address changed. Target: 0x81000044"));
    std::vector<std::string> Segments;
    for (const Row &R : Rows(Name, "segments"))
      Segments.push_back(std::get<0>(R));
    EXPECT_EQ(Segments,
              (std::vector<std::string>{"PT_LOAD", "PT_LOAD",
                                        "Zero-filled tail", "PT_SCE_RELA"}));
    // A segment extracts as the module has it, expanded.
    const std::string Output = path("data.out");
    const auto Done = query(Name, json::Object{{"action", "extract"},
                                               {"member", int64_t(1)},
                                               {"output", Output}});
    ASSERT_EQ(Done.getString("status"), "ok");
    {
      auto Written = MemoryBuffer::getFile(Output);
      ASSERT_TRUE(Written);
      EXPECT_EQ((*Written)->getBuffer(), toStringRef(Module.Segments[1].Data));
    }
    ASSERT_FALSE(sys::fs::remove(Output));
    for (json::Value Member : {json::Value(".text"), json::Value(int64_t(3)),
                               json::Value(int64_t(-1))})
      EXPECT_EQ(code(query(Name, json::Object{{"action", "extract"},
                                              {"member", Member},
                                              {"output", path("none.out")}})),
                "invalid_selection");
  }
  // The generic reader still shows the file as any other ELF file.
  const auto Generic =
      query("module.velf",
            json::Object{{"table", "segments"}, {"input_kind", "elf"}});
  EXPECT_EQ(Generic.getString("status"), "ok");
  EXPECT_NE(Generic.getObject("summary")->getString("format"), "vita");

  // An encrypted one has its headers in plain, and nothing else.
  const auto Locked = query("locked.self", json::Object{{"table", "segments"}});
  ASSERT_EQ(Locked.getString("status"), "ok");
  ASSERT_FALSE(Locked.getArray("rows")->empty());
  EXPECT_EQ(Locked.getArray("rows")->front().getAsObject()->getString("status"),
            "encrypted");
  ASSERT_EQ(Locked.getArray("diagnostics")->size(), 1u);
  EXPECT_EQ(
      Locked.getArray("diagnostics")->front().getAsObject()->getString("code"),
      "vita.unreadable");
  EXPECT_FALSE(Rows("locked.self", "headers").empty());
  EXPECT_TRUE(Rows("locked.self", "imports").empty());
  EXPECT_EQ(
      code(query("locked.self", json::Object{{"action", "extract"},
                                             {"member", int64_t(0)},
                                             {"output", path("none.out")}})),
      "invalid_selection");
}

TEST_F(ObjectInspector, ReportsWhateverAVitaModuleHolds) {
  namespace vita = vita_test;
  vita::TestModule M = vita::program();
  // A name that is no text, of the module and of a library.
  M.Name = "\xff\xfe";
  M.Imports.front().Name = "\xfd";
  const std::vector<vita::Bytes> Seeds = {M.file(), M.signedFile(),
                                          M.signedFile(/*IsCompressed=*/true)};
  // The headers that make it a module stay as they are.
  constexpr size_t kKeptBytes = 0x14;
  constexpr const char *Tables[] = {"headers", "segments", "imports", "exports",
                                    "relocations"};
  write("odd.self", toStringRef(Seeds.back()));
  for (const char *Table : Tables)
    EXPECT_EQ(
        query("odd.self", json::Object{{"table", Table}}).getString("status"),
        "ok")
        << Table;
  // Bytes anyone can write give a report or a reason, on every table.
  std::mt19937 Random(20261227);
  size_t Read = 0, Refused = 0;
  for (unsigned Round = 0; Round < 300; ++Round) {
    vita::Bytes Changed = Seeds[Round % Seeds.size()];
    for (unsigned N = Random() % 6 + 1; N; --N)
      Changed[kKeptBytes + Random() % (Changed.size() - kKeptBytes)] =
          static_cast<uint8_t>(Random());
    write("changed.self", toStringRef(Changed));
    for (const char *Table : Tables) {
      const auto Report = query("changed.self", json::Object{{"table", Table}});
      if (Report.getString("status") == "ok") {
        ++Read;
        EXPECT_NE(Report.getArray("rows"), nullptr);
      } else {
        ++Refused;
        EXPECT_EQ(code(Report), "malformed") << Round << ' ' << Table;
      }
    }
  }
  EXPECT_GT(Read, 0u);
  EXPECT_GT(Refused, 0u);
}

TEST_F(ObjectInspector, ReportsWhateverAWiiUModuleHolds) {
  namespace wiiu = rpx_test;
  wiiu::TestModule M = wiiu::program();
  // Two sections of one name, and one whose name is no text.
  const auto Constants = [&](const char *Name, uint32_t At, wiiu::Bytes Held) {
    return M.add(wiiu::TestSection{Name, ELF::SHT_PROGBITS, ELF::SHF_ALLOC,
                                   wiiu::kConstants + At, std::move(Held)});
  };
  const uint16_t Again = Constants(".rodata", 0x40, {1, 2, 3});
  const uint16_t Odd = Constants("\xff\xfe", 0x60, {4, 5});
  const wiiu::Bytes File = M.file();
  write("odd.rpx", toStringRef(File));
  const std::string Output = path("section.out");
  const auto Extract = [&](StringRef Name, json::Value Member) {
    return query(Name, json::Object{{"action", "extract"},
                                    {"member", std::move(Member)},
                                    {"output", Output}});
  };
  // Each section with bytes says how to name it alone.
  const auto Sections = query("odd.rpx", json::Object{{"table", "sections"}});
  ASSERT_EQ(Sections.getString("status"), "ok");
  ASSERT_EQ(Sections.getArray("rows")->size(), M.Sections.size());
  for (const unsigned Index : {unsigned(wiiu::Text), unsigned(wiiu::Constants),
                               unsigned(Again), unsigned(Odd)}) {
    SCOPED_TRACE(Index);
    const json::Value *Member = (*Sections.getArray("rows"))[Index]
                                    .getAsObject()
                                    ->getObject("evidence")
                                    ->get("extract_member");
    ASSERT_NE(Member, nullptr);
    ASSERT_EQ(Extract("odd.rpx", *Member).getString("status"), "ok");
    auto Written = MemoryBuffer::getFile(Output);
    ASSERT_TRUE(Written);
    EXPECT_EQ((*Written)->getBuffer(), toStringRef(M.Sections[Index].Data));
    Written->reset();
    ASSERT_FALSE(sys::fs::remove(Output));
  }

  // Bytes anyone can write give a report or a reason, on every table.
  std::mt19937 Random(20261227);
  size_t Read = 0, Refused = 0;
  for (unsigned Round = 0; Round < 400; ++Round) {
    wiiu::Bytes Changed = File;
    for (unsigned N = Random() % 6 + 1; N; --N)
      Changed[Random() % Changed.size()] = static_cast<uint8_t>(Random());
    // The header stays one of a module.
    std::copy(File.begin(), File.begin() + 0x14, Changed.begin());
    write("changed.rpx", toStringRef(Changed));
    for (const char *Table : {"headers", "sections", "imports", "exports",
                              "symbols", "relocations"}) {
      const auto Report = query("changed.rpx", json::Object{{"table", Table}});
      if (Report.getString("status") == "ok") {
        ++Read;
        EXPECT_NE(Report.getArray("rows"), nullptr);
      } else {
        ++Refused;
        EXPECT_EQ(code(Report), "malformed") << Round << ' ' << Table;
      }
    }
    if (Extract("changed.rpx", json::Value(int64_t(Random() % 24)))
            .getString("status") == "ok")
      ASSERT_FALSE(sys::fs::remove(Output));
  }
  EXPECT_GT(Read, 100u);
  EXPECT_GT(Refused, 100u);
}

TEST_F(ObjectInspector, PlayStationParametersAndPackagesGiveTheirFields) {
  write("PARAM.SFO", paramSFO());
  write("debug.pkg", ps3Package(true));
  write("retail.pkg", ps3Package(false));
  write("title.pkg", ps4Package());
  using Row = std::tuple<std::string, std::string, std::string>;
  const auto Rows = [&](StringRef Name, StringRef Table,
                        std::vector<std::string> *Codes = nullptr,
                        json::Object *Summary = nullptr) {
    std::vector<Row> Out;
    const auto Report = query(Name, json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (Summary)
      if (const auto *S = Report.getObject("summary"))
        *Summary = *S;
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found) {
        const auto *O = R.getAsObject();
        Out.push_back({O->getString("name").value_or("").str(),
                       O->getString("value").value_or("").str(),
                       O->getString("description").value_or("").str()});
      }
    if (Codes)
      if (const auto *Found = Report.getArray("diagnostics"))
        for (const auto &D : *Found)
          Codes->push_back(
              D.getAsObject()->getString("code").value_or("").str());
    return Out;
  };
  const std::vector<Row> Params{
      {"ACCOUNT_ID", "0102030405060708", "bytes, 8 of 8 bytes"},
      {"APP_VER", "01.00", "UTF-8 text, 6 of 8 bytes"},
      {"ATTRIBUTE", "32", "32-bit number, 4 of 4 bytes"},
      {"TITLE", "Probe Title", "UTF-8 text, 12 of 128 bytes"}};
  json::Object Summary;
  EXPECT_EQ(Rows("PARAM.SFO", "params", nullptr, &Summary), Params);
  EXPECT_EQ(Summary.getString("format"), "param-sfo");
  // A PlayStation 3 package's metadata, and a debug package's entries.
  const std::vector<Row> Metadata{
      {"DRM type", "0x3", "Metadata packet 0x1"},
      {"content type", "0x5", "game"},
      {"package flags", "0xe", "EBOOT, license required, HDD or memory card"},
      {"title id", "NPXX00001", "Metadata packet 0x6"}};
  EXPECT_EQ(Rows("debug.pkg", "metadata", nullptr, &Summary), Metadata);
  EXPECT_EQ(Summary.getString("format"), "ps-pkg");
  EXPECT_EQ(Summary.getString("build"), "debug");
  EXPECT_EQ(Summary.getString("content_id"),
            "UP0001-NPXX00001_00-0000000000000001");
  EXPECT_EQ(Rows("debug.pkg", "entries"),
            (std::vector<Row>{{"USRDIR", "", "directory, type 0x4"},
                              {"USRDIR/EBOOT.BIN", "0x28", "file, type 0x3"}}));
  std::string Eboot;
  for (unsigned K = 0; K < 40; ++K)
    Eboot.push_back(char(0x30 + K));
  unsigned Out = 0;
  for (json::Value Member : {json::Value("USRDIR/EBOOT.BIN"), json::Value(1)}) {
    const std::string Output = path(("eboot.out" + Twine(Out++)).str());
    const auto Done = query("debug.pkg", json::Object{{"action", "extract"},
                                                      {"member", Member},
                                                      {"output", Output}});
    ASSERT_EQ(Done.getString("status"), "ok");
    auto Written = MemoryBuffer::getFile(Output);
    ASSERT_TRUE(Written);
    EXPECT_EQ((*Written)->getBuffer(), Eboot);
  }
  std::vector<std::string> Codes;
  EXPECT_EQ(Rows("retail.pkg", "metadata"), Metadata);
  EXPECT_TRUE(Rows("retail.pkg", "entries", &Codes).empty());
  EXPECT_EQ(Codes, (std::vector<std::string>{"pkg.entries_encrypted"}));
  EXPECT_EQ(code(query("retail.pkg", json::Object{{"action", "extract"},
                                                  {"member", 1},
                                                  {"output", path("r.out")}})),
            "invalid_selection");
  // A PlayStation 4 package's entries and the PARAM.SFO it holds.
  EXPECT_EQ(
      Rows("title.pkg", "entries", nullptr, &Summary),
      (std::vector<Row>{
          {"ENTRY_NAMES", "0x15", "Entry 0x200, stored in the clear"},
          {"param.sfo", "0x" + utohexstr(paramSFO().size(), /*LowerCase=*/true),
           "Entry 0x1000, stored in the clear"},
          {"icon0.png", "0x10", "Entry 0x1200, encrypted with key 3"},
          {"DIGESTS", "0x20", "Entry 0x1, stored in the clear"}}));
  EXPECT_EQ(Summary.getString("format"), "orbis-pkg");
  EXPECT_EQ(Summary.getString("content_id"),
            "EP0001-CUSA00001_00-0000000000000001");
  EXPECT_EQ(Rows("title.pkg", "params"), Params);
  const auto Done =
      query("title.pkg", json::Object{{"action", "extract"},
                                      {"member", "PARAM.SFO"},
                                      {"output", path("param.out")}});
  ASSERT_EQ(Done.getString("status"), "ok");
  auto Written = MemoryBuffer::getFile(path("param.out"));
  ASSERT_TRUE(Written);
  EXPECT_EQ((*Written)->getBuffer(), paramSFO());
  EXPECT_EQ(code(query("title.pkg", json::Object{{"action", "extract"},
                                                 {"member", "icon0.png"},
                                                 {"output", path("i.out")}})),
            "invalid_selection");
  EXPECT_FALSE(sys::fs::exists(path("i.out")));
}

// A TIM: \p Mode 0 a picture of 4-bit indices with two palettes, 2 a
// picture of 16-bit colours.
std::string timPicture(unsigned Mode) {
  PSBytes T;
  T.le32(0x10).le32(Mode == 0 ? 8 : Mode);
  if (Mode == 0) {
    // Two palettes of sixteen colours: index k is red k in the first and
    // blue k in the second; index 0 of the first draws nothing.
    T.le32(12 + 16 * 2 * 2).le16(0).le16(480).le16(16).le16(2);
    for (unsigned K = 0; K < 16; ++K)
      T.le16(uint16_t(K));
    for (unsigned K = 0; K < 16; ++K)
      T.le16(uint16_t(K << 10 | 0x8000));
    // Eight pixels a row in two halfwords, two rows.
    T.le32(12 + 2 * 2 * 2).le16(320).le16(0).le16(2).le16(2);
    T.le16(0x3210).le16(0x7654).le16(0xBA98).le16(0xFEDC);
  } else {
    T.le32(12 + 2 * 1 * 2).le16(0).le16(0).le16(2).le16(1);
    T.le16(0x0000).le16(0x7FFF);
  }
  return T.S;
}

// A VAG of three blocks: silence, the samples 1 to 7 and -8 to -1 shifted
// to full scale, and one of filter 1 that only carries the last sample on.
std::string vagSound(unsigned SecondFilter = 1, unsigned LastFlags = 1) {
  PSBytes V;
  V.raw("VAGp").be32(0x20).be32(0).be32(80).be32(22050).padTo(0x20);
  V.raw("probe").padTo(0x30);
  V.padTo(0x40);
  // Shift 0 and filter 0: each nibble is a sample at full scale.
  V.S.push_back(0);
  V.S.push_back(0);
  for (unsigned K = 0; K < 14; ++K)
    V.S.push_back(char((2 * K + 1) % 16 | ((2 * K + 2) % 16) << 4));
  V.S.push_back(char(SecondFilter << 4));
  V.S.push_back(char(LastFlags));
  V.padTo(0x60);
  // The block VAG files end with, flags 7 and loud nibbles, which no sound
  // reaches, and one past it.
  V.S.push_back(0);
  V.S.push_back(7);
  V.S.append(14, char(0x77));
  V.S.push_back(0);
  V.S.push_back(0);
  V.S.append(14, char(0x77));
  return V.S;
}

// The rows of red, green, blue and alpha a PNG file of stored deflate
// blocks holds, its chunks' checks held.
std::vector<uint8_t> pngPixels(StringRef File, unsigned &Width,
                               unsigned &Height) {
  std::vector<uint8_t> Stream, Out;
  EXPECT_EQ(File.substr(0, 8), StringRef("\x89PNG\r\n\x1a\n", 8));
  for (size_t At = 8; At + 12 <= File.size();) {
    const uint32_t Size = support::endian::read32be(File.data() + At);
    const StringRef Type = File.substr(At + 4, 4);
    const auto Body = arrayRefFromStringRef(File.substr(At + 8, Size));
    EXPECT_EQ(support::endian::read32be(File.data() + At + 8 + Size),
              crc32(arrayRefFromStringRef(File.substr(At + 4, Size + 4))));
    if (Type == "IHDR") {
      Width = support::endian::read32be(Body.data());
      Height = support::endian::read32be(Body.data() + 4);
      EXPECT_EQ(Body[8], 8);
      EXPECT_EQ(Body[9], 6);
    } else if (Type == "IDAT") {
      Stream.insert(Stream.end(), Body.begin(), Body.end());
    }
    At += 12 + Size;
  }
  for (size_t At = 2; At + 5 <= Stream.size();) {
    const bool Last = Stream[At] & 1;
    const size_t Size = Stream[At + 1] | Stream[At + 2] << 8;
    Out.insert(Out.end(), Stream.begin() + At + 5,
               Stream.begin() + At + 5 + Size);
    At += 5 + Size;
    if (Last)
      break;
  }
  // Without each row's filter byte.
  std::vector<uint8_t> Pixels;
  for (unsigned Y = 0; Y < Height; ++Y) {
    EXPECT_EQ(Out[Y * (Width * 4 + 1)], 0);
    Pixels.insert(Pixels.end(), Out.begin() + Y * (Width * 4 + 1) + 1,
                  Out.begin() + (Y + 1) * (Width * 4 + 1));
  }
  return Pixels;
}

TEST_F(ObjectInspector, PlayStationPicturesAndSoundsDecode) {
  write("indexed.tim", timPicture(0));
  write("direct.tim", timPicture(2));
  write("probe.vag", vagSound());
  write("marked.vag", vagSound(1, 0));
  write("unpredicted.vag", vagSound(5));
  const auto Rows = [&](StringRef Name, StringRef Table) {
    std::vector<std::pair<std::string, std::string>> Out;
    const auto Report = query(Name, json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found)
        Out.push_back(
            {R.getAsObject()->getString("name").value_or("").str(),
             R.getAsObject()->getString("description").value_or("").str()});
    return Out;
  };
  EXPECT_EQ(
      Rows("indexed.tim", "pictures"),
      (std::vector<std::pair<std::string, std::string>>{
          {"palette 0", "8 by 2 pixels of 4bpp, 2 palettes, at 320,0 in VRAM"},
          {"palette 1",
           "8 by 2 pixels of 4bpp, 2 palettes, at 320,0 in VRAM"}}));
  const auto Decode = [&](StringRef Name, json::Value Member,
                          json::Object Extra = {}) {
    json::Object Request{{"action", "extract"},
                         {"member", std::move(Member)},
                         {"output", path((Name + ".out").str())}};
    for (auto &[Key, Value] : Extra)
      Request[Key] = Value;
    const auto Done = query(Name, Request);
    EXPECT_EQ(Done.getString("status"), "ok") << Name.str();
    auto Written = MemoryBuffer::getFile(path((Name + ".out").str()));
    std::string Bytes = Written ? (*Written)->getBuffer().str() : "";
    sys::fs::remove(path((Name + ".out").str()));
    return Bytes;
  };
  // Palette 1 makes index k blue k, scaled from five bits to eight.
  unsigned Width = 0, Height = 0;
  auto Pixels = pngPixels(Decode("indexed.tim", 1), Width, Height);
  ASSERT_EQ(Width, 8u);
  ASSERT_EQ(Height, 2u);
  ASSERT_EQ(Pixels.size(), 8u * 2 * 4);
  // Its colours ask for semi-transparency: half transparent, as the GPU's
  // first blending mode draws them.
  for (unsigned K = 0; K < 16; ++K) {
    const uint8_t *P = &Pixels[K * 4];
    EXPECT_EQ(P[0], 0);
    EXPECT_EQ(P[1], 0);
    EXPECT_EQ(P[2], uint8_t(K << 3 | K >> 2)) << K;
    EXPECT_EQ(P[3], 128) << K;
  }
  // Palette 0's index 0 is the colour 0x0000, which draws nothing.
  Pixels = pngPixels(Decode("indexed.tim", 0), Width, Height);
  EXPECT_EQ(Pixels[3], 0);
  EXPECT_EQ(Pixels[4], uint8_t(1 << 3));
  Pixels = pngPixels(Decode("direct.tim", 0), Width, Height);
  EXPECT_EQ(Pixels, (std::vector<uint8_t>{0, 0, 0, 0, 255, 255, 255, 255}));
  // A VAG's samples: silence, each nibble at full scale, then the last
  // sample carried on by 60/64.
  const std::string Wave = Decode("probe.vag", 0);
  ASSERT_EQ(Wave.size(), 44u + 3 * 28 * 2);
  EXPECT_EQ(StringRef(Wave).substr(0, 4), "RIFF");
  EXPECT_EQ(support::endian::read32le(Wave.data() + 24), 22050u);
  std::vector<int16_t> Samples;
  for (size_t At = 44; At < Wave.size(); At += 2)
    Samples.push_back(int16_t(support::endian::read16le(Wave.data() + At)));
  for (unsigned K = 0; K < 28; ++K) {
    EXPECT_EQ(Samples[K], 0);
    EXPECT_EQ(Samples[28 + K], int16_t(((K + 1) % 16) << 12)) << K;
  }
  int Last = Samples[55];
  for (unsigned K = 0; K < 28; ++K) {
    Last = (Last * 60) >> 6;
    EXPECT_EQ(Samples[56 + K], Last) << K;
  }
  // Without the end flag, the block of flags 7 ends it as well.
  EXPECT_EQ(Decode("marked.vag", 0), Wave);
  // A filter past the SPU's five predicts nothing.
  const std::string Unpredicted = Decode("unpredicted.vag", 0);
  ASSERT_EQ(Unpredicted.size(), Wave.size());
  for (size_t At = 44 + 56 * 2; At < Unpredicted.size(); At += 2)
    EXPECT_EQ(support::endian::read16le(Unpredicted.data() + At), 0u);
  // Both kinds within another file, by their index in the media table.
  std::string Archive(0x100, 'x');
  Archive += timPicture(0);
  Archive.resize(0x400, '\0');
  Archive += vagSound();
  Archive += "tail";
  write("archive.bin", Archive);
  const auto Report = query("archive.bin", json::Object{{"table", "media"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  std::vector<std::pair<std::string, std::string>> Media;
  for (const auto &R : *Report.getArray("rows"))
    Media.push_back({R.getAsObject()->getString("name").value_or("").str(),
                     R.getAsObject()->getString("value").value_or("").str()});
  EXPECT_EQ(Media, (std::vector<std::pair<std::string, std::string>>{
                       {"0x100", "TIM"}, {"0x400", "VAG"}}));
  EXPECT_EQ(Decode("archive.bin", 1, json::Object{{"table", "media"}}), Wave);
  // On a disc image of 2048-byte sectors the media table is the media's, not
  // the files table; a raw image's framing lies between its sectors' data.
  auto Cooked = playStationImage();
  const std::string Picture = timPicture(2);
  std::copy(Picture.begin(), Picture.end(), Cooked.begin() + 25 * kDiscSector);
  write("media.iso", toStringRef(Cooked));
  write("media.bin", toStringRef(rawImage(Cooked)));
  const auto OnDisc = query("media.iso", json::Object{{"table", "media"}});
  ASSERT_EQ(OnDisc.getString("status"), "ok");
  ASSERT_EQ(OnDisc.getArray("rows")->size(), 1u);
  EXPECT_EQ(row(OnDisc).getString("name"), "0xc800");
  EXPECT_EQ(Decode("media.iso", 0, json::Object{{"table", "media"}}),
            Decode("direct.tim", 0));
  EXPECT_EQ(code(query("media.bin", json::Object{{"table", "media"}})),
            "unsupported_input");
  EXPECT_EQ(code(query("media.bin", json::Object{{"action", "extract"},
                                                 {"table", "media"},
                                                 {"member", 0},
                                                 {"output", path("m.out")}})),
            "invalid_selection");
}

// The body of a Form 2 sector of CD-ROM XA audio: its subheader twice and
// eighteen sound groups whose unit headers are \p Headers (range 0, filter
// 0 unless given) and whose nibbles follow \p Nibble.
std::string xaBody(uint8_t File, uint8_t Channel, uint8_t Submode,
                   uint8_t Coding,
                   function_ref<uint8_t(unsigned, unsigned, unsigned)> Nibble,
                   function_ref<uint8_t(unsigned, unsigned)> Header) {
  std::string B;
  for (unsigned Copy = 0; Copy < 2; ++Copy)
    B += {char(File), char(Channel), char(Submode), char(Coding)};
  for (unsigned G = 0; G < 18; ++G) {
    std::string Group(128, '\0');
    for (unsigned U = 0; U < 8; ++U)
      Group[4 + U] = char(Header(G, U));
    for (unsigned K = 0; K < 28; ++K)
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Group[16 + 4 * K + Byte] =
            char(Nibble(G, 2 * Byte, K) | Nibble(G, 2 * Byte + 1, K) << 4);
    B += Group;
  }
  B.resize(2336, '\0');
  return B;
}

TEST_F(ObjectInspector, XAAudioChannelsDecode) {
  // Unit u of a group holds the nibbles (k + u/2 + u%2) % 8 of sample k;
  // the second group's unit 0 is silent under filter 1, carrying the left
  // channel's last sample on.
  const auto Nibble = [](unsigned G, unsigned U, unsigned K) -> uint8_t {
    return G == 1 && U == 0 ? 0 : (K + U / 2 + U % 2) % 8;
  };
  const auto Header = [](unsigned G, unsigned U) -> uint8_t {
    return G == 1 && U == 0 ? 0x10 : 0x00;
  };
  const auto Plain = [](unsigned, unsigned) -> uint8_t { return 0; };
  std::string Stream = xaBody(1, 0, 0x64, 0x01, Nibble, Header);
  Stream += xaBody(1, 1, 0x64, 0x04, Nibble, Plain);
  Stream += xaBody(1, 0, 0x62, 0x00, Nibble, Plain); // video, no audio
  Stream += xaBody(1, 2, 0x64, 0x11, Nibble, Plain); // 8-bit
  write("movie.xa", Stream);
  const auto Report = query("movie.xa", json::Object{{"table", "channels"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  EXPECT_EQ(Report.getObject("summary")->getString("format"), "xa-audio");
  std::vector<std::pair<std::string, std::string>> Rows;
  for (const auto &R : *Report.getArray("rows"))
    Rows.push_back(
        {R.getAsObject()->getString("name").value_or("").str(),
         R.getAsObject()->getString("description").value_or("").str()});
  EXPECT_EQ(
      Rows,
      (std::vector<std::pair<std::string, std::string>>{
          {"file 1, channel 0", "1 sectors, stereo, 37800 Hz, 4-bit ADPCM"},
          {"file 1, channel 1", "1 sectors, mono, 18900 Hz, 4-bit ADPCM"},
          {"file 1, channel 2", "1 sectors, stereo, 37800 Hz, 8-bit ADPCM"}}));
  const auto Samples = [&](StringRef Name, int Channel, unsigned &Channels,
                           uint32_t &Rate) {
    const std::string Output = path((Name + ".wav").str());
    const auto Done = query(Name, json::Object{{"action", "extract"},
                                               {"member", Channel},
                                               {"output", Output}});
    EXPECT_EQ(Done.getString("status"), "ok");
    std::vector<int16_t> Out;
    auto Written = MemoryBuffer::getFile(Output);
    if (!Written)
      return Out;
    const StringRef W = (*Written)->getBuffer();
    Channels = support::endian::read16le(W.data() + 22);
    Rate = support::endian::read32le(W.data() + 24);
    for (size_t At = 44; At + 2 <= W.size(); At += 2)
      Out.push_back(int16_t(support::endian::read16le(W.data() + At)));
    sys::fs::remove(Output);
    return Out;
  };
  unsigned Channels = 0;
  uint32_t Rate = 0;
  // Stereo: units 0, 2, 4 and 6 are the left channel, 1, 3, 5, 7 the right.
  auto Stereo = Samples("movie.xa", 0, Channels, Rate);
  EXPECT_EQ(Channels, 2u);
  EXPECT_EQ(Rate, 37800u);
  ASSERT_EQ(Stereo.size(), 18u * 8 * 28);
  for (unsigned Pair = 0; Pair < 4; ++Pair)
    for (unsigned K = 0; K < 28; ++K) {
      const size_t Frame = Pair * 28 + K;
      EXPECT_EQ(Stereo[2 * Frame], int16_t(Nibble(0, 2 * Pair, K) << 12));
      EXPECT_EQ(Stereo[2 * Frame + 1],
                int16_t(Nibble(0, 2 * Pair + 1, K) << 12));
    }
  int Old = Stereo[2 * 111];
  for (unsigned K = 0; K < 28; ++K) {
    Old = (Old * 60) >> 6;
    EXPECT_EQ(Stereo[2 * (112 + K)], Old) << K;
  }
  auto Mono = Samples("movie.xa", 1, Channels, Rate);
  EXPECT_EQ(Channels, 1u);
  EXPECT_EQ(Rate, 18900u);
  ASSERT_EQ(Mono.size(), 18u * 8 * 28);
  for (unsigned U = 0; U < 8; ++U)
    for (unsigned K = 0; K < 28; ++K)
      EXPECT_EQ(Mono[U * 28 + K], int16_t(Nibble(0, U, K) << 12));
  EXPECT_EQ(code(query("movie.xa", json::Object{{"action", "extract"},
                                                {"member", 2},
                                                {"output", path("8.wav")}})),
            "invalid_selection");
  // A raw disc's stream, kept as its sector bodies, reads the same.
  auto Raw = rawImage(playStationImage());
  const std::string Body = xaBody(1, 1, 0x64, 0x04, Nibble, Plain);
  std::copy(Body.begin(), Body.end(), Raw.begin() + 23 * 2352 + 16);
  write("movie.bin", toStringRef(Raw));
  ASSERT_EQ(query("movie.bin", json::Object{{"action", "extract"},
                                            {"member", "/MOVIES/INTRO.STR"},
                                            {"output", path("intro2.xa")}})
                .getString("status"),
            "ok");
  EXPECT_EQ(Samples("intro2.xa", 0, Channels, Rate), Mono);
}

TEST_F(ObjectInspector, AnImage4ContainerGivesItsPayloadAndManifest) {
  using namespace ::neverd::test::img4fx;
  const Bytes Boot(100, 0x5A);
  write("ibot.img4",
        toStringRef(img4File(
            im4p("ibot", complzss(Boot),
                 {context(0, sequence({ia5("PAYP"),
                                       set({property("mmap", integer(7))})}))}),
            "ibot")));
  const Bytes Keybags = sequence({sequence(
      {integer(1), octets(Bytes(16, 0x11)), octets(Bytes(32, 0x22))})});
  write("sepi.im4p",
        toStringRef(im4p("sepi", Bytes(48, 0x33), {octets(Keybags)})));
  using Row = std::pair<std::string, std::string>;
  const auto Rows = [&](StringRef Name, StringRef Table) {
    std::vector<Row> Out;
    const auto Report = query(Name, json::Object{{"table", Table}});
    EXPECT_EQ(Report.getString("status"), "ok") << Name.str();
    if (const auto *Found = Report.getArray("rows"))
      for (const auto &R : *Found)
        Out.push_back({R.getAsObject()->getString("name").value_or("").str(),
                       R.getAsObject()->getString("value").value_or("").str()});
    return Out;
  };
  EXPECT_EQ(Rows("ibot.img4", "payload"),
            (std::vector<Row>{{"type", "ibot"},
                              {"description", "NeverD test payload"},
                              {"payload", "0x1f1"},
                              {"decoded size", "0x64"},
                              {"PAYP/mmap", "0x7"}}));
  EXPECT_EQ(Rows("ibot.img4", "manifest"),
            (std::vector<Row>{{"version", "0x0"},
                              {"MANP/CHIP", "0x8103"},
                              {"MANP/BNCH", "01020304"},
                              {"ibot/DGST", "090807"}}));
  EXPECT_EQ(Rows("ibot.img4", "restore"),
            (std::vector<Row>{{"IM4R/BNCN", "0102030405060708"}}));
  EXPECT_EQ(Rows("sepi.im4p", "keybags"),
            (std::vector<Row>{{"production", std::string(32, '1') + ":" +
                                                 std::string(64, '2')}}));
  // The payload decoded, or as the file keeps it; an encrypted one only so.
  const auto Extract = [&](StringRef Name, json::Value Member) {
    const auto Done = query(Name, json::Object{{"action", "extract"},
                                               {"member", std::move(Member)},
                                               {"output", path("p.out")}});
    std::string Bytes;
    if (Done.getString("status") == "ok")
      if (auto File = MemoryBuffer::getFile(path("p.out")))
        Bytes = (*File)->getBuffer().str();
    sys::fs::remove(path("p.out"));
    return std::make_pair(Done.getString("status").value_or("").str(), Bytes);
  };
  EXPECT_EQ(Extract("ibot.img4", "payload"),
            std::make_pair(std::string("ok"), std::string(100, 0x5A)));
  EXPECT_EQ(Extract("sepi.im4p", "stored"),
            std::make_pair(std::string("ok"), std::string(48, 0x33)));
  EXPECT_EQ(code(query("sepi.im4p", json::Object{{"action", "extract"},
                                                 {"member", "payload"},
                                                 {"output", path("p.out")}})),
            "invalid_selection");
}


namespace {

std::string utf16leString(StringRef S) {
  std::string Out;
  Out.reserve((S.size() + 1) * 2);
  for (char C : S) {
    Out.push_back(C);
    Out.push_back('\0');
  }
  Out.push_back('\0');
  Out.push_back('\0');
  return Out;
}

/// Build a synthetic 64-bit PE with a .text section (VA ImageBase+0x1000,
/// file offset 0x200, size 0x400) and a .rdata section (VA ImageBase+0x2000,
/// file offset 0x600, size 0x400).
std::string makeUnrealIdentityPE(StringRef TextBytes, StringRef RdataBytes) {
  auto Bytes = web::test::nativePE();
  // nativePE() has 1 section (.text at 0x200, VA 0x1000, raw size 0x200).
  // Extend it to 2 sections: .text (raw 0x200..0x600, VA 0x1000) and
  // .rdata (raw 0x600..0xA00, VA 0x2000).
  Bytes.resize(0xA00, '\0');
  // NumberOfSections at PE header + 6 (PE offset is 0x80 -> COFF header at 0x84)
  web::test::nativePut(Bytes, 0x84 + 2, 2, 2);
  // SizeOfImage at OptionalHeader (0x98) + 56
  web::test::nativePut(Bytes, 0x98 + 56, 0x3000, 4);
  // First section (.text) header at 0x188:
  // VirtualSize (+8) = 0x400, VirtualAddress (+12) = 0x1000,
  // SizeOfRawData (+16) = 0x400, PointerToRawData (+20) = 0x200,
  // Characteristics (+36) = 0x60000020 (CODE | EXECUTE | READ)
  web::test::nativePut(Bytes, 0x188 + 8, 0x400, 4);
  web::test::nativePut(Bytes, 0x188 + 12, 0x1000, 4);
  web::test::nativePut(Bytes, 0x188 + 16, 0x400, 4);
  web::test::nativePut(Bytes, 0x188 + 20, 0x200, 4);
  web::test::nativePut(Bytes, 0x188 + 36, 0x60000020u, 4);
  // Second section (.rdata) header at 0x1B0:
  Bytes.replace(0x1B0, 6, ".rdata");
  web::test::nativePut(Bytes, 0x1B0 + 8, 0x400, 4);
  web::test::nativePut(Bytes, 0x1B0 + 12, 0x2000, 4);
  web::test::nativePut(Bytes, 0x1B0 + 16, 0x400, 4);
  web::test::nativePut(Bytes, 0x1B0 + 20, 0x600, 4);
  web::test::nativePut(Bytes, 0x1B0 + 36, 0x40000040u, 4);

  if (!TextBytes.empty())
    Bytes.replace(0x200, std::min<size_t>(TextBytes.size(), 0x400),
                  TextBytes.data(), std::min<size_t>(TextBytes.size(), 0x400));
  if (!RdataBytes.empty())
    Bytes.replace(0x600, std::min<size_t>(RdataBytes.size(), 0x400),
                  RdataBytes.data(),
                  std::min<size_t>(RdataBytes.size(), 0x400));
  return Bytes;
}

/// Build a synthetic 64-bit little-endian ELF with .text (VA 0x401000,
/// offset 0x200, size 0x400) and .rodata (VA 0x402000, offset 0x600, size 0x400).
std::string makeUnrealIdentityELF(uint16_t Machine, StringRef TextBytes,
                                  StringRef RodataBytes) {
  std::string Bytes(0xC00, '\0');
  Bytes.replace(0, 7, "\177ELF\2\1\1", 7);
  web::test::nativePut(Bytes, 16, 2, 2);       // ET_EXEC
  web::test::nativePut(Bytes, 18, Machine, 2); // EM_X86_64 (62) or EM_AARCH64 (183)
  web::test::nativePut(Bytes, 20, 1, 4);       // EV_CURRENT
  web::test::nativePut(Bytes, 24, 0x401000, 8);
  web::test::nativePut(Bytes, 40, 0xA40, 8);   // e_shoff
  web::test::nativePut(Bytes, 52, 64, 2);      // e_ehsize
  web::test::nativePut(Bytes, 58, 64, 2);      // e_shentsize
  web::test::nativePut(Bytes, 60, 4, 2);       // e_shnum
  web::test::nativePut(Bytes, 62, 3, 2);       // e_shstrndx

  if (!TextBytes.empty())
    Bytes.replace(0x200, std::min<size_t>(TextBytes.size(), 0x400),
                  TextBytes.data(), std::min<size_t>(TextBytes.size(), 0x400));
  if (!RodataBytes.empty())
    Bytes.replace(0x600, std::min<size_t>(RodataBytes.size(), 0x400),
                  RodataBytes.data(),
                  std::min<size_t>(RodataBytes.size(), 0x400));

  const std::string ShNames("\0.text\0.rodata\0.shstrtab\0", 25);
  Bytes.replace(0xA00, ShNames.size(), ShNames);

  const auto PutShdr = [&](size_t Idx, uint32_t NameOff, uint32_t Type,
                           uint64_t Flags, uint64_t Addr, uint64_t Off,
                           uint64_t Size) {
    const size_t Base = 0xA40 + Idx * 64;
    web::test::nativePut(Bytes, Base + 0, NameOff, 4);
    web::test::nativePut(Bytes, Base + 4, Type, 4);
    web::test::nativePut(Bytes, Base + 8, Flags, 8);
    web::test::nativePut(Bytes, Base + 16, Addr, 8);
    web::test::nativePut(Bytes, Base + 24, Off, 8);
    web::test::nativePut(Bytes, Base + 32, Size, 8);
    web::test::nativePut(Bytes, Base + 48, 16, 8);
  };
  PutShdr(1, 1, 1 /*SHT_PROGBITS*/, 6 /*ALLOC|EXECINSTR*/, 0x401000, 0x200, 0x400);
  PutShdr(2, 7, 1 /*SHT_PROGBITS*/, 2 /*ALLOC*/, 0x402000, 0x600, 0x400);
  PutShdr(3, 15, 3 /*SHT_STRTAB*/, 0, 0, 0xA00, ShNames.size());
  return Bytes;
}

/// Build a synthetic 64-bit Mach-O with a __TEXT segment containing __cstring
/// at file offset 0x200, VM 0x100000200.
std::string makeUnrealIdentityMachO(StringRef CStringBytes) {
  std::string Bytes(0x600, '\0');
  // mach_header_64 (32 bytes)
  web::test::nativePut(Bytes, 0, 0xFEEDFACFu, 4);
  web::test::nativePut(Bytes, 4, 0x0100000Cu, 4); // CPU_TYPE_ARM64
  web::test::nativePut(Bytes, 8, 0, 4);
  web::test::nativePut(Bytes, 12, 2, 4); // MH_EXECUTE
  web::test::nativePut(Bytes, 16, 1, 4); // ncmds
  web::test::nativePut(Bytes, 20, 72 + 80, 4); // sizeofcmds
  // LC_SEGMENT_64 (72 bytes) + 1 section_64 (80 bytes) at offset 32
  web::test::nativePut(Bytes, 32 + 0, 0x19u, 4); // LC_SEGMENT_64
  web::test::nativePut(Bytes, 32 + 4, 72 + 80, 4);
  Bytes.replace(32 + 8, 6, "__TEXT");
  web::test::nativePut(Bytes, 32 + 24, 0x100000000ULL, 8); // vmaddr
  web::test::nativePut(Bytes, 32 + 32, 0x1000, 8);         // vmsize
  web::test::nativePut(Bytes, 32 + 40, 0, 8);              // fileoff
  web::test::nativePut(Bytes, 32 + 48, 0x600, 8);          // filesize
  web::test::nativePut(Bytes, 32 + 56, 5, 4);              // maxprot
  web::test::nativePut(Bytes, 32 + 60, 5, 4);              // initprot
  web::test::nativePut(Bytes, 32 + 64, 1, 4);              // nsects
  // section_64 at offset 104
  Bytes.replace(104 + 0, 9, "__cstring");
  Bytes.replace(104 + 16, 6, "__TEXT");
  web::test::nativePut(Bytes, 104 + 32, 0x100000200ULL, 8); // addr
  web::test::nativePut(Bytes, 104 + 40, 0x400, 8);          // size
  web::test::nativePut(Bytes, 104 + 48, 0x200, 4);          // offset
  web::test::nativePut(Bytes, 104 + 64, 2, 4);              // S_CSTRING_LITERALS
  if (!CStringBytes.empty())
    Bytes.replace(0x200, std::min<size_t>(CStringBytes.size(), 0x400),
                  CStringBytes.data(),
                  std::min<size_t>(CStringBytes.size(), 0x400));
  return Bytes;
}

/// Encode x86-64 lea rax, [rip+disp32]; ret (8 bytes) padded with 0xCC to 16 bytes.
std::string encodeX64LeaRet(uint64_t InsnVA, uint64_t TargetVA) {
  std::string Out(16, static_cast<char>(0xCC));
  Out[0] = static_cast<char>(0x48);
  Out[1] = static_cast<char>(0x8D);
  Out[2] = static_cast<char>(0x05);
  const int32_t Disp = static_cast<int32_t>(TargetVA - (InsnVA + 7));
  web::test::nativePut(Out, 3, static_cast<uint32_t>(Disp), 4);
  Out[7] = static_cast<char>(0xC3);
  return Out;
}

/// Encode AArch64 adrp x0, page; add x0, x0, #off12; ret; nop (16 bytes).
std::string encodeARM64AdrpAddRet(uint64_t InsnVA, uint64_t TargetVA) {
  std::string Out(16, '\0');
  const int64_t PageDelta =
      static_cast<int64_t>((TargetVA & ~0xFFFULL) - (InsnVA & ~0xFFFULL)) >> 12;
  const uint32_t ImmLo = static_cast<uint32_t>(PageDelta & 0x3);
  const uint32_t ImmHi = static_cast<uint32_t>((PageDelta >> 2) & 0x7FFFF);
  const uint32_t Adrp = 0x90000000u | (ImmLo << 29) | (ImmHi << 5);
  const uint32_t Add = 0x91000000u | (static_cast<uint32_t>(TargetVA & 0xFFF) << 10);
  const uint32_t Ret = 0xD65F03C0u;
  const uint32_t Nop = 0xD503201Fu;
  web::test::nativePut(Out, 0, Adrp, 4);
  web::test::nativePut(Out, 4, Add, 4);
  web::test::nativePut(Out, 8, Ret, 4);
  web::test::nativePut(Out, 12, Nop, 4);
  return Out;
}

} // namespace

TEST_F(ObjectInspector, UnrealBuildIdentityDetectsPEFullVersionExactAndDeclared) {
  // 1. Official release match -> Exact
  write("ue561.exe",
        makeUnrealIdentityPE({}, utf16leString("5.6.1-44394996+++UE5+Release-5.6")));
  {
    const auto Report = query("ue561.exe", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("engine"), "unreal");
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getInteger("major"), 5);
    EXPECT_EQ(Id->getInteger("minor"), 6);
    EXPECT_EQ(Id->getInteger("patch"), 1);
    EXPECT_EQ(Id->getInteger("changelist"), 44394996);
    EXPECT_EQ(Id->getString("branch"), "++UE5+Release-5.6");
    EXPECT_EQ(Id->getString("official_release"), "5.6.1-release");
    const auto *Ev = Id->getArray("evidence");
    ASSERT_NE(Ev, nullptr);
    ASSERT_EQ(Ev->size(), 1u);
    EXPECT_EQ(Ev->front().getAsObject()->getString("kind"), "full_version_utf16");
  }

  // 2. ASCII custom changelist (not in official table, no manifest) -> DeclaredOnly
  write("ue_custom.exe",
        makeUnrealIdentityPE({}, "5.6.1-99999999+++UE5+Release-5.6\0"));
  {
    const auto Report = query("ue_custom.exe", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getInteger("changelist"), 99999999);
    EXPECT_FALSE(Id->getString("official_release"));
  }
}

TEST_F(ObjectInspector, UnrealBuildIdentityDetectsPEEngineVersionStringsTriplet) {
  std::string Rdata(0x200, '\0');
  const std::string Branch = utf16leString("++UE5+Release-5.4");
  const std::string Date = utf16leString("Oct 10 2024");
  const std::string BuildVer = utf16leString("5.4.4-35576357+++UE5+Release-5.4");
  Rdata.replace(0x00, Branch.size(), Branch);
  Rdata.replace(0x60, Date.size(), Date);
  Rdata.replace(0xA0, BuildVer.size(), BuildVer);

  const uint64_t ImageBase = 0x140000000ULL;
  const uint64_t TextVA = ImageBase + 0x1000;
  const uint64_t RdataVA = ImageBase + 0x2000;
  std::string Text;
  Text += encodeX64LeaRet(TextVA + 0x00, RdataVA + 0x00);
  Text += encodeX64LeaRet(TextVA + 0x10, RdataVA + 0x60);
  Text += encodeX64LeaRet(TextVA + 0x20, RdataVA + 0xA0);

  write("ue_triplet.exe", makeUnrealIdentityPE(Text, Rdata));
  const auto Report = query("ue_triplet.exe", json::Object{{"table", "headers"}});
  ASSERT_EQ(Report.getString("status"), "ok");
  const auto *Id =
      Report.getObject("summary")->getObject("engine_build_identity");
  ASSERT_NE(Id, nullptr);
  EXPECT_EQ(Id->getString("state"), "exact");
  EXPECT_EQ(Id->getString("version"), "5.4.4");
  EXPECT_EQ(Id->getInteger("changelist"), 35576357);
  EXPECT_EQ(Id->getString("official_release"), "5.4.4-release");
  bool SawTriplet = false;
  for (const auto &Item : *Id->getArray("evidence")) {
    if (Item.getAsObject()->getString("kind") == "engine_version_strings_x64") {
      SawTriplet = true;
      EXPECT_EQ(Item.getAsObject()->getString("build_date"), "Oct 10 2024");
    }
  }
  EXPECT_TRUE(SawTriplet);
}

TEST_F(ObjectInspector, UnrealBuildIdentityDetectsFEngineVersionStoreAndGuards40) {
  // mov dword ptr [rdi+0x20], 0x00060005  (C7 47 20 05 00 06 00)
  // mov word  ptr [rdi+0x24], 0x0001      (66 C7 47 24 01 00)
  // mov dword ptr [rdi+0x28], 44394996    (C7 47 28 F4 67 A5 02)
  const uint8_t Store561[] = {
      0xC7, 0x47, 0x20, 0x05, 0x00, 0x06, 0x00,
      0x66, 0xC7, 0x47, 0x24, 0x01, 0x00,
      0xC7, 0x47, 0x28, 0xF4, 0x69, 0xA5, 0x02,
      0xC3};
  write("ue_store.exe",
        makeUnrealIdentityPE(
            StringRef(reinterpret_cast<const char *>(Store561), sizeof(Store561)),
            {}));
  {
    const auto Report = query("ue_store.exe", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getInteger("changelist"), 44394996);
    EXPECT_EQ(Id->getString("official_release"), "5.6.1-release");
  }

  // 4.0 false-positive guard: register-sourced patch & CL must NOT fire for 4.0.
  const uint8_t Store40NoImm[] = {
      0xC7, 0x47, 0x20, 0x04, 0x00, 0x00, 0x00,
      0x66, 0x89, 0x47, 0x24,
      0x89, 0x4F, 0x28,
      0xC3};
  write("ue_store40_fp.exe",
        makeUnrealIdentityPE(
            StringRef(reinterpret_cast<const char *>(Store40NoImm),
                      sizeof(Store40NoImm)),
            {}));
  {
    const auto Report =
        query("ue_store40_fp.exe", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }
}

TEST_F(ObjectInspector, UnrealBuildIdentityBranchOnlyConflictAndUnknown) {
  // Branch string only -> DeclaredOnly
  write("ue_branch.exe",
        makeUnrealIdentityPE({}, utf16leString("++UE4+Release-4.27")));
  {
    const auto Report = query("ue_branch.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getString("version"), "4.27");
    EXPECT_EQ(Id->getString("branch"), "++UE4+Release-4.27");
  }

  // Conflicting binary evidence -> Conflict
  std::string ConflictRdata =
      utf16leString("5.6.1-44394996+++UE5+Release-5.6") +
      utf16leString("++UE5+Release-5.4");
  write("ue_conflict.exe", makeUnrealIdentityPE({}, ConflictRdata));
  {
    const auto Report =
        query("ue_conflict.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "conflict");
    EXPECT_FALSE(Id->getString("version"));
    ASSERT_NE(Id->getArray("conflicts"), nullptr);
    EXPECT_FALSE(Id->getArray("conflicts")->empty());
  }

  // No evidence at all -> Unknown
  write("plain.exe", makeUnrealIdentityPE({}, {}));
  {
    const auto Report = query("plain.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }
}

TEST_F(ObjectInspector, UnrealBuildIdentityCrossChecksAdjacentBuildManifest) {
  // 1. Consistent custom binary + adjacent Build.version -> Exact (with BuildId separate)
  write("custom_game.exe",
        makeUnrealIdentityPE({}, "5.6.1-88888888+++UE5+Release-5.6\0"));
  write("Build.version",
        R"({"MajorVersion":5,"MinorVersion":6,"PatchVersion":1,"Changelist":88888888,"BranchName":"++UE5+Release-5.6","BuildId":"mod-compat-uuid-1"})");
  {
    const auto Report =
        query("custom_game.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getInteger("changelist"), 88888888);
    EXPECT_EQ(Id->getString("declared_build_id"), "mod-compat-uuid-1");
  }

  // 2. Mismatched manifest vs binary -> Conflict
  write("Build.version",
        R"({"MajorVersion":5,"MinorVersion":4,"PatchVersion":4,"Changelist":35576357,"BranchName":"++UE5+Release-5.4"})");
  {
    const auto Report =
        query("custom_game.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "conflict");
  }

  // 3. Manifest alone next to plain binary -> DeclaredOnly
  write("plain_with_manifest.exe", makeUnrealIdentityPE({}, {}));
  {
    const auto Report =
        query("plain_with_manifest.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getString("version"), "5.4.4");
  }

  // 4. Corrupted manifest next to plain binary -> Unknown + diagnostic
  write("Build.version", "{not valid json");
  {
    const auto Report =
        query("plain_with_manifest.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
    EXPECT_TRUE(Id->getString("manifest_error").has_value());
  }

  // 5. BuildId-only manifest must NEVER turn BuildId into a version -> Unknown
  write("Build.version", R"({"BuildId":"only-a-module-build-id"})");
  {
    const auto Report =
        query("plain_with_manifest.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
    EXPECT_FALSE(Id->getString("version"));
  }
}

TEST_F(ObjectInspector, UnrealBuildIdentityDetectsELFAndMachOFixtures) {
  // 1. ELF x86-64 full version string -> Exact
  write("ue427.elf",
        makeUnrealIdentityELF(62, {}, "4.27.2-18319896+++UE4+Release-4.27\0"));
  {
    const auto Report = query("ue427.elf", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "4.27.2");
    EXPECT_EQ(Id->getInteger("changelist"), 18319896);
    EXPECT_EQ(Id->getString("official_release"), "4.27.2-release");
  }

  // 2. ELF AArch64 EngineVersionStrings adrp+add+ret triplet -> Exact
  {
    std::string Rodata(0x200, '\0');
    const std::string Branch = "++UE5+Release-5.6";
    const std::string Date = "Jul 15 2025";
    const std::string Ver = "5.6.1-44394996+++UE5+Release-5.6";
    Rodata.replace(0x00, Branch.size(), Branch);
    Rodata.replace(0x40, Date.size(), Date);
    Rodata.replace(0x80, Ver.size(), Ver);
    std::string Text;
    Text += encodeARM64AdrpAddRet(0x401000, 0x402000);
    Text += encodeARM64AdrpAddRet(0x401010, 0x402040);
    Text += encodeARM64AdrpAddRet(0x401020, 0x402080);
    write("ue_arm64.elf", makeUnrealIdentityELF(183, Text, Rodata));
    const auto Report =
        query("ue_arm64.elf", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getString("official_release"), "5.6.1-release");
    bool SawArm64 = false;
    for (const auto &Item : *Id->getArray("evidence"))
      if (Item.getAsObject()->getString("kind") == "engine_version_strings_arm64")
        SawArm64 = true;
    EXPECT_TRUE(SawArm64);
  }

  // 3. Plain ELF -> Unknown
  write("plain.elf", makeUnrealIdentityELF(62, {}, {}));
  {
    const auto Report = query("plain.elf", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }

  // 4. Mach-O full version string -> Exact, plain Mach-O -> Unknown
  write("ue554.macho",
        makeUnrealIdentityMachO("5.5.4-40574608+++UE5+Release-5.5\0"));
  {
    const auto Report = query("ue554.macho", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.5.4");
    EXPECT_EQ(Id->getString("official_release"), "5.5.4-release");
  }
  write("plain.macho", makeUnrealIdentityMachO({}));
  {
    const auto Report = query("plain.macho", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }
}

/// Build a synthetic 32-bit PE32 with .text (RVA 0x1000, file 0x200) and
/// .rdata (RVA 0x2000, file 0x600), ImageBase = 0x00400000.
std::string makeUnrealIdentityPE32(StringRef TextBytes, StringRef RdataBytes) {
  std::string Bytes(0xA00, '\0');
  Bytes[0] = 'M';
  Bytes[1] = 'Z';
  web::test::nativePut(Bytes, 0x3C, 0x80, 4);
  Bytes.replace(0x80, 4, "PE\0\0", 4);
  const size_t Coff = 0x84;
  web::test::nativePut(Bytes, Coff + 0, 0x014Cu, 2); // IMAGE_FILE_MACHINE_I386
  web::test::nativePut(Bytes, Coff + 2, 2, 2);       // NumberOfSections
  web::test::nativePut(Bytes, Coff + 16, 0xE0, 2);   // SizeOfOptionalHeader (PE32)
  web::test::nativePut(Bytes, Coff + 18, 0x0102, 2); // EXECUTABLE_IMAGE | 32BIT
  const size_t Opt = Coff + 20;
  web::test::nativePut(Bytes, Opt + 0, 0x10Bu, 2);       // PE32 magic
  web::test::nativePut(Bytes, Opt + 16, 0x1000, 4);      // AddressOfEntryPoint
  web::test::nativePut(Bytes, Opt + 28, 0x00400000u, 4); // ImageBase
  web::test::nativePut(Bytes, Opt + 32, 0x1000, 4);      // SectionAlignment
  web::test::nativePut(Bytes, Opt + 36, 0x200, 4);       // FileAlignment
  web::test::nativePut(Bytes, Opt + 56, 0x3000, 4);      // SizeOfImage
  web::test::nativePut(Bytes, Opt + 60, 0x200, 4);       // SizeOfHeaders
  web::test::nativePut(Bytes, Opt + 92, 16, 4);          // NumberOfRvaAndSizes
  const size_t Sec0 = Opt + 0xE0;
  Bytes.replace(Sec0, 5, ".text");
  web::test::nativePut(Bytes, Sec0 + 8, 0x400, 4);
  web::test::nativePut(Bytes, Sec0 + 12, 0x1000, 4);
  web::test::nativePut(Bytes, Sec0 + 16, 0x400, 4);
  web::test::nativePut(Bytes, Sec0 + 20, 0x200, 4);
  web::test::nativePut(Bytes, Sec0 + 36, 0x60000020u, 4);
  const size_t Sec1 = Sec0 + 40;
  Bytes.replace(Sec1, 6, ".rdata");
  web::test::nativePut(Bytes, Sec1 + 8, 0x400, 4);
  web::test::nativePut(Bytes, Sec1 + 12, 0x2000, 4);
  web::test::nativePut(Bytes, Sec1 + 16, 0x400, 4);
  web::test::nativePut(Bytes, Sec1 + 20, 0x600, 4);
  web::test::nativePut(Bytes, Sec1 + 36, 0x40000040u, 4);
  if (!TextBytes.empty())
    Bytes.replace(0x200, std::min<size_t>(TextBytes.size(), 0x400),
                  TextBytes.data(), std::min<size_t>(TextBytes.size(), 0x400));
  if (!RdataBytes.empty())
    Bytes.replace(0x600, std::min<size_t>(RdataBytes.size(), 0x400),
                  RdataBytes.data(), std::min<size_t>(RdataBytes.size(), 0x400));
  return Bytes;
}

/// Build a synthetic 32-bit little-endian ELF (e.g. ARMv7 EM_ARM = 40).
std::string makeUnrealIdentityELF32(uint16_t Machine, StringRef TextBytes,
                                    StringRef RodataBytes) {
  std::string Bytes(0xC00, '\0');
  Bytes[0] = 0x7F;
  Bytes[1] = 'E';
  Bytes[2] = 'L';
  Bytes[3] = 'F';
  Bytes[4] = 1; // ELFCLASS32
  Bytes[5] = 1; // ELFDATA2LSB
  Bytes[6] = 1; // EV_CURRENT
  web::test::nativePut(Bytes, 16, 2, 2);       // ET_EXEC
  web::test::nativePut(Bytes, 18, Machine, 2); // e_machine
  web::test::nativePut(Bytes, 20, 1, 4);
  web::test::nativePut(Bytes, 24, 0x401000, 4);
  web::test::nativePut(Bytes, 32, 0xB00, 4); // e_shoff
  web::test::nativePut(Bytes, 40, 52, 2);    // e_ehsize
  web::test::nativePut(Bytes, 46, 40, 2);    // e_shentsize
  web::test::nativePut(Bytes, 48, 4, 2);     // e_shnum
  web::test::nativePut(Bytes, 50, 3, 2);     // e_shstrndx
  if (!TextBytes.empty())
    Bytes.replace(0x200, std::min<size_t>(TextBytes.size(), 0x400),
                  TextBytes.data(), std::min<size_t>(TextBytes.size(), 0x400));
  if (!RodataBytes.empty())
    Bytes.replace(0x600, std::min<size_t>(RodataBytes.size(), 0x400),
                  RodataBytes.data(), std::min<size_t>(RodataBytes.size(), 0x400));
  const std::string ShNames("\0.text\0.rodata\0.shstrtab\0", 25);
  Bytes.replace(0xA00, ShNames.size(), ShNames);
  auto PutShdr32 = [&](size_t Idx, uint32_t NameOff, uint32_t Type,
                       uint32_t Flags, uint32_t Addr, uint32_t Off,
                       uint32_t Size) {
    const size_t Base = 0xB00 + Idx * 40;
    web::test::nativePut(Bytes, Base + 0, NameOff, 4);
    web::test::nativePut(Bytes, Base + 4, Type, 4);
    web::test::nativePut(Bytes, Base + 8, Flags, 4);
    web::test::nativePut(Bytes, Base + 12, Addr, 4);
    web::test::nativePut(Bytes, Base + 16, Off, 4);
    web::test::nativePut(Bytes, Base + 20, Size, 4);
    web::test::nativePut(Bytes, Base + 32, 4, 4);
  };
  PutShdr32(1, 1, 1, 6, 0x401000, 0x200, 0x400);
  PutShdr32(2, 7, 1, 2, 0x402000, 0x600, 0x400);
  PutShdr32(3, 15, 3, 0, 0, 0xA00, ShNames.size());
  return Bytes;
}

/// Build a 2-slice Universal/Fat Mach-O wrapping two 64-bit Mach-O slices.
std::string makeFatMachO(uint32_t Cpu0, StringRef Slice0, uint32_t Cpu1,
                         StringRef Slice1) {
  std::string Bytes(0x3000, '\0');
  auto PutBE32 = [&](size_t Off, uint32_t V) {
    support::endian::write32be(Bytes.data() + Off, V);
  };
  PutBE32(0, 0xCAFEBABEu); // FAT_MAGIC
  PutBE32(4, 2);           // nfat_arch
  // Slice 0 at 0x1000
  PutBE32(8 + 0, Cpu0);
  PutBE32(8 + 4, 0);
  PutBE32(8 + 8, 0x1000);
  PutBE32(8 + 12, static_cast<uint32_t>(Slice0.size()));
  PutBE32(8 + 16, 12);
  // Slice 1 at 0x2000
  PutBE32(28 + 0, Cpu1);
  PutBE32(28 + 4, 0);
  PutBE32(28 + 8, 0x2000);
  PutBE32(28 + 12, static_cast<uint32_t>(Slice1.size()));
  PutBE32(28 + 16, 12);
  Bytes.replace(0x1000, Slice0.size(), Slice0.data(), Slice0.size());
  Bytes.replace(0x2000, Slice1.size(), Slice1.data(), Slice1.size());
  return Bytes;
}

TEST_F(ObjectInspector, UnrealBuildIdentityCoversAllArchsUE3AndFutureVersions) {
  // 1. x86-32 PE32: EngineVersionStringsTripletX86 + FEngineVersionStoreX86
  {
    std::string Rdata(0x200, '\0');
    const std::string Branch = "++depot+UE4-Releases+4.7";
    const std::string Date = "Apr 24 2015";
    const std::string Ver = "4.7.6-2513093+++depot+UE4-Releases+4.7";
    Rdata.replace(0x00, Branch.size(), Branch);
    Rdata.replace(0x40, Date.size(), Date);
    Rdata.replace(0x80, Ver.size(), Ver);
    std::string Text;
    auto MovEaxRet = [](uint32_t VA) {
      std::string S(8, static_cast<char>(0xCC));
      S[0] = static_cast<char>(0xB8);
      web::test::nativePut(S, 1, VA, 4);
      S[5] = static_cast<char>(0xC3);
      return S;
    };
    Text += MovEaxRet(0x00402000u);
    Text += MovEaxRet(0x00402040u);
    Text += MovEaxRet(0x00402080u);
    // Also add 32-bit FEngineVersionBase immediate store:
    // mov dword [ecx], (4 | (7<<16)); mov word [ecx+4], 6; mov dword [ecx+8], 2513093
    const uint8_t Store32[] = {
        0xC7, 0x01, 0x04, 0x00, 0x07, 0x00,       // mov dword [ecx], 0x00070004
        0x66, 0xC7, 0x41, 0x04, 0x06, 0x00,       // mov word [ecx+4], 6
        0xC7, 0x41, 0x08, 0xC5, 0x58, 0x26, 0x00, // mov dword [ecx+8], 2513093
    };
    Text.append(reinterpret_cast<const char *>(Store32), sizeof(Store32));
    write("ue47_x86.exe", makeUnrealIdentityPE32(Text, Rdata));
    const auto Report = query("ue47_x86.exe", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "4.7.6");
    EXPECT_EQ(Id->getInteger("changelist"), 2513093);
    EXPECT_EQ(Id->getString("official_release"), "4.7.6-release");
    bool SawTriplet = false, SawStore = false;
    for (const auto &Item : *Id->getArray("evidence")) {
      const auto K = Item.getAsObject()->getString("kind");
      if (K == "engine_version_strings_x86")
        SawTriplet = true;
      if (K == "fengine_version_store_x86")
        SawStore = true;
    }
    EXPECT_TRUE(SawTriplet);
    EXPECT_TRUE(SawStore);
  }

  // 2. ARM64 FEngineVersionBase immediate store (movz/movk + str/strh/str)
  {
    std::string Text;
    auto PushInsn = [&](uint32_t Insn) {
      char Buf[4];
      support::endian::write32le(Buf, Insn);
      Text.append(Buf, 4);
    };
    // Build 5.6.1 CL 44394996 (0x02A569F4) into [x0]
    PushInsn(0x528000A8u); // movz w8, #5
    PushInsn(0x72A000C8u); // movk w8, #6, lsl #16
    PushInsn(0xB9000008u); // str  w8, [x0, #0]
    PushInsn(0x52800029u); // movz w9, #1
    PushInsn(0x79000809u); // strh w9, [x0, #4]
    PushInsn(0x528D3E8Au); // movz w10, #0x69F4
    PushInsn(0x72A054AAu); // movk w10, #0x02A5, lsl #16
    PushInsn(0xB900080Au); // str  w10, [x0, #8]
    write("ue_arm64_store.elf", makeUnrealIdentityELF(183, Text, {}));
    const auto Report =
        query("ue_arm64_store.elf", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.6.1");
    EXPECT_EQ(Id->getInteger("changelist"), 44394996);
    EXPECT_EQ(Id->getString("official_release"), "5.6.1-release");
    bool SawArm64Store = false;
    for (const auto &Item : *Id->getArray("evidence"))
      if (Item.getAsObject()->getString("kind") == "fengine_version_store_arm64")
        SawArm64Store = true;
    EXPECT_TRUE(SawArm64Store);
  }

  // 3. ARMv7 32-bit ELF (EM_ARM = 40): full version + branch string
  {
    write("libUE4_armv7.so",
          makeUnrealIdentityELF32(
              40, {}, "4.27.2-18319896+++UE4+Release-4.27\0++UE4+Release-4.27\0"));
    const auto Report =
        query("libUE4_armv7.so", json::Object{{"table", "headers"}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "4.27.2");
    EXPECT_EQ(Id->getInteger("changelist"), 18319896);
  }

  // 4. Universal/Fat Mach-O: selecting slice still runs Unreal identity
  {
    std::string ArmSlice =
        makeUnrealIdentityMachO("5.9.0-61469031+++UE5+Release-5.9\0");
    std::string X64Slice =
        makeUnrealIdentityMachO("5.9.0-61469031+++UE5+Release-5.9\0");
    web::test::nativePut(X64Slice, 4, 0x01000007u, 4); // CPU_TYPE_X86_64
    write("ue59_universal.macho",
          makeFatMachO(0x01000007u, X64Slice, 0x0100000Cu, ArmSlice));
    const auto Report =
        query("ue59_universal.macho",
              json::Object{{"table", "headers"}, {"slice", 1}});
    ASSERT_EQ(Report.getString("status"), "ok");
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.9.0");
    EXPECT_EQ(Id->getInteger("changelist"), 61469031);
    EXPECT_EQ(Id->getString("official_release"), "5.9.0-release");
  }

  // 5. UE3 / UDK: exact match, declared_only, and table conflict
  {
    write("udk2015_exact.exe",
          makeUnrealIdentityPE32(
              {}, utf16leString("UDK-2015-02-CL-2424394 EngineVersion 12791")));
    const auto Report =
        query("udk2015_exact.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getInteger("major"), 3);
    EXPECT_EQ(Id->getInteger("engine_version"), 12791);
    EXPECT_EQ(Id->getInteger("changelist"), 2424394);
    EXPECT_EQ(Id->getString("official_release"), "UDK-2015-02");
  }
  {
    write("udk2015_label_only.exe",
          makeUnrealIdentityPE32({}, "UDK-2015-02\0"));
    const auto Report =
        query("udk2015_label_only.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getInteger("major"), 3);
    EXPECT_FALSE(Id->getString("official_release"));
  }
  {
    write("udk2015_conflict.exe",
          makeUnrealIdentityPE32({}, "UDK-2015-02-CL-9999999\0"));
    const auto Report =
        query("udk2015_conflict.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "conflict");
  }

  // 6. Future versions (5.10.0 and hypothetical 6.0.0) -> declared_only, never rejected!
  {
    write("ue510.exe",
          makeUnrealIdentityPE({}, "5.10.0-70000001+++UE5+Release-5.10\0"));
    const auto R510 = query("ue510.exe", json::Object{{"table", "headers"}});
    const auto *Id510 =
        R510.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id510, nullptr);
    EXPECT_EQ(Id510->getString("state"), "declared_only");
    EXPECT_EQ(Id510->getString("version"), "5.10.0");
    EXPECT_EQ(Id510->getInteger("changelist"), 70000001);
    EXPECT_EQ(Id510->getString("branch"), "++UE5+Release-5.10");

    write("ue60.exe",
          makeUnrealIdentityPE({}, "6.0.0-80000001+++UE6+Release-6.0\0"));
    const auto R60 = query("ue60.exe", json::Object{{"table", "headers"}});
    const auto *Id60 =
        R60.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id60, nullptr);
    EXPECT_EQ(Id60->getString("state"), "declared_only");
    EXPECT_EQ(Id60->getString("version"), "6.0.0");
    EXPECT_EQ(Id60->getInteger("major"), 6);
    EXPECT_EQ(Id60->getInteger("changelist"), 80000001);
    EXPECT_EQ(Id60->getString("branch"), "++UE6+Release-6.0");
  }
}

TEST_F(ObjectInspector, UnrealBuildIdentityRealWorldPatternsAndGuards) {
  // Helper to build a synthetic VS_FIXEDFILEINFO + UTF-16LE StringFileInfo block.
  auto makeVersionBlock = [](uint16_t Maj, uint16_t Min, uint16_t Pat,
                             StringRef ExtraU16) {
    std::string Buf(52, '\0');
    web::test::nativePut(Buf, 0, 0xFEEF04BDu, 4);
    web::test::nativePut(Buf, 8, (uint32_t(Maj) << 16) | Min, 4);
    web::test::nativePut(Buf, 12, uint32_t(Pat) << 16, 4);
    Buf += ExtraU16.str();
    return Buf;
  };

  // 1. PE VS_VERSION_INFO for UE5 licensee build (e.g. Conan 5.8.2)
  {
    std::string Rsrc = makeVersionBlock(
        5, 8, 2,
        utf16leString("ProductVersion") +
            utf16leString("++exilesenhanced+legacy_fls-CL-2203659"));
    write("pe_rsrc_ue582.exe", makeUnrealIdentityPE({}, Rsrc));
    const auto Report =
        query("pe_rsrc_ue582.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getString("version"), "5.8.2");
    EXPECT_EQ(Id->getInteger("changelist"), 2203659);
    EXPECT_EQ(Id->getString("branch"), "++exilesenhanced+legacy_fls");
  }

  // 2. PE VS_VERSION_INFO for UE3/UDK (1.0.10897.0 + UnrealEngine3 marker)
  {
    std::string Rsrc = makeVersionBlock(
        1, 0, 10897,
        utf16leString("UnrealEngine3_%d") + utf16leString("KFServer.exe"));
    write("pe_rsrc_ue3.exe", makeUnrealIdentityPE({}, Rsrc));
    const auto Report =
        query("pe_rsrc_ue3.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getInteger("major"), 3);
    EXPECT_EQ(Id->getInteger("engine_version"), 10897);
  }

  // 3. Non-Unreal PE VS_VERSION_INFO (5.1.1.0 without Unreal markers) -> Unknown
  {
    std::string Rsrc = makeVersionBlock(
        5, 1, 1,
        utf16leString("CompanyName") + utf16leString("Contoso Corp"));
    write("pe_rsrc_non_ue.exe", makeUnrealIdentityPE({}, Rsrc));
    const auto Report =
        query("pe_rsrc_non_ue.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }

  // 4. Early UE4 single-plus full version string (e.g. ARK 4.5.1-0+UE4)
  {
    write("ue451_early.exe",
          makeUnrealIdentityPE({}, utf16leString("4.5.1-0+UE4")));
    const auto Report =
        query("ue451_early.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "declared_only");
    EXPECT_EQ(Id->getString("version"), "4.5.1");
    EXPECT_EQ(Id->getString("branch"), "UE4");
  }

  // 5. Clang multi-byte NOP (66 2E 0F 1F 84 00 00 00 00 00) between accessors
  {
    std::string Rdata(0x200, '\0');
    const std::string Branch = "++UE5+Release-5.8";
    const std::string Date = "Sep 28 2026";
    const std::string Ver = "5.8.2-56702186+++UE5+Release-5.8";
    Rdata.replace(0x00, Branch.size(), Branch);
    Rdata.replace(0x40, Date.size(), Date);
    Rdata.replace(0x80, Ver.size(), Ver);
    const uint8_t ClangNop10[] = {0x66, 0x2E, 0x0F, 0x1F, 0x84,
                                  0x00, 0x00, 0x00, 0x00, 0x00};
    auto LeaRetWithClangNop = [&](uint64_t InsnVA, uint64_t TargetVA) {
      std::string S = encodeX64LeaRet(InsnVA, TargetVA).substr(0, 8);
      S.append(reinterpret_cast<const char *>(ClangNop10), sizeof(ClangNop10));
      return S; // 18 bytes
    };
    std::string Text;
    Text += LeaRetWithClangNop(0x401000, 0x402000);
    Text += LeaRetWithClangNop(0x401012, 0x402040);
    Text += LeaRetWithClangNop(0x401024, 0x402080);
    write("ue582_clang_nop.elf", makeUnrealIdentityELF(62, Text, Rdata));
    const auto Report =
        query("ue582_clang_nop.elf", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "exact");
    EXPECT_EQ(Id->getString("version"), "5.8.2");
    EXPECT_EQ(Id->getString("official_release"), "5.8.2-release");
  }

  // 6. Store false-positive guards: Minor==0 without CL and bogus >120M CL -> Unknown
  {
    const uint8_t BogusStores[] = {
        // 5.0.0 with register CL (no immediate CL) -> must be ignored
        0xC7, 0x01, 0x05, 0x00, 0x00, 0x00,
        0x66, 0xC7, 0x41, 0x04, 0x00, 0x00,
        0x89, 0x41, 0x08,
        // 5.1.0 with bogus CL 0x0D5C0010 (224M > 120M) -> must be ignored
        0xC7, 0x02, 0x05, 0x00, 0x01, 0x00,
        0x66, 0xC7, 0x42, 0x04, 0x00, 0x00,
        0xC7, 0x42, 0x08, 0x10, 0x00, 0x5C, 0x0D,
    };
    write("bogus_stores.exe",
          makeUnrealIdentityPE(
              StringRef(reinterpret_cast<const char *>(BogusStores),
                        sizeof(BogusStores)),
              {}));
    const auto Report =
        query("bogus_stores.exe", json::Object{{"table", "headers"}});
    const auto *Id =
        Report.getObject("summary")->getObject("engine_build_identity");
    ASSERT_NE(Id, nullptr);
    EXPECT_EQ(Id->getString("state"), "unknown");
  }
}

} // namespace
} // namespace neverd::object

