//===- FastSPURegisters.cpp - Cell SPU register cells -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep all four words of each tracked register. Only the preferred word
/// can carry a scalar integer argument.
///
//===----------------------------------------------------------------------===//

#include "../FastExplore.h"
#include "../FastFlow.h"
#include "../FastGraph.h"
#include "../FastRegisters.h"
#include "../FastSummary.h"
#include "FastSPUArguments.h"

#include "neverd/decode/Decoder.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/SPU/LocalStore.h"
#include "neverd/lift/SPU/SPUFrame.h"
#include "neverd/lift/SPU/SPUInsertion.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

// Fast keeps proven spills in local cells outside the architectural file.
// They never name an incoming register or a physical operand. A cell is
// available again after the last reload of its saved value.
constexpr unsigned kMaxSaves = fast::limits::kMaxHeldSlots;
constexpr uint64_t kSaved = spu::kFPSCR + spu::kQuadwordBytes;
constexpr unsigned kSavedCell = (kSaved - spu::word(0)) / spu::kWordBytes;
// One value may have to cross the split inside an event branch. It is
// only read within the same instruction and is never a physical input.
constexpr uint64_t kBranchTarget = kSaved + kMaxSaves * spu::kQuadwordBytes;

bool independentLeaf(const BinaryImage &Image, va_t At, size_t &Budget) {
  Decoder Dec;
  if (!Dec.init(Image))
    return false;
  Dec.setText(false);
  std::vector<LowOp> Ops;
  while (Budget && spu::validPC(At) && Image.isCodeAddress(At)) {
    auto *Bytes = Image.readVA(At, spu::kInstructionBytes);
    DecodedInsn I;
    if (!Bytes || Dec.decodeOne(Bytes, spu::kInstructionBytes, At, I) !=
                      spu::kInstructionBytes)
      return false;
    Ops.clear();
    try {
      Dec.liftToLow(I, Ops);
    } catch (const UnliftedInstruction &) {
      return false;
    }
    if (Ops.empty() || Ops.size() > Budget)
      return false;
    Budget -= Ops.size();
    for (const auto &Op : Ops) {
      if (!spu::independentOfCallerFrame(Op, &Ops.back()))
        return false;
      if (Op.Opcode == NdOp::RETURN)
        return &Op == &Ops.back() && Dec.returnsToCaller(I) == true;
    }
    At += spu::kInstructionBytes;
  }
  return false;
}

struct Access {
  ExploredInstruction *Insn;
  unsigned Reg;
  bool Store;
  int64_t At;
  size_t LastUse;
  size_t Source;
  unsigned Slot = 0;
};

