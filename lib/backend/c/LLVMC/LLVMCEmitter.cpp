//===- LLVMCEmitter.cpp - LLVM IR to C emitter ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Top-level orchestration for the LLVM-IR C emitter: include generation,
/// struct/global/forward-declaration emission, and per-function dispatch.
/// Function and instruction rendering live in LLVMCFuncWriter.cpp and
/// LLVMCStmtWriter.cpp; value/expression rendering lives in
/// LLVMCExprWriter.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"

#include "../../ELFLinkNames.h"
#include "../CCompilerRuntime.h"
#include "../CExceptionSupport.h"
#include "../CRecordCall.h"
#include "../CVariableName.h"
#include "../FloatConversion.h"
#include "../HeaderPrototype.h"
#include "../LibraryPrototype.h"
#include "../NativeIntegerTypes.h"
#include "../StdcallImportPops.h"
#include "../UnalignedMemory.h"
#include "../VariadicImportStub.h"
#include "../X86/Win32SSE2Math.h"
#include "../dialect/CSyntax.h"
#include "../pass/LLVMC/LLVMCBitTests.h"
#include "../pass/LLVMC/LLVMCCommonBranches.h"
#include "../pass/LLVMC/LLVMCItaniumExceptions.h"
#include "../pass/LLVMC/LLVMCLinkedObjects.h"
#include "../pass/LLVMC/LLVMCLoopPhases.h"
#include "../pass/LLVMC/LLVMCPadValueSlots.h"
#include "../pass/LLVMC/LLVMCScalarLoopRecovery.h"
#include "../render/X86/I386Regparm.h"
#include "../render/X86/I386SegmentPair.h"
#include "../render/X86/I386WideStackArguments.h"
#include "../render/X86/Win64CallStackInput.h"
#include "../render/X86/X86AmxState.h"
#include "../render/X86/X86AtomicRmw.h"
#include "../render/X86/X86Bound.h"
#include "../render/X86/X86CompressExpand.h"
#include "../render/X86/X86DescriptorState.h"
#include "../render/X86/X86DivideError.h"
#include "../render/X86/X86FPStateHelpers.h"
#include "../render/X86/X86Flags.h"
#include "../render/X86/X86FourSource.h"
#include "../render/X86/X86Hle.h"
#include "../render/X86/X86LinuxRegisterHelper.h"
#include "../render/X86/X86LinuxThunk.h"
#include "../render/X86/X86ScalarSystem.h"
#include "../render/X86/X86SystemRegister.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86Virtualization.h"
#include "LLVMCFrameLayout.h"
#include "LLVMCIntegerCompare.h"
#include "LLVMCIntegerMinMax.h"
#include "LLVMCIntegerSaturation.h"
#include "LLVMCScalarUnary.h"
#include "LLVMCSourceStrings.h"
#include "LLVMCStackAllocation.h"
#include "LLVMCStorage.h"
#include "LLVMCVariableEdits.h"
#include "LLVMCWriter.h"
#include "LLVMCX87Precision.h"
#include "X86/LLVMCRegistrationCallbacks.h"

#include "neverd/Common.h"
#include "neverd/DataAccessWidths.h"
#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/GoSupportRoutines.h"
#include "neverd/backend/LLVMAnalysisDispatch.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/BitCast.h"
#include "neverd/backend/c/FloatingPointContract.h"
#include "neverd/backend/c/render/AArch64/AArch64AddressMemoryC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/AArch64/AArch64ReturnProtectionC.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/c/render/NativeVectorCall.h"
#include "neverd/backend/c/render/SyscallHelpers.h"
#include "neverd/backend/c/render/X86/X86SegmentAsm.h"
#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/backend/llvm/AArch64/LLVMAArch64AuthenticatedCall.h"
#include "neverd/backend/llvm/AArch64/LLVMAArch64ReturnProtection.h"
#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMFloatingCall.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/PEImportShadow.h"
#include "neverd/backend/llvm/WindowsSEHEmulatedFrame.h"
#include "neverd/backend/llvm/X86/LLVMWin64CallStackInput.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/LLVMX86DivideError.h"
#include "neverd/backend/llvm/X86/LLVMX86FPStateAsm.h"
#include "neverd/backend/llvm/X86/LLVMX86SHA.h"
#include "neverd/backend/llvm/X86/LLVMX86ShadowStackAsm.h"
#include "neverd/backend/llvm/X86/LLVMX87NativeState.h"
#include "neverd/backend/llvm/X86/X86SystemRegisterAsm.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WindowsLse.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/libc/LibCCallDeclaration.h"
#include "neverd/libc/LibCFixedIntegerArguments.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCVariadicArguments.h"
#include "neverd/libc/MinGWHeaderFunctions.h"
#include "neverd/libc/WindowsPrintf.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/CloneModule.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Scalar/DCE.h"
#include "llvm/Transforms/Scalar/InstSimplifyPass.h"
#include "llvm/Transforms/Scalar/ScalarizeMaskedMemIntrin.h"
#include "llvm/Transforms/Scalar/Scalarizer.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/LoopUtils.h"
#include "llvm/Transforms/Utils/PromoteMemToReg.h"

#define DEBUG_TYPE "neverd-llvmc-emitter"

#include <bit>
#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

namespace {
/// Whether \p Global mirrors the image's pointer storage: one global for a
/// whole run of sections, every pointer in it relocated.  Its bytes are the
/// image's, which a single function's output declares rather than defines.
bool mirrorsImageStorage(const llvm::GlobalValue &Global) {
  return parseNdCodePtrSymbol(Global.getName()).has_value();
}

/// The declarations called as code take routine identifiers. Follow only
/// possible pointer cast chains out of an object, then let stripPointerCasts
/// decide at the call as it does when printing the callee.
bool calledAsRoutine(const llvm::GlobalVariable &Global) {
  llvm::SmallVector<const llvm::Value *, 4> Work{&Global};
  while (!Work.empty()) {
    const llvm::Value *Address = Work.pop_back_val();
    for (const llvm::User *User : Address->users()) {
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(User)) {
        if (Call->getCalledOperand() == Address && Call->getParent() &&
            Call->getFunction() && Call->getModule() == Global.getParent() &&
            Address->stripPointerCasts() == &Global)
          return true;
        continue;
      }
      // Both instructions and constant expressions have one pointer
      // operand here. Loads through a slot never call the slot itself.
      if (llvm::isa<llvm::BitCastOperator, llvm::AddrSpaceCastOperator,
                    llvm::GEPOperator>(User))
        Work.push_back(User);
    }
  }
  return false;
}

// A selected body also owns the constants it addresses, including globals
// synthesized by LLVM and providers named only by their initializers. Do not
// follow a referenced function into its body: that body is not being emitted,
// nor into the image's storage, which is declared.
std::set<const llvm::GlobalValue *>
referencedGlobals(const llvm::Function &Function, const LLVMCWriter &Writer) {
  std::set<const llvm::GlobalValue *> Globals;
  llvm::SmallVector<const llvm::Value *, 32> Work;
  llvm::SmallPtrSet<const llvm::Value *, 32> Seen;
  for (const auto &Block : Function)
    for (const auto &Instruction : Block) {
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Instruction);
          Load && llvm::isa<llvm::Constant>(Load->getPointerOperand()) &&
          Writer.isImportCalleeOnlyLoad(Load))
        continue;
      for (const auto &Operand : Instruction.operands())
        if (llvm::isa<llvm::Constant>(Operand))
          Work.push_back(Operand);
    }
  while (!Work.empty()) {
    const auto *Value = Work.pop_back_val();
    if (!Seen.insert(Value).second)
      continue;
    if (const auto *Global = llvm::dyn_cast<llvm::GlobalValue>(Value)) {
      // A filter adapter prints as the call of the filter it adapts.
      if (const auto *Adapter = llvm::dyn_cast<llvm::Function>(Global);
          Adapter && isSEHFilterAdapter(*Adapter))
        if (const auto Adapted = matchSEHFilterAdapter(*Adapter, Function)) {
          Globals.insert(Adapted->Filter);
          continue;
        }
      Globals.insert(Global);
      if (const auto *Object = llvm::dyn_cast<llvm::GlobalVariable>(Global);
          Object && Object->hasInitializer() && !mirrorsImageStorage(*Object))
        Work.push_back(Object->getInitializer());
      continue;
    }
    if (const auto *Constant = llvm::dyn_cast<llvm::Constant>(Value))
      for (const auto &Operand : Constant->operands())
        Work.push_back(Operand);
  }
  return Globals;
}
/// An initializer longer than this prints over several lines of about
/// InitializerLineChars each, so a mirrored image section reads, and pages,
/// as the code around it does.
constexpr size_t WrapInitializersOver = 4096;
constexpr size_t InitializerLineChars = 120;
constexpr llvm::StringLiteral InitializerIndent = "    ";

/// The length of the escape sequence at \p At in \p Text: an octal escape
/// takes three digits at most, a hex escape every digit after it.
size_t escapeLength(llvm::StringRef Text, size_t At) {
  size_t End = At + 1;
  if (End == Text.size())
    return 1;
  const char Kind = Text[End++];
  if (Kind >= '0' && Kind <= '7') {
    while (End < Text.size() && End < At + 4 && Text[End] >= '0' &&
           Text[End] <= '7')
      ++End;
  } else if (Kind == 'x') {
    while (End < Text.size() && llvm::isHexDigit(Text[End]))
      ++End;
  } else if (Kind == 'u' || Kind == 'U') {
    End = std::min(Text.size(), End + (Kind == 'u' ? 4 : 8));
  }
  return End - At;
}

/// \p Text, an initializer, broken after its commas and inside its string
/// literals when it is too long for one line.  No break falls in a comment,
/// a character constant or an escape sequence, and a string literal goes on
/// as an adjacent one, which C joins back.
std::string wrapInitializer(std::string Text) {
  if (Text.size() <= WrapInitializersOver)
    return Text;
  std::string Out;
  Out.reserve(Text.size() + Text.size() / InitializerLineChars *
                                (InitializerIndent.size() + 3));
  size_t LineStart = 0;
  const auto LineFull = [&] {
    return Out.size() - LineStart >= InitializerLineChars;
  };
  const auto Break = [&](llvm::StringRef Before, llvm::StringRef After) {
    Out += Before;
    Out += '\n';
    LineStart = Out.size();
    Out += InitializerIndent;
    Out += After;
  };
  const auto CopyEscape = [&](size_t &I) {
    const size_t Length = escapeLength(Text, I);
    Out.append(Text, I, Length);
    I += Length - 1;
  };
  enum class Within { Code, String, Character, Comment };
  Within State = Within::Code;
  for (size_t I = 0; I < Text.size(); ++I) {
    const char C = Text[I];
    const char Next = I + 1 < Text.size() ? Text[I + 1] : '\0';
    switch (State) {
    case Within::String:
      if (C == '"') {
        State = Within::Code;
        Out += C;
        break;
      }
      if (LineFull())
        Break("\"", "\"");
      if (C == '\\')
        CopyEscape(I);
      else
        Out += C;
      break;
    case Within::Character:
      if (C == '\\') {
        CopyEscape(I);
        break;
      }
      if (C == '\'')
        State = Within::Code;
      Out += C;
      break;
    case Within::Comment:
      if (C == '*' && Next == '/') {
        State = Within::Code;
        Out += "*/";
        ++I;
        break;
      }
      Out += C;
      break;
    case Within::Code:
      if (C == ',' && Next == ' ' && LineFull()) {
        Break(",", "");
        ++I;
        break;
      }
      if (C == '"')
        State = Within::String;
      else if (C == '\'')
        State = Within::Character;
      else if (C == '/' && Next == '*') {
        State = Within::Comment;
        Out += "/*";
        ++I;
        break;
      }
      Out += C;
      break;
    }
  }
  return Out;
}

/// A zero-length array still names storage, but has no first element for
/// a zero initializer. Sparse arrays with a positive extent keep that zero.
std::string arrayElements(uint64_t Count, std::string Elements) {
  if (Elements.empty() && Count)
    return "0";
  return wrapInitializer(std::move(Elements));
}

} // namespace

bool LLVMCWriter::isNativeVectorIntrinsic(const llvm::CallBase &Call,
                                          Arch TheArch) {
  if ((TheArch == Arch::X86 || TheArch == Arch::X64) &&
      llvmX86SHA256CName(Call))
    return true;
  if (nativeVectorCall(Call, TheArch))
    return true;
  const auto *Callee = Call.getCalledFunction();
  if (TheArch != Arch::AArch64 || !Callee ||
      Callee->getIntrinsicID() != llvm::Intrinsic::aarch64_neon_bfmmla ||
      Call.arg_size() != 3)
    return false;
  auto &Context = Call.getContext();
  auto *Accumulator =
      llvm::FixedVectorType::get(llvm::Type::getFloatTy(Context), 4);
  auto *Input = llvm::FixedVectorType::get(llvm::Type::getBFloatTy(Context), 8);
  return Call.getType() == Accumulator &&
         Call.getArgOperand(0)->getType() == Accumulator &&
         Call.getArgOperand(1)->getType() == Input &&
         Call.getArgOperand(2)->getType() == Input &&
         Call.getFunctionType() == Callee->getFunctionType();
}

bool LLVMCWriter::isLocalSourceDefinition(const llvm::Function &Fn) const {
  return Fn.hasFnAttribute(LLVMSourceBody) ||
         (OnlyFunction && OnlyFunction != &Fn && !Fn.isDeclaration() &&
          Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::COFF &&
          SelectedFunctions.contains(Fn));
}

void LLVMCWriter::prepareFunctionIdentifiers(llvm::Module &Mod) {
  GlobalIdentifierAllocator = CProjectionIdentifierAllocator{};
  FunctionSpellings.clear();
  FunctionSpellings.reserve(Mod.size());
  const bool RecordSources = recordsSourceNames();
  FunctionIdentifierNames.clear();
  OrdinaryFunctions.clear();
  HeaderRoutineCopies.clear();
  HelperIntrinsics.clear();
  ExternalDataIdentifiers.clear();
  CallableGlobalDeclarations.clear();
  CallableImportIdentifiers.clear();
  CallableImportSymbols.clear();
  llvm::SmallVector<const llvm::Function *> VoidMembers;
  const std::set<std::string> ImportCNames =
      Img ? peImportCNames(*Img) : std::set<std::string>{};
  std::optional<llvm::DenseMap<llvm::StringRef, va_t>> ELFLinkOwners;
  // Resolve image names before allocating identifiers: an omitted callee can
  // precede a different file's static definition of the same name in the IR.
  struct ImageSymbol {
    std::optional<va_t> Entry;
    bool Defined;
  };
  // The second pass can change a declaration's symbol. Own the index
  // keys independently of the spelling and the temporary debug name.
  llvm::StringMap<ImageSymbol> ImageSymbols;
  llvm::SmallVector<std::optional<va_t>> Entries;
  Entries.reserve(Mod.size());
  for (llvm::Function &Fn : Mod) {
    llvm::StringRef Name = Fn.getName();
    std::string IntrinsicHelper;
    if (Fn.getIntrinsicID() == llvm::Intrinsic::fshl ||
        Fn.getIntrinsicID() == llvm::Intrinsic::fshr) {
      IntrinsicHelper = Fn.getIntrinsicID() == llvm::Intrinsic::fshl
                            ? "neverd_llvm_fshl"
                            : "neverd_llvm_fshr";
      if (const auto *Integer =
              llvm::dyn_cast<llvm::IntegerType>(Fn.getReturnType()))
        IntrinsicHelper += "_i" + std::to_string(Integer->getBitWidth());
      Name = IntrinsicHelper;
    }
    if (const char *Kind = integerMinMaxSpelling(Fn.getIntrinsicID())) {
      IntrinsicHelper = std::string("neverd_llvm_") + Kind;
      if (const auto *Integer =
              llvm::dyn_cast<llvm::IntegerType>(Fn.getReturnType()))
        IntrinsicHelper += "_i" + std::to_string(Integer->getBitWidth());
      Name = IntrinsicHelper;
    }
    if (const char *Kind = integerSaturationSpelling(Fn.getIntrinsicID())) {
      IntrinsicHelper = std::string("neverd_llvm_") + Kind;
      if (const auto *Integer =
              llvm::dyn_cast<llvm::IntegerType>(Fn.getReturnType()))
        IntrinsicHelper += "_i" + std::to_string(Integer->getBitWidth());
      Name = IntrinsicHelper;
    }
    if (const char *Kind = scalarUnarySpelling(Fn)) {
      IntrinsicHelper = std::string("neverd_llvm_") + Kind;
      if (const auto *Integer =
              llvm::dyn_cast<llvm::IntegerType>(Fn.getReturnType()))
        IntrinsicHelper += "_i" + std::to_string(Integer->getBitWidth());
      if (Fn.arg_size() == 1 && Fn.getArg(0)->getType()->isFloatingPointTy())
        IntrinsicHelper +=
            "_f" +
            std::to_string(Fn.getArg(0)->getType()->getPrimitiveSizeInBits());
      Name = IntrinsicHelper;
    }
    if (const char *Kind = integerThreeWaySpelling(Fn.getIntrinsicID())) {
      // The result's width, then the operands': one LLVM name each.
      IntrinsicHelper = std::string("neverd_llvm_") + Kind;
      for (const llvm::Type *Type :
           {Fn.getReturnType(),
            Fn.arg_size() ? Fn.getArg(0)->getType() : nullptr})
        if (const auto *Integer =
                llvm::dyn_cast_or_null<llvm::IntegerType>(Type))
          IntrinsicHelper += "_i" + std::to_string(Integer->getBitWidth());
      Name = IntrinsicHelper;
    }
    if (!IntrinsicHelper.empty())
      HelperIntrinsics.insert(&Fn);
    std::string DebugName;
    std::optional<va_t> ImageAddress;
    if (isSynthesizedFuncName(Name)) {
      llvm::StringRef Hex = Name;
      if (!Hex.consume_front(kAutoFuncPrefix))
        Hex.consume_front(kAutoFuncPrefixEVM);
      uint64_t Addr = 0;
      if (!Hex.empty() && !Hex.getAsInteger(16, Addr) && Addr != 0) {
        if (Dbg) {
          if (auto FS = Dbg->resolveFunction(static_cast<va_t>(Addr));
              FS && !FS->Name.empty())
            DebugName = FS->Name;
        }
        // A callee of the image links by the image's symbol at its address,
        // which the debug information may name otherwise (`thrower` for
        // `_Z7throweri`, which the pipeline leaves synthesized beside its
        // `.cold` part): the image's name below is that symbol.
        if (Fn.isDeclaration() && !DebugName.empty() && Img &&
            !Img->findImportAt(static_cast<va_t>(Addr)) &&
            !Img->findImportStubAt(static_cast<va_t>(Addr)))
          if (const std::string FromImage =
                  Img->getFunctionNameAt(static_cast<va_t>(Addr));
              !FromImage.empty() && !isSynthesizedFuncName(FromImage))
            DebugName.clear();
        if (DebugName.empty() && Img) {
          std::string FromImage =
              Img->getFunctionNameAt(static_cast<va_t>(Addr));
          if (!FromImage.empty() && !isSynthesizedFuncName(FromImage))
            DebugName = std::move(FromImage);
          if (!DebugName.empty())
            if (auto Shadow =
                    peImportShadowName(ImportCNames, *Img, Addr, DebugName))
              DebugName = std::move(*Shadow);
          if (DebugName.empty())
            if (const Import *Imp = Img->findImportStubAt(Addr);
                Imp && !Imp->Name.empty())
              DebugName =
                  symbolOfImportName(Imp->Name, Opts.Format, Opts.TheArch);
        }
        // A call to a stub reaches its import, by whose name it calls; the
        // stub's own body is not the import, and calls it by that name.
        if (!Fn.isDeclaration() && !DebugName.empty() && Img)
          if (const Import *Imp = Img->findImportStubAt(Addr);
              Imp && !Imp->Name.empty() &&
              cNameOfSymbol(DebugName, Opts.Format, Opts.TheArch) ==
                  cNameOfSymbol(
                      symbolOfImportName(Imp->Name, Opts.Format, Opts.TheArch),
                      Opts.Format, Opts.TheArch))
            DebugName.clear();
        if (!DebugName.empty() && Img &&
            (!Fn.isDeclaration() ||
             (!Img->findImportAt(Addr) && !Img->findImportStubAt(Addr))))
          ImageAddress = Addr;
      }
    }
    // A callee the pipeline named by its debug name, as `~Cleanup` or Rust's
    // `_print`, links by no such symbol: the image's symbol at its address is
    // the one it links by, as it is for a synthesized name.
    if (Img && (!Fn.isDeclaration() || DebugName.empty())) {
      auto VA = rewrite_source::getOriginalVA(Fn);
      if (!VA) {
        llvm::consumeError(VA.takeError());
      } else if (*VA && !Fn.isDeclaration()) {
        ImageAddress = **VA;
      } else if (*VA && !Img->findImportAt(**VA) &&
                 !Img->findImportStubAt(**VA)) {
        ImageAddress = **VA;
        std::string FromImage = Img->getFunctionNameAt(**VA);
        if (!FromImage.empty() && !isSynthesizedFuncName(FromImage) &&
            cNameOfSymbol(FromImage, Opts.Format, Opts.TheArch) != Name)
          DebugName = std::move(FromImage);
      }
    }
    // An image symbol carries the format's decoration; an LLVM name may have
    // lost it already.  A definition steps aside from the C runtime's names.
    llvm::StringRef CName =
        DebugName.empty() ? cNameOfGlobal(Name, Fn.isDeclaration())
                          : cNameOfSymbol(DebugName, Opts.Format, Opts.TheArch);
    FunctionSpelling &Spelling = FunctionSpellings[&Fn];
    Spelling.Symbol = CName.str();
    if (RecordSources && !Fn.isIntrinsic())
      Spelling.Source = DebugName.empty() ? Name.str() : std::move(DebugName);
    Entries.push_back(ImageAddress);
    if (ImageAddress) {
      // The first definition owns the unqualified name. Without a body,
      // distinct entries make that name ambiguous for every declaration.
      const ImageSymbol Candidate{ImageAddress, !Fn.isDeclaration()};
      auto [It, First] = ImageSymbols.try_emplace(Spelling.Symbol, Candidate);
      if (!First && !It->second.Defined) {
        if (Candidate.Defined)
          It->second = Candidate;
        else if (It->second.Entry != ImageAddress)
          It->second.Entry.reset();
      }
    }
  }
  for (auto [Fn, Entry] : llvm::zip_equal(Mod, Entries)) {
    FunctionSpelling &Spelling = FunctionSpellings.find(&Fn)->second;
    llvm::StringRef CName = Spelling.Symbol;
    std::string Stem, Link;
    bool DistinctEntry = false;
    if (!Fn.isDeclaration()) {
      CName = cDefinitionName(CName, Opts.Format);
      Stem = mips::entryStubDefinitionStem(Img ? Img : Opts.Image, CName);
      // The image's own copy of a C library routine, as a statically linked
      // `atexit`, is not the routine a header declares the name for, and
      // takes its address as a body lifted under an import's name does
      // (`fprintf_1400014B0`), one of mingw-w64's own routines a Windows
      // program links too (`__mingw_printf`).  So does the copy of a routine
      // the runtime's tables type where the image imports the routine too,
      // whose declaration takes the name; a copy alone keeps it, as the
      // listing does (`_Unwind_Resume`).  So does a whole module's `main`,
      // which C holds to the parameters and result it gives main, not those
      // the code has.
      // So does a C++ routine whose name reads as a C library routine's,
      // as mingw-w64's inline `fprintf(FILE *, const char *, ...)`, whose
      // symbol `_Z7fprintfP6_iobufPKcz` spells the identifier `fprintf`.
      const std::string Spelled =
          canonicalizeCProjectionIdentifier(CName, "nd_function");
      const bool SpelledCopy =
          Spelled != CName && copiesHeaderRoutine(Spelled, Opts.Format, Img);
      const auto Runtime =
          OnlyFunction
              ? std::nullopt
              : privateDoubleWordRoutine(CName, Img ? Img : Opts.Image);
      bool Copy = copiesHeaderRoutine(CName, Opts.Format, Img) || SpelledCopy ||
                  (libc::libcPrototype(CName, Opts.Format) &&
                   ImportCNames.count(CName.str()));
      const bool Main = !OnlyFunction && CName == "main";
      if (Copy || Main || Runtime) {
        auto VA = rewrite_source::getOriginalVA(Fn);
        if (!VA)
          llvm::consumeError(VA.takeError());
        else if (*VA) {
          Copy |= Runtime == **VA;
          if (Copy || Main)
            Stem = ((SpelledCopy ? llvm::StringRef(Spelled) : CName) + "_" +
                    llvm::utohexstr(**VA))
                       .str();
        }
      }
      if (Copy)
        HeaderRoutineCopies.insert(&Fn);
    } else if (Entry) {
      const va_t Address = *Entry;
      const auto &Owner = ImageSymbols.find(CName)->second;
      DistinctEntry = Owner.Entry != Address;
      // Only omitted bodies need an image-wide link name. An alias for a
      // selected definition must bind to it even if another file has a
      // static function of the same name. The owner is now known regardless
      // of declaration order. Keep the original spelling in the source map.
      if (Img && hasELFLinkNames(*Img) && (!Owner.Defined || DistinctEntry)) {
        // Neither ELF nor a raw Linux Image decorates C names.
        Link = Spelling.Symbol;
        qualifyELFLinkName(ELFLinkOwners, *Img, Address, Link);
        if (Link != Spelling.Symbol) {
          Spelling.Symbol = std::move(Link);
          CName = Spelling.Symbol;
          const auto It = ImageSymbols.find(CName);
          DistinctEntry =
              It != ImageSymbols.end() && It->second.Entry != Address;
        }
      }
      if (DistinctEntry) {
        Stem = canonicalizeCProjectionIdentifier(CName, "nd_function") + "_" +
               llvm::utohexstr(Address);
      } else if (copiesHeaderRoutine(CName, Opts.Format, Img)) {
        // A selected caller may omit this image-defined callee's body. Its
        // machine signature still belongs to that image, even when a host
        // header declares a library function under the same ordinary name.
        Stem = (CName + "_" + llvm::utohexstr(Address)).str();
        HeaderRoutineCopies.insert(&Fn);
      }
    }
    if (!Stem.empty())
      CName = Stem;
    Spelling.Identifier =
        GlobalIdentifierAllocator.allocate(CName, "nd_function");
    FunctionIdentifierNames.insert(Spelling.Identifier);
    // An assembler label for the original symbol would undo this
    // distinction at link time. Keep it only in the source map.
    if (DistinctEntry)
      Spelling.Symbol = Spelling.Identifier;
    const auto *Member =
        noteFunctionSymbol(Spelling.Identifier, Spelling.Symbol);
    if (Member && Member->ReturnKind == MsvcReturnKind::Void &&
        Fn.isDeclaration() && !Fn.getReturnType()->isVoidTy() &&
        !Fn.use_empty())
      VoidMembers.push_back(&Fn);
  }
  for (const auto &Global : Mod.globals())
    if (Global.isDeclaration() && !Global.use_empty() &&
        calledAsRoutine(Global))
      CallableGlobalDeclarations.insert(&Global);
  for (const auto &Global : Mod.globals())
    if (isImageBaseDeclaration(Global))
      allocateImageBaseIdentifier(Global);
    else if (Global.isDeclaration() && !Global.getName().empty() &&
             CallableGlobalDeclarations.count(&Global)) {
      const llvm::StringRef CName = cNameOfGlobal(Global.getName(), true);
      const std::string Identifier =
          GlobalIdentifierAllocator.allocate(CName, "nd_import");
      CallableImportIdentifiers.emplace(&Global, Identifier);
      CallableImportSymbols.emplace(Identifier, CName.str());
      noteFunctionSymbol(Identifier, CName);
    } else if (Global.isDeclaration() && !Global.getName().empty() &&
               data_symbol::isMarked(Global) &&
               !CallableGlobalDeclarations.count(&Global) &&
               !parseNdDataSymbol(Global.getName()) &&
               !parseNdCodePtrSymbol(Global.getName()) &&
               !Global.getName().starts_with("__imp_") &&
               !Global.getName().starts_with("_imp_"))
      ExternalDataIdentifiers.emplace(
          &Global, GlobalIdentifierAllocator.allocate(
                       "neverd_data_" + Global.getName().str(), "neverd_data"));

  // Names must be settled before checking which operands a call prints.
  // A synthetic void prototype cannot supply an observed machine value,
  // even through a join. Keep the ordinary declaration for all its calls.
  for (const auto *Callee : VoidMembers)
    for (const auto *User : Callee->users())
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(User);
          Call && Call->getCalledFunction() == Callee &&
          SelectedFunctions.contains(*Call->getFunction()) &&
          valueFeedsPrintedUse(Call)) {
        OrdinaryFunctions.insert(functionIdentifier(*Callee));
        break;
      }
}

void LLVMCWriter::requireCSpelling(const llvm::Function &Callee) const {
  // Text that cannot leave the definition out and say so, as one function
  // shown alone cannot, names the intrinsic instead: it is read, not built.
  if (!LeavesOutRefusedDefinitions || !Callee.isIntrinsic() ||
      HelperIntrinsics.count(&Callee) ||
      llvmIntrinsicToCName(Callee.getName().str().c_str()))
    return;
  throw std::runtime_error("LLVM intrinsic has no C spelling: " +
                           Callee.getName().str());
}

const MsvcCallee *LLVMCWriter::msvcMember(llvm::StringRef Identifier) const {
  if (OrdinaryFunctions.contains(Identifier))
    return nullptr;
  return msvcCallee(Identifier, Opts.Format, Opts.ItaniumCxxABI);
}

const MsvcCallee *
LLVMCWriter::noteFunctionSymbol(llvm::StringRef Identifier,
                                llvm::StringRef Symbol) const {
  const auto *Member = msvcMember(Identifier);
  if (Member && !isMsvcCallee(*Member, Symbol)) {
    OrdinaryFunctions.insert(Identifier);
    return nullptr;
  }
  return Member;
}

