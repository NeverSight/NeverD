//===- X86UD0.cpp - Render an encoded x64 UD0 ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate the encoded instruction before printing it in either C route.
//===----------------------------------------------------------------------===//

#include "X86UD0.h"

#include "neverd/backend/X86/X86UD0.h"
#include "neverd/loader/X86/X86FaultFetch.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"

#include <stdexcept>

namespace neverd {
namespace {

std::string builtin(const X86UD0Encoding &E) {
  return "__builtin_ia32_ud0(" + std::to_string(E.Size) + "U, " +
         std::to_string(E.Low) + "ULL, " + std::to_string(E.High) + "ULL);";
}

std::string render(const X86UD0Encoding &E) {
  return "({\n#if __has_builtin(__builtin_ia32_ud0)\n" + builtin(E) +
         "\n#else\n__asm__ volatile(\"" + x86UD0Assembly(E) +
         "\" ::: \"memory\");\n__builtin_unreachable();\n#endif\n})";
}

std::string entryBody(const X86UD0Encoding &E, uint64_t Padding) {
  std::string Body;
  if (Padding)
    Body = "    __asm__(\"" + x86UD0EntryNOPs(Padding) + "\");\n";
  return Body + "#ifdef __X86_NAKED_UD0__\n    " + builtin(E) +
         "\n#else\n    __asm__(\"" + x86UD0Assembly(E) + "\");\n#endif\n}\n";
}

X86UD0Encoding expressionEncoding(const HighExpr &E) {
  if (!E.IntrinsicOutputs.empty())
    throw std::invalid_argument("x64 UD0 cannot produce a register value");
  if (E.Operands.empty())
    return X86UD0OpcodeOnly;
  if (E.Operands.size() != 3)
    throw std::invalid_argument("invalid HighC x64 UD0 operand count");
  for (unsigned I = 0; I < E.Operands.size(); ++I) {
    const auto &V = E.Operands[I];
    if (!V || V->Kind != ExprKind::Const || !V->Type ||
        V->Type->Kind != NdTypeKind::Int ||
        V->Type->Size != (I == 0 ? sizeof(uint32_t) : sizeof(uint64_t)))
      throw std::invalid_argument("invalid HighC x64 UD0 encoding operand");
  }
  return requireX86UD0Encoding(E.Operands[0]->ConstVal, E.Operands[1]->ConstVal,
                               E.Operands[2]->ConstVal);
}

std::optional<X86UD0Encoding> callEncoding(Arch A, const llvm::CallBase &Call) {
  const auto *Fn = Call.getCalledFunction();
  const auto *Tag = Call.getMetadata(X86UD0AssemblyTag);
  if (!(Fn && Fn->getName() == X86UD0NativeName) && !Tag)
    return std::nullopt;
  if (A != Arch::X64 || !llvm::isa<llvm::CallInst>(Call) ||
      !Call.getType()->isVoidTy() || !Call.doesNotReturn() ||
      Call.arg_size() != 3)
    throw std::invalid_argument("invalid LLVM x64 UD0 call");
  uint64_t Words[3];
  for (unsigned I = 0; I < 3; ++I) {
    const auto *V = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(I));
    if (!V || !V->getType()->isIntegerTy(I == 0 ? 32 : 64))
      throw std::invalid_argument("invalid LLVM x64 UD0 encoding operand");
    Words[I] = V->getZExtValue();
  }
  const auto Encoding = requireX86UD0Encoding(Words[0], Words[1], Words[2]);
  if (Tag) {
    const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
    if (!Asm || Tag->getNumOperands() || !Asm->hasSideEffects() ||
        Asm->getAsmString() != x86UD0Assembly(Encoding) ||
        Asm->getConstraintString() != X86UD0Constraints)
      throw std::invalid_argument("invalid LLVM x64 UD0 assembly");
  }
  return Encoding;
}

} // namespace

std::string renderX86UD0Expression(const HighExpr &E) {
  return render(expressionEncoding(E));
}

std::optional<std::string> renderX86UD0Call(Arch A,
                                            const llvm::CallBase &Call) {
  if (auto E = callEncoding(A, Call))
    return render(*E);
  return std::nullopt;
}

std::optional<std::string> x86UD0EntryBody(const BinaryImage *Image,
                                           const HighFunc &F) {
  if (!Image || F.Body.size() != 1)
    return std::nullopt;
  const auto &S = F.Body.front();
  const auto &Call = S.Kind == StmtKind::Call ? S.CallExpr : S.Val;
  if ((S.Kind != StmtKind::Call && S.Kind != StmtKind::ExprStmt) || !Call ||
      Call->Kind != ExprKind::Call || Call->IntrinsicId != Intrinsic::Ud0)
    return std::nullopt;
  const auto E = expressionEncoding(*Call);
  if (auto Padding = x86UD0EntryPadding(Image, F.Entry, S.sourceAddress(), E))
    return entryBody(E, *Padding);
  return std::nullopt;
}

std::optional<std::string> x86UD0EntryBody(Arch A, const llvm::Function &F) {
  if (!F.hasFnAttribute(X86UD0EntryAttribute))
    return std::nullopt;
  uint64_t Padding;
  if (A != Arch::X64 || F.size() != 1 ||
      !F.hasFnAttribute(llvm::Attribute::Naked) ||
      F.getFnAttribute(X86UD0EntryAttribute)
          .getValueAsString()
          .getAsInteger(10, Padding) ||
      F.front().size() != (Padding ? 3u : 2u) ||
      !llvm::isa<llvm::UnreachableInst>(F.front().back()))
    throw std::invalid_argument("invalid LLVM x64 UD0 entry");
  auto I = F.front().begin();
  if (Padding) {
    const auto *Call = llvm::dyn_cast<llvm::CallInst>(&*I++);
    const auto *Asm =
        Call ? llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())
             : nullptr;
    if (!Asm || !Call->arg_empty() || !Call->getType()->isVoidTy() ||
        !Asm->hasSideEffects() || Asm->getConstraintString() != "~{memory}" ||
        Asm->getAsmString() != x86UD0EntryNOPs(Padding))
      throw std::invalid_argument("invalid LLVM x64 UD0 entry padding");
  }
  const auto *Call = llvm::dyn_cast<llvm::CallInst>(&*I);
  const auto E = Call ? callEncoding(A, *Call) : std::nullopt;
  if (!E || E->Size != x86::kMaxInstructionLen)
    throw std::invalid_argument("invalid LLVM x64 UD0 entry instruction");
  return entryBody(*E, Padding);
}

} // namespace neverd
