//===- FastPrintReturnSwitch.cpp - Sparse integer result switches ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Collect the constant answers of a split decision tree. No machine
/// instruction is executed, and a failed proof emits no text or marks.
///
//===----------------------------------------------------------------------===//

#include "FastPrint.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceReturnSwitch.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <optional>

namespace neverd::fast {
namespace {
using source_regions::SelectorInterval;
using Answer = source_regions::ConstantResult<Statement>;

struct ReturnTree {
  const ValueGraph &Values;
  const FunctionBody &Body;
  const FunctionGraph &Graph;
  uint32_t Cell;
  unsigned Bytes;
  unsigned ResultBytes;

  // A low, unsigned view is a selector in its own width. A shifted view
  // or a different register is not the same input.
  static const ValueNode &base(const ValueGraph &Values, Value V) {
    const auto &N = Values.node(V);
    if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::SUBBYTES &&
        Values.asConstant(N.B) == 0)
      return Values.node(N.A);
    return N;
  }

  std::optional<bool> test(Value V, uint32_t Pred,
                           SelectorInterval &Range) const {
    const auto &Predicate = Values.node(V);
    const bool Invert = Predicate.Kind == ValueKind::Operation &&
                        Predicate.Opcode == NdOp::BOOL_NOT;
    if (Invert)
      V = Predicate.A;
    const auto &Condition = Values.node(V);
    // A select may read a flag left by its predecessor. Use only the
    // comparison written along this very path; never assume a flag value.
    if (Condition.Kind == ValueKind::Entry && Pred != NoBlock) {
      for (auto Out : Body.outs(Body.Blocks[Pred])) {
        if (!Range.step())
          return std::nullopt;
        if (Out.Cell == Condition.A) {
          V = Out.V;
          break;
        }
      }
    }
    const auto &Cmp = Values.node(V);
    if (Cmp.Kind != ValueKind::Operation)
      return std::nullopt;
    const bool Flip = Values.isConstant(Cmp.A);
    const auto K = Flip ? Cmp.A : Cmp.B;
    const auto Literal = Values.asConstant(K);
    const Value Source = Flip ? Cmp.B : Cmp.A;
    const auto &Input = base(Values, Source);
    if (!Literal || Values.node(K).Aux != ValueGraph::NotAddress ||
        Values.node(K).Size != Bytes || Input.Kind != ValueKind::Entry ||
        Input.A != Cell || Values.node(Source).Size != Bytes)
      return std::nullopt;
    auto Result = Range.test(Cmp.Opcode, *Literal, Flip);
    if (Result && Invert)
      return !*Result;
    return Result;
  }

  std::optional<Answer> follow(SelectorInterval &Range) const {
    uint32_t Pred = NoBlock, Id = Graph.Entry;
    while (Range.step()) {
      const auto &S = Body.statements(Body.Blocks[Id]).front();
      if (S.Kind == StatementKind::Branch) {
        auto Yes = test(S.A, Pred, Range);
        if (!Yes)
          return std::nullopt;
        Pred = Id;
        Id = *Yes ? Graph.Blocks[Id].Taken : Graph.Blocks[Id].Next;
        continue;
      }
      Value V = Body.operands(S).front();
      while (Range.step()) {
        const auto &N = Values.node(V);
        if (auto K = Values.asConstant(V);
            K && N.Aux == ValueGraph::NotAddress) {
          // A narrow result can discard bits of the register. Do not put
          // the unprojected literal in a case if the caller sees less.
          if (ResultBytes && !llvm::isUIntN(ResultBytes * 8, *K))
            return std::nullopt;
          return Answer{*K, &S};
        }
        if (N.Kind != ValueKind::Operation)
          return std::nullopt;
        if (N.Opcode == NdOp::INT_ZEXT) {
          V = N.A;
          continue;
        }
        if (N.Opcode != NdOp::SELECT)
          return std::nullopt;
        auto Yes = test(N.A, Pred, Range);
        if (!Yes)
          return std::nullopt;
        V = *Yes ? N.B : N.C;
      }
    }
    return std::nullopt;
  }
};
} // namespace

bool FunctionPrinter::writeReturnSwitch() {
  if (ResultBytes > sizeof(uint64_t) ||
      Values.size() > ::neverd::limits::ir::kSourceRegionWork ||
      Graph->Blocks.size() < ::neverd::limits::kMinCompareTreeTargets ||
      Graph->Blocks.size() > ::neverd::limits::kMaxCompareTreeBlocks)
    return false;
  const auto *First = endOf(Graph->Entry);
  if (!First || First->Kind != StatementKind::Branch)
    return false;
  const auto &Cmp = Values.node(First->A);
  if (Cmp.Kind != ValueKind::Operation)
    return false;
  const auto V = Values.isConstant(Cmp.A) ? Cmp.B : Cmp.A;
  const auto &Input = ReturnTree::base(Values, V);
  const unsigned Bytes = Values.node(V).Size;
  if (Input.Kind != ValueKind::Entry || Input.A >= Parameters.size() ||
      !Parameters[Input.A] ||
      (Input.A < CellFloat.size() && CellFloat[Input.A]) ||
      Bytes > sizeof(uint64_t) || !llvm::isPowerOf2_32(Bytes))
    return false;

  // Only a pure tree of direct choices and integer returns qualifies.
  // The input's entry value must reach every comparison, even across
  // blocks that also produce temporary register values and flags.
  for (uint32_t Id : Graph->Order) {
    const auto &B = Graph->Blocks[Id];
    const auto &Code = Body->Blocks[Id];
    if (B.ExceptionEntry || B.LandingPad || B.CaseCount || Omitted[Id] ||
        Code.StatementCount != 1)
      return false;
    const auto &S = Body->statements(Code).front();
    if (S.Kind == StatementKind::Return && Flow->returnsInteger(S))
      continue;
    if (S.Kind != StatementKind::Branch || B.Taken == NoBlock ||
        B.Next == NoBlock || llvm::any_of(Body->outs(Code), [&](auto Out) {
          return Out.Cell == Input.A;
        }))
      return false;
  }
  if (llvm::is_contained(Reads, 1))
    return false;
  ReturnTree Tree{Values, *Body, *Graph, Input.A, Bytes, ResultBytes};
  auto Cases = source_regions::collectReturnSwitch<Statement>(
      Bytes * 8, [&](SelectorInterval &Range) { return Tree.follow(Range); });
  if (!Cases)
    return false;

  Level = 1;
  mark(First->Address);
  indent();
  Out->append("switch ((");
  type(Bytes);
  Out->push_back(')');
  cellName(Input.A);
  Out->append(") {\n");
  auto Write = [&](std::optional<uint64_t> Key, Answer R) {
    if (R.Origin)
      mark(R.Origin->Address);
    indent();
    if (Key) {
      Out->append("case ");
      literal(*Key);
    } else {
      Out->append("default");
    }
    Out->append(": return ");
    const Shown T = literal(R.Value);
    returned(ResultBytes ? ResultBytes : T.Bytes);
    Out->append(";\n");
  };
  for (const auto &[Key, R] : Cases->Cases)
    Write(Key, R);
  Write(std::nullopt, Cases->Default);
  indent();
  Out->append("}\n");
  return true;
}
} // namespace neverd::fast