std::string LLVMCWriter::functionIdentifier(const llvm::Function &Fn) const {
  if (auto It = FunctionSpellings.find(&Fn); It != FunctionSpellings.end())
    return It->second.Identifier;
  llvm::StringRef CName = cNameOfGlobal(Fn.getName(), Fn.isDeclaration());
  if (!Fn.isDeclaration())
    CName = cDefinitionName(CName, Opts.Format);
  return canonicalizeCProjectionIdentifier(CName, "nd_function");
}

llvm::StringRef LLVMCWriter::cNameOfGlobal(llvm::StringRef Name,
                                           bool Declaration) const {
  if (Declaration && ImportEntryCNames.contains(Name))
    return Name;
  return llvm_name::cNameOfLLVMName(Name, Opts.Format, Opts.TheArch);
}

namespace {
struct RestoreOutput {
  LLVMCOut &Out;
  llvm::raw_ostream *Original;
  ~RestoreOutput() { Out.retarget(Original); }
};

/// Whether \p Text spells the `__int128` keyword, not the `__int128_t` alias.
bool spellsInt128Keyword(llvm::StringRef Text) {
  constexpr llvm::StringLiteral Keyword("__int128");
  const auto Identifier = [](char C) { return llvm::isAlnum(C) || C == '_'; };
  for (size_t At = Text.find(Keyword); At != llvm::StringRef::npos;
       At = Text.find(Keyword, At + Keyword.size())) {
    const size_t End = At + Keyword.size();
    if ((At == 0 || !Identifier(Text[At - 1])) &&
        (End == Text.size() || !Identifier(Text[End])))
      return true;
  }
  return false;
}
} // namespace

void LLVMCWriter::writeModule(llvm::Module &Mod, const llvm::Function *Only) {
  const auto TypeName = [this](llvm::StringRef Name) {
    return Opts.RecordTypeName ? Opts.RecordTypeName(Name) : std::string();
  };
  CRecordNameSpelling Names(TypeName);
  c_memory::applyTargetAlignment(Opts, Img ? Img : Opts.Image);
  CurMod = &Mod;
  OnlyFunction = Only;
  SelectedFunctions = llvmc::SourceFunctions(Only);
  SelectedGlobals.clear();
  for (const auto *Function : SelectedFunctions.selected()) {
    const auto Globals = referencedGlobals(*Function, *this);
    SelectedGlobals.insert(Globals.begin(), Globals.end());
  }
  EmittedGlobalNames.clear();
  DeclaredCalleeNames.clear();
  RecordPointerTags.clear();
  HeaderCallRecords.clear();
  HeaderCallRecordTags.clear();
  DefinitionTypesByFunction.clear();
  prepareFunctionIdentifiers(Mod);
  // Function bodies are written before the globals they name.
  collectLabelTables(Mod);
  collectImageDataUses(Mod);
  X86ScalarSystemUses ScalarSystem;
  writeIncludes(Mod, ScalarSystem);
  NeedsAArch64ShadowStack =
      Opts.TheArch == Arch::AArch64 &&
      llvm::any_of(Mod, [&](const llvm::Function &Function) {
        return SelectedFunctions.contains(Function) &&
               !Function.isDeclaration() &&
               Function.hasFnAttribute(llvm::Attribute::ShadowCallStack);
      });
  if (NeedsAArch64ShadowStack)
    OS << kReturnProtectionCShadowStackPrelude;
  const bool WritesMISA =
      isRISCV(Opts.TheArch) && Mod.getModuleFlag(riscv::MISAModuleFlag);
  if (WritesMISA)
    OS << riscv::MISACBegin;
  const auto HeaderTag = [this](llvm::StringRef Name) -> const char * {
    const auto It = HeaderCallRecordTags.find(Name.str());
    return It == HeaderCallRecordTags.end() ? nullptr : It->second.c_str();
  };
  CRecordTagSpelling Tags(HeaderTag);
  // Header conflicts can rename a local import. Key its checked declaration
  // by that final C identifier while retaining the original lookup name.
  prepareSourceImportPrototypes(Mod);
  // A checked prototype owns both the declaration and the conversions at
  // every call. Do this only after checking all uses of an imported name.
  for (const auto &Entry : SourceImportPrototypes)
    if (msvcMember(Entry.first))
      OrdinaryFunctions.insert(Entry.first);
  OS << "\n";
  // What follows names the program's records, whose definitions go before
  // it once it is written.
  std::string Rest;
  llvm::raw_string_ostream RestOS(Rest);
  UsesMicroMIPSAttribute = false;
  UsesMicroMIPSReferenceAttribute = false;
  UsesMIPS16Attribute = false;
  {
    RestoreOutput Restore{OS, &OS.stream()};
    OS.retarget(&RestOS);
    writeModuleBody(Mod);
  }
  if (UsesMicroMIPSAttribute)
    OS << mips::MicroModeCPrelude;
  if (UsesMicroMIPSReferenceAttribute)
    OS << mips::MicroModeReferenceCPrelude;
  if (UsesMIPS16Attribute)
    OS << mips::MIPS16ModeCPrelude;
  std::string Records;
  {
    llvm::raw_string_ostream RecordsOS(Records);
    RestoreOutput Restore{OS, &OS.stream()};
    OS.retarget(&RecordsOS);
    writeRecordDefinitions(Rest);
  }
  // The bodies already exist here. Pure integer requests need no GCC bit
  // copy helper; keep their cached source payload as small as before.
  if (llvm::StringRef(Rest).contains(c_bit_cast::BitCastCallPrefix) ||
      llvm::StringRef(Records).contains(c_bit_cast::BitCastCallPrefix))
    OS << c_bit_cast::BitCastCPrelude;
  // A 16-byte integer spelled by its type, as a frame record's member is, is
  // `__int128`. Targets without that compiler type use C23 _BitInt, as in
  // HighC. Pointer width alone cannot distinguish n32 from a 32-bit ISA.
  if (!cTargetHasInt128(Opts.TheArch) &&
      (spellsInt128Keyword(Records) || spellsInt128Keyword(Rest)))
    OS << "#define __int128 _BitInt(128)\n\n";
  OS << Records;
  WindowsConstants.writeBegin(OS.stream());
  OS << Rest;
  WindowsConstants.writeEnd(OS.stream());
  ScalarSystem.writeEnd(OS.stream());
  if (WritesMISA)
    OS << riscv::MISACEnd;
  if (isMIPS(Opts.TheArch) &&
      (mips::modulePreservesDSPControl(Mod, Img ? Img : Opts.Image,
                                       Opts.TheArch) ||
       mips::moduleAvoidsMSA(Mod, Img ? Img : Opts.Image, Opts.TheArch)))
    OS << mips::DSPSourceCEnd;
}

std::string LLVMCWriter::recordPointerSpelling(const NdType &Record) {
  std::string Tag = cNamedTypeSpelling(Record.SourceName);
  if (Tag.empty())
    return {};
  RecordPointerTags.insert(Tag);
  if (const auto It = HeaderCallRecordTags.find(Tag);
      It != HeaderCallRecordTags.end())
    return It->second + " " + Tag + "*";
  return Tag + "*";
}

void LLVMCWriter::noteDeclarationType(const TypeRef &Type) {
  noteRecordValue(Type);
  const NdType *Target = Type.get();
  while (Target && Target->Kind == NdTypeKind::Ptr)
    Target = Target->Pointee.get();
  if (Target && Target->Kind == NdTypeKind::Struct && !Target->IsEnum)
    recordPointerSpelling(*Target);
}

void LLVMCWriter::noteRecordValue(TypeRef Type) const {
  while (Type && Type->Kind == NdTypeKind::Array)
    Type = Type->ElemType;
  if (Type && Type->Kind == NdTypeKind::Struct && !Type->SourceName.empty())
    MemberRecords.insert(Type->SourceName);
}

/// The first byte past the comment, string or character literal that
/// begins at \p At in \p Text, or \p At where none does.
static size_t pastCommentOrLiteral(llvm::StringRef Text, size_t At) {
  if (Text.substr(At).starts_with("/*")) {
    const size_t End = Text.find("*/", At + 2);
    return End == llvm::StringRef::npos ? Text.size() : End + 2;
  }
  if (Text.substr(At).starts_with("//")) {
    const size_t End = Text.find('\n', At + 2);
    return End == llvm::StringRef::npos ? Text.size() : End;
  }
  if (Text[At] != '"' && Text[At] != '\'')
    return At;
  size_t I = At + 1;
  while (I < Text.size() && Text[I] != Text[At] && Text[I] != '\n')
    I += Text[I] == '\\' ? 2 : 1;
  return std::min(I + 1, Text.size());
}

/// \p Text with each use of \p Tag as a type (a declaration's, a cast's)
/// spelled with its keyword: `struct stat buf`, where a function of the
/// same name hides the bare one.  Comments and literals name no type: a
/// string's "sigaction failed" keeps its words.
static void spellTagUses(std::string &Text, llvm::StringRef Tag,
                         llvm::StringRef Keyword) {
  if (Tag.empty())
    return;
  const auto Identifier = [](char C) { return llvm::isAlnum(C) || C == '_'; };
  const std::string Stops = std::string("/\"'") + Tag.front();
  for (size_t At = Text.find_first_of(Stops); At != std::string::npos;
       At = Text.find_first_of(Stops, At)) {
    if (const size_t Past = pastCommentOrLiteral(Text, At); Past != At) {
      At = Past;
      continue;
    }
    if (Text.compare(At, Tag.size(), Tag.data(), Tag.size()) != 0) {
      ++At;
      continue;
    }
    const size_t End = At + Tag.size();
    size_t Before = At;
    while (Before > 0 && Text[Before - 1] == ' ')
      --Before;
    size_t After = End;
    while (After < Text.size() && Text[After] == ' ')
      ++After;
    const bool Word = (At == 0 || !Identifier(Text[At - 1])) &&
                      (End == Text.size() || !Identifier(Text[End]));
    const bool Member =
        Before > 0 && (Text[Before - 1] == '.' || Text[Before - 1] == '>');
    const bool Tagged =
        llvm::StringRef(Text).take_front(Before).ends_with(Keyword.str());
    const bool Type =
        After < Text.size() && (Text[After] == '*' || Identifier(Text[After]));
    if (Word && !Member && !Tagged && Type) {
      Text.insert(At, Keyword.str() + " ");
      At += Keyword.size() + 1;
    }
    At += Tag.size();
  }
}

void LLVMCWriter::writeRecordDefinitions(std::string &Text) {
  if (!Opts.EmitIncludes)
    return;
  CRecordDefinitions Definitions;
  // A name the unit gives a function or an object, of its own or one it
  // declares, is that, not a type.
  const auto Held = [&](const std::string &Name) {
    return GlobalIdentifierAllocator.holds(Name) ||
           EmittedGlobalNames.count(Name) || DeclaredCalleeNames.count(Name);
  };
  // A name that a header the unit includes may give another meaning too.
  const auto SpelledByTag = [&](const std::string &Name) {
    return Held(Name) || libc::isKnownFunction(Name) ||
           libc::headerOfDataObject(Name) || isIntrinsicVectorName(Name);
  };
  // A record only pointers name, which no definition below completes, is
  // declared incomplete, as HighC declares it, unless a function of the
  // unit or of a C library has its name: it is spelled by its tag
  // (`struct stat64` beside stat64()).
  auto DeclareIncomplete = [&](const std::set<std::string> &Defined) {
    bool Any = false;
    for (const std::string &Tag : RecordPointerTags) {
      if (Defined.count(Tag) || HeaderCallRecords.count(Tag) ||
          c_library::headerOwnsOpaqueRecord(Tag, IncludedHeaders))
        continue;
      const auto Known = Definitions.Tags.find(Tag);
      const char *Keyword =
          Known != Definitions.Tags.end() && Known->second ? "union" : "struct";
      if (SpelledByTag(Tag)) {
        // A pointer in a prototype and a cast in its caller need the same
        // tag at file scope.
        OS << Keyword << " " << Tag << ";\n";
        spellTagUses(Text, Tag, Keyword);
        Any = true;
        continue;
      }
      OS << "typedef " << Keyword << " " << Tag << " " << Tag << ";\n";
      Any = true;
    }
    if (Any)
      OS << "\n";
  };
  if (!Opts.RecordDefinitions) {
    DeclareIncomplete({});
    return;
  }
  // Only C identifiers can name records or enumerators. Display comments
  // and string/character literals must not request unrelated definitions.
  // Private mapping renders contain recorder delimiters, which are not C.
  // Inventory the recorder's ordinary view without changing its marked text.
  std::string Storage;
  const llvm::StringRef Plain = SourceRecorder
                                    ? SourceRecorder->plain(Text, Storage)
                                    : llvm::StringRef(Text);
  // A word may occur at every access. Borrow each distinct spelling from
  // the plain text until the tag inventory is complete, before rewriting it.
  llvm::DenseSet<llvm::StringRef> Words;
  llvm::SmallVector<llvm::StringRef> Ordered;
  bool Member = false;
  if (auto Error =
          csyntax::forEachToken(Plain, [&](const csyntax::Token &Token) {
            // A member designator cannot name a type or an enumerator.
            // Other uses of the same spelling may still require a definition.
            if (Token.Kind == csyntax::TokenKind::Comment)
              return;
            if (Token.Kind != csyntax::TokenKind::Identifier) {
              Member = Token.isPunctuator(".") || Token.isPunctuator("->");
              return;
            }
            if (std::exchange(Member, false))
              return;
            // A function's declarator or direct call does not name a
            // record (entry() beside POSIX struct entry). Other uses of
            // the same word can still request the tag.
            const size_t End = Token.Offset + Token.Text.size();
            if (End < Plain.size() && Plain[End] == '(' &&
                FunctionIdentifierNames.contains(Token.Text))
              return;
            if (Words.insert(Token.Text).second)
              Ordered.push_back(Token.Text);
          }))
    throw std::runtime_error(llvm::toString(std::move(Error)));
  // Whole-parameter typedefs can survive even when no library call
  // remains to request their header. Reuse the identifier inventory.
  if (Words.count("size_t") || Words.count("ptrdiff_t") ||
      Words.count("wchar_t"))
    OS << "#include <stddef.h>\n";
  OS << characterTypeAliases(Words.count("char16_t"), Words.count("char32_t"));
  std::vector<TypeRef> Named;
  // Both record callbacks observe the original lexicographic order.
  llvm::sort(Ordered);
  Named.reserve(Ordered.size());
  for (llvm::StringRef Spelling : Ordered) {
    std::string Word = Spelling.str();
    if (HeaderCallRecords.count(Word))
      continue;
    const bool Pointer = RecordPointerTags.count(Word);
    std::string Source =
        Opts.RecordSourceName ? Opts.RecordSourceName(Spelling) : "";
    if (Source.empty())
      Source = std::move(Word);
    if (AccessedRecords.count(Source))
      continue;
    TypeRef Type = NdType::makeNamedRecord(std::move(Source), 0);
    if (Pointer && !MemberRecords.count(Type->SourceName))
      Type = NdType::makePtr(Type);
    Named.push_back(std::move(Type));
  }
  // And the records whose members it reads, which it need not spell.
  for (const std::string &Name : MemberRecords)
    if (!Words.count(Name) && !HeaderCallRecords.count(Name) &&
        !AccessedRecords.count(Name))
      Named.push_back(NdType::makeNamedRecord(Name, 0));
  // Ask about the debug layout whose members the body selected, including
  // its size, rather than qualifying those accesses by a tag alone.
  for (const auto &[Name, Record] : AccessedRecords)
    Named.push_back(Record);
  Definitions = Opts.RecordDefinitions(Named);
  // The records and enumerations the text spells by their tags' names,
  // which typedefs of those names declare.
  std::vector<std::string> Spelled;
  for (const auto &[Name, Union] : Definitions.Tags)
    if (Words.count(Name))
      Spelled.push_back(Name);
  std::vector<std::string> Enumerations;
  for (const std::string &Name : Definitions.Enumerations)
    if (Words.count(Name))
      Enumerations.push_back(Name);
  // A name the definitions declare that the unit gives a function or an
  // object of its own leaves them out: one name would mean both.  A record
  // the text spells by such a name is spelled by its tag, as a header the
  // unit includes may define it (glibc's `struct stat` beside `stat`).
  std::vector<std::string> Declared = Definitions.Identifiers;
  llvm::append_range(Declared, Enumerations);
  for (const std::string &Name : Declared)
    if (Held(Name)) {
      // A system header may declare the very import the unit calls beside
      // its record of the same name (sigaction, mach_timebase_info).
      if (Definitions.HeaderRecords.count(Name) && !userDeclaresRoutine(Name) &&
          (CallableImportSymbols.count(Name) ||
           DeclaredCalleeNames.count(Name) ||
           llvm::any_of(FunctionSpellings, [&](const auto &Entry) {
             return Entry.second.Identifier == Name &&
                    Entry.first->isDeclaration();
           })))
        continue;
      for (const std::string &Tag : Spelled)
        if (Held(Tag))
          spellTagUses(Text, Tag, Definitions.Tags[Tag] ? "union" : "struct");
      OS << "/* The local types' definitions are left out: " << Name
         << " names one of the unit's functions or objects too. */\n\n";
      DeclareIncomplete({});
      return;
    }
  for (const auto &[Name, Record] : AccessedRecords) {
    const std::string Tag = cNamedTypeSpelling(Name);
    const std::string Owner =
        Opts.RecordSourceName ? Opts.RecordSourceName(Tag) : "";
    if ((Owner.empty() || Owner == Name) &&
        (Definitions.HeaderRecords.count(Tag) ||
         (!HeaderCallRecords.count(Tag) && Definitions.Records.count(Tag))))
      DefinedAccessedRecords.insert(Name);
  }
  // A header the unit includes names some records by a typedef alone, which
  // the unit spells them by. An enumeration only pointers name is no record.
  std::set<std::string> Typedefs(Spelled.begin(), Spelled.end());
  Typedefs.insert(Definitions.HeaderTypedefs.begin(),
                  Definitions.HeaderTypedefs.end());
  Typedefs.insert(Definitions.Enumerations.begin(),
                  Definitions.Enumerations.end());
  DeclareIncomplete(Typedefs);
  for (const std::string &Name : Spelled)
    if (SpelledByTag(Name)) {
      const char *Keyword = Definitions.Tags[Name] ? "union" : "struct";
      OS << Keyword << " " << Name << ";\n";
      spellTagUses(Text, Name, Keyword);
    } else if (!llvm::is_contained(Definitions.HeaderTypedefs, Name))
      OS << "typedef " << (Definitions.Tags[Name] ? "union " : "struct ")
         << Name << " " << Name << ";\n";
  if (!Definitions.Text.empty())
    OS << "\n" << Definitions.Text << "\n";
  // An enumeration's type is complete only where it is defined.  One a header
  // names by a typedef alone has no tag, and the header's typedef is the
  // unit's (<search.h>'s VISIT).
  bool EnumerationTypedefs = false;
  for (const std::string &Name : Enumerations)
    if (!llvm::is_contained(Definitions.HeaderTypedefs, Name)) {
      OS << "typedef enum " << Name << " " << Name << ";\n";
      EnumerationTypedefs = true;
    }
  if (EnumerationTypedefs)
    OS << "\n";
}

namespace {
/// Whether a unit names the definitions it leaves out rather than failing:
/// a whole unit given the list, whose text no recording, source map or
/// source names follow, as each of those follows one pass's text.
bool namesLeftOutDefinitions(const CEmitterOptions &Opts,
                             const llvm::Function *Only, bool Recording) {
  return Opts.RefusedDefinitions && !Only && !Recording && !Opts.SourceMap &&
         !Opts.SourceNames;
}

/// The note for \p Fn, a definition a unit leaves out for \p Reason.
CEmitterOptions::RefusedDefinition leftOutDefinition(const llvm::Function &Fn,
                                                     std::string Reason) {
  std::optional<uint64_t> Entry;
  if (auto VA = rewrite_source::getOriginalVA(Fn))
    Entry = *VA;
  else
    llvm::consumeError(VA.takeError());
  return {Entry.value_or(0), Fn.getName().str(), std::move(Reason)};
}
} // namespace

void LLVMCWriter::writeModuleBody(llvm::Module &Mod) {
  writeStructDefs(Mod);
  for (const auto &Global : Mod.globals()) {
    if (OnlyFunction && !SelectedGlobals.count(&Global))
      continue;
    const auto It = ExternalDataIdentifiers.find(&Global);
    if (It == ExternalDataIdentifiers.end())
      continue;
    const auto &Identifier = It->second;
    // The linker's `__ImageBase` is C's own name for the image's headers.
    if (isImageBaseDeclaration(Global)) {
      writeImageBaseDeclaration(Identifier);
      continue;
    }
    // No rebuilt object has a code end's original address; the linker's end
    // of text stands for it.
    if (const auto End = data_symbol::codeEnd(Global))
      OS << "/* neverd.code-end: 0x" << llvm::utohexstr(*End)
         << " ends a function where none starts; the linker's end of text "
            "stands for it */\n";
    // Address-only imports can already have a runtime declaration even when
    // no call in this module proves a machine signature. In particular, an
    // object alias for an SEH personality conflicts with the compiler's own
    // function of that link name once a preceding initializer takes it.
    OS << "extern ";
    const auto *Prototype = addressedImportPrototype(Global);
    if (Prototype)
      OS << c_library::declaration(*Prototype, Identifier, Opts.TheArch,
                                   Opts.Format);
    else
      OS << "unsigned char " << Identifier << "[]";
    // The label is the symbol, with the underscore a format gives a C name;
    // a name LLVM keeps verbatim (`\01`) is the symbol itself.
    llvm::StringRef Raw = Global.getName();
    const bool Verbatim = Raw.consume_front("\01");
    std::string Symbol = Verbatim ? Raw.str()
                                  : symbolOfCName(cNameOfGlobal(Raw, true),
                                                  Opts.Format, Opts.TheArch);
    // An explicit asm label bypasses the compiler's stdcall decoration. The
    // address in a slot must bind the same routine as a direct C call.
    if (!Verbatim && Prototype && Opts.TheArch == Arch::X86 &&
        Opts.Format == BinaryFormat::COFF)
      if (const auto Bytes = libc::i386WinapiStackBytes(*Prototype))
        Symbol += "@" + std::to_string(*Bytes);
    OS << " __asm__(\"" << escapeCString(Symbol) << "\")";
    if (Global.hasExternalWeakLinkage())
      OS << " __attribute__((weak))";
    OS << ";\n";
  }
  // A unit that names the definitions it leaves out leaves out each one whose
  // C throws an error it can name, as HighC's does: setupFunction starts the
  // next definition from its own state. A recorded rendering, a source map
  // and source names follow one pass's text, so those still fail.
  const bool Refusing =
      namesLeftOutDefinitions(Opts, OnlyFunction, SourceRecorder != nullptr);
  LeavesOutRefusedDefinitions = Refusing;
  if (Opts.RefusedDefinitions)
    Opts.RefusedDefinitions->clear();
  if (Opts.SupportFiles)
    Opts.SupportFiles->clear();
  // A definition the unit prints that calls the exception support routine
  // links with its library; one it leaves out calls nothing.
  // The Itanium bridge and the Microsoft one (emitSourceMsvcCxx), whose
  // thunks and descriptors the unit's functions pass to its routines.
  const llvm::Function *ItaniumRoutine =
      Mod.getFunction(llvmc::ItaniumInvokeRoutine);
  llvm::SmallVector<const llvm::Function *, 4> MsvcRoutines;
  for (llvm::StringRef Name : {llvm::StringRef("neverd_eh_msvc_invoke"),
                               llvm::StringRef("neverd_eh_msvc_invoke_gs"),
                               llvm::StringRef("neverd_eh_msvc_setjmp"),
                               llvm::StringRef("neverd_eh_msvc_throw_info")})
    if (const llvm::Function *Routine = Mod.getFunction(Name))
      MsvcRoutines.push_back(Routine);
  // The support library's Go routines (resources/c-support/neverd_go.h).
  llvm::SmallVector<const llvm::Function *, 4> GoSupportRoutines;
  for (llvm::StringRef Name : goSupportRoutineNames())
    if (const llvm::Function *Routine = Mod.getFunction(Name))
      GoSupportRoutines.push_back(Routine);
  const auto Calls = [](const llvm::Function &Routine,
                        const llvm::Function &Fn) {
    return llvm::any_of(Routine.users(), [&](const llvm::User *User) {
      const auto *Call = llvm::dyn_cast<llvm::Instruction>(User);
      return Call && Call->getFunction() == &Fn;
    });
  };
  const auto NoteSupport = [&](const llvm::Function &Fn) {
    // A call through the result-storage carrier or the verified Windows
    // feature probe. A symbol with just the same name proves neither.
    if (Opts.TheArch == Arch::AArch64 &&
        llvm::any_of(llvm::instructions(Fn), [](const llvm::Instruction &I) {
          const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
          if (!Call)
            return false;
          const auto *Callee = Call->getCalledFunction();
          return callsThroughAArch64ResultRoutine(*Call) ||
                 (Callee &&
                  Callee->hasFnAttribute(kAArch64WindowsLseAttribute));
        }))
      noteAArch64ABISupport(Opts);
    for (const llvm::Function *Routine : GoSupportRoutines)
      if (Calls(*Routine, Fn)) {
        noteGoExceptionSupport(Opts);
        break;
      }
    if (ItaniumRoutine && Calls(*ItaniumRoutine, Fn))
      noteItaniumCExceptionSupport(Opts);
    for (const llvm::Function *Routine : MsvcRoutines)
      if (Calls(*Routine, Fn)) {
        noteMsvcCExceptionSupport(Opts);
        return;
      }
  };
  auto WriteFunctions = [&] {
    for (auto &Fn : Mod) {
      if (Fn.isDeclaration())
        continue;
      if (!SelectedFunctions.contains(Fn))
        continue;
      if (Refusing) {
        std::string Text;
        llvm::raw_string_ostream TextOS(Text);
        try {
          RestoreOutput Restore{OS, &OS.stream()};
          OS.retarget(&TextOS);
          writeFunction(Fn);
        } catch (const std::exception &Error) {
          Opts.RefusedDefinitions->push_back(
              leftOutDefinition(Fn, Error.what()));
          continue;
        }
        OS << Text << "\n";
        NoteSupport(Fn);
        continue;
      }
      auto Event = SourceRecorder ? SourceRecorder->function(Fn) : std::nullopt;
      if (SourceRecorder)
        OS << SourceRecorder->definition(Fn);
      if (Event)
        OS << SourceRecorder->begin(*Event);
      writeFunction(Fn);
      if (Event)
        OS << SourceRecorder->end(*Event);
      OS << "\n";
      NoteSupport(Fn);
    }
  };
  if (OnlyFunction) {
    PendingDefinitionDeclarations.clear();
    std::string Declarations;
    llvm::raw_string_ostream DeclarationsOS(Declarations);
    {
      RestoreOutput Restore{OS, &OS.stream()};
      OS.retarget(&DeclarationsOS);
      writeForwardDecls(Mod);
    }
    std::string Globals;
    llvm::raw_string_ostream GlobalsOS(Globals);
    {
      RestoreOutput Restore{OS, &OS.stream()};
      OS.retarget(&GlobalsOS);
      writeGlobals(Mod);
    }
    // The objects the function only takes the address of are declared where
    // its text names them, so that text comes first.
    std::string Tail;
    llvm::raw_string_ostream TailOS(Tail);
    {
      RestoreOutput Restore{OS, &OS.stream()};
      OS.retarget(&TailOS);
      writeImportCalleeDecls(Mod);
      WriteFunctions();
    }
    // A definition declared before its definition was written declares the
    // prototype that definition printed: one the LLVM types spell can
    // conflict with it, as `void *` does with a function pointer its debug
    // information declares.
    for (const auto &[Fn, Marker, Spelled] : PendingDefinitionDeclarations) {
      std::string Prototype = Spelled;
      if (auto It = DefinitionDeclarations.find(Fn);
          It != DefinitionDeclarations.end()) {
        llvm::StringRef Written(It->second);
        // The declaration already carries the convention attribute.
        Written.consume_front("__attribute__((ms_abi)) ");
        Prototype = Written.str();
      }
      if (const size_t At = Declarations.find(Marker); At != std::string::npos)
        Declarations.replace(At, Marker.size(), Prototype);
    }
    PendingDefinitionDeclarations.clear();
    writeReferencedImageObjects(SelectedFunctions.selected(), Tail, Globals);
    OS << Declarations << Globals;
    c_stub::SEHHoldNames Declared;
    c_stub::declareSEHHoldNames(OS, HoldNames, Declared);
    OS << Tail;
    recordSourceNames(Mod);
    return;
  }

  // A global initializer can reference any definition, including a later
  // one. Render each body once and retain its actual C prototype instead of
  // guessing that the LLVM type matches an inferred-void or debug projection.
  std::string Functions;
  llvm::raw_string_ostream FunctionsOS(Functions);
  {
    RestoreOutput Restore{OS, &OS.stream()};
    OS.retarget(&FunctionsOS);
    WriteFunctions();
  }
  writeForwardDecls(Mod);
  // A global's initializer can hold an import's address, as an import
  // table's mirror does.
  writeImportCalleeDecls(Mod);
  std::string Globals;
  llvm::raw_string_ostream GlobalsOS(Globals);
  {
    RestoreOutput Restore{OS, &OS.stream()};
    OS.retarget(&GlobalsOS);
    writeGlobals(Mod);
  }
  // Code that reaches image data through a mirror the environment holds
  // names the data itself, as one function's output does.
  std::vector<const llvm::Function *> Defined;
  for (const auto &Fn : Mod)
    if (!Fn.isDeclaration())
      Defined.push_back(&Fn);
  writeReferencedImageObjects(Defined, Functions, Globals);
  OS << Globals << "\n";
  c_stub::SEHHoldNames Declared;
  c_stub::declareSEHHoldNames(OS, HoldNames, Declared);
  OS << Functions;
  recordSourceNames(Mod);
}

