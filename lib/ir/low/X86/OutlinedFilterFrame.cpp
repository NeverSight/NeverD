//===- OutlinedFilterFrame.cpp - What a filter does with its frame --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "OutlinedFilterFrame.h"

#include "neverd/Limits.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <iterator>
#include <map>
#include <set>
#include <utility>

namespace neverd::x86_registration {

namespace {

constexpr uint16_t kWord = sizeof(uint32_t);
/// The widest value a register or temporary holds an address in.
constexpr uint64_t kWidest = sizeof(uint64_t);

/// What the filter holds somewhere: a number, a place on its own stack, by the
/// distance from the stack pointer it starts with, or a place in the frame, by
/// the distance from the frame pointer. Saved denotes a register arriving
/// from the dispatcher whose value can only be saved and restored.
struct Held {
  enum class Kind : uint8_t { Number, Own, Frame, Saved };
  Kind What = Kind::Number;
  int32_t At = 0;

  bool operator==(const Held &) const = default;
};

using Location = std::pair<VnodeSpace, uint64_t>;

struct Value {
  uint16_t Size = 0;
  Held Holds;

  bool operator==(const Value &) const = default;
};

struct State {
  std::map<Location, Value> Values;
  /// The words of its own stack.
  std::map<int64_t, Held> Words;

  bool operator==(const State &) const = default;
};

template <typename Map> bool keepCommon(Map &Into, const Map &From) {
  return std::erase_if(Into, [&](const auto &Entry) {
           const auto It = From.find(Entry.first);
           return It == From.end() || !(It->second == Entry.second);
         }) != 0;
}

class FilterWalk {
public:
  FilterWalk(llvm::ArrayRef<const LowBlock *> Blocks, const LowBlock &Root,
             int64_t RuntimeFrame, bool PrivateLocals)
      : Root(Root), PrivateLocals(PrivateLocals) {
    for (const LowBlock *Block : Blocks)
      ById.emplace(Block->Id, Block);
    State &Entry = In[Root.Id];
    Entry.Values[{VnodeSpace::REG, x86reg::RSP}] = {kWord,
                                                    {Held::Kind::Own, 0}};
    Entry.Values[{VnodeSpace::REG, x86reg::RBP}] = {
        kWord, {Held::Kind::Frame, static_cast<int32_t>(RuntimeFrame)}};
    // A register arriving from the dispatcher can still name the installation.
    // A filter can save and restore it, but cannot use it as a value.
    if (PrivateLocals)
      for (const auto Reg : {x86reg::RAX, x86reg::RCX, x86reg::RDX, x86reg::RBX,
                             x86reg::RSI, x86reg::RDI})
        Entry.Values[{VnodeSpace::REG, Reg}] = {kWord, {Held::Kind::Saved, 0}};
  }

  std::optional<std::vector<OutlinedFilterUse>> run() {
    if (PrivateLocals)
      for (const auto &[Id, Block] : ById)
        if (Block->Succs.size() > 1 ||
            Block->Preds.size() != (Id == Root.Id ? 0u : 1u) ||
            !checkFlags(*Block))
          return std::nullopt;
    std::vector<int> Work{Root.Id};
    while (!Work.empty()) {
      const LowBlock &Block = *ById.at(Work.back());
      Work.pop_back();
      State Out = In.at(Block.Id);
      if (!runThrough(Block, Out, nullptr))
        return std::nullopt;
      // What one instruction computes its address in means nothing past it.
      std::erase_if(Out.Values, [](const auto &Entry) {
        return Entry.first.first != VnodeSpace::REG;
      });
      for (const int Succ : Block.Succs) {
        if (!ById.count(Succ))
          continue;
        const auto [It, New] = In.try_emplace(Succ, Out);
        const bool Less = !New && (keepCommon(It->second.Values, Out.Values) |
                                   keepCommon(It->second.Words, Out.Words));
        if (New || Less)
          Work.push_back(Succ);
      }
    }
    std::vector<OutlinedFilterUse> Uses;
    for (const auto &[Id, Entry] : In) {
      State Through = Entry;
      if (!runThrough(*ById.at(Id), Through, &Uses))
        return std::nullopt;
    }
    return Uses;
  }

private:
  const LowBlock &Root;
  const bool PrivateLocals;
  std::set<const LowOp *> Unused;
  std::map<int, const LowBlock *> ById;
  std::map<int, State> In;
  size_t Budget = limits::kMaxRegistrationEHStateWork;

