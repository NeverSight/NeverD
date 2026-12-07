//===- LLVMCRegistrationCallbacks.cpp - PE32 frames as printed C ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The native x86 registration lowering (MedLLVMNativeRegistration) brackets
/// each stretch of an `_except_handler3` or `_except_handler4` frame that
/// runs at a try level with `llvm.seh.scope.begin` and `llvm.seh.scope.end`
/// invokes unwinding to that level's pad, and opens each stretch run at no
/// level with a `llvm.seh.scope.end` call. It outlines each filter and
/// termination handler as a callback (outlineX86RegistrationCallbacks). A
/// filter takes no argument: `llvm.frameaddress(1)` is the frame its runtime
/// entry runs in, `llvm.eh.recoverfp` finds the parent's frame from it, and
/// the word 20 bytes below it holds the exception pointers. A termination
/// handler takes its abnormal flag and the parent's `llvm.localaddress()`.
/// Both reach the parent's escaped storage through `llvm.localrecover`.
///
/// C has none of these intrinsics. It states the same frame with a `__try`
/// per scope, a filter expression that reads the exception pointers as
/// GetExceptionInformation(), and helpers that reach their parent's storage
/// through pointers the parent passes. On the private source clone, before
/// anything prints, this rewrites a frame into that form:
///
/// - the lowering enters each block at its level and leaves it to no level,
///   a level's pad unwinding to the enclosing level's; a range marker of C
///   opens or closes one level. So each scope invoke becomes the
///   `llvm.seh.try.begin` invokes of its pad's levels from the outermost in,
///   or the `llvm.seh.try.end` invokes from the innermost out; a marker call,
///   which no edge leaves, guards nothing and goes, as does the no-op invoke
///   that keeps a scope no code runs in;
/// - a block whose level the frame's level word selects gets a copy per
///   level, since C puts no block in two tries;
/// - each filter becomes a captured source filter (LLVMSourceSEHFilter) that
///   takes the exception pointers and a pointer to each escaped slot it
///   recovers, which its catchpad supplies;
/// - each termination handler becomes a source helper that takes its flag
///   and the same pointers, which each call passes.
///
/// A frame whose callbacks take any other shape keeps every intrinsic, and
/// it and its callbacks carry the reason, which the writer refuses them with.
//===----------------------------------------------------------------------===//

#include "LLVMCRegistrationCallbacks.h"

