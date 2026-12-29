//===- LLVMCSourceRegions.cpp - Structured native C projection ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Build a complete plan before emitting any text. Keep statements, source
/// provenance, unknown inputs, and simultaneous phi transfers with the same
/// writers that own the labelled projection.
///
//===----------------------------------------------------------------------===//

#include "../CLogicalCondition.h"
#include "LLVMCWriter.h"

#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
using namespace source_regions;
namespace {

// If one arm tests its incoming value for zero and the other has already
// proved its value nonzero, the merged value is itself the decision. The
// extra phi assignment on the zero path is local and unobservable. No test,
// volatile read or atomic attempt is repeated, and no boolean needs naming.
struct PhiGuard {
  const llvm::PHINode *Value;
  const llvm::CondBrInst *Branch;
};

const llvm::CondBrInst *nonzeroEdge(const llvm::BasicBlock *From,
                                    const llvm::BasicBlock *To,
                                    const llvm::Value *V) {
  if (!From)
    return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return nullptr;
  const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
  if (!Cmp || !Cmp->isEquality() || Cmp->hasSameSign() ||
      Cmp->getOperand(0) != V || llvm::isa<llvm::UndefValue>(V))
    return nullptr;
  const auto *C = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1));
  if (!C || !C->isZero())
    return nullptr;
  return Br->getSuccessor(Cmp->getPredicate() == llvm::CmpInst::ICMP_EQ) == To
             ? Br
             : nullptr;
}

std::optional<PhiGuard> guardedJoin(llvm::BasicBlock &BB) {
  const auto *Next = llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator());
  if (!Next || BB.phis().empty())
    return std::nullopt;
  const auto *Phi = &*BB.phis().begin();
  if (!Phi->getType()->isIntegerTy() || Phi->getNumIncomingValues() != 2 ||
      llvm::isa<llvm::PHINode>(Phi->getNextNode()) || Phi->use_empty() ||
      !llvm::all_of(Phi->users(), [&](const llvm::User *U) {
        return llvm::cast<llvm::Instruction>(U)->getParent() == &BB;
      }))
    return std::nullopt;
  for (unsigned Side : {0u, 1u}) {
    auto *Test = Phi->getIncomingBlock(Side);
    const auto *Br = nonzeroEdge(Test, &BB, Phi->getIncomingValue(Side));
    if (!Br || !Br->getCondition()->hasOneUse() ||
        (Br->getSuccessor(0) != Next->getSuccessor(0) &&
         Br->getSuccessor(1) != Next->getSuccessor(0)))
      continue;
    const auto *Other = Phi->getIncomingBlock(!Side);
    if (nonzeroEdge(Other->getSinglePredecessor(), Other,
                    Phi->getIncomingValue(!Side)))
      return PhiGuard{Phi, Br};
  }
  return std::nullopt;
}

// A private bit test over an argument can be shared after either arm.
// Reject even identical loads: a call in one arm may change the value.
const llvm::ICmpInst *argumentBitTest(const llvm::BasicBlock &BB) {
  auto *Br = llvm::cast<llvm::CondBrInst>(BB.getTerminator());
  auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
  if (!Cmp || Cmp->getParent() != &BB || !Cmp->hasOneUse() ||
      !Cmp->isEquality() || Cmp->hasSameSign() ||
      !llvm::isa<llvm::ConstantInt>(Cmp->getOperand(1)))
    return nullptr;
  auto *Mask = llvm::dyn_cast<llvm::BinaryOperator>(Cmp->getOperand(0));
  if (!Mask || Mask->getParent() != &BB || !Mask->hasOneUse() ||
      Mask->getOpcode() != llvm::Instruction::And ||
      !llvm::isa<llvm::Argument>(Mask->getOperand(0)) ||
      !llvm::isa<llvm::ConstantInt>(Mask->getOperand(1)))
    return nullptr;
  return Cmp;
}
} // namespace

