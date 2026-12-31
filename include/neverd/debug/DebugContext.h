//===- DebugContext.h - Debug information context ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Defines the DebugContext abstract interface for querying debug
/// information (DWARF, PDB) — function symbols, variable locations,
/// types, and source locations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_DEBUGCONTEXT_H
#define NEVERD_DEBUG_DEBUGCONTEXT_H

#include "neverd/Common.h"
#include "neverd/debug/GoMixedResultLayout.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/support/LoadProgress.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct SourceLoc {
  std::string File;
  uint32_t Line = 0;
  uint32_t Col = 0;
};

/// Source calling convention recovered from authenticated debug information.
/// This is independent of MedIR::CallingConv, which remains an ABI-recovery
/// result and must not be guessed from a pretty-print attribute.
enum class DebugCallConv : uint8_t {
  Unknown,
  Cdecl,
  Stdcall,
  Thiscall,
  Fastcall,
  /// Go's internal register ABI, which the Go compiler builds a unit's code
  /// for when its producer lists "regabi" (placeGoParameters).
  GoRegisterABI,
};

struct FunctionSym {
  std::string Name;
  /// Stated where the information gives the address this name, Analysis where
  /// it gives several, as to code a linker folded for functions of the same
  /// body: Name is then the one the code is shown as, and says not which of
  /// those functions a caller means.
  NameOrigin Origin = NameOrigin::Stated;
  va_t Addr = 0;
  uint64_t Size = 0;
  TypeRef ReturnType;
  std::vector<std::pair<std::string, TypeRef>> Params;
  /// Params names only the fixed prefix of a variadic declaration.
  bool IsVariadic = false;
  DebugCallConv CallConv = DebugCallConv::Unknown;
  /// The function takes Params as the platform's C calling convention passes
  /// them, as C, C++, Objective-C and Rust code does.  False for a language
  /// with conventions of its own, such as Go's register ABI, or one the debug
  /// information does not name, and for code the optimizer gave other
  /// parameters than the function declares (GCC's `pop.isra.0`): no C
  /// placement rules locate its parameters.
  bool PlatformConvention = true;
  /// Where each parameter enters the function, for one the debug information
  /// places in a register at the entry where the platform's convention would
  /// not: an i386 function GCC passes EAX, EDX and ECX (regparm), or clang
  /// ECX and EDX (fastcc).  Parallel to Params: an IntegerRegister location
  /// names its register, a Stack one says only that the value is in the
  /// caller's slots, and None that the information does not say.  Empty for
  /// every other function.
  std::vector<SourceABIValueLocation> ParamEntryLocations;
  /// Where a known routine's return and parameters come from when neither
  /// the debug information nor the user gives them: the type library whose
  /// prototype of the function's name gives them (windows-kernel-x64), and
  /// that prototype as the library declares it, in C.  Empty otherwise.
  std::string PrototypeLibrary;
  std::string PrototypeDeclaration;
  /// The same declaration with portable scalar spellings, retaining source
  /// qualifiers for C output that does not include the target platform SDK.
  /// Its outer cdecl/stdcall is carried by CallConv, not the spelling.
  std::string PortablePrototypeDeclaration;
  /// Parallel source cast types from that same declaration graph. These
  /// preserve nested callback pointees/qualifiers that machine types omit;
  /// they carry no additional argument-placement or register-state evidence.
  std::vector<std::string> PortableParameterTypes;
  /// The prototype comes from a selected platform header library, including
  /// Windows SDK/WDK headers that are rendered without a host header include.
  bool PrototypeFromHeader = false;
  /// The analyst provided this source signature for this exact function entry.
  bool ExplicitEntryDeclaration = false;
  /// The declaration belongs to a C library: a selected header (glibc's,
  /// bionic's, musl's, libSystem's) or a curated runtime prototype. A
  /// definition of the name in the image is a copy of the declared routine,
  /// not that routine.
  bool PrototypeFromCLibrary = false;
  /// The function never returns, as its declaration says (`_Noreturn`).
  bool NoReturn = false;
  /// The debug information of this image states how this exact function is
  /// called, and Params and ReturnType are the scalars that pass
  /// (DebugContext::resolveCallSignature), not the source's types.
  bool StatesCall = false;
  /// Where StatesCall: the one of Params whose value the function returns,
  /// whatever its declaration says. A Microsoft constructor returns its
  /// object, and a function given room for its result that room's address.
  std::optional<unsigned> ReturnedParameter;

