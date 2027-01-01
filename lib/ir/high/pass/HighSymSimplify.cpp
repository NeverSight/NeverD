//===- HighSymSimplify.cpp - Semantic simplification of HighIR ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Runs the symbolic engine over the expressions a function was decompiled
/// into, and puts back whatever came out shorter.
///
/// The peephole pass next door rewrites what it can recognise by shape.  That
/// is enough for the residue of ordinary lifting and useless against anything
/// deliberate: an expression mixing `+ - *` with `& | ^ ~` blocks every rule
/// either algebra can state, which is the entire point of writing one.  This
/// general MBA pass measures what the expression computes and writes
/// a shorter expression with the same semantics. Proof-gated searches also
/// reconstruct modular affine expressions and arithmetic spanning two words.
///
/// Translation in both directions is deliberately narrow. Integer arithmetic,
/// exact word concatenation, and byte-valued integer predicates with known
/// operand widths are carried across. A load, a call, or an ambiguous width
/// becomes an opaque input and comes back untouched. The result only uses
/// operators the source IR can spell, so unknown semantics remain in place.
///
//===----------------------------------------------------------------------===//

#include "HighSemanticSimplifier.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/solver/SymSynthVerifier.h"
#include "neverd/support/Parallel.h"
#include "neverd/symbolic/SymBitwise.h"
#include "neverd/symbolic/SymIntegerIntrinsics.h"
#include "neverd/symbolic/SymMBA.h"
#include "neverd/symbolic/SymWideArithmetic.h"
#include "neverd/symbolic/SymWordProof.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

namespace sym = neverd::symbolic;

// Synthesis has no ambient assumptions: every translated input is free. Reuse
// only an identical unsuccessful attempt, with exact widths, literals, operand
// order and input aliasing. The key owns data, never context-local SymRefs or
// pointers. Alpha-renaming preserves the input order used by the search. This
// is a memo of work already tried with the fixed source-view policy during
// this conversion, not evidence that the expression has no shorter equivalent.
class SynthesisAttempts {
  using Key = std::vector<uint64_t>;
  struct Hash {
    size_t operator()(const Key &K) const {
      return llvm::hash_combine_range(K.begin(), K.end());
    }
  };
  std::mutex Mutex;
  std::unordered_set<Key, Hash> Unchanged;
  size_t Words = 0;

public:
  static std::optional<Key> key(sym::SymContext &C, sym::SymRef Root) {
    std::vector<std::pair<sym::SymRef, bool>> Pending{{Root, false}};
    std::unordered_map<uint32_t, uint64_t> Nodes;
    llvm::SmallVector<uint32_t> Variables;
    C.collectVars(Root, Variables);
    Key Result;
    while (!Pending.empty()) {
      const auto [V, Ready] = Pending.back();
      Pending.pop_back();
      if (Nodes.contains(V.index()))
        continue;
      if (Nodes.size() >= limits::ir::kHighSymSimplifySynthesisMemoQueryNodes)
        return {};
      if (!Ready) {
        Pending.emplace_back(V, true);
        const auto Children = C.operands(V);
        for (auto I = Children.rbegin(); I != Children.rend(); ++I)
          if (!Nodes.contains(I->index()))
            Pending.emplace_back(*I, false);
        continue;
      }
      const auto &N = C.node(V);
      Result.push_back(uint64_t(N.Op));
      Result.push_back(C.width(V));
      if (C.isConst(V)) {
        const auto Value = C.constValue(V);
        Result.push_back(Value.getNumWords());
        Result.insert(Result.end(), Value.getRawData(),
                      Value.getRawData() + Value.getNumWords());
      } else if (C.isVar(V)) {
        Result.push_back(
            std::lower_bound(Variables.begin(), Variables.end(), C.varId(V)) -
            Variables.begin());
      } else {
        Result.push_back(N.Aux);
      }
      Result.push_back(C.operands(V).size());
      for (const auto Child : C.operands(V))
        Result.push_back(Nodes.at(Child.index()));
      Nodes.emplace(V.index(), Nodes.size());
    }
    return Result;
  }

  bool contains(const Key &K) {
    const std::lock_guard Lock(Mutex);
    return Unchanged.contains(K);
  }
  void remember(Key K) {
    const std::lock_guard Lock(Mutex);
    if (K.size() > limits::ir::kHighSymSimplifySynthesisMemoWords - Words)
      return;
    const auto Size = K.size();
    if (Unchanged.insert(std::move(K)).second)
      Words += Size;
  }
};

/// The width a HighIR size stands for, or zero when it is not one to measure.
uint32_t widthFromBytes(uint16_t Bytes) {
  const auto Bits = static_cast<uint32_t>(Bytes) * 8;
  return Bits <= ::neverd::limits::ir::kHighSymSimplifyMaxWidth ? Bits : 0;
}

/// The value a HighIR literal certainly denotes at \p Width, or nothing when
/// no reading of it is certainly right.  \p Have is the width the literal
/// itself was lifted at.
///
/// A literal keeps its value in a 64-bit field beside a size, and neither has
/// to agree with the expression around it.  Reading it narrower is exact — the
/// operator would take the value modulo its own width anyway.  Reading it
/// wider is exact only while zero- and sign-extension agree, which is what a
/// clear top bit says; anything else is a conversion HighIR left implicit, and
/// picking one of its meanings is how a rewrite silently becomes wrong.
///
/// Past 64 bits the field is itself narrower than the size written beside it,
/// so the same question is asked of bit 63.  There is no room in the record
/// for what lies above it, and a literal filling the field may equally be a
/// wider one that did not fit — which is why a wide all-ones stays opaque
/// rather than being taken for -1.
std::optional<llvm::APInt> literalAt(const HighExpr &E, uint32_t Have,
                                     uint32_t Width) {
  // Address identities cannot be round-tripped through an unannotated numeric
  // symbolic literal. Keep them opaque, including fragments and owned values.
  if ((E.ConstProvenance != ConstantAddressProvenance::Unknown &&
       E.ConstProvenance != ConstantAddressProvenance::Scalar) ||
      E.AddressOwnerVA != InvalidVA)
    return std::nullopt;
  const uint32_t Held = Have == 0 || Have > 64 ? 64 : Have;
  if (Width <= Held)
    return llvm::APInt(Width, E.ConstVal, /*isSigned=*/false,
                       /*implicitTrunc=*/true);
  if ((E.ConstVal >> (Held - 1)) != 0)
    return std::nullopt;
  return llvm::APInt(Width, E.ConstVal);
}

/// Width of \p E in bits, or zero when there is no saying what it is.
///
/// HighIR records a width in two places and neither is always filled in: a
/// type, which inference reaches only some expressions, and the size a
/// variable was lifted at, which every variable carries.  An operator has
/// whichever its operands have.  Reading all three is what lets this pass work
/// on the expressions type inference did not annotate, which is most of them.
///
/// Sizes are in bytes throughout, and a boolean is stored in one of them —
/// indistinguishable here from an eight-bit integer, which is why a comparison
/// never reaches the translation below.
uint32_t bitWidthOf(const ExprPtr &E) {
  llvm::SmallPtrSet<const HighExpr *, 8> Seen;
  const HighExpr *Current = E.get();
  while (Current) {
    if (!Seen.insert(Current).second)
      return 0;

    uint16_t Bytes = Current->Type ? Current->Type->Size : 0;
    if (Bytes == 0 && Current->Kind == ExprKind::Var)
      Bytes = Current->Var.Size;
    if (Bytes != 0)
      return widthFromBytes(Bytes);

    if (Current->Operands.empty() || (Current->Kind != ExprKind::BinOp &&
                                      Current->Kind != ExprKind::UnaryOp))
      return 0;
    Current = Current->Operands[0].get();
  }
  return 0;
}

/// The engine operator a binary HighIR operator stands for, if any.
///
/// Comparisons are handled separately below: HighIR stores their one-bit
/// result in a byte, which requires an explicit symbolic zero-extension.
enum class BinKind {
  None,
  Add,
  Sub,
  Mul,
  And,
  Or,
  Xor,
  Shl,
  LShr,
  AShr,
  UDiv,
  SDiv,
  URem,
  SRem
};

BinKind binKindOf(NdOp Op) {
  switch (Op) {
  case NdOp::INT_ADD:
    return BinKind::Add;
  case NdOp::INT_SUB:
    return BinKind::Sub;
  case NdOp::INT_MULT:
    return BinKind::Mul;
  case NdOp::INT_AND:
    return BinKind::And;
  case NdOp::INT_OR:
    return BinKind::Or;
  case NdOp::INT_XOR:
    return BinKind::Xor;
  case NdOp::INT_LEFT:
    return BinKind::Shl;
  case NdOp::INT_RIGHT:
    return BinKind::LShr;
  case NdOp::INT_ASHR:
    return BinKind::AShr;
  case NdOp::INT_DIV:
    return BinKind::UDiv;
  case NdOp::INT_SDIV:
    return BinKind::SDiv;
  case NdOp::INT_REM:
    return BinKind::URem;
  case NdOp::INT_SREM:
    return BinKind::SRem;
  default:
    return BinKind::None;
  }
}

bool readsLowIntegerPrefixes(NdOp Op) {
  return Op == NdOp::INT_ADD || Op == NdOp::INT_SUB || Op == NdOp::INT_MULT ||
         Op == NdOp::INT_AND || Op == NdOp::INT_OR || Op == NdOp::INT_XOR;
}

/// A conversion is numeric only when both sides explicitly describe integers.
/// Widening a C cast extends according to its source signedness; the target's
/// signedness only interprets the resulting bits. Machine extensions instead
/// specify their extension kind in the opcode.
bool isIntegerConversion(const ExprPtr &E) {
  if (!E || !E->Type || E->Type->Kind != NdTypeKind::Int ||
      !widthFromBytes(E->Type->Size) || E->Operands.size() != 1 ||
      !E->Operands[0] || !E->Operands[0]->Type ||
      E->Operands[0]->Type->Kind != NdTypeKind::Int ||
      !widthFromBytes(E->Operands[0]->Type->Size))
    return false;
  if (E->Kind == ExprKind::Cast)
    return E->CastTo && E->CastTo->Kind == NdTypeKind::Int &&
           E->CastTo->Size == E->Type->Size &&
           E->CastTo->IsSigned == E->Type->IsSigned;
  if (E->Kind == ExprKind::BitCast)
    return E->Type->Size == E->Operands[0]->Type->Size;
  return E->Kind == ExprKind::UnaryOp &&
         (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT) &&
         E->Type->Size >= E->Operands[0]->Type->Size;
}

bool isIntegerSlice(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Op != NdOp::SUBBYTES || !E->Type ||
      E->Type->Kind != NdTypeKind::Int || !widthFromBytes(E->Type->Size) ||
      E->Operands.size() != 2 || !E->Operands[0] || !E->Operands[0]->Type ||
      E->Operands[0]->Type->Kind != NdTypeKind::Int ||
      !widthFromBytes(E->Operands[0]->Type->Size) || !E->Operands[1] ||
      E->Operands[1]->Kind != ExprKind::Const)
    return false;
  const auto &Offset = E->Operands[1];
  return bitWidthOf(Offset) != 0 &&
         literalAt(*Offset, bitWidthOf(Offset), bitWidthOf(Offset)) &&
         Offset->ConstVal <= E->Operands[0]->Type->Size &&
         E->Type->Size <= E->Operands[0]->Type->Size - Offset->ConstVal;
}

bool isIntegerPredicate(NdOp Op) {
  switch (Op) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
    return true;
  default:
    return false;
  }
}

bool isBooleanBinary(NdOp Op) {
  return Op == NdOp::BOOL_AND || Op == NdOp::BOOL_OR || Op == NdOp::BOOL_XOR;
}

/// Rewriting arithmetic must not erase an observation or manufacture pointer
/// or unknown-value facts. Descendants are checked separately by the DAG walk.
bool isRewriteableNode(const ExprPtr &E) {
  if (!E || (E->Type && E->Type->Kind != NdTypeKind::Int) ||
      E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      E->IntrinsicId != Intrinsic::None || !E->IntrinsicOutputs.empty() ||
      E->IndirectTarget)
    return false;
  switch (E->Kind) {
  case ExprKind::Const:
  case ExprKind::Var:
    return E->Operands.empty();
  case ExprKind::Cast:
  case ExprKind::BitCast:
    return isIntegerConversion(E);
  case ExprKind::BinOp:
    if (E->Op == NdOp::SUBBYTES && !isIntegerSlice(E))
      return false;
    if (E->Op == NdOp::INT_DIV || E->Op == NdOp::INT_REM) {
      // A proved reciprocal rewrite can introduce ordinary division. A
      // nonzero literal divisor is total at this exact unsigned width;
      // rejecting it would discard an already proved, shorter expression.
      // Dynamic/zero divisors and signed overflow retain their boundaries.
      if (E->Operands.size() != 2 || !E->Operands[1] ||
          E->Operands[1]->Kind != ExprKind::Const)
        return false;
      const unsigned Width = bitWidthOf(E);
      const unsigned Have = bitWidthOf(E->Operands[1]);
      if (!Width || !Have)
        return false;
      const auto Divisor = literalAt(*E->Operands[1], Have, Width);
      return Divisor && !Divisor->isZero();
    }
    return E->Op != NdOp::INT_SDIV && E->Op != NdOp::INT_SREM &&
           E->Op != NdOp::ATOMIC_ADD && E->Op != NdOp::ATOMIC_XCHG &&
           E->Op != NdOp::ATOMIC_CMPXCHG;
  case ExprKind::UnaryOp:
    return (E->Op != NdOp::INT_ZEXT && E->Op != NdOp::INT_SEXT) ||
           isIntegerConversion(E);
  default:
    return false;
  }
}