bool LLVMCWriter::recordsSourceNames() const {
  // The marked renders spell the same names.
  return (Opts.SourceMap || Opts.SourceNames) && !SourceRecorder;
}

void LLVMCWriter::recordSourceNames(const llvm::Module &Mod) {
  if (!recordsSourceNames())
    return;
  std::map<std::string, CSourceName> ByIdentifier;
  for (const llvm::Function &Fn : Mod) {
    const auto Found = FunctionSpellings.find(&Fn);
    if (Fn.isIntrinsic() || Found == FunctionSpellings.end())
      continue;
    const FunctionSpelling &Spelling = Found->second;
    std::optional<va_t> Entry;
    if (auto VA = rewrite_source::getOriginalVA(Fn))
      Entry = *VA;
    else
      llvm::consumeError(VA.takeError());
    auto [It, Inserted] = ByIdentifier.try_emplace(Spelling.Identifier);
    CSourceName &Name = It->second;
    if (Inserted) {
      Name.Identifier = Spelling.Identifier;
      Name.Symbol = Spelling.Source;
      Name.Address = Entry;
      continue;
    }
    // One identifier for several symbols names none of them.
    if (Name.Symbol != Spelling.Source)
      Name.Symbol.clear();
    if (Name.Address != Entry)
      Name.Address.reset();
  }
  std::vector<CSourceName> Names;
  for (const auto &[Address, Use] : ImageDataUses) {
    if (Use.CallSlot || Use.AccessBytes.size() != 1)
      continue;
    const std::string Name = namedImageObject(Address);
    CSourceName Object;
    Object.TheKind = CSourceName::Kind::Object;
    Object.Identifier = Name;
    Object.Address = Address;
    ByIdentifier.emplace(Name, std::move(Object));
    if (Opts.SourceMap && FunctionEntry) {
      SourceVariable Variable;
      Variable.Function = *FunctionEntry;
      Variable.Address = Address;
      Variable.Id = "global:" + std::to_string(Address);
      Variable.Name = Name;
      Variable.Bytes = *Use.AccessBytes.begin();
      Variable.Type = NdType::makeInt(Variable.Bytes);
      recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
    }
  }
  Names.reserve(ByIdentifier.size());
  for (auto &[Identifier, Name] : ByIdentifier)
    Names.push_back(std::move(Name));
  if (Opts.SourceNames)
    *Opts.SourceNames = Names;
  if (Opts.SourceMap) {
    Opts.SourceMap->Names = std::move(Names);
    Opts.SourceMap->VirtualCalls.clear();
  }
}

llvm::IntegerType *LLVMCWriter::funnelShiftType(const llvm::CallBase &Call) {
  auto *Type = llvm::dyn_cast<llvm::IntegerType>(Call.getType());
  if (!Type || Call.arg_size() != 3 ||
      Type->getBitWidth() > limits::kMaxCSourceIntegerBytes * 8)
    throw std::runtime_error("unsupported LLVM funnel shift width");
  return Type;
}

void LLVMCWriter::writeIncludes(llvm::Module &Mod,
                                X86ScalarSystemUses &ScalarSystem) {
  bool NeedsAArch64RawCall = false;
  bool NeedsAArch64ResultStorageCall = false;
  // AArch64 result storage in X8 (AArch64ResultStorageC.h): a native entry
  // or a call that hands it over.
  bool NeedsAArch64ResultStorage = false;
  if (Opts.TheArch == Arch::AArch64)
    for (const llvm::Function &Fn : Mod)
      NeedsAArch64ResultStorage |=
          Fn.hasFnAttribute(kAArch64IndirectResultEntry) ||
          llvm::any_of(llvm::instructions(Fn), [](const llvm::Instruction &I) {
            const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
            return Call && callsThroughAArch64ResultRoutine(*Call);
          });
  bool NeedsX86SystemRegisterDispatch = false;
  bool NeedsX86Flags16Dispatch = false;
  bool NeedsX86BoundDispatch = false;
  bool NeedsX86DescriptorStateDispatch = false;
  bool NeedsX86SegmentMoveDispatch = false;
  bool NeedsX86VirtualizationDispatch = false;
  bool NeedsX86SystemStateDispatch = false;
  bool NeedsWin64CallStackInput = false;
  bool HasFloatingArithmetic = false;
  bool HasWin64Call = false;
  std::set<X87CHelper> X87PrecisionHelpers;
  // A 32-bit target's compiler lacks the native 128-bit aliases. x86 defines
  // them for every unit below; another such target, for a unit that needs
  // them.
  const bool NeedsWideCarrierAlias =
      Opts.TheArch != Arch::X86 &&
      getTargetRegInfo(Opts.TheArch).PointerSize == 4;
  bool HasWideInteger = false;
  const auto IsWideInteger = [](auto &&Visit, llvm::Type *Type) -> bool {
    if (const auto *Integer = llvm::dyn_cast<llvm::IntegerType>(Type))
      return Integer->getBitWidth() > 64 && Integer->getBitWidth() <= 128;
    if (Type->isAggregateType())
      for (auto *Element : Type->subtypes())
        if (Visit(Visit, Element))
          return true;
    return false;
  };
  const auto NoteWideInteger = [&](llvm::Type *Type) {
    if (NeedsWideCarrierAlias && !HasWideInteger)
      HasWideInteger = IsWideInteger(IsWideInteger, Type);
  };
  if (NeedsWideCarrierAlias)
    for (const auto &Global : Mod.globals())
      NoteWideInteger(Global.getValueType());
  Win64CallABI.clear();
  std::set<std::string> Headers;
  std::set<const libc::LibCPrototype *> HeaderPrototypes;
  const auto NotePrototype = [&](const libc::LibCPrototype *Prototype) {
    if (Prototype && !Prototype->Header.empty()) {
      Headers.insert(std::string(Prototype->Header));
      HeaderPrototypes.insert(Prototype);
    }
  };
  // The routines the user declares that the unit calls: directly, and
  // through their imports.
  std::set<const llvm::Function *> UserFunctions;
  std::set<std::string> UserImports;
  // Portable C declarations can retain the source spelling of _Bool.
  Headers.insert("stdbool.h");
  Headers.insert("stdint.h");
  AccessedScalars = {};
  bool NeedsInlineFrameFill = false;
  std::map<std::string, std::pair<llvm::IntegerType *, bool>> FunnelShifts;
  std::map<std::string, ScalarIntegerMinMax> IntegerMinMax;
  std::map<std::string, ScalarIntegerSaturation> IntegerSaturations;
  std::map<std::string, ScalarIntegerThreeWay> IntegerThreeWays;
  std::map<std::string, ScalarUnary> ScalarUnaries;
  FPStateHelperNames.clear();
  X86DivideErrorHelper.clear();
  AArch64MemoryHelpers.clear();
  SyscallHelperNames.clear();
  // The image's copy of an object a C library header declares (optarg, by
  // its copy relocation) is the header's, as HighC's is (ImageObject::
  // Header): the unit includes the header, and headerDeclaresObject leaves
  // the object's declaration to it.
  const auto NoteHeaderObject = [&](va_t Addr) {
    if (const auto Named = imageDataSymbolName(Addr))
      if (const char *Header = libc::headerOfDataObject(Named->first))
        Headers.insert(Header);
  };

  for (auto &Fn : Mod) {
    // Declarations and aggregate definitions can survive selection of only
    // one body, including a function referenced only through its address.
    NoteWideInteger(Fn.getReturnType());
    if (NeedsWideCarrierAlias)
      for (const auto &Arg : Fn.args())
        NoteWideInteger(Arg.getType());
    if (!NeedsWin64CallStackInput && llvm_win64_call_stack::isProvider(Fn))
      NeedsWin64CallStackInput =
          llvm::any_of(Fn.users(), [&](const llvm::User *U) {
            const auto *Call = llvm::dyn_cast<llvm::CallBase>(U);
            return Call && !Call->use_empty() &&
                   SelectedFunctions.contains(*Call->getFunction());
          });
    // A saved library callback need not have a direct call to supply its
    // header. writeForwardDecls leaves its declaration to that header even
    // in a fragment containing only the address-taking body.
    if (Fn.isDeclaration() && !Fn.isIntrinsic() && Fn.hasAddressTaken()) {
      const char *Header = libc::headerFor(functionIdentifier(Fn), Opts.Format);
      if (Header && !userDeclaresRoutine(cNameOfGlobal(Fn.getName(), true)) &&
          (OnlyFunction ? SelectedGlobals.count(&Fn)
                        : isReferencedByProjection(Fn)))
        Headers.insert(Header);
    }
    if (!SelectedFunctions.contains(Fn))
      continue;
    if (Fn.isDeclaration() && !Fn.isIntrinsic() &&
        !Opts.PreserveLLVMFunctionTypes) {
      const llvm::StringRef Name = cNameOfGlobal(Fn.getName(), true);
      if (!userDeclaresRoutine(Name))
        NotePrototype(libc::libcPrototype(Name, Opts.Format));
    }
    // Windows exception handling prints as `__try` with the filter
    // dispositions and intrinsics <excpt.h> defines.
    if (Opts.Format == BinaryFormat::COFF && !Fn.isDeclaration() &&
        (functionHasWindowsEHPads(Fn) ||
         (GuardAnalysisOnlyFunctions && isAnalysisOnlyFunction(Fn) &&
          functionNeedsAnalysisOnlyEHWrap(Fn))))
      Headers.insert("excpt.h");
    // A native physical frame is one basic asm body, not a single
    // system-register intrinsic. The function writer checks its complete
    // instruction sequence against the linked image before emitting it.
    if (Fn.hasFnAttribute("neverd.x86_linux_frame"))
      continue;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
            Call && validateAArch64AddressMemoryCall(Opts.TheArch, *Call)) {
          const auto *Word = llvm::cast<llvm::ConstantInt>(
              Call->getArgOperand(kAddressMemoryWordOperand));
          const auto Instruction =
              *aarch64AddressMemoryInstruction(Word->getZExtValue());
          auto [It, Inserted] =
              AArch64MemoryHelpers.try_emplace(Instruction.scratchWord());
          if (Inserted)
            It->second = GlobalIdentifierAllocator.allocate(
                aarch64AddressMemoryCHelperName(Instruction), "nd_memory");
        }
        NoteWideInteger(Inst.getType());
        // Opaque pointer results do not describe the declared local storage.
        if (NeedsWideCarrierAlias)
          if (const auto *Allocation = llvm::dyn_cast<llvm::AllocaInst>(&Inst))
            NoteWideInteger(Allocation->getAllocatedType());
        for (const llvm::Use &Operand : Inst.operands()) {
          NoteWideInteger(Operand->getType());
          if (Operand->getType()->isPointerTy())
            if (const auto Addr = declaredImageDataVA(Operand.get()))
              NoteHeaderObject(*Addr);
        }
        HasFloatingArithmetic |= Inst.getOpcode() == llvm::Instruction::FAdd ||
                                 Inst.getOpcode() == llvm::Instruction::FSub ||
                                 Inst.getOpcode() == llvm::Instruction::FMul ||
                                 Inst.getOpcode() == llvm::Instruction::FDiv;
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
          if (const auto Helper =
                  llvmX87PrecisionConversion(*Call, Opts.TheArch))
            X87PrecisionHelpers.insert(*Helper);
          if (const auto *Assembly =
                  llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand()))
            NeedsAArch64ResultStorageCall |=
                llvm::StringRef(Assembly->getAsmString())
                    .starts_with(kResultCallMarker);
          NeedsAArch64RawCall |=
              Call->isIndirectCall() && !Call->isInlineAsm() &&
              !Call->getOperandBundle(kAArch64PAuthCallBundle);
          if (auto Shape = scalarIntegerSaturation(*Call))
            IntegerSaturations.emplace(
                functionIdentifier(*Call->getCalledFunction()), *Shape);
          if (auto Shape = scalarIntegerMinMax(*Call))
            IntegerMinMax.emplace(
                functionIdentifier(*Call->getCalledFunction()), *Shape);
          if (auto Shape = scalarIntegerThreeWay(*Call))
            IntegerThreeWays.emplace(
                functionIdentifier(*Call->getCalledFunction()), *Shape);
          if (auto Shape = scalarUnary(*Call))
            ScalarUnaries.emplace(
                functionIdentifier(*Call->getCalledFunction()), *Shape);
        }
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
          HasWin64Call |= Call->getCallingConv() == llvm::CallingConv::Win64;
        if (llvm::isa<llvm::FenceInst>(&Inst))
          HasCIntrinsics = true;
        // A library routine called through its import takes the header that
        // declares it, as a direct call does, and one the runtime's tables
        // type the header its prototype's types need (`FILE`).
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst); Call) {
          // %ls needs wchar_t even if the formatter itself is narrow.
          if (Opts.Format == BinaryFormat::COFF && Opts.TheArch == Arch::X64 &&
              !Headers.count("stddef.h") &&
              libc::windowsPrintfRoutine(printedCalleeName(*Call)))
            Headers.insert("stddef.h");
          if (const LibraryCallee Library = libraryCallee(*Call)) {
            if (!Library.Prototype)
              Headers.insert(libc::headerFor(Library.Name, Opts.Format));
            else
              NotePrototype(Library.Prototype);
          } else if (std::string Name =
                         importCalleeCName(Call->getCalledOperand());
                     !Name.empty() && userDeclaresRoutine(Name))
            UserImports.insert(std::move(Name));
        }
        if (auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
          if (isLLVMX86SegmentedAddressSpace(LI->getPointerAddressSpace())) {
            HasCIntrinsics = true;
            // Windows reads the segment as MSVC's <intrin.h> spells it
            // (__readgsqword).
            if (Opts.Format == BinaryFormat::COFF)
              Headers.insert("intrin.h");
          }
          if (LI->isSimple() && LI->getPointerAddressSpace() == 0)
            AccessedScalars.note(typeToCLLVM(LI->getType()),
                                 Opts.ScalarPointers);
        }
        if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
            SI && SI->isSimple() && SI->getPointerAddressSpace() == 0)
          AccessedScalars.note(typeToCLLVM(SI->getValueOperand()->getType()),
                               Opts.ScalarPointers);
        if (auto *CI = llvm::dyn_cast<llvm::CallInst>(&Inst)) {
          if (x86BoundCallPlan(Opts.TheArch, *CI)) {
            NeedsX86BoundDispatch = true;
            continue;
          }
          if (const auto *Target = CI->getCalledFunction();
              Target && x86FlagsNative(Target->getName())) {
            const auto Flags = renderX86FlagsCall(
                Opts.TheArch, *CI, "result", !CI->getType()->isVoidTy(),
                std::vector<std::string>(CI->arg_size(), "0"));
            NeedsX86Flags16Dispatch |= !Flags->SetIntrinsics;
            if (Flags->SetIntrinsics) {
              Headers.insert(Opts.Format == BinaryFormat::COFF ? "intrin.h"
                                                               : "x86intrin.h");
              HasCIntrinsics = true;
            }
            continue;
          }
          if (renderX86TimestampCall(Opts.TheArch, *CI, "result", true)) {
            Headers.insert(Opts.Format == BinaryFormat::COFF ? "intrin.h"
                                                             : "x86intrin.h");
            HasCIntrinsics = true;
            continue;
          }
          if (renderX86SegmentMoveCall(
                  Opts.TheArch, *CI, "result", true,
                  std::vector<std::string>(CI->arg_size(), "0"))) {
            NeedsX86SegmentMoveDispatch = true;
            continue;
          }
          if (auto Descriptor = renderX86DescriptorStateCall(
                  Opts.TheArch, Opts.Format, *CI, "result", true,
                  std::vector<std::string>(CI->arg_size(), "0"))) {
            NeedsX86DescriptorStateDispatch |= Opts.TheArch == Arch::X64;
            if (Descriptor->SetIntrinsics) {
              Headers.insert("intrin.h");
              HasCIntrinsics = true;
            }
            continue;
          }
          if (auto System = renderX86ScalarSystemCall(
                  Opts.TheArch, Opts.Format, *CI, "result", true,
                  std::vector<std::string>(CI->arg_size(), "0"),
                  &ScalarSystem)) {
            if (System->SetIntrinsics)
              Headers.insert("intrin.h");
            continue;
          }
          if (auto SystemRegister = renderX86SystemRegisterCall(
                  Opts.TheArch, Opts.Format, *CI, "result", true,
                  std::vector<std::string>(CI->arg_size(), "0"))) {
            NeedsX86SystemRegisterDispatch |=
                Opts.TheArch == Arch::X64 || Opts.Format == BinaryFormat::COFF;
            if (SystemRegister->SetIntrinsics) {
              Headers.insert("intrin.h");
              HasCIntrinsics = true;
            }
            continue;
          }
          if (Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) {
            const std::vector<std::string> Arguments(CI->arg_size(), "0");
            NeedsX86SystemStateDispatch |=
                renderX86SystemStateNativeCall(Opts.TheArch, *CI, "result",
                                               !CI->getType()->isVoidTy(),
                                               Arguments)
                    .has_value() ||
                renderX86SystemStateCall(Opts.TheArch, *CI, "result",
                                         !CI->getType()->isVoidTy(), Arguments)
                    .has_value();
            NeedsX86VirtualizationDispatch |=
                renderX86VirtualizationNativeCall(Opts.TheArch, *CI, "result",
                                                  !CI->getType()->isVoidTy(),
                                                  Arguments)
                    .has_value() ||
                renderX86VirtualizationCall(Opts.TheArch, *CI, "result",
                                            !CI->getType()->isVoidTy(),
                                            Arguments)
                    .has_value();
          }
          if (classifyX86ShadowStackReadAsm(*CI)) {
            const unsigned Word = CI->getType()->getIntegerBitWidth() / 8;
            if ((Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64) ||
                Word != (Opts.TheArch == Arch::X64 ? 8U : 4U))
              llvm::report_fatal_error(
                  "shadow stack read target/type mismatch");
          }
          if (X86DivideErrorHelper.empty() &&
              x86DivideErrorDivisor(*CI, Opts.TheArch))
            X86DivideErrorHelper = GlobalIdentifierAllocator.allocate(
                X86DivideErrorCHelper, "nd_divide_error");
          if (const SyscallConvention *Syscall =
                  modeledSyscallInlineAsm(Opts.TheArch, *CI)) {
            auto [It, Inserted] =
                SyscallHelperNames.try_emplace(Syscall->Modeled);
            if (Inserted)
              It->second = GlobalIdentifierAllocator.allocate(
                  intrinsicCName(Syscall->Modeled), "nd_syscall");
          }
          if (auto Shape = classifyX86FPStateAsm(*CI);
              Shape && isX86FPNumericalStateIntrinsic(Shape->first)) {
            if (Opts.TheArch == Arch::X86 &&
                isX86FPConversionStateIntrinsic(Shape->first) &&
                x86FPStateDestinationBytes(Shape->first, Shape->second) == 8)
              llvm::report_fatal_error(
                  "x86-32 FP conversion requires a 32-bit integer result");
            auto [It, Inserted] = FPStateHelperNames.try_emplace(*Shape);
            if (Inserted)
              It->second = GlobalIdentifierAllocator.allocate(
                  x86FPScalarValueCHelper(Shape->first, Shape->second),
                  "nd_fp_value");
          }
          if (const auto *Asm =
                  llvm::dyn_cast<llvm::InlineAsm>(CI->getCalledOperand())) {
            bool FlagsAssembly = false;
            for (const auto &P : X86FlagsNativeInventory)
              if (Asm->getAsmString() == P.Assembly) {
                FlagsAssembly = true;
                NeedsX86Flags16Dispatch |= P.Bytes == 2;
                HasCIntrinsics |= P.Bytes != 2;
                if (P.Bytes != 2)
                  Headers.insert(Opts.Format == BinaryFormat::COFF
                                     ? "intrin.h"
                                     : "x86intrin.h");
                break;
              }
            // This width table already selects the complete FLAGS headers.
            // The generic header probe assumes a live result, unlike POPF.
            if (FlagsAssembly)
              continue;
            if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
                (Asm->getAsmString() == "ldmxcsr ($0)" ||
                 Asm->getAsmString() == "stmxcsr ($0)"))
              HasCIntrinsics = true;
            // An assembly the writer prints as an intrinsic needs the header
            // that declares it: ACLE's (`msr tpidr_el0, $0` is __arm_wsr64,
            // `dsb sy` __dsb(0xF)), or MSVC's for a Windows image
            // (`outb $0, $1` is __outbyte).
            // The body refuses an assembly contract it cannot print; this
            // only asks which header one it prints needs.
            bool PrintsIntrinsic = false;
            try {
              PrintsIntrinsic =
                  renderInlineAsm(Opts.TheArch, Asm->getAsmString().str(),
                                  CI->getType()->isStructTy(), "result",
                                  /*ResultLive=*/true,
                                  std::vector<std::string>(CI->arg_size(), "0"),
                                  Asm->getConstraintString())
                      .SetIntrinsics;
            } catch (const std::runtime_error &) {
            }
            // Follow the renderer on every architecture: x86 hardware fences
            // printed as _mm_* also need the ISA header on ELF and Mach-O.
            if (PrintsIntrinsic)
              HasCIntrinsics = true;
            if (PrintsIntrinsic &&
                (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64)) {
              const auto &Text = Asm->getAsmString();
              if (Opts.Format == BinaryFormat::COFF)
                Headers.insert("intrin.h");
              else if (Text == "wbinvd" || Text == "rdpmc" ||
                       Text == X64ReadPmcAsm || Text == "rdtscp" ||
                       Text == "rdtsc")
                Headers.insert("x86intrin.h");
            }
            continue;
          }
          auto *Callee = CI->getCalledFunction();
          if (!Callee)
            continue;
          const auto IID = Callee->getIntrinsicID();
          if (IID == llvm::Intrinsic::aarch64_sme_cntsd)
            Headers.insert("arm_sme.h");
          if (IID == llvm::Intrinsic::aarch64_irg ||
              IID == llvm::Intrinsic::aarch64_ldg ||
              IID == llvm::Intrinsic::aarch64_stg)
            Headers.insert("arm_acle.h");
          if (IID == llvm::Intrinsic::memcpy ||
              IID == llvm::Intrinsic::memmove || IID == llvm::Intrinsic::memset)
            Headers.insert("string.h");
          if (IID == llvm::Intrinsic::memset && !NeedsInlineFrameFill)
            NeedsInlineFrameFill = isInlineFrameFill(*CI);
          if (IID == llvm::Intrinsic::fshl || IID == llvm::Intrinsic::fshr) {
            FunnelShifts.emplace(
                functionIdentifier(*Callee),
                std::pair{funnelShiftType(*CI), IID == llvm::Intrinsic::fshl});
          }
          auto Name = Callee->getName().str();

          if (const char *Mapped = llvmIntrinsicToCName(Name.c_str())) {
            // Generic arithmetic and control builtins use host C facilities.
            // Only mappings that actually name ISA intrinsics need the
            // recovered image's architecture headers.
            const llvm::StringRef RawName(Name);
            if (RawName.starts_with("llvm.x86.") ||
                RawName.starts_with("llvm.aarch64.") ||
                RawName.starts_with("llvm.arm.") ||
                IID == llvm::Intrinsic::readcyclecounter ||
                IID == llvm::Intrinsic::debugtrap)
              HasCIntrinsics = true;
            IntrinsicMappedNames.insert(Name);
            if (const char *Header = libc::headerFor(Mapped))
              Headers.insert(Header);
          }
          if (isNativeVectorIntrinsic(*CI, Opts.TheArch))
            HasCIntrinsics = true;
          if (isX86FastFailName(Name))
            HasCIntrinsics = true;

          // A routine the user declares is declared as the user does
          // (writeForwardDecls), not by the header that declares the C
          // library's routine of its name.
          if (Callee->isDeclaration() && !Callee->isIntrinsic() &&
              userDeclaresRoutine(cNameOfGlobal(Callee->getName(), true)))
            UserFunctions.insert(Callee);
          // A callee the image names as a C library routine, as the
          // Windows kernel's own memset is, is declared by that header
          // (writeForwardDecls leaves it to the header). The CRT declares
          // _exit in stdlib.h on Windows and unistd.h on POSIX.
          else if (const char *Named = libc::headerFor(
                       functionIdentifier(*Callee), Opts.Format))
            Headers.insert(Named);
          else if (const char *Hdr =
                       libc::headerFor(stripLeadingUnderscores(Name)))
            Headers.insert(Hdr);
        }
      }
    }
  }

  // A stub of a variadic import passes its arguments on through stdarg.h.
  if (Img)
    for (llvm::Function &Fn : Mod) {
      if (Fn.isDeclaration())
        continue;
      auto VA = rewrite_source::getOriginalVA(Fn);
      if (!VA) {
        llvm::consumeError(VA.takeError());
        continue;
      }
      if (!*VA)
        continue;
      if (const std::string Import = c_stub::variadicImportOfStub(*Img, **VA);
          !Import.empty())
        if (const auto *Forward = libc::libcVariadicForward(Import))
          c_stub::addVariadicStubHeaders(Headers, *Forward);
    }

  // So is one the module names as a global of its own.
  for (const llvm::GlobalVariable &Global : Mod.globals())
    if (!Global.hasInitializer() && !Global.use_empty())
      if (const std::optional<va_t> Addr = parseNdDataSymbol(Global.getName()))
        NoteHeaderObject(*Addr);

  for (const auto &[Global, Identifier] : ExternalDataIdentifiers) {
    (void)Identifier;
    if (OnlyFunction && !SelectedGlobals.count(Global))
      continue;
    NotePrototype(addressedImportPrototype(*Global));
  }

  if (HasCIntrinsics)
    for (const char *Hdr : getArchIntrinsicHeaders(Opts.TheArch))
      Headers.insert(Hdr);

  IncludedHeaders.clear();
  if (Opts.EmitIncludes) {
    // As NeverD read the headers: with _GNU_SOURCE, for the GNU C Library,
    // musl and bionic.
    if (libc::headersReadWithGnuSource(libcVariant()))
      OS << "#define _GNU_SOURCE 1\n";
    for (auto &H : Headers)
      emitTargetCHeader(OS.stream(), Opts.TheArch, H);
    OS << c_library::messageLookupDirectives(Headers, libcVariant());
    OS << c_library::signalSetDirectives(Headers);
    OS << "\n";
    IncludedHeaders.insert(Headers.begin(), Headers.end());
    for (const auto *Prototype : HeaderPrototypes)
      c_library::appendHeaderTypeNames(*Prototype, HeaderCallRecords,
                                       &HeaderCallRecordTags);
  }
  if (isMIPS(Opts.TheArch))
    OS << mips::sourceCompilerCBegin(
        Opts.TheArch, Img ? Img : Opts.Image,
        mips::modulePreservesDSPControl(Mod, Img ? Img : Opts.Image,
                                        Opts.TheArch),
        mips::moduleAvoidsMSA(Mod, Img ? Img : Opts.Image, Opts.TheArch));
  if (!NeedsWin64CallStackInput)
    Opts.PrecallMemory = Win64PrecallMemory::None;
  else if (Opts.PrecallMemory == Win64PrecallMemory::None)
    OS << Win64CallStackInputPrelude;
  else {
    if (!OnlyFunction)
      throw std::invalid_argument(
          "original_call_state requires one ordinary C definition");
    writeWin64PrecallReader(OS.stream(), Opts.PrecallMemory,
                            Img ? Img : Opts.Image);
  }
  if (const auto *Exit = Mod.getFunction("llvm.x86.vmgexit.sev");
      Exit && !Exit->use_empty())
    OS << X86VmgexitCompilerDispatch;
  if (NeedsInlineFrameFill)
    OS << "#ifndef __has_builtin\n#define __has_builtin(x) 0\n#endif\n"
          "#if !__has_builtin(__builtin_memset_inline)\n"
          "#define __builtin_memset_inline(D, V, N) __builtin_memset((D), (V), "
          "(N))\n"
          "#endif\n";
  if (NeedsX86SystemRegisterDispatch)
    OS << X86SystemRegisterCompilerDispatch;
  if (NeedsX86SegmentMoveDispatch)
    OS << X86SegmentMoveCompilerDispatch;
  if (NeedsX86DescriptorStateDispatch)
    OS << X86DescriptorStateCompilerDispatch;
  if (NeedsX86BoundDispatch)
    OS << X86BoundCompilerDispatch;
  if (NeedsX86Flags16Dispatch)
    OS << X86Flags16CompilerDispatch;
  ScalarSystem.writeBegin(OS.stream());
  if (NeedsX86VirtualizationDispatch)
    OS << X86VirtualizationCompilerDispatch;
  if (NeedsX86SystemStateDispatch)
    OS << X86SystemStateCompilerDispatch;
  if (Opts.TheArch == Arch::X86 || HasWideInteger) {
    // A 32-bit target's Clang supports bit-precise integers but does not
    // define the native 128-bit aliases used by LLVM C's 65..128-bit scalar
    // carriers. Retain the same signed/unsigned operations, including x86's
    // packed FP results and MXCSR.
    OS << "#if !defined(__SIZEOF_INT128__) && defined(__BITINT_MAXWIDTH__) && "
          "__BITINT_MAXWIDTH__ >= 128\n"
          "typedef unsigned _BitInt(128) __uint128_t;\n"
          "typedef _BitInt(128) __int128_t;\n"
          "#endif\n\n";
  }
  if (HasWin64Call) {
    Win64CallABI =
        GlobalIdentifierAllocator.allocate("__neverd_ms_abi", "nd_ms_abi");
    // Win64 is MSVC x64's native convention. Other hosts still need the
    // explicit ABI when calling a physical Win64 function pointer.
    OS << "#if defined(_MSC_VER) && defined(_M_X64)\n#define " << Win64CallABI
       << "\n#else\n#define " << Win64CallABI
       << " __attribute__((ms_abi))\n#endif\n\n";
  }
  // A routine the user declares under the name of one a header the unit
  // includes declares otherwise takes another identifier, which links by
  // the routine's name (writeForwardDecls, writeImportCalleeDecls).
  UserImportIdentifiers.clear();
  UserImportLinkNames.clear();
  auto HeaderDeclares = [&](llvm::StringRef CName) {
    const char *Header = libc::headerFor(CName, Opts.Format);
    return Header && IncludedHeaders.count(Header);
  };
  // A mirrored import initializer can reference a module declaration even
  // when every call is indirect. Its declaration and the calls must use the
  // same alias, including when the selected projection omits the initializer.
  for (const llvm::Function &Fn : Mod)
    if (Fn.isDeclaration() && !Fn.isIntrinsic() &&
        UserImports.count(cNameOfGlobal(Fn.getName(), true).str()))
      UserFunctions.insert(&Fn);
  for (const llvm::Function *Fn : UserFunctions)
    if (const std::string Name = cNameOfGlobal(Fn->getName(), true).str();
        HeaderDeclares(Name)) {
      std::string &Identifier = FunctionSpellings[Fn].Identifier;
      auto [Alias, Inserted] = UserImportIdentifiers.try_emplace(Name);
      if (Inserted) {
        Alias->second =
            GlobalIdentifierAllocator.allocate(Identifier, "nd_function");
        UserImportLinkNames.emplace(Alias->second, Name);
      }
      Identifier = Alias->second;
      FunctionIdentifierNames.insert(Identifier);
    }
  for (const std::string &Name : UserImports)
    if (HeaderDeclares(Name) && !UserImportIdentifiers.count(Name)) {
      if (!GlobalIdentifierAllocator.holds(Name))
        GlobalIdentifierAllocator.allocateVerbatim(Name);
      const std::string Identifier =
          GlobalIdentifierAllocator.allocate(Name, "nd_import");
      UserImportIdentifiers.emplace(Name, Identifier);
      UserImportLinkNames.emplace(Identifier, Name);
    }
  if (HasFloatingArithmetic)
    c_float::writeContractionPolicy(OS.stream());
  if (!X87PrecisionHelpers.empty())
    writeX87CHelpers(OS.stream(), true, X87PrecisionHelpers);
  if (Opts.TheArch == Arch::AArch64 && NeedsAArch64RawCall)
    OS << kAArch64PAuthCRawCallHeader;
  if (NeedsAArch64ResultStorageCall)
    OS << kResultCallCompilerContract;
  if (NeedsAArch64ResultStorage)
    OS << kAArch64ResultStorageCHeader;
  // The accesses' types or assumptions are written only when an access can
  // name a type; otherwise every access keeps its portable byte copy.
  UnalignedTypesWritten = Opts.UseUnalignedPointers && AccessedScalars.any();
  if (UnalignedTypesWritten)
    c_memory::writeTypes(OS, Opts.ScalarPointers, AccessedScalars);
  for (const auto &[Name, Shape] : ScalarUnaries) {
    if (Shape.Kind == llvm::Intrinsic::roundeven) {
      c_float::writeRoundEven(OS.stream(), Name, Shape.FloatBits);
      continue;
    }
    const unsigned CarrierBits = Shape.carrierBits();
    const std::string Type = CarrierBits == 128
                                 ? "__uint128_t"
                                 : "uint" + std::to_string(CarrierBits) + "_t";
    if (Shape.Kind == llvm::Intrinsic::bswap) {
      // Reverse the carrier, then drop the low bytes contributed by its
      // padding. A helper evaluates the source expression exactly once.
      OS << "static inline " << Type << " " << Name << "(" << Type
         << " value) {\n    return ";
      if (CarrierBits == 64)
        OS << "__builtin_bswap64(value)";
      else
        OS << "(((__uint128_t)__builtin_bswap64((uint64_t)value) << 64) |\n"
           << "            __builtin_bswap64((uint64_t)(value >> 64)))";
      if (Shape.Bits != CarrierBits)
        OS << " >> " << CarrierBits - Shape.Bits;
      OS << ";\n}\n\n";
      continue;
    }
    if (Shape.Kind == llvm::Intrinsic::bitreverse) {
      OS << "static inline " << Type << " " << Name << "(" << Type
         << " value) {\n"
         << "    " << Type << " result = 0;\n"
         << "    for (unsigned int bit = 0; bit < " << Shape.Bits
         << "; ++bit) {\n"
         << "        result = (" << Type << ")((result << 1) | (value & 1));\n"
         << "        value >>= 1;\n"
         << "    }\n    return result;\n}\n\n";
      continue;
    }
    c_float::writeConversion(OS, Name,
                             {Shape.Bits, Shape.FloatBits,
                              Shape.Kind == llvm::Intrinsic::fptosi_sat,
                              FPToIntegerPolicy::Saturate});
  }
  if (!X86DivideErrorHelper.empty())
    writeX86DivideErrorCHelper(OS.stream(), X86DivideErrorHelper, Opts.TheArch);
  writeX86FPScalarValueCHelpers(OS, FPStateHelperNames);
  for (const auto &[Word, Name] : AArch64MemoryHelpers)
    writeAArch64AddressMemoryCHelper(
        OS.stream(), *aarch64AddressMemoryInstruction(Word), Name);
  for (const auto &[Id, Name] : SyscallHelperNames)
    if (const SyscallConvention *Syscall = modeledSyscallConvention(Id))
      OS << linuxSyscallHelperDefinition(*Syscall, Name);
  for (const auto &[Name, Shape] : IntegerSaturations) {
    const unsigned CarrierBits = Shape.Bits == 1 ? 8 : Shape.Bits;
    const std::string Type = CarrierBits == 128
                                 ? "__uint128_t"
                                 : "uint" + std::to_string(CarrierBits) + "_t";
    OS << "static inline " << Type << " " << Name << "(" << Type << " a, "
       << Type << " b) {\n";
    if (Shape.Bits == 1)
      OS << "    a &= 1;\n    b &= 1;\n";
    if (Shape.Signed) {
      // The carrier is unsigned, so the sum wraps. It left the signed range
      // when the operands' signs agree (differ, for a difference) and the
      // result's sign is not the first operand's, whose sign then names the
      // bound: the least value for a negative one, the greatest otherwise.
      OS << "    const " << Type << " sign = (" << Type << ")1 << "
         << Shape.Bits - 1 << ";\n"
         << "    const " << Type << " result = (" << Type << ")(a "
         << (Shape.Add ? '+' : '-') << " b)" << (Shape.Bits == 1 ? " & 1" : "")
         << ";\n"
         << "    if (((" << (Shape.Add ? "~" : "") << "(a ^ b)) & (a ^ result)"
         << " & sign) == 0)\n        return result;\n"
         << "    return (a & sign) ? sign : (" << Type << ")(sign - 1);\n";
    } else if (Shape.Add) {
      OS << "    const " << Type << " maximum = (" << Type << ")"
         << (Shape.Bits == 1 ? "1" : "-1") << ";\n"
         << "    return a > maximum - b ? maximum : (" << Type << ")(a + b);\n";
    } else {
      OS << "    return a < b ? 0 : (" << Type << ")(a - b);\n";
    }
    OS << "}\n\n";
  }
  for (const auto &[Name, Shape] : IntegerMinMax) {
    const unsigned CarrierBits = Shape.Bits == 1 ? 8 : Shape.Bits;
    const std::string Type = CarrierBits == 128
                                 ? "__uint128_t"
                                 : "uint" + std::to_string(CarrierBits) + "_t";
    OS << "static inline " << Type << " " << Name << "(" << Type << " a, "
       << Type << " b) {\n";
    if (Shape.Bits == 1)
      OS << "    a &= 1;\n    b &= 1;\n";
    if (Shape.Signed) {
      // Flipping the sign bit maps two's-complement signed order to unsigned
      // order without an out-of-range signed cast or a 128-bit truncation.
      OS << "    const " << Type << " sign = (" << Type << ")1 << "
         << Shape.Bits - 1 << ";\n"
         << "    return (a ^ sign) " << (Shape.Minimum ? '<' : '>')
         << " (b ^ sign) ? a : b;\n";
    } else {
      OS << "    return a " << (Shape.Minimum ? '<' : '>') << " b ? a : b;\n";
    }
    OS << "}\n\n";
  }
  for (const auto &[Name, Shape] : IntegerThreeWays) {
    auto Carrier = [&](unsigned Bits) {
      return typeToCLLVM(llvm::IntegerType::get(Mod.getContext(), Bits));
    };
    auto Mask = [](unsigned Bits, const std::string &Type) {
      const unsigned CarrierBits = Bits <= 8    ? 8
                                   : Bits <= 16 ? 16
                                   : Bits <= 32 ? 32
                                   : Bits <= 64 ? 64
                                                : 128;
      return Bits == CarrierBits ? std::string()
                                 : "(((" + Type + ")~(" + Type + ")0) >> " +
                                       std::to_string(CarrierBits - Bits) + ")";
    };
    const std::string Type = Carrier(Shape.OperandBits);
    const std::string Result = Carrier(Shape.ResultBits);
    OS << "static inline " << Result << " " << Name << "(" << Type << " a, "
       << Type << " b) {\n";
    if (const auto Bits = Mask(Shape.OperandBits, Type); !Bits.empty())
      OS << "    a &= " << Bits << ";\n    b &= " << Bits << ";\n";
    // Flipping the sign bit maps two's-complement signed order to unsigned
    // order, as the minimum and maximum above do.
    if (Shape.Signed)
      OS << "    const " << Type << " sign = (" << Type << ")1 << "
         << Shape.OperandBits - 1 << ";\n"
         << "    a ^= sign;\n    b ^= sign;\n";
    // Less is every bit set: -1 in the result's width.
    OS << "    return (" << Result << ")((a > b) - (a < b))";
    if (const auto Bits = Mask(Shape.ResultBits, Result); !Bits.empty())
      OS << " & " << Bits;
    OS << ";\n}\n\n";
  }
  for (const auto &[Name, Shape] : FunnelShifts) {
    const auto [Integer, Left] = Shape;
    const unsigned Width = Integer->getBitWidth();
    const std::string Type = typeToCLLVM(Integer);
    const unsigned Storage =
        Width <= 128 ? std::max(8u, std::bit_ceil(Width)) : Width;
    OS << "static inline " << Type << " " << Name << "(" << Type << " a, "
       << Type << " b, " << Type << " amount) {\n";
    if (Storage != Width) {
      // A C integer parameter may have more bits than the LLVM argument.
      OS << "    const " << Type << " mask = ((" << Type << ")~(" << Type
         << ")0) >> " << Storage - Width << ";\n"
         << "    a &= mask; b &= mask; amount &= mask;\n";
    }
    OS << "    unsigned int shift = (unsigned int)(amount % " << Width
       << ");\n";
    const char *Mask = Storage == Width ? "" : " & mask";
    if (Left)
      OS << "    return shift == 0 ? a : (" << Type
         << ")(((a << shift) | (b >> (" << Width << " - shift)))" << Mask
         << ");\n";
    else
      OS << "    return shift == 0 ? b : (" << Type << ")(((a << (" << Width
         << " - shift)) | (b >> shift))" << Mask << ");\n";
    OS << "}\n\n";
  }
}

