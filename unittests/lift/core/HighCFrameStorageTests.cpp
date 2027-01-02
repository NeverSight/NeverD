//===- HighCFrameStorageTests.cpp - Frames printed by their objects ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// HighC declares the objects of a frame some address of which leaves its
/// function, not the bytes between them. Each case prints a function whose
/// frame's regions are known, looks at what it declares and runs it.
///
//===----------------------------------------------------------------------===//

#include "HighBodyBuilder.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
using namespace neverd::high_body;

/// A function whose frame begins 56 bytes below the entry stack pointer.
struct Printed : Function {
  explicit Printed(std::vector<FrameRegion> Regions) {
    F.FrameSize = 56;
    F.ObjectRegions.emplace().Regions = std::move(Regions);
    // What the function declares stands before this.
    call("start", {});
  }

  /// The address of the byte \p Disp from the entry stack pointer.
  static ExprPtr at(int64_t Disp) {
    const ExprPtr Entry =
        variable(MedVar::Reg, 4, getTargetRegInfo(Arch::X64).StackPointer);
    return Disp ? plus(Entry, number(static_cast<uint64_t>(Disp))) : Entry;
  }

  /// What the function declares, in one line.
  std::string declares() const {
    const std::string Source = source();
    llvm::StringRef Text = Source;
    Text = Text.split(") {\n").second.split("start(").first;
    std::string Line;
    for (const char C : Text)
      if (C != ' ' && C != '\n')
        Line += C;
      else if (!Line.empty() && Line.back() != ' ')
        Line += ' ';
    EXPECT_FALSE(Line.empty()) << Source;
    return llvm::StringRef(Line).trim().str();
  }

  void runs(const std::string &After) const {
    Function::runs("int start(void) { return 0; }\n" + After);
  }
};

using P = Printed;

/// An object of the frame that debug information describes, by its place from
/// the entry stack pointer.
class OneObject : public NullDebugContext {
public:
  VariableSym Object;
  OneObject(std::string Name, int64_t Disp,
            TypeRef Type = NdType::makeInt(8, false)) {
    Object.Name = std::move(Name);
    Object.StackOffset = Disp;
    Object.Type = std::move(Type);
  }
  std::optional<VariableSym>
  resolveFrameVariable(va_t, int64_t Offset) const override {
    return Offset == Object.StackOffset ? std::optional(Object) : std::nullopt;
  }
  bool hasInfo() const override { return true; }
};

/// Several of them.
class Objects : public NullDebugContext {
public:
  std::map<int64_t, VariableSym> Known;
  Objects &has(const std::string &Name, int64_t Disp, TypeRef Type = Word) {
    VariableSym &Object = Known[Disp];
    Object.Name = Name;
    Object.StackOffset = Disp;
    Object.Type = std::move(Type);
    return *this;
  }
  std::optional<VariableSym>
  resolveFrameVariable(va_t, int64_t Offset) const override {
    const auto It = Known.find(Offset);
    return It == Known.end() ? std::nullopt : std::optional(It->second);
  }
  void forEachVariableName(
      va_t, llvm::function_ref<void(llvm::StringRef)> Visit) const override {
    for (const auto &[Disp, Object] : Known)
      Visit(Object.Name);
  }
  bool hasInfo() const override { return true; }
};

/// Eight bytes, or \p Size, at \p Disp.
ExprPtr word(int64_t Disp, uint16_t Size = 8) {
  return P::load(P::at(Disp), NdType::makeInt(Size, false));
}

/// A callee that changes the eight bytes at an address, which it gets as the
/// number the call passes.
constexpr char kChange[] = R"(
  int change(uintptr_t object) {
    *(uint64_t *)object += 100;
    return 0;
  }
)";

/// One that changes four bytes.
constexpr char kHalve[] = R"(
  int halve(uintptr_t object) { return *(uint32_t *)object /= 2; }
)";

TEST(HighCFrameStorage, OnlyWhatACalleeGetsTheAddressOfStaysTogether) {
  // change(&s.second) goes back to s.first.
  Printed C({{-40, -24}, {-16, 0}});
  C.store(P::at(-8), P::parameter(0))
      .store(P::at(-16), number(7, 4))
      .store(P::at(-12), number(9, 4))
      .store(P::at(-40), P::parameter(1))
      .store(P::at(-32), number(1))
      .call("change", {P::at(-32)})
      .returns(plus(plus(plus(word(-40), word(-32)), word(-8)),
                    P::step(NdOp::INT_MULT, word(-16, 4), word(-12, 4))));
  EXPECT_EQ(C.declares(),
            "struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; } stack_storage; uint32_t var_m10; uint64_t var_m8; "
            "uint32_t var_mC;");
  C.runs(R"(
    int change(uintptr_t second) {
      uint64_t *object = (uint64_t *)second - 1;
      object[0] *= 3;
      object[1] += 5;
      return 0;
    }
    int main(void) { return f(1000, 20) != 1000 + 60 + 6 + 63; }
  )");
}

TEST(HighCFrameStorage, TheRecordNamesWhatTheFunctionUses) {
  // What a call fills or copies by a constant count belongs to an object, up
  // to where its region ends. Nothing uses the rest, unless the address goes
  // elsewhere as well. The padding the compiler makes by itself has no name.
  const auto Clears = [](uint64_t Count, int64_t Other = 0,
                         bool Passed = false) {
    Printed C({{-40, -8}});
    C.store(P::at(-40), P::parameter(0));
    if (Other)
      C.store(P::at(Other), number(1, 4));
    C.call("memset", {P::at(-40), number(0), number(Count)});
    if (Passed)
      C.call("change", {P::at(-40)});
    C.returns(word(-40));
    EXPECT_EQ(C.declares().find("_Alignas(16) struct frame_1000 { uint64_t "
                                "var_m28; "),
              0u);
    return llvm::StringRef(C.declares()).split("var_m28; ").second.str();
  };
  EXPECT_EQ(Clears(8), "uint8_t gap8[24]; } stack_storage;");
  EXPECT_EQ(Clears(12),
            "uint8_t var_m20[4]; uint8_t gapC[20]; } stack_storage;");
  EXPECT_EQ(Clears(12, -20), "uint8_t var_m20[4]; uint8_t gapC[8]; uint32_t "
                             "var_m14; uint8_t gap18[8]; } stack_storage;");
  EXPECT_EQ(Clears(28, -20), "uint8_t var_m20[12]; uint32_t var_m14; uint8_t "
                             "var_m10[4]; } stack_storage;");
  EXPECT_EQ(Clears(32), "uint8_t var_m20[24]; } stack_storage;");
  EXPECT_EQ(Clears(8, 0, true), "uint8_t var_m20[24]; } stack_storage;");
  EXPECT_EQ(Clears(12, -20, true),
            "uint8_t var_m20[4]; uint8_t var_m1C[8]; uint32_t var_m14; "
            "uint8_t var_m10[8]; } stack_storage;");

  // The storage holds no less than the call fills.
  Printed Past({{-40, -8}});
  Past.store(P::at(-40), P::parameter(0))
      .call("memset", {P::at(-40), number(0), number(40)})
      .returns(word(-40));
  EXPECT_EQ(Past.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[32]; uint64_t "
            "var_m28; uint8_t var_m20[32]; } stack_storage;");

  Printed Both({{-40, -24}, {-16, 0}});
  Both.store(P::at(-40), P::parameter(0))
      .store(P::at(-16), P::parameter(1))
      .call("memcpy", {P::at(-40), P::at(-16), number(12)})
      .returns(word(-40));
  EXPECT_EQ(Both.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint8_t "
            "var_m20[4]; uint64_t var_m10; uint8_t var_m8[4]; } "
            "stack_storage;");
  Both.runs("\nint main(void) { return f(1, 2) != 2; }\n");

  Printed Padded({{-40, -8}});
  Padded.store(P::at(-40), number(1, 4))
      .store(P::at(-32), P::parameter(0))
      .store(P::at(-24), P::parameter(1))
      .store(P::at(-16), number(1, 4))
      .call("change", {P::at(-40)})
      .returns(plus(word(-32), word(-24)));
  EXPECT_EQ(Padded.declares(),
            "_Alignas(16) struct frame_1000 { uint32_t var_m28; uint64_t "
            "var_m20; uint64_t var_m18; uint32_t var_m10; } stack_storage;");
  Padded.runs(R"(
    int change(uintptr_t object) {
      uint64_t *words = (uint64_t *)object;
      words[1] += *(uint32_t *)(words + 3) + *(uint32_t *)object;
      return 0;
    }
    int main(void) { return f(10, 5) != 17; }
  )");
}

TEST(HighCFrameStorage, OnlyACountTellsWhatACallFills) {
  // Not one no frame holds, nor what a pointer that is a value leads to.
  Printed Large({});
  Large.F.ObjectRegions.reset();
  Large.store(P::at(-40), P::parameter(0))
      .call("memset", {P::at(-40), number(0), number(4096)})
      .returns(word(-40));
  EXPECT_EQ(Large.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[32]; uint64_t "
            "var_m28; uint8_t gap28[32]; } stack_storage;");
  Printed Valued({{-40, -8}});
  Valued.store(P::at(-40), P::parameter(0))
      .store(P::at(-20), number(1, 4))
      .call("memset", {P::at(-40), P::at(-24), number(16)})
      .returns(word(-40));
  EXPECT_EQ(Valued.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint8_t "
            "var_m20[8]; uint8_t var_m18[4]; uint32_t var_m14; uint8_t "
            "var_m10[8]; } stack_storage;");
  // An array of the debug information that goes on past the region is no
  // member. What the call fills is one.
  OneObject Debug("floats", -40,
                  NdType::makeArray(NdType::makeFloat(4), 4, 16));
  Printed Short({{-40, -28}});
  Short.Debug = &Debug;
  Short.call("memset", {P::at(-40), number(0), number(12)})
      .returns(word(-36, 4));
  EXPECT_EQ(
      Short.declares(),
      "_Alignas(8) struct frame_1000 { uint8_t floats[12]; } stack_storage;");
}

