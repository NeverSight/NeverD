//===- FastCodeLabels.cpp - Places inside functions held as values --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The addresses inside functions that a program can jump to by a value.
///
//===----------------------------------------------------------------------===//

#include "FastCodeLabels.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

using namespace neverd;
using namespace neverd::fast;

void CodeLabels::collect() const {
  const auto Add = [&](va_t Address) {
    if (!Functions.count(Address))
      Labels.push_back(Address);
  };
  for (const va_t Slot : Image.CodePtrRelocSlots)
    if (const std::optional<va_t> Address =
            normalizedRelocatedCodeTarget(Image, Slot))
      Add(*Address);
  for (const auto &[At, Field] : Image.CodeAddressRelocOperands)
    Add(normalizeCodeAddress(Field.TargetVA, Image.Arch, Image.Mode));
  llvm::sort(Labels);
}

bool CodeLabels::mayLeadInto(va_t Entry, llvm::ArrayRef<va_t> Reached,
                             const RegisterModel &Registers) const {
  const ExceptionFunction *Own =
      Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!relocatesItsAddresses(Image) || !Registers.FindNamedAddresses || !Own ||
      Own->Kind != RuntimeFunctionKind::Primary || !Own->CodeRange.isValid() ||
      !llvm::all_of(Reached, [&](va_t At) { return Own->ownsCode(At); }))
    return true;
  std::call_once(Once, [&] { collect(); });

  llvm::SmallVector<ExceptionAddressRange, 4> Parts{Own->CodeRange};
  Parts.append(Own->FragmentRanges.begin(), Own->FragmentRanges.end());
  llvm::SmallVector<va_t, 16> Made;
  for (const ExceptionAddressRange &Part : Parts) {
    const auto First = llvm::lower_bound(Labels, Part.Begin);
    if (First != Labels.end() && *First < Part.End)
      return true;
    const uint8_t *Code = Image.readVA(Part.Begin, Part.size());
    if (!Code)
      return true;
    Registers.FindNamedAddresses(llvm::ArrayRef(Code, Part.size()), Part.Begin,
                                 0, InvalidVA, Made);
  }
  return llvm::any_of(
      Made, [&](va_t At) { return At != Entry && Own->ownsCode(At); });
}