#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/LLVMSourceSEHFilter.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ValueMapper.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace neverd::llvmc {
namespace {

/// Where the exception pointers lie below the frame a filter's runtime entry
/// runs in: EH3 and EH4 enter a filter with EBP 16 bytes past the
/// registration, and keep the pointers one word before it.
constexpr int64_t kExceptionPointersCell = -20;

using Refusal = std::string;

llvm::IntrinsicInst *intrinsicCall(llvm::Value *Value, llvm::Intrinsic::ID ID) {
  auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(Value);
  return Call && Call->getIntrinsicID() == ID ? Call : nullptr;
}

bool isScopeMarker(const llvm::CallBase &Call) {
  const llvm::Function *Callee = Call.getCalledFunction();
  return Callee &&
         (Callee->getIntrinsicID() == llvm::Intrinsic::seh_scope_begin ||
          Callee->getIntrinsicID() == llvm::Intrinsic::seh_scope_end);
}

/// One outlined callback of a frame and the values its rewrite replaces.
struct Callback {
  llvm::Function *Function = nullptr;
  bool Filter = false;
  /// Each escaped slot it recovers, by escape index, with its recoveries.
  std::map<unsigned, llvm::SmallVector<llvm::IntrinsicInst *, 1>> Recovered;
  /// A filter's runtime frame, the parent frame recovered from it, and the
  /// address and load of the exception pointers when it reads them.
  llvm::IntrinsicInst *RuntimeFrame = nullptr;
  llvm::IntrinsicInst *ParentFrame = nullptr;
  llvm::GetElementPtrInst *Cell = nullptr;
  llvm::LoadInst *Pointers = nullptr;
};

/// The parent frame \p Frame of \p Result's callback may only be recovered
/// from: each use must be a localrecover of \p Parent's escaped storage.
std::optional<Refusal> collectRecoveries(llvm::Value &Frame,
                                         const llvm::Function &Parent,
                                         Callback &Result) {
  for (llvm::User *User : Frame.users()) {
    auto *Recover = intrinsicCall(User, llvm::Intrinsic::localrecover);
    if (!Recover || Recover->getArgOperand(1) != &Frame ||
        Recover->getArgOperand(0)->stripPointerCasts() != &Parent)
      return Refusal("a registration callback uses its parent's frame other "
                     "than to recover escaped storage");
    const auto *Index =
        llvm::dyn_cast<llvm::ConstantInt>(Recover->getArgOperand(2));
    if (!Index)
      return Refusal("a registration callback recovers storage by a "
                     "variable index");
    Result.Recovered[Index->getZExtValue()].push_back(Recover);
  }
  return std::nullopt;
}

/// The filter's runtime frame may only lead to its parent's frame and to the
/// exception pointers' cell, each once, in the entry block.
std::optional<Refusal> matchFilterFrame(llvm::Function &F,
                                        const llvm::Function &Parent,
                                        Callback &Result) {
  for (llvm::Instruction &I : llvm::instructions(F)) {
    if (auto *Call = intrinsicCall(&I, llvm::Intrinsic::frameaddress)) {
      const auto *Depth =
          llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(0));
      if (Result.RuntimeFrame || !Depth || !Depth->equalsInt(1) ||
          Call->getParent() != &F.getEntryBlock())
        return Refusal("a registration filter reads a frame other than its "
                       "runtime entry's");
      Result.RuntimeFrame = Call;
    } else if (auto *Call = intrinsicCall(&I, llvm::Intrinsic::eh_recoverfp)) {
      if (Result.ParentFrame ||
          Call->getArgOperand(0)->stripPointerCasts() != &Parent ||
          Call->getParent() != &F.getEntryBlock())
        return Refusal("a registration filter recovers a frame other than "
                       "its parent's");
      Result.ParentFrame = Call;
    }
  }
  if (!Result.RuntimeFrame || !Result.ParentFrame ||
      Result.ParentFrame->getArgOperand(1) != Result.RuntimeFrame)
    return Refusal("a registration filter does not recover its parent's "
                   "frame from its runtime entry");
  for (llvm::User *User : Result.RuntimeFrame->users()) {
    if (User == Result.ParentFrame)
      continue;
    auto *Cell = llvm::dyn_cast<llvm::GetElementPtrInst>(User);
    const auto *Offset =
        Cell && Cell->getPointerOperand() == Result.RuntimeFrame &&
                Cell->getNumIndices() == 1 &&
                Cell->getSourceElementType()->isIntegerTy(8)
            ? llvm::dyn_cast<llvm::ConstantInt>(Cell->getOperand(1))
            : nullptr;
    auto *Load = Cell && Cell->hasOneUse()
                     ? llvm::dyn_cast<llvm::LoadInst>(Cell->user_back())
                     : nullptr;
    if (Result.Cell || !Offset ||
        Offset->getSExtValue() != kExceptionPointersCell || !Load ||
        !Load->isSimple() || Load->getPointerOperand() != Cell ||
        !Load->getType()->isPointerTy() ||
        Load->getType()->getPointerAddressSpace())
      return Refusal("a registration filter reads its runtime frame other "
                     "than at the exception pointers");
    Result.Cell = Cell;
    Result.Pointers = Load;
  }
  return std::nullopt;
}

