//===- MedLLVMSourceGo.cpp - Go defer, panic and recover for C --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Printed C states a Go function's defer, panic and recover flow with the
/// Go routines of NeverD's C support library (resources/c-support/
/// neverd_go.h), from the one table both C views read (GoSupportRoutines.h):
/// each call of a runtime entry the table names calls its routine instead; a
/// function that defers starts an activation on entry, whose own setjmp
/// returns again after a recovery and then enters the function's deferreturn
/// path, and ends it before each return; a function that calls recover()
/// claims the deferred call it is on entry, and a compiler wrapper hands the
/// claim on to the function it calls. A static closure's word is the
/// translated function (sourceGoFuncValue). Only the module printed C is
/// made from carries this.
///
/// The activation keeps the frame's address, so the frame stays memory
/// across every call a recovery may resume past: the deferreturn path reads
/// the function's results from it, as the runtime's does.
///
//===----------------------------------------------------------------------===//

#include "neverd/Common.h"
#include "neverd/backend/GoSupportRoutines.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/MedLLVMEmitterCore.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/MedGoSourceFlow.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <functional>
#include <map>

namespace neverd {

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// Whether \p Value is one the end of \p Entry has, or computes from such
/// values by arithmetic alone, as a frame address is: a copy of the
/// deferreturn path a recovery enters computes it again there.
bool availableAtEntryEnd(const llvm::Value *Value,
                         const llvm::BasicBlock &Entry, unsigned Depth = 0) {
  const auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value);
  if (!Instruction || Instruction->getParent() == &Entry)
    return true;
  if (Depth > 16 || !(llvm::isa<llvm::BinaryOperator>(Instruction) ||
                      llvm::isa<llvm::CastInst>(Instruction) ||
                      llvm::isa<llvm::GetElementPtrInst>(Instruction)))
    return false;
  return llvm::all_of(Instruction->operands(), [&](const llvm::Use &Operand) {
    return availableAtEntryEnd(Operand.get(), Entry, Depth + 1);
  });
}

/// The C name of the image's symbol for \p Callee: its name, or, where the
/// module names it by its address, as a stripped image's single function
/// names its callees (`sub_481EC0`), the image's symbol there; Mach-O's
/// symbols carry an underscore the runtime's names do not.
std::string calleeSymbol(const BinaryImage &Img, const llvm::Function &Callee) {
  const llvm::StringRef Name = Callee.getName();
  llvm::StringRef Digits = Name;
  uint64_t Address = 0;
  if (!isSynthesizedFuncName(Name) || !Digits.consume_front(kAutoFuncPrefix) ||
      Digits.getAsInteger(16, Address))
    return cNameOfSymbol(Name, Img.Format, Img.Arch).str();
  const Symbol *Named = Img.findSymbolAt(Address);
  return cNameOfSymbol(Named && !Named->Name.empty() ? Named->Name : Name,
                       Img.Format, Img.Arch)
      .str();
}

/// The module's routine \p Name, declared with \p Type.
llvm::Function *routine(llvm::Module &Module, llvm::StringRef Name,
                        llvm::FunctionType *Type) {
  return llvm::cast<llvm::Function>(
      Module.getOrInsertFunction(Name, Type).getCallee());
}

struct SavedDefer {
  llvm::GlobalVariable *Closure;
  llvm::Function *Target;
  llvm::SmallVector<uint64_t, GoSavedCall::MaxWords> Arguments;
};

