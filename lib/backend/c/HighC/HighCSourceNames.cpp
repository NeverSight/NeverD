//===- HighCSourceNames.cpp - The names the emitted C spells --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Records which symbol each function and object identifier of the emitted C
/// stands for (CSourceMap::Names), so that a reader of the text can name it
/// as its source language does: `rust_eh_probe_main` is
/// `_RNvCs8vGhbR5OvgK_13rust_eh_probe4main`, `rust_eh_probe::main` in Rust.
///
//===----------------------------------------------------------------------===//

#include "../HeaderPrototype.h"
#include "../LibraryPrototype.h"
#include "HighCWriter.h"

#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include <map>

using namespace neverd;

void HighCWriter::prepareRecordDefinitions(const std::vector<HighFunc> &Funcs) {
  if (!Opts.RecordDefinitions || !Opts.EmitIncludes)
    return;
  // Every named record and enumeration the unit's types reach, and the
  // typedefs its declarations name them by, which a signature spells.
  std::vector<TypeRef> Records;
  // A walk also visits types built for the occasion, such as a call's checked
  // prototype.  The sets of visited types own what they hold: an address
  // alone would name whatever is allocated there once its type is gone, and
  // skip that as already visited.
  std::set<TypeRef> Seen;
  std::set<std::string> Named;
  std::set<std::string> PointerRecords;
  std::set<const libc::LibCPrototype *> HeaderPrototypes;
  std::function<void(const TypeRef &)> Visit = [&](const TypeRef &Type) {
    if (!Type || !Seen.insert(Type).second)
      return;
    if (!Type->TypedefName.empty() && Named.insert(Type->TypedefName).second)
      Records.push_back(NdType::makeNamedRecord(Type->TypedefName));
    switch (Type->Kind) {
    case NdTypeKind::Ptr:
      // An opaque pointee requires only its tag. A later member access asks
      // for a complete definition through the existing WantedRecords pass.
      // Completing every forwarded pointer would build the full local-type
      // renderer even when the function never accesses the object itself.
      if (const auto &Record = Type->Pointee;
          Record && Record->Kind == NdTypeKind::Struct && !Record->IsEnum &&
          !Record->Size && Record->Fields.empty() &&
          Record->FieldDisplayNames.empty() && !Record->SourceName.empty()) {
        if (PointerRecords.insert(Record->SourceName).second)
          Records.push_back(Type);
        return;
      }
      Visit(Type->Pointee);
      return;
    case NdTypeKind::Array:
      Visit(Type->ElemType);
      return;
    case NdTypeKind::Func:
      Visit(Type->RetType);
      for (const TypeRef &Param : Type->ParamTypes)
        Visit(Param);
      return;
    case NdTypeKind::Struct:
      if (!Type->RegisterReturnRecord && !Type->SourceName.empty() &&
          Named.insert(Type->SourceName).second)
        Records.push_back(Type);
      return;
    default:
      return;
    }
  };
  // The enumerations a callee's declaration takes, whose enumerators its
  // calls pass: C cannot declare an enumeration before defining it.
  const auto VisitEnumeration = [&](const TypeRef &Type) {
    if (Type && Type->Kind == NdTypeKind::Struct && Type->IsEnum &&
        !Type->SourceName.empty() && Named.insert(Type->SourceName).second)
      Records.push_back(Type);
  };
  // Import pointers need the library's tag kind, but do not require its
  // layout. In particular, a union must not acquire a struct forward tag.
  std::set<TypeRef> SeenImportTypes;
  std::function<void(TypeRef, bool)> VisitImportType =
      [&](TypeRef Type, bool NeedsDeclaration) {
        VisitEnumeration(Type);
        // A callee's included header already owns its opaque parameter types.
        // Requesting a fresh tag here can redeclare an anonymous header typedef
        // (pthread_mutex_t) as a different struct. Body-used types still go
        // through Visit and the shared record-definition owner above.
        if (!NeedsDeclaration || !Type || !SeenImportTypes.insert(Type).second)
          return;
        if (Type->Kind == NdTypeKind::Ptr) {
          if (Type->Pointee && Type->Pointee->Kind == NdTypeKind::Struct &&
              !Type->Pointee->IsEnum &&
              PointerRecords.insert(Type->Pointee->SourceName).second)
            Records.push_back(Type);
          VisitImportType(Type->Pointee, true);
        } else if (Type->Kind == NdTypeKind::Func) {
          VisitImportType(Type->RetType, true);
          for (const TypeRef &Parameter : Type->ParamTypes)
            VisitImportType(Parameter, true);
        } else if (Type->Kind == NdTypeKind::Array) {
          VisitImportType(Type->ElemType, true);
        }
      };
  // The unit defines an object it reaches with the type the debug information
  // declares it with (adoptDeclaredObjects).
  std::set<va_t> SeenAddresses, SeenObjects;
  const bool DefinesObjects = definesDeclaredObjects();
  const auto VisitObject = [&](const HighExpr &E) {
    if (!DefinesObjects || E.Kind != ExprKind::Const || !E.ConstVal ||
        E.ConstProvenance == ConstantAddressProvenance::Scalar ||
        E.ConstProvenance == ConstantAddressProvenance::AddressFragment ||
        !E.Type || E.Type->Size != pointerBytes(Opts.TheArch) ||
        !SeenAddresses.insert(E.ConstVal).second ||
        !isImageDataAddress(E.ConstVal))
      return;
    const auto Held = sizedObjectAt(E.ConstVal);
    const va_t Begin = Held ? Held->first : E.ConstVal;
    if (!SeenObjects.insert(Begin).second)
      return;
    if (const auto Object = Dbg->resolveDataObject(Begin);
        Object && Object->Addr == Begin)
      Visit(Object->Type);
  };
  std::function<void(const HighExpr &)> VisitExpr = [&](const HighExpr &E) {
    VisitObject(E);
    Visit(E.Type);
    Visit(E.SourcePointerType);
    Visit(E.SourceCalleeType);
    Visit(globalPointerType(E));
    if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None &&
        !E.IsIndirectCall && !E.SourceCallHint) {
      const std::string Symbol = resolvedCallTarget(E);
      if (const auto *Prototype = prototypeForSymbol(Symbol);
          Prototype && !Prototype->Header.empty() &&
          !HeaderPrototypes.count(Prototype)) {
        const auto Callee = debugCallee(E);
        const Import *Imported =
            Opts.Image ? Opts.Image->findImportAt(E.CallAddr) : nullptr;
        const bool ImportSlot =
            Imported &&
            Imported->IATAddr == Opts.Image->hybridImportSlot(E.CallAddr);
        if ((!Callee || Callee->PrototypeLibrary != UserPrototypeLibrary) &&
            (ImportSlot || !isOwnFunctionName(Symbol, Funcs)))
          HeaderPrototypes.insert(Prototype);
      }
    }
    if (E.SourceCallHint) {
      Visit(E.SourceCallHint->Signature.ReturnType);
      for (const auto &Parameter : E.SourceCallHint->Signature.Parameters)
        Visit(Parameter.Type);
    }
    if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None)
      if (const std::optional<FunctionSym> Callee = debugCallee(E)) {
        // This precedes the collection of DebugExternSigs. Use the actual
        // resolved prototype, not the later name-only user-declaration cache.
        // Indirect calls do not request a callee header at all.
        const std::string Name =
            cNameOfSymbol(resolvedCallTarget(E), Opts.Format, Opts.TheArch)
                .str();
        const bool NeedsDeclaration =
            E.IsIndirectCall || !Callee->PrototypeFromCLibrary ||
            Callee->PrototypeLibrary == UserPrototypeLibrary ||
            Name != Callee->Name || isOwnFunctionName(Callee->Name, Funcs) ||
            calleeHeaders(Callee->Name).empty();
        // A library return also types locals assigned from this call, even
        // when the header supplies the callee declaration. Retain its tag
        // without requesting the layout of an opaque pointee.
        VisitImportType(Callee->ReturnType, true);
        for (const auto &[Name, Type] : Callee->Params)
          VisitImportType(Type, NeedsDeclaration);
        // Definitions are collected before headers are written. Known
        // library headers supply their own value records, but cannot supply
        // a user declaration's records merely because its name matches.
        const bool StandaloneRecord =
            NeedsDeclaration &&
            c_library::standaloneIntegerRecord(*Callee, Opts);
        if (StandaloneRecord) {
          for (const auto &[Name, Type] : Callee->Params)
            if (Type->Kind == NdTypeKind::Struct && !Type->IsEnum)
              Visit(Type);
        } else if (const auto Floating = libc::floatingCallArguments(
                       *Callee, Opts.TheArch, Opts.Format, Dbg);
                   Floating &&
                   (Callee->PrototypeLibrary == UserPrototypeLibrary ||
                    !libc::headerFor(Callee->Name)) &&
                   (!Floating->ParameterElements.empty() ||
                    Floating->ReturnElements)) {
          Visit(Callee->ReturnType);
          for (const auto &[Name, Type] : Callee->Params)
            Visit(Type);
        }
      }
    E.forEachChildExpr([&](const ExprPtr &Child) { VisitExpr(*Child); });
  };
  for (const HighFunc &Function : Funcs) {
    Visit(Function.ReturnType);
    for (const HighParam &Param : Function.Params)
      Visit(Param.Type);
    for (const HighLocal &Local : Function.Locals)
      Visit(Local.Type);
    walkStmts(Function.Body, [&](const HighStmt &Statement) {
      forEachExprAndFilter(Statement, [&](const ExprPtr &E) { VisitExpr(*E); });
    });
    if (Dbg)
      if (auto Found = debugFunction(Function)) {
        Visit(Found->ReturnType);
        for (const auto &[Name, Type] : Found->Params)
          Visit(Type);
      }
  }
  // Those an earlier rendering's code read members of through others.
  if (Opts.VariableTypes) {
    for (const auto &[Key, Type] : Opts.VariableTypes->Locals)
      Visit(Type);
    for (const auto &[Address, Type] : Opts.VariableTypes->Globals)
      Visit(Type);
  }
  for (const TypeRef &Record : ExtraRecords)
    Visit(Record);
  // Runtime declarations and their headers share the same tag ownership as
  // LLVM C. Debug parameter and local types can name those tags too.
  std::set<std::string> HeaderTags;
  std::map<std::string, std::string> HeaderKeywords;
  for (const auto *Prototype : HeaderPrototypes)
    c_library::appendHeaderTypeNames(*Prototype, HeaderTags, &HeaderKeywords);
  // A header can supply only a tag. A temporary inferred later from a
  // field, such as _EXCEPTION_POINTERS::ContextRecord, needs that keyword
  // even if its pointee was never requested as a record definition. One the
  // unit's headers name by a typedef alone has no tag there, whatever the
  // library's model of the prototype calls it: `struct glob_t *` declared
  // another type than <glob.h>'s glob_t, and the unit's declaration of glob
  // contradicted the header's.
  for (const auto &[Tag, Keyword] : HeaderKeywords)
    if (Keyword != "enum" &&
        !llvm::is_contained(RecordDefinitions.HeaderTypedefs, Tag))
      TagRecords.emplace(Tag, Keyword == "union");
  llvm::erase_if(Records, [&](const TypeRef &Type) {
    const TypeRef &Record =
        Type->Kind == NdTypeKind::Ptr ? Type->Pointee : Type;
    return Record && HeaderTags.count(Record->SourceName);
  });
  if (Records.empty())
    return;
  // Their members as the code names them, which the definitions must agree
  // with.
  if (Dbg)
    for (const TypeRef &Record : Records)
      if (Record->Kind != NdTypeKind::Ptr)
        Dbg->completeType(Record);
  RecordDefinitions = Opts.RecordDefinitions(Records);
}

