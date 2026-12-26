//===- FastPrototype.cpp - What is stated of functions --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastPrototype.h"

#include "FastKeys.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

void StatedFunctions::add(va_t Entry, StatedFunction Function) {
  if (!isAddressKey(Entry))
    return;
  for (StatedArgument &Argument : Function.Arguments)
    Argument.Name = Argument.Name.copy(Names);
  const auto [Known, New] =
      Index.try_emplace(Entry, static_cast<uint32_t>(Functions.size()));
  if (New)
    Functions.push_back(std::move(Function));
  else
    Functions[Known->second] = std::move(Function);
}

const StatedFunction *StatedFunctions::find(va_t Entry) const {
  if (!isAddressKey(Entry))
    return nullptr;
  const auto Known = Index.find(Entry);
  return Known == Index.end() ? nullptr : &Functions[Known->second];
}

std::optional<ArgumentShape>
fast::statedArguments(const RegisterModel &Registers,
                      const StatedFunction &Function) {
  // Where a callee may take its arguments off the stack, how many words they
  // are is what its returns take: the route reads that from the code.
  if (Registers.ArgumentsOnStack)
    return std::nullopt;
  ArgumentShape Shape;
  uint32_t Integers = 0, Floats = 0, Words = 0;
  unsigned Registered = 0;
  const unsigned Word = Registers.stackWord();
  for (const StatedArgument &Argument : Function.Arguments) {
    if (Argument.In == StatedArgument::Place::Stack) {
      // One word of the caller's, all of the argument that lies on the stack
      // or a word of it.
      if (!Registers.ListsStackArguments ||
          Argument.At < Registers.StackArgumentsAtEntry)
        return std::nullopt;
      const uint32_t From = Argument.At - Registers.StackArgumentsAtEntry;
      const uint32_t K = From / Word;
      if (From % Word != 0 || Argument.Bytes > Word || K >= 32 ||
          K >= fast::limits::kMaxStackArguments || ((Words >> K) & 1))
        return std::nullopt;
      Words |= uint32_t(1) << K;
      setStackArgumentBytes(Shape, K, Argument.Bytes, Word);
      continue;
    }
    uint32_t Cell;
    unsigned Within;
    if (!Registers.locate(Argument.At, Cell, Within) || Within != 0 ||
        Argument.Bytes > Registers.cellBytes(Cell))
      return std::nullopt;
    if (Argument.In == StatedArgument::Place::IntegerRegister) {
      if (Cell == Registers.ResultAddress &&
          !llvm::is_contained(Registers.IntegerArguments, Cell)) {
        Shape.ResultAddress = true;
        continue;
      }
      const auto *At = llvm::find(Registers.IntegerArguments, Cell);
      const size_t P = At - Registers.IntegerArguments.begin();
      if (At == Registers.IntegerArguments.end() || P >= 8 ||
          ((Integers >> P) & 1))
        return std::nullopt;
      Integers |= uint32_t(1) << P;
      ++Registered;
      // An argument as wide as the register leaves nothing unspecified.
      if (P < Shape.RegisterBytes.size() && Argument.Bytes &&
          Argument.Bytes < Registers.cellBytes(Cell))
        Shape.RegisterBytes[P] = Argument.Bytes;
      continue;
    }
    const auto *At = llvm::find(Registers.FloatArguments, Cell);
    const size_t P = At - Registers.FloatArguments.begin();
    if (At == Registers.FloatArguments.end() || P >= 8 || ((Floats >> P) & 1) ||
        Registered >= 16)
      return std::nullopt;
    Floats |= uint32_t(1) << P;
    Shape.FloatingAt |= static_cast<uint16_t>(1u << Registered++);
  }
  // The counts reach the last cell taken; the ones before it that are not
  // are named apart.
  Shape.Integers = llvm::bit_width(Integers);
  Shape.Skipped = static_cast<uint8_t>(~Integers & lowWords(Shape.Integers));
  Shape.Floats = llvm::bit_width(Floats);
  Shape.FloatSkipped = static_cast<uint8_t>(~Floats & lowWords(Shape.Floats));
  Shape.Stack = static_cast<uint8_t>(llvm::bit_width(Words));
  Shape.StackSkipped = ~Words & lowWords(Shape.Stack);
  // Without a place of its own for what it skips, a shape cannot say it.
  if (Shape.StackSkipped != 0 && !Registers.LeavesOutUntakenStackWords)
    return std::nullopt;
  return Shape;
}

std::optional<CalleeFacts> fast::statedFacts(const RegisterModel &Registers,
                                             const StatedFunction &Function) {
  const std::optional<ArgumentShape> Shape =
      statedArguments(Registers, Function);
  if (!Shape)
    return std::nullopt;
  CalleeFacts Known;
  Known.Arguments = *Shape;
  Known.ResultAddressKnown = true;
  Known.Variadic = Function.Variadic;
  Known.Declared = true;
  Known.Stated = &Function;
  for (unsigned P = 0; P < kParameterFacts; ++P)
    Known.Parameters[P] = ParameterFact(Shape->RegisterBytes[P], 0);
  return Known;
}

bool fast::readsUnstated(const RegisterModel &Registers,
                         const CalleeFacts &Known, uint8_t IntegerReads,
                         const ArgumentShape &Reads) {
  // One with a variable argument list may read any of them.
  if (Known.Variadic)
    return false;
  const ArgumentShape &Told = Known.Arguments;
  const uint32_t Integers = lowWords(Told.Integers) & ~uint32_t(Told.Skipped);
  if (IntegerReads & ~Integers)
    return true;
  // The floating ones are counted up to the last it reads.
  if (Reads.Floats == 0)
    return false;
  const unsigned Last = Reads.Floats - 1;
  if (Registers.StackCellBegin != UINT32_MAX &&
      Last < Registers.FloatArguments.size() &&
      Registers.FloatArguments[Last] == Registers.StackCellBegin)
    return false;
  return Last >= Told.Floats || ((Told.FloatSkipped >> Last) & 1);
}
