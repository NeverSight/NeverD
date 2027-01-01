//===- SymExpr.h - Hash-consed symbolic bitvector expressions ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A hash-consed (interned) directed acyclic graph of fixed-width bitvector
/// expressions.  This is the common currency of semantic optimisation:
/// symbolic execution produces these, the simplifier rewrites them, the MBA
/// solver replaces them, and the printer renders them.
///
/// Three properties drive the design:
///
///   1. *Interning.*  Every distinct expression exists exactly once, so
///      structural equality is `SymRef == SymRef` — a 32-bit integer compare
///      rather than a recursive walk or a hash comparison.  Shared subterms
///      cost one word, which matters because obfuscated code produces DAGs
///      that are exponentially larger when viewed as trees.
///
///   2. *Arbitrary width.*  Constants are \c llvm::APInt, so a 256-bit EVM
///      word is as ordinary as an 8-bit byte.  Every operation is modulo
///      2^Width.
///
///   3. *Canonical form on construction.*  The `mk*` builders flatten nested
///      associative operators, sort commutative operands, collect like terms
///      in a sum, and fold constants.  Two expressions that differ only by
///      those rearrangements intern to the same node, so a great deal of
///      obfuscation collapses before any rewrite rule runs.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SYMBOLIC_SYMEXPR_H
#define NEVERD_SYMBOLIC_SYMEXPR_H

#include "neverd/Common.h"
#include "neverd/symbolic/Limits.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd::symbolic {

/// Size of an expanded expression spelling, then its operation count.
/// Signed literals count as one leaf; width annotations are not operations.
/// Sharing is charged per appearance. Saturated sizes cannot win a tie.
struct SymReadability {
  size_t Nodes = 0;
  size_t Operations = 0;

  auto operator<=>(const SymReadability &) const = default;
};

/// Operators of the bitvector expression language.
///
/// The set is deliberately close to SMT-LIB's QF_BV so that a solver bridge is
/// a direct mapping, but it is flattened: \c Add, \c Mul, \c And, \c Or and
/// \c Xor are n-ary and their operands are kept sorted, which is what makes
/// commutative/associative rearrangement invisible to the rest of the engine.
///
/// Several surface operators have no node of their own because they are
/// canonicalized away on construction:
///   - `a - b`  becomes  `Add(a, Mul(-1, b))`
///   - `-a`     becomes  `Mul(-1, a)`
///   - `a != b` becomes  `Not(Eq(a, b))` at width 1
///   - `a > b`  becomes  `Ult(b, a)` and friends, by swapping operands
enum class SymOp : uint8_t {
  /// Literal.  For Width <= 64 the value lives inline in SymNode::Aux;
  /// wider literals index the context's wide-constant pool.
  Const,
  /// Free variable.  SymNode::Aux is an index into the context's variable
  /// table.
  Var,

  // --- n-ary, associative and commutative, operands sorted ---
  Add,
  Mul,
  And,
  Or,
  Xor,

  // --- unary ---
  /// Bitwise complement.  Kept primitive rather than rewritten to `-x - 1`
  /// because it is a generator of the bitwise algebra the MBA solver works in.
  Not,

  // --- binary, order significant ---
  Shl,
  LShr,
  AShr,
  UDiv,
  SDiv,
  URem,
  SRem,
  Rol,
  Ror,

  // --- structural ---
  /// Bit-field extract.  SymNode::Aux is the index of the lowest extracted
  /// bit; the node's Width gives how many bits are taken.
  Extract,
  /// Concatenation, most significant operand first.  Width is the sum of the
  /// operand widths.
  Concat,
  ZExt,
  SExt,
  /// `Ite(c, t, e)` with `c` of width 1.
  Ite,

  // --- predicates, always width 1 ---
  Eq,
  Ult,
  Ule,
  Slt,
  Sle,
};

/// True for the n-ary operators whose operands are flattened and sorted.
constexpr bool isVariadic(SymOp Op) {
  return Op == SymOp::Add || Op == SymOp::Mul || Op == SymOp::And ||
         Op == SymOp::Or || Op == SymOp::Xor || Op == SymOp::Concat;
}

