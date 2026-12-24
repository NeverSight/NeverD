//===- SBFCallXRelocatedClosure.cpp - Code-address provenance closure ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXRelocatedClosure.h"

#include "SBFCallXOrigins.h"

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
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

#include <array>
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
  RelocatedClosure(const SBFProgram &P, callx::Origins *Sources)
      : Program(P), Low(P.Low), Count(P.Low.Instructions.size()),
        Sources(Sources) {}

  CallXRelocatedClosure run() {
    collectDataWords();
    collectMaterializations();
    findPanicSinks();
    auto Result = reach();
    if (Sources) {
      Sources->Releases = std::move(Releases);
      Sources->AlwaysReleased = std::move(AlwaysReleased);
      Sources->NoReturn = std::move(NoReturn);
    }
    return Result;
  }

private:
  const SBFProgram &Program;
  const LowIR &Low;
  size_t Count;
  callx::Origins *Sources;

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
      if (Value % kWordBytes == 0 && Bases.contains(Value))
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
      if (Sources) {
        const auto Start = Methods.begin() + S.DropSlot.has_value();
        Sources->Tables.push_back({Base, S.DropSlot, {Start, Methods.end()}});
      }
    }
    VTableCount = Tables.size();
    const auto Containing = [&](uint64_t Address) {
      return TablesAt.find(Address & ~(kWordBytes - 1));
    };
    // A packed static can hold either at an unaligned offset.
    forEachDataWord([&](va_t Address, uint64_t Word) {
      if (const auto Slot = codeSlot(Word)) {
        if (Sources)
          Sources->CodeWords.emplace_back(Address, *Slot);
        if (!Members.contains(Address)) {
          ++LooseCodeWords;
          AlwaysReleased.insert(*Slot);
        }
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

  // A possible direct guest entry is not enough: legacy dispatch can run
  // a host operation first, so the input registers then need not survive.
  std::optional<size_t> guest(const LowInstruction &Call) const {
    if (Call.Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
        Program.isSyscallRegistered(static_cast<uint32_t>(Call.Immediate)))
      return std::nullopt;
    return directCallee(Call);
  }

  static std::optional<size_t> knownSuccessor(const MedInstruction &I,
                                              const RegisterState &State) {
    if (I.Semantics.Terminator != TerminatorKind::ConditionalJump)
      return std::nullopt;
    const auto &Left = State[I.Dst];
    const RegisterValue Right =
        I.Semantics.Source == OperandSourceKind::SourceRegister
            ? State[I.Src]
            : RegisterValue{
                  RegisterValue::Kind::Constant,
                  normalizeImmediate(I.Immediate, I.Semantics.Immediate)};
    if (Left.ValueKind != RegisterValue::Kind::Constant ||
        Right.ValueKind != RegisterValue::Kind::Constant)
      return std::nullopt;
    return evaluateBranchCondition(I.Op, I.Width, Left.Value, Right.Value)
               ? I.BranchTarget
               : std::optional<size_t>(I.Slot + I.SlotWidth);
  }

  // Follow all normal exits, keeping path-local register facts. A call
  // clobbers volatile registers and any prior fact about the returned object.
  // For a spill, also prove that the field cannot overlap the caller's write.
  struct Field {
    int Offset;
    int Bytes;
    llvm::ArrayRef<RegisterValue> Writes;
  };

  struct ExitState {
    size_t Slot;
    RegisterState Registers;
    std::optional<uint64_t> Value;
    const LowInstruction *Origin = nullptr;
  };

  // A store through r0 can supply a smaller little-endian field. Never
  // assemble a tag across partial writes or assume other bases are disjoint.
  static void storeField(const MedInstruction &I, const Field &F,
                         ExitState &P) {
    const int Size = I.Semantics.MemoryWidth / kBitsPerByte;
    if (I.Dst != kReturnRegister) {
      P.Value.reset();
      return;
    }
    if (I.Offset >= F.Offset + F.Bytes || I.Offset + Size <= F.Offset)
      return;
    P.Value.reset();
    if (I.Offset > F.Offset || I.Offset + Size < F.Offset + F.Bytes)
      return;
    uint64_t Bits;
    if (I.Form == OperandForm::StoreImm)
      Bits = normalizeImmediate(I.Immediate, I.Semantics.Immediate);
    else if (P.Registers[I.Src].ValueKind == RegisterValue::Kind::Constant)
      Bits = P.Registers[I.Src].Value;
    else
      return;
    P.Value = (Bits >> ((F.Offset - I.Offset) * kBitsPerByte)) &
              llvm::maskTrailingOnes<uint64_t>(F.Bytes * kBitsPerByte);
  }

  // Use the memory model's modular overlap and frame-translation rules:
  // a returned pointer is not necessarily fresh, even after a guest call.
  bool separate(const Field &F, const RegisterValue &Base) const {
    StoredRegisterMemory Memory;
    Memory.setFrameTranslationLimit(
        frameTranslationLimit(Low.TheVersion, Program.Config));
    for (const RegisterValue &Write : F.Writes) {
      Memory.write(Write.Value, {RegisterValue::Kind::Constant, 0},
                   MemoryCoordinate::FrameRelative);
      Memory.invalidate(offsetMemoryAccess(Base, F.Offset), F.Bytes);
      if (Memory.loadValues(Write, kWordBytes).unknown())
        return false;
    }
    return true;
  }

  bool checkExits(const MedInstructionIndex &Index, size_t Entry,
                  const RegisterState &Input, const Field &F,
                  std::optional<uint64_t> *Result, size_t &Budget,
                  unsigned Depth = 0) const {
    llvm::SmallVector<ExitState, 2> Work{{Entry, Input, std::nullopt}};
    bool Returned = false;
    while (!Work.empty()) {
      if (!Budget)
        return false;
      --Budget;
      ExitState P = Work.pop_back_val();
      const auto *I = Index.find(P.Slot);
      const auto *Raw = at(P.Slot);
      if (!I || !Raw)
        return false;
      if (I->Op == Operation::Exit) {
        if (Result) {
          if (!P.Value || (*Result && *Result != P.Value))
            return false;
          *Result = P.Value;
        }
        if (!F.Writes.empty() && !separate(F, P.Registers[kReturnRegister])) {
          // If the pointer comes from a call, check its possible addresses
          // independently. Do not import that callee's memory or input facts.
          auto Child = P.Origin ? guest(*P.Origin) : std::nullopt;
          if (!Child || Depth == kCallXReturnedWordDepthLimit ||
              !checkExits(Index, *Child, {}, F, nullptr, Budget, Depth + 1))
            return false;
        }
        Returned = true;
        continue;
      }
      if (I->Call != CallKind::None) {
        if (!returnsFrom(*Raw, NoReturn))
          continue;
        // A call immediately followed by EXIT forwards the guest result.
        const auto *Next = at(I->Slot + I->SlotWidth);
        if (auto Child = guest(*Raw); Child && Next && Next->Info->isExit()) {
          P.Registers[kReturnRegister] = {};
          P.Registers[kFramePointerRegister] = {};
          if (Depth == kCallXReturnedWordDepthLimit ||
              !checkExits(Index, *Child, P.Registers, F, Result, Budget,
                          Depth + 1))
            return false;
          Returned = true;
          continue;
        }
        P.Origin = Raw;
        P.Value.reset();
      } else if (I->Op == Operation::Store) {
        if (Result)
          storeField(*I, F, P);
      } else if (I->Semantics.WritesDestination && I->Dst == kReturnRegister) {
        P.Origin = nullptr;
        P.Value.reset();
      }
      applyRegisterTransfer(*I, P.Registers, Program.ExecutableImage);
      const auto Known = knownSuccessor(*I, P.Registers);
      branchSuccessors(*Raw, [&](size_t Next) {
        if (Next == P.Slot || (Known && *Known != Next))
          return; // A self-edge cannot change a branch's state.
        ExitState &Out = Work.emplace_back(P);
        Out.Slot = Next;
        // On the distinct fallthrough of A > B, B is at least A. This
        // bounds a returned address even when the source is mutable memory.
        if (I->Op == Operation::UGt && I->Width == kDoubleWordBitWidth &&
            I->Form == OperandForm::BranchReg && I->BranchTarget != Next &&
            P.Registers[I->Dst].ValueKind == RegisterValue::Kind::Constant)
          Out.Registers[I->Src] =
              unsignedRangeValue({P.Registers[I->Dst].Value, UINT64_MAX});
      });
    }
    return Returned;
  }

  // One captured return value per replay. The capture supplies equality,
  // not freshness. The shared typed memory model handles copies, partial
  // writes and spills. Loads can consult the earlier constructor only after
  // proving separation from every intervening frame write.
  struct Replay {
    MachineState State;
    std::optional<size_t> Constructor;
    RegisterState Input{};
    llvm::SmallVector<RegisterValue, 2> Writes;

    void capture(std::optional<size_t> Entry, RegisterState Args) {
      Constructor = Entry;
      Input = Args;
      Input[kReturnRegister] = {};
      Input[kFramePointerRegister] = {};
      State.Registers[kReturnRegister] = {RegisterValue::Kind::SymbolicAddress,
                                          0};
    }

    void recordStore(const MedInstruction &I) {
      if (!Constructor)
        return;
      const auto Dest = memoryAddress(State[I.Dst], I.Offset);
      if (Dest && Dest->ValueKind == RegisterValue::Kind::StackAddress)
        Writes.push_back(*Dest);
      else
        Constructor.reset();
    }
  };

  bool replay(const MedInstructionIndex &Index, Replay &R,
              llvm::ArrayRef<size_t> Suffix, size_t &Budget) const {
    auto &State = R.State.Registers;
    std::array<uint64_t, kRegisterCount> ZeroBits{};
    for (size_t J = Suffix.size() - 1; J > 0; --J) {
      const auto *I = Index.find(Suffix[J]);
      if (!I || !Budget)
        return false;
      --Budget;
      if (I->Call != CallKind::None) {
        pushAbstractFrame(State, Program);
        State[kReturnRegister] = {};
        ZeroBits = {};
        continue;
      }
      if (auto Next = knownSuccessor(*I, State); Next && *Next != Suffix[J - 1])
        return true;
      std::optional<uint64_t> Value;
      if (I->Op == Operation::Load && R.Constructor &&
          State[I->Src].ValueKind == RegisterValue::Kind::SymbolicAddress &&
          State[I->Src].Offset == 0) {
        Field F{I->Offset, int(I->Semantics.MemoryWidth / kBitsPerByte),
                R.Writes};
        if (!checkExits(Index, *R.Constructor, R.Input, F, &Value, Budget))
          Value.reset();
      }
      if (I->Op == Operation::Store)
        R.recordStore(*I);
      if (I->Semantics.WritesDestination) {
        const bool Copy = I->Op == Operation::Mov &&
                          I->Width == kDoubleWordBitWidth &&
                          I->Form == OperandForm::DstSrc;
        // A tag shifted out of a mask is zero even with an unknown payload.
        uint64_t Zeros = Copy ? ZeroBits[I->Src] : 0;
        if (I->Form == OperandForm::DstImm && I->Width == kDoubleWordBitWidth) {
          if (I->Op == Operation::LSh)
            Zeros =
                ~*evaluateScalarALU(I->Op, I->Width, UINT64_MAX, I->Immediate);
          if (I->Op == Operation::And &&
              !(normalizeImmediate(I->Immediate, I->Semantics.Immediate) &
                ~ZeroBits[I->Dst]))
            Value = 0;
        }
        ZeroBits[I->Dst] = Zeros;
      }
      applyTransfer(*I, R.State, Program.ExecutableImage,
                    ScratchLoadPolicy::ProvenValues);
      if (Value)
        State[I->Dst] = {RegisterValue::Kind::Constant, *Value};
    }
    return false;
  }

  // A guest may instead return a discriminated result through a pointer
  // into the caller's frame. Keep its alternatives separate until the
  // caller tests the tag. After a nested call only that call's result
  // and subsequent writes are available.
  bool outputParameter(const MedInstructionIndex &Index, size_t Entry,
                       RegisterState Args, llvm::ArrayRef<size_t> Suffix,
                       size_t &Budget) const {
    const auto Frame = Args[kFramePointerRegister];
    pushAbstractFrame(Args, Program);
    struct Arm {
      size_t Slot;
      Replay R;
      bool Captured = false;
    };
    std::vector<Arm> Work(1);
    Work.back().Slot = Entry;
    Work.back().R.State.Registers = Args;
    Work.back().R.State.Scratch.Values.setFrameTranslationLimit(
        frameTranslationLimit(Low.TheVersion, Program.Config));
    // Before a producer, entering a branch destination with just saved frame
    // coordinates is an over-approximation. Reuse that identical state for
    // the many length checks that converge on one error constructor.
    llvm::DenseMap<size_t, RegisterState> Targets;
    bool Returned = false;
    while (!Work.empty()) {
      if (!Budget)
        return false;
      --Budget;
      Arm &A = Work.back();
      auto &R = A.R;
      const auto *I = Index.find(A.Slot);
      const auto *Raw = at(A.Slot);
      if (!I || !Raw)
        return false;
      if (I->Op == Operation::Exit) {
        // Retire the callee's automatic frame before the replay can
        // descend into another guest at this depth.
        const auto Base =
            memoryAddress(R.State[kFramePointerRegister],
                          -int64_t(Program.Config.StackFrameSize));
        if (!Base)
          return false;
        R.State.Scratch.Values.invalidate(*Base, Program.Config.StackFrameSize);
        R.State.Scratch.Memory.clear();
        R.State.Registers = {};
        R.State.Registers[kFramePointerRegister] = Frame;
        if (!replay(Index, R, Suffix, Budget))
          return false;
        Returned = true;
        Work.pop_back();
        continue;
      }
      if (I->Call != CallKind::None) {
        if (!returnsFrom(*Raw, NoReturn)) {
          Work.pop_back();
          continue;
        }
        const auto Child = guest(*Raw);
        if (!Child || A.Captured)
          return false;
        A.Captured = true;
        const auto Input = R.State.Registers;
        R.State.Scratch.clear();
        applyRegisterTransfer(*I, R.State.Registers, Program.ExecutableImage);
        R.capture(Child, Input);
      } else {
        if (I->Op == Operation::Store)
          R.recordStore(*I);
        applyTransfer(*I, R.State, Program.ExecutableImage,
                      ScratchLoadPolicy::ProvenValues);
      }
      if (I->Op == Operation::Jump) {
        if (!I->BranchTarget)
          return false;
        A.Slot = *I->BranchTarget;
        continue;
      }
      A.Slot += I->SlotWidth;
      if (I->Semantics.Terminator != TerminatorKind::ConditionalJump)
        continue;
      if (!I->BranchTarget)
        return false;
      Arm Taken = A;
      Taken.Slot = *I->BranchTarget;
      if (!A.Captured) {
        Taken.R.State.Scratch.clear();
        auto &Registers = Taken.R.State.Registers;
        for (unsigned Reg = 0; Reg < kRegisterCount; ++Reg)
          if (Reg < kFirstCalleeSavedRegister ||
              Registers[Reg].ValueKind != RegisterValue::Kind::StackAddress)
            Registers[Reg] = {};
        auto [It, New] = Targets.try_emplace(Taken.Slot, Registers);
        if (!New && It->second == Registers)
          continue;
      }
      Work.push_back(std::move(Taken));
    }
    return Returned;
  }

  bool contradicts(const MedInstructionIndex &Index, const LowInstruction &Call,
                   const RegisterState &Args, llvm::ArrayRef<size_t> Suffix,
                   size_t &Budget) const {
    Replay R;
    R.State.Registers[kFramePointerRegister] = Args[kFramePointerRegister];
    R.State.Scratch.Values.setFrameTranslationLimit(
        frameTranslationLimit(Low.TheVersion, Program.Config));
    const auto Callee = guest(Call);
    R.capture(Callee, Args);
    if (replay(Index, R, Suffix, Budget))
      return true;
    const auto *First = Index.find(Suffix.back());
    return Callee && First && First->Op == Operation::Load &&
           First->Src == kFramePointerRegister &&
           Args[kFirstArgumentRegister].ValueKind ==
               RegisterValue::Kind::StackAddress &&
           outputParameter(Index, *Callee, Args, Suffix, Budget);
  }

  // Enumerate every incoming edge under the existing closure. A released
  // address or the loader may enter with unknown facts. Direct calls may
  // cross one guest boundary; loops and budget exhaustion keep the site.
  void excludeGuardedCalls(std::vector<bool> &Seen,
                           const std::set<size_t> &Released,
                           CallXRelocatedClosure &Result) const {
    if (Program.Med.Instructions.empty())
      return;
    const MedInstructionIndex Index(Program.Med, Count);
    llvm::DenseMap<size_t, llvm::SmallVector<size_t, 2>> Incoming;
    llvm::DenseSet<size_t> Entries;
    Entries.insert(Low.EntrySlot);
    for (size_t Slot = 0; Slot < Count; ++Slot) {
      const auto *I = at(Slot);
      if (!I || !Seen[Slot])
        continue;
      if (I->BranchTarget)
        Incoming[*I->BranchTarget].push_back(Slot);
      if (I->CallTarget) {
        if (guest(*I))
          Incoming[*I->CallTarget].push_back(Slot);
        else
          Entries.insert(*I->CallTarget);
      }
    }
    auto Previous = [&](size_t Slot) -> const LowInstruction * {
      if (!Slot)
        return nullptr;
      size_t Prev = Slot - 1;
      if (Low.Instructions[Prev].IsContinuation && Prev)
        --Prev;
      const auto *I = at(Prev);
      if (!I || !Seen[Prev] || I->Info->isExit() ||
          I->Info->Op == Operation::Jump || Prev + I->SlotWidth != Slot ||
          (I->Info->isCall() && !returnsFrom(*I, NoReturn)))
        return nullptr;
      return I;
    };
    llvm::SmallVector<size_t, 32> Suffix;
    size_t Budget = 0;
    auto Arguments = [&](size_t Slot) {
      // Replay a unique straight-line prefix, never across a second entry.
      llvm::SmallVector<const MedInstruction *, 8> Prefix;
      while (Budget && Prefix.size() < kCallXReturnedWordDepthLimit &&
             !Entries.contains(Slot) && !Released.contains(Slot) &&
             !Incoming.contains(Slot)) {
        const auto *Prev = Previous(Slot);
        if (!Prev || Prev->Info->isCall())
          break;
        const auto *I = Index.find(Prev->Slot);
        if (!I)
          break;
        --Budget;
        Prefix.push_back(I);
        Slot = I->Slot;
      }
      RegisterState Args{};
      if (frameTranslationLimit(Low.TheVersion, Program.Config))
        Args[kFramePointerRegister] =
            programEntryRegisterFacts(Program)[kFramePointerRegister];
      for (const auto *I : llvm::reverse(Prefix))
        applyRegisterTransfer(*I, Args, Program.ExecutableImage);
      Args[kReturnRegister] = {};
      return Args;
    };
    // A released address is another possible starting point. Report the
    // missing obligation separately; never subtract the site on that basis.
    std::set<size_t> IndirectEntries;
    auto Excluded = [&](auto &&Self, size_t Slot, bool Enter,
                        bool Crossed) -> bool {
      if (Entries.contains(Slot) || !Budget ||
          Suffix.size() == kCallXReturnedWordDepthLimit || (Enter && Crossed))
        return false;
      --Budget;
      if (Released.contains(Slot))
        IndirectEntries.insert(Slot);
      const auto *I = at(Slot);
      if (!I)
        return false;
      if (!Suffix.empty() && I->Info->isCall() && !Enter)
        return contradicts(Index, *I, Arguments(Slot), Suffix, Budget);
      Suffix.push_back(Slot);
      const auto *Prev = Previous(Slot);
      const auto It = Incoming.find(Slot);
      bool Dead = Prev ? Self(Self, Prev->Slot, false, Enter || Crossed)
                       : It != Incoming.end();
      if (Dead && It != Incoming.end())
        Dead = llvm::all_of(It->second, [&](size_t P) {
          return Self(Self, P, at(P)->Info->isCall(), Enter || Crossed);
        });
      Suffix.pop_back();
      return Dead;
    };
    size_t Remaining = kCallXContextInstructionVisitBudget;
    for (size_t S = 0; S < Count && Remaining; ++S) {
      const auto *I = at(S);
      if (!I || !Seen[S] || !isCallX(*I))
        continue;
      const size_t Limit = std::min(Remaining, kCallXReturnedWordVisitLimit);
      Budget = Limit;
      IndirectEntries.clear();
      if (Excluded(Excluded, S, false, false)) {
        if (IndirectEntries.empty()) {
          Seen[S] = false;
          --Result.ReachableSlots;
        } else {
          Result.PendingGuards.push_back(
              {S, {IndirectEntries.begin(), IndirectEntries.end()}});
        }
      }
      Remaining -= Limit - Budget;
    }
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
    if (Result.Closed)
      excludeGuardedCalls(Seen, Released, Result);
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
  return callx::relocatedClosure(Program, nullptr);
}

llvm::Expected<CallXRelocatedClosure>
callx::relocatedClosure(const SBFProgram &Program, callx::Origins *Sources) {
  if (Program.Low.Instructions.empty())
    return llvm::createStringError("empty SBF program");
  if (versionHasFeature(Program.Low.TheVersion, VersionFeature::DisableLDDW))
    return llvm::createStringError(
        "the relocated CALLX closure needs LDDW, which this SBF version "
        "retires");
  return RelocatedClosure(Program, Sources).run();
}

} // namespace neverd::sbf
