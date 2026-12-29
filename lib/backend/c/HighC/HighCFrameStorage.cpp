//===- HighCFrameStorage.cpp - Layout of a function's frame bytes ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A frame whose address leaves its function prints as one object, because the
/// bytes around that address belong to it. The return address, the registers a
/// prologue saves and the arguments of calls do not: the C compiler lays those
/// out again. The storage leaves them out where the frame's regions say what
/// lies between them (FrameRegion), and a region no address leaves is not in
/// it at all.
///
//===----------------------------------------------------------------------===//

#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/ir/FrameAddressWalk.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// What a function does with a value that can be the address of a frame byte.
struct AddressUse {
  /// The distance it goes from there first.
  int64_t Step = 0;
  /// How many bytes it accesses there. With none it hands the address on.
  uint64_t Bytes = 0;
  /// The variable that takes the address instead.
  std::optional<unsigned> Variable = std::nullopt;
  /// Whether it goes from there by what nothing here follows.
  bool Moves = false;
  /// The variable whose value is taken off it.
  std::optional<unsigned> Less = std::nullopt;
};

} // namespace

std::optional<uint64_t> HighCWriter::frameStorageOffset(int64_t Disp) const {
  if (CompactStorage)
    return CompactStorage->offsetOf(Disp);
  return static_cast<uint64_t>(Disp) - static_cast<uint64_t>(FrameRecordStart);
}

void HighCWriter::splitFrameStorage(llvm::ArrayRef<FrameRegion> Regions,
                                    llvm::ArrayRef<uint64_t> Alignments,
                                    uint64_t FrameBaseOffset, bool NamesBase) {
  std::vector<FramePiece> Pieces;
  for (size_t I = 0; I < Regions.size(); ++I) {
    const FrameRegion &Region = Regions[I];
    if (Alignments[I]) {
      Pieces.push_back({Region, Alignments[I]});
      continue;
    }
    for (auto Member = FrameRecordMembers.lower_bound(Region.Begin);
         Member != FrameRecordMembers.end() && Member->first < Region.End;
         ++Member)
      Member->second.Alone = true;
  }
  CompactStorage =
      layOutFrameStorage(std::move(Pieces), FrameBaseOffset, NamesBase);
}