/// Whether \p F, which \p Parent names as a filter when \p Filter and calls
/// as a termination handler otherwise, is a callback the native lowering
/// outlined, read into \p Result.
std::optional<Refusal> matchCallback(llvm::Function &F,
                                     const llvm::Function &Parent, bool Filter,
                                     Callback &Result) {
  Result.Function = &F;
  Result.Filter = Filter;
  llvm::FunctionType *Type = F.getFunctionType();
  if (F.isDeclaration() || !F.hasLocalLinkage() || Type->isVarArg())
    return Refusal("a registration callback is not a local definition");
  if (Filter
          ? !Type->getReturnType()->isIntegerTy(32) || Type->getNumParams() != 0
          : !Type->getReturnType()->isVoidTy() || Type->getNumParams() != 2 ||
                !Type->getParamType(0)->isIntegerTy(8) ||
                !Type->getParamType(1)->isPointerTy())
    return Refusal("a registration callback does not have its runtime type");
  llvm::Value *Frame = nullptr;
  if (Filter) {
    if (auto Refused = matchFilterFrame(F, Parent, Result))
      return Refused;
    Frame = Result.ParentFrame;
  } else {
    Frame = F.getArg(1);
  }
  if (auto Refused = collectRecoveries(*Frame, Parent, Result))
    return Refused;
  // What remains must not read a frame: C states none of these.
  for (llvm::Instruction &I : llvm::instructions(F)) {
    const auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&I);
    if (!Call)
      continue;
    switch (Call->getIntrinsicID()) {
    case llvm::Intrinsic::localrecover:
      if (Call->getArgOperand(1) != Frame)
        return Refusal("a registration callback recovers another frame");
      break;
    case llvm::Intrinsic::frameaddress:
    case llvm::Intrinsic::eh_recoverfp:
      if (Call != Result.RuntimeFrame && Call != Result.ParentFrame)
        return Refusal("a registration callback reads a frame other than its "
                       "parent's");
      break;
    case llvm::Intrinsic::localaddress:
    case llvm::Intrinsic::localescape:
    case llvm::Intrinsic::returnaddress:
    case llvm::Intrinsic::addressofreturnaddress:
    case llvm::Intrinsic::sponentry:
      return Refusal("a registration callback reads its own frame");
    default:
      break;
    }
  }
  return std::nullopt;
}

/// Whether \p Parent uses \p C only as the native lowering does: a filter as
/// the one operand of its catchpads, a termination handler as the callee of
/// calls given the parent's local address.
std::optional<Refusal> matchUses(const Callback &C,
                                 const llvm::Function &Parent) {
  for (const llvm::Use &Use : C.Function->uses()) {
    const llvm::User *User = Use.getUser();
    if (C.Filter) {
      const auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(User);
      if (!Pad || Pad->getFunction() != &Parent || Pad->arg_size() != 1 ||
          Use.getOperandNo() != 0)
        return Refusal("a registration filter is used other than as its "
                       "catchpad's filter");
      continue;
    }
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(User);
    const auto *Frame =
        Call && Call->arg_size() == 2
            ? llvm::dyn_cast<llvm::IntrinsicInst>(Call->getArgOperand(1))
            : nullptr;
    if (!Call || !llvm::isa<llvm::CallInst, llvm::InvokeInst>(Call) ||
        Call->getFunction() != &Parent || !Call->isCallee(&Use) ||
        Call->getFunctionType() != C.Function->getFunctionType() || !Frame ||
        Frame->getIntrinsicID() != llvm::Intrinsic::localaddress ||
        Frame->getFunction() != &Parent)
      return Refusal("a registration termination handler is used other than "
                     "as a call given its parent's frame");
  }
  return std::nullopt;
}

