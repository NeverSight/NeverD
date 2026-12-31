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
#include <utility>

namespace neverd::x86_registration {

namespace {

constexpr uint16_t kWord = sizeof(uint32_t);
/// The widest value a register or temporary holds an address in.
constexpr uint64_t kWidest = sizeof(uint64_t);

/// What the filter holds somewhere: a number, a place on its own stack, by the
/// distance from the stack pointer it starts with, or a place in the frame, by
/// the distance from the frame pointer.
struct Held {
  enum class Kind : uint8_t { Number, Own, Frame };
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
  std::map<int32_t, Held> Words;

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
             int64_t RuntimeFrame)
      : Root(Root) {
    for (const LowBlock *Block : Blocks)
      ById.emplace(Block->Id, Block);
    State &Entry = In[Root.Id];
    Entry.Values[{VnodeSpace::REG, x86reg::RSP}] = {kWord,
                                                    {Held::Kind::Own, 0}};
    Entry.Values[{VnodeSpace::REG, x86reg::RBP}] = {
        kWord, {Held::Kind::Frame, static_cast<int32_t>(RuntimeFrame)}};
  }

  std::optional<std::vector<OutlinedFilterUse>> run() {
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
  std::map<int, const LowBlock *> ById;
  std::map<int, State> In;
  size_t Budget = limits::kMaxRegistrationEHStateWork;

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

  static void dropWords(State &S, int64_t At, uint64_t Size) {
    for (auto It = S.Words.lower_bound(static_cast<int32_t>(At - kWord + 1));
         It != S.Words.end() && It->first < At + int64_t(Size);)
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
    const auto Note = [&](OutlinedFilterUse::Kind What, const Held &Place,
                          const LowOp &Op) {
      if (Uses && Place.What == Held::Kind::Frame) {
        uint16_t Size = 0;
        if (What == OutlinedFilterUse::Kind::Write)
          Size = Op.Inputs[1].Size;
        else if (What == OutlinedFilterUse::Kind::Read)
          Size = Op.Output.Size;
        Uses->push_back({What, Place.At, Op.Addr, Size});
      }
    };
    for (const LowOp &Op : Block.Ops) {
      if (!Budget)
        return false;
      --Budget;
      if (Op.Opcode == NdOp::NOP)
        continue;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
        const auto Place = read(S, Op.Inputs[0]);
        const auto Stored = read(S, Op.Inputs[1]);
        const bool Own = Place && Place->What == Held::Kind::Own;
        if (Own) {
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
          if (const auto It = S.Words.find(Place->At);
              It != S.Words.end() && Op.Output.Size == kWord)
            Loaded = It->second;
        } else if (Place) {
          Note(OutlinedFilterUse::Kind::Read, *Place, Op);
        }
        write(S, Op.Output, Loaded);
        continue;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // It can be handed what a register or a word pushed for it holds.  The
        // first push keeps the runtime's EBP, for the filter alone.
        for (const uint64_t Register : {x86reg::RCX, x86reg::RDX})
          if (const auto Passed = read(S, NdVar::reg(Register, kWord)))
            Note(OutlinedFilterUse::Kind::Address, *Passed, Op);
        for (const auto &[At, Passed] : S.Words)
          if (At != -int32_t(kWord))
            Note(OutlinedFilterUse::Kind::Address, Passed, Op);
        // What it pops of its arguments nothing here says.
        for (const uint64_t Register :
             {x86reg::RAX, x86reg::RCX, x86reg::RDX, x86reg::RSP})
          write(S, NdVar::reg(Register, kWord), std::nullopt);
        write(S, Op.Output, std::nullopt);
        continue;
      }
      const auto Result = computed(S, Op);
      // An index added to an address, or anything else done with it.
      if (!Result && !onlyCompares(Op.Opcode))
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (const auto Used = read(S, Op.Inputs[I]))
            Note(OutlinedFilterUse::Kind::Address, *Used, Op);
      write(S, Op.Output, Result);
    }
    return true;
  }
};

} // namespace

std::optional<std::vector<OutlinedFilterUse>>
outlinedFilterUses(llvm::ArrayRef<const LowBlock *> Blocks,
                   const LowBlock &Root, int64_t RuntimeFrame) {
  return FilterWalk(Blocks, Root, RuntimeFrame).run();
}

} // namespace neverd::x86_registration
