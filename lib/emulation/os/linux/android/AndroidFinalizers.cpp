//===- AndroidFinalizers.cpp - Guest C++ destruction callbacks -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "AndroidInternal.h"

#include "neverd/emulation/Limits.h"

namespace neverd::emulation::android_model {
BionicResult Bionic::registerExit(const NativeCallEvent &Call) {
  if (ExitCallbacks.size() ==
      ::neverd::limits::emulation::kAndroidFinalizersMaxExitCallbacks)
    return failure(diagnostic::ExitCallbackLimit);
  const auto &A = Call.Arguments;
  ExitCallbacks.push_back({A[0], A[1], A[2]});
  return std::optional<BionicValue>(uint64_t(0));
}

BionicResult Bionic::finalize(uint64_t DSO) {
  // Rescan after each returning callback: guest code may register a newer
  // handler or recursively finalize either this DSO or the entire registry.
  for (size_t I = ExitCallbacks.size(); I != 0; --I) {
    const auto Callback = ExitCallbacks[I - 1];
    if (!Callback.Entry || (DSO && Callback.DSO != DSO))
      continue;
    if (Callback.Entry % entryAlignment(CPU.architecture()))
      return failure(diagnostic::ExitCallbackAlignment);
    if (auto E =
            access(Callback.Entry, entryAlignment(CPU.architecture()), Execute))
      return std::move(E);
    // Retire before entering guest code so a recursive finalize cannot invoke
    // this registration again. Do not retain an iterator across that code.
    ExitCallbacks.erase(ExitCallbacks.begin() + I - 1);
    return std::optional<BionicValue>(GuestCallback{
        Callback.Entry, {Callback.Argument}, FinalizeCallback{DSO}});
  }
  if (!DSO)
    ExitCallbacks.clear();
  // The ABI leaves x0 unspecified for this void call.
  return std::optional<BionicValue>(uint64_t(0));
}

BionicResult Bionic::finalizeCall(const NativeCallEvent &Call) {
  return finalize(Call.Arguments[0]);
}

} // namespace neverd::emulation::android_model