/// Gives \p C the source form: its frame arguments become a pointer per slot
/// of \p Escape it recovers, after the exception pointers of a filter or the
/// flag of a termination handler, and its parent supplies them.
void rewriteCallback(Callback &C, llvm::IntrinsicInst *Escape,
                     const llvm::Function *&Only) {
  llvm::Function &Old = *C.Function;
  llvm::Module &Module = *Old.getParent();
  auto *Pointer = llvm::PointerType::get(Module.getContext(), 0);
  llvm::SmallVector<llvm::Type *, 8> Params{
      C.Filter ? Pointer : Old.getFunctionType()->getParamType(0)};
  llvm::SmallVector<llvm::Value *, 8> Slots;
  for (const auto &Recovered : C.Recovered) {
    Params.push_back(Pointer);
    Slots.push_back(Escape->getArgOperand(Recovered.first));
  }
  auto *Type = llvm::FunctionType::get(Old.getReturnType(), Params, false);
  auto *New = llvm::Function::Create(Type, Old.getLinkage(),
                                     Old.getAddressSpace(), "", &Module);
  New->setCallingConv(Old.getCallingConv());
  New->setAttributes(llvm::AttributeList::get(
      Module.getContext(), Old.getAttributes().getFnAttrs(),
      Old.getAttributes().getRetAttrs(),
      {C.Filter ? llvm::AttributeSet()
                : Old.getAttributes().getParamAttrs(0)}));
  New->copyMetadata(&Old, 0);
  New->addFnAttr(LLVMSourceBody);
  if (C.Filter)
    New->addFnAttr(LLVMSourceSEHFilter);
  New->splice(New->begin(), &Old);
  New->takeName(&Old);

  llvm::Argument *First = New->getArg(0);
  if (C.Filter) {
    First->setName("exception.pointers");
    if (C.Pointers) {
      C.Pointers->replaceAllUsesWith(First);
      C.Pointers->eraseFromParent();
      C.Cell->eraseFromParent();
    }
  } else {
    First->takeName(Old.getArg(0));
    Old.getArg(0)->replaceAllUsesWith(First);
  }
  unsigned Next = 1;
  for (auto &[Index, Recoveries] : C.Recovered) {
    llvm::Argument *Slot = New->getArg(Next++);
    Slot->setName(Escape->getArgOperand(Index)->getName());
    for (llvm::IntrinsicInst *Recover : Recoveries) {
      Recover->replaceAllUsesWith(Slot);
      Recover->eraseFromParent();
    }
  }
  if (C.Filter) {
    C.ParentFrame->eraseFromParent();
    C.RuntimeFrame->eraseFromParent();
  }

  llvm::SmallVector<llvm::User *, 4> Users(Old.users());
  for (llvm::User *User : Users) {
    if (auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(User)) {
      llvm::SmallVector<llvm::Value *, 8> Args{New};
      Args.append(Slots.begin(), Slots.end());
      auto *Replacement = llvm::CatchPadInst::Create(
          Pad->getCatchSwitch(), Args, "", Pad->getIterator());
      Replacement->copyMetadata(*Pad);
      Replacement->takeName(Pad);
      Pad->replaceAllUsesWith(Replacement);
      Pad->eraseFromParent();
      continue;
    }
    auto *Call = llvm::cast<llvm::CallBase>(User);
    llvm::SmallVector<llvm::Value *, 8> Args{Call->getArgOperand(0)};
    Args.append(Slots.begin(), Slots.end());
    llvm::SmallVector<llvm::OperandBundleDef, 1> Bundles;
    Call->getOperandBundlesAsDefs(Bundles);
    llvm::CallBase *Replacement;
    if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Call))
      Replacement = llvm::InvokeInst::Create(Type, New, Invoke->getNormalDest(),
                                             Invoke->getUnwindDest(), Args,
                                             Bundles, "", Call->getIterator());
    else
      Replacement = llvm::CallInst::Create(Type, New, Args, Bundles, "",
                                           Call->getIterator());
    Replacement->setCallingConv(Call->getCallingConv());
    Replacement->setAttributes(llvm::AttributeList::get(
        Module.getContext(), Call->getAttributes().getFnAttrs(),
        Call->getAttributes().getRetAttrs(),
        {Call->getAttributes().getParamAttrs(0)}));
    Replacement->copyMetadata(*Call);
    auto *Frame = llvm::cast<llvm::Instruction>(Call->getArgOperand(1));
    Call->eraseFromParent();
    if (Frame->use_empty())
      Frame->eraseFromParent();
  }
  if (Only == &Old)
    Only = New;
  Old.eraseFromParent();
}

