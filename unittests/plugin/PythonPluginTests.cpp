#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"
#include "neverd/sdk/NeverDPlugin.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#ifndef NEVERD_PYTHON_LIFECYCLE_FIXTURE
#error "NEVERD_PYTHON_LIFECYCLE_FIXTURE is required"
#endif
#ifndef NEVERD_PYTHON_RAISING_FIXTURE
#error "NEVERD_PYTHON_RAISING_FIXTURE is required"
#endif

namespace fs = std::filesystem;

namespace {

void setEnvironment(const char *Name, const std::string &Value) {
#ifdef _WIN32
  ASSERT_EQ(_putenv_s(Name, Value.c_str()), 0);
#else
  ASSERT_EQ(setenv(Name, Value.c_str(), 1), 0);
#endif
}

std::string readFile(const fs::path &Path) {
  std::ifstream Stream(Path);
  std::ostringstream Contents;
  Contents << Stream.rdbuf();
  return Contents.str();
}

class PythonPluginTest : public ::testing::Test {
protected:
  void SetUp() override {
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
    const auto Stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    TracePath = fs::temp_directory_path() /
                ("neverd-python-plugin-" + std::to_string(Stamp) + ".trace");
    std::error_code EC;
    fs::remove(TracePath, EC);
    setEnvironment("NEVERD_PYTHON_PLUGIN_TRACE", TracePath.string());
  }

  void TearDown() override {
    if (Session)
      neverd_session_destroy(Session);
    std::error_code EC;
    fs::remove(TracePath, EC);
  }

  std::string takeString(const char *Value) {
    if (!Value)
      return {};
    std::string Result(Value);
    neverd_free_string(Value);
    return Result;
  }

  neverd_session_t Session = nullptr;
  fs::path TracePath;
};

TEST_F(PythonPluginTest, DispatchesCompleteLifecycleThroughPublicCAPI) {
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_LIFECYCLE_FIXTURE),
            1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_plugins_count(Session), 1);
  const std::string Listing = takeString(neverd_plugins_list_json(Session));
  EXPECT_NE(Listing.find("\"name\":\"Python Lifecycle Fixture\""),
            std::string::npos)
      << Listing;
  EXPECT_NE(Listing.find("\"kind\":\"python\""), std::string::npos) << Listing;

  neverd_plugins_init(Session);
  ASSERT_TRUE(takeString(neverd_last_error(Session)).empty());
  EXPECT_EQ(neverd_plugins_run(Session, "Python Lifecycle Fixture", 5), 8)
      << takeString(neverd_last_error(Session));

  neverd_event_t Event{};
  Event.Type = NEVERD_EVT_BINARY_LOADED;
  Event.Session = Session;
  Event.Data.BinaryLoaded.Path = "input.bin";
  neverd_plugins_dispatch_event(Session, &Event);
  ASSERT_TRUE(takeString(neverd_last_error(Session)).empty());
  neverd_plugins_term(Session);

  EXPECT_EQ(readFile(TracePath), "init:NeverD:3389.0.1\n"
                                 "run:5\n"
                                 "event:BINARY_LOADED:input.bin\n"
                                 "term\n");
}

TEST_F(PythonPluginTest, ReportsTerminationTracebackThroughPublicCAPI) {
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_RAISING_FIXTURE), 1)
      << takeString(neverd_last_error(Session));
  neverd_plugins_init(Session);
  ASSERT_TRUE(takeString(neverd_last_error(Session)).empty());
  neverd_plugins_term(Session);
  const std::string Error = takeString(neverd_last_error(Session));
  EXPECT_NE(Error.find("termination failed"), std::string::npos) << Error;
  EXPECT_NE(Error.find("Traceback (most recent call last)"), std::string::npos)
      << Error;
  EXPECT_NE(Error.find("intentional termination failure"), std::string::npos)
      << Error;
}

TEST_F(PythonPluginTest, ArchitectureQueriesUseOneInitializedProcessor) {
  const unsigned char Input[] = {0x10, 0, 0x20, 42, 0xff};
  const std::string Request = R"({"schemaVersion":1,"view":"report"})";
  const auto Query = [&](const char *Name) {
    return takeString(neverd_plugins_architecture_json_v1(
        Session, Name, Input, sizeof(Input), Request.data(), Request.size()));
  };
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_ARCH_FIXTURE), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Query(nullptr).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("initialized"),
            std::string::npos);
  neverd_plugins_init(Session);
  auto Report = Query(nullptr);
  ASSERT_FALSE(Report.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(Report.find("\"architecture\":\"tiny8\""), std::string::npos)
      << Report;
  EXPECT_NE(Report.find("state->acc"), std::string::npos) << Report;
  EXPECT_NE(Report.find("\"decoded_bytes\":5"), std::string::npos);
  EXPECT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_BYTECODE_FIXTURE),
            1);
  neverd_plugins_init(Session);
  EXPECT_TRUE(Query(nullptr).empty());
  EXPECT_TRUE(Query("Unknown").empty());
  EXPECT_EQ(Query("Tiny8"), Report);
  EXPECT_NE(Query("External Bytecode Python").find("\"ok\": false"),
            std::string::npos);
  neverd_plugins_term(Session);
  EXPECT_TRUE(Query("Tiny8").empty());
}