bool HighCWriter::frameAddressesKeepTheirRuns(
    const HighFunc &Func, llvm::ArrayRef<FrameRegion> Runs, bool Indexed,
    llvm::function_ref<bool(const HighStmt &)> Prints) const {
  // What takes the value of each variable that prints by its name, and of each
  // frame address the function forms.
  std::vector<llvm::SmallVector<AddressUse, 4>> Uses;
  std::vector<std::pair<int64_t, AddressUse>> Starts;
  llvm::StringMap<unsigned> Numbers;
  const auto NumberOf = [&](llvm::StringRef Name) {
    const auto [It, New] =
        Numbers.try_emplace(Name, static_cast<unsigned>(Uses.size()));
    if (New)
      Uses.emplace_back();
    return It->second;
  };
  // Without a use the value is a number only, but its parts may hold more.
  std::function<void(const HighExpr &, std::optional<AddressUse>)> Visit;
  const auto VisitAll = [&](llvm::ArrayRef<ExprPtr> Parts,
                            std::optional<AddressUse> Use) {
    for (const ExprPtr &Part : Parts)
      if (Part)
        Visit(*Part, Use);
  };
  const auto Accesses = [&](const HighExpr &Address, const TypeRef &Type) {
    AddressUse Use;
    Use.Bytes = Type && Type->Size ? Type->Size : 1;
    Visit(Address, Use);
  };
  const AddressUse HandsOn;
  Visit = [&](const HighExpr &Whole, std::optional<AddressUse> Use) {
    const HighExpr &E = *unwrapIntegerView(&Whole);
    if (const auto Disp = certifiedFrameStorageDisplacement(E)) {
      if (Use)
        Starts.push_back({*Disp, *Use});
      return;
    }
    if (isNamedValueExpr(E)) {
      if (const std::string Name = varName(E.Var); Use && !Name.empty())
        Uses[NumberOf(Name)].push_back(*Use);
      return;
    }
    const llvm::ArrayRef<ExprPtr> Parts = E.Operands;
    if (E.Kind == ExprKind::Load && !Parts.empty() && Parts[0]) {
      Accesses(*Parts[0], E.Type);
      return;
    }
    if (E.Kind == ExprKind::Store && Parts.size() == 2 && Parts[0] &&
        Parts[1]) {
      Accesses(*Parts[0], Parts[1]->Type);
      Visit(*Parts[1], HandsOn);
      return;
    }
    if (E.Kind == ExprKind::Call) {
      // A check the frame's layout answers prints nothing.
      if (!frameStorageAlignmentHolds(E))
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Visit(*Child, HandsOn);
        });
      return;
    }
    const bool Binary = E.Kind == ExprKind::BinOp;
    if (Binary && E.Op == NdOp::SELECT && Parts.size() == 3) {
      VisitAll(Parts.take_front(), std::nullopt);
      VisitAll(Parts.drop_front(), Use);
      return;
    }
    if (Binary &&
        (E.Op == NdOp::ATOMIC_ADD || E.Op == NdOp::ATOMIC_XCHG ||
         E.Op == NdOp::ATOMIC_CMPXCHG) &&
        !Parts.empty() && Parts[0]) {
      if (!E.SourceReturnSlotOffset)
        Accesses(*Parts[0], E.Type);
      VisitAll(Parts.drop_front(), HandsOn);
      return;
    }
    const auto Literal = [&](size_t I) -> const HighExpr * {
      const HighExpr *Part = I < Parts.size() && Parts[I]
                                 ? unwrapIntegerView(Parts[I].get())
                                 : nullptr;
      return Part && Part->Kind == ExprKind::Const ? Part : nullptr;
    };
    const bool Sums =
        Binary && (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB);
    const bool Masks = Binary && E.Op == NdOp::INT_AND;
    const bool Tags = Binary && E.Op == NdOp::INT_OR;
    if (Use && (Sums || Masks || Tags) && Parts.size() == 2 && Parts[0] &&
        Parts[1]) {
      const unsigned From = !Literal(1) && E.Op != NdOp::INT_SUB && Literal(0);
      const HighExpr *By = Literal(1 - From);
      // A tag goes into bits the storage's alignment leaves clear. A mask
      // without the highest bit keeps a number.
      if (By &&
          (Sums || (Tags && certifiedFrameStorageDisplacement(*Parts[From])))) {
        const int64_t Step = By->Type && By->Type->Size == 4
                                 ? static_cast<int32_t>(By->ConstVal)
                                 : static_cast<int64_t>(By->ConstVal);
        Use->Moves |= E.Op == NdOp::INT_SUB
                          ? llvm::SubOverflow(Use->Step, Step, Use->Step)
                          : llvm::AddOverflow(Use->Step, Step, Use->Step);
        Visit(*Parts[From], Use);
        return;
      }
      if (Masks && By && E.Type && E.Type->Size &&
          E.Type->Size <= sizeof(uint64_t) &&
          !(By->ConstVal >> (8 * E.Type->Size - 1) & 1)) {
        Visit(*Parts[From], std::nullopt);
        return;
      }
      Use->Moves = true;
      if (E.Op == NdOp::INT_SUB) {
        Use->Less = static_cast<unsigned>(Uses.size());
        Uses.push_back({HandsOn});
        AddressUse Taken;
        Taken.Variable = Use->Less;
        Visit(*Parts[1], Taken);
        Visit(*Parts[0], Use);
        return;
      }
      VisitAll(Parts, Use);
      return;
    }
    VisitAll(Parts, Use && !(Binary && readsFrameNumber(E.Op))
                        ? std::optional(HandsOn)
                        : std::nullopt);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (!Prints(S))
      return;
    std::optional<AddressUse> Assigned = HandsOn;
    if (S.Dst && S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty() &&
        S.Dst->Operands[0]) {
      Accesses(*S.Dst->Operands[0], S.Dst->Type);
    } else if (S.Dst && isNamedValueExpr(*S.Dst)) {
      const std::string Name = varName(S.Dst->Var);
      // An alias prints as the place it holds.
      if (FrameAliases.count(Name) && !AmbiguousFrameAliases.count(Name))
        return;
      Assigned->Variable = NumberOf(Name);
    } else if (S.Dst) {
      Visit(*S.Dst, HandsOn);
    } else {
      Assigned = std::nullopt;
    }
    if (S.Val)
      Visit(*S.Val, Assigned);
    if (S.StoreAddr)
      Accesses(*S.StoreAddr, S.StoreVal ? S.StoreVal->Type : nullptr);
    for (const ExprPtr *E : {&S.StoreVal, &S.RetVal})
      if (*E)
        Visit(**E, HandsOn);
    for (const ExprPtr *E : {&S.Cond, &S.CallExpr, &S.SwitchExpr})
      if (*E)
        Visit(**E, std::nullopt);
    for (const HighEHClause &Clause : S.EHClauses)
      if (Clause.FilterValue)
        Visit(*Clause.FilterValue, std::nullopt);
  });

  // The variables a frame address comes to.
  llvm::BitVector Holding(Uses.size());
  llvm::SmallVector<unsigned> Work;
  const auto Reach = [&](const AddressUse &Use) {
    if (!Use.Variable || Holding.test(*Use.Variable))
      return;
    Holding.set(*Use.Variable);
    Work.push_back(*Use.Variable);
  };
  for (const auto &Start : Starts)
    Reach(Start.second);
  while (!Work.empty())
    llvm::for_each(Uses[Work.pop_back_val()], Reach);
  // What moves by a distance nothing here follows may leave its object. The
  // distance of two frame addresses is a number.
  const auto Leaves = [&](const AddressUse &Use) {
    return Runs.size() > 1 && !Indexed &&
           !(Use.Less && Holding.test(*Use.Less));
  };
  size_t Budget = limits::ir::kFrameRegionWork;
  for (const auto &[Disp, Use] : Starts) {
    // The first address past a run belongs to it where none begins there.
    const FrameRegion *Run = llvm::find_if(Runs, [&](const FrameRegion &R) {
      return R.Begin <= Disp && Disp < R.End;
    });
    if (Run == Runs.end())
      Run = llvm::find_if(Runs,
                          [&](const FrameRegion &R) { return R.End == Disp; });
    const auto Holds = [&](const FrameRegion &Bytes) {
      return Run->Begin <= Bytes.Begin && Bytes.End <= Run->End;
    };
    int64_t At;
    if (Run == Runs.end() || llvm::AddOverflow(Disp, Use.Step, At))
      return false;
    if (Use.Moves) {
      if (Leaves(Use))
        return false;
      continue;
    }
    if (!Use.Variable) {
      if (!Holds({At, At + static_cast<int64_t>(Use.Bytes)}))
        return false;
      continue;
    }
    FrameAddressWalk<unsigned> Walk(*Use.Variable, At);
    while (const auto Place = Walk.next()) {
      for (const AddressUse &Next : Uses[Place->Value]) {
        int64_t To;
        if (!Budget-- || (Next.Moves && Leaves(Next)) ||
            llvm::AddOverflow(Place->Disp, Next.Step, To))
          return false;
        if (Next.Moves)
          continue;
        if (Next.Variable)
          Walk.leadsTo(*Next.Variable, To);
        else
          Walk.reaches(To, Next.Bytes);
      }
    }
    if (!Walk.complete() || !llvm::all_of(Walk.reached(), Holds))
      return false;
  }
  return true;
}