/// The marker invoke \p Block holds after its anchors, of \p ID, or none.
llvm::InvokeInst *markerBlock(llvm::BasicBlock &Block, llvm::Intrinsic::ID ID) {
  for (llvm::Instruction &I : Block) {
    auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(&I);
    if (Invoke) {
      const llvm::Function *Callee = Invoke->getCalledFunction();
      return Callee && Callee->getIntrinsicID() == ID ? Invoke : nullptr;
    }
    // Only the provenance anchors may stand before the marker.
    const auto *Call = llvm::dyn_cast<llvm::CallInst>(&I);
    if (!Call || Call->getIntrinsicID() != llvm::Intrinsic::sideeffect)
      return nullptr;
  }
  return nullptr;
}

/// Gives each try level of a block whose scope the native lowering selects
/// by the level the frame holds on entry (emitDynamicSEHScope) a copy of the
/// block. There a switch on one load of the level enters the block through
/// that level's begin marker, and a switch on the same load at its end
/// leaves through the level's end marker; a level no scope has, where there
/// is one, enters and leaves it directly. C puts no block in two tries. A
/// copy is entered only from its level's case, where the load holds that
/// level, so its exit switch goes where that case does. A block of any other
/// shape stays, and C prints no `__try` for its function.
void splitDynamicScopes(llvm::Function &Parent) {
  llvm::SmallVector<llvm::SwitchInst *, 4> Entries;
  for (llvm::BasicBlock &Block : Parent)
    if (auto *Switch = llvm::dyn_cast<llvm::SwitchInst>(Block.getTerminator());
        Switch && Switch->getNumCases() != 0)
      if (auto *Level = llvm::dyn_cast<llvm::LoadInst>(Switch->getCondition());
          Level && Level->isVolatile() && Level->getParent() == &Block)
        Entries.push_back(Switch);
  for (llvm::SwitchInst *Entry : Entries) {
    // Each case enters one body through its own begin marker.
    llvm::BasicBlock *Body = nullptr;
    std::map<int64_t, std::pair<llvm::BasicBlock *, llvm::InvokeInst *>> Levels;
    bool Shaped = true;
    for (const auto &Case : Entry->cases()) {
      llvm::BasicBlock *Enter = Case.getCaseSuccessor();
      llvm::InvokeInst *Begin =
          markerBlock(*Enter, llvm::Intrinsic::seh_scope_begin);
      Shaped &= Begin && Enter->getSinglePredecessor() == Entry->getParent() &&
                (!Body || Begin->getNormalDest() == Body);
      if (!Shaped)
        break;
      Body = Begin->getNormalDest();
      Levels[Case.getCaseValue()->getSExtValue()] = {Enter, Begin};
    }
    auto *Exit = Shaped && Body
                     ? llvm::dyn_cast<llvm::SwitchInst>(Body->getTerminator())
                     : nullptr;
    const bool Inactive = Shaped && Entry->getDefaultDest() == Body;
    if (!Exit || Exit->getCondition() != Entry->getCondition() ||
        Exit->getNumCases() != Levels.size() || Body == Entry->getParent() ||
        llvm::isa<llvm::PHINode>(Body->front()))
      continue;
    // The exit leaves each level through its own end marker.
    std::map<int64_t, llvm::BasicBlock *> Exits;
    for (const auto &Case : Exit->cases()) {
      llvm::BasicBlock *Leave = Case.getCaseSuccessor();
      const auto Found = Levels.find(Case.getCaseValue()->getSExtValue());
      llvm::InvokeInst *End =
          markerBlock(*Leave, llvm::Intrinsic::seh_scope_end);
      Shaped &= Found != Levels.end() && End &&
                End->getUnwindDest() == Found->second.second->getUnwindDest() &&
                Leave->getSinglePredecessor() == Body;
      if (!Shaped)
        break;
      Exits[Found->first] = Leave;
    }
    // The body is entered only by those markers, and nothing it defines is
    // read anywhere else.
    unsigned Entering = Inactive ? 1 : 0;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(Body))
      Shaped &= Pred == Entry->getParent() ||
                llvm::any_of(Levels, [&](const auto &Level) {
                  return Level.second.first == Pred;
                });
    for (const auto &Level : Levels)
      Entering +=
          llvm::is_contained(llvm::predecessors(Body), Level.second.first);
    Shaped &= Entering == llvm::pred_size(Body);
    for (const llvm::Instruction &I : *Body) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
      Shaped &= !Call || !isScopeMarker(*Call);
      for (const llvm::User *User : I.users())
        Shaped &= llvm::cast<llvm::Instruction>(User)->getParent() == Body;
    }
    if (!Shaped)
      continue;
    auto Copy = [&](llvm::BasicBlock *Destination, const llvm::Twine &Suffix) {
      llvm::ValueToValueMapTy Values;
      llvm::BasicBlock *Clone =
          llvm::CloneBasicBlock(Body, Values, Suffix, &Parent);
      for (llvm::Instruction &I : *Clone)
        llvm::RemapInstruction(&I, Values,
                               llvm::RF_IgnoreMissingLocals |
                                   llvm::RF_NoModuleLevelChanges);
      Clone->getTerminator()->eraseFromParent();
      llvm::UncondBrInst::Create(Destination, Clone);
      for (llvm::PHINode &Phi : Destination->phis())
        Phi.replaceIncomingBlockWith(Body, Clone);
      Clone->moveBefore(Destination);
      return Clone;
    };
    for (auto &[Level, Enter] : Levels)
      Enter.second->setNormalDest(
          Copy(Exits.at(Level), ".level" + llvm::Twine(Level)));
    if (Inactive)
      Entry->setDefaultDest(Copy(Exit->getDefaultDest(), ".unscoped"));
    Body->dropAllReferences();
    Body->eraseFromParent();
  }
}

