//===- HighValueForwardTests.cpp - Folding values into their uses ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/structure/HighSourceRegions.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceVariableIdentity.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <string>

namespace {
using namespace neverd;

ExprPtr input() {
  MedVar V;
  V.Kind = MedVar::Param;
  V.Id = 0;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

/// A temporary as MedToHigh leaves it: a signed integer by default.
ExprPtr local(int Id, TypeRef Type = NdType::makeInt(8, true)) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, std::move(Type));
}

ExprPtr constant(uint64_t N) { return HighExpr::makeConst(N, 8); }

ExprPtr op(NdOp Op, ExprPtr A, ExprPtr B, bool Bool = false) {
  auto E = HighExpr::makeBinop(Op, std::move(A), std::move(B));
  E->Type = Bool ? NdType::makeInt(1, false) : NdType::makeInt(8, true);
  return E;
}

HighStmt assign(ExprPtr Dst, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Dst = std::move(Dst);
  S.Val = std::move(Value);
  return S;
}

HighStmt result(ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Return;
  S.RetVal = std::move(Value);
  return S;
}

HighStmt when(ExprPtr Cond, std::vector<HighStmt> Body) {
  HighStmt S;
  S.Kind = StmtKind::If;
  S.Cond = std::move(Cond);
  S.Body = std::move(Body);
  return S;
}

HighFunc function(const std::string &Name, std::vector<HighStmt> Body) {
  HighFunc F;
  F.Name = Name;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8, false);
  F.Params = {{"arg0", NdType::makeInt(8, false)}};
  F.Body = std::move(Body);
  return F;
}

std::string emit(const std::vector<HighFunc> &Functions,
                 Arch TheArch = Arch::X64, CSourceMap *Map = nullptr) {
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = TheArch;
  Options.SourceMap = Map;
  EXPECT_TRUE(HighCEmitter().emit(Functions, Out, Options));
  return Source;
}

std::string declarationOf(const std::string &Source, const std::string &Name) {
  const std::string Suffix = " " + Name + ";";
  size_t At = Source.find(Suffix);
  if (At == std::string::npos)
    return {};
  const size_t Start = Source.rfind('\n', At) + 1;
  return Source.substr(Start, At + Suffix.size() - Start);
}

void compileAndRun(const std::string &Source) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  const auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required for emitted C execution";
  const std::string Compiler = *Program;
#endif
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-signedness", "c", SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-signedness", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-signedness", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream Out(SourcePath, EC);
    ASSERT_FALSE(EC);
    Out << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  for (const char *Optimization : {"-O0", "-O2"}) {
    const llvm::SmallVector<llvm::StringRef, 12> Arguments{
        Compiler,
        "-std=c11",
        Optimization,
        "-fsanitize=undefined",
        "-fsanitize-trap=undefined",
        "-Werror=uninitialized",
        "-Werror=return-type",
        SourcePath,
        "-o",
        BinaryPath};
    std::string Error;
    int Result = llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                           Redirects, 30, 0, &Error);
    auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(Result, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
    Result = llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                       Redirects, 30, 0, &Error);
    ASSERT_EQ(Result, 0) << Error << '\n' << Source;
  }
}

ExprPtr renamed(int Tag) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = Tag;
  V.RenameTag = Tag;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, true));
}

HighStmt loop(ExprPtr Cond, std::vector<HighStmt> Body) {
  HighStmt S;
  S.Kind = StmtKind::While;
  S.Cond = std::move(Cond);
  S.Body = std::move(Body);
  return S;
}

ExprPtr typedParameter(int Id, TypeRef Type) {
  MedVar V;
  V.Kind = MedVar::Param;
  V.Id = Id;
  V.Size = Type->Size;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, std::move(Type));
}

TEST(HighValueForward, IndexedLoadKeepsSnapshotAcrossCoalescedLoopCopies) {
  for (bool MixedKinds : {false, true}) {
    SCOPED_TRACE(MixedKinds);
    const auto Word = NdType::makeInt(4, false);
    const auto IndexType = NdType::makeInt(8, false);
    auto Value = [&](int Tag, bool Backedge = false) {
      MedVar V;
      V.Kind = MixedKinds && Backedge ? MedVar::Temp : MedVar::Reg;
      V.Id = 50000 + Tag;
      V.RenameTag = Tag;
      V.Size = Tag == 0 ? 8 : 4;
      V.TheArch = Arch::X64;
      return HighExpr::makeVar(V, Tag == 0 ? IndexType : Word);
    };
    auto Array = [] {
      return typedParameter(0, NdType::makePtr(NdType::makeInt(4, true)));
    };
    auto Count = [] { return typedParameter(1, NdType::makeInt(4, true)); };
    auto Add = [](ExprPtr A, ExprPtr B, TypeRef Type) {
      auto E = op(NdOp::INT_ADD, std::move(A), std::move(B));
      E->Type = std::move(Type);
      return E;
    };
    auto Next = [&] { return Add(Value(0), constant(1), IndexType); };
    auto Saved = [] {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = 24;
      V.SSAVer = 1;
      V.Size = 4;
      V.TheArch = Arch::X64;
      return HighExpr::makeVar(V, NdType::makeInt(4, false));
    };
    auto Offset = op(NdOp::INT_MULT, Value(0), constant(4));
    auto Load = HighExpr::makeLoad(op(NdOp::INT_ADD, Array(), Offset), Word);
    auto SetIndex = assign(Value(0, true), Next());
    auto SetSum = assign(Value(1, true), Add(Value(1), Saved(), Word));
    SetIndex.IsPhiCopy = SetSum.IsPhiCopy = true;
    HighStmt Break;
    Break.Kind = StmtKind::Break;
    HighFunc F = function(
        "indexed_sum",
        {when(
             op(NdOp::INT_SLESSEQUAL, Count(), HighExpr::makeConst(0, 4), true),
             {result(HighExpr::makeConst(0, 4))}),
         assign(Value(0), constant(0)),
         assign(Value(1), HighExpr::makeConst(0, 4)),
         loop(HighExpr::makeConst(1, 1),
              {assign(Saved(), Load),
               assign(Value(2), Add(Value(1), Saved(), Word)),
               when(op(NdOp::INT_EQUAL, Count(), Next(), true), {Break}),
               SetIndex, SetSum}),
         result(Value(2))});
    F.ReturnType = Word;
    F.Params = {{"arg0", NdType::makePtr(NdType::makeInt(4, true))},
                {"arg1", NdType::makeInt(4, true)}};
    const std::string Source = emit({F});
    compileAndRun(Source + R"(
int main(void) {
  const int32_t a[] = {-5, 7, 0, 9, -3};
  const int32_t b[] = {13, -2, -17, 6, 41};
  for (unsigned which = 0; which < 2; ++which) {
    const int32_t *values = which ? b : a;
    uint32_t expected = 0;
    for (int count = 1; count <= 5; ++count) {
      expected += (uint32_t)values[count - 1];
      if (indexed_sum((int32_t *)values, count) != expected) return 1;
    }
  }
  return indexed_sum(0, 0) == 0 && indexed_sum(0, -1) == 0 ? 0 : 2;
}
)");
  }
}

TEST(HighValueForward, TypedIndexedLoadKeepsSnapshotBeforeMemoryStore) {
  const auto Word = NdType::makeInt(8, false);
  auto Address = [&] {
    return op(NdOp::INT_ADD, typedParameter(0, NdType::makePtr(Word)),
              op(NdOp::INT_MULT, typedParameter(1, Word), constant(8)));
  };
  HighStmt Write;
  Write.Kind = StmtKind::Store;
  Write.StoreAddr = Address();
  Write.StoreVal = constant(7);
  HighFunc F = function(
      "indexed_store",
      {assign(local(1, Word), HighExpr::makeLoad(Address(), Word)), Write,
       result(op(NdOp::INT_ADD, local(1, Word),
                 HighExpr::makeLoad(Address(), Word)))});
  F.Params = {{"arg0", NdType::makePtr(Word)}, {"arg1", Word}};
  const std::string Source = emit({F});
  compileAndRun(Source + R"(
int main(void) {
  for (uint64_t initial = 0; initial < 40; ++initial) {
    uint64_t values[] = {91, initial, 83};
    if (indexed_store(values, 1) != initial + 7 || values[0] != 91 ||
        values[1] != 7 || values[2] != 83) return 1;
  }
  return 0;
}
)");
}

TEST(HighValueForward, StableTypedIndexedLoadStillFoldsMultipleUses) {
  const auto Word = NdType::makeInt(8, false);
  auto Address = op(NdOp::INT_ADD, typedParameter(0, NdType::makePtr(Word)),
                    op(NdOp::INT_MULT, typedParameter(1, Word), constant(8)));
  HighFunc F =
      function("stable_index",
               {assign(local(1, Word), HighExpr::makeLoad(Address, Word)),
                result(op(NdOp::INT_ADD, local(1, Word), local(1, Word)))});
  F.Params = {{"arg0", NdType::makePtr(Word)}, {"arg1", Word}};
  const std::string Source = emit({F});
  EXPECT_EQ(declarationOf(Source, "t1"), "") << Source;
  EXPECT_NE(Source.find("arg0[arg1]"), std::string::npos) << Source;
  compileAndRun(Source + R"(
int main(void) {
  for (uint64_t initial = 0; initial < 40; ++initial) {
    uint64_t values[] = {91, initial, 83};
    for (uint64_t index = 0; index < 3; ++index)
      if (stable_index(values, index) != values[index] * 2) return 1;
    if (values[0] != 91 || values[1] != initial || values[2] != 83) return 2;
  }
  return 0;
}
)");
}

TEST(HighValueForward, TypedMemberLoadKeepsSnapshotAcrossMutatingCall) {
  const auto Word = NdType::makeInt(8, false);
  auto Counter = NdType::makeNamedRecord("Counter", 24);
  Counter->FieldDisplayNames = {"before", "value", "after"};
  Counter->FieldDisplayOffsets = {0, 8, 16};
  Counter->FieldDisplayTypes = {Word, Word, Word};
  const auto Pointer = NdType::makePtr(Counter);
  auto Argument = [&] { return typedParameter(0, Pointer); };
  auto Address = HighExpr::makeBinop(NdOp::INT_ADD, Argument(), constant(8));
  Address->Type = NdType::makePtr(Word);
  HighStmt Change;
  Change.Kind = StmtKind::Call;
  Change.CallExpr = HighExpr::makeCall("mutate_counter", 0x2000, {Argument()});
  Change.CallExpr->Type = NdType::makeInt(4, true);
  HighFunc F =
      function("member_snapshot",
               {assign(local(17, Word), HighExpr::makeLoad(Address, Word)),
                Change, result(local(17, Word))});
  F.ReturnType = Word;
  F.Params = {{"arg0", Pointer}};
  const std::string Source = emit({F});
  // The named-record spelling is a display type. Supply and independently
  // check its concrete C layout before the generated function uses it.
  compileAndRun(std::string(R"(
#include <stdint.h>
#include <stddef.h>
typedef struct Counter {
  uint64_t before;
  uint64_t value;
  uint64_t after;
} Counter;
_Static_assert(sizeof(Counter) == 24, "Counter size");
_Static_assert(offsetof(Counter, value) == 8, "Counter value offset");
_Static_assert(offsetof(Counter, after) == 16, "Counter trailing canary offset");
int mutate_counter(uintptr_t address);
)") + Source + R"(
static uint64_t replacement;
static unsigned calls;
int mutate_counter(uintptr_t address) {
  Counter *counter = (Counter *)address;
  ++calls;
  counter->value = replacement;
  return 0;
}
int main(void) {
  static const uint64_t initial[] = {
    UINT64_C(0), UINT64_C(1), UINT64_C(7), UINT64_C(0x7fffffffffffffff),
    UINT64_C(0x8000000000000000), UINT64_MAX - UINT64_C(1), UINT64_MAX
  };
  static const uint64_t changed[] = {
    UINT64_MAX, UINT64_C(0), UINT64_C(11), UINT64_C(0x8000000000000000),
    UINT64_C(0x123456789abcdef0), UINT64_C(19), UINT64_C(1)
  };
  for (size_t i = 0; i < sizeof(initial) / sizeof(initial[0]); ++i) {
    Counter counter = {UINT64_C(0x13579bdf2468ace0), initial[i],
                       UINT64_C(0xfedcba9876543210)};
    replacement = changed[i];
    calls = 0;
    if (member_snapshot(&counter) != initial[i]) return 1;
    if (counter.value != changed[i] || calls != 1) return 2;
    if (counter.before != UINT64_C(0x13579bdf2468ace0) ||
        counter.after != UINT64_C(0xfedcba9876543210)) return 3;
  }
  return 0;
}
)");
}

TEST(HighValueForward, ConditionalUseStillReadsTheCapturedMemberOnBothPaths) {
  const auto Word = NdType::makeInt(8, false);
  const auto Record = NdType::makeNamedRecord("Observed", 16);
  Record->FieldDisplayNames = {"pad", "observed"};
  Record->FieldDisplayOffsets = {0, 8};
  Record->FieldDisplayTypes = {Word, Word};
  const auto Pointer = NdType::makePtr(Record);
  const auto Address =
      op(NdOp::INT_ADD, typedParameter(0, Pointer), constant(8));
  Address->Type = NdType::makePtr(Word);
  auto Select = op(NdOp::SELECT, typedParameter(1, Word), local(17, Word));
  Select->Operands.push_back(constant(42));
  Select->Type = Word;
  auto F = function("read_before_choice",
                    {assign(local(17, Word), HighExpr::makeLoad(Address, Word)),
                     result(Select)});
  F.Params = {{"arg0", Pointer}, {"arg1", Word}};
  auto Branch = F;
  Branch.Name = "read_before_branch";
  Branch.Body = {F.Body.front(),
                 when(typedParameter(1, Word), {result(local(17, Word))}),
                 result(constant(42))};
  const auto C = emit({F, Branch});
  ASSERT_NE(C.find("->observed"), std::string::npos) << C;
  // Instrument the field read in the emitted C. The test can observe its
  // evaluation without depending on platform-specific memory faults.
  compileAndRun(std::string(R"(
#include <stdint.h>
typedef struct Observed { uint64_t pad, cells[1]; } Observed;
static unsigned reads;
static unsigned count_read(void) { ++reads; return 0; }
#define observed cells[count_read()]
)") + C + R"(
int main(void) {
  Observed data = {0, {99}};
  if (read_before_choice(&data, 0) != 42 || reads != 1) return 1;
  if (read_before_choice(&data, 1) != 99 || reads != 2) return 2;
  if (read_before_branch(&data, 0) != 42 || reads != 3) return 3;
  return read_before_branch(&data, 1) != 99 || reads != 4;
}
)");
}

TEST(HighValueForward, TypedIndexedLoadEvaluatesCallAddressOnce) {
  const auto Word = NdType::makeInt(8, false);
  auto Index = HighExpr::makeCall("next_index", 0x2100, {});
  Index->Type = NdType::makeInt(4, true);
  auto Offset = op(NdOp::INT_MULT, Index, constant(8));
  Offset->Type = Word;
  auto Address =
      op(NdOp::INT_ADD, typedParameter(0, NdType::makePtr(Word)), Offset);
  Address->Type = NdType::makePtr(Word);
  auto Sum = op(NdOp::INT_ADD, local(23, Word), local(23, Word));
  Sum->Type = Word;
  HighFunc F =
      function("indexed_call_snapshot",
               {assign(local(23, Word), HighExpr::makeLoad(Address, Word)),
                result(Sum)});
  F.ReturnType = Word;
  F.Params = {{"arg0", NdType::makePtr(Word)}};
  const std::string Source = emit({F});
  // The unknown external call is an int-returning ABI boundary. Its result
  // changes on each invocation, independently of the array being read.
  compileAndRun(std::string(R"(
#include <stdint.h>
int next_index(void);
)") + Source + R"(
static unsigned calls;
static unsigned first_index;
int next_index(void) {
  const unsigned index = (first_index + calls) % 3;
  ++calls;
  return (int)index;
}
int main(void) {
  for (unsigned row = 0; row < 2; ++row) {
    for (unsigned index = 0; index < 3; ++index) {
      uint64_t values[] = {UINT64_C(0x13579bdf2468ace0), 11 + row,
                           23 + row * 3, 37 + row * 7,
                           UINT64_C(0xfedcba9876543210)};
      const uint64_t original[] = {UINT64_C(0x13579bdf2468ace0), 11 + row,
                                  23 + row * 3, 37 + row * 7,
                                  UINT64_C(0xfedcba9876543210)};
      const uint64_t expected = original[index + 1] * UINT64_C(2);
      first_index = index;
      calls = 0;
      const uint64_t actual = indexed_call_snapshot(values + 1);
      if (calls != 1) return 1;
      if (actual != expected) return 2;
      for (unsigned i = 0; i < 5; ++i)
        if (values[i] != original[i]) return 3;
    }
  }
  return 0;
}
)");
}

TEST(HighValueForward, TypedMemberNarrowingKeepsUnsignedByteView) {
  for (bool CastReturn : {false, true}) {
    SCOPED_TRACE(CastReturn);
    const auto Word = NdType::makeInt(8, false);
    const auto Byte = NdType::makeInt(1, false);
    auto Counter = NdType::makeNamedRecord("Counter", 24);
    Counter->FieldDisplayNames = {"before", "value", "after"};
    Counter->FieldDisplayOffsets = {0, 8, 16};
    Counter->FieldDisplayTypes = {Word, Word, Word};
    const auto Pointer = NdType::makePtr(Counter);
    auto Address = op(NdOp::INT_ADD, typedParameter(0, Pointer), constant(8));
    Address->Type = NdType::makePtr(Word);
    auto Saved = [&] {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = 29;
      V.Size = 1;
      V.TheArch = Arch::X64;
      return HighExpr::makeVar(V, Byte);
    };
    auto Narrow = std::make_shared<HighExpr>();
    Narrow->Kind = ExprKind::Cast;
    Narrow->CastTo = Narrow->Type = Byte;
    Narrow->Operands.push_back(HighExpr::makeLoad(Address, Word));
    auto Widen = HighExpr::makeUnary(NdOp::INT_ZEXT, Saved());
    Widen->Type = Word;
    if (CastReturn) {
      Widen->Kind = ExprKind::Cast;
      Widen->CastTo = Word;
    }
    HighFunc F =
        function("narrowed_member", {assign(Saved(), Narrow), result(Widen)});
    F.ReturnType = Word;
    F.Params = {{"arg0", Pointer}};
    const std::string Source = emit({F});
    compileAndRun(std::string(R"(
#include <stdint.h>
#include <stddef.h>
typedef struct Counter {
  uint64_t before;
  uint64_t value;
  uint64_t after;
} Counter;
_Static_assert(sizeof(Counter) == 24, "Counter size");
_Static_assert(offsetof(Counter, value) == 8, "Counter value offset");
_Static_assert(offsetof(Counter, after) == 16, "Counter trailing canary offset");
)") + Source + R"(
int main(void) {
  static const uint64_t inputs[] = {
    UINT64_C(0), UINT64_C(1), UINT64_C(0x7f), UINT64_C(0x80),
    UINT64_C(0xff), UINT64_C(0x100), UINT64_C(0x1ff),
    UINT64_C(0xffffffff), UINT64_C(0x100000000),
    UINT64_C(0x7fffffffffffffff), UINT64_C(0x8000000000000000),
    UINT64_C(0x8000000000000080), UINT64_MAX - UINT64_C(1), UINT64_MAX
  };
  for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    Counter counter = {UINT64_C(0x13579bdf2468ace0), inputs[i],
                       UINT64_C(0xfedcba9876543210)};
    const uint64_t expected = (uint64_t)(uint8_t)inputs[i];
    if (narrowed_member(&counter) != expected) return 1;
    if (counter.before != UINT64_C(0x13579bdf2468ace0) ||
        counter.value != inputs[i] ||
        counter.after != UINT64_C(0xfedcba9876543210)) return 2;
  }
  return 0;
}
)");
  }
}

TEST(HighValueForward, LoopConditionKeepsAValueTheLoopChanges) {
  // n = count + 1 before the loop, and the loop changes count under the
  // same name: the condition must keep reading n.
  HighFunc F = function(
      "bound",
      {assign(renamed(3), input()),
       assign(local(1), op(NdOp::INT_ADD, renamed(3), constant(1))),
       assign(renamed(2), constant(0)),
       loop(op(NdOp::INT_LESS, renamed(2), local(1), true),
            {assign(renamed(2), op(NdOp::INT_ADD, renamed(2), constant(1))),
             assign(renamed(3), op(NdOp::INT_ADD, renamed(3), constant(5)))}),
       result(renamed(2))});
  const std::string Source = emit({F});
  EXPECT_NE(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
int main(void) {
  for (uint64_t x = 0; x < 40; ++x)
    if (bound(x) != x + 1)
      return 1;
  return 0;
}
)");
}

TEST(HighValueForward, LoopConditionFoldsAValueTheLoopKeeps) {
  // The loop never assigns count, so n may print as count + 1.
  HighFunc F = function(
      "fixed",
      {assign(renamed(3), input()),
       assign(local(1), op(NdOp::INT_ADD, renamed(3), constant(1))),
       assign(renamed(2), constant(0)),
       loop(op(NdOp::INT_LESS, renamed(2), local(1), true),
            {assign(renamed(2), op(NdOp::INT_ADD, renamed(2), constant(1)))}),
       result(renamed(2))});
  const std::string Source = emit({F});
  EXPECT_EQ(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
int main(void) {
  for (uint64_t x = 0; x < 40; ++x)
    if (fixed(x) != x + 1)
      return 1;
  return 0;
}
)");
}

ExprPtr frameSlot(uint64_t Distance) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = 900;
  V.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeBinop(NdOp::INT_SUB,
                             HighExpr::makeVar(V, NdType::makeInt(8, false)),
                             constant(Distance));
}

HighStmt store(ExprPtr Address, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Store;
  S.StoreAddr = std::move(Address);
  S.StoreVal = std::move(Value);
  return S;
}

TEST(HighValueForward, TextResultStoredInAPrivateWord) {
  class TextCalls : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2100)
        return std::nullopt;
      FunctionSym F;
      F.Addr = Address;
      F.Name = "read_label";
      TypeRef Byte = NdType::makeInt(1);
      Byte->SourceName = "char";
      F.ReturnType = NdType::makePtr(Byte);
      F.Params = {{"index", NdType::makeInt(8, false)}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  enum Case {
    Whole,
    NotNull,
    Narrow,
    Reassigned,
    Escapes,
    Offset,
    Mixed,
    Observed,
    Captured,
    Duplicate,
    Override
  };
  const auto Emit = [&](Case Mode) {
    auto Word = NdType::makeInt(8, false);
    auto Label = HighExpr::makeCall("read_label", 0x2100, {input()});
    Label->Type = Word;
    auto Saved = [] { return frameSlot(32); };
    auto Load = [&]() { return HighExpr::makeLoad(Saved(), Word); };
    auto Save = store(Saved(), local(2));
    if (Mode == Narrow)
      Save.StoreVal = HighExpr::makeConst(0, 4);
    if (Mode == Observed)
      Save.ObservedStore = true;
    auto F = function("label_address",
                      {store(Saved(), constant(Mode == NotNull ? 5 : 0)),
                       when(input(), {assign(local(2), Label), Save}),
                       assign(local(3), Load()), result(local(3))});
    F.FrameSize = 48;
    if (Mode == Reassigned)
      F.Body[1].Body.insert(F.Body[1].Body.begin() + 1,
                            assign(local(2), input()));
    if (Mode == Escapes)
      F.Body.back() = result(Saved());
    if (Mode == Offset)
      F.Body.back() = result(op(NdOp::INT_ADD, Load(), constant(4)));
    if (Mode == Mixed)
      F.Body.back() = result(HighExpr::makeLoad(Saved(), NdType::makeInt(4)));
    if (Mode == Captured || Mode == Duplicate) {
      F.Locals = {{"held", Word, -32}, {"other", Word, -40}};
      F.Body = {assign(local(2), Label), Save,
                when(op(NdOp::INT_NOTEQUAL, local(2), constant(0), true),
                     {result(local(2))}),
                result(constant(0))};
      if (Mode == Duplicate)
        F.Body.insert(F.Body.begin() + 2, store(frameSlot(40), local(2)));
    }
    CSourceMap Map;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.SourceMap = &Map;
    SourceVariableTypes Types;
    if (Mode == Override)
      Types.Locals.emplace(std::make_pair(F.Entry, "stack:-32"), Word);
    Options.VariableTypes = &Types;
    EXPECT_TRUE(HighCEmitter().emit({F}, Out, Options, &Debug));
    Out.flush();
    if (Mode == Whole || Mode == Captured) {
      auto It = Map.Variables.find({F.Entry, "stack:-32"});
      EXPECT_NE(It, Map.Variables.end());
      if (It != Map.Variables.end()) {
        EXPECT_EQ(It->second.Name, "var_m20");
        EXPECT_EQ(It->second.StackOffset, -32);
        EXPECT_FALSE(It->second.Ambiguous);
        EXPECT_TRUE(It->second.Type &&
                    It->second.Type->Kind == NdTypeKind::Ptr);
      }
    }
    return Source;
  };
  for (auto Mode : {NotNull, Narrow, Reassigned, Escapes, Offset, Mixed,
                    Observed, Duplicate, Override}) {
    auto Source = Emit(Mode);
    EXPECT_EQ(Source.find("char* var_m20;"), std::string::npos)
        << int(Mode) << Source;
  }
  for (auto Mode : {Whole, Captured}) {
    auto Source = Emit(Mode);
    EXPECT_NE(Source.find("char* var_m20;"), std::string::npos) << Source;
    compileAndRun(Source + R"(
static unsigned calls;
static char label[] = "hi";
char *read_label(uint64_t i) {++calls;return i == 3 ? label : 0;}
int main(void) {
  return label_address(0) != 0 || label_address(1) != 0 ||
         label_address(3) != (uintptr_t)label ||
         calls != )" +
                  std::to_string(Mode == Whole ? 2 : 3) + R"(;
}
)");
  }
}

TEST(HighValueForward, NameTheCounterReadAtTheLoopTest) {
  enum Case {
    Count,
    OtherSlot,
    Two,
    Shadow,
    Pointer,
    OtherVariable,
    SignedView,
    ObservedRead,
    ObservedWrite,
    OtherIncrement
  };
  for (auto Mode : {Count, OtherSlot, Two, Shadow, Pointer, OtherVariable,
                    SignedView, ObservedRead, ObservedWrite, OtherIncrement}) {
    SCOPED_TRACE(Mode);
    auto Word = NdType::makeInt(8, false);
    auto Read = [&]() { return HighExpr::makeLoad(frameSlot(16), Word); };
    auto V = local(6, Word);
    V->Var.SSAVer = 2;
    auto Take = assign(V, Read());
    auto Next = store(frameSlot(Mode == OtherSlot ? 24 : 16),
                      op(NdOp::INT_ADD, Read(), constant(Mode == Two ? 2 : 1)));
    if (Mode == ObservedRead)
      Take.Val->SourceObservedLoad = true;
    if (Mode == ObservedWrite)
      Next.ObservedStore = true;
    if (Mode == OtherIncrement)
      Next.StoreVal->Operands.front() = HighExpr::makeLoad(frameSlot(24), Word);
    HighStmt Stop, Again;
    Stop.Kind = StmtKind::Break;
    Again.Kind = StmtKind::Continue;
    auto Cond =
        op(Mode == SignedView ? NdOp::INT_SLESSEQUAL : NdOp::INT_LESSEQUAL,
           input(), Mode == OtherVariable ? local(5) : V, true);
    auto Check = when(Cond, {assign(local(7, Word), V)});
    Check.Kind = StmtKind::IfElse;
    Check.ElseBody = {Next, Again};
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = constant(1);
    Loop.Body = {Take, Check, Stop};
    auto F = function("countTo", {store(frameSlot(16), constant(0)), Loop,
                                  result(local(7, Word))});
    F.FrameSize = 32;
    if (Mode == Shadow)
      F.Params.front().Name = "i";
    if (Mode == OtherVariable)
      F.Body.insert(F.Body.begin(), assign(local(5), input()));
    if (Mode == Pointer)
      F.Body[1].Body[0].Val = HighExpr::makeLoad(input(), Word);
    CSourceMap Map;
    auto Source = emit({F}, Arch::X64, &Map);
    bool Named = Mode == Count || Mode == SignedView;
    EXPECT_EQ(!declarationOf(Source, "i").empty(), Named) << Source;
    if (Named) {
      auto At = Map.Variables.find({F.Entry, highSourceVariableId(V->Var)});
      ASSERT_NE(At, Map.Variables.end());
      EXPECT_EQ(At->second.Name, "i");
      EXPECT_FALSE(At->second.Ambiguous);
    }
    if (Mode == Count)
      compileAndRun(Source + R"(
int main(void) {
  for(unsigned n=0; n<40; ++n)
    if(countTo(n)!=n) return 1;
  return 0;
}
)");
  }
}

TEST(HighValueForward, KeepTheByteIndexAfterStructuringTheLoopHeader) {
  enum Case {
    Scan,
    Reversed,
    OtherTest,
    Observed,
    NotAnIndex,
    OtherUse,
    OtherStep
  };
  for (auto Mode :
       {Scan, Reversed, OtherTest, Observed, NotAnIndex, OtherUse, OtherStep}) {
    SCOPED_TRACE(Mode);
    auto Word = NdType::makeInt(8, false);
    auto Read = [&] { return HighExpr::makeLoad(frameSlot(16), Word); };
    auto Index = local(6, Word);
    Index->Var.SSAVer = 2;
    auto Test =
        Mode == OtherTest ? HighExpr::makeLoad(frameSlot(24), Word) : Read();
    if (Mode == Observed)
      Test->SourceObservedLoad = true;
    auto Table = typedParameter(1, Word);
    auto Offset = Mode == OtherUse ? input() : Index;
    auto Address = Mode == Reversed ? op(NdOp::INT_ADD, Table, Offset)
                                    : op(NdOp::INT_ADD, Offset, Table);
    auto Byte = HighExpr::makeLoad(Address, NdType::makeInt(1, false));
    HighStmt Visit;
    Visit.Kind = StmtKind::Call;
    Visit.CallExpr = HighExpr::makeCall("visit_byte", 0x2100,
                                        {Mode == NotAnIndex ? Index : Byte});
    Visit.CallExpr->Type = NdType::makeVoid();
    auto Next = store(frameSlot(Mode == OtherStep ? 24 : 16),
                      op(NdOp::INT_ADD, Read(), constant(1)));
    auto Loop = loop(op(NdOp::INT_LESS, Test, input(), true),
                     {assign(Index, Read()), Visit, Next});
    auto F = function("scan_bytes", {store(frameSlot(16), constant(0)), Loop,
                                     result(Read())});
    F.FrameSize = 32;
    F.Params.push_back({"table", Word});
    CSourceMap Map;
    auto Source = emit({F}, Arch::X64, &Map);
    bool Named = Mode == Scan || Mode == Reversed;
    EXPECT_EQ(!declarationOf(Source, "i").empty(), Named) << Source;
    if (!Named)
      continue;
    auto At = Map.Variables.find({F.Entry, highSourceVariableId(Index->Var)});
    ASSERT_NE(At, Map.Variables.end());
    EXPECT_EQ(At->second.Name, "i");
    EXPECT_FALSE(At->second.Ambiguous);
    if (Mode != Scan)
      continue;
    auto Start = Source.find("/* neverd.entry:");
    ASSERT_NE(Start, std::string::npos);
    compileAndRun(R"(
#include <stdint.h>
static unsigned seen;
static void visit_byte(uint8_t v) { seen = 10 * seen + v; }
)" + Source.substr(Start) +
                  R"(
int main(void) {
  uint8_t bytes[] = { 2, 5, 1 };
  if (scan_bytes(0, 0) || seen) return 1;
  return scan_bytes(3, (uintptr_t)bytes) != 3 || seen != 251;
}
)");
  }
}