// Restrict forwarding to a complete linear path. A join, a call into
// unknown code, or even one other memory access can expose a saved slot.
bool collectFrame(ExploredFunction &Function, const FunctionGraph &Graph,
                  const BinaryImage &Image,
                  llvm::SmallVectorImpl<Access> &Seq) {
  using namespace spu;
  auto &Body = Function.Instructions;
  size_t Budget = neverd::limits::ir::kSourceEntrySpillWork;
  if (Body.empty() || Body.size() > Budget || !Function.Gaps.empty() ||
      !Function.RuntimeNotes.empty() || !Function.ExceptionEntries.empty() ||
      !Function.LandingRanges.empty() || !Function.FrameEntries.empty() ||
      Body.back().Leaves != Transfer::Return ||
      Body.front().Address != Function.Entry)
    return false;
  for (const auto &B : Graph.Blocks)
    if (B.PredCount > 1 || B.ExceptionEntry || B.LandingPad || B.Joined ||
        B.CaseCount)
      return false;
  llvm::DenseMap<int64_t, size_t> Last;
  int64_t Offset = 0, Bytes = 0;
  va_t Next = Function.Entry;
  bool EntryLink = true;
  for (auto &I : Body) {
    if (I.Address != Next || I.Size != kInstructionBytes || I.SlotAt ||
        I.Template || I.Gap || I.CallNeverReturns || I.FallsIntoEntry ||
        I.Threaded || (I.Leaves != Transfer::None && &I != &Body.back()) ||
        I.Count > Budget)
      return false;
    Next += I.Size;
    Budget -= I.Count;
    const auto *Raw = Image.readVA(I.Address, I.Size);
    if (!Raw)
      return false;
    const Instruction D(llvm::support::endian::read32be(Raw));
    if (D.opcode() == Opcode::Invalid || D.interruptBits())
      return false;
    if (&I == &Body.back()) {
      if (D.opcode() != Opcode::BI || D.ra() != kLinkRegister || !EntryLink)
        return false;
      continue;
    }
    if (I.Calls) {
      if (D.opcode() != Opcode::BRSL && D.opcode() != Opcode::BRASL)
        return false;
      if (D.rt() != kLinkRegister || D.target(I.Address) != I.Target ||
          !independentLeaf(Image, I.Target, Budget))
        return false;
      EntryLink = false;
      continue;
    }
    if (D.opcode() == Opcode::AI && D.rt() == kStackRegister &&
        D.ra() == kStackRegister) {
      Offset += D.signed10();
      if (!inFrame(Offset, -Offset))
        return false;
      Bytes = std::max(Bytes, -Offset);
      continue;
    }
    const bool Store = D.opcode() == Opcode::STQD;
    if (Store || D.opcode() == Opcode::LQD) {
      if (D.ra() != kStackRegister || I.Count < kWordsPerRegister)
        return false;
      const auto At = Offset + D.displacement();
      // The caller's link area can only hold the incoming link. Its
      // back chain is never ours to overwrite.
      if (At >= 0 && (At != kQuadwordBytes || D.rt() != kLinkRegister))
        return false;
      size_t Source = Seq.size();
      if (Store) {
        if (At >= 0 && !EntryLink)
          return false;
        Last[At] = Seq.size();
      } else {
        const auto Prev = Last.find(At);
        if (Prev == Last.end() || D.rt() == kStackRegister)
          return false;
        Source = Prev->second;
        if (Seq[Source].Reg == kStackRegister)
          return false;
        Seq[Source].LastUse = Seq.size();
        if (D.rt() == kLinkRegister)
          EntryLink = At == kQuadwordBytes;
      }
      Seq.push_back({&I, D.rt(), Store, At, Seq.size(), Source});
      continue;
    }
    for (const auto &Op : Function.Ops[I]) {
      if (Op.Elements || !independentOfCallerFrame(Op.expand()) ||
          Op.Opcode == NdOp::RETURN)
        return false;
    }
  }
  if (Offset || Seq.empty())
    return false;
  std::array<size_t, kMaxSaves> LiveUntil{};
  for (size_t I = 0; I < Seq.size(); ++I) {
    Access &A = Seq[I];
    if (!inFrame(A.At, Bytes))
      return false;
    if (!A.Store) {
      A.Slot = Seq[A.Source].Slot;
    } else if (A.LastUse != I) {
      const auto Free =
          llvm::find_if(LiveUntil, [&](size_t End) { return End <= I; });
      if (Free == LiveUntil.end())
        return false;
      A.Slot = static_cast<unsigned>(Free - LiveUntil.begin());
      *Free = A.LastUse;
    }
  }
  return true;
}

void projectInsertions(ExploredFunction &Function, const FunctionGraph &Graph,
                       const BinaryImage &Image) {
  // Extending a walk can discover another entry between the mask
  // and the shuffle. Keep the standalone lift in such a function.
  if (!Function.Gaps.empty() ||
      llvm::any_of(Function.Instructions, [](const auto &I) {
        return I.Leaves == Transfer::IndirectJump;
      }))
    return;
  for (const auto &B : Graph.Blocks) {
    spu::InsertionShuffles Reader;
    for (auto &I :
         llvm::MutableArrayRef(Function.Instructions).slice(B.First, B.Count)) {
      if (I.Template || I.Gap || I.Threaded || I.SlotAt || I.Calls ||
          I.FallsIntoEntry || I.Leaves != Transfer::None ||
          I.Size != spu::kInstructionBytes)
        continue;
      const auto *Bytes = Image.readVA(I.Address, I.Size);
      if (!Bytes)
        continue;
      const auto Matches = [&](llvm::ArrayRef<LowOp> Original) {
        const auto Ops = Function.Ops[I];
        if (Original.size() != Ops.size())
          return false;
        for (size_t N = 0; N < Ops.size(); ++N)
          if (Ops[N].Elements || Function.Ops.expand(I, Ops[N]) != Original[N])
            return false;
        return true;
      };
      const auto Short = Reader.read(
          I.Address, llvm::support::endian::read32be(Bytes), Matches);
      if (!Short.empty())
        Function.Ops.fuse({&I, 1}, Short);
    }
  }
}

