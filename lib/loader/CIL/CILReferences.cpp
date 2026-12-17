//===- CILReferences.cpp - The assemblies a CLI assembly references -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/CIL/CILReferences.h"

#include "neverd/loader/CIL/CILNames.h"
#include "neverd/loader/Limits.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

using namespace neverd;
using namespace neverd::cil;

namespace {

/// A heap string, or empty where the index names none.
std::string text(const Metadata &M, uint32_t Index) {
  auto S = M.string(Index);
  if (!S) {
    llvm::consumeError(S.takeError());
    return {};
  }
  return S->str();
}

/// TypeDef's visibility (II.23.1.15): NotPublic 0 and Public 1 are a type
/// at the top level; any other is a nested type's, found through the type
/// that encloses it, not by its name.
constexpr uint32_t kVisibilityMask = 0x7;
constexpr uint32_t kNestedPublic = 0x2;

} // namespace

struct References::Index {
  /// Each top-level type by its namespace and name.
  std::map<std::pair<std::string, std::string>, uint32_t> Types;
  /// Each forwarded type by its namespace and name: the AssemblyRef row of
  /// the assembly it names, or 0 where it names no assembly.
  std::map<std::pair<std::string, std::string>, uint32_t> Forwarded;
  /// Each type's nested types by name.
  std::map<std::pair<uint32_t, std::string>, uint32_t> Nested;
  bool ReferenceAssembly = false;
};

struct References::Loaded {
  std::vector<uint8_t> Bytes;
  std::optional<Metadata> Data;
};

References::References(std::vector<std::filesystem::path> Directories)
    : Directories(std::move(Directories)) {}

References::~References() = default;

const References::Index &References::indexOf(const Metadata &M) const {
  std::unique_ptr<Index> &Made = Indices[&M];
  if (Made)
    return *Made;
  Made = std::make_unique<Index>();
  Index &I = *Made;
  for (uint32_t R = 1; R <= M.rows(Table::TypeDef); ++R)
    if ((M.cell(Table::TypeDef, R, 0) & kVisibilityMask) < kNestedPublic)
      I.Types.try_emplace({text(M, M.cell(Table::TypeDef, R, 2)),
                           text(M, M.cell(Table::TypeDef, R, 1))},
                          R);
  for (uint32_t R = 1; R <= M.rows(Table::ExportedType); ++R) {
    auto Where =
        M.decode(CodedIndex::Implementation, M.cell(Table::ExportedType, R, 4));
    uint32_t Assembly = 0;
    if (!Where)
      llvm::consumeError(Where.takeError());
    else if (Where->Of == Table::AssemblyRef)
      Assembly = Where->Row;
    I.Forwarded.try_emplace({text(M, M.cell(Table::ExportedType, R, 3)),
                             text(M, M.cell(Table::ExportedType, R, 2))},
                            Assembly);
  }
  for (uint32_t R = 1; R <= M.rows(Table::NestedClass); ++R) {
    const uint32_t Nested = M.cell(Table::NestedClass, R, 0);
    if (Nested && Nested <= M.rows(Table::TypeDef))
      I.Nested.try_emplace({M.cell(Table::NestedClass, R, 1),
                            text(M, M.cell(Table::TypeDef, Nested, 1))},
                           Nested);
  }
  // A custom attribute of the assembly (HasCustomAttribute's Assembly)
  // whose constructor is a member of System.Runtime.CompilerServices'
  // ReferenceAssemblyAttribute.
  for (uint32_t R = 1; R <= M.rows(Table::CustomAttribute); ++R) {
    auto Parent = M.decode(CodedIndex::HasCustomAttribute,
                           M.cell(Table::CustomAttribute, R, 0));
    auto Constructor = M.decode(CodedIndex::CustomAttributeType,
                                M.cell(Table::CustomAttribute, R, 1));
    if (!Parent || !Constructor) {
      llvm::consumeError(Parent.takeError());
      llvm::consumeError(Constructor.takeError());
      continue;
    }
    if (Parent->Of != Table::Assembly || !*Constructor)
      continue;
    // The attribute's type: another assembly's, whose constructor is a
    // MemberRef, or its own, as System.Runtime's contract defines it.
    RowRef Type;
    if (Constructor->Of == Table::MemberRef) {
      auto Owner = M.decode(CodedIndex::MemberRefParent,
                            M.cell(Table::MemberRef, Constructor->Row, 0));
      if (!Owner) {
        llvm::consumeError(Owner.takeError());
        continue;
      }
      Type = *Owner;
    } else if (Constructor->Of == Table::MethodDef) {
      if (const auto Owner = owningType(M, Table::MethodDef, Constructor->Row))
        Type = RowRef{Table::TypeDef, *Owner};
    }
    if (!Type || (Type.Of != Table::TypeRef && Type.Of != Table::TypeDef))
      continue;
    // TypeRef and TypeDef both hold a type's name and namespace in their
    // columns 1 and 2.
    if (text(M, M.cell(Type.Of, Type.Row, 1)) == "ReferenceAssemblyAttribute" &&
        text(M, M.cell(Type.Of, Type.Row, 2)) ==
            "System.Runtime.CompilerServices") {
      I.ReferenceAssembly = true;
      break;
    }
  }
  return I;
}

