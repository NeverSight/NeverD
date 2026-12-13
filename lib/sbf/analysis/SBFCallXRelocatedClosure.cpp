//===- SBFCallXRelocatedClosure.cpp - Code-address provenance closure ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXRelocatedClosure.h"

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/image/SBFVersion.h"
#include "neverd/sbf/runtime/SBFOpcodes.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <map>
#include <optional>
#include <set>
#include <utility>

namespace neverd::sbf {
namespace {

// A Rust vtable holds drop glue (or zero), size and alignment, then methods.
constexpr size_t kVTableHeaderWords = 3;
constexpr uint64_t kWordBytes = sizeof(uint64_t);
constexpr uint64_t kMaxVTableAlignment = 4096;
constexpr uint64_t kMaxVTableSize = uint64_t(1) << 32;

class RelocatedClosure {
public:
  explicit RelocatedClosure(const SBFProgram &P)
      : Program(P), Low(P.Low), Count(P.Low.Instructions.size()) {}

  CallXRelocatedClosure run() {
    collectDataWords();
    collectMaterializations();
    findPanicSinks();
    return reach();
  }

private:
  const SBFProgram &Program;
  const LowIR &Low;
  size_t Count;

  /// Aligned eight-byte words outside the text, sorted by address.
  std::vector<std::pair<va_t, uint64_t>> Words;
  /// Materializing slot -> code slots its immediate releases.
  llvm::DenseMap<size_t, std::vector<size_t>> Releases;
  /// Code slots released whether or not anything reachable refers to them.
  std::set<size_t> AlwaysReleased;
  /// Direct callees from which no path reaches an EXIT.
  std::set<size_t> NoReturn;
  /// The NoReturn callees that reach no CALLX, CPI or unresolved call.
  std::set<size_t> Sinks;
  size_t VTableCount = 0;
  size_t UnreferencedVTableShapes = 0;
  size_t LooseCodeWords = 0;

  const LowInstruction *at(size_t Slot) const {
    if (Slot >= Count)
      return nullptr;
    const LowInstruction &I = Low.Instructions[Slot];
    if (I.IsContinuation || I.isInvalid() || !I.Info)
      return nullptr;
    return &I;
  }

  /// The slot a CALLX to Value enters, if executing it does not fault.
  std::optional<size_t> codeSlot(uint64_t Value) const {
    const auto Slot = rawCallXTargetSlot(Value, Low.TextAddress, Count);
    if (!Slot || !at(*Slot))
      return std::nullopt;
    return Slot;
  }

  bool inText(va_t Address) const {
    return Address >= Low.TextAddress &&
           Address - Low.TextAddress < Count * kInstructionSize;
  }

  static bool isLDDW(const LowInstruction &I) {
    return I.Info->Op == Operation::LoadImm && I.SlotWidth == kLDDWSlotCount;
  }

  /// The value an instruction writes verbatim: an LDDW immediate, or a move
  /// immediate, which can reach read-only data at address 0 in SBF v3.
  static std::optional<uint64_t> materialized(const LowInstruction &I) {
    if (isLDDW(I))
      return I.Immediate;
    if (I.Info->Op == Operation::Mov && I.Info->Form == OperandForm::DstImm)
      return I.Info->Width == 32
                 ? uint64_t(static_cast<uint32_t>(I.RawImmediate))
                 : I.Immediate;
    return std::nullopt;
  }

  /// Calls F with every eight bytes outside the text, at any offset.
  template <typename Fn> void forEachDataWord(Fn F) const {
    for (const ProgramRegion &Region : Program.ExecutableImage.regions())
      for (size_t Offset = 0; Offset + kWordBytes <= Region.Bytes.size();
           ++Offset) {
        const va_t Address = Region.Address + Offset;
        if (!inText(Address))
          F(Address,
            llvm::support::endian::read64le(Region.Bytes.data() + Offset));
      }
  }

  static bool isCallX(const LowInstruction &I) {
    return I.Info->Op == Operation::CallX;
  }

  /// The function a CALL enters. CALLX targets come from released addresses.
  static std::optional<size_t> directCallee(const LowInstruction &I) {
    if (isCallX(I) || I.Call != CallKind::Internal)
      return std::nullopt;
    return I.CallTarget;
  }

  static bool neverReturns(const LowInstruction &I) {
    return I.Call == CallKind::Syscall && I.Syscall &&
           I.Syscall->ReturnKind == SyscallReturnKind::Never;
  }