void projectFrame(ExploredFunction &Function, const FunctionGraph &Graph,
                  const BinaryImage &Image) {
  // Ordinary leaf arithmetic needs no frame analysis.
  if (!llvm::any_of(Function.Instructions, [&](const auto &I) {
        return !I.Template && llvm::any_of(Function.Ops[I], [](const auto &Op) {
          return Op.Opcode == NdOp::STORE;
        });
      }))
    return;
  llvm::SmallVector<Access, 8> Seq;
  if (!collectFrame(Function, Graph, Image, Seq))
    return;
  for (size_t I = 0; I < Seq.size(); ++I) {
    const auto &A = Seq[I];
    auto &Insn = *A.Insn;
    if (A.Store && A.LastUse == I) {
      Insn.Count = 0;
      continue;
    }
    auto Ops = Function.Ops.edit(Insn);
    for (unsigned L = 0; L < spu::kWordsPerRegister; ++L) {
      auto Slot = NdVar::reg(kSaved + A.Slot * spu::kQuadwordBytes +
                                 L * spu::kWordBytes,
                             spu::kWordBytes);
      auto Reg = NdVar::reg(spu::word(A.Reg, L), spu::kWordBytes);
      LowOp Op;
      Op.Opcode = NdOp::COPY;
      Op.Output = A.Store ? Slot : Reg;
      Op.addInput(A.Store ? Reg : Slot);
      Ops[L] = WalkOp(Op, nullptr);
    }
    Insn.Count = spu::kWordsPerRegister;
  }
}

using WordSet = spu::ArgumentWords;
struct CallState {
  WordSet Written;
  WordSet Incoming;
  WordSet Read;
  bool AfterCall = false;

  bool merge(const CallState &Other) {
    const auto Old = *this;
    Written |= Other.Written;
    Incoming |= Other.Incoming;
    Read |= Other.Read;
    AfterCall |= Other.AfterCall;
    return Written != Old.Written || Incoming != Old.Incoming ||
           Read != Old.Read || AfterCall != Old.AfterCall;
  }
};

struct CallbackPlan {
  llvm::DenseMap<size_t, WordSet> Words;
  WordSet Device;
};

unsigned argumentWord(const WalkVar &V) {
  using namespace spu;
  if (!V.isReg() || !V.Size || V.Offset < word(kFirstArgument) ||
      V.Offset >= word(kLastArgument + 1))
    return kArgumentWords;
  return (V.Offset - word(kFirstArgument)) / kWordBytes;
}

// A word may be both prepared and incoming at a loop header. Record the
// union of each fact independently. Selecting the actual reaching value
// in the generated code remains the job of the normal register flow.
bool planCallbacks(const ExploredFunction &F, const FunctionGraph &G,
                   CallbackPlan &Plan, size_t &Budget) {
  using namespace spu;
  if (G.Entry >= G.Blocks.size() || G.Blocks.size() > Budget)
    return false;
  std::vector<CallState> In(G.Blocks.size());
  std::vector<uint8_t> Queued(G.Blocks.size());
  llvm::SmallVector<uint32_t, 8> Work;
  Work.push_back(G.Entry);
  In[G.Entry].Incoming.set();
  Queued[G.Entry] = true;
  WordSet Reads;
  while (!Work.empty()) {
    const auto Id = Work.pop_back_val();
    Queued[Id] = false;
    const auto &B = G.Blocks[Id];
    if (B.Joined || B.ExceptionEntry || B.LandingPad)
      return false;
    auto State = In[Id];
    const size_t End = static_cast<size_t>(B.First) + B.Count;
    if (End > F.Instructions.size())
      return false;
    for (size_t Index = B.First; Index < End; ++Index) {
      const auto &I = F.Instructions[Index];
      if (I.Template || I.SlotAt || I.Gap || I.Threaded || I.Count >= Budget)
        return false;
      Budget -= 1 + I.Count;
      for (const auto &Op : F.Ops[I]) {
        if (Op.Elements)
          return false;
        for (unsigned K = 0; K < Op.NumInputs; ++K) {
          const unsigned W = argumentWord(Op.Inputs[K]);
          if (W < kArgumentWords && State.Incoming.test(W))
            State.Read.set(W);
        }
        if (Op.Opcode == NdOp::INDIR_CALL) {
          auto &Slots = Plan.Words[Index];
          Slots = State.Written;
          Plan.Device |= (Slots & State.Incoming) | State.Read;
          Reads |= State.Read;
          // Scalar positions include the gaps before a forwarded input.
          // A prior call can have replaced any untouched argument.
          if (!State.AfterCall)
            Slots |= scalarParameterWords(State.Read);
          const auto Count = Slots.count();
          if (Count > Budget)
            return false;
          Budget -= Count;
        }
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          State = {};
          State.AfterCall = true;
        }
        const auto W = argumentWord(Op.Output);
        if (W < kArgumentWords) {
          if (Op.Output.Size != kWordBytes || Op.Output.Offset % kWordBytes)
            return false;
          State.Written.set(W);
          State.Incoming.reset(W);
        }
      }
    }
    const auto Propagate = [&](uint32_t To) {
      if (To == NoBlock)
        return true;
      if (!Budget || To >= G.Blocks.size())
        return false;
      --Budget;
      if (In[To].merge(State) && !Queued[To]) {
        Work.push_back(To);
        Queued[To] = true;
      }
      return true;
    };
    if (!Propagate(B.Next) || !Propagate(B.Taken))
      return false;
    for (auto To : G.cases(B))
      if (!Propagate(To))
        return false;
  }
  Plan.Device &= ~scalarParameterWords(Reads);
  return true;
}

