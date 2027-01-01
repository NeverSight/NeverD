//===- SEHHandlerResume.cpp - Where a __finally resumes its parent --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SEHHandlerResume.h"

#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"

#include <vector>

namespace neverd::med_llvm_eh {
namespace {

/// The function of \p Table that the code at \p Address belongs to, whichever
/// part of it that is.
const ExceptionFunction *owner(const ExceptionInfo &Table, va_t Address) {
  const ExceptionFunction *Function = Table.findFunction(Address);
  if (Function && Function->PrimaryFunctionIndex &&
      *Function->PrimaryFunctionIndex < Table.Functions.size())
    Function = &Table.Functions[*Function->PrimaryFunctionIndex];
  return Function;
}

/// Whether the code at \p Entry ends a scope of \p Function, or one of the
/// termination handlers that do.
bool endsScopeOf(const BinaryImage &Image, const ExceptionFunction &Function,
                 va_t Entry) {
  const ExceptionInfo &Table = Image.ExceptionMetadata;
  std::set<const ExceptionFunction *> Seen;
  std::vector<const ExceptionFunction *> Work{&Function};
  while (!Work.empty()) {
    const ExceptionFunction *At = Work.back();
    Work.pop_back();
    if (!At || !At->SEH || !Seen.insert(At).second)
      continue;
    for (const SEHScopeRecord &Scope : At->SEH->Scopes) {
      if (Scope.Kind != SEHScopeKind::Finally)
        continue;
      if (Scope.FilterOrFinallyVA == Entry)
        return true;
      Work.push_back(owner(Table, Scope.FilterOrFinallyVA));
    }
  }
  // The optimizer can inline the normal exit and leave a never-dispatched
  // handler in the table. Its local unwind still names this parent when
  // the outlined body is translated on its own.
  return coff_loader::isEmptySEHFinally(Image, Function, Entry);
}

} // namespace

std::optional<va_t> sehHandlerResume(const BinaryImage &Image,
                                     const MedFunc &Handler,
                                     const MedBlock &Block, size_t OpIdx) {
  const MedOp &Op = Block.Ops[OpIdx];
  if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
      Image.Format != BinaryFormat::COFF ||
      !isLowSEHLocalUnwindCallee(Image, Op.Inputs[0].ConstVal))
    return std::nullopt;
  // The routine takes the frame and the address, which its block writes
  // (settleLocalUnwindCalls).
  const MedCallInfo *Call = Handler.findCall(Block.Id, static_cast<int>(OpIdx));
  if (!Call || Call->Args.size() < 2)
    return std::nullopt;
  MedVar Address = Call->Args[1];
  for (const MedOp &Write :
       llvm::reverse(llvm::ArrayRef(Block.Ops).take_front(OpIdx)))
    if (!Address.isConst() && Write.Output == Address) {
      if (Write.Opcode != NdOp::COPY || Write.NumInputs != 1)
        return std::nullopt;
      Address = Write.Inputs[0];
    }
  if (!Address.isConst())
    return std::nullopt;
  const va_t Target =
      normalizeCodeAddress(Address.ConstVal, Image.Arch, Image.Mode);
  const ExceptionInfo &Table = Image.ExceptionMetadata;
  const ExceptionFunction *Parent = owner(Table, Target);
  if (!Parent || !Parent->SEH || !Parent->ownsCode(Target) ||
      Parent->ownsCode(Handler.Entry) ||
      !endsScopeOf(Image, *Parent, Handler.Entry))
    return std::nullopt;
  return Target;
}

std::set<va_t>
sehHandlerResumes(const BinaryImage &Image, const MedFunc &Handler,
                  const std::map<va_t, const MedFunc *> &Bodies) {
  std::set<va_t> Targets;
  if (Image.Format != BinaryFormat::COFF)
    return Targets;
  std::set<const MedFunc *> Seen;
  std::vector<const MedFunc *> Work{&Handler};
  while (!Work.empty()) {
    const MedFunc *At = Work.back();
    Work.pop_back();
    if (!Seen.insert(At).second)
      continue;
    for (const MedBlock &Block : At->Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I)
        if (const auto Target = sehHandlerResume(Image, *At, Block, I))
          Targets.insert(*Target);
    if (At->ExceptionMetadata && At->ExceptionMetadata->SEH)
      for (const SEHScopeRecord &Scope : At->ExceptionMetadata->SEH->Scopes)
        if (Scope.Kind == SEHScopeKind::Finally)
          if (const auto Nested = Bodies.find(Scope.FilterOrFinallyVA);
              Nested != Bodies.end())
            Work.push_back(Nested->second);
  }
  // A nested handler's unwind into the handler itself, or into one between,
  // ends there.
  const ExceptionInfo &Table = Image.ExceptionMetadata;
  std::erase_if(Targets, [&](va_t Target) {
    const ExceptionFunction *Parent = owner(Table, Target);
    return !Parent || Parent->ownsCode(Handler.Entry) ||
           !endsScopeOf(Image, *Parent, Handler.Entry);
  });
  return Targets;
}

llvm::ReturnInst *returnHandlerResume(llvm::IRBuilderBase &Builder,
                                      va_t Target) {
  llvm::LLVMContext &Ctx = Builder.getContext();
  auto *Return = Builder.CreateRet(llvm::ConstantInt::get(
      Builder.GetInsertBlock()->getParent()->getReturnType(), Target));
  Return->setMetadata(
      windows_eh_md::HandlerResume,
      llvm::MDTuple::get(Ctx,
                         {llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                             llvm::Type::getInt64Ty(Ctx), Target))}));
  return Return;
}

} // namespace neverd::med_llvm_eh
