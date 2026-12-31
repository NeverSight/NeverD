//===- X64LandingPadReads.h - Preserved values on faults --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Register views for which the end of a protected block need not describe
/// the state at an x86-64 Itanium landing pad.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X64LANDINGPADREADS_H
#define NEVERD_IR_MED_X86_X64LANDINGPADREADS_H

#include "neverd/Common.h"

#include <map>
#include <optional>

namespace neverd {

struct MedFunc;
struct TargetRegInfo;

class X64LandingPadReads {
public:
  struct Read {
    /// A write before the first possible fault supplies the value locally.
    bool DefinedBefore = false;
    /// Multiple states on the same predecessor edge cannot name one value.
    bool Ambiguous = false;
    /// Filled during renaming, before the first instruction that may fault.
    std::optional<int> Version;
  };

  struct Source {
    va_t First;
    std::map<int, Read> Reads;
    std::map<int, bool> FaultOnly;
  };

  void collect(const MedFunc &Func, const TargetRegInfo &TRI,
               BinaryFormat Format);
  /// Give a pad with just one source a copy of its incoming value.
  void lowerSingleInputs(MedFunc &Func) const;
  bool empty() const { return Sources.empty(); }
  Source *source(int Block);
  const Read *read(int From, int To, int Id) const;

private:
  std::map<int, Source> Sources;
};

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X64LANDINGPADREADS_H