// Materialize a single device read before the first instruction. This
// avoids turning the first iteration of a callback loop into a packed
// argument when only the back edge initializes the register.
bool bindDeviceWords(ExploredFunction &F, const FunctionGraph &G,
                     const WordSet &Device) {
  using namespace spu;
  if (Device.none())
    return true;
  const auto &Entry = G.Blocks[G.Entry];
  if (Entry.PredCount || !Entry.Count)
    return false;
  auto &I = F.Instructions[Entry.First];
  const auto Body = F.Ops[I];
  uint64_t Next = 0;
  for (const auto &Op : Body)
    if (Op.Output.isTemp())
      Next = std::max(Next, Op.Output.Offset + 1);
  llvm::SmallVector<LowOp, 16> Ops;
  for (unsigned A = 0; A < kArgumentCount; ++A) {
    const auto R = kFirstArgument + A;
    NdVar Value;
    for (unsigned L = 0; L < kWordsPerRegister; ++L) {
      if (!Device.test(A * kWordsPerRegister + L))
        continue;
      if (!Value.Size) {
        auto &Read = Ops.emplace_back();
        Read.Opcode = NdOp::INTRINSIC;
        Read.Addr = I.Address;
        Value = NdVar::tmp(Next++, kQuadwordBytes);
        Read.Output = Value;
        Read.addInput(
            NdVar::scalar(static_cast<uint64_t>(Intrinsic::SPUEntryRegister),
                          sizeof(Intrinsic)));
        Read.addInput(NdVar::scalar(R, kWordBytes));
      }
      auto &Part = Ops.emplace_back();
      Part.Opcode = NdOp::SUBBYTES;
      Part.Addr = I.Address;
      Part.Output = NdVar::reg(word(R, L), kWordBytes);
      Part.addInput(Value);
      Part.addInput(
          NdVar::scalar((kWordsPerRegister - 1 - L) * kWordBytes, kWordBytes));
    }
  }
  for (const auto &Op : Body)
    Ops.push_back(F.Ops.expand(I, Op));
  I.First = 0;
  I.Count = Ops.size();
  F.Ops.append(I, Ops);
  return true;
}

