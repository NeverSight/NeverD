//===- FunctionDisasmCAPITests.cpp - Recovered native instruction pages ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Public SDK boundaries use the recovered CFG without changing raw decode.

#include "gtest/gtest.h"

#include "neverd/ir/low/LowIR.h"
#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {

class FunctionDisasmCAPI : public testing::Test {
protected:
  neverd_session_t Session = nullptr;
  llvm::SmallString<128> Path;
  static constexpr uint64_t Entry = 0x400078;

  void SetUp() override {
    // A computed branch over an unused E9.
    load(62, {0xb8, 0x78, 0x00, 0x40, 0x00, 0x83, 0xc0, 0x0b, 0xff, 0xe0, 0xe9,
              0xc3, 0x90, 0x90, 0x90, 0x90});
  }

  /// Loads \p Code for ELF machine \p Machine as one executable segment
  /// whose first byte is the entry.
  void load(uint16_t Machine, const std::vector<uint8_t> &Code,
            uint32_t Flags = 0) {
    if (!Path.empty())
      (void)llvm::sys::fs::remove(Path);
    ASSERT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-cfg-view", "elf", Path));
    std::vector<uint8_t> Image(120, 0);
    Image.insert(Image.end(), Code.begin(), Code.end());
    const auto Put = [&](size_t Offset, uint64_t Value, unsigned Bytes) {
      for (unsigned I = 0; I < Bytes; ++I)
        Image[Offset + I] = uint8_t(Value >> (I * 8));
    };
    Image[0] = 0x7f;
    Image[1] = 'E';
    Image[2] = 'L';
    Image[3] = 'F';
    Image[4] = 2;
    Image[5] = 1;
    Image[6] = 1;
    Put(16, 2, 2);
    Put(18, Machine, 2);
    Put(20, 1, 4);
    Put(24, Entry, 8);
    Put(32, 64, 8);
    Put(48, Flags, 4);
    Put(52, 64, 2);
    Put(54, 56, 2);
    Put(56, 1, 2);
    Put(64, 1, 4);
    Put(68, 5, 4);
    Put(80, 0x400000, 8);
    Put(88, 0x400000, 8);
    Put(96, Image.size(), 8);
    Put(104, Image.size(), 8);
    Put(112, 4096, 8);
    std::error_code Error;
    llvm::raw_fd_ostream Output(Path, Error);
    ASSERT_FALSE(Error);
    Output.write(reinterpret_cast<const char *>(Image.data()), Image.size());
    Output.close();
    if (Session)
      neverd_session_destroy(Session);
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  }

  void TearDown() override {
    neverd_session_destroy(Session);
    if (!Path.empty())
      (void)llvm::sys::fs::remove(Path);
  }

  llvm::json::Value take(const char *Raw) {
    EXPECT_NE(Raw, nullptr);
    if (!Raw)
      return nullptr;
    auto Parsed = llvm::json::parse(Raw);
    neverd_free_string(Raw);
    EXPECT_TRUE(bool(Parsed));
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      return nullptr;
    }
    return std::move(*Parsed);
  }
};