/// True for operators whose operands may be reordered freely.  \c Concat is
/// variadic but *not* commutative, which is why this is a separate predicate.
constexpr bool isCommutative(SymOp Op) {
  return Op == SymOp::Add || Op == SymOp::Mul || Op == SymOp::And ||
         Op == SymOp::Or || Op == SymOp::Xor;
}

/// True for the purely bitwise operators.  The MBA solver uses this to decide
/// whether a subtree lives in the boolean algebra it can solve directly.
constexpr bool isBitwise(SymOp Op) {
  return Op == SymOp::And || Op == SymOp::Or || Op == SymOp::Xor ||
         Op == SymOp::Not;
}

/// True for the width-1 comparison operators.
constexpr bool isPredicate(SymOp Op) {
  return Op == SymOp::Eq || Op == SymOp::Ult || Op == SymOp::Ule ||
         Op == SymOp::Slt || Op == SymOp::Sle;
}

const char *symOpName(SymOp Op);

/// A handle to an interned node.  Cheap to copy, and equality is structural
/// equality of the expressions themselves.
class SymRef {
public:
  constexpr SymRef() = default;
  constexpr explicit SymRef(uint32_t I) : Index(I) {}

  constexpr uint32_t index() const { return Index; }
  constexpr bool isValid() const { return Index != kInvalid; }
  constexpr explicit operator bool() const { return isValid(); }

  friend constexpr bool operator==(SymRef A, SymRef B) {
    return A.Index == B.Index;
  }
  friend constexpr bool operator!=(SymRef A, SymRef B) {
    return A.Index != B.Index;
  }
  /// Total order used to canonicalize commutative operand lists.  It has no
  /// semantic meaning; it only has to be deterministic for a given context.
  friend constexpr bool operator<(SymRef A, SymRef B) {
    return A.Index < B.Index;
  }

private:
  static constexpr uint32_t kInvalid = ~uint32_t(0);
  uint32_t Index = kInvalid;
};

/// One interned node.  Operands live in the context's shared operand pool so
/// that this stays a small, trivially copyable record.
struct SymNode {
  SymOp Op = SymOp::Const;
  /// Result width in bits.  Never zero for a valid node.
  uint32_t Width = 0;
  /// Offset of the first operand in SymContext's operand pool.
  uint32_t FirstOperand = 0;
  uint32_t NumOperands = 0;
  /// Operator-specific payload: the inline value of a narrow \c Const, the
  /// variable id of a \c Var, the low bit index of an \c Extract, or the
  /// source offset of bit zero for a constant rotation (zero for dynamic).
  uint64_t Aux = 0;
};

/// A machine location that supplied a symbolic input before execution changed
/// that location.  This lets consumers decide whether an input is seedable
/// without parsing a diagnostic variable name as a location.
enum class SymInputKind : uint8_t { Register, Temporary, AbsoluteMemory };

struct SymInputOrigin {
  SymInputKind Kind = SymInputKind::Register;
  uint64_t Offset = 0;
  uint16_t Bytes = 0;
  uint64_t Epoch = 0;

  friend bool operator==(const SymInputOrigin &,
                         const SymInputOrigin &) = default;
};

/// A free variable's name, width, and optional machine-input origin.
struct SymVarInfo {
  std::string Name;
  uint32_t Width = 0;
  /// True for a generated stand-in (havoc, undefined value, or solver
  /// placeholder); false for a named input declared by the caller.
  bool Fresh = false;
  /// A producer's claimed untouched machine location.  Consumers at trust
  /// boundaries must validate the range and width before using it as replay
  /// input.  Generated variables and values created after a clobber have no
  /// structured origin, even when their diagnostic names resemble an input
  /// name.
  std::optional<SymInputOrigin> InputOrigin;
};

/// Owner of a set of interned expressions.
///
/// All \c SymRef values are indices into one context; mixing refs from
/// different contexts is a programming error.  A context only grows — nodes
/// are never freed individually — which suits the analyse-then-discard
/// lifetime of a decompilation unit and keeps refs stable.
class SymContext {
public:
  SymContext();

  //===--------------------------------------------------------------------===//
  // Leaves
  //===--------------------------------------------------------------------===//

