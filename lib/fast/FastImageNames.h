//===- FastImageNames.h - Fast image names --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Names and immutable image metadata shared by the fast route.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTIMAGENAMES_H
#define NEVERD_LIB_FAST_FASTIMAGENAMES_H

#include "FastKeys.h"

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;

} // namespace neverd

namespace neverd::fast {

class CodeLabels;
class FixedAddresses;

/// The address index serves both the complete analysis and name lookups.
/// Names in entry order point into a stable listing or owned spelling storage.
struct ListedNames {
  llvm::DenseMap<va_t, size_t> Index;
  std::vector<const std::string *> Spellings;

  size_t count(va_t Address) const { return Index.count(Address); }

  const std::string *lookup(va_t Address) const {
    const auto It = Index.find(Address);
    return It == Index.end() ? nullptr : Spellings[It->second];
  }
};

/// The names an image gives addresses. Built once, read by every worker.
struct ImageNames {
  explicit ImageNames(const ListedNames &Functions) : Functions(Functions) {}

  /// Function names from the unchanged inventory.
  const ListedNames &Functions;
  /// Import slots and the stubs that jump through them.
  llvm::DenseMap<va_t, std::string> Imports;
  /// A listed body may prove to be an import thunk in the first pass.
  /// A slice that tests such an address for an import needs that body.
  llvm::DenseSet<va_t> *ImportReads = nullptr;
  const std::string *importAt(va_t Address) const {
    if (!isAddressKey(Address))
      return nullptr;
    if (ImportReads)
      ImportReads->insert(Address);
    const auto Found = Imports.find(Address);
    return Found == Imports.end() ? nullptr : &Found->second;
  }
  /// The name of the listed function at \p Address, or null.
  const std::string *functionAt(va_t Address) const {
    if (!isAddressKey(Address))
      return nullptr;
    return Functions.lookup(Address);
  }
  /// The name of the listed function that \p Pointer, as code holds one, is a
  /// pointer to, or null. One to a function of Thumb code has its low bit set,
  /// from which a jump through it learns the code's instruction set.
  const std::string *pointedFunction(const BinaryImage &Image,
                                     va_t Pointer) const;
  /// The stubs of imports, ascending: a jump to one leaves the function
  /// whether or not the stub is one of the functions written.
  std::vector<va_t> ImportStubs;
  /// The slot each stub the route paired with one by its jump goes through,
  /// where no import of the loader's owns the slot: a call of the stub calls
  /// what the slot holds.
  llvm::DenseMap<va_t, va_t> StubSlots;
  /// Those of them whose slot's name never returns wherever it is defined
  /// (libc::isNoReturnWhereverDefined): a call of one does not return,
  /// whichever module's routine of the name the slot holds.
  llvm::DenseSet<va_t> NeverReturningStubs;
  /// Whether the route reads a jump table's entries itself, because the
  /// loader's reads of immutable memory do not take the image's machine;
  /// and every address the loader writes at when it relocates the image,
  /// ascending.
  bool ReadsOwnTables = false;
  llvm::ArrayRef<va_t> RelocatedAt;
  /// For an ELF image, whose RelocatedAt is always there: what
  /// relativeAddresses() gives for it, by which a jump table of addresses
  /// is read.
  llvm::ArrayRef<va_t> RelativeAt;
  /// The address of its module every function starts with in the register
  /// the convention keeps for it, where the image has one such address.
  std::optional<va_t> SharedModule;
  /// What tells the addresses among the numbers of the code, where nothing
  /// else of the image does.
  const FixedAddresses *Fixed = nullptr;
  /// What tells whether a pointer may lead back into the function that loads
  /// it.
  const CodeLabels *Labels = nullptr;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTIMAGENAMES_H
