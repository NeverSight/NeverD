//===- MedLLVMSourceMsvcCxx.cpp - Microsoft C++ tables for C ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Printed C states a function with Microsoft C++ exception tables
/// (__CxxFrameHandler3, __CxxFrameHandler4) with neverd_eh_msvc_invoke
/// (resources/c-support/neverd_eh_msvc.h), as HighC does
/// (HighCMsvcExceptions.cpp), by the rules coff_loader's MsvcCxxStates gives
/// both: each call in a state calls through a thunk with the function's
/// tables, the state, the floor and the frame its funclets read, and a switch
/// on the continuation a catch block returns jumps to that continuation's
/// block. A throw states its ThrowInfo again with addresses
/// (neverd_eh_msvc_throw_info). Only the module printed C is made from
/// carries this: native output keeps the WinEH pads emitNativeCxxEH writes.
///
/// The bridged call passes the frame's address, so every slot of the frame
/// stays memory the funclets read and write across it, and the switch is
/// the edge an exception takes to a continuation: LLVM optimizes the
/// function with both in view.
///
//===----------------------------------------------------------------------===//

#include "MedLLVMEHHelpers.h"

#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/MedLLVMEmitterCore.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCatchReturns.h"
#include "neverd/ir/med/MedMsvcThrowInfo.h"
#include "neverd/ir/med/MedSetjmpFrame.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"

#include <algorithm>
#include <stdexcept>

namespace neverd {

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

// Counts, displacements, states and continuation values in neverd_eh_msvc.h
// have pointer width. The native ThrowInfo's RVA fields stay 32 bits.
llvm::IntegerType *bridgeWord(llvm::LLVMContext &Context, Arch Target) {
  return llvm::IntegerType::get(Context,
                                getTargetRegInfo(Target).PointerSize * 8);
}

[[noreturn]] void refuse(const std::string &Why) {
  throw std::invalid_argument("Microsoft C++ exception flow has no C form: " +
                              Why);
}

/// The kinds of unwind action neverd_eh_msvc.h names.
constexpr uint64_t UnwindNone = 0;
constexpr uint64_t UnwindFunclet = 1;
constexpr uint64_t UnwindDestroy = 2;
constexpr uint64_t UnwindDestroyPointer = 3;

/// Whether \p Name names \p Routine: without an import slot's `__imp_`
/// prefix and the leading underscores.
bool namesRoutine(llvm::StringRef Name, llvm::StringRef Routine) {
  Name.consume_front("__imp_");
  return Name.ltrim('_') == Routine;
}

/// A private constant of \p Module holding \p Text and its terminator.
llvm::Constant *stringConstant(llvm::Module &Module, llvm::StringRef Text) {
  llvm::LLVMContext &Context = Module.getContext();
  llvm::Constant *Bytes = llvm::ConstantDataArray::getString(Context, Text);
  auto *Global = new llvm::GlobalVariable(
      Module, Bytes->getType(), /*isConstant=*/true,
      llvm::GlobalValue::PrivateLinkage, Bytes, "neverd_eh_type");
  Global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
  Global->setAlignment(llvm::Align(1));
  return Global;
}

} // namespace