void HighCWriter::writeFrameRecord(llvm::StringRef Tag,
                                   llvm::ArrayRef<FramePiece> Pieces,
                                   uint64_t Size, uint64_t Alignment) {
  std::set<std::string> Names;
  for (const auto &Entry : FrameRecordMembers)
    Names.insert(Entry.second.Name);
  const auto Place = [&](const FramePiece &Piece, uint64_t At) {
    return Piece.Region.Begin + static_cast<int64_t>(At - Piece.Offset);
  };
  // The first piece that ends behind the byte at \p At.
  const auto Holding = [&](uint64_t At) {
    return llvm::find_if(Pieces, [&](const FramePiece &Piece) {
      return At < Piece.Offset + Piece.size();
    });
  };
  CFrameRecordMembers Record(
      Opts.TheArch, Opts.Format, std::move(Names),
      [&](uint64_t At, uint64_t End) -> CFrameBytes {
        const auto Piece = Holding(At);
        if (Piece == Pieces.end())
          return {false, false, End};
        if (At < Piece->Offset)
          return {false, false, std::min(End, Piece->Offset)};
        const int64_t Disp = Place(*Piece, At);
        const int64_t Past =
            std::min(Disp + static_cast<int64_t>(End - At), Piece->Region.End);
        auto [Used, Until] = FrameReadBytes.from(Disp, Past);
        bool Reached = false;
        if (!Used)
          std::tie(Reached, Until) = FrameReachedBytes.from(Disp, Until);
        return {Used, Reached, At + static_cast<uint64_t>(Until - Disp)};
      },
      [&](uint64_t At) { return frameSlotName(Place(*Holding(At), At)); });
  for (const FramePiece &Piece : Pieces)
    for (auto Entry = FrameRecordMembers.lower_bound(Piece.Region.Begin);
         Entry != FrameRecordMembers.end() && Entry->first < Piece.Region.End;
         ++Entry) {
      const auto &[Disp, Member] = *Entry;
      Record.add(Piece.Offset +
                     static_cast<uint64_t>(Disp - Piece.Region.Begin),
                 Member.Type, Member.Size,
                 Member.Type ? declarationToC(Member.Type, Member.Name)
                             : "uint8_t " + Member.Name + "[" +
                                   std::to_string(Member.Size) + "]");
    }
  Record.finish(Size);
  emitIndent(1);
  OS << Record.alignedTo(Alignment) << Tag << " {\n"
     << Record.text(std::string(4 * 2, ' '));
  emitIndent(1);
  OS << "}";
}