TEST(HighCFrameStorage, ALockedUpdateReadsItsOperands) {
  // It publishes the address of an object.
  Printed C({{-40, -32}, {-16, -8}});
  auto Publish = P::step(NdOp::ATOMIC_XCHG, P::parameter(1), P::at(-16));
  Publish->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  C.store(P::at(-40), number(3))
      .store(P::at(-16), P::parameter(0))
      .does(Publish)
      .call("poke", {})
      .returns(plus(word(-16), word(-40)));
  EXPECT_EQ(C.declares(), "struct frame_1000 { uint64_t var_m10; } "
                          "stack_storage; uint64_t var_m28;");
  C.runs(R"(
    uint64_t place;
    int poke(void) {
      *(uint64_t *)(uintptr_t)place += 100;
      return 0;
    }
    int main(void) { return f(5, (uintptr_t)&place) != 108; }
  )");
  // One of the word at the stack pointer keeps the return address as it is.
  Printed Fence({{-40, -32}});
  auto Update = P::step(NdOp::ATOMIC_ADD, P::at(0), number(0));
  Update->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  Update->SourceReturnSlotOffset = 0;
  Fence.store(P::at(-40), P::parameter(0))
      .does(Update)
      .call("change", {P::at(-40)})
      .returns(word(-40));
  EXPECT_EQ(Fence.declares(),
            "struct frame_1000 { uint64_t var_m28; } stack_storage;");
  Fence.runs(std::string(kChange) +
             "int main(void) { return f(1, 2) != 101; }\n");
}

TEST(HighCFrameStorage, WhatNoAddressLeavesIsALocal) {
  // Accesses that share bytes share a local, and one of sixteen bytes keeps
  // the alignment its access may rely on.
  Printed Straddled({{-40, -32}, {-24, 0}});
  Straddled.store(P::at(-40), P::parameter(1))
      .store(P::at(-16), P::parameter(0))
      .store(P::at(-12), P::parameter(1))
      .call("change", {P::at(-40)})
      .returns(plus(plus(word(-16), word(-12)), word(-40)));
  EXPECT_EQ(Straddled.declares(), "struct frame_1000 { uint64_t var_m28; } "
                                  "stack_storage; uint8_t var_m10[12];");
  Straddled.runs(std::string(kChange) +
                 "int main(void) { return f(5, 7) != 0x700000005 + 7 + 107; "
                 "}\n");

  const TypeRef Sixteen = NdType::makeInt(16, false);
  Printed Wide({{-48, -40}, {-24, 0}});
  Wide.store(P::at(-48), P::parameter(1))
      .store(P::at(-24), P::load(P::parameter(0), Sixteen))
      .call("change", {P::at(-48)})
      .store(P::parameter(1), P::load(P::at(-24), Sixteen))
      .returns(word(-48));
  EXPECT_EQ(Wide.declares().find(
                "struct frame_1000 { uint64_t var_m30; } "
                "stack_storage; _Alignas(16) unsigned __int128 var_m18;"),
            0u)
      << Wide.declares();

  // A locked update is an access as well.
  Printed Locked({{-40, -32}, {-16, -8}});
  Locked.store(P::at(-16), P::parameter(0))
      .store(P::at(-40), P::parameter(1))
      .call("change", {P::at(-40)});
  auto Update = P::step(NdOp::ATOMIC_ADD, P::at(-16), number(5));
  Update->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  Locked.does(Update).returns(plus(word(-16), word(-40)));
  EXPECT_EQ(Locked.declares(), "struct frame_1000 { uint64_t var_m28; } "
                               "stack_storage; uint64_t var_m10;");

  // Only the bytes the stack aligns are aligned like it.
  Printed Unaligned({{-48, -40}, {-32, -8}});
  Unaligned.store(P::at(-48), P::parameter(1))
      .store(P::at(-32), P::load(P::parameter(0), Sixteen))
      .store(P::at(-20), P::parameter(1))
      .call("change", {P::at(-48)})
      .returns(plus(word(-48), plus(word(-32), word(-20))));
  EXPECT_EQ(Unaligned.declares(),
            "struct frame_1000 { uint64_t var_m30; } stack_storage; uint8_t "
            "var_m20[20]; unsigned __int128 memory_value;");
  // One that holds an address needs no conversion to move it.
  Printed Pointer({{-40, -32}, {-16, -8}});
  Pointer.store(P::at(-40), number(1))
      .store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-40)})
      .returns(plus(word(-40), P::load(plus(word(-16), number(8)))));
  EXPECT_NE(Pointer.source().find("*(uint64_t *)(var_m10 + 8)"),
            std::string::npos)
      << Pointer.source();
  Pointer.runs(std::string(kChange) + R"(
    int main(void) {
      const uint64_t words[2] = {3, 4};
      return f((uintptr_t)words, 0) != 105;
    }
  )");
}

TEST(HighCFrameStorage, AnObjectKeepsTheNameDebugInformationGivesIt) {
  // Not that of a parameter.
  const auto Named = [](const std::string &Name, int64_t Disp) {
    OneObject Debug(Name, Disp);
    Printed C({{-40, -32}, {-16, -8}});
    C.Debug = &Debug;
    C.store(P::at(-16), P::parameter(1))
        .store(P::at(-40), P::parameter(1))
        .call("change", {P::at(-40)})
        .returns(plus(plus(word(-16), word(-40)), P::parameter(0)));
    C.runs(std::string(kChange) +
           "int main(void) { return f(1000, 7) != 1114; }\n");
    return C.declares();
  };
  EXPECT_EQ(Named("own", -16), "struct frame_1000 { uint64_t "
                               "var_m28; } stack_storage; uint64_t own;");
  EXPECT_EQ(Named("handed", -40), "struct frame_1000 { uint64_t "
                                  "handed; } stack_storage; uint64_t var_m10;");
  EXPECT_EQ(Named("a", -16), "struct frame_1000 { uint64_t "
                             "var_m28; } stack_storage; uint64_t a_;");
  // Nor that of another place.
  EXPECT_EQ(Named("var_m28", -16),
            "struct frame_1000 { uint64_t "
            "var_m28; } stack_storage; uint64_t var_m28_;");
  EXPECT_EQ(Named("var_m10", -16),
            "struct frame_1000 { uint64_t "
            "var_m28; } stack_storage; uint64_t var_m10;");
}

TEST(HighCFrameStorage, ANumberTellsOneActivationFromAnother) {
  // The guard is mixed with the stack pointer and comes back the same.
  const auto Mixes = [](bool Leaves) {
    Printed C({{-40, -32}, {-16, -8}});
    C.store(P::at(-40), P::parameter(1))
        .store(P::at(-16), P::step(NdOp::INT_XOR, P::parameter(0), P::at(0)));
    if (Leaves)
      C.call("change", {P::at(-40)});
    C.returns(plus(P::step(NdOp::INT_XOR, word(-16), P::at(0)), word(-40)));
    C.runs(std::string(kChange) + "int main(void) { return f(77, 5) != " +
           (Leaves ? "182" : "82") + "; }\n");
    return C.declares();
  };
  EXPECT_EQ(Mixes(true), "_Alignas(16) struct frame_1000 { uint64_t var_m28; } "
                         "stack_storage; const uintptr_t frame_base = "
                         "(uintptr_t)&stack_storage + 40; uint64_t var_m10;");
  EXPECT_EQ(Mixes(false),
            "_Alignas(16) uint8_t stack_storage[16]; const uintptr_t "
            "frame_base = (uintptr_t)stack_storage + 8; uint64_t var_m10; "
            "uint64_t var_m28;");

  // The stack's alignment tells the lowest bits of an address, and a number
  // that leads to memory is where its byte is.
  const auto Uses = [](NdOp Op, uint64_t Operand, bool ByNumber,
                       uint64_t Expected) {
    Printed C({{-40, -32}, {-16, -8}});
    C.F.ObjectRegions->ByNumber = ByNumber;
    C.store(P::at(-16), P::parameter(0))
        .store(P::at(-40), P::parameter(1))
        .call("change", {P::at(-40)});
    ExprPtr Number = P::step(Op, P::at(-16), number(Operand));
    if (Op != NdOp::INT_AND)
      Number = P::step(NdOp::INT_SUB, Number,
                       P::step(Op, P::at(-16), number(Operand)));
    C.returns(plus(plus(word(-16), word(-40)), Number));
    C.runs(std::string(kChange) + "int main(void) { return f(1000, 20) != " +
           std::to_string(1120 + Expected) + "; }\n");
    return C.declares();
  };
  const std::string Apart =
      "struct frame_1000 { uint64_t var_m28; } stack_storage; uint64_t "
      "var_m10;";
  const std::string Together = "struct frame_1000 { uint64_t var_m28; uint64_t "
                               "var_m10; } stack_storage;";
  EXPECT_EQ(Uses(NdOp::INT_AND, 15, false, 8), "_Alignas(16) " + Together);
  EXPECT_EQ(Uses(NdOp::INT_AND, 15, true, 8), "_Alignas(16) " + Together);
  EXPECT_EQ(Uses(NdOp::INT_RIGHT, 9, false, 0), "_Alignas(16) " + Apart);
  EXPECT_EQ(Uses(NdOp::INT_RIGHT, 9, true, 0), "_Alignas(16) " + Together);
}

TEST(HighCFrameStorage, ANumberThatLeadsToMemoryIsAnAddress) {
  // Half of the address leaves in each of two words.
  Printed C({{-24, -8}});
  C.F.ObjectRegions->ByNumber = true;
  const auto Halves = [](NdOp Op, uint64_t By) {
    return P::step(Op, P::at(-24), number(By));
  };
  C.store(P::at(-24), P::parameter(0))
      .call("join",
            {Halves(NdOp::INT_AND, 0xFFFFFFFF), Halves(NdOp::INT_RIGHT, 32)})
      .returns(word(-24));
  EXPECT_EQ(C.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m18; uint8_t "
            "var_m10[8]; } stack_storage;");
  C.runs(R"(
    int join(uint64_t low, uint64_t high) {
      uint64_t *object = (uint64_t *)(uintptr_t)(low | high << 32);
      object[0] += object[1] = 100;
      return 0;
    }
    int main(void) { return f(1, 2) != 101; }
  )");
}