void MedLLVMEmitter::planSourceMsvcCxx(const std::vector<MedFunc> &Funcs,
                                       const std::vector<char> *BodyMask) {
  SourceMsvcPlans.clear();
  SourceMsvcThrows.clear();
  SourceMsvcThrowInfos.clear();
  SourceMsvcThrowDescriptors.clear();
  SourceMsvcBodies.clear();
  SourceMsvcPoisoned.clear();
  if (!AnalysisRecoveryForSource ||
      !coff_loader::msvcSourceCxxTarget(TargetArch, TargetFormat) || !Img)
    return;
  // The functions the unit defines: those whose bodies the module holds,
  // and those another shard of the unit holds. Every shard plans them all,
  // so that each lowers a FuncInfo as the others do.
  const bool OtherShards = MaskedBodiesOwnedElsewhere && !MaskedBodiesLeftOut;
  std::map<va_t, const MedFunc *> Bodies;
  for (size_t I = 0; I < Funcs.size(); ++I)
    if ((!BodyMask || (*BodyMask)[I] || OtherShards) &&
        !Funcs[I].Name.empty() && !Funcs[I].Blocks.empty())
      Bodies.emplace(Funcs[I].Entry, &Funcs[I]);
  // A function the tables or a throw name is one of those, or one the image
  // states a symbol for: printed C names nothing else.
  std::map<va_t, const Symbol *> Stated;
  for (const Symbol &Sym : Img->Symbols)
    if (Sym.IsFunc && !Sym.Name.empty() && Sym.Origin == NameOrigin::Stated)
      Stated.emplace(Sym.Addr, &Sym);
  auto Nameable = [&](va_t Address) {
    return Bodies.count(Address) || Stated.count(Address);
  };

  Decoder Decode;
  const bool Decodes = Decode.init(*Img);
  Decode.setDetail(false);
  auto CallStateIP = [&](va_t Call) -> va_t {
    const Segment *Seg = Img->getSegmentFor(Call);
    if (!Decodes || !Seg || !Seg->isExecutable() || Call < Seg->VA ||
        Call - Seg->VA >= Seg->Data.size())
      refuse("the call at " + hex(Call) + " is not code of the image");
    const size_t Offset = static_cast<size_t>(Call - Seg->VA);
    DecodedInsn Instruction{};
    const int Size =
        Decode.decodeOneLight(Seg->Data.data() + Offset,
                              Seg->Data.size() - Offset, Call, Instruction);
    if (Size <= 0)
      refuse("the call at " + hex(Call) + " does not decode");
    return coff_loader::msvcCxxCallIP(TargetArch, Call,
                                      static_cast<va_t>(Size));
  };
  const uint64_t FrameRegister =
      getTargetRegInfo(TargetArch).integerParamRegs(TargetFormat)[1];

  auto Plan = [&](const MedFunc &Func, SourceMsvcPlan &Into) {
    const ExceptionFunction &EH = *Func.ExceptionMetadata;
    if (std::string Why =
            coff_loader::msvcCxxTablesRefusal(EH, *Img, Func.ArmCxxLocalBytes);
        !Why.empty())
      refuse(Why);
    const CxxExceptionInfo &Cxx = *EH.Cxx;
    // The C names every funclet in the tables, a part of the function the
    // unit defines, and each destructor an unwind action calls, which it
    // defines or names by the image's symbol.
    for (const CxxUnwindAction &Action : Cxx.UnwindMap) {
      if (Action.Kind == CxxUnwindAction::ActionKind::None || !Action.ActionVA)
        continue;
      if (Action.Kind == CxxUnwindAction::ActionKind::Direct
              ? !Bodies.count(Action.ActionVA)
              : !Nameable(Action.ActionVA))
        refuse("the unwind action at " + hex(Action.ActionVA) +
               " is no function of the unit and has no symbol");
    }
    for (const CxxTryBlock &Try : Cxx.TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        if (!Handler.HandlerVA || !Bodies.count(Handler.HandlerVA))
          refuse("the catch block at " + hex(Handler.HandlerVA) +
                 " is no function of the unit");
    Into.Part = coff_loader::msvcCxxPart(Cxx, Func.Entry);
    if (Into.Part.Role == coff_loader::MsvcCxxRole::CatchBlock)
      if (const std::optional<std::vector<va_t>> Returns =
              catchFuncletReturns(Func))
        Into.CatchReturns.insert(Returns->begin(), Returns->end());
    if (Into.Part.Role == coff_loader::MsvcCxxRole::UnwindAction ||
        Cxx.IPMap.empty())
      return;
    if (Into.Part.Role == coff_loader::MsvcCxxRole::CatchBlock) {
      // A catch block passes on the establisher frame the runtime gives it.
      Into.FrameParameter = llvm::any_of(Func.Params, [&](const MedVar &P) {
        return (P.Kind == MedVar::Param || P.Kind == MedVar::Reg) &&
               P.RegOff == FrameRegister;
      });
    } else if (TargetArch == Arch::X64) {
      // The runtime gives the funclets the stack pointer after the
      // allocations the unwind codes record, or before the frame register
      // is set.
      llvm::Expected<X64UnwindFrame> Frame =
          decodeX64UnwindFrame(EH, /*AllowFrameRegister=*/true);
      if (!Frame)
        refuse("its unwind codes state no fixed frame (" +
               llvm::toString(Frame.takeError()) + ")");
      Into.EstablisherBytes = Frame->EstablisherBytes;
    }
    std::set<va_t> Starts;
    for (const MedBlock &Block : Func.Blocks)
      Starts.insert(Block.StartAddr);
    // Where a catch of a try the call's state meets returns: the
    // continuations the analysis found, those the FH4 tables give, and the
    // constants the catch funclet returns.
    auto ContinuationsOf = [&](int32_t State, va_t Call) {
      std::set<va_t> Continuations;
      for (const CxxTryBlock &Try : Cxx.TryBlocks) {
        if (!coff_loader::msvcCxxTryMeets(Try, State, Into.Part.Floor))
          continue;
        for (const CxxCatchHandler &Handler : Try.Handlers) {
          const MedFunc &Funclet = *Bodies.at(Handler.HandlerVA);
          if (Funclet.DoesNotReturn)
            continue;
          const size_t Before = Continuations.size();
          for (const LowCxxContinuationEntryEvidence &Entry :
               Func.CxxContinuationEntries)
            Continuations.insert(Entry.Target);
          Continuations.insert(Handler.ContinuationVAs.begin(),
                               Handler.ContinuationVAs.end());
          const std::optional<std::vector<va_t>> Returns =
              catchFuncletReturns(Funclet);
          if (!Returns)
            refuse("the catch block at " + hex(Handler.HandlerVA) +
                   " returns a continuation its code computes");
          // Below the count of the continuations its handler lists, what the
          // block returns is the index of one (neverd_eh_msvc_catch).
          for (va_t Value : *Returns)
            if (Value >= Handler.ContinuationVAs.size())
              Continuations.insert(Value);
          if (Continuations.size() == Before && Continuations.empty())
            refuse("the catch at " + hex(Handler.HandlerVA) +
                   " of the call at " + hex(Call) +
                   " returns where neither the tables nor its code say");
        }
      }
      for (va_t Continuation : Continuations) {
        if (!EH.ownsCode(Continuation))
          refuse("the continuation at " + hex(Continuation) +
                 " is not code of the function");
        // The analysis took it as an entry of the function, or reached it.
        if (!Starts.count(Continuation))
          refuse("the continuation at " + hex(Continuation) +
                 " begins no block of the function");
      }
      return std::vector<va_t>(Continuations.begin(), Continuations.end());
    };
    for (const MedBlock &Block : Func.Blocks)
      for (size_t OpIdx = 0; OpIdx < Block.Ops.size(); ++OpIdx) {
        const MedOp &Op = Block.Ops[OpIdx];
        if (Op.Dead || Op.IsTailCall ||
            (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL))
          continue;
        const int32_t State =
            coff_loader::msvcCxxStateAt(Cxx, CallStateIP(Op.Addr));
        // A setjmp stays a call of the function: it raises nothing, and a
        // thunk that made it has returned by the time of the jump. The
        // unwind of a longjmp that returns from it stops at its state, where
        // that is not the one the function's invokes unwind to in any case.
        if (const MedCallInfo *Info =
                Func.findCall(Block.Id, static_cast<int>(OpIdx));
            Info && libc::isReturnsTwiceFunction(Info->TargetName)) {
          const MedVar *Frame = Info->Args.size() == kSetjmpFrameArgument + 1
                                    ? &Info->Args[kSetjmpFrameArgument]
                                    : nullptr;
          // A longjmp to a buffer that keeps no frame unwinds nothing.
          if (State == Into.Part.Floor ||
              (Frame && Frame->isConst() && !Frame->ConstVal))
            continue;
          if (!Frame || !passesEstablisherFrame(*Img, Func, Op, *Frame))
            refuse("the setjmp at " + hex(Op.Addr) +
                   " keeps a frame that is not known to be the function's");
          Into.Setjmps[Op.Addr] = State;
          continue;
        }
        // A call in no state passes the frame plainly, unless the frame
        // checks its cookie or, noexcept, ends the program at what reaches
        // it.
        if (State < 0 && !EH.GSCookie && !Cxx.IsNoExcept)
          continue;
        if (Into.Part.Role == coff_loader::MsvcCxxRole::CatchBlock &&
            !Into.FrameParameter)
          refuse("the catch block reads no establisher frame to pass on");
        Into.Calls[Op.Addr] = {State, ContinuationsOf(State, Op.Addr)};
      }
  };

  std::map<va_t, std::string> RefusedGroups;
  for (const auto &[Entry, Func] : Bodies) {
    // Each throw whose ThrowInfo the image holds and whose functions the C
    // names: the C states it again (neverd_eh_msvc_throw_info).
    std::string ThrowRefusal;
    MsvcThrowInfoAddresses Throws(*Func, Img->getPointerSize());
    for (const MedCallInfo &Info : Func->CallInfos) {
      if (!namesRoutine(Info.TargetName, "CxxThrowException") ||
          Info.BlockId < 0 || Info.OpIdx < 0)
        continue;
      const auto Address = Throws.address(Info);
      if (!Address)
        continue;
      const va_t ThrowInfo = *Address;
      if (!SourceMsvcThrowInfos.count(ThrowInfo)) {
        std::optional<coff_loader::X64ThrowInfo> Read =
            coff_loader::readMsvcThrowInfo(*Img, ThrowInfo);
        ThrowRefusal =
            coff_loader::msvcThrowInfoRefusal(ThrowInfo, Read, Nameable);
        if (!ThrowRefusal.empty())
          break;
        SourceMsvcThrowInfos.emplace(ThrowInfo, std::move(*Read));
      }
      for (const MedBlock &Block : Func->Blocks)
        if (Block.Id == Info.BlockId &&
            static_cast<size_t>(Info.OpIdx) < Block.Ops.size())
          SourceMsvcThrows[Entry][Block.Ops[Info.OpIdx].Addr] = ThrowInfo;
    }
    // An unavailable throw callback prevents dispatch. Still collect the
    // catch's proven return values for the readable projection below.
    const auto &EH = Func->ExceptionMetadata;
    const bool HasPersonality =
        EH && coff_loader::msvcSourceCxxPersonality(EH->Personality);
    if (!HasPersonality && ThrowRefusal.empty())
      continue;
    SourceMsvcPlan &Into = SourceMsvcPlans[Entry];
    if (EH && EH->Cxx)
      Into.NativeFuncInfoVA = EH->Cxx->NativeFuncInfoVA;
    if (HasPersonality) {
      try {
        Plan(*Func, Into);
      } catch (const std::invalid_argument &Why) {
        Into.Refusal = Why.what();
      }
    }
    if (!ThrowRefusal.empty())
      Into.Refusal =
          "Microsoft C++ exception flow has no C form: " + ThrowRefusal;
    if (!Into.Refusal.empty() && Into.NativeFuncInfoVA)
      RefusedGroups.emplace(Into.NativeFuncInfoVA, Into.Refusal);
  }
  // An FH4 catch block that handles no exception itself has no handler data
  // of its own (MSVC /Od gives most of them none): the FH4 tables whose try
  // names it say that it is one. It makes no call in a state of its own,
  // and returns the continuation its parent's switch compares, a number as
  // a planned catch block's (isSourceMsvcContinuation).
  for (const auto &[Entry, Func] : Bodies) {
    if (SourceMsvcPlans.count(Entry) ||
        (Func->ExceptionMetadata &&
         (Func->ExceptionMetadata->Cxx || Func->ExceptionMetadata->SEH)))
      continue;
    for (const auto &[Owner, OwnerFunc] : Bodies) {
      if (!OwnerFunc->ExceptionMetadata || !OwnerFunc->ExceptionMetadata->Cxx ||
          OwnerFunc->ExceptionMetadata->Cxx->NativeEncoding !=
              CxxExceptionInfo::Encoding::FH4 ||
          !SourceMsvcPlans.count(Owner))
        continue;
      const CxxExceptionInfo &Cxx = *OwnerFunc->ExceptionMetadata->Cxx;
      if (!llvm::any_of(Cxx.TryBlocks, [&](const CxxTryBlock &Try) {
            return llvm::any_of(Try.Handlers, [&](const CxxCatchHandler &H) {
              return H.HandlerVA == Entry && H.ContinuationVAs.empty();
            });
          }))
        continue;
      SourceMsvcPlan &Into = SourceMsvcPlans[Entry];
      Into.NativeFuncInfoVA = Cxx.NativeFuncInfoVA;
      Into.Part = coff_loader::msvcCxxPart(Cxx, Entry);
      if (const std::optional<std::vector<va_t>> Returns =
              catchFuncletReturns(*Func))
        Into.CatchReturns.insert(Returns->begin(), Returns->end());
      else
        Into.Refusal = "the catch block at " + hex(Entry) +
                       " returns a continuation its code computes";
      if (Into.Refusal.empty())
        Into.Refusal = SourceMsvcPlans.at(Owner).Refusal;
      if (!Into.Refusal.empty() && Into.NativeFuncInfoVA)
        RefusedGroups.emplace(Into.NativeFuncInfoVA, Into.Refusal);
      break;
    }
  }
  // A function and its funclets share one FuncInfo and its states: they are
  // lowered together or not at all.
  for (auto &[Entry, Into] : SourceMsvcPlans)
    if (Into.Refusal.empty() && Into.NativeFuncInfoVA)
      if (const auto Group = RefusedGroups.find(Into.NativeFuncInfoVA);
          Group != RefusedGroups.end())
        Into.Refusal = Group->second;
  // The functions the tables name.
  for (const auto &[Entry, Func] : Bodies)
    SourceMsvcBodies.emplace(Entry, Func);
}

llvm::Function *MedLLVMEmitter::sourceMsvcFunction(va_t Address) {
  if (const auto Body = SourceMsvcBodies.find(Address);
      Body != SourceMsvcBodies.end())
    return declareFunc(*Body->second);
  for (const Symbol &Sym : Img->Symbols)
    if (Sym.Addr == Address && Sym.IsFunc && !Sym.Name.empty() &&
        Sym.Origin == NameOrigin::Stated) {
      const std::string Name = Img->functionListName(Address, Sym.Name);
      if (llvm::Function *Known = Mod->getFunction(Name))
        return Known;
      return llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getVoidTy(*Ctx), false),
          llvm::GlobalValue::ExternalLinkage, Name, Mod);
    }
  return nullptr;
}

