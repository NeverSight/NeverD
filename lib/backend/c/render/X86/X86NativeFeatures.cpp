//===- X86NativeFeatures.cpp - Native C feature ownership ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Repeated target attributes do not merge. Collect instruction requirements
/// and emit exactly one attribute for the compiler interfaces in use.
///
//===----------------------------------------------------------------------===//

#include "X86NativeFeatures.h"

#include "X64CallRCX.h"
#include "X86APXAtomic.h"
#include "X86AmxState.h"
#include "X86BoundedLeaf.h"
#include "X86CompressExpand.h"
#include "X86FourSource.h"
#include "X86RepState.h"

#include "neverd/backend/X86/X86InvpcidSource.h"
#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/backend/c/render/NativeVectorCall.h"
#include "neverd/backend/llvm/X86/LLVMX86SHA.h"
#include "neverd/backend/llvm/X86/X86SgxNative.h"
#include "neverd/backend/llvm/X86/X86SystemStateNative.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"

#include <functional>
#include <set>

namespace neverd {
namespace {
// A Linux WARN or jump label owns an instruction and a table record. The
// unique asm operand prevents merging, not inlining or loop cloning. C
// has no noduplicate attribute for inline asm. Keep the owner out of line
// and discourage code growth only in these definitions. Check the records
// in the optimized object too; this is not a compiler guarantee.
constexpr char SiteOwner[] = "#if defined(__clang__)\n"
                             "__attribute__((noinline, minsize))\n"
                             "#elif defined(__GNUC__)\n"
                             "__attribute__((noinline, noclone))\n"
                             "#endif\n";

std::string featureNames(const std::set<std::string> &Features) {
  std::string Text;
  for (const auto &Name : Features) {
    if (!Text.empty())
      Text += ',';
    Text += Name;
  }
  return Text;
}
/// Header intrinsics and native operations may occur in the same function.
/// Collect their features before emitting any of the conditional attributes.
void addHeaderFeatures(const HighExpr &Expr, std::set<std::string> &Required) {
  using I = Intrinsic;
  switch (Expr.IntrinsicId) {
  case I::Gf2p8MulB:
  case I::Gf2p8AffineQb:
  case I::Gf2p8AffineInvQb:
    if (Expr.Type && Expr.Type->Size) {
      Required.insert("gfni");
      if (Expr.Type->Size == 32)
        Required.insert("avx");
      else if (Expr.Type->Size == 64)
        Required.insert("avx512f");
    }
    return;
  case I::Vdbpsadbw:
    Required.insert("avx512bw");
    if (Expr.Type && Expr.Type->Size != 64)
      Required.insert("avx512vl");
    return;
#define NEVERD_X86_TARGET_FEATURE(Intrinsic, Feature)                          \
  case I::Intrinsic:                                                           \
    Required.insert(Feature);                                                  \
    break;
#include "neverd/backend/c/render/X86/X86IntrinsicTargetFeatures.def"
  default:
    break;
  }
  // A widened SSE form also requires the features of the wider intrinsic.
  if (Expr.Type && Expr.Type->Kind == NdTypeKind::Int)
    if (const auto Wide =
            x86WidenedIntrinsic(Expr.IntrinsicId, Expr.Type->Size))
      for (llvm::StringRef Feature :
           llvm::split(llvm::StringRef(Wide->Features), ','))
        Required.insert(Feature.str());
}

/// The target feature the compiler's header declares a scalar intrinsic of
/// intrinsics_x86_llvm_cnames.inc with: a function that calls it names the
/// feature, since the header's definition is inlined into it.
const char *headerIntrinsicFeature(llvm::StringRef Name) {
  if (Name.starts_with("llvm.x86.bmi.pdep.") ||
      Name.starts_with("llvm.x86.bmi.pext."))
    return "bmi2";
  if (Name.starts_with("llvm.x86.sse42.crc32."))
    return "crc32";
  if (Name == "llvm.x86.xbegin" || Name == "llvm.x86.xabort" ||
      Name == "llvm.x86.xtest")
    return "rtm";
  return nullptr;
}
std::string preamble(const std::set<std::string> &Amx, bool Sgx, bool Rep,
                     bool Compare, bool Bounded, bool BoundedEnclu,
                     const std::set<std::string> &Required = {}) {
  if (Amx.empty() && !Sgx && !Rep && !Bounded && Required.empty())
    return {};
  std::string Text;
  if (!Amx.empty())
    Text += "#ifndef NEVERD_X86_AMX\n"
            "#if defined(__NEVERC_X86_AMX_CONTROLS__) && "
            "__NEVERC_X86_AMX_CONTROLS__ >= 1\n"
            "#define NEVERD_X86_NATIVE_AMX 1\n"
            "#endif\n"
            "#if !defined(NEVERD_X86_NATIVE_AMX) && defined(__has_builtin)\n"
            "#if __has_builtin(__builtin_ia32_ldtilecfg_address) && "
            "__has_builtin(__builtin_ia32_tilemovrow_reg)\n"
            "#define NEVERD_X86_NATIVE_AMX 1\n"
            "#endif\n#endif\n"
            "#if defined(NEVERD_X86_NATIVE_AMX)\n"
            "#define NEVERD_X86_AMX(native, ...) native\n"
            "#else\n"
            "#define NEVERD_X86_AMX(native, ...) __VA_ARGS__\n"
            "#endif\n#endif\n"
            "#ifndef NEVERD_X86_AMX_STACK\n"
            "#if defined(NEVERD_X86_NATIVE_AMX) && "
            "defined(__NEVERC_X86_NATIVE_MEMORY_STACK_REFERENCE__) && "
            "__NEVERC_X86_NATIVE_MEMORY_STACK_REFERENCE__ >= 1\n"
            "#define NEVERD_X86_AMX_STACK(native, ...) native\n"
            "#else\n"
            "#define NEVERD_X86_AMX_STACK(native, ...) __VA_ARGS__\n"
            "#endif\n#endif\n"
            "#ifndef NEVERD_X86_AMX_STACK_MEMORY\n"
            "#if defined(__NEVERC_X86_AMX_STACK_MEMORY__) && "
            "__NEVERC_X86_AMX_STACK_MEMORY__ >= 1\n"
            "#define NEVERD_X86_AMX_STACK_MEMORY(native) native\n"
            "#else\n"
            "#define NEVERD_X86_AMX_STACK_MEMORY(native) "
            "({ _Static_assert(0, \"AMX stack memory requires a compiler with "
            "native stack-memory intrinsics\"); })\n"
            "#endif\n#endif\n";
  if (Bounded)
    Text += "#ifndef NEVERD_X86_BOUNDED_LEAF\n"
            "#if defined(__NEVERC_X86_BOUNDED_LEAF_STATE__) && "
            "__NEVERC_X86_BOUNDED_LEAF_STATE__ >= 1\n"
            "#define NEVERD_X86_NATIVE_BOUNDED_LEAF 1\n"
            "#define NEVERD_X86_BOUNDED_LEAF(native, ...) native\n"
            "#else\n#define NEVERD_X86_BOUNDED_LEAF(native, ...) __VA_ARGS__\n"
            "#endif\n#endif\n";
  if (Sgx)
    Text += "#ifndef NEVERD_X86_SGX\n"
            "#if defined(__NEVERC_X86_SGX_COMPLETION__) && "
            "__NEVERC_X86_SGX_COMPLETION__ >= 1\n"
            "#define NEVERD_X86_NATIVE_SGX 1\n"
            "#define NEVERD_X86_SGX(native, ...) native\n"
            "#else\n"
            "#define NEVERD_X86_SGX(native, ...) __VA_ARGS__\n"
            "#endif\n#endif\n";
  if (Rep)
    Text += "#ifndef NEVERD_X86_REP\n"
            "#if defined(__NEVERC_X86_REP_STATE__) && "
            "__NEVERC_X86_REP_STATE__ >= 1\n"
            "#define NEVERD_X86_REP(native, ...) native\n"
            "#else\n"
            "#define NEVERD_X86_REP(native, ...) __VA_ARGS__\n"
            "#endif\n#endif\n";
  const auto AmxNames = featureNames(Amx);
  const auto Attribute = [&](const std::string &Names) {
    auto All = featureNames(Required);
    if (!Names.empty())
      All += (All.empty() ? "" : ",") + Names;
    if (Compare)
      All += All.empty() ? "sahf" : ",sahf";
    return All.empty() ? std::string()
                       : "__attribute__((target(\"" + All + "\")))\n";
  };
  const auto End = Compare || !Required.empty()
                       ? "#else\n" + Attribute("") + "#endif\n"
                       : "#endif\n";
  std::string SgxCondition;
  if (Sgx)
    SgxCondition = "defined(NEVERD_X86_NATIVE_SGX)";
  if (BoundedEnclu)
    SgxCondition += (SgxCondition.empty() ? "" : " || ") +
                    std::string("defined(NEVERD_X86_NATIVE_BOUNDED_LEAF)");
  if (!Amx.empty() && !SgxCondition.empty())
    Text += "#if defined(NEVERD_X86_NATIVE_AMX) && (" + SgxCondition + ")\n" +
            Attribute(AmxNames + ",sgx") +
            "#elif defined(NEVERD_X86_NATIVE_AMX)\n" + Attribute(AmxNames) +
            "#elif " + SgxCondition + "\n" + Attribute("sgx") + End;
  else if (!Amx.empty())
    Text += "#if defined(NEVERD_X86_NATIVE_AMX)\n" + Attribute(AmxNames) + End;
  else if (!SgxCondition.empty())
    Text += "#if " + SgxCondition + "\n" + Attribute("sgx") + End;
  else if (Compare || !Required.empty())
    Text += Attribute("");
  return Text;
}
} // namespace

std::string x86NativeFunctionPreamble(const HighFunc &Function,
                                      Arch TargetArch) {
  bool Atomic = false, Compact = false, FourSource = false, NativeCall = false;
  bool Sgx = false, Rep = false, Compare = false, Bounded = false,
       BoundedEnclu = false, HasSite = false;
  std::set<std::string> Required;
  HighExprSet Seen;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || !Seen.insert(E.get()).second)
      return;
    addHeaderFeatures(*E, Required);
    HasSite |= E->IntrinsicId == Intrinsic::X86LinuxWarn ||
               E->IntrinsicId == Intrinsic::X86LinuxJumpLabel;
    Atomic |= isX86AtomicIntrinsic(E->IntrinsicId);
    NativeCall |= E->IntrinsicId == Intrinsic::X64CallRCX;
    if (isX86CompactMemory(E->IntrinsicId)) {
      Compact = true;
      const auto P = x86CompactHighPlan(TargetArch, *E);
      for (const auto &Name : x86CompactSourceFeatures(P))
        Required.insert(Name);
    }
    if (E->IntrinsicId == Intrinsic::X86FourSourceMemory) {
      (void)x86FourSourceHighPlan(TargetArch, *E);
      FourSource = true;
      Required.insert("avx512f");
    }
    Sgx |= isX86SgxIntrinsic(E->IntrinsicId);
    if (E->IntrinsicId == Intrinsic::X86SgxTransferAtContext) {
      Required.insert("sgx");
      Required.insert("xsave");
    }
    if (isX86BoundedLeafIntrinsic(E->IntrinsicId)) {
      Bounded = true;
      BoundedEnclu |= isX86EncluLeaf(E->IntrinsicId);
      Compare = true;
    }
    if (const auto C = x86RepContract(E->IntrinsicId)) {
      Rep = true;
      Compare |= C->Compare && TargetArch == Arch::X64;
    }
    if (E->IntrinsicId == Intrinsic::CetIncSsp ||
        x86SystemStateContract(E->IntrinsicId).Kind ==
            X86SystemStateKind::ShadowTokenCarry ||
        E->IntrinsicId == Intrinsic::CetSaveprevssp)
      Required.insert("shstk");
    if (const auto C = x86SystemStateContract(E->IntrinsicId); C.Mnemonic)
      if (const auto *Feature = x86SystemNativeTargetFeature(
              std::string("llvm.x86.") + C.Mnemonic))
        Required.insert(Feature);
    for (const auto &Operand : E->Operands)
      Visit(Operand);
  };
  walkStmts(Function.Body, [&](const HighStmt &S) { forEachExpr(S, Visit); });
  if (NativeCall)
    Required.insert({"arch=x86-64", "no-avx", "no-avx2", "no-avx512f"});
  return std::string(Atomic ? X86APXAtomicCompilerDispatch : "") +
         (NativeCall ? X64CallRCXCompilerContract : "") +
         (Compact ? X86CompactCompilerDispatch : "") +
         (FourSource ? X86FourSourceCompilerDispatch : "") +
         preamble(x86AmxFunctionFeatures(Function), Sgx, Rep, Compare, Bounded,
                  BoundedEnclu, Required) +
         (HasSite ? SiteOwner : "");
}
std::string x86NativeFunctionPreamble(const llvm::Function &Function,
                                      Arch TargetArch) {
  bool Atomic = false, Compact = false, FourSource = false, NativeCall = false;
  bool Sgx = false, Rep = false, Compare = false, Bounded = false,
       BoundedEnclu = false, HasSite = false;
  std::set<std::string> Required;
  for (const auto &Block : Function)
    for (const auto &Instruction : Block) {
      const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction);
      if (!Call)
        continue;
      NativeCall |= isX64CallRCX(TargetArch, *Call);
      if (const auto *F = Call->getCalledFunction())
        Atomic |= bool(x86APXAtomicName(F->getName().str()));
      if (const auto *Asm =
              llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand()))
        Atomic |= llvm::StringRef(Asm->getAsmString())
                      .starts_with(X86APXAtomicAsmMarker);
      if (const auto P = x86CompactCallPlan(TargetArch, *Call)) {
        Compact = true;
        for (const auto &Name : x86CompactSourceFeatures(*P))
          Required.insert(Name);
      }
      if (x86FourSourceCallPlan(TargetArch, *Call)) {
        FourSource = true;
        Required.insert("avx512f");
      }
      if (llvmX86SHA256CName(*Call))
        Required.insert("sha");
      if (const auto *Asm =
              llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand());
          Asm && Asm->getAsmString() == X86InvpcidAssembly)
        Required.insert("invpcid");
      if (const auto Native = nativeVectorCall(*Call, TargetArch);
          Native && Native->Feature)
        Required.insert(Native->Feature);
      const auto *Result = llvm::dyn_cast<llvm::StructType>(Call->getType());
      const Arch RepArch = Result && Result->getNumElements() &&
                                   Result->getElementType(0)->isIntegerTy(64)
                               ? Arch::X64
                               : Arch::X86;
      if (const auto Id = x86BoundedLeafCallId(RepArch, *Call)) {
        Bounded = true;
        BoundedEnclu |= isX86EncluLeaf(*Id);
        Compare = true;
      }
      if (const auto P = x86RepCallPlan(RepArch, *Call)) {
        Rep = true;
        Compare |= P->Contract.Compare && RepArch == Arch::X64;
      }
      if (const auto *Callee = Call->getCalledFunction()) {
        if (Callee->getName() == "llvm.x86.enclu.transfer.at.context") {
          Required.insert("sgx");
          Required.insert("xsave");
        }
        Sgx |= isX86SgxNativeName(Callee->getName().str());
        if (const auto *Feature =
                x86SystemNativeTargetFeature(Callee->getName().str()))
          Required.insert(Feature);
        if (const auto *Feature = headerIntrinsicFeature(Callee->getName()))
          Required.insert(Feature);
      }
      if (const auto *Asm =
              llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())) {
        const auto Text = llvm::StringRef(Asm->getAsmString()).trim();
        const auto Mnemonic = Text.substr(0, Text.find_first_of(" \t\r\n"));
        if (Call->cannotDuplicate() &&
            Call->hasFnAttr(llvm::Attribute::NoMerge))
          HasSite |= Text.contains(".pushsection __jump_table,") ||
                     Text.contains(".pushsection __bug_table,");
        Sgx |= Mnemonic == "encls" || Mnemonic == "enclv";
        if (Text.starts_with("# saveprevssp\n"))
          Required.insert("shstk");
        // An older SDK's owned assembly can select a native C builtin later.
        // Its feature requirement must survive that assembly representation.
        if (const auto *Feature =
                x86SystemNativeTargetFeature("llvm.x86." + Mnemonic.str()))
          Required.insert(Feature);
      }
    }
  if (NativeCall)
    Required.insert({"arch=x86-64", "no-avx", "no-avx2", "no-avx512f"});
  return std::string(Atomic ? X86APXAtomicCompilerDispatch : "") +
         (NativeCall ? X64CallRCXCompilerContract : "") +
         (Compact ? X86CompactCompilerDispatch : "") +
         (FourSource ? X86FourSourceCompilerDispatch : "") +
         preamble(x86AmxFunctionFeatures(Function), Sgx, Rep, Compare, Bounded,
                  BoundedEnclu, Required) +
         (HasSite ? SiteOwner : "");
}
} // namespace neverd
