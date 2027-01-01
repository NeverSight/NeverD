//===- AArch64LinuxEFICallbacks.cpp - EFI callback entries ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover address-taken libstub routines missing from a flat Image's
/// kallsyms. A pointer into the stub is not, on its own, a function.
///
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEntry.h"
#include "AArch64LinuxVectors.h"

#include "neverd/loader/Limits.h"
#include "neverd/support/AArch64Literal.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <capstone/capstone.h>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::linux_arm64 {
namespace {

constexpr uint32_t Return = 0xd65f03c0;
constexpr uint32_t FramePointer = 1u << 29;
constexpr uint32_t Link = 1u << 30;
constexpr uint32_t Stack = 1u << 31;

struct Instruction {
  uint32_t Reads = 0, Writes = 0;
  unsigned References = 0;
  unsigned BodyBytes = 0;
  bool Witness = false;
  bool PossibleCall = false;
  bool Memory = false;
  bool Decoded = false;
  bool Reached = false;
  bool Landing = false;
  bool Called = false;
  bool FrameAccess = false;
};

using Sites = llvm::SmallVector<va_t, 2>;

struct Callback {
  va_t End;
  Sites Calls;
};

// There is no unwind requirement for libstub. Check the frame of the
// unmarked SUB/STP entry on *every* path, including a backward branch
// over a RET. A BTI-marked leaf can also shrink-wrap the frame pair.
struct Frame {
  unsigned Depth = 0;
  std::optional<unsigned> Pair;
  bool FPAtPair = false;
  uint32_t Aliases = 0;
  uint32_t Authenticate = 0;
  bool operator==(const Frame &) const = default;

  // Other spills must stay inside the allocation and off the saved pair.
  // A fixed FP displacement is relative to the saved pair only after
  // seeing FP = SP + pair_offset on every incoming path.
  bool separateSlot(uint32_t W) const {
    const unsigned Base = (W >> 5) & 31;
    if (Base != 31 && !(Base == 29 && FPAtPair))
      return false;
    int Offset;
    unsigned Width;
    if ((W & 0xff800000) == 0xa9000000) { // STP/LDP X, X
      Offset = llvm::SignExtend32<7>(W >> 15) * 8;
      Width = 16;
    } else if ((W & 0x3f000000) ==
               0x39000000) { // STR/LDR/LDRS*, unsigned offset
      Width = 1u << (W >> 30);
      Offset = branch::A64AddImm12.extract(W) * Width;
    } else if ((W & 0x3f000c00) == 0x38000000) { // STUR/LDUR/LDURS*
      Width = 1u << (W >> 30);
      Offset = llvm::SignExtend32<9>(W >> 12);
    } else
      return false;
    if ((W & 0xff800000) == 0xf9800000 ||
        (W & 0xff800000) == 0xf8800000) // PRFM / PRFUM, not an integer slot
      return false;
    if (Base == 29)
      Offset += int(*Pair);
    if (Offset < 0)
      return false;
    const unsigned Start = Offset;
    return Start + Width <= Depth &&
           (Start + Width <= *Pair || Start >= *Pair + 16);
  }