  SymRef mkConst(const llvm::APInt &Val);
  /// A literal of \p Width bits.  \p Val is taken modulo 2^Width, so a lifter
  /// may hand over a machine word without masking it first.
  SymRef mkConst(uint32_t Width, uint64_t Val);
  SymRef mkZero(uint32_t Width) { return mkConst(Width, 0); }
  SymRef mkOne(uint32_t Width) { return mkConst(Width, 1); }
  /// The all-ones value, i.e. -1 and also the neutral element of \c And.
  SymRef mkOnes(uint32_t Width);
  SymRef mkTrue() { return mkConst(1, 1); }
  SymRef mkFalse() { return mkConst(1, 0); }

  /// Intern a variable by name and width.  Re-requesting the same pair returns
  /// the same node; one diagnostic name used at another width receives a
  /// distinct variable id rather than corrupting the first declaration.
  SymRef mkVar(llvm::StringRef Name, uint32_t Width);
  /// Materialise a structured machine input.  A wholly unseen range starts as
  /// one variable, while a range that overlaps an earlier input is rebuilt
  /// from the context's shared byte views.  Thus sibling states agree on the
  /// bytes of one initial machine location even when they first read it at
  /// different widths.  \p Name remains the compact variable name used when
  /// the whole range is new.  A zero width returns an invalid reference;
  /// malformed nonzero origin metadata is isolated from the shared byte store
  /// so trust-boundary consumers can reject it without a process abort.
  SymRef mkInputVar(llvm::StringRef Name, uint32_t Width, SymInputOrigin Origin,
                    llvm::endianness Order = llvm::endianness::little);
  /// Declare a fresh variable with a generated name that cannot collide with
  /// an existing one.  Used by the MBA solver to stand in for a subtree it
  /// cannot see inside of.
  SymRef mkFreshVar(uint32_t Width, llvm::StringRef Prefix = "t");

  //===--------------------------------------------------------------------===//
  // Arithmetic
  //===--------------------------------------------------------------------===//

  SymRef mkAdd(llvm::ArrayRef<SymRef> Ops);
  SymRef mkAdd(SymRef A, SymRef B) { return mkAdd({A, B}); }
  SymRef mkSub(SymRef A, SymRef B);
  SymRef mkNeg(SymRef A);
  SymRef mkMul(llvm::ArrayRef<SymRef> Ops);
  SymRef mkMul(SymRef A, SymRef B) { return mkMul({A, B}); }
  SymRef mkUDiv(SymRef A, SymRef B);
  SymRef mkSDiv(SymRef A, SymRef B);
  SymRef mkURem(SymRef A, SymRef B);
  SymRef mkSRem(SymRef A, SymRef B);

  //===--------------------------------------------------------------------===//
  // Bitwise
  //===--------------------------------------------------------------------===//

  SymRef mkAnd(llvm::ArrayRef<SymRef> Ops);
  SymRef mkAnd(SymRef A, SymRef B) { return mkAnd({A, B}); }
  SymRef mkOr(llvm::ArrayRef<SymRef> Ops);
  SymRef mkOr(SymRef A, SymRef B) { return mkOr({A, B}); }
  SymRef mkXor(llvm::ArrayRef<SymRef> Ops);
  SymRef mkXor(SymRef A, SymRef B) { return mkXor({A, B}); }
  SymRef mkNot(SymRef A);
  SymRef mkShl(SymRef A, SymRef B);
  SymRef mkLShr(SymRef A, SymRef B);
  SymRef mkAShr(SymRef A, SymRef B);
  SymRef mkRol(SymRef A, SymRef B);
  SymRef mkRor(SymRef A, SymRef B);

  //===--------------------------------------------------------------------===//
  // Structural
  //===--------------------------------------------------------------------===//

  /// Extract \p Width bits starting at bit \p Low of \p A.
  SymRef mkExtract(SymRef A, uint32_t Low, uint32_t Width);
  /// Slice one masked OR/XOR join at circular bit coordinates. Returns an
  /// invalid ref if sharing the original word is preferable. Nested masked
  /// joins stay shared during this single-level projection.
  SymRef projectMaskedBitwiseField(SymRef Join, uint32_t Low, uint32_t Width);
  /// Concatenate, most significant first.
  SymRef mkConcat(llvm::ArrayRef<SymRef> Ops);
  SymRef mkConcat(SymRef Hi, SymRef Lo) { return mkConcat({Hi, Lo}); }
  SymRef mkZExt(SymRef A, uint32_t Width);
  SymRef mkSExt(SymRef A, uint32_t Width);
  /// Widen or narrow \p A to \p Width, zero-extending or truncating as needed.
  SymRef mkZExtOrTrunc(SymRef A, uint32_t Width);
  SymRef mkIte(SymRef C, SymRef T, SymRef E);

