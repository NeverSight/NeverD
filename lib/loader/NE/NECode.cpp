//===- NECode.cpp - The 16-bit code of an NE module's segments ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode an NE module's code segments in 16-bit mode, by recursive descent
/// from the roots the module states and the transfers its code makes, and
/// check the listing against the segments' relocations.
//===----------------------------------------------------------------------===//

#include "neverd/loader/NE/NECode.h"

#include "neverd/decode/X86/X86WordOpcode.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <deque>
#include <map>
#include <set>
#include <utility>

namespace neverd::ne {
namespace {

// The bytes a system fixup marks: an x87 instruction's WAIT, or the NOP
// before a WAIT that stands alone.
constexpr uint8_t kWaitOpcode = 0x9B;
constexpr uint8_t kNopOpcode = 0x90;
// A 16-bit instruction pointer wraps within its segment.
constexpr uint32_t kSegmentBytes = 0x10000;
// The far pointer of `call ptr16:16` and `jmp ptr16:16` follows the opcode.
constexpr unsigned kFarPointerOperandAt = 1;
// The decoder writes a number up to nine in decimal, and larger ones in hex.
constexpr uint16_t kLargestDecimalOperand = 9;

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "NE code: " + Message);
}

bool inGroup(const cs_insn &Insn, uint8_t Group) {
  const cs_detail *Detail = Insn.detail;
  return Detail &&
         std::find(Detail->groups, Detail->groups + Detail->groups_count,
                   Group) != Detail->groups + Detail->groups_count;
}

/// Whether \p Bytes are all segment, lock or repeat prefixes, which leave
/// the instruction after them as long as it is alone.
bool onlyPrefixes(llvm::ArrayRef<uint8_t> Bytes) {
  return llvm::all_of(Bytes, [](uint8_t Byte) {
    switch (Byte) {
    case 0x26: // ES
    case 0x2E: // CS
    case 0x36: // SS
    case 0x3E: // DS
    case 0x64: // FS
    case 0x65: // GS
    case 0xF0: // LOCK
    case 0xF2: // REPNE
    case 0xF3: // REP
      return true;
    default:
      return false;
    }
  });
}

/// The immediate a direct transfer names, if its first operand is one.
std::optional<int64_t> directTarget(const cs_insn &Insn) {
  const cs_x86 &X86 = Insn.detail->x86;
  if (X86.op_count < 1 || X86.operands[0].type != X86_OP_IMM)
    return std::nullopt;
  return X86.operands[0].imm;
}

/// The offset a near jump or call goes to.  With a 16-bit operand size the
/// instruction pointer wraps within its 64 KiB; with a 32-bit one it is the
/// whole target, which faults past a 16-bit segment's 64 KiB.
std::optional<uint16_t> nearTarget(const cs_insn &Insn, int64_t Target) {
  if (Insn.detail->x86.operands[0].size == 4)
    return Target >= 0 && Target < int64_t(kSegmentBytes)
               ? std::optional<uint16_t>(static_cast<uint16_t>(Target))
               : std::nullopt;
  return static_cast<uint16_t>(uint64_t(Target) % kSegmentBytes);
}

struct SegmentState {
  llvm::ArrayRef<uint8_t> Bytes;
  bool Listed = false;
  /// Listed instructions by their first byte: indices into the output.
  std::map<uint16_t, size_t> Starts;
  /// Bytes some listed instruction holds.
  llvm::BitVector Covered;
  /// Every relocation location: the relocation's index.
  std::map<uint16_t, size_t> RelocationAt;
  /// Where decoding failed, which no root need try again.
  std::set<uint16_t> Failed;
  /// Listed instructions where a call returns: the call's offset.
  std::map<uint16_t, uint16_t> ReturnPoints;
  /// Return points that code reached otherwise enters out of step but for
  /// prefixes: the next pass does not decode them.
  std::set<uint16_t> Refuted;
};

class Lister {
public:
  Lister(const Module &M, llvm::ArrayRef<uint8_t> Bytes,
         uint32_t MaxInstructions)
      : M(M), File(Bytes), MaxInstructions(MaxInstructions) {}

  llvm::Expected<CodeListing> run();

private:
  struct Pending {
    unsigned Segment;
    uint16_t Offset;
    RootKind Kind;
    /// Where a call or interrupt returns to: decoded after every root and
    /// transfer target of its tier, since a call need not return.
    bool AfterCall = false;
    /// The call or interrupt, where AfterCall holds.
    uint16_t From = 0;
  };