  bool step(uint32_t W, const Instruction &I) {
    // Copies of SP/FP may be passed to a callee. An access through such
    // a copy has no proven displacement from the saved link.
    if (I.Memory && (I.Reads & Aliases))
      return false;
    const bool Derived = !I.Memory && !isAArch64CallWord(W) &&
                         (I.Reads & (Aliases | Stack | FramePointer));
    Aliases &= ~I.Writes;
    if (Derived)
      Aliases |= I.Writes & ~(Stack | FramePointer | Link);
    const unsigned Imm = branch::A64AddImm12.extract(W);
    const uint32_t Adjust = W & ~branch::A64AddImm12.mask();
    const unsigned Offset = ((W >> 15) & 127) * 8;
    const uint32_t PairOp = W & 0xffc07fff;
    if (W == 0xd503233f || W == 0xd503237f) { // PACIASP / PACIBSP
      if (Authenticate || Depth)
        return false;
      Authenticate = W | 0x80;
    } else if (W == 0xd50323bf || W == 0xd50323ff) {
      if (Authenticate != W || Depth)
        return false;
      Authenticate = 0;
    } else if (Adjust == 0xd10003ff) { // SUB SP, SP, #size
      if (Depth || !Imm || Imm % 16)
        return false;
      Depth = Imm;
    } else if (Adjust == 0x910003ff) {
      if (Depth != Imm || Pair)
        return false;
      Depth = 0;
    } else if (PairOp == 0xa9007bfd) { // STP FP, LR, [SP, #offset]
      if (Pair || Offset >= 512 || Offset + 16 > Depth)
        return false;
      Pair = Offset;
    } else if (PairOp == 0xa9407bfd) {
      if (Pair != Offset)
        return false;
      FPAtPair = false;
      Pair.reset();
    } else if (isAArch64FramePushWord(W)) {
      if (Depth || Offset % 16)
        return false;
      Depth = 1024 - Offset;
      Pair = 0;
    } else if (PairOp == 0xa8c07bfd) { // LDP FP, LR, [SP], #size
      if (Pair != 0 || Offset >= 512 || Depth != Offset)
        return false;
      Depth = 0;
      FPAtPair = false;
      Pair.reset();
    } else if (Adjust == 0x910003fd) { // ADD FP, SP, #offset
      if (Pair != Imm)
        return false;
      FPAtPair = true;
    } else if (isAArch64CallWord(W)) {
      return Pair.has_value();
    } else if ((I.Writes & (Stack | Link | FramePointer)) ||
               (Pair && I.FrameAccess && !separateSlot(W))) {
      return false;
    }
    return W != Return || (!Depth && !Authenticate);
  }
};

struct Stub {
  const BinaryImage &Image;
  const AArch64LinuxKernelMetadata &Metadata;
  va_t Start, End, Handoff;
  const uint8_t *Code;
  csh Handle;
  cs_insn *Insn;
  std::vector<Instruction> Words;
  // Only non-call branches: an outside edge into a proposed callback
  // can mean shared code, whereas another BL to its start is evidence.
  llvm::SmallVector<std::pair<va_t, va_t>> Branches;
  // Charge all walks against a single image-read allowance, not one
  // independent scan of the stub for every possible pointer operand.
  size_t Remaining = limits::loader::kMaxImageReadBytes;

  bool contains(va_t PC) const {
    return PC >= Start && PC < End && PC % 4 == 0;
  }
  uint32_t word(va_t PC) const { return readLE<uint32_t>(Code + (PC - Start)); }
  Instruction &at(va_t PC) { return Words[(PC - Start) / 4]; }

  bool read(va_t PC) {
    if (!Remaining || !contains(PC))
      return false;
    Remaining -= 4;
    auto &I = at(PC);
    if (I.Decoded)
      return true;
    const uint8_t *Cursor = Code + (PC - Start);
    size_t Bytes = 4;
    uint64_t Address = PC;
    if (Image.DataInCode.contains(PC) ||
        !cs_disasm_iter(Handle, &Cursor, &Bytes, &Address, Insn) || Bytes)
      return false;
    cs_regs Reads, Written;
    uint8_t NR, NW;
    if (cs_regs_access(Handle, Insn, Reads, &NR, Written, &NW) != CS_ERR_OK)
      return false;
    const auto Mask = [](unsigned R) -> uint32_t {
      if (R >= AARCH64_REG_W0 && R <= AARCH64_REG_W30)
        return 1u << (R - AARCH64_REG_W0);
      if (R >= AARCH64_REG_X0 && R <= AARCH64_REG_X28)
        return 1u << (R - AARCH64_REG_X0);
      if (R == AARCH64_REG_FP)
        return FramePointer;
      if (R == AARCH64_REG_LR)
        return Link;
      return R == AARCH64_REG_SP || R == AARCH64_REG_WSP ? Stack : 0;
    };
    for (unsigned J = 0; J < NR; ++J)
      I.Reads |= Mask(Reads[J]);
    for (unsigned J = 0; J < NW; ++J)
      I.Writes |= Mask(Written[J]);
    const auto &A64 = Insn->detail->aarch64;
    for (unsigned J = 0; J < A64.op_count; ++J) {
      const auto &Op = A64.operands[J];
      if (Op.type != AARCH64_OP_MEM)
        continue;
      I.Memory = true;
      if (Op.mem.base == AARCH64_REG_SP || Op.mem.base == AARCH64_REG_FP)
        I.FrameAccess = true;
    }
    // AArch64 calls preserve X19-X28. Neither a W write nor a call can
    // forward the incoming bits of a volatile register.
    if (isAArch64CallWord(word(PC)))
      I.Writes |= (1u << 19) - 1;
    I.Decoded = true;
    return true;
  }