TEST(HighValueForward, OutParameterPointersKeepTheirFieldsAcrossSlotUpdates) {
  auto Record = NdType::makeNamedRecord("OUT_RECORD", 12);
  Record->FieldDisplayNames = {"first", "middle", "last"};
  Record->FieldDisplayOffsets = {0, 4, 8};
  Record->FieldDisplayTypes.assign(3, NdType::makeInt(4));
  class RecordDebug : public NullDebugContext {
  public:
    explicit RecordDebug(TypeRef Record) : Record(std::move(Record)) {}
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "next_record";
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"out", NdType::makePtr(NdType::makePtr(Record))}};
      return Function;
    }
    bool hasInfo() const override { return true; }

  private:
    TypeRef Record;
  } Debug(Record);
  const auto Next = [] {
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall("next_record", 0x2000, {frameSlot(16)});
    Call.CallExpr->Type = NdType::makeVoid();
    return Call;
  };
  const auto Field = [](uint64_t Offset) {
    return HighExpr::makeLoad(op(NdOp::INT_ADD, local(1), constant(Offset)),
                              NdType::makeInt(4));
  };
  HighFunc Function = function(
      "saved_record",
      {Next(),
       assign(local(1), HighExpr::makeLoad(frameSlot(16), NdType::makeInt(8))),
       Next(), result(op(NdOp::INT_ADD, Field(4), Field(8)))});
  Function.Params.clear();
  Function.FrameSize = 64;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "typedef struct OUT_RECORD { int32_t first, middle, "
                       "last; } OUT_RECORD;\n";
    Definitions.Records = {{"OUT_RECORD", false}};
    Definitions.Tags = {{"OUT_RECORD", false}};
    return Definitions;
  };
  ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options, &Debug));
  Out.flush();
  EXPECT_NE(Source.find("->middle"), std::string::npos) << Source;
  EXPECT_NE(Source.find("->last"), std::string::npos) << Source;
  compileAndRun(Source + R"(
void next_record(OUT_RECORD **out) {
  static OUT_RECORD records[] = {
      {1, 2, 3}, {7, 11, 13}, {5, -2, -3}, {17, 19, 23}};
  static unsigned index;
  *out = &records[index++ % 4];
}
int main(void) {
  const uint64_t negative_words = (uint64_t)(uint32_t)-2 + (uint32_t)-3;
  return saved_record() != 5 || saved_record() != negative_words ||
         saved_record() != 5;
}
)");
}

/// Saves x in a slot, reads it back, then stores 5 to the slot at
/// \p Overwritten before returning what it read.
HighFunc reloaded(const std::string &Name, uint64_t Overwritten) {
  HighFunc F = function(
      Name, {store(frameSlot(16), input()),
             assign(local(1), HighExpr::makeLoad(frameSlot(16),
                                                 NdType::makeInt(8, false))),
             store(frameSlot(Overwritten), constant(5)), result(local(1))});
  F.FrameSize = 64;
  return F;
}

TEST(HighValueForward, CapturesTheWordWrittenToAnMProfileMask) {
  HighStmt Write;
  Write.Kind = StmtKind::Call;
  auto Field = ArmMProfileRegister | ArmMProfileNzcvq | 0x11;
  Write.CallExpr = HighExpr::makeCall(
      "", 0, {HighExpr::makeConst(Field, 4), HighExpr::makeConst(7, 1)});
  Write.CallExpr->IntrinsicId = Intrinsic::ArmMsr;
  Write.CallExpr->Type = NdType::makeVoid();
  auto F =
      function("change_priority", {Write, result(HighExpr::makeConst(0, 4))});
  F.Params.clear();
  F.ReturnType = NdType::makeInt(4, false);
  const auto Source = emit({F}, Arch::ARM);
  EXPECT_NE(Source.find("uint32_t __status = (uint32_t)("), std::string::npos)
      << Source;
  EXPECT_NE(
      Source.find(
          R"asm(__asm__ volatile("msr basepri, %0" : : "r"(__status) : "memory", "cc"))asm"),
      std::string::npos)
      << Source;
}

TEST(HighValueForward, ReturnTheCurrentSlotAtEachExit) {
  enum Case {
    Direct,
    Clobber,
    Observed,
    OtherSlot,
    AlsoUsed,
    KeepName,
    Narrow
  };
  for (auto Mode :
       {Direct, Clobber, Observed, OtherSlot, AlsoUsed, KeepName, Narrow}) {
    SCOPED_TRACE(Mode);
    const auto U = NdType::makeInt(8, false);
    auto Temp = [&] { return local(1, U); };
    auto Read = [&](uint64_t Offset) {
      return assign(Temp(), HighExpr::makeLoad(frameSlot(Offset), U));
    };
    auto First = Read(16);
    First.Val->SourceObservedLoad = Mode == Observed;
    First.KeepsName = Mode == KeepName;
    auto Early = when(input(), {First, result(Temp())});
    HighStmt Anchor;
    Anchor.Kind = StmtKind::Block;
    auto F =
        function("current_slot",
                 {store(frameSlot(16), input()), Early,
                  store(frameSlot(Mode == OtherSlot ? 32 : 16), constant(5)),
                  Read(Mode == OtherSlot ? 32 : 16), Anchor, result(Temp())});
    F.FrameSize = 64;
    if (Mode == Narrow)
      F.ReturnType = NdType::makeInt(1, false);
    if (Mode == Clobber)
      F.Body.insert(F.Body.end() - 1, store(frameSlot(16), constant(8)));
    if (Mode == AlsoUsed)
      F.Body.insert(F.Body.end() - 1, store(frameSlot(24), Temp()));
    auto Source = emit({F});
    EXPECT_EQ(declarationOf(Source, "t1").empty(), Mode == Direct) << Source;
    if (Mode == Direct || Mode == Clobber)
      compileAndRun(Source + R"(
int main(void){return current_slot(0)!=5||current_slot(8)!=8;}
)");
  }
}

TEST(HighValueForward, SlotLoadStaysBeforeAStoreToItsSlot) {
  const std::string Source = emit({reloaded("same_slot", 16)});
  EXPECT_NE(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
int main(void) { return same_slot(7) == 7 && same_slot(9) == 9 ? 0 : 1; }
)");
}

TEST(HighValueForward, SlotLoadStaysBeforeAnAssignmentToItsSlot) {
  HighFunc F = reloaded("assigned_slot", 16);
  F.Body[2] =
      assign(HighExpr::makeLoad(frameSlot(16), NdType::makeInt(8, false)),
             constant(5));
  const std::string Source = emit({F});
  EXPECT_NE(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
int main(void) { return assigned_slot(7) == 7 && assigned_slot(9) == 9 ? 0 : 1; }
)");
}

TEST(HighValueForward, SlotLoadFoldsPastAStoreToAnotherSlot) {
  const std::string Source = emit({reloaded("other_slot", 32)});
  EXPECT_EQ(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
int main(void) { return other_slot(7) == 7 && other_slot(9) == 9 ? 0 : 1; }
)");
}

TEST(HighValueForward, SkippedOperandStillFoldsAFrameSlotRead) {
  // A read at a fixed frame displacement observes nothing beyond the
  // function's own frame: it may run only on the path that uses its value.
  const auto Word = NdType::makeInt(8, false);
  auto Nonzero = [] {
    return op(NdOp::INT_NOTEQUAL, input(), constant(0), true);
  };
  auto Choice = op(NdOp::SELECT, Nonzero(), local(1, Word));
  Choice->Operands.push_back(constant(42));
  Choice->Type = Word;
  auto Both = op(NdOp::BOOL_AND, Nonzero(),
                 op(NdOp::INT_EQUAL, local(1, Word), constant(7), true), true);
  std::vector<HighFunc> Functions;
  for (const auto &[Name, Value] :
       {std::pair<const char *, ExprPtr>{"slot_choice", Choice},
        std::pair<const char *, ExprPtr>{"slot_both", Both}}) {
    HighFunc F = function(
        Name, {store(frameSlot(16), input()),
               assign(local(1, Word), HighExpr::makeLoad(frameSlot(16), Word)),
               result(Value)});
    F.FrameSize = 64;
    Functions.push_back(std::move(F));
  }
  const std::string Source = emit(Functions);
  EXPECT_TRUE(declarationOf(Source, "t1").empty()) << Source;
  compileAndRun(Source + R"(
int main(void) {
  return slot_choice(7) != 7 || slot_choice(0) != 42 || slot_both(7) != 1 ||
         slot_both(5) != 0 || slot_both(0) != 0;
}
)");
}

TEST(HighValueForward, SlotLoadStaysBeforeAStoreComputedFromTheFrame) {
  // Two words at -40 and -32 are one array.  A store to the first plus a
  // run-time offset writes the second when the offset is 8, whether the
  // address goes through a pointer to the first word or is computed in
  // place, so the read of the second word stays before the store.
  const auto Word = NdType::makeInt(8, false);
  for (bool ThroughPointer : {true, false}) {
    std::vector<HighStmt> Body = {store(frameSlot(40), constant(11)),
                                  store(frameSlot(32), constant(22))};
    ExprPtr Base = frameSlot(40);
    if (ThroughPointer) {
      Body.push_back(assign(local(2, Word), frameSlot(40)));
      Base = local(2, Word);
    }
    Body.push_back(
        assign(local(1, Word), HighExpr::makeLoad(frameSlot(32), Word)));
    Body.push_back(store(op(NdOp::INT_ADD, Base, input()), constant(99)));
    Body.push_back(result(local(1, Word)));
    HighFunc F = function("array_slot", std::move(Body));
    F.FrameSize = 64;
    const std::string Source = emit({F});
    compileAndRun(Source + R"(
int main(void) { return array_slot(8) == 22 && array_slot(0) == 22 ? 0 : 1; }
)");
  }
}