  llvm::Error pass();
  llvm::Error decode(const Pending &Root);
  void enqueue(unsigned Segment, uint32_t Offset, RootKind Kind,
               std::optional<uint16_t> AfterCallAt = std::nullopt) {
    if (Segment && Segment <= States.size() && States[Segment - 1].Listed)
      (AfterCallAt ? Returns : Queue)
          .push_back({Segment, static_cast<uint16_t>(Offset % kSegmentBytes),
                      Kind, AfterCallAt.has_value(), AfterCallAt.value_or(0)});
  }
  /// The segment and offset the far pointer at \p Location of \p Segment
  /// goes to, by the internal relocation that patches it.
  std::optional<std::pair<unsigned, uint16_t>>
  farTarget(unsigned Segment, uint32_t Location) const;
  std::optional<std::pair<unsigned, uint16_t>>
  internalTarget(const Relocation &Reloc) const;
  void check(unsigned Segment);

  const Module &M;
  llvm::ArrayRef<uint8_t> File;
  uint32_t MaxInstructions;
  CodeListing Out;
  std::vector<SegmentState> States;
  std::deque<Pending> Queue;
  std::deque<Pending> Returns;
  /// Return points an earlier pass found holding code reached otherwise.
  std::set<std::pair<unsigned, uint16_t>> KnownRefuted;
  std::map<uint16_t, const Entry *> EntryByOrdinal;
  csh Handle = 0;
  cs_insn *Insn = nullptr;
  uint64_t Work = 0;
};

std::optional<std::pair<unsigned, uint16_t>>
Lister::internalTarget(const Relocation &Reloc) const {
  if (Reloc.Target != TargetKind::Internal || !Reloc.Problem.empty())
    return std::nullopt;
  if (!Reloc.MovableEntry)
    return std::make_pair(unsigned(Reloc.Segment), Reloc.Offset);
  const auto Found = EntryByOrdinal.find(*Reloc.MovableEntry);
  if (Found == EntryByOrdinal.end() || !Found->second->Segment)
    return std::nullopt;
  return std::make_pair(unsigned(*Found->second->Segment),
                        Found->second->Offset);
}

std::optional<std::pair<unsigned, uint16_t>>
Lister::farTarget(unsigned Segment, uint32_t Location) const {
  const SegmentState &State = States[Segment - 1];
  const auto Found = State.RelocationAt.find(static_cast<uint16_t>(Location));
  if (Location >= kSegmentBytes || Found == State.RelocationAt.end())
    return std::nullopt;
  const Relocation &Reloc = M.Segments[Segment - 1].Relocations[Found->second];
  if (Reloc.Source != SourceType::FarPointer)
    return std::nullopt;
  return internalTarget(Reloc);
}

