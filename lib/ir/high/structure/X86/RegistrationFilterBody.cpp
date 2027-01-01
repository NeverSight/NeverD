//===- RegistrationFilterBody.cpp - Inline x86 filters
//---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A filter in an x86 registration runs on a separate stack and can see
/// its parent's locals. Keep both sets of addresses distinct when folding
/// the body into an __except expression.
///
//===----------------------------------------------------------------------===//

#include "RegistrationFilterBody.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::seh_filter {
namespace {

const std::map<VarKey, int64_t> NoFrames;

bool runsCode(const ExprPtr &E) { return E && highEvaluationActs(*E); }

bool hasLoad(const ExprPtr &E) {
  return E && (E->Kind == ExprKind::Load || hasLoad(E->IndirectTarget) ||
               llvm::any_of(E->Operands, hasLoad));
}

uint64_t sizeOf(const HighExpr &E) {
  if (E.Type && E.Type->Size)
    return E.Type->Size;
  return E.Kind == ExprKind::Var ? E.Var.Size : 0;
}

/// Whether \p E is a number nothing says is an address.
bool isNumber(const HighExpr &E) {
  return E.Kind == ExprKind::Const &&
         (E.ConstProvenance == ConstantAddressProvenance::Scalar ||
          E.ConstProvenance == ConstantAddressProvenance::Unknown);
}

/// \p E with a sum, a difference or a negation of numbers worked out: Clang
/// keeps the offsets of a filter's addresses in registers.
ExprPtr added(ExprPtr E) {
  const uint16_t Size = E->Type ? E->Type->Size : 0;
  const bool Negates = E->Kind == ExprKind::UnaryOp &&
                       E->Op == NdOp::INT_NEG2 && E->Operands.size() == 1;
  if ((!Negates && (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
                    (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB))) ||
      !llvm::all_of(E->Operands,
                    [](const ExprPtr &Of) { return isNumber(*Of); }) ||
      !Size || Size > sizeof(uint64_t))
    return E;
  const uint64_t First = E->Operands.front()->ConstVal;
  const uint64_t Second = E->Operands.back()->ConstVal;
  const uint64_t Sum = Negates                  ? 0 - First
                       : E->Op == NdOp::INT_ADD ? First + Second
                                                : First - Second;
  const bool Scalar = llvm::all_of(E->Operands, [](const ExprPtr &Of) {
    return Of->ConstProvenance == ConstantAddressProvenance::Scalar;
  });
  ExprPtr Number = HighExpr::makeConst(
      Sum & llvm::maskTrailingOnes<uint64_t>(Size * 8), Size,
      Scalar || Negates ? ConstantAddressProvenance::Scalar
                        : ConstantAddressProvenance::Unknown);
  Number->Type = E->Type;
  return Number;
}

/// The low \p Size bytes of \p Value, read as \p Type.
ExprPtr lowBytes(ExprPtr Value, uint64_t Size, const TypeRef &Type) {
  ExprPtr Low = HighExpr::makeBinop(
      NdOp::SUBBYTES, std::move(Value),
      HighExpr::makeConst(0, sizeof(uint32_t),
                          ConstantAddressProvenance::Scalar));
  Low->Type =
      Type ? Type : NdType::makeInt(static_cast<uint16_t>(Size), /*S=*/false);
  return Low;
}

/// One expression for a filter body: its assignments folded into what reads
/// them and its branches into conditional expressions.
///
/// A name stands for its value where that still says what it did when the
/// filter computed it: nothing since could change what it reads, and a call in
/// it has not run yet.  A value read after that is kept in a word where it is
/// computed, which only a second try can do, so the folding starts over with
/// one more value kept.
class RegistrationFilterFolder {
public:
  explicit RegistrationFilterFolder(const RegistrationFilterFrame &Frame)
      : Frame(Frame), Frames(Frame.Frames ? *Frame.Frames : NoFrames),
        TargetArch(Frame.TargetArch),
        Reads(Frames, Frame.PointersSlot, Frame.TargetArch) {}

  ExprPtr fold(const std::vector<HighStmt> &Body) {
    if (TargetArch != Arch::X86)
      return nullptr;
    noteLabels(Body, {});
    Rest Start{&Body, 0, {}};
    if (Frame.Entry) {
      const auto It = Labels.find(*Frame.Entry);
      if (It == Labels.end())
        return nullptr;
      Start = It->second;
    }
    walkStmts(Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
        Assigned.insert(varKey(S.Dst->Var));
      forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
        if (E)
          countReads(*E);
      });
    });
    for (unsigned Round = 0; Round < limits::ir::kSEHFilterValueRounds;
         ++Round) {
      placeKeptWords();
      Now = State();
      Memory.beginRound();
      LastRead.reset();
      LastReadWord.reset();
      Jumped.clear();
      Budget = Frame.Budget;
      StartOver = false;
      ExprPtr Value = foldList(*Start.List, Start.From, Start.After);
      if (!StartOver && !Memory.mustRepeat())
        return Value;
    }
    return nullptr;
  }

