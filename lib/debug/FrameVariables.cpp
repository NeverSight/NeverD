//===- FrameVariables.cpp - What a function keeps in its frame ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FrameVariables.h"

#include "neverd/ir/DeclaredType.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace neverd {

void FrameVariables::add(int64_t Place, VariableSym Variable) {
  const std::optional<uint64_t> Size = declaredTypeSize(Variable.Type);
  int64_t End;
  if (!Size || *Size > uint64_t(std::numeric_limits<int64_t>::max()) ||
      llvm::AddOverflow(Place, static_cast<int64_t>(*Size), End)) {
    // It holds its first byte, and no one knows how many more.
    Unread = true;
    if (llvm::AddOverflow(Place, int64_t(1), End))
      return;
  }
  Variable.StackOffset = Place;
  Objects.push_back({Place, End, End, std::move(Variable)});
}

void FrameVariables::addElsewhere(const VariableSym &Variable) {
  if (const std::optional<uint64_t> Size = declaredTypeSize(Variable.Type))
    Elsewhere = std::max(Elsewhere, *Size);
  else
    Unread = true;
}

void FrameVariables::settle() {
  llvm::stable_sort(Objects, [](const Object &Left, const Object &Right) {
    return Left.Begin < Right.Begin;
  });
  for (size_t I = 1; I < Objects.size(); ++I)
    Objects[I].Reach = std::max(Objects[I - 1].Reach, Objects[I].End);
}

std::optional<VariableSym> FrameVariables::at(int64_t Place) const {
  const auto First =
      llvm::partition_point(Objects, [&](const Object &Candidate) {
        return Candidate.Begin < Place;
      });
  auto Last = First;
  // A register parameter's home in the caller's frame is often given to a
  // local once the parameter is read.
  bool HoldsLocal = false;
  for (; Last != Objects.end() && Last->Begin == Place; ++Last)
    HoldsLocal |= !Last->Variable.IsParam;
  const Object *Found = nullptr;
  bool OneName = true;
  for (const Object &Candidate : llvm::make_range(First, Last)) {
    if (HoldsLocal && Candidate.Variable.IsParam)
      continue;
    if (!Found) {
      Found = &Candidate;
      continue;
    }
    if (Candidate.End != Found->End ||
        (Candidate.Variable.Type != Found->Variable.Type &&
         !sameDeclaredType(Candidate.Variable.Type, Found->Variable.Type)))
      return std::nullopt;
    OneName &= Candidate.Variable.Name == Found->Variable.Name;
  }
  if (!Found || (First != Objects.begin() && std::prev(First)->Reach > Place) ||
      (Last != Objects.end() && Last->Begin < Found->End))
    return std::nullopt;

  VariableSym Result = Found->Variable;
  if (!OneName)
    Result.Name.clear();
  if (Unread || Elsewhere > static_cast<uint64_t>(Found->End - Found->Begin)) {
    Result.Type.reset();
    Result.TypeId = 0;
  }
  return Result;
}

} // namespace neverd
