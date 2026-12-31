//===- AArch64LinuxCallProbes.h - Kernel call evidence ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_AARCH64LINUXCALLPROBES_H
#define NEVERD_LIB_PIPELINE_AARCH64LINUXCALLPROBES_H

#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>

namespace neverd {

struct AArch64BTFEvidence;
struct BinaryImage;
struct LowFunc;
struct LowOp;
struct MedFunc;
struct PipelineResult;
namespace types {
class BTFIntegerCallIndex;
}

namespace pipeline_detail {

bool writesVGICListRegister(const BinaryImage &Image, const LowFunc &Body);

/// Bind a checked post-write trace to its actual store, after SSA.
void observeMMIOWrites(MedFunc &Func, va_t PostWrite);

/// Resolve a positive input witness. An empty signature separately
/// requires proving that every path ignores the incoming value.
/// NullaryTargets are verified direct callees in address order.
std::optional<AArch64LinuxRoutineABI>
kernelInputVariant(const LocalRegisterEffect &Effect,
                   AArch64LinuxRoutineABI ABI,
                   llvm::ArrayRef<va_t> NullaryTargets = {});

bool specializedContextTransition(
    const BinaryImage &Image, const LowFunc &Body,
    const std::map<va_t, GPRFamilyMask> &StateInputs);

/// Prove the private SVE probe no longer observes its bitmap parameter.
bool specializedSVEProbe(const BinaryImage &Image, const PipelineResult &Result,
                         const LowFunc &Body,
                         const std::map<va_t, const LowFunc *> &Selected);

std::optional<SourceFunctionTypeHint>
pageTableInstallSignature(const BinaryImage &Image, const LowFunc &Body,
                          const std::map<va_t, GPRFamilyMask> &CallInputs);

/// Prove that all X0 bits above the declared integer result are zero.
bool returnsViaW0(const BinaryImage &Image, const LowFunc &Body,
                  unsigned ValueBytes);

/// A role identifies a candidate, not the arguments retained by this build.
inline bool variableVCPUCall(AArch64LinuxRoutineABI ABI) {
  using Role = AArch64LinuxRoutineABI;
  return ABI == Role::KVMVGICPut || ABI == Role::KVMVGICv4Put ||
         ABI == Role::KVMVCPUBlock;
}

/// The wakeup list and the source boolean can both disappear under LTO.
bool specializedWakeIRQ(const BinaryImage &Image, const LowFunc &Body);

/// A shared return can carry a print count or unrelated call results.
/// For the latter, check each declared argument against the selected body.
struct KernelReceiver {
  enum class Kind : uint8_t {
    Signature,
    X0Forwarder,
    LoadsOnly,
    ResultStorage,
    RecordWriter,
    RecordCleanup
  };
  va_t Entry;
  const LowFunc *Body = nullptr;
  Kind Mode = Kind::Signature;
  uint32_t WrittenBytes = 0;
  /// A cleanup may leave the address used to update a record in X0.
  /// Check its base and offset only after binding the BTF declaration.
  const LowOp *Field = nullptr;
};

/// A RET with an optional BTI landing pad does not by itself identify a
/// signature. Check its declaration with the other kernel receivers.
std::optional<KernelReceiver> kernelX0Forwarder(const BinaryImage &Image,
                                                va_t Entry,
                                                const LowFunc *Body = nullptr);

std::optional<KernelReceiver> kernelReceiver(const BinaryImage &Image,
                                             const LowFunc &Body);

/// One index for the selected functions and their immediate callees. BTF
/// borrows bytes from the image for the duration of source conversion.
class KernelCallEvidence {
  std::shared_ptr<const types::BTFIntegerCallIndex> Index;
  bool NoTable = false;
  std::map<va_t, GPRFamilyMask> PutInputs;

public:
  KernelCallEvidence(const BinaryImage &Image, const PipelineResult &Result,
                     const std::map<va_t, AArch64LinuxRoutineABI> &Candidates,
                     const std::map<va_t, const LowFunc *> &Selected,
                     bool NeedVCPU);
  /// A straight-line constructor may end by calling a record writer.
  va_t recordWriterTarget(const KernelReceiver &Candidate) const;
  void visitReceiverSignatures(
      const BinaryImage &Image, llvm::ArrayRef<KernelReceiver> Entries,
      llvm::ArrayRef<va_t> NullaryCalls, AArch64BTFEvidence &Evidence,
      llvm::function_ref<bool(va_t)> IsBound,
      llvm::function_ref<void(va_t, SourceFunctionTypeHint)> Publish) const;
  std::optional<SourceFunctionTypeHint>
  signature(const BinaryImage &Image, const LowFunc &Body,
            AArch64LinuxRoutineABI ABI) const;
};

} // namespace pipeline_detail
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_AARCH64LINUXCALLPROBES_H
