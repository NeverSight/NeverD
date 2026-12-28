//===- FastPrintRegions.cpp - Crossed branches in fast pseudocode ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A second layout for ordinary direct branches when the dominator walk
/// would need labels. The shared plan owns only control. Fast still reads
/// each block's values and writes its outgoing registers, deciding how to
/// spell the test *after* those assignments.
///
//===----------------------------------------------------------------------===//

#include "FastPrint.h"

#include "neverd/Limits.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>
#include <vector>

namespace neverd::fast {

// An ordinary return edge can include an integer view of a register,
// but not an operation that reads memory, calls out, or depends on a
// second input. A literal may replace the view only when its bits survive.
Value FunctionPrinter::simpleReturnBase(Value V,
                                        std::optional<uint64_t> Literal) const {
  for (size_t I = 0; I <= ::neverd::limits::kMaxReturnTailStatements; ++I) {
    const auto &N = Values.node(V);
    if (Literal && !llvm::isUIntN(8 * N.Size, *Literal))
      return NoValue;
    if (N.Kind == ValueKind::Entry || N.Kind == ValueKind::Constant)
      return V;
    if (N.Kind != ValueKind::Operation)
      return NoValue;
    switch (N.Opcode) {
    case NdOp::INT_ZEXT:
      break;
    case NdOp::INT_SEXT:
      if (Literal && !llvm::isUIntN(8 * Values.node(N.A).Size - 1, *Literal))
        return NoValue;
      break;
    case NdOp::SUBBYTES:
      if (Values.asConstant(N.B) != 0)
        return NoValue;
      break;
    case NdOp::INT_AND: {
      auto Mask = Values.asConstant(N.B);
      if (!Mask || (Literal && (*Literal & ~*Mask)))
        return NoValue;
      break;
    }
    default:
      return NoValue;
    }
    V = N.A;
  }
  return NoValue;
}

bool FunctionPrinter::writeRegions() {
  using source_regions::Region;
  using source_regions::Test;
  static_assert(::neverd::limits::ir::kSourceRegionNesting + 1 <=
                limits::kMaxNesting);
  if (Protected ||
      Graph->Blocks.size() > ::neverd::limits::ir::kSourceRegionBlocks ||
      Graph->Order.size() != Graph->Blocks.size())
    return false;
  if (writeReturnSwitch())
    return true;
  if (!llvm::is_contained(NeedsLabel, 1))
    return false;

  std::vector<source_regions::Block> Blocks(Graph->Blocks.size());
  for (uint32_t Id : Graph->Order) {
    const auto &G = Graph->Blocks[Id];
    auto &B = Blocks[Id];
    if (G.ExceptionEntry || G.LandingPad || G.CaseCount || Omitted[Id])
      return false;
    const auto Statements = Body->statements(Body->Blocks[Id]);
    // Edges into another function, computed destinations, and stop notes
    // have no ordinary fallthrough or return to attach to a new scope.
    if (const auto *End = endOf(Id)) {
      if (End->Kind != StatementKind::Branch || G.Taken == NoBlock ||
          G.Next == NoBlock)
        return false;
      B.Edges = {{G.Taken}, {G.Next}};
    } else if (const uint32_t Next = onward(Id); Next != NoBlock) {
      B.Edges.push_back({Next});
      B.Empty = Forward[Id] != NoBlock;
      if (Statements.empty() && onlyReturns(Next)) {
        auto Outputs = Body->outs(Body->Blocks[Id]);
        B.ReturnPrefix =
            Outputs.size() <= ::neverd::limits::kMaxReturnTailStatements &&
            llvm::all_of(Outputs, [&](const CellValue &Out) {
              return !Flow->liveOut(Id, Out.Cell) ||
                     simpleReturnBase(Out.V) != NoValue;
            });
      }
    } else {
      if (Statements.empty() ||
          (Statements.back().Kind != StatementKind::Return &&
           Statements.back().Kind != StatementKind::TailCall))
        return false;
      if (onlyReturns(Id)) {
        const auto &Return = Statements.front();
        const auto Operands = Body->operands(Return);
        const Value V = Flow->returnsInteger(Return) ? Operands[0]
                        : Flow->returnsFloat(Return) ? Operands[2]
                                                     : NoValue;
        B.ReturnOnly = V == NoValue || simpleReturnBase(V) != NoValue;
      }
    }
  }
  // blockBody declares some temporaries where it computes them.
  auto Plan = source_regions::build(Blocks, Graph->Entry,
                                    source_regions::LocalScope::Block);
  if (!Plan)
    return false;
  Level = 1;
  std::fill(NeedsLabel.begin(), NeedsLabel.end(), 0);
  std::vector<uint32_t> Flags(Plan->Flags);
  auto Done = [&] {
    UseAssigned = false;
    Assigned.clear();
  };
  auto Begin = [&](Test T) {
    if (T.K == Test::Branch)
      mark(endOf(T.Index)->Address);
    indent();
  };
  auto TestText = [&](Test T) {
    if (T.K == Test::Branch) {
      condition(endOf(T.Index)->A, T.Invert, PrecLowest);
      Done();
    } else if (T.K == Test::Flag) {
      if (T.Invert)
        Out->push_back('!');
      temp(Flags[T.Index]);
    } else {
      Out->push_back(T.Invert ? '0' : '1');
    }
  };
  auto Write = [&](auto &&Self, const Region::List &Code) -> void {
    for (auto It = Code.begin(); It != Code.end(); ++It) {
      const auto &R = *It;
      switch (R.K) {
      case Region::Body: {
        // Keep the usual direct return when this block only assigns
        // the register the following block gives back.
        auto Next = std::next(It);
        const uint32_t Tail = Next != Code.end() && Next->K == Region::Body &&
                                      onlyReturns(Next->Index)
                                  ? Next->Index
                                  : NoBlock;
        if (blockBody(R.Index, Tail))
          ++It;
        if (!endOf(R.Index))
          Done();
        break;
      }
      case Region::Declare:
        indent();
        Out->append("bool ");
        Flags[R.Index] = newTemp();
        temp(Flags[R.Index]);
        Out->append(";\n");
        break;
      case Region::Set:
        Begin(R.Condition);
        temp(Flags[R.Index]);
        Out->append(" = ");
        TestText(R.Condition);
        Out->append(";\n");
        break;
      case Region::If:
        Begin(R.Condition);
        Out->append("if (");
        TestText(R.Condition);
        Out->append(") {\n");
        ++Level;
        Self(Self, R.Arms.front());
        --Level;
        indent();
        if (!R.Arms.back().empty()) {
          Out->append("} else {\n");
          ++Level;
          Self(Self, R.Arms.back());
          --Level;
          indent();
        }
        Out->append("}\n");
        break;
      case Region::Loop:
      case Region::DoWhile: {
        const bool Once = R.K == Region::DoWhile &&
                          R.Condition.K == Test::Constant && R.Condition.Invert;
        indent();
        Out->append(Once ? "do {\n" : "while (1) {\n");
        ++Level;
        Self(Self, R.Arms.front());
        // Fast declares temporaries where it computes them. Test a real
        // latch inside the braces, while those temporaries are in scope.
        if (R.K == Region::DoWhile && !Once) {
          Begin(R.Condition);
          Out->append("if (");
          TestText(R.Condition.inverted());
          Out->append(") break;\n");
        }
        --Level;
        indent();
        Out->append(Once ? "} while (0);\n" : "}\n");
        break;
      }
      case Region::Break:
      case Region::Continue:
        indent();
        Out->append(R.K == Region::Break ? "break;\n" : "continue;\n");
        break;
      case Region::Copies:
      case Region::Switch:
        llvm_unreachable("not a direct fast branch");
      }
    }
  };
  Write(Write, Plan->Code);
  return true;
}

} // namespace neverd::fast
