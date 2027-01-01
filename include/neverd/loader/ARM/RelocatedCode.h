//===- RelocatedCode.h - What relocations say of AArch32 code ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The relocations that a linked image keeps say where its AArch32 routines
/// start, which a stripped image has nothing else for. A relocated branch
/// leads to code, and the instruction says to which instruction set. A
/// relocated address with its low bit set is one of Thumb code.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARM_RELOCATEDCODE_H
#define NEVERD_LOADER_ARM_RELOCATEDCODE_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Whether the code at \p Start pushes LR first. Only a routine does, and one
/// that calls others.
bool savesReturnAddress(const BinaryImage &Img, va_t Start, bool IsThumb);

/// What the relocations of one image say. The loader adds each place, with
/// the bytes there as the program runs with them, and has the entries
/// recorded before ARMModeDiscovery and the routines listed after it.
class ARMRelocatedCode {
public:
  explicit ARMRelocatedCode(BinaryImage &Image) : Img(Image) {}

  /// A relocation completes the direct branch at \p Place, in code of
  /// \p Mode.
  void addBranch(va_t Place, InstructionMode Mode);

  /// A relocation completes the instruction at \p Place, which gives a
  /// register \p Address or half of it.
  void addAddress(va_t Place, uint32_t Address);

  /// The word at \p Place holds \p Address.
  void addWord(va_t Place, uint32_t Address);

  /// Record as exact entries the code that the branches lead to and that the
  /// addresses name, and the tables of jumps in JumpDispatchTableSources.
  /// Returns the entries that nothing but an address names. It could be the
  /// address of an odd byte of data among the code.
  std::vector<va_t> recordEntries();

  /// List the routines whose mode the image knows by now as functions.
  void listRoutines();

private:
  /// The code of a segment: from the first to the last place that is an
  /// instruction or that a branch leads to. Constants can lie before it and
  /// behind it in the same segment, but few within.
  struct Extent {
    va_t First = InvalidVA;
    va_t Last = 0;
  };

  void addCode(va_t Address);
  bool isAmongCode(va_t Address) const;
  void followBranches();
  void findJumpTables();

  BinaryImage &Img;
  std::vector<std::pair<va_t, InstructionMode>> Branches;
  std::vector<uint32_t> Addresses;
  std::vector<std::pair<va_t, uint32_t>> Words;
  /// By the start of the segment.
  llvm::DenseMap<va_t, Extent> Code;
  std::set<va_t> Routines;
};

} // namespace neverd

#endif // NEVERD_LOADER_ARM_RELOCATEDCODE_H