  /// SUB computes parity and carry from a frame address even when only
  /// the new address is used. Exclude just those unused intermediates
  /// from the address proof. A flag live across a block is not covered.
  bool checkFlags(const LowBlock &Block) {
    const auto Flag = [](const NdVar &V) {
      return V.isReg() && V.Offset >= x86reg::CF && V.Offset <= x86reg::DF;
    };
    std::set<Location> Live;
    for (const LowOp &Op : llvm::reverse(Block.Ops)) {
      if (!Budget)
        return false;
      --Budget;
      const auto &Dest = Op.Output;
      if ((Dest.isTemp() || Flag(Dest)) &&
          !Live.erase({Dest.Space, Dest.Offset}) &&
          (onlyCompares(Op.Opcode) || Op.Opcode == NdOp::COPY ||
           Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_AND ||
           Op.Opcode == NdOp::POPCOUNT || Op.Opcode == NdOp::SUBBYTES)) {
        Unused.insert(&Op);
        continue;
      }
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const NdVar &V = Op.Inputs[I];
        if (V.isTemp() || Flag(V))
          Live.emplace(V.Space, V.Offset);
      }
    }
    return Live.empty();
  }

  static std::optional<Held> read(const State &S, const NdVar &V) {
    if (V.isConst())
      return Held{Held::Kind::Number, static_cast<int32_t>(V.Offset)};
    const auto It = S.Values.find({V.Space, V.Offset});
    return It == S.Values.end() || It->second.Size != V.Size
               ? std::nullopt
               : std::optional<Held>(It->second.Holds);
  }

  static void write(State &S, const NdVar &V, std::optional<Held> Holds) {
    if (!V.Size || (!V.isReg() && !V.isTemp()))
      return;
    const uint64_t First = V.Offset < kWidest ? 0 : V.Offset - kWidest;
    for (auto It = S.Values.lower_bound({V.Space, First});
         It != S.Values.end() && It->first.first == V.Space &&
         It->first.second < V.Offset + V.Size;)
      It = It->first.second + It->second.Size > V.Offset ? S.Values.erase(It)
                                                         : std::next(It);
    if (Holds && V.Size >= kWord && V.Size <= kWidest)
      S.Values[{V.Space, V.Offset}] = {V.Size, *Holds};
  }

  /// A partial reload of a saved register or parent pointer can expose
  /// address bits. A partial write must not lose track of the other bytes.
  static bool splitsSavedWord(const State &S, int64_t At, uint16_t Size) {
    for (auto It = S.Words.lower_bound(At - kWord + 1);
         It != S.Words.end() && It->first < At + Size; ++It)
      if ((It->second.What == Held::Kind::Saved ||
           It->second.What == Held::Kind::Frame) &&
          (It->first != At || Size != kWord))
        return true;
    return false;
  }

  static void dropWords(State &S, int64_t At, uint16_t Size) {
    for (auto It = S.Words.lower_bound(At - kWord + 1);
         It != S.Words.end() && It->first < At + Size;)
      It = S.Words.erase(It);
  }

  /// What \p Op computes, in the machine's 32 bits.
  static std::optional<Held> computed(const State &S, const LowOp &Op) {
    const auto Shifted = [](Held From, uint32_t By) {
      From.At = static_cast<int32_t>(static_cast<uint32_t>(From.At) + By);
      return From;
    };
    switch (Op.Opcode) {
    case NdOp::COPY:
      return Op.NumInputs == 1 ? read(S, Op.Inputs[0]) : std::nullopt;
    case NdOp::INT_ZEXT:
      return Op.NumInputs == 1 && Op.Inputs[0].Size == kWord
                 ? read(S, Op.Inputs[0])
                 : std::nullopt;
    case NdOp::SUBBYTES:
      return Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                     !Op.Inputs[1].Offset && Op.Output.Size == kWord
                 ? read(S, Op.Inputs[0])
                 : std::nullopt;
    case NdOp::INT_XOR:
      return Op.NumInputs == 2 && Op.Inputs[0] == Op.Inputs[1]
                 ? std::optional<Held>(Held{})
                 : std::nullopt;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB: {
      if (Op.NumInputs != 2)
        return std::nullopt;
      const auto Left = read(S, Op.Inputs[0]);
      const auto Right = read(S, Op.Inputs[1]);
      if (!Left || !Right)
        return std::nullopt;
      if (Right->What == Held::Kind::Number)
        return Shifted(*Left, Op.Opcode == NdOp::INT_ADD
                                  ? static_cast<uint32_t>(Right->At)
                                  : 0 - static_cast<uint32_t>(Right->At));
      if (Op.Opcode == NdOp::INT_ADD)
        return Left->What == Held::Kind::Number
                   ? std::optional<Held>(
                         Shifted(*Right, static_cast<uint32_t>(Left->At)))
                   : std::nullopt;
      return Left->What == Right->What
                 ? std::optional<Held>(Held{
                       Held::Kind::Number,
                       static_cast<int32_t>(static_cast<uint32_t>(Left->At) -
                                            static_cast<uint32_t>(Right->At))})
                 : std::nullopt;
    }
    default:
      return std::nullopt;
    }
  }