  //===--------------------------------------------------------------------===//
  // Predicates (result width 1)
  //===--------------------------------------------------------------------===//

  SymRef mkEq(SymRef A, SymRef B);
  SymRef mkNe(SymRef A, SymRef B);
  SymRef mkUlt(SymRef A, SymRef B);
  SymRef mkUle(SymRef A, SymRef B);
  SymRef mkUgt(SymRef A, SymRef B) { return mkUlt(B, A); }
  SymRef mkUge(SymRef A, SymRef B) { return mkUle(B, A); }
  SymRef mkSlt(SymRef A, SymRef B);
  SymRef mkSle(SymRef A, SymRef B);
  SymRef mkSgt(SymRef A, SymRef B) { return mkSlt(B, A); }
  SymRef mkSge(SymRef A, SymRef B) { return mkSle(B, A); }

  //===--------------------------------------------------------------------===//
  // Inspection
  //===--------------------------------------------------------------------===//

  const SymNode &node(SymRef R) const { return Nodes[R.index()]; }
  SymOp op(SymRef R) const { return Nodes[R.index()].Op; }
  uint32_t width(SymRef R) const { return Nodes[R.index()].Width; }

  llvm::ArrayRef<SymRef> operands(SymRef R) const {
    const SymNode &N = Nodes[R.index()];
    return llvm::ArrayRef<SymRef>(OperandPool.data() + N.FirstOperand,
                                  N.NumOperands);
  }
  SymRef operand(SymRef R, unsigned I) const { return operands(R)[I]; }
  unsigned numOperands(SymRef R) const { return Nodes[R.index()].NumOperands; }

  bool isConst(SymRef R) const { return op(R) == SymOp::Const; }
  bool isVar(SymRef R) const { return op(R) == SymOp::Var; }
  /// Operands precede their users. A selection in an unrelated earlier
  /// expression can give a false positive, never a false negative.
  bool mayContainIte(SymRef R) const {
    return R && FirstIte && !(R < FirstIte);
  }
  /// The value of a \c Const node.  Only valid when \c isConst.
  llvm::APInt constValue(SymRef R) const;
  /// Little-endian words of a constant. As with operands(), a builder that
  /// interns another node can invalidate this view.
  llvm::ArrayRef<uint64_t> constWords(SymRef R) const;
  /// A constant rotation count reduced modulo the nonzero operand width.
  unsigned constantRotateAmount(SymRef Count, unsigned Width) const;
  /// The value of \p R when it is a constant, otherwise nothing.
  std::optional<llvm::APInt> asConst(SymRef R) const;
  /// Prove an at-most-64-bit window constant without changing the DAG. Work
  /// and depth are bounded; invalid ranges or incomplete proofs yield nothing.
  std::optional<llvm::APInt> constantWindow(SymRef R, uint32_t Low,
                                            uint32_t Width) const;
  /// Same proof with a caller-owned cumulative work budget. Consumes only
  /// inspected work while retaining the per-query work and depth ceilings;
  /// insufficient budget yields no proof, never a guessed constant.
  std::optional<llvm::APInt> constantWindow(SymRef R, uint32_t Low,
                                            uint32_t Width,
                                            unsigned &WorkBudget) const;
  bool isConstZero(SymRef R) const;
  bool isConstOnes(SymRef R) const;

  uint32_t varId(SymRef R) const { return uint32_t(Nodes[R.index()].Aux); }
  const SymVarInfo &varInfo(uint32_t Id) const { return Vars[Id]; }
  /// The variable node for an exact id, or an invalid ref when the id is out of
  /// range.  Unlike name-based declaration, this preserves structured-input
  /// identity when a diagnostic name is shared.
  SymRef varRef(uint32_t Id);
  size_t numVars() const { return Vars.size(); }