/// The levels a scope whose pad is \p Dispatch runs in, outermost first:
/// each pad's handler declines or its cleanup ends into the enclosing level's
/// pad. Nothing when a pad is not a registration level's.
std::optional<std::vector<llvm::BasicBlock *>>
levelChain(llvm::BasicBlock *Dispatch) {
  std::vector<llvm::BasicBlock *> Chain;
  for (llvm::BasicBlock *Level = Dispatch; Level;) {
    if (llvm::is_contained(Chain, Level))
      return std::nullopt;
    Chain.push_back(Level);
    llvm::Instruction &Pad = *Level->getFirstNonPHIIt();
    if (auto *Switch = llvm::dyn_cast<llvm::CatchSwitchInst>(&Pad)) {
      Level = Switch->getUnwindDest();
      continue;
    }
    auto *Cleanup = llvm::dyn_cast<llvm::CleanupPadInst>(&Pad);
    if (!Cleanup)
      return std::nullopt;
    std::optional<llvm::BasicBlock *> Outer;
    for (llvm::User *User : Cleanup->users())
      if (auto *Return = llvm::dyn_cast<llvm::CleanupReturnInst>(User)) {
        if (Outer && *Outer != Return->getUnwindDest())
          return std::nullopt;
        Outer = Return->getUnwindDest();
      }
    if (!Outer)
      return std::nullopt;
    Level = *Outer;
  }
  std::reverse(Chain.begin(), Chain.end());
  return Chain;
}

