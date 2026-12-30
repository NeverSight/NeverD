//===- RegistrationDisplay.h - Shared x86 SEH source layout ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Source projections share the recovered registration frame coordinates.
/// These display facts do not qualify a native runtime frame.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_REGISTRATIONDISPLAY_H
#define NEVERD_IR_REGISTRATIONDISPLAY_H

#include "neverd/ir/RegistrationState.h"
#include "neverd/loader/LanguageEHRegistration.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::registration_display {

/// Number of PE32 words in the EH3 prologue's EBX, ESI, EDI push group.
inline constexpr unsigned EH3SaveWords = 3;

/// The runtime's exception-pointer cell is one PE32 word below the record.
/// Retain the display model's conventional EBP coordinate when the prologue
/// does not publish an explicit bias; native projection requires its own proof.
inline int64_t exceptionPointersSlot(const RegistrationDisplayFacts &Facts,
                                     const RegistrationChainInfo &Chain) {
  return int64_t(Facts.FrameFromEntry.value_or(-4)) +
         Chain.RegistrationOffset.value_or(Facts.RecordFromFrame) - 4;
}

/// The runtime enters a filter and a handler with EBP this far above the
/// registration record.
inline constexpr int32_t RuntimeFrameAboveRecord = 16;

/// EBP as the runtime sets it for a filter or a handler, from the entry stack
/// pointer: the frame pointer itself where the record is where MSVC keeps it.
inline int64_t runtimeFramePointer(const RegistrationDisplayFacts &Facts,
                                   const RegistrationChainInfo &Chain) {
  return int64_t(Facts.FrameFromEntry.value_or(-4)) +
         Chain.RegistrationOffset.value_or(Facts.RecordFromFrame) +
         RuntimeFrameAboveRecord;
}

/// What the runtime keeps below the registration record: the saved stack
/// pointer and the exception pointers.
inline constexpr int32_t RuntimeWordsBelowRecord = 8;

/// Whether a store through an address that is no frame word's, or a callee,
/// can reach the frame word \p Word, a distance from the frame pointer: one at
/// or above a frame address the function takes.  No object of the function
/// extends over what the runtime keeps about the frame, so the address of a
/// local below that reaches nothing above it, as a parameter.  The record's own
/// address goes to the runtime's chain, through which only the record's own
/// words are reached.
inline bool isFrameWordReachable(const RegistrationDisplayFacts &Facts,
                                 int64_t Word) {
  const int64_t Kept = int64_t(Facts.RecordFromFrame) - RuntimeWordsBelowRecord;
  return llvm::any_of(Facts.FrameAddressesTaken, [&](int32_t Taken) {
    if (Taken == Facts.RecordFromFrame)
      return Word >= Taken && Word < Taken + RuntimeFrameAboveRecord;
    return Taken <= Word && (Taken >= Kept || Word < Kept);
  });
}

} // namespace neverd::registration_display

#endif // NEVERD_IR_REGISTRATIONDISPLAY_H