  /// Whether any variable carries \p Name, including an ambiguous name shared
  /// by multiple widths or input origins.
  bool hasVarName(llvm::StringRef Name) const;
  /// Returns the sole node with this name, or an invalid ref for a missing or
  /// ambiguous declaration.
  SymRef findVarRef(llvm::StringRef Name) const;
  /// The id of the sole variable named \p Name.  Returns nothing when the name
  /// is absent or belongs to more than one width, so name-only callers cannot
  /// silently select an arbitrary width-specific declaration.
  std::optional<uint32_t> findVar(llvm::StringRef Name) const;

  /// Number of distinct nodes reachable from \p R, i.e. the size of the DAG.
  /// Used to account structural traversal work; shared subterms count once.
  size_t dagSize(SymRef R) const;

  /// Cost of rendering the expression tree rooted at \p R.
  ///
  /// Count the printed operators and leaves, including additive all-ones
  /// literals. Implicit unit coefficients, binary subtraction, and inequality
  /// use their rendered shape. Shared subterms count once per appearance.
  size_t readabilityCost(SymRef R) const;

  /// The same size, with fewer operations breaking equal-size ties.
  /// A prefix cache extends in amortized linear time as nodes and edges are
  /// appended; neither query expands the tree or constructs its text.
  SymReadability readability(SymRef R) const;

  /// Number of leading nodes whose readability is already cached. Inspecting
  /// this count does not populate the cache or construct symbolic nodes.
  /// Metered callers can charge only the prefix extension they still need.
  size_t numCachedReadabilityNodes() const { return ReadabilityCosts.size(); }

  /// Every variable reachable from \p R, in ascending variable-id order.
  void collectVars(SymRef R, llvm::SmallVectorImpl<uint32_t> &Out) const;
  /// Union the variables from all roots and existing output, visiting shared
  /// subterms once. The result is sorted and contains no duplicates.
  void collectVars(llvm::ArrayRef<SymRef> Roots,
                   llvm::SmallVectorImpl<uint32_t> &Out) const;
  /// Exact structural membership. Undeclared variable IDs are absent.
  bool containsVariable(SymRef R, uint32_t VarIdx) const;

  /// Total nodes interned in this context.  Diagnostic only.
  size_t numNodes() const { return Nodes.size(); }

  //===--------------------------------------------------------------------===//
  // Evaluation
  //===--------------------------------------------------------------------===//

  /// Evaluate \p R with \p VarVals supplying a value per variable id.  Each
  /// supplied value is interpreted modulo the variable's declared width.
  llvm::APInt eval(SymRef R, llvm::ArrayRef<llvm::APInt> VarVals) const;

  /// Evaluate \p R when every width involved is at most 64 bits.  The result
  /// is masked to the width of \p R.  This is the hot path for MBA truth-table
  /// construction, where the same expression is evaluated 2^t times.
  uint64_t evalU64(SymRef R, llvm::ArrayRef<uint64_t> VarVals) const;

  /// True when \p R and every node beneath it is at most 64 bits wide, so
  /// \c evalU64 applies.
  bool fitsU64(SymRef R) const;

  //===--------------------------------------------------------------------===//
  // Substitution
  //===--------------------------------------------------------------------===//

  /// Rebuild \p R with each node in \p Map replaced by its image.  Rebuilding
  /// runs through the `mk*` builders, so the result is canonical.
  SymRef substitute(SymRef R, const std::unordered_map<uint32_t, SymRef> &Map);

  /// Substitute several roots with one shared DAG walk. Results retain the
  /// input order and duplicates. Replacements are simultaneous: nodes in Map's
  /// values are not substituted again. Roots may borrow this context's operand
  /// storage; every root and replacement must belong to this context.
  std::vector<SymRef>
  substituteAll(llvm::ArrayRef<SymRef> Roots,
                const std::unordered_map<uint32_t, SymRef> &Map);

  /// Replace variable \p VarIdx with \p Val throughout \p R.
  SymRef substituteVar(SymRef R, uint32_t VarIdx, SymRef Val);