TEST_F(PythonPluginTest, ProcessorImageIsTransactionalAndSessionScoped) {
  const unsigned char Bytes[] = {0x90, 0xc3, 0x10, 41, 0x20, 1, 0xff, 0xcc};
  std::ofstream(TracePath, std::ios::binary)
      .write(reinterpret_cast<const char *>(Bytes), sizeof(Bytes));
  const auto Path = TracePath.string();
  const char *Options =
      R"({"loader":"plugin","plugin":"Tiny8","processor":"tiny8","offset":"0x2"})";
  auto Load = [&](const char *Selection) {
    EXPECT_EQ(neverd_session_set_load_options(Session, Selection), 0);
    return neverd_session_load(Session, Path.c_str());
  };
  EXPECT_EQ(Load(Options), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("plugin not found"),
            std::string::npos);
  EXPECT_EQ(
      neverd_session_set_load_options(
          Session,
          R"({"loader":"plugin","plugin":"Tiny8","processor":"tiny8","path":"/ignored.py"})"),
      -1);
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_ARCH_FIXTURE), 1);
  EXPECT_EQ(Load(Options), 0);
  neverd_plugins_init(Session);
  ASSERT_EQ(Load(Options), 1) << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "tiny8");
  EXPECT_EQ(takeString(neverd_session_format_name(Session)), "Plugin");
  EXPECT_EQ(neverd_func_count(Session), 1);
  EXPECT_EQ(neverd_func_entry(Session, 0), 0u);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "tiny_main");
  EXPECT_EQ(neverd_session_file_size(Session), sizeof(Bytes));
  EXPECT_NE(takeString(neverd_headers_json(Session)).find("\"arch\":\"tiny8\""),
            std::string::npos);
  const auto Listing = takeString(neverd_disasm_json(Session, 0, 3));
  EXPECT_NE(Listing.find("\"bytes\":\"1029\""), std::string::npos) << Listing;
  const auto Prefix = takeString(neverd_disasm_json(Session, 0, 4));
  EXPECT_EQ(Prefix, Listing);
  const auto Error = takeString(neverd_last_error(Session));
  EXPECT_NE(Error.find("unknown opcode 0xcc"), std::string::npos) << Error;
  EXPECT_EQ(Error.find("Traceback"), std::string::npos) << Error;
  const auto Assembly = takeString(neverd_disasm_text(Session, "tiny_main", 0));
  EXPECT_NE(Assembly.find("add acc, 1"), std::string::npos) << Assembly;
  EXPECT_NE(Assembly.find("ret"), std::string::npos) << Assembly;
  EXPECT_EQ(Assembly.find("0xcc"), std::string::npos) << Assembly;
  const auto First =
      takeString(neverd_function_disasm_json(Session, 0, 0, 1, 0));
  EXPECT_NE(First.find("\"next_address\":\"0x2\""), std::string::npos) << First;
  const auto IR = takeString(neverd_instruction_ir_json(Session, 0, 2));
  EXPECT_NE(IR.find("INT_ADD"), std::string::npos) << IR;
  const auto Low = takeString(neverd_ir_low(Session, 0));
  EXPECT_NE(Low.find("INT_ADD"), std::string::npos) << Low;
  EXPECT_TRUE(takeString(neverd_ir_med(Session, 0)).empty());
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
  EXPECT_NE(takeString(neverd_cfg_json(Session, 0)).find("add acc, 1"),
            std::string::npos);
  const auto Text = takeString(neverd_decompile(Session, 0));
  EXPECT_NE(Text.find("state->acc"), std::string::npos) << Text;
  EXPECT_NE(Text.find("0x2A"), std::string::npos) << Text;
  EXPECT_EQ(Load(R"({"loader":"plugin","plugin":"Tiny8","processor":"wrong"})"),
            0);
  EXPECT_EQ(takeString(neverd_decompile(Session, 0)), Text);
  // No architecture, decoder, source or instruction cache leaks across a
  // switch between a processor image and a native file in the same session.
  ASSERT_EQ(
      Load(
          R"({"loader":"binary","processor":"x86_64","base":"0x1000","size":2})"),
      1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
  EXPECT_NE(takeString(neverd_disasm_json(Session, 0x1000, 2)).find("nop"),
            std::string::npos);
  ASSERT_EQ(Load(Options), 1) << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_decompile(Session, 0)), Text);
  neverd_plugins_term(Session);
  EXPECT_TRUE(takeString(neverd_decompile(Session, 0)).empty());
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(PythonPluginTest, ArchitectureQueryRejectsInvalidBuffersAndRequests) {
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_ARCH_FIXTURE), 1);
  neverd_plugins_init(Session);
  const unsigned char Byte = 0xff;
  const std::string Request = R"({"schemaVersion":1,"view":"list"}X)";
  const auto Call = [&](const unsigned char *Data, size_t Size, size_t Length) {
    return takeString(neverd_plugins_architecture_json_v1(
        Session, "Tiny8", Data, Size, Request.data(), Length));
  };
  EXPECT_TRUE(Call(nullptr, 1, Request.size()).empty());
  EXPECT_TRUE(Call(&Byte, 67108865, Request.size()).empty());
  EXPECT_TRUE(Call(&Byte, 1, 67108865).empty());
  EXPECT_TRUE(Call(&Byte, 1, 0).empty());
  EXPECT_NE(Call(nullptr, 0, Request.size()).find("\"ok\": false"),
            std::string::npos);
  EXPECT_NE(Call(nullptr, 0, Request.size() - 1).find("tiny8"),
            std::string::npos);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(PythonPluginTest, ExternalBytecodeRulesUseSharedRecovery) {
  ASSERT_EQ(neverd_plugins_load_file(Session, NEVERD_PYTHON_BYTECODE_FIXTURE),
            1)
      << takeString(neverd_last_error(Session));
  neverd_plugins_init(Session);
  for (int Route : {0, 1, 2, 3})
    EXPECT_EQ(neverd_plugins_run(Session, "External Bytecode Python", Route), 0)
        << takeString(neverd_last_error(Session));
  neverd_plugins_term(Session);
}

} // namespace