TEST(HighValueForward, AnAtomicAddACopyCarriesStaysBeforeALoadAfterIt) {
  // The atomic add returns the old *arg0, the copy widens it, and the load
  // after the add reads the sum.  Folded through the copy,
  // `*arg0 ^ (uint64_t)__atomic_fetch_add(arg0, 1, ...)` would read *arg0
  // unsequenced beside the add (x64o209_aacqrel).
  const auto Half = NdType::makeInt(4, false);
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(Half);
  auto Narrow = [&](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = 4;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, Half);
  };
  auto Widen = [&](ExprPtr Value) {
    auto E = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Value));
    E->Type = Word;
    return E;
  };
  auto Add = HighExpr::makeBinop(NdOp::ATOMIC_ADD, typedParameter(0, Pointer),
                                 HighExpr::makeConst(1, 4));
  Add->Type = Half;
  Add->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  auto Sum = op(NdOp::INT_XOR, local(3, Word), local(2, Word));
  Sum->Type = Word;
  HighFunc F = function(
      "add_then_read",
      {assign(Narrow(1), Add), assign(local(2, Word), Widen(Narrow(1))),
       assign(local(3, Word),
              Widen(HighExpr::makeLoad(typedParameter(0, Pointer), Half))),
       result(Sum)});
  F.Params = {{"arg0", Pointer}};
  // This checks HighIR effect sequencing on the executing host. The writer
  // preserves target-native atomics, so x86 LOCK assembly cannot execute in
  // an ARM64 C fixture; both hosts must execute the same memory/result oracle.
  const auto NativeArch =
      llvm::Triple(llvm::sys::getDefaultTargetTriple()).isAArch64()
          ? Arch::AArch64
          : Arch::X64;
  const std::string Source = emit({F}, NativeArch);
  compileAndRun(Source + R"(
int main(void) {
  uint32_t value = 5;
  return add_then_read(&value) == (6 ^ 5) && value == 6 ? 0 : 1;
}
)");
}

TEST(HighValueForward, AnIndirectCallReadsItsTargetFromASlot) {
  // The function pointer is kept in a frame slot and called through it: the
  // slot is read like any other, and the frame that holds it is declared.
  auto Call = HighExpr::makeCall("indirect", 0, {constant(5)});
  Call->IsIndirectCall = true;
  Call->IndirectTarget =
      HighExpr::makeLoad(frameSlot(40), NdType::makeInt(8, false));
  Call->Type = NdType::makeInt(8, false);
  HighFunc F =
      function("through_slot", {store(frameSlot(40), input()), result(Call)});
  F.FrameSize = 64;
  const std::string Source = emit({F});
  compileAndRun(Source + R"(
static uint64_t twice(uint64_t x) { return 2 * x; }
int main(void) {
  return through_slot((uint64_t)(uintptr_t)twice) == 10 ? 0 : 1;
}
)");
}

TEST(HighValueForward, AForwardedConversionComparesInItsOwnType) {
  // t1 = (int8_t)wide, a byte of a 128-bit vector, declared uint8_t: its
  // definition prints in place as a signed byte, and the unsigned compare
  // `x < t1` (pmaxub's) must still compare unsigned bytes.
  MedVar Wide;
  Wide.Kind = MedVar::Param;
  Wide.Id = 0;
  Wide.Size = 16;
  Wide.TheArch = Arch::X64;
  MedVar Byte;
  Byte.Kind = MedVar::Param;
  Byte.Id = 1;
  Byte.Size = 1;
  Byte.TheArch = Arch::X64;
  const TypeRef U8 = NdType::makeInt(1, false);
  auto Lane = std::make_shared<HighExpr>();
  Lane->Kind = ExprKind::Cast;
  Lane->Type = Lane->CastTo = NdType::makeInt(1, true);
  Lane->Operands = {HighExpr::makeVar(Wide, NdType::makeInt(16, false))};
  MedVar T;
  T.Kind = MedVar::Temp;
  T.Id = 1;
  T.Size = 1;
  T.TheArch = Arch::X64;
  auto Less = HighExpr::makeBinop(NdOp::INT_LESS, HighExpr::makeVar(Byte, U8),
                                  HighExpr::makeVar(T, U8));
  Less->Type = NdType::makeInt(1, false);
  auto Result = HighExpr::makeUnary(NdOp::INT_ZEXT, Less);
  Result->Type = NdType::makeInt(8, false);
  HighFunc F = function(
      "byte_below", {assign(HighExpr::makeVar(T, U8), Lane), result(Result)});
  F.Params = {{"arg0", NdType::makeInt(16, false)}, {"arg1", U8}};
  const std::string Source = emit({F});
  compileAndRun(Source + R"(
int main(void) {
  const unsigned __int128 lanes = (unsigned __int128)0xA0A0A0A0A0A0A0A0ull;
  if (byte_below(lanes, 5) != 1 || byte_below(lanes, 0xB0) != 0)
    return 1;
  return byte_below(lanes, 0x9F) != 1;
}
)");
}

TEST(HighValueForward, CallCaptureRetainsTheAssignmentConversion) {
  constexpr va_t Callee = 0x2600;
  class CallDebug : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Callee)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "return_word";
      Function.ReturnType = NdType::makeInt(8, true);
      Function.Params = {{"value", NdType::makeInt(8, false)}};
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  auto Probe = [&] {
    auto E = HighExpr::makeCall("return_word", Callee, {input()});
    E->Type = NdType::makeInt(8, true);
    return E;
  };
  auto Capture = [&](const char *Name, TypeRef Type, bool Signed) {
    auto Local = local(19, Type);
    Local->Var.Size = Type->Size;
    ExprPtr Condition = Signed ? op(NdOp::INT_SLESS, Local,
                                    HighExpr::makeConst(0, Type->Size), true)
                               : Local;
    return function(Name, {assign(Local, Probe()),
                           when(Condition, {result(constant(3))}),
                           result(constant(4))});
  };
  const auto Byte = Capture("captured_byte", NdType::makeInt(1, false), false);
  const auto Word = Capture("captured_word", NdType::makeInt(4, true), true);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({Byte, Word}, Out, Options, &Debug));
  EXPECT_TRUE(declarationOf(Source, "t19").empty()) << Source;
  compileAndRun(Source + R"(
static unsigned calls;
int64_t return_word(uint64_t value) {
  ++calls;
  return (int64_t)value;
}
int main(void) {
  const uint64_t inputs[] = {0, 1, 0x100, 0x1ff, 0x7fffffff, 0x80000000,
                             UINT64_C(0x100000000), UINT64_MAX};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    const uint64_t x = inputs[i];
    calls = 0;
    if (captured_byte(x) != ((uint8_t)x ? 3u : 4u) || calls != 1) return 1;
    if (captured_word(x) != (((x >> 31) & 1) ? 3u : 4u) || calls != 2) return 2;
  }
  return 0;
}
)");
}

TEST(HighValueForward, ReturnTheSelectedWordOnTheEdgeThatComputesIt) {
  const auto Word = NdType::makeInt(8, false);
  auto Read = HighExpr::makeLoad(input(), Word);
  auto Test = when(input(), {assign(local(3, Word), Read)});
  Test.Kind = StmtKind::IfElse;
  Test.ElseBody = {assign(local(3, Word), constant(17))};
  HighStmt Join;
  Join.Kind = StmtKind::Block;
  Join.Addr = 0x1040;
  auto F = function("selected", {Test, Join, result(local(3, Word))});
  F.Body.back().Addr = 0x1044;
  const auto C = emit({F});
  EXPECT_TRUE(declarationOf(C, "t3").empty()) << C;
  EXPECT_EQ(llvm::StringRef(C).count("    return "), 2u) << C;
  compileAndRun(C + R"(
int main(void) {
  uint64_t value = UINT64_MAX;
  return selected(0) != 17 || selected((uintptr_t)&value) != value;
}
)");

  // The read cannot move past a store that might change its value.
  HighStmt Write;
  Write.Kind = StmtKind::Store;
  Write.StoreAddr = input();
  Write.StoreVal = constant(0);
  F.Body.front().Body.push_back(Write);
  const auto WithStore = emit({F});
  EXPECT_FALSE(declarationOf(WithStore, "t3").empty()) << WithStore;
  compileAndRun(WithStore + R"(
int main(void) {
  uint64_t value = 91;
  return selected((uintptr_t)&value) != 91 || value != 0;
}
)");
}

TEST(HighValueForward, EveryLeafMustDefineTheReturnedWord) {
  auto Word = NdType::makeInt(8, false);
  auto Set = [&](uint64_t N) { return assign(local(3, Word), constant(N)); };
  auto Inner = when(local(4, Word), {Set(11)});
  Inner.Kind = StmtKind::IfElse;
  Inner.ElseBody = {Set(7)};
  auto Load = assign(local(4, Word), HighExpr::makeLoad(input(), Word));
  auto Outer = when(input(), {Load, Inner});
  Outer.Kind = StmtKind::IfElse;
  Outer.ElseBody = {Set(17)};
  auto F = function("nested", {Outer, result(local(3, Word))});
  const auto C = emit({F});
  EXPECT_TRUE(declarationOf(C, "t3").empty()) << C;
  EXPECT_EQ(llvm::StringRef(C).count("    return "), 3u) << C;
  const std::string Check = R"(
int main(void) {
  uint64_t a = 0, b = 1;
  return nested(0) != 17 || nested((uintptr_t)&a) != 7 ||
         nested((uintptr_t)&b) != 11;
}
)";
  compileAndRun(C + Check);

  // A leaf can inherit a value from before the tree. Don't return
  // another local on that path, or partially rewrite its siblings.
  F.Body.front().Body.back().ElseBody = {assign(local(4, Word), constant(2))};
  F.Body.insert(F.Body.begin(), Set(7));
  const auto Inherited = emit({F});
  EXPECT_EQ(llvm::StringRef(Inherited).count("    return "), 1u) << Inherited;
  compileAndRun(Inherited + Check);
}

TEST(HighValueForward, AZeroTestSelectsTheIntegerLiteralAtTheJoin) {
  const auto Word = NdType::makeInt(8, false);
  auto Choice = when(op(NdOp::INT_NOTEQUAL, input(), constant(0), true),
                     {assign(local(3, Word), constant(37))});
  Choice.Kind = StmtKind::IfElse;
  Choice.ElseBody = {assign(local(3, Word), constant(42))};
  Choice.Body.front().Addr = 0x1020;
  Choice.ElseBody.front().Addr = 0x1030;
  const auto Value = op(NdOp::INT_ADD, local(3, Word), constant(1));
  auto F = function("picked", {Choice, result(Value)});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1020, 1}, Choice.Body.front()),
      observeHighStatement(F.Entry, {0x1030, 1}, Choice.ElseBody.front())};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  const auto Question = C.find(" ? ");
  const auto Colon = C.find(" : ", Question);
  EXPECT_NE(Question, std::string::npos) << C;
  EXPECT_NE(Colon, std::string::npos) << C;
  bool Yes = false, No = false;
  for (const auto &A : Map.Anchors)
    for (const auto &Occurrence : A.Occurrences) {
      Yes |= Occurrence.Address == 0x1020 && A.Span.Begin > Question &&
             A.Span.End <= Colon;
      No |= Occurrence.Address == 0x1030 && A.Span.Begin > Colon;
    }
  EXPECT_TRUE(Yes && No);
  compileAndRun(C + R"(
int main(void) {
  return picked(0) != 43 || picked(1) != 38 || picked(UINT64_MAX) != 38;
}
)");
  F.Body.front().ElseBody.front().Val = HighExpr::makeLoad(input(), Word);
  EXPECT_EQ(emit({F}).find(" ? "), std::string::npos);
  // With -1 and an unsigned 32-bit literal a conditional could first
  // convert -1 to UINT32_MAX, then extend the wrong value to the carrier.
  F.Body.front().Body.front().Val = constant(0x80000000);
  F.Body.front().ElseBody.front().Val = constant(UINT64_MAX);
  EXPECT_EQ(emit({F}).find(" ? "), std::string::npos);
}

TEST(HighValueForward, ALogicalDiamondMaterializesOneTruthValue) {
  const auto Word = NdType::makeInt(8, false);
  auto Nonzero = [](ExprPtr X) {
    return op(NdOp::INT_NOTEQUAL, X, constant(0), true);
  };
  const auto Read = HighExpr::makeLoad(input(), Word);
  auto Both = op(NdOp::BOOL_AND, Nonzero(input()), Nonzero(Read), true);
  auto Set = when(Both, {assign(local(3, Word), constant(1))});
  Set.Kind = StmtKind::IfElse;
  Set.Addr = 0x1010;
  Set.Body.front().Addr = 0x1020;
  Set.ElseBody = {assign(local(3, Word), constant(0))};
  Set.ElseBody.front().Addr = 0x1030;
  const auto Value = op(NdOp::INT_ADD, local(3, Word), constant(5));
  auto F = function("truth_sum", {Set, result(Value)});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1020, 1}, Set.Body.front()),
      observeHighStatement(F.Entry, {0x1030, 1}, Set.ElseBody.front())};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_EQ(C.find("if ("), std::string::npos) << C;
  EXPECT_NE(C.find(" && "), std::string::npos) << C;
  for (va_t At : {0x1020, 0x1030}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped);
  }
  compileAndRun(C + R"(
int main(void) {
  uint64_t zero = 0, high = UINT64_MAX;
  return truth_sum(0) != 5 || truth_sum((uintptr_t)&zero) != 5 ||
         truth_sum((uintptr_t)&high) != 6;
}
)");
  F.Body.front().Body.front().Val = constant(2);
  EXPECT_NE(emit({F}).find("if ("), std::string::npos);

  Set.Cond = op(NdOp::BOOL_OR, op(NdOp::INT_EQUAL, input(), constant(0), true),
                Nonzero(Read), true);
  std::swap(Set.Body, Set.ElseBody);
  const auto Inverse = emit({function("inverse_truth", {Set, result(Value)})});
  EXPECT_EQ(Inverse.find("if ("), std::string::npos) << Inverse;
  compileAndRun(Inverse + R"(
int main(void) {
  uint64_t zero = 0, high = UINT64_MAX;
  return inverse_truth(0) != 5 || inverse_truth((uintptr_t)&zero) != 6 ||
         inverse_truth((uintptr_t)&high) != 5;
}
)");
}

TEST(HighValueForward, AFinalCallCannotFollowAProvedStop) {
  auto Callee = [](const char *Name, va_t Address) {
    auto E = HighExpr::makeCall(Name, Address, {input()});
    E->Type = NdType::makeInt(8, true);
    return E;
  };
  auto Stop = assign(local(4), Callee("fail_path", 0x2100));
  Stop.Addr = 0x1010;
  Stop.Val->DoesNotReturn = true;
  auto Check = when(input(), {Stop});
  Check.Addr = 0x1000;
  auto Value = assign(local(2), Callee("normal_path", 0x2200));
  Value.Addr = 0x1020;
  auto Ret = result(local(2));
  Ret.Addr = 0x1030;
  auto F = function("call_paths", {Check, Value, Ret});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {Check.Addr, 1}, Check),
      observeHighStatement(F.Entry, {Stop.Addr, 1}, Stop),
      observeHighStatement(F.Entry, {Value.Addr, 1}, Value),
      observeHighStatement(F.Entry, {Ret.Addr, 1}, Ret)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_NE(C.find("} else {"), std::string::npos) << C;
  for (va_t At : {Check.Addr, Stop.Addr, Value.Addr, Ret.Addr}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At << C;
  }
  compileAndRun(C + R"(
static int calls;
int64_t normal_path(uint64_t n) { ++calls; return 17 + n; }
int64_t fail_path(uint64_t n) { __builtin_trap(); }
int main(void) {
  return call_paths(0) != 17 || calls != 1;
}
)");
  Stop.Val->DoesNotReturn = false;
  EXPECT_EQ(emit({F}).find("} else {"), std::string::npos);
}

TEST(HighValueForward, EachCheckedCallCanFinishItsOwnCleanup) {
  auto Call = [](const char *Name, va_t At) {
    auto E = HighExpr::makeCall(Name, At, {input()});
    E->Type = NdType::makeInt(8, true);
    return E;
  };
  auto Step = [&](const char *Name, va_t At) {
    return assign(local(1), Call(Name, At));
  };
  auto Action = [&](const char *Name, va_t At) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr = Call(Name, At);
    return S;
  };
  auto Check = [&](std::vector<HighStmt> Yes, std::vector<HighStmt> No) {
    auto Test = when(op(NdOp::INT_NOTEQUAL, local(1), constant(0), true),
                     std::move(Yes));
    Test.Kind = StmtKind::IfElse;
    Test.ElseBody = std::move(No);
    return Test;
  };
  auto Last = Check({Action("on_ready", 0x2300)}, {Action("undo_b", 0x2400)});
  auto Skip =
      when(op(NdOp::INT_EQUAL, input(), constant(0), true), {result(local(1))});
  auto First =
      Check({Step("next_step", 0x2200), Last},
            {Action("undo_a", 0x2500), Skip, Action("restore_a", 0x2600)});
  auto Exit = result(local(1));
  Exit.Addr = 0x1080;
  auto F = function("checked_setup", {Step("begin_step", 0x2100), First, Exit});
  auto Original = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  unsigned Guards = 0;
  for (const auto &S : F.Body) {
    if (S.Kind != StmtKind::If)
      continue;
    ASSERT_FALSE(S.Body.empty());
    const auto &Tail = S.Body.back();
    EXPECT_EQ(Tail.Kind, StmtKind::Return);
    EXPECT_EQ(Tail.sourceAddress(), Exit.Addr);
    EXPECT_EQ(Tail.Addr, 0u);
    ++Guards;
  }
  EXPECT_EQ(Guards, 2u);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  auto C = emit({F});
  EXPECT_EQ(C.find("else"), std::string::npos) << C;
  compileAndRun(C + R"(
static unsigned steps;
int64_t begin_step(uint64_t n) { steps = 1; return n >= 2; }
int64_t next_step(uint64_t n) { steps = 10*steps + 2; return n == 3 ? 42 : 0; }
int on_ready(uint64_t n) { steps = 10*steps + 3; return 0; }
int undo_b(uint64_t n) { steps = 10*steps + 4; return 0; }
int undo_a(uint64_t n) { steps = 10*steps + 5; return 0; }
int restore_a(uint64_t n) { steps = 10*steps + 6; return 0; }
int main(void) {
  if (checked_setup(0) || steps != 15) return 1;
  if (checked_setup(1) || steps != 156) return 2;
  if (checked_setup(2) || steps != 124) return 3;
  return checked_setup(3) != 42 || steps != 123;
}
)");
  auto Different = Original;
  Different.Body[1].ElseBody[1].Body.back() = result(constant(7));
  EXPECT_FALSE(recoverHighSourceRegions(Different));
  auto Separate = Original;
  Separate.Body[1].ElseBody[1].Body.back().Addr = 0x1040;
  EXPECT_FALSE(recoverHighSourceRegions(Separate));
  Original.Body.back() = result(Call("another", 0x2700));
  EXPECT_FALSE(recoverHighSourceRegions(Original));
}

TEST(HighValueForward, AStoreAndItsChangeFlagShareTheGuard) {
  const auto Width = NdType::makeInt(8, false);
  auto Cell = [&] { return op(NdOp::INT_ADD, input(), constant(8)); };
  auto Set = [&](int Value) { return assign(local(3), constant(Value)); };
  auto Changed = when(
      op(NdOp::INT_EQUAL, HighExpr::makeLoad(Cell(), Width), constant(0), true),
      {store(Cell(), constant(17)), Set(1)});
  Changed.Kind = StmtKind::IfElse;
  Changed.Addr = 0x1010;
  Changed.Body.front().Addr = 0x1018;
  Changed.Body.back().Addr = 0x101C;
  Changed.ElseBody = {Set(0)};
  Changed.ElseBody.front().Addr = 0x1020;
  auto Valid =
      when(op(NdOp::INT_NOTEQUAL, input(), constant(0), true), {Changed});
  Valid.Kind = StmtKind::IfElse;
  Valid.Addr = 0x1000;
  Valid.ElseBody = {Set(0)};
  Valid.ElseBody.front().Addr = 0x1024;
  auto F = function("try_set",
                    {Valid, result(op(NdOp::INT_ADD, local(3), constant(2)))});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {Valid.Addr, 1}, Valid),
      observeHighStatement(F.Entry, {Changed.Addr, 1}, Changed),
      observeHighStatement(F.Entry, {0x1018, 1}, Changed.Body.front()),
      observeHighStatement(F.Entry, {0x101C, 1}, Changed.Body.back()),
      observeHighStatement(F.Entry, {0x1020, 1}, Changed.ElseBody.front()),
      observeHighStatement(F.Entry, {0x1024, 1}, Valid.ElseBody.front())};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_NE(C.find(" && "), std::string::npos) << C;
  EXPECT_EQ(C.find("else"), std::string::npos) << C;
  for (va_t At : {0x1000, 0x1010, 0x1018, 0x101C, 0x1020, 0x1024}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At;
  }
  compileAndRun(C + R"(
int main(void) {
  uint64_t pair[2] = {5, 0};
  if (try_set(0) != 2) return 1;
  if (try_set((uintptr_t)pair) != 3 || pair[1] != 17) return 2;
  pair[1] = 4;
  return try_set((uintptr_t)pair) != 2 || pair[1] != 4 || pair[0] != 5;
}
)");
  auto Reject = [&](auto Edit) {
    auto G = F;
    Edit(G.Body.front().Body.front());
    EXPECT_EQ(emit({G}).find(" && "), std::string::npos);
  };
  Reject([&](HighStmt &S) { S.ElseBody.front() = Set(2); });
  Reject([&](HighStmt &S) { S.Body.front().StoreVal = local(3); });
  Reject([&](HighStmt &S) { S.Body.front().StoreAddr = local(3); });
}