TEST_F(FunctionDisasmCAPI, RawRowsKeepCanonicalFieldsAcrossOptions) {
  // A RIP-relative load, leave, direct jump and ret, then a truncated prefix.
  load(62, {0x48, 0x8b, 0x3d, 0x00, 0x01, 0x00, 0x00, 0xc9, 0xeb, 0x00, 0xc3,
            0x66});
  for (unsigned Options = 0; Options < 8; ++Options) {
    SCOPED_TRACE(Options);
    const char *Raw = neverd_disasm_json_ex(Session, Entry, 12, Options);
    ASSERT_NE(Raw, nullptr);
    const std::string Text(Raw);
    const auto Result = take(Raw);
    const auto *Rows = Result.getAsArray();
    ASSERT_NE(Rows, nullptr);
    ASSERT_EQ(Rows->size(), 4u);
    std::string Canonical;
    llvm::raw_string_ostream(Canonical) << Result;
    EXPECT_EQ(Text, Canonical);
    const auto *Load = Rows->front().getAsObject();
    const auto *Leave = (*Rows)[1].getAsObject();
    const auto *Jump = (*Rows)[2].getAsObject();
    ASSERT_TRUE(Load && Leave && Jump);
    EXPECT_EQ(Load->getString("bytes"), "488b3d00010000");
    EXPECT_EQ(Load->getString("mnemonic"), "mov");
    EXPECT_EQ(Leave->getString("mnemonic"), "leave");
    EXPECT_EQ(Jump->getString("bytes"), "eb00");
    EXPECT_EQ(Load->getArray("operand_bits") != nullptr,
              bool(Options & NEVERD_DISASM_OPERANDS));
    EXPECT_EQ(Load->getArray("refs") != nullptr,
              bool(Options & NEVERD_DISASM_FLOW));
    EXPECT_EQ(Leave->get("sp") != nullptr, bool(Options & NEVERD_DISASM_STACK));
    EXPECT_EQ(Jump->get("target") != nullptr,
              bool(Options & NEVERD_DISASM_FLOW));
    if (Options & NEVERD_DISASM_STACK)
      EXPECT_EQ(Leave->getString("sp_base"), "rbp");
    if (Options & NEVERD_DISASM_FLOW)
      EXPECT_EQ(Jump->getString("target"), "0x400082");
  }
  auto Tail = take(neverd_disasm_json(Session, Entry + 11, 1));
  ASSERT_NE(Tail.getAsArray(), nullptr);
  EXPECT_TRUE(Tail.getAsArray()->empty());
}

TEST_F(FunctionDisasmCAPI, RawAndRecoveredRowsKeepWidthsAndSignedStackMoves) {
  // sub rsp, 40; movzx eax, byte ptr [rsp + 1]; add rsp, 40; ret.
  load(62, {0x48, 0x83, 0xec, 0x28, 0x0f, 0xb6, 0x44, 0x24, 0x01, 0x48, 0x83,
            0xc4, 0x28, 0xc3});
  const auto Canonical = [&](const char *Raw) {
    const std::string Text = Raw ? Raw : "";
    auto Value = take(Raw);
    std::string Printed;
    llvm::raw_string_ostream(Printed) << Value;
    EXPECT_EQ(Text, Printed);
    return Value;
  };
  for (unsigned Options = 0; Options < 8; ++Options) {
    SCOPED_TRACE(Options);
    const auto Listing = Canonical(neverd_disasm_json_ex(
        Session, Entry, std::numeric_limits<int>::max(), Options));
    const auto Page =
        Canonical(neverd_function_disasm_json(Session, Entry, 0, 4, Options));
    const auto *Rows = Listing.getAsArray();
    ASSERT_TRUE(Rows && Page.getAsObject());
    ASSERT_EQ(Rows->size(), 4u);
    const auto *Recovered = Page.getAsObject()->getArray("instructions");
    ASSERT_NE(Recovered, nullptr);
    EXPECT_EQ(*Recovered, *Rows);
    const auto *Load = (*Rows)[1].getAsObject();
    ASSERT_NE(Load, nullptr);
    EXPECT_EQ(Load->getString("addr"), "0x40007C");
    EXPECT_EQ(Load->getString("bytes"), "0fb6442401");
    if (Options & NEVERD_DISASM_OPERANDS) {
      const auto *Widths = Load->getArray("operand_bits");
      ASSERT_NE(Widths, nullptr);
      EXPECT_EQ(*Widths, (llvm::json::Array{32, 8}));
      const auto *Ret = Rows->back().getAsObject();
      ASSERT_TRUE(Ret && Ret->getArray("operand_bits"));
      EXPECT_TRUE(Ret->getArray("operand_bits")->empty());
    }
    if (Options & NEVERD_DISASM_STACK) {
      EXPECT_EQ(Rows->front().getAsObject()->getInteger("sp"), -40);
      EXPECT_EQ((*Rows)[2].getAsObject()->getInteger("sp"), 40);
    }
  }
}