  /// Whether control comes back from the call, given the proven NoReturn
  /// callees. The slot after a non-returning call often starts another
  /// function.
  bool returnsFrom(const LowInstruction &I,
                   const std::set<size_t> &Proven) const {
    const auto Callee = directCallee(I);
    return !neverReturns(I) && !(Callee && Proven.contains(*Callee));
  }

  /// A known syscall that does not invoke another program.
  static bool isLocalSyscall(const LowInstruction &I) {
    return I.Call == CallKind::Syscall && I.Syscall &&
           !hasEffect(I.Syscall->Effects, SyscallEffect::CPI);
  }

  void collectDataWords() {
    for (const ProgramRegion &Region : Program.ExecutableImage.regions())
      for (size_t Offset =
               (kWordBytes - Region.Address % kWordBytes) % kWordBytes;
           Offset + kWordBytes <= Region.Bytes.size(); Offset += kWordBytes) {
        const va_t Address = Region.Address + Offset;
        if (!inText(Address))
          Words.emplace_back(Address, llvm::support::endian::read64le(
                                          Region.Bytes.data() + Offset));
      }
    llvm::sort(Words, llvm::less_first());
  }

  /// Release code words outside every vtable and vtables data refers to,
  /// at any byte offset; record what each materialization releases otherwise.
  void collectMaterializations() {
    struct Shape {
      size_t First;
      size_t End;
      std::optional<size_t> DropSlot;
    };
    std::vector<Shape> Shapes;
    for (size_t I = 0; I + kVTableHeaderWords < Words.size(); ++I) {
      const va_t Base = Words[I].first;
      // Addresses are unique and aligned, so this makes the header contiguous.
      if (Words[I + kVTableHeaderWords].first !=
          Base + kVTableHeaderWords * kWordBytes)
        continue;
      const uint64_t Drop = Words[I].second;
      const uint64_t Size = Words[I + 1].second;
      const uint64_t Align = Words[I + 2].second;
      const auto DropSlot = codeSlot(Drop);
      if ((Drop && !DropSlot) || !llvm::isPowerOf2_64(Align) ||
          Align > kMaxVTableAlignment || Size > kMaxVTableSize ||
          Size % Align || !codeSlot(Words[I + kVTableHeaderWords].second))
        continue;
      size_t End = I + kVTableHeaderWords;
      while (End < Words.size() &&
             Words[End].first == Base + (End - I) * kWordBytes &&
             codeSlot(Words[End].second))
        ++End;
      Shapes.push_back({I, End, DropSlot});
    }
    // A fat pointer refers to a vtable by its first word. A shape that no LDDW
    // or data word refers to that way can be part of a larger static, such as
    // an array of structs holding function pointers, so its code words stay
    // loose. Move immediates only release; a small constant can equal a
    // read-only address in SBF v3.
    llvm::DenseSet<va_t> Bases, Referenced;
    for (const Shape &S : Shapes)
      Bases.insert(Words[S.First].first);
    const auto Refer = [&](uint64_t Value) {
      if (Bases.contains(Value))
        Referenced.insert(Value);
    };
    for (size_t Slot = 0; Slot < Count; ++Slot)
      if (const LowInstruction *I = at(Slot); I && isLDDW(*I))
        Refer(I->Immediate);
    forEachDataWord([&](va_t, uint64_t Word) { Refer(Word); });

    std::vector<std::vector<size_t>> Tables;
    llvm::DenseMap<va_t, llvm::SmallVector<uint32_t, 1>> TablesAt;
    llvm::DenseSet<va_t> Members;
    for (const Shape &S : Shapes) {
      const va_t Base = Words[S.First].first;
      if (!Referenced.contains(Base)) {
        ++UnreferencedVTableShapes;
        continue;
      }
      const auto Index = static_cast<uint32_t>(Tables.size());
      std::vector<size_t> &Methods = Tables.emplace_back();
      if (S.DropSlot) {
        Methods.push_back(*S.DropSlot);
        Members.insert(Base);
      }
      for (size_t Word = S.First; Word < S.End; ++Word) {
        TablesAt[Words[Word].first].push_back(Index);
        if (Word >= S.First + kVTableHeaderWords) {
          Methods.push_back(*codeSlot(Words[Word].second));
          Members.insert(Words[Word].first);
        }
      }
    }
    VTableCount = Tables.size();
    const auto Containing = [&](uint64_t Address) {
      return TablesAt.find(Address & ~(kWordBytes - 1));
    };
    // A packed static can hold either at an unaligned offset.
    forEachDataWord([&](va_t Address, uint64_t Word) {
      if (const auto Slot = codeSlot(Word);
          Slot && !Members.contains(Address)) {
        ++LooseCodeWords;
        AlwaysReleased.insert(*Slot);
      }
      // Data that points into a vtable can reach a CALLX without any LDDW.
      if (const auto It = Containing(Word); It != TablesAt.end())
        for (uint32_t Index : It->second)
          AlwaysReleased.insert(Tables[Index].begin(), Tables[Index].end());
    });
    for (size_t Slot = 0; Slot < Count; ++Slot) {
      const LowInstruction *I = at(Slot);
      const auto Value = I ? materialized(*I) : std::nullopt;
      if (!Value)
        continue;
      std::vector<size_t> Targets;
      if (const auto Code = codeSlot(*Value))
        Targets.push_back(*Code);
      if (const auto It = Containing(*Value); It != TablesAt.end())
        for (uint32_t Index : It->second)
          llvm::append_range(Targets, Tables[Index]);
      if (!Targets.empty())
        Releases.try_emplace(Slot, std::move(Targets));
    }
  }