template <typename WidthFn>
bool canTranslateOperands(const ExprPtr &E, const WidthFn &WidthOf) {
  const uint32_t Width = WidthOf(E);
  if (!Width)
    return false;
  if (isIntegerConversion(E) || isIntegerSlice(E))
    return true;
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT)
    return E->Operands.size() == 3 && E->Operands[0] && E->Operands[1] &&
           E->Operands[2] && WidthOf(E->Operands[0]) &&
           WidthOf(E->Operands[1]) == Width && WidthOf(E->Operands[2]) == Width;
  if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 && E->Operands[0] &&
      E->Operands[1]) {
    const uint32_t Left = WidthOf(E->Operands[0]);
    const uint32_t Right = WidthOf(E->Operands[1]);
    if (E->Op == NdOp::CONCAT)
      return Left && Right && Left + Right == Width;
    if (isBooleanBinary(E->Op))
      return Width == 8 && Left && Right;
    if (isIntegerPredicate(E->Op))
      return Width == 8 && Left && Left == Right;
  }
  if (E->Kind == ExprKind::UnaryOp && E->Operands.size() == 1 &&
      (E->Op == NdOp::BOOL_NOT || E->Op == NdOp::POPCOUNT))
    return (E->Op == NdOp::POPCOUNT || Width == 8) && WidthOf(E->Operands[0]);
  if (E->Kind == ExprKind::UnaryOp && E->Operands.size() == 1 &&
      (E->Op == NdOp::INT_NOT || E->Op == NdOp::INT_NEGATE ||
       E->Op == NdOp::INT_NEG2))
    return WidthOf(E->Operands[0]) == Width;
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      binKindOf(E->Op) == BinKind::None)
    return false;
  for (const auto &Operand : E->Operands) {
    if (!Operand)
      return false;
    const uint32_t Have = WidthOf(Operand);
    if (Have == Width)
      continue;
    if (Have > Width && readsLowIntegerPrefixes(E->Op) &&
        (Operand->Kind != ExprKind::Const || literalAt(*Operand, Have, Width)))
      continue;
    if (Operand->Kind != ExprKind::Const || Have == 0 || Have >= Width ||
        !literalAt(*Operand, Have, Width))
      return false;
  }
  return true;
}

/// Count the rendered tree without expanding shared subgraphs. Algebra may
/// discard or repeat any input, so an effect, unknown value, trapping operator,
/// or noninteger source excludes the complete root from this rewrite.
std::optional<size_t> expressionCost(const ExprPtr &Root) {
  struct Item {
    ExprPtr Expr;
    bool ChildrenReady = false;
  };
  llvm::SmallVector<Item, 64> Work{{Root, false}};
  std::unordered_map<const HighExpr *, size_t> Costs;
  HighExprSet Active;
  constexpr size_t Limit = std::numeric_limits<size_t>::max() / 2;
  while (!Work.empty()) {
    Item Current = Work.pop_back_val();
    const auto &E = Current.Expr;
    if (!E)
      return std::nullopt;
    if (Costs.count(E.get()))
      continue;
    if (!Current.ChildrenReady) {
      if (!Active.insert(E.get()).second || !isRewriteableNode(E))
        return std::nullopt;
      Work.push_back({E, true});
      for (auto It = E->Operands.rbegin(); It != E->Operands.rend(); ++It)
        Work.push_back({*It, false});
      continue;
    }
    Active.erase(E.get());
    size_t Cost = 1;
    for (const ExprPtr &Operand : E->Operands)
      Cost += std::min(Limit - Cost, Costs.at(Operand.get()));
    Costs.emplace(E.get(), Cost);
  }
  return Costs.at(Root.get());
}

using LocalIdentity = HighSourceLocalIdentity;
struct AvailableDefinition {
  ExprPtr Value;
  std::set<LocalIdentity> Dependencies;
  // A call's result was assigned to this source local. The local keeps that
  // captured value; its register spelling does not make it a later read of
  // the physical return register. This marker is never symbolically expanded.
  bool CapturedCallResult = false;
};
using AvailableDefinitions = std::map<LocalIdentity, AvailableDefinition>;

// Bound the keys and transitive inputs actually retained. A fresh write to
// an unread key needs no sweep, even in a long straight-line region.
struct DefinitionState {
  AvailableDefinitions Values;
  std::map<LocalIdentity, size_t> Readers;
  size_t Identities = 0;

  void clear() {
    Values.clear();
    Readers.clear();
    Identities = 0;
  }

  bool hasRoom(size_t Inputs) const {
    // The region may hold this many fully populated dependency sets. Each
    // sparse fact pays only for its key and the inputs it actually reads.
    constexpr size_t Capacity =
        size_t(
            limits::ir::
                kHighSymSimplifyStatementRegionsSimplifyDefinitionsSizeLimit) *
        (1 + limits::ir::kHighSymSimplifyDefinitionInputsSizeLimit);
    return 1 + Inputs <= Capacity - Identities;
  }

  void insert(const LocalIdentity &Key, AvailableDefinition Definition) {
    Identities += 1 + Definition.Dependencies.size();
    for (const auto &Input : Definition.Dependencies)
      ++Readers[Input];
    Values.emplace(Key, std::move(Definition));
  }

  AvailableDefinitions::iterator erase(AvailableDefinitions::iterator It) {
    const auto &Inputs = It->second.Dependencies;
    Identities -= 1 + Inputs.size();
    for (const auto &Input : Inputs) {
      auto Reader = Readers.find(Input);
      if (!--Reader->second)
        Readers.erase(Reader);
    }
    return Values.erase(It);
  }

  void forgetWrite(const LocalIdentity &Key) {
    if (auto It = Values.find(Key); It != Values.end())
      erase(It);
    if (!Readers.contains(Key))
      return;
    // Dependencies are transitive, so one sweep also retires indirect reads.
    for (auto It = Values.begin(); It != Values.end();) {
      if (It->second.Dependencies.contains(Key))
        It = erase(It);
      else
        ++It;
    }
  }
};

bool isScalarLocal(const ExprPtr &E) {
  return E && E->Kind == ExprKind::Var && isRewriteableNode(E) && E->Type &&
         E->Type->Kind == NdTypeKind::Int && widthFromBytes(E->Type->Size) &&
         E->Type->Size == E->Var.Size &&
         (E->Var.Kind == MedVar::Reg || E->Var.Kind == MedVar::Temp ||
          E->Var.Kind == MedVar::Param || E->Var.Kind == MedVar::Stack);
}

//===----------------------------------------------------------------------===//
// HighIR to the engine
//===----------------------------------------------------------------------===//

class Translator {
public:
  Translator(sym::SymContext &Ctx, const AvailableDefinitions &Definitions)
      : Ctx(Ctx), Definitions(Definitions) {}

  sym::SymRef in(const ExprPtr &E);
  void reuseProductViews(sym::SymRef Root);

  /// Rebuild a HighIR expression, or nothing when the result holds an operator
  /// with no HighIR spelling.  Unreachable as things stand — every candidate
  /// the solver builds is made of operators that came from here — but the
  /// alternative to checking is emitting something wrong.
  ExprPtr out(sym::SymRef R, uint32_t Width, bool ScalarLiterals);

  bool sawAnything() const { return !Sources.empty(); }

private:
  /// Stand an opaque input in front of \p E, so what surrounds it can still be
  /// measured.  One per node, so a subterm the obfuscator repeated stays the
  /// same input on both sides and cancels.
  sym::SymRef opaque(const ExprPtr &E, uint32_t Width) {
    std::string Name = "nd$" + std::to_string(Sources.size());
    sym::SymRef V = Ctx.mkVar(Name, Width);
    Sources.emplace(V.index(), E);
    return V;
  }

  /// An operand read at the width its operator works at, or nothing when
  /// there is no reading of it that is certainly right.
  ///
  /// HighIR sizes a literal by the machine operand it was lifted from, which
  /// is routinely narrower than the expression around it — `x * 2` holds a
  /// 64-bit `x` beside a 32-bit `2` — so a literal is widened when \c
  /// literalAt says the widening is exact.  Anything else — a wider literal,
  /// or a non-literal of the wrong width — is a conversion HighIR left
  /// implicit, and picking one of its meanings is how a rewrite silently
  /// becomes wrong.
  std::optional<sym::SymRef> operandAt(const ExprPtr &E, uint32_t Width,
                                       bool ReadLowPrefix);

  uint32_t widthOf(const ExprPtr &E) {
    auto Cached = Widths.find(E.get());
    if (Cached != Widths.end())
      return Cached->second;

    llvm::SmallVector<const HighExpr *, 8> Path;
    llvm::SmallPtrSet<const HighExpr *, 8> Seen;
    const HighExpr *Current = E.get();
    uint32_t Width = 0;
    while (Current) {
      Cached = Widths.find(Current);
      if (Cached != Widths.end()) {
        Width = Cached->second;
        break;
      }
      if (!Seen.insert(Current).second)
        break;
      Path.push_back(Current);

      uint16_t Bytes = Current->Type ? Current->Type->Size : 0;
      if (Bytes == 0 && Current->Kind == ExprKind::Var)
        Bytes = Current->Var.Size;
      if (Bytes != 0) {
        Width = widthFromBytes(Bytes);
        break;
      }
      if (Current->Operands.empty() || (Current->Kind != ExprKind::BinOp &&
                                        Current->Kind != ExprKind::UnaryOp))
        break;
      Current = Current->Operands[0].get();
    }
    for (const HighExpr *Node : Path)
      Widths.emplace(Node, Width);
    return Width;
  }

  sym::SymRef applyBinary(BinKind Kind, sym::SymRef A, sym::SymRef B);

  ExprPtr definitionFor(const ExprPtr &E) {
    if (!isScalarLocal(E))
      return nullptr;
    auto It = Definitions.find(highSourceLocalIdentity(E->Var));
    return It != Definitions.end() && !It->second.CapturedCallResult &&
                   widthOf(It->second.Value) == widthOf(E)
               ? It->second.Value
               : nullptr;
  }

  /// Formal integer parameter occurrences can select different low prefixes
  /// of the same incoming value. One unconstrained widest carrier preserves
  /// that relation without supplying values for its unknown upper bits.
  void prepareParameterViews(const ExprPtr &Root) {
    if (ParametersPrepared)
      return;
    ParametersPrepared = true;
    std::vector<ExprPtr> Work{Root};
    HighExprSet Seen;
    std::set<LocalIdentity> Conflicts;
    while (!Work.empty()) {
      auto E = Work.back();
      Work.pop_back();
      if (!E || !Seen.insert(E.get()).second)
        continue;
      if (ExprPtr Definition = definitionFor(E))
        Work.push_back(Definition);
      if (isScalarLocal(E) && E->Var.Kind == MedVar::Param &&
          E->Var.RenameTag < 0) {
        const auto Key = highSourceLocalIdentity(E->Var);
        if (!Conflicts.count(Key)) {
          auto It = ParameterViews.find(Key);
          if (It != ParameterViews.end() &&
              It->second->Var.TheArch != E->Var.TheArch) {
            ParameterViews.erase(It);
            Conflicts.insert(Key);
          } else if (It == ParameterViews.end() ||
                     widthOf(It->second) < widthOf(E)) {
            ParameterViews[Key] = E;
          }
        }
      }
      E->forEachChildExpr([&](const ExprPtr &Child) { Work.push_back(Child); });
    }
  }

  sym::SymContext &Ctx;
  const AvailableDefinitions &Definitions;
  bool ParametersPrepared = false;
  std::map<LocalIdentity, ExprPtr> ParameterViews;
  std::unordered_map<const HighExpr *, sym::SymRef> Memo;
  std::unordered_map<const HighExpr *, uint32_t> Widths;
  /// Engine variable node to the HighIR it stands for, for the way back.
  std::unordered_map<uint32_t, ExprPtr> Sources;
  std::unordered_map<uint32_t, ExprPtr> DefinitionViews;
};

std::optional<sym::SymRef>
Translator::operandAt(const ExprPtr &E, uint32_t Width, bool ReadLowPrefix) {
  const uint32_t Have = widthOf(E);
  if (Have == Width)
    return in(E);
  if (E->Kind != ExprKind::Const)
    return ReadLowPrefix && Have > Width
               ? std::optional<sym::SymRef>(Ctx.mkExtract(in(E), 0, Width))
               : std::nullopt;
  if (Have == 0 || (Have > Width && !ReadLowPrefix))
    return std::nullopt;
  std::optional<llvm::APInt> Val = literalAt(*E, Have, Width);
  if (!Val)
    return std::nullopt;
  return Ctx.mkConst(*Val);
}