// Pin the current stack before a callee can observe it. The extra
// operands belong to this occurrence, never to the shared instruction.
bool projectCallFrames(ExploredFunction &Function, const FunctionGraph &Graph,
                       const BinaryImage &Image, bool &Device) {
  size_t Budget = neverd::limits::ir::kSourceEntrySpillWork;
  CallbackPlan Plan;
  if (llvm::any_of(Function.Instructions,
                   [&](const auto &I) {
                     return I.Calls &&
                            llvm::any_of(Function.Ops[I], [](const auto &Op) {
                              return Op.Opcode == NdOp::INDIR_CALL;
                            });
                   }) &&
      !planCallbacks(Function, Graph, Plan, Budget))
    return false;
  llvm::SmallVector<LowOp, 16> Ops;
  for (size_t Index = 0; Index < Function.Instructions.size(); ++Index) {
    auto &I = Function.Instructions[Index];
    if (!I.Calls)
      continue;
    if (I.Template || I.SlotAt)
      return false;
    va_t PC = I.Address;
    // The walk represents BISLED as the event test and a guarded call.
    // Only the latter changes the device frame. Its synthetic address
    // is one byte into the same four-byte instruction.
    if (Index && Function.Instructions[Index - 1].GuardsNext) {
      const auto &Guard = Function.Instructions[Index - 1];
      if (Guard.Address + Guard.Size != I.Address ||
          Guard.Size + I.Size != spu::kInstructionBytes)
        return false;
      PC = Guard.Address;
    } else if (I.Size != spu::kInstructionBytes) {
      return false;
    }
    if (!spu::validPC(PC))
      return false;
    const auto Body = Function.Ops[I];
    auto Call = llvm::find_if(Body, [](const WalkOp &Op) {
      return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
    });
    if (Call == Body.end())
      continue;
    if (Call->Opcode == NdOp::CALL && Call->NumInputs == 1 &&
        Call->Inputs[0].isConst() && !I.CallNeverReturns &&
        independentLeaf(Image, Call->Inputs[0].Offset, Budget))
      continue;
    WordSet Words;
    if (Call->Opcode == NdOp::INDIR_CALL) {
      auto Op = Function.Ops.expand(I, *Call);
      const auto Found = Plan.Words.find(Index);
      if (Found == Plan.Words.end() || I.CallNeverReturns ||
          !spu::projectCallback(
              Op, [](const NdVar &V) { return V.Offset; }, NdVar::scalar))
        return false;
      Words = Found->second;
    }
    Device = true;
    Ops.clear();
    uint64_t Next = 0;
    for (const auto &Op : Body) {
      if (Op.Elements)
        return false;
      if (Op.Output.isTemp())
        Next = std::max(Next, Op.Output.Offset + 1);
    }
    auto Temp = [&](uint16_t Size) { return NdVar::tmp(Next++, Size); };
    for (const auto &Op : Body) {
      if (&Op == Call) {
        spu::enterFrame(
            Ops, PC, [](NdVar V) { return V; }, Temp, NdVar::scalar);
        if (Words.any())
          for (unsigned W = 0; W < spu::kArgumentWords; ++W)
            if (Words.test(W))
              spu::stageCallWord(Ops, PC, W,
                                 NdVar::reg(spu::word(spu::kFirstArgument) +
                                                W * spu::kWordBytes,
                                            spu::kWordBytes),
                                 NdVar::scalar);
      }
      Ops.push_back(Function.Ops.expand(I, Op));
      if (&Op == Call && !I.CallNeverReturns)
        spu::leaveFrame(Ops, PC, NdVar::scalar);
    }
    I.First = 0;
    I.Count = Ops.size();
    Function.Ops.append(I, Ops);
  }
  return bindDeviceWords(Function, Graph, Plan.Device);
}

bool projectLocalStore(ExploredFunction &Function, const FunctionGraph &Graph,
                       const BinaryImage &Image) {
  llvm::SmallVector<LowOp, 8> Ops;
  const auto Transfer = [](const auto &Op) {
    return Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE;
  };
  // A computed offset can also name a stack slot. Use a single
  // device view for every remaining transfer in that function.
  bool Device = false, Saves = false, ReadsHeader = false;
  if (!projectCallFrames(Function, Graph, Image, Device))
    return false;
  for (const auto &I : Function.Instructions) {
    if (!llvm::any_of(Function.Ops[I], Transfer))
      continue;
    if (I.Template || I.SlotAt || I.Size != spu::kInstructionBytes)
      return false;
    const auto *Raw = Image.readVA(I.Address, I.Size);
    if (!Raw)
      return false;
    const spu::Instruction D(llvm::support::endian::read32be(Raw));
    if ((D.opcode() != spu::Opcode::STQD && D.opcode() != spu::Opcode::LQD) ||
        D.ra() != spu::kStackRegister) {
      Device = true;
      break;
    }
    Saves |= D.opcode() == spu::Opcode::STQD;
    ReadsHeader |=
        D.opcode() == spu::Opcode::LQD && spu::inFrame(D.displacement(), 0);
  }
  // Stack-only saves still carry the physical register entry contract.
  // A load with no such save reads existing device bytes.
  if (!Device && Saves && !ReadsHeader)
    return true;
  for (auto &I : Function.Instructions) {
    if (!llvm::any_of(Function.Ops[I], Transfer))
      continue;
    if (I.Template || I.SlotAt || I.Size != spu::kInstructionBytes)
      return false;
    Ops.clear();
    for (const auto &W : Function.Ops[I]) {
      if (W.Elements)
        return false;
      auto Op = W.expand();
      if (Transfer(Op) && !spu::projectLocalAccess(Op))
        return false;
      Ops.push_back(Op);
    }
    if (!Function.Ops.fuse({&I, 1}, Ops))
      return false;
  }
  return true;
}