  /// Whether the function takes Params one after the other where the
  /// platform's convention puts them, so that the position of a call's
  /// argument tells its parameter.
  bool takesParamsInOrder() const {
    return PlatformConvention && ParamEntryLocations.empty();
  }
  bool contains(va_t Address) const {
    return Address >= Addr && Address - Addr < Size;
  }
  /// Whether the function is entered at \p Address, as its declaration
  /// describes it: its entry, or an address in the part it is entered at (a
  /// PowerPC64 ELFv2 local entry).  Another part of a function in parts
  /// (GCC's `foo.cold`, which resolveFunction gives the function for) is
  /// entered by a jump, with the registers the jump leaves.  A function of no
  /// recorded extent is taken at its word.
  bool enteredAt(va_t Address) const {
    return Address == Addr || !Size || contains(Address);
  }
};

/// TPI LF_PROCEDURE / LF_MFUNCTION argument types own display arity.
/// Extra S_LOCAL IsParameter names (RAII lock homes, this-relative REGREL)
/// are locals, not call arguments.
inline bool debugParamTypeFits(const TypeRef &Have, const TypeRef &Want) {
  if (!Want || !Have)
    return true;
  return Have->Kind == Want->Kind;
}

inline std::vector<std::pair<std::string, TypeRef>>
bindDebugParamsToTpi(std::vector<std::pair<std::string, TypeRef>> Locals,
                     const std::vector<TypeRef> &TpiParams) {
  if (TpiParams.empty())
    return Locals;
  std::vector<std::pair<std::string, TypeRef>> Kept;
  size_t I = 0;
  if (!Locals.empty() && Locals[0].first == "this") {
    Kept.push_back(Locals[0]);
    I = 1;
  }
  for (const TypeRef &Want : TpiParams) {
    while (I < Locals.size() && !debugParamTypeFits(Locals[I].second, Want))
      ++I;
    if (I < Locals.size()) {
      auto Named = Locals[I++];
      if (!Named.second)
        Named.second = Want;
      Kept.push_back(std::move(Named));
    } else
      Kept.emplace_back(std::string{}, Want);
  }
  return Kept;
}

/// Authenticated, per-function return contract.  This is intentionally richer
/// than a has-value bit: heap ownership can be carried only by a pointer-
/// compatible integer ABI result, while floating-point and aggregate results
/// use different carriers and must never inherit a stale integer return value.
enum class AuthenticatedReturnKind : uint8_t {
  Unknown,
  NoValue,
  Pointer,
  Integer,
  FloatingPoint,
  Aggregate,
};

struct AuthenticatedReturnValueState {
  AuthenticatedReturnKind Kind = AuthenticatedReturnKind::Unknown;
  uint16_t Size = 0;

  bool operator==(const AuthenticatedReturnValueState &) const = default;
};

struct VariableSym {
  std::string Name;
  TypeRef Type;
  int64_t StackOffset = 0;
  bool IsParam = false;
  /// Provider type-graph index (PDB TPI TypeIndex). 0 means none.
  /// `resolveVariable` materializes Type from this; do not treat it as ABI.
  uint32_t TypeId = 0;
};

/// A fixed-address, typed data object recovered from authenticated debug
/// information.  IsBuffer is true only for an array object whose full byte
/// extent is known; non-buffer objects are retained so an equal/overlapping
/// address cannot silently borrow array capacity.
struct DataObjectSym {
  DataObjectSym() = default;
  DataObjectSym(std::string Name, va_t Addr, uint64_t Size = 0,
                bool IsBuffer = false, TypeRef Type = {})
      : Name(std::move(Name)), Addr(Addr), Size(Size), IsBuffer(IsBuffer),
        Type(std::move(Type)) {}

  std::string Name;
  va_t Addr = InvalidVA;
  uint64_t Size = 0;
  bool IsBuffer = false;
  /// A unique public data symbol names this storage at link time. A local
  /// variable with a source spelling alone does not provide this evidence.
  bool HasLinkerName = false;
  /// Source declaration of this exact object, when the provider has one.
  /// Public symbols and unknown or conflicting declarations carry no type.
  TypeRef Type;
};

enum class VariableExtentLookupStatus : uint8_t {
  NotFound,
  Unique,
  Ambiguous,
};

/// Result of an occurrence-sensitive local-object lookup.  Ambiguous is an
/// authoritative negative result: consumers must not turn it into an exact
/// extent by falling through to another coordinate system or weaker source.
struct VariableExtentLookup {
  VariableExtentLookupStatus Status = VariableExtentLookupStatus::NotFound;
  VariableSym Variable;

  static VariableExtentLookup notFound() { return {}; }
  static VariableExtentLookup unique(VariableSym V) {
    VariableExtentLookup R;
    R.Status = VariableExtentLookupStatus::Unique;
    R.Variable = std::move(V);
    return R;
  }
  static VariableExtentLookup ambiguous() {
    VariableExtentLookup R;
    R.Status = VariableExtentLookupStatus::Ambiguous;
    return R;
  }
};