  /// Re-apply \p Orig's operator to \p NewOps through the canonicalizing
  /// builders.  Used wherever a node's children have been rewritten and the
  /// parent must be rebuilt: substitution, the simplifier, and the MBA
  /// solver's re-expansion of hidden subterms.
  SymRef rebuild(SymRef Orig, llvm::ArrayRef<SymRef> NewOps);

  //===--------------------------------------------------------------------===//
  // Printing
  //===--------------------------------------------------------------------===//

  /// Render \p R in the infix syntax that \c parseSymExpr accepts.  Ambiguous
  /// diagnostic names use a context-local exact-id spelling.
  std::string toString(SymRef R) const;

private:
  /// Intern a node, returning an existing ref when an identical node exists.
  SymRef intern(SymOp Op, uint32_t Width, llvm::ArrayRef<SymRef> Ops,
                uint64_t Aux);
  /// Isolate the long-sequence hash call from the short lookup's hot frame.
  SymRef internLongOperands(SymOp Op, uint32_t Width,
                            llvm::ArrayRef<SymRef> Ops, uint64_t Aux,
                            uint64_t Hash);
  /// Return the collision chain without allocating on a miss.
  SymRef *findInternHead(uint64_t Hash);
  /// Both hashing paths share the same complete identity lookup.
  SymRef internHashed(SymOp Op, uint32_t Width, llvm::ArrayRef<SymRef> Ops,
                      uint64_t Aux, uint64_t Hash);
  /// Append only after the complete identity lookup failed. A null head means
  /// the hash has no table entry yet; existing heads retain collision chains.
  SymRef appendInterned(SymOp Op, uint32_t Width, llvm::ArrayRef<SymRef> Ops,
                        uint64_t Aux, uint64_t Hash, SymRef *Head);
  void recordVariableName(llvm::StringRef Name, SymRef Variable);

  /// Local mask rules inspect immediate operands, never recursive sources.
  bool mergeMaskedOperands(llvm::SmallVectorImpl<SymRef> &Terms,
                           bool RequireDisjoint);
  /// Equivalent to Sum only after retaining the caller's low-bit Mask.
  SymRef simplifyLowMaskedAdd(SymRef Sum, const llvm::APInt &Mask);
  /// Intern already canonical AND factors with a replacement constant mask.
  /// Do not re-enter demand simplification when local mask rules compose.
  SymRef internMaskedSource(llvm::ArrayRef<SymRef> Source,
                            const llvm::APInt &Mask);

  /// Compose fixed rotations at the word width, using a rightward offset.
  SymRef mkRotate(SymOp Op, SymRef A, SymRef B);

  /// Share the masked-join split allowance across one field request.
  SymRef extractWindow(SymRef A, uint32_t Low, uint32_t Width,
                       unsigned &RemainingSplits);

  /// Completed, strictly narrowing projections of arithmetic/bitwise nodes.
  /// Other nodes can have different direct and in-walk canonical forms.
  SymRef findLowWordProjection(SymRef Source, uint32_t Width) const;
  void retainLowWordProjection(SymRef Source, uint32_t Width, SymRef Image);

  llvm::APInt maskToWidth(const llvm::APInt &V, uint32_t Width) const;
  SymRef internWideConst(const llvm::APInt &Value);
  uint32_t minimumVariableId(SymRef R) const;

  std::vector<SymNode> Nodes;
  std::vector<SymRef> OperandPool;
  std::vector<SymVarInfo> Vars;
  /// One readability cost per prefix of \c Nodes, filled lazily.
  mutable std::vector<SymReadability> ReadabilityCosts;
  /// Minimum structural input ID per immutable node; UINT32_MAX is empty.
  mutable std::vector<uint32_t> MinimumVariables;
  /// Literals wider than 64 bits, referenced by index from SymNode::Aux.
  std::vector<llvm::APInt> WideConsts;

  struct LowWordProjectionEntry {
    uint64_t Key = 0;
    SymRef Image;
  };
  /// Context-owned values remain valid as the immutable DAG grows. The table
  /// grows lazily from 32 to 4096 slots; full-key collisions only evict values.
  /// Default copy/move follows the complete DAG, with no borrowed addresses.
  std::vector<LowWordProjectionEntry> LowWordProjections;
  uint32_t LowWordProjectionInsertions = 0;

