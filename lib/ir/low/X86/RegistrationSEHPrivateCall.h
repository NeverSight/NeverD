//===- RegistrationSEHPrivateCall.h - SEH private call effects -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONSEHPRIVATECALL_H
#define NEVERD_IR_LOW_X86_REGISTRATIONSEHPRIVATECALL_H

#include "neverd/Common.h"
#include "neverd/ir/RegistrationCall.h"

#include <cstddef>
#include <map>
#include <optional>
#include <set>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct LowOp;

namespace registration_state {
struct FrameState;

/// On an ordinary return that preserves its caller's storage, this checked
/// formatter forwards its result through private frames. Options names the
/// live eight-byte object, not its contents.
struct StdioForwarding {
  va_t Call;
  uint32_t FormatterSlot;
  uint32_t Options;
  RegistrationStandardStream Stream;
  bool operator==(const StdioForwarding &) const = default;
};
struct StdioInvocation {
  StdioForwarding Forwarding;
  uint32_t Format;
  int32_t VariadicArguments;
  bool operator==(const StdioInvocation &) const = default;
};

/// Cheap admission to source replay. This does not authenticate a callee.
bool isStdioForwardingCandidate(const BinaryImage &Image,
                                const RegistrationCalleeStackContract &Stack);

/// One immutable source-analysis invocation. A bounded callee graph may
/// preserve the caller's private frame without granting a return value or a
/// native call ABI. Native publication still replays the whole caller closure,
/// including image effects and caller-PC readback.
class SEHPrivateCallProof {
public:
  SEHPrivateCallProof(const BinaryImage &Image, const LowFunc &Function)
      : Image(Image), Function(Function) {}

  bool preservesFrame(const LowOp &Op, size_t &Work);
  /// Check explicit returning ESP with all nested calls opaque. This answer
  /// neither preserves the caller frame nor authenticates an import binding.
  std::optional<uint32_t> opaqueStackPop(const LowOp &Op, size_t &Work);

  std::optional<StdioInvocation>
  stdioInvocation(const LowOp &Op, const FrameState &Parent,
                  const std::set<int32_t> *Initialized, size_t &Work);

private:
  std::optional<StdioForwarding> stdioWrapper(va_t Target, size_t &Work);
  bool proveCallee(va_t Target, size_t &Work);

  const BinaryImage &Image;
  const LowFunc &Function;
  std::map<va_t, bool> Callees;
  std::map<const LowOp *, bool> Occurrences;
  std::map<va_t, std::optional<uint32_t>> StackTargets;
  std::map<const LowOp *, std::optional<uint32_t>> StackOccurrences;
  std::map<va_t, std::optional<StdioForwarding>> StdioTargets;
  std::map<const LowOp *, std::optional<StdioForwarding>> StdioOccurrences;
};

} // namespace registration_state
} // namespace neverd

#endif