std::string
HighCWriter::writeSplitFrameStorage(const HighFunc &Func,
                                    const std::string &FrameBaseInit) {
  const int64_t Residue = static_cast<int64_t>(
      syntheticEntryStackResidue(Opts.TheArch, Opts.Format, Func.EntryKind));
  for (const auto &[Disp, Member] : FrameRecordMembers) {
    if (!Member.Alone)
      continue;
    DeferredDecl Decl;
    // An access of the storage's alignment relies on it.
    if (Member.Size >= kSyntheticStackAlignment &&
        (Disp + Residue) % kSyntheticStackAlignment == 0)
      Decl.Text = "_Alignas(" + std::to_string(kSyntheticStackAlignment) +
                  ") " +
                  (Member.Type ? declarationToC(Member.Type, Member.Name)
                               : "uint8_t " + Member.Name + "[" +
                                     std::to_string(Member.Size) + "]");
    else if (Member.Type)
      Decl.Type = Member.Type;
    else
      Decl.Text =
          "uint8_t " + Member.Name + "[" + std::to_string(Member.Size) + "]";
    if (Member.Type && Member.Type->Kind == NdTypeKind::Int &&
        !Member.Type->IsEnum)
      DeclaredCTypes.emplace(Member.Name, Member.Type);
    DeferredDecls.emplace(Member.Name, std::move(Decl));
  }

  const std::string Storage = kFrameStorageName.str();
  // The architectural value is formed in integer space: the entry stack
  // pointer may lie outside what the storage holds.
  const int64_t Place = CompactStorage->EntryPlace;
  const std::string Entry =
      !Place ? ""
             : (Place < 0 ? " - " : " + ") +
                   std::to_string(Place < 0 ? 0 - static_cast<uint64_t>(Place)
                                            : static_cast<uint64_t>(Place));
  // Nothing lives in it. An address the function only reads as a number still
  // differs from every other activation's.
  if (CompactStorage->Pieces.empty())
    return CompactStorage->Size
               ? "_Alignas(" + std::to_string(CompactStorage->Alignment) +
                     ") uint8_t " + Storage + "[" +
                     std::to_string(CompactStorage->Size) + "];\n" +
                     FrameBaseInit + Storage + Entry
               : "";
  writeFrameRecord("struct frame_" + llvm::utohexstr(Func.Entry),
                   CompactStorage->Pieces, CompactStorage->Size,
                   CompactStorage->Alignment);
  OS << " " << Storage << ";\n";
  return FrameBaseInit + "&" + Storage + Entry;
}

} // namespace neverd