private:
  /// Where to go on: past the end of a list and at a `break`.
  struct Rest;
  struct Ways {
    const Rest *Next = nullptr;
    const Rest *Break = nullptr;
  };
  struct Rest {
    const std::vector<HighStmt> *List;
    size_t From;
    Ways After;
  };
  /// What a name stands for.
  struct Known {
    ExprPtr Value;
    uint16_t Size = 0;
    /// Something that ran since can have changed what a load in it read.
    bool Stale = false;
    /// A second reader would repeat a call or a read of shared memory.
    bool Read = false;
  };
  /// What the filter last wrote to a word it can still read back: null for a
  /// value it does not know, as that of a register it saves.
  struct Word {
    ExprPtr Value;
    uint64_t Size = 0;
    bool Stale = false;
    bool Read = false;
    /// The write is part of the expression, so the word itself holds the value.
    bool Stays = false;
    /// It saves what the runtime left in a register.
    bool Saves = false;
  };
  struct State {
    std::map<VarKey, Known> Values;
    std::map<int64_t, Word> Words;
    /// The call's value no one has read yet, in a name or in a word: nothing
    /// else that can be seen can run first, since it would then run after the
    /// call.
    std::optional<VarKey> Unread;
    std::optional<int64_t> UnreadWord;
  };
  struct KeptValue {
    uint16_t Size = 0;
    int64_t At = 0;
  };

  const RegistrationFilterFrame &Frame;
  std::map<VarKey, int64_t> Frames;
  Arch TargetArch;
  ExceptionReads Reads;
  FilterMemory Memory;
  /// Where a jump to an address lands: C labels the first statement there.
  std::map<va_t, Rest> Labels;
  /// What follows each statement a label is in, for the labels' ways on.
  std::deque<Rest> Followings;
  /// The statements the way at hand jumped to: one it comes back to is a loop.
  std::set<va_t> Jumped;
  /// The filter's reads of each variable.
  std::map<VarKey, unsigned> ReadCounts;
  std::set<VarKey> Assigned;
  State Now;
  size_t Budget = 0;
  /// What the expression keeps in words, as earlier rounds found it has to: the
  /// names with a word of their own, and the words whose writes stay, by
  /// whether they are the filter's own, as those move with the names' words.
  std::map<VarKey, KeptValue> KeptValues;
  std::set<std::pair<bool, int64_t>> KeptWords;
  /// The lowest address of its own stack the filter hands out, from OwnTop: a
  /// callee can reach what is there and above.
  std::optional<int64_t> HandedOut;
  bool StartOver = false;
  /// Where the stack the filter runs on starts, right below the kept words.
  int64_t OwnTop = 0;
  /// The deferred call or movable load read by this statement. If C may
  /// reorder it, keep it where it originally ran and fold again.
  std::optional<VarKey> LastRead;
  std::optional<int64_t> LastReadWord;

  void noteLabels(const std::vector<HighStmt> &List, Ways After) {
    for (size_t I = 0; I < List.size(); ++I) {
      const HighStmt &S = List[I];
      if (S.Addr && S.Addr != InvalidVA)
        Labels.emplace(S.Addr, Rest{&List, I, After});
      if (S.Kind != StmtKind::Block && S.Kind != StmtKind::If &&
          S.Kind != StmtKind::IfElse && S.Kind != StmtKind::Switch)
        continue;
      const Rest *Following =
          &Followings.emplace_back(Rest{&List, I + 1, After});
      const Ways Inside{Following,
                        S.Kind == StmtKind::Switch ? Following : After.Break};
      noteLabels(S.Body, Inside);
      noteLabels(S.ElseBody, Inside);
      for (const SwitchCase &Case : S.Cases)
        noteLabels(Case.Body, Inside);
      noteLabels(S.DefaultBody, Inside);
    }
  }

  void countReads(const HighExpr &E) {
    if (E.Kind == ExprKind::Var)
      ++ReadCounts[varKey(E.Var)];
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        countReads(*Child);
    });
  }

  /// Lay out what is free below the frame: the kept values and then the stack
  /// the filter runs on, whose first word is where its caller returns to.
  void placeKeptWords() {
    if (!Frame.FreeBelow)
      return;
    const int64_t Unit = getTargetRegInfo(TargetArch).PointerSize;
    OwnTop = *Frame.FreeBelow;
    OwnTop -= (OwnTop % Unit + Unit) % Unit;
    for (auto &[Name, Kept] : KeptValues) {
      OwnTop -= std::max<int64_t>(llvm::alignTo(Kept.Size, Unit), Unit);
      Kept.At = OwnTop;
    }
    if (Frame.Stack)
      Frames[Frame.Stack->Pointer] = OwnTop - Unit;
  }

  /// Whether the word at \p At is on the stack the filter runs on.
  bool isOwn(int64_t At) const {
    return Frame.FreeBelow && Frame.Stack && At < OwnTop;
  }

  std::pair<bool, int64_t> placeOf(int64_t At) const {
    return isOwn(At) ? std::make_pair(true, At - OwnTop)
                     : std::make_pair(false, At);
  }

  /// The value of \p Name has to be kept where it is computed.  This and the
  /// next start the folding over; what is not kept that way does not fold.
  void keepValue(const VarKey &Name) {
    const auto Held = Now.Values.find(Name);
    if (Frame.FreeBelow && Held != Now.Values.end() && Held->second.Size &&
        Held->second.Size <= sizeof(uint64_t) &&
        KeptValues.try_emplace(Name, KeptValue{Held->second.Size, 0}).second)
      StartOver = true;
  }

  /// The write of the word at \p At has to stay.
  void keepWord(int64_t At) {
    if (KeptWords.insert(placeOf(At)).second)
      StartOver = true;
  }

  bool pending() const { return Now.Unread || Now.UnreadWord; }

  void keepPending() {
    if (Now.Unread)
      keepValue(*Now.Unread);
    else if (Now.UnreadWord)
      keepWord(*Now.UnreadWord);
  }

  void keepLastRead() {
    if (LastRead)
      keepValue(*LastRead);
    else if (LastReadWord)
      keepWord(*LastReadWord);
  }

  std::optional<int64_t> distance(const ExprPtr &Address) const {
    return frameDistance(Address.get(), Frames, TargetArch);
  }

  /// Whether a callee or a store through another address can reach any of the
  /// \p Size bytes at \p At.
  bool isReachable(int64_t At, uint64_t Size) const {
    const int64_t End = At + std::max<int64_t>(static_cast<int64_t>(Size), 1);
    if (Frame.FreeBelow && At >= OwnTop && At < *Frame.FreeBelow)
      return false;
    if (isOwn(At))
      return HandedOut && End > OwnTop + *HandedOut;
    return !Frame.IsReachable || Frame.IsReachable(End - 1);
  }

  /// Whether \p E reads what a write of \p Size bytes at \p At changes, or
  /// without \p At one a callee or a store through some address makes.
  bool readsChange(const ExprPtr &E, std::optional<int64_t> At,
                   uint64_t Size) const {
    if (!E)
      return false;
    if (E->Kind == ExprKind::Load && !E->Operands.empty()) {
      const auto From = distance(E->Operands[0]);
      const int64_t Bytes = static_cast<int64_t>(sizeOf(*E));
      const bool Hit = From && At
                           ? *From < *At + static_cast<int64_t>(Size) &&
                                 *At < *From + std::max<int64_t>(Bytes, 1)
                       : From ? isReachable(*From, Bytes)
                       : At   ? isReachable(*At, Size)
                              : true;
      if (Hit)
        return true;
    }
    return readsChange(E->IndirectTarget, At, Size) ||
           llvm::any_of(E->Operands, [&](const ExprPtr &Operand) {
             return readsChange(Operand, At, Size);
           });
  }

  /// A write of \p Size bytes at \p At runs here, or without \p At a call or a
  /// store through some address.
  void changed(std::optional<int64_t> At = std::nullopt, uint64_t Size = 0) {
    for (auto &[Name, Held] : Now.Values)
      Held.Stale = Held.Stale || readsChange(Held.Value, At, Size);
    for (auto It = Now.Words.begin(); It != Now.Words.end();) {
      Word &Held = It->second;
      if (!At && !Held.Saves && isReachable(It->first, Held.Size)) {
        if (Held.Stays) {
          It = Now.Words.erase(It);
          continue;
        }
        // The callee can look at what the filter left there.  Only the compiler
        // knows of the word it keeps an <excpt.h> intrinsic's result in.
        if (Held.Value && (isOwn(It->first) || Frame.IsReachable) &&
            !callsNamed(Held.Value.get(), kExceptionCode) &&
            !callsNamed(Held.Value.get(), kExceptionInformation))
          keepWord(It->first);
      }
      Held.Stale = Held.Stale || readsChange(Held.Value, At, Size);
      ++It;
    }
  }

  /// The word at \p At holds \p New from here on.
  void writeWord(int64_t At, Word New) {
    const int64_t End = At + static_cast<int64_t>(New.Size);
    for (auto It = Now.Words.begin();
         It != Now.Words.end() && It->first < End;) {
      const Word &Held = It->second;
      const int64_t HeldEnd = It->first + static_cast<int64_t>(Held.Size);
      if (HeldEnd <= At) {
        ++It;
        continue;
      }
      // The call runs all the same, though nothing reads what it returned.
      if (Now.UnreadWord == It->first)
        keepWord(It->first);
      // Only the frame can say the bytes of both.
      if ((It->first < At || HeldEnd > End) && Held.Value && New.Value &&
          !(Held.Stays && New.Stays)) {
        keepWord(It->first);
        keepWord(At);
      }
      It = Now.Words.erase(It);
    }
    Now.Words[At] = std::move(New);
  }

  /// What a load of \p Size bytes at \p At reads where the filter knows more
  /// than the address: null for a value it does not know, nothing for a load
  /// that stays one.
  std::optional<ExprPtr> wordRead(int64_t At, uint64_t Size,
                                  const TypeRef &Type) {
    if (const auto Exact = Now.Words.find(At);
        Exact != Now.Words.end() && Size <= Exact->second.Size) {
      Word &Held = Exact->second;
      if (!Held.Value)
        return ExprPtr();
      if (Held.Stale || Held.Read) {
        if (Held.Stays)
          return std::nullopt;
        keepWord(At);
        return ExprPtr();
      }
      Held.Read = Reads.readsShared(Held.Value);
      if (runsCode(Held.Value)) {
        Held.Read = true;
        LastReadWord = At;
        LastRead.reset();
        if (Now.UnreadWord == At)
          Now.UnreadWord.reset();
      } else if (!LastRead && !LastReadWord && !Held.Stays &&
                 readsChange(Held.Value, std::nullopt, 0)) {
        LastReadWord = At;
      }
      return Size == Held.Size ? Held.Value : lowBytes(Held.Value, Size, Type);
    }
    const int64_t End = At + static_cast<int64_t>(Size);
    bool Any = false;
    std::vector<int64_t> Dropped;
    for (const auto &[Part, Held] : Now.Words) {
      if (Part >= End || Part + static_cast<int64_t>(Held.Size) <= At)
        continue;
      if (!Held.Value)
        return ExprPtr();
      Any = true;
      if (!Held.Stays)
        Dropped.push_back(Part);
    }
    for (const int64_t Part : Dropped)
      keepWord(Part);
    if (!Dropped.empty() || (!Any && isOwn(At) && !isReachable(At, Size)))
      return ExprPtr();
    return std::nullopt;
  }

  /// Note the addresses of its own stack that \p E hands on: the filter cannot
  /// follow what happens to those words any more.
  void handOut(const ExprPtr &E) {
    if (!E)
      return;
    if (const auto At = distance(E)) {
      if (isOwn(*At) && (!HandedOut || *At - OwnTop < *HandedOut)) {
        HandedOut = *At - OwnTop;
        StartOver = true;
      }
      return;
    }
    if (E->Kind == ExprKind::Load && !E->Operands.empty() &&
        distance(E->Operands[0]))
      return;
    E->forEachChildExpr([&](const ExprPtr &Child) { handOut(Child); });
  }

  ExprPtr frameAddress(const TypeRef &Type, int64_t Offset) const {
    const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
    MedVar EntrySP;
    EntrySP.Kind = MedVar::Reg;
    EntrySP.TheArch = TargetArch;
    EntrySP.RegOff = TRI.StackPointer;
    EntrySP.Size = TRI.PointerSize;
    ExprPtr Result = HighExpr::makeVar(EntrySP, Type);
    if (Offset) {
      const bool Down = Offset < 0;
      Result = HighExpr::makeBinop(
          Down ? NdOp::INT_SUB : NdOp::INT_ADD, Result,
          HighExpr::makeConst(static_cast<uint64_t>(Down ? -Offset : Offset),
                              TRI.PointerSize,
                              ConstantAddressProvenance::Scalar));
      Result->Type = Type;
    }
    return Result;
  }

  /// \p Address with all it adds to a place in the frame in one distance, so
  /// that `frame + 36 + index * 4 - 40` names the word it starts from.
  ExprPtr gathered(ExprPtr Address) const {
    int64_t Offset = 0;
    bool InFrame = false;
    std::vector<ExprPtr> Others;
    const auto Gather = [&](const auto &Self, const ExprPtr &E) -> void {
      if (const auto At = InFrame ? std::nullopt : distance(E)) {
        InFrame = true;
        Offset += *At;
      } else if (isNumber(*E)) {
        Offset += llvm::SignExtend64<32>(E->ConstVal);
      } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_ADD &&
                 E->Operands.size() == 2) {
        Self(Self, E->Operands[0]);
        Self(Self, E->Operands[1]);
      } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_SUB &&
                 E->Operands.size() == 2 && isNumber(*E->Operands[1])) {
        Self(Self, E->Operands[0]);
        Offset -= llvm::SignExtend64<32>(E->Operands[1]->ConstVal);
      } else {
        Others.push_back(E);
      }
    };
    Gather(Gather, Address);
    if (!InFrame)
      return Address;
    const TypeRef Type = Address->Type;
    Address = frameAddress(Type, llvm::SignExtend64<32>(Offset));
    for (ExprPtr &Other : Others) {
      Address = HighExpr::makeBinop(NdOp::INT_ADD, Address, std::move(Other));
      Address->Type = Type;
    }
    return Address;
  }

  ExprPtr valueOf(const ExprPtr &E) {
    if (E->Var.Kind == MedVar::Param || isEntryStackPointer(*E, TargetArch))
      return E;
    const VarKey Name = varKey(E->Var);
    if (const auto It = Now.Values.find(Name); It != Now.Values.end()) {
      Known &Held = It->second;
      if (Held.Stale || Held.Read) {
        keepValue(Name);
        return nullptr;
      }
      Held.Read = Reads.readsShared(Held.Value);
      if (runsCode(Held.Value)) {
        Held.Read = true;
        LastRead = Name;
        LastReadWord.reset();
        if (Now.Unread == Name)
          Now.Unread.reset();
      } else if (!LastRead && !LastReadWord &&
                 readsChange(Held.Value, std::nullopt, 0)) {
        LastRead = Name;
      }
      return Held.Value;
    }
    const auto Place = Frames.find(Name);
    return Place == Frames.end() ? nullptr
                                 : frameAddress(E->Type, Place->second);
  }

  ExprPtr loaded(const HighExpr &E) {
    if (E.Operands.size() != 1 || !sizeOf(E) ||
        E.MemoryOrdering != NdMemoryOrdering::None ||
        E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return nullptr;
    ExprPtr Address = substitute(E.Operands[0]);
    if (!Address)
      return nullptr;
    if (const auto At = distance(Address)) {
      if (auto Held = wordRead(*At, sizeOf(E), E.Type))
        return E.SourceObservedLoad ? nullptr : std::move(*Held);
      if (!Frame.FreeBelow || *At >= *Frame.FreeBelow)
        Memory.read({*At, *At + static_cast<int64_t>(sizeOf(E))});
      if (Frame.Stack)
        Address = frameAddress(Address->Type, *At);
    } else {
      handOut(Address);
      if (StartOver)
        return nullptr;
      if (Frame.Stack)
        Address = gathered(std::move(Address));
    }
    auto Copy = std::make_shared<HighExpr>(E);
    Copy->Operands[0] = std::move(Address);
    return readableFilterValue(Reads.rewrite(keepViewValid(std::move(Copy))));
  }

  ExprPtr called(const HighExpr &E) {
    if (E.IntrinsicId != Intrinsic::None || E.DoesNotReturn ||
        E.IsIndirectCall != static_cast<bool>(E.IndirectTarget))
      return nullptr;
    auto Copy = std::make_shared<HighExpr>(E);
    if (E.IndirectTarget &&
        !(Copy->IndirectTarget = substitute(E.IndirectTarget)))
      return nullptr;
    for (ExprPtr &Operand : Copy->Operands) {
      const bool Available = Budget != 0;
      ExprPtr Value = substitute(Operand);
      // A callee can name a register the filter never set, which reads as the
      // unknown value it is in any statement.
      if (!Value && Available && !StartOver && Operand &&
          (Operand->Kind == ExprKind::Undef ||
           (Operand->Kind == ExprKind::Var &&
            Operand->Var.Kind == MedVar::Reg &&
            !Assigned.count(varKey(Operand->Var)))))
        Value = Operand;
      if (!(Operand = std::move(Value)))
        return nullptr;
      handOut(Operand);
    }
    if (StartOver)
      return nullptr;
    return Reads.rewrite(keepViewValid(std::move(Copy)));
  }

  /// \p E in terms of what holds here, or null when something it reads is not
  /// known.
  ExprPtr substitute(const ExprPtr &E) {
    if (!E || !Budget || StartOver)
      return nullptr;
    --Budget;
    // The function's statements have the stack a filter runs on right below the
    // frame, where the function itself can push what it calls with.
    if (Frame.FreeBelow && Frame.Stack)
      if (const auto At = frameDistance(E.get(), NoFrames, TargetArch);
          At && *At < Frame.Stack->Top)
        return frameAddress(E->Type, *At - Frame.Stack->Top + OwnTop);
    switch (E->Kind) {
    case ExprKind::Const:
      return E;
    case ExprKind::Var:
      return valueOf(E);
    case ExprKind::Load:
      return loaded(*E);
    case ExprKind::Call:
      return called(*E);
    case ExprKind::BinOp:
    case ExprKind::UnaryOp:
    case ExprKind::Cast:
    case ExprKind::BitCast: {
      auto Copy = std::make_shared<HighExpr>(*E);
      for (size_t I = 0; I != Copy->Operands.size(); ++I) {
        // A call in the test has already run when the selected operand
        // reads the frame, even if both are in one HighIR expression.
        if (I == 1 && highOperandMayBeSkipped(*E, I) &&
            runsCode(E->Operands.front()))
          changed();
        const bool Pending = pending();
        ExprPtr &Operand = Copy->Operands[I];
        if (!(Operand = substitute(Operand)))
          return nullptr;
        // A prior assignment ran on both paths. Moving its call to one
        // operand of a conditional could skip it entirely.
        if (Pending && !pending() && highOperandMayBeSkipped(*E, I)) {
          keepLastRead();
          return nullptr;
        }
      }
      return readableFilterValue(
          Reads.rewrite(keepViewValid(added(std::move(Copy)))));
    }
    default:
      return nullptr;
    }
  }

  /// Whether C can run parts of \p E in another order than the filter did: it
  /// puts none on the operands of an operator or the arguments of a call.
  bool isUnordered(const ExprPtr &E) const {
    struct Parts {
      bool Calls = false;
      bool Loads = false;
      bool Mixed = false;
    };
    const auto PartsOf = [&](const auto &Self, const ExprPtr &Of) -> Parts {
      Parts All;
      if (!Of)
        return All;
      const bool Ordered = highOperandMayBeSkipped(*Of, 1) ||
                           (Of->Kind == ExprKind::BinOp && Of->Op == NdOp::NOP);
      Of->forEachChildExpr([&](const ExprPtr &Child) {
        const Parts One = Self(Self, Child);
        All.Mixed |= One.Mixed ||
                     (!Ordered && ((All.Calls && (One.Calls || One.Loads)) ||
                                   (All.Loads && One.Calls)));
        All.Calls |= One.Calls;
        All.Loads |= One.Loads;
      });
      if ((Of->Kind == ExprKind::Call &&
           !callsNamed(Of.get(), kExceptionCode) &&
           !callsNamed(Of.get(), kExceptionInformation)) ||
          Of->SourceObservedLoad ||
          Of->MemoryOrdering != NdMemoryOrdering::None ||
          Of->Op == NdOp::ATOMIC_ADD || Of->Op == NdOp::ATOMIC_XCHG ||
          Of->Op == NdOp::ATOMIC_CMPXCHG) {
        All.Calls = true;
        All.Loads = false;
      } else if (Of->Kind == ExprKind::Load) {
        All.Loads = All.Loads || readsChange(Of, std::nullopt, 0);
      }
      return All;
    };
    return PartsOf(PartsOf, E).Mixed;
  }

  /// The value of \p E, a statement's one expression, in an order C keeps.
  ExprPtr taken(const ExprPtr &E) {
    LastRead.reset();
    LastReadWord.reset();
    ExprPtr Value = substitute(E);
    if (!Value || StartOver)
      return nullptr;
    if (isUnordered(Value)) {
      keepLastRead();
      return nullptr;
    }
    return Value;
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
            !Now.Values.count(varKey(Address->Var)) &&
            !Frames.count(varKey(Address->Var)) &&
            Address->Var.RegOff == getTargetRegInfo(TargetArch).StackPointer);
  }

  static ExprPtr written(ExprPtr Address, ExprPtr Value) {
    auto Write = std::make_shared<HighExpr>();
    Write->Kind = ExprKind::Store;
    Write->Type = Value->Type;
    Write->Operands = {std::move(Address), std::move(Value)};
    return Write;
  }

  /// What the filter does at the statement \p I of \p List and then the rest.
  ExprPtr then(ExprPtr Effect, const std::vector<HighStmt> &List, size_t I,
               Ways After) {
    ExprPtr Value = StartOver ? nullptr : foldList(List, I + 1, After);
    return Value ? sequenceFilter(std::move(Effect), std::move(Value))
                 : nullptr;
  }

  /// The assignment \p S, whose value goes with whatever reads the name.  What
  /// is left of it to run here, a call or a write, is \p Effect.  False when
  /// it does not fold.
  bool assign(const HighStmt &S, ExprPtr &Effect) {
    if (!S.Dst || S.Dst->Kind != ExprKind::Var || !S.Val)
      return false;
    const VarKey Name = varKey(S.Dst->Var);
    ExprPtr Value = taken(S.Val);
    // The call before this has to run, whoever reads what it returned.
    if (!StartOver && Now.Unread == Name) {
      keepPending();
      return false;
    }
    if (!Value) {
      // What a runtime entry starts from, such as a register it restores, is
      // not part of the value unless something reads it.  A call has to run.
      Now.Values.erase(Name);
      return !StartOver && !runsCode(S.Val);
    }
    const auto Kept = KeptValues.find(Name);
    const bool Calls = runsCode(Value);
    // The same call has to run before another, and before a load read after it.
    if (pending() && (Calls || Kept != KeptValues.end() ||
                      readsChange(Value, std::nullopt, 0))) {
      keepPending();
      return false;
    }
    if (runsCode(S.Val))
      changed();
    // A call whose value nothing reads runs for what it does.
    if (Calls && !ReadCounts.count(Name)) {
      Effect = std::move(Value);
      return true;
    }
    const uint16_t Size = S.Dst->Var.Size;
    if (Kept == KeptValues.end()) {
      if (Calls)
        Now.Unread = Name;
      Now.Values[Name] = {std::move(Value), Size};
      return true;
    }
    if (sizeOf(*Value) != Size) {
      auto Sized = std::make_shared<HighExpr>();
      Sized->Kind = ExprKind::Cast;
      Sized->Type = Sized->CastTo = NdType::makeInt(Size, /*S=*/false);
      Sized->Operands = {std::move(Value)};
      Value = std::move(Sized);
    }
    const int64_t At = Kept->second.At;
    changed(At, Size);
    const TypeRef Pointer =
        NdType::makeInt(getTargetRegInfo(TargetArch).PointerSize, /*S=*/false);
    Now.Values[Name] = {
        HighExpr::makeLoad(frameAddress(Pointer, At), Value->Type), Size};
    Effect = written(frameAddress(Pointer, At), std::move(Value));
    return true;
  }

  /// The same for the write \p S.
  bool store(const HighStmt &S, ExprPtr &Effect) {
    if (!S.StoreAddr || !S.StoreVal || !sizeOf(*S.StoreVal) ||
        S.MemoryOrdering != NdMemoryOrdering::None ||
        S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    // Argument setup is consumed by the call. An independent effect in
    // either expression must still be evaluated.
    if (isOutgoingStackAddress(S.StoreAddr.get()))
      return !runsCode(S.StoreAddr) && !runsCode(S.StoreVal);
    LastRead.reset();
    LastReadWord.reset();
    ExprPtr Address = substitute(S.StoreAddr);
    if (!Address)
      return false;
    const auto At = distance(Address);
    const uint64_t Size = sizeOf(*S.StoreVal);
    // The exception information intrinsic describes the original pointer,
    // never bytes that the filter overwrote.
    if (At && Frame.PointersSlot &&
        *At < *Frame.PointersSlot + int64_t(sizeof(uint32_t)) &&
        *Frame.PointersSlot < *At + static_cast<int64_t>(Size))
      return false;
    ExprPtr Value = substitute(S.StoreVal);
    if (StartOver)
      return false;
    if (!Value) {
      // It keeps a register for the time it runs, or makes room.
      if (!At || !isOwn(*At) || runsCode(S.StoreVal))
        return false;
      writeWord(*At, {nullptr, Size});
      return true;
    }
    if (sizeOf(*Value) != Size)
      return false;
    const bool Calls = runsCode(Value);
    if (runsCode(S.StoreVal))
      changed();
    const bool Saves = S.StoreVal->Kind == ExprKind::Var &&
                       Frames.count(varKey(S.StoreVal->Var)) && At &&
                       isOwn(*At);
    // The filter's own word goes: the read of it takes the value, a call's
    // before anything else can be seen to run.
    const bool Private =
        At && !KeptWords.count(placeOf(*At)) &&
        (isOwn(*At)
             ? Saves || !isReachable(*At, Size)
             : Frame.IsPrivate &&
                   !Memory.observes({*At, *At + static_cast<int64_t>(Size)}) &&
                   Frame.IsPrivate(*At, *Value));
    if (pending() && (Calls || !Private)) {
      keepPending();
      return false;
    }
    if (Private) {
      // The write can disappear, but its value may still run as the
      // left operand of a comma, even when the slot is never read.
      if (isUnordered(Value)) {
        keepLastRead();
        return false;
      }
      if (!isOwn(*At))
        Memory.omit({*At, *At + static_cast<int64_t>(Size)});
      writeWord(*At, {std::move(Value), Size, false, false, false, Saves});
      if (Calls)
        Now.UnreadWord = *At;
      return true;
    }
    if (!At)
      handOut(Address);
    if (Frame.Stack)
      Address = gathered(std::move(Address));
    handOut(Value);
    Effect = written(std::move(Address), Value);
    if (isUnordered(Effect)) {
      keepLastRead();
      return false;
    }
    changed(At, Size);
    if (At) {
      // A read of the word reads it, where its value would run the call again
      // or says something else by now.
      const bool Stale = Calls || hasLoad(Value);
      writeWord(*At, {std::move(Value), Size, Stale, false, true});
    }
    return true;
  }

  ExprPtr foldList(const std::vector<HighStmt> &List, size_t From, Ways After) {
    for (size_t I = From; I < List.size(); ++I) {
      const HighStmt &S = List[I];
      const Rest Following{&List, I + 1, After};
      switch (S.Kind) {
      case StmtKind::Nop:
        continue;
      case StmtKind::Block:
        if (S.Body.empty())
          continue;
        return foldList(S.Body, 0, {&Following, After.Break});
      case StmtKind::Assign:
      case StmtKind::Store: {
        ExprPtr Effect;
        if (!(S.Kind == StmtKind::Assign ? assign(S, Effect)
                                         : store(S, Effect)) ||
            StartOver)
          return nullptr;
        if (!Effect)
          continue;
        return then(std::move(Effect), List, I, After);
      }
      case StmtKind::Call:
      case StmtKind::ExprStmt: {
        // A call run for what it does, whose value nothing reads.
        const ExprPtr &Run = S.Kind == StmtKind::Call ? S.CallExpr : S.Val;
        ExprPtr Effect = taken(Run);
        if (!Effect)
          return nullptr;
        if (!runsCode(Effect) && !hasLoad(Effect))
          continue;
        if (pending()) {
          keepPending();
          return nullptr;
        }
        if (runsCode(Run))
          changed();
        return then(std::move(Effect), List, I, After);
      }
      case StmtKind::Return: {
        ExprPtr Value = S.RetVal ? taken(S.RetVal) : nullptr;
        if (!Value)
          return nullptr;
        Value = filterComparison(std::move(Value));
        if (!pending())
          return Value;
        // Nothing reads what the last call returned on this way.
        return sequenceFilter(Now.Unread ? Now.Values.at(*Now.Unread).Value
                                         : Now.Words.at(*Now.UnreadWord).Value,
                              std::move(Value));
      }
      case StmtKind::Goto: {
        const auto Target = Labels.find(S.GotoTarget);
        if (Target == Labels.end() || !Jumped.insert(S.GotoTarget).second)
          return nullptr;
        const Rest &To = Target->second;
        ExprPtr Value = foldList(*To.List, To.From, To.After);
        Jumped.erase(S.GotoTarget);
        return Value;
      }
      case StmtKind::Break:
        return After.Break ? foldList(*After.Break->List, After.Break->From,
                                      After.Break->After)
                           : nullptr;
      case StmtKind::If:
      case StmtKind::IfElse: {
        ExprPtr Cond = taken(S.Cond);
        if (!Cond)
          return nullptr;
        if (pending()) {
          keepPending();
          return nullptr;
        }
        if (runsCode(S.Cond))
          changed();
        if (StartOver)
          return nullptr;
        const State Before = Now;
        ExprPtr Then = foldList(S.Body, 0, {&Following, After.Break});
        if (!Then)
          return nullptr;
        Now = Before;
        ExprPtr Else = foldList(S.ElseBody, 0, {&Following, After.Break});
        return Else ? filterChoice(std::move(Cond), std::move(Then),
                                   std::move(Else))
                    : nullptr;
      }
      case StmtKind::Switch:
        return foldSwitch(S, Following);
      default:
        return nullptr;
      }
    }
    return After.Next ? foldList(*After.Next->List, After.Next->From,
                                 After.Next->After)
                      : nullptr;
  }

  /// A `switch` as one comparison after another, each case with all that runs
  /// from there on.
  ExprPtr foldSwitch(const HighStmt &S, const Rest &Following) {
    ExprPtr Value = taken(S.SwitchExpr);
    if (!Value)
      return nullptr;
    // Each comparison reads it again.
    if (pending() || runsCode(Value) || Reads.readsShared(Value)) {
      if (pending())
        keepPending();
      else
        keepLastRead();
      return nullptr;
    }
    const uint16_t Size = static_cast<uint16_t>(sizeOf(*Value));
    if (!Size || Size > sizeof(uint64_t))
      return nullptr;
    const State Before = Now;
    ExprPtr Result = foldList(S.DefaultBody, 0, {&Following, &Following});
    for (size_t I = S.Cases.size(); Result && I-- > 0;) {
      size_t Runs = I;
      while (Runs < S.Cases.size() && S.Cases[Runs].FallsThrough &&
             S.Cases[Runs].Body.empty())
        ++Runs;
      if (Runs == S.Cases.size() || S.Cases[Runs].FallsThrough)
        return nullptr;
      Now = Before;
      ExprPtr Arm = foldList(S.Cases[Runs].Body, 0, {&Following, &Following});
      if (!Arm)
        return nullptr;
      const uint64_t Mask = Size >= sizeof(uint64_t)
                                ? ~uint64_t{0}
                                : (uint64_t{1} << (Size * 8)) - 1;
      Result = filterChoice(
          HighExpr::makeBinop(
              NdOp::INT_EQUAL, Value,
              HighExpr::makeConst(S.Cases[I].Value & Mask, Size,
                                  ConstantAddressProvenance::Scalar)),
          std::move(Arm), std::move(Result));
    }
    return Result;
  }
};

} // namespace

ExprPtr foldRegistrationFilterBody(const std::vector<HighStmt> &Body,
                                   const RegistrationFilterFrame &Frame) {
  return RegistrationFilterFolder(Frame).fold(Body);
}

} // namespace neverd::seh_filter
