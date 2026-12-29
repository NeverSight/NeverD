//===- SEHFilterValues.cpp - SEH filters as __except expressions ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fold SEH filters into expressions when the reads, writes and calls keep
/// their order and their effect on the frame.
///
//===----------------------------------------------------------------------===//

#include "SEHFilterValues.h"

#include "../pass/HighFrameAddress.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"

#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::seh_filter {

/// What \p E reads as another integer, or null where it is no such view.
static const HighExpr *viewedBy(const HighExpr &E) {
  const bool View =
      E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast ||
      (E.Kind == ExprKind::UnaryOp &&
       (E.Op == NdOp::CAST || E.Op == NdOp::INT_ZEXT ||
        E.Op == NdOp::INT_SEXT)) ||
      (E.Kind == ExprKind::BinOp && E.Op == NdOp::SUBBYTES &&
       E.Operands.size() == 2 && E.Operands[1] &&
       E.Operands[1]->Kind == ExprKind::Const && !E.Operands[1]->ConstVal);
  return View && !E.Operands.empty() ? E.Operands[0].get() : nullptr;
}

/// Skip views that retain at least the requested low bytes.
static const HighExpr *peelViews(const HighExpr *E, unsigned Bytes) {
  for (unsigned Depth = 0; E && Depth <= limits::kMaxIntegerViewUnwrapDepth;
       ++Depth) {
    const HighExpr *Inner = viewedBy(*E);
    if (!Inner)
      return E;
    if (Bytes && (!E->Type || E->Type->Size < Bytes || !Inner->Type ||
                  Inner->Type->Size < Bytes))
      return nullptr;
    E = Inner;
  }
  return E;
}

const HighExpr *peelViews(const HighExpr *E) { return peelViews(E, 0); }

bool callsNamed(const HighExpr *E, llvm::StringRef Name) {
  return E && E->Kind == ExprKind::Call && E->CallTarget == Name;
}

ExprPtr callOfRuntime(llvm::StringRef Name, TypeRef Type) {
  ExprPtr Call = HighExpr::makeCall(Name.str(), 0, {});
  // A pointer in <excpt.h>, which casts to the word the machine holds it as
  // wherever that is what something reads.
  Call->Type = Name == kExceptionInformation ? NdType::makePtr() : Type;
  return Call;
}

ExprPtr keepViewValid(ExprPtr E) {
  if (E->Kind == ExprKind::BitCast && E->Type && E->Operands.size() == 1 &&
      E->Operands[0] && E->Operands[0]->Type &&
      E->Type->Size != E->Operands[0]->Type->Size) {
    E->Kind = ExprKind::Cast;
    E->CastTo = E->Type;
  }
  return E;
}

static bool isEntryStackPointer(const MedVar &V, Arch TargetArch) {
  return V.Kind == MedVar::Reg && !V.SSAVer &&
         V.RegOff == getTargetRegInfo(TargetArch).StackPointer;
}

bool isEntryStackPointer(const HighExpr &E, Arch TargetArch) {
  return E.Kind == ExprKind::Var && isEntryStackPointer(E.Var, TargetArch);
}

std::optional<int64_t> frameDistanceFrom(
    const HighExpr *E, Arch TargetArch,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Resolve) {
  size_t Budget = limits::ir::kHighFrameAddressOffsetDepthLimit + 1;
  const auto Distance = high_detail::frameAddressOffsetFrom(
      E, TargetArch, Budget, 0,
      [&](const MedVar &V, unsigned) { return Resolve(V); });
  // Only an address within the largest frame the stack analysis can
  // establish can name a callback word. This also bounds its end offset.
  constexpr int64_t Bound =
      limits::kMaxStackPointerMove + limits::kMaxFrameSize;
  if (!Distance || *Distance < -Bound || *Distance > Bound)
    return std::nullopt;
  return Distance;
}