TEST_F(FunctionDisasmCAPI, PagesFollowTheCFGAndRawDecodeStaysLinear) {
  auto First = take(
      neverd_function_disasm_json(Session, Entry, 0, 3, NEVERD_DISASM_FLOW));
  const auto *Page = First.getAsObject();
  ASSERT_NE(Page, nullptr);
  EXPECT_EQ(Page->getString("next_address"), "0x400083");
  EXPECT_EQ(Page->getBoolean("lift_complete"), true);
  const auto *Rows = Page->getArray("instructions");
  ASSERT_NE(Rows, nullptr);
  ASSERT_EQ(Rows->size(), 3u);
  const auto *Branch = Rows->back().getAsObject();
  ASSERT_NE(Branch, nullptr);
  EXPECT_EQ(Branch->getString("flow"), "jump");
  EXPECT_EQ(Branch->getString("target"), "0x400083");
  auto Last = take(neverd_function_disasm_json(Session, Entry, Entry + 10,
                                               std::numeric_limits<int>::max(),
                                               NEVERD_DISASM_FLOW));
  ASSERT_NE(Last.getAsObject(), nullptr);
  const auto *Tail = Last.getAsObject()->getArray("instructions");
  ASSERT_NE(Tail, nullptr);
  ASSERT_EQ(Tail->size(), 1u);
  EXPECT_EQ(Tail->front().getAsObject()->getString("mnemonic"), "ret");
  EXPECT_EQ(Tail->front().getAsObject()->getString("addr"), "0x400083");
  EXPECT_TRUE(Last.getAsObject()->get("next_address")->kind() ==
              llvm::json::Value::Null);
  auto Raw =
      take(neverd_disasm_json_ex(Session, Entry + 10, 1, NEVERD_DISASM_FLOW));
  ASSERT_NE(Raw.getAsArray(), nullptr);
  ASSERT_EQ(Raw.getAsArray()->size(), 1u);
  EXPECT_EQ(Raw.getAsArray()->front().getAsObject()->getString("mnemonic"),
            "jmp");
  auto One = take(neverd_function_disasm_json(Session, Entry, 0, 0, 0));
  ASSERT_NE(One.getAsObject(), nullptr);
  EXPECT_EQ(One.getAsObject()->getArray("instructions")->size(), 1u);
}

TEST_F(FunctionDisasmCAPI, AConditionalTailCallListsOnlyItsOwnCode) {
  // The entry calls A and B; A is `cbz x0, B; ret`. A's recovered CFG
  // reaches B through a synthetic stub that owns none of B's bytes.
  constexpr uint64_t TailCaller = Entry + 0x10;
  std::vector<uint8_t> Code;
  for (const uint32_t Word :
       {0x94000004u, 0x94000005u, 0xD65F03C0u, 0xD503201Fu, 0xB4000040u,
        0xD65F03C0u, 0xD65F03C0u})
    for (unsigned Shift = 0; Shift < 32; Shift += 8)
      Code.push_back(uint8_t(Word >> Shift));
  load(183, Code);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  auto View = take(neverd_function_disasm_json(Session, TailCaller, 0, 16,
                                               NEVERD_DISASM_FLOW));
  const auto *Page = View.getAsObject();
  ASSERT_NE(Page, nullptr);
  const auto *Rows = Page->getArray("instructions");
  ASSERT_NE(Rows, nullptr);
  ASSERT_EQ(Rows->size(), 2u);
  EXPECT_EQ(Rows->front().getAsObject()->getString("mnemonic"), "cbz");
  EXPECT_EQ(Rows->back().getAsObject()->getString("mnemonic"), "ret");
  EXPECT_EQ(neverd_instruction_ir_json(Session, TailCaller, TailCaller + 8),
            nullptr);
  const auto Head =
      take(neverd_instruction_ir_json(Session, TailCaller, TailCaller));
  ASSERT_NE(Head.getAsObject(), nullptr);
  EXPECT_EQ(Head.getAsObject()->getString("architecture"), "aarch64");
}

