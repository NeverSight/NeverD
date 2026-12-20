//===- LLVMCItaniumExceptions.cpp - Landing pads as C calls --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// C has no invoke and no landing pad. The personality routine of a C++
/// function decides, for the call that raised, whether the landing pad that
/// call names takes the exception, and with which selector; the unwinder then
/// enters the pad with the exception object. Translated C makes such a call
/// through neverd_eh_invoke (resources/c-support/neverd_eh.h), whose frame
/// answers for that pad with __gxx_personality_v0's rules and returns nonzero
/// with what the pad receives when it takes the exception. This rewrites the
/// private source clone to do so, so that each transition is a call, a load or
/// a branch the C printer already prints.
//===----------------------------------------------------------------------===//

#include "LLVMCItaniumExceptions.h"

#include "../../CExceptionSupport.h"
#include "../../DmdInvoke.h"

#include "neverd/backend/DmdCallSites.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LanguageRuntime.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/Error.h"

#include <cctype>
#include <map>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::llvmc {
namespace {

// The values neverd_eh.h gives them.
constexpr uint64_t GxxPersonalityV0 = 1; // NEVERD_EH_GXX_PERSONALITY_V0
constexpr uint64_t GccPersonalityV0 = 2; // NEVERD_EH_GCC_PERSONALITY_V0
constexpr uint64_t RustPersonality = 3;  // NEVERD_EH_RUST_PERSONALITY
constexpr uint64_t CatchClause = 1;      // NEVERD_EH_CATCH
constexpr uint64_t FilterClause = 2;     // NEVERD_EH_FILTER
constexpr uint64_t TerminateClause = 3;  // NEVERD_EH_TERMINATE
constexpr llvm::StringLiteral DmdFrameAttribute("neverd.llvmc.dmd.frame");

/// One catch clause as the support routine tests it.
struct Clause {
  /// The descriptor's symbol; empty for a catch of any exception.
  std::string Symbol;
  /// What the personality delivers as the selector when it takes it.
  uint64_t Filter = 0;
  /// NEVERD_EH_CATCH, or a Rust pad's NEVERD_EH_FILTER.
  uint64_t Kind = CatchClause;
  bool operator<(const Clause &Other) const {
    return std::tie(Symbol, Filter, Kind) <
           std::tie(Other.Symbol, Other.Filter, Other.Kind);
  }
};

/// A landing pad's clauses, in the order its action chain tests them.
struct PadPlan {
  std::vector<Clause> Clauses;
  bool Cleanup = false;
  bool operator<(const PadPlan &Other) const {
    return std::tie(Clauses, Cleanup) < std::tie(Other.Clauses, Other.Cleanup);
  }
};

std::optional<DmdCallSites> dmdSitesOf(const llvm::Function &F,
                                       const BinaryImage *Image,
                                       std::string &Why) {
  auto Address = rewrite_source::getOriginalVA(F);
  if (!Address) {
    llvm::consumeError(Address.takeError());
    Why = "the DMD function has no unique entry";
    return std::nullopt;
  }
  if (!*Address || !Image || Image->Arch != Arch::X64 ||
      Image->abiFormat() != BinaryFormat::ELF) {
    Why = "the DMD function requires an original x86-64 ELF image";
    return std::nullopt;
  }
  const auto *EH = Image->ExceptionMetadata.findFunctionEntry(**Address);
  if (!EH || EH->CodeRange.Begin != **Address) {
    Why = "the DMD function has no matching image record";
    return std::nullopt;
  }
  return DmdCallSites::read(*EH, Why);
}

/// A cleanup does not say which outer handler the search must see. Bind
/// it to the original instruction and check the immediate pad as well.
std::optional<unsigned> dmdScopeOf(const DmdCallSites &Sites,
                                   const llvm::InvokeInst &Call,
                                   const PadPlan &Pad) {
  const auto *MD = Call.getMetadata(language_eh_md::DmdCallAttachment);
  if (!MD || MD->getNumOperands() != 3)
    return std::nullopt;
  uint64_t Values[3];
  for (unsigned I = 0; I != 3; ++I) {
    const auto *V = llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>(
        MD->getOperand(I));
    if (!V || V->getBitWidth() != 64)
      return std::nullopt;
    Values[I] = V->getZExtValue();
  }
  const auto Index = Sites.scopeAt(Values[1]);
  if (Values[0] != Sites.Entry || !Index || !*Index)
    return std::nullopt;
  const auto &S = Sites.Scopes[*Index];
  if (Values[2] != S.Site->LandingPadVA || Pad.Cleanup != S.Filters.empty() ||
      Pad.Clauses.size() != S.Filters.size())
    return std::nullopt;
  for (size_t I = 0; I != S.Filters.size(); ++I)
    if (Pad.Clauses[I].Filter != S.Filters[I] ||
        Pad.Clauses[I].Symbol != Sites.Classes.at(S.Filters[I]))
      return std::nullopt;
  return Index;
}

/// The image address \p Value designates where it is image data the lifter
/// named by address: a `__nd_data_<VA>` or `__nd_codeptr_<VA>` global (the
/// image's storage is `__nd_data_<base>.image`), or a constant offset into
/// one.
std::optional<uint64_t> imageAddressOf(const llvm::Constant *Value) {
  uint64_t Offset = 0;
  if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(Value)) {
    const auto *Base = llvm::dyn_cast<llvm::GlobalValue>(
        GEP->getPointerOperand()->stripPointerCasts());
    if (!Base || !Base->getParent())
      return std::nullopt;
    const llvm::DataLayout &Layout = Base->getParent()->getDataLayout();
    llvm::APInt Bytes(Layout.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (!GEP->accumulateConstantOffset(Layout, Bytes))
      return std::nullopt;
    Offset = Bytes.getZExtValue();
    Value = Base;
  }
  const auto *Global =
      llvm::dyn_cast<llvm::GlobalValue>(Value->stripPointerCasts());
  if (!Global)
    return std::nullopt;
  if (const auto Base = parseNdDataSymbol(Global->getName()))
    return *Base + Offset;
  if (const auto Base = parseNdCodePtrSymbol(Global->getName()))
    return *Base + Offset;
  return std::nullopt;
}

/// The profile of the support routine that follows \p Function's
/// personality in C built for \p Target in \p Format
/// (cExceptionPersonalityProfile), or 0 for one it has none for.
uint64_t personalityProfile(const llvm::Function &Function, Arch Target,
                            BinaryFormat Format) {
  const auto *Personality = llvm::dyn_cast<llvm::Function>(
      Function.getPersonalityFn()->stripPointerCasts());
  if (!Personality)
    return 0;
  return static_cast<uint64_t>(cExceptionPersonalityProfile(
      classifyPersonalityName(Personality->getName()), Target, Format));
}

/// \p Value as \p Type: a pointer and an integer convert by value, integers
/// of other widths by truncation or zero extension.
llvm::Value *convert(llvm::IRBuilder<> &Builder, llvm::Value *Value,
                     llvm::Type *Type) {
  llvm::Type *From = Value->getType();
  if (From == Type)
    return Value;
  if (From->isPointerTy() && Type->isIntegerTy())
    return Builder.CreatePtrToInt(Value, Type);
  if (From->isIntegerTy() && Type->isPointerTy())
    return Builder.CreateIntToPtr(Value, Type);
  if (From->isIntegerTy() && Type->isIntegerTy())
    return Builder.CreateZExtOrTrunc(Value, Type);
  return nullptr;
}

/// Whether \p Value is computed from constants alone, by casts and address
/// arithmetic, so that the thunk can compute it again: a string's address
/// the lifter spells `inttoptr (ptrtoint ...)` is one.
bool constantComputation(const llvm::Value *Value, unsigned Depth = 0) {
  if (llvm::isa<llvm::Constant>(Value))
    return true;
  const auto *Inst = llvm::dyn_cast<llvm::Instruction>(Value);
  if (!Inst || Depth > 8 ||
      !(llvm::isa<llvm::CastInst>(Inst) ||
        llvm::isa<llvm::GetElementPtrInst>(Inst)))
    return false;
  return llvm::all_of(Inst->operands(), [&](const llvm::Use &Operand) {
    return constantComputation(Operand.get(), Depth + 1);
  });
}

/// \p Value computed again before \p Builder's insertion point.
llvm::Value *computeAgain(llvm::IRBuilder<> &Builder, llvm::Value *Value) {
  auto *Inst = llvm::dyn_cast<llvm::Instruction>(Value);
  if (!Inst)
    return Value;
  llvm::Instruction *Copy = Inst->clone();
  for (llvm::Use &Operand : Copy->operands())
    Operand.set(computeAgain(Builder, Operand.get()));
  Builder.Insert(Copy, Inst->getName());
  return Copy;
}

/// The name a pad's descriptor takes after its landing block.
std::string padName(const llvm::BasicBlock &Block, unsigned Index) {
  std::string Name;
  for (char C : Block.getName())
    Name += (std::isalnum(static_cast<unsigned char>(C)) ? C : '_');
  if (Name.empty())
    Name = "eh_pad_" + std::to_string(Index);
  return Name;
}

} // namespace

