//===- MedLLVMControlValue.h - Scalar control expressions --------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_CONTROL_VALUE_H
#define NEVERD_BACKEND_LLVM_CONTROL_VALUE_H

#include "neverd/ir/med/MedIR.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd::control_value {

inline unsigned width(const MedVar &V) {
  if (!V.Size)
    return 64;
  return V.Size <= 8 ? V.Size * 8 : 0;
}

inline uint64_t atWidth(uint64_t X, unsigned Bits) {
  return Bits >= 64 ? X : X & ((uint64_t(1) << Bits) - 1);
}

inline int64_t signedAtWidth(uint64_t X, unsigned Bits) {
  X = atWidth(X, Bits);
  if (Bits < 64 && (X & (uint64_t(1) << (Bits - 1))))
    X |= ~atWidth(~uint64_t(0), Bits);
  return static_cast<int64_t>(X);
}

/// One transfer function for the recursive constant tracer and the finite
/// control solver. Read returns a scalar at its input width; it is lazy so
/// an unknown unselected arm need not spoil a known SELECT.
template <class ReadInput, class SameIdentity>
std::optional<uint64_t> evaluate(const MedOp &Op, ReadInput Read,
                                 SameIdentity SameObject) {
  std::optional<uint64_t> Result;
  auto one = [&]() -> std::optional<uint64_t> {
    return Op.NumInputs >= 1 ? Read(0) : std::nullopt;
  };
  auto two = [&]() -> std::optional<std::pair<uint64_t, uint64_t>> {
    if (Op.NumInputs < 2)
      return std::nullopt;
    auto A = Read(0);
    auto B = Read(1);
    if (!A || !B)
      return std::nullopt;
    unsigned W = std::max(width(Op.Inputs[0]), width(Op.Inputs[1]));
    if (W == 0)
      return std::nullopt;
    return std::pair<uint64_t, uint64_t>{atWidth(*A, W), atWidth(*B, W)};
  };
  unsigned OutWidth = width(Op.Output);

  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    if (auto A = one())
      Result = atWidth(*A, OutWidth);
    break;
  case NdOp::INT_SEXT:
    if (Op.NumInputs >= 1)
      if (auto A = one()) {
        unsigned InWidth = width(Op.Inputs[0]);
        if (InWidth != 0)
          Result = atWidth(static_cast<uint64_t>(signedAtWidth(*A, InWidth)),
                           OutWidth);
      }
    break;
  case NdOp::SUBBYTES:
    // A constant byte index still needs the scalar/relocation proof.
    if (Op.NumInputs >= 2 && Op.Inputs[1].isConst() && Read(1))
      if (auto A = one()) {
        uint64_t Shift = Op.Inputs[1].ConstVal * 8;
        unsigned InWidth = width(Op.Inputs[0]);
        Result = Shift >= InWidth ? 0 : atWidth(*A >> Shift, OutWidth);
      }
    break;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_MULT:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
    if (auto AB = two()) {
      uint64_t R = 0;
      switch (Op.Opcode) {
      case NdOp::INT_ADD:
        R = AB->first + AB->second;
        break;
      case NdOp::INT_SUB:
        R = AB->first - AB->second;
        break;
      case NdOp::INT_AND:
      case NdOp::BOOL_AND:
        R = AB->first & AB->second;
        break;
      case NdOp::INT_OR:
      case NdOp::BOOL_OR:
        R = AB->first | AB->second;
        break;
      case NdOp::INT_XOR:
      case NdOp::BOOL_XOR:
        R = AB->first ^ AB->second;
        break;
      case NdOp::INT_MULT:
        R = AB->first * AB->second;
        break;
      default:
        break;
      }
      Result = atWidth(R, OutWidth);
    }
    break;
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
    if (auto AB = two()) {
      // emitOp coerces both operands to their widest integer type before
      // shifting.  Use that same width for the overshift guard and ASHR
      // sign bit; the left operand's original width is insufficient when a
      // narrow value is shifted by a pointer-width count.
      unsigned OpWidth = std::max(width(Op.Inputs[0]), width(Op.Inputs[1]));
      if (OpWidth != 0) {
        uint64_t Shift = AB->second;
        if (Op.Opcode == NdOp::INT_LEFT)
          Result = Shift >= OpWidth ? 0 : atWidth(AB->first << Shift, OutWidth);
        else if (Op.Opcode == NdOp::INT_RIGHT)
          Result = Shift >= OpWidth ? 0 : atWidth(AB->first >> Shift, OutWidth);
        else {
          unsigned Clamped =
              static_cast<unsigned>(std::min<uint64_t>(Shift, OpWidth - 1));
          Result = atWidth(static_cast<uint64_t>(
                               signedAtWidth(AB->first, OpWidth) >> Clamped),
                           OutWidth);
        }
      }
    }
    break;
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
    if (Op.NumInputs >= 2 && SameObject()) {
      Result = Op.Opcode == NdOp::INT_EQUAL ||
               Op.Opcode == NdOp::INT_LESSEQUAL ||
               Op.Opcode == NdOp::INT_SLESSEQUAL;
      break;
    }
    if (auto AB = two()) {
      unsigned W = std::max(width(Op.Inputs[0]), width(Op.Inputs[1]));
      bool R = false;
      switch (Op.Opcode) {
      case NdOp::INT_EQUAL:
        R = AB->first == AB->second;
        break;
      case NdOp::INT_NOTEQUAL:
        R = AB->first != AB->second;
        break;
      case NdOp::INT_LESS:
        R = AB->first < AB->second;
        break;
      case NdOp::INT_SLESS:
        R = signedAtWidth(AB->first, W) < signedAtWidth(AB->second, W);
        break;
      case NdOp::INT_LESSEQUAL:
        R = AB->first <= AB->second;
        break;
      case NdOp::INT_SLESSEQUAL:
        R = signedAtWidth(AB->first, W) <= signedAtWidth(AB->second, W);
        break;
      default:
        break;
      }
      Result = R ? 1 : 0;
    }
    break;
  case NdOp::INT_NEGATE:
  case NdOp::INT_NOT:
    if (auto A = one()) {
      unsigned InWidth = width(Op.Inputs[0]);
      if (InWidth != 0)
        Result = atWidth(~*A, InWidth);
    }
    break;
  case NdOp::INT_NEG2:
    if (auto A = one()) {
      unsigned InWidth = width(Op.Inputs[0]);
      if (InWidth != 0)
        Result = atWidth(uint64_t(0) - *A, InWidth);
    }
    break;
  case NdOp::BOOL_NOT:
    if (auto A = one())
      Result = *A == 0 ? 1 : 0;
    break;
  case NdOp::SELECT:
    if (Op.NumInputs >= 3)
      if (auto Cond = Read(0))
        Result = Read(*Cond != 0 ? 1 : 2);
    break;
  default:
    break;
  }

  // setVar stores every operation result at the declared output width after
  // emitOp has evaluated it at the operands' coerced width.  SELECT needs
  // this in particular: choosing a wide non-zero arm can still produce zero
  // after truncation to a narrow condition variable.
  if (Result)
    Result = atWidth(*Result, OutWidth);

  return Result;
}

} // namespace neverd::control_value

#endif // NEVERD_BACKEND_LLVM_CONTROL_VALUE_H
