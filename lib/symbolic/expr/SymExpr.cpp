//===- SymExpr.cpp - Building symbolic bitvector expressions --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the interning arena and the leaf builders.  The canonicalizing
/// operator builders are split by family across SymExprArith.cpp,
/// SymExprLogic.cpp and SymExprStruct.cpp; traversal and substitution live in
/// SymExprWalk.cpp and evaluation in SymExprEval.cpp.
///
/// Division and shift behaviour follows SMT-LIB QF_BV rather than any one
/// machine's: a shift by at least the operand width yields zero (or the sign
/// for an arithmetic right shift), `bvudiv x 0` is all-ones, `bvsdiv x 0` is
/// -1 or 1 by the sign of x, and the remainders by zero return x.  Matching
/// the theory keeps a future solver bridge free of correction terms; lifters
/// that need a machine's trapping or undefined behaviour must model it in the
/// expression they build rather than rely on these totalized results.
///
//===----------------------------------------------------------------------===//

#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <limits>
#include <type_traits>

namespace neverd::symbolic {

namespace {

/// Mix one word into a running hash.  The constant is the golden-ratio odd
/// integer used by boost::hash_combine and llvm::hash_combine alike.
inline uint64_t mixHash(uint64_t H, uint64_t V) {
  H ^= V + 0x9e3779b97f4a7c15ULL + (H << 6) + (H >> 2);
  return H;
}

} // namespace

const char *symOpName(SymOp Op) {
  switch (Op) {
  case SymOp::Const:
    return "const";
  case SymOp::Var:
    return "var";
  case SymOp::Add:
    return "add";
  case SymOp::Mul:
    return "mul";
  case SymOp::And:
    return "and";
  case SymOp::Or:
    return "or";
  case SymOp::Xor:
    return "xor";
  case SymOp::Not:
    return "not";
  case SymOp::Shl:
    return "shl";
  case SymOp::LShr:
    return "lshr";
  case SymOp::AShr:
    return "ashr";
  case SymOp::UDiv:
    return "udiv";
  case SymOp::SDiv:
    return "sdiv";
  case SymOp::URem:
    return "urem";
  case SymOp::SRem:
    return "srem";
  case SymOp::Rol:
    return "rol";
  case SymOp::Ror:
    return "ror";
  case SymOp::Extract:
    return "extract";
  case SymOp::Concat:
    return "concat";
  case SymOp::ZExt:
    return "zext";
  case SymOp::SExt:
    return "sext";
  case SymOp::Ite:
    return "ite";
  case SymOp::Eq:
    return "eq";
  case SymOp::Ult:
    return "ult";
  case SymOp::Ule:
    return "ule";
  case SymOp::Slt:
    return "slt";
  case SymOp::Sle:
    return "sle";
  }
  return "?";
}

SymContext::SymContext() {
  Nodes.reserve(1024);
  OperandPool.reserve(2048);
  InternNext.reserve(Nodes.capacity());
}

//===----------------------------------------------------------------------===//
// Interning
//===----------------------------------------------------------------------===//

LLVM_ATTRIBUTE_ALWAYS_INLINE
SymRef *SymContext::findInternHead(uint64_t H) {
  // Keep both halves of the hash without padding the upper half to 64 bits.
  // Reserved keys still use the same complete identity checks and owned links.
  const InternKey Key{uint32_t(H >> 32), uint32_t(H)};
  if (Key == llvm::DenseMapInfo<InternKey>::getEmptyKey())
    return &ReservedInternHeads[0];
  if (Key == llvm::DenseMapInfo<InternKey>::getTombstoneKey())
    return &ReservedInternHeads[1];
  if (auto It = InternTable.find(Key); It != InternTable.end())
    return &It->second;
  return nullptr;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE
SymRef SymContext::internHashed(SymOp Op, uint32_t Width,
                                llvm::ArrayRef<SymRef> Ops, uint64_t Aux,
                                uint64_t H) {
  auto *Head = findInternHead(H);
  for (auto Cand = Head ? *Head : SymRef(); Cand;
       Cand = InternNext[Cand.index()]) {
    const SymNode &N = Nodes[Cand.index()];
    if (N.Op != Op || N.Width != Width || N.Aux != Aux ||
        N.NumOperands != Ops.size())
      continue;
    bool Same = true;
    for (uint32_t I = 0; I < N.NumOperands; ++I) {
      if (OperandPool[N.FirstOperand + I] != Ops[I]) {
        Same = false;
        break;
      }
    }
    if (Same)
      return Cand;
  }

  return appendInterned(Op, Width, Ops, Aux, H, Head);
}

// Long operand sequences need not serialize one hash combine per handle.
// Keep this external hash call and its saved registers off the short path.
LLVM_ATTRIBUTE_NOINLINE
SymRef SymContext::internLongOperands(SymOp Op, uint32_t Width,
                                      llvm::ArrayRef<SymRef> Ops, uint64_t Aux,
                                      uint64_t H) {
  static_assert(std::has_unique_object_representations_v<SymRef>);
  H = mixHash(H,
              llvm::xxh3_64bits(reinterpret_cast<const uint8_t *>(Ops.data()),
                                Ops.size() * sizeof(SymRef)));
  return internHashed(Op, Width, Ops, Aux, H);
}

SymRef SymContext::intern(SymOp Op, uint32_t Width, llvm::ArrayRef<SymRef> Ops,
                          uint64_t Aux) {
  assert(Width > 0 && "a bitvector node must have a nonzero width");
  uint64_t H = mixHash(0x1234567u, static_cast<uint64_t>(Op));
  H = mixHash(H, Width);
  H = mixHash(H, Aux);
  if (Ops.size() >= limits::symbolic::kSymExprBlockHashMinOperands)
    return internLongOperands(Op, Width, Ops, Aux, H);
  for (SymRef R : Ops)
    H = mixHash(H, R.index());
  return internHashed(Op, Width, Ops, Aux, H);
}

// Most builder calls reuse existing nodes. Keep vector growth and table
// insertion out of the lookup's stack frame and register-save requirements.
LLVM_ATTRIBUTE_NOINLINE
SymRef SymContext::appendInterned(SymOp Op, uint32_t Width,
                                  llvm::ArrayRef<SymRef> Ops, uint64_t Aux,
                                  uint64_t Hash, SymRef *Head) {
  if (!Head)
    Head = &InternTable[InternKey{uint32_t(Hash >> 32), uint32_t(Hash)}];

  SymNode N;
  N.Op = Op;
  N.Width = Width;
  N.Aux = Aux;
  N.FirstOperand = static_cast<uint32_t>(OperandPool.size());
  N.NumOperands = static_cast<uint32_t>(Ops.size());
  OperandPool.insert(OperandPool.end(), Ops.begin(), Ops.end());

  auto Index = static_cast<uint32_t>(Nodes.size());
  Nodes.push_back(N);
  InternNext.push_back(*Head);
  *Head = SymRef(Index);
  return *Head;
}

llvm::APInt SymContext::maskToWidth(const llvm::APInt &V,
                                    uint32_t Width) const {
  return V.getBitWidth() == Width ? V : V.zextOrTrunc(Width);
}

//===----------------------------------------------------------------------===//
// Leaves
//===----------------------------------------------------------------------===//

SymRef SymContext::mkConst(const llvm::APInt &Val) {
  uint32_t W = Val.getBitWidth();
  if (W <= 64)
    return intern(SymOp::Const, W, {}, Val.getZExtValue());
  return internWideConst(Val);
}

// Keep the arbitrary-width lookup and insertion frame off native literals.
LLVM_ATTRIBUTE_NOINLINE
SymRef SymContext::internWideConst(const llvm::APInt &Val) {
  // Hash the limbs once and use the ordinary node collision chain. The
  // literal pool owns the only copy; the slot is not part of its identity.
  const auto Width = Val.getBitWidth();
  const auto H = mixHash(
      Width,
      llvm::xxh3_64bits(reinterpret_cast<const uint8_t *>(Val.getRawData()),
                        Val.getNumWords() * sizeof(uint64_t)));
  auto *Head = findInternHead(H);
  for (auto Cand = Head ? *Head : SymRef(); Cand;
       Cand = InternNext[Cand.index()]) {
    const auto &N = Nodes[Cand.index()];
    if (N.Op == SymOp::Const && N.Width == Width && WideConsts[N.Aux] == Val)
      return Cand;
  }
  const auto Slot = static_cast<uint32_t>(WideConsts.size());
  WideConsts.push_back(Val);
  return appendInterned(SymOp::Const, Width, {}, Slot, H, Head);
}

SymRef SymContext::mkConst(uint32_t Width, uint64_t Val) {
  // Normalize native literals directly into the inline identity payload.
  if (Width && Width <= 64)
    return intern(SymOp::Const, Width, {},
                  Val & (~uint64_t(0) >> (64 - Width)));
  // Wider values retain their ordinary arbitrary-precision pool identity.
  return mkConst(
      llvm::APInt(Width, Val, /*isSigned=*/false, /*implicitTrunc=*/true));
}

SymRef SymContext::mkOnes(uint32_t Width) {
  return mkConst(llvm::APInt::getAllOnes(Width));
}

llvm::APInt SymContext::constValue(SymRef R) const {
  const SymNode &N = Nodes[R.index()];
  assert(N.Op == SymOp::Const && "constValue on a non-constant");
  if (N.Width <= 64)
    return llvm::APInt(N.Width, N.Aux);
  return WideConsts[N.Aux];
}

llvm::ArrayRef<uint64_t> SymContext::constWords(SymRef R) const {
  const auto &N = node(R);
  assert(N.Op == SymOp::Const && "constWords on a non-constant");
  if (N.Width <= 64)
    return {&N.Aux, 1};
  const auto &Value = WideConsts[N.Aux];
  return {Value.getRawData(), Value.getNumWords()};
}

std::optional<llvm::APInt> SymContext::asConst(SymRef R) const {
  if (!isConst(R))
    return std::nullopt;
  return constValue(R);
}

unsigned SymContext::constantRotateAmount(SymRef Count, unsigned Width) const {
  const auto &N = node(Count);
  assert(N.Op == SymOp::Const && Width);
  if (N.Width <= 64)
    return N.Aux % Width;
  const auto &Value = WideConsts[N.Aux];
  if (std::has_single_bit(Width))
    return Value.getRawData()[0] & (Width - 1);
  // A count written at the carrier width often has just one active limb.
  if (auto Small = Value.tryZExtValue())
    return *Small % Width;
  return Value.urem(Width);
}

bool SymContext::isConstZero(SymRef R) const {
  const auto &N = node(R);
  if (N.Op != SymOp::Const)
    return false;
  if (N.Width <= 64)
    return N.Aux == 0;
  const auto &V = WideConsts[N.Aux];
  return V.getRawData()[0] == 0 && V.isZero();
}

bool SymContext::isConstOnes(SymRef R) const {
  const auto &N = node(R);
  if (N.Op != SymOp::Const)
    return false;
  if (N.Width <= 64)
    return N.Aux == (~uint64_t(0) >> (64 - N.Width));
  const auto &V = WideConsts[N.Aux];
  return V.getRawData()[0] == ~uint64_t(0) && V.isAllOnes();
}

void SymContext::recordVariableName(llvm::StringRef Name, SymRef Variable) {
  auto [It, Inserted] = VarByName.try_emplace(Name.str(), Variable);
  if (!Inserted && It->second != Variable)
    It->second = {};
}

SymRef SymContext::mkVar(llvm::StringRef Name, uint32_t Width) {
  auto Identity = std::make_pair(Name.str(), Width);
  auto It = VarByNameAndWidth.find(Identity);
  if (It != VarByNameAndWidth.end())
    return It->second;
  auto Id = static_cast<uint32_t>(Vars.size());
  Vars.push_back(SymVarInfo{Identity.first, Width});
  const auto Result = intern(SymOp::Var, Width, {}, Id);
  recordVariableName(Identity.first, Result);
  VarByNameAndWidth.emplace(std::move(Identity), Result);
  return Result;
}

SymRef SymContext::mkInputVar(llvm::StringRef Name, uint32_t Width,
                              SymInputOrigin Origin, llvm::endianness Order) {
  constexpr uint32_t ByteBits = 8;
  if (Width == 0)
    return {};
  auto DeclareInput = [&](llvm::StringRef SegmentName, uint32_t SegmentWidth,
                          SymInputOrigin Segment) {
    const std::string Key = SegmentName.str();
    InputVariableKey Identity{Key, SegmentWidth, Segment};
    auto It = InputVarByIdentity.find(Identity);
    if (It != InputVarByIdentity.end())
      return intern(SymOp::Var, SegmentWidth, {}, It->second);

    const auto Id = static_cast<uint32_t>(Vars.size());
    Vars.push_back(SymVarInfo{Key, SegmentWidth, false, Segment});
    const auto Result = intern(SymOp::Var, SegmentWidth, {}, Id);
    recordVariableName(Key, Result);
    InputVarByIdentity.emplace(std::move(Identity), Id);
    return Result;
  };

  const bool ValidKind = Origin.Kind == SymInputKind::Register ||
                         Origin.Kind == SymInputKind::Temporary ||
                         Origin.Kind == SymInputKind::AbsoluteMemory;
  const bool RangeWraps =
      Origin.Bytes > 1 &&
      Origin.Offset > std::numeric_limits<uint64_t>::max() - (Origin.Bytes - 1);
  if (!ValidKind || Origin.Bytes == 0 ||
      Width != uint32_t(Origin.Bytes) * ByteBits || RangeWraps) {
    // Preserve malformed producer metadata as a standalone leaf so defensive
    // consumers can reject it without terminating the process.  It must not
    // enter the canonical byte store: doing so could let an invalid range
    // contaminate otherwise valid sibling-state inputs.
    return DeclareInput(Name, Width, Origin);
  }

  auto DeclareSegment = [&](llvm::StringRef SegmentName,
                            SymInputOrigin Segment) {
    return DeclareInput(SegmentName, uint32_t(Segment.Bytes) * ByteBits,
                        Segment);
  };

  auto &Bytes = InputBytes[InputSpaceKey{Origin.Kind, Origin.Epoch}];
  bool HasMaterialisedByte = false;
  for (uint16_t I = 0; I < Origin.Bytes; ++I)
    HasMaterialisedByte |= Bytes.count(Origin.Offset + I) != 0;

  auto RecordSegment = [&](SymRef Value, SymInputOrigin Segment) {
    const uint32_t SegmentWidth = uint32_t(Segment.Bytes) * ByteBits;
    for (uint16_t I = 0; I < Segment.Bytes; ++I) {
      const uint32_t Low = Order == llvm::endianness::little
                               ? uint32_t(I) * ByteBits
                               : SegmentWidth - (uint32_t(I) + 1) * ByteBits;
      Bytes.emplace(Segment.Offset + I, mkExtract(Value, Low, ByteBits));
    }
  };

  // The overwhelmingly common case remains one leaf: an untouched complete
  // register (or memory word) read before any sibling looked at its bytes.
  if (!HasMaterialisedByte) {
    SymRef Result = DeclareSegment(Name, Origin);
    RecordSegment(Result, Origin);
    return Result;
  }

  auto SegmentName = [](SymInputOrigin Segment) {
    const char *Prefix = nullptr;
    switch (Segment.Kind) {
    case SymInputKind::Register:
      Prefix = "reg";
      break;
    case SymInputKind::Temporary:
      Prefix = "tmp";
      break;
    case SymInputKind::AbsoluteMemory:
      Prefix = "mem";
      break;
    }
    std::string Result =
        (llvm::Twine(Prefix) + "$" + llvm::Twine(Segment.Offset)).str();
    if (Segment.Epoch != 0)
      Result += (llvm::Twine("$epoch") + llvm::Twine(Segment.Epoch)).str();
    return Result;
  };

  // Fill each unseen run as one variable.  Besides keeping expressions small,
  // this ensures a narrow-first read followed by a wide one adds one compact
  // high half instead of four or eight unrelated byte leaves.
  uint16_t I = 0;
  while (I < Origin.Bytes) {
    if (Bytes.count(Origin.Offset + I) != 0) {
      ++I;
      continue;
    }
    const uint16_t RunStart = I;
    do {
      ++I;
    } while (I < Origin.Bytes && Bytes.count(Origin.Offset + I) == 0);
    SymInputOrigin Segment{Origin.Kind, Origin.Offset + RunStart,
                           uint16_t(I - RunStart), Origin.Epoch};
    SymRef Value = DeclareSegment(SegmentName(Segment), Segment);
    RecordSegment(Value, Segment);
  }

  llvm::SmallVector<SymRef, 8> Parts;
  Parts.reserve(Origin.Bytes);
  for (uint16_t Byte = 0; Byte < Origin.Bytes; ++Byte)
    Parts.push_back(Bytes.at(Origin.Offset + Byte));
  if (Order == llvm::endianness::little)
    std::reverse(Parts.begin(), Parts.end());
  return mkConcat(Parts);
}

SymRef SymContext::varRef(uint32_t Id) {
  if (Id >= Vars.size())
    return {};
  return intern(SymOp::Var, Vars[Id].Width, {}, Id);
}

bool SymContext::hasVarName(llvm::StringRef Name) const {
  return VarByName.count(Name.str()) != 0;
}

SymRef SymContext::findVarRef(llvm::StringRef Name) const {
  const auto It = VarByName.find(Name.str());
  return It == VarByName.end() ? SymRef{} : It->second;
}

std::optional<uint32_t> SymContext::findVar(llvm::StringRef Name) const {
  if (const auto Variable = findVarRef(Name))
    return varId(Variable);
  return std::nullopt;
}

SymRef SymContext::mkFreshVar(uint32_t Width, llvm::StringRef Prefix) {
  std::string Name;
  do {
    Name = (Prefix + llvm::Twine(FreshCounter++)).str();
  } while (VarByName.count(Name));
  SymRef Result = mkVar(Name, Width);
  Vars[varId(Result)].Fresh = true;
  return Result;
}

} // namespace neverd::symbolic