TEST(HighCFrameStorage, AnIndexReachesTheOneObjectThereIs) {
  // One the regions do not know of may start in any of them.
  for (const bool Known : {false, true}) {
    Printed C(Known ? std::vector<FrameRegion>{{-40, -8}}
                    : std::vector<FrameRegion>{{-40, -24}, {-16, -8}});
    C.F.ObjectRegions->Indexed = Known;
    C.store(P::at(-40), number(3))
        .store(P::at(-32), number(4))
        .store(P::at(-16), P::parameter(1))
        .returns(plus(
            word(-16),
            P::load(plus(P::at(-40), P::step(NdOp::INT_MULT, P::parameter(0),
                                             number(8))))));
    EXPECT_EQ(
        C.declares(),
        "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
        "var_m20; uint8_t var_m18[8]; uint64_t var_m10; } stack_storage;");
    C.runs("\nint main(void) { return f(0, 10) != 13 || f(1, 10) != 14 || "
           "f(3, 10) != 20; }\n");
  }
  // Its base may be as aligned as the stack, where the object is not.
  Printed Low({{-32, -8}});
  Low.F.ObjectRegions->Indexed = true;
  Low.store(P::at(-32), number(3))
      .returns(P::load(plus(
          P::at(-32), P::step(NdOp::INT_MULT, P::parameter(0), number(8)))));
  EXPECT_EQ(Low.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint64_t "
            "var_m20; uint8_t var_m18[16]; } stack_storage;");
}

TEST(HighCFrameStorage, AChoiceOnlyAccessesGoThroughLeavesALocal) {
  // `p = a ? a : &local;` where two accesses share the address.
  const TypeRef Half = NdType::makeInt(4, false);
  const ExprPtr Address = P::variable(MedVar::Temp, 5);
  const auto Reads = [&](ExprPtr Value, uint64_t Own, uint64_t Callers,
                         bool Widely = false) {
    ExprPtr Choice =
        HighExpr::makeBinop(NdOp::SELECT, P::parameter(0), P::parameter(0));
    Choice->Operands.push_back(P::at(-16));
    Choice->Type = Word;
    Printed C({{-16, -8}});
    C.store(P::at(-16), number(7, 4))
        .store(P::at(-12), number(9, 4))
        .set(Address, Choice);
    if (Widely)
      C.set(P::load(Address), number(uint64_t{11} << 32 | 3));
    C.store(Address,
            P::step(NdOp::INT_ADD, P::load(Address, Half), number(1, 4), Half))
        .returns(plus(plus(word(-16, 4), word(-12, 4)), std::move(Value)));
    C.runs("int second(uintptr_t object) { return ((int *)object)[1]; }\n"
           "int main(void) {\n  uint32_t x[2] = {5, 6};\n  return f(0, 0) != " +
           std::to_string(Own) +
           "u || f((uintptr_t)x, 0) != " + std::to_string(Callers) + "u;\n}\n");
    return C.declares();
  };
  EXPECT_EQ(Reads(P::load(Address, Half), 25, 22),
            "uint32_t var_m10; uint32_t var_mC; uint64_t t5;");
  // Anything else reaches bytes next to the ones the local has.
  const std::string Together =
      "_Alignas(8) struct frame_1000 { uint32_t var_m10; uint32_t var_mC; } "
      "stack_storage; uint64_t t5;";
  EXPECT_EQ(Reads(P::load(Address, NdType::makeInt(1, false)), 25, 22),
            Together);
  EXPECT_EQ(Reads(P::load(Address), 25 + (uint64_t{9} << 32),
                  22 + (uint64_t{6} << 32)),
            Together);
  EXPECT_EQ(Reads(P::load(plus(Address, number(4)), Half), 26, 22), Together);
  EXPECT_EQ(Reads(P::called("second", {Address}, Half), 26, 22), Together);
  EXPECT_EQ(Reads(P::load(Address, Half), 19, 20, true), Together);
}

/// The address of a frame's object in a variable that another way sets as well,
/// and one that takes it from there.
const ExprPtr Held = P::variable(MedVar::Temp, 5);
const ExprPtr Taken = P::variable(MedVar::Temp, 6);

ExprPtr from(int64_t Step) {
  return plus(Held, number(static_cast<uint64_t>(Step)));
}

ExprPtr chosen(ExprPtr If, ExprPtr A, ExprPtr B) {
  ExprPtr Choice = P::step(NdOp::SELECT, std::move(If), std::move(A));
  Choice->Operands.push_back(std::move(B));
  return Choice;
}

using Uses = std::function<void(Printed &)>;

Uses reads(ExprPtr Place, TypeRef Type = Word) {
  return [=](Printed &C) { C.does(P::called("take", {P::load(Place, Type)})); };
}

/// Reads \p Step bytes past \p Address through another variable.
Uses through(ExprPtr Address, int64_t Step) {
  return [=](Printed &C) {
    C.set(Taken, P::parameter(1)).set(Taken, Address);
    reads(plus(Taken, number(static_cast<uint64_t>(Step))))(C);
  };
}

/// Whether a frame with two objects, [-40, -24) and [-16, 0), prints whole.
/// The function does \p Then with \p Start, an address of the first one, in
/// Held. The regions said which place that is, but the text no longer does.
bool keepsWhole(const Uses &Then, ExprPtr Start = P::at(-40),
                bool Indexed = false) {
  Printed C({{-40, -24}, {-16, 0}});
  C.F.ObjectRegions->Indexed = Indexed;
  C.store(P::at(-40), number(1))
      .store(P::at(-32), number(2))
      .store(P::at(-16), number(3))
      .store(P::at(-8), number(4))
      .set(Held, P::parameter(0))
      .set(Held, std::move(Start));
  Then(C);
  C.call("change", {P::at(-40)})
      .call("change", {P::at(-16)})
      .returns(plus(word(-32), word(-8)));
  // The two objects lie next to each other unless it holds the whole frame.
  return C.declares().find("var_m20; uint64_t var_m10;") == std::string::npos;
}