ItaniumLowering lowerItaniumExceptions(llvm::Function &Function, Arch Target,
                                       BinaryFormat Format, std::string &Why,
                                       const BinaryImage *Image) {
  // Only landing pads the lifter recovered from a call-site table: its type
  // entries say what each clause takes and delivers.
  if (Function.isDeclaration() || !Function.hasPersonalityFn() ||
      !personalityProfile(Function, Target, Format) ||
      !Function.getMetadata(language_eh_md::ItaniumAttachment))
    return ItaniumLowering::None;
  const uint64_t Profile = personalityProfile(Function, Target, Format);
  std::vector<llvm::InvokeInst *> Invokes;
  std::vector<llvm::LandingPadInst *> Pads;
  std::vector<llvm::ResumeInst *> Resumes;
  // The calls an exception ends the program at (emitNativeItaniumEH).
  std::vector<llvm::CallInst *> Terminating;
  for (llvm::BasicBlock &Block : Function)
    for (llvm::Instruction &Instruction : Block) {
      if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(&Instruction))
        Invokes.push_back(Invoke);
      else if (auto *Pad = llvm::dyn_cast<llvm::LandingPadInst>(&Instruction))
        Pads.push_back(Pad);
      else if (auto *Resume = llvm::dyn_cast<llvm::ResumeInst>(&Instruction))
        Resumes.push_back(Resume);
      else if (Instruction.isEHPad())
        return ItaniumLowering::None;
      else if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction);
               Call &&
               Call->getMetadata(language_eh_md::ItaniumTerminateAttachment))
        Terminating.push_back(Call);
    }
  if (Invokes.empty() && Pads.empty() && Resumes.empty() && Terminating.empty())
    return ItaniumLowering::None;
  auto Refuse = [&](std::string Reason) {
    Why = std::move(Reason);
    return ItaniumLowering::Refused;
  };
  if (!Terminating.empty() && Profile != GxxPersonalityV0)
    return Refuse("a call outside the call-site table ends the program under "
                  "a personality the support routine does not follow there");

  std::optional<DmdCallSites> Dmd;
  std::map<const llvm::InvokeInst *, unsigned> DmdScopes;
  if (Profile == kDmdNativeProfile) {
    Dmd = dmdSitesOf(Function, Image, Why);
    if (!Dmd)
      return ItaniumLowering::Refused;
    if (Invokes.empty())
      return Refuse("the DMD frame has no protected call");
  }

  // The type entries the catch clauses name, by the constant a clause
  // names, else by the image address that constant designates.
  std::map<const llvm::Constant *, Clause> Types;
  std::map<uint64_t, Clause> TypesAt;
  if (const llvm::MDNode *Table =
          Function.getMetadata(language_eh_md::ItaniumTypesAttachment)) {
    for (const llvm::MDOperand &Operand : Table->operands()) {
      const auto *Entry = llvm::dyn_cast<llvm::MDNode>(Operand.get());
      if (!Entry ||
          (Entry->getNumOperands() != 3 && Entry->getNumOperands() != 4))
        return Refuse("malformed landing pad type table");
      const auto *Constant = llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(
          Entry->getOperand(0).get());
      const auto *Filter =
          llvm::mdconst::dyn_extract<llvm::ConstantInt>(Entry->getOperand(1));
      const auto *Symbol =
          llvm::dyn_cast_or_null<llvm::MDString>(Entry->getOperand(2).get());
      const auto *Address =
          Entry->getNumOperands() == 4
              ? llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>(
                    Entry->getOperand(3))
              : nullptr;
      if (!Filter || !Symbol || Filter->isZero() || Filter->isNegative() ||
          (!Constant && (!Address || Address->isZero())))
        return Refuse("malformed landing pad type table");
      Clause Value{Symbol->getString().str(), Filter->getZExtValue()};
      if (Constant &&
          !Types.emplace(Constant->getValue()->stripPointerCasts(), Value)
               .second)
        return Refuse("two type entries name one catch clause");
      if (Address && !Address->isZero() &&
          !TypesAt.emplace(Address->getZExtValue(), Value).second)
        return Refuse("two type entries name one catch clause");
    }
  }
  // The type entry of a clause naming \p Type.
  const auto TypeOf = [&](const llvm::Constant *Type) -> const Clause * {
    Type = Type->stripPointerCasts();
    if (auto It = Types.find(Type); It != Types.end())
      return &It->second;
    if (const auto Address = imageAddressOf(Type))
      if (auto It = TypesAt.find(*Address); It != TypesAt.end())
        return &It->second;
    return nullptr;
  };

  const llvm::DataLayout &Layout = Function.getParent()->getDataLayout();
  llvm::LLVMContext &Context = Function.getContext();
  llvm::Module &Module = *Function.getParent();
  llvm::Type *Pointer = llvm::PointerType::getUnqual(Context);
  llvm::IntegerType *Word = Layout.getIntPtrType(Context);

  std::map<const llvm::LandingPadInst *, PadPlan> Plans;
  for (llvm::LandingPadInst *Pad : Pads) {
    PadPlan Plan;
    if (Dmd) {
      const auto *Ty = llvm::dyn_cast<llvm::StructType>(Pad->getType());
      if (!Ty || Ty->getNumElements() != 3 ||
          !Ty->getElementType(0)->isPointerTy() ||
          !Ty->getElementType(1)->isIntegerTy(32) ||
          !Ty->getElementType(2)->isIntegerTy(32))
        return Refuse("a DMD landing pad has no scope result");
    }
    Plan.Cleanup = Pad->isCleanup();
    // __gcc_personality_v0 reads no action: it enters every pad as a cleanup,
    // a catch of any exception too, which clang gives a cleanup's own calls.
    if (Profile == GccPersonalityV0) {
      Plan.Cleanup = true;
      Plans.emplace(Pad, std::move(Plan));
      continue;
    }
    // rust_eh_personality reads a chain's first action alone: a catch takes
    // every exception, and either way the pad receives selector 0. The lifted
    // pad states that action only (emitNativeItaniumEH), so it never both
    // cleans up and catches. A filter of none, which rustc gives a cleanup's
    // own calls, takes every exception but a forced unwind.
    if (Profile == RustPersonality) {
      if (Pad->getNumClauses() > 1)
        return Refuse("a Rust landing pad has more than one clause");
      if (Pad->getNumClauses() && Pad->isCleanup())
        return Refuse("a Rust landing pad both cleans up and catches");
      if (Pad->getNumClauses()) {
        const bool Filter = Pad->isFilter(0);
        const auto *List =
            llvm::dyn_cast<llvm::ArrayType>(Pad->getClause(0)->getType());
        if (Filter ? !List || List->getNumElements()
                   : !llvm::isa<llvm::ConstantPointerNull>(Pad->getClause(0)))
          return Refuse("a Rust landing pad names a type");
        Plan.Clauses.push_back(
            {std::string(), 0, Filter ? FilterClause : CatchClause});
      }
      Plans.emplace(Pad, std::move(Plan));
      continue;
    }
    for (unsigned I = 0; I < Pad->getNumClauses(); ++I) {
      if (Pad->isFilter(I))
        return Refuse("a landing pad has an exception specification");
      const Clause *Type = TypeOf(Pad->getClause(I));
      if (!Type)
        return Refuse("a catch clause names no type entry");
      if (Type->Symbol.empty() &&
          !llvm::isa<llvm::ConstantPointerNull>(Pad->getClause(I)))
        return Refuse("a catch type has no symbol for its descriptor");
      Plan.Clauses.push_back(*Type);
    }
    if (Plan.Clauses.empty() && !Plan.Cleanup)
      return Refuse("a landing pad takes no exception");
    for (const Clause &Taken : Plan.Clauses)
      if (const llvm::GlobalValue *Existing =
              Taken.Symbol.empty() ? nullptr
                                   : Module.getNamedValue(Taken.Symbol);
          Existing && !llvm::isa<llvm::GlobalVariable>(Existing))
        return Refuse("a catch type's symbol names a function");
    Plans.emplace(Pad, std::move(Plan));
  }
  for (llvm::InvokeInst *Invoke : Invokes) {
    if (llvm::isa<llvm::InlineAsm>(Invoke->getCalledOperand()))
      return Refuse("an invoke of inline assembly");
    if (Invoke->hasOperandBundles())
      return Refuse("an invoke with operand bundles");
    if (!Invoke->getUnwindDest()->isLandingPad())
      return Refuse("an invoke unwinds to no landing pad");
    if (Dmd) {
      const auto *Pad = Invoke->getUnwindDest()->getLandingPadInst();
      const auto Index = dmdScopeOf(*Dmd, *Invoke, Plans.at(Pad));
      if (!Index)
        return Refuse("a DMD invoke no longer matches its call site");
      DmdScopes.emplace(Invoke, *Index);
    }
    for (unsigned I = 0; I < Invoke->arg_size(); ++I)
      if (Invoke->isInAllocaArgument(I) ||
          Invoke->paramHasAttr(I, llvm::Attribute::Preallocated))
        return Refuse("an invoke passes an argument in its caller's frame");
  }
  for (llvm::CallInst *Call : Terminating) {
    if (llvm::isa<llvm::InlineAsm>(Call->getCalledOperand()))
      return Refuse("a call of inline assembly may unwind");
    if (Call->hasOperandBundles() || Call->isMustTailCall())
      return Refuse("a call that may unwind cannot be made from a thunk");
    for (unsigned I = 0; I < Call->arg_size(); ++I)
      if (Call->isInAllocaArgument(I) ||
          Call->paramHasAttr(I, llvm::Attribute::Preallocated))
        return Refuse("a call passes an argument in its caller's frame");
  }
  for (llvm::ResumeInst *Resume : Resumes)
    if (!llvm::isa<llvm::StructType>(Resume->getValue()->getType()))
      return Refuse("a resume of an unexpected value");
  // The calls that resume an unwind through the support library where the
  // unwinder resumes from the frame it entered the pad in (ARM's EHABI).
  std::vector<std::pair<llvm::CallInst *, llvm::StringRef>> Resuming;
  for (llvm::Instruction &I : llvm::instructions(Function))
    if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&I))
      if (const llvm::Function *Callee = Call->getCalledFunction())
        if (const char *Routine =
                cExceptionResumeRoutine(Target, Format, Callee->getName())) {
          if (Call->arg_size() !=
              (llvm::StringRef(Routine) == "neverd_eh_resume" ? 1u : 0u))
            return Refuse("a resumption of the unwind passes another "
                          "argument count");
          Resuming.emplace_back(Call, Routine);
        }
  const std::string InvokeName =
      Dmd ? dmdInvokeName(Dmd->Entry) : ItaniumInvokeRoutine.str();
  if (const llvm::GlobalValue *Existing = Module.getNamedValue(InvokeName);
      Existing && (Dmd || !llvm::isa<llvm::Function>(Existing)))
    return Refuse("the support routine's name is taken");
  // A resume calls _Unwind_Resume as the module already declares it.
  if (const llvm::GlobalValue *Existing =
          Module.getNamedValue("_Unwind_Resume");
      Existing && !Resumes.empty()) {
    const auto *Declared = llvm::dyn_cast<llvm::Function>(Existing);
    if (!Declared || Declared->getFunctionType()->getNumParams() != 1 ||
        !(Declared->getFunctionType()->getParamType(0)->isPointerTy() ||
          Declared->getFunctionType()->getParamType(0)->isIntegerTy()))
      return Refuse("_Unwind_Resume is declared with another type");
  }

  // Commit. Everything below is total for the plans made above.
  llvm::StructType *ClauseType =
      llvm::StructType::getTypeByName(Context, "neverd_eh_clause");
  if (!ClauseType)
    ClauseType = llvm::StructType::create(Context, {Word, Pointer, Word},
                                          "neverd_eh_clause");
  llvm::StructType *PadType =
      llvm::StructType::getTypeByName(Context, "neverd_eh_pad");
  if (!PadType)
    PadType = llvm::StructType::create(Context, {Word, Pointer, Word, Word},
                                       "neverd_eh_pad");
  llvm::Type *PadArgument = Dmd ? llvm::Type::getInt32Ty(Context) : Pointer;
  llvm::FunctionCallee Invoker = Module.getOrInsertFunction(
      InvokeName,
      llvm::FunctionType::get(llvm::Type::getInt32Ty(Context),
                              {Pointer, Pointer, PadArgument, Pointer, Pointer},
                              false));
  if (Dmd)
    Function.addFnAttr(DmdFrameAttribute);

  llvm::BasicBlock &Entry = Function.getEntryBlock();
  llvm::IRBuilder<> Allocas(&Entry, Entry.getFirstInsertionPt());
  llvm::AllocaInst *ExceptionSlot =
      Allocas.CreateAlloca(Pointer, nullptr, "eh_exception");
  llvm::AllocaInst *SelectorSlot =
      Allocas.CreateAlloca(Word, nullptr, "eh_selector");
  llvm::AllocaInst *ScopeSlot =
      Dmd ? Allocas.CreateAlloca(Allocas.getInt32Ty(), nullptr, "eh_scope")
          : nullptr;
  // The entry block's first instruction can be an invoke this replaces:
  // the other allocations go before one that stays.
  Allocas.SetInsertPoint(ExceptionSlot);

  // The descriptors are writable storage nothing writes: C passes their
  // addresses to the routine's `void *` parameters, which a constant would
  // make it warn about.
  std::map<PadPlan, llvm::GlobalVariable *> Descriptors;
  auto Descriptor = [&](const llvm::LandingPadInst *Pad) {
    const PadPlan &Plan = Plans.at(Pad);
    if (auto It = Descriptors.find(Plan); It != Descriptors.end())
      return It->second;
    const std::string Name = padName(*Pad->getParent(), Descriptors.size());
    llvm::Constant *ClauseArray =
        llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(Pointer));
    if (!Plan.Clauses.empty()) {
      llvm::SmallVector<llvm::Constant *, 4> Elements;
      for (const Clause &Taken : Plan.Clauses) {
        llvm::Constant *Type = llvm::ConstantPointerNull::get(
            llvm::cast<llvm::PointerType>(Pointer));
        if (!Taken.Symbol.empty())
          Type = llvm::cast<llvm::Constant>(Module.getOrInsertGlobal(
              Taken.Symbol, llvm::Type::getInt8Ty(Context)));
        Elements.push_back(llvm::ConstantStruct::get(
            ClauseType, {llvm::ConstantInt::get(Word, Taken.Kind), Type,
                         llvm::ConstantInt::get(Word, Taken.Filter)}));
      }
      auto *ArrayType = llvm::ArrayType::get(ClauseType, Elements.size());
      ClauseArray = new llvm::GlobalVariable(
          Module, ArrayType, /*isConstant=*/false,
          llvm::GlobalValue::InternalLinkage,
          llvm::ConstantArray::get(ArrayType, Elements), Name + "_clauses");
    }
    auto *Global = new llvm::GlobalVariable(
        Module, PadType, /*isConstant=*/false,
        llvm::GlobalValue::InternalLinkage,
        llvm::ConstantStruct::get(
            PadType, {llvm::ConstantInt::get(Word, Profile), ClauseArray,
                      llvm::ConstantInt::get(Word, Plan.Clauses.size()),
                      llvm::ConstantInt::get(Word, Plan.Cleanup ? 1 : 0)}),
        Name);
    Descriptors.emplace(Plan, Global);
    return Global;
  };

  // The descriptor of a pad that ends the program, made once.
  llvm::GlobalVariable *TerminateDescriptor = nullptr;
  auto Terminate = [&]() {
    if (TerminateDescriptor)
      return TerminateDescriptor;
    auto *ArrayType = llvm::ArrayType::get(ClauseType, 1);
    auto *Clauses = new llvm::GlobalVariable(
        Module, ArrayType, /*isConstant=*/false,
        llvm::GlobalValue::InternalLinkage,
        llvm::ConstantArray::get(
            ArrayType,
            {llvm::ConstantStruct::get(
                ClauseType, {llvm::ConstantInt::get(Word, TerminateClause),
                             llvm::ConstantPointerNull::get(
                                 llvm::cast<llvm::PointerType>(Pointer)),
                             llvm::ConstantInt::get(Word, 0)})}),
        Function.getName() + "_eh_terminate_clauses");
    TerminateDescriptor = new llvm::GlobalVariable(
        Module, PadType, /*isConstant=*/false,
        llvm::GlobalValue::InternalLinkage,
        llvm::ConstantStruct::get(PadType,
                                  {llvm::ConstantInt::get(Word, Profile),
                                   Clauses, llvm::ConstantInt::get(Word, 1),
                                   llvm::ConstantInt::get(Word, 0)}),
        Function.getName() + "_eh_terminate");
    return TerminateDescriptor;
  };

  // A call made through the support routine: a thunk makes the original call
  // from a record of its arguments that the caller fills where the call
  // stood, then calls the routine with the pad. What the call returns, the
  // thunk leaves in the record.
  struct BridgedCall {
    llvm::Value *Landed = nullptr;
    llvm::AllocaInst *Storage = nullptr;
    llvm::Type *Result = nullptr;
    uint64_t ResultOffset = 0;
  };
  unsigned Index = 0;
  auto Bridge = [&](llvm::CallBase &Original, llvm::Constant *Pad) {
    ++Index;
    const bool Indirect = !Original.getCalledFunction();
    llvm::Type *Result = Original.getType();
    // The record carries each argument that is not computed from constants
    // alone; one that is, as a string's address, means the same in the
    // thunk.
    llvm::SmallVector<llvm::Type *, 8> Fields;
    llvm::SmallVector<int, 8> FieldOf;
    for (llvm::Value *Argument : Original.args()) {
      const bool Inline = constantComputation(Argument);
      FieldOf.push_back(Inline ? -1 : static_cast<int>(Fields.size()));
      if (!Inline)
        Fields.push_back(Argument->getType());
    }
    const unsigned ResultField = Fields.size();
    if (!Result->isVoidTy())
      Fields.push_back(Result);
    const unsigned CalleeField = Fields.size();
    if (Indirect)
      Fields.push_back(Pointer);
    if (Fields.empty())
      Fields.push_back(llvm::Type::getInt8Ty(Context));
    const std::string Base =
        (Function.getName() + "_eh_call_" + llvm::Twine(Index)).str();
    // The record is bytes laid out as this structure would be: C reads and
    // writes each field at its offset, as it does the frame's bytes.
    const llvm::StructLayout *Record =
        Layout.getStructLayout(llvm::StructType::get(Context, Fields));
    auto FieldAt = [&](llvm::IRBuilder<> &Builder, llvm::Value *Base,
                       unsigned Field) {
      return Builder.CreateConstInBoundsGEP1_64(
          llvm::Type::getInt8Ty(Context), Base,
          Record->getElementOffset(Field));
    };

    // The thunk makes the original call from its context.
    auto *Thunk = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {Pointer},
                                false),
        llvm::GlobalValue::InternalLinkage, Base, Module);
    Thunk->addFnAttr(LLVMSourceBody);
    llvm::Argument *Frame = Thunk->getArg(0);
    Frame->setName("context");
    llvm::IRBuilder<> Body(llvm::BasicBlock::Create(Context, "entry", Thunk));
    llvm::SmallVector<llvm::Value *, 8> Passed;
    for (unsigned I = 0; I < Original.arg_size(); ++I)
      Passed.push_back(FieldOf[I] < 0
                           ? computeAgain(Body, Original.getArgOperand(I))
                           : Body.CreateLoad(Fields[FieldOf[I]],
                                             FieldAt(Body, Frame, FieldOf[I]),
                                             "argument" + llvm::Twine(I)));
    llvm::Value *Callee = Original.getCalledOperand();
    if (Indirect)
      Callee =
          Body.CreateLoad(Pointer, FieldAt(Body, Frame, CalleeField), "callee");
    llvm::CallInst *Call =
        Body.CreateCall(Original.getFunctionType(), Callee, Passed);
    Call->setCallingConv(Original.getCallingConv());
    Call->setAttributes(Original.getAttributes());
    Call->setDebugLoc(Original.getDebugLoc());
    if (!Result->isVoidTy())
      Body.CreateStore(Call, FieldAt(Body, Frame, ResultField));
    Body.CreateRetVoid();

    // The call site stores the arguments and calls through the support
    // routine.
    llvm::AllocaInst *Storage = Allocas.CreateAlloca(
        llvm::ArrayType::get(llvm::Type::getInt8Ty(Context),
                             Record->getSizeInBytes()),
        nullptr, Base + "_arguments");
    Storage->setAlignment(Record->getAlignment());
    llvm::IRBuilder<> Builder(&Original);
    for (unsigned I = 0; I < Original.arg_size(); ++I)
      if (FieldOf[I] >= 0)
        Builder.CreateStore(Original.getArgOperand(I),
                            FieldAt(Builder, Storage, FieldOf[I]));
    if (Indirect)
      Builder.CreateStore(Original.getCalledOperand(),
                          FieldAt(Builder, Storage, CalleeField));
    BridgedCall Out;
    Out.Landed = Builder.CreateCall(
        Invoker, {Thunk, Storage, Pad, ExceptionSlot, SelectorSlot},
        "eh_landed");
    Out.Storage = Storage;
    Out.Result = Result;
    Out.ResultOffset = Record->getElementOffset(ResultField);
    return Out;
  };
  // What the bridged call returned, read from its record.
  auto Returned = [&](llvm::IRBuilder<> &Builder, const BridgedCall &Call) {
    return Builder.CreateLoad(
        Call.Result,
        Builder.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(Context),
                                           Call.Storage, Call.ResultOffset));
  };

  for (llvm::InvokeInst *Invoke : Invokes) {
    llvm::BasicBlock *Site = Invoke->getParent();
    llvm::BasicBlock *Normal = Invoke->getNormalDest();
    llvm::BasicBlock *Landing = Invoke->getUnwindDest();
    llvm::Constant *Argument;
    if (Dmd)
      Argument = llvm::ConstantInt::get(llvm::Type::getInt32Ty(Context),
                                        DmdScopes.at(Invoke));
    else
      Argument = Descriptor(Landing->getLandingPadInst());
    const BridgedCall Call = Bridge(*Invoke, Argument);
    // A nonzero return enters the landing pad.
    llvm::IRBuilder<> Builder(Invoke);
    if (ScopeSlot)
      Builder.CreateStore(Call.Landed, ScopeSlot);
    auto *After = llvm::BasicBlock::Create(
        Context, Site->getName() + ".eh.returned", &Function, Normal);
    Builder.CreateCondBr(
        Builder.CreateICmpNE(Call.Landed,
                             llvm::ConstantInt::get(Call.Landed->getType(), 0)),
        Landing, After);
    llvm::IRBuilder<> Continue(After);
    if (!Call.Result->isVoidTy()) {
      llvm::Value *Value = Returned(Continue, Call);
      Value->takeName(Invoke);
      Invoke->replaceAllUsesWith(Value);
    }
    Continue.CreateBr(Normal);
    Normal->replacePhiUsesWith(Site, After);
    Invoke->eraseFromParent();
  }
  // The support routine ends the program when an exception reaches such a
  // call, and otherwise returns 0.
  for (llvm::CallInst *Original : Terminating) {
    const BridgedCall Call = Bridge(*Original, Terminate());
    if (!Call.Result->isVoidTy()) {
      llvm::IRBuilder<> Builder(Original);
      llvm::Value *Value = Returned(Builder, Call);
      Value->takeName(Original);
      Original->replaceAllUsesWith(Value);
    }
    Original->eraseFromParent();
  }

  for (llvm::LandingPadInst *Pad : Pads) {
    llvm::IRBuilder<> Builder(Pad);
    llvm::Value *Exception =
        Builder.CreateLoad(Pointer, ExceptionSlot, "eh_exception_value");
    llvm::Value *Selector = Builder.CreateLoad(Word, SelectorSlot);
    llvm::Value *Scope = ScopeSlot
                             ? Builder.CreateLoad(Builder.getInt32Ty(),
                                                  ScopeSlot, "eh_scope_value")
                             : nullptr;
    Selector = Builder.CreateZExtOrTrunc(
        Selector,
        llvm::cast<llvm::StructType>(Pad->getType())->getElementType(1),
        "eh_selector_value");
    llvm::SmallVector<llvm::User *, 4> Users(Pad->users());
    llvm::Value *Aggregate = nullptr;
    for (llvm::User *User : Users) {
      auto *Extract = llvm::dyn_cast<llvm::ExtractValueInst>(User);
      if (Extract && Extract->getNumIndices() == 1 &&
          Extract->getIndices()[0] <= (Scope ? 2u : 1u)) {
        const unsigned Index = Extract->getIndices()[0];
        llvm::Value *Field = Index == 0   ? Exception
                             : Index == 1 ? Selector
                                          : Scope;
        if (Field->getType() != Extract->getType())
          Field = convert(Builder, Field, Extract->getType());
        Extract->replaceAllUsesWith(Field);
        Extract->eraseFromParent();
        continue;
      }
      if (!Aggregate) {
        Aggregate = Builder.CreateInsertValue(
            llvm::PoisonValue::get(Pad->getType()),
            convert(Builder, Exception,
                    llvm::cast<llvm::StructType>(Pad->getType())
                        ->getElementType(0)),
            0);
        Aggregate = Builder.CreateInsertValue(Aggregate, Selector, 1);
        if (Scope)
          Aggregate = Builder.CreateInsertValue(Aggregate, Scope, 2);
      }
      User->replaceUsesOfWith(Pad, Aggregate);
    }
    Pad->eraseFromParent();
  }

  for (llvm::ResumeInst *Resume : Resumes) {
    llvm::IRBuilder<> Builder(Resume);
    llvm::Value *Exception = Builder.CreateExtractValue(Resume->getValue(), 0);
    llvm::Function *Unwind = Module.getFunction("_Unwind_Resume");
    if (!Unwind)
      Unwind = llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {Pointer},
                                  false),
          llvm::GlobalValue::ExternalLinkage, "_Unwind_Resume", Module);
    llvm::CallInst *Call = Builder.CreateCall(
        Unwind, {convert(Builder, Exception,
                         Unwind->getFunctionType()->getParamType(0))});
    Call->setDoesNotReturn();
    Builder.CreateUnreachable();
    Resume->eraseFromParent();
    if (const char *Routine =
            cExceptionResumeRoutine(Target, Format, "_Unwind_Resume"))
      Resuming.emplace_back(Call, Routine);
  }
  for (const auto &[Call, Routine] : Resuming) {
    llvm::IRBuilder<> Builder(Call);
    llvm::Type *Void = llvm::Type::getVoidTy(Context);
    llvm::CallInst *Replacement =
        Routine == "neverd_eh_resume"
            ? Builder.CreateCall(
                  Module.getOrInsertFunction(
                      Routine, llvm::FunctionType::get(Void, {Pointer}, false)),
                  {convert(Builder, Call->getArgOperand(0), Pointer)})
            : Builder.CreateCall(Module.getOrInsertFunction(
                  Routine, llvm::FunctionType::get(Void, {}, false)));
    Replacement->setDoesNotReturn();
    Call->eraseFromParent();
  }
  Function.setPersonalityFn(nullptr);
  return ItaniumLowering::Lowered;
}

