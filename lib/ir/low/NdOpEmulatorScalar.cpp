//===- NdOpEmulatorScalar.cpp - Scalar execution and writeback ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Scalar register operations share the writeback path in this unit. Wide
/// arithmetic and partially known reshapes call their respective executors.
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/NdOpEmulator.h"

#include "llvm/Support/Compiler.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

uint64_t mergedScalarValue(const NdVar &Output, uint64_t Value, uint64_t Old) {
  if (Output.Size >= sizeof(Value))
    return Value;
  const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(Output.Size * 8);
  return (Value & Mask) | (Output.isReg() ? Old & ~Mask : 0);
}

using ScalarRegisterMap = std::map<uint64_t, uint64_t>;

LLVM_ATTRIBUTE_NOINLINE void
insertScalarRegister(ScalarRegisterMap &Registers,
                     ScalarRegisterMap::iterator Position, uint64_t Offset,
                     uint64_t Value) {
  Registers.emplace_hint(Position, Offset, Value);
}

LLVM_ATTRIBUTE_ALWAYS_INLINE void
storeScalarRegister(ScalarRegisterMap &Registers, const NdVar &Output,
                    uint64_t Value) {
  if (!Output.isReg() && !Output.isTemp())
    return;
  // Repeated scalar writes use the existing register slot. A first write can
  // insert at the position established by the same tree search.
  auto Position = Registers.lower_bound(Output.Offset);
  if (Position == Registers.end() || Position->first != Output.Offset) {
    insertScalarRegister(Registers, Position, Output.Offset,
                         mergedScalarValue(Output, Value, 0));
    return;
  }
  Position->second = mergedScalarValue(Output, Value, Position->second);
}

} // namespace

void NdOpEmulator::writeOutput(const NdVar &Output, uint64_t Value,
                               uint64_t Unknown) {
  if (!Output.isReg() && !Output.isTemp())
    return;
  if (Unknown || !UnknownBits.empty() || Output.Size > sizeof(Value) ||
      !WideRegisters.empty())
    return writeOutputWithState(Output, Value, Unknown);
  storeScalarRegister(Registers, Output, Value);
}

void NdOpEmulator::writeScalarOutput(const NdVar &Output, uint64_t Value) {
  storeScalarRegister(Registers, Output, Value);
}

LLVM_ATTRIBUTE_NOINLINE void
NdOpEmulator::writeOutputWithState(const NdVar &Output, uint64_t Value,
                                   uint64_t Unknown) {
  if (!UnknownBits.empty() || Unknown)
    setOutputUnknownBits(Output, Unknown);
  uint64_t &Stored = Registers[Output.Offset];
  const uint64_t Result = mergedScalarValue(Output, Value, Stored);
  Stored = Result;
  if (Output.Size > sizeof(Value)) {
    std::vector<uint8_t> Bytes(Output.Size, 0);
    std::memcpy(Bytes.data(), &Value, sizeof(Value));
    WideRegisters[Output.Offset] = std::move(Bytes);
  } else if (!WideRegisters.empty()) {
    auto Existing = WideRegisters.find(Output.Offset);
    if (Existing == WideRegisters.end())
      return;
    if (Output.isReg() && Existing->second.size() > Output.Size) {
      std::memcpy(Existing->second.data(), &Result, Output.Size);
      uint64_t Low = 0;
      std::memcpy(&Low, Existing->second.data(),
                  std::min(Existing->second.size(), sizeof(Low)));
      Stored = Low;
    } else {
      WideRegisters.erase(Existing);
    }
  }
}

bool NdOpEmulator::executeCopy(const LowOp &Op) {
  // A scalar lookup proves availability and returns the truncated value.
  if (Op.NumInputs == 1 && Op.Inputs[0].Size <= sizeof(uint64_t) &&
      Op.Output.Size <= sizeof(uint64_t) && WideRegisters.empty() &&
      UnknownBits.empty()) {
    if (auto Value = findScalarOperand(Op.Inputs[0])) {
      storeScalarRegister(Registers, Op.Output, *Value);
      return true;
    }
  }
  return executeReshape(Op);
}

bool NdOpEmulator::executeSubBytes(const LowOp &Op) {
  if (Op.NumInputs != 2)
    return false;
  const NdVar &Source = Op.Inputs[0];
  const NdVar &Offset = Op.Inputs[1];
  if (Offset.isConst() && Offset.Offset == 0 &&
      Source.Size <= sizeof(uint64_t) && Op.Output.Size <= Source.Size &&
      WideRegisters.empty() && UnknownBits.empty()) {
    auto Value = findScalarOperand(Source);
    if (!Value)
      return false;
    storeScalarRegister(Registers, Op.Output, *Value);
    return true;
  }
  if (!knownOperandBytes(Offset, 0, Offset.Size))
    return false;
  const uint64_t Start = readOperand(Offset);
  if (!knownOperandBytes(Source, Start, Op.Output.Size))
    return false;
  if (Source.Size <= sizeof(uint64_t)) {
    if (Start >= sizeof(uint64_t))
      return false;
    writeOutput(Op.Output, readOperand(Source) >> (Start * 8));
    return true;
  }
  const auto Bytes = readOperandBytes(Source);
  writeOutputBytes(Op.Output,
                   llvm::ArrayRef(Bytes).slice(Start, Op.Output.Size));
  return true;
}