void LLVMCWriter::writeStructDefs(llvm::Module &Mod) {
  std::set<llvm::Type *> Seen;
  std::function<void(llvm::Type *)> Visit = [&](llvm::Type *Ty) {
    if (!Seen.insert(Ty).second)
      return;
    if (auto *FT = llvm::dyn_cast<llvm::FunctionType>(Ty)) {
      Visit(FT->getReturnType());
      for (auto *Parameter : FT->params())
        Visit(Parameter);
      return;
    }
    if (!Ty->isAggregateType())
      return;
    if (auto *ST = llvm::dyn_cast<llvm::StructType>(Ty); ST && ST->isOpaque()) {
      OS << typeToCLLVM(Ty) << ";\n";
      return;
    }
    for (auto *Child : Ty->subtypes())
      Visit(Child);
    // Selected-function fragments may be combined in one C translation unit.
    // Include the complete LLVM shape, so equal records share a definition
    // while incompatible named records still produce a C redefinition error.
    std::string Shape;
    llvm::raw_string_ostream ShapeOut(Shape);
    Ty->print(ShapeOut);
    llvm::MD5 Hash;
    Hash.update(Shape);
    const std::string Guard =
        "NEVERD_C_AGGREGATE_" + Hash.final().digest().str().str();
    OS << "#ifndef " << Guard << "\n#define " << Guard << "\n";
    OS << typeToCLLVM(Ty) << " {\n";
    if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Ty)) {
      OS << "    " << typeToCLLVM(Array->getElementType()) << " elements["
         << Array->getNumElements() << "];\n";
    } else {
      auto *ST = llvm::cast<llvm::StructType>(Ty);
      for (unsigned I = 0; I < ST->getNumElements(); ++I)
        OS << "    " << typeToCLLVM(ST->getElementType(I)) << " field_" << I
           << ";\n";
    }
    OS << "}";
    if (auto *ST = llvm::dyn_cast<llvm::StructType>(Ty); ST && ST->isPacked())
      OS << " __attribute__((packed))";
    OS << ";\n#endif\n";
    const auto &Layout = Mod.getDataLayout();
    OS << "_Static_assert(sizeof(" << typeToCLLVM(Ty)
       << ") == " << Layout.getTypeAllocSize(Ty)
       << ", \"LLVM aggregate size\");\n";
    if (auto *ST = llvm::dyn_cast<llvm::StructType>(Ty)) {
      const auto *RecordLayout = Layout.getStructLayout(ST);
      for (unsigned I = 0; I < ST->getNumElements(); ++I)
        OS << "_Static_assert(__builtin_offsetof(" << typeToCLLVM(Ty)
           << ", field_" << I << ") == " << RecordLayout->getElementOffset(I)
           << ", \"LLVM aggregate field offset\");\n";
    }
    OS << "\n";
  };
  auto VisitStorage = [&](llvm::Type *Ty) {
    if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Ty))
      Visit(Array->getElementType());
    else
      Visit(Ty);
  };
  // One function's output declares the image's storage as bytes, whose
  // record of every pointer in a section it does not define.
  for (auto &Global : Mod.globals())
    if (!OnlyFunction || !mirrorsImageStorage(Global))
      VisitStorage(Global.getValueType());
  for (auto &Fn : Mod) {
    Visit(Fn.getFunctionType());
    if (!SelectedFunctions.contains(Fn))
      continue;
    for (auto &BB : Fn)
      for (auto &Inst : BB) {
        Visit(Inst.getType());
        if (auto *Allocation = llvm::dyn_cast<llvm::AllocaInst>(&Inst))
          VisitStorage(Allocation->getAllocatedType());
        for (const auto &Operand : Inst.operands())
          Visit(Operand->getType());
      }
  }
}

void LLVMCWriter::writeImageByteArray(const llvm::GlobalVariable &Global,
                                      llvm::StringRef Name) {
  const auto *Array = llvm::cast<llvm::ArrayType>(Global.getValueType());
  if (!Global.hasInitializer()) {
    OS << llvmc::storageAlignment(Global.getValueType(),
                                  Global.getParent()->getDataLayout(),
                                  Global.getAlign().valueOrOne());
    OS << "extern uint8_t " << Name << "[" << Array->getNumElements() << "];\n";
    return;
  }
  OS << llvmc::storageAlignment(Global.getValueType(),
                                Global.getParent()->getDataLayout(),
                                Global.getAlign().valueOrOne());
  if (Global.hasLocalLinkage())
    OS << "static ";
  if (Global.isConstant())
    OS << "const ";
  OS << "uint8_t " << Name << "[" << Array->getNumElements() << "] = {";
  std::string Elements;
  if (!Global.getInitializer()->isNullValue())
    for (uint64_t I = 0; I < Array->getNumElements(); ++I) {
      const auto *Element = llvm::dyn_cast_or_null<llvm::ConstantInt>(
          Global.getInitializer()->getAggregateElement(
              static_cast<unsigned>(I)));
      if (!Element)
        throw std::invalid_argument(
            "non-byte initializer in image byte storage");
      if (!Element->isZero())
        Elements += (Elements.empty() ? "[" : ", [") + std::to_string(I) +
                    "] = " + std::to_string(Element->getZExtValue());
    }
  OS << arrayElements(Array->getNumElements(), std::move(Elements)) << "};\n";
}

void LLVMCWriter::collectLabelTables(const llvm::Module &Mod) {
  LabelTables.clear();
  // One function's output names the image's storage and defines none of it.
  if (OnlyFunction)
    return;
  for (const auto &Global : Mod.globals()) {
    if (!Global.hasInitializer() || !Global.hasLocalLinkage())
      continue;
    // The blocks the initializer names, which have to be one function's.
    const llvm::Function *Owner = nullptr;
    bool Local = true;
    llvm::SmallVector<const llvm::Constant *, 16> Work{Global.getInitializer()};
    llvm::SmallPtrSet<const llvm::Constant *, 16> Seen;
    while (Local && !Work.empty()) {
      const llvm::Constant *C = Work.pop_back_val();
      if (!Seen.insert(C).second)
        continue;
      if (const auto *Address = llvm::dyn_cast<llvm::BlockAddress>(C)) {
        Local = !Owner || Owner == Address->getFunction();
        Owner = Address->getFunction();
      } else if (!llvm::isa<llvm::GlobalValue>(C)) {
        for (const llvm::Use &Operand : C->operands())
          if (const auto *Next = llvm::dyn_cast<llvm::Constant>(Operand))
            Work.push_back(Next);
      }
    }
    if (!Owner || !Local || Owner->isDeclaration())
      continue;
    // Every use has to be an instruction of that function: another
    // function, or another object's initializer, could not name the table.
    llvm::SmallVector<const llvm::User *, 16> Users(Global.user_begin(),
                                                    Global.user_end());
    llvm::SmallPtrSet<const llvm::User *, 16> Visited;
    while (Local && !Users.empty()) {
      const llvm::User *User = Users.pop_back_val();
      if (!Visited.insert(User).second)
        continue;
      if (const auto *Inst = llvm::dyn_cast<llvm::Instruction>(User))
        Local = Inst->getFunction() == Owner;
      else if (llvm::isa<llvm::GlobalValue>(User))
        Local = false;
      else
        Users.append(User->user_begin(), User->user_end());
    }
    if (Local)
      LabelTables[&Global] = Owner;
  }
}

namespace {

/// A constant global fixes the contents of the slot, including each
/// element of a storage array. A pointer in that slot can still name
/// writable data.
std::string globalStorageType(const llvm::GlobalVariable &Global) {
  llvm::Type *Type = Global.getValueType();
  if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Type))
    Type = Array->getElementType();
  std::string Name = typeToCLLVM(Type);
  if (!Global.isConstant())
    return Name;
  return Type->isPointerTy() ? Name + " const" : "const " + Name;
}

} // namespace

void LLVMCWriter::writeLabelTables(const llvm::Function &Fn) {
  const llvm::Module &Mod = *Fn.getParent();
  for (const auto &Global : Mod.globals()) {
    const auto Table = LabelTables.find(&Global);
    if (Table == LabelTables.end() || Table->second != &Fn)
      continue;
    const std::string Name = globalNameStr(&Global);
    UsedNames.insert(Name);
    const llvm::Constant *Init = Global.getInitializer();
    LabelTableOwner = &Fn;
    emitIndent(1);
    OS << llvmc::storageAlignment(Global.getValueType(), Mod.getDataLayout(),
                                  Global.getAlign().valueOrOne())
       << "static " << globalStorageType(Global) << " " << Name;
    if (const auto *Array =
            llvm::dyn_cast<llvm::ArrayType>(Global.getValueType())) {
      OS << "[" << Array->getNumElements() << "] = {";
      for (uint64_t I = 0; I < Array->getNumElements(); ++I)
        OS << (I ? ", " : "")
           << constStr(Init->getAggregateElement(unsigned(I)));
      OS << "};\n";
    } else {
      OS << " = " << constStr(Init) << ";\n";
    }
    LabelTableOwner = nullptr;
  }
}