TEST(HighValueForward, ProtectedResultsKeepTheTestAfterEveryLastValue) {
  auto Read = [](ExprPtr P) {
    return HighExpr::makeLoad(P, NdType::makeInt(8, false));
  };
  auto Cookie = Read(constant(0x28));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  auto Different = op(NdOp::INT_NOTEQUAL, input(), Cookie, true);
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  Fail.Addr = 0x10F0;
  auto Protection = when(Different, {Fail});
  Protection.Addr = 0x1060;
  auto Set = [](ExprPtr E) { return assign(local(4), E); };
  auto Choice = [](ExprPtr Condition, std::vector<HighStmt> Yes,
                   std::vector<HighStmt> No) {
    auto Test = when(Condition, std::move(Yes));
    Test.Kind = StmtKind::IfElse;
    Test.ElseBody = std::move(No);
    return Test;
  };
  auto Nonzero = [&](int Id) {
    return op(NdOp::INT_NOTEQUAL, local(Id), constant(0), true);
  };
  auto Fallback = Choice(Nonzero(3), {Set(local(3))}, {Set(Read(input()))});
  Fallback.Addr = 0x1040;
  Fallback.Body.front().Addr = 0x1044;
  Fallback.ElseBody.front().Addr = 0x1048;
  auto Test = Choice(
      op(NdOp::INT_EQUAL, input(), constant(9), true), {Set(constant(5))},
      {assign(local(3), op(NdOp::INT_AND, input(), constant(1))), Fallback});
  auto Exit = result(local(4));
  Exit.Addr = 0x1068;
  auto F = function("checked_value", {Test, Protection, Exit});
  auto Print = [&](const HighFunc &Body, CSourceMap *Map = nullptr) {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    O.SourceMap = Map;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({Body}, OS, O));
    const auto Entry = C.find("/* neverd.entry:");
    EXPECT_NE(Entry, std::string::npos);
    return Entry == std::string::npos ? std::string() : C.substr(Entry);
  };
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1040, 1}, Fallback),
      observeHighStatement(F.Entry, {0x1044, 1}, Fallback.Body.front()),
      observeHighStatement(F.Entry, {0x1048, 1}, Fallback.ElseBody.front()),
      observeHighStatement(F.Entry, {0x1060, 1}, Protection),
      observeHighStatement(F.Entry, {0x10F0, 1}, Fail),
      observeHighStatement(F.Entry, {0x1068, 1}, Exit)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = Print(F, &Map);
  SCOPED_TRACE(C);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 2u);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_mem_load_fs_"), 2u);
  EXPECT_EQ(llvm::StringRef(C).count("return "), 2u);
  EXPECT_LT(C.find("neverd_check_stack_guard("), C.find("return "));
  EXPECT_LT(C.rfind("*(uint64_t *)"), C.rfind("neverd_check_stack_guard("));
  EXPECT_LT(C.rfind("neverd_check_stack_guard("), C.rfind("return "));
  EXPECT_EQ(llvm::StringRef(C).count("else"), 1u);
  // Supply a synthetic thread word so even a host without x86 FS can
  // check the number and order of the reads on each exit.
  compileAndRun(R"(
#include <stdint.h>
static uint64_t saved;
static unsigned reads, checks;
static uint64_t neverd_mem_load_fs_u64(uintptr_t offset) {
  if (offset != 0x28 || reads != checks) __builtin_trap();
  ++reads;
  return saved;
}
static void neverd_check_stack_guard(int intact) {
  if (!intact || ++checks != reads) __builtin_trap();
}
)" + C + R"(
int main(void) {
  uint64_t cell = 15;
  saved = 9;
  if (checked_value(saved) != 5 || checks != 1) return 1;
  saved = 3;
  if (checked_value(saved) != 1 || checks != 2) return 2;
  saved = (uintptr_t)&cell;
  return checked_value(saved) != 15 || checks != 3 || reads != 3;
}
)");
  for (va_t At : {0x1040, 0x1044, 0x1048, 0x1060, 0x10F0, 0x1068}) {
    bool Found = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Found |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Found) << At;
  }
  auto Depends = F;
  Depends.Body[0].ElseBody.back().ElseBody.front() = Set(local(4));
  EXPECT_EQ(llvm::StringRef(Print(Depends)).count("neverd_check_stack_guard("),
            1u);
  Cookie->Operands[0] = constant(0x30);
  EXPECT_EQ(llvm::StringRef(Print(F)).count("neverd_check_stack_guard("), 0u);
}

TEST(HighValueForward, RangeChecksKeepTheLoadBehindTheFirstTest) {
  auto Base = HighExpr::makeLoad(input(), NdType::makeInt(8, true));
  auto F = function("checked_end",
                    {when(op(NdOp::INT_EQUAL, input(), constant(0), true),
                          {result(constant(-1))}),
                     assign(local(1), Base),
                     assign(local(2), op(NdOp::INT_ADD, local(1), constant(7))),
                     when(op(NdOp::INT_LESS, constant(60), local(2), true),
                          {result(constant(-1))}),
                     result(op(NdOp::INT_XOR, local(1), local(2)))});
  HighSourceMap Sources;
  for (unsigned I = 0; I < 4; ++I) {
    auto &S = F.Body[I];
    S.Addr = 0x1000 + 4 * I;
    Sources.push_back(observeHighStatement(F.Entry, {S.Addr, 1}, S));
  }
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto Source = emit({F}, Arch::X64, &Map);
  for (unsigned I = 0; I < 4; ++I) {
    bool Found = false;
    for (const auto &A : Map.Anchors)
      for (const auto &O : A.Occurrences)
        Found |= O.Address == F.Body[I].Addr && A.Span.End > A.Span.Begin;
    EXPECT_TRUE(Found) << I;
  }
  const auto At = Source.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  const auto Body = Source.substr(At);
  SCOPED_TRACE(Body);
  EXPECT_NE(Body.find(" || "), std::string::npos);
  EXPECT_EQ(llvm::StringRef(Body).count("if ("), 1u);
  compileAndRun(Source + R"(
int main(void) {
  uint64_t v = 54;
  if (checked_end(0) != (uint64_t)-1) return 1;
  if (checked_end((uintptr_t)&v) != (uint64_t)-1) return 2;
  v = 53;
  return checked_end((uintptr_t)&v) != (53 ^ 60);
}
)");
  F.Body[1].KeepsName = true;
  EXPECT_EQ(emit({F}).find(" || ", At), std::string::npos);
  F.Body[1].KeepsName = false;
  F.Body[3].Body.front().RetVal = constant(-2);
  EXPECT_EQ(emit({F}).find(" || ", At), std::string::npos);
}

TEST(HighValueForward, AFixedWalkKeepsTheLastSlotResult) {
  auto Arr = local(1), Cur = local(2), Next = local(3), Value = local(4);
  auto Step = assign(Next, op(NdOp::INT_ADD, Cur, constant(8)));
  auto Read = assign(Value, HighExpr::makeLoad(Cur, NdType::makeInt(8, true)));
  auto Update =
      when(op(NdOp::INT_NOTEQUAL, Value, constant(0), true),
           {assign(Value, op(NdOp::INT_ADD, Value, constant(1))),
            store(op(NdOp::INT_SUB, Next, constant(8)), constant(0))});
  auto Exit = when(
      op(NdOp::INT_EQUAL, Next, op(NdOp::INT_ADD, Arr, constant(24)), true),
      {result(Value)});
  auto F = function("walk", {assign(Arr, input()), assign(Cur, Arr),
                             loop(constant(1), {Step, Read, Update, Exit,
                                                assign(Cur, Next)})});
  F.Body.back().Body[3].Addr = 0x1010;
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1010, 1}, F.Body.back().Body[3])};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  const auto At = C.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  SCOPED_TRACE(C.substr(At));
  const auto Header = C.find("for (", At);
  EXPECT_NE(Header, std::string::npos);
  bool Mapped = false;
  for (const auto &A : Map.Anchors)
    for (const auto &Occurrence : A.Occurrences)
      Mapped |= Occurrence.Address == 0x1010 && A.Span.Begin <= Header &&
                A.Span.End > Header;
  EXPECT_TRUE(Mapped);
  compileAndRun(C + R"(
int main(void) {
  int64_t slots[] = {1, 0, 9, 41};
  if (walk((uintptr_t)slots) != 10 || slots[0] || slots[2] || slots[3] != 41) return 1;
  slots[1] = 8;
  return walk((uintptr_t)slots) != 0 || slots[1] || slots[3] != 41;
}
)");
  auto &Body = F.Body.back().Body;
  auto &Action = Body[2].Body;
  Action.front().Dst = Next;
  EXPECT_EQ(emit({F}).find("for (", At), std::string::npos);
  Action.front().Dst = Value;
  const auto Saved = Action.front().Val;
  Action.front().Val = HighExpr::makeCall("i", 0x3000, {Value});
  Action.front().Val->Type = Value->Type;
  EXPECT_EQ(emit({F}).find("for (", At), std::string::npos);
  Action.front().Val = Saved;
  auto &Test = Body[3];
  Test.Cond =
      op(NdOp::INT_EQUAL, Next, op(NdOp::INT_ADD, Arr, constant(25)), true);
  EXPECT_EQ(emit({F}).find("for (", At), std::string::npos);
}

TEST(HighValueForward, ComplementaryWritesShareTheirScalarExit) {
  auto Word = local(1), Status = local(2);
  auto A = result(Status), B = result(Status);
  A.Addr = 0x1030;
  B.Addr = 0x1040;
  auto Nonzero = [](ExprPtr E) {
    return op(NdOp::INT_NOTEQUAL, E, constant(0), true);
  };
  auto Both = op(NdOp::BOOL_AND, Nonzero(Status), Nonzero(Word), true);
  auto Yes = store(input(), op(NdOp::INT_OR, Word, constant(8)));
  auto No = store(input(), op(NdOp::INT_AND, Word, constant(~uint64_t(8))));
  auto Test = when(Both, {Yes, A});
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x1038;
  auto F = function(
      "update",
      {assign(Status,
              HighExpr::makeLoad(op(NdOp::INT_ADD, input(), constant(8)),
                                 NdType::makeInt(8, true))),
       assign(Word, HighExpr::makeLoad(input(), NdType::makeInt(8, true))),
       Test, Anchor, No, B});
  const HighSourceMap Sources = {observeHighStatement(F.Entry, {A.Addr, 1}, A),
                                 observeHighStatement(F.Entry, {B.Addr, 1}, B)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto C = emit({F}, Arch::X64, &Map);
  const auto At = C.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  SCOPED_TRACE(C.substr(At));
  EXPECT_NE(C.find("} else {", At), std::string::npos);
  EXPECT_NE(C.find("&& t1 != 0", At), std::string::npos);
  const auto Exit = C.find("return ", At);
  ASSERT_NE(Exit, std::string::npos);
  EXPECT_EQ(C.find("return ", Exit + 1), std::string::npos);
  for (va_t Site : {A.Addr, B.Addr}) {
    bool Found = false;
    for (const auto &Span : Map.Anchors)
      for (const auto &Occ : Span.Occurrences)
        Found |= Occ.Address == Site && Span.Span.Begin <= Exit &&
                 Span.Span.End > Exit;
    EXPECT_TRUE(Found);
  }
  compileAndRun(C + R"(
int main(void) {
  int64_t p[] = {1, 4};
  if (update((uintptr_t)p) != 4 || p[0] != 9) return 1;
  p[1] = 0;
  if (update((uintptr_t)p) != 0 || p[0] != 1) return 2;
  p[0] = 0; p[1] = 7;
  return update((uintptr_t)p) != 7 || p[0];
}
)");
  Test.Cond = op(NdOp::BOOL_AND, Nonzero(input()), Nonzero(Word), true);
  auto Guard = when(op(NdOp::INT_EQUAL, Status, constant(0), true),
                    {F.Body[1], Test, Anchor, No, B});
  auto G =
      function("checked", {F.Body.front(), Guard, Anchor, result(constant(3))});
  const auto Early = emit({G});
  const auto OnError = Early.find("return 3;", At);
  ASSERT_NE(OnError, std::string::npos) << Early.substr(At);
  const auto Choice = Early.find("} else {", At);
  ASSERT_NE(Choice, std::string::npos);
  EXPECT_LT(OnError, Choice);
  compileAndRun(Early + R"(
int main(void) {
  int64_t p[]={27,19};
  if(checked((uintptr_t)p)!=3 || p[0]!=27)return 1;
  p[0]=1; p[1]=0;
  if (checked((uintptr_t)p)!=0 || p[0]!=9) return 2;
  p[0]=0;
  return checked((uintptr_t)p)!=0 || p[0];
}
)");
  auto Other = F;
  Other.Body[4].StoreAddr = op(NdOp::INT_ADD, input(), constant(8));
  EXPECT_EQ(emit({Other}).find("} else {", At), std::string::npos);
  Other = F;
  Other.Body[4].ObservedStore = true;
  EXPECT_EQ(emit({Other}).find("} else {", At), std::string::npos);
  Other = F;
  Other.Body[4].StoreVal = op(NdOp::INT_AND, Word, constant(~uint64_t(16)));
  EXPECT_EQ(emit({Other}).find("} else {", At), std::string::npos);
  F.Body.back().RetVal = constant(0);
  EXPECT_EQ(emit({F}).find("} else {", At), std::string::npos);
}

TEST(HighValueForward, ThumbStatusChecksIncludeAComparedSuccessExit) {
  // Three calls of check. All copy r0 to r3 and compare r3 with zero;
  // the first two branch on NE, the last jumps straight to the join.
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.ARMRequiredMode = InstructionMode::Thumb;
  Segment Code;
  Code.VA = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0x10, 0xb5, 0x00, 0xf0, 0x0f, 0xf8, 0x03, 0x46, 0x00, 0x2b,
               0x09, 0xd1, 0x00, 0xf0, 0x0a, 0xf8, 0x03, 0x46, 0x00, 0x2b,
               0x04, 0xd1, 0x00, 0xf0, 0x05, 0xf8, 0x03, 0x46, 0x00, 0x2b,
               0x00, 0xe0, 0x00, 0xbf, 0x10, 0xbd, 0x70, 0x47};
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(std::move(Code));
  auto Word = NdType::makeInt(4, false);
  auto V = local(3, Word);
  V->Var.TheArch = Arch::ARM;
  V->Var.Size = 4;
  HighFunc F;
  F.Name = "validate";
  F.Entry = 0x1000;
  F.ReturnType = Word;
  for (va_t At : {0x1002, 0x100c, 0x1016}) {
    auto Call = HighExpr::makeCall("check", 0x1024, {});
    Call->CallSiteAddr = At;
    Call->Type = Word;
    F.Body.push_back(assign(V, Call));
    F.Body.back().Addr = At;
    F.Body.push_back(At == 0x1016 ? result(V)
                                  : when(op(NdOp::INT_NOTEQUAL, V,
                                            HighExpr::makeConst(0, 4), true),
                                         {result(V)}));
    F.Body.back().Addr = At + 8;
  }
  F.Body.emplace_back().Addr = 0x1020;
  F.Body.emplace_back().Addr = 0x1022;
  F.Body.push_back(result(V));
  F.Body.back().Addr = 0x1022;
  auto Source = [&](CSourceMap *Map = nullptr) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    Options.SourceMap = Map;
    EXPECT_TRUE(HighCEmitter().emit({F}, Out, Options));
    return Text;
  };
  HighSourceMap Sources;
  for (auto &S : F.Body)
    if (S.Kind == StmtKind::Return)
      Sources.push_back(observeHighStatement(F.Entry, {S.Addr, 1}, S));
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto C = Source(&Map);
  auto At = C.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  auto View = llvm::StringRef(C).substr(At);
  EXPECT_EQ(View.count("if ("), 3u) << View.str();
  EXPECT_EQ(View.count("return 0;"), 1u) << View.str();
  EXPECT_EQ(View.count("check("), 3u) << View.str();
  for (auto &S : F.Body) {
    if (S.Kind != StmtKind::Return)
      continue;
    auto Offset = C.rfind(S.Addr == 0x101e ? "if (" : "return 0;");
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occ : A.Occurrences)
        Mapped |= Occ.Address == S.Addr && A.Span.Begin <= Offset &&
                  A.Span.End > Offset;
    EXPECT_TRUE(Mapped) << S.Addr;
  }
  compileAndRun("#include <stdint.h>\nstatic unsigned calls, fail;\n"
                "static uint32_t check(void) {return ++calls == fail ? "
                "0x80000001U : 0;}\n" +
                View.str() + R"c(
int main(void) {
  for (fail=0; fail<=3; ++fail) {
    calls=0;
    if (validate()!=(fail ? 0x80000001U : 0) || calls!=(fail ? fail : 3))return 1;
  }
  return 0;
}
)c");
  auto &Bytes = Image.Segments.front().Data;
  auto Plain = [&] {
    const auto C = Source();
    auto At = C.find("/* neverd.entry:");
    ASSERT_NE(At, std::string::npos);
    EXPECT_EQ(llvm::StringRef(C).substr(At).count("if ("), 2u) << C.substr(At);
    EXPECT_EQ(C.find("return 0;", At), std::string::npos);
  };
  Bytes[0x1c] = 1; // cmp r3, #1
  Plain();
  Bytes[0x1c] = 0;
  Bytes[0x1a] = 2; // mov r2, r0
  Plain();
  Bytes[0x1a] = 3;
  Bytes[0x1e] = 1; // branch past the join
  Plain();
  Bytes[0x1e] = 0;
  Image.BytePatchRanges = {{0x101c, 2}};
  Plain();
  Image.BytePatchRanges.clear();
  F.Body[3].Cond = op(NdOp::INT_EQUAL, V, HighExpr::makeConst(0, 4), true);
  Plain();
}

TEST(HighValueForward, ACallbackTableUsesItsVerifiedEntry) {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.LoadsAtLinkAddress = true;
  Image.ARMMicrocontrollerProfile = true;
  Segment Text;
  Text.VA = 0x4000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(0x200);
  Text.Size = Text.FileSz = Text.Data.size();
  Section Code;
  Code.VA = Text.VA;
  Code.Flags = Text.Flags;
  Code.Size = Code.FileSz = Text.Size;
  writeLE<uint32_t>(&Text.Data[0x40], 7);
  writeLE<uint32_t>(&Text.Data[0x44], 0x4101);
  writeLE<uint32_t>(&Text.Data[0x60], 11);
  writeLE<uint32_t>(&Text.Data[0x64], 0x4121);
  Image.Segments.push_back(std::move(Text));
  Image.Sections.push_back(std::move(Code));
  auto Word = NdType::makeInt(4, false);
  auto K = [](unsigned N) { return HighExpr::makeConst(N, 4); };
  auto Var = [&](int Id) {
    auto V = local(Id, Word);
    V->Var.Size = 4;
    V->Var.TheArch = Arch::ARM;
    return V;
  };
  auto Table = Var(1), Key = Var(2), Target = Var(3);
  auto Addr = op(NdOp::INT_ADD, Table, K(4));
  Addr->Type = Word;
  Target->Var.RenameTag = 7;
  auto Alias = Var(4);
  Alias->Var.Kind = MedVar::Reg;
  Alias->Var.RenameTag = Target->Var.RenameTag;
  auto Fallback = assign(Alias, HighExpr::makeLoad(Addr, Word));
  auto Read = HighExpr::makeCall("read_mode", 0x4150, {});
  Read->Type = Word;
  auto Publish = store(K(0x8020), Table);
  HighStmt Invoke;
  Invoke.Kind = StmtKind::Call;
  Invoke.CallExpr = HighExpr::makeCall("indirect", InvalidVA, {Key});
  Invoke.CallExpr->IsIndirectCall = true;
  Invoke.CallExpr->IndirectTarget = Target;
  Invoke.CallExpr->CallSiteAddr = 0x4020;
  Invoke.CallExpr->Type = Word;
  auto Ready = store(K(0x8024), K(1)), Done = result(nullptr);
  auto Miss = when(op(NdOp::INT_NOTEQUAL, Key, K(11), true),
                   {Fallback, Publish, Invoke, Ready, Done});
  auto Select = when(op(NdOp::INT_NOTEQUAL, Key, K(7), true),
                     {Miss, assign(Target, K(0x4121)), assign(Table, K(0x4060)),
                      Publish, Invoke, Ready, Done});
  auto Choice = when(op(NdOp::INT_EQUAL, Table, K(0), true),
                     {assign(Key, Read), Select, assign(Target, K(0x4101)),
                      assign(Table, K(0x4040)), Publish, Invoke, Ready});
  auto F =
      function("choose", {assign(Table, HighExpr::makeLoad(K(0x8024), Word)),
                          Choice, Done});
  F.Params.clear();
  F.ReturnType = NdType::makeVoid();
  F.ReturnsNoValue = true;
  auto &First = F.Body[1].Body;
  auto &Second = First[1].Body;
  auto &Last = Second[0].Body;
  HighSourceMap Sources;
  va_t Site = 0x4010;
  for (auto *S : {&First[5], &Second[4], &Last[2]}) {
    S->Addr = Site;
    Sources.push_back(observeHighStatement(F.Entry, {Site, 1}, *S));
    Site += 4;
  }
  auto Source = [&](CSourceMap *Map = nullptr) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    CEmitterOptions Options;
    Options.TheArch = Arch::ARM;
    Options.Image = &Image;
    Options.SourceMap = Map;
    EXPECT_TRUE(HighCEmitter().emit({F}, Out, Options));
    return Text;
  };
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto C = Source(&Map);
  const auto At = C.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  EXPECT_EQ(llvm::StringRef(C).substr(At).count(" ? "), 2u) << C.substr(At);
  const auto Call = C.find("(*)(", At);
  ASSERT_NE(Call, std::string::npos) << C.substr(At);
  EXPECT_EQ(C.find("(*)(", Call + 1), std::string::npos);
  for (auto *S : {&First[5], &Second[4], &Last[2]}) {
    bool Mapped = false;
    for (const auto &Anchor : Map.Anchors)
      for (const auto &Occ : Anchor.Occurrences)
        Mapped |= Occ.Address == S->Addr && Anchor.Span.Begin <= Call &&
                  Anchor.Span.End > Call;
    EXPECT_TRUE(Mapped);
  }
  for (auto *S : {&First[5], &Second[4], &Last[2]}) {
    S->Kind = StmtKind::ExprStmt;
    S->Val = std::move(S->CallExpr);
  }
  EXPECT_NE(Source().find(" ? "), std::string::npos);
  EXPECT_EQ(C.find("if (", C.find("if (", At) + 1), std::string::npos);
  Image.Segments.front().Data[0x40] ^= 1;
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
  Image.Segments.front().Data[0x40] ^= 1;
  Image.Segments.front().Data[0x64] ^= 4;
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
  Image.Segments.front().Data[0x64] ^= 4;
  const auto Flags = Image.Segments.front().Flags;
  Image.Segments.front().Flags = Flags | SegmentFlags::Writable;
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
  Image.Segments.front().Flags = Flags;
  Image.LoadsAtLinkAddress = false;
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
  Image.LoadsAtLinkAddress = true;
  Fallback.Val->SourceObservedLoad = true;
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
  Fallback.Val->SourceObservedLoad = false;
  Second[5].StoreVal = K(7);
  EXPECT_EQ(Source().find(" ? "), std::string::npos);
}