  // Only ordinary edges within the verified stub. A BL establishes a
  // separate entry; it does not transfer the caller's local state there.
  template <typename Visit> bool successors(va_t PC, Visit Next) const {
    const auto W = word(PC);
    if (W == Return)
      return true;
    if (branch::A64BranchLink.matches(W)) {
      if (branch::a64BranchTarget(W, PC) == Handoff)
        return false;
    } else if (const auto D = branchDisplacement(W)) {
      const auto Target = relativeAddress(PC, *D);
      if (!Target || !contains(*Target) || !Next(*Target, true))
        return false;
      if (branch::A64Branch.matches(W))
        return true;
    } else if ((W & 0xff000000) == 0xd4000000 ||
               ((W & 0xfffffc1f) != 0xd63f0000 && hasControlTransfer(W))) {
      return false;
    }
    return PC + 4 < End && Next(PC + 4, false);
  }

  // Raw references are vetoes, not entry evidence. In particular a word
  // resembling BL can be literal data. Keep it out of callback reachability.
  void indexReferences() {
    const auto Reference = [&](va_t VA) {
      const auto At = VA & ~va_t{3};
      if (contains(At))
        ++at(At).References;
    };
    std::array<va_t, 31> Page;
    uint32_t Pages = 0;
    for (va_t PC = Start; PC < End && Remaining; PC += 4) {
      const auto W = word(PC);
      if (const auto D = branchDisplacement(W)) {
        if (const auto To = relativeAddress(PC, *D); To && contains(*To)) {
          if (branch::A64BranchLink.matches(W))
            at(*To).PossibleCall = true;
          else
            Reference(*To);
        }
      } else if (const auto Load = aarch64::decodeLiteralLoad(W, PC)) {
        for (unsigned I = 0; I < Load->Width; I += 4)
          Reference(Load->Address + I);
      }
      if (hasControlTransfer(W) || (Pages && !read(PC))) {
        Pages = 0;
        continue;
      }
      const unsigned Src = (W >> 5) & 31, Dst = W & 31;
      if (Pages & (1u << Src)) {
        const auto Offset = branch::A64AddImm12.extract(W);
        if ((W & 0xffc00000) == 0x91000000) // ADD Xd, Xn, #imm
          Reference(Page[Src] + Offset);
        else if ((W & 0x3f000000) == 0x39000000) // LDR/STR, unsigned
          Reference(Page[Src] + (Offset << (W >> 30)));
      }
      Pages &= ~at(PC).Writes;
      if (const auto VA =
              aarch64::decodePCRelativeAddress(W, PC - Image.Base)) {
        if ((W & aarch64::kADRP_Mask) == aarch64::kADR_Op)
          Reference(Image.Base + *VA);
        else if (Dst < Page.size()) {
          Page[Dst] = Image.Base + *VA;
          Pages |= 1u << Dst;
        }
      }
    }
  }