sym::SymRef Translator::applyBinary(BinKind Kind, sym::SymRef A,
                                    sym::SymRef B) {
  switch (Kind) {
  case BinKind::Add:
    return Ctx.mkAdd(A, B);
  case BinKind::Sub:
    return Ctx.mkSub(A, B);
  case BinKind::Mul:
    return Ctx.mkMul(A, B);
  case BinKind::And:
    return Ctx.mkAnd(A, B);
  case BinKind::Or:
    return Ctx.mkOr(A, B);
  case BinKind::Xor:
    return Ctx.mkXor(A, B);
  case BinKind::Shl:
    return Ctx.mkShl(A, B);
  case BinKind::LShr:
    return Ctx.mkLShr(A, B);
  case BinKind::AShr:
    return Ctx.mkAShr(A, B);
  case BinKind::UDiv:
    return Ctx.mkUDiv(A, B);
  case BinKind::SDiv:
    return Ctx.mkSDiv(A, B);
  case BinKind::URem:
    return Ctx.mkURem(A, B);
  case BinKind::SRem:
    return Ctx.mkSRem(A, B);
  case BinKind::None:
    break;
  }
  llvm_unreachable("binKindOf returned an operator applyBinary does not know");
}

sym::SymRef Translator::in(const ExprPtr &E) {
  prepareParameterViews(E);
  auto Cached = Memo.find(E.get());
  if (Cached != Memo.end())
    return Cached->second;

  // HighIR copy propagation can turn thousands of straight-line assignments
  // into one expression.  Walk that DAG explicitly: a fixed recursion cutoff
  // avoids a stack overflow but arbitrarily hides every identity below it.
  // The symbolic engine's own deep simplifier is iterative for the same reason.
  struct WorkItem {
    ExprPtr Expr;
    bool ChildrenReady = false;
  };
  llvm::SmallVector<WorkItem, 64> Work{{E, false}};
  HighExprSet Active;

  while (!Work.empty()) {
    WorkItem Item = std::move(Work.back());
    Work.pop_back();
    const ExprPtr &Current = Item.Expr;

    Cached = Memo.find(Current.get());
    if (Cached != Memo.end()) {
      if (Item.ChildrenReady)
        Active.erase(Current.get());
      continue;
    }

    const uint32_t Width = widthOf(Current);
    if (!Item.ChildrenReady) {
      // HighIR is a DAG.  If malformed input nevertheless closes a cycle,
      // preserve that node opaquely rather than spinning the worklist forever.
      if (!Active.insert(Current.get()).second) {
        Memo.emplace(Current.get(), opaque(Current, Width ? Width : 64));
        continue;
      }

      Work.push_back({Current, true});
      llvm::SmallVector<ExprPtr, 2> Dependencies;
      if (ExprPtr Definition = definitionFor(Current)) {
        Dependencies.push_back(Definition);
      } else if (isIntegerConversion(Current) || isIntegerSlice(Current)) {
        Dependencies.push_back(Current->Operands[0]);
      } else if (Current->Kind == ExprKind::BinOp &&
                 Current->Op == NdOp::SELECT &&
                 canTranslateOperands(Current, [&](const ExprPtr &Operand) {
                   return widthOf(Operand);
                 })) {
        Dependencies.append(Current->Operands.begin(), Current->Operands.end());
      } else if (Width != 0 && Current->Kind == ExprKind::BinOp &&
                 (binKindOf(Current->Op) != BinKind::None ||
                  Current->Op == NdOp::CONCAT || isBooleanBinary(Current->Op) ||
                  isIntegerPredicate(Current->Op)) &&
                 Current->Operands.size() == 2) {
        for (const ExprPtr &Operand : Current->Operands)
          if (widthOf(Operand) != 0 &&
              (widthOf(Operand) == Width || Current->Op == NdOp::CONCAT ||
               (readsLowIntegerPrefixes(Current->Op) &&
                widthOf(Operand) > Width) ||
               isBooleanBinary(Current->Op) || isIntegerPredicate(Current->Op)))
            Dependencies.push_back(Operand);
      } else if (Width != 0 && Current->Kind == ExprKind::UnaryOp &&
                 (Current->Op == NdOp::INT_NOT ||
                  Current->Op == NdOp::INT_NEGATE ||
                  Current->Op == NdOp::INT_NEG2 ||
                  Current->Op == NdOp::BOOL_NOT ||
                  Current->Op == NdOp::POPCOUNT) &&
                 Current->Operands.size() == 1 &&
                 widthOf(Current->Operands[0]) &&
                 (widthOf(Current->Operands[0]) == Width ||
                  Current->Op == NdOp::BOOL_NOT ||
                  Current->Op == NdOp::POPCOUNT)) {
        Dependencies.push_back(Current->Operands[0]);
      }
      for (auto It = Dependencies.rbegin(); It != Dependencies.rend(); ++It)
        if (Memo.find(It->get()) == Memo.end())
          Work.push_back({*It, false});
      continue;
    }

    Active.erase(Current.get());
    sym::SymRef Result;
    // A node with no usable width cannot even be an input, because the engine
    // has nothing to give the placeholder.  Fall back to the widest word,
    // which keeps it opaque and keeps its identity.
    if (Width == 0) {
      Result = opaque(Current, 64);
      Memo.emplace(Current.get(), Result);
      continue;
    }

    switch (Current->Kind) {
    case ExprKind::Const: {
      std::optional<llvm::APInt> Val = literalAt(*Current, Width, Width);
      Result = Val ? Ctx.mkConst(*Val) : opaque(Current, Width);
      break;
    }

    case ExprKind::Var:
      if (ExprPtr Definition = definitionFor(Current)) {
        Result = in(Definition);
        // Reuse a still-available local when emitting its exact compound
        // value. Expanding that value for proof must not force repeated source
        // copies that hide a profitable rewrite. Definitions already enforce
        // width, alias, mutation and control-flow availability.
        if (Ctx.op(Result) != sym::SymOp::Const &&
            Ctx.op(Result) != sym::SymOp::Var)
          DefinitionViews.try_emplace(Result.index(), Current);
        if (Ctx.op(Result) == sym::SymOp::ZExt ||
            Ctx.op(Result) == sym::SymOp::SExt) {
          const auto Inner = Ctx.operand(Result, 0);
          if (Ctx.width(Inner) % 8 == 0 && Ctx.op(Inner) != sym::SymOp::Const &&
              Ctx.op(Inner) != sym::SymOp::Var) {
            auto View = std::make_shared<HighExpr>();
            View->Kind = ExprKind::Cast;
            View->Type = View->CastTo =
                NdType::makeInt(Ctx.width(Inner) / 8, false);
            View->Operands = {Current};
            DefinitionViews.try_emplace(Inner.index(), std::move(View));
          }
        }
        break;
      }
      // The pass runs after source renaming. Distinct SSA versions can now
      // denote the same mutable C local, while different unrenamed kinds
      // must remain distinct. Share the source-flow identity policy.
      {
        const auto Key = highSourceLocalIdentity(Current->Var);
        const auto [Kind, Id, Version, Offset] = Key;
        auto Parameter = ParameterViews.find(Key);
        const bool UseParameter =
            Parameter != ParameterViews.end() && isScalarLocal(Current) &&
            widthOf(Parameter->second) >= Width &&
            Parameter->second->Var.TheArch == Current->Var.TheArch;
        const auto &Source = UseParameter ? Parameter->second : Current;
        Result = Ctx.mkVar(
            "v" + std::to_string(Kind) + "_" + std::to_string(Id) + "_" +
                std::to_string(Version) + "_" + std::to_string(Offset),
            widthOf(Source));
        Sources.emplace(Result.index(), Source);
        if (widthOf(Source) > Width)
          Result = Ctx.mkExtract(Result, 0, Width);
      }
      break;

    case ExprKind::BinOp: {
      if (Current->Op == NdOp::SELECT &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        const auto Condition = in(Current->Operands[0]);
        Result =
            Ctx.mkIte(Ctx.mkNe(Condition, Ctx.mkZero(Ctx.width(Condition))),
                      in(Current->Operands[1]), in(Current->Operands[2]));
        break;
      }
      if (isBooleanBinary(Current->Op) &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        const auto A = in(Current->Operands[0]), B = in(Current->Operands[1]);
        const auto Left = Ctx.mkNe(A, Ctx.mkZero(Ctx.width(A)));
        const auto Right = Ctx.mkNe(B, Ctx.mkZero(Ctx.width(B)));
        auto Predicate = Current->Op == NdOp::BOOL_AND ? Ctx.mkAnd(Left, Right)
                         : Current->Op == NdOp::BOOL_OR
                             ? Ctx.mkOr(Left, Right)
                             : Ctx.mkXor(Left, Right);
        Result = Ctx.mkZExt(Predicate, Width);
        break;
      }
      if (isIntegerSlice(Current)) {
        Result = Ctx.mkExtract(in(Current->Operands[0]),
                               Current->Operands[1]->ConstVal * 8, Width);
        break;
      }
      if (Current->Op == NdOp::CONCAT && Current->Operands.size() == 2 &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        Result =
            Ctx.mkConcat(in(Current->Operands[0]), in(Current->Operands[1]));
        break;
      }
      if (isIntegerPredicate(Current->Op) && Current->Operands.size() == 2 &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        const sym::SymRef A = in(Current->Operands[0]);
        const sym::SymRef B = in(Current->Operands[1]);
        sym::SymRef Predicate;
        switch (Current->Op) {
        case NdOp::INT_EQUAL:
          Predicate = Ctx.mkEq(A, B);
          break;
        case NdOp::INT_NOTEQUAL:
          Predicate = Ctx.mkNe(A, B);
          break;
        case NdOp::INT_LESS:
          Predicate = Ctx.mkUlt(A, B);
          break;
        case NdOp::INT_SLESS:
          Predicate = Ctx.mkSlt(A, B);
          break;
        case NdOp::INT_LESSEQUAL:
          Predicate = Ctx.mkUle(A, B);
          break;
        case NdOp::INT_SLESSEQUAL:
          Predicate = Ctx.mkSle(A, B);
          break;
        case NdOp::INT_CARRY:
          Predicate = Ctx.mkUlt(Ctx.mkAdd(A, B), A);
          break;
        default:
          llvm_unreachable("non-predicate entered predicate translation");
        }
        Result = Ctx.mkZExt(Predicate, Width);
        break;
      }
      BinKind Kind = binKindOf(Current->Op);
      if (Kind == BinKind::None || Current->Operands.size() != 2) {
        Result = opaque(Current, Width);
        break;
      }
      const bool ReadLowPrefix = readsLowIntegerPrefixes(Current->Op);
      std::optional<sym::SymRef> Lhs =
          operandAt(Current->Operands[0], Width, ReadLowPrefix);
      std::optional<sym::SymRef> Rhs =
          operandAt(Current->Operands[1], Width, ReadLowPrefix);
      if (!Lhs || !Rhs) {
        Result = opaque(Current, Width);
        break;
      }
      Result = applyBinary(Kind, *Lhs, *Rhs);
      break;
    }

    case ExprKind::Cast:
    case ExprKind::BitCast: {
      if (!isIntegerConversion(Current)) {
        Result = opaque(Current, Width);
        break;
      }
      sym::SymRef Operand = in(Current->Operands[0]);
      if (Ctx.width(Operand) >= Width)
        Result = Ctx.mkExtract(Operand, 0, Width);
      else if (Current->Operands[0]->Type->IsSigned)
        Result = Ctx.mkSExt(Operand, Width);
      else
        Result = Ctx.mkZExt(Operand, Width);
      break;
    }

    case ExprKind::UnaryOp: {
      if (Current->Op == NdOp::POPCOUNT &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        Result = Ctx.mkZExtOrTrunc(
            sym::evaluatePopulationCount(Ctx, in(Current->Operands[0])), Width);
        break;
      }
      if (Current->Op == NdOp::BOOL_NOT &&
          canTranslateOperands(Current, [&](const ExprPtr &Operand) {
            return widthOf(Operand);
          })) {
        const auto Operand = in(Current->Operands[0]);
        Result = Ctx.mkZExt(Ctx.mkEq(Operand, Ctx.mkZero(Ctx.width(Operand))),
                            Width);
        break;
      }
      if (isIntegerConversion(Current)) {
        sym::SymRef Operand = in(Current->Operands[0]);
        Result = Current->Op == NdOp::INT_SEXT ? Ctx.mkSExt(Operand, Width)
                                               : Ctx.mkZExt(Operand, Width);
        break;
      }
      bool Complement =
          Current->Op == NdOp::INT_NOT || Current->Op == NdOp::INT_NEGATE;
      bool Negate = Current->Op == NdOp::INT_NEG2;
      if ((!Complement && !Negate) || Current->Operands.size() != 1 ||
          widthOf(Current->Operands[0]) != Width) {
        Result = opaque(Current, Width);
        break;
      }
      sym::SymRef Operand = in(Current->Operands[0]);
      Result = Complement ? Ctx.mkNot(Operand) : Ctx.mkNeg(Operand);
      break;
    }

    default:
      Result = opaque(Current, Width);
      break;
    }

    Memo.emplace(Current.get(), Result);
  }

  Cached = Memo.find(E.get());
  assert(Cached != Memo.end() && "iterative HighIR translation lost its root");
  return Cached->second;
}

//===----------------------------------------------------------------------===//
// The engine back to HighIR
//===----------------------------------------------------------------------===//