llvm::Error Lister::decode(const Pending &Root) {
  SegmentState &State = States[Root.Segment - 1];
  SegmentCode &Code = Out.Segments[Root.Segment - 1];
  if (State.Starts.count(Root.Offset) || State.Failed.count(Root.Offset))
    return llvm::Error::success();
  if (!Root.AfterCall)
    Out.Roots.push_back({Root.Segment, Root.Offset, Root.Kind});
  const bool Candidate = Root.Kind == RootKind::Candidate;
  const RootKind Next = Candidate ? RootKind::Candidate : RootKind::Transfer;
  const auto Note = [&](uint32_t Offset, const llvm::Twine &Why) {
    Code.DecodeFailures.push_back(
        {static_cast<uint16_t>(Offset),
         (Root.AfterCall && Offset == Root.Offset
              ? "where the call at " + hex(Root.From) + " returns: " + Why
              : Why)
             .str(),
         Candidate});
  };
  // Decoding stops where it fails, and no later root tries there again.
  const auto Fail = [&](uint32_t Offset, const llvm::Twine &Why) {
    State.Failed.insert(static_cast<uint16_t>(Offset));
    Note(Offset, Why);
    return llvm::Error::success();
  };
  if (Root.AfterCall && KnownRefuted.count({Root.Segment, Root.Offset}))
    return Fail(Root.Offset, "overlaps an instruction listed inside it");
  for (uint32_t Offset = Root.Offset; Offset < kSegmentBytes;) {
    if (State.Starts.count(static_cast<uint16_t>(Offset)))
      return llvm::Error::success();
    if (Offset >= State.Bytes.size())
      return Fail(Offset, "runs past the segment's " +
                              llvm::Twine(State.Bytes.size()) +
                              " bytes in the file");
    if (++Work > MaxInstructions)
      return failure("the module's code takes more than " +
                     llvm::Twine(MaxInstructions) + " instructions");
    const uint8_t *Cursor = State.Bytes.data() + Offset;
    size_t Remaining = State.Bytes.size() - Offset;
    uint64_t Address = Offset;
    if (!cs_disasm_iter(Handle, &Cursor, &Remaining, &Address, Insn) ||
        !Insn->detail)
      return Fail(Offset, "does not decode");
    const unsigned Length = Insn->size;
    const uint32_t End = Offset + Length;
    // Code may enter an instruction past its first byte and run on in step
    // with it, as when a jump skips a prefix, or lands in an immediate that
    // holds a second instruction.  Any other overlap is a conflict.
    // Where a call returns, though, the bytes may be padding after a call
    // that does not return: there the instruction may hold another only
    // behind prefixes.
    const bool ReturnPoint = Root.AfterCall && Offset == Root.Offset;
    std::optional<uint16_t> Inside;
    if (State.Covered.test(Offset)) {
      const auto Enclosing =
          std::prev(State.Starts.upper_bound(static_cast<uint16_t>(Offset)));
      const CodeInstruction &Outer = Code.Instructions[Enclosing->second];
      if (uint32_t(Outer.Offset) + Outer.Length != End)
        return Fail(Offset, "falls inside the instruction at " +
                                hex(Outer.Offset) +
                                ", and does not end with it");
      // Only code of the outer instruction's tier refutes it.
      if ((!Candidate || Outer.Candidate) &&
          State.ReturnPoints.count(Outer.Offset) &&
          !onlyPrefixes(State.Bytes.slice(Outer.Offset, Offset - Outer.Offset)))
        State.Refuted.insert(Outer.Offset);
      else
        Inside = Outer.Offset;
    } else {
      // The instruction listed first may be the one inside: then it starts
      // where this one first meets listed bytes, and ends with it.
      for (uint32_t I = Offset + 1; I < End; ++I) {
        if (!State.Covered.test(I))
          continue;
        // A candidate never holds proven code inside it.
        const auto Found = State.Starts.find(static_cast<uint16_t>(I));
        if (Found == State.Starts.end() ||
            uint32_t(Code.Instructions[Found->second].Offset) +
                    Code.Instructions[Found->second].Length !=
                End ||
            (Candidate && !Code.Instructions[Found->second].Candidate) ||
            (ReturnPoint &&
             !onlyPrefixes(State.Bytes.slice(Offset, I - Offset))))
          return Fail(Offset, "overlaps the instruction listed at " + hex(I));
        Code.Instructions[Found->second].Inside = static_cast<uint16_t>(Offset);
        break;
      }
    }
    CodeInstruction Instruction;
    Instruction.Offset = static_cast<uint16_t>(Offset);
    Instruction.Length = static_cast<uint8_t>(Length);
    const auto Opcode = x86WordOpcode(*Insn);
    Instruction.Mnemonic = Opcode.Mnemonic;
    Instruction.Operands = Insn->op_str;
    Instruction.Candidate = Candidate;
    Instruction.Inside = Inside;
    if (ReturnPoint)
      State.ReturnPoints[Instruction.Offset] = Root.From;
    State.Starts[Instruction.Offset] = Code.Instructions.size();
    Code.Instructions.push_back(std::move(Instruction));
    State.Covered.set(Offset, End);
    // Where the instruction sends control: on, to a target, or nowhere
    // this listing follows.  UD0, UD1 and UD2 raise an invalid opcode
    // exception wherever they run.
    const unsigned Id = Opcode.Id;
    if (inGroup(*Insn, CS_GRP_RET) || inGroup(*Insn, CS_GRP_IRET) ||
        Id == X86_INS_HLT || Id == X86_INS_UD0 || Id == X86_INS_UD1 ||
        Id == X86_INS_UD2)
      return llvm::Error::success();
    if (Id == X86_INS_LJMP || Id == X86_INS_LCALL) {
      if (directTarget(*Insn))
        if (const auto Target =
                farTarget(Root.Segment, Offset + kFarPointerOperandAt))
          enqueue(Target->first, Target->second, Next);
      if (Id == X86_INS_LJMP)
        return llvm::Error::success();
    } else if (inGroup(*Insn, CS_GRP_JUMP) || inGroup(*Insn, CS_GRP_CALL) ||
               isX86LoopOpcode(Id)) {
      if (const auto Target = directTarget(*Insn)) {
        if (const auto Near = nearTarget(*Insn, *Target)) {
          Code.Instructions.back().NearTarget = *Near;
          // The decoder does not wrap a 16-bit target: the operand says
          // where the jump goes, as the decoder writes numbers.
          Code.Instructions.back().Operands =
              *Near > kLargestDecimalOperand
                  ? "0x" + llvm::utohexstr(*Near, /*LowerCase=*/true)
                  : std::to_string(*Near);
          enqueue(Root.Segment, *Near, Next);
        } else
          Note(Offset, "goes to " + hex(uint64_t(*Target)) +
                           ", past the segment's 64 KiB");
      }
      if (Id == X86_INS_JMP)
        return llvm::Error::success();
    }
    if (Id == X86_INS_LCALL || inGroup(*Insn, CS_GRP_CALL) ||
        inGroup(*Insn, CS_GRP_INT)) {
      enqueue(Root.Segment, End, Next, static_cast<uint16_t>(Offset));
      return llvm::Error::success();
    }
    Offset = End;
  }
  return llvm::Error::success();
}