void LLVMCWriter::writeGlobals(llvm::Module &Mod) {
  // Where the unit names what it leaves out, storage whose initializer names
  // a block another function owns stays declared only, with why, as a
  // left-out function does: C spells a block's address only in a label table
  // of that function (collectLabelTables), and no other value stands for it.
  // It is declared `extern`: a `static` declaration would define it as zeros.
  llvm::DenseMap<const llvm::GlobalVariable *, std::string> RefusedGlobals;
  if (LeavesOutRefusedDefinitions && Opts.RefusedDefinitions && !OnlyFunction)
    for (const auto &Global : Mod.globals()) {
      if (!Global.hasInitializer() || LabelTables.count(&Global))
        continue;
      llvm::SmallVector<const llvm::Constant *, 16> Work{
          Global.getInitializer()};
      llvm::SmallPtrSet<const llvm::Constant *, 16> Seen;
      while (!Work.empty()) {
        const llvm::Constant *C = Work.pop_back_val();
        if (!Seen.insert(C).second)
          continue;
        if (llvm::isa<llvm::BlockAddress>(C)) {
          std::string Reason;
          llvm::raw_string_ostream Stream(Reason);
          Stream << "LLVM C constant is not supported: " << *C;
          RefusedGlobals.try_emplace(&Global, std::move(Reason));
          break;
        }
        if (!llvm::isa<llvm::GlobalValue>(C))
          for (const llvm::Use &Operand : C->operands())
            if (const auto *Next = llvm::dyn_cast<llvm::Constant>(Operand))
              Work.push_back(Next);
      }
    }
  // Forward dependencies retain the original image's storage contract and
  // provenance, including its shape validation before declaration
  // deduplication.
  const auto declareOriginalImage = [&](const llvm::GlobalVariable &Global) {
    const auto Base = parseNdDataSymbol(Global.getName());
    const auto *Array = llvm::dyn_cast<llvm::ArrayType>(Global.getValueType());
    if (!Base || !Array || !Array->getElementType()->isIntegerTy(8) ||
        Global.hasInitializer())
      throw std::invalid_argument("invalid original image storage");
    const std::string Name = namedImageObject(*Base);
    const std::string Symbol = originalImageStorageSymbol(*Base);
    OS << "/* neverd.image: 0x" << llvm::utohexstr(*Base)
       << " (original loaded image storage) */\n";
    OS << llvmc::storageAlignment(Global.getValueType(),
                                  Global.getParent()->getDataLayout(),
                                  Global.getAlign().valueOrOne());
    OS << "extern uint8_t " << Name << "[" << Array->getNumElements() << "]";
    if (Name != Symbol)
      OS << " __asm__(\"" << Symbol << "\")";
    OS << ";\n";
    OS << imageCodeSlotsNote(Global, *Base);
    OS << imageDataSlotsNote(Global, *Base);
    EmittedGlobalNames.insert(Name);
  };
  // Initializers can refer forward or form cycles. The declarations use the
  // same storage shape and linkage as the definitions below.
  auto declare = [&](const llvm::GlobalVariable &Global) {
    if (LabelTables.count(&Global))
      return;
    if (llvm_original_image::isMarked(Global)) {
      declareOriginalImage(Global);
      return;
    }
    OS << llvmc::storageAlignment(Global.getValueType(), Mod.getDataLayout(),
                                  Global.getAlign().valueOrOne());
    OS << (Global.hasLocalLinkage() && !RefusedGlobals.count(&Global)
               ? "static "
               : "extern ");
    auto *Array = llvm::dyn_cast<llvm::ArrayType>(Global.getValueType());
    const auto *Data = llvm::dyn_cast_or_null<llvm::ConstantDataArray>(
        Global.hasInitializer() ? Global.getInitializer() : nullptr);
    const bool String = Global.isConstant() && Data && Data->isString() &&
                        !parseNdDataSymbol(Global.getName());
    OS << (String ? "const char" : globalStorageType(Global)) << " "
       << globalNameStr(&Global);
    if (Array)
      OS << "[" << Array->getNumElements() << "]";
    // An external object whose identifier is not its symbol, as
    // `int_typeinfo` for `_ZTIi`, links by the symbol. Image storage keeps
    // the names that stand for its addresses.
    if (!Global.hasInitializer() && !Global.hasLocalLinkage() &&
        !Global.getName().empty() && !parseNdDataSymbol(Global.getName()) &&
        !parseNdCodePtrSymbol(Global.getName()) &&
        globalNameStr(&Global) != Global.getName()) {
      OS << " __asm__(\""
         << escapeCString(symbolOfCName(cNameOfGlobal(Global.getName(), true),
                                        Opts.Format, Opts.TheArch))
         << "\")";
    }
    OS << ";\n";
    if (!Global.hasInitializer())
      EmittedGlobalNames.insert(globalNameStr(&Global));
  };
  // An initializer can also name storage the environment owns. Its address
  // must be declared even when readonly loads would fold away. Imported
  // routines and their slots retain their separate declaration owner.
  auto externalImageStorage = [&](const llvm::GlobalVariable &Global) {
    if (Global.hasInitializer() || ExternalDataIdentifiers.count(&Global))
      return false;
    auto Address = parseNdDataSymbol(Global.getName());
    if (!Address)
      Address = parseNdCodePtrSymbol(Global.getName());
    return Address && (!Img || !Img->findImportAt(*Address)) &&
           !headerDeclaresObject(globalNameStr(&Global));
  };
  if (OnlyFunction) {
    for (const auto &Global : Mod.globals())
      if (SelectedGlobals.count(&Global) &&
          ((Global.hasInitializer() && !mirrorsImageStorage(Global)) ||
           externalImageStorage(Global)))
        declare(Global);
  } else {
    // The whole module defines the image's storage too, in module order: a
    // mirror built while an earlier mirror's initializer resolved follows
    // the initializer that names it.
    std::set<const llvm::GlobalVariable *> Defined, NamedEarlier;
    for (const auto &Global : Mod.globals()) {
      Defined.insert(&Global);
      if (!Global.hasInitializer())
        continue;
      llvm::SmallVector<const llvm::Constant *, 16> Work{
          Global.getInitializer()};
      llvm::SmallPtrSet<const llvm::Constant *, 16> Seen;
      while (!Work.empty()) {
        const llvm::Constant *C = Work.pop_back_val();
        if (!Seen.insert(C).second)
          continue;
        if (const auto *Var = llvm::dyn_cast<llvm::GlobalVariable>(C)) {
          if (!Defined.count(Var) || !Var->hasInitializer())
            NamedEarlier.insert(Var);
        } else if (!llvm::isa<llvm::GlobalValue>(C)) {
          for (const llvm::Use &Operand : C->operands())
            if (const auto *Next = llvm::dyn_cast<llvm::Constant>(Operand))
              Work.push_back(Next);
        }
      }
    }
    for (const auto &Global : Mod.globals())
      if (NamedEarlier.count(&Global) &&
          (Global.hasInitializer() || externalImageStorage(Global)) &&
          !Global.getName().empty() &&
          !ExternalDataIdentifiers.count(&Global) &&
          !sourceStringOnlyCalledByValue(Global))
        declare(Global);
  }
  // Permission to read a scalar from the image is not permission to remove a
  // volatile/atomic access. Its named object must survive declaration pruning.
  std::set<va_t> ObservedImageObjects;
  for (const auto &Fn : Mod)
    for (const auto &BB : Fn)
      for (const auto &Inst : BB) {
        const llvm::Value *Ptr = nullptr;
        if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
            Load && !Load->isSimple())
          Ptr = Load->getPointerOperand();
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst))
          Ptr = Store->getPointerOperand();
        if (Ptr)
          if (auto VA = imageDataVA(Ptr))
            ObservedImageObjects.insert(*VA);
      }
  // The widest read-only image object the module holds at each address. A
  // narrower one there, its bytes a prefix of the widest's, is that object:
  // C names both by the address's one identifier (namedImageObject), so one
  // definition holds them (the 8-byte view of a Mach-O header the emitter
  // also mirrors whole).
  std::map<va_t, const llvm::GlobalVariable *> WidestImageData;
  const auto ReadOnlyBytes =
      [](const llvm::GlobalVariable &Global) -> std::optional<llvm::StringRef> {
    if (!Global.isConstant() || !Global.hasInitializer())
      return std::nullopt;
    const auto *Data =
        llvm::dyn_cast<llvm::ConstantDataSequential>(Global.getInitializer());
    if (!Data || !Data->getElementType()->isIntegerTy(8))
      return std::nullopt;
    return Data->getRawDataValues();
  };
  for (const auto &Global : Mod.globals())
    if (const auto VA = parseNdDataSymbol(Global.getName());
        VA && ReadOnlyBytes(Global)) {
      const auto [It, Added] = WidestImageData.try_emplace(*VA, &Global);
      if (!Added &&
          ReadOnlyBytes(*It->second)->size() < ReadOnlyBytes(Global)->size())
        It->second = &Global;
    }
  const auto HeldByWider = [&](const llvm::GlobalVariable &Global) {
    const auto VA = parseNdDataSymbol(Global.getName());
    const auto Bytes = ReadOnlyBytes(Global);
    if (!VA || !Bytes)
      return false;
    // The wider object is written in this unit, as itself.
    const auto Widest = WidestImageData.find(*VA);
    return Widest != WidestImageData.end() && Widest->second != &Global &&
           (!OnlyFunction || SelectedGlobals.count(Widest->second)) &&
           !LabelTables.count(Widest->second) &&
           ReadOnlyBytes(*Widest->second)->starts_with(*Bytes);
  };
  struct PublicObject {
    std::string Storage;
    uint64_t Offset;
    uint64_t Size;
  };
  std::map<std::string, PublicObject> PublicObjects;
  for (auto &GV : Mod.globals()) {
    if (OnlyFunction && !SelectedGlobals.count(&GV))
      continue;
    std::string RawName = GV.getName().str();
    if (RawName.empty())
      continue;
    if (HeldByWider(GV))
      continue;

    if (ExternalDataIdentifiers.count(&GV) || LabelTables.count(&GV))
      continue;
    if (!GV.hasInitializer() && EmittedGlobalNames.count(globalNameStr(&GV)))
      continue;
    if (GV.isDeclaration() && CallableGlobalDeclarations.count(&GV))
      continue;
    if (llvm_original_image::isMarked(GV)) {
      declareOriginalImage(GV);
      continue;
    }
    // Normalization removes dead address calculations in the private clone.
    // Their now-unused declarations need no C spelling; actual storage and
    // objects named by surviving constant expressions retain their identity.
    if (GV.isDeclaration() && GV.use_empty())
      continue;
    // IAT/import slots are callable names at call sites, not C objects.
    // Printing `__imp_??1?$CStringT@...` as `extern uint64_t` is not C.
    if (!GV.hasInitializer()) {
      llvm::StringRef Raw = RawName;
      std::string ImportName;
      if (Raw.starts_with("__imp_") || Raw.starts_with("_imp_") ||
          Raw.starts_with("??") || Raw.starts_with("ord_"))
        ImportName = canonicalizeCProjectionIdentifier(Raw, "nd_import");
      else if (auto Slot = parseNdCodePtrSymbol(Raw)) {
        if (Img)
          if (const Import *Imp = Img->findImportAt(*Slot);
              Imp && !Imp->Name.empty())
            ImportName =
                canonicalizeCProjectionIdentifier(Imp->Name, "nd_import");
      } else if (auto Slot = parseNdDataSymbol(Raw)) {
        if (Img)
          if (const Import *Imp = Img->findImportAt(*Slot);
              Imp && !Imp->Name.empty())
            ImportName =
                canonicalizeCProjectionIdentifier(Imp->Name, "nd_import");
      }
      if (!ImportName.empty())
        continue;
    }

    std::string Name = resolveNdDataName(RawName);
    if (Name.empty()) {
      std::string Identifier = RawName;
      if (Identifier[0] == '_')
        Identifier.erase(0, 1);
      for (char Ch : Identifier) {
        if (std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_')
          Name += Ch;
        else
          Name += '_';
      }
      if (Name.empty())
        Name = "g_";
      else if (std::isdigit(static_cast<unsigned char>(Name[0])))
        Name = "g_" + Name;
      if (std::string Comment =
              symbolComment(cNameOfGlobal(RawName, GV.isDeclaration()), Name);
          !Comment.empty())
        ImageObjectSymbols.try_emplace(Name, std::move(Comment));
    } else if (!GV.hasInitializer()) {
      llvm::StringRef Resolved = Name;
      if (Resolved.starts_with("__imp_") || Resolved.starts_with("_imp_") ||
          Resolved.starts_with("??") || Resolved.starts_with("ord_") ||
          Resolved.contains("??"))
        continue;
      if (auto Slot = parseNdDataSymbol(RawName); Slot && Img) {
        if (Img->findImportAt(*Slot))
          continue;
        auto *VTy = GV.getValueType();
        const uint16_t Size =
            VTy && VTy->isIntegerTy()
                ? static_cast<uint16_t>(VTy->getIntegerBitWidth() / 8)
                : 0;
        if (!ObservedImageObjects.count(*Slot) &&
            foldReadonlyScalar(*Slot, Size))
          continue;
      }
      auto *VTy = GV.getValueType();
      const char *CTy = "uint8_t";
      if (VTy->isIntegerTy(16))
        CTy = "uint16_t";
      else if (VTy->isIntegerTy(32))
        CTy = "uint32_t";
      else if (VTy->isIntegerTy(64))
        CTy = "uint64_t";
      if (!headerDeclaresObject(Name))
        OS << imageObjectSymbolLine(Name)
           << llvmc::storageAlignment(GV.getValueType(), Mod.getDataLayout(),
                                      GV.getAlign().valueOrOne())
           << "extern " << CTy << " " << Name << "; /* 0x"
           << llvm::utohexstr(*parseNdDataSymbol(RawName)) << " */\n";
      EmittedGlobalNames.insert(Name);
      continue;
    }

    if (!GV.hasInitializer()) {
      // Ordinary external objects can be reached through a constant
      // expression too. Their missing initializer means declaration, not
      // absence of storage. Keep the same type and name used by expressions.
      const std::string DeclaredName = globalNameStr(&GV);
      if (!headerDeclaresObject(DeclaredName))
        declare(GV);
      EmittedGlobalNames.insert(DeclaredName);
      continue;
    }
    if (sourceStringOnlyCalledByValue(GV))
      continue;

    // The image's storage stays the image's in one function's output, which
    // reaches its objects by their own names.
    if (OnlyFunction && mirrorsImageStorage(GV)) {
      OS << imageObjectSymbolLine(Name) << "extern "
         << (GV.isConstant() ? "const " : "") << "unsigned char " << Name
         << "[];\n";
      EmittedGlobalNames.insert(Name);
      continue;
    }

    if (const auto Refused = RefusedGlobals.find(&GV);
        Refused != RefusedGlobals.end()) {
      OS << imageObjectSymbolLine(Name);
      declare(GV);
      EmittedGlobalNames.insert(Name);
      auto VA = parseNdDataSymbol(RawName);
      if (!VA)
        VA = parseNdCodePtrSymbol(RawName);
      Opts.RefusedDefinitions->push_back(
          {VA.value_or(0), Name, Refused->second});
      continue;
    }

    auto *Init = GV.getInitializer();
    EmittedGlobalNames.insert(Name);
    // Every declaration below defines it.
    OS << imageObjectSymbolLine(Name);

    // Lifted writable image data can be one byte array with overlapping
    // integer views.  Keep the backing range as an array; printing it as a
    // pointer, or printing each offset as a separate C object, loses those
    // overlaps (including the two ten-byte x87 operands in FPREM samples).
    if (const auto *Array = llvm::dyn_cast<llvm::ArrayType>(GV.getValueType());
        parseNdDataSymbol(RawName) && Array &&
        Array->getElementType()->isIntegerTy(8) &&
        (llvm::isa<llvm::ConstantAggregateZero>(Init) ||
         llvm::isa<llvm::ConstantDataArray>(Init))) {
      writeImageByteArray(GV, Name);
      continue;
    }

    OS << llvmc::storageAlignment(GV.getValueType(), Mod.getDataLayout(),
                                  GV.getAlign().valueOrOne());
    if (auto *CDA = llvm::dyn_cast<llvm::ConstantDataArray>(Init)) {
      if (GV.isConstant() && CDA->isString()) {
        llvm::StringRef Raw = CDA->getAsString();
        while (!Raw.empty() && Raw.back() == '\0')
          Raw = Raw.drop_back();
        if (GV.hasLocalLinkage())
          OS << "static ";
        OS << "const char " << Name << "[" << CDA->getNumElements()
           << "] = " << wrapInitializer("\"" + escapeCString(Raw) + "\"")
           << ";\n";
        continue;
      }
    }

    // Storage arrays retain C array declarations; only SSA values need the
    // record carrier. GEPs and image byte ranges still address this storage.
    if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(GV.getValueType())) {
      if (GV.hasLocalLinkage())
        OS << "static ";
      OS << globalStorageType(GV) << " " << Name << "["
         << Array->getNumElements() << "] = {";
      std::string Elements;
      if (!llvm::isa<llvm::ConstantAggregateZero>(Init))
        for (uint64_t I = 0; I < Array->getNumElements(); ++I) {
          if (I)
            Elements += ", ";
          Elements += constStr(Init->getAggregateElement(unsigned(I)));
        }
      OS << arrayElements(Array->getNumElements(), std::move(Elements))
         << "};\n";
      continue;
    }

    if (GV.hasLocalLinkage())
      OS << "static ";
    OS << globalStorageType(GV) << " " << Name;
    if (!llvm::isa<llvm::ConstantAggregateZero>(Init))
      OS << " = " << wrapInitializer(constStr(Init));
    OS << ";\n";

    // A writable relocation mirror can also hold ordinary public data.
    // Other units need the symbol at its byte offset in this definition.
    // A second definition would split the value that the program updates.
    if (OnlyFunction || !Dbg || !Img || GV.isConstant() ||
        GV.hasLocalLinkage() || Opts.Format != BinaryFormat::COFF)
      continue;
    const auto Base = parseNdCodePtrSymbol(RawName);
    if (!Base)
      continue;
    const uint64_t Bytes =
        Mod.getDataLayout().getTypeAllocSize(GV.getValueType()).getFixedValue();
    for (auto It = ImageDataUses.lower_bound(*Base);
         It != ImageDataUses.end() && It->first - *Base < Bytes; ++It) {
      const auto &[Address, Use] = *It;
      if (Use.CallSlot || Use.AccessBytes.size() != 1 || Opts.userName(Address))
        continue;
      const Symbol *Sym = Img->findSymbolAt(Address);
      if (!Sym || Sym->IsFunc || Sym->IsSection || Sym->Name.empty() ||
          Sym->Origin != NameOrigin::Stated ||
          !llvm::isAlpha(Sym->Name.front()) ||
          !llvm::all_of(Sym->Name,
                        [](char C) { return llvm::isAlnum(C) || C == '_'; }) ||
          GlobalIdentifierAllocator.holds(Sym->Name) ||
          Mod.getNamedValue(Sym->Name))
        continue;
      const auto Object = Dbg->resolveDataObject(Address);
      const uint64_t Offset = Address - *Base;
      if (!Object || !Object->HasLinkerName || Object->Addr != Address ||
          Object->Name != Sym->Name || !Object->Type || !Object->Size ||
          Object->Size != Object->Type->Size || Object->Size > Bytes - Offset ||
          Object->Size != *Use.AccessBytes.begin())
        continue;
      auto [Entry, Unique] = PublicObjects.try_emplace(
          Sym->Name, PublicObject{Name, Offset, Object->Size});
      if (!Unique)
        Entry->second.Storage.clear();
    }
  }
  if (PublicObjects.empty())
    return;
  // C has no declaration for an alias at a nonzero byte offset. Use the
  // compiler's label prefix for both symbols when emitting assembler names.
  OS << "#if (defined(__GNUC__) || defined(__clang__)) && "
        "defined(__USER_LABEL_PREFIX__)\n"
        "#define __NEVERD_LABEL_STRING_I(x) #x\n"
        "#define __NEVERD_LABEL_STRING(x) __NEVERD_LABEL_STRING_I(x)\n"
        "#define __NEVERD_LABEL_PREFIX "
        "__NEVERD_LABEL_STRING(__USER_LABEL_PREFIX__)\n";
  for (const auto &[Name, Object] : PublicObjects) {
    if (Object.Storage.empty() || EmittedGlobalNames.count(Name))
      continue;
    OS << "__asm__(\".globl \" __NEVERD_LABEL_PREFIX \"" << Name << "\\n\"\n"
       << "        \".set \" __NEVERD_LABEL_PREFIX \"" << Name
       << ", \" __NEVERD_LABEL_PREFIX \"" << Object.Storage << " + "
       << Object.Offset << "\\n\"\n"
       << "#if defined(__ELF__)\n"
       << "        \".size \" __NEVERD_LABEL_PREFIX \"" << Name << ", "
       << Object.Size << "\\n\"\n"
       << "#endif\n"
       << ");\n";
  }
  OS << "#undef __NEVERD_LABEL_PREFIX\n"
        "#undef __NEVERD_LABEL_STRING\n"
        "#undef __NEVERD_LABEL_STRING_I\n"
        "#endif\n";
}

void LLVMCWriter::writeReferencedImageObjects(
    llvm::ArrayRef<const llvm::Function *> Fns, llvm::StringRef Text,
    llvm::StringRef Globals) {
  if (!CurMod)
    return;
  std::map<std::string, llvm::Type *> Objs;
  std::map<va_t, const llvm::GlobalVariable *> ByteArrays;
  // An object the function names keeps the type its accesses give it; one
  // whose address alone it takes is as wide as the listing names it.
  auto Declare = [&](const std::string &Name, llvm::Type *Ty, bool Widen) {
    llvm::StringRef Raw = Name;
    if (Raw.empty() || EmittedGlobalNames.count(Name) ||
        Raw.starts_with("__imp_") || Raw.starts_with("_imp_") ||
        Raw.starts_with("??") || Raw.starts_with("ord_") ||
        Raw.contains("??") || headerDeclaresObject(Raw))
      return;
    auto It = Objs.find(Name);
    if (It == Objs.end())
      Objs[Name] = Ty;
    else if (Widen && Ty->isIntegerTy() && It->second->isIntegerTy() &&
             Ty->getIntegerBitWidth() > It->second->getIntegerBitWidth())
      It->second = Ty;
  };
  auto AddressType = [&](va_t VA) {
    unsigned Bytes = 1;
    if (const auto *Widths = Opts.dataAccessWidths())
      if (const auto Width = Widths->at(VA);
          Width && (*Width == 2 || *Width == 4 || *Width == 8))
        Bytes = *Width;
    return llvm::Type::getIntNTy(CurMod->getContext(), Bytes * 8);
  };
  auto Note = [&](const llvm::Value *Ptr, llvm::Type *Ty, bool MayFold) {
    if (!Ty)
      return;
    const uint64_t Size = imageIntegerAccessSize(Ty);
    if (auto Backing = imageByteArrayBacking(Ptr, Size)) {
      if (EmittedGlobalNames.count(globalNameStr(Backing->first)))
        return;
      ByteArrays.emplace(*parseNdDataSymbol(Backing->first->getName()),
                         Backing->first);
      return;
    }
    std::string Name = imageDataCName(Ptr);
    if (Name.empty())
      return;
    if (auto VA = imageDataVA(Ptr)) {
      if (MayFold && foldReadonlyScalar(*VA, static_cast<uint16_t>(Size)))
        return;
    }
    Declare(Name, Ty, /*Widen=*/true);
  };
  for (const llvm::Function *Fn : Fns)
    for (const auto &BB : *Fn)
      for (const auto &Inst : BB) {
        if (auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
          if (!isImportCalleeOnlyLoad(LI))
            Note(LI->getPointerOperand(), LI->getType(), LI->isSimple());
        } else if (auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst))
          Note(SI->getPointerOperand(), SI->getValueOperand()->getType(),
               false);
      }
  // The objects whose addresses the function's constants spell and its text
  // names: a literal shows its text, and a constant the text folds away
  // names nothing.
  // The identifiers the text spells, read once: a whole program's text runs
  // to megabytes, and every address constant asks.
  std::optional<llvm::DenseSet<llvm::StringRef>> Identifiers;
  const auto Spelled = [&](llvm::StringRef Name) {
    if (!Identifiers) {
      Identifiers.emplace();
      const auto Part = [](char C) { return llvm::isAlnum(C) || C == '_'; };
      for (const llvm::StringRef PartText : {Text, Globals}) {
        for (size_t At = 0; At < PartText.size();) {
          if (!Part(PartText[At])) {
            ++At;
            continue;
          }
          const size_t Begin = At;
          while (At < PartText.size() && Part(PartText[At]))
            ++At;
          Identifiers->insert(PartText.slice(Begin, At));
        }
      }
    }
    return Identifiers->contains(Name);
  };
  const auto DeclareAddressed = [&](va_t Addr, const std::string &Name) {
    // A load used solely as a call target prints the imported function.
    // Its IAT address also occurs in the instruction's constants. Seeing
    // the callee's identifier in the call does not establish a data use.
    if (Img && DeclaredCalleeNames.count(Name) && Img->findImportAt(Addr))
      return;
    if (!Name.empty() && Spelled(Name) &&
        (!stringLiteralAt(Img, Dbg, Addr, /*AllowEmpty=*/true, Relocations,
                          &SymbolSizes) ||
         (isImageDataAddress(Addr) &&
          !SymbolSizes.identifiesLiteral(*Img, Dbg, Addr))))
      Declare(Name, AddressType(Addr), /*Widen=*/false);
  };
  llvm::SmallPtrSet<const llvm::Constant *, 32> Seen;
  const auto NoteAddresses = [&](auto &&Self, const llvm::Value *V) -> void {
    const auto *C = llvm::dyn_cast<llvm::Constant>(V);
    if (!C || llvm::isa<llvm::Function>(C) || !Seen.insert(C).second)
      return;
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(C)) {
      if (const auto Addr = codeSectionAddress(*CI);
          Addr && isCodeSectionData(Img, *Addr))
        DeclareAddressed(*Addr, namedImageObject(*Addr));
      return;
    }
    if (C->getType()->isPointerTy())
      if (const auto VA = imageDataVA(C)) {
        DeclareAddressed(*VA, imageDataCName(C));
        return;
      }
    // A global's operand is its initializer, which the function does not
    // spell.
    if (!llvm::isa<llvm::GlobalValue>(C))
      for (const llvm::Use &Op : C->operands())
        Self(Self, Op.get());
  };
  for (const llvm::Function *Fn : Fns)
    for (const auto &BB : *Fn)
      for (const auto &Inst : BB) {
        if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(&Inst))
          if (const auto Pair = selectedImageAddresses(*GEP))
            for (const auto VA : {Pair->first, Pair->second})
              DeclareAddressed(VA, namedImageObject(VA));
        for (const llvm::Use &Op : Inst.operands())
          NoteAddresses(NoteAddresses, Op.get());
      }
  // Initializers can name an interior image alias through a constant GEP,
  // even when no function names that alias. Its declaration precedes the
  // initializer as well as the function bodies, without copying their text.
  for (const auto &Global : CurMod->globals())
    if ((!OnlyFunction || SelectedGlobals.count(&Global)) &&
        Global.hasInitializer() &&
        (!OnlyFunction || !mirrorsImageStorage(Global)))
      NoteAddresses(NoteAddresses, Global.getInitializer());
  // A pointer mirror the environment holds (runtime-filled slots) is no
  // module's to define, but code that reaches it by offset still names it.
  bool Declared = false;
  if (!OnlyFunction && CurMod)
    for (const auto &Global : CurMod->globals())
      if (!Global.hasInitializer() && mirrorsImageStorage(Global))
        if (const std::string Name = globalNameStr(&Global);
            !EmittedGlobalNames.count(Name) && Spelled(Name)) {
          OS << "extern " << typeToCLLVM(Global.getValueType()) << " " << Name
             << ";\n";
          EmittedGlobalNames.insert(Name);
          Declared = true;
        }
  for (const auto &[Base, Array] : ImageTextArrays) {
    if (Array.Bytes.empty() || !Spelled(Array.Name))
      continue;
    OS << "/* neverd.image: 0x" << llvm::utohexstr(Base) << " */\n"
       << "_Alignas(" << limits::kMaxEmbeddedDataAlignment
       << ") static const uint8_t " << Array.Name << "[" << Array.Bytes.size()
       << "] = {";
    std::string Elements;
    for (const auto [I, Byte] : llvm::enumerate(Array.Bytes))
      if (Byte)
        Elements += (Elements.empty() ? "[" : ", [") + std::to_string(I) +
                    "] = " + std::to_string(Byte);
    OS << arrayElements(Array.Bytes.size(), std::move(Elements)) << "};\n";
    Declared = true;
  }
  for (const auto &[Name, Ty] : Objs) {
    OS << imageObjectSymbolLine(Name) << "extern " << typeToCLLVM(Ty) << " "
       << Name << ";\n";
  }
  for (const auto &[Base, GV] : ByteArrays) {
    const std::string Name = namedImageObject(Base);
    OS << imageObjectSymbolLine(Name);
    writeImageByteArray(*GV, Name);
  }
  if (Declared || !Objs.empty() || !ByteArrays.empty())
    OS << "\n";
}

std::string LLVMCWriter::boundImportCallee(const llvm::CallBase &Call) const {
  if (Call.getCalledFunction() ||
      llvm::isa<llvm::InlineAsm>(Call.getCalledOperand()))
    return {};
  const llvm::Value *Slot = Call.getCalledOperand()->stripPointerCasts();
  if (const auto *Load = n32ExtendedCalleeLoad(Slot))
    Slot = Load;
  else if (const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Slot))
    Slot = Cast->getOperand(0);
  const auto *Symbol = llvm::dyn_cast<llvm::GlobalVariable>(Slot);
  const bool CalledSymbol =
      Symbol && Symbol->isDeclaration() && data_symbol::isMarked(*Symbol);
  const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Slot);
  const auto SlotVA =
      Load ? imageDataVA(Load->getPointerOperand()) : std::nullopt;
  // So does the slot of a symbol the image defines itself, which the loader
  // starts at that routine (ownRoutineOfImport).
  const auto OwnRoutineSlot = [&] {
    const Import *Imp = Img->findImportAt(*SlotVA);
    return Imp && Imp->IATAddr == Img->hybridImportSlot(*SlotVA) &&
           ownRoutineOfImport(*Img, *Imp).has_value();
  };
  if (!CalledSymbol &&
      (!Img || !SlotVA ||
       (!Img->ImportStorageSlots.count(*SlotVA) && !OwnRoutineSlot())))
    return {};
  return resolveImportCalleeName(Call.getCalledOperand());
}

std::optional<FunctionSym>
LLVMCWriter::boundSourceDeclaration(const llvm::Function &Fn) const {
  if (!Dbg || Dbg->boundFunctionEntries().empty())
    return std::nullopt;
  auto Entry = rewrite_source::getOriginalVA(Fn);
  if (!Entry) {
    llvm::consumeError(Entry.takeError());
    return std::nullopt;
  }
  if (!*Entry || !llvm::binary_search(Dbg->boundFunctionEntries(), **Entry))
    return std::nullopt;
  return Dbg->resolveFunction(static_cast<va_t>(**Entry));
}

/// These uses observe only the low bits of a machine word.
static bool readsOnlyLowBits(const llvm::User &User, unsigned Bits) {
  if (const auto *Trunc = llvm::dyn_cast<llvm::TruncInst>(&User))
    return Trunc->getDestTy()->getIntegerBitWidth() <= Bits;
  const auto *And = llvm::dyn_cast<llvm::BinaryOperator>(&User);
  if (!And || And->getOpcode() != llvm::Instruction::And)
    return false;
  for (const llvm::Value *Operand : And->operands())
    if (const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(Operand))
      if (Mask->getValue().getActiveBits() <= Bits)
        return true;
  return false;
}

bool LLVMCWriter::canNarrowIntegerParameter(const llvm::Argument &Arg,
                                            const NdType &Declared) {
  const auto *Carrier = Arg.getType();
  if (Declared.Kind != NdTypeKind::Int || !std::has_single_bit(Declared.Size) ||
      (!Carrier->isIntegerTy(32) && !Carrier->isIntegerTy(64)) ||
      Arg.use_empty())
    return false;
  const unsigned Bits = Declared.Size * 8;
  return Bits < Carrier->getIntegerBitWidth() &&
         llvm::all_of(
             Arg.users(),
             [Bits](const llvm::User *Use) {
               return readsOnlyLowBits(*Use, Bits);
             });
}

TypeRef LLVMCWriter::boundIntegerResult(const llvm::Function &Fn) const {
  if (Opts.PreserveLLVMFunctionTypes || Opts.Format != BinaryFormat::COFF ||
      Fn.isDeclaration() || !Fn.getReturnType()->isIntegerTy())
    return {};
  const auto Signature = boundSourceDeclaration(Fn);
  if (!Signature || !Signature->ReturnType ||
      Signature->ReturnType->Kind != NdTypeKind::Int ||
      !libc::fixedIntegerCallArguments(*Signature, Opts.TheArch, Opts.Format,
                                       Dbg) ||
      Signature->Params.size() != Fn.arg_size())
    return {};
  const auto &Result = Signature->ReturnType;
  const unsigned Bits = Result->Size * 8;
  if (Bits > Fn.getReturnType()->getIntegerBitWidth())
    return {};
  if (Bits < Fn.getReturnType()->getIntegerBitWidth())
    for (const llvm::Use &Use : Fn.uses()) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(Use.getUser());
      if (!Call || !Call->isCallee(&Use) ||
          !llvm::all_of(Call->users(), [=](const llvm::User *User) {
            return readsOnlyLowBits(*User, Bits);
          }))
        return {};
    }
  return Result;
}

// A direct call can still have a machine-word result when the definition is
// outside the selection. Neither the name nor a discarded result proves void.
// Use the same entry's authenticated return and fixed argument placement.
static std::optional<FunctionSym>
nativeVoidDeclaration(const llvm::Function &Fn, const DebugContext &Debug,
                      const CEmitterOptions &Opts) {
  if (!Debug.hasAuthenticatedFunctionSignatures())
    return std::nullopt;
  auto Entry = rewrite_source::getOriginalVA(Fn);
  if (!Entry) {
    llvm::consumeError(Entry.takeError());
    return std::nullopt;
  }
  if (!*Entry || Debug.resolveAuthenticatedReturnValueState(**Entry).Kind !=
                     AuthenticatedReturnKind::NoValue)
    return std::nullopt;
  auto Source = Debug.resolveCallee(**Entry);
  if (!Source || Source->Addr != **Entry || !Source->ReturnType ||
      Source->ReturnType->Kind != NdTypeKind::Void ||
      !libc::fixedIntegerCallArguments(*Source, Opts.TheArch, Opts.Format,
                                       &Debug))
    return std::nullopt;
  return Source;
}