void writeDmdFrame(const llvm::Function &Function, const BinaryImage *Image,
                   llvm::raw_ostream &OS) {
  if (!Function.hasFnAttribute(DmdFrameAttribute))
    return;
  std::string Why;
  const auto Sites = dmdSitesOf(Function, Image, Why);
  if (!Sites)
    throw std::runtime_error("DMD exception flow has no C form: " + Why);
  writeDmdInvoke(OS, *Sites);
}

std::string itaniumSupportGap(const llvm::Function &Function, Arch Target,
                              BinaryFormat Format) {
  if (Function.isDeclaration() || !Function.hasPersonalityFn())
    return {};
  const auto *Personality = llvm::dyn_cast<llvm::Function>(
      Function.getPersonalityFn()->stripPointerCasts());
  if (!Personality)
    return {};
  const bool HasPad = llvm::any_of(Function, [](const llvm::BasicBlock &Block) {
    return Block.isLandingPad();
  });
  if (!HasPad)
    return {};
  return cExceptionSupportGap(classifyPersonalityName(Personality->getName()),
                              Target, Format);
}

std::string itaniumUnloweredReason(const llvm::Function &Function) {
  const llvm::StringRef Why =
      Function.getFnAttribute(language_eh_md::ItaniumUnloweredAttribute)
          .getValueAsString();
  return Why.empty() ? ItaniumUnloweredReason.str() : Why.str();
}

} // namespace neverd::llvmc