void Lister::check(unsigned Segment) {
  SegmentState &State = States[Segment - 1];
  SegmentCode &Code = Out.Segments[Segment - 1];
  const auto &Relocations = M.Segments[Segment - 1].Relocations;
  for (size_t R = 0; R < Relocations.size(); ++R) {
    const Relocation &Reloc = Relocations[R];
    const unsigned Width = std::max(sourceTypeBytes(Reloc.Source), 1u);
    for (const uint16_t Location : Reloc.Locations) {
      auto It = State.Starts.upper_bound(Location);
      CodeInstruction *Holder = nullptr;
      if (It != State.Starts.begin()) {
        CodeInstruction *Before = &Code.Instructions[std::prev(It)->second];
        while (Before->Inside)
          Before = &Code.Instructions[State.Starts.at(*Before->Inside)];
        if (Location < uint32_t(Before->Offset) + Before->Length)
          Holder = Before;
      }
      // A relocation can start in unlisted bytes or in a candidate
      // instruction and reach the first byte of a proven instruction. Its
      // entire write must stay outside proven code to be unrelated.
      if (!Holder || Holder->Candidate) {
        for (;
             It != State.Starts.end() && It->first < uint32_t(Location) + Width;
             ++It) {
          auto &Next = Code.Instructions[It->second];
          if (!Holder || !Next.Candidate)
            Holder = &Next;
          if (!Next.Candidate)
            break;
        }
      }
      if (!Holder) {
        ++Code.LocationsUnreached;
        continue;
      }
      // An operand lies wholly inside its instruction, after the first
      // byte; a system fixup marks the instruction's WAIT, or the NOP
      // before one.
      const uint8_t Byte = State.Bytes[Location];
      const bool Holds =
          Reloc.Target == TargetKind::OSFixup
              ? Location == Holder->Offset &&
                    (Byte == kWaitOpcode || Byte == kNopOpcode)
              : Location > Holder->Offset &&
                    uint32_t(Location) + Width <=
                        uint32_t(Holder->Offset) + Holder->Length;
      if (Holds)
        Holder->Fixups.push_back(R);
      if (Holder->Candidate) {
        ++Code.LocationsCandidate;
        Code.LocationsCandidateConflicting += !Holds;
        continue;
      }
      ++Code.LocationsListed;
      if (!Holds)
        Code.Problems.push_back(
            ((Reloc.Target == TargetKind::OSFixup ? "the system fixup at "
                                                  : "the relocation at ") +
             llvm::Twine(hex(Location)) + " lies across the " +
             llvm::Twine(unsigned(Holder->Length)) + "-byte instruction at " +
             hex(Holder->Offset))
                .str());
    }
  }
}

llvm::Error Lister::pass() {
  Out.Roots.clear();
  for (size_t I = 0; I < States.size(); ++I) {
    SegmentState &State = States[I];
    if (!State.Listed)
      continue;
    State.Starts.clear();
    State.Covered.reset();
    State.Failed.clear();
    State.ReturnPoints.clear();
    State.Refuted.clear();
    Out.Segments[I].Instructions.clear();
    Out.Segments[I].DecodeFailures.clear();
  }
  // The roots the module states, then the transfers its code makes; then,
  // marked, the internal relocations' targets nothing proven reached.
  enqueue(M.EntrySegment, M.EntryOffset, RootKind::EntryPoint);
  for (const Entry &E : M.Entries)
    if (E.Segment && (E.Flags & entry_flags::Exported))
      enqueue(*E.Segment, E.Offset, RootKind::Entry);
  for (bool Candidates : {false, true}) {
    if (Candidates) {
      for (const Entry &E : M.Entries)
        if (E.Segment && !(E.Flags & entry_flags::Exported))
          enqueue(*E.Segment, E.Offset, RootKind::Candidate);
      for (size_t I = 0; I < M.Segments.size(); ++I)
        for (const Relocation &Reloc : M.Segments[I].Relocations)
          if (const auto Target = internalTarget(Reloc);
              Target && Target->first && Target->first <= States.size() &&
              States[Target->first - 1].Listed &&
              !States[Target->first - 1].Starts.count(Target->second))
            enqueue(Target->first, Target->second, RootKind::Candidate);
    }
    while (!Queue.empty() || !Returns.empty()) {
      auto &From = Queue.empty() ? Returns : Queue;
      const Pending Root = From.front();
      From.pop_front();
      if (auto Error = decode(Root))
        return Error;
    }
  }
  return llvm::Error::success();
}