/// The HighIR literal denoting \p Val at \p Bytes bytes, or nothing when
/// HighIR has no way to say it.
///
/// A literal keeps its value in a sixty-four bit field whatever size stands
/// beside it, so a wider value the engine derived has to be spelled some other
/// way or not at all.  Writing the low half down would be a shorter expression
/// computing something else, which is the one thing a rewrite may never be.
///
/// Negation and complement are the two other spellings, and between them they
/// cover what measuring a wide word actually produces: a small negative and a
/// high run of ones each leave a magnitude that fits.  Negation is tried first
/// because `-1` is what a reader expects where `~0` would also do.
ExprPtr literalExpr(const llvm::APInt &Val, uint16_t Bytes,
                    bool ScalarLiterals) {
  const auto Provenance = ScalarLiterals ? ConstantAddressProvenance::Scalar
                                         : ConstantAddressProvenance::Unknown;
  auto Payload = [&](uint64_t Value) -> ExprPtr {
    // A wide HighIR literal cannot distinguish a positive 64-bit payload
    // with bit 63 set from a truncated wider value. Preserve the explicit
    // zero extension so a surrounding region can read this value exactly.
    if (Bytes > 8 && (Value >> 63) != 0) {
      auto Extended = HighExpr::makeUnary(
          NdOp::INT_ZEXT, HighExpr::makeConst(Value, 8, Provenance));
      Extended->Type = NdType::makeInt(Bytes, false);
      return Extended;
    }
    return HighExpr::makeConst(Value, Bytes, Provenance);
  };
  if (std::optional<uint64_t> Direct = Val.tryZExtValue())
    return Payload(*Direct);
  if (std::optional<uint64_t> Magnitude = (-Val).tryZExtValue())
    return HighExpr::makeUnary(NdOp::INT_NEG2, Payload(*Magnitude));
  if (std::optional<uint64_t> Complement = (~Val).tryZExtValue())
    return HighExpr::makeUnary(NdOp::INT_NOT, Payload(*Complement));
  return nullptr;
}

// Reconstruct only a complete eight-bit parity. The existing exact reducer
// must prove its XOR difference constant; repeated or missing bits stay.
std::pair<sym::SymRef, bool> lowByteParityInput(sym::SymContext &Ctx,
                                                sym::SymRef Root) {
  const auto Op = Ctx.op(Root);
  const bool MaskedLowBit = Op == sym::SymOp::And &&
                            std::any_of(Ctx.operands(Root).begin(),
                                        Ctx.operands(Root).end(), [&](auto V) {
                                          const auto K = Ctx.asConst(V);
                                          return K && K->isOne();
                                        });
  if (Op != sym::SymOp::Xor && !MaskedLowBit &&
      !(Op == sym::SymOp::Add && Ctx.width(Root) == 1))
    return {};
  if (Ctx.width(Root) != 1) {
    const auto Upper = Ctx.constantWindow(Root, 1, Ctx.width(Root) - 1);
    if (!Upper || !Upper->isZero())
      return {};
  }
  const auto Low = Ctx.mkExtract(Root, 0, 1);
  // Addition and XOR are identical in a one-bit result. In particular, this
  // covers the low bit of the population-count sum emitted by the lifter.
  if (Ctx.op(Low) != sym::SymOp::Xor && Ctx.op(Low) != sym::SymOp::Add)
    return {};
  const auto Borrowed = Ctx.operands(Low);
  const llvm::SmallVector<sym::SymRef, 8> Terms(Borrowed.begin(),
                                                Borrowed.end());
  for (const auto Term : Terms) {
    if (Ctx.op(Term) != sym::SymOp::Extract || Ctx.width(Term) != 1)
      continue;
    auto Source = Ctx.operand(Term, 0);
    auto Bit = Ctx.node(Term).Aux;
    if (Ctx.op(Source) == sym::SymOp::LShr ||
        Ctx.op(Source) == sym::SymOp::AShr) {
      const auto Shift = Ctx.asConst(Ctx.operand(Source, 1));
      if (!Shift || Shift->uge(Ctx.width(Source)) ||
          Bit >= Ctx.width(Source) - Shift->getZExtValue())
        continue;
      Bit += Shift->getZExtValue();
      Source = Ctx.operand(Source, 0);
    }
    if (Bit != 7)
      continue;
    const auto Byte = Ctx.mkExtract(Source, 0, 8);
    llvm::SmallVector<sym::SymRef, 8> Bits;
    for (unsigned Bit = 0; Bit < 8; ++Bit)
      Bits.push_back(Ctx.mkExtract(Byte, Bit, 1));
    const auto Difference = Ctx.mkXor(Ctx.mkXor(Bits), Low);
    sym::MBAOptions Options;
    Options.MaxWork = limits::ir::kHighSymSimplifySimplifyOneMaxWork;
    const auto Proof = sym::simplifyMBADeep(Ctx, Difference, Options);
    if (Proof.Changed && Proof.Evidence != sym::MBAEvidence::Derivation)
      continue;
    if (const auto Constant = Ctx.asConst(Proof.Expr))
      return {Byte, !Constant->isZero()};
  }
  return {};
}

// A bitwise operation on equally placed fields can be evaluated on their
// whole words, then narrowed once. This gives a signed sub-byte field a
// source spelling even when the engine pushed extraction through XOR/AND/OR.
struct SourceBitField {
  sym::SymRef Word;
  unsigned Low, Bits;
};

std::optional<SourceBitField> sourceBitField(sym::SymContext &Ctx,
                                             sym::SymRef Field) {
  const unsigned Bits = Ctx.width(Field);
  if (Bits >= 8)
    return std::nullopt;
  auto Piece = [&](sym::SymRef R) -> std::optional<SourceBitField> {
    const auto Op = Ctx.op(R);
    if (Op == sym::SymOp::Extract) {
      const auto Word = Ctx.operand(R, 0);
      if (Ctx.width(Word) % 8 == 0)
        return SourceBitField{Word, unsigned(Ctx.node(R).Aux), Bits};
      return std::nullopt;
    }
    const bool Packed = Op == sym::SymOp::Concat && Ctx.numOperands(R) == 2 &&
                        Ctx.isConst(Ctx.operand(R, 1));
    if (Op != sym::SymOp::ZExt && !Packed)
      return std::nullopt;
    // An extension or packed literal strictly reduces the field width on
    // descent. Assemble its low bits using only whole-byte operations.
    auto Part = sourceBitField(Ctx, Ctx.operand(R, 0));
    if (!Part)
      return std::nullopt;
    auto Word = Part->Word;
    const auto W = Ctx.width(Word);
    if (Part->Low)
      Word = Ctx.mkLShr(Word, Ctx.mkConst(W, Part->Low));
    if (Packed) {
      const auto Low = Ctx.operand(R, 1);
      Word = Ctx.mkShl(Word, Ctx.mkConst(W, Ctx.width(Low)));
      Word = Ctx.mkOr(Word, Ctx.mkConst(Ctx.constValue(Low).zext(W)));
    } else {
      Word = Ctx.mkAnd(Word,
                       Ctx.mkConst(llvm::APInt::getLowBitsSet(W, Part->Bits)));
    }
    return SourceBitField{Word, 0, Bits};
  };
  const auto Op = Ctx.op(Field);
  if (Op != sym::SymOp::Xor && Op != sym::SymOp::And && Op != sym::SymOp::Or)
    return Piece(Field);
  llvm::SmallVector<sym::SymRef, 4> Words;
  llvm::SmallVector<sym::SymRef, 4> Terms(Ctx.operands(Field));
  const auto First = Piece(Terms.front());
  if (!First)
    return std::nullopt;
  Words.push_back(First->Word);
  for (auto V : llvm::drop_begin(Terms)) {
    const auto Part = Piece(V);
    if (!Part || Part->Low != First->Low ||
        Ctx.width(Part->Word) != Ctx.width(First->Word))
      return std::nullopt;
    Words.push_back(Part->Word);
  }
  return SourceBitField{Ctx.rebuild(Field, Words), First->Low, Bits};
}

// A source integer has a whole-byte width. For the source of an extract,
// keep a native unsigned word congruent to each packed value modulo its bit
// width. Addition and bitwise operations preserve that congruence. Zero
// extension and the low operand of a concatenation make padding observable.
ExprPtr packedExtractWord(sym::SymContext &Ctx, sym::SymRef Root,
                          const std::unordered_map<uint32_t, ExprPtr> &Built,
                          llvm::DenseMap<uint32_t, ExprPtr> &Words,
                          bool ScalarLiterals) {
  using sym::SymOp;
  auto Literal = [](uint64_t N) {
    return HighExpr::makeConst(N, 8, ConstantAddressProvenance::Scalar);
  };
  auto Binary = [](NdOp O, ExprPtr L, ExprPtr V) {
    auto E = HighExpr::makeBinop(O, std::move(L), std::move(V));
    E->Type = NdType::makeInt(8, false);
    return E;
  };
  auto Clip = [&](ExprPtr V, unsigned Bits) {
    return Binary(NdOp::INT_AND, std::move(V),
                  Literal(llvm::maskTrailingOnes<uint64_t>(Bits)));
  };
  auto Assemble = [&](sym::SymRef R) -> ExprPtr {
    const auto Op = Ctx.op(R);
    if (Op == SymOp::Const)
      return literalExpr(Ctx.constValue(R), 8, ScalarLiterals);
    const auto Args = Ctx.operands(R);
    if (Args.empty())
      return nullptr;
    auto Word = Words.lookup(Args.front().index());
    if (!Word)
      return nullptr;
    if (Op == SymOp::Extract) {
      const auto Low = Ctx.node(R).Aux;
      return Low ? Binary(NdOp::INT_RIGHT, Word, Literal(Low)) : Word;
    }
    if (Op == SymOp::ZExt || Op == SymOp::SExt) {
      const unsigned Bits = Ctx.width(Args.front());
      auto Low = Clip(Word, Bits);
      if (Op == SymOp::ZExt)
        return Low;
      const auto Sign = Literal(uint64_t{1} << (Bits - 1));
      return Binary(NdOp::INT_SUB, Binary(NdOp::INT_XOR, Low, Sign), Sign);
    }
    NdOp Operation;
    switch (Op) {
    case SymOp::Add:
      Operation = NdOp::INT_ADD;
      break;
    case SymOp::Mul:
      Operation = NdOp::INT_MULT;
      break;
    case SymOp::And:
      Operation = NdOp::INT_AND;
      break;
    case SymOp::Or:
      Operation = NdOp::INT_OR;
      break;
    case SymOp::Xor:
      Operation = NdOp::INT_XOR;
      break;
    case SymOp::Concat:
      Operation = NdOp::INT_OR;
      break;
    default:
      return nullptr;
    }
    for (auto Part : llvm::drop_begin(Args)) {
      auto Right = Words.lookup(Part.index());
      if (!Right)
        return nullptr;
      if (Op == SymOp::Concat) {
        Word = Binary(NdOp::INT_LEFT, Word, Literal(Ctx.width(Part)));
        Right = Clip(Right, Ctx.width(Part));
      }
      Word = Binary(Operation, std::move(Word), std::move(Right));
    }
    return Word;
  };
  llvm::SmallVector<std::pair<sym::SymRef, bool>, 16> Work{{Root, false}};
  while (!Work.empty()) {
    const auto [R, Ready] = Work.pop_back_val();
    if (Words.contains(R.index()))
      continue;
    const unsigned Bits = Ctx.width(R);
    ExprPtr Word;
    const bool NativeWidth = Bits == 1 || Bits % 8 == 0;
    const auto Native = NativeWidth ? Built.find(R.index()) : Built.end();
    if (Bits <= 64 && Native != Built.end() && Native->second) {
      Word = std::make_shared<HighExpr>();
      Word->Kind = ExprKind::Cast;
      Word->Type = Word->CastTo = NdType::makeInt(8, false);
      Word->Operands = {Native->second};
    } else if (Bits < 64 && Bits % 8 &&
               (Bits != 1 || Ctx.op(R) == SymOp::Extract)) {
      // A one-bit extract may have no standalone source spelling. Its
      // enclosing packed word can read the bit from an unsigned carrier.
      if (!Ready) {
        Work.emplace_back(R, true);
        for (auto Child : Ctx.operands(R))
          Work.emplace_back(Child, false);
        continue;
      }
      Word = Assemble(R);
    }
    Words.try_emplace(R.index(), std::move(Word));
  }
  return Words.lookup(Root.index());
}

