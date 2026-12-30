//===- SEHArmCookie.cpp - Windows ARM stack checks -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The helper allocates a slot belonging to its caller and checks it before
/// the epilogue. Both Windows ARM ABIs save SP minus the process cookie. The
/// caller's result register crosses a successful check unchanged.
///
//===----------------------------------------------------------------------===//

#include "SEHArmCookieDetail.h"

#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <utility>
#include <vector>

namespace neverd::seh_local_unwind {

namespace {

constexpr uint64_t kAddressBytes = sizeof(uint64_t);
constexpr uint64_t kConditionOffset = 2 * kAddressBytes;

} // namespace

bool reserveCookieTemps(const LowOp &Op, uint64_t &Fresh) {
  auto Note = [&](NdVar V) {
    if (!V.isTemp())
      return true;
    if (V.Offset > std::numeric_limits<uint64_t>::max() - V.Size -
                       kConditionOffset - kAddressBytes)
      return false;
    Fresh = std::max(Fresh, V.Offset + V.Size);
    return true;
  };
  if (!Note(Op.Output))
    return false;
  for (unsigned J = 0; J < Op.NumInputs; ++J)
    if (!Note(Op.Inputs[J]))
      return false;
  return true;
}

/// Relaxed accesses keep the store and independent reload even across an
/// otherwise transparent body. The check also reloads the current global.
void expandCookiePair(LowFunc &F, const CookiePair &Pair, Arch A) {
  const auto [Open, End, FailAt, FailEnd, OnMismatch, Cookie, Fresh] = Pair;
  const bool Thumb = A == Arch::ARM;
  const uint16_t Word = Thumb ? 4 : 8;
  const auto SP = NdVar::reg(Thumb ? armreg::SP : a64reg::SP, Word);
  const auto Result = NdVar::reg(Thumb ? armreg::R0 : a64reg::X0, Word);
  const auto Expected = NdVar::reg(Thumb ? armreg::R12 : a64reg::X17, Word);
  const auto Actual = NdVar::reg(Thumb ? armreg::R3 : a64reg::X16, Word);
  const auto Bytes = NdVar::scalar(Thumb ? 4 : 16, Word);
  const auto Global = NdVar::dataAddress(Cookie, Word);
  LowBlock Failure, Resume;
  for (auto &B : F.Blocks) {
    for (auto &I : B.InstructionBoundaries) {
      if (I.Address != End && (!Open || I.Address != Open))
        continue;
      const auto At = I.FirstOp;
      std::vector<LowOp> Ops;
      auto Emit = [&](NdOp Opcode, NdVar Out,
                      std::initializer_list<NdVar> In) -> LowOp & {
        auto &O = Ops.emplace_back();
        O.Opcode = Opcode;
        O.Addr = I.Address;
        O.Output = Out;
        O.Seq = int(Ops.size() - 1);
        for (auto V : In)
          O.addInput(V);
        return O;
      };
      // Keep the link and (for Thumb) the PC assignments preceding CALL.
      Ops.insert(Ops.end(), B.Ops.begin() + At,
                 B.Ops.begin() + At + I.OpCount - 1);
      auto Slot = [&]() {
        if (Thumb)
          return SP;
        auto Addr =
            NdVar::tmp(Fresh + (I.Address == Open ? 0 : kAddressBytes), Word);
        Emit(NdOp::INT_ADD, Addr, {SP, NdVar::scalar(8, Word)});
        return Addr;
      };
      if (I.Address == Open) {
        Emit(NdOp::INT_SUB, SP, {SP, Bytes});
        Emit(NdOp::LOAD, Expected, {Global});
        Emit(NdOp::INT_SUB, Expected, {SP, Expected});
        Emit(NdOp::STORE, {}, {Slot(), Expected}).MemoryOrdering =
            NdMemoryOrdering::Relaxed;
        I.Control = LowInstructionControl::None;
        I.ControlFlags = LowInstructionControlFlag::None;
        I.Immediate.reset();
        auto Where =
            B.Ops.erase(B.Ops.begin() + At, B.Ops.begin() + At + I.OpCount);
        B.Ops.insert(Where, Ops.begin(), Ops.end());
        for (auto &Q : B.InstructionBoundaries)
          if (Q.FirstOp > At)
            Q.FirstOp += Ops.size() - I.OpCount;
        I.OpCount = Ops.size();
        continue;
      }

      // The taken edge retains the runtime's second comparison. A call
      // directly to the verifier has only the branch to the report routine.
      Failure.StartAddr = FailAt;
      Failure.EndAddr = FailEnd;
      Failure.Id = int(F.Blocks.size());
      Failure.Preds = {B.Id};
      Resume.StartAddr = End + I.Size;
      Resume.EndAddr = B.EndAddr;
      Resume.Id = Failure.Id + 1;
      Resume.Preds = {B.Id};
      B.EndAddr = Resume.StartAddr;
      B.Succs = {Failure.Id, Resume.Id};
      const auto Cond = NdVar::tmp(Fresh + kConditionOffset, 1);
      if (Open)
        Emit(NdOp::LOAD, Actual, {Slot()}).MemoryOrdering =
            NdMemoryOrdering::Relaxed;
      Emit(NdOp::LOAD, Expected, {Global});
      if (Open)
        Emit(NdOp::INT_SUB, Actual, {SP, Actual});
      Emit(NdOp::INT_NOTEQUAL, Cond, {Expected, Open ? Actual : Result});
      Emit(NdOp::COND_BR, {}, {NdVar::codeAddress(FailAt, Word), Cond});
      auto Comparison = std::move(Ops);
      Ops.clear();
      if (Open) {
        Resume.Preds.push_back(Failure.Id);
        Failure.Succs = {Resume.Id};
        Emit(NdOp::COPY, Result, {Actual});
      }
      Emit(NdOp::CALL, Result, {NdVar::codeAddress(OnMismatch, Word)});
      if (Open)
        Emit(NdOp::BRANCH, {}, {NdVar::codeAddress(Resume.StartAddr, Word)});
      else
        Emit(NdOp::RETURN, {}, {Result});
      Failure.Ops = std::move(Ops);
      for (auto &O : Failure.Ops)
        O.Addr = FailAt;
      Ops.clear();
      if (Open)
        Emit(NdOp::INT_ADD, SP, {SP, Bytes}).Addr = Resume.StartAddr;
      Resume.Ops = std::move(Ops);
      Resume.Ops.insert(Resume.Ops.end(), B.Ops.begin() + At + I.OpCount,
                        B.Ops.end());
      B.Ops.resize(At);
      B.Ops.insert(B.Ops.end(), Comparison.begin(), Comparison.end());
      // Physical instruction ownership stays on the unmodified input.
      B.InstructionBoundaries.clear();
      break;
    }
  }
  F.Blocks.push_back(std::move(Failure));
  F.Blocks.push_back(std::move(Resume));
}

} // namespace neverd::seh_local_unwind