std::string HighCWriter::declaredAs(const TypeRef &Type,
                                    llvm::StringRef Declarator) const {
  if (const std::optional<std::string> Typedef = declaredTypedef(Type))
    return *Typedef + (Declarator.empty() ? "" : " " + Declarator.str());
  return declarationToC(Type, Declarator);
}

std::optional<std::string>
HighCWriter::declaredTypedef(const TypeRef &Type) const {
  if (Type && !Type->TypedefName.empty() &&
      llvm::is_contained(RecordDefinitions.Types, Type->TypedefName))
    return cNamedTypeSpelling(Type->TypedefName);
  return std::nullopt;
}

bool HighCWriter::memberOfDefinedRecord(const HighExpr &Addr) const {
  if (RecordDefinitions.Records.empty() &&
      RecordDefinitions.HeaderRecords.empty())
    return false;
  if (declaredObjectAddress(Addr, /*AsValue=*/false))
    return true;
  const auto Typed = typedPointerOffset(Addr);
  if (!Typed || !Typed->first)
    return false;
  const TypeRef Record = declaredRecordPointee(*Typed->first);
  return Record && !Record->SourceName.empty() && holdsRecord(Record);
}

void HighCWriter::writeSourceRecordDeclarations(
    const std::vector<HighFunc> &Funcs,
    const std::set<std::string> &CallTargets,
    llvm::ArrayRef<TypeRef> FramePointers, std::set<std::string> &Scalars) {
  std::set<std::string> Defined;
  for (const HighFunc &Function : Funcs)
    Defined.insert(Function.Name);
  std::set<std::string> Declared;
  std::set<TypeRef> Seen;
  std::function<void(const TypeRef &)> Visit = [&](const TypeRef &Type) {
    if (!Type || !Seen.insert(Type).second)
      return;
    if (Type->Kind == NdTypeKind::Ptr) {
      const TypeRef &Record = Type->Pointee;
      if (Record && Record->Kind == NdTypeKind::Struct && Record->IsEnum &&
          !Record->SourceName.empty()) {
        const std::string Name = cNamedTypeSpelling(Record->SourceName);
        // GNU C permits an opaque enumeration behind a pointer. A callback
        // declaration needs its name even when no enumerator definition was
        // supplied; this makes no claim about the pointed-to integer layout.
        if (!llvm::is_contained(RecordDefinitions.Types, Record->SourceName) &&
            !llvm::is_contained(RecordDefinitions.HeaderTypes,
                                Record->SourceName) &&
            Declared.insert(Name).second)
          OS << "typedef enum " << Name << " " << Name << ";\n";
      }
      if (Record && Record->Kind == NdTypeKind::Struct && !Record->IsEnum &&
          !Record->SourceName.empty()) {
        const std::string Name = cNamedTypeSpelling(Record->SourceName);
        // Prefer the program's definition. Opaque records can be known only
        // from a prototype, including the type of an imported function slot.
        const auto Tag = RecordDefinitions.Tags.find(Name);
        const bool Union =
            Tag != RecordDefinitions.Tags.end() ? Tag->second : Record->IsUnion;
        const char *Keyword = Union ? "union" : "struct";
        // So does a C library routine's name, which a header the unit
        // includes may declare (`struct stat` beside <sys/stat.h>'s stat), and
        // that of a vector type, which the intrinsic headers do.
        const bool Ordinary =
            CallTargets.count(Name) || AddressTakenFunctions.count(Name) ||
            Defined.count(Name) || GlobalIdentifierAllocator.holds(Name) ||
            libc::headerOfDataObject(Name) || libc::isKnownFunction(Name) ||
            isIntrinsicVectorName(Name);
        if (Ordinary) {
          // Without a file-scope declaration, a tag first named inside a
          // parameter list cannot be shared with the function definition.
          if (TagRecords.emplace(Name, Union).second)
            OS << Keyword << " " << Name << ";\n";
        } else if (Declared.insert(Name).second) {
          // A header the unit includes names some records by a typedef
          // alone, which the unit spells them by.
          if (!llvm::is_contained(RecordDefinitions.HeaderTypedefs, Name) &&
              !c_library::headerOwnsOpaqueRecord(Name, IncludedHeaders))
            OS << "typedef " << Keyword << " " << Name << " " << Name << ";\n";
          RecordTypedefs.insert(Name);
        }
      }
      Visit(Record);
    } else if (Type->Kind == NdTypeKind::Func) {
      Visit(Type->RetType);
      for (const TypeRef &Parameter : Type->ParamTypes)
        Visit(Parameter);
    } else if (Type->Kind == NdTypeKind::Array) {
      Visit(Type->ElemType);
    } else if (Type->Kind == NdTypeKind::Struct) {
      // Indirect anonymous records still declare their fields. Any opaque
      // pointee named by a field needs the same declaration as a parameter.
      for (const auto &Field : Type->Fields)
        Visit(Field);
    } else if (!Type->SourceName.empty()) {
      Scalars.insert(Type->SourceName);
    }
  };
  for (const TypeRef &Pointer : FramePointers)
    Visit(Pointer);
  auto Signature = [&](const FunctionSym &Function) {
    // A record that comes back or passes by its address is named with it.
    const TypeRef &Result = Function.ReturnType;
    Visit(isMsvcIndirectReturn(Result, Opts.TheArch, Opts.Format)
              ? NdType::makePtr(Result)
              : Result);
    for (const auto &[Name, Type] : Function.Params)
      Visit(passesAddressOfCopy(Opts.TheArch, Opts.Format, Type)
                ? NdType::makePtr(Type)
                : Type);
  };
  HighExprSet SeenExpressions;
  std::function<void(const ExprPtr &)> VisitCalls = [&](const ExprPtr &E) {
    if (!firstVisitThroughOwner(E, SeenExpressions))
      return;
    // A checked external prototype can name a record even when the
    // argument expression that feeds it is still a machine word.
    Visit(E->SourceCalleeType);
    if (E->SourceCallHint) {
      Visit(E->SourceCallHint->Signature.ReturnType);
      for (const auto &Parameter : E->SourceCallHint->Signature.Parameters)
        Visit(Parameter.Type);
    }
    // Captured callbacks have no external function declaration to visit.
    // Their checked prototype still owns every type named by the local.
    if (E->Kind == ExprKind::Call)
      Visit(indirectCallFunctionType(*E));
    // A callee that is declared without its prototype still has its calls'
    // arguments converted to the types that it states (noteDebugExtern).
    if (E->Kind == ExprKind::Call && !E->IsIndirectCall &&
        E->IntrinsicId == Intrinsic::None &&
        ConflictingDebugExternSigs.count(callIdentifier(*E)))
      if (const auto Callee = debugCallee(*E))
        Signature(*Callee);
    E->forEachChildExpr(VisitCalls);
  };
  if (Opts.VariableTypes) {
    for (const auto &[Key, Type] : Opts.VariableTypes->Locals)
      Visit(Type);
    for (const auto &[Address, Type] : Opts.VariableTypes->Globals)
      Visit(Type);
  }
  for (const HighFunc &Function : Funcs) {
    Visit(Function.ReturnType);
    for (const HighParam &Param : Function.Params)
      Visit(Param.Type);
    walkStmts(Function.Body, [&](const HighStmt &Statement) {
      forEachExprAndFilter(Statement, VisitCalls);
    });
    if (Dbg)
      if (auto Found = debugFunction(Function))
        Signature(*Found);
    // And the records its locals' debug types point to, as the locals'
    // declarations name them (a catch clause's `const Base &b`, an AArch64
    // frame's `Base *b`).
    for (const HighLocal &Local : Function.Locals)
      if (const auto Var = debugLocalAt(Function, Local.StackOff);
          Var && Var->Type)
        Visit(Var->Type);
  }
  for (const auto &[Name, Function] : DebugExternSigs)
    if (!CallTargets.count(Name) || isOwnFunctionName(Name, Funcs) ||
        calleeHeaders(Name).empty())
      Signature(Function);
  // And those of the routines whose import slots the unit reads, which it
  // declares as pointers to them (writeForwardDecls): Go's Windows syscalls
  // read `__imp_GetThreadContext` and named `_CONTEXT` undeclared.
  for (va_t Slot : ImportDataSlotReads) {
    HighExpr Query;
    Query.Kind = ExprKind::Call;
    Query.CallAddr = Slot;
    Query.CallTarget = "indirect";
    Query.IsIndirectCall = true;
    if (const auto Callee = debugCallee(Query))
      Visit(fixedCalleeFunctionType(*Callee));
  }
  // And those its objects point to.
  for (const auto &[Address, Object] : ImageObjects)
    Visit(Object.Type);
  if (!Declared.empty())
    OS << "\n";
}