// A reduced power can still print larger if each occurrence of its base
// expands a new Boolean spelling of a live word. Restore exact local views
// before pricing the result, never by discounting repeated DAG edges.
void Translator::reuseProductViews(sym::SymRef Root) {
  using sym::SymOp;
  auto Arithmetic = [&](auto V) {
    return Ctx.op(V) == SymOp::Add || Ctx.op(V) == SymOp::Mul;
  };
  if (DefinitionViews.empty() || !Arithmetic(Root))
    return;

  llvm::SmallVector<sym::SymRef> Pending{Root}, Factors;
  llvm::SmallDenseSet<uint32_t> Seen;
  size_t Left = limits::ir::kHighSymSimplifyDefinitionInputsCostLimit;
  bool Repeated = false;
  while (!Pending.empty()) {
    const auto V = Pending.pop_back_val();
    if (!Seen.insert(V.index()).second)
      continue;
    const auto Args = Ctx.operands(V);
    if (Args.size() >= Left)
      return;
    Left -= 1 + Args.size();
    for (auto Arg : Args) {
      if (Arithmetic(Arg))
        Pending.push_back(Arg);
      else if (Ctx.op(V) == SymOp::Mul && sym::isBitwise(Ctx.op(Arg)) &&
               !DefinitionViews.contains(Arg.index())) {
        if (Seen.insert(Arg.index()).second)
          Factors.push_back(Arg);
        else
          Repeated = true;
      }
    }
  }
  if (!Repeated || DefinitionViews.size() >= Left)
    return;

  // These are the exact views recorded by in(), including the low part of
  // an extension. Do not search outside the already-checked live definitions.
  Left -= DefinitionViews.size();
  for (const auto &[Index, View] : DefinitionViews) {
    const sym::SymRef V(Index);
    if (Ctx.width(V) == Ctx.width(Root) && sym::isBitwise(Ctx.op(V)))
      Pending.push_back(V);
  }
  if (Pending.empty())
    return;

  // SymRef indices put operands before users. Only order these words and
  // their gates, not the context's discarded synthesis candidates.
  Pending.append(Factors.begin(), Factors.end());
  std::map<uint32_t, uint64_t> Columns;
  while (!Pending.empty()) {
    const auto V = Pending.pop_back_val();
    if (!Columns.try_emplace(V.index()).second)
      continue;
    const auto Args = sym::isBitwise(Ctx.op(V)) ? Ctx.operands(V)
                                                : llvm::ArrayRef<sym::SymRef>{};
    if (Args.size() >= Left / 2)
      return;
    Left -= 2 * (1 + Args.size()); // Discovery and evaluation.
    for (auto Arg : Args)
      Pending.push_back(Arg);
  }
  // Each column covers every assignment at each bit position. Casts,
  // shifts and other non-Boolean words are independent inputs.
  const unsigned Axes = llvm::Log2_32(std::numeric_limits<uint64_t>::digits);
  unsigned Inputs = 0;
  std::unordered_map<uint64_t, uint32_t> Names;
  for (auto &[Index, Bits] : Columns) {
    const sym::SymRef V(Index);
    const auto Op = Ctx.op(V);
    if (!sym::isBitwise(Op)) {
      if (Inputs == Axes)
        return;
      Bits = sym::atomTruthTable(Inputs++, Axes).packed();
      continue;
    }
    Bits = Op == SymOp::And ? ~uint64_t(0) : 0;
    for (auto Arg : Ctx.operands(V)) {
      const auto Child = Columns.at(Arg.index());
      if (Op == SymOp::And)
        Bits &= Child;
      else if (Op == SymOp::Or)
        Bits |= Child;
      else if (Op == SymOp::Xor)
        Bits ^= Child;
      else
        Bits = ~Child;
    }
    if (DefinitionViews.contains(Index))
      Names.try_emplace(Bits, Index);
  }
  for (auto V : Factors)
    if (auto It = Names.find(Columns.at(V.index())); It != Names.end())
      DefinitionViews.emplace(V.index(), DefinitionViews.at(It->second));
}