bool LLVMCWriter::tryWriteImageRegions(llvm::Function &Fn, int Indent) {
  // Do not claim scopes with alternate entries, an addressable label or a
  // layout-specific join/cursor projection. They have separate owners.
  if ((!Opts.Image && !FunctionEntry) || DebugFn || Fn.hasPersonalityFn() ||
      !AddressLabelBlocks.empty() || !JoinCallArgAllocas.empty() ||
      !ForwardedFieldArgs.empty() || !InlinedFallthroughBlocks.empty() ||
      !FoldedJoinArms.empty() || Fn.size() > limits::ir::kSourceRegionBlocks ||
      Fn.getInstructionCount() >
          limits::backend::kLLVMCScalarRegionsBuildInstructionsLimit)
    return false;

  // The layout scan can predict that a common return will be inlined.
  // With a PHI fed by calls or loads, the ordinary writer may still need
  // a jump after emitting the transfers. Plan those return edges too.
  if (ReferencedBlocks.empty() &&
      llvm::none_of(Fn, [](const llvm::BasicBlock &BB) {
        return llvm::isa<llvm::ReturnInst>(BB.getTerminator()) &&
               !BB.phis().empty() &&
               BB.phis().begin()->getNumIncomingValues() > 1;
      }))
    return false;

  std::vector<Block> Blocks(Fn.size());
  std::vector<llvm::BasicBlock *> Layout;
  Layout.reserve(Fn.size());
  // Null denotes default. Shared case labels (including default) have a
  // single transfer on the edge from this switch to their common successor.
  using Labels = llvm::SmallVector<const llvm::ConstantInt *, 2>;
  llvm::DenseMap<unsigned, std::vector<Labels>> Switches;
  const llvm::SwitchInst *FirstSwitch = nullptr;
  for (auto &BB : Fn) {
    auto Index = static_cast<unsigned>(Layout.size());
    Layout.push_back(&BB);
    auto &B = Blocks[Index];
    auto *Term = BB.getTerminator();
    if (BB.hasAddressTaken() || BB.isEHPad() ||
        !llvm::isa<llvm::UncondBrInst, llvm::CondBrInst, llvm::SwitchInst,
                   llvm::ReturnInst, llvm::UnreachableInst>(Term))
      return false;
    // A direct read of missing machine state prints a trapping expression.
    // Preserve its guard. A PHI, deferred copy or omitted conversion
    // transports availability instead of observing the value here.
    for (auto &I : BB) {
      auto *Call = llvm::dyn_cast<llvm::CallInst>(&I);
      if (!Call || Call->use_empty() || !Call->arg_empty() ||
          !llvm_source_unknown::isValue(Call))
        continue;
      for (auto *User : Call->users()) {
        auto *Read = llvm::cast<llvm::Instruction>(User);
        if (!llvm::isa<llvm::PHINode>(Read) &&
            !DeferredUnknownFlags.count(Read) && !OmittedUnknowns.count(Read))
          Blocks[BlockLayout.lookup(Read->getParent())].KeepGuard = true;
      }
    }
    // An edge split can retain a missing-state seed after the last use
    // disappeared. Just as in writeInstructionImpl, the marker is not a
    // call to emit. Do not build a guard for it or skip a real call.
    // A value inlined into its consumer needs no Body, but does not
    // turn a return prefix into an empty, freely duplicable transfer.
    bool PureEdge = true;
    B.Empty = llvm::isa<llvm::CondBrInst, llvm::UncondBrInst>(Term) &&
              llvm::all_of(BB, [&](const auto &I) {
                if (&I == Term || llvm::isa<llvm::PHINode>(I) ||
                    (I.use_empty() && llvm_source_unknown::isValue(&I)))
                  return true;
                PureEdge = false;
                return Analysis.Inlinable.count(&I) && !instructionIsPrinted(I);
              });
    // A return PHI can select a small expression over the values published
    // at a loop exit. Spell it after those copies, not before the loop or
    // on its retry edge. Never duplicate a read, call or named definition.
    auto ReturnStep = [&](const llvm::Instruction &I) {
      return I.getType()->isIntegerTy() && Analysis.Inlinable.count(&I) &&
             (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(I) ||
              I.isBitwiseLogicOp() || I.getOpcode() == llvm::Instruction::Add ||
              I.getOpcode() == llvm::Instruction::Sub);
    };
    if (llvm::isa<llvm::UncondBrInst>(Term)) {
      auto *Next = Term->getSuccessor(0);
      if (llvm::isa<llvm::ReturnInst>(Next->getTerminator())) {
        auto Phis = Next->phis();
        const auto &Value = *BB.getFirstNonPHIIt();
        B.ReturnPrefix =
            llvm::hasNItemsOrLess(Phis.begin(), Phis.end(),
                                  limits::kMaxReturnTailStatements) &&
            (PureEdge || (Value.getNextNode() == Term && ReturnStep(Value) &&
                          Value.hasOneUse() &&
                          llvm::isa<llvm::PHINode>(*Value.user_begin())));
      }
    }
    if (llvm::isa<llvm::ReturnInst>(Term)) {
      size_t Size = 0;
      B.ReturnOnly = llvm::all_of(BB, [&](const auto &I) {
        if (&I == Term || llvm::isa<llvm::PHINode>(I))
          return true;
        return ++Size <= limits::kMaxReturnTailStatements && ReturnStep(I);
      });
    }
    auto Add = [&](const llvm::BasicBlock *To) {
      // A split edge can feed a cycle of dead register PHIs. Ask the
      // parallel-copy writer before making a branch just for that edge.
      const bool Copies = llvm::any_of(To->phis(), [&](const auto &Phi) {
        return phiIncomingIsPrinted(&Phi, Phi.getIncomingValueForBlock(&BB),
                                    /*ForceMaterialized=*/true);
      });
      B.Edges.push_back(
          {static_cast<unsigned>(BlockLayout.lookup(To)), Copies});
    };
    if (auto *SW = llvm::dyn_cast<llvm::SwitchInst>(Term)) {
      if (!FirstSwitch)
        FirstSwitch = SW;
      B.Switch = true;
      auto &Groups = Switches[Index];
      llvm::DenseMap<const llvm::BasicBlock *, size_t> Seen;
      auto Label = [&](const llvm::BasicBlock *To, const llvm::ConstantInt *C) {
        auto [It, First] = Seen.try_emplace(To, Groups.size());
        if (First) {
          Add(To);
          Groups.emplace_back();
        }
        Groups[It->second].push_back(C);
      };
      for (const auto &C : SW->cases())
        Label(C.getCaseSuccessor(), C.getCaseValue());
      Label(SW->getDefaultDest(), nullptr);
    } else {
      for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
        Add(Term->getSuccessor(I));
    }
  }
  llvm::DenseMap<const llvm::BasicBlock *, PhiGuard> Guards;
  for (auto &BB : Fn)
    if (auto Guard = guardedJoin(BB);
        Guard && !Analysis.DeadFrameStores.count(Guard->Value) &&
        !DeferredUnknownFlags.count(Guard->Value) &&
        llvm::all_of(Guard->Value->incoming_values(), [&](llvm::Value *V) {
          return phiIncomingIsPrinted(Guard->Value, V,
                                      /*ForceMaterialized=*/true);
        })) {
      auto &Test = Blocks[BlockLayout.lookup(Guard->Branch->getParent())];
      Test.Edges = {{static_cast<unsigned>(BlockLayout.lookup(&BB)), true}};
      // The continuation is reached through either the guarded block
      // or the original bypass. Both edges' transfers now belong inside
      // the guarded region, not on the plan's unconditional fallthrough.
      Blocks[BlockLayout.lookup(&BB)].Edges.front().HasCopies = false;
      Guards.try_emplace(&BB, *Guard);
    }

  // A sequence of optional operations can have two copies of every
  // following test, one after the call and one on its bypass. Reuse
  // the empty test block in the display plan, not in the source IR.
  // No incoming PHI, outgoing copy or guarded read may change paths.
  llvm::DenseMap<unsigned, const llvm::ICmpInst *> SharedTests;
  for (const auto &Head : Blocks) {
    if (Head.Switch || Head.Edges.size() != 2)
      continue;
    unsigned A = Head.Edges[0].Target, B = Head.Edges[1].Target;
    if (!Blocks[A].Empty)
      std::swap(A, B);
    const auto &X = Blocks[A];
    auto &Y = Blocks[B];
    if (!X.Empty || Y.Empty || X.Switch || Y.Switch || X.KeepGuard ||
        Y.KeepGuard || X.Edges.size() != 2 || Y.Edges.size() != 2 ||
        !Layout[A]->phis().empty() || SharedTests.count(A))
      continue;
    auto SameEdge = [&](unsigned I) {
      const auto &E = X.Edges[I], &F = Y.Edges[I];
      return E.Target == F.Target && E.Target != A && E.Target != B &&
             !E.HasCopies && !F.HasCopies;
    };
    if (!SameEdge(0) || !SameEdge(1))
      continue;
    const auto *L = argumentBitTest(*Layout[A]);
    const auto *R = argumentBitTest(*Layout[B]);
    if (!L || !R || L->getPredicate() != R->getPredicate() ||
        L->getOperand(1) != R->getOperand(1) ||
        !llvm::cast<llvm::Instruction>(L->getOperand(0))
             ->isIdenticalTo(llvm::cast<llvm::Instruction>(R->getOperand(0))) ||
        !Analysis.Inlinable.count(R) ||
        !Analysis.Inlinable.count(R->getOperand(0)))
      continue;
    SharedTests.try_emplace(A, R);
    Y.Edges = {{A, false}};
  }

  auto Plan = source_regions::build(Blocks, 0);
  if (!Plan)
    return false;

  if (FirstSwitch && tryWriteReturnSwitch(Fn, *FirstSwitch, Indent))
    return true;
  std::vector<std::string> Flags;
  if (Plan->Flags) {
    reserveRegionNames(Fn);
    // Number local decisions independently of register and temporary names.
    llvm::SaveAndRestore<int> Number(NextVar, 0);
    for (unsigned I = 0; I < Plan->Flags; ++I)
      Flags.push_back(freshVar("guard"));
  }
  // The region replaces the terminator, not just a subexpression.
  // Record the instruction on the finished condition so that private
  // delimiters cannot affect negation or comparison simplification.
  auto Anchor = [&](const llvm::Instruction *I, std::string &Text) {
    if (SourceRecorder)
      if (auto Event = SourceRecorder->instruction(*I))
        Text =
            SourceRecorder->begin(*Event) + Text + SourceRecorder->end(*Event);
  };
  auto Condition = [&](Test T) -> std::string {
    if (T.K == Test::Constant)
      return T.Invert ? "0" : "1";
    if (T.K == Test::Flag)
      return T.Invert ? "!" + Flags[T.Index] : Flags[T.Index];
    // An inline test no longer needs a Body operation, but starts a
    // distinct path just as it did when Body visited its instructions.
    if (Blocks[T.Index].Empty)
      clearRegionPath();
    const auto *Br =
        llvm::cast<llvm::CondBrInst>(Layout[T.Index]->getTerminator());
    llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                            Br);
    const auto *V = Br->getCondition();
    auto Text = condStr(V);
    if (T.Invert)
      Text = invertCondition(V, std::move(Text));
    if (!SourceRecorder)
      return Text;
    if (const auto *Other = SharedTests.lookup(T.Index)) {
      // Both paths now navigate to this spelling of the test.
      for (const auto *Cmp : {llvm::cast<llvm::ICmpInst>(V), Other}) {
        Anchor(llvm::cast<llvm::Instruction>(Cmp->getOperand(0)), Text);
        Anchor(Cmp, Text);
      }
      Anchor(Other->getParent()->getTerminator(), Text);
    } else if (const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(V);
               Cmp && Analysis.Inlinable.count(Cmp) &&
               !instructionIsPrinted(*Cmp)) {
      // A comparison with no line of its own belongs to its operand of
      // the condition, even when the header carries two branches.
      Anchor(Cmp, Text);
    }
    Anchor(Br, Text);
    return Text;
  };
  auto Simple = [&](Test T) {
    if (T.K != Test::Branch)
      return T.K == Test::Flag;
    auto *Br = llvm::cast<llvm::CondBrInst>(Layout[T.Index]->getTerminator());
    const auto *V = Br->getCondition();
    if (llvm::isa<llvm::Argument>(V))
      return true;
    auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(V);
    return Cmp && llvm::isa<llvm::Argument>(Cmp->getOperand(0)) &&
           llvm::isa<llvm::ConstantInt>(Cmp->getOperand(1));
  };
  auto Copies = [&](const llvm::BasicBlock *From, const llvm::BasicBlock *To,
                    int Level) {
    clearRegionPath();
    llvm::SaveAndRestore<const llvm::Instruction *> Context(
        EmittingInstruction, From->getTerminator());
    writePhiCopies(From, To, Level, /*ForceMaterialized=*/true);
  };
  // A final, isolated PHI is just the result selected on this edge.
  // Keep the original return printer and both instruction anchors. Do
  // not bypass other transfers or a deferred availability check.
  auto ReturnCopy = [&](llvm::BasicBlock *From, llvm::BasicBlock *To,
                        int Level) {
    auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(To->getTerminator());
    auto *Phi = llvm::dyn_cast<llvm::PHINode>(&To->front());
    if (!Ret || !Phi || Phi->getNextNode() != Ret ||
        Ret->getReturnValue() != Phi || !Phi->hasOneUse() || InferredVoid ||
        ReturnsNoValue || !PointerReturnType.empty() ||
        DeferredUnknownFlags.count(Phi) || ValueTexts.count(Phi))
      return false;
    const auto *Ty = Phi->getType();
    if (!Ty->isIntegerTy(8) && !Ty->isIntegerTy(16) && !Ty->isIntegerTy(32) &&
        !Ty->isIntegerTy(64))
      return false;
    auto *In = Phi->getIncomingValueForBlock(From);
    if (!llvm::isa<llvm::ConstantInt>(In) &&
        (!ValNames.count(In) || Analysis.Inlinable.count(In) ||
         DeferredUnknownFlags.count(In) || ValueTexts.count(In)))
      return false;
    clearRegionPath();
    noteLabelPlace(From);
    llvm::SaveAndRestore<const llvm::Instruction *> Context(
        EmittingInstruction, From->getTerminator());
    auto Value = argumentOperand(*Phi, In);
    Anchor(Phi, Value);
    noteLabelPlace(To);
    EmittingInstruction = Ret;
    const auto Event =
        SourceRecorder ? SourceRecorder->instruction(*Ret) : std::nullopt;
    if (Event)
      OS << SourceRecorder->begin(*Event);
    writeReturn(*Ret, Level, std::move(Value));
    if (Event)
      OS << SourceRecorder->end(*Event);
    FoldedLocalNames.push_back(getName(Phi));
    return true;
  };
  auto Write = [&](auto &&Self, const Region::List &Code, int Level) -> void {
    for (auto Pos = Code.begin(); Pos != Code.end(); ++Pos) {
      const auto &R = *Pos;
      switch (R.K) {
      case Region::Body: {
        clearRegionPath();
        auto *BB = Layout[R.Index];
        const auto It = Guards.find(BB);
        if (It != Guards.end()) {
          const auto &G = It->second;
          std::string Value = getName(G.Value);
          Anchor(G.Branch, Value);
          emitIndent(Level);
          OS << "if (" << Value << ") {\n";
        }
        for (auto I = BB->begin(); I != BB->end();) {
          auto &Inst = *I++;
          if (llvm::isa<llvm::PHINode, llvm::UncondBrInst, llvm::CondBrInst,
                        llvm::SwitchInst>(Inst))
            continue;
          // Only fuse an immediately extracted success bit into its own
          // definition. Keep a separately observed old word, a deferred
          // value, or an inlined extract on the ordinary aggregate path.
          const llvm::ExtractValueInst *Flag = nullptr;
          if (auto *CAS = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&Inst);
              CAS && CAS->hasOneUse() &&
              CAS->getCompareOperand()->getType()->isIntegerTy() &&
              !Analysis.Inlinable.count(CAS->getCompareOperand())) {
            auto *Use =
                llvm::dyn_cast<llvm::ExtractValueInst>(CAS->getNextNode());
            if (Use && Use->getAggregateOperand() == CAS &&
                Use->getNumIndices() == 1 && Use->getIndices().front() == 1 &&
                ValNames.count(Use) && !ValueTexts.count(Use) &&
                !DeferredUnknownFlags.count(Use) &&
                instructionIsPrinted(*Use)) {
              Flag = Use;
              ++I;
            }
          }
          writeInstruction(Inst, Level + (It != Guards.end()), Flag);
        }
        if (It != Guards.end()) {
          const auto *Next = BB->getTerminator()->getSuccessor(0);
          if (!Next->phis().empty()) {
            Copies(BB, Next, Level + 1);
            emitIndent(Level);
            OS << "} else {\n";
            Copies(It->second.Branch->getParent(), Next, Level + 1);
          }
          emitIndent(Level);
          OS << "}\n";
        }
        break;
      }
      case Region::Copies: {
        auto Next = std::next(Pos);
        if (Next != Code.end() && Next->K == Region::Body &&
            Next->Index == R.Target &&
            ReturnCopy(Layout[R.Index], Layout[R.Target], Level))
          ++Pos;
        else
          Copies(Layout[R.Index], Layout[R.Target], Level);
        break;
      }
      case Region::If: {
        auto CanJoin = [](const Region::List &Arm) {
          return Arm.size() == 1 && Arm.front().K == Region::If;
        };
        const Region *Current = &R;
        emitIndent(Level);
        for (;;) {
          // Prefer a chain whichever successor supplied the next test.
          // An intervening statement, including a copy, still needs braces.
          const auto &Arms = Current->Arms;
          // No transfer or prefix can run between two such tests. Render
          // each condition once and retain both branch observations.
          if (Arms[1].empty() && CanJoin(Arms[0])) {
            const Region &Inner = Arms[0].front();
            if (Inner.Arms[1].empty() && Simple(Current->Condition) &&
                Simple(Inner.Condition)) {
              auto Left = Condition(Current->Condition);
              auto Right = Condition(Inner.Condition);
              OS << "if ("
                 << joinLogicalConditions(std::move(Left), std::move(Right),
                                          /*IsAnd=*/true)
                 << ") {\n";
              Self(Self, Inner.Arms[0], Level + 1);
              emitIndent(Level);
              OS << "}\n";
              break;
            }
          }
          const bool Flip =
              !Arms[1].empty() && !CanJoin(Arms[1]) && CanJoin(Arms[0]);
          Test T = Current->Condition;
          OS << "if (" << Condition(Flip ? T.inverted() : T) << ") {\n";
          Self(Self, Arms[Flip], Level + 1);
          emitIndent(Level);
          const auto &Other = Arms[!Flip];
          if (CanJoin(Other)) {
            OS << "} else ";
            Current = &Other.front();
            continue;
          }
          if (!Other.empty()) {
            OS << "} else {\n";
            Self(Self, Other, Level + 1);
            emitIndent(Level);
          }
          OS << "}\n";
          break;
        }
        break;
      }
      case Region::Switch: {
        auto *SW =
            llvm::cast<llvm::SwitchInst>(Layout[R.Index]->getTerminator());
        const auto &Groups = Switches.find(R.Index)->second;
        llvm::SaveAndRestore<const llvm::Instruction *> Context(
            EmittingInstruction, SW);
        auto Selector = switchSelector(*SW);
        Anchor(SW, Selector);
        emitIndent(Level);
        OS << "switch (" << Selector << ") {\n";
        for (auto [Index, Arm] : llvm::enumerate(R.Arms)) {
          for (auto *Value : Groups[Index]) {
            emitIndent(Level);
            if (Value)
              OS << "case " << switchLabel(*SW, Value, /*Normalize=*/true)
                 << ":";
            else
              OS << "default:";
            OS << (Value == Groups[Index].back() ? " {\n" : "\n");
          }
          Self(Self, Arm, Level + 1);
          emitIndent(Level);
          OS << "}\n";
        }
        emitIndent(Level);
        OS << "}\n";
        break;
      }
      case Region::Loop:
      case Region::DoWhile:
        emitIndent(Level);
        if (R.K == Region::Loop)
          OS << "while (" << Condition(R.Condition) << ") {\n";
        else
          OS << "do {\n";
        Self(Self, R.Arms.front(), Level + 1);
        emitIndent(Level);
        if (R.K == Region::Loop)
          OS << "}\n";
        else
          OS << "} while (" << Condition(R.Condition) << ");\n";
        break;
      case Region::Break:
      case Region::Continue:
        emitIndent(Level);
        OS << (R.K == Region::Break ? "break;\n" : "continue;\n");
        break;
      case Region::Declare:
        emitIndent(Level);
        // condStr may spell an i1 comparison as the original wide operand.
        // Conversion to bool tests all its bits, not just the lowest byte.
        OS << "bool " << Flags[R.Index];
        if (auto Next = std::next(Pos); Next != Code.end() &&
                                        Next->K == Region::Set &&
                                        Next->Index == R.Index) {
          OS << " = " << Condition(Next->Condition);
          Pos = Next;
        }
        OS << ";\n";
        break;
      case Region::Set:
        emitIndent(Level);
        OS << Flags[R.Index] << " = " << Condition(R.Condition) << ";\n";
        break;
      }
    }
  };
  Write(Write, Plan->Code, Indent);
  clearRegionPath();
  return true;
}
} // namespace neverd