TEST(HighCFrameStorage, ForwardedPointerMemberKeepsItsTypeInStorage) {
  const TypeRef Pointer = NdType::makePtr(NdType::makeInt(4));
  const TypeRef Queue = NdType::makeNamedRecord("queue", 40);
  Queue->FieldDisplayNames = {"tag", "items", "back", "count"};
  Queue->FieldDisplayOffsets = {0, 8, 24, 32};
  Queue->FieldDisplayTypes = {Word, NdType::makeArray(Pointer, 2, 16), Pointer,
                              Word};
  struct Fixture : OneObject {
    using OneObject::OneObject;
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym Fn;
      Fn.Name = "fill";
      Fn.Addr = Address;
      Fn.ReturnType = NdType::makeInt(4);
      Fn.Params = {{"p", NdType::makePtr(Object.Type)}, {"bits", Word}};
      return Fn;
    }
  } Debug("q", -40, Queue);
  auto Compare = [](const char *Name, va_t Entry, int64_t Disp) {
    Function C;
    C.F.Name = Name;
    C.F.Entry = Entry;
    C.F.FrameSize = 56;
    C.F.ObjectRegions.emplace().Regions = {{-40, 0}};
    C.does(HighExpr::makeCall("fill", 0x2000, {P::at(-40), P::parameter(0)}))
        .set(Held, word(Disp))
        .returns(P::step(NdOp::INT_EQUAL, Held, P::parameter(1)));
    return C.F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct queue { uint64_t tag; int32_t *items[2]; "
                       "int32_t *back; uint64_t count; };\n";
    Definitions.Records = Definitions.Tags = {{"queue", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Compare("item", 0x1000, -24),
                                   Compare("last", 0x3000, -16),
                                   Compare("count", 0x4000, -8)},
                                  OS, Options, &Debug));
  EXPECT_NE(Source.find(".items[1]"), std::string::npos) << Source;
  EXPECT_NE(Source.find(".back"), std::string::npos) << Source;
  EXPECT_NE(Source.find(".count == b"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
int fill(struct queue *q, uint64_t bits) {
  q->count = bits;
  q->back = q->items[1] = (int32_t *)(uintptr_t)bits;
  return 0;
}
int main(void) {
  int32_t x[2];
  uintptr_t a = (uintptr_t)x, b = (uintptr_t)(x + 1);
  return !item(a, a) || item(a, b) || !item(0, 0) || item(0, a) ||
         !last(a, a) || last(a, b) || !last(0, 0) || last(0, a) ||
         !count(a, a) || count(a, b) || !count(0, 0) || count(0, a);
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(HighCFrameStorage, AVariableNamesItsPlaceWhereverItIsSet) {
  // `for (p = &x; n; n--) { if (again) p = q; p[1] += 3; q = p; }` reads `q`
  // ahead of what sets it, and no way gives either another address.
  const auto Sums = [&](ExprPtr Next) {
    const auto NotZero = [](int64_t Disp) {
      return P::step(NdOp::INT_NOTEQUAL, word(Disp), number(0));
    };
    Printed C({{-40, -24}, {-16, 0}});
    C.store(P::at(-40), number(1))
        .store(P::at(-32), number(2))
        .store(P::at(-16), P::parameter(0))
        .store(P::at(-8), number(0))
        .set(Held, P::at(-40))
        .loops(
            NotZero(-16),
            Function()
                .loops(NotZero(-8),
                       Function().set(Held, Taken).store(P::at(-8), number(0)))
                .store(plus(Held, number(8)),
                       plus(P::load(plus(Held, number(8))), number(3)))
                .set(Taken, std::move(Next))
                .store(P::at(-8), number(1))
                .store(P::at(-16),
                       P::step(NdOp::INT_SUB, word(-16), number(1))))
        .call("change", {P::at(-40)})
        .returns(plus(word(-40), word(-32)));
    return C;
  };
  const Printed Same = Sums(Held);
  EXPECT_EQ(Same.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; } stack_storage; uint64_t var_m10; uint64_t var_m8;");
  EXPECT_NE(Same.source().find("stack_storage.var_m20 += 3;"),
            std::string::npos)
      << Same.source();
  Same.runs(std::string(kChange) +
            "int main(void) { return f(4, 0) != 101 + 14; }\n");
  // One that moves on is a variable.
  const Printed Other = Sums(plus(Held, number(0)));
  EXPECT_EQ(Other.source(), Same.source());
  const Printed Moves = Sums(P::step(NdOp::INT_SUB, Held, number(8)));
  EXPECT_NE(Moves.source().find("t5 = t6;"), std::string::npos)
      << Moves.source();
  // A frame pointer that lies in a record goes from there to other objects.
  const TypeRef Pair = NdType::makeNamedRecord("pair", 16);
  Pair->FieldDisplayNames = {"first", "second"};
  Pair->FieldDisplayOffsets = {0, 8};
  Pair->FieldDisplayTypes = {Word, Word};
  Printed Inside({{-40, -24}, {-16, 0}});
  Inside.store(P::at(-40), P::called("make", {}, Pair))
      .set(Held, P::at(-32))
      .store(Held, number(2))
      .store(plus(Held, number(16)), number(3))
      .store(plus(Held, number(24)), number(4))
      .call("change", {P::at(-40)})
      .call("change", {plus(Held, number(16))})
      .returns(plus(word(-32), plus(word(-16), word(-8))));
  EXPECT_EQ(Inside.source().find("t5"), std::string::npos) << Inside.source();
  EXPECT_EQ(Inside.source().find("gap"), std::string::npos) << Inside.source();
}

TEST(HighCFrameStorage, AVariableHasAPlaceWhereEveryWayGivesItOne) {
  // p = &x; if (b) p = &y; *p += 10;
  const Function ToX = Function().set(Held, P::at(-40));
  const Function ToY = Function().set(Held, P::at(-16));
  const Function Nothing = Function().call("start", {});
  const ExprPtr A = P::parameter(0), B = P::parameter(1);
  const auto Adds = [&](const Uses &Sets) {
    Printed C({{-40, -32}, {-16, -8}});
    C.store(P::at(-40), number(1)).store(P::at(-16), number(2));
    Sets(C);
    C.store(Held, plus(P::load(Held), number(10)))
        .call("change", {P::at(-40)})
        .call("change", {P::at(-16)})
        .returns(
            plus(P::step(NdOp::INT_MULT, word(-40), number(1000)), word(-16)));
    return C;
  };
  const auto Runs = [&](const Uses &Sets) {
    Adds([&](Printed &C) {
      C.set(Held, P::at(-40));
      Sets(C);
    }).runs(std::string(kChange) + R"(
      int main(void) {
        return f(0, 0) != 111102 || f(0, 1) != 101112 || f(1, 0) != 111102;
      }
    )");
  };
  Runs([&](Printed &C) { C.decides(B, ToY); });
  Runs([&](Printed &C) {
    C.decides(P::step(NdOp::INT_EQUAL, B, number(0)), Nothing, ToY);
  });
  Runs([&](Printed &C) { C.switches(B, {Nothing, ToY}, Nothing); });
  Runs([&](Printed &C) { C.switches(B, {Nothing}, ToY); });
  Runs([&](Printed &C) { C.decides(B, ToY).decides(A, ToX); });
  // A handler sets the function's variable, a cleanup one of its own.
  const auto Moves = [&](StmtKind Kind, HighEHClauseKind Clause) {
    const std::string Source = Adds([&](Printed &C) {
                                 HighStmt Try;
                                 Try.Kind = Kind;
                                 Try.EHIsReducible = true;
                                 Try.Body = Nothing.F.Body;
                                 Try.EHClauses.emplace_back().Kind = Clause;
                                 Try.EHClauseBodies.push_back(ToY.F.Body);
                                 C.set(Held, P::at(-40)).add(std::move(Try));
                               }).source();
    return Source.find("stack_storage.var_m28 += 10;") == std::string::npos;
  };
  EXPECT_TRUE(Moves(StmtKind::SEHTry, HighEHClauseKind::SEHExcept));
  EXPECT_FALSE(Moves(StmtKind::CxxTry, HighEHClauseKind::CxxCleanup));
  // A parameter holds what the caller passed first.
  Printed Passed({{-40, -32}, {-16, -8}});
  Passed.store(P::at(-40), number(1))
      .store(P::at(-16), A)
      .set(A, P::at(-40))
      .store(A, plus(P::load(A), number(10)))
      .call("change", {P::at(-40)})
      .call("change", {P::at(-16)})
      .returns(plus(word(-40), word(-16)));
  Passed.runs(std::string(kChange) +
              "int main(void) { return f(5, 0) != 111 + 105; }\n");
}

TEST(HighCFrameStorage, WhatAVariableLeadsToLiesInItsObject) {
  const TypeRef Half = NdType::makeInt(4, false);
  EXPECT_FALSE(keepsWhole(reads(Held)));
  EXPECT_FALSE(keepsWhole(reads(from(8))));
  EXPECT_FALSE(keepsWhole(reads(from(12), Half)));
  EXPECT_TRUE(keepsWhole(reads(from(12))));
  EXPECT_TRUE(keepsWhole(reads(from(16), Half)));
  EXPECT_TRUE(keepsWhole(reads(from(24))));
  EXPECT_TRUE(keepsWhole(reads(from(-1), Half)));
  EXPECT_TRUE(keepsWhole(reads(P::step(NdOp::INT_SUB, Held, number(8)))));
  EXPECT_FALSE(keepsWhole(reads(P::step(NdOp::INT_SUB, from(16), number(8)))));
  EXPECT_FALSE(
      keepsWhole(reads(plus(from(16), number(uint32_t(-8), /*Size=*/4)))));
  EXPECT_FALSE(keepsWhole(reads(plus(number(8), Held))));
  EXPECT_TRUE(keepsWhole(reads(plus(number(24), Held))));
  // It starts where the function takes it, past the object's first byte too.
  EXPECT_TRUE(keepsWhole(reads(from(16), Half), P::at(-32)));
  EXPECT_FALSE(keepsWhole(reads(from(-8)), P::at(-32)));
  // Another variable takes it from there, or a choice.
  EXPECT_FALSE(keepsWhole(through(Held, 8)));
  EXPECT_TRUE(keepsWhole(through(Held, 24)));
  EXPECT_FALSE(keepsWhole(through(from(16), -8)));
  EXPECT_TRUE(keepsWhole(through(from(16), 8)));
  const ExprPtr A = P::parameter(0), B = P::parameter(1);
  EXPECT_FALSE(keepsWhole(through(chosen(B, A, Held), 8)));
  EXPECT_TRUE(keepsWhole(through(chosen(B, A, Held), 24)));
  EXPECT_TRUE(keepsWhole(through(chosen(B, Held, A), 24)));
  // So does one that begins in either object.
  const ExprPtr Either = chosen(B, P::at(-40), P::at(-16));
  EXPECT_FALSE(keepsWhole(reads(plus(Either, number(8)))));
  EXPECT_TRUE(keepsWhole(reads(plus(Either, number(12)))));
  // A loop that moves it ahead only comes back to what it left.
  const auto Loops = [](int64_t Step, int64_t Last) {
    return [=](Printed &C) {
      C.loops(P::load(Held), Function().set(Held, from(Step)));
      reads(from(Last))(C);
    };
  };
  EXPECT_FALSE(keepsWhole(Loops(8, 0)));
  EXPECT_FALSE(keepsWhole(Loops(8, -8)));
  EXPECT_TRUE(keepsWhole(Loops(-8, -8)));
  EXPECT_TRUE(keepsWhole(Loops(8, 24)));
  // One with more places than the walk follows may lead anywhere.
  const auto Moves = [&](std::initializer_list<uint64_t> Steps) {
    return [=](Printed &C) {
      C.set(Taken, B).set(Taken, Held);
      for (const uint64_t Step : Steps)
        C.set(Taken, chosen(B, Taken, plus(Held, number(Step))));
      reads(Taken, NdType::makeInt(1, false))(C);
    };
  };
  EXPECT_FALSE(keepsWhole(Moves({1, 2, 3, 4, 5, 6, 7})));
  EXPECT_TRUE(keepsWhole(Moves({1, 2, 3, 4, 5, 6, 7, 8})));
}

TEST(HighCFrameStorage, EveryUseOfAnAddressCounts) {
  const ExprPtr B = P::parameter(1), Past = from(24);
  // The function writes there, copies, adds to it, or hands the address on.
  EXPECT_FALSE(keepsWhole([](Printed &C) { C.store(from(8), number(5)); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) { C.store(Past, number(5)); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) { C.set(P::load(Past), B); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) { C.store(B, Past); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) { C.set(P::load(B), Past); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) {
    C.set(HighExpr::makeBitCast(P::load(Past), Word), B);
  }));
  const auto Updates = [](ExprPtr Place, ExprPtr By) {
    return [=](Printed &C) {
      const ExprPtr Update = P::step(NdOp::ATOMIC_XCHG, Place, By);
      Update->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      C.does(Update);
    };
  };
  EXPECT_FALSE(keepsWhole(Updates(from(8), number(5))));
  EXPECT_TRUE(keepsWhole(Updates(from(12), number(5))));
  EXPECT_TRUE(keepsWhole(Updates(B, Past)));
  EXPECT_FALSE(keepsWhole([](Printed &C) { C.call("take", {from(16)}); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) { C.call("take", {Past}); }));
  EXPECT_TRUE(keepsWhole([&](Printed &C) {
    const ExprPtr Call = P::called("", {});
    Call->IndirectTarget = Past;
    C.does(Call);
  }));
  EXPECT_TRUE(
      keepsWhole([&](Printed &C) { C.decides(B, Function().returns(Past)); }));
  // It chooses a way by what lies there, or reads it in a filter.
  const Function Nothing = Function().call("start", {});
  EXPECT_TRUE(
      keepsWhole([&](Printed &C) { C.decides(P::load(Past), Nothing); }));
  EXPECT_TRUE(keepsWhole(
      [&](Printed &C) { C.switches(P::load(Past), {Nothing}, Nothing); }));
  const auto Filters = [&](ExprPtr Value) {
    return [=](Printed &C) { C.tries(Nothing, Value, Nothing); };
  };
  const auto Stores = [](ExprPtr Place, ExprPtr Value) {
    const ExprPtr Store = P::called("", {Place, Value});
    Store->Kind = ExprKind::Store;
    return Store;
  };
  EXPECT_FALSE(keepsWhole(Filters(P::load(from(8)))));
  EXPECT_TRUE(keepsWhole(Filters(P::load(Past))));
  EXPECT_TRUE(keepsWhole(Filters(Stores(Past, B))));
  EXPECT_TRUE(keepsWhole(Filters(Stores(B, Past))));
  EXPECT_TRUE(
      keepsWhole(Filters(P::called("handles", {Past}, NdType::makeInt(4)))));
  // Of one it compares or chooses by only the number matters.
  EXPECT_FALSE(keepsWhole([&](Printed &C) {
    C.call("take", {P::step(NdOp::INT_EQUAL, Past, B)});
  }));
  EXPECT_FALSE(keepsWhole(
      [&](Printed &C) { C.call("take", {chosen(Past, B, number(5))}); }));
  // A part of one may be put together again.
  const auto Parts = [](ExprPtr Whole) {
    return [=](Printed &C) {
      C.call("take", {P::step(NdOp::SUBBYTES, Whole, number(4),
                              NdType::makeInt(4, false))});
    };
  };
  EXPECT_FALSE(keepsWhole(Parts(from(8))));
  EXPECT_TRUE(keepsWhole(Parts(Past)));
  // One that nothing reads leads nowhere.
  EXPECT_FALSE(keepsWhole([&](Printed &C) { C.set(Taken, Past); }));
  // A check of its alignment that the frame's layout answers prints nothing.
  const auto Checks = [](ExprPtr Place) {
    return [=](Printed &C) {
      const ExprPtr Check = P::called("", {Place, number(16)});
      Check->IntrinsicId = Intrinsic::RequireAligned;
      C.does(Check);
    };
  };
  EXPECT_FALSE(keepsWhole(Checks(P::at(-56))));
  EXPECT_TRUE(keepsWhole(Checks(Past)));
}

TEST(HighCFrameStorage, AnAddressThatMovesByAnythingMayLeaveItsObject) {
  // Unless the regions tell that one of them holds all it reaches.
  const ExprPtr B = P::parameter(1);
  const auto Moves = [](ExprPtr Place) {
    const Uses Reads = reads(Place);
    EXPECT_FALSE(keepsWhole(Reads, P::at(-40), /*Indexed=*/true));
    return keepsWhole(Reads);
  };
  EXPECT_TRUE(Moves(plus(from(8), B)));
  EXPECT_TRUE(Moves(plus(B, from(8))));
  EXPECT_TRUE(Moves(plus(chosen(B, P::at(-40), P::at(-16)), B)));
  EXPECT_TRUE(Moves(plus(P::step(NdOp::INT_SUB, from(8), B), number(8))));
  EXPECT_TRUE(Moves(P::step(NdOp::INT_AND, Held, number(~uint64_t(15)))));
  EXPECT_TRUE(Moves(P::step(NdOp::INT_OR, Held, number(1))));
  EXPECT_TRUE(Moves(P::step(NdOp::INT_OR, Held, B)));
  EXPECT_TRUE(keepsWhole([&](Printed &C) {
    C.set(Taken, B).set(Taken, plus(Held, B));
    reads(Taken)(C);
  }));
  const ExprPtr Far = number(INT64_MAX);
  EXPECT_TRUE(keepsWhole(reads(plus(plus(plus(Held, Far), Far), number(10)))));
  // The distance of two addresses is a number, and what is taken from one.
  const auto Counts = [](ExprPtr From, ExprPtr To) {
    return [=](Printed &C) {
      C.set(Taken, P::parameter(0)).set(Taken, P::at(-16));
      reads(P::step(NdOp::INT_SUB, From, To))(C);
    };
  };
  EXPECT_FALSE(keepsWhole(Counts(from(8), P::at(-40))));
  EXPECT_FALSE(keepsWhole(Counts(from(8), Taken)));
  EXPECT_TRUE(keepsWhole(Counts(from(8), B)));
  EXPECT_TRUE(keepsWhole(Counts(Held, from(24))));
  EXPECT_FALSE(keepsWhole(Counts(number(24), Held)));
  // So are the low bits of one. A mask that clears those keeps an address.
  const auto Masks = [](ExprPtr Place, uint64_t Bits) {
    return [=](Printed &C) {
      C.call("take", {P::step(NdOp::INT_AND, Place, number(Bits))});
    };
  };
  EXPECT_FALSE(keepsWhole(Masks(from(24), 15)));
  EXPECT_TRUE(keepsWhole(Masks(from(24), ~uint64_t(15))));
  Printed Masked({{-48, -40}, {-16, -8}});
  Masked.store(P::at(-48), number(1))
      .store(P::at(-16), number(2))
      .call("change", {P::at(-48)})
      .call("change", {P::at(-16)})
      .returns(plus(P::step(NdOp::INT_AND, P::at(-56), number(15)),
                    plus(word(-48), word(-16))));
  EXPECT_EQ(Masked.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m10; uint64_t "
            "var_m30; } stack_storage; const uintptr_t frame_base = "
            "(uintptr_t)&stack_storage + 56;");
  Masked.runs(std::string(kChange) +
              "int main(void) { return f(0, 0) != 203; }\n");
  // A tag in the bits the stack's alignment leaves clear is a distance.
  const ExprPtr Tagged = P::step(NdOp::INT_OR, P::at(-40), number(1));
  EXPECT_FALSE(keepsWhole(through(Tagged, 7)));
  EXPECT_TRUE(keepsWhole(through(Tagged, 23)));
}

TEST(HighCFrameStorage, AnAddressMovesByWhatIsAddedToIt) {
  const auto Index = [] {
    return P::step(NdOp::INT_MULT, P::parameter(0), number(8));
  };
  const auto Reads = [](ExprPtr Address, uint64_t Third) {
    Printed C({{-40, -24}, {-16, -8}});
    C.store(P::at(-40), number(3))
        .store(P::at(-32), number(4))
        .store(P::at(-16), P::parameter(1))
        .returns(plus(word(-16), P::load(std::move(Address))));
    C.runs("\nint main(void) { return f(0, 10) != " +
           std::to_string(10 + (Third == 3 ? 3 : 10)) +
           " || f(1, 10) != 14 && f(2, 10) != 14 || f(3, 10) != " +
           std::to_string(10 + (Third == 3 ? 10 : 3)) + "; }\n");
    return C.declares();
  };
  EXPECT_EQ(Reads(plus(Index(), P::at(-40)), 3),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; uint8_t var_m18[8]; uint64_t var_m10; } stack_storage;");
  EXPECT_EQ(Reads(P::step(NdOp::INT_SUB, P::at(-16), Index()), 10),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; uint8_t gap10[8]; uint64_t var_m10; } stack_storage;");
  // The distance of two addresses is none.
  Printed Apart({{-40, -24}, {-16, -8}});
  Apart.store(P::at(-40), number(3))
      .store(P::at(-16), P::parameter(1))
      .returns(plus(plus(word(-16), word(-40)),
                    P::step(NdOp::INT_SUB, P::at(-24), P::at(-40))));
  EXPECT_EQ(Apart.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint8_t "
            "var_m20[8]; } stack_storage; uint64_t var_m10;");
  Apart.runs("\nint main(void) { return f(0, 10) != 29; }\n");
  // The regions say what an index they know of can reach.
  Printed Known({{-40, -24}, {-16, -8}});
  Known.F.ObjectRegions->Indexed = true;
  Known.store(P::at(-40), number(3))
      .store(P::at(-32), number(4))
      .store(P::at(-16), P::parameter(1))
      .returns(plus(word(-16), P::load(plus(P::at(-40), Index()))));
  EXPECT_EQ(Known.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; } stack_storage; uint64_t var_m10;");
  Known.runs("\nint main(void) { return f(0, 10) != 13 || f(1, 10) != 14; }\n");
  // An array aligned beyond the stack begins where a mask says.
  Printed Masked({{-56, -8}});
  Masked.F.ObjectRegions->Indexed = true;
  const auto Array = [] {
    return P::step(NdOp::INT_AND, P::at(-25),
                   number(static_cast<uint64_t>(-32)));
  };
  Masked.store(Array(), P::parameter(0))
      .store(plus(Array(), number(8)), P::parameter(1))
      .call("change", {Array()})
      .returns(plus(P::load(Array()), P::load(plus(Array(), number(8)))));
  EXPECT_EQ(Masked.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[31]; uint8_t "
            "var_m19[17]; } stack_storage;");
  Masked.runs(R"(
    int change(uintptr_t object) {
      if (object % 32 == 0)
        *(uint64_t *)object += 100;
      return 0;
    }
    int main(void) { return f(5, 7) != 112; }
  )");
}

TEST(HighCFrameStorage, ATagLeavesAnAddressInItsObject) {
  const auto Tags = [](int64_t Disp, uint64_t Bits, int64_t End,
                       uint64_t Again = 0, bool Read = true) {
    Printed C({{Disp, End}, {-16, -8}});
    const ExprPtr Tagged = P::step(NdOp::INT_OR, P::at(Disp), number(Bits));
    C.store(P::at(Disp), number(1, 4)).store(P::at(-16), P::parameter(1));
    if (!Read)
      C.set(P::variable(MedVar::Temp, 1), Tagged);
    C.call("take", {Read ? Tagged : P::at(Disp), P::at(-16)});
    if (Again)
      C.call("take",
             {P::step(NdOp::INT_OR, P::at(Disp), number(Again)), P::at(-16)});
    C.returns(plus(word(Disp, 4), word(-16)));
    // The entry stack pointer is 8 past a multiple of 16.
    if (Bits < 16 && !((Disp + 8) & Bits) && !Again && Read)
      C.runs("#define TAG " + std::to_string(Bits) + R"(
  int take(uintptr_t tagged, uintptr_t other) {
    if (tagged % 16 % (2 * TAG) != TAG) return 1;
    *(uint32_t *)(tagged - TAG) += 100;
    *(uint64_t *)other += 1000;
    return 0;
  }
  int main(void) { return f(1, 2) != 1103; }
)");
    return C.declares();
  };
  EXPECT_EQ(Tags(-40, 1, -36), "struct frame_1000 { uint64_t var_m10; uint32_t "
                               "var_m28; } stack_storage;");
  // The object lies where the bits the tag takes are clear.
  EXPECT_EQ(Tags(-40, 4, -36), "struct frame_1000 { uint64_t var_m10; uint32_t "
                               "var_m28; } stack_storage;");
  for (const uint64_t Again : {0, 1})
    EXPECT_EQ(Tags(-40, 8, -24, Again),
              "_Alignas(16) struct frame_1000 { uint32_t var_m28; uint8_t "
              "var_m24[12]; uint64_t var_m10; } stack_storage;")
        << Again;
  // Not where nothing reads the address with its tag.
  EXPECT_EQ(Tags(-40, 8, -36, 0, /*Read=*/false),
            "struct frame_1000 { uint64_t var_m10; uint32_t var_m28; } "
            "stack_storage;");
  // What the stack's alignment does not tell of the address may be set.
  EXPECT_EQ(Tags(-32, 8, -28),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint32_t "
            "var_m20; uint8_t var_m1C[12]; uint64_t var_m10; } stack_storage;");
  EXPECT_EQ(Tags(-40, 16, -36),
            "_Alignas(16) struct frame_1000 { uint32_t var_m28; uint8_t "
            "var_m24[20]; uint64_t var_m10; } stack_storage;");
}

TEST(HighCFrameStorage, AnAddressReachesToTheEndOfItsObject) {
  Printed C({{-40, -32}, {-24, -16}});
  C.store(P::at(-40), P::parameter(0))
      .call("fill", {P::at(-24)})
      .returns(word(-40));
  EXPECT_EQ(C.declares(), "_Alignas(8) struct frame_1000 { uint8_t var_m18[8]; "
                          "} stack_storage; uint64_t var_m28;");
  // One below the frame is a number from its base.
  Printed Below({});
  Below.F.ObjectRegions.reset();
  Below.store(P::at(-56), P::parameter(0))
      .call("next", {P::at(-88)})
      .returns(word(-56));
  EXPECT_EQ(Below.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[16]; uint64_t "
            "var_m38; uint8_t gap18[48]; } stack_storage; const uintptr_t "
            "frame_base = (uintptr_t)((uint8_t *)&stack_storage + 72);");
  EXPECT_NE(Below.source().find("next((frame_base - 88));"), std::string::npos)
      << Below.source();
  Below.runs(R"(
    int next(uintptr_t object) {
      *(uint64_t *)(object + 32) += 100;
      return 0;
    }
    int main(void) { return f(5, 7) != 105; }
  )");
}

TEST(HighCFrameStorage, TheAddressPastAnObjectIsStillItsOwn) {
  Printed C({{-40, -24}, {-16, 0}});
  C.store(P::at(-40), P::parameter(1))
      .store(P::at(-32), number(4))
      .store(P::at(-16), number(50))
      .store(P::at(-8), P::parameter(0))
      .returns(plus(P::called("sum", {P::at(-40), P::at(-24)}),
                    P::called("sum", {P::at(-16), P::at(0)})));
  EXPECT_EQ(C.declares(),
            "_Alignas(16) struct frame_1000 { uint64_t var_m28; uint64_t "
            "var_m20; uint64_t var_m10; uint64_t var_m8; } stack_storage;");
  C.runs(R"(
    int sum(uintptr_t from, uintptr_t to) {
      int all = to - from == 16 ? 0 : 1000;
      for (; from != to; from += 8)
        all = all * 10 + (int)*(uint64_t *)from;
      return all;
    }
    int main(void) { return f(6, 3) != 34 + 506; }
  )");
}

TEST(HighCFrameStorage, AnAlignedObjectStaysAligned) {
  // An access that needs it was proved to have it.
  const auto Checks = [](int64_t Checked) {
    Printed C({{-32, -8}});
    C.store(P::at(-32), P::parameter(0));
    if (Checked) {
      auto Check = P::called("", {P::at(Checked), number(16)});
      Check->IntrinsicId = Intrinsic::RequireAligned;
      C.does(Check);
    }
    C.call("change", {P::at(-32)}).returns(word(-32));
    C.runs(std::string(kChange) + "int main(void) { return f(1, 0) != 101; "
                                  "}\n");
    return C.declares();
  };
  EXPECT_EQ(Checks(0), "struct frame_1000 { uint64_t var_m20; "
                       "uint8_t var_m18[16]; } stack_storage;");
  EXPECT_EQ(Checks(-24),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint64_t "
            "var_m20; uint8_t var_m18[16]; } stack_storage;");
  // Alone it needs no storage.
  Printed C({{-24, -8}});
  auto Check = P::called("", {P::at(-24), number(16)});
  Check->IntrinsicId = Intrinsic::RequireAligned;
  C.store(P::at(-24), P::parameter(0)).does(Check).returns(word(-24));
  EXPECT_EQ(C.declares(), "uint64_t var_m18;");
}

TEST(HighCFrameStorage, BetweenTwoObjectsLiesOnlyPadding) {
  // The storage has its objects in another order than the frame. Before the
  // second of the frame lie the bytes of the first there, but not here.
  Printed Moved({{-44, -36}, {-36, -24}, {-20, -12}});
  Moved.store(P::at(-44), number(1, 4))
      .store(P::at(-36), number(1, 4))
      .store(P::at(-20), number(2, 4))
      .call("change", {P::at(-44)})
      .call("change", {P::at(-36)})
      .call("halve", {P::at(-20)})
      .returns(plus(plus(word(-44, 4), word(-36, 4)), word(-20, 4)));
  EXPECT_EQ(
      Moved.declares(),
      "_Alignas(8) struct frame_1000 { uint32_t var_m2C; uint8_t var_m28[4]; "
      "uint32_t var_m14; uint8_t var_m10[4]; uint8_t gap10[4]; uint32_t "
      "var_m24; uint8_t var_m20[8]; } stack_storage;");
  Moved.runs(std::string(kChange) + kHalve +
             "int main(void) { return f(1, 2) != 101 + 101 + 1; }\n");
  // The most aligned object comes first where that saves the bytes.
  Printed Dense({{-32, -24}, {-24, -8}, {-8, -4}});
  Dense.store(P::at(-32), P::parameter(0))
      .store(P::at(-24), number(1, 4))
      .store(P::at(-8), number(2, 4))
      .call("change", {P::at(-32)})
      .call("change", {P::at(-24)})
      .call("halve", {P::at(-8)})
      .returns(plus(plus(word(-32), word(-24, 4)), word(-8, 4)));
  EXPECT_EQ(Dense.declares(),
            "_Alignas(16) struct frame_1000 { uint32_t var_m18; uint8_t "
            "var_m14[12]; uint64_t var_m20; uint32_t var_m8; } "
            "stack_storage;");
  Dense.runs(std::string(kChange) + kHalve +
             "int main(void) { return f(1, 2) != 101 + 101 + 1; }\n");
  // The end of the first says nothing of what the second begins with, which
  // is a value that lies across the beginning of an array.
  OneObject Debug("floats", -20, NdType::makeArray(NdType::makeFloat(4), 2, 8));
  Printed Ends({{-56, -44}, {-44, -24}, {-24, -12}});
  Ends.Debug = &Debug;
  Ends.store(P::at(-56), P::parameter(1))
      .call("memset", {P::at(-56), number(0), number(4)})
      .store(P::at(-40), P::parameter(0))
      .store(P::at(-24), number(3))
      .store(P::at(-20), number(8, 4))
      .call("halve", {P::at(-20)})
      .returns(plus(plus(word(-56, 4), word(-40)), word(-24)));
  EXPECT_EQ(Ends.declares(),
            "struct frame_1000 { uint64_t var_m38; uint8_t gap8[8]; uint8_t "
            "var_m18[4]; uint8_t floats[8]; } stack_storage; uint64_t "
            "var_m28;");
  Ends.runs(std::string(kHalve) +
            "int main(void) { return f(1, 2) != 1 + 0x400000003; }\n");
}

TEST(HighCFrameStorage, AnObjectIsAsAlignedAsItsUsesNeed) {
  const auto Declares = [](bool ByNumber, bool Indexed, int64_t Wide) {
    Printed C({{-32, -8}});
    C.F.ObjectRegions->ByNumber = ByNumber;
    C.store(P::at(-32), P::parameter(0)).call("change", {P::at(-32)});
    if (Wide)
      C.store(P::parameter(1),
              P::load(P::at(Wide), NdType::makeInt(16, false)));
    C.returns(
        Indexed ? P::load(plus(P::at(-32), P::step(NdOp::INT_MULT,
                                                   P::parameter(1), number(8))))
                : word(-32));
    return C.declares();
  };
  EXPECT_EQ(Declares(false, false, 0), "struct frame_1000 { uint64_t var_m20; "
                                       "uint8_t var_m18[16]; } stack_storage;");
  EXPECT_EQ(Declares(true, false, 0),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint64_t "
            "var_m20; uint8_t var_m18[16]; } stack_storage;");
  EXPECT_EQ(Declares(false, true, 0),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint64_t "
            "var_m20; uint8_t var_m18[16]; } stack_storage;");
  // One of sixteen bytes that the stack does not align relies on nothing.
  EXPECT_EQ(Declares(false, false, -32),
            "_Alignas(8) struct frame_1000 { uint8_t var_m20[16]; uint8_t "
            "var_m10[8]; } stack_storage; unsigned __int128 memory_value;");
  EXPECT_EQ(Declares(false, false, -24),
            "struct frame_1000 { uint8_t gap0[8]; uint64_t var_m20; unsigned "
            "__int128 var_m18; } stack_storage;");
}

TEST(HighCFrameStorage, ACallCanObserveTheLowBitsOfASmallObject) {
  Printed C({{-16, -8, 16}});
  C.store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-16)})
      .returns(word(-16));
  EXPECT_EQ(C.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[8]; uint64_t "
            "var_m10; } stack_storage;");
  C.runs(R"(
    int change(uintptr_t p) {
      *(uint64_t *)p += p & 15;
      return 0;
    }
    int main(void) { return f(5, 7) != 13; }
  )");
}

TEST(HighCFrameStorage, AnObservedByteNeedsOnlyTheBorrowedResidue) {
  Printed C({{-13, -12, 8}});
  C.store(P::at(-13), number(7, 1))
      .call("change", {P::at(-13)})
      .returns(word(-13, 1));
  // The entry is eight past a multiple of sixteen. The byte lies three
  // past a multiple of eight, not necessarily eleven past one of sixteen.
  const std::string Decl = C.declares();
  EXPECT_NE(Decl.find("_Alignas(8)"), std::string::npos) << Decl;
  EXPECT_NE(Decl.find("gap0[3]"), std::string::npos) << Decl;
  C.runs(R"(
    int change(uintptr_t p) {
      *(uint8_t *)p += p & 7;
      return 0;
    }
    int main(void) { return f(0, 0) != 10; }
  )");
}

TEST(HighCFrameStorage, AnIndexKeepsABorrowFromEitherRegion) {
  // An index the regions did not account for joins two separate bytes.
  // Their span alone needs less alignment than the address given to change.
  for (const bool First : {false, true}) {
    SCOPED_TRACE(First);
    Printed C({{-13, -12, First ? 8u : 0u}, {-10, -9, First ? 0u : 8u}});
    C.store(P::at(-13), number(7, 1))
        .store(P::at(-10), number(7, 1))
        .call("change", {P::at(First ? -13 : -10)})
        .returns(P::load(plus(P::at(-13), P::parameter(0)),
                         NdType::makeInt(1, false)));
    const std::string Decl = C.declares();
    EXPECT_NE(Decl.find("_Alignas(8)"), std::string::npos) << Decl;
    EXPECT_NE(Decl.find("gap0[3]"), std::string::npos) << Decl;
    C.runs(R"(
      int change(uintptr_t p) {
        *(uint8_t *)p += p & 7;
        return 0;
      }
    )" + std::string(First ? "int main(void) { return f(0, 0) != 10; }"
                           : "int main(void) { return f(3, 0) != 13; }"));
  }
}