const char *HighCWriter::recordTagKeyword(llvm::StringRef Name) const {
  const auto Tag = TagRecords.find(Name.str());
  if (Tag == TagRecords.end())
    return nullptr;
  return Tag->second ? "union" : "struct";
}

bool HighCWriter::spellsRecordPointer(const TypeRef &Type) const {
  if (!Type || Type->Kind != NdTypeKind::Ptr || !Type->Pointee ||
      Type->Pointee->Kind != NdTypeKind::Struct ||
      Type->Pointee->SourceName.empty())
    return false;
  // Only the program's local types leave a record the unit names without a
  // typedef; a unit without includes leaves its declarations to whoever
  // builds it.
  return !Opts.RecordDefinitions || !Opts.EmitIncludes ||
         Type->Pointee->IsEnum ||
         RecordTypedefs.count(cNamedTypeSpelling(Type->Pointee->SourceName));
}

void HighCWriter::wantRecord(const TypeRef &Record) const {
  if (WantedRecords && Record && !Record->SourceName.empty())
    WantedRecords->push_back(Record);
}

bool HighCWriter::holdsRecord(const TypeRef &Record) const {
  const std::string Name = cNamedTypeSpelling(Record->SourceName);
  // A record of a system header the unit includes is complete there, with
  // the program's members by their names (renderEmbeddedC).
  return RecordDefinitions.Records.count(Name) ||
         RecordDefinitions.HeaderRecords.count(Name);
}