  void reach(bool Detached = false) {
    llvm::SmallVector<va_t> Work;
    const auto Add = [&](va_t PC, bool Landing) {
      auto &I = at(PC);
      I.Landing |= Landing;
      if (!I.Reached) {
        I.Reached = true;
        Work.push_back(PC);
      }
      return true;
    };
    if (!Detached)
      Add(Start, true);
    else {
      for (va_t PC = Start; PC < End; PC += 4) {
        if (at(PC).Called || at(PC).PossibleCall)
          Add(PC, true);
      }
    }
    while (!Work.empty()) {
      const auto PC = Work.pop_back_val();
      if (!read(PC) || PC == Handoff)
        continue;
      const auto W = word(PC);
      if (!Detached && branch::A64BranchLink.matches(W)) {
        const auto Target = branch::a64BranchTarget(W, PC);
        if (Target && *Target != Handoff && contains(*Target)) {
          at(*Target).Called = true;
          Add(*Target, true);
        }
      }
      successors(PC, [&](va_t Next, bool Landing) {
        if (Landing && !Detached)
          Branches.emplace_back(PC, Next);
        return Add(Next, Landing);
      });
    }
  }

  // Which BLRs actually call this parameter? At a join retain only
  // registers that carry it unchanged on every incoming edge. Observe
  // sites after the fixed point: a loop can clobber the saved register.
  Sites indirectUses(va_t Entry, unsigned Arg) {
    llvm::DenseMap<va_t, uint32_t> Incoming;
    llvm::SmallVector<va_t> Work{Entry};
    Incoming[Entry] = 1u << Arg;
    while (!Work.empty()) {
      const auto PC = Work.pop_back_val();
      if (!read(PC) || (PC != Entry && at(PC).Called))
        return {};
      const auto W = word(PC);
      const auto In = Incoming.lookup(PC);
      uint32_t Out = In & ~at(PC).Writes;
      if ((W & 0xffe0ffe0) == 0xaa0003e0 && (W & 31) < 29 &&
          (In & (1u << ((W >> 16) & 31))))
        Out |= 1u << (W & 31); // MOV Xd, Xn
      if (!successors(PC, [&](va_t Next, bool) {
            const auto [It, Added] = Incoming.try_emplace(Next, Out);
            if (Added || (It->second & ~Out)) {
              It->second &= Out;
              Work.push_back(Next);
            }
            return true;
          }))
        return {};
    }
    Sites Uses;
    for (const auto &[PC, In] : Incoming) {
      const auto W = word(PC);
      if ((W & 0xfffffc1f) == 0xd63f0000 && (In & (1u << ((W >> 5) & 31))))
        Uses.push_back(PC);
    }
    return Uses;
  }

  // A bare RET, padding or a fallthrough copy of an incoming register
  // does not establish a leaf. Require a constant result in each return
  // block, optionally selected by a forward decision tree.
  bool constantLeaf(va_t Entry, va_t Last) {
    uint32_t Constants = 0;
    bool Compared = false;
    for (va_t PC = Entry; PC <= Last; PC += 4) {
      const auto W = word(PC);
      const auto &I = at(PC);
      if (I.References)
        Constants = 0;
      if (W == Return) {
        if (!(Constants & 1))
          return false;
        Constants = 0;
      } else if ((W & 0x7f800000) == 0x52800000 || // MOVZ
                 (W & 0x7fffffe0) == 0x2a1f03e0) { // MOV Rd, ZR
        Constants |= I.Writes;
      } else if (Compared && (W & 0x7fe00c00) == 0x1a800000 && // CSEL
                 (Constants & (1u << ((W >> 5) & 31))) &&
                 (Constants & (1u << ((W >> 16) & 31)))) {
        Constants |= I.Writes;
      } else if (branch::A64ConditionalBranch.matches(W)) {
        if (!Compared || branchDisplacement(W).value_or(0) <= 0)
          return false;
        Constants = 0;
      } else if ((W & 0x7fc0001f) == 0x7100001f) { // CMP Rn, #imm
        Compared = true;
      } else if ((W & 0xbfc003e0) == 0xb9400000 || // LDR Rt, [X0, #imm]
                 (W & 0xfffffc00) == 0x5ac00800) { // REV Wd, Wn
        Constants &= ~I.Writes;
      } else
        return false;
    }
    return true;
  }

