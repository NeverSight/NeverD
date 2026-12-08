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
#include "neverd/backend/llvm/MedLLVMEmitterCore.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <tuple>

namespace neverd {

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// How many arguments the call of each runtime entry passes under Go's
/// internal ABI: an interface value, a string and an allocation's size, type
/// and zeroing are two, two and three registers.
std::optional<unsigned> goSupportCallArity(GoSupportCall Call) {
  switch (Call) {
  case GoSupportCall::Panic:
  case GoSupportCall::Throw:
    return 2;
  case GoSupportCall::DeferProc:
  case GoSupportCall::DeferProcStack:
  case GoSupportCall::NewObject:
    return 1;
  case GoSupportCall::Recover:
  case GoSupportCall::DeferReturn:
  case GoSupportCall::Goexit:
    return 0;
  case GoSupportCall::Malloc:
    return 3;
  case GoSupportCall::WriteBarrier:
    // A buffer barrier passes the bytes it wants in the register it returns
    // them in, which the call's IR may or may not list.
    return std::nullopt;
  }
  return std::nullopt;
}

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

/// The image's symbol for \p Callee: its name, or, where the module names it
/// by its address, as a stripped image's single function names its callees
/// (`sub_481EC0`), the image's symbol there.
std::string calleeSymbol(const BinaryImage &Img, const llvm::Function &Callee) {
  const llvm::StringRef Name = Callee.getName();
  llvm::StringRef Digits = Name;
  uint64_t Address = 0;
  if (!isSynthesizedFuncName(Name) || !Digits.consume_front(kAutoFuncPrefix) ||
      Digits.getAsInteger(16, Address))
    return Name.str();
  const Symbol *Named = Img.findSymbolAt(Address);
  return Named && !Named->Name.empty() ? Named->Name : Name.str();
}

/// The module's routine \p Name, declared with \p Type.
llvm::Function *routine(llvm::Module &Module, llvm::StringRef Name,
                        llvm::FunctionType *Type) {
  return llvm::cast<llvm::Function>(
      Module.getOrInsertFunction(Name, Type).getCallee());
}

} // namespace