bool NdOpEmulator::executeArith(const LowOp &Op) {
  if (Op.NumInputs < 2)
    return false;
  const bool IsWide = Op.Output.Size > sizeof(uint64_t) ||
                      Op.Inputs[0].Size > sizeof(uint64_t) ||
                      Op.Inputs[1].Size > sizeof(uint64_t);
  if (IsWide)
    return executeWideArith(Op);

  const auto &LHS = Op.Inputs[0], &RHS = Op.Inputs[1];
  // A scalar lookup proves presence and returns the value in one traversal.
  // An exact byte view or a partially known register also needs a width and
  // defined-bits check before strict arithmetic may consume it.
  const bool ScalarState = WideRegisters.empty() && UnknownBits.empty();
  if (StrictMode && !ScalarState &&
      (!knownOperandBytes(LHS, 0, LHS.Size) ||
       !knownOperandBytes(RHS, 0, RHS.Size)))
    return false;
  uint64_t A, B;
  const bool HasLeft = readScalarOperand(LHS, A);
  const bool HasRight = readScalarOperand(RHS, B);
  if (StrictMode && (!HasLeft || !HasRight))
    return false;
  uint64_t Result = 0;

  switch (Op.Opcode) {
  case NdOp::INT_ADD:
    Result = A + B;
    break;
  case NdOp::INT_SUB:
    Result = A - B;
    break;
  case NdOp::INT_MULT:
    Result = A * B;
    break;
  case NdOp::INT_AND:
    Result = A & B;
    break;
  case NdOp::INT_OR:
    Result = A | B;
    break;
  case NdOp::INT_XOR:
    Result = A ^ B;
    break;
  case NdOp::INT_LEFT: {
    // writeOutput truncates to the destination. A wider destination must
    // still observe the shift at the input width.
    Result = B < sizeof(A) * 8 ? A << B : 0;
    const unsigned Size = Op.Inputs[0].Size;
    if (Size && Size < Op.Output.Size)
      Result &= llvm::maskTrailingOnes<uint64_t>(Size * 8);
    break;
  }
  case NdOp::INT_RIGHT:
    // The scalar read already truncated A to the input width.
    Result = B < sizeof(A) * 8 ? A >> B : 0;
    break;
  case NdOp::INT_ASHR: {
    const unsigned Width = LHS.Size ? LHS.Size * kBitsPerByte
                                    : std::numeric_limits<uint64_t>::digits;
    const unsigned Amount =
        static_cast<unsigned>(std::min<uint64_t>(B, Width - 1));
    // A wider output receives the zero-extended input-width bit pattern.
    Result = static_cast<uint64_t>(llvm::SignExtend64(A, Width) >> Amount) &
             llvm::maskTrailingOnes<uint64_t>(Width);
    break;
  }
  case NdOp::INT_DIV:
    if (Op.Output.Size == 0 || Op.Output.Size > sizeof(uint64_t) ||
        Op.Inputs[0].Size != Op.Output.Size ||
        Op.Inputs[1].Size != Op.Output.Size || B == 0)
      return false;
    Result = A / B;
    break;
  case NdOp::INT_SDIV: {
    if (Op.Output.Size == 0 || Op.Output.Size > sizeof(uint64_t) ||
        Op.Inputs[0].Size != Op.Output.Size ||
        Op.Inputs[1].Size != Op.Output.Size)
      return false;
    const unsigned Bits = Op.Output.Size * 8;
    const uint64_t Mask = Bits == 64 ? UINT64_MAX : (UINT64_C(1) << Bits) - 1;
    const uint64_t Sign = UINT64_C(1) << (Bits - 1);
    const auto Signed = [Mask, Sign](uint64_t Value) {
      Value &= Mask;
      if (Value & Sign)
        Value |= ~Mask;
      return std::bit_cast<int64_t>(Value);
    };
    const int64_t SignedA = Signed(A);
    const int64_t SignedB = Signed(B);
    if (SignedB == 0 || ((A & Mask) == Sign && (B & Mask) == Mask))
      return false;
    Result = static_cast<uint64_t>(SignedA / SignedB);
    break;
  }
  case NdOp::INT_REM:
    if (Op.Output.Size == 0 || Op.Output.Size > sizeof(uint64_t) ||
        Op.Inputs[0].Size != Op.Output.Size ||
        Op.Inputs[1].Size != Op.Output.Size || B == 0)
      return false;
    Result = A % B;
    break;
  case NdOp::INT_SREM: {
    if (Op.Output.Size == 0 || Op.Output.Size > sizeof(uint64_t) ||
        Op.Inputs[0].Size != Op.Output.Size ||
        Op.Inputs[1].Size != Op.Output.Size)
      return false;
    const unsigned Bits = Op.Output.Size * 8;
    const uint64_t Mask = Bits == 64 ? UINT64_MAX : (UINT64_C(1) << Bits) - 1;
    const uint64_t Sign = UINT64_C(1) << (Bits - 1);
    const auto Signed = [Mask, Sign](uint64_t Value) {
      Value &= Mask;
      if (Value & Sign)
        Value |= ~Mask;
      return std::bit_cast<int64_t>(Value);
    };
    const int64_t SignedA = Signed(A);
    const int64_t SignedB = Signed(B);
    if (SignedB == 0 || ((A & Mask) == Sign && (B & Mask) == Mask))
      return false;
    Result = static_cast<uint64_t>(SignedA % SignedB);
    break;
  }
  default:
    return false;
  }

  if (ScalarState)
    storeScalarRegister(Registers, Op.Output, Result);
  else
    writeOutput(Op.Output, Result);
  return true;
}