  std::optional<va_t> bodyEnd(va_t Entry, bool Detached = false) {
    if (Entry == Start || !isAArch64BlockEndWord(word(Entry - 4)))
      return std::nullopt;
    const auto First = word(Entry);
    const bool Framed =
        isFunctionEntryMarkerWordAArch64(First) ||
        ((First & ~branch::A64AddImm12.mask()) == 0xd10003ff &&
         Entry + 4 < End && (word(Entry + 4) & 0xffc07fff) == 0xa9007bfd);
    const auto Previous = word(Entry - 4);
    if (Detached && Previous != Return &&
        !(branch::A64Branch.matches(Previous) &&
          branch::a64BranchDisplacement(Previous) < 0))
      return std::nullopt;
    if (!Framed && !Detached)
      return std::nullopt;
    llvm::DenseMap<va_t, Frame> Incoming;
    llvm::SmallVector<va_t> Work{Entry};
    Incoming.try_emplace(Entry);
    va_t Last = Entry;
    bool Returns = false;
    bool Calls = false;
    bool Guarded = false;
    unsigned References = 0, Internal = 0;
    while (!Work.empty()) {
      const auto PC = Work.pop_back_val();
      if (PC < Entry || !read(PC) ||
          (PC != Entry && (at(PC).Called || at(PC).PossibleCall)) ||
          (!at(Entry).Called && at(PC).Reached))
        return std::nullopt;
      Last = std::max(Last, PC);
      const auto W = word(PC);
      Returns |= W == Return;
      if (Detached) {
        References += at(PC).References;
        if (branch::A64BranchLink.matches(W)) {
          const auto Target = branch::a64BranchTarget(W, PC);
          if (!Target || !Image.isCodeAddress(*Target) ||
              Image.DataInCode.contains(*Target) ||
              Metadata.isReplacementStorage(*Target))
            return std::nullopt;
          Calls = true;
        }
      }
      Frame State = Incoming.lookup(PC);
      if (!State.step(W, at(PC)) ||
          !successors(PC, [&](va_t Next, bool Landing) {
            Internal += Landing;
            if (Detached && Landing && Next > PC + 4 && !State.Depth &&
                !State.Authenticate &&
                branch::a64ConditionalBranchDisplacement(W)) {
              const auto Sign = [](uint32_t Op) {
                return Op == 0xd503233f || Op == 0xd503237f;
              };
              Guarded |= Sign(word(Next)) || Sign(word(PC + 4));
            }
            const auto [It, Added] = Incoming.try_emplace(Next, State);
            if (Added)
              Work.push_back(Next);
            return It->second == State;
          }))
        return std::nullopt;
    }
    if (!Returns || Last - Entry != (Incoming.size() - 1) * 4)
      return std::nullopt;
    if (Detached) {
      // Each internal branch contributes one reference, including on a
      // backedge. Anything left is an outside edge or a data reference.
      Guarded &= First != aarch64::kNop;
      if (References != Internal ||
          (!(Calls && (Framed || Guarded)) && !constantLeaf(Entry, Last)))
        return std::nullopt;
    }
    return Last + 4;
  }

  // A closed routine can end immediately before a separately framed
  // routine with an indirect switch. Prove the new frame and a real call
  // before that switch. Never infer the extent of the switch from this.
  bool framedSuccessor(va_t At, va_t Limit) {
    if (word(At - 4) != Return || !isAArch64FramePushWord(word(At)))
      return false;
    Frame State;
    for (va_t PC = At; PC < Limit; PC += 4) {
      if (at(PC).References || !read(PC) || !State.step(word(PC), at(PC)))
        return false;
      if (hasControlTransfer(word(PC)))
        return State.FPAtPair && isAArch64CallWord(word(PC));
    }
    return false;
  }