TEST(HighCFrameStorage, AMembersTypeAsksForItsAlignment) {
  // The function takes the low half of a number of sixteen bytes, which no
  // compiler put at the other place.
  for (const bool Aligned : {true, false}) {
    const int64_t Wide = Aligned ? -24 : -32;
    OneObject Debug("wide", Wide, NdType::makeInt(16, false));
    Printed C({{-32, -8}});
    C.Debug = &Debug;
    C.store(P::at(-32), P::parameter(0))
        .store(P::at(-24), P::parameter(1))
        .call("change", {P::at(-32)})
        .returns(plus(word(-32), word(-24)));
    EXPECT_EQ(C.declares(),
              Aligned ? "struct frame_1000 { uint8_t gap0[8]; uint64_t "
                        "var_m20; unsigned __int128 wide; } stack_storage;"
                      : "struct frame_1000 { uint8_t wide[8]; uint64_t "
                        "var_m18; uint8_t var_m10[8]; } stack_storage;");
    C.runs(std::string(kChange) +
           "int main(void) { return f(1, 2) != 103; }\n");
  }

  // One of as many bytes that lay elsewhere asks for no more than it had.
  const TypeRef Pair = NdType::makeStruct({Word, Word}, 8);
  Pair->SourceName = "Pair";
  Pair->Passing = NdRecordPassing::ByValue;
  Pair->ScalarLeaves = {{0, 8, false}, {8, 8, false}};
  Pair->FieldDisplayNames = {"a", "b"};
  Pair->FieldDisplayOffsets = {0, 8};
  Pair->FieldDisplayTypes = {Word, Word};
  OneObject Debug("words", -32, Pair);
  Printed C({{-32, -8}});
  C.Debug = &Debug;
  C.store(P::at(-32), P::parameter(0))
      .store(P::at(-24), P::parameter(1))
      .call("change", {P::at(-32)})
      .returns(plus(word(-32), word(-24)));
  EXPECT_EQ(C.declares(), "_Alignas(8) struct frame_1000 { Pair words; "
                          "uint8_t var_m10[8]; } stack_storage;");
}