llvm::GlobalVariable *MedLLVMEmitter::sourceMsvcThrowDescriptor(va_t Address) {
  if (const auto Known = SourceMsvcThrowDescriptors.find(Address);
      Known != SourceMsvcThrowDescriptors.end())
    return Known->second;
  const coff_loader::X64ThrowInfo &Info = SourceMsvcThrowInfos.at(Address);
  auto *I32 = llvm::Type::getInt32Ty(*Ctx);
  auto *WordTy = bridgeWord(*Ctx, TargetArch);
  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  auto *Null = llvm::ConstantPointerNull::get(Ptr);
  auto Name = [&](llvm::StringRef Text) { return stringConstant(*Mod, Text); };
  // neverd_eh_msvc_catchable and neverd_eh_msvc_throw, field for field.
  auto *CatchableTy =
      llvm::StructType::get(*Ctx, {I32, Ptr, I32, I32, I32, I32, Ptr});
  std::vector<llvm::Constant *> Types;
  for (const coff_loader::X64CatchableType &Type : Info.CatchableTypes) {
    llvm::Constant *Copy = Null;
    if (Type.CopyFunction)
      Copy = sourceMsvcFunction(Type.CopyFunction);
    Types.push_back(llvm::ConstantStruct::get(
        CatchableTy,
        {llvm::ConstantInt::get(I32, Type.Properties), Name(Type.DecoratedName),
         llvm::ConstantInt::get(I32, Type.MemberDisplacement, true),
         llvm::ConstantInt::get(I32, Type.VBTableDisplacement, true),
         llvm::ConstantInt::get(I32, Type.VBEntryDisplacement, true),
         llvm::ConstantInt::get(I32, Type.Size, true), Copy}));
  }
  auto *TypesTy = llvm::ArrayType::get(CatchableTy, Types.size());
  auto *TypesGlobal = new llvm::GlobalVariable(
      *Mod, TypesTy, /*isConstant=*/true, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantArray::get(TypesTy, Types),
      "neverd_eh_throw_" + llvm::utohexstr(Address) + "_types");
  auto *ThrowTy = llvm::StructType::get(*Ctx, {I32, Ptr, Ptr, WordTy, Ptr});
  llvm::Constant *Destroy = Null;
  if (Info.Destructor)
    Destroy = sourceMsvcFunction(Info.Destructor);
  // The runtime's records are built into the last field on first use, so
  // the descriptor is writable.
  auto *Descriptor = new llvm::GlobalVariable(
      *Mod, ThrowTy, /*isConstant=*/false, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantStruct::get(
          ThrowTy,
          {llvm::ConstantInt::get(I32, Info.Attributes), Destroy, TypesGlobal,
           llvm::ConstantInt::get(WordTy, Info.CatchableTypes.size()), Null}),
      "neverd_eh_throw_" + llvm::utohexstr(Address));
  SourceMsvcThrowDescriptors.emplace(Address, Descriptor);
  return Descriptor;
}