/// A function value can precede the declaration for the normal call.
/// An address-only declaration is no evidence for an argument list.
/// Match a definition or a direct call by image address, never spelling.
llvm::Function *savedDeferTarget(const GoSavedCall &Saved,
                                 llvm::Function *Lifted,
                                 llvm::GlobalVariable &Closure,
                                 llvm::ArrayRef<llvm::CallInst *> Calls) {
  llvm::Function *Target = Lifted;
  for (const auto *Call : Calls) {
    auto *Callee = Call->getCalledFunction();
    if (!Callee || Callee == Target)
      continue;
    auto Address = rewrite_source::getOriginalVA(*Callee);
    if (!Address) {
      llvm::consumeError(Address.takeError());
      return nullptr;
    }
    if (*Address != Saved.Entry)
      continue;
    if (Target || Call->getFunctionType() != Callee->getFunctionType())
      return nullptr;
    Target = Callee;
  }
  // With a recorded empty frame even a panic-only path needs no arguments.
  if (!Target && Saved.Arguments.empty() && Closure.hasInitializer())
    Target = llvm::dyn_cast<llvm::Function>(Closure.getInitializer());
  if (!Target || Target->isVarArg() ||
      Target->arg_size() != Saved.Arguments.size() ||
      llvm::any_of(Target->args(), [](const llvm::Argument &Arg) {
        return !Arg.getType()->isIntegerTy(64) && !Arg.getType()->isPointerTy();
      }))
    return nullptr;
  return Target;
}

/// The support library passes two words to one fixed callback type. Give
/// the actual Go routine its own prototype and identity for recover().
llvm::Function *savedDeferAdapter(llvm::Module &Module,
                                  llvm::Function &Target) {
  auto &Context = Module.getContext();
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Type = llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                       {Word, Word}, false);
  auto *Thunk =
      llvm::Function::Create(Type, llvm::GlobalValue::InternalLinkage,
                             "neverd_go_invoke_" + Target.getName(), Module);
  Thunk->addFnAttr(LLVMSourceBody);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Thunk));
  llvm::SmallVector<llvm::Value *, GoSavedCall::MaxWords> Args;
  for (const auto &Param : Target.args()) {
    llvm::Value *WordValue = Thunk->getArg(Param.getArgNo());
    if (Param.getType()->isPointerTy())
      WordValue = B.CreateIntToPtr(WordValue, Param.getType());
    Args.push_back(WordValue);
  }
  B.CreateCall(&Target, Args)->setCallingConv(Target.getCallingConv());
  B.CreateRetVoid();
  return Thunk;
}

} // namespace

llvm::Constant *MedLLVMEmitter::sourceGoFuncValue(va_t Address) {
  if (!AnalysisRecoveryForSource ||
      (TargetArch != Arch::X64 && TargetArch != Arch::AArch64) || !Img || !Mod)
    return nullptr;
  if (const auto Known = SourceGoFuncValues.find(Address);
      Known != SourceGoFuncValues.end())
    return Known->second;
  llvm::Constant *&FuncValue = SourceGoFuncValues[Address];
  // A static closure's word holds its function's entry, which a C program
  // holds no copy of: a C word holding the translated function is the
  // closure it calls.
  const std::optional<va_t> Function = goStaticClosureFunction(*Img, Address);
  if (!Function)
    return nullptr;
  llvm::Constant *Code = resolveImageFunctionEntry(*Function);
  if (!Code)
    return nullptr;
  auto *Global =
      new llvm::GlobalVariable(*Mod, Code->getType(), /*isConstant=*/true,
                               llvm::GlobalValue::PrivateLinkage, Code,
                               "neverd_go_funcval_" + llvm::utohexstr(Address));
  Global->setAlignment(llvm::Align(8));
  FuncValue = Global;
  return FuncValue;
}