  /// Slots the instruction may continue to. Calls are excluded; the caller
  /// decides whether control returns from them.
  template <typename Fn>
  void branchSuccessors(const LowInstruction &I, Fn F) const {
    if (I.Info->isExit())
      return;
    if (I.Info->Op == Operation::Jump) {
      if (I.BranchTarget)
        F(*I.BranchTarget);
      return;
    }
    if (I.Info->isConditionalBranch() && I.BranchTarget)
      F(*I.BranchTarget);
    F(I.Slot + I.SlotWidth);
  }

  /// Whether a path from Entry reaches an EXIT, with calls to NoReturn and
  /// never-returning syscalls ending their paths. Other calls return.
  bool mayReturn(size_t Entry, const std::set<size_t> &Proven) const {
    std::vector<size_t> Work{Entry};
    llvm::DenseSet<size_t> Seen;
    while (!Work.empty()) {
      const size_t Slot = Work.back();
      Work.pop_back();
      if (!Seen.insert(Slot).second)
        continue;
      const LowInstruction *I = at(Slot);
      if (!I)
        continue; // A fault does not return.
      if (I->Info->isExit())
        return true;
      if (I->Info->isCall()) {
        if (returnsFrom(*I, Proven))
          Work.push_back(Slot + I->SlotWidth);
        continue;
      }
      branchSuccessors(*I, [&](size_t S) { Work.push_back(S); });
    }
    return false;
  }

  /// Direct callees of the code Entry reaches without entering them, and
  /// whether that code contains a CALLX, a CPI or an unresolved call.
  std::pair<std::vector<size_t>, bool> body(size_t Entry) const {
    std::vector<size_t> Work{Entry}, Callees;
    llvm::DenseSet<size_t> Seen;
    bool Opaque = false;
    while (!Work.empty()) {
      const size_t Slot = Work.back();
      Work.pop_back();
      if (!Seen.insert(Slot).second)
        continue;
      const LowInstruction *I = at(Slot);
      if (!I)
        continue;
      if (I->Info->isCall()) {
        if (const auto Callee = directCallee(*I))
          Callees.push_back(*Callee);
        else if (!isLocalSyscall(*I))
          Opaque = true;
        if (returnsFrom(*I, NoReturn))
          Work.push_back(Slot + I->SlotWidth);
        continue;
      }
      branchSuccessors(*I, [&](size_t S) { Work.push_back(S); });
    }
    return {std::move(Callees), Opaque};
  }

  /// Sinks never return and reach no CALLX, CPI or unresolved call,
  /// transitively.
  void findPanicSinks() {
    std::set<size_t> Entries;
    for (size_t Slot = 0; Slot < Count; ++Slot)
      if (const LowInstruction *I = at(Slot); I && I->Info->isCall())
        if (const auto Callee = directCallee(*I))
          Entries.insert(*Callee);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (size_t Entry : Entries)
        if (!NoReturn.contains(Entry) && !mayReturn(Entry, NoReturn)) {
          NoReturn.insert(Entry);
          Changed = true;
        }
    }
    std::set<size_t> Opaque;
    std::map<size_t, std::vector<size_t>> Callers;
    for (size_t Entry : Entries) {
      auto [Callees, Calls] = body(Entry);
      if (Calls)
        Opaque.insert(Entry);
      for (size_t Callee : Callees)
        Callers[Callee].push_back(Entry);
    }
    std::vector<size_t> Work(Opaque.begin(), Opaque.end());
    while (!Work.empty()) {
      const size_t Callee = Work.back();
      Work.pop_back();
      for (size_t Caller : Callers[Callee])
        if (Opaque.insert(Caller).second)
          Work.push_back(Caller);
    }
    for (size_t Entry : NoReturn)
      if (!Opaque.contains(Entry))
        Sinks.insert(Entry);
  }