TEST(HighCFrameStorage, AFunctionThatReturnsAgainKeepsItsObjectsInMemory) {
  Printed C({{-40, -32}, {-16, -8}});
  C.F.ObjectRegions->ReturnsAgain = true;
  C.store(P::at(-40), P::parameter(1))
      .store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-40)})
      .returns(plus(word(-16), word(-40)));
  EXPECT_EQ(C.declares(), "struct frame_1000 { uint64_t var_m28; "
                          "uint64_t var_m10; } stack_storage;");
}

TEST(HighCFrameStorage, WhatNoRegionHoldsKeepsTheWholeFrame) {
  // An access or an address of bytes that hold no object, as far as the
  // regions tell.
  Printed Access({{-16, -8}});
  Access.store(P::at(-24), P::parameter(1))
      .store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-16)})
      .returns(plus(word(-16), word(-24)));
  EXPECT_EQ(Access.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[48]; uint64_t "
            "var_m18; uint64_t var_m10; uint8_t gap40[8]; } stack_storage;");
  Access.runs(std::string(kChange) +
              "int main(void) { return f(1, 2) != 103; }\n");

  Printed Address({{-16, -8}});
  Address.store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-24)})
      .returns(word(-16));
  EXPECT_EQ(Address.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[48]; uint8_t "
            "var_m18[8]; uint64_t var_m10; uint8_t gap40[8]; } "
            "stack_storage;");

  Printed Unknown({});
  Unknown.F.ObjectRegions.reset();
  Unknown.store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-16)})
      .returns(P::step(NdOp::INT_XOR, word(-16),
                       P::step(NdOp::INT_AND, P::at(-32), number(15))));
  EXPECT_EQ(Unknown.declares(),
            "_Alignas(16) struct frame_1000 { uint8_t gap0[40]; uint8_t "
            "var_m20[16]; uint64_t var_m10; uint8_t gap40[8]; } "
            "stack_storage;");
  Unknown.runs(std::string(kChange) +
               "int main(void) { return f(1, 2) != (101 ^ 8); }\n");
}