  /// Hash of a node's identity to the first node carrying that hash. Full
  /// identity checks follow the context-owned collision links below. Both
  /// halves fit in 32 bits, keeping the key and head in three words.
  using InternKey = std::pair<uint32_t, uint32_t>;
  struct InternKeyInfo : llvm::DenseMapInfo<InternKey> {
    static unsigned getHashValue(const InternKey &Key) {
      // The pair stores one complete hash, not two independent identities.
      // Mix it once for bucket selection while retaining the compact key.
      return llvm::DenseMapInfo<uint64_t>::getHashValue(
          (uint64_t(Key.first) << 32) | Key.second);
    }
  };
  llvm::DenseMap<InternKey, SymRef, InternKeyInfo> InternTable;
  /// The two reserved key pairs have ordinary context-owned collision heads,
  /// so every complete 64-bit hash remains representable.
  std::array<SymRef, 2> ReservedInternHeads;
  /// One next link per node avoids a separately managed vector in each bucket.
  /// Invalid refs terminate a chain; copying a context retains all links.
  std::vector<SymRef> InternNext;
  /// Plain variables keep their legacy name-and-width declaration identity.
  using VariableNameKey = std::pair<std::string, uint32_t>;
  struct VariableNameHash {
    size_t operator()(const VariableNameKey &Identity) const {
      return static_cast<size_t>(
          llvm::hash_combine(Identity.first, Identity.second));
    }
  };
  std::unordered_map<VariableNameKey, SymRef, VariableNameHash>
      VarByNameAndWidth;

  struct InputVariableKey {
    std::string Name;
    uint32_t Width = 0;
    SymInputOrigin Origin;

    friend bool operator<(const InputVariableKey &Left,
                          const InputVariableKey &Right) {
      if (Left.Name != Right.Name)
        return Left.Name < Right.Name;
      if (Left.Width != Right.Width)
        return Left.Width < Right.Width;
      if (Left.Origin.Kind != Right.Origin.Kind)
        return Left.Origin.Kind < Right.Origin.Kind;
      if (Left.Origin.Offset != Right.Origin.Offset)
        return Left.Origin.Offset < Right.Origin.Offset;
      if (Left.Origin.Bytes != Right.Origin.Bytes)
        return Left.Origin.Bytes < Right.Origin.Bytes;
      return Left.Origin.Epoch < Right.Origin.Epoch;
    }
  };
  /// Replayable inputs are separate from plain variables even when their
  /// diagnostic name and width collide.
  std::map<InputVariableKey, uint32_t> InputVarByIdentity;
  /// The sole variable node for a name. An invalid ref records ambiguity
  /// across widths or structured input origins.
  std::unordered_map<std::string, SymRef> VarByName;

  struct InputSpaceKey {
    SymInputKind Kind = SymInputKind::Register;
    uint64_t Epoch = 0;

    friend bool operator<(const InputSpaceKey &Left,
                          const InputSpaceKey &Right) {
      if (Left.Kind != Right.Kind)
        return Left.Kind < Right.Kind;
      return Left.Epoch < Right.Epoch;
    }
  };
  /// Canonical byte views of untouched machine inputs, shared by every state
  /// using this context.  Each space/epoch has one raw byte store; byte order
  /// only decides how a caller joins those bytes into a word.
  std::map<InputSpaceKey, std::map<uint64_t, SymRef>> InputBytes;
  uint32_t FreshCounter = 0;
  SymRef FirstIte;
};

/// Apply \p R's operator to already-evaluated operand values.
///
/// Exposed because both the evaluation plan and the MBA solver's verification
/// need the operator semantics without re-deriving them, and because having
/// exactly one definition of "what does this operator mean" is what keeps the
/// simplifier's folding and the solver's checking from drifting apart.
llvm::APInt evalNodeAP(const SymContext &Ctx, SymRef R,
                       llvm::ArrayRef<llvm::APInt> Args);

