//===- IRReferenceExampleTests.cpp - The engine runs the IR examples ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A worked example of the IR reference (resources/ir/ops.json) records the
/// result that scripts/ir_help.py computed with a Python evaluator. That
/// evaluator was written from the operations' descriptions, so a slip in it
/// would sit in front of a reader looking exactly like a fact. This test asks
/// the engine's own concrete executor, NdOpEmulator, the same questions and
/// requires the same answers, so the two implementations of every operation
/// have to agree before an example ships.
///
/// Registers get slots of their own, memory the example mentions is written
/// with STORE operations on constant addresses of a writable page and read back
/// with LOAD, and a recorded `after` is compared as an integer, a flag or a
/// float according to what it shows. Two lists name what is not compared: the
/// transfers of control, whose examples show a `pc` the executor does not
/// report, and the operations the executor has no model of, which must keep
/// declining so that the day it learns one the example is compared too.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#ifndef NEVERD_IR_OPS_JSON
#error "NEVERD_IR_OPS_JSON must name resources/ir/ops.json"
#endif

namespace neverd {
namespace {

/// Operations whose examples are not run, and why. A transfer of control ends
/// the linear run the executor models: it reports no target, only that the
/// path stopped, so the example's `pc` has nothing to be compared with.
const std::map<std::string, const char *> &notRun() {
  static const std::map<std::string, const char *> Table = {
      {"BRANCH", "control flow ends the executor's linear run"},
      {"COND_BR", "control flow ends the executor's linear run"},
      {"INDIR_BR", "control flow ends the executor's linear run"},
  };
  return Table;
}

/// Operations the executor has no model of: it declines them in strict mode.
/// Every example of each must decline; one that runs is compared and the
/// operation has to leave this list, so the list cannot outlive the gap.
const std::set<std::string> &notModelled() {
  static const std::set<std::string> Table = {
      "FLOAT_CEIL",      "FLOAT_EQUAL",     "FLOAT_FLOAT2FLOAT", "FLOAT_FLOOR",
      "FLOAT_ISNAN",     "FLOAT_LESSEQUAL", "FLOAT_MAX",         "FLOAT_MAXNUM",
      "FLOAT_MIN",       "FLOAT_MINNUM",    "FLOAT_NOTEQUAL",    "FLOAT_ROUND",
      "FLOAT_ROUNDEVEN", "FLOAT_TRUNC"};
  return Table;
}

const std::map<std::string, NdOp> &opcodes() {
  static const std::map<std::string, NdOp> Table = {
#define NEVERD_IR_EXAMPLE_OP(NAME) {#NAME, NdOp::NAME},
      ND_OP_LIST(NEVERD_IR_EXAMPLE_OP)
#undef NEVERD_IR_EXAMPLE_OP
  };
  return Table;
}

uint64_t mask(unsigned Size) {
  return Size >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (8 * Size)) - 1;
}

std::optional<uint64_t> parseInteger(llvm::StringRef Text) {
  const bool Negative = Text.consume_front("-");
  uint64_t Value = 0;
  if (Text.empty() || Text.getAsInteger(0, Value))
    return std::nullopt;
  return Negative ? UINT64_C(0) - Value : Value;
}

struct Operand {
  std::string Name;
  unsigned Size = 0;
  bool Constant = false;
  uint64_t Value = 0;
};

struct Parsed {
  std::string Mnemonic;
  NdOp Opcode = NdOp::NOP;
  std::optional<Operand> Output;
  std::vector<Operand> Inputs;
};

std::optional<Operand> parseOperand(llvm::StringRef Token) {
  const auto Colon = Token.rfind(':');
  if (Colon == llvm::StringRef::npos)
    return std::nullopt;
  Operand Result;
  Result.Name = Token.substr(0, Colon).str();
  unsigned Size = 0;
  if (Token.substr(Colon + 1).getAsInteger(10, Size) || Size == 0 || Size > 8)
    return std::nullopt;
  Result.Size = Size;
  Result.Constant = !Result.Name.empty() &&
                    std::isdigit(static_cast<unsigned char>(Result.Name[0]));
  if (Result.Constant) {
    const auto Value = parseInteger(Result.Name);
    if (!Value)
      return std::nullopt;
    Result.Value = *Value & mask(Size);
  }
  return Result;
}

std::optional<Parsed> parseOp(llvm::StringRef Text) {
  llvm::SmallVector<llvm::StringRef, 8> Tokens;
  Text.split(Tokens, ' ', -1, /*KeepEmpty=*/false);
  if (Tokens.empty())
    return std::nullopt;
  Parsed Result;
  Result.Mnemonic = Tokens[0].str();
  const auto Known = opcodes().find(Result.Mnemonic);
  if (Known == opcodes().end())
    return std::nullopt;
  Result.Opcode = Known->second;
  size_t Next = 1;
  if (Tokens.size() >= 3 && Tokens[2] == "=") {
    Result.Output = parseOperand(Tokens[1]);
    if (!Result.Output || Result.Output->Constant)
      return std::nullopt;
    Next = 3;
  }
  for (; Next < Tokens.size(); ++Next) {
    const auto Input = parseOperand(Tokens[Next]);
    if (!Input)
      return std::nullopt;
    Result.Inputs.push_back(*Input);
  }
  return Result;
}

/// Inputs that hold a float: every floating-point operation reads floats
/// except the two that convert an integer.
bool readsFloats(const std::string &Mnemonic) {
  return llvm::StringRef(Mnemonic).starts_with("FLOAT_") &&
         Mnemonic != "FLOAT_INT2FLOAT" && Mnemonic != "FLOAT_UINT2FLOAT";
}

/// Outputs that hold a float: the same operations, minus the ones that answer
/// with a flag or an integer.
bool writesFloat(const std::string &Mnemonic) {
  static const std::set<std::string> Other = {
      "FLOAT_EQUAL", "FLOAT_NOTEQUAL",  "FLOAT_LESS",       "FLOAT_LESSEQUAL",
      "FLOAT_ISNAN", "FLOAT_FLOAT2INT", "FLOAT_FLOAT2UINT", "FLOAT_TRUNC"};
  return llvm::StringRef(Mnemonic).starts_with("FLOAT_") &&
         !Other.contains(Mnemonic);
}

std::optional<uint64_t> floatBits(llvm::StringRef Text, unsigned Size) {
  if (Text.starts_with("0x") || Text.starts_with("0X")) {
    const auto Bits = parseInteger(Text);
    return Bits ? std::optional<uint64_t>(*Bits & mask(Size)) : std::nullopt;
  }
  const std::string Owned = Text.str();
  char *End = nullptr;
  const double Value = std::strtod(Owned.c_str(), &End);
  if (End == Owned.c_str() || *End != '\0')
    return std::nullopt;
  if (Size == 4)
    return std::bit_cast<uint32_t>(static_cast<float>(Value));
  if (Size == 8)
    return std::bit_cast<uint64_t>(Value);
  return std::nullopt;
}

struct Memory {
  uint64_t Address = 0;
  unsigned Size = 0;
};

/// "[0x1000]:4" names four bytes of memory.
std::optional<Memory> parseMemory(llvm::StringRef Name) {
  if (!Name.consume_front("["))
    return std::nullopt;
  const auto Close = Name.find("]:");
  if (Close == llvm::StringRef::npos)
    return std::nullopt;
  Memory Result;
  const auto Address = parseInteger(Name.substr(0, Close));
  unsigned Size = 0;
  if (!Address || Name.substr(Close + 2).getAsInteger(10, Size) || Size == 0 ||
      Size > 8)
    return std::nullopt;
  Result.Address = *Address;
  Result.Size = Size;
  return Result;
}

NdVar variable(uint64_t Offset, unsigned Size) {
  return NdVar::reg(Offset, static_cast<uint16_t>(Size));
}

LowOp storeOp(uint64_t Address, uint64_t Value, unsigned Size) {
  LowOp Op;
  Op.Opcode = NdOp::STORE;
  Op.addInput(NdVar::cst(Address, 8));
  Op.addInput(NdVar::cst(Value, static_cast<uint16_t>(Size)));
  return Op;
}

LowOp loadOp(uint64_t Scratch, uint64_t Address, unsigned Size) {
  LowOp Op;
  Op.Opcode = NdOp::LOAD;
  Op.Output = variable(Scratch, Size);
  Op.addInput(NdVar::cst(Address, 8));
  return Op;
}

std::string shown(uint64_t Value) {
  char Buffer[32];
  std::snprintf(Buffer, sizeof(Buffer), "%#llx",
                static_cast<unsigned long long>(Value));
  return Buffer;
}

/// What running one example produced and how it compared.
struct Outcome {
  bool Ran = false;
  std::vector<std::string> Problems;
};

Outcome runExample(const std::string &Key, unsigned Index,
                   const llvm::json::Object &Example) {
  Outcome Result;
  const auto Describe = [&](const std::string &Message) {
    Result.Problems.push_back(Key + " example " + std::to_string(Index) + ": " +
                              Message);
  };
  const auto OpText = Example.getString("op");
  if (!OpText) {
    Describe("has no op");
    return Result;
  }
  const auto Op = parseOp(*OpText);
  if (!Op) {
    Describe("the op text '" + OpText->str() + "' does not parse");
    return Result;
  }
  if (notRun().contains(Op->Mnemonic))
    return Result;

  // One slot per name, far enough apart that no two overlap.
  std::map<std::string, uint64_t> Slots;
  const auto SlotOf = [&](const std::string &Name) {
    return Slots.try_emplace(Name, 0x100 + 0x10 * Slots.size()).first->second;
  };
  std::map<std::string, unsigned> Sizes;
  for (const auto &Input : Op->Inputs)
    if (!Input.Constant) {
      SlotOf(Input.Name);
      Sizes[Input.Name] = Input.Size;
    }
  if (Op->Output) {
    SlotOf(Op->Output->Name);
    Sizes[Op->Output->Name] = Op->Output->Size;
  }

  // A page of writable memory at 0x1000 for the examples that touch memory,
  // in an x86-64 image because the atomic exchange is modelled for x86 only.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Page;
  Page.Name = ".data";
  Page.VA = 0x1000;
  Page.Size = Page.FileSz = 0x1000;
  Page.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Page.Data.assign(0x1000, 0);
  Image.Segments.push_back(Page);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);

