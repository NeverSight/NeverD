//===- FastParameters.h - What a function reads of its arguments -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What a function's body says of the integer argument registers it is
/// entered with: how many low bytes of each it reads, and how it reaches
/// memory through one as wide as an address. The first pass reads this of
/// every function, with each whole register the function passes on to a
/// known destination set apart, so that what the destination does with it
/// can be added once every function is read (ParameterFact). The text is
/// then written from the same reading of the body, with what was settled
/// for the destinations standing for each register passed on.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTPARAMETERS_H
#define NEVERD_LIB_FAST_FASTPARAMETERS_H

#include "FastEvaluate.h"
#include "FastFlow.h"
#include "FastGraph.h"
#include "FastRegisters.h"
#include "FastSummary.h"
#include "FastValue.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

class ParameterReads {
public:
  ParameterReads(const BinaryImage &Image, const RegisterModel &Registers,
                 const ValueGraph &Values);

  /// The function the calls below read, as \p Flow analyzed it. A
  /// destination the flow's facts know is read as they say. With \p Settled
  /// set they know every one there is to know, and a register passed on to
  /// any other is read whole there; without, the first pass is under way
  /// and the functions of the image are still to come: a whole register
  /// passed on to a destination with no facts is read as nothing, and
  /// widths() lists it.
  /// \p Transfers has the body's calls and jumps to named destinations, by
  /// statement: see isNamedTransfer().
  void start(const FunctionGraph &Graph, const FunctionBody &Body,
             const FunctionFlow &Flow, bool Settled,
             llvm::ArrayRef<uint32_t> Transfers) {
    this->Graph = &Graph;
    this->Body = &Body;
    this->Flow = &Flow;
    this->Settled = Settled;
    this->Transfers = Transfers;
  }

  /// Whether \p S is a call or a jump that leaves the function for a
  /// destination its instruction names.
  static bool isNamedTransfer(const Statement &S) {
    return S.A == NoValue && (S.Kind == StatementKind::Call ||
                              S.Kind == StatementKind::TailCall ||
                              S.Kind == StatementKind::RunsInto ||
                              (S.Kind == StatementKind::ComputedJump &&
                               S.Jump == JumpKind::Tail));
  }

  /// Whether \p V is an integer argument register as a block was entered
  /// with it, and then its position.
  bool isArgument(Value V, unsigned &Position) const;

  /// Sets \p Bytes, by cell, to the low bytes the function reads of each
  /// integer argument register it is entered with, 1, 2 or 4, where every
  /// read of the register is of no more than its low bytes, and to zero
  /// for any other cell. \p LeftOut, where given, has a nonzero entry for
  /// each statement the text leaves out, which reads nothing; \p Floats,
  /// where given, one for each cell that carries a floating value, which is
  /// no narrower integer. \p Narrowed, where given, gets each destination,
  /// with whether it is a slot, that one of the registers is passed on to
  /// whole and whose facts say it reads the low bytes there: what was
  /// found depends on those facts. \p Passes and \p OnlyPassed, asked for
  /// while the first pass is under way, get every whole integer argument
  /// register that a call or a jump to a destination with no facts finds in
  /// an integer argument register, whatever the destination turns out to
  /// take, and a bit for each position whose register the function passes
  /// on so and reads nowhere itself.
  void widths(llvm::ArrayRef<uint8_t> LeftOut, llvm::ArrayRef<uint8_t> Floats,
              std::vector<uint8_t> &Bytes,
              llvm::SmallVectorImpl<std::pair<va_t, bool>> *Narrowed = nullptr,
              llvm::SmallVectorImpl<ParameterPass> *Passes = nullptr,
              uint8_t *OnlyPassed = nullptr);

  /// A variable that may be a pointer: an integer argument register as
  /// wide as an address, or the frame slot the function keeps one in.
  struct Candidate {
    uint32_t Cell;
    int64_t Home;
    bool Kept;
    /// ParameterFact's bits for the ways memory is reached through it.
    uint8_t Seen;
  };
  /// Adds to each of \p Candidates what the function's memory accesses say
  /// of it, \p Accesses being each address read or written outside the
  /// frame with the bytes accessed there, and, with settled facts, what
  /// each destination it is passed on to does with it. \p ValueBits,
  /// needed where a candidate is kept in a slot, has \p MemoryBit set for
  /// each value that contains a read of memory. \p Records says whether a
  /// register that memory is reached at may be told to point to a record:
  /// where it may not, one that is no pointer to bytes is looked at no
  /// further.
  void pointers(llvm::MutableArrayRef<Candidate> Candidates,
                llvm::ArrayRef<std::pair<Value, uint8_t>> Accesses,
                llvm::ArrayRef<uint8_t> ValueBits, uint8_t MemoryBit,
                llvm::ArrayRef<uint8_t> LeftOut, bool Records);

  /// Each address the function reads or writes memory at outside its
  /// frame, with the bytes accessed there.
  void accesses(std::vector<std::pair<Value, uint8_t>> &Out) const;

private:
  /// What the facts know of the destination of the transfer \p S, if they
  /// know it.
  const CalleeFacts *destination(const Statement &S) const {
    return S.A == NoValue && Flow->facts()
               ? Flow->facts()->find(S.Target, S.ThroughSlot)
               : nullptr;
  }
  bool isTransfer(const Statement &S) const {
    return S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
           S.Kind == StatementKind::RunsInto ||
           (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail);
  }
  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ValueGraph &Values;
  const FunctionGraph *Graph = nullptr;
  const FunctionBody *Body = nullptr;
  const FunctionFlow *Flow = nullptr;
  bool Settled = false;
  llvm::ArrayRef<uint32_t> Transfers;
  /// By cell: one more than its position among the integer argument
  /// registers, or zero.
  std::vector<uint8_t> PositionOf;
  /// Scratch of widths(): how each value is read, and the cells read
  /// whole.
  std::vector<uint8_t> Shown;
  std::vector<uint8_t> ReadWhole;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTPARAMETERS_H