/// A compiled plan for evaluating one expression many times.
///
/// MBA solving evaluates a single expression at all 2^t points of the boolean
/// cube, so evaluation is the inner loop of the whole engine.  Walking the
/// expression afresh for each point would visit a shared subterm once per
/// occurrence — the exact cost that makes obfuscated expressions expensive,
/// since obfuscation multiplies occurrences.  Instead this lowers the DAG once
/// into a flat, topologically ordered instruction list whose operands are
/// direct slot indices.  Each evaluation is then a linear sweep with no graph
/// traversal, no hashing and no allocation, which is how the truth-table pass
/// reaches millions of points per second without a JIT.
///
/// The plan borrows its context.  A context only grows, so no operation on it
/// can invalidate a plan.
class SymEvalPlan {
public:
  SymEvalPlan(const SymContext &Ctx, SymRef Root);

  /// Evaluate with a value per variable id, using 64-bit arithmetic.  Requires
  /// \c fitsU64 — every node at most 64 bits wide.
  uint64_t evalU64(llvm::ArrayRef<uint64_t> VarVals);

  /// Evaluate with a synchronous lookup by variable id. Only variables used
  /// by this plan are requested; missing inputs have value zero.
  uint64_t evalU64With(llvm::function_ref<uint64_t(uint32_t)> Lookup);

  /// Evaluate at arbitrary width.
  llvm::APInt eval(llvm::ArrayRef<llvm::APInt> VarVals);

  /// The arbitrary-width evaluator with a synchronous variable-id lookup.
  /// A null result means zero; supplied values are adjusted to the variable
  /// width in the same way as the dense evaluator.
  llvm::APInt
  evalWith(llvm::function_ref<const llvm::APInt *(uint32_t)> Lookup);

  /// Variable ids referenced by the expression, ascending.
  llvm::ArrayRef<uint32_t> vars() const { return Vars; }

  /// True when every node fits in 64 bits, so \c evalU64 is usable.
  bool fitsU64() const { return FitsU64; }

  /// Lowered DAG nodes, including constants: the solver's conservative cost
  /// model remains unchanged when constant or neutral slots need no work.
  size_t numSteps() const {
    // Wide lowering assigns the root the final slot, including when
    // affine factors no longer need their intermediate evaluation steps.
    return FitsU64 ? PlanWords.size() : size_t(RootSlot) + 1;
  }

  SymRef root() const { return Root; }

private:
  enum class NativePreparation : uint8_t { FirstEvaluation, AwaitReuse, Done };
  void prepareNativeReuse();

  /// One node lowered to its operator, width and operand slots.  Slots are
  /// positions in the scratch buffer. Operands precede the output slot;
  /// constants occupy slots but need no repeated evaluation step.
  struct Step {
    SymOp Op;
    uint32_t Width;
    uint64_t Aux;
    uint32_t FirstArg;
    uint32_t NumArgs;
    /// The node this step came from, passed back to \c evalNodeAP for the
    /// general operator cases.
    SymRef Node;
    uint32_t OutputSlot;
  };

  const SymContext &Ctx;
  SymRef Root;
  llvm::SmallVector<Step, limits::symbolic::kSymEvalPlanInlineSteps> Steps;
  llvm::SmallVector<std::pair<uint32_t, SymRef>,
                    limits::symbolic::kSymEvalPlanInlineSteps>
      ConstantSlots;
  /// Concatenated operand slot lists, indexed by Step::FirstArg.
  llvm::SmallVector<uint32_t, limits::symbolic::kSymEvalPlanInlineOperands>
      ArgSlots;
  llvm::SmallVector<uint32_t, limits::symbolic::kSymEvalPlanInlineSteps> Vars;
  // A native plan holds its slot values here. A wide affine product holds
  // [multiplicity, offset limbs, scale limbs] for each distinct factor;
  // zero multiplicity stores a degree followed by its coefficient limbs.
  // For a repeated wide product these are sizes of binary exponent columns.
  // Its argument slots name the factors and ScratchAP holds their values.
  llvm::SmallVector<uint64_t, limits::symbolic::kSymEvalPlanInlineSteps>
      PlanWords;
  std::vector<llvm::APInt> ScratchAP;
  uint32_t RootSlot = 0;
  bool FitsU64 = true;
  NativePreparation NativeState = NativePreparation::FirstEvaluation;
  bool HasPowerColumns = false;
};

} // namespace neverd::symbolic

#endif // NEVERD_SYMBOLIC_SYMEXPR_H