void LLVMCWriter::prepareSourceImportPrototypes(llvm::Module &Mod) {
  SourceImportPrototypes.clear();
  if (!Dbg || Opts.PreserveLLVMFunctionTypes)
    return;
  std::set<std::string> Rejected;
  const unsigned PointerBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  const auto Scalar = [&](const TypeRef &Type) {
    const bool Floating =
        Type && Type->Kind == NdTypeKind::Float &&
        (Type->Size == sizeof(float) || Type->Size == sizeof(double));
    return Type && Type->Size && (Floating || Type->Size <= PointerBytes) &&
           (Type->Kind != NdTypeKind::Ptr || Type->Size == PointerBytes) &&
           (Floating || Type->Kind == NdTypeKind::Int ||
            Type->Kind == NdTypeKind::Ptr ||
            (Type->Kind == NdTypeKind::Struct && Type->IsEnum)) &&
           hasCSpelling(Type);
  };
  for (const auto &Fn : Mod) {
    if (Fn.isDeclaration() || !SelectedFunctions.contains(Fn))
      continue;
    for (const auto &Block : Fn)
      for (const auto &Inst : Block) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
        if (!Call || libraryCallee(*Call))
          continue;
        // With opaque pointers one call can use the same declaration with
        // a different function type. getCalledFunction() misses that use,
        // but it still prevents changing the declaration for other calls.
        const auto *Direct =
            llvm::dyn_cast<llvm::Function>(Call->getCalledOperand());
        if (Direct && (!Direct->isDeclaration() || Direct->isIntrinsic()))
          continue;
        const std::string Name =
            Direct ? functionIdentifier(*Direct) : boundImportCallee(*Call);
        if (Name.empty() || Rejected.count(Name))
          continue;
        if (Direct && Direct->getFunctionType() != Call->getFunctionType()) {
          SourceImportPrototypes.erase(Name);
          Rejected.insert(Name);
          continue;
        }
        // A declaration for an omitted local body can share its name with an
        // unrelated system-header routine. Its bound entry owns the call.
        auto Source = Direct ? boundSourceDeclaration(*Direct) : std::nullopt;
        if (!Source)
          Source = Dbg->resolvePrototype(
              Direct ? cNameOfGlobal(Direct->getName(), true)
                     : importCalleeCName(Call->getCalledOperand()));
        // A selected C library header can know routines absent from the
        // compact builtin registry. Its exact scalar ABI is the same source
        // contract used for other imported prototypes; keep the carrier
        // checks below before replacing a machine declaration or argument.
        const bool Native = !Source || (Source->PrototypeLibrary.empty() &&
                                        !Source->ExplicitEntryDeclaration);
        if (Native) {
          if (!Direct)
            continue;
          Source = nativeVoidDeclaration(*Direct, *Dbg, Opts);
          if (!Source)
            continue;
        }
        bool Fits =
            Source->PlatformConvention &&
            Source->CallConv != DebugCallConv::Fastcall &&
            Source->CallConv != DebugCallConv::Thiscall && Source->ReturnType &&
            (!Source->IsVariadic ||
             libc::variadicCallArguments(*Source, Opts.TheArch, Opts.Format)
                 .has_value());
        const auto Wide =
            i386WideStackArguments(*Source, Opts.TheArch, Opts.Format);
        const bool Whole =
            Wide && matchesWholeStackArguments(
                        *Wide, Call->arg_size(), [&](size_t I) -> uint64_t {
                          auto *Type = Call->getArgOperand(I)->getType();
                          if (!(Type->isIntegerTy() || Type->isPointerTy()))
                            return 0;
                          const auto Bits = Mod.getDataLayout()
                                                .getTypeSizeInBits(Type)
                                                .getFixedValue();
                          return Bits % 8 == 0 ? Bits / 8 : 0;
                        });
        std::vector<TypeRef> Parameters;
        bool ScalarParameters = true;
        for (const auto &Param : Source->Params) {
          ScalarParameters &=
              Scalar(Param.second) || (Whole && hasCSpelling(Param.second));
          Parameters.push_back(Param.second);
        }
        const auto Floating = Fits ? libc::floatingCallArguments(
                                         *Source, Opts.TheArch, Opts.Format)
                                   : std::nullopt;
        // HFA parameters are LLVM arrays, preserving whole-record stack
        // allocation. Admit only the shared, exact source signature.
        if (Fits && Floating &&
            (!Floating->ParameterElements.empty() ||
             Floating->ReturnElements)) {
          if (Call->getFunctionType() ==
              floatingCallType(Mod.getContext(), *Floating))
            SourceImportPrototypes.insert_or_assign(Name, *Source);
          else {
            SourceImportPrototypes.erase(Name);
            Rejected.insert(Name);
          }
          continue;
        }
        const auto Record =
            Fits && !ScalarParameters
                ? c_library::standaloneIntegerRecord(*Source, Opts)
                : std::nullopt;
        Fits &= ScalarParameters || Record.has_value();
        const auto Layout =
            Fits && !Floating
                ? integerCallArguments(Opts.TheArch, Opts.Format,
                                       Source->ReturnType, Parameters)
                : std::nullopt;
        // Local scalar register declarations use the shared dense carrier
        // layout. Stack and floating signatures require their bound adapters.
        // Every call below must still agree on argument and result carriers.
        const auto FixedInteger = Fits ? libc::fixedIntegerCallArguments(
                                             *Source, Opts.TheArch, Opts.Format)
                                       : std::nullopt;
        const bool ScalarRegisters = Layout && !Source->IsVariadic &&
                                     Source->ParamEntryLocations.empty() &&
                                     !Layout->ResultPointer &&
                                     Layout->Positions == Layout->Registers;
        if (isUserFunctionDeclaration(*Source) && !Floating && !FixedInteger &&
            !ScalarRegisters)
          continue;
        if (Record) {
          const auto Bound = bindLLVMIntegerCallArguments(
              *Call, *Record, Opts.TheArch, Opts.Format);
          const bool Located = Record->Positions == Record->Registers ||
                               getLLVMArgumentStackLayout(*Call).SlotBytes != 0;
          Fits &=
              Located && Bound &&
              c_library::matchesIntegerRecordOperands(
                  *Bound, Call->arg_size(), [&](unsigned Index) -> uint64_t {
                    auto *T = Call->getArgOperand(Index)->getType();
                    if (!T->isIntegerTy() && !T->isPointerTy())
                      return 0;
                    if (T->isPointerTy() && T->getPointerAddressSpace())
                      return 0;
                    return Mod.getDataLayout()
                        .getTypeStoreSize(T)
                        .getFixedValue();
                  });
        } else
          Fits &= (Floating || Whole ||
                   (Layout && Layout->Positions == Parameters.size())) &&
                  (Source->IsVariadic ? Parameters.size() <= Call->arg_size()
                                      : Parameters.size() == Call->arg_size());
        for (unsigned I = 0; Fits && !Record && I < Parameters.size(); ++I) {
          auto *Carrier = Call->getArgOperand(I)->getType();
          if (Parameters[I]->Kind == NdTypeKind::Float) {
            Fits &= Floating && Carrier->isFloatingPointTy() &&
                    Mod.getDataLayout().getTypeStoreSize(Carrier) ==
                        Parameters[I]->Size;
            continue;
          }
          if (!(Carrier->isIntegerTy() || Carrier->isPointerTy()) ||
              (Carrier->isPointerTy() && Carrier->getPointerAddressSpace())) {
            Fits = false;
            break;
          }
          // Unlike an explicit interface, an omitted native body cannot
          // prove that an input's upper bits go unused.
          const auto Bytes = Mod.getDataLayout().getTypeStoreSize(Carrier);
          Fits &= (Floating || Whole ||
                   (!Layout->Parameters[I].Indirect &&
                    Layout->Parameters[I].Pieces.size() == 1 &&
                    Layout->Parameters[I].Pieces[0].Argument == I)) &&
                  (Native ? Bytes == Parameters[I]->Size
                          : Bytes >= Parameters[I]->Size);
        }
        if (Fits && Source->ReturnType->Kind == NdTypeKind::Void)
          Fits = Call->getType()->isVoidTy() || !valueFeedsPrintedUse(Call);
        else if (Fits && Source->ReturnType->Kind == NdTypeKind::Float)
          Fits = Floating && Call->getType()->isFloatingPointTy() &&
                 Mod.getDataLayout().getTypeStoreSize(Call->getType()) ==
                     Source->ReturnType->Size;
        else if (Fits && Opts.TheArch == Arch::X64 &&
                 Opts.Format == BinaryFormat::COFF && Layout &&
                 !Layout->ResultPointer && Source->PrototypeFromHeader &&
                 !isUserFunctionDeclaration(*Source) && !Source->IsVariadic &&
                 Source->ParamEntryLocations.empty() &&
                 Source->ReturnType->Kind == NdTypeKind::Struct &&
                 !Source->ReturnType->IsEnum &&
                 Source->ReturnType->Passing == NdRecordPassing::ByValue &&
                 Source->ReturnType->Size &&
                 Call->getType()->isIntegerTy(Source->ReturnType->Size * 8)) {
          // Win64 placement proves the C record returns directly in RAX.
          // Keep the checked parameters and spell the exact integer carrier
          // instead of losing the entire prototype (f() means f(void) in C23).
          Source->ReturnType = NdType::makeInt(Source->ReturnType->Size, false);
          Source->PortablePrototypeDeclaration.clear();
        } else if (Fits)
          Fits =
              Scalar(Source->ReturnType) && (Call->getType()->isIntegerTy() ||
                                             Call->getType()->isPointerTy());
        // A local declaration does not prove the upper bits of a wider
        // machine result. Keep that result's carrier when it remains live.
        if (Fits && isUserFunctionDeclaration(*Source) &&
            (Source->ReturnType->Kind == NdTypeKind::Int ||
             (Source->ReturnType->Kind == NdTypeKind::Struct &&
              Source->ReturnType->IsEnum)) &&
            Mod.getDataLayout().getTypeStoreSize(Call->getType()) >
                Source->ReturnType->Size)
          Fits = !valueFeedsPrintedUse(Call) ||
                 llvm::all_of(Call->users(), [&](const llvm::User *User) {
                   if (readsOnlyLowBits(*User, Source->ReturnType->Size * 8))
                     return true;
                   // A direct return forwards only the enclosing definition's
                   // declared bits if its own consumers pass the same check.
                   const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(User);
                   const TypeRef Return =
                       Ret ? boundIntegerResult(Fn) : TypeRef{};
                   return Return && Return->Size <= Source->ReturnType->Size;
                 });
        if (Fits)
          SourceImportPrototypes.insert_or_assign(Name, *Source);
        else {
          SourceImportPrototypes.erase(Name);
          Rejected.insert(Name);
        }
      }
  }
}

const FunctionSym *
LLVMCWriter::sourceImportCallee(const llvm::CallBase &Call) const {
  if (SourceImportPrototypes.empty())
    return nullptr;
  const auto *Direct = Call.getCalledFunction();
  const std::string Name =
      Direct ? functionIdentifier(*Direct) : boundImportCallee(Call);
  const auto It = SourceImportPrototypes.find(Name);
  return It == SourceImportPrototypes.end() ? nullptr : &It->second;
}

std::optional<SourceFunctionTypeHint>
LLVMCWriter::mipsRecordDeclaration(const llvm::Function &Function) const {
  if (!Img || !Dbg || !Function.hasFnAttribute(LLVMMIPSRecordCall))
    return std::nullopt;
  auto Entry = rewrite_source::getOriginalVA(Function);
  if (!Entry) {
    llvm::consumeError(Entry.takeError());
    return std::nullopt;
  }
  return *Entry ? mips::recordSourceABI(*Img, *Dbg, **Entry) : std::nullopt;
}

std::string LLVMCWriter::sourceImportDeclaration(const FunctionSym &Function,
                                                 llvm::StringRef Name) {
  std::string Params;
  CProjectionIdentifierAllocator Names;
  for (const auto &Param : Function.Params)
    reservePrototypeTypeNames(Names, typeToC(Param.second));
  for (const auto &[ParamName, Type] : Function.Params) {
    if (!Params.empty())
      Params += ", ";
    noteDeclarationType(Type);
    const std::string ParameterName = Names.allocate(ParamName, "arg");
    Params += Type->Kind == NdTypeKind::Struct && !Type->IsEnum &&
                      c_library::standaloneIntegerRecord(Function, Opts)
                  ? c_detail::recordCallType(Type, Opts) + " " + ParameterName
                  : declarationToC(Type, ParameterName);
  }
  if (Function.IsVariadic)
    Params += Params.empty() ? "..." : ", ...";
  noteDeclarationType(Function.ReturnType);
  const std::string Convention =
      c_library::headerConvention(Function, Opts.TheArch).str();
  if (const auto Declaration =
          c_library::portableScalarDeclaration(Function, Name);
      !Declaration.empty())
    return Convention + Declaration.str();
  // This convention belongs to the imported function. Keeping it inside
  // the return declarator would attach it to a returned callback instead.
  return Convention +
         declarationToC(Function.ReturnType,
                        Name.str() + "(" + (Params.empty() ? "void" : Params) +
                            ")");
}

const libc::LibCPrototype *LLVMCWriter::addressedImportPrototype(
    const llvm::GlobalVariable &Global) const {
  if (!data_symbol::isImport(Global))
    return nullptr;
  const auto Name = cNameOfGlobal(Global.getName(), true);
  return userDeclaresRoutine(Name) ? nullptr
                                   : libc::libcPrototype(Name, Opts.Format);
}

LLVMCWriter::LibraryCallee
LLVMCWriter::libraryCallee(const llvm::CallBase &Call) const {
  if (Opts.PreserveLLVMFunctionTypes)
    return {};
  if (const llvm::Function *Callee = Call.getCalledFunction()) {
    // The module's own definition is its code, and another routine it
    // declares is declared as its calls type it (writeForwardDecls), unless
    // a header declares it, as one an LLVM intrinsic prints as may be.
    if (!Callee->isDeclaration())
      return {};
    // One the user declares is declared as the user does.
    if (!Callee->isIntrinsic() &&
        userDeclaresRoutine(cNameOfGlobal(Callee->getName(), true)))
      return {};
    std::string Name;
    if (!Callee->isIntrinsic())
      Name = functionIdentifier(*Callee);
    else if (const char *Mapped =
                 llvmIntrinsicToCName(Callee->getName().str().c_str()))
      Name = Mapped;
    if (Name.empty())
      return {};
    if (libc::headerFor(Name, Opts.Format))
      return {std::move(Name), nullptr};
    // A routine the runtime's tables type is declared from them, as its
    // import is (writeForwardDecls, writeImportCalleeDecls).
    if (!Callee->isIntrinsic())
      if (const libc::LibCPrototype *Prototype =
              libc::libcPrototype(Name, Opts.Format))
        return {std::move(Name), Prototype};
    return {};
  }
  if (llvm::isa<llvm::InlineAsm>(Call.getCalledOperand()))
    return {};
  // A routine called through its import has the declaration a direct call
  // to it would: its header's, or the runtime tables' where the unit
  // declares it from them.
  if (std::string Name = resolveImportCalleeName(Call.getCalledOperand());
      !Name.empty() && libc::headerFor(Name, Opts.Format) &&
      !userDeclaresRoutine(Name))
    return {std::move(Name), nullptr};
  std::string Name = boundImportCallee(Call);
  if (Name.empty() || userDeclaresRoutine(Name))
    return {};
  if (FunctionIdentifierNames.contains(Name)) {
    // A direct declaration and a call through the IAT can name the same
    // runtime routine. writeForwardDecls writes the table's prototype once
    // for both. A local definition or a renamed identifier proves no such
    // agreement.
    const llvm::Function *Declared = Call.getModule()->getFunction(Name);
    if (!Declared || !Declared->isDeclaration() || Declared->isIntrinsic() ||
        functionIdentifier(*Declared) != Name)
      return {};
  }
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(Name, Opts.Format))
    return {std::move(Name), Prototype};
  return {};
}

namespace {
/// Floating and vector arguments require the fixed prototype. In particular,
/// an ellipsis would promote a scalar float to double at the call.
bool canUseSyntheticMemberPrototype(const llvm::Function &Fn) {
  return llvm::none_of(Fn.getFunctionType()->params(), [](llvm::Type *Type) {
    return Type->isFloatingPointTy() || Type->isVectorTy();
  });
}
} // namespace

std::string LLVMCWriter::callResult(const llvm::CallBase &Call,
                                    std::string Expr,
                                    const MsvcCallee *Synthetic) const {
  llvm::Type *Type = Call.getType();
  if (const auto *Callee = Call.getCalledFunction())
    if (const auto Complex = readLLVMSourceComplexResult(
            Callee->getReturnType(), Callee->getAttributes()))
      return c_detail::sourceComplexToRecord(typeToC(Complex),
                                             typeToCLLVM(Type), Expr);
  if (!Type->isIntegerTy() && !Type->isPointerTy() &&
      !Type->isFloatingPointTy())
    return Expr;
  if (const auto *Source = sourceImportCallee(Call)) {
    if (Source->ReturnType->Kind == NdTypeKind::Void)
      throw std::runtime_error("A void import has a live machine result");
    if (Source->ReturnType->Kind == NdTypeKind::Float) {
      if (!Type->isFloatingPointTy() ||
          Type->getPrimitiveSizeInBits() != Source->ReturnType->Size * 8)
        throw std::runtime_error(
            "A floating import has an incompatible machine result");
      return Expr;
    }
    // Source signedness must not sign-extend the low return-register bits
    // into the machine carrier. Pointers similarly convert through uintptr_t.
    const std::string Bits =
        Source->ReturnType->Kind == NdTypeKind::Ptr
            ? "uintptr_t"
            : typeToC(NdType::makeInt(Source->ReturnType->Size, false));
    return "((" + typeToCLLVM(Type) + ")(" + Bits + ")(" + Expr + "))";
  }
  // A callee that returns nothing leaves its result register undefined, of
  // which zero is a stable choice, as an undefined value's is.
  const std::string Undefined = "(" + Expr + ", (" + typeToCLLVM(Type) + ")0)";
  if (calleeReturnsNothing(Call))
    return Undefined;
  if (const auto *Callee = Call.getCalledFunction();
      Callee && Type->isIntegerTy() && !needsCallSiteCType(Call)) {
    // The synthetic declaration, like a projected definition, may return
    // a pointer where LLVM carries the address in an integer register.
    const bool MemberPointer =
        Synthetic &&
        (Synthetic->ReturnKind == MsvcReturnKind::VoidPtr ||
         Synthetic->ReturnKind == MsvcReturnKind::WCharPtr) &&
        canUseSyntheticMemberPrototype(*Callee);
    if (MemberPointer || definitionSourceTypes(*Callee).Result.Type)
      return "((" + typeToCLLVM(Type) + ")(uintptr_t)(" + Expr + "))";
  }
  const LibraryCallee Library = libraryCallee(Call);
  if (!Library)
    return Expr;
  const std::optional<libc::LibCResult> Result =
      libc::libcResult(Library.Name, libcVariant());
  if (!Result)
    return Expr;
  // C does not convert the pointer a routine returns to the integer the
  // machine holds it in.
  if (*Result == libc::LibCResult::Pointer && Type->isIntegerTy())
    return "((" + typeToCLLVM(Type) + ")(uintptr_t)" + Expr + ")";
  if (*Result == libc::LibCResult::Void)
    return Undefined;
  return Expr;
}

void LLVMCWriter::writeImportCalleeDecls(llvm::Module &Mod) {
  const c_library::ImportPops StdcallPops =
      Img ? c_library::stdcallImportPops(*Img) : c_library::ImportPops();
  // Each import with the type its calls return, and for a stdcall one the
  // types they pass; one whose calls disagree is left to them.
  struct ImportCalls {
    std::optional<std::string> Return;
    std::optional<std::vector<std::string>> Params;
  };
  std::map<std::string, ImportCalls> Imports;
  const llvm::DataLayout &Layout = Mod.getDataLayout();
  // Each routine the runtime's tables type, with their prototype.
  std::map<std::string, const libc::LibCPrototype *> Typed;
  // The imports a weak reference names, whose null address the code tests
  // (`__gmon_start__`).
  std::set<std::string> Weak;
  for (const llvm::Function &Fn : Mod) {
    if (Fn.isDeclaration() || !SelectedFunctions.contains(Fn))
      continue;
    for (const llvm::BasicBlock &Block : Fn)
      for (const llvm::Instruction &Inst : Block) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
        if (!Call)
          continue;
        // A call through a slot the loader binds names another module's
        // routine, in the import table or outside it (an ELF GOT entry), as
        // does a call to the symbol such a slot holds, which the slot's load
        // folds to.  One a header the unit includes declares keeps that
        // prototype, and one the runtime's tables type (RaiseException) takes
        // theirs (libraryCallee); any other, such as most of the Windows API,
        // is declared as the machine calls it.
        std::string Name = boundImportCallee(*Call);
        if (Name.empty() || FunctionIdentifierNames.contains(Name) ||
            (libc::headerFor(Name, Opts.Format) && !userDeclaresRoutine(Name)))
          continue;
        if (const auto *Symbol = llvm::dyn_cast<llvm::GlobalValue>(
                Call->getCalledOperand()->stripPointerCasts());
            Symbol && Symbol->hasExternalWeakLinkage())
          Weak.insert(Name);
        if (const LibraryCallee Library = libraryCallee(*Call);
            Library.Prototype) {
          Typed.emplace(Library.Name, Library.Prototype);
          continue;
        }
        const std::string Return = typeToCLLVM(Call->getType());
        // A stdcall routine pops the arguments its calls push, which a C
        // compiler leaves to it only by its declaration: the call's, where
        // they fill the slots its name spells.
        std::optional<std::vector<std::string>> Params;
        if (const auto Pops = StdcallPops.find(Name);
            Pops != StdcallPops.end() && Pops->second) {
          uint64_t Pushed = 0;
          Params.emplace();
          for (const llvm::Use &Argument : Call->args()) {
            Pushed += llvm::alignTo(
                Layout.getTypeStoreSize(Argument->getType()).getFixedValue(),
                4);
            Params->push_back(typeToCLLVM(Argument->getType()));
          }
          if (Pushed != *Pops->second)
            Params.reset();
        }
        const auto [Import, Added] =
            Imports.try_emplace(Name, ImportCalls{Return, Params});
        if (Added)
          continue;
        if (Import->second.Return && *Import->second.Return != Return)
          Import->second.Return.reset();
        if (Import->second.Params != Params)
          Import->second.Params.reset();
      }
  }
  auto Extern = [&](const std::string &Name) {
    return Weak.count(Name) ? "extern __attribute__((weak)) " : "extern ";
  };
  for (const auto &[Name, Prototype] : Typed) {
    c_library::writeExtern(OS, *Prototype, Name, Opts.TheArch, Opts.Format,
                           Weak.count(Name));
    DeclaredCalleeNames.insert(Name);
  }
  for (const auto &[Name, Calls] : Imports) {
    if (!Calls.Return)
      continue;
    DeclaredCalleeNames.insert(Name);
    // One the user declares under another identifier links by its name.
    std::string Label;
    const auto Link = UserImportLinkNames.find(Name);
    const auto Symbol = CallableImportSymbols.find(Name);
    if (Link != UserImportLinkNames.end() ||
        (Symbol != CallableImportSymbols.end() && Symbol->second != Name)) {
      llvm::raw_string_ostream Spelled(Label);
      Spelled << " __asm__(\"";
      Spelled.write_escaped(symbolOfCName(
          Link != UserImportLinkNames.end() ? Link->second : Symbol->second,
          Opts.Format, Opts.TheArch));
      Spelled << "\")";
    }
    if (const auto Source = SourceImportPrototypes.find(Name);
        Source != SourceImportPrototypes.end()) {
      OS << Extern(Name) << sourceImportDeclaration(Source->second, Name)
         << Label << ";\n";
      continue;
    }
    // Unprototyped, the declaration takes the arguments the machine passed.
    if (!Calls.Params) {
      OS << Extern(Name) << *Calls.Return << " " << Name << "()" << Label
         << ";\n";
      continue;
    }
    OS << Extern(Name) << "__attribute__((stdcall)) " << *Calls.Return << " "
       << Name << "(";
    for (size_t I = 0; I < Calls.Params->size(); ++I)
      OS << (I ? ", " : "") << (*Calls.Params)[I];
    OS << (Calls.Params->empty() ? "void" : "") << ")" << Label << ";\n";
  }
}

void LLVMCWriter::collectImageDataUses(llvm::Module &Mod) {
  // Image data is named by its address, from the image or from the module's
  // data globals.
  ImageDataUses.clear();
  const llvm::DataLayout &Layout = Mod.getDataLayout();
  for (const llvm::Function &Fn : Mod)
    for (const llvm::BasicBlock &Block : Fn)
      for (const llvm::Instruction &Inst : Block) {
        const llvm::Value *Pointer = nullptr;
        llvm::Type *Type = nullptr;
        if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
          Pointer = Load->getPointerOperand();
          Type = Load->getType();
        } else if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
          Pointer = Store->getPointerOperand();
          Type = Store->getValueOperand()->getType();
        } else if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
          // A call through a pointer the image holds.
          if (Call->getCalledFunction())
            continue;
          const llvm::Value *Callee =
              Call->getCalledOperand()->stripPointerCasts();
          if (const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Callee))
            Callee = Cast->getOperand(0);
          if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Callee))
            if (auto VA = imageDataVA(Load->getPointerOperand()))
              ImageDataUses[*VA].CallSlot = true;
          continue;
        }
        if (!Pointer || !Type || !Type->isSized())
          continue;
        if (auto VA = imageDataVA(Pointer))
          ImageDataUses[*VA].AccessBytes.insert(
              Layout.getTypeStoreSize(Type).getFixedValue());
      }
}

std::string LLVMCWriter::sourceScalarType(llvm::Type *T, bool Signed) const {
  if (Signed && (T->isIntegerTy(8) || T->isIntegerTy(16) ||
                 T->isIntegerTy(32) || T->isIntegerTy(64)))
    return "int" + std::to_string(T->getIntegerBitWidth()) + "_t";
  return typeToCLLVM(T);
}

std::string
LLVMCWriter::sourceFunctionResultType(const llvm::Function &Function) const {
  if (const TypeRef Bound = boundIntegerResult(Function))
    return typeToC(NdType::makeInt(Bound->Size, Bound->IsSigned));
  if (const auto Complex = readLLVMSourceComplexResult(
          Function.getReturnType(), Function.getAttributes()))
    return typeToC(Complex);
  if (pairResultCarrier(Function))
    return "uint64_t";
  return sourceScalarType(Function.getReturnType(),
                          Function.hasFnAttribute(LLVMSourceSignedResult));
}

llvm::StringRef
LLVMCWriter::definitionConvention(const llvm::Function &Fn) const {
  if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
      Fn.getName().ends_with("_thunk") && !Fn.isDeclaration()) {
    const auto *Image = Img ? Img : Opts.Image;
    auto Entry = rewrite_source::getOriginalVA(Fn);
    if (!Entry)
      llvm::consumeError(Entry.takeError());
    else if (Image && *Entry &&
             isX86LinuxPreemptDefinition(*Image, **Entry, Fn.getName()))
      return X86LinuxPreemptConvention;
  }
  if (Opts.TheArch != Arch::X86 || Fn.isVarArg())
    return {};
  if (Fn.hasFnAttribute(LLVMSourceI386ECXArgument)) {
    if (Fn.arg_size() != 1 || !Fn.getArg(0)->getType()->isIntegerTy(32))
      throw std::invalid_argument("Invalid i386 ECX argument");
    return I386ECXConvention;
  }
  if (const auto Attr = Fn.getFnAttribute(LLVMSourceI386Regparm);
      Attr.isValid())
    return i386RegparmAttribute(Attr.getValueAsString(), Fn.arg_size());
  if (Fn.isDeclaration())
    return {};
  if (Fn.getCallingConv() == llvm::CallingConv::X86_StdCall)
    return "__attribute__((stdcall)) ";
  if (Opts.PreserveLLVMFunctionTypes || Opts.Format != BinaryFormat::COFF ||
      Fn.getCallingConv() != llvm::CallingConv::C)
    return {};
  const auto Signature = boundSourceDeclaration(Fn);
  if (!Signature || Signature->CallConv != DebugCallConv::Stdcall ||
      Signature->Params.size() != Fn.arg_size() ||
      !libc::hasFixedPlatformCallDeclaration(*Signature, Dbg))
    return {};
  // With no arguments the stack conventions differ only in linkage.
  // For a loader entry called from outside this module, the address-bound
  // signature also tells the C compiler which argument words it must pop.
  if (!Fn.arg_empty()) {
    const auto *Image = Img ? Img : Opts.Image;
    if (!Image || Image->IsRelocatable || !Image->Entry ||
        Image->Entry != Signature->Addr || !Fn.hasExternalLinkage() ||
        !Fn.use_empty())
      return {};
    const auto Word = [&](const TypeRef &Type, const llvm::Type *Carrier) {
      const auto Width = Image->getPointerSize();
      return Type && Type->Size == Width &&
             (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr) &&
             (Carrier->isIntegerTy(Width * 8) ||
              (Carrier->isPointerTy() && !Carrier->getPointerAddressSpace()));
    };
    if (!Word(Signature->ReturnType, Fn.getReturnType()))
      return {};
    for (const auto &Arg : Fn.args())
      if (Fn.getAttributes().hasParamAttrs(Arg.getArgNo()) ||
          !Word(Signature->Params[Arg.getArgNo()].second, Arg.getType()))
        return {};
  }
  return "__attribute__((stdcall)) ";
}

std::string LLVMCWriter::sourceFunctionDeclaration(
    const llvm::Function &Fn, llvm::StringRef Declarator,
    std::optional<PrototypeParameters> Params) {
  auto *FT = Fn.getFunctionType();
  const unsigned Count = Params ? Params->Fixed : FT->getNumParams();
  const bool Variadic = Params ? Params->Variadic : FT->isVarArg();
  std::string Result = definitionConvention(Fn).str() +
                       sourceFunctionResultType(Fn) + " " + Declarator.str() +
                       "(";
  if (Count == 0 && !Variadic) {
    Result += "void";
  } else if (Count) {
    const auto &Types = definitionSourceTypes(Fn);
    for (unsigned I = 0; I < Count; ++I) {
      if (I)
        Result += ", ";
      if (Fn.isDeclaration() && I < Types.Parameters.size() &&
          Types.Parameters[I].Type) {
        noteDeclarationType(Types.Parameters[I].Type);
        Result += Types.Parameters[I].declaration();
        continue;
      }
      if (auto It = Types.NarrowIntegers.find(I);
          It != Types.NarrowIntegers.end())
        Result += typeToC(It->second);
      else
        Result += sourceScalarType(
            FT->getParamType(I),
            Fn.getAttributes().hasParamAttr(I, LLVMSourceSignedParameter));
    }
    if (Variadic)
      Result += ", ...";
  }
  // ISO C before C23 cannot spell only `...`: preserve the existing
  // unprototyped projection rather than inventing a fixed argument.
  return Result + ")";
}

/// The stack bytes the first \p Count parameters of \p Fn take on i386,
/// each a multiple of four.
static uint64_t argumentSlotBytes(const llvm::Function &Fn, unsigned Count) {
  const llvm::DataLayout &Layout = Fn.getParent()->getDataLayout();
  uint64_t Bytes = 0;
  for (unsigned I = 0; I < Count; ++I)
    Bytes += llvm::alignTo(
        Layout.getTypeStoreSize(Fn.getFunctionType()->getParamType(I))
            .getFixedValue(),
        4);
  return Bytes;
}

const char *LLVMCWriter::mipsModeAttribute(const llvm::Function &Function,
                                           bool HasBody) {
  const auto Mode = mips::instructionModeFromLLVM(Function);
  UsesMicroMIPSAttribute |= HasBody && Mode == InstructionMode::MicroMIPS;
  UsesMicroMIPSReferenceAttribute |=
      !HasBody && Mode == InstructionMode::MicroMIPS;
  UsesMIPS16Attribute |= Mode == InstructionMode::MIPS16;
  return mips::instructionModeCAttribute(Mode, HasBody);
}

// LLVM keeps only the low double result. Require the original single XMM
// argument on every use before giving the integer carrier a vector ABI.
static bool win32SSE2MathCalls(const llvm::Function &Fn,
                               const BinaryImage *Image) {
  if (!Fn.hasExternalLinkage() || Fn.isVarArg() || Fn.arg_size() != 1 ||
      !Fn.getArg(0)->getType()->isIntegerTy(c_stub::XMMBytes * 8) ||
      !Fn.getReturnType()->isIntegerTy(64) || Fn.use_empty() ||
      Fn.getCallingConv() != llvm::CallingConv::C)
    return false;
  auto Original = rewrite_source::getOriginalVA(Fn);
  if (!Original) {
    llvm::consumeError(Original.takeError());
    return false;
  }
  if (!*Original ||
      !c_stub::win32SSE2MathImport(Image, Fn.getName(), **Original))
    return false;
  for (const llvm::User *Use : Fn.users()) {
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(Use);
    if (!Call || Call->getCalledFunction() != &Fn ||
        Call->getCallingConv() != Fn.getCallingConv() ||
        getLLVMArgumentBanks(*Call) != std::pair{0U, 1U})
      return false;
  }
  return true;
}

bool LLVMCWriter::isLinuxVerwObject(const llvm::Function &Fn) const {
  if (Fn.getName() != "x86_verw_sel" || !EmitFunctionWrapper || !Img ||
      Fn.isDeclaration() || !Fn.use_empty())
    return false;
  auto Address = rewrite_source::getOriginalVA(Fn);
  if (!Address)
    throw std::invalid_argument(llvm::toString(Address.takeError()));
  return *Address && x86LinuxVerwSelector(*Img, **Address, Fn.getName());
}

