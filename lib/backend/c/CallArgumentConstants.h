//===- CallArgumentConstants.h - Named C argument values -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared HighC and LLVM-C projection of enumerators and Windows call
/// constants. These are display roles, never a source of ABI information.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_CALLARGUMENTCONSTANTS_H
#define NEVERD_BACKEND_C_CALLARGUMENTCONSTANTS_H

#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace neverd::c_detail {

/// Unlike overlapping record fields, aliases in a single enumeration
/// denote exactly the same value. Prefer declaration order.
std::optional<std::string> enumeratorName(const NdType &Type, uint64_t Value);

enum class WindowsArgument {
  Raw,
  Tag,
  Pool,
  QuotaPool,
  Priority,
  PoolFlags,
  Allocation,
  FreeType,
  Protection
};

/// Empty unless the public signature matches, including the argument count.
llvm::ArrayRef<WindowsArgument> windowsArguments(llvm::StringRef Name,
                                                 size_t Count);

/// Collect just the constants this C unit needs without importing the WDK.
class WindowsConstants {
public:
  std::string argument(WindowsArgument Role, uint64_t Bits, unsigned Bytes,
                       const TypeRef &Parameter);
  void writeBegin(llvm::raw_ostream &OS) const;
  void writeEnd(llvm::raw_ostream &OS) const;

private:
  bool UsesTags = false;
  std::map<llvm::StringRef, std::string> Definitions;
};

} // namespace neverd::c_detail

#endif // NEVERD_BACKEND_C_CALLARGUMENTCONSTANTS_H