llvm::Constant *MedLLVMEmitter::sourceGoFuncValue(va_t Address) {
  if (!AnalysisRecoveryForSource || TargetArch != Arch::X64 || !Img || !Mod)
    return nullptr;
  const auto &Module = Img->ExceptionMetadata.GoModule;
  if (!Module || !Module->RegisterArguments)
    return nullptr;
  if (const auto Known = SourceGoFuncValues.find(Address);
      Known != SourceGoFuncValues.end())
    return Known->second;
  llvm::Constant *&FuncValue = SourceGoFuncValues[Address];
  // A static closure (`main.f.func1·f`) is a read-only word holding its
  // function's entry, which a C program holds no copy of: a C word holding
  // the translated function is the closure it calls.
  const auto *Segment = Img->getSegmentFor(Address);
  if (!Segment || Segment->isWritable() || Img->isCodeAddress(Address))
    return nullptr;
  if (const Symbol *Named = Img->findSymbolAt(Address);
      Named && !Named->Name.empty() &&
      !llvm::StringRef(Named->Name)
           .ends_with("\xC2\xB7"
                      "f"))
    return nullptr;
  const std::optional<uint64_t> Word =
      readImmutableBranchScalar(*Img, Address, 8);
  if (!Word || !isGoCode(*Img, *Word) ||
      !Img->hasAuthenticatedFunctionEntryAt(*Word))
    return nullptr;
  llvm::Constant *Code = resolveImageFunctionEntry(*Word);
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
  if (!AnalysisRecoveryForSource || TargetArch != Arch::X64 || !Img || !Mod)
    return false;
  const auto &Module = Img->ExceptionMetadata.GoModule;
  if (!Module || !Module->RegisterArguments ||
      !usesGoRegisterArguments(*Img, Func.Entry))
    return false;
  const GoFunctionEH *Go = Func.ExceptionMetadata && Func.ExceptionMetadata->Go
                               ? &*Func.ExceptionMetadata->Go
                               : nullptr;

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
  const bool Defers = Go && Go->DeferReturnOffset;
  // A wrapper the toolchain generated (GoModuleInfo::WrapperEntries).
  const bool Wrapper = std::binary_search(
      Module->WrapperEntries.begin(), Module->WrapperEntries.end(), Func.Entry);
  const bool Recovers = llvm::any_of(Runtime, [](const auto &Call) {
    return Call.second == GoSupportCall::Recover;
  });
  if (Runtime.empty() && !Defers && !(Wrapper && !Others.empty()))
    return false;

  auto Refuse = [&](const std::string &Why) {
    LLVMFunc.addFnAttr(GoSourceRefusalAttribute,
                       "Go defer, panic and recover have no C form: " + Why);
    return false;
  };

  // Everything the C cannot say is found before anything changes.
  for (const llvm::CallInst *Call : Others)
    if (const llvm::Function *Callee = Call->getCalledFunction())
      if (const std::string Symbol = calleeSymbol(*Img, *Callee);
          llvm::StringRef(Symbol).starts_with("runtime.defer"))
        return Refuse("it calls " + Symbol +
                      ", which the support library has no routine for");
  for (const auto &[Call, Kind] : Runtime) {
    const std::string Symbol = calleeSymbol(*Img, *Call->getCalledFunction());
    if (goSupportCallTakesFrame(Kind) && !Defers)
      return Refuse("it calls " + Symbol +
                    " but its record names no deferreturn call");
    if (const auto Arity = goSupportCallArity(Kind);
        Arity && Call->arg_size() != *Arity)
      return Refuse(Symbol + " takes " + std::to_string(Call->arg_size()) +
                    " arguments in its IR");
  }
  // C returns recover()'s type word, the register a call's result holds
  // here: a read of the data word after the call reads none.
  if (Recovers && recoverDataWordRead(Func))
    return Refuse("it reads the data word of recover()'s value");

  llvm::BasicBlock &Entry = LLVMFunc.getEntryBlock();
  llvm::BasicBlock *Root = nullptr;
  // Whether the deferreturn path ends the normal path too, as with
  // registered deferred calls: a recovery then enters a copy of it, which
  // stores each slot the path reads again from the entry stack pointer.
  bool Shared = false;
  std::vector<std::pair<llvm::AllocaInst *, int64_t>> RecoverySeeds;
  int64_t BitsAt = -1, SlotsAt = -1;
  if (Defers) {
    const va_t Resume =
        Func.ExceptionMetadata->CodeRange.Begin + *Go->DeferReturnOffset;
    // A recovery enters the path by an exceptional edge from each block that
    // may panic, which no IR edge stands for.
    for (const MedBlock &Block : Func.Blocks)
      if (Block.StartAddr == Resume &&
          llvm::all_of(Block.ExceptionalPreds, [](const ExceptionalEdge &E) {
            return E.Kind == ExceptionalEdgeKind::GoDeferReturn;
          }))
        if (const auto BB = BlockMap.find(Block.Id); BB != BlockMap.end())
          Root = BB->second;
    if (!Root || Root == &Entry || !Root->phis().empty())
      return Refuse("its deferreturn path at " + hex(Resume) +
                    " begins no block of its IR without a join");
    Shared = !llvm::pred_empty(Root);
    // The copy a recovery enters returns, and reads of the body's values only
    // what the runtime resumes it with: the frame's stack pointer and the
    // addresses in the frame computed from it (runtime.recovery). Each such
    // value is stored again from the entry stack pointer where the copy
    // begins (RecoverySeeds), as the registers are memory here.
    if (Shared) {
      if (!llvm::isa<llvm::ReturnInst>(Root->getTerminator()))
        return Refuse("its deferreturn path at " + hex(Resume) +
                      " ends in no return");
      if (!FrameBaseInt)
        return Refuse("its entry stack pointer has no value in its IR");
      const MedBlock *Path = nullptr;
      for (const MedBlock &Block : Func.Blocks)
        if (const auto BB = BlockMap.find(Block.Id);
            BB != BlockMap.end() && BB->second == Root)
          Path = &Block;
      if (!Path)
        return Refuse("its deferreturn path at " + hex(Resume) +
                      " is no block of its MedIR");
      const auto Seeds = stackPointerSeeds(Func, *Path);
      if (!Seeds)
        return Refuse("its deferreturn path at " + hex(Resume) +
                      " reads a value only its body computes");
      for (const auto &[Var, Offset] : *Seeds) {
        const auto Slot = VarAllocs.find({Var.Id, Var.SSAVer});
        if (Slot == VarAllocs.end())
          return Refuse("its deferreturn path at " + hex(Resume) + " reads " +
                        Var.display() + ", which its IR holds nowhere");
        RecoverySeeds.emplace_back(Slot->second, Offset);
      }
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
    if (Go->OpenCodedDeferInfo) {
      const GoOpenCodedDeferInfo &Info = *Go->OpenCodedDeferInfo;
      if (Info.Layout != GoOpenCodedDeferLayout::Contiguous)
        return Refuse("its open-coded deferred calls follow a layout before "
                      "Go 1.22's");
      // The record measures from varp, the word below the return address
      // the entry stack pointer addresses: the saved frame pointer, below
      // which the frame's variables lie.
      const int64_t VarP = static_cast<int64_t>(FrameEntrySPOffset) - 8;
      BitsAt = VarP - static_cast<int64_t>(Info.DeferBitsOffset);
      SlotsAt = VarP - static_cast<int64_t>(Info.SlotsOffset);
      if (BitsAt < 0 || SlotsAt < 0 ||
          static_cast<uint64_t>(BitsAt) >= FrameBytes ||
          static_cast<uint64_t>(SlotsAt) + 8 > FrameBytes)
        return Refuse("its open-coded deferred calls lie outside its frame");
    }
  }

  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  auto *I32 = llvm::Type::getInt32Ty(*Ctx);
  auto *I64 = llvm::Type::getInt64Ty(*Ctx);
  auto *Void = llvm::Type::getVoidTy(*Ctx);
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
    if (BitsAt >= 0) {
      Bits = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                          static_cast<uint64_t>(BitsAt),
                                          "go.defer.bits");
      Slots = B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), FrameAlloca,
                                           static_cast<uint64_t>(SlotsAt),
                                           "go.defer.slots");
    }
    Frame = B.CreateCall(
        routine(*Mod, "neverd_go_enter",
                llvm::FunctionType::get(Ptr, {Ptr, Ptr, Ptr}, false)),
        {FrameAlloca, Bits, Slots}, "go.frame");
    llvm::Value *Buffer =
        B.CreateCall(routine(*Mod, "neverd_go_resume",
                             llvm::FunctionType::get(Ptr, {Ptr}, false)),
                     {Frame}, "go.resume");
    llvm::Function *SetJmp =
        routine(*Mod, "_setjmp", llvm::FunctionType::get(I32, {Ptr}, false));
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
    llvm::IRBuilder<> B(Call);
    const std::string Name = goSupportRoutine(Kind);
    llvm::CallInst *New = nullptr;
    switch (Kind) {
    case GoSupportCall::Panic:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Void, {Ptr, Ptr}, false)),
          {ToPtr(B, Call->getArgOperand(0)), ToPtr(B, Call->getArgOperand(1))});
      break;
    case GoSupportCall::Recover:
      New = B.CreateCall(
          routine(*Mod, Name, llvm::FunctionType::get(Ptr, {I32, Ptr}, false)),
          {Eligible, llvm::ConstantPointerNull::get(Ptr)}, "go.recovered");
      break;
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

  // A recovery enters a copy of a deferreturn path the normal path ends in
  // too, which computes again what it reads of the body's values: the
  // frame's addresses (availableAtEntryEnd).
  if (Recovery) {
    llvm::IRBuilder<> RB(Recovery);
    for (const auto &[Slot, Offset] : RecoverySeeds) {
      llvm::Value *Value = RB.CreateAdd(
          FrameBaseInt,
          llvm::ConstantInt::get(FrameBaseInt->getType(), Offset, true),
          "go.resumed.sp");
      if (Value->getType() != Slot->getAllocatedType())
        Value = RB.CreateZExtOrTrunc(Value, Slot->getAllocatedType());
      RB.CreateStore(Value, Slot);
    }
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

std::optional<std::vector<std::pair<MedVar, int64_t>>>
MedLLVMEmitter::stackPointerSeeds(const MedFunc &Func,
                                  const MedBlock &Path) const {
  // A variable as MedVar compares it.
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  std::map<Key, const MedOp *> Defs;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0 && !Op.Output.isConst())
        Defs.emplace(KeyOf(Op.Output), &Op);
  const uint64_t StackPointer = getTargetRegInfo(TargetArch).StackPointer;
  // \p V as an offset from the entry stack pointer, through copies and
  // constant additions.
  const auto Offset = [&](MedVar V) -> std::optional<int64_t> {
    int64_t Sum = 0;
    for (unsigned Steps = 0; Steps < 32; ++Steps) {
      if (V.Kind == MedVar::Reg && V.RegOff == StackPointer && V.SSAVer == 0)
        return Sum;
      const auto Def = Defs.find(KeyOf(V));
      if (Def == Defs.end() || Def->second->NumInputs < 1)
        return std::nullopt;
      const MedOp &Op = *Def->second;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
        V = Op.Inputs[0];
        continue;
      }
      if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst()) {
        const auto Constant = static_cast<int64_t>(Op.Inputs[1].ConstVal);
        Sum += Op.Opcode == NdOp::INT_ADD ? Constant : -Constant;
        V = Op.Inputs[0];
        continue;
      }
      return std::nullopt;
    }
    return std::nullopt;
  };
  std::vector<std::pair<MedVar, int64_t>> Seeds;
  std::set<Key> Defined, Seeded;
  if (!Path.Phis.empty())
    return std::nullopt;
  for (const MedOp &Op : Path.Ops) {
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const MedVar &Input = Op.Inputs[I];
      if (Input.isConst() || Input.Id < 0 || Defined.count(KeyOf(Input)) ||
          Seeded.count(KeyOf(Input)))
        continue;
      // The intrinsic's constant first operand names it, not a value.
      if (Op.Opcode == NdOp::INTRINSIC && I == 0)
        continue;
      const auto At = Offset(Input);
      if (!At)
        return std::nullopt;
      Seeded.insert(KeyOf(Input));
      Seeds.emplace_back(Input, *At);
    }
    if (Op.Output.Id >= 0 && !Op.Output.isConst())
      Defined.insert(KeyOf(Op.Output));
  }
  return Seeds;
}

bool MedLLVMEmitter::recoverDataWordRead(const MedFunc &Func) const {
  // Go returns an interface value in RAX and RBX: the call of gorecover
  // leaves the data word in the second, which C's result does not carry.
  std::set<int> Sites;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst())
        if (const Symbol *Callee = Img->findSymbolAt(Op.Inputs[0].ConstVal);
            Callee && goSupportCallFor(Callee->Name) == GoSupportCall::Recover)
          Sites.insert(Op.CallSiteId);
  if (Sites.empty())
    return false;
  std::set<std::pair<int, int>> Words;
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Sites.count(Clobber.CallSiteId) && Clobber.Value.Kind == MedVar::Reg &&
        Clobber.Value.RegOff == x86reg::RBX)
      Words.emplace(Clobber.Value.Id, Clobber.Value.SSAVer);
  const auto Reads = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && Words.count({V.Id, V.SSAVer});
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        if (Reads(Arg))
          return true;
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Reads(Op.Inputs[I]))
          return true;
  }
  return false;
}

} // namespace neverd