llvm::GlobalVariable *MedLLVMEmitter::sourceMsvcFunctionTable(
    const MedFunc &Func, llvm::Function &LLVMFunc, llvm::Constant *Jumps,
    size_t JumpCount) {
  const CxxExceptionInfo &Cxx = *Func.ExceptionMetadata->Cxx;
  auto *WordTy = bridgeWord(*Ctx, TargetArch);
  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  auto *Null = llvm::ConstantPointerNull::get(Ptr);
  auto Int = [&](int64_t Value) {
    return llvm::ConstantInt::get(WordTy, Value, true);
  };
  const std::string Base = LLVMFunc.getName().str() + "_eh";
  // neverd_eh_msvc_unwind, field for field.
  const auto Funclet =
      coff_loader::msvcCxxFuncletOffset(*Func.ExceptionMetadata, Img);
  if (!Funclet)
    return nullptr;
  auto *UnwindTy = llvm::StructType::get(*Ctx, {WordTy, WordTy, Ptr, WordTy});
  std::vector<llvm::Constant *> Unwind;
  for (const CxxUnwindAction &Action : Cxx.UnwindMap) {
    uint64_t Kind = UnwindNone;
    llvm::Constant *Target = Null;
    int64_t Object = 0;
    if (Action.Kind != CxxUnwindAction::ActionKind::None && Action.ActionVA) {
      switch (Action.Kind) {
      case CxxUnwindAction::ActionKind::Direct:
        Kind = UnwindFunclet;
        break;
      case CxxUnwindAction::ActionKind::DestructorWithObject:
        Kind = UnwindDestroy;
        break;
      case CxxUnwindAction::ActionKind::DestructorWithObjectPointer:
        Kind = UnwindDestroyPointer;
        break;
      case CxxUnwindAction::ActionKind::None:
        break;
      }
      Target = sourceMsvcFunction(Action.ActionVA);
      Object = Action.isDestructor() ? Action.ObjectOffset : *Funclet;
    }
    Unwind.push_back(llvm::ConstantStruct::get(
        UnwindTy, {Int(Action.ToState), llvm::ConstantInt::get(WordTy, Kind),
                   Target, Int(Object)}));
  }
  auto *UnwindArrayTy = llvm::ArrayType::get(UnwindTy, Unwind.size());
  auto *UnwindGlobal = new llvm::GlobalVariable(
      *Mod, UnwindArrayTy, /*isConstant=*/true,
      llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantArray::get(UnwindArrayTy, Unwind), Base + "_unwind");
  // neverd_eh_msvc_handler and neverd_eh_msvc_try.
  auto *ContinuationsTy =
      llvm::ArrayType::get(WordTy, coff_loader::kMsvcFH4Continuations);
  auto *HandlerTy = llvm::StructType::get(
      *Ctx, {WordTy, Ptr, WordTy, Ptr, ContinuationsTy, WordTy});
  auto *TryTy =
      llvm::StructType::get(*Ctx, {WordTy, WordTy, WordTy, Ptr, WordTy});
  std::vector<llvm::Constant *> Tries;
  for (size_t I = 0; I < Cxx.TryBlocks.size(); ++I) {
    const CxxTryBlock &Try = Cxx.TryBlocks[I];
    std::vector<llvm::Constant *> Handlers;
    for (const CxxCatchHandler &Handler : Try.Handlers) {
      llvm::Constant *Type = Null;
      if (Handler.TypeDescriptorVA)
        Type = stringConstant(*Mod, *coff_loader::readTypeDescriptorName(
                                        *Img, Handler.TypeDescriptorVA));
      std::vector<llvm::Constant *> Continuations;
      for (size_t K = 0; K < coff_loader::kMsvcFH4Continuations; ++K)
        Continuations.push_back(
            llvm::ConstantInt::get(WordTy, K < Handler.ContinuationVAs.size()
                                               ? Handler.ContinuationVAs[K]
                                               : 0));
      Handlers.push_back(llvm::ConstantStruct::get(
          HandlerTy,
          {llvm::ConstantInt::get(
               WordTy, coff_loader::msvcSourceHandlerFlags(*Img, Cxx, Handler)),
           Type, Int(Handler.CatchObjectOffset),
           sourceMsvcFunction(Handler.HandlerVA),
           llvm::ConstantArray::get(ContinuationsTy, Continuations),
           Int(Handler.ContinuationVAs.size())}));
    }
    auto *HandlersTy = llvm::ArrayType::get(HandlerTy, Handlers.size());
    auto *HandlersGlobal =
        new llvm::GlobalVariable(*Mod, HandlersTy, /*isConstant=*/true,
                                 llvm::GlobalValue::PrivateLinkage,
                                 llvm::ConstantArray::get(HandlersTy, Handlers),
                                 Base + "_try_" + std::to_string(I));
    Tries.push_back(llvm::ConstantStruct::get(
        TryTy, {Int(Try.TryLow), Int(Try.TryHigh), Int(Try.CatchHigh),
                HandlersGlobal, Int(Try.Handlers.size())}));
  }
  llvm::Constant *TriesGlobal = Null;
  if (!Tries.empty()) {
    auto *TriesTy = llvm::ArrayType::get(TryTy, Tries.size());
    TriesGlobal = new llvm::GlobalVariable(
        *Mod, TriesTy, /*isConstant=*/true, llvm::GlobalValue::PrivateLinkage,
        llvm::ConstantArray::get(TriesTy, Tries), Base + "_tries");
  }
  // neverd_eh_msvc_function.
  auto *FunctionTy = llvm::StructType::get(
      *Ctx, {Ptr, WordTy, Ptr, WordTy, WordTy, Ptr, WordTy});
  return new llvm::GlobalVariable(
      *Mod, FunctionTy, /*isConstant=*/true, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantStruct::get(
          FunctionTy, {UnwindGlobal, Int(Cxx.UnwindMap.size()), TriesGlobal,
                       Int(Cxx.TryBlocks.size()), Int(Cxx.IsNoExcept ? 1 : 0),
                       Jumps ? Jumps : Null, Int(JumpCount)}),
      Base);
}