TEST(HighValueForward, LoopCountIsReloadedOnlyOnTheEmptyExit) {
  auto Word = NdType::makeInt(4, false), Wide = NdType::makeInt(8, false);
  auto K = [](unsigned N) { return HighExpr::makeConst(N, 4); };
  auto Var = [&](int Id) {
    auto V = local(Id, Word);
    V->Var.Size = 4;
    return V;
  };
  auto Low = [&](ExprPtr Source) {
    auto E = op(NdOp::SUBBYTES, Source, K(0));
    E->Type = Word;
    return E;
  };
  auto Extend = [&](ExprPtr Source) {
    auto E = HighExpr::makeUnary(NdOp::INT_ZEXT, Source);
    E->Type = Wide;
    return E;
  };
  auto Load = [&] { return HighExpr::makeLoad(input(), Word); };
  auto Ne = [&](ExprPtr Value, uint32_t N = 0) {
    return op(NdOp::INT_NOTEQUAL, Value, K(N), true);
  };
  auto Step = HighExpr::makeCall("read_count", 0x1800, {input(), Var(3)});
  Step->Type = NdType::makeInt(8, true);
  auto Fail = HighExpr::makeCall("no_count", 0x1900, {});
  Fail->DoesNotReturn = true;
  Fail->Type = NdType::makeVoid();
  HighStmt Stop, Again, Bad;
  Stop.Kind = StmtKind::Break;
  Again.Kind = StmtKind::Continue;
  Bad.Kind = StmtKind::Call;
  Bad.CallExpr = Fail;
  auto Status = Var(1), Live = local(2, Wide), Saved = Var(3);
  auto Joined = local(4, Wide), Reload = local(5, Wide);
  auto Sum = op(NdOp::INT_ADD, Status, Load());
  Sum->Type = Word;
  auto More = when(op(NdOp::INT_LESSEQUAL, Low(Live), K(8), true), {Again});
  auto Record = store(op(NdOp::INT_ADD, input(), constant(8)), Joined);
  auto Finish = result(Joined);
  auto Success = when(Ne(Status, UINT32_MAX),
                      {assign(Live, Extend(Sum)), store(input(), Low(Live)),
                       assign(Saved, Low(Live)), More, assign(Joined, Live),
                       Record, Finish});
  auto Read = loop(constant(1), {assign(Status, Low(Step)),
                                 when(Ne(Status), {Success, Bad}), Stop});
  auto Empty = when(Ne(Low(Reload)), {assign(Joined, Reload), Record, Finish});
  auto F = function("read_words",
                    {assign(Saved, K(0)), Read, assign(Reload, Extend(Load())),
                     Empty,
                     when(op(NdOp::INT_NOTEQUAL, input(), constant(0), true),
                          {result(constant(0))}),
                     Bad});
  HighSourceMap Sources;
  auto &Filled = F.Body[1].Body[1].Body[0].Body;
  va_t Site = 0x1080;
  for (auto *S :
       {&Filled[5], &F.Body[3].Body[1], &Filled[6], &F.Body[3].Body[2]}) {
    S->Addr = Site;
    Sources.push_back(observeHighStatement(F.Entry, {Site, 1}, *S));
    Site += 4;
  }
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  for (va_t At = 0x1080; At < Site; At += 4) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At;
  }
  ASSERT_NE(C.find("count_source"), std::string::npos) << C;
  compileAndRun(C + R"(
static unsigned trips, step, on_empty;
int64_t read_count(uint64_t p, uint32_t last) {
  if (trips && last != *(uint32_t *)(uintptr_t)p) __builtin_trap();
  if (!trips++) return step;
  *(uint32_t *)(uintptr_t)p = on_empty;
  return 0;
}
int no_count(void) { __builtin_trap(); }
int main(void) {
  struct { uint32_t count, pad; uint64_t value; } s = {4, 0, 0};
  step = 5;
  if (read_words((uintptr_t)&s) != 9 || trips != 1 || s.value != 9) return 1;
  trips = 0; s.count = 4; step = 1; on_empty = 7;
  if (read_words((uintptr_t)&s) != 7 || trips != 2 || s.value != 7) return 2;
  trips = 0; step = 0; s.count = 0;
  if (read_words((uintptr_t)&s) || trips != 1 || s.value != 7) return 3;
  trips = 0; step = 0x80000000;
  return read_words((uintptr_t)&s) != 0x80000000 || trips != 1 || s.value != 0x80000000;
}
)");
  auto Reject = [&](auto Edit) {
    auto G = F;
    Edit(G.Body);
    EXPECT_EQ(emit({G}).find("count_source"), std::string::npos);
  };
  Reject([&](auto &Body) { Body[3].Body.back() = result(constant(1)); });
  Reject([&](auto &Body) {
    Body[1].Body[1].Body[0].Body[3].Cond = Ne(Low(Live));
  });
  Reject([&](auto &Body) { Body[1].Body[1].Body[0].Body[2].Val = K(1); });
  Reject([&](auto &Body) { Body.back() = result(constant(2)); });
  Reject([&](auto &Body) {
    Body[1].Body[1].Body[0].Body[1].ObservedStore = true;
  });
  Reject([&](auto &Body) {
    auto &Arm = Body[1].Body[1].Body[0].Body;
    Arm[5].StoreVal = Body[3].Body[1].StoreVal = Reload;
  });
  auto Named = F;
  Named.Params.front().Name = "count_source";
  EXPECT_EQ(emit({Named}).find("const uint32_t *count_source;"),
            std::string::npos);
  F.Body[2].Val->Operands.front()->SourceObservedLoad = true;
  EXPECT_EQ(emit({F}).find("count_source"), std::string::npos);
}

TEST(HighValueForward, GuardedRetryChecksEachWayOutAfterItsActions) {
  auto Read = [](ExprPtr P) {
    return HighExpr::makeLoad(P, NdType::makeInt(8, false));
  };
  auto Cookie = Read(constant(0x28));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  auto Action = [](const char *Name, va_t Target, ExprPtr Arg) {
    HighStmt S;
    S.Kind = StmtKind::ExprStmt;
    S.Val = HighExpr::makeCall(Name, Target, {Arg});
    S.Val->Type = NdType::makeVoid();
    return S;
  };
  auto Choose = [](ExprPtr C, std::vector<HighStmt> Yes,
                   std::vector<HighStmt> No) {
    auto S = when(C, std::move(Yes));
    S.Kind = StmtKind::IfElse;
    S.ElseBody = std::move(No);
    return S;
  };
  auto Equal = [](ExprPtr V, uint64_t N) {
    return op(NdOp::INT_EQUAL, V, constant(N), true);
  };
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  auto Protection =
      when(op(NdOp::INT_NOTEQUAL, local(6), Cookie, true), {Fail});
  auto Attempt = Action("try_next", 0x1000, constant(0));
  auto First = Action("log_value", 0x2900, constant(5));
  auto Last = Action("log_value", 0x2900, local(4));
  auto Value = HighExpr::makeCall("new_value", 0x2700, {input()});
  Value->Type = NdType::makeInt(8, true);
  auto Pick = Choose(Equal(input(), 1),
                     {assign(local(3), Value), assign(local(4), local(3))},
                     {assign(local(4), Read(input()))});
  auto Fork =
      Choose(Equal(local(4), 4), {when(Equal(input(), 1), {Attempt}), Last},
             {Last, Attempt});
  auto Guard = when(op(NdOp::INT_NOTEQUAL, input(), constant(0), true),
                    {First, Pick, Fork});
  auto F = function("try_next", {assign(local(6), Cookie), Guard, Protection,
                                 result(nullptr)});
  F.ReturnsNoValue = true;
  F.ReturnType = NdType::makeVoid();
  auto Print = [&](const HighFunc &Body) {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({Body}, OS, O));
    const auto At = C.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : C.substr(At);
  };
  const auto C = Print(F);
  SCOPED_TRACE(C);
  ASSERT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 3u);
  EXPECT_EQ(llvm::StringRef(C).count("return;"), 3u);
  EXPECT_EQ(llvm::StringRef(C).count(" ? "), 1u);
  compileAndRun(R"(
#include <stdint.h>
static unsigned events, reads, checks;
static uint64_t neverd_mem_load_fs_u64(uintptr_t off) {
  if (off != 0x28) __builtin_trap();
  ++reads;
  return 33;
}
static void neverd_check_stack_guard(int ok) {
  if (!ok) __builtin_trap();
  ++checks;
  events = 10 * events + 1;
}
static int64_t new_value(uint64_t x) {
  if (x != 1) __builtin_trap();
  events = 10 * events + 2;
  return 4;
}
static void log_value(uint64_t n) { events = 10 * events + n; }
)" + C + R"(
int main(void) {
  try_next(0);
  if (events != 1 || reads != 2 || checks != 1) return 1;
  events = 0;
  try_next(1);
  if (events != 52141 || reads != 6 || checks != 3) return 2;
  events = 0;
  uint64_t x = 7;
  try_next((uintptr_t)&x);
  return events != 5711 || reads != 10 || checks != 5;
}
)");
  F.Body[2].Body.front() = First;
  EXPECT_EQ(llvm::StringRef(Print(F)).count("return;"), 0u);
}

TEST(HighValueForward, StatusTestKeepsTheLowPartOfACall) {
  auto Call = HighExpr::makeCall("read_status", 0x2100, {input()});
  Call->Type = NdType::makeInt(8, true);
  auto Word = NdType::makeInt(4, false);
  auto Low = op(NdOp::SUBBYTES, Call, constant(0));
  Low->Type = Word;
  auto V = local(5, Word);
  V->Var.Size = 4;
  auto Match = op(NdOp::INT_EQUAL, V, HighExpr::makeConst(UINT32_MAX, 4), true);
  auto F = function("narrow_test",
                    {assign(V, Low), when(Match, {result(constant(1))}),
                     result(constant(0))});
  const auto C = emit({F});
  EXPECT_EQ(C.find("t5 ="), std::string::npos) << C;
  EXPECT_NE(C.find("read_status(arg0)", C.find("if (")), std::string::npos)
      << C;
  compileAndRun(C + R"(
static unsigned calls;
int64_t read_status(uint64_t x) { ++calls; return x; }
int main(void) {
  if (narrow_test(0x1ffffffffULL) != 1 || calls != 1) return 1;
  if (narrow_test(0xffffffff00000000ULL) != 0 || calls != 2) return 2;
  return narrow_test(0x7fffffff) || calls != 3;
}
)");
  auto UsedAgain = F;
  UsedAgain.Body.back() = result(V);
  EXPECT_NE(emit({UsedAgain}).find("t5 ="), std::string::npos);
  Low->Operands[1] = constant(4);
  EXPECT_NE(emit({F}).find("t5 ="), std::string::npos);
}

TEST(HighValueForward, PollingEitherFindsItsWordOrLeavesTheSentinel) {
  auto Read = [](ExprPtr P) {
    return HighExpr::makeLoad(P, NdType::makeInt(8, false));
  };
  auto Cookie = Read(constant(0x28));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  auto Choose = [](ExprPtr C, std::vector<HighStmt> Yes,
                   std::vector<HighStmt> No) {
    auto S = when(C, std::move(Yes));
    S.Kind = StmtKind::IfElse;
    S.ElseBody = std::move(No);
    return S;
  };
  auto Word = NdType::makeInt(4, false);
  auto V = [&](int Id) {
    auto Value = local(Id, Word);
    Value->Var.Size = 4;
    return Value;
  };
  auto K = [](unsigned N) { return HighExpr::makeConst(N, 4); };
  auto Ne = [](ExprPtr V, ExprPtr R) {
    return op(NdOp::INT_NOTEQUAL, V, R, true);
  };
  auto Next = HighExpr::makeCall("next_word", 0x2200, {input()});
  Next->Type = Word;
  HighStmt Fail, Finish, Stop, Again;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  Stop.Kind = StmtKind::Break;
  Again.Kind = StmtKind::Continue;
  Finish.Kind = StmtKind::ExprStmt;
  Finish.Val = HighExpr::makeCall("finish_words", 0x2300, {input()});
  Finish.Val->Type = NdType::makeVoid();
  auto Protection = when(Ne(local(7), Cookie), {Fail});
  auto Set = [&](unsigned N) { return assign(V(4), K(N)); };
  auto Missing = Set(43);
  auto Tail = Choose(Ne(V(4), K(43)), {Set(22)}, {Missing});
  auto Slot = op(NdOp::INT_ADD, local(2), local(6));
  auto Clear = store(Slot, K(0));
  auto Sample = HighExpr::makeLoad(Slot, Word);
  auto Compare =
      Choose(Ne(Sample, V(1)), {when(Ne(V(1), K(43)), {Again}), Finish, Clear},
             {Finish, Clear, Tail});
  auto Retry =
      loop(constant(1), {assign(V(1), Next), assign(local(2), Read(input())),
                         assign(V(4), V(1)), Compare, Stop});
  auto Ready =
      Choose(Ne(Read(op(NdOp::INT_ADD, input(), constant(8))), constant(0)),
             {Retry}, {Missing});
  auto Guard = Choose(
      Ne(input(), constant(0)),
      {assign(local(6), Read(op(NdOp::INT_ADD, input(), constant(16)))), Ready},
      {Missing});
  auto F = function("collect_word", {assign(local(7), Cookie), Guard,
                                     Protection, result(V(4))});
  HighSourceMap Sources;
  auto &Branch = F.Body[1].Body[1].Body[0].Body[3];
  va_t Site = 0x1080;
  for (auto *S : {&Branch.Body[1], &Branch.Body[2], &Branch.ElseBody[0],
                  &Branch.ElseBody[1], &F.Body[1].ElseBody[0],
                  &F.Body[1].Body[1].ElseBody[0]}) {
    S->Addr = Site;
    Sources.push_back(observeHighStatement(F.Entry, {Site, 1}, *S));
    Site += 4;
  }
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto Print = [&](const HighFunc &Body, CSourceMap *Locations = nullptr) {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.SourceMap = Locations;
    O.Format = BinaryFormat::ELF;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({Body}, OS, O));
    const auto At = C.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : C.substr(At);
  };
  const auto C = Print(F, &Map);
  for (va_t At = 0x1080; At < Site; At += 4) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At;
  }
  SCOPED_TRACE(C);
  ASSERT_EQ(llvm::StringRef(C).count("finish_words("), 1u);
  EXPECT_EQ(C.find("continue;"), std::string::npos);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 2u);
  compileAndRun(R"(
#include <stdint.h>
static unsigned checks, trips, finished, end;
static uint32_t item;
static uint64_t neverd_mem_load_fs_u64(uintptr_t off) { return off; }
static void neverd_check_stack_guard(int ok) {
  if (!ok) __builtin_trap();
  ++checks;
}
static uint32_t next_word(uint64_t p) {
  if (++trips > 2) __builtin_trap();
  if (trips == 2) *(uint64_t *)(uintptr_t)p = (uintptr_t)&item;
  return trips == 1 ? 9 : end;
}
static void finish_words(uint64_t p) {
  if (!p || !item) __builtin_trap();
  ++finished;
}
)" + C + R"(
int main(void) {
  uint32_t first = 7;
  uint64_t data[] = {(uintptr_t)&first,0,0};
  if (collect_word(0) != 43 || trips || checks != 1) return 1;
  if (collect_word((uintptr_t)data) != 43 || trips || checks != 2) return 2;
  data[1] = 1; item = end = 12;
  if (collect_word((uintptr_t)data) != 22 || finished != 1 || item || first != 7 || trips != 2 || checks != 3) return 3;
  trips = 0; item = 12; end = 43;
  if (collect_word((uintptr_t)data) != 43 || finished != 2 || item || trips != 2 || checks != 4) return 4;
  trips = 0; item = end = 43;
  return collect_word((uintptr_t)data) != 43 || finished != 3 || item || trips != 2 || checks != 5;
}
)");
  auto Reject = [&](auto Edit) {
    auto G = F;
    Edit(G.Body[1].Body[1].Body[0].Body[3]);
    EXPECT_EQ(llvm::StringRef(Print(G)).count("finish_words("), 2u);
  };
  Reject([&](auto &S) { S.Body[0].Cond = Ne(V(1), K(44)); });
  Reject([&](auto &S) { S.ElseBody[1].StoreVal = K(1); });
  Reject([&](auto &S) { S.ElseBody.back().ElseBody.back() = Set(0); });
  Reject([](auto &S) { S.Body[2].ObservedStore = true; });
  Reject([&](auto &S) {
    S.Body[1].Val = HighExpr::makeCall("finish_words", 0x2300, {constant(6)});
  });
  Reject([&](auto &S) { S.ElseBody[2].ElseBody.back().Dst = V(5); });
  auto Wide = F;
  auto &RetryTest = Wide.Body[1].Body[1].Body[0].Body[3];
  auto NotMinusOne = [&](int Slot) {
    return Ne(V(Slot), HighExpr::makeConst(UINT64_MAX, 4));
  };
  RetryTest.Body[0].Cond = NotMinusOne(1);
  RetryTest.ElseBody[2].Cond = NotMinusOne(4);
  RetryTest.ElseBody[2].ElseBody = {Set(UINT32_MAX)};
  Wide.Body[1].ElseBody = Wide.Body[1].Body[1].ElseBody = {Set(UINT32_MAX)};
  EXPECT_EQ(llvm::StringRef(Print(Wide)).count("finish_words("), 1u);
  // Both sites call a fixed signature. One site also has evidence that AL
  // does not carry a vector count. A positive count is not such proof.
  auto G = F;
  auto &Split = G.Body[1].Body[1].Body[0].Body[3];
  auto Close = [&](va_t At, int8_t Count) {
    auto E = HighExpr::makeCall("close", 0x3000, {K(3)});
    E->Type = Word;
    E->CallSiteAddr = At;
    E->VariadicVectorCount = Count;
    return E;
  };
  Split.Body[1].Val = Close(0x1090, MedOp::NoVectorCount);
  Split.ElseBody[0].Val = Close(0x10b0, -1);
  EXPECT_EQ(llvm::StringRef(Print(G)).count("close("), 1u);
  Split.ElseBody[0].Val = Close(0x10b0, 1);
  EXPECT_EQ(llvm::StringRef(Print(G)).count("close("), 2u);
}