/// Replaces the scope invoke \p Marker with the range markers C reads. The
/// native lowering enters each block at its level and leaves it to no level,
/// a level's pad standing for its enclosing levels too; a range marker opens
/// or closes one level. So a begin becomes the begins of \p Chain, the levels
/// of its pad from the outermost in, and an end their ends from the
/// innermost out.
void expandMarker(llvm::InvokeInst &Marker,
                  llvm::ArrayRef<llvm::BasicBlock *> Chain) {
  llvm::Module &Module = *Marker.getModule();
  const bool Begin = Marker.getCalledFunction()->getIntrinsicID() ==
                     llvm::Intrinsic::seh_scope_begin;
  llvm::Function *Range = llvm::Intrinsic::getOrInsertDeclaration(
      &Module,
      Begin ? llvm::Intrinsic::seh_try_begin : llvm::Intrinsic::seh_try_end);
  llvm::SmallVector<llvm::BasicBlock *, 4> Levels(Chain.begin(), Chain.end());
  if (!Begin)
    std::reverse(Levels.begin(), Levels.end());
  llvm::BasicBlock *Block = Marker.getParent();
  llvm::BasicBlock *Next = Marker.getNormalDest();
  llvm::BasicBlock *Last = Block;
  llvm::SmallVector<llvm::BasicBlock *, 4> Steps{Block};
  for (size_t I = 1; I < Levels.size(); ++I) {
    auto *Step = llvm::BasicBlock::Create(
        Module.getContext(), Block->getName() + ".level", Block->getParent());
    Step->moveAfter(Steps.back());
    Steps.push_back(Step);
  }
  for (size_t I = 0; I < Levels.size(); ++I) {
    llvm::BasicBlock *To = I + 1 < Levels.size() ? Steps[I + 1] : Next;
    llvm::InsertPosition At = I ? llvm::InsertPosition(Steps[I])
                                : llvm::InsertPosition(Marker.getIterator());
    llvm::InvokeInst::Create(Range, To, Levels[I], {}, "", At);
    Last = Steps[I];
  }
  Marker.eraseFromParent();
  if (Last != Block)
    for (llvm::PHINode &Phi : Next->phis())
      Phi.replaceIncomingBlockWith(Block, Last);
}