struct TypeSym {
  std::string Name;
  TypeRef Type;
};

/// A pointer-to-record parameter located in a physical register at the exact
/// function entry. This is identity evidence only, never a callable ABI or a
/// license to access/replace the record. Providers must authenticate the image,
/// complete qualified record identity, byte size and concrete entry location.
struct AuthenticatedRecordParameter {
  uint64_t Register = 0;
  std::string QualifiedType;
  uint32_t ObjectBytes = 0;
};

class DebugContext {
public:
  virtual ~DebugContext() = default;

  virtual std::optional<FunctionSym> resolveFunction(va_t Addr) const = 0;
  /// The declaration of the function at \p Entry as a call of it knows it.
  /// Where a linker gave several functions that compile alike one entry,
  /// resolveFunction() describes the one of them the code is shown as; a call
  /// may be of any, and has the types that all of them name.
  virtual std::optional<FunctionSym> resolveCallee(va_t Entry) const {
    return resolveFunction(Entry);
  }
  /// The prototype of the routine named \p Name, by its C name, as the
  /// program's types declare it: a header library's for a routine another
  /// module exports, as the Windows kernel's headers declare what drivers
  /// import.  None where none declares one the decompiler can describe.
  virtual std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const {
    (void)Name;
    return std::nullopt;
  }
  /// The same no-return answer as resolvePrototype, without requiring a
  /// provider to materialize a returning routine's complete type graph.
  /// A positive answer still requires that provider's prototype validation.
  virtual bool prototypeDoesNotReturn(llvm::StringRef Name) const {
    const auto Prototype = resolvePrototype(Name);
    return Prototype && Prototype->NoReturn;
  }
  /// Public name at the exact entry.  PDB `--func` must not walk the owning
  /// module's S_LOCAL stream just to replace `sub_<va>`.
  virtual std::optional<std::string> functionName(va_t Addr) const {
    if (auto FS = resolveFunction(Addr);
        FS && FS->Addr == Addr && !FS->Name.empty())
      return FS->Name;
    return std::nullopt;
  }
  virtual std::optional<VariableSym> resolveVariable(va_t FuncAddr,
                                                     int64_t Offset) const = 0;
  /// True only when function declarations (including return kinds) are tied
  /// to the exact loaded image and were decoded by a validated type reader.
  /// Names-only PDB/MAP providers and unauthenticated split companions remain
  /// useful identity sources but must not answer semantic return questions.
  virtual bool hasAuthenticatedFunctionSignatures() const { return false; }
  /// Requests with local function declarations can bind source types even in
  /// a stripped image. This grants no machine or debug authenticity.
  virtual bool hasUserFunctionDeclarations() const { return false; }
  /// Return a declaration-quality contract for exactly one function entry.
  /// Providers must return Unknown for malformed type references, ambiguous
  /// subprogram identities, or declarations not authenticated to the loaded
  /// image.  In particular, absence is NoValue only when the source format
  /// explicitly defines a missing return-type attribute as void.
  virtual AuthenticatedReturnValueState
  resolveAuthenticatedReturnValueState(va_t) const {
    return {};
  }
  /// True only when local/global object boundaries are tied to the exact
  /// loaded image.  PDB, MAP, mismatched companions, and legacy providers are
  /// untrusted by default even when they remain useful for names and lines.
  virtual bool hasAuthenticatedObjectExtents() const { return false; }

  virtual std::vector<AuthenticatedRecordParameter>
  resolveAuthenticatedRecordParameters(va_t) const {
    return {};
  }

  /// An authenticated pointer-to-record return declaration. Its register is
  /// the ABI result carrier, not an inferred receiver or parameter location.
  virtual std::optional<AuthenticatedRecordParameter>
  resolveAuthenticatedRecordReturn(va_t) const {
    return std::nullopt;
  }

