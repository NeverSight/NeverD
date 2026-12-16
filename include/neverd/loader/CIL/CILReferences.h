//===- CILReferences.h - The assemblies a CLI assembly references -*- C++ -*-//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The assemblies a CLI assembly's references name, which say what another
/// assembly's types are: an enum's underlying type, a class's fields. Each
/// is read on request from directories the caller gives, as `Name.dll` in
/// the first that has it, and a type a reference names is found through the
/// forwarders an assembly's ExportedType lists (II.22.14). An assembly is
/// matched by its simple name alone: its version is not checked.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CIL_CILREFERENCES_H
#define NEVERD_LOADER_CIL_CILREFERENCES_H

#include "neverd/loader/CIL/CILMetadata.h"

#include "llvm/ADT/StringRef.h"

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::cil {

/// A type an assembly defines: its metadata and its TypeDef row.
struct DefinedType {
  const Metadata *Assembly = nullptr;
  uint32_t TypeDef = 0;
};

class References {
public:
  explicit References(std::vector<std::filesystem::path> Directories);
  ~References();
  References(const References &) = delete;
  References &operator=(const References &) = delete;

  /// The type the TypeRef \p Row of \p M names: one of \p M itself, or of the
  /// assembly its scope names, through that assembly's forwarders; none
  /// where no directory has the assembly or it defines no such type.
  std::optional<DefinedType> resolve(const Metadata &M, uint32_t Row) const;

  /// Whether \p M is a reference assembly (ReferenceAssemblyAttribute), whose
  /// types keep their public members only: their layouts are not theirs.
  bool isReferenceAssembly(const Metadata &M) const;

private:
  /// What one assembly's tables say, indexed once.
  struct Index;
  struct Loaded;
  const Index &indexOf(const Metadata &M) const;
  const Metadata *assembly(llvm::StringRef Name) const;
  std::optional<DefinedType> find(const Metadata &M, llvm::StringRef Namespace,
                                  llvm::StringRef Name,
                                  unsigned Forwarders) const;
  std::optional<DefinedType> resolve(const Metadata &M, uint32_t Row,
                                     unsigned Depth) const;
  std::vector<std::filesystem::path> Directories;
  /// Each assembly read, by its name; null where no directory has it.
  mutable std::map<std::string, std::unique_ptr<Loaded>> Assemblies;
  mutable std::map<const Metadata *, std::unique_ptr<Index>> Indices;
  mutable std::map<std::pair<const Metadata *, uint32_t>,
                   std::optional<DefinedType>>
      Resolved;
};

} // namespace neverd::cil

#endif // NEVERD_LOADER_CIL_CILREFERENCES_H