/// Rewrites \p Parent's frame, or says why C cannot state it; then nothing
/// changed, and \p Callbacks holds the functions that frame reaches. A
/// function no native lowering wrote holds nothing to rewrite.
std::optional<Refusal> projectFrame(llvm::Function &Parent,
                                    std::vector<llvm::Function *> &Callbacks,
                                    const llvm::Function *&Only) {
  std::optional<Refusal> Refused;
  llvm::IntrinsicInst *Escape = nullptr;
  llvm::SmallVector<llvm::CallBase *, 16> Markers;
  // Each callback, with whether the parent names it as a filter, in the
  // order the parent first names it.
  std::vector<std::pair<llvm::Function *, bool>> Order;
  std::map<llvm::Function *, bool> Kinds;
  bool BothKinds = false;
  auto Add = [&](llvm::Function *F, bool Filter) {
    auto [Found, Inserted] = Kinds.try_emplace(F, Filter);
    if (Inserted)
      Order.emplace_back(F, Filter);
    BothKinds |= Found->second != Filter;
  };
  for (llvm::Instruction &I : llvm::instructions(Parent)) {
    if (auto *Call = intrinsicCall(&I, llvm::Intrinsic::localescape)) {
      if (Escape && !Refused)
        Refused = Refusal("a registration frame escapes its storage twice");
      Escape = Call;
      continue;
    }
    if (auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(&I)) {
      // A source filter, or none for a constant one, needs no rewrite.
      if (Pad->arg_size() != 0)
        if (auto *Filter = llvm::dyn_cast<llvm::Function>(
                Pad->getArgOperand(0)->stripPointerCasts());
            Filter && !Filter->hasFnAttribute(LLVMSourceSEHFilter))
          Add(Filter, true);
      continue;
    }
    auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
    if (!Call)
      continue;
    if (isScopeMarker(*Call)) {
      Markers.push_back(Call);
      continue;
    }
    if (llvm::Function *Callee = Call->getCalledFunction();
        Callee && !Callee->isIntrinsic() &&
        llvm::any_of(Call->args(), [](const llvm::Use &Arg) {
          return intrinsicCall(Arg.get(), llvm::Intrinsic::localaddress);
        }))
      Add(Callee, false);
  }
  for (const auto &Named : Order)
    Callbacks.push_back(Named.first);
  // Every function that recovers this frame is one of its callbacks.
  for (llvm::User *User : Parent.users())
    if (auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(User);
        Call &&
        (Call->getIntrinsicID() == llvm::Intrinsic::localrecover ||
         Call->getIntrinsicID() == llvm::Intrinsic::eh_recoverfp) &&
        !Kinds.count(Call->getFunction())) {
      if (!llvm::is_contained(Callbacks, Call->getFunction()))
        Callbacks.push_back(Call->getFunction());
      if (!Refused)
        Refused = Refusal("a function recovers a registration frame its "
                          "parent neither calls nor names as a filter");
    }
  if (Refused)
    return Refused;
  if (!Escape && Markers.empty() && Order.empty())
    return std::nullopt;
  if (BothKinds)
    return Refusal("a registration callback is both a filter and a "
                   "termination handler");

  std::vector<Callback> Matched(Order.size());
  for (size_t I = 0; I < Order.size(); ++I) {
    if (auto Mismatch =
            matchCallback(*Order[I].first, Parent, Order[I].second, Matched[I]))
      return Mismatch;
    if (auto Mismatch = matchUses(Matched[I], Parent))
      return Mismatch;
    for (const auto &Recovered : Matched[I].Recovered)
      if (!Escape || Recovered.first >= Escape->arg_size() ||
          !llvm::isa<llvm::AllocaInst>(
              Escape->getArgOperand(Recovered.first)->stripPointerCasts()))
        return Refusal("a registration callback recovers storage its parent "
                       "does not escape");
  }

  // Each scope invoke unwinds to a level whose enclosing levels its pads
  // name.
  std::map<llvm::BasicBlock *, std::vector<llvm::BasicBlock *>> Chains;
  for (llvm::CallBase *Marker : Markers)
    if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Marker);
        Invoke && !Chains.count(Invoke->getUnwindDest())) {
      auto Chain = levelChain(Invoke->getUnwindDest());
      if (!Chain)
        return Refusal("a registration scope unwinds to no level's pad");
      Chains.emplace(Invoke->getUnwindDest(), std::move(*Chain));
    }

  // Everything is checked: nothing below can fail.
  for (Callback &C : Matched)
    rewriteCallback(C, Escape, Only);
  // The callbacks now take the storage they read: nothing recovers it.
  if (Escape)
    Escape->eraseFromParent();
  splitDynamicScopes(Parent);
  for (llvm::CallBase *Marker : Markers) {
    if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Marker))
      expandMarker(*Invoke, Chains.at(Invoke->getUnwindDest()));
    else
      Marker->eraseFromParent();
  }
  // A scope the lowering keeps with a no-op invoke guards nothing that runs.
  llvm::SmallVector<llvm::InvokeInst *, 2> Retained;
  for (llvm::BasicBlock &Block : Parent)
    if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Block.getTerminator());
        Invoke && Invoke->getIntrinsicID() == llvm::Intrinsic::donothing)
      Retained.push_back(Invoke);
  for (llvm::InvokeInst *Invoke : Retained) {
    Invoke->getUnwindDest()->removePredecessor(Invoke->getParent());
    llvm::UncondBrInst::Create(Invoke->getNormalDest(), Invoke->getIterator());
    Invoke->eraseFromParent();
  }
  return std::nullopt;
}

} // namespace

void projectX86RegistrationFrames(llvm::Module &Module,
                                  const llvm::Function *&Only) {
  std::vector<llvm::Function *> Parents;
  for (llvm::Function &F : Module)
    if (!F.isDeclaration() && F.hasPersonalityFn() &&
        llvm::classifyEHPersonality(F.getPersonalityFn()) ==
            llvm::EHPersonality::MSVC_X86SEH)
      Parents.push_back(&F);
  for (llvm::Function *Parent : Parents) {
    std::vector<llvm::Function *> Callbacks;
    if (auto Refused = projectFrame(*Parent, Callbacks, Only)) {
      Parent->addFnAttr(RegistrationFrameRefusal, *Refused);
      for (llvm::Function *Callback : Callbacks)
        Callback->addFnAttr(RegistrationFrameRefusal, *Refused);
    }
  }
}

} // namespace neverd::llvmc
