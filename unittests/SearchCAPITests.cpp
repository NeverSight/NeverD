// Real SDK search regressions without private C++ session dependencies.
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
std::string takeString(const char *value) {
  std::string text = value ? value : "";
  neverd_free_string(value);
  return text;
}
class SearchCAPITest : public ::testing::Test {
protected:
  neverd_session_t Session = nullptr;
  std::filesystem::path Directory;
  void SetUp() override {
    llvm::SmallString<128> Temp;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-search", Temp));
    Directory = std::u8string(Temp.begin(), Temp.end());
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
  }
  void TearDown() override {
    neverd_session_destroy(Session);
    std::error_code error;
    std::filesystem::remove_all(Directory, error);
    EXPECT_FALSE(error) << error.message();
  }
  std::string write(const std::string &name, const std::string &bytes) {
    const auto path = (Directory / name).string();
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), bytes.size());
    output.close();
    EXPECT_TRUE(output);
    return path;
  }
};
TEST_F(SearchCAPITest, SearchPagesContinuePast4096AndReverseWithoutRepeating) {
  std::string Bytes(10000, '\xCC');
  Bytes.replace(8000, 4, "AbAb");
  const auto Path = write("search.bin", Bytes);
  ASSERT_EQ(
      neverd_session_set_load_options(
          Session, R"({"loader":"binary","processor":"x86_64","base":"0x0"})"),
      0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto First = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"kind":"bytes","pattern":"CC","limit":4096})")));
  ASSERT_TRUE(bool(First));
  auto *Page = First->getAsObject();
  ASSERT_TRUE(Page);
  ASSERT_EQ(Page->getArray("items")->size(), 4096u);
  EXPECT_EQ(Page->getBoolean("complete"), false);
  EXPECT_EQ(Page->getString("next_address"), "0xFFF");
  EXPECT_EQ(Page->getArray("items")->front().getAsObject()->getString("addr"),
            "0x0");
  auto Next = llvm::json::parse(takeString(neverd_search_page(
      Session,
      R"({"kind":"bytes","pattern":"CC","from":"0xFFF","limit":4096})")));
  ASSERT_TRUE(bool(Next));
  EXPECT_EQ(
      Next->getAsObject()->getArray("items")->front().getAsObject()->getString(
          "addr"),
      "0x1000");
  auto Back = llvm::json::parse(takeString(neverd_search_page(
      Session,
      R"({"kind":"bytes","pattern":"CC","from":"0x1000","backward":true,"limit":4096})")));
  ASSERT_TRUE(bool(Back));
  EXPECT_EQ(Back->getAsObject()->getBoolean("complete"), true);
  EXPECT_EQ(Back->getAsObject()->getArray("items")->size(), 4096u);
  EXPECT_EQ(
      Back->getAsObject()->getArray("items")->front().getAsObject()->getString(
          "addr"),
      "0xFFF");
  EXPECT_EQ(
      Back->getAsObject()->getArray("items")->back().getAsObject()->getString(
          "addr"),
      "0x0");
  auto Text = llvm::json::parse(
      takeString(neverd_search_page(Session, R"({"pattern":"ab","limit":1})")));
  ASSERT_TRUE(bool(Text));
  EXPECT_EQ(Text->getAsObject()->getBoolean("complete"), false);
  EXPECT_EQ(Text->getAsObject()->getString("next_address"), "0x1F40");
  auto Tail = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"pattern":"ab","from":"0x1F40","limit":1})")));
  ASSERT_TRUE(bool(Tail));
  EXPECT_EQ(Tail->getAsObject()->getBoolean("complete"), true);
  EXPECT_EQ(
      Tail->getAsObject()->getArray("items")->front().getAsObject()->getString(
          "addr"),
      "0x1F42");
  for (const char *Options :
       {R"({"pattern":"CC","kind":4})", R"({"pattern":"CC","limit":true})",
        R"({"pattern":"C","kind":"bytes"})",
        R"({"pattern":"CC","from":"oops"})",
        R"({"pattern":"CC","backward":0})"})
    EXPECT_EQ(neverd_search_page(Session, Options), nullptr) << Options;
}