  const auto *Before = Example.getArray("before");
  if (Before)
    for (const auto &Item : *Before) {
      const auto *Pair = Item.getAsArray();
      if (!Pair || Pair->size() != 2 || !(*Pair)[0].getAsString() ||
          !(*Pair)[1].getAsString()) {
        Describe("a before entry is not [name, value]");
        return Result;
      }
      const llvm::StringRef Name = *(*Pair)[0].getAsString();
      const llvm::StringRef Text = *(*Pair)[1].getAsString();
      if (const auto Cell = parseMemory(Name)) {
        const auto Value = parseInteger(Text);
        if (!Value) {
          Describe("the value of " + Name.str() + " does not parse");
          return Result;
        }
        if (!Emulator.step(storeOp(Cell->Address, *Value & mask(Cell->Size),
                                   Cell->Size))) {
          Describe("the executor refused to seed " + Name.str());
          return Result;
        }
        continue;
      }
      const auto Size = Sizes.find(Name.str());
      if (Size == Sizes.end()) {
        Describe("before names " + Name.str() + ", which the op does not use");
        return Result;
      }
      const auto Bits = readsFloats(Op->Mnemonic)
                            ? floatBits(Text, Size->second)
                            : parseInteger(Text);
      if (!Bits) {
        Describe("the value of " + Name.str() + " does not parse");
        return Result;
      }
      Emulator.setRegister(Slots.at(Name.str()), *Bits & mask(Size->second));
    }