bool settleSPU(ExploredFunction &Function, const FunctionGraph &Graph,
               const BinaryImage &Image, std::string &Reason) {
  projectInsertions(Function, Graph, Image);
  projectFrame(Function, Graph, Image);
  if (projectLocalStore(Function, Graph, Image))
    return true;
  Reason = "invalid SPU call or local-store transfer";
  return false;
}

} // namespace

void neverd::fast::holdSPUGuardedTarget(llvm::MutableArrayRef<LowOp> Ops) {
  if (Ops.size() < 3)
    return;
  auto &Address = Ops.front();
  auto &Transfer = Ops.back();
  if ((Transfer.Opcode != NdOp::INDIR_BR &&
       Transfer.Opcode != NdOp::INDIR_CALL) ||
      Transfer.NumInputs != 1 || Address.Opcode != NdOp::INT_AND ||
      !Address.Output.isTemp() || Address.Output.Size != spu::kWordBytes ||
      Transfer.Inputs[0] != Address.Output || Address.NumInputs != 2 ||
      !Address.Inputs[0].isReg() || Ops[1].Opcode != NdOp::COPY ||
      Ops[1].Output != Address.Inputs[0])
    return;
  // BISLED can overwrite the target register with its link on both
  // paths. Repeating the mask in the taken part would use the new PC.
  // Give the old masked target its own cell across the guard.
  for (const auto &Op : Ops.drop_front().drop_back()) {
    if (Op.Output == Address.Output)
      return;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (Op.Inputs[I] == Address.Output)
        return;
  }
  Address.Output = NdVar::reg(kBranchTarget, spu::kWordBytes);
  Transfer.Inputs[0] = Address.Output;
}

RegisterModel neverd::fast::spuRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  Model.Ranges.push_back(
      {spu::word(0), kBranchTarget + spu::kWordBytes, 0, spu::kWordBytes});
  // A conditional indirect transfer jumps over its own return or branch
  // when the test fails.
  Model.GuardsInstructions = true;
  Model.SettleGraph = settleSPU;
  Model.bindConvention();
  uint32_t Target;
  unsigned Within;
  if (Model.locate(kBranchTarget, Target, Within))
    Model.CellNames.emplace_back(Target, "branch_target");
  for (unsigned L = 0; L < kMaxSaves * spu::kWordsPerRegister; ++L)
    Model.CallPreserved[kSavedCell + L] = 1;
  // A signature can name fewer arguments than the SPU can pass. Keep the
  // other cells for local computations. Check their live inputs separately.
  constexpr unsigned Named = ArgumentShape{}.RegisterBytes.size();
  static_assert(Named <= spu::kArgumentCount);
  Model.IntegerArguments.resize(Named);
  return Model;
}

bool SPUArguments::needsWiderSignature(const RegisterModel &Registers) const {
  return Count > Registers.IntegerArguments.size() || Packed.any();
}

SPUArguments neverd::fast::spuArguments(const FunctionFlow &Flow,
                                        uint32_t Entry) {
  SPUArguments Args;
  // The lifter computes all words even for scalar arithmetic. Only a
  // word demanded on entry contributes to the function's interface.
  for (unsigned I = 0; I < spu::kArgumentCount; ++I) {
    const unsigned First = SPUArguments::firstWord(I);
    for (unsigned L = 0; L < spu::kWordsPerRegister; ++L) {
      if (!Flow.liveIn(Entry, First + L))
        continue;
      Args.Count = I + 1;
      if (L)
        Args.Packed.set(I);
    }
  }
  return Args;
}