std::optional<int64_t> frameDistance(const HighExpr *E,
                                     const std::map<VarKey, int64_t> &Frames,
                                     Arch TargetArch) {
  return frameDistanceFrom(
      E, TargetArch, [&](const MedVar &V) -> std::optional<int64_t> {
        if (isEntryStackPointer(V, TargetArch))
          return 0;
        const auto It = Frames.find(varKey(V));
        return It == Frames.end() ? std::nullopt
                                  : std::optional<int64_t>(It->second);
      });
}

unsigned ExceptionReads::depthOf(const HighExpr *E) const {
  const unsigned Width = getTargetRegInfo(TargetArch).PointerSize;
  E = peelViews(E, Width);
  if (!E)
    return 0;
  if (callsNamed(E, kExceptionInformation))
    return 1;
  if (E->Kind == ExprKind::Var) {
    const auto It = Depths.find(varKey(E->Var));
    return It == Depths.end() ? 0 : It->second;
  }
  if (E->Kind != ExprKind::Load || E->Operands.size() != 1 || !E->Type ||
      E->Type->Size != Width || E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return 0;
  return depthOf(E->Operands[0].get()) == 1 ? 2 : 0;
}

void ExceptionReads::noteAssign(const HighExpr &Dst, const HighExpr &Value) {
  if (Dst.Kind != ExprKind::Var)
    return;
  const unsigned Depth = depthOf(&Value);
  if (Depth && Dst.Var.Size == getTargetRegInfo(TargetArch).PointerSize)
    Depths[varKey(Dst.Var)] = Depth;
  else
    Depths.erase(varKey(Dst.Var));
}

ExprPtr ExceptionReads::rewrite(const ExprPtr &E) const {
  return rewrite(E, limits::kMaxCExprPrintDepth);
}

ExprPtr ExceptionReads::rewrite(const ExprPtr &E, unsigned Budget) const {
  if (!E || !Budget)
    return E;
  if (E->Kind == ExprKind::Load && E->Operands.size() == 1 && E->Type &&
      E->MemoryOrdering == NdMemoryOrdering::None &&
      E->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    const auto Word = frameDistance(E->Operands[0].get(), Frames, TargetArch);
    if (Word && Slot && *Word == *Slot &&
        E->Type->Size == getTargetRegInfo(TargetArch).PointerSize)
      return callOfRuntime(kExceptionInformation, E->Type);
    if (E->Type->Size == sizeof(int32_t) &&
        ((Word && CodeSlots && CodeSlots->count(*Word)) ||
         depthOf(E->Operands[0].get()) == 2))
      return callOfRuntime(kExceptionCode, E->Type);
  }
  ExprPtr Result = E;
  for (size_t I = 0; I < E->Operands.size(); ++I) {
    ExprPtr Operand = rewrite(E->Operands[I], Budget - 1);
    if (Operand == E->Operands[I])
      continue;
    if (Result == E)
      Result = std::make_shared<HighExpr>(*E);
    Result->Operands[I] = std::move(Operand);
  }
  return Result == E ? Result : keepViewValid(std::move(Result));
}

namespace {

const std::map<VarKey, int64_t> NoFrames;

/// One expression for a filter body: its assignments folded into what reads
/// them and its branches into conditional expressions.
class FilterFolder {
public:
  /// Whether a write to the frame word at a distance from the entry stack
  /// pointer is the filter's own business: it says whether the store can go,
  /// and takes the value in case that makes it GetExceptionCode()'s.
  using WriteIsPrivate = std::function<bool(int64_t, const HighExpr &)>;

  explicit FilterFolder(const FilterFrame &Frame)
      : Frames(Frame.Frames ? *Frame.Frames : NoFrames),
        TargetArch(Frame.TargetArch),
        Reads(Frames, Frame.PointersSlot, Frame.TargetArch),
        IsPrivate(Frame.IsPrivate), StackFloor(Frame.StackFloor) {}

  ExprPtr fold(const std::vector<HighStmt> &Body) {
    indexLabels(Body, nullptr);
    walkStmts(Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
        Assigned.insert(varKey(S.Dst->Var));
      forEachRhsExpr(S, [&](const ExprPtr &E) { countReads(*E); });
    });
    // A read may need memory to hold a write that was left out, maybe one of
    // another way when the filter runs again: that write stays the next time.
    while (true) {
      Now = {};
      LeftOut.clear();
      ExprPtr Value = foldList(Body, 0, nullptr);
      if (llvm::none_of(LeftOut,
                        [&](const Bytes &Word) { return isFound(Word); }))
        return Value;
    }
  }

private:
  struct Rest {
    const std::vector<HighStmt> *List;
    size_t From;
    const Rest *Next;
  };

  const std::map<VarKey, int64_t> &Frames;
  Arch TargetArch;
  ExceptionReads Reads;
  WriteIsPrivate IsPrivate;
  /// Where the frame's own stack ends: a write below it is a call's argument.
  std::optional<int64_t> StackFloor;
  /// Bytes of the frame, from the first to the one behind the last.
  using Bytes = std::pair<int64_t, int64_t>;
  /// What the filter last wrote to some bytes of the frame, while anything but
  /// memory can say it.
  struct Word {
    Bytes At;
    ExprPtr Value;
    /// A word of the filter's own, which nothing it calls changes.
    bool IsOwn;
  };
  /// What the filter knows where it stands.
  struct Known {
    std::map<VarKey, ExprPtr> Values;
    /// Whose value something has read that must not run twice.
    std::set<VarKey> Taken;
    std::vector<Word> Words;
    /// Whether a variable, or a word of the filter's own, has the value of a
    /// call, or of anything else that does something, that nothing has read
    /// yet: nothing else that can be seen can run first, since it would then
    /// run after it.
    bool Unread = false;
  };
  Known Now;
  /// What the filter reads as it finds it, on any way, and the words whose
  /// writes were left out.
  std::vector<Bytes> Found, LeftOut;
  /// Where a jump lands in the lists of the body: an `if` jumping past what it
  /// guards holds no statement the jump's target is in.
  struct Label {
    const std::vector<HighStmt> *List;
    size_t Index;
    const Rest *Next;
  };
  std::map<va_t, Label> Labels;
  size_t Budget = limits::ir::kSEHFilterValueBudget;
  /// The filter's reads of each variable, and the variables it sets.
  std::map<VarKey, unsigned> ReadCounts;
  std::set<VarKey> Assigned;
  /// How many such values went from where the filter made them into what reads
  /// them.
  unsigned Moved = 0;

  void noteMove(const ExprPtr &Value) {
    if (!acts(Value))
      return;
    Now.Unread = false;
    ++Moved;
  }

  void countReads(const HighExpr &E) {
    if (E.Kind == ExprKind::Var)
      ++ReadCounts[varKey(E.Var)];
    for (const ExprPtr &Operand : E.Operands)
      if (Operand)
        countReads(*Operand);
  }

  /// Whether evaluating \p E does something besides giving its value.
  static bool acts(const ExprPtr &E) { return E && highEvaluationActs(*E); }

  void indexLabels(const std::vector<HighStmt> &List, const Rest *Next) {
    for (size_t I = 0; I < List.size(); ++I)
      if (List[I].Addr && List[I].Addr != InvalidVA)
        Labels.emplace(List[I].Addr, Label{&List, I, Next});
  }

  ExprPtr substitute(const ExprPtr &E) {
    if (!E || !Budget)
      return nullptr;
    --Budget;
    switch (E->Kind) {
    case ExprKind::Const:
      return E;
    case ExprKind::Var: {
      if (E->Var.Kind == MedVar::Param || isEntryStackPointer(*E, TargetArch))
        return E;
      const auto Value = Now.Values.find(varKey(E->Var));
      if (Value != Now.Values.end()) {
        if (runsOnce(Value->second) && !Now.Taken.insert(varKey(E->Var)).second)
          return nullptr;
        noteMove(Value->second);
        return Value->second;
      }
      const auto Frame = Frames.find(varKey(E->Var));
      if (Frame == Frames.end())
        return nullptr;
      return frameAddress(*E, Frame->second);
    }
    case ExprKind::Load:
      if (E->MemoryOrdering != NdMemoryOrdering::None)
        return nullptr;
      [[fallthrough]];
    case ExprKind::BinOp:
    case ExprKind::UnaryOp:
    case ExprKind::Cast:
    case ExprKind::BitCast:
    case ExprKind::Call: {
      if (E->Kind == ExprKind::Call &&
          (E->IsIndirectCall || E->IntrinsicId != Intrinsic::None ||
           E->DoesNotReturn))
        return nullptr;
      auto Copy = std::make_shared<HighExpr>(*E);
      for (size_t I = 0; I < Copy->Operands.size(); ++I) {
        ExprPtr &Operand = Copy->Operands[I];
        const unsigned Before = Moved;
        ExprPtr Value = substitute(Operand);
        // The filter did it on every way; C may skip this operand.
        if (Moved != Before && highOperandMayBeSkipped(*E, I))
          return nullptr;
        // A callee can name a register the filter never set, which reads as the
        // unknown value it is in any statement.
        if (!Value && E->Kind == ExprKind::Call && Operand &&
            Operand->Kind == ExprKind::Var &&
            Operand->Var.Kind == MedVar::Reg &&
            !Assigned.count(varKey(Operand->Var)))
          Value = Operand;
        if (!(Operand = std::move(Value)))
          return nullptr;
        // What runs next finds the memory this leaves.
        if (I == 0 && runsInTurn(*E) && acts(Operand))
          changeMemory(/*Anywhere=*/true);
      }
      // Resolve the address before consulting the same memory as a store.
      // A temporary can name a private word, or even a call's stack argument.
      if (Copy->Kind == ExprKind::Load && !Copy->Operands.empty() &&
          isPlain(*Copy))
        if (const auto At =
                frameDistance(Copy->Operands[0].get(), Frames, TargetArch)) {
          // A registration frame can place the exception pointers below
          // the saved SP. Only that exact runtime word is available here.
          if (isBelowFrame(*At)) {
            ExprPtr Value = Reads.rewrite(Copy);
            return callsNamed(Value.get(), kExceptionInformation) ? Value
                                                                  : nullptr;
          }
          const Bytes Read(*At, *At + widthOf(Copy->Type));
          const auto Same = llvm::find_if(
              Now.Words, [&](const Word &W) { return W.At == Read; });
          if (Same != Now.Words.end()) {
            ExprPtr Value = Same->Value;
            if (runsOnce(Value))
              Now.Words.erase(Same);
            noteMove(Value);
            return viewed(std::move(Value), Copy->Type);
          }
          Found.push_back(Read);
        }
      return readable(Reads.rewrite(keepViewValid(std::move(Copy))));
    }
    default:
      return nullptr;
    }
  }

  static bool hasSize(const ExprPtr &E, uint16_t Size) {
    return E && E->Type && E->Type->Size == Size;
  }

  /// What is zero just where \p E is: past its views, but none that drops
  /// bits.
  static const HighExpr *zeroWith(const HighExpr *E) {
    while (const HighExpr *Inner = E ? viewedBy(*E) : nullptr) {
      if (!E->Type || !Inner->Type || Inner->Type->Size > E->Type->Size)
        return E;
      E = Inner;
    }
    return E;
  }

  /// \p E as the source says it, which the function's own statements get from
  /// passes a filter's value does not go through: `a - b == 0` is how the
  /// machine compares, and a wrapping sum is unsigned.
  static ExprPtr readable(ExprPtr E) {
    if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
      return E;
    if (E->Op == NdOp::INT_ADD || E->Op == NdOp::INT_SUB) {
      if (!E->Type || E->Type->Kind != NdTypeKind::Int || !E->Type->IsSigned)
        return E;
      const TypeRef Unsigned = NdType::makeInt(E->Type->Size, /*S=*/false);
      auto Sum = std::make_shared<HighExpr>(*E);
      Sum->Type = Unsigned;
      for (ExprPtr &Operand : Sum->Operands)
        if (hasSize(Operand, Unsigned->Size) &&
            Operand->Kind == ExprKind::Load) {
          Operand = std::make_shared<HighExpr>(*Operand);
          Operand->Type = Unsigned;
        }
      return Sum;
    }
    if (E->Op != NdOp::INT_EQUAL && E->Op != NdOp::INT_NOTEQUAL)
      return E;
    const HighExpr *Zero = peelViews(E->Operands[1].get());
    const HighExpr *Left = zeroWith(E->Operands[0].get());
    if (!Zero || Zero->Kind != ExprKind::Const || Zero->ConstVal || !Left ||
        Left->Kind != ExprKind::BinOp || Left->Operands.size() != 2)
      return E;
    ExprPtr A = Left->Operands[0];
    ExprPtr B = Left->Operands[1];
    if (!Left->Type || !hasSize(A, Left->Type->Size) ||
        !hasSize(B, Left->Type->Size))
      return E;
    if (Left->Op == NdOp::INT_ADD) {
      if (B->Kind != ExprKind::Const)
        return E;
      const uint16_t Size = B->Type->Size;
      const uint64_t Mask = Size >= sizeof(uint64_t)
                                ? ~uint64_t{0}
                                : (uint64_t{1} << (Size * 8)) - 1;
      B = HighExpr::makeConst((0 - B->ConstVal) & Mask, Size,
                              ConstantAddressProvenance::Scalar);
    } else if (Left->Op != NdOp::INT_SUB) {
      return E;
    }
    auto Compare = std::make_shared<HighExpr>(*E);
    Compare->Operands = {std::move(A), std::move(B)};
    return Compare;
  }

  /// What a comparison's value is whatever width carries it.
  static ExprPtr comparisonOf(ExprPtr E) {
    const HighExpr *Inner = peelViews(E.get());
    if (Inner && Inner->Kind == ExprKind::BinOp &&
        (Inner->Op == NdOp::INT_EQUAL || Inner->Op == NdOp::INT_NOTEQUAL ||
         Inner->Op == NdOp::INT_LESS || Inner->Op == NdOp::INT_SLESS ||
         Inner->Op == NdOp::INT_LESSEQUAL || Inner->Op == NdOp::INT_SLESSEQUAL))
      return std::make_shared<HighExpr>(*Inner);
    return E;
  }

  int64_t widthOf(const TypeRef &Type) const {
    return Type && Type->Size ? Type->Size
                              : getTargetRegInfo(TargetArch).PointerSize;
  }

  static bool isPlain(const HighExpr &Access) {
    return Access.MemoryOrdering == NdMemoryOrdering::None &&
           Access.MemoryAddressSpace == NdMemoryAddressSpace::Default;
  }

  /// The bits of \p Value read as \p Type.
  static ExprPtr viewed(ExprPtr Value, const TypeRef &Type) {
    const auto IsFloat = [](const TypeRef &T) {
      return T && T->Kind == NdTypeKind::Float;
    };
    return IsFloat(Value->Type) == IsFloat(Type)
               ? Value
               : HighExpr::makeBitCast(std::move(Value), Type);
  }

  /// Whether nobody but the filter changes what \p Address leads to while it
  /// runs: the function's frame, and the records the dispatcher hands it.
  bool isOwnMemory(const HighExpr *Address) const {
    // A pointer stored on the stack can lead to shared memory. Only the
    // stack word itself, and the dispatcher's own records, are private.
    if (frameDistance(Address, Frames, TargetArch))
      return true;
    return Reads.depthOf(Address) != 0;
  }

  /// Whether \p E may give something else, or do something again, where it is
  /// evaluated a second time.
  bool runsOnce(const ExprPtr &E) const { return acts(E) || readsShared(E); }

  /// Whether \p E reads memory another processor may write meanwhile.
  bool readsShared(const ExprPtr &E) const {
    return E && ((E->Kind == ExprKind::Load &&
                  (!isPlain(*E) || E->Operands.empty() ||
                   !isOwnMemory(E->Operands[0].get()))) ||
                 llvm::any_of(E->Operands, [&](const ExprPtr &Part) {
                   return readsShared(Part);
                 }));
  }

  /// Whether C runs the first part of \p E before any other.
  static bool runsInTurn(const HighExpr &E) {
    return E.Kind == ExprKind::BinOp && highOperandMayBeSkipped(E, 1);
  }

  /// Whether C leaves open in which order two parts of \p E run that may tell
  /// each other apart: a call beside a call or a read of memory.
  static bool orderIsOpen(const ExprPtr &E) {
    if (!E)
      return false;
    if (!runsInTurn(*E) && llvm::any_of(E->Operands, acts) &&
        llvm::count_if(E->Operands, [](const ExprPtr &Part) {
          return acts(Part) || hasLoad(Part);
        }) > 1)
      return true;
    return llvm::any_of(E->Operands, orderIsOpen);
  }

  static bool overlap(const Bytes &A, const Bytes &B) {
    return A.first < B.second && B.first < A.second;
  }

  /// The filter writes to \p At: what it knew of these bytes is over.  A null
  /// \p Value is one only memory says.
  void overwrite(const Bytes &At, ExprPtr Value, bool IsOwn) {
    llvm::erase_if(Now.Words, [&](const Word &W) { return overlap(W.At, At); });
    if (Value)
      Now.Words.push_back({At, std::move(Value), IsOwn});
  }

  /// Something that stays in the value changes memory: what was read before it
  /// cannot be read behind it.  With \p Anywhere, it may write any byte but
  /// the filter's own words.
  void changeMemory(bool Anywhere) {
    for (auto It = Now.Values.begin(); It != Now.Values.end();)
      It = hasLoad(It->second) ? Now.Values.erase(It) : std::next(It);
    llvm::erase_if(Now.Words, [&](const Word &W) {
      return hasLoad(W.Value) || (Anywhere && !W.IsOwn);
    });
  }

  /// Runs \p E here, behind what the value has run so far.  Fails where a call
  /// still waits for what reads it, or where C puts the parts of \p E in no
  /// order.  With \p Anywhere, \p E may write any byte but the filter's own.
  bool run(const ExprPtr &E, bool Anywhere = true) {
    if (Now.Unread || orderIsOpen(E))
      return false;
    if (acts(E))
      changeMemory(Anywhere);
    return true;
  }

  /// Has a variable, or a word of the filter's own, take \p Value, for what
  /// reads it to run.  Fails where another call still waits.
  bool hold(const ExprPtr &Value) {
    if (!acts(Value))
      return true;
    if (Now.Unread)
      return false;
    changeMemory(/*Anywhere=*/true);
    Now.Unread = true;
    return true;
  }

  bool isFound(const Bytes &Word) const {
    return llvm::any_of(Found,
                        [&](const Bytes &Read) { return overlap(Read, Word); });
  }

  /// Whether a frame word is on the stack the runtime calls the filter on,
  /// where the filter keeps a register or makes room with a `push`.
  bool isBelowFrame(int64_t At) const { return StackFloor && At < *StackFloor; }

  /// Whether the store of \p Value to \p Word can go: nothing but the filter
  /// reads the word, and it holds nothing from one run of the filter to the
  /// next.
  bool isOwnWord(const Bytes &Word, const HighExpr &Value) const {
    return IsPrivate && IsPrivate(Word.first, Value) && !isFound(Word);
  }

  /// \p First and then what follows the statement at \p I of \p List, as
  /// HighEHClause::FilterValue spells a comma.
  ExprPtr sequenced(ExprPtr First, const std::vector<HighStmt> &List, size_t I,
                    const struct Rest *Next) {
    ExprPtr Rest = foldList(List, I + 1, Next);
    if (!Rest)
      return nullptr;
    auto Sequence = std::make_shared<HighExpr>();
    Sequence->Kind = ExprKind::BinOp;
    Sequence->Op = NdOp::NOP;
    Sequence->Type = Rest->Type;
    Sequence->Operands = {std::move(First), std::move(Rest)};
    return Sequence;
  }

  static bool hasLoad(const ExprPtr &E) {
    if (!E)
      return false;
    if (E->Kind == ExprKind::Load)
      return true;
    return llvm::any_of(E->Operands, hasLoad);
  }

  ExprPtr frameAddress(const HighExpr &E, int64_t Offset) const {
    const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
    MedVar EntrySP;
    EntrySP.Kind = MedVar::Reg;
    EntrySP.TheArch = TargetArch;
    EntrySP.RegOff = TRI.StackPointer;
    EntrySP.Size = TRI.PointerSize;
    ExprPtr Result = HighExpr::makeVar(EntrySP, E.Type);
    if (Offset) {
      const bool Down = Offset < 0;
      Result = HighExpr::makeBinop(
          Down ? NdOp::INT_SUB : NdOp::INT_ADD, Result,
          HighExpr::makeConst(static_cast<uint64_t>(Down ? -Offset : Offset),
                              TRI.PointerSize,
                              ConstantAddressProvenance::Scalar));
      Result->Type = E.Type;
    }
    return Result;
  }

  /// Whether \p Address is on the stack the runtime calls a filter on, which
  /// the function's frame says nothing about: a call's stack argument.
  bool isOutgoingStackAddress(const HighExpr *Address) const {
    Address = peelViews(Address);
    while (Address && Address->Kind == ExprKind::BinOp &&
           Address->Operands.size() == 2 && Address->Op == NdOp::INT_SUB)
      Address = peelViews(Address->Operands[0].get());
    if (!Address)
      return false;
    return Address->Kind == ExprKind::Undef ||
           (Address->Kind == ExprKind::Var &&
            Address->Var.Kind == MedVar::Reg &&
            !isEntryStackPointer(*Address, TargetArch) &&
            Address->Var.RegOff == getTargetRegInfo(TargetArch).StackPointer);
  }

  ExprPtr foldList(const std::vector<HighStmt> &List, size_t From,
                   const Rest *Next) {
    for (size_t I = From; I < List.size(); ++I) {
      const HighStmt &S = List[I];
      switch (S.Kind) {
      case StmtKind::Nop:
        continue;
      case StmtKind::Block: {
        if (S.Body.empty())
          continue;
        const Rest After{&List, I + 1, Next};
        return foldList(S.Body, 0, &After);
      }
      case StmtKind::Assign: {
        if (!S.Dst || S.Dst->Kind != ExprKind::Var || !S.Val)
          return nullptr;
        // What a runtime entry starts from, such as a register it restores, is
        // not part of the value unless something reads it.  A call has to run.
        const unsigned Before = Moved;
        ExprPtr Value = substitute(S.Val);
        if (!Value) {
          if (acts(S.Val) || Moved != Before)
            return nullptr;
          Now.Values.erase(varKey(S.Dst->Var));
          continue;
        }
        // A call whose value nothing reads runs for what it does.
        if (acts(Value) && !ReadCounts.count(varKey(S.Dst->Var)))
          return run(Value) ? sequenced(std::move(Value), List, I, Next)
                            : nullptr;
        if (!hold(Value))
          return nullptr;
        Reads.noteAssign(*S.Dst, *Value);
        Now.Taken.erase(varKey(S.Dst->Var));
        Now.Values[varKey(S.Dst->Var)] = std::move(Value);
        continue;
      }
      case StmtKind::Store: {
        if (!S.StoreAddr || !S.StoreVal)
          return nullptr;
        // A call's stack argument goes with the call.
        if (isOutgoingStackAddress(S.StoreAddr.get())) {
          if (acts(S.StoreVal))
            return nullptr;
          continue;
        }
        ExprPtr Address = substitute(S.StoreAddr);
        if (!Address)
          return nullptr;
        const bool Plain =
            S.MemoryOrdering == NdMemoryOrdering::None &&
            S.MemoryAddressSpace == NdMemoryAddressSpace::Default;
        const auto At = Plain ? frameDistance(Address.get(), Frames, TargetArch)
                              : std::nullopt;
        // What the stack below the frame holds is no business of the value.
        if (At && isBelowFrame(*At)) {
          if (acts(S.StoreVal))
            return nullptr;
          continue;
        }
        ExprPtr Value = substitute(S.StoreVal);
        if (!Value)
          return nullptr;
        std::optional<Bytes> Written;
        if (At)
          Written.emplace(*At, *At + widthOf(Value->Type));
        // The filter's own word goes: what reads it takes the value.
        if (Written && isOwnWord(*Written, *Value)) {
          if (!hold(Value))
            return nullptr;
          LeftOut.push_back(*Written);
          overwrite(*Written, std::move(Value), /*IsOwn=*/true);
          continue;
        }
        auto Write = std::make_shared<HighExpr>();
        Write->Kind = ExprKind::Store;
        Write->MemoryOrdering = S.MemoryOrdering;
        Write->MemoryAddressSpace = S.MemoryAddressSpace;
        Write->Type = Value->Type;
        Write->Operands = {std::move(Address), Value};
        if (!run(Write, /*Anywhere=*/!Written || acts(Value)))
          return nullptr;
        // Behind a write that stays the word holds the value.  One that runs a
        // call or reads memory would do so again.
        if (Written)
          overwrite(*Written,
                    acts(Value) || hasLoad(Value) ? nullptr : std::move(Value),
                    /*IsOwn=*/false);
        return sequenced(std::move(Write), List, I, Next);
      }
      case StmtKind::Call:
      case StmtKind::ExprStmt: {
        // A call run for what it does, whose value nothing reads.
        ExprPtr Effect =
            substitute(S.Kind == StmtKind::Call ? S.CallExpr : S.Val);
        return Effect && run(Effect)
                   ? sequenced(std::move(Effect), List, I, Next)
                   : nullptr;
      }
      case StmtKind::Return: {
        ExprPtr Value = S.RetVal ? substitute(S.RetVal) : nullptr;
        return Value && run(Value) ? comparisonOf(std::move(Value)) : nullptr;
      }
      case StmtKind::Goto: {
        const auto Target = Labels.find(S.GotoTarget);
        if (Target == Labels.end() || !Budget)
          return nullptr;
        --Budget;
        return foldList(*Target->second.List, Target->second.Index,
                        Target->second.Next);
      }
      case StmtKind::If:
      case StmtKind::IfElse: {
        ExprPtr Cond = substitute(S.Cond);
        if (!Cond || !run(Cond))
          return nullptr;
        const Known Before = Now;
        const Rest After{&List, I + 1, Next};
        ExprPtr Then = foldList(S.Body, 0, &After);
        Now = Before;
        ExprPtr Else = foldList(S.ElseBody, 0, &After);
        Now = Before;
        if (!Then || !Else)
          return nullptr;
        // The source compares for what it wants; the branch jumps past it.
        if (Cond->Kind == ExprKind::BinOp && Cond->Op == NdOp::INT_NOTEQUAL) {
          Cond = std::make_shared<HighExpr>(*Cond);
          Cond->Op = NdOp::INT_EQUAL;
          std::swap(Then, Else);
        }
        auto Select = std::make_shared<HighExpr>();
        Select->Kind = ExprKind::BinOp;
        Select->Op = NdOp::SELECT;
        // A comparison on one way is narrower than what another way returns.
        Select->Type =
            widthOf(Else->Type) > widthOf(Then->Type) ? Else->Type : Then->Type;
        Select->Operands = {std::move(Cond), std::move(Then), std::move(Else)};
        return Select;
      }
      default:
        return nullptr;
      }
    }
    return Next ? foldList(*Next->List, Next->From, Next->Next) : nullptr;
  }
};

} // namespace

ExprPtr foldFilterBody(const std::vector<HighStmt> &Body,
                       const FilterFrame &Frame) {
  return FilterFolder(Frame).fold(Body);
}

} // namespace neverd::seh_filter