TEST_F(FunctionDisasmCAPI, OnlyExactRecoveredStartsHaveInstructionIR) {
  for (uint64_t Offset : {1u, 10u, 12u}) {
    EXPECT_EQ(neverd_instruction_ir_json(Session, Entry, Entry + Offset),
              nullptr);
    const char *Error = neverd_last_error(Session);
    ASSERT_NE(Error, nullptr);
    EXPECT_NE(std::string(Error).find("no recovered instruction starts"),
              std::string::npos);
    neverd_free_string(Error);
  }
  const auto Branch =
      take(neverd_instruction_ir_json(Session, Entry, Entry + 8));
  ASSERT_NE(Branch.getAsObject(), nullptr);
  EXPECT_EQ(Branch.getAsObject()->getInteger("schema_version"), 1);
  EXPECT_EQ(Branch.getAsObject()->getBoolean("analysis_only"), false);
  EXPECT_EQ(Branch.getAsObject()->getBoolean("lift_complete"), true);
  const auto *Rows = Branch.getAsObject()->getArray("occurrences");
  ASSERT_NE(Rows, nullptr);
  ASSERT_EQ(Rows->size(), 1u);
  const auto &Row = *Rows->front().getAsObject();
  EXPECT_EQ(Row.getString("bytes"), "ffe0");
  const auto *Ops = Row.getArray("operations");
  ASSERT_NE(Ops, nullptr);
  ASSERT_FALSE(Ops->empty());
  // Function recovery already resolved JMP RAX. An isolated lift would
  // still have an INDIR_BR here.
  const auto &Transfer = *Ops->back().getAsObject();
  EXPECT_EQ(Transfer.getString("opcode"), "BRANCH");
  EXPECT_EQ(
      Transfer.getArray("inputs")->front().getAsObject()->getString("offset"),
      "0x400083");
}

TEST_F(FunctionDisasmCAPI, RejectedBodiesReportTheFailingInstruction) {
  // The first body ends inside a two-byte opcode. FNOP in the second body
  // decodes but has no lifter semantics.
  for (bool Truncated : {true, false}) {
    if (Truncated)
      load(62, {0x90, 0x0f});
    else
      load(62, {0x90, 0xd9, 0xd0, 0xc3});
    EXPECT_EQ(neverd_instruction_ir_json(Session, Entry, Entry + 1), nullptr);
    const char *Error = neverd_last_error(Session);
    ASSERT_NE(Error, nullptr);
    const std::string Message(Error);
    neverd_free_string(Error);
    EXPECT_NE(
        Message.find(Truncated ? "decode failure" : "unsupported instruction"),
        std::string::npos)
        << Message;
    EXPECT_NE(Message.find("0x400079"), std::string::npos) << Message;
  }
}

TEST_F(FunctionDisasmCAPI, InstructionOperandsKeepWidthsAndAtomicMemoryFacts) {
  // movabs rax, 0xfedcba9876543210; xchg gs:[rdi], rax; ret
  load(62, {0x48, 0xb8, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 0x65,
            0x48, 0x87, 0x07, 0xc3});
  const auto Head = take(neverd_instruction_ir_json(Session, Entry, Entry));
  ASSERT_NE(Head.getAsObject(), nullptr);
  const auto &Row =
      *Head.getAsObject()->getArray("occurrences")->front().getAsObject();
  const auto &Move = *Row.getArray("operations")->back().getAsObject();
  const auto &Value = *Move.getArray("inputs")->front().getAsObject();
  EXPECT_EQ(Value.getString("space"), "constant");
  EXPECT_EQ(Value.getInteger("size"), 8);
  EXPECT_EQ(Value.getString("offset"), "0xFEDCBA9876543210");
  EXPECT_EQ(Move.getObject("output")->getString("space"), "register");
  const auto Exchange =
      take(neverd_instruction_ir_json(Session, Entry, Entry + 10));
  ASSERT_NE(Exchange.getAsObject(), nullptr);
  const auto &Memory =
      *Exchange.getAsObject()->getArray("occurrences")->front().getAsObject();
  bool Found = false;
  for (const auto &Item : *Memory.getArray("operations")) {
    const auto &Op = *Item.getAsObject();
    if (Op.getString("opcode") == "ATOMIC_XCHG") {
      EXPECT_EQ(Op.getString("address_space"), "gs");
      EXPECT_EQ(Op.getString("ordering"), "seq_cst");
      Found = true;
    }
  }
  EXPECT_TRUE(Found);
}