TEST(HighValueForward, PublishedRecordLinksToItsOwnField) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.LoadsAtLinkAddress = true;
  constexpr va_t Slot = 0x6000;
  auto &Data = Image.Segments.emplace_back();
  Data.VA = Slot;
  Data.Size = Data.FileSz = 64;
  Data.Data.resize(64);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  auto Word = NdType::makeInt(8, true);
  auto Address = [&] {
    auto E = constant(Slot);
    E->ConstProvenance = ConstantAddressProvenance::DataAddress;
    return E;
  };
  auto Read = [&] { return HighExpr::makeLoad(Address(), Word); };
  auto Field = [&](unsigned Offset) {
    return op(NdOp::INT_ADD, Read(), constant(Offset));
  };
  auto Create =
      HighExpr::makeCall("new_owner", 0x2200, {constant(2), constant(16)});
  Create->Type = Word;
  auto F =
      function("reset_owner",
               {assign(local(3), Create), store(Address(), local(3)),
                store(Field(16), constant(0)), assign(local(4), Read()),
                store(Field(24), op(NdOp::INT_ADD, local(4), constant(16))),
                store(Read(), HighExpr::makeConst(0, 4)), result(nullptr)});
  F.Params.clear();
  F.ReturnsNoValue = true;
  F.ReturnType = NdType::makeVoid();
  auto Print = [&](const HighFunc &Body, CSourceMap *Map = nullptr) {
    std::string S;
    llvm::raw_string_ostream OS(S);
    CEmitterOptions O;
    O.Image = &Image;
    O.TheArch = Image.Arch;
    O.Format = Image.Format;
    O.SourceMap = Map;
    EXPECT_TRUE(HighCEmitter().emit({Body}, OS, O));
    return S;
  };
  HighSourceMap Sources;
  va_t AddressOfWrite = 0x1060;
  for (auto &S : F.Body) {
    if (S.Kind == StmtKind::Return)
      break;
    S.Addr = AddressOfWrite++;
    Sources.push_back(observeHighStatement(F.Entry, {S.Addr, 1}, S));
  }
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto C = Print(F, &Map);
  SCOPED_TRACE(C);
  ASSERT_NE(C.find("->field_18 = &"), std::string::npos);
  EXPECT_NE(C.find("->field_10 = 0;"), std::string::npos);
  EXPECT_NE(C.find("->field_0 = 0;"), std::string::npos);
  EXPECT_EQ(C.find("int64_t t3;"), std::string::npos);
  for (va_t At = 0x1060; At < AddressOfWrite; ++At) {
    bool Found = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Found |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Found) << At;
  }
  compileAndRun(C + R"(
#include <string.h>
static uint8_t data[34];
static int calls;
int64_t new_owner(uint64_t objects, uint64_t size){
 if(objects!=2 || size!=16 || ++calls!=1)__builtin_trap();
 return (uintptr_t)(data+1);
}
int main(void) {
 memset(data,0xA9,sizeof(data));
 reset_owner();
 void *link;
 memcpy(&link,data+25,sizeof(link));
 if(calls!=1 || link!=(void *)(data+17))return 1;
 for(int i=0;i<34;++i) {
   if(i>=25 && i<33) continue;
   if(data[i]!=((i>=1 && i<5)||(i>=17 && i<25)?0:0xA9))return 2;
 }
 return 0;
}
)");
  auto Reject = [&](const HighFunc &G) {
    EXPECT_EQ(Print(G).find("->field_18 = &"), std::string::npos);
  };
  auto Part = F;
  Part.Body[4].StoreVal = op(NdOp::INT_ADD, local(4), constant(17));
  Reject(Part);
  auto Overlap = F;
  Overlap.Body.insert(Overlap.Body.begin() + 3, store(Field(14), constant(0)));
  Reject(Overlap);
  auto Cross = F;
  Cross.Body[3].Val = HighExpr::makeLoad(constant(Slot + 8), Word);
  Reject(Cross);
  auto Ordered = F;
  Ordered.Body[4].ObservedStore = true;
  Reject(Ordered);
  auto Escape = F;
  Escape.Body.insert(Escape.Body.end() - 1, store(Field(8), local(3)));
  Reject(Escape);
  auto Observed = F;
  Observed.Body[3].Val = Read();
  Observed.Body[3].Val->SourceObservedLoad = true;
  Reject(Observed);
  auto Changed = F;
  Changed.Body[2].StoreVal = constant(1);
  Reject(Changed);
  auto Short = F;
  Short.Body[0].Val =
      HighExpr::makeCall("new_owner", 0x2200, {constant(1), constant(28)});
  Short.Body[0].Val->Type = Word;
  Reject(Short);
  auto Relocated = F;
  Relocated.Body[4].StoreVal = op(NdOp::INT_ADD, local(4), constant(16));
  Relocated.Body[4].StoreVal->Operands.back()->ConstProvenance =
      ConstantAddressProvenance::DataAddress;
  Reject(Relocated);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable |
               SegmentFlags::Executable;
  Reject(F);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.front() = 1;
  Reject(F);
}

TEST(HighValueForward, CheckedScanKeepsEveryRejectionAndItsDirection) {
  auto Word = NdType::makeInt(8, true);
  auto Choose = [](ExprPtr C, std::vector<HighStmt> Yes,
                   std::vector<HighStmt> No) {
    auto S = when(C, std::move(Yes));
    S.Kind = StmtKind::IfElse;
    S.ElseBody = std::move(No);
    return S;
  };
  auto Call = [&](const char *Name, va_t VA, ExprPtr V) {
    auto E = HighExpr::makeCall(Name, VA, {V});
    E->Type = Word;
    return op(NdOp::INT_NOTEQUAL, E, constant(0), true);
  };
  auto Cookie = HighExpr::makeLoad(constant(0x28), NdType::makeInt(8, false));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  HighStmt Fail, Stop, Again, Cleanup;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  Stop.Kind = StmtKind::Break;
  Again.Kind = StmtKind::Continue;
  Cleanup.Kind = StmtKind::ExprStmt;
  Cleanup.Val = HighExpr::makeCall("scan_end", 0x2800, {local(4)});
  Cleanup.Val->Type = NdType::makeVoid();
  auto Protection =
      when(op(NdOp::INT_NOTEQUAL, local(6), Cookie, true), {Fail});
  auto Reject = assign(local(3), constant(43));
  Reject.IsPhiCopy = true;
  auto Retry =
      loop(constant(1), {when(Call("scan_hit", 0x2600, local(5)), {Stop}),
                         when(Call("scan_more", 0x2700, local(8)), {Again}),
                         Cleanup, Reject, Stop});
  auto Positive =
      op(NdOp::INT_SLESS, constant(0), typedParameter(1, Word), true);
  auto Bit = HighExpr::makeUnary(NdOp::INT_ZEXT, Positive);
  Bit->Type = Word;
  auto Step =
      op(NdOp::INT_SUB, op(NdOp::INT_ADD, local(7), local(7)), constant(1));
  auto Move = Choose(Call("scan_reject", 0x2500, local(5)), {Reject},
                     {assign(local(7), Bit), assign(local(8), Step), Retry});
  auto Read = HighExpr::makeLoad(op(NdOp::INT_ADD, input(), constant(8)), Word);
  auto Start = Choose(Call("scan_start", 0x2300, local(3)),
                      {assign(local(5), Read), Move}, {Reject});
  auto Init =
      Choose(Call("scan_fail", 0x2200, input()), {Reject},
             {assign(local(4), HighExpr::makeLoad(input(), Word)), Start});
  auto F = function("checked_scan",
                    {assign(local(6), Cookie), assign(local(3), constant(11)),
                     Init, Protection, result(local(3))});
  F.Params.push_back({"arg1", Word});
  auto Print = [&](const HighFunc &Body, CSourceMap *Map = nullptr) {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    O.SourceMap = Map;
    std::string S;
    llvm::raw_string_ostream OS(S);
    EXPECT_TRUE(HighCEmitter().emit({Body}, OS, O));
    const auto At = S.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : S.substr(At);
  };
  auto &Guard = F.Body[2].ElseBody.back();
  auto &Third = Guard.Body.back();
  auto &Bottom = Third.ElseBody.back();
  // An actual write on one rejection and edge copies on the others.
  Third.Body.front().IsPhiCopy = false;
  HighSourceMap Sources;
  va_t Address = 0x1040;
  for (auto *S :
       {&Guard, &Guard.Body.front(), &Third, &Third.Body.front(),
        &Third.ElseBody[1], &Bottom, &Bottom.Body.front().Body.front(),
        &Bottom.Body.back(), &F.Body[3], &F.Body.back()}) {
    S->Addr = Address++;
    Sources.push_back(observeHighStatement(F.Entry, {S->Addr, 1}, *S));
  }
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = Print(F, &Map);
  for (va_t At = 0x1040; At < Address; ++At) {
    bool Found = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Found |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Found) << At;
  }
  SCOPED_TRACE(C);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 4u);
  EXPECT_NE(C.find(" || ("), std::string::npos);
  EXPECT_LT(C.find(" ? 1 : -1"), C.find("scan_fail("));
  compileAndRun(R"(
#include <stdint.h>
static unsigned state, tries, checks, ended, hits;
static int64_t expected;
static uint64_t neverd_mem_load_fs_u64(uintptr_t off) {return off;}
static void neverd_check_stack_guard(int ok){if(!ok)__builtin_trap(); ++checks;}
static int64_t scan_fail(uint64_t p){return !p;}
static int64_t scan_start(int64_t n){if(n!=11)__builtin_trap();return state!=1;}
static int64_t scan_reject(int64_t n){if(n!=99||state==1)__builtin_trap();return state==2;}
static int64_t scan_hit(int64_t n){if(n!=99||state<3)__builtin_trap();return ++hits==2 && state==3;}
static int64_t scan_more(int64_t step){
 if(step!=expected || ++tries>2)__builtin_trap();
 return tries<2;
}
static void scan_end(int64_t n){if(n!=52)__builtin_trap();++ended;}
)" + C + R"(
int main(void){
 int64_t words[]={52,99};
 for(state=0;state<7;++state){
   checks=ended=hits=tries=0;
   int64_t direction = state == 6 ? 0 : (state&1 ? 1 : -1);
   expected = direction > 0 ? 1 : -1;
   uint64_t result=checked_scan(state?(uintptr_t)words:0,direction);
   if(checks!=1 || result!=(state==3?11:43))return 1;
   if(ended!=(state>=4) || tries!=(state<3?0:state==3?1:2))return 2;
 }
 return 0;
}
)");
  auto Other = F;
  Other.Body[2].ElseBody.back().ElseBody.front().Val = constant(44);
  EXPECT_EQ(llvm::StringRef(Print(Other)).count("neverd_check_stack_guard("),
            1u);
  auto Aliased = F;
  Aliased.Body[2].ElseBody.front().Dst = local(8);
  EXPECT_EQ(Print(Aliased).find(" ? 1 : -1"), std::string::npos);
  auto Early = F;
  Early.Body[2].Cond = Call("scan_fail", 0x2200, local(8));
  EXPECT_EQ(Print(Early).find(" ? 1 : -1"), std::string::npos);
  auto Altered = F;
  Altered.Body[2].ElseBody.back().Body.back().ElseBody[1].Val =
      op(NdOp::INT_SUB, op(NdOp::INT_ADD, local(7), local(7)), constant(2));
  EXPECT_EQ(Print(Altered).find(" ? 1 : -1"), std::string::npos);
  Read->SourceObservedLoad = true;
  EXPECT_EQ(Print(F).find(" ? 1 : -1"), std::string::npos);
}

TEST(HighValueForward, AReplacementForOneKeyKeepsTheOtherKeys) {
  auto Word = NdType::makeInt(8, true);
  auto Read = [&](unsigned Offset) {
    return HighExpr::makeLoad(op(NdOp::INT_ADD, input(), constant(Offset)),
                              Word);
  };
  auto Is = op(NdOp::INT_EQUAL, local(2), constant(13), true);
  auto Bit = HighExpr::makeUnary(NdOp::INT_ZEXT, Is);
  Bit->Type = Word;
  auto Scale = op(NdOp::INT_MULT, Bit, constant(4));
  auto Replace = op(NdOp::INT_ADD, Scale, constant(3));
  auto Choice = when(op(NdOp::INT_NOTEQUAL, local(1), constant(9), true),
                     {assign(local(3), local(1))});
  Choice.Kind = StmtKind::IfElse;
  Choice.ElseBody = {assign(local(3), Replace)};
  auto F = function("translate",
                    {assign(local(1), Read(0)), assign(local(2), Read(8)),
                     Choice, result(op(NdOp::INT_ADD, local(3), constant(1)))});
  const auto C = emit({F});
  SCOPED_TRACE(C);
  EXPECT_EQ(llvm::StringRef(C).count("if ("), 2u);
  EXPECT_EQ(C.find(" * 4"), std::string::npos);
  compileAndRun(C + R"(
int main(void) {
  uint64_t pair[2];
  for (unsigned k=0;k<20;k++)
    for (unsigned n=0;n<20;n++) {
      pair[0]=k;
      pair[1]=n;
      if (translate((uintptr_t)pair)!=1+(k!=9?k:n==13?7:3)) return 1;
    }
  return 0;
}
)");
  Scale->Operands[1]->AddressOwnerVA = 0x2030;
  EXPECT_EQ(llvm::StringRef(emit({F})).count("if ("), 1u);
  Scale->Operands[1]->AddressOwnerVA = InvalidVA;
  F.Body[2].Body.front().Val = local(2);
  EXPECT_EQ(llvm::StringRef(emit({F})).count("if ("), 1u);
  F.Body[2].Body.front().Val = local(1);
  Is->Operands[0] = local(3);
  F.Body.insert(F.Body.begin(), assign(local(3), constant(0)));
  EXPECT_EQ(llvm::StringRef(emit({F})).count("if ("), 1u);
}

TEST(HighValueForward, AGuardedScalarReadFeedsTheCallOnlyOnce) {
  auto Word = NdType::makeInt(8, true);
  auto Read = HighExpr::makeLoad(input(), Word);
  auto Call = HighExpr::makeCall("consume_word", 0x2100, {local(2)});
  Call->Type = Word;
  auto Use = when(op(NdOp::INT_NOTEQUAL, local(2), constant(0), true),
                  {assign(local(1), Call)});
  auto Guard = when(op(NdOp::INT_NOTEQUAL, input(), constant(0), true),
                    {assign(local(2), Read), Use});
  auto F = function("guarded_word",
                    {assign(local(1), constant(0)), Guard, result(local(1))});
  const auto C = emit({F});
  SCOPED_TRACE(C);
  EXPECT_NE(C.find(" && ("), std::string::npos);
  const auto At = C.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  compileAndRun(std::string(R"(
#include <stdint.h>
static int calls;
static int64_t consume_word(int64_t word) { ++calls; return word+1; }
)") + C.substr(At) +
                R"(
int main(void) {
  int64_t word=0;
  if (guarded_word(0) || guarded_word((uintptr_t)&word) || calls) return 1;
  word=11;
  return guarded_word((uintptr_t)&word)!=12 || calls!=1;
}
)");
  Read->MemoryOrdering = NdMemoryOrdering::Acquire;
  EXPECT_EQ(emit({F}).find(" && ("), std::string::npos);
  Read->MemoryOrdering = NdMemoryOrdering::None;
  F.Body[1].Body[1].Cond->Operands[0] = input();
  EXPECT_EQ(emit({F}).find(" && ("), std::string::npos);
}

TEST(HighValueForward, ProtectedVoidLadderChecksEveryExit) {
  auto Word = NdType::makeInt(8, true);
  auto Read = [&] {
    auto Value = HighExpr::makeLoad(constant(0x28), Word);
    Value->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    return Value;
  };
  auto Mark = [](unsigned Value) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr =
        HighExpr::makeCall("mark", 0x2200, {frameSlot(32), constant(Value)});
    S.CallExpr->Type = NdType::makeVoid();
    return S;
  };
  auto Case = [&](unsigned N, HighStmt Next) {
    auto S = when(op(NdOp::INT_EQUAL, input(), constant(N), true), {Mark(N)});
    S.Kind = StmtKind::IfElse;
    S.ElseBody = {std::move(Next)};
    return S;
  };
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  auto Slot = HighExpr::makeLoad(frameSlot(16), Word);
  auto Guard = when(op(NdOp::INT_NOTEQUAL, Slot, Read(), true), {Fail});
  auto F = function("protect", {store(frameSlot(16), Read()),
                                Case(1, Case(2, when(input(), {Mark(3)}))),
                                Guard, result(nullptr)});
  F.Body[1].ElseBody.insert(F.Body[1].ElseBody.begin(), Mark(4));
  F.Body[1].Body.push_back(store(frameSlot(16), constant(0)));
  F.FrameSize = 48;
  F.ReturnType = NdType::makeVoid();
  HighSourceMap Sources;
  va_t Site = 0x1020;
  for (auto *S : {&F.Body[1], &F.Body[2], &F.Body[2].Body[0], &F.Body[3]}) {
    S->Addr = Site;
    Sources.push_back(observeHighStatement(F.Entry, {Site, 1}, *S));
    Site += 4;
  }
  auto Print = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions O;
    O.SourceMap = Map;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, O));
    return C;
  };
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = Print(&Map);
  SCOPED_TRACE(C);
  EXPECT_NE(C.find("__attribute__((cleanup("), std::string::npos);
  EXPECT_EQ(llvm::StringRef(C).count("return;"), 2u);
  EXPECT_EQ(C.find("} else {"), std::string::npos);
  const auto Helper = C.find("static inline void neverd_verify_saved_guard");
  ASSERT_NE(Helper, std::string::npos);
  compileAndRun(R"(
#include <stdint.h>
static unsigned trace, checked, bad;
static int64_t cookie;
static int64_t neverd_mem_load_fs_i64(uintptr_t offset) {
  if (offset != 40) __builtin_trap();
  trace = 10 * trace + 5;
  return cookie;
}
static void mark(uintptr_t address, uint64_t digit) {
  trace = 10 * trace + digit;
  if (digit == 3) ++cookie;
}
static void neverd_check_stack_guard(int intact) {
  ++checked;
  bad = !intact;
}
)" + C.substr(Helper) +
                R"(
int main(void) {
  const unsigned expected[] = {545, 515, 5425, 5435};
  for (unsigned i=0; i<4; ++i) {
    cookie = 17;
    trace = 0;
    protect(i);
    if (trace != expected[i] || checked != i+1 || bad != (i == 1 || i == 3))
      return 1;
  }
  return 0;
}
)");
  for (const auto *S :
       {&F.Body[1], &F.Body[2], &F.Body[2].Body[0], &F.Body[3]}) {
    bool Mapped = false;
    for (const auto &Anchor : Map.Anchors)
      for (const auto &Occ : Anchor.Occurrences)
        Mapped |= Occ.Address == S->Addr;
    EXPECT_TRUE(Mapped) << S->Addr;
  }
  auto Explicit = [&] {
    EXPECT_EQ(Print().find("__attribute__((cleanup("), std::string::npos);
  };
  auto &Thread = Guard.Cond->Operands[1];
  Thread->Operands[0] = constant(0x30);
  Explicit();
  Thread->Operands[0] = constant(0x28);
  Slot->MemoryOrdering = NdMemoryOrdering::Acquire;
  Explicit();
  Slot->MemoryOrdering = NdMemoryOrdering::None;
  F.Body[1].Body.push_back(result(nullptr));
  Explicit();
  F.Body[1].Body.pop_back();
  F.Body[1].ElseBody.erase(F.Body[1].ElseBody.begin());
  Explicit();
}

TEST(HighValueForward, MembershipMaskKeepsTheNegatedWordWidth) {
  auto Unary = [](NdOp Op, ExprPtr X, unsigned Size) {
    auto V = HighExpr::makeUnary(Op, X);
    V->Type = NdType::makeInt(Size, false);
    return V;
  };
  auto Extend = [&](ExprPtr X) { return Unary(NdOp::INT_ZEXT, X, 8); };
  auto Member = [&](unsigned N) {
    return Extend(op(NdOp::INT_EQUAL, local(1), constant(N), true));
  };
  auto Retain = op(NdOp::INT_AND, local(1), constant(~UINT64_C(255)));
  auto Left = op(NdOp::INT_OR, Retain, Member(7));
  auto Any = op(NdOp::INT_OR, Left, Member(31));
  auto Byte = op(NdOp::SUBBYTES, Any, constant(0), true);
  auto Input = Unary(NdOp::INT_ZEXT, Byte, 4);
  auto Mask = Extend(Unary(NdOp::INT_NEG2, Input, 4));
  auto Check = when(
      input(), {assign(local(1), op(NdOp::INT_AND, input(), constant(255))),
                assign(local(4), Mask)});
  Check.Kind = StmtKind::IfElse;
  Check.ElseBody = {assign(local(4), constant(15))};
  auto Cookie = HighExpr::makeLoad(constant(0x28), NdType::makeInt(8, false));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  auto Guard = when(op(NdOp::INT_NOTEQUAL, input(), Cookie, true), {Fail});
  auto F = function("masked_code", {Check, Guard, result(local(4))});
  auto Print = [&] {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, O));
    const auto At = C.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : C.substr(At);
  };
  const auto C = Print();
  SCOPED_TRACE(C);
  EXPECT_NE(C.find(" || "), std::string::npos);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 2u);
  compileAndRun(R"(
#include <stdint.h>
static uint64_t saved;
static unsigned checks;
static uint64_t neverd_mem_load_fs_u64(uintptr_t offset) { return saved; }
static void neverd_check_stack_guard(int intact) {
  if (!intact) __builtin_trap();
  ++checks;
}
)" + C + R"(
int main(void) {
  for (saved = 0; saved < 512; ++saved) {
    unsigned code = saved & 255;
    uint64_t want = !saved ? 15 : code == 7 || code == 31 ? UINT32_MAX : 0;
    if (masked_code(saved) != want || checks != saved + 1) return 1;
  }
  return 0;
}
)");
  Retain->Operands[1] = constant(~UINT64_C(254));
  EXPECT_EQ(Print().find(" || "), std::string::npos);
  Retain->Operands[1] = constant(~UINT64_C(255));
  Retain->Operands[0] = HighExpr::makeLoad(input(), NdType::makeInt(8, false));
  EXPECT_EQ(Print().find(" || "), std::string::npos);
}