  /// Every path after the materialization reaches a sink call or a
  /// never-returning syscall before any EXIT, CALLX or other call.
  bool panicOnly(size_t Slot) const {
    std::vector<size_t> Work{Slot + Low.Instructions[Slot].SlotWidth};
    llvm::DenseSet<size_t> Seen;
    while (!Work.empty()) {
      const size_t S = Work.back();
      Work.pop_back();
      if (!Seen.insert(S).second)
        continue;
      const LowInstruction *I = at(S);
      if (!I || I->Info->isExit())
        return false;
      if (I->Info->isCall()) {
        if (neverReturns(*I))
          continue;
        if (const auto Callee = directCallee(*I);
            Callee && Sinks.contains(*Callee))
          continue;
        if (!isLocalSyscall(*I))
          return false;
        Work.push_back(S + I->SlotWidth);
        continue;
      }
      branchSuccessors(*I, [&](size_t Next) { Work.push_back(Next); });
    }
    return true;
  }

  CallXRelocatedClosure reach() {
    CallXRelocatedClosure Result;
    Result.Closed = true;
    Result.VTables = VTableCount;
    Result.UnreferencedVTableShapes = UnreferencedVTableShapes;
    Result.LooseCodeWords = LooseCodeWords;
    std::vector<size_t> Work{Low.EntrySlot};
    Work.insert(Work.end(), AlwaysReleased.begin(), AlwaysReleased.end());
    std::set<size_t> Released(AlwaysReleased.begin(), AlwaysReleased.end());
    std::vector<bool> Seen(Count, false);
    while (!Work.empty()) {
      const size_t Slot = Work.back();
      Work.pop_back();
      if (Slot >= Count || Seen[Slot])
        continue;
      Seen[Slot] = true;
      const LowInstruction *I = at(Slot);
      if (!I)
        continue; // A fault ends the path.
      ++Result.ReachableSlots;
      if (const auto It = Releases.find(Slot); It != Releases.end()) {
        if (panicOnly(Slot)) {
          Result.PanicOnlyMaterializations.push_back(Slot);
        } else {
          for (size_t Target : It->second)
            if (Released.insert(Target).second)
              Work.push_back(Target);
        }
      }
      if (!I->Info->isCall()) {
        branchSuccessors(*I, [&](size_t S) { Work.push_back(S); });
        continue;
      }
      if (isCallX(*I)) {
        // Released targets are already on the worklist. A target the decoder
        // resolved is followed as well.
        if (I->CallTarget)
          Work.push_back(*I->CallTarget);
        Work.push_back(Slot + I->SlotWidth);
        continue;
      }
      const auto Callee = directCallee(*I);
      if (Callee)
        Work.push_back(*Callee);
      else if (I->Call != CallKind::Syscall)
        Result.Closed = false;
      if (returnsFrom(*I, NoReturn))
        Work.push_back(Slot + I->SlotWidth);
    }
    Result.ReleasedSlots.assign(Released.begin(), Released.end());
    Result.PanicSinks.assign(Sinks.begin(), Sinks.end());
    llvm::sort(Result.PanicOnlyMaterializations);
    std::vector<bool> Covered = Seen;
    for (size_t Slot = 0; Slot < Count; ++Slot)
      if (const LowInstruction *I = at(Slot); I && Seen[Slot])
        for (size_t Next = Slot + 1; Next < Slot + I->SlotWidth; ++Next)
          Covered[Next] = true;
    for (size_t Slot = 0; Slot < Count;) {
      if (!Covered[Slot]) {
        ++Slot;
        continue;
      }
      size_t End = Slot;
      while (End < Count && Covered[End])
        ++End;
      Result.ReachableRanges.emplace_back(Slot, End);
      Slot = End;
    }
    if (!Result.Closed)
      return Result;
    for (size_t Slot = 0; Slot < Count; ++Slot)
      if (const LowInstruction *I = at(Slot); I && isCallX(*I) && !Seen[Slot])
        Result.UnreachableSlots.push_back(Slot);
    return Result;
  }
};

} // namespace

llvm::Expected<CallXRelocatedClosure>
proveCallXRelocatedClosure(const SBFProgram &Program) {
  if (Program.Low.Instructions.empty())
    return llvm::createStringError("empty SBF program");
  if (versionHasFeature(Program.Low.TheVersion, VersionFeature::DisableLDDW))
    return llvm::createStringError(
        "the relocated CALLX closure needs LDDW, which this SBF version "
        "retires");
  return RelocatedClosure(Program).run();
}

} // namespace neverd::sbf
