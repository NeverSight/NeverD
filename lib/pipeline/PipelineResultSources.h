//===- PipelineResultSources.h - What returns find --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the body of a function shows of its results: the operations whose
/// values its returns find in the integer and the vector result register.  A
/// RETURN names the first whatever the function returns, and never the
/// second, so a value found there is a result or something left over from
/// other work.  Private to the recovery of the records System V x86-64
/// returns in both (PipelineMixedRecords.cpp) and to the proof of what no
/// caller reads of one (PipelineUnsetRecordFields.cpp).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINERESULTSOURCES_H
#define NEVERD_LIB_PIPELINE_PIPELINERESULTSOURCES_H

#include "neverd/Common.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;
struct LowFunc;
struct TargetRegInfo;

/// The bytes of an eightbyte, the most a record holds in one register, and
/// of its lower half, which a lone int or float takes.
constexpr uint16_t kEightbyteBytes = 8, kHalfEightbyteBytes = 4;

inline bool isMedCall(const MedOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}

/// Whether \p Value is a value of the register at \p Register.
inline bool isRegisterValue(const MedVar &Value, uint64_t Register) {
  return Value.Kind == MedVar::Reg && Value.Size && Value.RegOff == Register;
}

/// Whether \p Op, which writes a view of the register at \p Register, leaves
/// the register's low eightbyte as it was: a narrower view of what the
/// register holds, a copy onto itself, or an extension of that eightbyte, the
/// `vzeroupper` before the return of a function that uses AVX.
bool onlyViewsRegister(const MedOp &Op, uint64_t Register);

/// What the returns of a function find in a register: the last operation on
/// each path back from one that writes its low eightbyte or, being a call,
/// may.
struct LastWrites {
  std::vector<const MedOp *> Ops;
  /// Whether some path reaches the function's entry with no such operation.
  bool FromEntry = false;
};
LastWrites lastWrites(const MedFunc &Func, uint64_t Register,
                      const TargetRegInfo &TRI);

/// Whether \p Func computes, for nothing else it does, the integer every
/// return finds in the integer result register.  No compiler keeps a write
/// that nothing reads, so whoever calls the function reads that one.
/// \p Instructions is the function's LowIR, or null.
bool leavesItsOwnInteger(const MedFunc &Func, const LowFunc *Instructions,
                         const TargetRegInfo &TRI);

/// Whether \p Func computes the upper half of the eightbyte some return finds
/// in \p Register: a second int or float, or the rest of a wider member, for
/// a caller the module may not show.  A 32-bit operation and a load of a
/// float leave zero there, a scalar operation on the float below it whatever
/// the register held, and a slot of the frame the padding nobody wrote.
bool computesUpperHalf(const MedFunc &Func, uint64_t Register,
                       const TargetRegInfo &TRI);

/// What a function's returns find in the vector result register.
enum class FloatLeft : uint8_t {
  /// Only what routines that return no float left there: `memcpy(d, s, n);`
  /// last thing.
  Nothing,
  /// A value that may be a result or not: one the function has another use
  /// for, the one the register came in with, or what a routine nothing
  /// describes left.
  Something,
  /// A value the function computes for nothing else it does, on some path at
  /// least, or the result of a call it returns as it is.
  Result,
};

/// Reads from the bodies of a module what each function leaves in the vector
/// result register, through the calls each ends with.
class FloatSources {
public:
  using Module = std::unordered_map<va_t, MedFunc *>;
  using LowModule = std::unordered_map<va_t, const LowFunc *>;

  /// \p Functions are the bodies of the module, by entry, and
  /// \p Instructions their LowIR.
  FloatSources(const BinaryImage &Img, const Module &Functions,
               const LowModule &Instructions, const TargetRegInfo &TRI)
      : Img(Img), Functions(Functions), Instructions(Instructions), TRI(TRI) {}

  /// What the function at \p Entry leaves.
  FloatLeft leftBy(va_t Entry);
  /// What \p Call leaves: its callee's result, or a leftover.
  FloatLeft leftBy(const MedOp &Call);
  /// The LowIR of the function at \p Entry, or null.
  const LowFunc *instructionsOf(va_t Entry) const {
    const auto Low = Instructions.find(Entry);
    return Low == Instructions.end() ? nullptr : Low->second;
  }

private:
  /// What the last writes of one body leave.
  struct Body {
    /// Apart from the calls of the module's own functions.
    FloatLeft Own = FloatLeft::Nothing;
    /// The functions called last, and whether the integer result register
    /// holds what the same call left there: `return g(x);`.
    llvm::SmallVector<std::pair<va_t, bool>, 2> Calls;
  };
  const Body &bodyOf(va_t Entry);
  /// What a call of a routine outside the module leaves.
  FloatLeft leftOutside(const MedOp &Call) const;

  const BinaryImage &Img;
  const Module &Functions;
  const LowModule &Instructions;
  const TargetRegInfo &TRI;
  std::unordered_map<va_t, Body> Bodies;
  std::unordered_map<va_t, FloatLeft> Known;
};

} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_PIPELINERESULTSOURCES_H