const Metadata *References::assembly(llvm::StringRef Name) const {
  if (const auto It = Assemblies.find(Name.str()); It != Assemblies.end())
    return It->second && It->second->Data ? &*It->second->Data : nullptr;
  if (Assemblies.size() >= limits::loader::kMaxCILReferencedAssemblies)
    return nullptr;
  std::unique_ptr<Loaded> &Made = Assemblies[Name.str()];
  // A name is one path component: none from a reference reaches elsewhere.
  if (Name.empty() || Name == "." || Name == ".." ||
      Name.find_first_of(llvm::StringRef("/\\:\0", 4)) != llvm::StringRef::npos)
    return nullptr;
  for (const std::filesystem::path &Directory : Directories) {
    const std::filesystem::path Path = Directory / (Name.str() + ".dll");
    auto Buffer = llvm::MemoryBuffer::getFile(Path.string(), /*IsText=*/false,
                                              /*RequiresNullTerminator=*/false);
    if (!Buffer ||
        (*Buffer)->getBufferSize() > limits::loader::kMaxCILAssemblyBytes)
      continue;
    auto Read = std::make_unique<Loaded>();
    const llvm::StringRef Bytes = (*Buffer)->getBuffer();
    Read->Bytes.assign(Bytes.begin(), Bytes.end());
    auto Data = readMetadata(Read->Bytes);
    if (!Data) {
      llvm::consumeError(Data.takeError());
      continue;
    }
    Read->Data = std::move(*Data);
    Read->Data->Referenced = this;
    Made = std::move(Read);
    return &*Made->Data;
  }
  return nullptr;
}

std::optional<DefinedType> References::find(const Metadata &M,
                                            llvm::StringRef Namespace,
                                            llvm::StringRef Name,
                                            unsigned Forwarders) const {
  const Index &I = indexOf(M);
  const std::pair<std::string, std::string> Key{Namespace.str(), Name.str()};
  if (const auto It = I.Types.find(Key); It != I.Types.end())
    return DefinedType{&M, It->second};
  // A type another assembly now defines, which this one forwards there.
  const auto It = I.Forwarded.find(Key);
  if (It == I.Forwarded.end() || !It->second ||
      It->second > M.rows(Table::AssemblyRef) ||
      Forwarders >= limits::loader::kMaxCILTypeForwarders)
    return std::nullopt;
  const Metadata *Other =
      assembly(text(M, M.cell(Table::AssemblyRef, It->second, 6)));
  return Other ? find(*Other, Namespace, Name, Forwarders + 1) : std::nullopt;
}

std::optional<DefinedType> References::resolve(const Metadata &M,
                                               uint32_t Row) const {
  return resolve(M, Row, 0);
}

std::optional<DefinedType> References::resolve(const Metadata &M, uint32_t Row,
                                               unsigned Depth) const {
  if (Depth > limits::loader::kMaxCILSignatureDepth || !Row ||
      Row > M.rows(Table::TypeRef))
    return std::nullopt;
  if (const auto It = Resolved.find({&M, Row}); It != Resolved.end())
    return It->second;
  std::optional<DefinedType> Found;
  auto Scope =
      M.decode(CodedIndex::ResolutionScope, M.cell(Table::TypeRef, Row, 0));
  if (!Scope) {
    llvm::consumeError(Scope.takeError());
  } else {
    const std::string Name = text(M, M.cell(Table::TypeRef, Row, 1));
    const std::string Namespace = text(M, M.cell(Table::TypeRef, Row, 2));
    if (Scope->Of == Table::Module) {
      Found = find(M, Namespace, Name, 0);
    } else if (Scope->Of == Table::AssemblyRef && *Scope) {
      if (const Metadata *Other =
              assembly(text(M, M.cell(Table::AssemblyRef, Scope->Row, 6))))
        Found = find(*Other, Namespace, Name, 0);
    } else if (Scope->Of == Table::TypeRef) {
      // A nested type: the one the enclosing type's assembly nests in it.
      if (const auto Outer = resolve(M, Scope->Row, Depth + 1)) {
        const Index &I = indexOf(*Outer->Assembly);
        if (const auto It = I.Nested.find({Outer->TypeDef, Name});
            It != I.Nested.end())
          Found = DefinedType{Outer->Assembly, It->second};
      }
    }
  }
  Resolved.emplace(std::make_pair(&M, Row), Found);
  return Found;
}

bool References::isReferenceAssembly(const Metadata &M) const {
  return indexOf(M).ReferenceAssembly;
}