  void publishDetached(BinaryImage &Out) {
    if (!Remaining)
      return;
    indexReferences();
    struct CallSites {
      va_t First = InvalidVA, Last = 0;
    };
    llvm::DenseMap<va_t, CallSites> Sources;
    const auto Record = [&](va_t PC) {
      if (!branch::A64BranchLink.matches(word(PC)))
        return;
      if (const auto To = branch::a64BranchTarget(word(PC), PC);
          To && contains(*To)) {
        auto &S = Sources[*To];
        S.First = std::min(S.First, PC);
        S.Last = PC;
      }
    };

    // Verify each contiguous body once. Only BLs from the PE graph or
    // independently closed bodies may justify another boundary.
    for (va_t PC = Start; PC < End && Remaining;) {
      auto &I = at(PC);
      if (I.Reached) {
        if (I.Decoded) {
          Record(PC);
          I.Witness = true;
        }
      } else if (const auto Limit = bodyEnd(PC, true)) {
        I.BodyBytes = *Limit - PC;
        for (; PC < *Limit; PC += 4)
          Record(PC);
        at(PC - 4).Witness = true;
        continue;
      }
      PC += 4;
    }
    reach(true);
    for (va_t PC = Start; PC < End && Remaining;) {
      if (at(PC).Reached) {
        PC += 4;
        continue;
      }
      const va_t Begin = PC;
      do {
        PC += 4;
      } while (PC < End && !at(PC).Reached);
      if (Begin == Start || PC == End || !at(PC).Decoded ||
          !at(Begin - 4).Witness)
        continue;
      const auto It = Sources.find(PC);
      if (It == Sources.end() ||
          (It->second.First >= Begin && It->second.Last < PC))
        continue;
      llvm::SmallVector<va_t, 4> Bodies;
      for (va_t At = Begin; At < PC;) {
        const auto Size = at(At).BodyBytes;
        if (!Size || Size > PC - At) {
          if (At == Begin || !framedSuccessor(At, PC))
            Bodies.clear();
          break;
        }
        if (!isFunctionEntryMarkerWordAArch64(word(At)) ||
            (isAArch64FramePushWord(word(At)) && word(At - 4) != Return))
          Bodies.push_back(At);
        At += Size;
      }
      for (va_t At : Bodies)
        Out.Symbols.push_back(Symbol::makeFunc(At, at(At).BodyBytes));
    }
  }

  std::map<va_t, Callback> callbacks() {
    reach();
    std::map<va_t, Callback> Found;
    // Resolve only full-width, instruction-derived arguments in the
    // call's straight-line block. A branch into an ADD kills its page.
    std::array<va_t, 29> Values;
    uint32_t Pages = 0, Pointers = 0;
    for (va_t PC = Start; PC < End && Remaining; PC += 4) {
      const auto &I = at(PC);
      if (!I.Reached || !I.Decoded || I.Landing)
        Pages = Pointers = 0;
      if (!I.Reached || !I.Decoded)
        continue;
      const uint32_t W = word(PC);
      if (branch::A64BranchLink.matches(W)) {
        const auto Target = branch::a64BranchTarget(W, PC);
        if (Target && contains(*Target) && at(*Target).Called)
          for (uint32_t Args = Pointers & 0xff; Args; Args &= Args - 1) {
            const unsigned Arg = std::countr_zero(Args);
            const va_t Address = Values[Arg];
            if (!contains(Address) ||
                (at(Address).Reached && !at(Address).Called))
              continue;
            const auto Calls = indirectUses(*Target, Arg);
            if (Calls.empty())
              continue;
            const auto Bound = bodyEnd(Address);
            if (!Bound)
              continue;
            auto &C = Found[Address];
            C.End = *Bound;
            C.Calls.append(Calls);
          }
      }
      if (hasControlTransfer(W)) {
        Pages = Pointers = 0;
        continue;
      }
      const unsigned Dst = W & 31, Src = (W >> 5) & 31;
      const bool Add = (W & 0xffc00000) == 0x91000000 && (Pages & (1u << Src));
      Pages &= ~I.Writes;
      Pointers &= ~I.Writes;
      if (Dst >= Values.size())
        continue;
      if (Add) {
        Values[Dst] = Values[Src] + branch::A64AddImm12.extract(W);
        Pointers |= 1u << Dst;
      } else if (const auto Addr =
                     aarch64::decodePCRelativeAddress(W, PC - Image.Base)) {
        Values[Dst] = Image.Base + *Addr;
        if ((W & aarch64::kADRP_Mask) == aarch64::kADRP_Op)
          Pages |= 1u << Dst;
        else
          Pointers |= 1u << Dst;
      }
    }
    if (!Remaining)
      return {};
    // A directly called callback is already part of the reachable graph.
    // Check its other entries, not just the instruction before its start.
    for (const auto &[From, To] : Branches) {
      const auto Past = Found.upper_bound(To);
      if (Past == Found.begin())
        continue;
      auto &[Begin, C] = *std::prev(Past);
      if (To < C.End && (From < Begin || From >= C.End))
        C.Calls.clear();
    }
    return Found;
  }
};
} // namespace