void LLVMCWriter::writeForwardDecls(llvm::Module &Mod) {
  const c_library::ImportPops StdcallPops =
      Img ? c_library::stdcallImportPops(*Img) : c_library::ImportPops();
  std::set<std::string> SyntheticRecords;
  // An import whose identifier is not its symbol links by the symbol, which
  // a comment spells as its language does: the label and the comment.
  const auto LinkLabel = [&](const llvm::Function &Fn, llvm::StringRef Name) {
    std::pair<std::string, std::string> Spelled;
    if (!Fn.isDeclaration())
      return Spelled;
    // Identifier allocation may have recovered the image symbol from a
    // synthesized LLVM declaration. The linker label must use that same
    // identity, including when another declaration already uses its stem.
    const auto Found = FunctionSpellings.find(&Fn);
    if (Found == FunctionSpellings.end())
      throw std::logic_error("missing LLVM C declaration spelling");
    const llvm::StringRef CName = Found->second.Symbol;
    // A copy in the image has an address-qualified stem. A collision
    // adds a second suffix; use the known identity, not a spelling guess.
    if (!HeaderRoutineCopies.contains(&Fn) && !linksByLabel(CName, Name))
      return Spelled;
    llvm::raw_string_ostream Label(Spelled.first);
    Label << " __asm__(\"";
    Label.write_escaped(symbolOfCName(CName, Opts.Format, Opts.TheArch));
    Label << "\")";
    // A name that reads as the label spells it needs no comment.
    if (const std::string Readable = demangledComment(CName);
        Opts.EmitComments && !Readable.empty() && Readable != CName)
      Spelled.second = " /* " + Readable + " */";
    return Spelled;
  };
  for (auto &Fn : Mod) {
    if (isLinuxVerwObject(Fn))
      continue;
    if (OnlyFunction) {
      // Selected fragments need declarations for their referenced providers,
      // including scalar calls and definitions whose bodies are not emitted.
      // A checked import call may name its provider only through an image
      // pointer mirror. That mirror's initializer is deliberately not followed
      // by referencedGlobals, but its source declaration still belongs here.
      if (!SelectedGlobals.count(&Fn) &&
          !(Fn.isDeclaration() &&
            SourceImportPrototypes.count(functionIdentifier(Fn))))
        continue;
    }
    if (Fn.isIntrinsic() || llvm_source_unknown::isFunction(Fn) ||
        llvm_win64_call_stack::isProvider(Fn) ||
        Fn.getName() == "llvm.x86.rsm.context" ||
        Fn.getName() == "llvm.x86.enclu.transfer.at.context" ||
        Fn.getName() == "llvm.x86.vmrun.context" ||
        Fn.getName() == "llvm.x86.hyperv.call" ||
        isX86KvmHypercallNativeName(Fn.getName()) ||
        isX86SnpNativeName(Fn.getName()) ||
        Fn.getName() == "llvm.x86.hle.context")
      continue;
    if (llvmc::isCStackAllocationFunction(Fn))
      continue;
    // Every definition prints as code, one with Windows exception semantics
    // too (writeAnalysisOnlyFunction), so each is declared before the bodies
    // that call it; another module's routine is declared where a body or a
    // global names it.
    if (!OnlyFunction && Fn.isDeclaration() && !isReferencedByProjection(Fn))
      continue;

    std::string RawName = Fn.getName().str();

    if (IntrinsicMappedNames.count(RawName))
      continue;

    if (llvmIntrinsicToCName(RawName.c_str()))
      continue;
    if (isX86FastFailName(RawName))
      continue;

    std::string Name = functionIdentifier(Fn);

    if (!OnlyFunction && !Fn.isDeclaration()) {
      if (auto It = DefinitionDeclarations.find(&Fn);
          It != DefinitionDeclarations.end()) {
        OS << It->second << ";\n";
        continue;
      }
      if (!Opts.PreserveLLVMFunctionTypes)
        continue;
    }

    // A routine the user declares is declared as the user does, under
    // another identifier where a header declares the C library's routine of
    // its name (writeIncludes).
    const bool UserDeclared =
        Fn.isDeclaration() && userDeclaresRoutine(cNameOfGlobal(RawName, true));
    if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
        Opts.Format == BinaryFormat::ELF && Fn.isDeclaration() &&
        Fn.hasFnAttribute(LLVMSourceX86LinuxRegisterHelper) && !UserDeclared &&
        !Fn.hasAddressTaken() &&
        Fn.getFnAttribute(LLVMSourceX86LinuxRegisterHelper)
                .getValueAsString() == Name &&
        !SourceImportPrototypes.count(Name)) {
      const auto *Pair = llvm::dyn_cast<llvm::StructType>(Fn.getReturnType());
      if (Pair && (Pair->getNumElements() != 2 ||
                   !Pair->getElementType(0)->isIntegerTy(64) ||
                   !Pair->getElementType(1)->isIntegerTy(64)))
        throw std::invalid_argument("Invalid x86 Linux register pair");
      writeX86LinuxRegisterHelper(OS.stream(), Name, Opts.TheArch,
                                  Pair ? typeToCLLVM(Fn.getReturnType()) : "");
      continue;
    }
    if (libc::headerFor(Name, Opts.Format) && !UserDeclared) {
      // The header declares the routine, but not that a weak reference's
      // address may be null: a compiler would take `if (pthread_key_create)`
      // for decided. Its declaration again, weak, says so.
      if (Fn.isDeclaration() && Fn.hasExternalWeakLinkage())
        OS << "extern __typeof__(" << Name << ") " << Name
           << " __attribute__((weak));\n";
      continue;
    }
    if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
        Fn.isDeclaration() && !UserDeclared && Name == RawName &&
        c_stub::isWin32SSE2MathName(Name) &&
        !SourceImportPrototypes.count(Name) &&
        win32SSE2MathCalls(Fn, Img ? Img : Opts.Image)) {
      c_stub::writeWin32SSE2Math(OS.stream(), GlobalIdentifierAllocator, Name,
                                 /*LowHalfOnly=*/true);
      continue;
    }
    // A routine the runtime's tables type takes their declaration, as its
    // calls take their conversions (libraryCallee).
    if (Fn.isDeclaration() && !UserDeclared)
      if (const libc::LibCPrototype *Prototype =
              libc::libcPrototype(Name, Opts.Format)) {
        c_library::writeExtern(OS, *Prototype, Name, Opts.TheArch, Opts.Format,
                               Fn.hasExternalWeakLinkage());
        continue;
      }
    // A selected source body can have a member name too. Its definition
    // determines the linkage and parameter types of its forward declaration.
    if (const auto *Msvc = Fn.isDeclaration() ? msvcMember(Name) : nullptr) {
      // Its `this` names its class record, which the unit declares
      // incomplete first, as HighC does: the class the debug information
      // names, else the one its own name spells.  A name the unit gives a
      // function or an object of its own is that, not a type.
      std::string Stem = Name;
      if (const auto Stated = debugFunction(Fn);
          Stated && !Stated->Params.empty() &&
          Stated->Params[0].first == "this")
        if (const TypeRef &This = Stated->Params[0].second;
            This && This->Kind == NdTypeKind::Ptr && This->Pointee &&
            This->Pointee->Kind == NdTypeKind::Struct &&
            !This->Pointee->SourceName.empty())
          Stem = This->Pointee->SourceName + "_" + Msvc->Match.str();
      if (const std::string Record =
              cNamedTypeSpelling(msvcSyntheticRecord(Stem, *Msvc));
          !Record.empty() && !GlobalIdentifierAllocator.holds(Record) &&
          !EmittedGlobalNames.count(Record) &&
          SyntheticRecords.insert(Record).second)
        OS << "typedef struct " << Record << " " << Record << ";\n";
      if (canUseSyntheticMemberPrototype(Fn)) {
        OS << msvcSyntheticPrototype(
            Name, *Msvc, Opts.TheArch == Arch::X64 && Msvc->FastCall, Stem);
        const auto [Label, Comment] = LinkLabel(Fn, Name);
        OS << Label << ";" << Comment << "\n";
        continue;
      }
    }

    // Calls the callee's prototype decides pass as many arguments as it
    // takes (printedCallArgLimit), which the declaration takes too.
    const auto Params = prototypeParameters(Fn);
    if (isMIPS(Opts.TheArch)) {
      OS << mips::sourceCompilerCAttribute(
          Opts.TheArch, Img ? Img : Opts.Image,
          Fn.hasFnAttribute(mips::DSPSourceMarker),
          Fn.hasFnAttribute(mips::NoMSAMarker));
      OS << mipsModeAttribute(Fn, !Fn.isDeclaration() &&
                                      (!OnlyFunction || OnlyFunction == &Fn));
    }
    if (Fn.hasFnAttribute("neverd.x64_dispatch_frame"))
      OS << "__attribute__((ms_abi)) ";
    // A weak reference's address is null where no module defines it, which
    // its declaration says: the code tests it (`if (spare) spare();`).
    if (Fn.isDeclaration() && Fn.hasExternalWeakLinkage())
      OS << "__attribute__((weak)) ";
    // The compiler knows a second return only by the declaration, and keeps
    // no value in a register across the call then.
    if (Fn.isDeclaration() && Fn.hasFnAttribute(llvm::Attribute::ReturnsTwice))
      OS << "__attribute__((returns_twice)) ";
    // An i386 stdcall routine pops the arguments its calls push, which a C
    // compiler leaves to it only by its declaration: where its parameters
    // fill the slots its names spell (c_library::stdcallImportPops).
    if (Fn.isDeclaration() && !SourceImportPrototypes.count(Name))
      if (const auto Pops = StdcallPops.find(Name);
          Pops != StdcallPops.end() && Pops->second &&
          !(Params ? Params->Variadic : Fn.isVarArg()) &&
          *Pops->second ==
              argumentSlotBytes(Fn, Params ? Params->Fixed : Fn.arg_size()))
        OS << "__attribute__((stdcall)) ";
    if (const auto Record =
            Fn.isDeclaration() ? mipsRecordDeclaration(Fn) : std::nullopt) {
      std::string Parameters;
      for (const auto &P : Record->Parameters) {
        noteRecordValue(P.Type);
        if (!Parameters.empty())
          Parameters += ", ";
        Parameters += declarationToC(P.Type, "");
      }
      noteRecordValue(Record->ReturnType);
      OS << declarationToC(
          Record->ReturnType,
          Name + "(" + (Parameters.empty() ? "void" : Parameters) + ")");
    } else if (const auto Source = SourceImportPrototypes.find(Name);
               Fn.isDeclaration() && Source != SourceImportPrototypes.end())
      OS << sourceImportDeclaration(Source->second, Name);
    else {
      const std::string Linkage = isLocalSourceDefinition(Fn) ? "static " : "";
      if (OnlyFunction && !Fn.isDeclaration()) {
        // Its definition decides its prototype, linkage included, as a
        // whole unit's does, and is written after this declaration.
        std::string Marker =
            "\x01neverd.definition." +
            std::to_string(PendingDefinitionDeclarations.size()) + "\x01";
        OS << Marker;
        PendingDefinitionDeclarations.emplace_back(
            &Fn, std::move(Marker),
            Linkage + sourceFunctionDeclaration(Fn, Name, Params));
      } else {
        OS << Linkage << sourceFunctionDeclaration(Fn, Name, Params);
      }
    }
    const auto [Label, Comment] = LinkLabel(Fn, Name);
    OS << Label << ";" << Comment << "\n";
  }
}

//===----------------------------------------------------------------------===//
// Public API
//===----------------------------------------------------------------------===//

// PSHUFB is a byte lookup independently within each 128-bit lane. Keep the
// selector masked before extraction: an out-of-range extract would introduce
// poison for defined instructions whose ignored mask bits are set.
static void lowerCByteShuffles(llvm::Module &Mod) {
  llvm::SmallVector<llvm::IntrinsicInst *> Work;
  for (auto &F : Mod)
    for (auto &BB : F)
      for (auto &I : BB)
        if (auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&I))
          switch (Call->getIntrinsicID()) {
          case llvm::Intrinsic::x86_ssse3_pshuf_b_128:
          case llvm::Intrinsic::x86_avx2_pshuf_b:
          case llvm::Intrinsic::x86_avx512_pshuf_b_512:
            Work.push_back(Call);
            break;
          default:
            break;
          }
  for (auto *Call : Work) {
    llvm::IRBuilder<> B(Call);
    auto *Type = llvm::cast<llvm::FixedVectorType>(Call->getType());
    llvm::Value *Result = llvm::PoisonValue::get(Type);
    for (unsigned I = 0; I < Type->getNumElements(); ++I) {
      auto *Mask = B.CreateExtractElement(Call->getArgOperand(1), I);
      auto *Index =
          B.CreateOr(B.CreateAnd(Mask, B.getInt8(15)), B.getInt8(I & ~15u));
      auto *Byte = B.CreateExtractElement(Call->getArgOperand(0), Index);
      Byte = B.CreateSelect(B.CreateICmpSLT(Mask, B.getInt8(0)), B.getInt8(0),
                            Byte);
      Result = B.CreateInsertElement(Result, Byte, I);
    }
    Call->replaceAllUsesWith(Result);
    Call->eraseFromParent();
  }
}

static void lowerCIntegerReductions(llvm::Module &Mod) {
  llvm::SmallVector<llvm::IntrinsicInst *> Work;
  for (auto &F : Mod)
    for (auto &BB : F)
      for (auto &I : BB)
        if (auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&I))
          switch (Call->getIntrinsicID()) {
          case llvm::Intrinsic::vector_reduce_add:
          case llvm::Intrinsic::vector_reduce_mul:
          case llvm::Intrinsic::vector_reduce_and:
          case llvm::Intrinsic::vector_reduce_or:
          case llvm::Intrinsic::vector_reduce_xor:
          case llvm::Intrinsic::experimental_cttz_elts:
            if (llvm::isa<llvm::FixedVectorType>(
                    Call->getArgOperand(0)->getType()))
              Work.push_back(Call);
            break;
          default:
            break;
          }
  for (auto *Call : Work) {
    llvm::IRBuilder<> B(Call);
    auto Id = Call->getIntrinsicID();
    auto *Vector = Call->getArgOperand(0);
    if (Id == llvm::Intrinsic::experimental_cttz_elts) {
      const unsigned Count =
          llvm::cast<llvm::FixedVectorType>(Vector->getType())
              ->getNumElements();
      auto *ResultType = llvm::cast<llvm::IntegerType>(Call->getType());
      llvm::Value *Result = llvm::ConstantInt::get(ResultType, 0);
      llvm::Value *PrefixZero = B.getTrue();
      // The intrinsic observes every lane, including poison after the first
      // nonzero element. A chain of selects would incorrectly hide that lane;
      // the prefix ANDs and additions retain those data dependencies.
      for (unsigned I = 0; I < Count; ++I) {
        auto *Lane = B.CreateExtractElement(Vector, I);
        PrefixZero = B.CreateAnd(
            PrefixZero, B.CreateICmpEQ(Lane, llvm::Constant::getNullValue(
                                                 Lane->getType())));
        Result =
            B.CreateAdd(Result, B.CreateZExtOrTrunc(PrefixZero, ResultType));
      }
      if (llvm::cast<llvm::ConstantInt>(Call->getArgOperand(1))->isOne())
        Result = B.CreateSelect(PrefixZero, llvm::PoisonValue::get(ResultType),
                                Result);
      if (llvm::APInt(64, Count).getActiveBits() > ResultType->getBitWidth())
        Result = llvm::PoisonValue::get(ResultType);
      Call->replaceAllUsesWith(Result);
      Call->eraseFromParent();
      continue;
    }
    auto *Identity = llvm::getReductionIdentity(
        Id, Vector->getType()->getScalarType(), llvm::FastMathFlags{});
    auto *Result = llvm::getOrderedReduction(
        B, Identity, Vector, llvm::getArithmeticReductionInstruction(Id));
    Call->replaceAllUsesWith(Result);
    Call->eraseFromParent();
  }
}

// Scalarizer handles vector-to-vector casts, but not packing a vector into a
// scalar integer. Express the pack explicitly before scalarization so the C
// writer never sees an unassigned gather temporary.
static llvm::Value *balancedOr(llvm::IRBuilder<> &B,
                               llvm::SmallVector<llvm::Value *> Values) {
  while (Values.size() > 1) {
    llvm::SmallVector<llvm::Value *> Next;
    for (size_t I = 0; I < Values.size(); I += 2)
      Next.push_back(I + 1 < Values.size()
                         ? B.CreateOr(Values[I], Values[I + 1])
                         : Values[I]);
    Values = std::move(Next);
  }
  return Values.front();
}

static void lowerPackedVectorBitcasts(llvm::Module &Mod) {
  llvm::SmallVector<llvm::BitCastInst *> Work;
  for (auto &F : Mod)
    for (auto &BB : F)
      for (auto &I : BB)
        if (auto *Cast = llvm::dyn_cast<llvm::BitCastInst>(&I))
          Work.push_back(Cast);
  for (auto *Cast : Work) {
    auto *Vector = llvm::dyn_cast<llvm::FixedVectorType>(Cast->getSrcTy());
    const bool Pack = Vector != nullptr;
    auto *Scalar = Pack ? Cast->getDestTy() : Cast->getSrcTy();
    if (!Pack)
      Vector = llvm::dyn_cast<llvm::FixedVectorType>(Cast->getDestTy());
    auto IsLane = [](llvm::Type *Type) {
      return Type->isIntegerTy() || Type->isHalfTy() || Type->isFloatTy() ||
             Type->isDoubleTy() || Type->isBFloatTy();
    };
    if (!Vector || !IsLane(Scalar) || !IsLane(Vector->getElementType()))
      continue;
    const unsigned ScalarBits = Scalar->getPrimitiveSizeInBits();
    const unsigned Count = Vector->getNumElements();
    const unsigned Bits = Vector->getElementType()->getPrimitiveSizeInBits();
    if (ScalarBits > limits::kMaxCSourceIntegerBytes * 8 ||
        uint64_t(Count) * Bits != ScalarBits)
      continue;
    auto *Integer = llvm::IntegerType::get(Mod.getContext(), ScalarBits);
    auto *LaneInteger = llvm::IntegerType::get(Mod.getContext(), Bits);
    llvm::IRBuilder<> B(Cast);
    auto *Input = Cast->getOperand(0);
    if (!Pack && !Scalar->isIntegerTy())
      Input = B.CreateBitCast(Input, Integer);
    llvm::SmallVector<llvm::Value *> Parts;
    llvm::Value *Value =
        Pack ? static_cast<llvm::Value *>(llvm::ConstantInt::get(Integer, 0))
             : llvm::PoisonValue::get(Vector);
    for (unsigned Lane = 0; Lane < Count; ++Lane) {
      unsigned Shift =
          (Mod.getDataLayout().isLittleEndian() ? Lane : Count - Lane - 1) *
          Bits;
      if (Pack) {
        auto *Part = B.CreateExtractElement(Input, Lane);
        if (!Part->getType()->isIntegerTy())
          Part = B.CreateBitCast(Part, LaneInteger);
        Part = B.CreateZExtOrTrunc(Part, Integer);
        if (Shift)
          Part = B.CreateShl(Part, llvm::ConstantInt::get(Integer, Shift));
        Parts.push_back(Part);
      } else {
        auto *Part = Input;
        if (Shift)
          Part = B.CreateLShr(Part, llvm::ConstantInt::get(Integer, Shift));
        Part = B.CreateZExtOrTrunc(Part, LaneInteger);
        if (!Vector->getElementType()->isIntegerTy())
          Part = B.CreateBitCast(Part, Vector->getElementType());
        Value = B.CreateInsertElement(Value, Part, Lane);
      }
    }
    if (Pack) {
      Value = balancedOr(B, std::move(Parts));
      if (!Scalar->isIntegerTy())
        Value = B.CreateBitCast(Value, Scalar);
    }
    Cast->replaceAllUsesWith(Value);
    Cast->eraseFromParent();
  }
}

static bool containsVectorType(llvm::Type *Type,
                               llvm::SmallPtrSetImpl<llvm::Type *> &Seen) {
  if (!Seen.insert(Type).second)
    return false;
  if (Type->isVectorTy())
    return true;
  if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Type))
    return containsVectorType(Array->getElementType(), Seen);
  if (auto *Struct = llvm::dyn_cast<llvm::StructType>(Type)) {
    if (Struct->isOpaque())
      return false;
    for (auto *Element : Struct->elements())
      if (containsVectorType(Element, Seen))
        return true;
  }
  if (auto *Function = llvm::dyn_cast<llvm::FunctionType>(Type)) {
    if (containsVectorType(Function->getReturnType(), Seen))
      return true;
    for (auto *Parameter : Function->params())
      if (containsVectorType(Parameter, Seen))
        return true;
  }
  return false;
}

static bool containsVectorType(llvm::Type *Type) {
  llvm::SmallPtrSet<llvm::Type *, 16> Seen;
  return containsVectorType(Type, Seen);
}

static bool referencesVectorGlobal(const llvm::Function &Function) {
  llvm::SmallVector<const llvm::Value *, 32> Work;
  llvm::SmallPtrSet<const llvm::Value *, 32> Seen;
  for (const auto &Block : Function)
    for (const auto &Instruction : Block)
      Work.push_back(&Instruction);
  while (!Work.empty()) {
    const auto *Value = Work.pop_back_val();
    if (!Seen.insert(Value).second || llvm::isa<llvm::Function>(Value))
      continue;
    if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Value))
      if (containsVectorType(Global->getValueType()))
        return true;
    // Follow constant GEPs, casts, aliases and pointer-valued initializers as
    // well as direct uses; opaque pointers do not reveal the storage type.
    if (const auto *User = llvm::dyn_cast<llvm::User>(Value))
      for (const auto &Operand : User->operands())
        Work.push_back(Operand.get());
  }
  return false;
}

static bool isCVectorBoundaryType(llvm::Type *Type) {
  return isCIntegerVectorType(Type) || !containsVectorType(Type);
}

namespace {
/// A vector an invoke returns, read for now through a stand-in call.
struct ParkedInvokeResult {
  llvm::CallInst *StandIn;
  llvm::InvokeInst *Invoke;
};
} // namespace

/// LLVM's scalarizer writes the lanes of a vector value right after the
/// instruction that defines it, which for an invoke is past the end of its
/// block.  Until the pass has run, every user of a vector an invoke returns
/// reads a stand-in call at the start of the invoke's normal destination
/// instead: in a block of its own when that destination is entered from
/// elsewhere too or merges the value in a PHI.  The invoke itself stays the
/// call the function makes.
static std::vector<ParkedInvokeResult>
parkVectorInvokeResults(llvm::Module &Module) {
  std::vector<llvm::InvokeInst *> Invokes;
  for (llvm::Function &Function : Module)
    for (llvm::BasicBlock &Block : Function)
      if (auto *Invoke =
              llvm::dyn_cast<llvm::InvokeInst>(Block.getTerminator());
          Invoke && Invoke->getType()->isVectorTy() && !Invoke->use_empty())
        Invokes.push_back(Invoke);
  std::vector<ParkedInvokeResult> Parked;
  for (llvm::InvokeInst *Invoke : Invokes) {
    llvm::BasicBlock *Home = Invoke->getNormalDest();
    if (!Home->getSinglePredecessor() ||
        llvm::isa<llvm::PHINode>(Home->front()))
      Home = llvm::SplitEdge(Invoke->getParent(), Home);
    if (!Home)
      throw std::runtime_error(
          "C projection cannot place the lanes of a vector an invoke returns");
    auto *Carrier = llvm::Function::Create(
        llvm::FunctionType::get(Invoke->getType(), false),
        llvm::GlobalValue::ExternalLinkage, "neverd.invoke.result", Module);
    auto *StandIn =
        llvm::CallInst::Create(Carrier, "", Home->getFirstInsertionPt());
    // The users move and the invoke stays: a source observation of the call
    // must not follow them, as it would follow a replaced value.
    for (llvm::Use &Use : llvm::make_early_inc_range(Invoke->uses()))
      Use.set(StandIn);
    Parked.push_back({StandIn, Invoke});
  }
  return Parked;
}

static void
restoreVectorInvokeResults(std::vector<ParkedInvokeResult> &Parked) {
  for (const auto &[StandIn, Invoke] : Parked) {
    llvm::Function *Carrier = StandIn->getCalledFunction();
    for (llvm::Use &Use : llvm::make_early_inc_range(StandIn->uses()))
      Use.set(Invoke);
    StandIn->eraseFromParent();
    Carrier->eraseFromParent();
  }
  Parked.clear();
}

static bool isCVectorBoundarySignature(const llvm::FunctionType *Type) {
  return isCVectorBoundaryType(Type->getReturnType()) &&
         llvm::all_of(Type->params(), isCVectorBoundaryType);
}

static bool isCVectorBoundaryInstruction(const llvm::Instruction &Inst,
                                         Arch TheArch) {
  // The owned memory renderer exposes a private vector/base tuple. Its
  // complete word, constraints and types are validated at the shared owner;
  // this does not admit that tuple as an external C function ABI.
  if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
    if (validateAArch64WritebackMemoryCall(TheArch, *Call))
      return true;
  if (const auto *Extract = llvm::dyn_cast<llvm::ExtractValueInst>(&Inst))
    if (const auto *Call =
            llvm::dyn_cast<llvm::CallInst>(Extract->getAggregateOperand()))
      if (validateAArch64WritebackMemoryCall(TheArch, *Call))
        return true;
  if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
    if (x86CompactCallPlan(TheArch, *Call) ||
        x86FourSourceCallPlan(TheArch, *Call))
      return true;
  if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
    if (isX86AmxNativeRowCall(*Call, TheArch))
      return true;
  if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
    if (const auto Shape = classifyX86FPStateAsm(*Call);
        Shape && isX86FPNumericalStateIntrinsic(Shape->first))
      return TheArch == Arch::X86 || TheArch == Arch::X64;
  auto IsLocalType = [](llvm::Type *Type) {
    return isCVectorType(Type) || !containsVectorType(Type);
  };
  if (!IsLocalType(Inst.getType()) ||
      !llvm::all_of(Inst.operands(), [&](const llvm::Use &Operand) {
        return IsLocalType(Operand->getType());
      }))
    return false;
  // The scalarizer retains gathers/scatters at function boundaries. C vector
  // types preserve those lanes and their calling convention; arithmetic and
  // memory operations still need the existing explicit scalar lowering.
  if (llvm::isa<llvm::ExtractElementInst, llvm::InsertElementInst,
                llvm::ReturnInst, llvm::PHINode>(Inst))
    return true;
  if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst))
    return Select->getCondition()->getType()->isIntegerTy(1);
  if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
    const auto *Callee = Call->getCalledFunction();
    if (LLVMCWriter::isNativeVectorIntrinsic(*Call, TheArch))
      return true;
    return (!Callee || !Callee->isIntrinsic()) &&
           isCVectorBoundarySignature(Call->getFunctionType());
  }
  return false;
}

static bool containsArrayValue(llvm::Type *Ty) {
  if (Ty->isArrayTy())
    return true;
  if (auto *ST = llvm::dyn_cast<llvm::StructType>(Ty); ST && !ST->isOpaque())
    return llvm::any_of(ST->elements(), containsArrayValue);
  return false;
}

static void
validateArrayValueBoundaries(const llvm::Module &Mod,
                             const llvmc::SourceFunctions &Selected) {
  const auto &Target = Mod.getTargetTriple();
  // A C record is a value carrier, but that alone does not authenticate its
  // ABI against a raw LLVM aggregate. Admit the word pairs for which both
  // lower to one/two integer argument/result registers. Larger, narrow-lane,
  // nested and Windows aggregates need a separate ABI lowering contract.
  const bool WordABI =
      (Target.isOSLinux() || Target.isOSDarwin()) &&
      (Target.isAArch64() || Target.getArch() == llvm::Triple::x86_64) &&
      Mod.getDataLayout().getPointerSizeInBits() == 64;
  const bool HFAABI =
      Target.isAArch64() &&
      (Target.isOSLinux() || Target.isOSDarwin() || Target.isOSWindows()) &&
      Mod.getDataLayout().getPointerSizeInBits() == 64;
  auto CheckType = [&](llvm::Type *Ty, bool Parameter) {
    if (!containsArrayValue(Ty))
      return;
    if (Parameter && HFAABI && isAAPCS64HFAArray(Ty))
      return;
    const auto *Array = llvm::dyn_cast<llvm::ArrayType>(Ty);
    if (!WordABI || !Array || !Array->getElementType()->isIntegerTy(64) ||
        Array->getNumElements() < 1 || Array->getNumElements() > 2)
      throw std::runtime_error(
          "C projection has an unsupported array value ABI");
  };
  auto CheckSignature = [&](llvm::FunctionType *Ty, unsigned CC,
                            const llvm::AttributeList &Attributes,
                            auto Parameters) {
    bool HasArray = containsArrayValue(Ty->getReturnType());
    bool HasArrayParameter = false;
    bool HasHFA = false;
    unsigned ArgumentWords = 0;
    bool WordParameters = true;
    bool HFAParameters = true;
    bool DarwinRecordParameters = Target.isAArch64() && Target.isOSDarwin();
    CheckType(Ty->getReturnType(), false);
    unsigned ParameterIndex = 0;
    for (auto *Param : Parameters) {
      HasArray |= containsArrayValue(Param);
      HasArrayParameter |= containsArrayValue(Param);
      CheckType(Param, true);
      const bool HFA = HFAABI && isAAPCS64HFAArray(Param);
      const bool Promoted = ParameterIndex++ < Ty->getNumParams() ||
                            (!Param->isFloatTy() &&
                             (!Param->isIntegerTy() ||
                              Param->getIntegerBitWidth() >=
                                  llvm::Type::getInt32Ty(Param->getContext())
                                      ->getIntegerBitWidth()));
      DarwinRecordParameters &=
          Promoted &&
          (HFA || isDarwinAArch64WordArray(Param) || Param->isFloatTy() ||
           Param->isDoubleTy() ||
           (Param->isIntegerTy() &&
            (Param->getIntegerBitWidth() <=
                 llvm::Type::getInt64Ty(Param->getContext())
                     ->getIntegerBitWidth() ||
             Param == llvm::Type::getInt128Ty(Param->getContext()))) ||
           (Param->isPointerTy() && Param->getPointerAddressSpace() == 0));
      HasHFA |= HFA;
      HFAParameters &=
          HFA || Param->isFloatTy() || Param->isDoubleTy() ||
          (Param->isIntegerTy() && Param->getIntegerBitWidth() <= 64) ||
          (Param->isPointerTy() && Param->getPointerAddressSpace() == 0);
      if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Param)) {
        ArgumentWords += Array->getNumElements();
        WordParameters &= !HFA;
      } else if (Param->isIntegerTy(64) ||
                 (Param->isPointerTy() && Param->getPointerAddressSpace() == 0))
        ++ArgumentWords;
      else
        WordParameters = false;
    }
    if (HasArray && CC != llvm::CallingConv::C)
      throw std::runtime_error(
          "C projection has an unsupported array calling convention");
    if (HasArray)
      for (auto Set : Attributes)
        for (auto Kind :
             {llvm::Attribute::ByVal, llvm::Attribute::ByRef,
              llvm::Attribute::InAlloca, llvm::Attribute::Preallocated,
              llvm::Attribute::StructRet, llvm::Attribute::InReg,
              llvm::Attribute::Nest, llvm::Attribute::SwiftSelf,
              llvm::Attribute::SwiftError})
          if (Set.hasAttribute(Kind))
            throw std::runtime_error(
                "C projection has unsupported array ABI attributes");
    // Once registers run out, C may spill a whole record while LLVM splits
    // the raw aggregate. Do not infer that stack-argument ABI from its type.
    const unsigned RegisterWords = Target.isAArch64() ? 8 : 6;
    const bool ParametersFit =
        DarwinRecordParameters ||
        (HasHFA ? HFAParameters
                : WordParameters && ArgumentWords <= RegisterWords);
    if (HasArrayParameter &&
        (!ParametersFit || (Ty->isVarArg() && !DarwinRecordParameters)))
      throw std::runtime_error(
          "C projection has an unsupported array argument ABI");
  };
  for (const auto &Fn : Mod) {
    if (!Selected.contains(Fn))
      continue;
    CheckSignature(Fn.getFunctionType(), Fn.getCallingConv(),
                   Fn.getAttributes(), Fn.getFunctionType()->params());
    for (const auto &BB : Fn)
      for (const auto &Inst : BB)
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
          // The complete call boundary owns unnamed arrays too. In particular,
          // their convention and ABI attributes cannot bypass the same checks
          // applied to arrays in the fixed prefix.
          CheckSignature(
              Call->getFunctionType(), Call->getCallingConv(),
              Call->getAttributes(),
              llvm::map_range(Call->args(), [](const llvm::Use &Arg) {
                return Arg->getType();
              }));
        }
  }
}