  /// Resolve the unique object containing \p Offset at one concrete machine
  /// instruction.  The returned variable retains its declared base in
  /// VariableSym::StackOffset so consumers can compute an interior pointer's
  /// remaining extent.  This legacy adapter is reachable only after a
  /// provider explicitly opts into authenticated object extents.
  virtual VariableExtentLookup resolveVariableAt(va_t FuncAddr, va_t UsePC,
                                                 int64_t Offset) const {
    (void)UsePC;
    std::optional<VariableSym> V = resolveVariable(FuncAddr, Offset);
    return V ? VariableExtentLookup::unique(std::move(*V))
             : VariableExtentLookup::notFound();
  }
  /// Resolve a variable described relative to the function's adjusted stack
  /// pointer. Most consumers use CFA-relative offsets through resolveVariable;
  /// this separate query keeps the two coordinate systems unambiguous.
  virtual std::optional<VariableSym>
  resolveStackPointerVariable(va_t, int64_t) const {
    return std::nullopt;
  }
  virtual VariableExtentLookup
  resolveStackPointerVariableAt(va_t FuncAddr, va_t UsePC,
                                int64_t Offset) const {
    (void)UsePC;
    std::optional<VariableSym> V =
        resolveStackPointerVariable(FuncAddr, Offset);
    return V ? VariableExtentLookup::unique(std::move(*V))
             : VariableExtentLookup::notFound();
  }
  /// The variable whose first byte lies \p Offset bytes from the stack
  /// pointer the function at \p Entry is entered with, wherever in the
  /// function it lives: what a decompiler, which knows a frame by that
  /// pointer, calls the object there and how far it reaches.  It answers
  /// nothing where variables disagree about the place, leaves the name empty
  /// where several of one type share it, and the type where a larger variable
  /// may begin there.
  virtual std::optional<VariableSym>
  resolveFrameVariable(va_t Entry, int64_t Offset) const {
    return resolveVariable(Entry, Offset);
  }
  /// Resolve a variable relative to the architecture's hardware frame-pointer
  /// register.  Providers must expose DW_OP_fbreg here only after proving the
  /// subprogram's frame-base expression names that register at UsePC.
  virtual VariableExtentLookup resolveFramePointerVariableAt(va_t, va_t,
                                                             int64_t) const {
    return VariableExtentLookup::notFound();
  }
  /// A whole variable held in a physical register at this instruction.
  /// Register is a NeverD register offset, not the provider's register number.
  /// Scope and location-list ranges must both cover UsePC. Conflicting
  /// declarations are ambiguous; a register piece is not a whole value.
  virtual VariableExtentLookup resolveRegisterVariableAt(va_t, va_t,
                                                         uint64_t) const {
    return VariableExtentLookup::notFound();
  }
  /// Attach display fields on a named TPI/DWARF record. Pointers peel to
  /// the pointee. No-op when the provider already filled the record or the
  /// type is not a named struct/enum. Callers that print `this->m` must
  /// invoke this before walking FieldDisplayNames; PDB pointer fields stay
  /// name-only until the pointee is completed.
  virtual void completeType(const TypeRef &) const {}
  virtual std::optional<TypeSym> resolveType(uint64_t TypeId) const = 0;
  virtual std::optional<SourceLoc> sourceLocation(va_t Addr) const = 0;

  virtual std::vector<FunctionSym> allFunctions() const = 0;
  virtual std::vector<DataObjectSym> allDataObjects() const { return {}; }
  /// A linked, read-only data storage interval containing Addr. The provider
  /// validates its image identity, bounds and absence of conflicting code or
  /// writable contributions. This does not establish a C object boundary,
  /// buffer capacity, or any pointer relocation target.
  virtual std::optional<std::pair<va_t, va_t>>
  readOnlyDataRegion(va_t Addr) const {
    return std::nullopt;
  }
  /// The data object at exactly \p Addr, with the size and the type it is
  /// declared with where the provider has them.  The default walks
  /// allDataObjects(), which may leave both out; providers that keep an
  /// uningested publics index override this so `--func` does not have to
  /// materialize every S_PUB32.
  virtual std::optional<DataObjectSym> resolveDataObject(va_t Addr) const {
    for (const DataObjectSym &Object : allDataObjects()) {
      if (Object.Addr == Addr && !Object.Name.empty())
        return Object;
    }
    return std::nullopt;
  }
  /// Where the data symbols nearest \p Addr begin: the last at or before it
  /// and the first after it.  A symbol begins an object even when unsized,
  /// so the two bound one the image does not size.  The default walks
  /// allDataObjects(); providers with an address-ordered index override it.
  virtual std::pair<std::optional<va_t>, std::optional<va_t>>
  dataSymbolsAround(va_t Addr) const {
    std::optional<va_t> Before, After;
    for (const DataObjectSym &Object : allDataObjects()) {
      if (Object.Addr <= Addr && (!Before || Object.Addr > *Before))
        Before = Object.Addr;
      else if (Object.Addr > Addr && (!After || Object.Addr < *After))
        After = Object.Addr;
    }
    return {Before, After};
  }
  /// Where the data symbol that \p Addr follows begins: the last symbol of
  /// \p Addr's section at or before it, when that symbol names data and no
  /// function.  No named function begins between the two, so the address
  /// lies in data even where nothing sizes the object, as an unnamed table
  /// after a named string does.  Providers with an address-ordered index
  /// answer it; the default knows none.
  virtual std::optional<va_t> precedingDataSymbol(va_t Addr) const {
    (void)Addr;
    return std::nullopt;
  }
  /// The last object of \p Addr's section that begins at or before it: where
  /// it begins and how many bytes its declared type takes. It answers for
  /// objects allDataObjects() lists without a size or not at all, as reading
  /// every object's type to list it would cost each load.
  virtual std::optional<std::pair<va_t, uint64_t>>
  sizedObjectBefore(va_t Addr) const {
    (void)Addr;
    return std::nullopt;
  }