  LowOp Low;
  Low.Opcode = Op->Opcode;
  if (Op->Mnemonic.starts_with("ATOMIC_"))
    Low.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  if (Op->Output)
    Low.Output = variable(Slots.at(Op->Output->Name), Op->Output->Size);
  for (const auto &Input : Op->Inputs)
    Low.addInput(Input.Constant ? NdVar::cst(Input.Value,
                                             static_cast<uint16_t>(Input.Size))
                                : variable(Slots.at(Input.Name), Input.Size));
  if (!Emulator.step(Low))
    return Result; // not run: the caller decides whether that is allowed
  Result.Ran = true;

  const auto *After = Example.getArray("after");
  if (!After || After->empty()) {
    Describe("has no recorded result");
    return Result;
  }
  for (const auto &Item : *After) {
    const auto *Pair = Item.getAsArray();
    if (!Pair || Pair->size() != 2 || !(*Pair)[0].getAsString() ||
        !(*Pair)[1].getAsString()) {
      Describe("an after entry is not [name, value]");
      continue;
    }
    const llvm::StringRef Name = *(*Pair)[0].getAsString();
    const llvm::StringRef Recorded = *(*Pair)[1].getAsString();
    unsigned Size = 0;
    std::optional<uint64_t> Actual;
    if (const auto Cell = parseMemory(Name)) {
      Size = Cell->Size;
      const uint64_t Scratch = 0x100 + 0x10 * (Slots.size() + 1);
      if (Emulator.step(loadOp(Scratch, Cell->Address, Size)))
        Actual = Emulator.getRegister(Scratch);
    } else {
      const auto Known = Sizes.find(Name.str());
      if (Known == Sizes.end()) {
        Describe("after names " + Name.str() + ", which the op does not use");
        continue;
      }
      Size = Known->second;
      Actual = Emulator.getRegister(Slots.at(Name.str()));
    }
    if (!Actual) {
      Describe("the executor holds no value for " + Name.str());
      continue;
    }
    const uint64_t Bits = *Actual & mask(Size);

    const bool Float =
        Op->Output && Name == Op->Output->Name && writesFloat(Op->Mnemonic);
    if (Float) {
      const auto Wanted = floatBits(Recorded, Size);
      if (!Wanted) {
        Describe("the recorded " + Name.str() + " '" + Recorded.str() +
                 "' does not parse as a float");
        continue;
      }
      const double Value = Size == 4 ? static_cast<double>(std::bit_cast<float>(
                                           static_cast<uint32_t>(Bits)))
                                     : std::bit_cast<double>(Bits);
      const bool WantedNaN =
          Recorded.starts_with("nan") || Recorded.starts_with("-nan");
      if (WantedNaN ? !std::isnan(Value) : Bits != *Wanted)
        Describe(Name.str() + " is recorded as " + Recorded.str() + " (" +
                 shown(*Wanted) + ") but the executor produced " + shown(Bits));
      continue;
    }
    const auto Wanted = parseInteger(Recorded);
    if (!Wanted) {
      Describe("the recorded " + Name.str() + " '" + Recorded.str() +
               "' does not parse as an integer");
      continue;
    }
    if ((*Wanted & mask(Size)) != Bits)
      Describe(Name.str() + " is recorded as " + Recorded.str() +
               " but the executor produced " + shown(Bits));
  }
  return Result;
}

