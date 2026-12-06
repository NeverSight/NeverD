//===- RegistrationProcessFrames.h - PE32 callback stack coordinates -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check stack coordinates across ordinary entries, filter and unwind funclets.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONPROCESSFRAMES_H
#define NEVERD_IR_LOW_X86_REGISTRATIONPROCESSFRAMES_H
#include "RegistrationProcessGraph.h"

namespace neverd::registration_state {
struct ProcessStackPoint {
  int32_t SP;
  bool Callback;
  bool Installed = false;
  bool Saved = false;
  bool ActiveScope = false;
  auto operator<=>(const ProcessStackPoint &) const = default;
};
struct ProcessFrameLayout {
  int32_t PrivateEnd = 0;
  int32_t LocalBottom = 0;
  std::optional<int32_t> SavedSP;
  bool RestoresSP = false;
  std::optional<int32_t> CallbackBottom;
  bool Framed = false;
};
struct PE32ProcessFrames {
  std::map<va_t, ProcessFrameLayout> Layouts;
  std::map<va_t, std::set<ProcessStackPoint>> Points;
  bool privateObject(va_t Owner, int64_t Offset, unsigned Width) const;
};

/// A local object must be disjoint from the saved frame, return PC, handler
/// records and saved ESP. Each physical return must use its own entry stack.
std::optional<PE32ProcessFrames>
checkPE32ProcessFrames(const BinaryImage &Image, const PE32ProcessGraph &Graph,
                       size_t &Work);
} // namespace neverd::registration_state
#endif