TEST(HighCFrameStorage, AnAnalystNamesWhatACallInAnAddressGets) {
  // The access reads four bytes where the routine sends it. The object whose
  // address the routine gets has eight.
  Printed C({{-16, -8}});
  C.Edits[-16] = {"picked", Word};
  C.returns(P::load(plus(P::parameter(1), P::called("pick", {P::at(-16)})),
                    NdType::makeInt(4, false)));
  EXPECT_EQ(C.declares(),
            "_Alignas(8) struct frame_1000 { uint8_t picked[8]; } "
            "stack_storage;");
  C.runs(R"(
    uint64_t pick(uintptr_t object) {
      *(uint64_t *)object = 4;
      return *(uint64_t *)object;
    }
    int main(void) {
      uint32_t words[] = {3, 9};
      return f(1, (uintptr_t)words) != 9;
    }
  )");
}

TEST(HighCFrameStorage, ACopyNothingReadsNamesNoPlace) {
  // `mov rax, rsp` leaves the place of the return address, which holds no
  // object, in registers. Where nothing reads one, no address prints.
  const ExprPtr Entry = P::at(0);
  const ExprPtr Rax = P::variable(MedVar::Temp, 1);
  const ExprPtr Kept = P::variable(MedVar::Temp, 2);
  const ExprPtr Low = P::variable(MedVar::Temp, 3);
  const ExprPtr Indexed = plus(plus(Entry, number(8)), P::parameter(1));
  const auto Declares = [&](const std::function<void(Printed &)> &Then) {
    Printed C({{-32, -24}, {-16, -8}});
    C.set(Rax, Entry);
    for (const int64_t Object : {-32, -16})
      C.store(P::at(Object), P::parameter(0)).call("change", {P::at(Object)});
    Then(C);
    if (C.F.Body.back().Kind != StmtKind::Return)
      C.returns(word(-16));
    return C.declares();
  };
  const std::string Alone = "struct frame_1000 { uint64_t var_m20; uint64_t "
                            "var_m10; } stack_storage;";
  const std::string Frame =
      "_Alignas(16) struct frame_1000 { uint8_t gap0[40]; uint64_t var_m20; "
      "uint8_t gap30[8]; uint64_t var_m10; uint8_t gap40[8]; } stack_storage; ";
  const std::string Base = "const uintptr_t frame_base = (uintptr_t)("
                           "(uint8_t *)&stack_storage + 72);";
  const std::string Whole = Frame + Base;
  EXPECT_EQ(Declares([&](Printed &) {}), Alone);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, plus(Rax, number(8)))
                  .set(Low, P::step(NdOp::INT_AND, Kept, number(15)));
            }),
            Alone);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, P::step(NdOp::INT_XOR, Entry, P::parameter(1)));
            }),
            Alone);
  for (const ExprPtr &Address : {Entry, Rax}) {
    EXPECT_EQ(Declares([&](Printed &C) {
                C.set(Kept, HighExpr::makeUnary(NdOp::INT_NEGATE, Address));
              }),
              Alone);
    const ExprPtr Either = P::step(NdOp::SELECT, P::parameter(1), Address);
    Either->Operands.push_back(P::parameter(0));
    EXPECT_EQ(Declares([&](Printed &C) { C.set(Kept, Either); }), Alone);
    // Not even one that leads to an object.
    EXPECT_EQ(Declares([&](Printed &C) {
                C.set(Kept, Either)
                    .returns(
                        P::load(plus(Address, number(uint64_t(-16))), Word));
              }),
              Alone);
    EXPECT_EQ(Declares([&](Printed &C) {
                C.set(Kept, Either).call("change", {Kept});
              }),
              Frame + "uint64_t t2; " + Base);
  }
  EXPECT_EQ(Declares([&](Printed &C) { C.set(Kept, Indexed); }), Alone);
  // Nor does an address inside an object whose bytes an unread sum may leave
  // join it with the next one.
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, plus(P::at(-32), P::parameter(1)));
            }),
            Alone);
  // And no tag it would hold asks for a place whose bits are clear.
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, P::step(NdOp::INT_OR, P::at(-32), number(8)));
            }),
            Alone);
  // A call that sets the register again does not read it.
  EXPECT_EQ(Declares([&](Printed &C) { C.set(Rax, P::called("start", {})); }),
            Alone);
  EXPECT_EQ(Declares([&](Printed &C) { C.call("change", {Rax}); }), Whole);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, plus(Rax, number(8))).call("change", {Kept});
            }),
            Whole);
  // These print where their variable is read.
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, Indexed).call("change", {Kept});
            }),
            Whole);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, Indexed)
                  .set(Low, P::step(NdOp::INT_MULT, Kept, number(3)))
                  .call("change", {Low});
            }),
            Whole);
  EXPECT_EQ(Declares([&](Printed &C) { C.set(Kept, Indexed).returns(Kept); }),
            Whole);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, Indexed).store(Kept, number(1));
            }),
            Whole);
  EXPECT_EQ(Declares([&](Printed &C) {
              C.set(Kept, Indexed).set(P::load(Kept, Word), number(1));
            }),
            Frame + "uint64_t t2;");
  EXPECT_EQ(Declares([&](Printed &C) {
              C.F.ReturnType = NdType::makeVoid();
              C.set(Kept, Indexed).returns(P::called("change", {Kept}));
            }),
            Whole);
}