TEST(HighValueForward, NativeThreadReadsNeedTheMatchingTargetAndExit) {
  auto Read = [] {
    auto Cookie = HighExpr::makeLoad(constant(0x28), NdType::makeInt(8, false));
    Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    return Cookie;
  };
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  auto Guard = when(op(NdOp::INT_NOTEQUAL, local(1), Read(), true), {Fail});
  auto F = function("guarded_exit",
                    {assign(local(1), Read()), Guard, result(input())});
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.ELFMetadata.emplace();
  Image.ELFMetadata->Interpreter = "/lib64/ld-linux-x86-64.so.2";
  CEmitterOptions O;
  O.Image = &Image;
  O.Format = Image.Format;
  O.TheArch = Image.Arch;
  O.UseUnalignedPointers = true;
  O.ScalarPointers = CEmitterOptions::ScalarPointerSpelling::StandardTypes;
  auto Print = [&] {
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, O));
    const auto At = C.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : C.substr(At);
  };
  constexpr auto Native = "const volatile __seg_fs ";
  auto C = Print();
  EXPECT_EQ(llvm::StringRef(C).count(Native), 2u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 1u);
  O.UseUnalignedPointers = false;
  EXPECT_EQ(Print().find(Native), std::string::npos);
  O.UseUnalignedPointers = true;
  Image.ELFMetadata->Interpreter = "/lib/ld-musl-x86_64.so.1";
  EXPECT_EQ(Print().find(Native), std::string::npos);
  Image.ELFMetadata->Interpreter = "/lib64/ld-linux-x86-64.so.2";
  F.Body.insert(F.Body.begin() + 1, when(input(), {result(input())}));
  EXPECT_EQ(Print().find(Native), std::string::npos);
}

TEST(HighValueForward, ASharedFailureRetainsTheOriginalStatus) {
  auto Probe = HighExpr::makeCall("probe_item", 0x2030, {input()});
  Probe->Type = NdType::makeInt(8, true);
  auto Report = [](va_t At, int Id) {
    auto E =
        HighExpr::makeCall("report_failure", 0x2010, {constant(3), input()});
    E->Type = NdType::makeInt(8, true);
    auto S = assign(local(Id), E);
    S.Addr = At;
    return S;
  };
  auto Data = HighExpr::makeLoad(input(), NdType::makeInt(8, true));
  auto Found =
      when(op(NdOp::INT_NOTEQUAL, local(2), constant(0), true),
           {assign(local(1), op(NdOp::INT_ADD, local(2), constant(1)))});
  Found.Kind = StmtKind::IfElse;
  Found.ElseBody = {Report(0x1040, 3), assign(local(1), constant(-2))};
  auto Success = when(op(NdOp::INT_SLESSEQUAL, constant(0), local(1), true),
                      {assign(local(2), Data), Found});
  Success.Kind = StmtKind::IfElse;
  Success.ElseBody = {Report(0x1050, 4)};
  auto Cookie = HighExpr::makeLoad(constant(0x28), NdType::makeInt(8, false));
  Cookie->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.CallExpr = HighExpr::makeCall("__stack_chk_fail", 0x2400, {});
  auto Guard = when(op(NdOp::INT_NOTEQUAL, input(), Cookie, true), {Fail});
  auto F = function(
      "find_item", {assign(local(1), Probe), Success, Guard, result(local(1))});
  auto &Fork = F.Body[1];
  Fork.Addr = 0x1004;
  Fork.Body[0].Addr = 0x1008;
  Fork.Body[1].Addr = 0x100c;
  Fork.Body[1].Body[0].Addr = 0x1010;
  F.Body[2].Addr = 0x1018;
  F.Body[3].Addr = 0x1020;
  HighSourceMap Sources;
  for (auto *S :
       {&Fork, &Fork.Body[0], &Fork.Body[1], &Fork.Body[1].ElseBody[0],
        &Fork.ElseBody[0], &F.Body[2], &F.Body[3]})
    Sources.push_back(observeHighStatement(F.Entry, {S->Addr, 1}, *S));
  CSourceMap Positions;
  Positions.HighSources = &Sources;
  auto Print = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions O;
    O.TheArch = Arch::X64;
    O.Format = BinaryFormat::ELF;
    O.SourceMap = Map;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, O));
    const auto At = C.find("/* neverd.entry:");
    EXPECT_NE(At, std::string::npos);
    return At == std::string::npos ? std::string() : C.substr(At);
  };
  const auto C = Print(&Positions);
  SCOPED_TRACE(C);
  EXPECT_NE(C.find(" && "), std::string::npos);
  EXPECT_NE(C.find("__builtin_expect("), std::string::npos);
  EXPECT_EQ(llvm::StringRef(C).count("report_failure("), 1u);
  EXPECT_EQ(llvm::StringRef(C).count("neverd_check_stack_guard("), 2u);
  EXPECT_LT(C.find("report_failure("), C.rfind("if ("));
  for (const auto &Observation :
       {0x1004u, 0x1008u, 0x100cu, 0x1040u, 0x1050u, 0x1018u, 0x1020u}) {
    bool Seen = false;
    for (const auto &A : Positions.Anchors)
      for (const auto &O : A.Occurrences)
        Seen |= O.Address == Observation;
    EXPECT_TRUE(Seen) << Observation;
  }
  compileAndRun(R"(
#include <stdint.h>
static uint64_t saved;
static unsigned checks, reports, probes;
static int64_t probe_item(uint64_t address) {
  saved = address;
  ++probes;
  return address ? 3 : -5;
}
static void report_failure(uint64_t reason, uint64_t address) {
  if (reason != 3 || address != saved || probes != checks + 1) __builtin_trap();
  ++reports;
}
static uint64_t neverd_mem_load_fs_u64(uintptr_t offset) { return saved; }
static void neverd_check_stack_guard(int intact) {
  if (!intact || probes != ++checks) __builtin_trap();
}
)" + C + R"(
int main(void) {
  uint64_t item = 0;
  if (find_item(0) != (uint64_t)-5 || reports != 1) return 1;
  if (find_item((uintptr_t)&item) != (uint64_t)-2 || reports != 2) return 2;
  item = 17;
  return find_item((uintptr_t)&item) != 18 || reports != 2 || checks != 3;
}
)");
  auto Separate = [&] {
    EXPECT_EQ(llvm::StringRef(Print()).count("report_failure("), 2u);
  };
  Data->SourceObservedLoad = true;
  Separate();
  Data->SourceObservedLoad = false;
  Fork.Body[1].Body.front().Addr = 0x1080;
  Separate();
  Fork.Body[1].Body.front().Addr = 0x1010;
  Fork.Body[1].ElseBody[0].Val->DoesNotReturn = true;
  Separate();
  Fork.Body[1].ElseBody[0].Val->DoesNotReturn = false;
  F.Body[3].Addr = 0x1060;
  EXPECT_EQ(Print().find("__builtin_expect("), std::string::npos);
  F.Body[3].Addr = 0x1020;
  F.Body[1].ElseBody[0].Val->Operands[0] = constant(4);
  EXPECT_EQ(llvm::StringRef(Print()).count("report_failure("), 2u);
}

TEST(HighValueForward, AFinalRetryReturnsItsChosenWord) {
  auto Call = [](const char *Name, va_t At) {
    auto E = HighExpr::makeCall(Name, At, {input()});
    E->Type = NdType::makeInt(8, true);
    return E;
  };
  auto Nonzero = [](ExprPtr E) {
    return op(NdOp::INT_NOTEQUAL, E, constant(0), true);
  };
  auto Set = [](unsigned Value) { return assign(local(3), constant(Value)); };
  HighStmt Stop, Again;
  Stop.Kind = StmtKind::Break;
  Again.Kind = StmtKind::Continue;
  auto Inner = when(Nonzero(local(2)), {Set(1)});
  Inner.Kind = StmtKind::IfElse;
  Inner.ElseBody = {Set(0)};
  Inner.Addr = 0x1040;
  auto Test = when(Nonzero(local(1)),
                   {assign(local(2), Call("allow_word", 0x2200)), Inner});
  Test.Kind = StmtKind::IfElse;
  Test.ElseBody = {Set(0)};
  Test.Addr = 0x1030;
  auto Select =
      when(Nonzero(input()), {when(Nonzero(Call("retry", 0x2100)), {Again}),
                              assign(local(1), Call("present", 0x2300)), Test});
  Select.Kind = StmtKind::IfElse;
  Select.ElseBody = {Set(5)};
  Select.Addr = 0x1010;
  auto Exit = result(local(3));
  Exit.Addr = 0x1050;
  auto F = function("select_word", {loop(constant(1), {Select, Stop}), Exit});
  EXPECT_EQ(emit({F}).find("break;"), std::string::npos);
  F.Body.front().Cond.reset();
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {Select.Addr, 1}, Select),
      observeHighStatement(F.Entry, {Test.Addr, 1}, Test),
      observeHighStatement(F.Entry, {Inner.Addr, 1}, Inner),
      observeHighStatement(F.Entry, {Exit.Addr, 1}, Exit)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_EQ(C.find("break;"), std::string::npos) << C;
  EXPECT_EQ(declarationOf(C, "t3"), "") << C;
  EXPECT_NE(C.find(" && "), std::string::npos) << C;
  EXPECT_NE(C.find("continue;"), std::string::npos) << C;
  for (va_t At : {Select.Addr, Test.Addr, Inner.Addr, Exit.Addr}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At;
  }
  compileAndRun(C + R"(
static unsigned trips, probes, answers;
int64_t retry(uint64_t n) { return ++trips < n; }
int64_t present(uint64_t n) { ++probes; return n != 1; }
int64_t allow_word(uint64_t n) { ++answers; return n == 3 ? -2 : 0; }
int main(void) {
  if (select_word(0) != 5 || trips || probes || answers) return 1;
  if (select_word(1) || trips != 1 || probes != 1 || answers) return 2;
  trips = 0;
  if (select_word(2) || trips != 2 || probes != 2 || answers != 1) return 3;
  trips = 0;
  return select_word(3) != 1 || trips != 3 || probes != 3 || answers != 2;
}
)");
  auto Reject = [&](auto Edit) {
    auto G = F;
    Edit(G.Body.front());
    EXPECT_NE(emit({G}).find("break;"), std::string::npos);
  };
  Reject([&](HighStmt &L) { L.Cond = input(); });
  Reject([&](HighStmt &L) { L.Body.front().ElseBody.front() = Stop; });
  Reject([&](HighStmt &L) {
    L.Body.insert(L.Body.begin(), when(Nonzero(input()), {Stop}));
  });
  auto &Arm = F.Body.front().Body.front().Body.back().Body;
  Arm.insert(Arm.begin(), assign(local(5), Call("another", 0x2400)));
  EXPECT_EQ(emit({F}).find(" && "), std::string::npos);
}

TEST(HighValueForward, AFailedGuardAndAnEmptyRangeKeepTheResultZero) {
  auto Poll = HighExpr::makeCall("poll_status", 0x2000, {});
  Poll->Type = NdType::makeInt(8, true);
  auto Capture = assign(local(7), Poll);
  Capture.Addr = 0x1000;
  auto Nonzero = [](ExprPtr V) {
    return op(NdOp::INT_NOTEQUAL, V, constant(0), true);
  };
  auto Copy = [](va_t At, unsigned N) {
    auto S = assign(local(7), constant(N));
    S.Addr = At;
    return S;
  };
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x100c;
  auto Within = when(op(NdOp::INT_LESSEQUAL, input(), constant(12), true),
                     {Anchor, Copy(0x1010, 1)});
  Within.Addr = 0x100a;
  auto Present = when(Nonzero(input()), {Within});
  Present.Kind = StmtKind::IfElse;
  Present.Addr = 0x1008;
  Present.ElseBody = {Copy(0x1014, 0)};
  auto Check = when(Nonzero(local(7)), {Copy(0x1018, 0)});
  Check.Kind = StmtKind::IfElse;
  Check.Addr = 0x1004;
  Check.ElseBody = {Present};
  auto F = function("ready", {Capture, Check, result(local(7))});
  HighSourceMap Sources;
  for (const auto *S :
       {&Capture, &Check, &Present, &Within, &Within.Body.back(),
        &Present.ElseBody.front(), &Check.Body.front()})
    Sources.push_back(observeHighStatement(F.Entry, {S->Addr, 1}, *S));
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_NE(C.find(" == 0 && "), std::string::npos) << C;
  EXPECT_EQ(C.find("else"), std::string::npos) << C;
  for (va_t At : {0x1000, 0x1004, 0x1008, 0x100a, 0x1010, 0x1014, 0x1018}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == At && A.Span.Begin < A.Span.End;
    EXPECT_TRUE(Mapped) << At;
  }
  compileAndRun(C + R"(
static unsigned calls;
static int64_t status;
int64_t poll_status(void) { ++calls; return status; }
int main(void) {
  if (ready(0) || !ready(1) || !ready(12) || ready(13)) return 1;
  status = -1;
  if (ready(1) || ready(UINT64_MAX)) return 2;
  return calls != 6;
}
)");
  auto Reject = [&](auto Edit) {
    auto G = F;
    Edit(G.Body);
    auto C = emit({G});
    EXPECT_EQ(C.find(" == 0 && "), std::string::npos) << C;
  };
  Reject([](auto &B) { B[1].Body[0].Val = constant(2); });
  Reject([](auto &B) { B[1].ElseBody[0].ElseBody[0].Dst = local(6); });
  Reject([](auto &B) {
    B[1].ElseBody[0].Body[0].Body[0] = assign(local(6), input());
  });
  Reject([](auto &B) { B[0].KeepsName = true; });
  Reject([](auto &B) {
    B[1].ElseBody[0].Body[0].ElseBody = {assign(local(7), constant(2))};
    B[1].ElseBody[0].Body[0].Kind = StmtKind::IfElse;
  });
  F.Body[1].Body[0].IsPhiCopy = true;
  F.Body[1].ElseBody[0].ElseBody[0].IsPhiCopy = true;
  F.Body[1].ElseBody[0].Body[0].Body.back().IsPhiCopy = true;
  EXPECT_NE(emit({F}).find(" == 0 && "), std::string::npos);
}

TEST(HighValueForward, AGuardedRetryCallsOnlyForPresentCells) {
  const auto Word = NdType::makeInt(8, false);
  auto Cursor = [&] { return local(7, Word); };
  auto Read = HighExpr::makeLoad(Cursor(), Word);
  auto Next =
      HighExpr::makeLoad(op(NdOp::INT_ADD, Cursor(), constant(8)), Word);
  auto Check = HighExpr::makeCall("keep_searching", 0x2100, {local(3, Word)});
  Check->Type = NdType::makeInt(8, true);
  auto Nonzero = [](ExprPtr V) {
    return op(NdOp::INT_NOTEQUAL, V, constant(0), true);
  };
  HighStmt Retry, Leave;
  Retry.Kind = StmtKind::Continue;
  Leave.Kind = StmtKind::Break;
  auto Again = when(Nonzero(local(4)), {assign(Cursor(), Next), Retry});
  Again.Addr = 0x1020;
  auto Present = when(Nonzero(Cursor()), {assign(local(3, Word), Read),
                                          assign(local(4), Check), Again});
  Present.Addr = 0x1010;
  auto F = function("scan_cells",
                    {assign(Cursor(), input()),
                     loop(constant(1), {Present, Leave}), result(Cursor())});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1010, 1}, Present),
      observeHighStatement(F.Entry, {0x1020, 1}, Again)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  const auto And = C.find(" && ");
  EXPECT_NE(And, std::string::npos) << C;
  bool Mapped = false;
  for (const auto &A : Map.Anchors)
    for (const auto &Occurrence : A.Occurrences)
      if (Occurrence.Address == 0x1020 && A.Span.Begin > And)
        Mapped = true;
  EXPECT_TRUE(Mapped);
  compileAndRun(C + R"(
static unsigned calls;
int64_t keep_searching(uint64_t x) { ++calls; return x != 3; }
int main(void) {
  uint64_t end[] = {3, 0}, start[] = {2, (uintptr_t)end};
  if (scan_cells(0) || calls) return 1;
  if (scan_cells((uintptr_t)start) != (uintptr_t)end || calls != 2) return 2;
  end[0] = 9;
  return scan_cells((uintptr_t)end) != 0 || calls != 3;
}
)");
  auto &Arm = F.Body[1].Body.front().Body;
  HighStmt Write;
  Write.Kind = StmtKind::Store;
  Write.StoreAddr = Cursor();
  Write.StoreVal = constant(2);
  Arm.insert(Arm.begin(), Write);
  EXPECT_EQ(emit({F}).find(" && "), std::string::npos);
}

TEST(HighValueForward, AGuardedStatusReadOnlyCallsOnTheFailurePath) {
  auto Getter = HighExpr::makeCall("status_address", 0x2400, {});
  Getter->Type = NdType::makeInt(8, true);
  auto Capture = assign(local(4), Getter);
  Capture.Addr = 0x1010;
  auto Read = HighExpr::makeLoad(local(4), NdType::makeInt(8, false));
  auto Check = when(op(NdOp::INT_NOTEQUAL, Read, constant(2), true),
                    {result(constant(9))});
  Check.Addr = 0x1014;
  auto Guard =
      when(op(NdOp::INT_EQUAL, input(), constant(0), true), {Capture, Check});
  Guard.Addr = 0x1008;
  auto F = function("checked", {Guard, result(constant(0))});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {Guard.Addr, 1}, Guard),
      observeHighStatement(F.Entry, {Capture.Addr, 1}, Capture),
      observeHighStatement(F.Entry, {Check.Addr, 1}, Check)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  const auto And = C.find(" && ");
  EXPECT_NE(And, std::string::npos) << C;
  for (va_t Address : {Capture.Addr, Check.Addr}) {
    bool Mapped = false;
    for (const auto &A : Map.Anchors)
      for (const auto &Occurrence : A.Occurrences)
        Mapped |= Occurrence.Address == Address && A.Span.Begin > And &&
                  A.Span.End > A.Span.Begin;
    EXPECT_TRUE(Mapped);
  }
  compileAndRun(C + R"(
static unsigned calls;
static uint64_t status;
int64_t status_address(void) { ++calls; return (intptr_t)&status; }
int main(void) {
  if (checked(1) || calls) return 1;
  if (checked(0) != 9 || calls != 1) return 2;
  status = 2;
  return checked(0) || calls != 2;
}
)");
  auto &Arm = F.Body.front().Body;
  Arm.front().KeepsName = true;
  EXPECT_EQ(emit({F}).find(" && "), std::string::npos);
  Arm.front().KeepsName = false;
  Arm.back().Cond = op(NdOp::INT_NOTEQUAL,
                       HighExpr::makeLoad(input(), NdType::makeInt(8, false)),
                       constant(2), true);
  EXPECT_EQ(emit({F}).find(" && "), std::string::npos);
}

TEST(HighValueForward, ALoopGuardKeepsTheSentinelReadAfterTheNullCheck) {
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  for (bool Negated : {false, true}) {
    auto Compare = Negated ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL;
    auto Present = op(Compare, input(), constant(0), true);
    auto Peek = HighExpr::makeLoad(input(), NdType::makeInt(8, false));
    auto More = op(Compare, Peek, constant(0), true);
    auto Exit =
        op(Negated ? NdOp::BOOL_AND : NdOp::BOOL_OR, Present, More, true);
    if (Negated)
      Exit = HighExpr::makeUnary(NdOp::BOOL_NOT, Exit);
    auto Check = when(Exit, {Break});
    auto F = function(
        "check_guard",
        {loop(constant(1), {Check, result(constant(1))}), result(constant(0))});
    const auto C = emit({F});
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
    compileAndRun(C + R"(
int main(void) {
  uint64_t empty = 0, data = 2;
  return check_guard(0) || check_guard((uintptr_t)&empty) ||
         !check_guard((uintptr_t)&data);
}
)");
  }
}

TEST(HighValueForward, ALoopLimitAndASampledBitKeepSeparateExits) {
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  auto Count = local(1, NdType::makeInt(8, false));
  auto Sample = local(2, NdType::makeInt(8, false));
  auto Read = HighExpr::makeLoad(input(), Sample->Type);
  auto Limit = op(NdOp::INT_LESSEQUAL, Count, constant(3), true);
  auto View = std::make_shared<HighExpr>();
  View->Kind = ExprKind::Cast;
  View->CastTo = View->Type = NdType::makeInt(8, true);
  View->Operands = {Sample};
  auto Busy = op(NdOp::INT_NOTEQUAL, op(NdOp::INT_AND, View, constant(8)),
                 constant(0), true);
  auto Exit = HighExpr::makeUnary(NdOp::BOOL_NOT,
                                  op(NdOp::BOOL_AND, Limit, Busy, true));
  auto F = function(
      "wait_bit",
      {assign(Count, constant(0)),
       loop(constant(1), {assign(Sample, Read),
                          assign(Count, op(NdOp::INT_ADD, Count, constant(1))),
                          when(Exit, {Break})}),
       result(Count)});
  const auto C = emit({F});
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
  compileAndRun(C + R"(
int main(void) {
  uint64_t done = 1, busy = 9;
  return wait_bit((uintptr_t)&done) != 1 || wait_bit((uintptr_t)&busy) != 4;
}
)");
}

TEST(HighValueForward, ADirectFlagOrAnEagerOperatorIsNotACursorGuard) {
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  auto Test = [&](NdOp Kind, ExprPtr Address) {
    auto Flag = HighExpr::makeLoad(Address, NdType::makeInt(8, false));
    auto Done = op(Kind, op(NdOp::INT_EQUAL, input(), constant(0), true),
                   op(NdOp::INT_EQUAL, Flag, constant(0), true), true);
    auto F =
        function("direct_flag",
                 {loop(constant(1), {when(Done, {Break}), result(constant(1))}),
                  result(constant(0))});
    const auto C = emit({F});
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 1u) << C;
  };
  Test(NdOp::BOOL_OR, constant(0x1000));
  Test(NdOp::INT_OR, input());
}