ExprPtr Translator::out(sym::SymRef R, uint32_t /*Width*/,
                        bool ScalarLiterals) {
  struct WorkItem {
    sym::SymRef Ref;
    bool ChildrenReady = false;
  };
  llvm::SmallVector<WorkItem, 64> Work{{R, false}};
  std::unordered_map<uint32_t, ExprPtr> Built;
  llvm::DenseMap<uint32_t, ExprPtr> PackedWords;
  std::unordered_set<uint32_t> Active;
  std::unordered_map<uint32_t, std::pair<sym::SymRef, bool>> ParityInputs;

  while (!Work.empty()) {
    WorkItem Item = Work.pop_back_val();
    const uint32_t Index = Item.Ref.index();
    if (Built.find(Index) != Built.end()) {
      if (Item.ChildrenReady)
        Active.erase(Index);
      continue;
    }

    if (auto Alias = DefinitionViews.find(Index);
        Alias != DefinitionViews.end()) {
      Built.emplace(Index, Alias->second);
      continue;
    }

    std::optional<SourceBitField> Field;
    if (Ctx.width(Item.Ref) % 8 == 0 && (Ctx.op(Item.Ref) == sym::SymOp::ZExt ||
                                         Ctx.op(Item.Ref) == sym::SymOp::SExt))
      Field = sourceBitField(Ctx, Ctx.operand(Item.Ref, 0));
    // The source language stores integer fields in whole bytes. Lift a packed
    // high field above a literal into that whole-byte carrier before shifting.
    sym::SymRef PackedHigh, LowLiteral;
    if (Ctx.op(Item.Ref) == sym::SymOp::Concat &&
        Ctx.numOperands(Item.Ref) == 2) {
      const auto High = Ctx.operand(Item.Ref, 0),
                 Low = Ctx.operand(Item.Ref, 1);
      if (Ctx.op(High) == sym::SymOp::Extract && Ctx.node(High).Aux == 0 &&
          Ctx.width(High) == 1 && Ctx.isConst(Low) &&
          Ctx.width(Ctx.operand(High, 0)) == Ctx.width(Item.Ref)) {
        PackedHigh = Ctx.operand(High, 0);
        LowLiteral = Low;
      } else if (Ctx.isConst(Low) && Ctx.width(High) < 8 &&
                 Ctx.width(Item.Ref) % 8 == 0) {
        PackedHigh = Ctx.mkZExt(High, Ctx.width(Item.Ref));
        LowLiteral = Low;
      } else if (Ctx.isConst(Low) && Ctx.width(Item.Ref) <= 64 &&
                 Ctx.width(Item.Ref) % 8 == 0 && Ctx.width(High) % 8 != 0) {
        PackedHigh = High;
        LowLiteral = Low;
      }
    }
    if (!Item.ChildrenReady)
      if (const auto Parity = lowByteParityInput(Ctx, Item.Ref); Parity.first)
        ParityInputs.emplace(Index, Parity);
    const auto Parity = ParityInputs.find(Index);

    if (!Item.ChildrenReady) {
      if (!Active.insert(Index).second) {
        Built.emplace(Index, nullptr);
        continue;
      }
      Work.push_back({Item.Ref, true});
      if (Parity != ParityInputs.end()) {
        if (!Built.contains(Parity->second.first.index()))
          Work.push_back({Parity->second.first, false});
        continue;
      }
      if (PackedHigh) {
        if (!Built.contains(PackedHigh.index()))
          Work.push_back({PackedHigh, false});
        continue;
      }
      if (Field) {
        if (!Built.contains(Field->Word.index()))
          Work.push_back({Field->Word, false});
        continue;
      }
      const auto Operands = Ctx.operands(Item.Ref);
      for (auto It = Operands.rbegin(); It != Operands.rend(); ++It)
        if (Built.find(It->index()) == Built.end())
          Work.push_back({*It, false});
      continue;
    }

    Active.erase(Index);
    const uint32_t NodeWidth = Ctx.width(Item.Ref);
    if (NodeWidth == 0 || (NodeWidth != 1 && NodeWidth % 8 != 0)) {
      Built.emplace(Index, nullptr);
      continue;
    }
    const auto ByteSize = static_cast<uint16_t>((NodeWidth + 7) / 8);
    if (NodeWidth == 1 && Ctx.op(Item.Ref) != sym::SymOp::Const &&
        Ctx.op(Item.Ref) != sym::SymOp::Var &&
        Ctx.op(Item.Ref) != sym::SymOp::Add &&
        Ctx.op(Item.Ref) != sym::SymOp::Mul &&
        Ctx.op(Item.Ref) != sym::SymOp::And &&
        Ctx.op(Item.Ref) != sym::SymOp::Or &&
        Ctx.op(Item.Ref) != sym::SymOp::Xor &&
        Ctx.op(Item.Ref) != sym::SymOp::Not &&
        Ctx.op(Item.Ref) != sym::SymOp::Ite &&
        !sym::isPredicate(Ctx.op(Item.Ref))) {
      Built.emplace(Index, nullptr);
      continue;
    }

    auto get = [&](sym::SymRef Child) -> ExprPtr {
      auto It = Built.find(Child.index());
      assert(It != Built.end() && "iterative HighIR rebuild lost an operand");
      return It == Built.end() ? nullptr : It->second;
    };
    if (Parity != ParityInputs.end()) {
      const auto Byte = get(Parity->second.first);
      ExprPtr Result;
      if (Byte) {
        auto Count = HighExpr::makeUnary(NdOp::POPCOUNT, Byte);
        Count->Type = NdType::makeInt(ByteSize, false);
        Result = HighExpr::makeBinop(NdOp::INT_AND, std::move(Count),
                                     HighExpr::makeConst(1, ByteSize));
        Result->Type = NdType::makeInt(ByteSize, false);
        if (Parity->second.second) {
          Result = HighExpr::makeBinop(NdOp::INT_XOR, std::move(Result),
                                       HighExpr::makeConst(1, ByteSize));
          Result->Type = NdType::makeInt(ByteSize, false);
        }
      }
      Built.emplace(Index, std::move(Result));
      continue;
    }
    auto binop = [&](NdOp Op, llvm::ArrayRef<sym::SymRef> Operands) -> ExprPtr {
      if (Operands.empty())
        return nullptr;
      ExprPtr Acc = get(Operands[0]);
      for (size_t I = 1; I < Operands.size() && Acc; ++I) {
        ExprPtr Rhs = get(Operands[I]);
        Acc = Rhs ? HighExpr::makeBinop(Op, Acc, Rhs) : nullptr;
      }
      return Acc;
    };

    ExprPtr Result;
    switch (Ctx.op(Item.Ref)) {
    case sym::SymOp::Const:
      // Null when the value is one HighIR cannot write at all, which abandons
      // the rewrite rather than recording a truncation of it.
      Result = literalExpr(Ctx.constValue(Item.Ref), ByteSize, ScalarLiterals);
      break;

    case sym::SymOp::Var: {
      auto It = Sources.find(Index);
      // Every variable in the result came from the way in, so a miss would mean
      // the solver invented one — which only its placeholders are, and those
      // are substituted away before it returns.
      Result = It == Sources.end() ? nullptr : It->second;
      break;
    }

    case sym::SymOp::Add: {
      if (NodeWidth == 1) {
        Result = binop(NdOp::BOOL_XOR, Ctx.operands(Item.Ref));
        break;
      }
      // A sum whose term carries a negative coefficient reads far better as a
      // subtraction, and the C backend has no other way to be told so.  For
      // the same reason a constant term comes last, a negative one subtracted:
      // `p - 8` rather than `-8 + p`.
      llvm::SmallVector<sym::SymRef, 8> Plus, Minus, Constants;
      for (sym::SymRef Term : Ctx.operands(Item.Ref)) {
        // An available definition is rebuilt as its source local above,
        // without visiting its symbolic children. Keep that complete spelling
        // instead of trying to extract an unbuilt child from a negated term.
        if (!DefinitionViews.count(Term.index()) &&
            Ctx.op(Term) == sym::SymOp::Mul) {
          llvm::ArrayRef<sym::SymRef> Factors = Ctx.operands(Term);
          if (Factors.size() == 2 && Ctx.isConst(Factors[0]) &&
              Ctx.constValue(Factors[0]).isAllOnes()) {
            Minus.push_back(Factors[1]);
            continue;
          }
        }
        (Ctx.isConst(Term) ? Constants : Plus).push_back(Term);
      }
      const ExprPtr Zero = HighExpr::makeConst(
          0, ByteSize,
          ScalarLiterals ? ConstantAddressProvenance::Scalar
                         : ConstantAddressProvenance::Unknown);
      // The sum keeps the type its first term in canonical order gave it,
      // whichever term now leads.
      ExprPtr First = !Constants.empty() ? get(Constants.front())
                      : !Plus.empty()    ? get(Plus.front())
                                         : Zero;
      const TypeRef SumType = First ? First->Type : nullptr;
      auto Combine = [&](NdOp Op, ExprPtr Lhs, ExprPtr Rhs) -> ExprPtr {
        if (!Lhs || !Rhs)
          return nullptr;
        ExprPtr Node = HighExpr::makeBinop(Op, Lhs, Rhs);
        if (SumType)
          Node->Type = SumType;
        return Node;
      };
      // A sum of nothing but constants and negated terms starts with them.
      if (Plus.empty()) {
        Plus = Constants;
        Constants.clear();
      }

      ExprPtr Acc = Plus.empty() ? Zero : get(Plus.front());
      for (size_t I = 1; I < Plus.size(); ++I)
        Acc = Combine(NdOp::INT_ADD, Acc, get(Plus[I]));
      for (sym::SymRef Term : Minus)
        Acc = Combine(NdOp::INT_SUB, Acc, get(Term));
      for (sym::SymRef Term : Constants) {
        const llvm::APInt Value = Ctx.constValue(Term);
        if (Value.isNegative() && !Value.isMinSignedValue())
          Acc = Combine(NdOp::INT_SUB, Acc,
                        literalExpr(-Value, ByteSize, ScalarLiterals));
        else
          Acc = Combine(NdOp::INT_ADD, Acc, get(Term));
      }
      Result = Acc;
      break;
    }

    case sym::SymOp::Mul: {
      if (NodeWidth == 1) {
        Result = binop(NdOp::BOOL_AND, Ctx.operands(Item.Ref));
        break;
      }
      // The engine stores negation as a product with all-ones.  Emitting that
      // literally gives `-1 * x`, where every reader wants `-x`.
      llvm::ArrayRef<sym::SymRef> Factors = Ctx.operands(Item.Ref);
      if (Factors.size() == 2 && Ctx.isConst(Factors[0]) &&
          Ctx.constValue(Factors[0]).isAllOnes()) {
        ExprPtr Operand = get(Factors[1]);
        Result =
            Operand ? HighExpr::makeUnary(NdOp::INT_NEG2, Operand) : nullptr;
      } else {
        Result = binop(NdOp::INT_MULT, Factors);
      }
      break;
    }
    case sym::SymOp::And:
      Result = binop(NodeWidth == 1 ? NdOp::BOOL_AND : NdOp::INT_AND,
                     Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::Or:
      Result = binop(NodeWidth == 1 ? NdOp::BOOL_OR : NdOp::INT_OR,
                     Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::Xor:
      Result = binop(NodeWidth == 1 ? NdOp::BOOL_XOR : NdOp::INT_XOR,
                     Ctx.operands(Item.Ref));
      break;

    case sym::SymOp::Not: {
      ExprPtr Operand = get(Ctx.operand(Item.Ref, 0));
      // The complement of a comparison is a comparison. Spell it directly: a
      // source reader expects `x != y`, not `!(x == y)`.
      if (NodeWidth == 1 && Operand && Operand->Kind == ExprKind::BinOp &&
          Operand->Operands.size() == 2) {
        std::optional<NdOp> Negated;
        bool Swap = true;
        switch (Operand->Op) {
        case NdOp::INT_EQUAL:
          Negated = NdOp::INT_NOTEQUAL;
          Swap = false;
          break;
        case NdOp::INT_LESS:
          Negated = NdOp::INT_LESSEQUAL;
          break;
        case NdOp::INT_LESSEQUAL:
          Negated = NdOp::INT_LESS;
          break;
        case NdOp::INT_SLESS:
          Negated = NdOp::INT_SLESSEQUAL;
          break;
        case NdOp::INT_SLESSEQUAL:
          Negated = NdOp::INT_SLESS;
          break;
        default:
          break;
        }
        if (Negated) {
          Result =
              HighExpr::makeBinop(*Negated, Operand->Operands[Swap ? 1 : 0],
                                  Operand->Operands[Swap ? 0 : 1]);
          break;
        }
      }
      Result = Operand ? HighExpr::makeUnary(NodeWidth == 1 ? NdOp::BOOL_NOT
                                                            : NdOp::INT_NOT,
                                             Operand)
                       : nullptr;
      break;
    }

    case sym::SymOp::Eq:
    case sym::SymOp::Ult:
    case sym::SymOp::Ule:
    case sym::SymOp::Slt:
    case sym::SymOp::Sle: {
      const auto A = Ctx.operand(Item.Ref, 0), B = Ctx.operand(Item.Ref, 1);
      ExprPtr Left = get(A), Right = get(B);
      if (!Left || !Right)
        break;
      NdOp Op = NdOp::INT_EQUAL;
      switch (Ctx.op(Item.Ref)) {
      case sym::SymOp::Ult:
        Op = NdOp::INT_LESS;
        break;
      case sym::SymOp::Ule:
        Op = NdOp::INT_LESSEQUAL;
        break;
      case sym::SymOp::Slt:
        Op = NdOp::INT_SLESS;
        break;
      case sym::SymOp::Sle:
        Op = NdOp::INT_SLESSEQUAL;
        break;
      default:
        break;
      }
      // HighIR stores predicates as byte-valued 0/1. A signed one-bit word
      // instead denotes 0/-1, so preserve that reading before comparison.
      if (Ctx.width(A) == 1 &&
          (Op == NdOp::INT_SLESS || Op == NdOp::INT_SLESSEQUAL)) {
        Left = HighExpr::makeUnary(NdOp::INT_NEG2, Left);
        Right = HighExpr::makeUnary(NdOp::INT_NEG2, Right);
      }
      Result = HighExpr::makeBinop(Op, std::move(Left), std::move(Right));
      break;
    }

    case sym::SymOp::Rol:
    case sym::SymOp::Ror: {
      const auto Count = Ctx.operand(Item.Ref, 1);
      const auto Word = get(Ctx.operand(Item.Ref, 0));
      if (!Word || !Ctx.isConst(Count))
        break;
      const auto Amount = Ctx.constValue(Count).urem(NodeWidth);
      if (!Amount) {
        Result = Word;
        break;
      }
      const auto Left =
          Ctx.op(Item.Ref) == sym::SymOp::Rol ? Amount : NodeWidth - Amount;
      auto Shift = [&](NdOp Op, uint64_t N) {
        return HighExpr::makeBinop(
            Op, Word,
            HighExpr::makeConst(N, ByteSize,
                                ConstantAddressProvenance::Scalar));
      };
      Result = HighExpr::makeBinop(NdOp::INT_OR, Shift(NdOp::INT_LEFT, Left),
                                   Shift(NdOp::INT_RIGHT, NodeWidth - Left));
      break;
    }
    case sym::SymOp::Shl:
      Result = binop(NdOp::INT_LEFT, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::LShr:
      Result = binop(NdOp::INT_RIGHT, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::AShr:
      Result = binop(NdOp::INT_ASHR, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::UDiv:
      Result = binop(NdOp::INT_DIV, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::SDiv:
      Result = binop(NdOp::INT_SDIV, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::URem:
      Result = binop(NdOp::INT_REM, Ctx.operands(Item.Ref));
      break;
    case sym::SymOp::SRem:
      Result = binop(NdOp::INT_SREM, Ctx.operands(Item.Ref));
      break;

    case sym::SymOp::Extract: {
      const auto Source = Ctx.operand(Item.Ref, 0);
      ExprPtr Operand = get(Source);
      auto SourceBits = Ctx.width(Source);
      // A packed arithmetic result can carry into the selected byte. Keep
      // bitwise projections in their source form so repeated shifted views
      // can still share the same word in the surrounding expression.
      const auto SourceOp = Ctx.op(Source);
      if (!Operand && SourceBits > 1 && SourceBits < 64 && SourceBits % 8 &&
          (SourceOp == sym::SymOp::Add || SourceOp == sym::SymOp::Mul)) {
        Operand =
            packedExtractWord(Ctx, Source, Built, PackedWords, ScalarLiterals);
        SourceBits = 64;
      }
      const uint64_t Low = Ctx.node(Item.Ref).Aux;
      if (!Operand)
        break;
      // Builders keep the source coordinates of a narrowed constant shift, so
      // (uint32_t)(x >> 14) arrives as a window at bit 14. Read it as that
      // shift and truncation again; the source width is a whole byte count.
      if (Low % 8 != 0) {
        if (SourceBits % 8 != 0)
          break;
        Operand = HighExpr::makeBinop(
            NdOp::INT_RIGHT, Operand,
            HighExpr::makeConst(Low, SourceBits / 8,
                                ConstantAddressProvenance::Scalar));
      }
      Result = std::make_shared<HighExpr>();
      Result->Type = NdType::makeInt(ByteSize, false);
      if (Low == 0 || Low % 8 != 0) {
        Result->Kind = ExprKind::Cast;
        Result->CastTo = Result->Type;
        Result->Operands = {Operand};
      } else {
        Result->Kind = ExprKind::BinOp;
        Result->Op = NdOp::SUBBYTES;
        Result->Operands = {
            Operand,
            HighExpr::makeConst(Low / 8, 4, ConstantAddressProvenance::Scalar)};
      }
      break;
    }
    case sym::SymOp::ZExt:
    case sym::SymOp::SExt: {
      if (Field) {
        ExprPtr Operand = get(Field->Word);
        if (!Operand)
          break;
        const unsigned SourceBits = Ctx.width(Field->Word);
        const uint16_t SourceBytes = SourceBits / 8;
        auto Apply = [&](NdOp Op, uint64_t Literal) {
          Operand = HighExpr::makeBinop(
              Op, Operand,
              HighExpr::makeConst(Literal, SourceBytes,
                                  ConstantAddressProvenance::Scalar));
        };
        if (Ctx.op(Item.Ref) == sym::SymOp::SExt) {
          const auto Padding = SourceBits - Field->Bits;
          if (Padding > Field->Low)
            Apply(NdOp::INT_LEFT, Padding - Field->Low);
          Apply(NdOp::INT_ASHR, Padding);
          // Widen the sign-filled carrier as signed when the destination is
          // wider. The final cast preserves the extension's raw bit pattern.
          Operand->Type = NdType::makeInt(SourceBytes, true);
        } else {
          if (Field->Low)
            Apply(NdOp::INT_RIGHT, Field->Low);
          Apply(NdOp::INT_AND, (uint64_t(1) << Field->Bits) - 1);
        }
        Result = std::make_shared<HighExpr>();
        Result->Kind = ExprKind::Cast;
        Result->Type = Result->CastTo = NdType::makeInt(ByteSize, false);
        Result->Operands = {std::move(Operand)};
        break;
      }
      ExprPtr Operand = get(Ctx.operand(Item.Ref, 0));
      if (Operand) {
        const bool SignedBit = Ctx.op(Item.Ref) == sym::SymOp::SExt &&
                               Ctx.width(Ctx.operand(Item.Ref, 0)) == 1;
        Result = HighExpr::makeUnary(
            Ctx.op(Item.Ref) == sym::SymOp::ZExt || SignedBit ? NdOp::INT_ZEXT
                                                              : NdOp::INT_SEXT,
            Operand);
        Result->Type = NdType::makeInt(ByteSize, false);
        if (SignedBit)
          Result = HighExpr::makeUnary(NdOp::INT_NEG2, std::move(Result));
      }
      break;
    }
    case sym::SymOp::Concat: {
      if (PackedHigh) {
        auto Source = get(PackedHigh);
        if (!Source && NodeWidth <= 64) {
          // Only the low bits of this field survive the shift into the
          // enclosing unsigned word. Arithmetic may use a wider carrier.
          const auto Word =
              packedExtractWord(Ctx, Ctx.operand(Item.Ref, 0), Built,
                                PackedWords, ScalarLiterals);
          if (Word) {
            Source = std::make_shared<HighExpr>();
            Source->Kind = ExprKind::Cast;
            Source->Type = Source->CastTo = NdType::makeInt(ByteSize, false);
            Source->Operands = {Word};
          }
        }
        const auto Literal =
            literalExpr(Ctx.constValue(LowLiteral).zext(NodeWidth), ByteSize,
                        ScalarLiterals);
        if (Source && Literal) {
          const auto Shift =
              HighExpr::makeConst(Ctx.width(LowLiteral), ByteSize,
                                  ConstantAddressProvenance::Scalar);
          const auto High = HighExpr::makeBinop(NdOp::INT_LEFT, Source, Shift);
          Result = HighExpr::makeBinop(NdOp::INT_OR, High, Literal);
        }
        break;
      }
      llvm::ArrayRef<sym::SymRef> Parts = Ctx.operands(Item.Ref);
      if (Parts.size() != 2)
        break;
      ExprPtr High = get(Parts[0]);
      ExprPtr Low = get(Parts[1]);
      if (!High || !Low)
        break;
      Result = HighExpr::makeBinop(NdOp::CONCAT, High, Low);
      Result->Type = NdType::makeInt(ByteSize, false);
      break;
    }

    case sym::SymOp::Ite: {
      auto Condition = get(Ctx.operand(Item.Ref, 0));
      auto Yes = get(Ctx.operand(Item.Ref, 1));
      auto No = get(Ctx.operand(Item.Ref, 2));
      if (!Condition || !Yes || !No)
        break;
      Result = std::make_shared<HighExpr>();
      Result->Kind = ExprKind::BinOp;
      Result->Op = NdOp::SELECT;
      Result->Type = NdType::makeInt(ByteSize, false);
      Result->Operands = {std::move(Condition), std::move(Yes), std::move(No)};
      break;
    }

    default:
      // Unsupported sub-byte operations retain the source.
      Result = nullptr;
      break;
    }
    Built.emplace(Index, std::move(Result));
  }

  auto It = Built.find(R.index());
  assert(It != Built.end() && "iterative HighIR rebuild lost its root");
  return It->second;
}

/// All literal leaves actually read by the symbolic region must be known
/// scalars before a newly folded literal can carry scalar provenance. Visible
/// definitions participate because the translator reads them at the same
/// width. Unknown or owned address literals keep the conservative provenance.
bool hasOnlyScalarLiteralInputs(const ExprPtr &Root,
                                const AvailableDefinitions &Definitions) {
  std::vector<ExprPtr> Work{Root};
  HighExprSet Seen;
  size_t Budget =
      ::neverd::limits::ir::kHighSymSimplifyHasOnlyScalarLiteralInputsBudget;
  while (!Work.empty()) {
    ExprPtr Current = Work.back();
    Work.pop_back();
    if (!Current || !Budget--)
      return false;
    if (!Seen.insert(Current.get()).second)
      continue;
    if (Current->Kind == ExprKind::Const) {
      if (Current->ConstProvenance != ConstantAddressProvenance::Scalar ||
          Current->AddressOwnerVA != InvalidVA)
        return false;
      continue;
    }
    if (isScalarLocal(Current)) {
      auto It = Definitions.find(highSourceLocalIdentity(Current->Var));
      if (It != Definitions.end() &&
          bitWidthOf(It->second.Value) == bitWidthOf(Current))
        Work.push_back(It->second.Value);
    }
    // Match Translator::in: a slice reads its source but uses the second
    // operand only as an extraction index. Unsupported nodes are opaque, so
    // literals inside their operands cannot contribute to a folded constant.
    if (isIntegerConversion(Current) || isIntegerSlice(Current)) {
      Work.push_back(Current->Operands[0]);
    } else if (canTranslateOperands(Current, bitWidthOf)) {
      Work.insert(Work.end(), Current->Operands.begin(),
                  Current->Operands.end());
    }
  }
  return true;
}

/// Simplify one expression, in place, if there is anything to gain.
void simplifyOne(ExprPtr &E, const AvailableDefinitions &Definitions,
                 SynthesisAttempts &Attempts) {
  const uint32_t Width = bitWidthOf(E);
  if (Width == 0)
    return;

  const std::optional<size_t> BeforeCost = expressionCost(E);
  if (!BeforeCost ||
      (*BeforeCost <
           ::neverd::limits::ir::kHighSymSimplifyMinInterestingNodes &&
       Definitions.empty()))
    return;

  sym::SymContext Ctx;
  Translator Xlat(Ctx, Definitions);
  sym::SymRef Before = Xlat.in(E);

  // Constructor identities can already recover the result while translating
  // exact slices and extensions. Compare the final HighIR tree with the input,
  // including that work, rather than requiring another solver rewrite.
  // This pass visits every source expression, including large copy-propagated
  // compiler output. Give each optional rewrite a bounded share of work;
  // callers explicitly simplifying an obfuscated MBA retain the solver's
  // larger default budget. Exhausted regions remain unchanged.
  sym::MBAOptions Options;
  Options.MaxWork = ::neverd::limits::ir::kHighSymSimplifySimplifyOneMaxWork;
  const sym::SymRef Query = Ctx.op(Before) == sym::SymOp::ZExt &&
                                    Ctx.width(Ctx.operand(Before, 0)) == 1
                                ? Ctx.operand(Before, 0)
                                : Before;
  sym::MBAResult Result = sym::simplifyMBADeep(Ctx, Query, Options);
  if (Query != Before)
    Result.Expr = Ctx.mkZExt(Result.Expr, Width);
  if (Result.Changed && Result.Evidence != sym::MBAEvidence::Derivation)
    return;

  solver::SymSynthVerifier WideVerifier;
  const sym::SymRef Recovered = sym::recoverSplitWordArithmetic(
      Ctx, Result.Expr,
      [&](sym::SymContext &Context, sym::SymRef A, sym::SymRef B) {
        return WideVerifier(Context, A, B);
      });
  if (Recovered != Result.Expr)
    Result.Expr = Recovered;

  const bool ScalarLiterals = hasOnlyScalarLiteralInputs(E, Definitions);
  auto Publish = [&](sym::SymRef Candidate) {
    ExprPtr After = Xlat.out(Candidate, Width, ScalarLiterals);
    if (!After)
      return false;
    if (After->Kind == ExprKind::Var && E->Type && After->Type &&
        E->Type->IsSigned != After->Type->IsSigned) {
      auto Cast = std::make_shared<HighExpr>();
      Cast->Kind = ExprKind::Cast;
      Cast->Type = Cast->CastTo = E->Type;
      Cast->Operands = {After};
      After = std::move(Cast);
    } else {
      // A solver variable may be a shared source node. Do not change its type
      // at another use when preserving the enclosing expression's result type.
      After = std::make_shared<HighExpr>(*After);
      if (E->Type) {
        After->Type = E->Type;
        if (After->Kind == ExprKind::Cast)
          After->CastTo = E->Type;
      }
    }
    const std::optional<size_t> AfterCost = expressionCost(After);
    // A same-size source expression can hide a much larger proved expansion
    // through earlier definitions; dead definitions can then be removed.
    const bool ShorterExpandedDefinition =
        AfterCost && *AfterCost == *BeforeCost && !Definitions.empty() &&
        Candidate != Before &&
        Ctx.readabilityCost(Candidate) < Ctx.readabilityCost(Before);
    if (!AfterCost ||
        (*BeforeCost <
             *AfterCost + ::neverd::limits::ir::kHighSymSimplifyMinGain &&
         !ShorterExpandedDefinition))
      return false;
    E = std::move(After);
    return true;
  };
  // The source toggle also opts into semantic synthesis. Both renderers use
  // the same finite search/proof policies; samples alone never reach HighIR.
  auto Key = SynthesisAttempts::key(Ctx, Result.Expr);
  if (!Key || !Attempts.contains(*Key)) {
    solver::SymSynthVerifier Verifier(solver::SolverOptions::sourceView());
    const sym::SynthResult Synth =
        sym::synthesize(Ctx, Result.Expr, sym::SynthOptions::sourceView(),
                        [&](sym::SymContext &Context, sym::SymRef A,
                            sym::SymRef B) { return Verifier(Context, A, B); });
    if (Synth.Changed && Synth.Evidence == sym::SynthEvidence::Verifier &&
        Synth.Verification == sym::SynthVerification::Equivalent &&
        Publish(Synth.Expr))
      return;
    if (Key && !Synth.Changed)
      Attempts.remember(std::move(*Key));
  }
  if (Result.Changed)
    Xlat.reuseProductViews(Result.Expr);
  // A deeper sub-byte form may have no source spelling. Builder
  // normalization remains an independent exact candidate.
  if (Publish(Result.Expr))
    return;
  // The symbolic tree can save two shifts while duplicating a named source
  // definition. Price the independently proved reading that keeps that name.
  if (Result.Changed && !Definitions.empty() &&
      Ctx.op(Before) == sym::SymOp::Add) {
    const auto Retained = sym::recoverMaskedUnionDifference(
        Ctx, Before, Options.MaxWork, Options.MaxTableBytes);
    if (Retained != Before && Publish(Retained))
      return;
  }
  Publish(Before);
}

/// Simplify maximal numeric regions, including those beneath opaque operators
/// such as POPCOUNT and comparisons. Rebuild only changed ancestor nodes so a
/// call, memory access, pointer cast, or other boundary stays in its original
/// evaluation position. A width change starts an inner region too: a wrapped
/// narrow sum need not be affine at the wider width of its extension. Simplify
/// the inner expression at its actual width before considering the outer one.
void simplifyRegions(ExprPtr &Root, const AvailableDefinitions &Definitions,
                     SynthesisAttempts &Attempts) {
  struct Item {
    ExprPtr Expr;
    bool ChildrenReady = false;
  };
  llvm::SmallVector<Item, 64> Work{{Root, false}};
  HighExprSet Active;
  std::unordered_map<const HighExpr *, bool> Safe;
  std::unordered_map<const HighExpr *, uint32_t> Widths;
  std::vector<ExprPtr> Order;
  while (!Work.empty()) {
    Item Current = Work.pop_back_val();
    const auto &E = Current.Expr;
    if (!E || Safe.count(E.get()))
      continue;
    if (!Current.ChildrenReady) {
      if (!Active.insert(E.get()).second)
        return;
      Work.push_back({E, true});
      E->forEachChildExpr(
          [&](const ExprPtr &Child) { Work.push_back({Child, false}); });
      continue;
    }
    Active.erase(E.get());
    bool IsSafe = isRewriteableNode(E);
    for (const auto &Child : E->Operands)
      IsSafe &= Child && Safe.at(Child.get());
    Safe.emplace(E.get(), IsSafe);
    uint16_t Bytes = E->Type ? E->Type->Size : 0;
    if (!Bytes && E->Kind == ExprKind::Var)
      Bytes = E->Var.Size;
    uint32_t Width = widthFromBytes(Bytes);
    if (!Bytes && !E->Operands.empty() && E->Operands[0] &&
        (E->Kind == ExprKind::BinOp || E->Kind == ExprKind::UnaryOp))
      Width = Widths.at(E->Operands[0].get());
    Widths.emplace(E.get(), Width);
    Order.push_back(E);
  }
  if (!Root)
    return;

  auto WidthOf = [&](const ExprPtr &E) {
    return E ? Widths.at(E.get()) : uint32_t(0);
  };
  HighExprSet Regions{Root.get()}, Numeric;
  for (const auto &E : Order) {
    const bool Translatable = canTranslateOperands(E, WidthOf);
    if (Translatable)
      Numeric.insert(E.get());
    if (!Safe.at(E.get()) || !Translatable)
      E->forEachChildExpr(
          [&](const ExprPtr &Child) { Regions.insert(Child.get()); });
    else
      E->forEachChildExpr([&](const ExprPtr &Child) {
        if (WidthOf(Child) != WidthOf(E))
          Regions.insert(Child.get());
      });
  }

  std::unordered_map<const HighExpr *, ExprPtr> Rebuilt;
  for (const auto &E : Order) {
    ExprPtr Result = E;
    bool Changed = false;
    E->forEachChildExpr([&](const ExprPtr &Child) {
      Changed |= Rebuilt.at(Child.get()) != Child;
    });
    if (Changed) {
      Result = std::make_shared<HighExpr>(*E);
      for (auto &Child : Result->Operands)
        if (Child)
          Child = Rebuilt.at(Child.get());
      if (Result->IndirectTarget)
        Result->IndirectTarget = Rebuilt.at(Result->IndirectTarget.get());
    }
    if (Safe.at(E.get()) && Regions.count(E.get()) && Numeric.count(E.get()))
      simplifyOne(Result, Definitions, Attempts);
    Rebuilt.emplace(E.get(), std::move(Result));
  }
  Root = Rebuilt.at(Root.get());
}

/// Keep only bounded, scalar dependencies that remain stable at every use.
/// Definitions stay in HighIR; only their symbolic reading is expanded. The
/// transitive dependency set invalidates that reading after any local write.
std::optional<std::set<LocalIdentity>>
definitionInputs(const ExprPtr &Value, const AvailableDefinitions &Definitions,
                 const std::set<LocalIdentity> &Escaped) {
  const auto Cost = expressionCost(Value);
  if (!Cost ||
      *Cost > ::neverd::limits::ir::kHighSymSimplifyDefinitionInputsCostLimit)
    return std::nullopt;
  std::set<LocalIdentity> Inputs;
  std::vector<ExprPtr> Work{Value};
  HighExprSet Seen;
  while (!Work.empty()) {
    auto E = Work.back();
    Work.pop_back();
    if (!Seen.insert(E.get()).second)
      continue;
    if (E->Kind == ExprKind::Var) {
      if (!isScalarLocal(E))
        return std::nullopt;
      const auto Key = highSourceLocalIdentity(E->Var);
      if (Escaped.count(Key))
        return std::nullopt;
      Inputs.insert(Key);
      auto It = Definitions.find(Key);
      if (It != Definitions.end())
        Inputs.insert(It->second.Dependencies.begin(),
                      It->second.Dependencies.end());
      if (Inputs.size() >
          ::neverd::limits::ir::kHighSymSimplifyDefinitionInputsSizeLimit)
        return std::nullopt;
    }
    Work.insert(Work.end(), E->Operands.begin(), E->Operands.end());
  }
  return Inputs;
}

void simplifyStatementRegions(std::vector<HighStmt> &Stmts, unsigned MaxThreads,
                              const std::set<va_t> &RuntimeEntries,
                              SynthesisAttempts &Attempts) {
  std::set<LocalIdentity> Escaped;
  std::set<LocalIdentity> ExternallyMutable, ExplicitOutputs;
  std::map<LocalIdentity, std::pair<int64_t, uint16_t>> StackViews;
  bool FrameAddressTaken = false;
  std::unordered_set<va_t> Entries(RuntimeEntries.begin(),
                                   RuntimeEntries.end());
  HighExprSet Seen;
  size_t StatementCount = 0;
  walkStmts(Stmts, [&](const HighStmt &S) {
    ++StatementCount;
    if (S.Kind == StmtKind::Goto)
      Entries.insert(S.GotoTarget);
    for (const auto &Clause : S.EHClauses) {
      Entries.insert(Clause.HandlerVA);
      Entries.insert(Clause.LandingPadVAs.begin(), Clause.LandingPadVAs.end());
      Entries.insert(Clause.ContinuationVAs.begin(),
                     Clause.ContinuationVAs.end());
    }
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::vector<ExprPtr> Work{Root};
      while (!Work.empty()) {
        auto E = Work.back();
        Work.pop_back();
        if (!E || !Seen.insert(E.get()).second)
          continue;
        if (E->Kind == ExprKind::Var && E->Var.Kind != MedVar::Temp &&
            E->Var.Kind != MedVar::Param)
          ExternallyMutable.insert(highSourceLocalIdentity(E->Var));
        for (const auto &Output : E->IntrinsicOutputs) {
          ExternallyMutable.insert(highSourceLocalIdentity(Output));
          ExplicitOutputs.insert(highSourceLocalIdentity(Output));
        }
        if (E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Stack) {
          const auto Key = highSourceLocalIdentity(E->Var);
          const auto View = std::make_pair(E->Var.StackOff, E->Var.Size);
          auto [It, Added] = StackViews.emplace(Key, View);
          if ((!Added && It->second != View) || !E->Var.Size ||
              E->Var.StackOff >
                  std::numeric_limits<int64_t>::max() - E->Var.Size) {
            Escaped.insert(Key);
            FrameAddressTaken = true;
          }
        }
        if (E->Kind == ExprKind::Addr) {
          std::vector<ExprPtr> AddressWork{E};
          HighExprSet AddressSeen;
          while (!AddressWork.empty()) {
            auto A = AddressWork.back();
            AddressWork.pop_back();
            if (!A || !AddressSeen.insert(A.get()).second)
              continue;
            if (A->Kind == ExprKind::Var) {
              Escaped.insert(highSourceLocalIdentity(A->Var));
              FrameAddressTaken |= A->Var.Kind == MedVar::Stack;
            }
            A->forEachChildExpr(
                [&](const ExprPtr &Child) { AddressWork.push_back(Child); });
          }
        }
        E->forEachChildExpr(
            [&](const ExprPtr &Child) { Work.push_back(Child); });
      }
    });
  });
  Entries.erase(0);
  Entries.erase(InvalidVA);

  // Only disjoint, unescaped frame objects are scalar definitions. Different
  // spellings/widths of overlapping storage cannot be independent variables.
  // Taking any frame address also permits pointer arithmetic into its peers.
  for (const auto &[Key, View] : StackViews)
    FrameAddressTaken |= Escaped.count(Key) != 0;
  std::vector<decltype(StackViews)::const_iterator> OrderedStack;
  for (auto It = StackViews.begin(); It != StackViews.end(); ++It) {
    if (FrameAddressTaken)
      Escaped.insert(It->first);
    if (!Escaped.count(It->first))
      OrderedStack.push_back(It);
  }
  std::sort(OrderedStack.begin(), OrderedStack.end(),
            [](auto A, auto B) { return A->second.first < B->second.first; });
  if (!OrderedStack.empty()) {
    auto Furthest = OrderedStack.front();
    for (auto It : OrderedStack) {
      if (It == Furthest)
        continue;
      const auto End = Furthest->second.first + Furthest->second.second;
      if (It->second.first < End) {
        Escaped.insert(Furthest->first);
        Escaped.insert(It->first);
      }
      if (It->second.first + It->second.second > End)
        Furthest = It;
    }
  }

  struct StatementProperties {
    bool ResetBefore;
    bool ResetAfter;
    bool MutableBoundary;
    bool ReadsBeforeMutation;
    uint64_t Weight;
  };
  auto Classify = [&](const HighStmt &S) {
    // Removing a dead frame write retains its address as an empty block.
    // Such an anchor preserves scalar facts unless it is a control-flow
    // entry. Expressions, child scopes and effects still form boundaries.
    bool EmptyAnchor = S.Kind == StmtKind::Block;
    if (EmptyAnchor)
      forEachExpr(S, [&](const ExprPtr &) { EmptyAnchor = false; });
    const bool Straight =
        (EmptyAnchor || S.Kind == StmtKind::Assign ||
         S.Kind == StmtKind::ExprStmt || S.Kind == StmtKind::Return ||
         S.Kind == StmtKind::Nop || S.Kind == StmtKind::Store ||
         S.Kind == StmtKind::Call) &&
        S.Body.empty() && S.ElseBody.empty() && S.Cases.empty() &&
        S.DefaultBody.empty() && S.EHClauses.empty() &&
        S.EHClauseBodies.empty() && !S.IsPhiCopy &&
        S.MemoryOrdering == NdMemoryOrdering::None &&
        S.MemoryAddressSpace == NdMemoryAddressSpace::Default;
    const bool PhiRead = S.Kind == StmtKind::Assign && S.IsPhiCopy &&
                         S.Body.empty() && S.ElseBody.empty() &&
                         S.Cases.empty() && S.DefaultBody.empty() &&
                         S.EHClauses.empty() && S.EHClauseBodies.empty() &&
                         S.MemoryOrdering == NdMemoryOrdering::None &&
                         S.MemoryAddressSpace == NdMemoryAddressSpace::Default;
    const bool OneShotCondition =
        (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
         S.Kind == StmtKind::Switch) &&
        S.EHClauses.empty() && S.EHClauseBodies.empty() &&
        S.MemoryOrdering == NdMemoryOrdering::None &&
        S.MemoryAddressSpace == NdMemoryAddressSpace::Default;
    bool Pure = true;
    uint64_t Weight = 1;
    const HighExpr *OnlyRoot = nullptr;
    unsigned RootCount = 0;
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      OnlyRoot = E.get();
      ++RootCount;
      const auto Cost = expressionCost(E);
      Pure &= Cost.has_value();
      // Scheduling estimates never expand the rendered tree or overflow on a
      // compact DAG whose rendered size has saturated expressionCost().
      Weight += std::min<size_t>(
          Cost.value_or(1),
          ::neverd::limits::ir::
              kHighSymSimplifyStatementRegionsClassifyWeightMinArgument2);
    });
    // A standalone call evaluates its scalar inputs and target before the
    // callee can change registers or escaped storage. A nested effect can run
    // earlier during argument evaluation, so it retains the ordinary barrier.
    bool ReadsBeforeMutation =
        Straight && RootCount == 1 && OnlyRoot &&
        OnlyRoot->Kind == ExprKind::Call &&
        (S.Kind == StmtKind::Assign || S.Kind == StmtKind::Call ||
         S.Kind == StmtKind::ExprStmt);
    if (ReadsBeforeMutation)
      OnlyRoot->forEachChildExpr([&](const ExprPtr &Child) {
        ReadsBeforeMutation &= expressionCost(Child).has_value();
      });
    return StatementProperties{
        (!Straight && !PhiRead && !OneShotCondition) || Entries.count(S.Addr) ||
            (S.Kind == StmtKind::Assign && !isScalarLocal(S.Dst)),
        !Straight || S.Kind == StmtKind::Return, !Pure, ReadsBeforeMutation,
        Weight};
  };
  auto Simplify = [&](HighStmt &S, const StatementProperties &Properties,
                      DefinitionState &State) {
    auto &Definitions = State.Values;
    if (Properties.ResetBefore)
      State.clear();
    const auto RetireMutable = [&] {
      // Calls and memory observations cannot change an unescaped C temporary
      // or parameter. A register, frame object, escaped local, or a definition
      // that still reads one must not be expanded across that boundary.
      const auto Mutable = [&](const LocalIdentity &Key) {
        const auto Definition = Definitions.find(Key);
        const bool Captured = Definition != Definitions.end() &&
                              Definition->second.CapturedCallResult;
        return Escaped.count(Key) || ExplicitOutputs.count(Key) ||
               (ExternallyMutable.count(Key) && !Captured);
      };
      for (auto It = Definitions.begin(); It != Definitions.end();) {
        if (Mutable(It->first) ||
            std::any_of(It->second.Dependencies.begin(),
                        It->second.Dependencies.end(), Mutable))
          It = State.erase(It);
        else
          ++It;
      }
    };
    if (Properties.MutableBoundary && !Properties.ReadsBeforeMutation)
      RetireMutable();
    forEachRhsExpr(
        S, [&](ExprPtr &E) { simplifyRegions(E, Definitions, Attempts); });
    if (Properties.MutableBoundary && Properties.ReadsBeforeMutation)
      RetireMutable();
    if (Properties.ResetAfter) {
      State.clear();
      return;
    }
    // Unknown stores may touch a frame object. Kill every definition that
    // reads one, including transitive dependents, while retaining independent
    // register/temporary facts whose values a memory store cannot change.
    if (S.Kind == StmtKind::Store) {
      for (auto It = Definitions.begin(); It != Definitions.end();) {
        const bool ReadsFrame =
            StackViews.count(It->first) ||
            std::any_of(It->second.Dependencies.begin(),
                        It->second.Dependencies.end(),
                        [&](const auto &Key) { return StackViews.count(Key); });
        if (ReadsFrame)
          It = State.erase(It);
        else
          ++It;
      }
      return;
    }
    if (S.Kind != StmtKind::Assign)
      return;
    if (!isScalarLocal(S.Dst)) {
      State.clear();
      return;
    }

    const auto Key = highSourceLocalIdentity(S.Dst->Var);
    auto Inputs = definitionInputs(S.Val, Definitions, Escaped);
    State.forgetWrite(Key);
    // Keep the value assignment, never a deferred or repeated invocation.
    // Explicit writes, escapes, intrinsic outputs and scope resets still
    // retire this marker and every expression depending on it.
    if (S.Val && S.Val->Kind == ExprKind::Call &&
        S.Dst->Var.Kind == MedVar::Reg && !Escaped.count(Key) &&
        !ExplicitOutputs.count(Key) && State.hasRoom(0)) {
      State.insert(Key, AvailableDefinition{S.Dst, {}, true});
      return;
    }
    if (Inputs && !Inputs->count(Key) && !Escaped.count(Key) &&
        State.hasRoom(Inputs->size()) && S.Val && S.Val->Type &&
        S.Val->Type->Kind == NdTypeKind::Int &&
        widthFromBytes(S.Val->Type->Size)) {
      // Retain the assignment conversion, including its source width and
      // signedness. Later reads use the destination integer type.
      ExprPtr Value = S.Val;
      if (Value->Type->Size != S.Dst->Type->Size ||
          Value->Type->IsSigned != S.Dst->Type->IsSigned) {
        auto Converted = std::make_shared<HighExpr>();
        Converted->Kind = ExprKind::Cast;
        Converted->Type = S.Dst->Type;
        Converted->CastTo = S.Dst->Type;
        Converted->Operands = {Value};
        Value = std::move(Converted);
      }
      State.insert(Key, AvailableDefinition{Value, std::move(*Inputs)});
    }
  };
  std::vector<std::vector<HighStmt> *> Scopes{&Stmts};
  auto AppendChildren = [&](HighStmt &S) {
    for (auto *Body : {&S.Body, &S.ElseBody, &S.DefaultBody})
      if (!Body->empty())
        Scopes.push_back(Body);
    for (auto &Case : S.Cases)
      Scopes.push_back(&Case.Body);
    for (auto &Body : S.EHClauseBodies)
      Scopes.push_back(&Body);
  };

  // Keep small functions and callers without an inner-thread allowance on
  // the original one-scope-at-a-time path. In particular, do not build task
  // metadata for the common small function selected in the GUI.
  if (MaxThreads > 1)
    MaxThreads = std::min({MaxThreads, workerThreadCount(),
                           ::neverd::limits::ir::kMaxHighSymbolicWorkers});
  if (MaxThreads <= 1 ||
      StatementCount <
          ::neverd::limits::ir::
              kHighSymSimplifyStatementRegionsStatementCountLimit) {
    while (!Scopes.empty()) {
      auto *Scope = Scopes.back();
      Scopes.pop_back();
      DefinitionState Definitions;
      for (auto &S : *Scope) {
        AppendChildren(S);
        Simplify(S, Classify(S), Definitions);
      }
    }
    return;
  }

  struct Statement {
    HighStmt *Stmt;
    StatementProperties Properties;
  };
  struct Segment {
    size_t Begin;
    size_t End;
  };
  std::vector<Statement> Statements;
  Statements.reserve(StatementCount);
  std::vector<Segment> Segments;
  std::vector<uint64_t> Weights;
  uint64_t TotalWeight = 0;
  while (!Scopes.empty()) {
    auto *Scope = Scopes.back();
    Scopes.pop_back();
    size_t Begin = Statements.size();
    uint64_t Weight = 0;
    auto Finish = [&] {
      if (Begin == Statements.size())
        return;
      Segments.push_back({Begin, Statements.size()});
      Weights.push_back(Weight);
      TotalWeight = std::min<uint64_t>(
          ::neverd::limits::ir::
              kHighSymSimplifyStatementRegionsFinishTotalWeightMinArgument1,
          TotalWeight + Weight);
      Begin = Statements.size();
      Weight = 0;
    };
    for (auto &S : *Scope) {
      AppendChildren(S);
      const auto Properties = Classify(S);
      // These are exactly the serial pass's definition-kill boundaries. A
      // split never shortens a live scalar-definition chain, including chains
      // through ordinary stores, nor imports one across labels or EH entries.
      if (Properties.ResetBefore)
        Finish();
      Statements.push_back({&S, Properties});
      Weight =
          std::min<uint64_t>(uint64_t{1} << 20, Weight + Properties.Weight);
      if (Properties.ResetAfter)
        Finish();
    }
    Finish();
  }
  auto Process = [&](size_t Index) {
    DefinitionState Definitions;
    const auto &Segment = Segments[Index];
    for (size_t I = Segment.Begin; I < Segment.End; ++I)
      Simplify(*Statements[I].Stmt, Statements[I].Properties, Definitions);
  };
  // Every task owns distinct statement fields and its own definitions and
  // symbolic contexts. Shared input expressions/types are read-only;
  // simplifyRegions rebuilds changed nodes instead of mutating their DAG.
  if (TotalWeight < ::neverd::limits::ir::kMinParallelHighSymbolicWeight) {
    for (size_t I = 0; I < Segments.size(); ++I)
      Process(I);
  } else {
    parallelForEachWeighted(
        Weights,
        [&](auto Claim, size_t N) {
          for (size_t I; (I = Claim()) < N;)
            Process(I);
        },
        8, MaxThreads);
  }
}

} // namespace

struct detail::HighSemanticSimplifier::State {
  SynthesisAttempts Attempts;
};

detail::HighSemanticSimplifier::HighSemanticSimplifier() = default;
detail::HighSemanticSimplifier::~HighSemanticSimplifier() = default;

void detail::HighSemanticSimplifier::simplify(
    std::vector<HighStmt> &Stmts, unsigned MaxThreads,
    const std::set<va_t> &RuntimeEntries) {
  if (!Work)
    Work = std::make_unique<State>();
  // Recompute every reaching definition and translate the current expressions.
  // Only a complete, identical symbolic query can reuse an unsuccessful search.
  simplifyStatementRegions(Stmts, MaxThreads, RuntimeEntries, Work->Attempts);
}

void simplifyExprSemantics(std::vector<HighStmt> &Stmts) {
  simplifyExprSemantics(Stmts, 1);
}

void simplifyExprSemantics(std::vector<HighStmt> &Stmts, unsigned MaxThreads) {
  detail::HighSemanticSimplifier Semantics;
  Semantics.simplify(Stmts, MaxThreads);
}

} // namespace neverd
