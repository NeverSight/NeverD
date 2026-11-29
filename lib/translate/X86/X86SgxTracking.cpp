//===- X86SgxTracking.cpp - SGX logical processor entry epochs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track EPC shootdowns across logical processors scheduled on one package.
//===----------------------------------------------------------------------===//

#include "neverd/translate/X86/X86SgxMemory.h"

namespace neverd::translate {

std::unique_ptr<X86SgxMemory> X86SgxMemory::createLogicalProcessor() const {
  auto CPU = std::unique_ptr<X86SgxMemory>(new X86SgxMemory(Package));
  CPU->Features = Features;
  CPU->Enabled = Enabled;
  for (const auto &[Bit, Register] : ExtendedRegisters)
    CPU->ExtendedRegisters[Bit].resize(Register.size());
  return CPU;
}

void X86SgxMemory::setActive(std::optional<X86SgxEnclave> Enclave) {
  if (!Enclave) {
    if (Running)
      Package->ActiveTCS.erase(Running->TCS);
    JoinedEpoch.reset();
  } else if (!Active || Active->SECS != Enclave->SECS) {
    JoinedEpoch = Package->Epochs[Enclave->SECS].Current;
    // Discarding a CPU handle cannot retire a live TCS or acknowledge an IPI.
    if (Running)
      Package->ActiveTCS[Running->TCS] = JoinedEpoch;
  }
  Active = Enclave;
}

bool X86SgxMemory::hasActiveProcessor(uint64_t SECS) const {
  auto It = Package->Epochs.find(SECS);
  return It != Package->Epochs.end() &&
         (It->second.Current.use_count() > 1 || !It->second.Previous.expired());
}

void X86SgxMemory::requireTracking(X86SgxPage &P) {
  P.TrackingComplete = false;
  Package->PageEpochs[P.Physical] = Package->Epochs[P.OwnerSECS].Current;
}

std::optional<bool> X86SgxMemory::trackingComplete(const X86SgxPage &P) const {
  auto It = Package->PageEpochs.find(P.Physical);
  return It != Package->PageEpochs.end() ? It->second.expired()
                                         : P.TrackingComplete;
}

bool X86SgxMemory::startTracking(uint64_t SECS) {
  auto &Epochs = Package->Epochs[SECS];
  if (!Epochs.Previous.expired())
    return false;
  // Include blocked/restricted pages imported before the first local ETRACK.
  for (auto &[PA, P] : Package->Pages)
    if (P.Valid && P.OwnerSECS == SECS &&
        (P.Blocked || P.Modified || P.PermissionRestricted) &&
        !P.TrackingComplete.value_or(false) &&
        !Package->PageEpochs.contains(PA))
      requireTracking(P);
  Epochs.Previous = Epochs.Current;
  Epochs.Current = std::make_shared<EntryEpoch>();
  ++Package->Generation;
  return true;
}

} // namespace neverd::translate