TEST_F(FunctionDisasmCAPI, IntegerELFTargetsExposeTheirOwnInstructionIR) {
  // addi a0,a0,3; ret and addi r3,r3,3; blr, respectively.
  for (bool PowerPC : {false, true}) {
    SCOPED_TRACE(PowerPC);
    if (PowerPC)
      load(21, {0x03, 0x00, 0x63, 0x38, 0x20, 0x00, 0x80, 0x4e}, 2);
    else
      load(243, {0x13, 0x05, 0x35, 0x00, 0x67, 0x80, 0x00, 0x00});
    const auto View = take(neverd_instruction_ir_json(Session, Entry, Entry));
    ASSERT_NE(View.getAsObject(), nullptr);
    EXPECT_EQ(View.getAsObject()->getString("architecture"),
              PowerPC ? "powerpc64le" : "riscv64");
    const auto &Row =
        *View.getAsObject()->getArray("occurrences")->front().getAsObject();
    EXPECT_EQ(Row.getInteger("size"), 4);
    EXPECT_EQ(Row.getInteger("unit_size"), 4);
    const auto *Ops = Row.getArray("operations");
    ASSERT_NE(Ops, nullptr);
    EXPECT_TRUE(std::any_of(Ops->begin(), Ops->end(), [](const auto &Value) {
      return Value.getAsObject()->getString("opcode") == "INT_ADD";
    }));
  }
}

TEST(FunctionDisasmSize, RecoveredRangesStopBeforeAnotherEntry) {
  neverd::LowFunc Function;
  Function.Entry = 0x1000;
  for (const auto &[Begin, End] :
       {std::pair{0x1200u, 0x1220u}, std::pair{0x1000u, 0x1010u},
        std::pair{0x1010u, 0x1020u}}) {
    neverd::LowBlock Block;
    Block.StartAddr = Begin;
    Block.EndAddr = End;
    Function.Blocks.push_back(Block);
  }
  for (const auto &[OtherEntry, Expected] :
       {std::pair{0x1010u, 0x10u}, std::pair{0x1100u, 0x20u},
        std::pair{0x1200u, 0x20u}, std::pair{0x1300u, 0x220u}}) {
    SCOPED_TRACE(OtherEntry);
    EXPECT_EQ(
        Function.contiguousSize([&](neverd::va_t Begin, neverd::va_t End) {
          return Begin <= OtherEntry && OtherEntry < End;
        }),
        Expected);
  }
}

TEST(FunctionDisasmFailure, RejectsNullAndUnloadedSessions) {
  EXPECT_EQ(neverd_function_disasm_json(nullptr, 0, 0, 1, 0), nullptr);
  EXPECT_EQ(neverd_instruction_ir_json(nullptr, 0, 0), nullptr);
  auto Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  EXPECT_EQ(neverd_function_disasm_json(Session, 0, 0, 1, 0), nullptr);
  EXPECT_EQ(neverd_instruction_ir_json(Session, 0, 0), nullptr);
  const char *Error = neverd_last_error(Session);
  ASSERT_NE(Error, nullptr);
  EXPECT_NE(std::string(Error).find("loaded native"), std::string::npos);
  neverd_free_string(Error);
  neverd_session_destroy(Session);
}

} // namespace