llvm::json::Value readOps() {
  auto Buffer = llvm::MemoryBuffer::getFile(NEVERD_IR_OPS_JSON);
  EXPECT_TRUE(static_cast<bool>(Buffer)) << NEVERD_IR_OPS_JSON;
  if (!Buffer)
    return nullptr;
  auto Parsed = llvm::json::parse((*Buffer)->getBuffer());
  EXPECT_TRUE(static_cast<bool>(Parsed));
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return nullptr;
  }
  return std::move(*Parsed);
}

TEST(IRReferenceExamples, TheEngineComputesWhatEveryExampleRecords) {
  const auto Document = readOps();
  const auto *Root = Document.getAsObject();
  ASSERT_NE(Root, nullptr);
  const auto *Entries = Root->getObject("entries");
  ASSERT_NE(Entries, nullptr);

  unsigned Ran = 0, Total = 0;
  std::set<std::string> Declined, Modelled;
  for (const auto &[Key, Entry] : *Entries) {
    const auto *Object = Entry.getAsObject();
    ASSERT_NE(Object, nullptr) << Key.str();
    const auto *Examples = Object->getArray("examples");
    if (!Examples)
      continue;
    unsigned Index = 0;
    for (const auto &Item : *Examples) {
      ++Index;
      ++Total;
      const auto *Example = Item.getAsObject();
      ASSERT_NE(Example, nullptr) << Key.str();
      const auto Result = runExample(Key.str(), Index, *Example);
      for (const auto &Problem : Result.Problems)
        ADD_FAILURE() << Problem;
      if (Result.Ran) {
        ++Ran;
        if (notModelled().contains(Key.str()))
          Modelled.insert(Key.str());
      } else if (Result.Problems.empty() && !notRun().contains(Key.str()) &&
                 !notModelled().contains(Key.str())) {
        Declined.insert(Key.str());
      }
    }
  }

  std::string Names;
  for (const auto &Name : Declined)
    Names += Name + " ";
  EXPECT_TRUE(Declined.empty())
      << "the executor declined the examples of: " << Names
      << "(an operation it has no model of belongs in notModelled())";
  for (const auto &Name : Modelled)
    ADD_FAILURE() << Name
                  << " runs now: remove it from notModelled() so that its "
                     "examples stay compared";
  // The lists above are meant to stay short; most of the examples must run.
  EXPECT_GT(Ran, Total * 2 / 3) << Ran << " of " << Total << " ran";
  RecordProperty("examples_run", std::to_string(Ran));
  RecordProperty("examples_total", std::to_string(Total));
}

} // namespace
} // namespace neverd