bool HighCWriter::definesRecord(const TypeRef &Record) const {
  return !Opts.RecordDefinitions || !Opts.EmitIncludes ||
         (Record && !Record->SourceName.empty() && holdsRecord(Record));
}

void HighCWriter::recordSourceNames(const std::vector<HighFunc> &Funcs) {
  if (!Opts.SourceMap && !Opts.SourceNames)
    return;
  std::map<std::string, CSourceName> ByIdentifier;
  std::set<std::string> AmbiguousAddresses;
  const auto AddAddress = [&](CSourceName &Name, std::optional<va_t> Address) {
    if (!Address || AmbiguousAddresses.count(Name.Identifier))
      return;
    if (Name.Address && Name.Address != Address) {
      Name.Address.reset();
      AmbiguousAddresses.insert(Name.Identifier);
    } else
      Name.Address = Address;
  };
  auto Add = [&](CSourceName::Kind Kind, const std::string &Identifier,
                 llvm::StringRef Symbol, std::optional<va_t> Address) {
    if (Identifier.empty())
      return;
    auto [It, Inserted] = ByIdentifier.try_emplace(Identifier);
    CSourceName &Name = It->second;
    if (Inserted) {
      Name.TheKind = Kind;
      Name.Identifier = Identifier;
      Name.Symbol = Symbol.str();
      Name.Address = Address;
      return;
    }
    // One identifier for several symbols, such as an MSVC stem the MSVC rules
    // share between overloads, names none of them.
    if (Name.Symbol != Symbol)
      Name.Symbol.clear();
    AddAddress(Name, Address);
  };
  for (const HighFunc &Func : Funcs)
    if (auto It = FunctionIdentifiers.find(&Func);
        It != FunctionIdentifiers.end())
      Add(CSourceName::Kind::Function, It->second, Func.Name,
          sourceBodyOrigin(Func) ? std::nullopt
                                 : std::optional<va_t>(Func.Entry));
  for (const auto &[Source, Identifier] : ExternalSourceIdentifiers)
    Add(CSourceName::Kind::Function, Identifier, Source, std::nullopt);
  for (const auto &[Source, Identifier] : ExternalFunctionIdentifiers)
    if (!ByIdentifier.count(Identifier))
      Add(CSourceName::Kind::Function, Identifier, Source, std::nullopt);
  for (const auto &[Identifier, Source] : ReferencedFunctionSymbols)
    if (!ByIdentifier.count(Identifier))
      Add(CSourceName::Kind::Function, Identifier, Source, std::nullopt);
  for (const auto &[Address, Target] : FunctionAddressNames)
    if (const auto Alias = FunctionAddressAliases.find(Target.Symbol);
        !Target.Definition && Alias != FunctionAddressAliases.end())
      Add(CSourceName::Kind::Function, Alias->second, Target.Symbol, Address);
  if (Opts.EmitComments)
    for (const auto &[Call, Callee] : VirtualCallees)
      Add(CSourceName::Kind::Function, functionIdentifier(Callee.Symbol),
          Callee.Symbol, Callee.Function.Addr);
  // A call's printed identifier need not exist in the image's symbol table.
  // Keep the direct target alongside the spelling, including calls whose
  // debug name hides a linker veneer. Reuse the calls resolved for emission;
  // no image-wide name search is needed. Ordinal import cleanup thunks can
  // carry their call-site address instead of an import slot.
  for (const auto &[Address, Targets] : ResolvedCallTargets) {
    if (!Address)
      continue;
    for (const auto &Target : Targets) {
      if (Target.Indirect ||
          llvm::StringRef(Target.Target).starts_with(kOrdinalPrefix))
        continue;
      const auto Found = ByIdentifier.find(functionIdentifier(Target.Name));
      if (Found != ByIdentifier.end() &&
          Found->second.TheKind == CSourceName::Kind::Function)
        AddAddress(Found->second, Address);
    }
  }
  for (const auto &[Address, Object] : ImageObjects) {
    Add(CSourceName::Kind::Object, Object.Name, Object.Symbol, Address);
    if (Opts.SourceMap && Object.Type)
      for (const auto &Function : Funcs) {
        if (sourceBodyOrigin(Function))
          continue;
        SourceVariable Variable;
        Variable.Function = Function.Entry;
        Variable.Address = Address;
        Variable.Id = "global:" + std::to_string(Address);
        Variable.Name = Object.Name;
        Variable.Bytes = Object.Type->Size;
        Variable.Type = Object.Type;
        // A declared object has one width where its type is a scalar.
        Variable.Ambiguous =
            Object.Declared ? Object.Type->Kind == NdTypeKind::Array ||
                                  (Object.Type->Kind == NdTypeKind::Struct &&
                                   !Object.Type->IsEnum)
                            : !dataNameWidth(Address, Object).has_value();
        recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
      }
  }
  // Keep source type identity beside the C projection. A tag shared by two
  // template instantiations is deliberately left in C, as for colliding
  // function names; replacing either by the other would invent a layout.
  std::set<TypeRef> Seen;
  std::function<void(const TypeRef &)> AddType = [&](const TypeRef &Type) {
    if (!Type || !Seen.insert(Type).second)
      return;
    const llvm::StringRef Source = Type->SourceName;
    if (Type->Kind == NdTypeKind::Struct &&
        (Source.contains("::") || Source.contains('<')))
      Add(CSourceName::Kind::Type, cNamedTypeSpelling(Type->SourceName),
          Type->SourceName, std::nullopt);
    AddType(Type->Pointee);
    for (const TypeRef &Field : Type->FieldDisplayTypes)
      AddType(Field);
  };
  auto AddSignature = [&](const FunctionSym &Function) {
    AddType(Function.ReturnType);
    for (const auto &[Name, Type] : Function.Params)
      AddType(Type);
  };
  for (const HighFunc &Func : Funcs) {
    AddType(Func.ReturnType);
    for (const HighParam &Param : Func.Params)
      AddType(Param.Type);
    for (const HighLocal &Local : Func.Locals)
      AddType(Local.Type);
    if (Dbg)
      if (auto Function = debugFunction(Func))
        AddSignature(*Function);
  }
  for (const auto &[Identifier, Function] : DebugExternSigs)
    AddSignature(Function);
  for (const auto &[Address, Object] : ImageObjects)
    AddType(Object.Type);
  if (Opts.VariableTypes) {
    for (const auto &[Key, Type] : Opts.VariableTypes->Locals)
      AddType(Type);
    for (const auto &[Address, Type] : Opts.VariableTypes->Globals)
      AddType(Type);
  }
  std::vector<CSourceName> Names;
  Names.reserve(ByIdentifier.size());
  for (auto &[Identifier, Name] : ByIdentifier)
    Names.push_back(std::move(Name));
  if (Opts.SourceNames)
    *Opts.SourceNames = Names;
  if (Opts.SourceMap) {
    Opts.SourceMap->Names = std::move(Names);
    auto &Calls = Opts.SourceMap->VirtualCalls;
    Calls.clear();
    for (const auto &[Call, Callee] : VirtualCallees)
      if (Call->CallSiteAddr && Call->CallSiteAddr != InvalidVA)
        Calls.push_back({Callee.Caller, Call->CallSiteAddr, Callee.Table,
                         Callee.Slot, Callee.SlotOffset, Callee.Function.Addr,
                         Callee.Symbol, Callee.ReceiverType});
    llvm::sort(Calls, [](const auto &A, const auto &B) {
      return std::tie(A.Function, A.CallSite, A.Slot, A.Target, A.Table,
                      A.SlotOffset, A.ReceiverType, A.Symbol) <
             std::tie(B.Function, B.CallSite, B.Slot, B.Target, B.Table,
                      B.SlotOffset, B.ReceiverType, B.Symbol);
    });
    Calls.erase(std::unique(Calls.begin(), Calls.end()), Calls.end());
  }
}