TEST(HighCFrameStorage, BytesNoMemberHoldsHaveTheirPlace) {
  // One value lies across the end of an array of the debug information.
  OneObject Debug("floats", -40,
                  NdType::makeArray(NdType::makeFloat(4), 4, 16));
  Printed C({{-40, -20}, {-16, -8}});
  C.Debug = &Debug;
  C.store(P::at(-40), P::parameter(0))
      .store(P::at(-28), P::parameter(1))
      .store(P::at(-16), P::parameter(0))
      .call("change", {P::at(-16)})
      .returns(plus(word(-28), word(-16)));
  EXPECT_EQ(C.declares(),
            "struct frame_1000 { uint64_t var_m10; uint8_t floats[16]; "
            "uint8_t var_m18[4]; } stack_storage;");
  C.runs(std::string(kChange) + "int main(void) { return f(1, 2) != 103; }\n");
}

TEST(HighCFrameStorage, NoTwoObjectsShareAName) {
  // Two scopes each have a `value`, and one more is called as another's place
  // is.
  Objects Scopes;
  Scopes.has("value", -40).has("value", -24).has("var_m10", -32);
  for (const bool Handed : {false, true}) {
    Printed C({{-40, -8}});
    C.Debug = &Scopes;
    C.store(P::at(-40), P::parameter(0))
        .store(P::at(-32), P::parameter(1))
        .store(P::at(-24), number(3))
        .store(P::at(-16), number(5));
    if (Handed)
      C.call("change", {P::at(-24)});
    else
      C.call("start", {});
    C.returns(plus(
        plus(plus(word(-40), P::step(NdOp::INT_MULT, word(-32), number(100))),
             P::step(NdOp::INT_MULT, word(-24), number(1000))),
        P::step(NdOp::INT_MULT, word(-16), number(1000000))));
    EXPECT_EQ(C.declares(),
              Handed ? "_Alignas(16) struct frame_1000 { uint64_t value; "
                       "uint64_t var_m10_; uint64_t var_m18; uint64_t "
                       "var_m10; } stack_storage;"
                     : "uint64_t value; uint64_t var_m10_; uint64_t var_m18; "
                       "uint64_t var_m10;");
    C.runs(std::string(kChange) + "int main(void) { return f(1, 2) != " +
           (Handed ? "5103201" : "5003201") + "; }\n");
  }
}

TEST(HighCFrameStorage, AnObjectHidesNothingItsFunctionNames) {
  // A keyword is no name. The function calls change(), and has a parameter b.
  for (const auto &[Name, Prints] :
       {std::pair("change", "change_"), std::pair("b", "b_"),
        std::pair("default", "nd_default"), std::pair("other", "other")})
    for (const bool Handed : {false, true}) {
      OneObject Debug(Name, -24);
      Printed C({{-40, -32}, {-24, -8}});
      C.Debug = &Debug;
      C.store(P::at(-40), P::parameter(1))
          .store(P::at(-24), P::parameter(0))
          .call("change", {P::at(Handed ? -24 : -40)})
          .returns(plus(word(-40), word(-24)));
      EXPECT_TRUE(llvm::StringRef(C.declares())
                      .contains(std::string("uint64_t ") + Prints + ";"))
          << C.source();
      C.runs(std::string(kChange) +
             "int main(void) { return f(1, 2) != 103; }\n");
    }
  // A parameter of the debug information is no object of the frame.
  OneObject Debug("size", -24);
  Debug.Object.IsParam = true;
  Printed C({{-24, -8}});
  C.Debug = &Debug;
  C.store(P::at(-24), P::parameter(0))
      .call("change", {P::at(-24)})
      .returns(word(-24));
  EXPECT_TRUE(llvm::StringRef(C.declares()).contains("uint64_t var_m18;"))
      << C.source();
}

TEST(HighCFrameStorage, AMacroOfACompilerIsNoName) {
  // It would put the macro's text there.
  for (const std::string Name : {"unix", "linux", "i386", "WIN32", "mips"}) {
    OneObject Debug(Name, -40);
    Printed C({{-40, -32}});
    C.Debug = &Debug;
    C.store(P::at(-40), P::parameter(0))
        .call("change", {P::at(-40)})
        .returns(word(-40));
    EXPECT_EQ(C.declares(),
              "struct frame_1000 { uint64_t " + Name + "_; } stack_storage;");
    C.runs("#define " + Name + " 1\n" + kChange +
           "int main(void) { return f(1, 2) != 101; }\n");
  }
}

TEST(HighCFrameStorage, ACallsResultTakesNoNameOfAnObject) {
  // What getcount returns goes by `count` where nothing else does.
  Objects Names;
  Names.has("count", -24);
  const ExprPtr Result = P::variable(MedVar::Temp, 2);
  for (const char *Callee : {"getcount", "getsize"})
    for (const bool Handed : {false, true}) {
      SCOPED_TRACE(Callee);
      Printed C({{-40, -8}});
      C.Debug = &Names;
      C.set(Result, P::called(Callee, {})).store(P::at(-24), P::parameter(0));
      if (Handed)
        C.call("change", {P::at(-24)});
      C.does(P::called(Callee, {}));
      C.returns(plus(Result, P::step(NdOp::INT_MULT, word(-24), number(100))));
      const std::string Source = C.source();
      EXPECT_EQ(llvm::StringRef(Source).contains("uint64_t size;"),
                Callee == llvm::StringRef("getsize"))
          << Source;
      C.runs(std::string(kChange) + "uint64_t " + Callee +
             "(void) { static uint64_t n = 4; return n++; }"
             "int main(void) { return f(1, 2) != " +
             (Handed ? "10104" : "104") + "; }\n");
    }
}

TEST(HighCFrameStorage, AnObjectTakesNoNameAValueHas) {
  // The program calls its own variables as the printer calls values, whose
  // numbers pass over them.
  Objects Names;
  Names.has("v1", -40).has("t2", -24).has("frame_base", -32);
  const ExprPtr First = P::variable(MedVar::Reg, 9);
  First->Var.RenameTag = 1;
  const ExprPtr Second = P::variable(MedVar::Temp, 2);
  for (const bool Handed : {false, true}) {
    Printed C({{-40, -8}});
    C.Debug = &Names;
    C.set(First, P::called("next", {}))
        .set(Second, P::called("next", {}))
        .store(P::at(-40), P::parameter(0))
        .store(P::at(-32), P::parameter(1))
        .store(P::at(-24), number(3));
    if (Handed)
      C.call("change", {P::at(-24)});
    else
      C.call("start", {});
    C.returns(plus(
        plus(plus(word(-40), P::step(NdOp::INT_MULT, word(-32), number(100))),
             P::step(NdOp::INT_MULT, word(-24), number(1000))),
        P::step(NdOp::INT_MULT, plus(First, Second), number(1000000))));
    EXPECT_EQ(C.declares(),
              Handed ? "_Alignas(16) struct frame_1000 { uint64_t v1; "
                       "uint64_t frame_base_; uint64_t t2; "
                       "uint8_t var_m10[8]; } stack_storage; "
                       "uint64_t t3; uint64_t v2;"
                     : "uint64_t v1; uint64_t frame_base_; uint64_t t2; "
                       "uint64_t t3; uint64_t v2;");
    C.runs(std::string(kChange) +
           "uint64_t next(void) { static uint64_t n = 4; return n++; }"
           "int main(void) { return f(1, 2) != " +
           (Handed ? "9103201" : "9003201") + "; }\n");
  }
}

} // namespace