  /// A test of an address says nothing about what is there.
  static bool onlyCompares(NdOp Opcode) {
    switch (Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
      return true;
    default:
      return false;
    }
  }

  bool runThrough(const LowBlock &Block, State &S,
                  std::vector<OutlinedFilterUse> *Uses) {
    const auto Note =
        [&](OutlinedFilterUse::Kind What, const Held &Place, const LowOp &Op,
            std::optional<unsigned> StackArgument = std::nullopt) {
          if (Uses && Place.What == Held::Kind::Frame) {
            uint16_t Size = 0;
            if (What == OutlinedFilterUse::Kind::Write)
              Size = Op.Inputs[1].Size;
            else if (What == OutlinedFilterUse::Kind::Read)
              Size = Op.Output.Size;
            Uses->push_back({What, Place.At, Op.Addr, Size, StackArgument});
          }
        };
    // The filter can push pointers right to left or write them into
    // reserved slots. Only the stack at the call fixes their order.
    std::set<int64_t> Outgoing, Arguments;
    const auto SP = NdVar::reg(x86reg::RSP, kWord);
    size_t Cleanup = 0;
    for (const LowOp &Op : Block.Ops) {
      if (!Budget)
        return false;
      --Budget;
      if (Op.Opcode == NdOp::NOP || (PrivateLocals && Unused.count(&Op)))
        continue;
      if (PrivateLocals) {
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return false;
        if (Cleanup) {
          // The leaf must end in a plain return. Account for all its
          // pointers before the filter uses the stack again.
          if (Op.Opcode != NdOp::INT_ADD || Op.Output != SP ||
              Op.NumInputs != 2 || Op.Inputs[0] != SP ||
              !Op.Inputs[1].isConst() || Op.Inputs[1].Size != kWord ||
              Op.Inputs[1].Offset != Cleanup)
            return false;
          Cleanup = 0;
        }
        if (!Arguments.empty() && Op.Opcode != NdOp::CALL &&
            Op.Opcode != NdOp::STORE) {
          // Between pointer stores only form the next slot's address or
          // reserve one more word with a push.
          const bool Push = Op.Output == SP && Op.Opcode == NdOp::INT_SUB &&
                            Op.NumInputs == 2 && Op.Inputs[0] == SP &&
                            Op.Inputs[1].isConst() &&
                            Op.Inputs[1].Size == kWord &&
                            Op.Inputs[1].Offset == kWord;
          const auto Next = computed(S, Op);
          if ((!Push && !Op.Output.isTemp()) || !Next ||
              Next->What != Held::Kind::Own)
            return false;
        }
        for (unsigned I = 0; I <= Op.NumInputs; ++I) {
          const NdVar &V = I == Op.NumInputs ? Op.Output : Op.Inputs[I];
          if (!V.isReg() || !V.Size)
            continue;
          const auto Base = V.Offset - V.Offset % kWord;
          const auto It = S.Values.find({V.Space, Base});
          if (It != S.Values.end() &&
              It->second.Holds.What == Held::Kind::Saved && I < Op.NumInputs &&
              !(Op.Opcode == NdOp::STORE && I == 1) &&
              !(Op.Opcode == NdOp::INT_XOR && Op.NumInputs == 2 &&
                Op.Inputs[0] == Op.Inputs[1]))
            return false;
          if (It != S.Values.end() &&
              It->second.Holds.What != Held::Kind::Number &&
              (Base != V.Offset || V.Size != It->second.Size))
            return false;
        }
      }
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
        const auto Place = read(S, Op.Inputs[0]);
        const auto Stored = read(S, Op.Inputs[1]);
        const bool Own = Place && Place->What == Held::Kind::Own;
        if (PrivateLocals) {
          if (!Place || (Own && int64_t(Place->At) + Op.Inputs[1].Size > 0))
            return false;
          // Only the entry push may save the runtime's EBP. A partial
          // overwrite or reload of it would lose the tracked address.
          const bool EntrySave = Own && Op.Addr == Root.StartAddr &&
                                 Place->At == -int32_t(kWord) &&
                                 Op.Inputs[1] == NdVar::reg(x86reg::RBP, kWord);
          const bool Save = Own && Stored && Stored->What == Held::Kind::Saved;
          if (!EntrySave && Own &&
              int64_t(Place->At) + Op.Inputs[1].Size > -int32_t(kWord))
            return false;
          if (!EntrySave && Own && Stored &&
              Stored->What == Held::Kind::Frame && Op.Inputs[1].Size == kWord) {
            const auto Stack = read(S, SP);
            if (!Stack || Stack->What != Held::Kind::Own ||
                Place->At < Stack->At ||
                Arguments.size() >= limits::kMaxCallArgs ||
                !Arguments.insert(Place->At).second)
              return false;
          } else if (!Arguments.empty() || (!EntrySave && !Save && Stored &&
                                            Stored->What != Held::Kind::Number))
            return false;
        }
        if (Own) {
          if (PrivateLocals) {
            if (splitsSavedWord(S, Place->At, Op.Inputs[1].Size))
              return false;
            const int64_t End = int64_t(Place->At) + Op.Inputs[1].Size;
            auto It = Outgoing.lower_bound(Place->At - int64_t(kWord) + 1);
            while (It != Outgoing.end() && *It < End)
              It = Outgoing.erase(It);
            if (Op.Inputs[1].Size == kWord && Place->At < -int32_t(kWord) &&
                (!Stored || Stored->What != Held::Kind::Saved))
              Outgoing.insert(Place->At);
          }
          dropWords(S, Place->At, Op.Inputs[1].Size);
          if (Stored && Op.Inputs[1].Size == kWord)
            S.Words[Place->At] = *Stored;
          continue;
        }
        if (Place)
          Note(OutlinedFilterUse::Kind::Write, *Place, Op);
        if (Stored)
          Note(OutlinedFilterUse::Kind::Address, *Stored, Op);
        continue;
      }
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
        const auto Place = read(S, Op.Inputs[0]);
        std::optional<Held> Loaded;
        if (Place && Place->What == Held::Kind::Own) {
          if (PrivateLocals && splitsSavedWord(S, Place->At, Op.Output.Size))
            return false;
          if (PrivateLocals && Place->At < 0 &&
              int64_t(Place->At) + Op.Output.Size > -int32_t(kWord) &&
              (Place->At != -int32_t(kWord) || Op.Output.Size != kWord))
            return false;
          if (const auto It = S.Words.find(Place->At);
              It != S.Words.end() && Op.Output.Size == kWord)
            Loaded = It->second;
          // Only the runtime's EBP can be read back. A pointer left
          // below it by an earlier call cannot become a fresh argument.
          if (PrivateLocals && Loaded && Loaded->What == Held::Kind::Frame &&
              Place->At != -int32_t(kWord))
            return false;
        } else if (Place) {
          Note(OutlinedFilterUse::Kind::Read, *Place, Op);
        }
        write(S, Op.Output, Loaded);
        continue;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // It can be handed what a register or a word pushed for it holds.  The
        // first push keeps the runtime's EBP, for the filter alone.
        if (PrivateLocals) {
          const auto Stack = read(S, NdVar::reg(x86reg::RSP, kWord));
          if (!Stack || Stack->What != Held::Kind::Own ||
              !Outgoing.count(Stack->At))
            return false;
          if (!Arguments.empty()) {
            int64_t Next = Stack->At;
            for (const auto At : Arguments) {
              if (At != Next || !Outgoing.count(At))
                return false;
              Next += kWord;
            }
            Cleanup = kWord * Arguments.size();
          } else if (Stack->At > -3 * int32_t(kWord) ||
                     !Outgoing.count(Stack->At + int32_t(kWord)))
            return false;
          Outgoing.clear();
        } else
          for (const uint64_t Register : {x86reg::RCX, x86reg::RDX})
            if (const auto Passed = read(S, NdVar::reg(Register, kWord)))
              Note(OutlinedFilterUse::Kind::Address, *Passed, Op);
        for (const auto &[At, Passed] : S.Words) {
          if (At == -int32_t(kWord) || (PrivateLocals && !Arguments.count(At)))
            continue;
          std::optional<unsigned> Index;
          if (Arguments.count(At))
            Index = static_cast<unsigned>((At - *Arguments.begin()) / kWord);
          Note(OutlinedFilterUse::Kind::Address, Passed, Op, Index);
        }
        Arguments.clear();
        // Only a proved borrow is known to leave ESP unchanged.
        if (!Cleanup)
          write(S, SP, std::nullopt);
        for (const uint64_t Register : {x86reg::RAX, x86reg::RCX, x86reg::RDX})
          write(S, NdVar::reg(Register, kWord), std::nullopt);
        write(S, Op.Output, std::nullopt);
        continue;
      }
      const auto Result = computed(S, Op);
      // An index added to an address, or anything else done with it.
      if (!Result && (PrivateLocals || !onlyCompares(Op.Opcode)))
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (const auto Used = read(S, Op.Inputs[I]))
            Note(OutlinedFilterUse::Kind::Address, *Used, Op);
      write(S, Op.Output, Result);
    }
    return Arguments.empty() && !Cleanup;
  }
};

} // namespace

std::optional<std::vector<OutlinedFilterUse>>
outlinedFilterUses(llvm::ArrayRef<const LowBlock *> Blocks,
                   const LowBlock &Root, int64_t RuntimeFrame,
                   bool PrivateLocals) {
  return FilterWalk(Blocks, Root, RuntimeFrame, PrivateLocals).run();
}

} // namespace neverd::x86_registration