llvm::GlobalVariable *MedLLVMEmitter::emitSourceMsvcSetjmps(
    llvm::Function &LLVMFunc, const SourceMsvcPlan &Plan,
    const std::multimap<va_t, llvm::CallInst *> &CallsAt) {
  auto *WordTy = bridgeWord(*Ctx, TargetArch);
  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  // neverd_eh_msvc_jump, field for field: one for each call the IR makes, in
  // an array the routine notes their addresses in.
  auto *JumpTy = llvm::StructType::get(*Ctx, {WordTy, WordTy});
  std::vector<llvm::Constant *> Jumps;
  std::vector<llvm::CallInst *> Calls;
  for (const auto &[Address, State] : Plan.Setjmps) {
    const auto [First, Last] = CallsAt.equal_range(Address);
    for (auto It = First; It != Last; ++It) {
      Calls.push_back(It->second);
      Jumps.push_back(llvm::ConstantStruct::get(
          JumpTy, {llvm::ConstantInt::get(WordTy, 0),
                   llvm::ConstantInt::get(WordTy, State, true)}));
    }
  }
  auto *JumpsTy = llvm::ArrayType::get(JumpTy, Jumps.size());
  auto *Table = new llvm::GlobalVariable(
      *Mod, JumpsTy, /*isConstant=*/false, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantArray::get(JumpsTy, Jumps),
      LLVMFunc.getName() + "_eh_jumps");
  llvm::FunctionCallee Setjmp = Mod->getOrInsertFunction(
      "neverd_eh_msvc_setjmp",
      llvm::FunctionType::get(WordTy, {Ptr, Ptr, Ptr, Ptr}, false));
  llvm::cast<llvm::Function>(Setjmp.getCallee())
      ->addFnAttr(llvm::Attribute::ReturnsTwice);
  for (size_t I = 0; I < Calls.size(); ++I) {
    llvm::CallInst *Call = Calls[I];
    llvm::IRBuilder<> B(Call);
    auto Pointer = [&](llvm::Value *Value) {
      return Value->getType()->isPointerTy() ? Value
                                             : B.CreateIntToPtr(Value, Ptr);
    };
    llvm::CallInst *Made = B.CreateCall(
        Setjmp, {Pointer(Call->getArgOperand(0)),
                 Pointer(Call->getArgOperand(kSetjmpFrameArgument)),
                 B.CreateConstInBoundsGEP2_64(JumpsTy, Table, 0, I),
                 Pointer(Call->getCalledOperand())});
    Made->addFnAttr(llvm::Attribute::ReturnsTwice);
    if (!Call->use_empty())
      Call->replaceAllUsesWith(B.CreateZExtOrTrunc(Made, Call->getType()));
    CallSiteAddrs.erase(Call);
    Call->eraseFromParent();
  }
  return Table;
}