bool MedLLVMEmitter::emitSourceGo(
    const MedFunc &Func, llvm::Function &LLVMFunc,
    const std::map<int, llvm::BasicBlock *> &BlockMap) {
  if (!AnalysisRecoveryForSource || !Img || !Mod)
    return false;
  // What the function's MedIR and record say, as HighC reads them too: on a
  // target or ABI the support library does not state the runtime for, a
  // refusal.
  const std::optional<GoSourceFlow> Flow = goSourceFlow(Func, *Img);
  if (!Flow)
    return false;
  if (!Flow->Refusal.empty()) {
    LLVMFunc.addFnAttr(GoSourceRefusalAttribute, Flow->Refusal);
    return false;
  }
  if (TargetArch != Arch::X64 && TargetArch != Arch::AArch64)
    return false;
  auto Refuse = [&](const std::string &Why) {
    LLVMFunc.addFnAttr(GoSourceRefusalAttribute,
                       "Go defer, panic and recover have no C form: " + Why);
    return false;
  };

  // The calls of the runtime's entries, in the function's order, and of the
  // functions it calls otherwise.
  std::vector<std::pair<llvm::CallInst *, GoSupportCall>> Runtime;
  std::vector<llvm::CallInst *> Others;
  for (llvm::Instruction &Instruction : llvm::instructions(LLVMFunc)) {
    auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction);
    if (!Call || Call->isInlineAsm() || llvm::isa<llvm::IntrinsicInst>(Call))
      continue;
    const llvm::Function *Callee = Call->getCalledFunction();
    // The support library's routines and the emitter's helpers, as the read
    // of a closure's context, are no function of the program a wrapper
    // calls.
    if (Callee && (llvm_source_unknown::isFunction(*Callee) ||
                   Callee->getName().starts_with("neverd_") ||
                   Callee->getName().starts_with("__neverd_")))
      continue;
    if (Callee)
      if (const auto Kind = goSupportCallFor(calleeSymbol(*Img, *Callee))) {
        Runtime.emplace_back(Call, *Kind);
        continue;
      }
    Others.push_back(Call);
  }
  // Everything the C cannot say is found before anything changes. The IR
  // calls each entry no more often than the MedIR, whose calls the flow
  // read: the emitter prints no block that no path reaches, as a throw
  // behind a test its constants decide.
  std::map<GoSupportCall, size_t> Listed;
  for (const auto &[Address, Kind] : Flow->Calls)
    ++Listed[Kind];
  for (const auto &[Call, Kind] : Runtime) {
    size_t &Left = Listed[Kind];
    if (!Left)
      return Refuse("its IR calls the runtime's entries otherwise than its "
                    "MedIR");
    --Left;
  }
  const bool Stack = Img->ExceptionMetadata.GoModule->StackArguments;
  std::map<va_t, llvm::CallInst *> Registrations;
  for (const auto &[Call, Kind] : Runtime) {
    unsigned Trailing = 0;
    if (Stack && (Kind == GoSupportCall::DeferProc ||
                  Kind == GoSupportCall::DeferProcStack)) {
      const auto Site = CallSiteAddrs.find(Call);
      if (Site == CallSiteAddrs.end() ||
          !Flow->RegisteredCalls.count(Site->second) ||
          Flow->Calls.at(Site->second) != Kind ||
          !Registrations.emplace(Site->second, Call).second ||
          (!Call->getType()->isIntegerTy(64) && !Call->getType()->isVoidTy()))
        return Refuse("a registered defer has no matching IR call site");
      Trailing = Flow->RegisteredCalls.at(Site->second).Saved.Arguments.size();
    }
    const std::string Symbol = calleeSymbol(*Img, *Call->getCalledFunction());
    if (!goSupportCallPasses(Kind, Call->arg_size(), Stack, Trailing))
      return Refuse(Symbol + " takes " + std::to_string(Call->arg_size()) +
                    " arguments in its IR");
  }
  if (Registrations.size() != Flow->RegisteredCalls.size())
    return Refuse("a deferred call's registration has no IR call site");
  const bool Defers = Flow->Defers;
  const bool Wrapper = Flow->Wrapper;
  const bool Recovers = Flow->Recovers;

  llvm::BasicBlock &Entry = LLVMFunc.getEntryBlock();
  llvm::BasicBlock *Root = nullptr;
  // Whether the deferreturn path ends the normal path too, as with
  // registered deferred calls: a recovery then enters a copy of it, which
  // stores each slot the path reads again from the entry stack pointer.
  bool Shared = false;
  std::vector<std::pair<llvm::AllocaInst *, int64_t>> RecoverySeeds;
  int64_t BitsAt = -1, SlotsAt = -1;
  std::vector<uint64_t> SlotList;
  std::vector<SavedDefer> Bindings;
  struct RegisteredDefer {
    SavedDefer Binding;
    uint64_t Size;
    uint64_t Slot;
  };
  std::map<llvm::CallInst *, RegisteredDefer> Registered;
  if (Defers) {
    const va_t Resume = Flow->DeferReturn;
    // A recovery enters the path by an exceptional edge from each block that
    // may panic, which no IR edge stands for.
    if (const auto BB = BlockMap.find(Flow->DeferReturnBlock);
        BB != BlockMap.end())
      Root = BB->second;
    if (!Root || Root == &Entry || !Root->phis().empty())
      return Refuse("its deferreturn path at " + hex(Resume) +
                    " begins no block of its IR without a join");
    Shared = !llvm::pred_empty(Root);
    if (Shared && !Flow->Shared)
      return Refuse("its deferreturn path at " + hex(Resume) +
                    " is entered otherwise in its IR than in its MedIR");
    // The path a recovery enters reads of the body's values only what the
    // runtime resumes it with (GoSourceFlow::Seeds). Each is stored again
    // from the entry stack pointer where the recovery enters, as the
    // registers are memory here.
    if (!Flow->Seeds.empty() && !FrameBaseInt)
      return Refuse("its entry stack pointer has no value in its IR");
    for (const auto &[Var, Offset] : Flow->Seeds) {
      const auto Slot = VarAllocs.find({Var.Id, Var.SSAVer});
      // An unspilled entry SP is FrameBaseInt itself (getVar). An
      // explicit SP slot needs its value again on the recovery edge,
      // even at offset zero, before the return reads a stack result.
      if (Slot == VarAllocs.end() && Var.Kind == MedVar::Reg &&
          Var.SSAVer == 0 &&
          Var.RegOff == getTargetRegInfo(TargetArch).StackPointer && !Offset)
        continue;
      if (Slot == VarAllocs.end())
        return Refuse("its deferreturn path at " + hex(Resume) + " reads " +
                      Var.display() + ", which its IR holds nowhere");
      RecoverySeeds.emplace_back(Slot->second, Offset);
    }
    // A copy of a path the normal path ends in too computes again what it
    // reads of the body's values.
    if (Shared) {
      if (!llvm::isa<llvm::ReturnInst>(Root->getTerminator()))
        return Refuse("its deferreturn path at " + hex(Resume) +
                      " ends in no return");
      for (const llvm::Instruction &Instruction : *Root)
        for (const llvm::Use &Operand : Instruction.operands())
          if (const auto *Defined =
                  llvm::dyn_cast<llvm::Instruction>(Operand.get());
              Defined && Defined->getParent() != Root &&
              !availableAtEntryEnd(Defined, Entry))
            return Refuse("its deferreturn path at " + hex(Resume) +
                          " reads a value only its body computes");
    }
    if (!llvm::isa<llvm::UncondBrInst>(Entry.getTerminator()))
      return Refuse("its entry block ends in no jump");
    if (!FrameAlloca || FrameAlloca->getParent() != &Entry ||
        !FrameAlloca->isStaticAlloca())
      return Refuse("its frame has no place in the C frame");
    const uint64_t FrameBytes =
        FrameAlloca->getAllocationSize(Mod->getDataLayout())
            .value_or(llvm::TypeSize::getFixed(0))
            .getFixedValue();
    if (Flow->OpenBits && Flow->OpenSlots) {
      // The frame's alloca holds the entry stack pointer at
      // FrameEntrySPOffset.
      BitsAt = static_cast<int64_t>(FrameEntrySPOffset) + *Flow->OpenBits;
      SlotsAt = static_cast<int64_t>(FrameEntrySPOffset) + *Flow->OpenSlots;
      if (BitsAt < 0 || SlotsAt < 0 ||
          static_cast<uint64_t>(BitsAt) >= FrameBytes ||
          static_cast<uint64_t>(SlotsAt) + 8 > FrameBytes)
        return Refuse("its open-coded deferred calls lie outside its frame");
    }
    // Slots apart, each bit's own.
    if (Flow->OpenBits && !Flow->OpenSlotList.empty()) {
      BitsAt = static_cast<int64_t>(FrameEntrySPOffset) + *Flow->OpenBits;
      if (BitsAt < 0 || static_cast<uint64_t>(BitsAt) >= FrameBytes)
        return Refuse("its open-coded deferred calls lie outside its frame");
      for (const int64_t Slot : Flow->OpenSlotList) {
        const int64_t At = static_cast<int64_t>(FrameEntrySPOffset) + Slot;
        if (At < 0 || static_cast<uint64_t>(At) + 8 > FrameBytes)
          return Refuse("its open-coded deferred calls lie outside its frame");
        SlotList.push_back(static_cast<uint64_t>(At));
      }
    }
    if (!Flow->SavedCalls.empty() && Flow->SavedCalls.size() != SlotList.size())
      return Refuse("its saved calls have no matching list of closure slots");
    const auto Bind = [&](const GoSavedCall &Saved,
                          SavedDefer &Binding) -> const char * {
      const auto Known = SourceGoFuncValues.find(Saved.Closure);
      auto *Closure =
          Known == SourceGoFuncValues.end()
              ? nullptr
              : llvm::dyn_cast_or_null<llvm::GlobalVariable>(Known->second);
      if (!Closure)
        return "a deferred function value has no IR binding";
      auto *Target = savedDeferTarget(
          Saved, resolveLiftedFunctionEntry(Saved.Entry), *Closure, Others);
      if (!Target)
        return "a deferred function has no matching IR signature";
      Binding.Closure = Closure;
      Binding.Target = Target;
      for (const int64_t Word : Saved.Arguments) {
        const int64_t At = static_cast<int64_t>(FrameEntrySPOffset) + Word;
        if (At < 0 || static_cast<uint64_t>(At) + sizeof(uint64_t) > FrameBytes)
          return "a deferred argument lies outside its frame";
        Binding.Arguments.push_back(static_cast<uint64_t>(At));
      }
      return nullptr;
    };
    for (const auto &Saved : Flow->SavedCalls)
      if (const char *Problem = Bind(Saved, Bindings.emplace_back()))
        return Refuse(Problem);
    for (const auto &[Address, Call] : Registrations) {
      const auto &Record = Flow->RegisteredCalls.at(Address);
      const auto Base = static_cast<int64_t>(FrameEntrySPOffset);
      const auto Size = Base + Record.SizeSlot;
      const auto Slot = Base + Record.ClosureSlot;
      if (Size < 0 ||
          static_cast<uint64_t>(Size) + sizeof(int32_t) > FrameBytes ||
          Slot < 0 ||
          static_cast<uint64_t>(Slot) + sizeof(uint64_t) > FrameBytes)
        return Refuse("a registered defer lies outside its IR frame");
      auto &R = Registered[Call];
      R.Size = static_cast<uint64_t>(Size);
      R.Slot = static_cast<uint64_t>(Slot);
      if (const char *Problem = Bind(Record.Saved, R.Binding))
        return Refuse(Problem);
    }
  }

  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  auto *I32 = llvm::Type::getInt32Ty(*Ctx);
  auto *I64 = llvm::Type::getInt64Ty(*Ctx);
  auto *Void = llvm::Type::getVoidTy(*Ctx);
  const auto Slot = [&](llvm::IRBuilder<> &B, const SavedDefer &Binding,
                        unsigned I) -> llvm::Value * {
    if (I >= Binding.Arguments.size())
      return llvm::ConstantPointerNull::get(Ptr);
    return B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                        Binding.Arguments[I]);
  };
  std::map<llvm::Function *, llvm::Function *> Adapters;
  const auto Adapter = [&](const SavedDefer &Binding) {
    Binding.Closure->setInitializer(Binding.Target);
    auto &Thunk = Adapters[Binding.Target];
    if (!Thunk)
      Thunk = savedDeferAdapter(*Mod, *Binding.Target);
    return Thunk;
  };
  auto ToPtr = [&](llvm::IRBuilder<> &B, llvm::Value *V) -> llvm::Value * {
    if (V->getType()->isPointerTy())
      return V;
    return B.CreateIntToPtr(B.CreateZExtOrTrunc(V, I64), Ptr);
  };
  // \p Old's uses take \p New. Where the routine returns nothing, as
  // neverd_go_deferreturn, the register the call's IR result stands for holds
  // what the runtime's entry left in it, which nothing reads: a function
  // with results loads them from its frame after deferreturn, and the
  // callers of one without read none. Any value is faithful, so 0 stands for
  // it, as for the registers a landing pad's entry leaves (MedSSA).
  auto Replace = [&](llvm::CallInst *Old, llvm::Value *New) {
    if (!Old->getType()->isVoidTy()) {
      llvm::IRBuilder<> B(Old);
      llvm::Type *Want = Old->getType();
      llvm::Value *Value = nullptr;
      if (New && New->getType() == Want)
        Value = New;
      else if (New && New->getType()->isPointerTy() && Want->isIntegerTy())
        Value = B.CreatePtrToInt(New, Want);
      else
        Value = llvm::Constant::getNullValue(Want);
      Old->replaceAllUsesWith(Value);
    }
    Old->eraseFromParent();
  };

  // A function that recovers claims the deferred call it is, on entry.
  llvm::IRBuilder<> EB(&Entry, Entry.getFirstNonPHIOrDbgOrAlloca());
  llvm::Value *Eligible = nullptr;
  if (Recovers)
    Eligible =
        EB.CreateCall(routine(*Mod, "neverd_go_claim",
                              llvm::FunctionType::get(I32, {Ptr}, false)),
                      {&LLVMFunc}, "go.eligible");

  // A function that defers starts its activation as it is entered, with
  // its own setjmp: a recovery returns there again, into the deferreturn
  // path.
  llvm::Value *Frame = nullptr;
  llvm::BasicBlock *Recovery = nullptr;
  if (Defers) {
    llvm::Instruction *Branch = Entry.getTerminator();
    llvm::BasicBlock *Body = Branch->getSuccessor(0);
    llvm::IRBuilder<> B(Branch);
    llvm::Value *Bits = llvm::ConstantPointerNull::get(Ptr);
    llvm::Value *Slots = llvm::ConstantPointerNull::get(Ptr);
    if (BitsAt >= 0)
      Bits = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                          static_cast<uint64_t>(BitsAt),
                                          "go.defer.bits");
    if (SlotsAt >= 0)
      Slots = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                           static_cast<uint64_t>(SlotsAt),
                                           "go.defer.slots");
    // Slots apart: an array of each bit's slot, which lives as long as the
    // frame.
    if (!SlotList.empty()) {
      auto *Array = llvm::ArrayType::get(Ptr, SlotList.size());
      llvm::AllocaInst *List =
          EB.CreateAlloca(Array, nullptr, "go.defer.slot.list");
      for (size_t K = 0; K < SlotList.size(); ++K)
        B.CreateStore(B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                                   SlotList[K]),
                      B.CreateConstInBoundsGEP2_32(Array, List, 0, K));
      Slots = List;
    }
    Frame = B.CreateCall(
        routine(*Mod,
                SlotList.empty() ? "neverd_go_enter" : "neverd_go_enter_slots",
                llvm::FunctionType::get(Ptr, {Ptr, Ptr, Ptr}, false)),
        {FrameAlloca, Bits, Slots}, "go.frame");
    for (auto [Bit, Binding] : llvm::enumerate(Bindings)) {
      B.CreateCall(routine(*Mod, "neverd_go_bind_defer",
                           llvm::FunctionType::get(
                               Void, {Ptr, I32, Ptr, Ptr, Ptr, Ptr}, false)),
                   {Frame, B.getInt32(Bit), Binding.Closure, Adapter(Binding),
                    Slot(B, Binding, 0), Slot(B, Binding, 1)});
    }
    llvm::Value *Buffer =
        B.CreateCall(routine(*Mod, "neverd_go_resume",
                             llvm::FunctionType::get(Ptr, {Ptr}, false)),
                     {Frame}, "go.resume");
    // _setjmp keeps no signal mask, which the support library's _longjmp
    // restores none of; Windows's setjmp passes the frame its longjmp
    // unwinds to, as MinGW's two-argument _setjmp takes it.
    llvm::Function *SetJmp = routine(
        *Mod, Img->abiFormat() == BinaryFormat::COFF ? "setjmp" : "_setjmp",
        llvm::FunctionType::get(I32, {Ptr}, false));
    SetJmp->addFnAttr(llvm::Attribute::ReturnsTwice);
    llvm::CallInst *Saved = B.CreateCall(SetJmp, {Buffer}, "go.setjmp");
    Saved->addFnAttr(llvm::Attribute::ReturnsTwice);
    llvm::Value *Resumed =
        B.CreateICmpNE(Saved, llvm::ConstantInt::get(I32, 0), "go.resumed");
    if (Shared)
      Recovery = llvm::BasicBlock::Create(*Ctx, "go.recovery", &LLVMFunc);
    B.CreateCondBr(Resumed, Shared ? Recovery : Root, Body);
    Branch->eraseFromParent();
  }

  for (const auto &[Call, Kind] : Runtime) {
    if (goKeepsRuntimeCall(Kind, Stack))
      continue;
    llvm::IRBuilder<> B(Call);
    if (auto It = Registered.find(Call); It != Registered.end()) {
      const auto &[Binding, Size, ClosureSlot] = It->second;
      auto *Type = llvm::FunctionType::get(
          I64, {Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, Ptr}, false);
      Replace(Call,
              B.CreateCall(routine(*Mod, "neverd_go_deferproc_words", Type),
                           {Frame,
                            B.CreateConstInBoundsGEP1_64(B.getInt8Ty(),
                                                         FrameAlloca, Size),
                            B.CreateConstInBoundsGEP1_64(
                                B.getInt8Ty(), FrameAlloca, ClosureSlot),
                            Binding.Closure, Adapter(Binding),
                            Slot(B, Binding, 0), Slot(B, Binding, 1)}));
      continue;
    }
    const std::string Name = goSupportRoutine(Kind, Img);
    llvm::CallInst *New = nullptr;
    switch (Kind) {
    case GoSupportCall::DeferConvert:
      llvm_unreachable("record conversion is never a support call");
    case GoSupportCall::Panic:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr, Ptr}, false)),
          {ToPtr(B, Call->getArgOperand(0)), ToPtr(B, Call->getArgOperand(1))});
      break;
    case GoSupportCall::Recover: {
      llvm::Function *Recover =
          routine(*Mod, Name, llvm::FunctionType::get(Ptr, {I32, Ptr}, false));
      // recover()'s value is an interface, two words Go returns in two
      // registers; where the IR keeps the call's whole result, as
      // unoptimized code does, the data word comes from the routine's
      // out-parameter.
      llvm::Type *Want = Call->getType();
      auto *Pair = llvm::dyn_cast<llvm::StructType>(Want);
      const bool Words = (Pair && Pair->getNumElements() == 2 &&
                          Pair->getElementType(0)->isIntegerTy(64) &&
                          Pair->getElementType(1)->isIntegerTy(64)) ||
                         Want->isIntegerTy(128);
      if (!Words) {
        New = B.CreateCall(Recover,
                           {Eligible, llvm::ConstantPointerNull::get(Ptr)},
                           "go.recovered");
        break;
      }
      llvm::AllocaInst *Data = EB.CreateAlloca(Ptr, nullptr, "go.recover.data");
      New = B.CreateCall(Recover, {Eligible, Data}, "go.recovered");
      llvm::Value *Type = B.CreatePtrToInt(New, I64);
      llvm::Value *Word = B.CreatePtrToInt(B.CreateLoad(Ptr, Data), I64);
      llvm::Value *Value = nullptr;
      if (Pair) {
        Value = B.CreateInsertValue(llvm::PoisonValue::get(Pair), Type, 0);
        Value = B.CreateInsertValue(Value, Word, 1);
      } else {
        auto *I128 = llvm::Type::getInt128Ty(*Ctx);
        Value = B.CreateOr(B.CreateZExt(Type, I128),
                           B.CreateShl(B.CreateZExt(Word, I128), 64));
      }
      Call->replaceAllUsesWith(Value);
      Call->eraseFromParent();
      continue;
    }
    case GoSupportCall::DeferProc:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr, Ptr}, false)),
          {Frame, ToPtr(B, Call->getArgOperand(0))});
      break;
    case GoSupportCall::DeferProcStack: {
      llvm::Value *Record = ToPtr(B, Call->getArgOperand(0));
      llvm::Value *Function =
          B.CreateLoad(Ptr,
                       B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), Record,
                                                    GoDeferFunctionOffset),
                       "go.defer.fn");
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr, Ptr}, false)),
          {Frame, Function});
      break;
    }
    case GoSupportCall::DeferReturn:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr}, false)),
          {Frame});
      break;
    case GoSupportCall::Goexit:
    case GoSupportCall::WriteBarrier:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {}, false)), {});
      break;
    case GoSupportCall::Throw:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr, I64}, false)),
          {ToPtr(B, Call->getArgOperand(0)),
           B.CreateZExtOrTrunc(Call->getArgOperand(1), I64)});
      break;
    case GoSupportCall::NewObject:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Ptr, {Ptr}, false)),
          {ToPtr(B, Call->getArgOperand(0))}, "go.object");
      break;
    case GoSupportCall::Malloc:
      New = B.CreateCall(
          routine(*Mod, Name,
                  llvm::FunctionType::get(Ptr, {I64, Ptr, I32}, false)),
          {B.CreateZExtOrTrunc(Call->getArgOperand(0), I64),
           ToPtr(B, Call->getArgOperand(1)),
           B.CreateZExtOrTrunc(Call->getArgOperand(2), I32)},
          "go.object");
      break;
    }
    if (goSupportCallEnds(Kind)) {
      New->setDoesNotReturn();
      New->getCalledFunction()->setDoesNotReturn();
    }
    Replace(Call, New);
  }

  // A recovery stores again what the path reads of the body's values, where
  // it enters: the path itself, or a copy of one the normal path ends in
  // too, which computes again the frame's addresses (availableAtEntryEnd).
  if (Defers && !RecoverySeeds.empty()) {
    llvm::IRBuilder<> RB(Recovery ? Recovery : Root,
                         Recovery ? Recovery->end() : Root->getFirstNonPHIIt());
    for (const auto &[Slot, Offset] : RecoverySeeds) {
      llvm::Value *Value = RB.CreateAdd(
          FrameBaseInt,
          llvm::ConstantInt::get(FrameBaseInt->getType(), Offset, true),
          "go.resumed.sp");
      if (Value->getType() != Slot->getAllocatedType())
        Value = RB.CreateZExtOrTrunc(Value, Slot->getAllocatedType());
      RB.CreateStore(Value, Slot);
    }
  }
  if (Recovery) {
    llvm::DenseMap<llvm::Value *, llvm::Value *> Copies;
    std::function<llvm::Value *(llvm::Value *)> Again =
        [&](llvm::Value *Value) -> llvm::Value * {
      auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value);
      if (!Instruction || Instruction->getParent() == &Entry)
        return Value;
      if (const auto Copy = Copies.find(Instruction); Copy != Copies.end())
        return Copy->second;
      llvm::Instruction *Copy = Instruction->clone();
      for (llvm::Use &Operand : Copy->operands())
        Operand.set(Again(Operand.get()));
      Copy->insertInto(Recovery, Recovery->end());
      Copies[Instruction] = Copy;
      return Copy;
    };
    for (llvm::Instruction &Instruction : *Root)
      Again(&Instruction);
  }

  // A wrapper of a deferred call hands its claim to the function it calls.
  if (Wrapper)
    for (llvm::CallInst *Call : Others) {
      llvm::IRBuilder<> B(Call);
      B.CreateCall(routine(*Mod, "neverd_go_wrap",
                           llvm::FunctionType::get(Void, {Ptr, Ptr}, false)),
                   {&LLVMFunc, ToPtr(B, Call->getCalledOperand())});
    }

  // The activation ends before each return.
  if (Frame) {
    llvm::Function *Leave = routine(
        *Mod, "neverd_go_leave", llvm::FunctionType::get(Void, {Ptr}, false));
    for (llvm::BasicBlock &BB : LLVMFunc)
      if (auto *Return = llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator()))
        llvm::IRBuilder<>(Return).CreateCall(Leave, {Frame});
  }
  return true;
}

} // namespace neverd