TEST_F(SearchCAPITest, ByteWildcardsMatchAnyDigitTheyStandFor) {
  // `??` matches any byte and `4?` any byte 0x40-0x4F, as signatures write
  // the operands that vary between builds.
  std::string Bytes(64, '\x90');
  Bytes.replace(8, 4, "\x48\x8B\x05\x24");
  Bytes.replace(20, 4, "\x48\x8B\x7F\x24");
  Bytes.replace(32, 4, "\x48\x8B\x05\x25");
  Bytes.replace(44, 4, std::string("\x4F\x8B\x00\x24", 4));
  const auto Path = write("wildcards.bin", Bytes);
  ASSERT_EQ(
      neverd_session_set_load_options(
          Session, R"({"loader":"binary","processor":"x86_64","base":"0x0"})"),
      0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Addresses = [&](const char *Options) {
    std::vector<std::string> Found;
    auto Page =
        llvm::json::parse(takeString(neverd_search_page(Session, Options)));
    if (!Page)
      return Found;
    for (const auto &Item : *Page->getAsObject()->getArray("items"))
      Found.push_back(Item.getAsObject()->getString("addr")->str());
    return Found;
  };
  EXPECT_EQ(Addresses(R"({"kind":"bytes","pattern":"48 8B ?? 24"})"),
            (std::vector<std::string>{"0x8", "0x14"}));
  EXPECT_EQ(Addresses(R"({"kind":"bytes","pattern":"4? 8B ?? 24"})"),
            (std::vector<std::string>{"0x8", "0x14", "0x2C"}));
  EXPECT_EQ(Addresses(R"({"kind":"bytes","pattern":"488B?5"})"),
            (std::vector<std::string>{"0x8", "0x20"}));
  // Wildcards alone would match at every address, and a lone digit or `?`
  // completes no pair.
  for (const char *Options : {R"({"kind":"bytes","pattern":"?? ??"})",
                              R"({"kind":"bytes","pattern":"48 ?"})",
                              R"({"kind":"bytes","pattern":"4G"})"})
    EXPECT_EQ(neverd_search_page(Session, Options), nullptr) << Options;
}

TEST_F(SearchCAPITest, InstructionSequencesMatchByClassValueTextAndName) {
  // 0x1000 mov rdi, 0x10          0x1007 mov ebx, eax
  // 0x1009 call 0x2000            0x100e mov rax, qword ptr [rbp - 0x10]
  // 0x1012 call qword ptr [rip + 0xfe8]   (reads 0x2000)
  // 0x1018 cmp eax, -1            0x101b je 0x101f
  // 0x101d xor eax, eax           0x101f ret
  // then breakpoints to 0x2000, where the called function returns.
  std::string Bytes(0x1001, '\xCC');
  const unsigned char Code[] = {0x48, 0xc7, 0xc7, 0x10, 0x00, 0x00, 0x00, 0x89,
                                0xc3, 0xe8, 0xf2, 0x0f, 0x00, 0x00, 0x48, 0x8b,
                                0x45, 0xf0, 0xff, 0x15, 0xe8, 0x0f, 0x00, 0x00,
                                0x83, 0xf8, 0xff, 0x74, 0x02, 0x31, 0xc0, 0xc3};
  Bytes.replace(0, sizeof Code, reinterpret_cast<const char *>(Code),
                sizeof Code);
  Bytes[0x1000] = '\xC3';
  const auto Path = write("sequences.bin", Bytes);
  ASSERT_EQ(neverd_session_set_load_options(
                Session,
                R"({"loader":"binary","processor":"x86_64","base":"0x1000"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  // A page, asked for again while the search still decodes.
  const auto Page = [&](const std::string &Options) {
    for (;;) {
      auto Reply = llvm::json::parse(
          takeString(neverd_search_page(Session, Options.c_str())));
      EXPECT_TRUE(bool(Reply)) << Options;
      if (!Reply)
        return llvm::json::Object();
      llvm::json::Object Object = std::move(*Reply->getAsObject());
      if (!Object.getBoolean("building").value_or(false))
        return Object;
    }
  };
  const auto Addresses = [&](const std::string &Pattern,
                             const std::string &More = "") {
    std::vector<std::string> Found;
    const llvm::json::Object Reply = Page(
        R"({"kind":"instructions","pattern":")" + Pattern + "\"" + More + "}");
    if (const llvm::json::Array *Items = Reply.getArray("items"))
      for (const auto &Item : *Items)
        Found.push_back(Item.getAsObject()->getString("addr")->str());
    return Found;
  };
  using Found = std::vector<std::string>;
  EXPECT_EQ(Addresses("mov reg64, imm"), (Found{"0x1000"}));
  EXPECT_EQ(Addresses("mov reg32, reg32"), (Found{"0x1007"}));
  EXPECT_EQ(Addresses("mov"), (Found{"0x1000", "0x1007", "0x100E"}));
  EXPECT_EQ(Addresses("mov rax, [rbp - 0x10]"), (Found{"0x100E"}));
  EXPECT_EQ(Addresses("cmp reg32, -1; j*"), (Found{"0x1018"}));
  EXPECT_EQ(Addresses("call mem"), (Found{"0x1012"}));
  EXPECT_EQ(Addresses("xor reg32, reg32; ret"), (Found{"0x101D"}));
  // The function the call reaches is named by where it begins; a slot at
  // that address reads as the same name.
  EXPECT_EQ(Addresses("call ->sub_2000"), (Found{"0x1009", "0x1012"}));
  EXPECT_EQ(Addresses("call ->sub_3000"), Found{});
  // No sequence spans two functions: the breakpoints before 0x2000 do not
  // lead into its ret.
  EXPECT_EQ(Addresses("int3; ret"), Found{});
  EXPECT_EQ(Addresses("ret"), (Found{"0x101F", "0x2000"}));
  // Pages in either direction, each from where the last one ended.
  EXPECT_EQ(Addresses("mov", R"(,"limit":2)"), (Found{"0x1000", "0x1007"}));
  EXPECT_EQ(Addresses("mov", R"(,"limit":2,"from":"0x1007")"),
            (Found{"0x100E"}));
  EXPECT_EQ(Addresses("mov", R"(,"limit":2,"backward":true)"),
            (Found{"0x100E", "0x1007"}));
  const llvm::json::Object Sequence = Page(
      R"({"kind":"instructions","pattern":"mov reg64, imm; ...; call imm"})");
  ASSERT_EQ(Sequence.getArray("items")->size(), 1u);
  const llvm::json::Object &Hit =
      *(*Sequence.getArray("items"))[0].getAsObject();
  EXPECT_EQ(Hit.getString("addr"), "0x1000");
  EXPECT_EQ(Hit.getString("end"), "0x100E");
  EXPECT_EQ(Hit.getString("context"), "mov rdi, 0x10; call 0x2000");
  ASSERT_EQ(Hit.getArray("instructions")->size(), 2u);
  EXPECT_EQ((*Hit.getArray("instructions"))[1].getAsObject()->getString("addr"),
            "0x1009");
  EXPECT_EQ(Sequence.getBoolean("complete"), true);
  EXPECT_EQ(Sequence.getString("coverage"), "decoded_executable_ranges");
  // What is no pattern fails with the reason.
  EXPECT_EQ(neverd_search_page(
                Session, R"({"kind":"instructions","pattern":"mov; ..."})"),
            nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("ends with"),
            std::string::npos);
}

TEST_F(SearchCAPITest, SearchPreservesOverlapsSegmentsAndLegacyResults) {
  // Initialized segments separated by an unmapped gap must not be joined.
  using namespace llvm::ELF;
  Elf64_Ehdr Header{};
  std::memcpy(Header.e_ident,
              "\x7f"
              "ELF",
              4);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_entry = 0x400000;
  Header.e_ehsize = sizeof(Header);
  Header.e_phoff = sizeof(Header);
  Header.e_phentsize = sizeof(Elf64_Phdr);
  Header.e_phnum = 2;
  Elf64_Phdr Segments[2]{};
  for (unsigned I = 0; I < 2; ++I) {
    Segments[I].p_type = PT_LOAD;
    Segments[I].p_flags = PF_R | (I ? PF_W : PF_X);
    Segments[I].p_offset = 0x100 * (I + 1);
    Segments[I].p_vaddr = 0x400000 + I * 0x100000;
    Segments[I].p_filesz = Segments[I].p_memsz = I ? 4 : 3;
    Segments[I].p_align = 1;
  }
  std::string Bytes(0x204, '\0');
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + sizeof(Header), Segments, sizeof(Segments));
  Bytes.replace(0x100, 3, "AAA");
  Bytes.replace(0x200, 4, "AbAb");
  const auto Path = write("segments.elf", Bytes);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Page = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"pattern":"AA","case_sensitive":true})")));
  ASSERT_TRUE(bool(Page));
  ASSERT_EQ(Page->getAsObject()->getArray("items")->size(), 2u);
  EXPECT_EQ(
      Page->getAsObject()->getArray("items")->back().getAsObject()->getString(
          "addr"),
      "0x400001");
  auto Legacy = llvm::json::parse(
      takeString(neverd_search_string(Session, "AA", 1, 256)));
  ASSERT_TRUE(bool(Legacy));
  EXPECT_EQ(*Legacy, *Page->getAsObject()->get("items"));
  const unsigned char Pattern[] = {'A', 'A'};
  auto LegacyBytes = llvm::json::parse(
      takeString(neverd_search_bytes(Session, Pattern, 2, 256)));
  ASSERT_TRUE(bool(LegacyBytes));
  ASSERT_EQ(LegacyBytes->getAsArray()->size(), Legacy->getAsArray()->size());
  for (size_t I = 0; I < LegacyBytes->getAsArray()->size(); ++I)
    EXPECT_EQ((*LegacyBytes->getAsArray())[I].getAsObject()->getString("addr"),
              (*Legacy->getAsArray())[I].getAsObject()->getString("addr"));
  auto Gap = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"pattern":"AAAAb","case_sensitive":true})")));
  ASSERT_TRUE(bool(Gap));
  EXPECT_TRUE(Gap->getAsObject()->getArray("items")->empty());
  auto Back = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"pattern":"ab","backward":true,"limit":1})")));
  ASSERT_TRUE(bool(Back));
  EXPECT_EQ(Back->getAsObject()->getString("next_address"), "0x500002");
  auto Before = llvm::json::parse(takeString(neverd_search_page(
      Session, R"({"pattern":"AA","backward":true,"from":"0x400000"})")));
  ASSERT_TRUE(bool(Before));
  EXPECT_TRUE(Before->getAsObject()->getArray("items")->empty());
}
} // namespace