bool MedLLVMEmitter::emitSourceMsvcCxx(
    const MedFunc &Func, llvm::Function &LLVMFunc,
    const std::map<int, llvm::BasicBlock *> &BlockMap) {
  // An analysis projection lacks the bridge even if the frame passed
  // validation. Preserve the diagnostic for a later planning failure in
  // the same FuncInfo group. LLVMC reads it only on analysis projections.
  if (AnalysisRecoveryForSource && TargetFormat == BinaryFormat::COFF &&
      Func.ExceptionMetadata) {
    if (auto Why = coff_loader::msvcCxxBridgeRefusal(
            TargetArch, *Func.ExceptionMetadata, /*Image=*/nullptr);
        !Why.empty())
      LLVMFunc.addFnAttr(windows_eh_md::MsvcSourceBridgeRefusal, Why);
    if (auto Why = coff_loader::msvcCxxBridgeRefusal(
            TargetArch, *Func.ExceptionMetadata, Img, Func.ArmCxxLocalBytes);
        !Why.empty()) {
      LLVMFunc.addFnAttr(windows_eh_md::MsvcSourceRefusal, Why);
      return false;
    }
  }
  const auto Planned = SourceMsvcPlans.find(Func.Entry);
  const auto Throws = SourceMsvcThrows.find(Func.Entry);
  if (Planned == SourceMsvcPlans.end() && Throws == SourceMsvcThrows.end())
    return false;
  if (Planned != SourceMsvcPlans.end() && !Planned->second.Refusal.empty()) {
    LLVMFunc.addFnAttr(windows_eh_md::MsvcSourceRefusal,
                       Planned->second.Refusal);
    return false;
  }
  const std::optional<med_llvm_eh::SourceCallAddressMap> Marked =
      med_llvm_eh::collectExactSourceCallAddresses(LLVMFunc, CallSiteAddrs);
  // What the C cannot do now it saw only in IR: the function keeps its
  // readable form, and so do the others of its FuncInfo
  // (finalizeSourceMsvcCxx).
  auto Poison = [&](const std::string &Why) {
    const std::string Reason =
        "Microsoft C++ exception flow has no C form: " + Why;
    LLVMFunc.addFnAttr(windows_eh_md::MsvcSourceRefusal, Reason);
    if (Planned != SourceMsvcPlans.end() && Planned->second.NativeFuncInfoVA)
      SourceMsvcPoisoned.emplace(Planned->second.NativeFuncInfoVA, Reason);
    return false;
  };
  if (!Marked)
    return Poison("its calls have no exact addresses in IR");
  std::multimap<va_t, llvm::CallInst *> CallsAt;
  for (const auto &[Call, Address] :
       med_llvm_eh::sourceCallsInFunctionOrder(LLVMFunc, *Marked))
    CallsAt.emplace(Address, const_cast<llvm::CallInst *>(Call));

  auto *I32 = llvm::Type::getInt32Ty(*Ctx);
  auto *WordTy = bridgeWord(*Ctx, TargetArch);
  auto *Ptr = llvm::PointerType::get(*Ctx, 0);
  llvm::BasicBlock &Entry = LLVMFunc.getEntryBlock();

  // Throws first: a throw in a state then passes its descriptor's records to
  // the thunk as any argument.
  if (Throws != SourceMsvcThrows.end()) {
    llvm::FunctionCallee ThrowInfo =
        Mod->getOrInsertFunction("neverd_eh_msvc_throw_info",
                                 llvm::FunctionType::get(Ptr, {Ptr}, false));
    for (const auto &[Address, Info] : Throws->second) {
      const auto [First, Last] = CallsAt.equal_range(Address);
      for (auto It = First; It != Last; ++It) {
        llvm::CallInst *Call = It->second;
        if (Call->arg_size() != 2)
          continue;
        llvm::IRBuilder<> B(Call);
        llvm::Value *Records =
            B.CreateCall(ThrowInfo, {sourceMsvcThrowDescriptor(Info)});
        llvm::Type *Want = Call->getArgOperand(1)->getType();
        if (Want->isIntegerTy())
          Records = B.CreatePtrToInt(Records, Want);
        else if (Want != Ptr)
          continue;
        Call->setArgOperand(1, Records);
      }
    }
  }
  // Single-function source units include local callbacks from both the
  // throw descriptors and the FuncInfo. A throw may occur outside a try.
  std::set<va_t> Parts;
  if (Throws != SourceMsvcThrows.end())
    for (const auto &[Call, Address] : Throws->second) {
      const auto &Info = SourceMsvcThrowInfos.at(Address);
      for (va_t Callback : Info.callbacks())
        if (SourceMsvcBodies.count(Callback))
          Parts.insert(Callback);
    }
  if (Planned != SourceMsvcPlans.end() && Func.ExceptionMetadata &&
      Func.ExceptionMetadata->Cxx) {
    const CxxExceptionInfo &Cxx = *Func.ExceptionMetadata->Cxx;
    for (const CxxUnwindAction &Action : Cxx.UnwindMap)
      if (Action.ActionVA &&
          (Action.Kind == CxxUnwindAction::ActionKind::Direct ||
           (Action.isDestructor() && SourceMsvcBodies.count(Action.ActionVA))))
        Parts.insert(Action.ActionVA);
    for (const CxxTryBlock &Try : Cxx.TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        Parts.insert(Handler.HandlerVA);
  }
  if (!Parts.empty()) {
    std::vector<llvm::Metadata *> Named;
    for (va_t Part : Parts)
      if (llvm::Function *Funclet = sourceMsvcFunction(Part))
        Named.push_back(llvm::ValueAsMetadata::get(Funclet));
    LLVMFunc.setMetadata(windows_eh_md::MsvcSourceFunclets,
                         llvm::MDNode::get(*Ctx, Named));
  }
  if (Planned == SourceMsvcPlans.end())
    return false;
  const SourceMsvcPlan &Plan = Planned->second;
  LLVMFunc.addFnAttr(windows_eh_md::MsvcSourceLowered);
  if (Plan.Calls.empty())
    return true;

  for (const auto &[Address, State] : Plan.Setjmps) {
    const auto [First, Last] = CallsAt.equal_range(Address);
    if (First == Last || !std::all_of(First, Last, [](const auto &At) {
          return At.second->arg_size() == kSetjmpFrameArgument + 1 &&
                 At.second->getType()->isIntegerTy();
        }))
      return Poison("the setjmp at " + hex(Address) + " is no call of its IR");
  }
  for (const auto &[Address, Call] : Plan.Calls) {
    if (!CallsAt.count(Address))
      return Poison("the call at " + hex(Address) + " is no call of its IR");
    const auto [First, Last] = CallsAt.equal_range(Address);
    for (auto It = First; It != Last; ++It)
      if (It->second->isInlineAsm())
        return Poison("the call at " + hex(Address) +
                      " is inline assembly in its IR");
  }
  std::map<va_t, llvm::BasicBlock *> ContinuationBlocks;
  for (const MedBlock &Block : Func.Blocks)
    if (const auto BB = BlockMap.find(Block.Id); BB != BlockMap.end())
      ContinuationBlocks.emplace(Block.StartAddr, BB->second);
  // The switch enters each continuation's block as one more predecessor,
  // which a join at its head would need a value from.
  for (const auto &[Address, Call] : Plan.Calls)
    for (va_t Continuation : Call.Continuations)
      if (const auto BB = ContinuationBlocks.find(Continuation);
          BB == ContinuationBlocks.end() || !BB->second->phis().empty())
        return Poison("the continuation at " + hex(Continuation) +
                      " begins no block of its IR without a join");

  // The frame the funclets read: the parent's, where the runtime puts the
  // establisher frame, or the one the catch block was given.
  llvm::IRBuilder<> EB(&Entry, Entry.getFirstNonPHIOrDbgOrAlloca());
  llvm::Value *Frame = nullptr;
  if (Plan.Part.Role == coff_loader::MsvcCxxRole::CatchBlock) {
    const uint64_t FrameRegister =
        getTargetRegInfo(TargetArch).integerParamRegs(TargetFormat)[1];
    const auto Param = ParamRegoffMap.find(FrameRegister);
    if (Param == ParamRegoffMap.end())
      return Poison("the catch block reads no establisher frame to pass on");
    Frame = Param->second->getType()->isPointerTy()
                ? Param->second
                : EB.CreateIntToPtr(Param->second, Ptr, "neverd_eh_frame");
  } else {
    if (!FrameAlloca || FrameAlloca->getParent() != &Entry ||
        !FrameAlloca->isStaticAlloca() ||
        Plan.EstablisherBytes > FrameEntrySPOffset ||
        Func.ArmCxxLocalBytes > FrameEntrySPOffset)
      return Poison("its establisher frame has no place in the C frame");
    llvm::IRBuilder<> FB(&Entry, std::next(FrameAlloca->getIterator()));
    Frame = FB.CreateInBoundsGEP(
        llvm::Type::getInt8Ty(*Ctx), FrameAlloca,
        llvm::ConstantInt::get(WordTy,
                               FrameEntrySPOffset - Plan.EstablisherBytes),
        "neverd_eh_frame");
  }
  llvm::GlobalVariable *Jumps = nullptr;
  if (!Plan.Setjmps.empty())
    Jumps = emitSourceMsvcSetjmps(LLVMFunc, Plan, CallsAt);
  llvm::GlobalVariable *Table = sourceMsvcFunctionTable(
      Func, LLVMFunc, Jumps,
      Jumps ? Jumps->getValueType()->getArrayNumElements() : 0);
  if (!Table)
    return false;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  llvm::Constant *Cookie = nullptr;
  llvm::SmallVector<llvm::Type *> Params{Ptr,    Ptr, Ptr, WordTy,
                                         WordTy, Ptr, Ptr};
  if (EH.GSCookie) {
    Cookie = tryResolveGlobalData(Img->Base + Img->DynInfo.SecurityCookieRVA,
                                  getTargetRegInfo(TargetArch).PointerSize);
    if (!Cookie)
      return Poison("the image security cookie has no storage");
    Params.append({Ptr, WordTy, WordTy});
  }
  llvm::FunctionCallee Invoke = Mod->getOrInsertFunction(
      Cookie ? "neverd_eh_msvc_invoke_gs" : "neverd_eh_msvc_invoke",
      llvm::FunctionType::get(I32, Params, false));
  llvm::AllocaInst *Continuation = new llvm::AllocaInst(
      WordTy, 0, "neverd_eh_continuation", Entry.getFirstNonPHIOrDbgOrAlloca());
  // Invoke runs the thunk synchronously. The normal edge loads the result
  // before the next call, and the catch edge reads only Continuation. No
  // thunk passes the address of the record to the original callee. One
  // buffer per activation therefore suffices, including recursive calls.
  llvm::AllocaInst *Record = nullptr;
  unsigned Number = 0;
  for (const auto &[Address, Call] : llvm::make_early_inc_range(CallsAt)) {
    const auto Site = Plan.Calls.find(Address);
    if (Site == Plan.Calls.end())
      continue;
    // The thunk makes the call with what its record holds: each argument
    // that is no constant, and the callee when it is no function. The record
    // is bytes laid out as that structure would be, which C reads and writes
    // at each field's offset, as it does the frame's bytes.
    llvm::FunctionType *CalleeTy = Call->getFunctionType();
    llvm::Value *Callee = Call->getCalledOperand();
    // What the call returns, where the function reads it.
    llvm::Type *ResultTy = CalleeTy->getReturnType();
    const bool Returns = !ResultTy->isVoidTy() && !Call->use_empty();
    // A call whose result the record keeps calls through the address the
    // record holds, as its IR types it: a C declaration can say less, as a
    // constructor's says void where it returns this. A C library routine's
    // header declares what the call passes and returns.
    const auto *Named =
        llvm::dyn_cast<llvm::Function>(Callee->stripPointerCasts());
    // An intrinsic has no address to pass; inline assembly is no value.
    const bool DirectCallee =
        Named && (!Returns || Named->isIntrinsic() ||
                  libc::isKnownFunction(Named->getName().str()));
    std::vector<llvm::Type *> Fields;
    std::vector<llvm::Value *> Stored;
    for (llvm::Value *Argument : Call->args())
      if (!llvm::isa<llvm::Constant>(Argument)) {
        Fields.push_back(Argument->getType());
        Stored.push_back(Argument);
      }
    if (!DirectCallee) {
      Fields.push_back(Callee->getType());
      Stored.push_back(Callee);
    }
    if (Returns)
      Fields.push_back(ResultTy);
    if (Fields.empty())
      Fields.push_back(llvm::Type::getInt8Ty(*Ctx));
    const llvm::StructLayout *Layout = Mod->getDataLayout().getStructLayout(
        llvm::StructType::get(*Ctx, Fields));
    auto FieldAt = [&](llvm::IRBuilder<> &At, llvm::Value *Base,
                       unsigned Field) {
      return At.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(*Ctx), Base,
                                           Layout->getElementOffset(Field));
    };
    auto *Bytes = llvm::ArrayType::get(llvm::Type::getInt8Ty(*Ctx),
                                       Layout->getSizeInBytes());
    if (!Record) {
      Record = new llvm::AllocaInst(Bytes, 0, "neverd_eh_call",
                                    Entry.getFirstNonPHIOrDbgOrAlloca());
      Record->setAlignment(Layout->getAlignment());
    } else {
      // All addresses use byte offsets, independent of the array bound.
      if (Bytes->getNumElements() >
          Record->getAllocatedType()->getArrayNumElements())
        Record->setAllocatedType(Bytes);
      Record->setAlignment(
          std::max(Record->getAlign(), Layout->getAlignment()));
    }

    auto *Thunk = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(*Ctx), {Ptr}, false),
        llvm::GlobalValue::InternalLinkage,
        LLVMFunc.getName() + "_eh_call_" + llvm::Twine(++Number), Mod);
    Thunk->addFnAttr(LLVMSourceBody);
    Thunk->addFnAttr(llvm::Attribute::NoInline);
    for (const llvm::StringRef Feature : {"target-cpu", "target-features"})
      if (LLVMFunc.hasFnAttribute(Feature))
        Thunk->addFnAttr(LLVMFunc.getFnAttribute(Feature));
    {
      llvm::IRBuilder<> TB(llvm::BasicBlock::Create(*Ctx, "entry", Thunk));
      llvm::Value *In = Thunk->getArg(0);
      In->setName("context");
      unsigned Field = 0;
      std::vector<llvm::Value *> Arguments;
      for (llvm::Value *Argument : Call->args())
        if (llvm::isa<llvm::Constant>(Argument)) {
          Arguments.push_back(Argument);
        } else {
          Arguments.push_back(
              TB.CreateLoad(Argument->getType(), FieldAt(TB, In, Field), ""));
          ++Field;
        }
      llvm::Value *Target = Callee;
      if (!DirectCallee)
        Target = TB.CreateLoad(Callee->getType(), FieldAt(TB, In, Field++));
      llvm::CallInst *Made = TB.CreateCall(CalleeTy, Target, Arguments);
      Made->setCallingConv(Call->getCallingConv());
      Made->setAttributes(Call->getAttributes());
      if (Returns)
        TB.CreateStore(Made, FieldAt(TB, In, Field));
      TB.CreateRetVoid();
    }

    // The caller fills the record where the call stood, calls through the
    // support routine, and reads what the call returned on the way on.
    llvm::BasicBlock *Before = Call->getParent();
    llvm::BasicBlock *After = Before->splitBasicBlock(
        std::next(Call->getIterator()), "neverd_eh_returned");
    llvm::IRBuilder<> B(Call);
    for (unsigned Field = 0; Field < Stored.size(); ++Field)
      B.CreateStore(Stored[Field], FieldAt(B, Record, Field));
    llvm::SmallVector<llvm::Value *> Args{
        Thunk,
        Record,
        Table,
        llvm::ConstantInt::getSigned(WordTy, Site->second.State),
        llvm::ConstantInt::getSigned(WordTy, Plan.Part.Floor),
        Frame,
        Continuation};
    if (Cookie)
      Args.append(
          {Cookie,
           llvm::ConstantInt::getSigned(WordTy, EH.GSCookie->CookieOffset),
           llvm::ConstantInt::getSigned(WordTy, EH.FrameOffset)});
    llvm::Value *Taken = B.CreateCall(Invoke, Args);
    Before->getTerminator()->eraseFromParent();
    auto *Dispatch =
        llvm::BasicBlock::Create(*Ctx, "neverd_eh_caught", &LLVMFunc, After);
    llvm::IRBuilder<> BB(Before);
    BB.CreateCondBr(BB.CreateICmpNE(Taken, BB.getInt32(0)), Dispatch, After);
    if (Returns) {
      llvm::IRBuilder<> AB(After, After->getFirstInsertionPt());
      Call->replaceAllUsesWith(
          AB.CreateLoad(ResultTy, FieldAt(AB, Record, Stored.size())));
    } else if (!Call->use_empty()) {
      Call->replaceAllUsesWith(llvm::PoisonValue::get(Call->getType()));
    }
    Call->eraseFromParent();
    CallSiteAddrs.erase(Call);
    // The continuation the catch block returned: one of those the tables
    // and its code give.
    auto *Trap = llvm::BasicBlock::Create(
        *Ctx, "neverd_eh_unknown_continuation", &LLVMFunc, After);
    llvm::IRBuilder<> TB(Trap);
    TB.CreateCall(
        llvm::Intrinsic::getOrInsertDeclaration(Mod, llvm::Intrinsic::trap));
    TB.CreateUnreachable();
    llvm::IRBuilder<> DB(Dispatch);
    llvm::SwitchInst *Switch =
        DB.CreateSwitch(DB.CreateLoad(WordTy, Continuation), Trap,
                        Site->second.Continuations.size());
    for (va_t Target : Site->second.Continuations)
      Switch->addCase(llvm::ConstantInt::get(WordTy, Target),
                      ContinuationBlocks.at(Target));
  }
  return true;
}

