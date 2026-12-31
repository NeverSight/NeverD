//===- LLVMControlFlowFailure.h - Unproved control-flow exits -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep a recovery failure distinct from a machine trap in LLVM and C output.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVMCONTROLFLOWFAILURE_H
#define NEVERD_BACKEND_LLVMCONTROLFLOWFAILURE_H

#include "neverd/Common.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace neverd::llvm_control_flow_failure {

inline constexpr llvm::StringLiteral SiteBundle("neverd.control-flow.failure");

enum class Reason : uint32_t {
  IndirectTargets = 1,
  SwitchDefault = 2,
  ResumeOutside = 3
};

struct Site {
  Reason Why;
  uint64_t Address;
  /// Only a resumable trap has a known continuation outside the function.
  std::optional<uint64_t> ResumeAt;

  void validate() const {
    switch (Why) {
    case Reason::IndirectTargets:
    case Reason::SwitchDefault:
      if (!ResumeAt)
        return;
      break;
    case Reason::ResumeOutside:
      if (ResumeAt && *ResumeAt != InvalidVA && *ResumeAt > Address)
        return;
      break;
    }
    throw std::invalid_argument("malformed control-flow failure site");
  }
};

inline llvm::CallInst *create(llvm::IRBuilder<> &Builder, Reason Why,
                              uint64_t Address,
                              std::optional<uint64_t> ResumeAt = std::nullopt) {
  Site{Why, Address, ResumeAt}.validate();
  auto *Trap = llvm::Intrinsic::getOrInsertDeclaration(
      Builder.GetInsertBlock()->getModule(), llvm::Intrinsic::trap);
  // Unlike ordinary metadata, the bundle prevents optimization from merging
  // distinct failure sites and attributing both paths to only one address.
  std::vector<llvm::Value *> Inputs{
      Builder.getInt32(static_cast<uint32_t>(Why)), Builder.getInt64(Address)};
  if (ResumeAt)
    Inputs.push_back(Builder.getInt64(*ResumeAt));
  llvm::OperandBundleDef Bundle(SiteBundle.str(), std::move(Inputs));
  return Builder.CreateCall(Trap, {}, {Bundle});
}

inline std::optional<Site> get(const llvm::CallBase &Call) {
  if (!Call.countOperandBundlesOfType(SiteBundle))
    return std::nullopt;
  const auto *Function = Call.getCalledFunction();
  if (!Function || Function->getIntrinsicID() != llvm::Intrinsic::trap ||
      !Call.arg_empty() || Call.getNumOperandBundles() != 1)
    throw std::invalid_argument("malformed control-flow failure site");
  const auto Inputs = Call.getOperandBundleAt(0).Inputs;
  if (Inputs.size() != 2 && Inputs.size() != 3)
    throw std::invalid_argument("malformed control-flow failure site");
  const auto Field = [&](unsigned Index, unsigned Bits) {
    const auto *Value = llvm::dyn_cast<llvm::ConstantInt>(Inputs[Index]);
    if (!Value || !Value->getType()->isIntegerTy(Bits))
      throw std::invalid_argument("malformed control-flow failure site");
    return Value->getZExtValue();
  };
  Site Result{static_cast<Reason>(Field(0, 32)), Field(1, 64), std::nullopt};
  if (Inputs.size() == 3)
    Result.ResumeAt = Field(2, 64);
  Result.validate();
  return Result;
}

} // namespace neverd::llvm_control_flow_failure

#endif // NEVERD_BACKEND_LLVMCONTROLFLOWFAILURE_H