  virtual bool hasInfo() const = 0;

  /// The same validated ABI and declaration origin as resolvePrototype,
  /// without requiring C declarations or scalar source spellings. Use the
  /// ordinary resolver when a consumer needs to emit source types.
  virtual std::optional<FunctionSym>
  resolvePrototypeABI(llvm::StringRef Name) const {
    return resolvePrototype(Name);
  }

  /// How the function entered at \p Entry is called, where the debug
  /// information of this image states what it takes and returns: each of
  /// Params is one scalar in the next place of the platform's convention,
  /// the object it is called on, the address of room for its result and that
  /// of a record its caller copied among them, and ReturnType what comes back
  /// in a register.  A signature says neither the names nor the types its
  /// source gives them, which resolveFunction does.  None where nothing
  /// states it, where a bound declaration (boundFunctionEntries) takes its
  /// place, and for an entry of functions that take different arguments.
  virtual std::optional<FunctionSym> resolveCallSignature(va_t Entry) const {
    (void)Entry;
    return std::nullopt;
  }

  /// How the function is called that the instruction at \p Call reaches
  /// through a pointer, where the debug information of this image states the
  /// pointer's type for the call itself, in the form of resolveCallSignature.
  /// It names no function.
  virtual std::optional<FunctionSym> resolveCallSite(va_t Call) const {
    (void)Call;
    return std::nullopt;
  }

  /// Sorted exact entries with an address-bound user or platform declaration.
  /// A name-only symbol elsewhere in the image supplies no call contract.
  virtual llvm::ArrayRef<va_t> boundFunctionEntries() const { return {}; }

  /// A provider may authenticate individual return declarations without
  /// authenticating argument signatures or object extents.
  virtual bool hasAuthenticatedReturnDeclarations() const {
    return hasAuthenticatedFunctionSignatures();
  }

  /// The Go register ABI placement of a source function at this exact entry,
  /// where authenticated type information describes one large stack result
  /// and any accompanying scalar register results.
  virtual std::optional<GoMixedResultLayout>
  resolveGoMixedResultLayout(va_t) const {
    return std::nullopt;
  }

  /// The results of a Go source function at this exact entry, where
  /// authenticated type information gives every one registers by Go's
  /// internal ABI.
  virtual std::optional<GoRegisterResults>
  resolveGoRegisterResults(va_t) const {
    return std::nullopt;
  }

  /// Calls \p Visit with the name of each variable the information gives the
  /// function entered at \p FuncAddr, its parameters among them, whether or
  /// not a lookup by place (resolveVariable) finds it. A name can come
  /// several times.
  virtual void
  forEachVariableName(va_t FuncAddr,
                      llvm::function_ref<void(llvm::StringRef)> Visit) const {
    (void)FuncAddr;
    (void)Visit;
  }

  /// The bits [first, second) each union without a name takes in \p Record,
  /// the outermost ones alone, as the definition a unit gives the record has
  /// them: a list of the members (NdType::FieldDisplayNames) does not tell
  /// which of them exclude each other.  None where no such definition is
  /// known.
  virtual std::optional<std::vector<std::pair<uint32_t, uint32_t>>>
  unnamedUnions(const TypeRef &Record) const {
    (void)Record;
    return std::nullopt;
  }
};

class NullDebugContext : public DebugContext {
public:
  std::optional<FunctionSym> resolveFunction(va_t) const override {
    return std::nullopt;
  }
  std::optional<VariableSym> resolveVariable(va_t, int64_t) const override {
    return std::nullopt;
  }
  std::optional<TypeSym> resolveType(uint64_t) const override {
    return std::nullopt;
  }
  std::optional<SourceLoc> sourceLocation(va_t) const override {
    return std::nullopt;
  }
  std::vector<FunctionSym> allFunctions() const override { return {}; }
  bool hasInfo() const override { return false; }
};

} // namespace neverd

#endif // NEVERD_DEBUG_DEBUGCONTEXT_H