// Keep call-result register homes in SSA on the private scalar projection.
// Repeating after promotion also exposes narrow views of the same result;
// LLVM owns the dominance/initialization proof for every promoted load.
static void promoteCallResultHomes(llvm::Function &Function) {
  llvm::DominatorTree Dominators(Function);
  for (unsigned Round = 0;
       Round != ::neverd::limits::backend::kMaxLLVMCNamePropagationRounds;
       ++Round) {
    llvm::SmallVector<llvm::AllocaInst *, 8> Homes;
    for (auto &Instruction : Function.getEntryBlock()) {
      auto *Home = llvm::dyn_cast<llvm::AllocaInst>(&Instruction);
      if (!Home || !llvm::isAllocaPromotable(Home))
        continue;
      const llvm::StoreInst *Definition = nullptr;
      bool Multiple = false;
      bool Read = false;
      for (auto *User : Home->users())
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User)) {
          Multiple |= Definition != nullptr;
          Definition = Store;
        } else {
          Read |= llvm::isa<llvm::LoadInst>(User);
        }
      if (!Read || Multiple || !Definition)
        continue;
      const llvm::Value *Value = Definition->getValueOperand();
      unsigned Depth = 0;
      while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Value)) {
        if (++Depth > ::neverd::limits::backend::
                          kLLVMCEmitterPromoteCallResultHomesDepthLimit)
          break;
        Value = Cast->getOperand(0);
      }
      if (llvm::isa<llvm::CallInst>(Value))
        Homes.push_back(Home);
    }
    if (Homes.empty())
      break;
    llvm::PromoteMemToReg(Homes, Dominators);
  }
}

namespace {
/// Definitions a unit leaves out, each with the reason it gives.
using LeftOutDefinitions =
    std::vector<std::pair<const llvm::Function *, std::string>>;

/// What the verifier finds wrong with \p Function, in the first line of its
/// report, or nothing when the function verifies.
std::optional<std::string> verificationFinding(const llvm::Function &Function) {
  std::string Report;
  llvm::raw_string_ostream ReportOS(Report);
  if (!llvm::verifyFunction(Function, &ReportOS))
    return std::nullopt;
  const llvm::StringRef First =
      llvm::StringRef(Report).split('\n').first.trim();
  return "IR verification failed: " +
         (First.empty() ? std::string("invalid function") : First.str());
}

/// Emits \p Mod without the definitions \p LeftOut names. A private copy
/// declares each instead, so its callers still call it, and the unit names
/// it after the definitions its writer leaves out.
/// Why \p F's body keeps a vector use this projection cannot write in C:
/// local vector storage, or an instruction it neither lowers nor passes to a
/// header intrinsic. Nothing when every vector use has its C.
std::optional<std::string> unwritableVectorBody(const llvm::Function &F,
                                                Arch TheArch) {
  for (const auto &BB : F)
    for (const auto &I : BB) {
      if (const auto *Allocation = llvm::dyn_cast<llvm::AllocaInst>(&I))
        if (containsVectorType(Allocation->getAllocatedType()))
          return std::string(
              "C projection retains unsupported vector local storage");
      if ((containsVectorType(I.getType()) ||
           llvm::any_of(I.operands(),
                        [](const llvm::Use &Operand) {
                          return containsVectorType(Operand->getType());
                        })) &&
          !isCVectorBoundaryInstruction(I, TheArch)) {
        std::string Detail;
        llvm::raw_string_ostream Stream(Detail);
        Stream << "C projection retains an unsupported vector instruction in "
               << F.getName() << ": " << I;
        return Detail;
      }
    }
  return std::nullopt;
}

bool emitWithoutDefinitions(LLVMCEmitter &Emitter, const llvm::Module &Mod,
                            const LeftOutDefinitions &LeftOut,
                            llvm::raw_ostream &Out, const CEmitterOptions &Opts,
                            DebugContext *Dbg, const BinaryImage *Img) {
  llvm::ValueToValueMapTy Map;
  std::unique_ptr<llvm::Module> Copy = cloneModule(Mod, Map);
  for (const auto &Definition : LeftOut) {
    llvm::Value *Copied = Map.lookup(Definition.first);
    llvm::cast<llvm::Function>(Copied)->deleteBody();
  }
  if (!Emitter.emit(*Copy, Out, Opts, Dbg, Img))
    return false;
  for (const auto &[Function, Reason] : LeftOut)
    Opts.RefusedDefinitions->push_back(leftOutDefinition(*Function, Reason));
  return true;
}
} // namespace

bool LLVMCEmitter::emit(llvm::Module &Mod, llvm::raw_ostream &Out,
                        const CEmitterOptions &Opts, DebugContext *Dbg,
                        const BinaryImage *Img, const llvm::Function *Only) {
  if (Opts.SourceMap)
    Opts.SourceMap->Variables.clear();
  // Admission precedes function filtering and source normalization. Hiding a
  // body cannot turn a malformed owned memory operation into valid source.
  for (const auto &Function : Mod) {
    if (getLLVMAArch64ReturnProtection(Function) &&
        Opts.TheArch != Arch::AArch64)
      throw std::invalid_argument(kReturnProtectionCRequiresAArch64);
    for (const auto &Block : Function)
      for (const auto &Instruction : Block) {
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction)) {
          (void)llvm_analysis_dispatch::address(*Call);
          (void)llvmAArch64AuthenticatedCall(*Call, Opts.TheArch);
          (void)classifyX87NativeState(*Call, Opts.TheArch);
        }
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction)) {
          (void)validateAArch64AddressMemoryCall(Opts.TheArch, *Call);
          (void)validateAArch64LinuxLoadCall(Opts.TheArch, *Call);
          (void)validateAArch64WritebackMemoryCall(Opts.TheArch, *Call);
          (void)x86CompactCallPlan(Opts.TheArch, *Call);
          (void)x86FourSourceCallPlan(Opts.TheArch, *Call);
          (void)x86AtomicRmwCallPlan(Opts.TheArch, *Call);
          (void)i386SegmentPairCall(Opts.TheArch, *Call);
        }
      }
  }
  const llvmc::SourceFunctions Selected(Only);
  for (const auto *Function : Selected.selected())
    if (referencesVectorGlobal(*Function))
      throw std::runtime_error(
          "C projection references unsupported vector global storage");
  bool HasVectors = false;
  if (!Only)
    for (const auto &Global : Mod.globals())
      HasVectors |= containsVectorType(Global.getValueType());
  for (const auto &Function : Mod) {
    if (!Selected.contains(Function))
      continue;
    if (Function.hasFnAttribute("neverd.x87-import-adapter"))
      throw std::runtime_error(
          "C source output requires a native x87 import call adapter");
    HasVectors |= containsVectorType(Function.getFunctionType());
    for (const auto &Block : Function)
      for (const auto &Instruction : Block) {
        // Validate explicitly supported scalar shapes before normalization can
        // discard an unused malformed call, retaining the source error
        // contract.
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction)) {
          if (const auto *Target = Call->getCalledFunction();
              Target && Target->hasFnAttribute("neverd.x87-import-adapter"))
            throw std::runtime_error(
                "C source output requires a native x87 import call adapter");
          (void)scalarIntegerMinMax(*Call, /*BeforeScalarization=*/true);
          (void)scalarIntegerSaturation(*Call);
          (void)scalarIntegerThreeWay(*Call);
          (void)scalarUnary(*Call);
        }
        if (const auto *Allocation =
                llvm::dyn_cast<llvm::AllocaInst>(&Instruction))
          HasVectors |= containsVectorType(Allocation->getAllocatedType());
        HasVectors |= Instruction.getType()->isVectorTy();
        for (const auto &Operand : Instruction.operands())
          HasVectors |= Operand->getType()->isVectorTy();
      }
  }
  // A unit that names the definitions it leaves out leaves out one whose IR
  // fails verification, as it does one whose C cannot be written. Anything
  // else the verifier rejects fails the unit.
  const bool CanLeaveOut =
      namesLeftOutDefinitions(Opts, Only, false) && !Opts.LLVMSources;
  // A definition whose landing pads did not lower keeps no handler: its C
  // would let every exception pass where the original catches or cleans up.
  // A unit that names what it leaves out leaves it out; another keeps its
  // readable form, marked analysis-only with the reason
  // (writeAnalysisOnlyFunction), so that one function fails no unit.
  if (CanLeaveOut) {
    LeftOutDefinitions LeftOut;
    for (const auto &Function : Mod)
      if (!Function.isDeclaration() && Selected.contains(Function)) {
        if (Function.hasFnAttribute(language_eh_md::ItaniumUnloweredAttribute))
          LeftOut.emplace_back(&Function,
                               llvmc::itaniumUnloweredReason(Function));
        else if (std::string Gap = llvmc::itaniumSupportGap(
                     Function, Opts.TheArch, Opts.Format);
                 !Gap.empty())
          LeftOut.emplace_back(&Function, std::move(Gap));
        else if (Function.hasFnAttribute(GoSourceRefusalAttribute))
          LeftOut.emplace_back(&Function,
                               Function.getFnAttribute(GoSourceRefusalAttribute)
                                   .getValueAsString()
                                   .str());
      }
    if (!LeftOut.empty())
      return emitWithoutDefinitions(*this, Mod, LeftOut, Out, Opts, Dbg, Img);
  }
  if (llvm::verifyModule(Mod, &llvm::errs())) {
    LeftOutDefinitions LeftOut;
    if (CanLeaveOut)
      for (const auto &Function : Mod)
        if (!Function.isDeclaration())
          if (auto Finding = verificationFinding(Function))
            LeftOut.emplace_back(&Function, std::move(*Finding));
    return !LeftOut.empty() &&
           emitWithoutDefinitions(*this, Mod, LeftOut, Out, Opts, Dbg, Img);
  }
  validateArrayValueBoundaries(Mod, Selected);
  if (Only)
    for (const auto *Function : Selected.selected())
      llvmc::validateCStackAllocations(Mod, Function);
  else
    llvmc::validateCStackAllocations(Mod, nullptr);
  // Source normalization must not mutate the caller's IR. Remove dead
  // computations left by recovered control flow even when semantic
  // optimization is disabled; they can otherwise reference unneeded image
  // tables. LLVM DCE retains volatile/atomic accesses and side-effecting calls.
  std::optional<llvm::ValueToValueMapTy> ValueMap(std::in_place);
  // The projection clones the whole module even for a single selected body.
  ValueMap->reserve(Mod.getInstructionCount());
  auto Projection = cloneModule(Mod, *ValueMap);
  // Normalization can remove an otherwise unused frame_end/rsp_init marker.
  // Capture its display context on the private allocation before DCE so
  // debug stack offsets still name the same bytes after normalization.
  for (auto &Function : *Projection)
    for (auto &Block : Function)
      for (auto &Instruction : Block)
        if (auto *Frame = llvm::dyn_cast<llvm::AllocaInst>(&Instruction))
          if (auto Base = llvmc::syntheticFrameBaseOffset(
                  *Frame, Projection->getDataLayout()))
            Frame->setMetadata(
                llvmc::CapturedFrameBase,
                llvm::MDNode::get(
                    Mod.getContext(),
                    llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                        llvm::Type::getInt64Ty(Mod.getContext()), *Base))));
  std::optional<LLVMSourceMap> Sources;
  if (Opts.LLVMSources) {
    Sources = *Opts.LLVMSources;
    Sources->remap([&](llvm::Value *Value) { return ValueMap->lookup(Value); });
  }
  const llvm::Function *ProjectionOnly = nullptr;
  if (Only) {
    ProjectionOnly =
        llvm::dyn_cast_or_null<llvm::Function>(ValueMap->lookup(Only));
    if (!ProjectionOnly)
      throw std::runtime_error(
          "C projection could not map the selected function into its clone");
  }
  // Only omission diagnostics still need the clone map. Drop its handles
  // before normalization for ordinary units and single-function views.
  if (!CanLeaveOut)
    ValueMap.reset();
  // C states a native x86 registration frame with __try, a filter expression
  // and helpers given their parent's storage, never by frame recovery.
  if (Opts.TheArch == Arch::X86)
    llvmc::projectX86RegistrationFrames(*Projection, ProjectionOnly);
  // A clause reads what protected code last stored, never an edge's value.
  for (auto &Function : *Projection)
    if (!Function.isDeclaration() && Function.hasPersonalityFn())
      if (auto Refused = llvmc::slotExceptionPadValues(Function))
        Function.addFnAttr(llvmc::PadValueRefusal, *Refused);
  // A C++ call that may unwind into a landing pad calls through
  // neverd_eh_invoke, which takes the exception for that pad as the
  // personality would, and the pad reads what it delivers.
  {
    const llvmc::SourceFunctions Owners(ProjectionOnly);
    std::vector<llvm::Function *> WithPads;
    if (hasCExceptionSupport(Opts.TheArch, Opts.Format))
      for (auto &Function : *Projection)
        if (Owners.contains(Function) && Function.hasPersonalityFn())
          WithPads.push_back(&Function);
    for (llvm::Function *Function : WithPads) {
      std::string Why;
      if (llvmc::lowerItaniumExceptions(*Function, Opts.TheArch, Opts.Format,
                                        Why) == llvmc::ItaniumLowering::Refused)
        Function->addFnAttr(llvmc::ItaniumExceptionRefusal, Why);
    }
    // Landing pads the support library cannot enter, as on a target it has
    // no trampoline for, keep their function's readable form, marked
    // analysis-only with the reason, or leave it out where the unit can.
    for (auto &Function : *Projection)
      if (Owners.contains(Function))
        if (std::string Gap =
                llvmc::itaniumSupportGap(Function, Opts.TheArch, Opts.Format);
            !Gap.empty())
          Function.addFnAttr(language_eh_md::ItaniumUnloweredAttribute, Gap);
  }
  // A single function's C names an object the program links by its symbol,
  // as a type_info or virtual table, by that symbol: the image's storage is
  // that object only where its provider is the image itself.
  if (ProjectionOnly)
    if (const BinaryImage *Image = Img ? Img : Opts.Image)
      llvmc::nameLinkedImageObjects(*Projection, *Image, Opts);
  if (HasVectors) {
    lowerCByteShuffles(*Projection);
    lowerCIntegerReductions(*Projection);
    lowerPackedVectorBitcasts(*Projection);
  }
  const llvmc::SourceFunctions ProjectionFunctions(ProjectionOnly);
  // SSA promotion can leave poison storage in unreachable blocks, including
  // disconnected cleanup cycles. Those blocks have no execution in this
  // function. DCE alone preserves their stores and prints spurious missing
  // machine-state observations; discard them only in the source clone.
  for (auto &Function : *Projection)
    if (!Function.isDeclaration() && ProjectionFunctions.contains(Function))
      llvm::removeUnreachableBlocks(Function);
  if (ProjectionOnly)
    for (const auto *Function : ProjectionFunctions.selected())
      llvmc::lowerCStackAllocations(*Projection, Function);
  else
    llvmc::lowerCStackAllocations(*Projection, nullptr);
  // Native image/debug projections keep their separate source contracts.
  // Pure scalar loop recovery proves its exact replacement before publishing
  // into this private clone and retains the existing path on refusal.
  if (!Dbg && !Img && !Opts.Image) {
    if (ProjectionOnly)
      for (const auto *Function : ProjectionFunctions.selected())
        llvmc::recoverScalarLoops(*Projection, Function);
    else
      llvmc::recoverScalarLoops(*Projection, nullptr);
  }
  if (!Dbg && !Img && !Opts.Image)
    for (auto &Function : *Projection)
      if (!Function.isDeclaration() && ProjectionFunctions.contains(Function))
        promoteCallResultHomes(Function);
  for (auto &Function : *Projection)
    if (ProjectionFunctions.contains(Function)) {
      llvmc::simplifyIntegerSlices(Function);
      llvmc::simplifyBitTests(Function);
      llvmc::factorCommonBranchTests(Function);
      llvmc::factorLoopPhiExpressions(Function);
      llvmc::distributeReturnEdges(Function);
    }
  llvm::LoopAnalysisManager Loops;
  llvm::FunctionAnalysisManager Functions;
  llvm::CGSCCAnalysisManager CallGraph;
  llvm::ModuleAnalysisManager Modules;
  llvm::PassBuilder Passes;
  Passes.registerModuleAnalyses(Modules);
  Passes.registerCGSCCAnalyses(CallGraph);
  Passes.registerFunctionAnalyses(Functions);
  Passes.registerLoopAnalyses(Loops);
  Passes.crossRegisterProxies(Loops, Functions, CallGraph, Modules);
  llvm::FunctionPassManager Normalize;
  if (HasVectors) {
    // C has no masked memory operation. Lower it to guarded lane accesses
    // before scalarizing vectors, retaining fault suppression and avoiding
    // reads of poison values in inactive lanes. This PassBuilder has generic
    // target information, so native SIMD availability does not retain masks.
    Normalize.addPass(llvm::ScalarizeMaskedMemIntrinPass());
    llvm::ScalarizerPassOptions ScalarOptions;
    // LLVM only splits simple accesses: volatile and atomic vectors still
    // reach the unsupported-instruction guard below.
    ScalarOptions.ScalarizeLoadStore = true;
    Normalize.addPass(llvm::ScalarizerPass(ScalarOptions));
    // Vector packing can leave constant wide-integer expressions after lane
    // projection. Simplify them before printing C, including when pipeline
    // optimization is disabled: i386 C cannot spell a native i128 carrier.
    Normalize.addPass(llvm::InstSimplifyPass());
  }
  Normalize.addPass(llvm::DCEPass());
  llvm::ModulePassManager Pipeline;
  Pipeline.addPass(
      llvm::createModuleToFunctionPassAdaptor(std::move(Normalize)));
  std::vector<ParkedInvokeResult> ParkedInvokeResults;
  if (HasVectors)
    ParkedInvokeResults = parkVectorInvokeResults(*Projection);
  Pipeline.run(*Projection, Modules);
  if (HasVectors) {
    // Lane-width-changing vector casts create new scalar/vector bitcasts in
    // Scalarizer. Lower those with the source layout before scalarizing their
    // explicit lane gathers, too. The second pass introduces no new casts.
    lowerPackedVectorBitcasts(*Projection);
    Modules.invalidate(*Projection, llvm::PreservedAnalyses::none());
    Pipeline.run(*Projection, Modules);
    restoreVectorInvokeResults(ParkedInvokeResults);
  }
  // DCE can retire every consumer of an architectural EFLAGS snapshot while
  // retaining its side-effecting inline-asm carrier. Drop only the exact
  // owned, unused read in this source clone; live snapshots stay in place.
  for (auto &Function : *Projection)
    if (ProjectionFunctions.contains(Function))
      for (auto &Block : Function)
        for (auto I = Block.begin(); I != Block.end();) {
          auto *Call = llvm::dyn_cast<llvm::CallInst>(&*I++);
          if (Call && Call->use_empty() &&
              isDiscardableX86FlagRead(Opts.TheArch, *Call))
            Call->eraseFromParent();
        }
  // Dead address computations no longer count as uses of a GOT mirror.
  // The source clone alone can replace the run's ordinary data objects.
  if (!ProjectionOnly)
    if (const BinaryImage *Image = Img ? Img : Opts.Image)
      llvmc::defineELFImageObjects(*Projection, *Image);
  if (llvm::verifyModule(*Projection, &llvm::errs())) {
    // A source pass left a definition's IR invalid. Leave it out as above,
    // from the caller's module, so that no pass runs on its body again.
    LeftOutDefinitions LeftOut;
    if (CanLeaveOut)
      for (const auto &Function : Mod) {
        const auto *Projected =
            llvm::dyn_cast_or_null<llvm::Function>(ValueMap->lookup(&Function));
        if (Projected && !Projected->isDeclaration())
          if (auto Finding = verificationFinding(*Projected))
            LeftOut.emplace_back(&Function, std::move(*Finding));
      }
    return !LeftOut.empty() &&
           emitWithoutDefinitions(*this, Mod, LeftOut, Out, Opts, Dbg, Img);
  }
  if (HasVectors) {
    if (!ProjectionOnly)
      for (const auto &Global : Projection->globals())
        if (containsVectorType(Global.getValueType()))
          throw std::runtime_error(
              "C projection retains an unsupported vector global");
    // A body whose vector use C cannot write leaves its definition out of a
    // unit that names what it leaves out; its callers call the declaration,
    // whose signature C must still write.
    llvm::DenseMap<const llvm::Value *, std::string> Unwritable;
    for (const auto &F : *Projection) {
      if (!ProjectionFunctions.contains(F))
        continue;
      if (!ProjectionOnly && F.isDeclaration() && F.isIntrinsic())
        continue;
      if (!isCVectorBoundarySignature(F.getFunctionType()))
        throw std::runtime_error(
            "C projection retains an unsupported vector signature");
      if (auto Reason = unwritableVectorBody(F, Opts.TheArch)) {
        if (!CanLeaveOut)
          throw std::runtime_error(*Reason);
        Unwritable.try_emplace(&F, std::move(*Reason));
      }
    }
    if (!Unwritable.empty()) {
      LeftOutDefinitions LeftOut;
      for (const auto &Function : Mod) {
        const llvm::Value *Projected = ValueMap->lookup(&Function);
        const auto Found = Unwritable.find(Projected);
        if (Found != Unwritable.end())
          LeftOut.emplace_back(&Function, Found->second);
      }
      return emitWithoutDefinitions(*this, Mod, LeftOut, Out, Opts, Dbg, Img);
    }
  }
  ValueMap.reset();
  CEmitterOptions EditedOpts = Opts;
  SourceVariableTypes EditedTypes;
  if (Opts.VariableTypes)
    EditedTypes = *Opts.VariableTypes;
  if (Opts.VariableEdits && !Opts.VariableEdits->empty()) {
    std::string Snapshot = Opts.VariableSnapshot;
    bool Failed = false;
    unsigned Index = 0;
    if (ProjectionOnly)
      llvmc::captureSourceValueIds(
          *const_cast<llvm::Function *>(ProjectionOnly));
    for (const auto &Edit : *Opts.VariableEdits) {
      SourceVariableEditResult Result;
      if (!ProjectionOnly)
        Result.Refusal = "Select one function for a variable association";
      else if (Failed || Snapshot.empty() || Edit.Snapshot != Snapshot)
        Result.Refusal = "The source analysis or an earlier association "
                         "changed; reset or reapply the association";
      else
        Result = llvmc::editVariableStorage(
            *const_cast<llvm::Function *>(ProjectionOnly), Edit, Index);
      if (Result.Applied)
        Snapshot = Edit.AfterSnapshot;
      else
        Failed = true;
      if (Opts.SourceMap)
        Opts.SourceMap->VariableEditResults.push_back(std::move(Result));
      ++Index;
    }
    if (Failed) {
      EditedTypes.Locals.clear();
      if (Opts.SourceMap && Opts.VariableTypes &&
          !Opts.VariableTypes->Locals.empty())
        Opts.SourceMap->StaleVariableTypes.push_back(
            "Local types were not bound because a variable association could "
            "not be replayed");
    }
    EditedOpts.VariableTypes = &EditedTypes;
    if (Opts.SourceMap)
      Opts.SourceMap->VariableSnapshot = Snapshot;
    if (llvm::verifyModule(*Projection, &llvm::errs()))
      throw std::runtime_error(
          "The private variable storage projection failed verification");
  }
  // Resolve surviving direct observations once for all renderings. Distinct
  // machine addresses merged into one instruction have no unique diagnostic
  // address. Expression ancestry alone is not a consuming operation's origin.
  LLVMCInstructionAddresses SourceAddresses;
  if (Sources)
    for (const auto &Observation : Sources->Observations) {
      if (Observation.ExpressionDerived)
        continue;
      const auto *Instruction =
          llvm::dyn_cast_or_null<llvm::Instruction>(Observation.Value);
      if (!Instruction)
        continue;
      const auto Function = Sources->Functions.find(Observation.Function);
      if (Function == Sources->Functions.end() ||
          static_cast<llvm::Value *>(Function->second) !=
              Instruction->getFunction())
        continue;
      const auto [At, Added] = SourceAddresses.try_emplace(
          Instruction, Observation.Occurrence.Address);
      if (!Added && At->second != Observation.Occurrence.Address)
        At->second.reset();
    }
  // All renderings of a multi-function unit use the same immutable image.
  // A single selected definition need not index the rest of that image.
  std::optional<RelocationProvenanceIndex> UnitRelocations;
  const RelocationProvenanceIndex *Relocations = nullptr;
  if (Img && !ProjectionOnly && Projection->size() > 1)
    Relocations = &UnitRelocations.emplace(*Img);
  if (!Opts.SourceMap && (!Opts.EmitIncludes || !Opts.RecordDefinitions)) {
    LLVMCWriter W(Out, EditedOpts, Dbg, Img, true, nullptr, &SourceAddresses,
                  Relocations);
    W.writeModule(*Projection, ProjectionOnly);
    return true;
  }
  std::string Ordinary;
  std::set<const llvm::CallBase *> SettledCalls;
  std::optional<std::set<std::string>> AllowedRecords;
  for (;;) {
    llvm::raw_string_ostream OS(Ordinary);
    LLVMCWriter Plain(OS, EditedOpts, Dbg, Img, true, nullptr, &SourceAddresses,
                      Relocations);
    Plain.AllowedAccessedRecords = AllowedRecords ? &*AllowedRecords : nullptr;
    Plain.writeModule(*Projection, ProjectionOnly);
    if (Plain.DefinedAccessedRecords.size() == Plain.AccessedRecords.size()) {
      // Only a single selected definition owns the writer's final call set.
      // Keep it for the same function in this projection, never across units.
      if (Opts.SourceMap && Plain.SelectedFunctions.selected().size() == 1)
        SettledCalls = std::move(Plain.StatementCalls);
      break;
    }
    // Only the completed body reveals which records the unit will define.
    // Each retry admits a strictly smaller set of named member views.
    AllowedRecords = std::move(Plain.DefinedAccessedRecords);
    Ordinary.clear();
    if (Opts.SourceMap) {
      Opts.SourceMap->Variables.clear();
      Opts.SourceMap->LocalTypes.reset();
    }
  }
  if (!Opts.SourceMap) {
    Out << Ordinary;
    return true;
  }
  using Recording = CSourceRecorder::Recording;
  const auto Record = [&](Recording Mode) {
    CSourceRecorder Recorder(*Opts.SourceMap, Ordinary, Mode);
    try {
      if (Sources)
        Recorder.prepareLLVMSources(*Sources);
      std::string Annotated;
      llvm::raw_string_ostream OS(Annotated);
      LLVMCWriter Marked(OS, EditedOpts, Dbg, Img, true, &Recorder,
                         &SourceAddresses, Relocations);
      Marked.AllowedAccessedRecords =
          AllowedRecords ? &*AllowedRecords : nullptr;
      // The combined proof can start at the placement the ordinary text
      // required. Independent retries still start from scratch.
      if (Mode == Recording::DefinitionsAndInstructions)
        Marked.StatementCalls = std::move(SettledCalls);
      Marked.writeModule(*Projection, ProjectionOnly);
      return Recorder.finish(Annotated, Ordinary);
    } catch (const std::exception &) {
      // Optional navigation cannot invalidate the successful ordinary render.
      return false;
    }
  };
  // Without library evidence a single byte-exact render can establish
  // definitions, instruction spans and frame clears together. If it fails,
  // either independent recording may still prove its own locations.
  if ((Opts.SourceMap->Recognitions &&
       !Opts.SourceMap->Recognitions->empty()) ||
      !Record(Recording::DefinitionsAndInstructions)) {
    Record(Recording::LibraryRegions);
    Record(Recording::Instructions);
  }
  Out << Ordinary;
  return true;
}

bool LLVMCEmitter::emitToFile(llvm::Module &Mod, const std::string &Path,
                              const CEmitterOptions &Opts, DebugContext *Dbg,
                              const BinaryImage *Img) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC) {
    llvm::WithColor::error() << "llvm_c_emitter: cannot open " << Path << ": "
                             << EC.message() << "\n";
    return false;
  }
  bool Ok = emit(Mod, OS, Opts, Dbg, Img);
  LLVM_DEBUG(llvm::dbgs() << "llvm_c_emitter: written to " << Path << "\n");
  return Ok;
}

} // namespace neverd
