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
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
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

/// A use constrains the meaning of a scalar, not its ABI type. Raw with no
/// enum is a conflicting or untyped use, never an invitation to guess.
struct ArgumentDomain {
  WindowsArgument Role = WindowsArgument::Raw;
  TypeRef Enum;

  static ArgumentDomain parameter(WindowsArgument Role, const TypeRef &Type);
  explicit operator bool() const {
    return Enum || Role != WindowsArgument::Raw;
  }
  bool operator==(const ArgumentDomain &) const = default;
  bool isMask() const;
  unsigned width() const;
};

/// Follow only the producer edges supplied by the IR owner. A node can
/// acquire one meaning, then lose it permanently on a conflicting use.
/// Re-queue that loss so copies and cycles never depend on visit order.
/// Literals are deliberately not nodes: a shared constant has many uses.
template <class Value> class ArgumentFlow {
public:
  void require(const Value *V, ArgumentDomain Domain) {
    auto [It, Added] = Domains.try_emplace(V, Domain);
    if (!Added) {
      if (!It->second || It->second == Domain)
        return;
      It->second = {};
    }
    Pending.push_back(V);
  }

  template <class Visit> void propagate(Visit Inputs) {
    while (!Pending.empty()) {
      const Value *V = Pending.pop_back_val();
      Inputs(V, Domains.lookup(V));
    }
  }

  bool empty() const { return Domains.empty(); }
  bool constrained(const Value *V) const { return Domains.contains(V); }
  ArgumentDomain lookup(const Value *V) const { return Domains.lookup(V); }

private:
  llvm::DenseMap<const Value *, ArgumentDomain> Domains;
  llvm::SmallVector<const Value *, 8> Pending;
};

enum class ConstantUse {
  Value,
  Assignment,
  BitOperand,
  AndOperand,
  Test,
  // Only a test of the low bytes may name bits below the declared width.
  LowMask
};

/// Collect just the constants this C unit needs without importing the WDK.
class WindowsConstants {
public:
  std::string argument(WindowsArgument Role, uint64_t Bits, unsigned Bytes,
                       const TypeRef &Parameter);
  std::string constant(ArgumentDomain Domain, uint64_t Bits, unsigned Bytes,
                       ConstantUse Use = ConstantUse::Value);
  void omitDefinitionsFrom(const WindowsConstants &Outer);
  void writeBegin(llvm::raw_ostream &OS) const;
  void writeEnd(llvm::raw_ostream &OS) const;

private:
  bool UsesTags = false;
  std::map<llvm::StringRef, std::string> Definitions;
};

} // namespace neverd::c_detail

#endif // NEVERD_BACKEND_C_CALLARGUMENTCONSTANTS_H