TEST(HighValueForward, ADispatchCanReadTheUnsignedArithmeticCarrier) {
  HighStmt Table;
  Table.Kind = StmtKind::Switch;
  Table.SwitchExpr = op(NdOp::INT_SUB, input(), constant(4));
  Table.Cases = {{0, {result(constant(7))}}, {5, {result(constant(8))}}};
  Table.DefaultBody = {result(constant(9))};
  const auto C = emit({function("dispatch", {Table})});
  EXPECT_NE(C.find("switch (arg0 - 4)"), std::string::npos) << C;
  compileAndRun(C + R"(
int main(void) {
    return dispatch(0) != 9 || dispatch(4) != 7 || dispatch(9) != 8 ||
           dispatch(UINT64_MAX) != 9;
}
)");
  // Keep the signed view when the case spelling can depend on it.
  Table.Cases.front().Value = UINT64_MAX;
  const auto Signed = emit({function("dispatch_signed", {Table})});
  EXPECT_NE(Signed.find("switch ((int64_t)(arg0 - 4))"), std::string::npos)
      << Signed;
  EXPECT_NE(Signed.find("case -1:"), std::string::npos) << Signed;
  compileAndRun(Signed + R"(
int main(void) {
    return dispatch_signed(3) != 7 || dispatch_signed(9) != 8 ||
           dispatch_signed(0) != 9 || dispatch_signed(UINT64_MAX) != 9;
}
)");
}

TEST(HighValueForward, AnAllowedSetKeepsTheAddressOfEachTest) {
  auto Match = [](uint64_t Value) {
    return op(NdOp::INT_NOTEQUAL, input(), constant(Value), true);
  };
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x14;
  auto Fail = result(constant(0));
  auto Second = when(Match(7), {Fail});
  Second.Addr = 0x18;
  auto First = when(Match(3), {Anchor, Second});
  First.Addr = 0x10;
  auto F = function("allowed", {First, result(constant(1))});
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x10, 1}, First),
      observeHighStatement(F.Entry, {0x18, 1}, Second)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_NE(C.find("switch ("), std::string::npos) << C;
  bool Mapped = false;
  for (const auto &A : Map.Anchors)
    for (const auto &Occurrence : A.Occurrences)
      if (Occurrence.Address == 0x18) {
        EXPECT_LE(A.Span.Begin, C.find("case 7:"));
        EXPECT_GT(A.Span.End, C.find("case 7:"));
        Mapped = true;
      }
  EXPECT_TRUE(Mapped);
  compileAndRun(C + R"(
int main(void) {
  for (unsigned i = 0; i != 16; ++i)
    if (allowed(i) != (i == 3 || i == 7)) return 1;
  return 0;
}
)");
  auto NotASet = [&](const HighStmt &Other) {
    auto G = function("not_set", {Other, result(constant(1))});
    EXPECT_EQ(emit({G}).find("switch ("), std::string::npos);
  };
  // Do not move an intervening write or collect duplicate labels.
  NotASet(when(Match(3), {assign(local(1), constant(9)), Second}));
  NotASet(when(Match(7), {Second}));
  // Two reads of memory need not see the same value.
  auto Load = HighExpr::makeLoad(input(), NdType::makeInt(8, false));
  auto A = Match(3), B = Match(7);
  A->Operands[0] = B->Operands[0] = Load;
  NotASet(when(A, {when(B, {Fail})}));
}

TEST(HighValueForward, AFinalFlagUpdateKeepsTheSameWordOnBothEdges) {
  auto Word = NdType::makeInt(8, false);
  auto Test = typedParameter(1, Word);
  auto Yes = op(NdOp::INT_OR, local(2, Word), constant(32));
  auto No = op(NdOp::INT_AND, local(2, Word), constant(~uint64_t(32)));
  auto Value = op(NdOp::SELECT, Test, Yes);
  Value->Operands.push_back(No);
  Value->Type = Word;
  auto Read = assign(local(2, Word), HighExpr::makeLoad(input(), Word));
  auto F = function("set_flag", {Read, store(input(), Value), result(nullptr)});
  F.Params.emplace_back("arg1", Word);
  F.ReturnType = NdType::makeVoid();
  F.ReturnsNoValue = true;
  const auto C = emit({F});
  EXPECT_NE(C.find("} else {"), std::string::npos) << C;
  EXPECT_EQ(C.find("return;"), std::string::npos) << C;
  compileAndRun(C + R"(
int main(void) {
  uint64_t a = UINT64_C(0x100000004);
  set_flag((uintptr_t)&a, 1);
  if (a != UINT64_C(0x100000024)) return 1;
  set_flag((uintptr_t)&a, 0);
  return a != UINT64_C(0x100000004);
}
)");
  // The same complement may be an explicit operation in the IR.
  auto Complement = HighExpr::makeUnary(NdOp::INT_NOT, constant(32));
  Complement->Type = Word;
  No->Operands[1] = Complement;
  const auto Explicit = emit({F});
  EXPECT_NE(Explicit.find("} else {"), std::string::npos) << Explicit;
  auto Observed = F;
  Observed.Body[1].ObservedStore = true;
  EXPECT_EQ(emit({Observed}).find("} else {"), std::string::npos);
  // Not a complementary clear. Don't invent a pair of flag operations.
  No->Operands[1] = constant(3);
  const auto Different = emit({F});
  EXPECT_EQ(Different.find("} else {"), std::string::npos) << Different;
}

TEST(HighValueForward, ShortCircuitTheLastTwoGuardsOfAVoidLoop) {
  auto Word = NdType::makeInt(8, false);
  auto Value = HighExpr::makeLoad(input(), Word);
  auto At = op(NdOp::INT_ADD, input(), constant(8));
  HighStmt Quit = result(nullptr);
  Quit.Addr = 0x1040;
  auto Stop = when(op(NdOp::INT_EQUAL, Value, constant(0), true), {Quit});
  Stop.Addr = 0x1030;
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = op(NdOp::INT_LESS, local(1, Word), constant(3), true);
  Loop.Body = {
      store(At, local(1, Word)),
      assign(local(1, Word), op(NdOp::INT_ADD, local(1, Word), constant(1)))};
  auto Outer = when(input(), {Stop, assign(local(1, Word), constant(0)), Loop});
  Outer.Addr = 0x1020;
  auto F = function("walk_if", {Outer, result(nullptr)});
  F.ReturnsNoValue = true;
  F.ReturnType = NdType::makeVoid();
  auto &Early = F.Body.front().Body.front();
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1020, 1}, F.Body.front()),
      observeHighStatement(F.Entry, {0x1030, 1}, Early),
      observeHighStatement(F.Entry, {0x1040, 1}, Early.Body.front())};
  CSourceMap Map;
  Map.HighSources = &Sources;
  auto Source = emit({F}, Arch::X64, &Map);
  EXPECT_NE(Source.find(" && "), std::string::npos) << Source;
  EXPECT_EQ(Source.find("return;"), std::string::npos) << Source;
  for (va_t VA : {0x1020u, 0x1030u, 0x1040u}) {
    bool Seen = false;
    for (const auto &A : Map.Anchors)
      for (auto &O : A.Occurrences)
        Seen |= O.Address == VA;
    EXPECT_TRUE(Seen) << VA;
  }
  compileAndRun(Source + R"(
int main(void) {
  uint64_t a[2]={0,77};
  walk_if(0);
  walk_if((uintptr_t)a);
  if(a[1]!=77) return 1;
  a[0]=1;
  walk_if((uintptr_t)a);
  return a[1]!=2;
}
)");
  auto Later = F;
  Later.Body.insert(Later.Body.begin() + 1, store(At, constant(3)));
  auto Extra = emit({Later});
  EXPECT_NE(Extra.find("return;"), std::string::npos) << Extra;
  auto Effect = F;
  Effect.Body.front().Body.front().Body.insert(
      Effect.Body.front().Body.front().Body.begin(), store(At, constant(11)));
  auto Visible = emit({Effect});
  EXPECT_NE(Visible.find("return;"), std::string::npos) << Visible;
}

TEST(HighValueForward, OnlyTheEmptyFinalVoidJoinCanFallThrough) {
  HighStmt Write;
  Write.Kind = StmtKind::Store;
  Write.StoreAddr = input();
  Write.StoreVal = constant(3);
  HighStmt Join;
  Join.Kind = StmtKind::Block;
  Join.Addr = 0x1030;
  auto F =
      function("when_set", {when(input(), {Write}), Join, result(nullptr)});
  F.ReturnType = NdType::makeVoid();
  F.ReturnsNoValue = true;
  F.Body.back().Addr = 0x1034;
  const HighSourceMap Sources = {
      observeHighStatement(F.Entry, {0x1034, 1}, F.Body.back())};
  CSourceMap Map;
  Map.HighSources = &Sources;
  const auto C = emit({F}, Arch::X64, &Map);
  EXPECT_EQ(C.find("return;"), std::string::npos) << C;
  bool Mapped = false;
  for (const auto &Anchor : Map.Anchors)
    for (const auto &Occurrence : Anchor.Occurrences)
      if (Occurrence.Address == 0x1034) {
        EXPECT_EQ(Anchor.Span.Begin, C.rfind('}')) << C;
        Mapped = true;
      }
  EXPECT_TRUE(Mapped) << C;
  auto Null = op(NdOp::INT_EQUAL, input(), constant(0), true);
  F.Body = {when(Null, {result(nullptr)}), Write, result(nullptr)};
  const auto Early = emit({F});
  EXPECT_NE(Early.find("return;"), std::string::npos) << Early;
  compileAndRun(Early + R"(
int main(void) {
  uint64_t value = 77;
  when_set(0);
  when_set((uintptr_t)&value);
  return value != 3;
}
)");
}

TEST(HighValueForward, ReturnedCallCaptureConvertsOnlyWhereTheReturnDoesNot) {
  // A captured call result returned as it is converts to the return type at
  // the return. Through a capture at least as wide as the return type, the
  // assignment's conversion keeps the same bits and prints nothing; a
  // narrower capture keeps its conversion, and so does a capture a Boolean
  // returns, since that conversion tests the whole value for zero.
  constexpr va_t Callee = 0x2700;
  class CallDebug : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Callee)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "return_bits";
      Function.ReturnType = NdType::makeInt(8, true);
      Function.Params = {{"value", NdType::makeInt(8, false)}};
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  auto Returned = [&](const char *Name, TypeRef Type) {
    auto Call = HighExpr::makeCall("return_bits", Callee, {input()});
    Call->Type = NdType::makeInt(8, true);
    auto Local = local(23, Type);
    Local->Var.Size = Type->Size;
    return function(Name, {assign(Local, Call), result(Local)});
  };
  const auto Word = Returned("returned_word", NdType::makeInt(8, false));
  const auto Byte = Returned("returned_byte", NdType::makeInt(1, false));
  auto Flag = Returned("returned_flag", NdType::makeInt(1, false));
  Flag.ReturnType = NdType::makeInt(1, false);
  Flag.ReturnType->SourceName = kSourceBooleanCType;
  // MSVC declarations spell the same type `bool`.
  auto Spelled = Returned("returned_bool", NdType::makeInt(1, false));
  Spelled.ReturnType = NdType::makeInt(1, false);
  Spelled.ReturnType->SourceName = "bool";
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(
      HighCEmitter().emit({Word, Byte, Flag, Spelled}, Out, Options, &Debug));
  EXPECT_TRUE(declarationOf(Source, "t23").empty()) << Source;
  EXPECT_EQ(Source.find("(uint64_t)(return_bits"), std::string::npos) << Source;
  EXPECT_NE(Source.find("(uint8_t)"), std::string::npos) << Source;
  compileAndRun(Source + R"(
static unsigned calls;
int64_t return_bits(uint64_t value) {
  ++calls;
  return (int64_t)value;
}
int main(void) {
  const uint64_t inputs[] = {0, 1, 0x7f, 0x80, 0x1ff, 0x7fffffff, 0x80000000,
                             UINT64_C(0x8000000000000000), UINT64_MAX};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    const uint64_t x = inputs[i];
    calls = 0;
    if (returned_word(x) != x || calls != 1) return 1;
    if (returned_byte(x) != (uint8_t)x || calls != 2) return 2;
    if (returned_flag(x) != ((uint8_t)x != 0) || calls != 3) return 3;
    if (returned_bool(x) != ((uint8_t)x != 0) || calls != 4) return 4;
  }
  return 0;
}
)");
}

TEST(HighValueForward, AnExtendedLowByteKeepsItsConversion) {
  // t1 = (int64_t)(int8_t)x is read once: the use reads the sign-extended
  // low byte, not x, which the views around it merely surround.
  auto Low = HighExpr::makeBinop(NdOp::SUBBYTES, input(), constant(0));
  Low->Type = NdType::makeInt(1, true);
  auto Extended = HighExpr::makeUnary(NdOp::INT_SEXT, Low);
  Extended->Type = NdType::makeInt(8, true);
  HighFunc F =
      function("extended", {assign(local(1), Extended),
                            result(op(NdOp::INT_ADD, local(1), constant(1)))});
  const std::string Source = emit({F});
  compileAndRun(Source + R"(
int main(void) {
  const uint64_t xs[] = {0, 0x7F, 0x80, 0xFF, 0x1FF, 0x12345680};
  for (unsigned i = 0; i < sizeof xs / sizeof xs[0]; ++i)
    if (extended(xs[i]) != (uint64_t)((int64_t)(int8_t)xs[i] + 1))
      return 1;
  return 0;
}
)");
}

TEST(HighValueForward, CopyKeepsTheValueItsSourceLoses) {
  // t1 copies v3, then v3 changes under the same name; t1 must keep the old
  // value, in straight-line code and around a loop.
  HighFunc Straight =
      function("copy_straight",
               {assign(renamed(3), input()), assign(local(1), renamed(3)),
                assign(renamed(3), op(NdOp::INT_ADD, renamed(3), constant(5))),
                result(op(NdOp::INT_MULT, local(1), renamed(3)))});
  HighFunc Looped = function(
      "copy_looped",
      {assign(renamed(3), input()), assign(local(1), renamed(3)),
       loop(op(NdOp::INT_LESS, renamed(3), constant(20), true),
            {assign(renamed(3), op(NdOp::INT_ADD, renamed(3), constant(7)))}),
       result(op(NdOp::INT_SUB, renamed(3), local(1)))});
  const std::string Source = emit({Straight, Looped});
  EXPECT_NE(declarationOf(Source, "t1"), "") << Source;
  compileAndRun(Source + R"(
static uint64_t looped_ref(uint64_t x) { uint64_t c = x; while (x < 20) x += 7; return x - c; }
int main(void) {
  for (uint64_t x = 0; x < 30; ++x) {
    if (copy_straight(x) != x * (x + 5)) return 1;
    if (copy_looped(x) != looped_ref(x)) return 2;
  }
  return 0;
}
)");
}

HighStmt branch(ExprPtr Cond, std::vector<HighStmt> Then,
                std::vector<HighStmt> Else) {
  HighStmt S;
  S.Kind = StmtKind::IfElse;
  S.Cond = std::move(Cond);
  S.Body = std::move(Then);
  S.ElseBody = std::move(Else);
  return S;
}

TEST(HighValueForward, JoinOnlyHiddenCodeReadsStaysHidden) {
  // v3 joins t1 - 5 and 0.  In join_unread only a branch whose arms assign
  // a value nothing reads tests v3, so that branch prints nothing, and v3
  // with t1 must not print either: v3 without t1 names an undeclared
  // variable.  In join_read the return reads v3, which prints with t1.
  auto Body = [](HighStmt Last) {
    std::vector<HighStmt> Stmts{
        assign(local(1), op(NdOp::INT_MULT, input(), constant(3))),
        branch(op(NdOp::INT_AND, input(), constant(1)),
               {assign(renamed(3), op(NdOp::INT_SUB, local(1), constant(5)))},
               {assign(renamed(3), constant(0))})};
    Stmts.push_back(std::move(Last));
    return Stmts;
  };
  std::vector<HighStmt> Unread = Body(
      branch(op(NdOp::INT_EQUAL, renamed(3), constant(7), true),
             {assign(local(4), constant(1))}, {assign(local(4), constant(2))}));
  Unread.push_back(result(input()));
  HighFunc Hidden = function("join_unread", std::move(Unread));
  HighFunc Read = function("join_read", Body(result(renamed(3))));
  const std::string Source = emit({Hidden, Read});
  const size_t ReadAt = Source.find("join_read(");
  ASSERT_NE(ReadAt, std::string::npos) << Source;
  EXPECT_EQ(Source.substr(0, ReadAt).find(" - 5"), std::string::npos) << Source;
  EXPECT_NE(Source.find(" - 5", ReadAt), std::string::npos) << Source;
  compileAndRun(Source + R"(
int main(void) {
  for (uint64_t x = 0; x < 30; ++x) {
    if (join_unread(x) != x) return 1;
    if (join_read(x) != ((x & 1) ? x * 3 - 5 : 0)) return 2;
  }
  return 0;
}
)");
}

TEST(HighValueForward, StatusTestTakesTheCallItReads) {
  // t1 = probe(x) is read once, by the test right after it: the test calls
  // probe.  In tested_against_local the test also reads t2, so the call
  // keeps its statement.
  auto Probe = [] {
    auto Call = HighExpr::makeCall("probe", 0x2000, {input()});
    Call->Type = NdType::makeInt(8, true);
    return Call;
  };
  HighFunc Tested =
      function("tested", {assign(local(1), Probe()),
                          when(op(NdOp::INT_SLESS, local(1), constant(0), true),
                               {result(constant(1))}),
                          result(constant(2))});
  HighFunc Local =
      function("tested_against_local",
               {assign(local(2), op(NdOp::INT_ADD, input(), constant(1))),
                assign(local(1), Probe()),
                when(op(NdOp::INT_SLESS, local(1), local(2), true),
                     {result(constant(1))}),
                result(local(2))});
  const std::string Source = emit({Tested, Local});
  const size_t LocalAt = Source.find("tested_against_local(");
  ASSERT_NE(LocalAt, std::string::npos) << Source;
  EXPECT_NE(Source.substr(0, LocalAt).find("if (probe(arg0) < 0)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("t1 = probe(arg0);", LocalAt), std::string::npos)
      << Source;
  compileAndRun(Source + R"(
static unsigned calls;
int64_t probe(uint64_t x) { ++calls; return (int64_t)x - 10; }
int main(void) {
  for (uint64_t x = 0; x < 20; ++x) {
    calls = 0;
    if (tested(x) != (x < 10 ? 1 : 2) || calls != 1) return 1;
    if (tested_against_local(x) != 1 || calls != 2) return 2;
  }
  return 0;
}
)");
}

TEST(HighValueForward, LargeFunctionsFoldLocalUsesAndKeepLoopSnapshots) {
  auto Probe = [] {
    auto Call = HighExpr::makeCall("large_probe", 0x2000, {input()});
    Call->Type = NdType::makeInt(8, true);
    return Call;
  };
  auto Negative = [](int Id) {
    return op(NdOp::INT_SLESS, local(Id), constant(0), true);
  };
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  HighFunc F =
      function("large_test", {assign(local(1), Probe()),
                              when(Negative(1), {result(constant(0))}),
                              assign(local(2), Probe()),
                              loop(Negative(2), {Break}), result(local(2))});
  F.Body.insert(F.Body.begin(), limits::kMaxValueForwardSites, HighStmt{});
  const std::string Source = emit({F});
  EXPECT_NE(Source.find("if (large_probe(arg0) < 0)"), std::string::npos);
  EXPECT_NE(Source.find("t2 = large_probe(arg0);"), std::string::npos);
  compileAndRun(Source + R"(
static unsigned calls;
int64_t large_probe(uint64_t x) { ++calls; return (int64_t)x - 2; }
int main(void) {
  for (uint64_t x = 0; x < 6; ++x) {
    calls = 0;
    if (large_test(x) != (x < 2 ? 0 : x - 2)) return 1;
    if (calls != (x < 2 ? 1u : 2u)) return 2;
  }
  return 0;
}
)");
}

TEST(HighValueForward, LargeFunctionKeepsACaptureBeforeABackwardTarget) {
  auto Probe = HighExpr::makeCall("label_probe", 0x2400, {input()});
  Probe->Type = NdType::makeInt(8, true);
  auto Test = when(op(NdOp::INT_SLESS, local(9), constant(0), true),
                   {result(constant(13))});
  Test.Addr = 0x1020;
  HighStmt Back;
  Back.Kind = StmtKind::Goto;
  Back.GotoTarget = Test.Addr;
  auto Again = when(input(), {assign(input(), constant(0)), Back});
  HighFunc F = function("large_backedge", {assign(local(9), Probe), Test, Again,
                                           result(input())});
  F.Body.insert(F.Body.begin(), limits::kMaxValueForwardSites, HighStmt{});
  const std::string Source = emit({F});
  EXPECT_NE(Source.find("t9 = label_probe(arg0);"), std::string::npos);
  compileAndRun(Source + R"(
static unsigned calls;
int64_t label_probe(uint64_t x) { ++calls; return (int64_t)x; }
int main(void) {
  if (large_backedge(1) != 0 || calls != 1) return 1;
  if (large_backedge(UINT64_MAX) != 13 || calls != 2) return 2;
  return 0;
}
)");
}

} // namespace
