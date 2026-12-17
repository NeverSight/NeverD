//===- PythonRecoveryTests.cpp - Python artifact qualification ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the shared reader with owned compiler artifacts and independent
/// mutations of physical offsets, framing and exception cleanup.
//===----------------------------------------------------------------------===//

#include "../../lib/analysis/bytecode/python/Artifacts.h"
#include "../../lib/analysis/bytecode/python/Operands.h"
#include "gtest/gtest.h"

#include "neverd/analysis/PythonRecovery.h"
#include "neverd/analysis/PythonVersions.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Base64.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <filesystem>
#include <set>

using namespace llvm;
using namespace neverd::python;
namespace {
const json::Array &fixtures() {
  static const auto Rows = [] {
    auto File = MemoryBuffer::getFile(PYTHON_ARTIFACT_MANIFEST);
    if (!File)
      return json::Array{};
    auto R = json::parse((*File)->getBuffer());
    if (!R) {
      consumeError(R.takeError());
      return json::Array{};
    }
    return std::move(*R->getAsObject()->getArray("fixtures"));
  }();
  return Rows;
}
std::string fixtureBytes(const json::Object &Fixture) {
  std::vector<char> Data;
  if (auto E = decodeBase64(*Fixture.getString("data"), Data)) {
    consumeError(std::move(E));
    return {};
  }
  return {Data.begin(), Data.end()};
}

json::Object modernFixture() {
  auto Path = std::filesystem::path(PYTHON_ARTIFACT_MANIFEST).parent_path() /
              "modern.json";
  auto File = MemoryBuffer::getFile(Path.string());
  if (!File)
    return {};
  auto Doc = json::parse((*File)->getBuffer());
  if (!Doc) {
    consumeError(Doc.takeError());
    return {};
  }
  return std::move(*Doc->getAsObject());
}

std::string bytes(StringRef Name) {
  for (const auto &V : fixtures()) {
    const auto &R = *V.getAsObject();
    if (R.getString("name") == Name)
      return fixtureBytes(R);
  }
  return {};
}
json::Object analyze(StringRef Bytes, StringRef Name = "input.pyc",
                     int Component = -1) {
  return recover(Bytes, Name, "auto", [] { return false; }, Component);
}
const json::Object *named(const json::Array &Rows, StringRef Name) {
  for (const auto &V : Rows)
    if (V.getAsObject()->getString("name") == Name)
      return V.getAsObject();
  return nullptr;
}
TEST(PythonRecovery, ReleaseFixturesMatchProducerInstructionsAndSource) {
  auto Path = std::filesystem::path(PYTHON_ARTIFACT_MANIFEST).parent_path() /
              "releases.json";
  auto File = MemoryBuffer::getFile(Path.string());
  ASSERT_TRUE(File);
  auto Manifest = json::parse((*File)->getBuffer());
  ASSERT_TRUE(bool(Manifest));
  const auto *Rows = Manifest->getAsArray();
  ASSERT_NE(Rows, nullptr);
  std::set<unsigned> Seen;
  for (const auto &Row : *Rows) {
    const auto &Fixture = *Row.getAsObject();
    auto Exact = *Fixture.getString("version");
    SCOPED_TRACE(Exact.str());
    StringRef Minor = Exact;
    if (!Exact.starts_with("0.") && Exact.count('.') > 1)
      Minor = Exact.rsplit('.').first;
    std::string Profile = ("cpython-" + Minor).str();
    auto Version = profileVersion(Profile);
    ASSERT_NE(Version, 0u);
    Seen.insert(Version);
    auto Disk = fixtureBytes(Fixture);
    auto Read = [&](StringRef B, StringRef Name, StringRef P) {
      return recover(B, Name, P, [] { return false; });
    };
    auto R = Read(Disk, "fixture.pyc", Profile);
    ASSERT_EQ(R.getString("status"), "reconstructed_source");
    EXPECT_EQ(R.getString("input_sha256"), Fixture.getString("sha256"));
    const auto &Functions = *R.getArray("functions");
    const auto &Expected = *Fixture.getArray("functions");
    ASSERT_EQ(Functions.size(), Expected.size());
    for (size_t J = 0; J < Expected.size(); ++J) {
      const auto &F = *Functions[J].getAsObject();
      ASSERT_EQ(F.getString("status"), "reconstructed_source");
      ASSERT_TRUE(F.getString("source"));
      const auto &Instructions = *F.getArray("instructions");
      const auto &Oracle = *Expected[J].getAsObject()->getArray("instructions");
      ASSERT_EQ(Instructions.size(), Oracle.size());
      for (size_t N = 0; N < Oracle.size(); ++N) {
        const auto &I = *Instructions[N].getAsObject();
        const auto &Observation = *Oracle[N].getAsArray();
        EXPECT_EQ(I.getInteger("pc"), Observation[0].getAsInteger());
        EXPECT_EQ(I.getString("opcode"), Observation[1].getAsString());
      }
    }
    auto Automatic = Read(Disk, "untagged", "auto");
    EXPECT_EQ(Automatic.getString("status"), "reconstructed_source");
    const auto &Component =
        *Automatic.getArray("components")->front().getAsObject();
    if (Version == 101 || Version == 102)
      EXPECT_EQ(Component.getString("dialect"), "CPython 1.1/1.2");
    else
      EXPECT_EQ(Component.getString("dialect"), dialectName(Version));
    size_t Header = Version >= 307 ? 16 : Version >= 303 ? 12 : 8;
    ASSERT_GT(Disk.size(), Header);
    auto Raw =
        Read(StringRef(Disk).drop_front(Header), "owned.marshal", Profile);
    EXPECT_EQ(Raw.getString("status"), "reconstructed_source");
    EXPECT_EQ(Read(StringRef(Disk).take_front(Header - 1), "owned.pyc", Profile)
                  .getString("status"),
              "malformed");
    EXPECT_EQ(
        Read(Disk, "untagged", Version == 310 ? "cpython-3.9" : "cpython-3.10")
            .getString("status"),
        "unsupported");
  }
  for (const auto &R : Releases)
    EXPECT_TRUE(Seen.contains(R.Version)) << R.Number;
}

// An instruction says what its operand stands for, and a function lists the
// tables its operands index, so a reader of a disassembly knows what each
// LOAD_CONST loads and each STORE_NAME binds.
TEST(PythonRecovery, OperandsSayWhatTheyStandFor) {
  auto Path = std::filesystem::path(PYTHON_ARTIFACT_MANIFEST).parent_path() /
              "releases.json";
  auto File = MemoryBuffer::getFile(Path.string());
  ASSERT_TRUE(File);
  auto Manifest = json::parse((*File)->getBuffer());
  ASSERT_TRUE(bool(Manifest));
  unsigned Checked = 0;
  for (const auto &Row : *Manifest->getAsArray()) {
    const auto &Fixture = *Row.getAsObject();
    auto Exact = *Fixture.getString("version");
    SCOPED_TRACE(Exact.str());
    StringRef Minor = Exact;
    if (!Exact.starts_with("0.") && Exact.count('.') > 1)
      Minor = Exact.rsplit('.').first;
    const std::string Profile = ("cpython-" + Minor).str();
    const unsigned Version = profileVersion(Profile);
    // Earlier releases keep no table of local names.
    if (Version < 200)
      continue;
    ++Checked;
    auto R = recover(fixtureBytes(Fixture), "fixture.pyc", Profile,
                     [] { return false; });
    const auto &Functions = *R.getArray("functions");
    ASSERT_FALSE(Functions.empty());
    const auto &Module = *Functions.front().getAsObject();
    std::set<std::string> Stored, Loaded;
    for (const auto &Value : *Module.getArray("instructions")) {
      const auto &I = *Value.getAsObject();
      const auto Argument = I.getString("argument").value_or("").str();
      if (I.getString("opcode") == "STORE_NAME")
        Stored.insert(Argument);
      if (I.getString("opcode") == "LOAD_CONST")
        Loaded.insert(Argument);
    }
    EXPECT_TRUE(Stored.contains("base") && Stored.contains("combine") &&
                Stored.contains("choose"));
    EXPECT_TRUE(Loaded.contains("<code combine>") &&
                Loaded.contains("<code choose>"));
    const auto *Constants = Module.getArray("constants");
    ASSERT_NE(Constants, nullptr);
    EXPECT_TRUE(llvm::is_contained(*Constants, json::Value("<code combine>")));
    EXPECT_FALSE(Module.get("constants_complete"));
    const auto *Names = Module.getArray("names");
    ASSERT_NE(Names, nullptr);
    EXPECT_TRUE(llvm::is_contained(*Names, json::Value("base")));
    // A function's locals, and the instructions that read them.
    const auto *Combine = named(Functions, "combine");
    ASSERT_NE(Combine, nullptr);
    EXPECT_EQ(*Combine->getArray("locals"),
              (json::Array{"left", "right", "value"}));
    bool ReadsLeft = false, Adds = false;
    for (const auto &Value : *Combine->getArray("instructions")) {
      const auto &I = *Value.getAsObject();
      const auto Argument = I.getString("argument").value_or("");
      ReadsLeft |= Argument == "left" || Argument == "left, right";
      Adds |= I.getString("opcode") == "BINARY_OP" && Argument == "+";
    }
    EXPECT_TRUE(ReadsLeft);
    EXPECT_EQ(Adds, Version >= 311);
  }
  EXPECT_GT(Checked, 10u);
}

// CPython 3.13 and later load a cell's slot with LOAD_FAST: a 3.14 class
// body reads its __classdict__ cell so, and decodes. Produced by CPython
// 3.14.4 from "class C:\n    def f(self):\n        return 1\n".
TEST(PythonRecovery, AClassBodyLoadsItsClassDictCell) {
  std::vector<char> Data;
  ASSERT_FALSE(bool(decodeBase64(
      "Kw4NCgAAAADYEiNrKwAAAOMAAAAAAAAAAAAAAAAEAAAAAAAAAPMaAAAAgAAVACEAUgAXAF"
      "IBNAIAAAAAAAB0AFICIwApA2MAAAAAAAAAAAAAAAABAAAAAAAAAPMmAAAAYQCAAF0AdAFS"
      "AHQCXgF0AxYAbwBSARcAdARSAnQFVgB0BlIDIwApBNoBQ2MBAAAAAAAAAAAAAAABAAAAAw"
      "AACPMGAAAAgABeASMAKQHpAQAAAKkAKQHaBHNlbGZzAQAAACbaDGNsYXNzY2VsbC5wedoB"
      "ZtoDQy5mAgAAAHMFAAAAgADZDxDzAAAAAHIGAAAATikH2ghfX25hbWVfX9oKX19tb2R1bG"
      "VfX9oMX19xdWFsbmFtZV9f2g9fX2ZpcnN0bGluZW5vX19yCQAAANoVX19zdGF0aWNfYXR0"
      "cmlidXRlc19f2hFfX2NsYXNzZGljdGNlbGxfXykB2g1fX2NsYXNzZGljdF9fcwEAAABAcg"
      "gAAAByAwAAAHIDAAAAAQAAAHMPAAAA+IcAgAD3AgEFEfAAAQURcgsAAAByAwAAAE4pAXID"
      "AAAAcgYAAAByCwAAAHIIAAAA2gg8bW9kdWxlPnITAAAAAQAAAHMPAAAA8AMBAQH3AgIBEf"
      "MAAgERcgsAAAA=",
      Data)));
  auto R = analyze(StringRef(Data.data(), Data.size()), "classcell.pyc");
  EXPECT_NE(R.getString("status"), "malformed");
  const auto *Class = named(*R.getArray("functions"), "C");
  ASSERT_NE(Class, nullptr);
  EXPECT_NE(Class->getString("status"), "malformed");
  bool LoadsCell = false;
  for (const auto &Value : *Class->getArray("instructions")) {
    const auto &I = *Value.getAsObject();
    LoadsCell |= I.getString("opcode") == "LOAD_FAST_BORROW" &&
                 I.getString("argument") == "__classdict__";
  }
  EXPECT_TRUE(LoadsCell);
}

// A constant reads as Python spells it, and one too long to stand beside an
// operand is named by its place in the table.
TEST(PythonRecovery, ConstantsReadAsPythonSpellsThem) {
  Object None, Seven{Object::Int}, Text{Object::Unicode}, Data{Object::Bytes},
      Pair{Object::Tuple}, Long{Object::Bytes};
  Seven.Number = 7;
  Text.Data = "k\"ey";
  Data.Data = StringRef("A'\0\xff", 4);
  Pair.Items = {&Seven, &Text};
  const std::string Many(100, 'x');
  Long.Data = Many;
  EXPECT_EQ(constantText(None, 64), "None");
  EXPECT_EQ(constantText(Seven, 64), "7");
  EXPECT_EQ(constantText(Text, 64), "\"k\\\"ey\"");
  EXPECT_EQ(constantText(Data, 64), "b'A\\'\\x00\\xff'");
  EXPECT_EQ(constantText(Pair, 64), "(7, \"k\\\"ey\")");
  const auto Cut = constantText(Long, 16);
  EXPECT_EQ(Cut, "b'xxxxxxxxxxxxxx ... (cut)");
  Code C{};
  C.Version = 314;
  Object Consts{Object::Tuple};
  Consts.Items = {&Seven, &Long};
  C.Consts = &Consts;
  EXPECT_EQ(constantOperand(C, 0), "7");
  EXPECT_EQ(constantOperand(C, 1), "constants[1]");
  EXPECT_EQ(comparisonOperand(C, 2 << 5), "==");
  EXPECT_EQ(operatorOperand("BINARY_OP", 26), "[]");
  EXPECT_EQ(operatorOperand("IS_OP", 1), "is not");
}

TEST(PythonRecovery, OwnedCodeObjectsMatchDisassembly) {
  unsigned Cases = 0;
  for (const auto &Value : fixtures()) {
    const auto &Fixture = *Value.getAsObject();
    const auto *Oracle = Fixture.getArray("disassembly");
    if (!Oracle)
      continue;
    ++Cases;
    auto Name = *Fixture.getString("name");
    SCOPED_TRACE(Name.str());
    auto Data = bytes(Name);
    auto R = analyze(Data);
    ASSERT_EQ(R.getString("status"), "reconstructed_source");
    EXPECT_EQ(R.getString("input_sha256"), Fixture.getString("sha256"));
    const auto &Component = *R.getArray("components")->front().getAsObject();
    EXPECT_EQ(Component.getString("header_mode"), Fixture.getString("header"));
    const auto &Functions = *R.getArray("functions");
    ASSERT_EQ(Functions.size(), Oracle->size());
    for (size_t N = 0; N < Functions.size(); ++N) {
      const auto &F = *Functions[N].getAsObject(),
                 &Expected = *(*Oracle)[N].getAsObject();
      EXPECT_EQ(F.getString("name"), Expected.getString("name"));
      ASSERT_TRUE(F.getString("source"));
      const auto &Code = *F.getArray("instructions"),
                 &Instructions = *Expected.getArray("instructions");
      ASSERT_EQ(Code.size(), Instructions.size());
      for (size_t I = 0; I < Code.size(); ++I) {
        const auto &Row = *Code[I].getAsObject();
        const auto &E = *Instructions[I].getAsArray();
        EXPECT_EQ(Row.getInteger("pc"), E[0].getAsInteger());
        EXPECT_EQ(Row.getString("opcode"), E[1].getAsString());
        EXPECT_EQ(Row.getInteger("original_line"), E[2].getAsInteger());
        EXPECT_EQ(Row.getInteger("target"), E[3].getAsInteger());
        EXPECT_EQ(*Row.getInteger("offset") - *F.getInteger("bytecode_offset"),
                  *Row.getInteger("pc"));
        if (auto Line = Row.getInteger("source_line"))
          EXPECT_LE(*Line, F.getString("source")->count('\n'));
      }
    }
  }
  EXPECT_EQ(Cases, 4u);
}
TEST(PythonRecovery, SourceBytesHeadersCancellationAndBudget) {
  std::string Source = "\xef\xbb\xbf# owned\r\nreturn_value = 3\r\n";
  auto R = analyze(Source, "owned.py");
  EXPECT_EQ(R.getString("status"), "extracted_source");
  EXPECT_EQ(R.getArray("functions")->front().getAsObject()->getString("source"),
            Source);
  Source = "# coding: latin-1\r\ns = '\xe9'\r\n";
  auto Latin = analyze(Source, "owned.py");
  const auto &F = *Latin.getArray("functions")->front().getAsObject();
  EXPECT_EQ(F.getString("source_base64"), encodeBase64(Source));
  EXPECT_TRUE(F.getString("source")->contains("\xc3\xa9"));
  auto Data = bytes("program0.pyc");
  ASSERT_GT(Data.size(), 16u);
  EXPECT_EQ(recover(Data, "owned.pyc", "unknown", [] { return false; })
                .getString("status"),
            "unsupported");
  unsigned Checks = 0;
  EXPECT_EQ(recover(Data, "owned.pyc", "auto", [&] { return ++Checks == 12; })
                .getString("status"),
            "cancelled");
  auto Bad = Data;
  Bad[0] = char(0xa7);
  EXPECT_EQ(analyze(Bad).getString("status"), "unsupported");
  Bad = Data;
  Bad[4] = 2;
  EXPECT_EQ(analyze(Bad).getString("status"), "malformed");
  Bad = Data;
  Bad[16] = 'r';
  support::endian::write32le(Bad.data() + 17, 70000);
  EXPECT_EQ(analyze(Bad).getString("status"), "malformed");
  auto Small = bytes("optimization2.pyc");
  for (size_t N = 0; N < Small.size(); ++N) {
    auto Partial = analyze(StringRef(Small).take_front(N));
    ASSERT_NE(Partial.getString("status"), "reconstructed_source") << N;
  }
  EXPECT_EQ(analyze(Data + "x").getString("status"), "malformed");
  EXPECT_EQ(analyze(std::string(limits::kTextBytes + 1, 'x'), "owned.py")
                .getString("status"),
            "budget_exceeded");
  auto Large = analyze("x = 1\n", "owned.py");
  (*Large.getArray("functions")->front().getAsObject())["source"] =
      std::string(limits::kReportBytes, 'x');
  auto Bounded = serializeReport(std::move(Large));
  EXPECT_LT(Bounded.size(), limits::kReportBytes);
  auto Summary = json::parse(Bounded);
  ASSERT_TRUE(static_cast<bool>(Summary));
  EXPECT_EQ(Summary->getAsObject()->getString("status"), "budget_exceeded");
  EXPECT_TRUE(Summary->getAsObject()->getString("input_sha256"));
}
TEST(PythonRecovery, PartialFunctionPreservesSiblingsAndRejectsAlteredCleanup) {
  auto Data = bytes("program0.pyc");
  auto Good = analyze(Data);
  const auto &Functions = *Good.getArray("functions");
  auto *Choose = named(Functions, "choose");
  ASSERT_NE(Choose, nullptr);
  Data[*Choose->getInteger("bytecode_offset")] = char(255);
  auto R = analyze(Data);
  EXPECT_EQ(R.getString("status"), "partial_reconstruction");
  auto &Rows = *R.getArray("functions");
  auto *Failed = named(Rows, "choose");
  ASSERT_NE(Failed, nullptr);
  EXPECT_FALSE(Failed->getString("source"));
  EXPECT_FALSE(*Failed->getBoolean("decode_complete"));
  EXPECT_EQ(Failed->getArray("instructions")
                ->front()
                .getAsObject()
                ->getString("opcode"),
            "unknown");
  EXPECT_EQ(named(Rows, "arithmetic")->getString("status"),
            "reconstructed_source");
  Data = bytes("program0.pyc");
  auto *Using = named(Functions, "using");
  ASSERT_NE(Using, nullptr);
  bool Changed = false;
  for (const auto &V : *Using->getArray("instructions")) {
    auto &I = *V.getAsObject();
    if (I.getString("opcode") == "RERAISE") {
      Data[*I.getInteger("offset") + 1] = 0;
      Changed = true;
      break;
    }
  }
  ASSERT_TRUE(Changed);
  R = analyze(Data);
  EXPECT_FALSE(named(*R.getArray("functions"), "using")->getString("source"));
  Data = bytes("program0.pyc");
  auto *Guarded = named(Functions, "guarded");
  ASSERT_NE(Guarded, nullptr);
  bool ChangedCall = false;
  for (const auto &V : *Guarded->getArray("instructions")) {
    auto &I = *V.getAsObject();
    if (I.getString("opcode") == "CALL_METHOD") {
      Data[*I.getInteger("offset")] = static_cast<char>(Op::CALL_FUNCTION);
      ChangedCall = true;
    }
  }
  ASSERT_TRUE(ChangedCall);
  R = analyze(Data);
  EXPECT_FALSE(named(*R.getArray("functions"), "guarded")->getString("source"));
}
TEST(PythonRecovery, PackageMembersHaveDistinctIdentitiesAndNativeRoutes) {
  auto Data = bytes("owned.pkg");
  ASSERT_FALSE(Data.empty());
  auto R = analyze(Data, "owned.pkg");
  EXPECT_EQ(R.getString("status"), "reconstructed_source");
  const auto &Members = *R.getArray("components");
  auto *Entry = named(Members, "entry");
  auto *Child = named(Members, "owned.child");
  auto *Native = named(Members, "owned.so");
  ASSERT_NE(Entry, nullptr);
  ASSERT_NE(Child, nullptr);
  ASSERT_NE(Native, nullptr);
  EXPECT_EQ(R.getInteger("root"), Entry->getInteger("root"));
  EXPECT_EQ(Child->getString("status"), "available");
  EXPECT_FALSE(Child->getInteger("stored_file_offset"));
  EXPECT_TRUE(Child->getInteger("stored_offset"));
  EXPECT_TRUE(Entry->getInteger("stored_file_offset"));
  EXPECT_EQ(Native->getString("backend"), "native");
  EXPECT_EQ(Native->getString("producer_evidence"), "Cython symbol family");
  EXPECT_EQ(Native->getString("sha256"), hash(bytes("owned.so")));
  auto Selected = analyze(Data, "owned.pkg", *Child->getInteger("id"));
  EXPECT_EQ(Selected.getString("status"), "reconstructed_source");
  for (const auto &V : *Selected.getArray("functions"))
    EXPECT_EQ(V.getAsObject()->getInteger("component"),
              Child->getInteger("id"));
  auto Missing = analyze(bytes("external.pkg"), "external.pkg");
  EXPECT_EQ(Missing.getString("status"), "partial_reconstruction");
  EXPECT_EQ(
      Missing.getArray("components")->back().getAsObject()->getString("status"),
      "missing_member");
}
TEST(PythonRecovery, LastArchiveCookieIncludesOverlaysAndWindowEdges) {
  constexpr StringLiteral Magic("MEI\x0c\x0b\x0a\x0b\x0e");
  EXPECT_EQ(findArchiveCookie(Magic.drop_back()), StringRef::npos);
  for (unsigned Size : {8u, 88u, 100u, 512u, 2048u}) {
    std::string Input(Size, 'M');
    EXPECT_EQ(findArchiveCookie(Input), StringRef::npos);
    for (size_t Start = 0; Start + Magic.size() <= Input.size(); ++Start) {
      Input.replace(Start, Magic.size(), Magic.str());
      EXPECT_EQ(findArchiveCookie(Input), StringRef(Input).rfind(Magic))
          << Size << " " << Start;
      std::fill_n(Input.begin() + Start, Magic.size(), 'M');
    }
  }
  auto Pack = bytes("owned.pkg");
  auto Last = Pack.size() + 319;
  Pack.append(319, 'M');
  Pack += Magic.str();
  EXPECT_EQ(findArchiveCookie(Pack), Last);
  auto Report = analyze(Pack, "overlay.pkg");
  EXPECT_EQ(Report.getString("status"), "malformed");
  EXPECT_EQ(Report.getArray("diagnostics")
                ->front()
                .getAsObject()
                ->getInteger("offset"),
            Last);
}

TEST(PythonRecovery, InvalidArchiveExtentsNamesAndExpansion) {
  auto Data = bytes("owned.pkg");
  ASSERT_GT(Data.size(), 88u);
  size_t Cookie = Data.size() - 88,
         T = support::endian::read32be(Data.data() + Cookie + 12);
  auto Size = [&](size_t N) {
    return support::endian::read32be(Data.data() + N);
  };
  size_t Second = T + Size(T);
  auto Bad = Data;
  Bad.replace(T + 18, 5, "../xx");
  auto R = analyze(Bad, "owned.pkg");
  EXPECT_EQ(R.getString("status"), "malformed");
  EXPECT_EQ(R.getArray("components")->size(), 1u);
  Bad = Data;
  support::endian::write32be(Bad.data() + Second + 4, Size(T + 4));
  EXPECT_EQ(analyze(Bad, "owned.pkg").getString("status"), "malformed");
  Bad = Data;
  support::endian::write32be(Bad.data() + T + 12, limits::kMemberBytes + 1);
  EXPECT_EQ(analyze(Bad, "owned.pkg").getString("status"), "budget_exceeded");
  Bad = Data;
  support::endian::write32be(Bad.data() + T + 12, 1);
  EXPECT_EQ(analyze(Bad, "owned.pkg").getString("status"), "malformed");
  Bad = Data;
  Bad.pop_back();
  EXPECT_EQ(analyze(Bad, "owned.pkg").getString("status"), "malformed");
  auto PYZ = bytes("members.pyz");
  support::endian::write32be(PYZ.data() + 8, PYZ.size());
  EXPECT_EQ(analyze(PYZ, "members.pyz").getString("status"), "malformed");
}
TEST(PythonRecovery, ModernDiskCachesLinesAndUnwindRegionsMatchCompiler) {
  const auto Oracle = modernFixture();
  ASSERT_TRUE(Oracle.getString("data"));
  std::string Data = fixtureBytes(Oracle);
  auto Report = analyze(Data);
  ASSERT_EQ(Report.getString("status"), "disassembly_only");
  EXPECT_EQ(Report.getString("input_sha256"), Oracle.getString("sha256"));
  const auto &Functions = *Report.getArray("functions"),
             &Expected = *Oracle.getArray("functions");
  ASSERT_EQ(Functions.size(), Expected.size());
  std::optional<size_t> Cache, Exception, BinaryOperand;
  for (size_t I = 0; I < Functions.size(); ++I) {
    const auto &F = *Functions[I].getAsObject(),
               &E = *Expected[I].getAsObject();
    EXPECT_EQ(F.getString("qualified_name"), E.getString("name"));
    EXPECT_EQ(F.getString("status"), "disassembly_only");
    EXPECT_FALSE(F.get("source"));
    const auto &Instructions = *F.getArray("instructions"),
               &Want = *E.getArray("instructions");
    ASSERT_EQ(Instructions.size(), Want.size());
    for (size_t K = 0; K < Want.size(); ++K) {
      const auto &R = *Instructions[K].getAsObject();
      const auto &W = *Want[K].getAsArray();
      EXPECT_EQ(R.getInteger("pc"), W[0].getAsInteger());
      EXPECT_EQ(R.getString("opcode"), W[1].getAsString());
      EXPECT_EQ(R.getInteger("bytes"), W[2].getAsInteger());
      EXPECT_EQ(R.getInteger("original_line"), W[3].getAsInteger());
      EXPECT_EQ(R.getInteger("target"), W[4].getAsInteger());
      if (R.getString("opcode") == "BINARY_OP")
        BinaryOperand =
            *F.getInteger("bytecode_offset") + *R.getInteger("opcode_pc") + 1;
      if (*R.getInteger("cache_units"))
        Cache =
            *F.getInteger("bytecode_offset") + *R.getInteger("opcode_pc") + 2;
    }
    const auto &Regions = *F.getArray("exception_regions"),
               &ExpectedRegions = *E.getArray("regions");
    ASSERT_EQ(Regions.size(), ExpectedRegions.size());
    for (size_t K = 0; K < Regions.size(); ++K) {
      const auto &R = *Regions[K].getAsObject();
      const auto &W = *ExpectedRegions[K].getAsArray();
      EXPECT_EQ(R.getInteger("start"), W[0].getAsInteger());
      EXPECT_EQ(R.getInteger("end"), W[1].getAsInteger());
      EXPECT_EQ(R.getInteger("target"), W[2].getAsInteger());
      EXPECT_EQ(R.getInteger("depth"), W[3].getAsInteger());
      EXPECT_EQ(R.getBoolean("lasti"), W[4].getAsBoolean());
      Exception = *R.getInteger("offset");
    }
  }
  ASSERT_TRUE(Cache);
  ASSERT_TRUE(Exception);
  auto Bad = Data;
  ASSERT_TRUE(BinaryOperand);
  Bad[*BinaryOperand] = char(255);
  EXPECT_EQ(analyze(Bad).getString("status"), "malformed");
  Bad = Data;
  Bad[*Cache] = 1;
  EXPECT_EQ(analyze(Bad).getString("status"), "partial_reconstruction");
  Bad = Data;
  Bad[*Exception] &= 0x7f;
  EXPECT_EQ(analyze(Bad).getString("status"), "malformed");
  EXPECT_EQ(recover(Data, "modern.pyc", "cpython-3.10", [] { return false; })
                .getString("status"),
            "unsupported");
  EXPECT_EQ(recover(StringRef(Data).drop_front(16), "modern.marshal",
                    "cpython-3.11", [] { return false; })
                .getString("status"),
            "disassembly_only");
}

TEST(PythonRecovery, SerializedFileEvidenceMatchesObjectReport) {
  SmallString<128> Dir;
  ASSERT_FALSE(sys::fs::createUniqueDirectory("neverd-python-report", Dir));
  auto Cleanup = scope_exit([&] { sys::fs::remove_directories(Dir); });
  auto Path = [&](StringRef Name) { return (Dir + "/" + Name).str(); };
  auto Write = [&](StringRef Name, StringRef Data) {
    std::error_code EC;
    raw_fd_ostream OS(Path(Name), EC);
    if (EC)
      return false;
    OS << Data;
    return true;
  };
  auto Compare = [&](StringRef File, int Component = -1, unsigned StopAt = 0) {
    SCOPED_TRACE(File.str());
    unsigned Calls = 0;
    auto Stop = [&] { return ++Calls == StopAt; };
    auto Object = recoverFile(File, "auto", Stop, Component);
    Calls = 0;
    auto JSON = recoverFileJSON(File, "auto", Stop, Component);
    EXPECT_EQ(JSON, serializeReport(std::move(Object)));
    return JSON;
  };

  ASSERT_FALSE(fixtures().empty());
  for (const auto &V : fixtures()) {
    const auto &Fixture = *V.getAsObject();
    StringRef Name = *Fixture.getString("name");
    ASSERT_TRUE(Write(Name, fixtureBytes(Fixture)));
    Compare(Path(Name));
  }
  auto Package = analyze(bytes("owned.pkg"), "owned.pkg");
  const auto *Child = named(*Package.getArray("components"), "owned.child");
  ASSERT_NE(Child, nullptr);
  Compare(Path("owned.pkg"), *Child->getInteger("id"));
  Compare(Path("program0.pyc"), -1, 12);
  Compare(Path("missing.pyc"));

  // Plain source contributes a function without an instruction table.
  ASSERT_TRUE(Write("a.py", "# coding: latin-1\r\ns = '\xe9'\r\n"));
  Compare(Path("a.py"));
  Compare(Dir);

  auto Partial = bytes("program0.pyc");
  auto Good = analyze(Partial);
  const auto *Choose = named(*Good.getArray("functions"), "choose");
  ASSERT_NE(Choose, nullptr);
  Partial[*Choose->getInteger("bytecode_offset")] = char(255);
  ASSERT_TRUE(Write("partial.pyc", Partial));
  Compare(Path("partial.pyc"));

  auto Modern = modernFixture();
  ASSERT_TRUE(Modern.getString("data"));
  auto Data = fixtureBytes(Modern);
  ASSERT_TRUE(Write("modern.pyc", Data));
  Compare(Path("modern.pyc"));

  // Every code object refers to the same marshalled filename. Escaping the
  // control bytes in its JSON string exceeds the wire budget after decoding.
  constexpr StringLiteral Filename("modern.py");
  auto At = Data.find(Filename.str());
  ASSERT_NE(At, std::string::npos);
  ASSERT_GE(At, 2u);
  ASSERT_EQ(static_cast<uint8_t>(Data[At - 2]), 'Z' | 0x80);
  ASSERT_EQ(static_cast<size_t>(Data[At - 1]), Filename.size());
  size_t Functions = Modern.getArray("functions")->size();
  ASSERT_GT(Functions, 0u);
  size_t Length = limits::kReportBytes / (6 * Functions) + 1;
  std::string LongName(5 + Length, '\x01');
  LongName[0] = static_cast<char>('A' | 0x80);
  support::endian::write32le(LongName.data() + 1, Length);
  Data.replace(At - 2, 2 + Filename.size(), LongName);
  ASSERT_EQ(analyze(Data).getString("status"), "disassembly_only");
  ASSERT_TRUE(Write("large.pyc", Data));
  auto Summary = json::parse(Compare(Path("large.pyc")));
  ASSERT_TRUE(static_cast<bool>(Summary));
  EXPECT_EQ(Summary->getAsObject()->getString("status"), "budget_exceeded");
  EXPECT_EQ(Summary->getAsObject()->getString("input_sha256"), hash(Data));
}

TEST(PythonRecovery, OnedirAndNativeExportRevalidateSelectedBytes) {
  SmallString<128> Dir;
  ASSERT_FALSE(sys::fs::createUniqueDirectory("neverd-python", Dir));
  auto Cleanup = scope_exit([&] { sys::fs::remove_directories(Dir); });
  auto Path = [&](StringRef N) { return (Dir + "/" + N).str(); };
  auto Write = [&](StringRef N, StringRef Data) {
    std::error_code EC;
    raw_fd_ostream OS(Path(N), EC);
    if (EC)
      return false;
    OS << Data;
    return true;
  };
  auto Pack = bytes("owned.pkg");
  ASSERT_TRUE(Write("bundle", Pack));
  auto R = recoverFile(Dir, "renpy", [] { return false; });
  EXPECT_EQ(R.getArray("components")->front().getAsObject()->getString("kind"),
            "pyinstaller_onedir");
  auto *Native = named(*R.getArray("components"), "owned.so");
  ASSERT_NE(Native, nullptr);
  auto Id = *Native->getInteger("id");
  auto Hash = *Native->getString("sha256");
  EXPECT_EQ(exportNative(Dir, "renpy", Id, "changed", Path("out.o"),
                         [] { return false; })
                .getString("status"),
            "error");
  EXPECT_EQ(
      exportNative(Dir, "renpy", Id, Hash, Path("out.o"), [] { return false; })
          .getString("status"),
      "exported");
  auto File = MemoryBuffer::getFile(Path("out.o"));
  ASSERT_TRUE(static_cast<bool>(File));
  EXPECT_EQ((*File)->getBuffer(), bytes("owned.so"));
  EXPECT_EQ(
      exportNative(Dir, "renpy", Id, Hash, Path("out.o"), [] { return false; })
          .getString("status"),
      "io_error");
  auto Original = MemoryBuffer::getFile(Path("bundle"));
  ASSERT_TRUE(static_cast<bool>(Original));
  EXPECT_EQ((*Original)->getBuffer(), Pack);

  auto External = bytes("external.pkg");
  auto At = External.find("companion:library.bin");
  ASSERT_NE(At, std::string::npos);
  External.replace(At, 21, "companion:members.pyz");
  ASSERT_TRUE(Write("request.pkg", External));
  auto Missing = recoverFile(Dir, "renpy", [] { return false; });
  const auto *Dependency =
      named(*Missing.getArray("components"), "companion:members.pyz");
  ASSERT_NE(Dependency, nullptr);
  EXPECT_EQ(Dependency->getString("status"), "missing_member");
  ASSERT_TRUE(Write("companion", Pack));
  auto Resolved = recoverFile(Dir, "renpy", [] { return false; });
  const auto &Members = *Resolved.getArray("components");
  Dependency = named(Members, "companion:members.pyz");
  ASSERT_NE(Dependency, nullptr);
  ASSERT_TRUE(Dependency->getInteger("resolved_component"));
  auto &Target =
      *Members[*Dependency->getInteger("resolved_component")].getAsObject();
  EXPECT_EQ(Target.getString("name"), "members.pyz");
  EXPECT_EQ(
      Members[*Target.getInteger("parent")].getAsObject()->getString("name"),
      "companion");
}
} // namespace