SPUEntryView neverd::fast::spuLeafEntryView(const ExploredFunction &F,
                                            const FunctionGraph &G,
                                            const BinaryImage &Image) {
  if (G.Entry == NoBlock || G.Order.size() != G.Blocks.size() ||
      F.Instructions.empty() || !F.Gaps.empty() || !F.RuntimeNotes.empty() ||
      !F.ExceptionEntries.empty() || !F.FrameEntries.empty() ||
      !F.LandingRanges.empty() || F.Instructions.front().Address != F.Entry)
    return SPUEntryView::Unavailable;
  // Entry liveness already combines the paths through a branch or a loop.
  // Use it only if every possible successor is in this graph, or is a
  // return or a proved stopping instruction.
  bool HasExit = false, SavesRegisters = false, WritesStack = false;
  for (const auto &B : G.Blocks) {
    if (B.Joined || B.ExceptionEntry || B.LandingPad || B.CaseCount || !B.Count)
      return SPUEntryView::Unavailable;
    const auto &Last = F.Instructions[B.First + B.Count - 1];
    const bool Jumps = Last.Leaves == Transfer::Jump ||
                       Last.Leaves == Transfer::ConditionalJump;
    if (Jumps != (B.Taken != NoBlock) ||
        Last.fallsThrough() != (B.Next != NoBlock))
      return SPUEntryView::Unavailable;
    HasExit |= Last.Leaves == Transfer::Return || Last.Leaves == Transfer::Stop;
  }
  for (const auto &I : F.Instructions) {
    if (I.preventsIndependentRead() || I.CallNeverReturns || I.Gap ||
        I.Threaded)
      return SPUEntryView::Unavailable;
    bool Stops = false;
    for (const auto &Op : F.Ops[I]) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return SPUEntryView::Unavailable;
      WritesStack |= spu::usesStackRegister(Op.Output.expand());
      const bool DirectStore = Op.Opcode == NdOp::STORE;
      if (DirectStore ||
          (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
           Op.Inputs[0].isConst() &&
           Op.Inputs[0].Offset ==
               static_cast<uint64_t>(Intrinsic::SPUStoreQuadword))) {
        // A register save area can include unused argument slots. Keep
        // each store and read the register state without claiming a
        // fixed count or a quadword parameter for every saved register.
        if (I.Size != spu::kInstructionBytes || I.Template || I.SlotAt)
          return SPUEntryView::Unavailable;
        const auto *Raw = Image.readVA(I.Address, I.Size);
        if (!Raw)
          return SPUEntryView::Unavailable;
        const spu::Instruction D(llvm::support::endian::read32be(Raw));
        if (D.opcode() == spu::Opcode::STQD && D.ra() == spu::kStackRegister &&
            D.displacement() < 0 && D.rt() >= spu::kFirstArgument &&
            D.rt() <= spu::kLastArgument)
          SavesRegisters = true;
        else if (DirectStore)
          return SPUEntryView::Unavailable;
      }
      // SPU state accesses consume only their declared operands. They
      // cannot call a function with an unknown argument list.
      if (Op.Opcode == NdOp::INTRINSIC) {
        if (Op.Elements || !Op.NumInputs || !Op.Inputs[0].isConst())
          return SPUEntryView::Unavailable;
        const auto E = spu::effect(static_cast<Intrinsic>(Op.Inputs[0].Offset));
        if (!E || !E->matches(Arch::SPU, Op.expand(),
                              [](const NdVar &V) { return V.Offset; }))
          return SPUEntryView::Unavailable;
        if (E->terminates()) {
          if (I.Count != 1)
            return SPUEntryView::Unavailable;
          Stops = true;
        }
      }
    }
    if (Stops != (I.Leaves == Transfer::Stop))
      return SPUEntryView::Unavailable;
  }
  // Even one assignment to r1 can move a negative store into the
  // caller's frame or change which quadword the alignment mask selects.
  if (!HasExit || (SavesRegisters && WritesStack))
    return SPUEntryView::Unavailable;
  return SavesRegisters ? SPUEntryView::Registers : SPUEntryView::Parameters;
}