bool MedLLVMEmitter::isSourceMsvcContinuation(uint64_t Value) const {
  if (!CurMedFunc || SourceMsvcPlans.empty())
    return false;
  const auto Plan = SourceMsvcPlans.find(CurMedFunc->Entry);
  // A missing callback elsewhere in the group can prevent dispatch, but
  // does not change the return proven for this catch. Even its analysis
  // projection must not form a blockaddress into the parent function.
  return Plan != SourceMsvcPlans.end() &&
         Plan->second.CatchReturns.count(Value);
}

bool MedLLVMEmitter::isSourceMsvcContinuationValue(const MedVar &Value) const {
  if (!CurMedFunc || SourceMsvcPlans.empty())
    return false;
  const auto Plan = SourceMsvcPlans.find(CurMedFunc->Entry);
  if (Plan == SourceMsvcPlans.end() || Plan->second.CatchReturns.empty())
    return false;
  const std::optional<std::vector<va_t>> Constants =
      constantsReaching(*CurMedFunc, Value);
  return Constants && !Constants->empty() &&
         llvm::all_of(*Constants, [&](va_t Constant) {
           return Plan->second.CatchReturns.count(Constant);
         });
}

void MedLLVMEmitter::finalizeSourceMsvcCxx() {
  // A function whose lowering the IR refused takes the others of its
  // FuncInfo with it: they keep their readable form, saying why.
  if (!SourceMsvcPoisoned.empty())
    for (const auto &[Entry, Plan] : SourceMsvcPlans)
      if (const auto Poisoned = SourceMsvcPoisoned.find(Plan.NativeFuncInfoVA);
          Poisoned != SourceMsvcPoisoned.end())
        if (const auto Body = SourceMsvcBodies.find(Entry);
            Body != SourceMsvcBodies.end())
          if (llvm::Function *Function = declareFunc(*Body->second);
              Function &&
              !Function->hasFnAttribute(windows_eh_md::MsvcSourceRefusal))
            Function->addFnAttr(windows_eh_md::MsvcSourceRefusal,
                                Poisoned->second);
  SourceMsvcBodies.clear();
}

} // namespace neverd