void publishEFICallbacks(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &Patches, va_t Handoff,
                         llvm::ArrayRef<const Symbol *> Linked) {
  auto [Start, End] = Metadata.EFIStubGap;
  llvm::DenseMap<va_t, va_t> LinkedEnds;
  if (Image.isELF()) {
    for (const Symbol *S : Linked) {
      if (S->Addr < Image.Base || S->Size > InvalidVA - S->Addr)
        return;
      const va_t Limit = S->Addr + S->Size;
      const auto [It, Added] = LinkedEnds.try_emplace(S->Addr, Limit);
      if (!Added && It->second != Limit)
        It->second = InvalidVA;
      if (S->Name == "__efistub_efi_pe_entry") {
        if (Start)
          return;
        Start = S->Addr;
      }
      End = std::max(End, Limit);
    }
  }
  if (!Start || Start >= End || Start % 4 || End % 4 ||
      End - Start > limits::loader::kMaxImageReadBytes ||
      hasForeignSite(Metadata, Start, End) || hasPatch(Patches, Start, End) ||
      Image.hasBytePatchIn(Start, End - Start))
    return;
  const auto *Code = fileBytes(Image, Start, End - Start, true);
  csh Handle;
  if (!Code ||
      cs_open(CS_ARCH_AARCH64, CS_MODE_LITTLE_ENDIAN, &Handle) != CS_ERR_OK)
    return;
  llvm::scope_exit Close([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return;
  auto *Insn = cs_malloc(Handle);
  if (!Insn)
    return;
  llvm::scope_exit Free([&] { cs_free(Insn, 1); });
  Stub EFI{Image,  Metadata, Start,
           End,    Handoff,  Code,
           Handle, Insn,     std::vector<Instruction>((End - Start) / 4),
           {}};
  auto Candidates = EFI.callbacks();
  auto &Calls = Metadata.EFICallbacks;
  va_t Bound = Start;
  for (auto It = Candidates.begin(); It != Candidates.end(); ++It) {
    const auto &[Entry, C] = *It;
    const auto Next = std::next(It);
    const bool Separate =
        Bound <= Entry && (Next == Candidates.end() || Next->first >= C.End);
    Bound = std::max(Bound, C.End);
    if (!Separate || C.Calls.empty())
      continue;
    // In vmlinux retain the linker's name and size. A disagreement
    // invalidates this indirect edge, never rewrites an ELF symbol.
    if (Image.isELF()) {
      if (LinkedEnds.lookup(Entry) != C.End)
        continue;
    } else {
      Image.Symbols.push_back(Symbol::makeFunc(Entry, C.End - Entry));
      EFI.at(Entry).Called = true;
    }
    for (const auto PC : C.Calls)
      Calls.emplace_back(PC, Entry);
  }
  if (!Image.isELF())
    EFI.publishDetached(Image);
  llvm::sort(Calls);
  Calls.erase(std::unique(Calls.begin(), Calls.end()), Calls.end());
  if (!Calls.empty())
    Metadata.EFIStubGap = {Start, End};
}

} // namespace neverd::linux_arm64