llvm::Expected<CodeListing> Lister::run() {
  for (const Entry &E : M.Entries)
    EntryByOrdinal[E.Ordinal] = &E;
  States.resize(M.Segments.size());
  Out.Segments.resize(M.Segments.size());
  for (size_t I = 0; I < M.Segments.size(); ++I) {
    const Segment &Seg = M.Segments[I];
    SegmentCode &Code = Out.Segments[I];
    Code.Segment = static_cast<unsigned>(I + 1);
    if (Seg.isData())
      Code.Skipped = "a data segment";
    else if (!Seg.Problem.empty())
      Code.Skipped = Seg.Problem;
    else if (Seg.Flags & segment_flags::Iterated)
      Code.Skipped = "iterated bytes, which are not the segment's own";
    else if (!Seg.FileOffset || !Seg.FileBytes)
      Code.Skipped = "no bytes in the file";
    if (!Code.Skipped.empty())
      continue;
    SegmentState &State = States[I];
    State.Bytes = File.slice(Seg.FileOffset, Seg.FileBytes);
    State.Listed = true;
    State.Covered.resize(kSegmentBytes);
    for (size_t R = 0; R < Seg.Relocations.size(); ++R)
      for (const uint16_t Location : Seg.Relocations[R].Locations)
        State.RelocationAt.emplace(Location, R);
  }
  if (cs_open(CS_ARCH_X86, CS_MODE_16, &Handle) != CS_ERR_OK)
    return failure("the 16-bit x86 decoder cannot open");
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return failure("the 16-bit x86 decoder gives no detail");
  Insn = cs_malloc(Handle);
  if (!Insn)
    return failure("the 16-bit x86 decoder has no instruction");
  const auto Free = llvm::scope_exit([&] { cs_free(Insn, 1); });

  // A pass that finds a return point holding code reached otherwise runs
  // again without it, so that nothing decoded from it stays listed.
  for (;;) {
    if (auto Error = pass())
      return std::move(Error);
    bool Again = false;
    for (size_t I = 0; I < States.size(); ++I)
      for (const uint16_t Offset : States[I].Refuted)
        Again |= KnownRefuted.insert({unsigned(I + 1), Offset}).second;
    if (!Again)
      break;
  }

  for (size_t I = 0; I < M.Segments.size(); ++I) {
    if (!States[I].Listed)
      continue;
    SegmentCode &Code = Out.Segments[I];
    std::sort(Code.Instructions.begin(), Code.Instructions.end(),
              [](const CodeInstruction &A, const CodeInstruction &B) {
                return A.Offset < B.Offset;
              });
    States[I].Starts.clear();
    for (size_t K = 0; K < Code.Instructions.size(); ++K)
      States[I].Starts[Code.Instructions[K].Offset] = K;
    std::sort(Code.DecodeFailures.begin(), Code.DecodeFailures.end(),
              [](const DecodeFailure &A, const DecodeFailure &B) {
                return A.Offset < B.Offset;
              });
    check(static_cast<unsigned>(I + 1));
  }
  return std::move(Out);
}

} // namespace

llvm::StringRef rootKindName(RootKind Kind) {
  switch (Kind) {
  case RootKind::EntryPoint:
    return "entry point";
  case RootKind::Entry:
    return "entry";
  case RootKind::Transfer:
    return "transfer";
  case RootKind::Candidate:
    return "candidate";
  }
  return "unknown";
}

llvm::Expected<CodeListing> listCode(const Module &Module,
                                     llvm::ArrayRef<uint8_t> Bytes,
                                     uint32_t MaxInstructions) {
  return Lister(Module, Bytes, MaxInstructions).run();
}

} // namespace neverd::ne
