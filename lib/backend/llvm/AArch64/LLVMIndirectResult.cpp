//===- LLVMIndirectResult.cpp - AArch64 result storage in X8 --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"

#include <string>
#include <vector>

namespace neverd {

namespace {

bool integerClass(const llvm::Type *T) {
  return (T->isIntegerTy() && T->getIntegerBitWidth() <= 64) ||
         T->isPointerTy();
}

bool vectorClass(const llvm::Type *T) {
  return T->isFloatingPointTy() ||
         (T->isVectorTy() && T->getPrimitiveSizeInBits() <= 128);
}

std::string why(const llvm::Twine &What) {
  return ("AArch64 result storage in X8 has no C form: " + What).str();
}

} // namespace

std::vector<AArch64IndirectResultRefusal>
stateAArch64IndirectResults(llvm::Module &M) {
  // The integer registers a call passes its arguments in.
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::AArch64);
  const size_t IntegerArgumentRegisters = TRI.IntParamRegs.size();
  llvm::LLVMContext &Context = M.getContext();
  std::vector<AArch64IndirectResultRefusal> Refusals;

  // Each function that takes the storage: a native entry under its name.
  std::vector<llvm::Function *> Bodies;
  for (llvm::Function &F : M)
    if (!F.isDeclaration() && F.hasFnAttribute(kAArch64IndirectResultParam))
      Bodies.push_back(&F);
  for (llvm::Function *Body : Bodies) {
    unsigned Index = 0;
    if (Body->getFnAttribute(kAArch64IndirectResultParam)
            .getValueAsString()
            .getAsInteger(10, Index) ||
        Index >= Body->arg_size() ||
        !integerClass(Body->getArg(Index)->getType())) {
      Body->removeFnAttr(kAArch64IndirectResultParam);
      Refusals.push_back(
          {Body->getName().str(), why("its storage parameter is no pointer")});
      continue;
    }
    // The register the body takes it in: the integer registers before it.
    unsigned Register = 0;
    bool Plain = true;
    for (unsigned I = 0; I < Index; ++I) {
      const llvm::Type *T = Body->getArg(I)->getType();
      if (integerClass(T))
        ++Register;
      else if (T->isIntegerTy(128))
        // An even pair: AAPCS64 rounds the register number up.
        Register = (Register + 1) / 2 * 2 + 2;
      else if (!vectorClass(T))
        Plain = false;
    }
    if (!Plain) {
      Body->removeFnAttr(kAArch64IndirectResultParam);
      Refusals.push_back({Body->getName().str(),
                          why("it takes a record or a vector wider than its "
                              "registers before the storage")});
      continue;
    }
    if (Register >= IntegerArgumentRegisters) {
      Body->removeFnAttr(kAArch64IndirectResultParam);
      Refusals.push_back(
          {Body->getName().str(),
           why("it takes the storage after eight integer parameters")});
      continue;
    }
    auto *Entry =
        llvm::Function::Create(Body->getFunctionType(), Body->getLinkage(),
                               Body->getAddressSpace(), "", &M);
    Entry->setVisibility(Body->getVisibility());
    Entry->setDSOLocal(Body->isDSOLocal());
    Entry->setCallingConv(Body->getCallingConv());
    Entry->takeName(Body);
    Body->setName(kAArch64IndirectResultBodyPrefix + Entry->getName());
    Body->setLinkage(llvm::GlobalValue::ExternalLinkage);
    Body->removeFnAttr(kAArch64IndirectResultParam);
    Body->addFnAttr(LLVMSourceBody);
    Entry->addFnAttr(llvm::Attribute::Naked);
    Entry->addFnAttr(llvm::Attribute::NoInline);
    Entry->addFnAttr(kAArch64IndirectResultEntry,
                     std::to_string(Register) + ":" + Body->getName().str());
    llvm::IRBuilder<>(llvm::BasicBlock::Create(Context, "entry", Entry))
        .CreateUnreachable();
    // The entry is the function the image's address names now.
    if (auto VA = rewrite_source::getOriginalVA(*Body); !VA) {
      llvm::consumeError(VA.takeError());
    } else if (*VA) {
      rewrite_source::setOriginalVA(*Entry, **VA);
      Body->setMetadata(rewrite_source::FunctionAttachment, nullptr);
    }
    // Direct calls keep the body; every other use, a stored address or a
    // passed one, names the entry. An interior label stays the body's.
    Body->replaceUsesWithIf(Entry, [&](llvm::Use &Use) {
      if (llvm::isa<llvm::BlockAddress>(Use.getUser()))
        return false;
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(Use.getUser()))
        return !Call->isCallee(&Use);
      return true;
    });
  }
  return Refusals;
}

} // namespace neverd
