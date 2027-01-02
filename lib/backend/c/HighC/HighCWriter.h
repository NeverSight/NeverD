//===- HighCWriter.h - Internal HighIR C writer class ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal class declaration for the HighIR-to-C source writer.
/// This header is used only within the backend/c library; do not
/// install it in include/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_HIGHC_HIGHCWRITER_H
#define NEVERD_LIB_BACKEND_C_HIGHC_HIGHCWRITER_H

#include "../../AArch64OriginalMemory.h"
#include "../CFrameRecord.h"
#include "../CIdentifier.h"
#include "../COFFSEHHolds.h"
#include "../COFFSEHTransfer.h"
#include "../CSourceRecorder.h"
#include "../CValueAvailability.h"
#include "../CallArgumentConstants.h"
#include "../DebugParamBinding.h"
#include "../FloatConversion.h"
#include "../MIPS/CRecordEntry.h"
#include "../StdcallImportPops.h"
#include "../UnalignedMemory.h"
#include "../X86/Win32Cxx.h"
#include "../X86/Win32SSE2Math.h"
#include "HighCValueNames.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/pass/HighC/HighCPasses.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/GoRuntimeEntries.h"
#include "neverd/ir/high/HighPointerTypeInference.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/Go/GoInterfaceMethods.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/X86/X64DispatchFrame.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {
namespace c_stub {
enum class FaultCare : uint8_t;
}

namespace c_detail {
struct WindowsPrintfCall;
}

namespace c_stack {
#define C_STACK_TEXT(Name, Text)                                               \
  inline constexpr llvm::StringLiteral Name = Text;
#include "neverd/backend/c/render/CStackIntrinsic.def"
} // namespace c_stack

/// The attribute that spells \p CC on a declaration, empty for none.
llvm::StringRef debugCallConvAttribute(DebugCallConv CC);

/// The statement renderer's terminating call/throw decision, also used by
/// analyses of the paths that its C can execute.
bool isNoReturnCallStmt(const HighStmt &Stmt);

/// Internal writer that converts HighIR functions to C source text.
/// Split across HighCEmitter.cpp (module-level orchestration),
/// HighCFuncWriter.cpp (function rendering), HighCStmtWriter.cpp (statement
/// rendering), HighCExprWriter.cpp (general expression rendering), and
/// HighCExprBinOp.cpp (binary operator rendering).
/// An unbuffered stream that forwards to a replaceable target.  HighCWriter
/// renders a function body into a buffer first, so the declarations it prints
/// before the body can follow what the body actually names.
class RedirectableStream : public llvm::raw_ostream {
public:
  explicit RedirectableStream(llvm::raw_ostream &Target) : Target(&Target) {
    SetUnbuffered();
  }
  /// A copy, the stream of a writer copied for another thread, discards its
  /// output until redirect() gives it a target of its own.
  RedirectableStream(const RedirectableStream &) : Target(nullptr) {
    SetUnbuffered();
  }
  RedirectableStream &operator=(const RedirectableStream &) = delete;
  /// Send output to \p Next; returns the previous target.
  llvm::raw_ostream *redirect(llvm::raw_ostream *Next) {
    flush();
    std::swap(Target, Next);
    return Next;
  }

private:
  void write_impl(const char *Ptr, size_t Size) override {
    if (Target)
      Target->write(Ptr, Size);
  }
  uint64_t current_pos() const override { return Target ? Target->tell() : 0; }
  llvm::raw_ostream *Target;
};

/// Address of frame byte storage at \p Displacement from the entry SP.
std::string frameStorageAddress(int64_t Displacement);
/// The local that holds a function's frame bytes.
inline constexpr llvm::StringLiteral kFrameStorageName = "stack_storage";

/// The bytes of a pointer, and of an integer argument register, on \p A.
uint16_t pointerBytes(Arch A);
/// The class of the access that reads or writes \p Value, by its type.
inline NdAccessClass accessClassOf(const HighExpr *Value) {
  return Value && Value->Type ? Value->Type->accessClass()
                              : NdAccessClass::Unknown;
}

/// Width of the integer or address bits counted in \p Operand, or 0.
uint16_t countedBytes(const HighExpr &Operand, Arch A);

/// The bits C's builtins count a value of \p Bytes bytes in: 32 for
/// at most 4 bytes (unsigned int), 64 for 8 bytes, and 0 for any other width.
unsigned countedBits(uint16_t Bytes);

/// Whether \p E prints as integer arithmetic, whose C type follows from its
/// operands' by C's conversions rather than from the IR's type.
bool printsIntegerArithmetic(const HighExpr &E);

/// \p E prints as a C expression whose value is 0 or 1: a comparison, a
/// logical operation, or a carry or overflow test.  Its zero or sign
/// extension is that value at any width, with no view of its own byte.
bool printsTruthValue(const HighExpr &E);

/// Whether \p Addr in \p Img is data an object can hold, not code or an
/// import (HighCWriter::isImageDataAddress).
bool isImageDataAt(const BinaryImage &Img, va_t Addr);

/// The undefined data symbol of a relocatable object whose storage holds
/// \p Addr (BinaryImage::objectExternDataAt), and the offset of \p Addr into
/// it, where C reaches it through the symbol's declaration.  The object a C
/// library header declares stays the header's at its own address
/// (LibCDataObjects.def).
std::optional<std::pair<const BinaryImage::ObjectExternData *, uint64_t>>
declaredObjectExternAt(const BinaryImage &Img, va_t Addr);

/// The definitions whose calls disagree with what the calls of the unit's
/// other definitions declare of a callee they share: the record a callee
/// returns in registers, read as two words by one caller and as a word and
/// a half by another. A unit that names what it leaves out leaves each of
/// them out and is written again; any other fails at the first, as one
/// function's view does.
struct HighCDefinitionsRefused : std::exception {
  std::vector<CEmitterOptions::RefusedDefinition> Definitions;
  explicit HighCDefinitionsRefused(
      std::vector<CEmitterOptions::RefusedDefinition> Definitions)
      : Definitions(std::move(Definitions)) {}
  const char *what() const noexcept override {
    return "HighC definitions disagree on a callee they share";
  }
};

class HighCWriter {
public:
  static llvm::StringRef
  sourceConventionAttribute(SourceFunctionTypeHint::ConventionKind Convention);
  static std::string
  sourceParameterType(const SourceParameterTypeHint &Parameter,
                      llvm::StringRef Name = {}, bool DeclarationOnly = false);
  static std::optional<std::string> sourceValue(llvm::StringRef Text,
                                                const TypeRef &Carrier,
                                                const TypeRef &Source);
  HighCWriter(llvm::raw_ostream &Stream, const CEmitterOptions &Opts,
              DebugContext *Dbg, bool GuardAnalysisOnlyFunctions = true,
              const std::unordered_set<std::string_view> *SharedNames = nullptr,
              CSourceRecorder *Recorder = nullptr,
              const HighCImageDataObjects *SharedDataObjects = nullptr,
              const HighCImageFunctionSymbols *SharedFunctionSymbols = nullptr,
              const llvm::StringSet<> *SharedFunctionLinkNames = nullptr,
              const std::map<va_t, DataSymbolBinding>
                  *SharedDataSymbolBindings = nullptr,
              const PreparedPortableX87Function *PortableInterface = nullptr,
              const HighCImageNameIndex *SharedNameIndex = nullptr,
              const RelocationProvenanceIndex *SharedRelocations = nullptr)
      : OS(Stream), Opts(Opts), Dbg(Dbg),
        GuardAnalysisOnlyFunctions(GuardAnalysisOnlyFunctions),
        SharedImageFunctionNames(SharedNames), SourceRecorder(Recorder),
        SharedDataObjects(SharedDataObjects),
        SharedFunctionSymbols(SharedFunctionSymbols),
        SharedFunctionLinkNames(SharedFunctionLinkNames),
        SharedDataSymbolBindings(SharedDataSymbolBindings),
        PortableInterface(PortableInterface), SharedNameIndex(SharedNameIndex),
        SharedRelocations(SharedRelocations) {
    if (Opts.Image && itaniumCxxOnCOFF(*Opts.Image))
      this->Opts.ItaniumCxxABI = true;
  }

  //--- Module-level (HighCEmitter.cpp) ---
  void writeAll(const std::vector<HighFunc> &Funcs);
  /// Writes the definitions of \p Funcs, once writeAll has written the
  /// unit's declarations, on worker threads and in order; false, writing
  /// nothing, where they must follow one serial pass.
  bool writeFunctionsInParallel(const std::vector<HighFunc> &Funcs);
  /// Records the functions and objects the text names in the source map
  /// (HighCSourceNames.cpp).
  void recordSourceNames(const std::vector<HighFunc> &Funcs);
  /// Declares a typedef of their own name for records the signatures or
  /// frame locals point to, unless a unit identifier holds the name: a
  /// routine it calls (\p CallTargets) or defines, or an object, as glibc's
  /// stat is a function beside its struct stat.  A routine a header the
  /// unit includes declares (calleeHeaders) leaves its records to the
  /// header, whose names for them the unit does not know: bionic's
  /// pthread_mutex_t is a typedef of an unnamed record.  \p Scalars takes the
  /// names of the scalar types that the unit's declarations spell.
  void writeSourceRecordDeclarations(const std::vector<HighFunc> &Funcs,
                                     const std::set<std::string> &CallTargets,
                                     llvm::ArrayRef<TypeRef> FramePointers,
                                     std::set<std::string> &Scalars);
  /// The records the unit declares a typedef of their own name for, which
  /// it can spell by that name alone.
  std::set<std::string> RecordTypedefs;
  /// The records it declares none for because a function or an object of
  /// the unit has the name, which it spells by their tags (`struct stat`):
  /// whether each is a union.
  std::map<std::string, bool> TagRecords;
  /// The keyword the unit spells record \p Name's tag with, where it spells
  /// the record by its tag (TagRecords); none otherwise.
  const char *recordTagKeyword(llvm::StringRef Name) const;
  /// The C name of the record a type names \p Name, where the unit spells
  /// it another way than the name reads: the caller's mapping
  /// (CEmitterOptions::RecordTypeName), and the bare name of a record the
  /// unit's headers name by a typedef alone.
  std::string recordTypeName(llvm::StringRef Name) const;
  /// \p Declaration, a C library routine's as its prototype spells it, with
  /// each record the unit's headers name by a typedef alone spelled by that
  /// name: the prototype's model gives such a record a tag (`struct glob_t`),
  /// which beside <glob.h> names another type than its glob_t.
  std::string headerTypedefSpelling(llvm::StringRef Declaration) const;
  /// Whether the unit can spell \p Type, a pointer to a named record, by
  /// the record's name alone.
  bool spellsRecordPointer(const TypeRef &Type) const;
  /// Whether \p Value, printed as \p Text, is a local the unit declares as
  /// \p Type, which an assignment of it needs no conversion to.
  bool sameDeclaredLocal(const HighExpr &Value, const std::string &Text,
                         const TypeRef &Type) const;
  /// Whether the unit defines \p Record where code reads its members: the
  /// program's local types define the records a unit names
  /// (RecordDefinitions), and a record they leave out stays incomplete.
  bool definesRecord(const TypeRef &Record) const;
  /// Whether the unit has \p Record, a named record, complete: from the
  /// program's definitions or a system header it includes.
  bool holdsRecord(const TypeRef &Record) const;
  /// The records the unit asks the local types for besides those its types
  /// name: those an earlier rendering's code read members of through others
  /// (HighCEmitter::emit).
  std::vector<TypeRef> ExtraRecords;
  /// Where a rendering keeps the records its code would read members of
  /// that the unit does not define, for the next to ask for.
  std::vector<TypeRef> *WantedRecords = nullptr;
  /// Notes \p Record, which the code would read members of, for the next
  /// rendering (WantedRecords).
  void wantRecord(const TypeRef &Record) const;
  /// Asks the program's local types for the definitions of the records the
  /// unit names (CEmitterOptions::RecordDefinitions), and keeps the names
  /// they declare from the unit's own.
  void prepareRecordDefinitions(const std::vector<HighFunc> &Funcs);
  TypeRef declaredFunctionReturnType(const HighFunc &Func) const;
  /// The result a call takes from the definition this unit prints of its
  /// callee, where that definition keeps the result words the lift recovered
  /// against \p Callee, a signature not of the platform's convention
  /// (declaredFunctionReturnType); null otherwise.
  TypeRef keptDefinitionResult(const HighExpr &Call,
                               const FunctionSym &Callee) const;
  void prepareFunctionReturns(std::vector<HighFunc> &Funcs) const;
  void prepareFunctionIdentifiers(
      const std::vector<HighFunc> &Funcs,
      llvm::SmallVectorImpl<const HighExpr *> &ExternalCalls);
  void prepareExternalFunctionIdentifiers(
      const std::vector<HighFunc> &Funcs,
      llvm::ArrayRef<const HighExpr *> ExternalCalls);
  std::string functionIdentifier(const HighFunc &Func) const;
  std::string functionIdentifier(llvm::StringRef SourceName) const;
  /// The name \p Identifier has without the number that tells the overloads
  /// of one name apart: `Item_ctor` for `Item_ctor_2`.
  llvm::StringRef msvcMemberStem(llvm::StringRef Identifier) const;
  /// The Microsoft special member \p Identifier names, or null.
  const MsvcCallee *msvcMember(llvm::StringRef Identifier) const;
  /// Keep msvcMember from taking \p Identifier, made from \p Symbol, for a
  /// member that \p Symbol is not.
  void noteFunctionSymbol(llvm::StringRef Identifier,
                          llvm::StringRef Symbol) const;
  /// Also return the pointer types of memory slots the preamble must name.
  std::vector<TypeRef> collectMemoryTypes(const std::vector<HighFunc> &Funcs);
  std::optional<c_float::Conversion>
  floatToIntegerConversion(const HighExpr &E) const;
  bool MayHaveCursorBase = false;
  void collectImageObjects(const std::vector<HighFunc> &Funcs);
  /// A whole-function publication through an otherwise untyped image slot.
  /// The layout is sorted for its declaration, the writes for execution.
  struct PublishedRecord {
    const HighFunc *Function = nullptr;
    va_t Slot = 0;
    struct Field {
      uint16_t Bytes;
      const HighStmt *Store;
      const HighStmt *Read;
      std::optional<uint64_t> Link;
    };
    std::map<uint64_t, Field> Layout;
    std::vector<uint64_t> Order;
    size_t End = 0;
  };
  std::optional<PublishedRecord> Published;
  void preparePublishedRecord(const HighFunc &F);
  bool writePublishedRecord(const HighFunc &F, size_t End, int Indent);

  void writeImageObjects();
  std::map<std::pair<const HighFunc *, const HighExpr *>, std::string>
      OriginalMemoryBases;
  std::map<va_t, std::pair<AArch64OriginalMemoryStorage, std::string>>
      OriginalMemoryObjects;
  std::optional<va_t> constAddress(const HighExpr &E) const;
  std::optional<uint64_t> foldReadonlyScalar(va_t Addr, uint16_t Size) const;
  std::optional<std::string> imageObjectName(va_t Addr) const;
  std::optional<std::string> imageBackingAddress(va_t Addr) const;
  /// \p Const as an address in an image backing.  One past the end of the
  /// section its relocation names, it stays in that section's last backing
  /// even where the next section's first object starts.
  std::optional<std::string>
  ownedImageBackingAddress(const HighExpr &Const) const;
  /// The section \p Const is anchored to when its relocation names an object
  /// there and subtracts from it, leaving an address before the section
  /// (i386 `table@GOTOFF - 1`; BinaryImage::RodataAnchorSeg).
  std::optional<va_t> anchoredOwner(const HighExpr &Const) const;
  /// The address constants a walk's cursor starts at and the one a
  /// comparison holds it against, each with the object walked: the unit
  /// spells all of them as that object's address and an offset
  /// (imageBackingAddressWith), one past its end among them, not as what
  /// else is declared at those bytes or begins after them.  The comparison
  /// then holds in the unit exactly where it did in the image.
  std::map<const HighExpr *, va_t> WalkAddresses;
  /// \p Address as an address of the backing that holds \p From, its bytes
  /// or one past their end.
  std::optional<std::string> imageBackingAddressWith(va_t Address,
                                                     va_t From) const;
  /// \p Const as the address of its anchored section's first object less
  /// the distance to it, as an integer.
  std::optional<std::string> anchoredOwnerAddress(const HighExpr &Const) const;
  bool isImageDataAddress(va_t Addr) const;
  /// Whether the constant \p Const is a number that names no object of the
  /// image, whatever lies at that place: the code says so, or nothing says
  /// that it is an address where the image relocates every one it holds
  /// (relocatesItsAddresses). What a load or a store accesses is an address by
  /// its use, which addrStr() spells.
  bool isPlainNumber(const HighExpr &Const) const;
  void noteImageObject(va_t Addr, const TypeRef &Ty, bool Written,
                       bool MemoryAccess = false);
  /// Notes an object the code reaches only by its address so far.
  void noteImageAddress(va_t Addr);
  /// The name the user, the debug information or a data symbol gives the
  /// object at an address; with a symbol's, the symbol and the comment that
  /// reads it as its language spells it.
  struct ImageSymbolName {
    std::string Raw;
    std::string Symbol;
    std::string Readable;
  };
  ImageSymbolName imageSymbolName(va_t Addr) const;
  /// The listing's name for the data a relocated pointer slot at \p Slot
  /// holds the address of, as `&name`, where the slot's initializer is a
  /// number (no symbol sizes the target, so C declares no object for it).
  std::string relocatedTargetNote(va_t Slot) const;
  std::string memoryTypeName(const TypeRef &Ty) const;
  /// The type an ordinary access to \p Ty names through a pointer.
  std::string accessTypeName(const TypeRef &Ty) const;
  /// Collect the unit's call dependencies once, including without headers.
  std::set<std::string> writeIncludes(const std::vector<HighFunc> &Funcs,
                                      llvm::ArrayRef<TypeRef> FramePointers);
  void writeMemoryHelpers();
  void collectX87ContextHelper(const HighExpr &E);
  void writeX87ContextHelpers();
  std::string renderX87ContextCall(const HighExpr &E);
  void writeX64SyscallHelper();
  void writeX64WindowsSyscallHelper();
  void writeLinuxSyscallHelpers();
  void writeDarwinThreadLocalHelper();
  // X86/HighCRegistration.cpp: explicit runtime ABI inputs in the EH view.
  void writeRegistrationEntryDeclarations(const std::vector<HighFunc> &Funcs);
  std::string registrationEntryExpression(const HighExpr &E) const;
  /// The entry of the direct MSVC x86 C++ frame whose unwind map alone names
  /// \p Entry as an action, which the runtime calls with that frame's EBP;
  /// InvalidVA for any other function (X86UnwindActionParents).
  va_t x86UnwindActionParent(va_t Entry) const;
  /// Whether \p E reads the frame pointer an unwind action is entered with.
  bool isX86UnwindActionFrameEntry(const HighExpr &E) const;
  static bool preservesRegistrationMemory(const HighFunc &Func);
  /// Whether the C leaves out how \p Func links its x86 SEH registration into
  /// the list at FS:[0], which its exception metadata implies.  A function
  /// another platform's tables describe, as an ELF function's DWARF FDE does,
  /// has none (exceptionEncodingIsOutsideWindows).
  static bool hidesRegistrationMemory(const HighFunc &Func);
  /// Finds the statements used only to maintain the registration of \p Func.
  void collectRegistrationStatements(const HighFunc &Func);
  /// Whether \p Stmt only links the function's registration into the list at
  /// FS:[0] or takes it out again, so that the C leaves it out.
  bool isRegistrationMaintenance(const HighStmt &Stmt) const;
  /// Use the same segmented-read spelling for declarations and expressions.
  bool useMsvcSegmentedRead(const TypeRef &Ty) const;
  bool isEmbeddedRegistrationCallback(const HighStmt &Stmt, size_t I) const;
  bool isEmbeddedWindowsCallback(const HighStmt &Stmt, size_t I) const;
  void writeEmbeddedNativeCallbacks(const HighStmt &Stmt, int Indent);
  bool writeRegistrationCleanup(const HighStmt &Stmt, size_t I, int Indent);
  /// Whether cleanup clause \p I is a PE32 relay writeRegistrationCleanup
  /// prints as its native action.
  bool isNativeRegistrationCleanup(const HighStmt &Stmt, size_t I) const;
  unsigned NativeExceptionRegionNumber = 0;
  struct MemoryLoadDestination {
    std::string Name;
    bool Written = false;
    /// A same-width integer view requested by the consumer of a raw load.
    TypeRef IntegerView;
  };
  /// \p Text, an expression printed as a statement of its own.
  static std::string statementText(std::string Text);
  enum class MemoryTarget { Raw, Image, AbsoluteZero };
  MemoryTarget storeTarget(const HighExpr &Address,
                           NdMemoryAddressSpace Space) const;
  std::string memoryLoadExpr(
      const TypeRef &Ty, llvm::StringRef Addr,
      NdMemoryOrdering MemoryOrdering = NdMemoryOrdering::None,
      NdMemoryAddressSpace MemoryAddressSpace = NdMemoryAddressSpace::Default,
      MemoryTarget Target = MemoryTarget::Raw,
      MemoryLoadDestination *Destination = nullptr,
      std::optional<uint64_t> ConstantOffset = std::nullopt);
  std::string memoryStoreExpr(
      const TypeRef &Ty, llvm::StringRef Addr, llvm::StringRef Val,
      NdMemoryOrdering MemoryOrdering = NdMemoryOrdering::None,
      NdMemoryAddressSpace MemoryAddressSpace = NdMemoryAddressSpace::Default,
      MemoryTarget Target = MemoryTarget::Raw);
  std::string memoryTemporary(llvm::StringRef Type, llvm::StringRef Base);
  void writeMemoryStore(const TypeRef &Ty, llvm::StringRef Addr,
                        llvm::StringRef Val, NdMemoryOrdering Ordering,
                        NdMemoryAddressSpace AddressSpace, MemoryTarget Target,
                        int Indent);
  std::string atomicExchangeExpr(const TypeRef &Ty, llvm::StringRef Addr,
                                 llvm::StringRef Val,
                                 NdMemoryOrdering MemoryOrdering,
                                 NdMemoryAddressSpace MemoryAddressSpace) const;
  std::string atomicFetchAddExpr(const TypeRef &Ty, llvm::StringRef Addr,
                                 llvm::StringRef Val,
                                 NdMemoryOrdering MemoryOrdering,
                                 NdMemoryAddressSpace MemoryAddressSpace) const;
  std::string atomicCompareExchangeExpr(const TypeRef &Ty, llvm::StringRef Addr,
                                        llvm::StringRef Expected,
                                        llvm::StringRef Desired,
                                        NdMemoryOrdering MemoryOrdering,
                                        NdMemoryAddressSpace MemoryAddressSpace,
                                        bool SuccessOnly) const;
  void writeForwardDecls(const std::vector<HighFunc> &Funcs,
                         std::set<std::string> CallTargets);
  void collectCallTargets(const std::vector<HighStmt> &Stmts,
                          std::set<std::string> &Targets);
  void collectCallTargetsExpr(const HighExpr &Expr,
                              std::set<std::string> &Targets);

  //--- Function rendering (HighCFuncWriter.cpp) ---
  bool isAnalysisOnlyFunction(const HighFunc &Func) const;
  void writeFunction(const HighFunc &Func);
  void writeAnalysisOnlyFunction(const HighFunc &Func);
  void writeFunctionProjection(const HighFunc &Func);
  void renderFunctionProjection(const HighFunc &Func);
  /// What C shows \p Func returning: nothing, or the type its declaration
  /// gives, else its recovered return type.
  struct PrintedReturn {
    bool Void = false;
    TypeRef Type;
  };
  PrintedReturn printedReturn(const HighFunc &Func) const;
  void runAnalysisPasses(const HighFunc &Func);
  void collectLabelTargets(const HighFunc &Func);
  void writeExceptionAnnotation(const HighFunc &Func);
  void writeSEHScopeAnnotation(const HighFunc &Func, int Indent = 0);
  void writeCxxScopeAnnotation(const HighFunc &Func, int Indent = 0);
  void writeRegistrationAnnotation(const HighFunc &Func, int Indent = 0);
  void emitLocalDecls(const HighFunc &Func,
                      const std::set<std::string> &ParamNames);
  /// Finds the names that hold one address of the frame wherever they are read
  /// (FrameAliases), and those that hold several (AmbiguousFrameAliases).
  void collectFrameAliases(const HighFunc &Func);
  void collectNamedFrameSlots(const HighFunc &Func);
  void invalidateJoinPhiFrameAliases(const HighFunc &Func);
  /// The statements that assign each variable, by its name.
  std::map<std::string, std::vector<const HighStmt *>>
  definitionsByName(const HighFunc &Func) const;
  /// The variables \p Func reads, by name, each with the type of the accesses
  /// it is the address of. None where it is read otherwise as well, or for
  /// accesses of two sizes.
  std::map<std::string, TypeRef> accessedTypes(const HighFunc &Func) const;
  /// Each variable \p Stmt reads, also for an address it stores to.
  void forEachNameRead(const HighStmt &Stmt,
                       llvm::function_ref<void(std::string)> Fn) const;
  /// The variables that the statements for which \p Prints holds read, and
  /// those that the \p Definitions of such variables read: a definition that
  /// prints nothing itself may print where its variable is read.
  std::set<std::string> namesRead(
      const HighFunc &Func,
      const std::map<std::string, std::vector<const HighStmt *>> &Definitions,
      llvm::function_ref<bool(const HighStmt &)> Prints) const;
  /// How many parameters \p Func's definition prints: its HighIR ones
  /// (emittedParamIndices), then the declared ones its code never reads
  /// (unreadDeclaredParams).
  size_t emittedParamCount(const HighFunc &Func) const;
  std::vector<size_t> emittedParamIndices(const HighFunc &Func) const;
  std::set<int> readParamIndices(const HighFunc &Func) const;
  /// The parameters of \p Func's placed signature, by their indices in it,
  /// that come after every one a HighIR parameter binds and that its code
  /// never reads, such as a system call stub's stack arguments its
  /// dispatcher takes: the definition prints them after its HighIR ones, as
  /// its callers pass them.  Only integers and pointers after integers and
  /// pointers, which take the next slots in every convention; none where a
  /// HighIR parameter the signature does not name is printed.
  std::vector<size_t> unreadDeclaredParams(const HighFunc &Func) const;

  //--- Statement rendering (HighCStmtWriter.cpp) ---
  void writeStmt(const HighStmt &Stmt, int Indent, va_t Next = 0);
  /// A comparison against the thread guard with just the library failure
  /// call on mismatch. Consume the following call when success returns.
  bool tryWriteStackCheck(llvm::ArrayRef<HighStmt> Stmts, size_t &I,
                          int Indent);
  /// The control statement joined by the function's last return, if any.
  const HighStmt *finalJoinControl(llvm::ArrayRef<HighStmt> Body) const;
  /// Print a terminal choice's result where each arm produces it.
  bool tryWriteFinalChoice(const HighStmt &Choice, const HighStmt &Ret,
                           int Indent, const HighStmt *Check = nullptr);
  /// Print the parts of \p E that do something, whose value nothing uses.
  void writeActingParts(const HighExpr &E, int Indent);
  void writeMappedStmt(const HighStmt &Stmt, llvm::function_ref<void()> Write);
  void writeObserved(const HighStmt &Stmt, llvm::function_ref<void()> Write);
  void writeStmtImpl(const HighStmt &Stmt, int Indent, va_t Next);
  /// One `__try` statement with its `__except` or `__finally`.
  void writeSEHTry(const HighStmt &Stmt, int Indent,
                   const HighStmt *Success = nullptr);
  bool tryWriteSEHReturn(size_t &Index, int Indent);
  void writeCxxThrowExpr(const HighStmt &Stmt, const HighExpr &ThrowCall);
  bool cxxThrowUsesRuntimeCall(const HighExpr &ThrowCall) const;
  TypeRef cxxScalarThrowType(const HighExpr &ThrowCall) const;
  void writeCExceptionRegion(const HighStmt &Stmt, int Indent);
  std::string sehFilterName(const HighEHClause &Clause);
  /// The function at \p Entry in the form a call of it follows: one the unit
  /// defines, else one of CEmitterOptions::KnownCallees.
  const HighFunc *calleeFormAt(va_t Entry) const;
  std::optional<int64_t> sehFilterFrameOffset(const HighEHClause &Clause) const;
  /// An out-of-line filter or termination handler reads the original layout.
  bool sehCallbackReadsFrame(const HighStmt &Stmt) const;
  bool sehCallbackReadsFrame(const HighFunc &Func) const;
  /// Whether the filter of \p Clause, a function of the unit, takes more than
  /// its call can pass: the frame of a function whose storage does not stand
  /// for it.
  bool sehFilterLacksFrame(const HighEHClause &Clause) const;
  std::string sehFilterCallText(const HighEHClause &Clause);
  void writeUnstructuredSEHRegion(const HighStmt &Stmt, int Indent);
  /// The blocks the exception runtime enters for except clauses \p Entries of
  /// an unstructured region: each runs its handler's entry copies, then jumps
  /// to the handler's label.  Ordinary flow skips them.
  void writeSEHHandlerEntries(const HighStmt &Stmt,
                              llvm::ArrayRef<size_t> Entries, int Indent);
  /// A C++ `try` around the body \p WriteBody prints at the indent it is
  /// given, then its handlers.  A cleanup clause is an object's unwind
  /// action, which standard C++ spells as `catch (...)` that runs it and
  /// rethrows.  Next to typed handlers it is a try of its own inside them:
  /// the object is destroyed before a handler runs.
  void writeCxxTry(const HighStmt &Try, int Indent,
                   llvm::function_ref<void(int)> WriteBody);
  /// The unwind actions of cleanup clauses \p Cleanups, deepest object
  /// first, then the rethrow that continues the unwind.
  void writeCxxCleanupHandler(const HighStmt &Try,
                              llvm::ArrayRef<size_t> Cleanups, int Indent);
  /// Whether every clause of the Itanium region \p Stmt has the body
  /// attachItaniumHandlerBodies gave it from the landing pad.
  static bool hasItaniumHandlerBodies(const HighStmt &Stmt);
  /// The catch parameter of the Itanium handler being written and whether it
  /// is a pointer: the object `__cxa_begin_catch` hands the handler is its
  /// address, or for a caught pointer its value.
  std::optional<std::pair<std::string, bool>> ItaniumCatchParameter;
  /// Landing pads no clause names: their labels say the unwinder enters
  /// them, since nothing in the C jumps there.
  std::set<va_t> LandingPadLabels;
  /// The C view of a function whose landing pads follow
  /// __gxx_personality_v0 states their entry: each call that may unwind
  /// into one calls through neverd_eh_invoke (HighCItaniumExceptions.cpp).
  bool lowersItaniumExceptions(const HighFunc &Func) const;
  /// Why the explicit C of a function with C++, C or Rust landing pads
  /// cannot enter them (cExceptionSupportGap): its readable form is then
  /// analysis-only. Empty where they lower or it has none.
  std::string itaniumSupportGap(const HighFunc &Func) const;
  /// The C view of a function whose Microsoft C++ tables (FH3 or FH4) state
  /// its try blocks and unwind actions by state: each call in a state calls
  /// through neverd_eh_msvc_invoke (COFF/HighCMsvcExceptions.cpp). The calls
  /// share the thunks and records of ItaniumInvokes.
  bool lowersMsvcExceptions(const HighFunc &Func) const;
  /// Before the declarations: notes the functions the unit's Microsoft
  /// tables and throws name, and the throws whose ThrowInfo the C states
  /// again with addresses, whose copies of the image's records then go.
  void collectMsvcExceptionReferences(const std::vector<HighFunc> &Funcs);
  /// Finds the calls the tables cover, with their states and the
  /// continuations a catch of theirs returns; refuses the function when one
  /// cannot be stated.
  void collectMsvcInvokes(const HighFunc &Func);
  /// The interface, the function's tables and the descriptors of its
  /// throws, written before the function.
  void writeMsvcSupport(const HighFunc &Func);
  /// \p Stmt's call through neverd_eh_msvc_invoke, with its record named
  /// neverd_eh_call, and the jump to the continuation a catch returns.
  void writeMsvcInvokeCall(const HighStmt &Stmt, const std::string &Thunk,
                           int Indent);
  struct MsvcInvoke {
    int32_t State = -1;
    std::vector<va_t> Continuations;
  };
  std::map<const HighStmt *, MsvcInvoke> MsvcInvokes;
  /// The identifier the function's tables print under, once a call they
  /// cover is found.
  std::string MsvcFunctionTable;
  /// The calls of setjmp in another state than the floor, which
  /// neverd_eh_msvc_setjmp makes, by their place in the function's table of
  /// them; and the states.
  std::map<const HighExpr *, size_t> MsvcSetjmps;
  std::vector<int32_t> MsvcSetjmpStates;
  /// \p E, one of them, as it prints.
  std::string msvcSetjmpText(const HighExpr &E, size_t Place);
  /// How far below the entry stack pointer the function's establisher frame
  /// lies, and that address in the C frame, as the invokes pass it.
  uint64_t MsvcEstablisherBytes = 0;
  std::string MsvcEstablisherFrame;
  /// The state below which another invoke unwinds the function: -1, or in a
  /// catch funclet, the state its catch block runs in.
  int32_t MsvcFloor = -1;
  bool MsvcCatchFunclet = false;
  /// The catch funclet's parameter that holds its parent's frame.
  int MsvcFrameParam = -1;
  /// The ThrowInfo each of the unit's throw operands names, and what the
  /// records there state.
  std::map<const HighExpr *, va_t> MsvcThrowOperands;
  std::map<va_t, coff_loader::X64ThrowInfo> MsvcThrowInfos;
  /// The image's symbols of the functions those name outside the unit.
  std::map<va_t, std::string> MsvcFunctionSymbols;
  /// Catch blocks named by the tables emitted in this unit, including
  /// FH4 funclets with no exception metadata of their own.
  std::set<va_t> MsvcCatchBlocks;
  /// Why the tables of a function have no executable C form, for those that
  /// keep their readable form (collectMsvcExceptionReferences).
  std::map<const HighFunc *, std::string> MsvcRefusals;
  /// collectMsvcInvokes' work: the calls in states, with \p Record; without,
  /// only whether the C can state them (refuses otherwise).
  void planMsvcInvokes(const HighFunc &Func, bool Record);
  /// The image's symbol of the function at \p Address, or empty.
  std::string imageFunctionSymbol(va_t Address);
  /// The descriptor of \p ThrowInfo the current function's C states.
  std::string msvcThrowDescriptor(va_t ThrowInfo) const;
  /// The continuations the printed invokes jump to, which must print labels,
  /// and whether the function's C calls into the support library.
  std::set<va_t> MsvcContinuationJumps;
  bool MsvcSupportWritten = false;
  /// Finds those calls, the statements whose values they are, and the pads
  /// they enter; refuses the function when one cannot be stated.
  void collectItaniumInvokes(const HighFunc &Func);
  /// The pad descriptors or the Microsoft tables, and the thunk and argument
  /// record of each call, written before the function.
  void writeItaniumSupport(const HighFunc &Func);
  /// The Go routines of the support library, declared before a function
  /// whose C calls them (HighCGoSupport.cpp), and whether it does.
  void writeGoSupport(const HighFunc &Func);
  bool GoSupportWritten = false;
  /// Whether the unit's C states the Go runtime's effects through the
  /// support library's Go routines: a plain C unit of an x86-64 Go image of
  /// the register ABI (HighCGoSupport.cpp).
  bool statesGoRuntime() const;
  /// Whether the unit reads the same original loaded image storage as
  /// LLVM C. Its provider supplies one byte array spanning the segments.
  bool readsOriginalImageStorage() const;
  /// Selected Rust functions share trait-object vtables and mutable statics.
  bool readsRustOriginalImageStorage() const;
  struct OriginalImage {
    va_t Base = 0;
    va_t End = 0;
    std::string Name;
  };
  std::optional<OriginalImage> OriginalImageStorage;
  void addOriginalImageStorage();
  /// The static Go closures the unit's addresses name
  /// (goStaticClosureFunction), by address: the function each calls, and the
  /// word holding the translated function the unit gives it.
  struct GoStaticClosure {
    va_t Function = 0;
    std::string Name;
  };
  std::map<va_t, GoStaticClosure> GoStaticClosures;
  void collectGoStaticClosures(const std::vector<HighFunc> &Funcs);
  void writeGoStaticClosures();
  /// Whether the C lowers \p Func's Go defer, panic and recover flow
  /// (HighFunc::GoSource) through the support library.
  bool lowersGoExceptions(const HighFunc &Func) const;
  /// Plans each function's lowering before any is written: one whose flow
  /// has no C form keeps its readable form, saying why (GoRefusals).
  void collectGoExceptionReferences(const std::vector<HighFunc> &Funcs);
  std::map<const HighFunc *, std::string> GoRefusals;
  /// How the C lowers one function's flow.
  struct GoLowering {
    /// The statements that call a runtime entry, and which.
    std::map<const HighStmt *, GoSupportCall> Calls;
    /// A wrapper's statements that call a function it hands its claim to.
    std::set<const HighStmt *> Wrapped;
    /// The statements of the deferreturn path a recovery jumps to: from
    /// PathAt in Path on to its return.
    const std::vector<HighStmt> *Path = nullptr;
    size_t PathAt = 0;
  };
  /// \p Func's lowering; throws std::invalid_argument where its flow has no
  /// C form.
  GoLowering planGoLowering(const HighFunc &Func) const;
  /// The lowering of the function being written.
  std::optional<GoLowering> GoLowered;
  /// The activation and claim the function starts on entry, before its
  /// body: the entry stack pointer lies \p FrameBaseOffset bytes into its
  /// frame storage, where it declares one.
  void writeGoEntry(const HighFunc &Func,
                    std::optional<uint64_t> FrameBaseOffset);
  /// Refuses \p Func where a value its deferreturn path reads of the body
  /// prints as a local rather than an address of its frame storage, which
  /// the setjmp a recovery returns from keeps: once the frame projection is
  /// settled.
  void checkGoRecoveryPath(const HighFunc &Func);
  /// \p Stmt through the support library, when it calls a runtime entry or
  /// is a wrapper's call.
  bool writeGoStatement(const HighStmt &Stmt, int Indent);
  /// The activation's end, before a return.
  void writeGoLeave(int Indent);
  void writeItaniumPads(const HighFunc &Func);
  void writeBridgeThunks(const HighFunc &Func);
  /// \p Stmt's call through neverd_eh_invoke, when it is one of them.
  bool writeItaniumInvoke(const HighStmt &Stmt, int Indent, va_t Next);
  /// The call \p S makes as its value, read through an integer view or not.
  const HighExpr *itaniumStatementCall(const HighStmt &S) const;
  /// Whether \p E is a compiler builtin that names a part of the function's
  /// own frame: no code calls it, and it raises nothing.
  static bool namesOwnFrame(const HighExpr &E);
  struct ItaniumClause {
    std::string Symbol;
    int64_t Filter = 0;
    /// NEVERD_EH_CATCH, or a Rust pad's NEVERD_EH_FILTER.
    int Kind = 1;
    bool operator==(const ItaniumClause &) const = default;
  };
  struct ItaniumPad {
    std::string Name;
    va_t Landing = 0;
    bool Cleanup = false;
    std::vector<ItaniumClause> Clauses;
  };
  // One set of bridge outputs for calls with the same failure edge.
  struct ItaniumLanding {
    // No status variable when success returns before the pad.
    std::string Status, Object, Selector;
  };
  ItaniumLanding writeItaniumLandingVariables(int Indent, bool Returns);
  void writeItaniumLandingValues(int Indent, llvm::StringRef Object,
                                 llvm::StringRef Selector);
  // The normal path ends just before a pad, or a break already
  // reaches it. Print the original statements, not copies of them.
  struct ItaniumExit {
    const std::vector<HighStmt> &Statements;
    size_t Begin, End;
    // A successful call can skip a terminal cleanup. An unsuccessful
    // call can leave a whole group of calls for their common cleanup.
    // Just before the common failure test only a result needs
    // protection: a call with no result has nothing left to skip.
    enum BreakEdge : uint8_t {
      Neither,
      OnFailure,
      OnSuccess,
      BeforeResult
    } Leave;
    bool Printed = false;
    const ItaniumLanding *Shared = nullptr;
  };
  struct ItaniumInvoke {
    std::string Thunk;
    std::string Pad;
    va_t Landing = 0;
    /// Only the grouping of distant failure transfers uses this key.
    /// Landing and Pad remain the entries for this particular call.
    va_t RunTarget = 0;
    /// An operand the argument record carries: the call's operand at
    /// \p Index (an indirect target at the operand count), in \p Field of
    /// type \p Type.
    struct Operand {
      size_t Index = 0;
      std::string Field;
      TypeRef Type;
    };
    std::vector<Operand> Operands;
    /// The type of the call's value its statement assigns, if it assigns it.
    TypeRef Result;
    ItaniumExit *NormalExit = nullptr;
    // A record can use its arm's braces if its names cannot shadow
    // another record there. The last can keep the fixed local names.
    enum class Scope { Own, Named, Last };
    Scope RecordScope = Scope::Own;
  };
  std::map<const HighStmt *, ItaniumInvoke> ItaniumInvokes;
  // A private edge to shared cleanup can carry scalar copies.
  // The detached original disappears only after the bridge prints it.
  struct ItaniumRelay {
    llvm::ArrayRef<HighStmt> Body;
    size_t Calls = 0;
    bool Printed = false;
  };
  std::map<va_t, ItaniumRelay> ItaniumRelays;
  std::vector<ItaniumPad> ItaniumPads;
  std::set<const HighStmt *> ItaniumInvokesPrinted;
  /// The instructions of those calls, and the first of them rendered other
  /// than by its thunk: a call that would hide how its pad is entered.
  std::set<va_t> ItaniumCallSites;
  std::optional<va_t> ItaniumCallOutsideBridge;
  bool RenderingItaniumThunk = false;
  /// Whether the function's pads resume an unwind through the support
  /// library (cExceptionResumeRoutine), as on ARM's EHABI.
  bool ItaniumResumesThroughSupport = false;
  /// The variables the pads read the exception and the selector from.
  std::optional<MedVar> ItaniumException, ItaniumSelector;
  /// What a thunk's call reads in place of its operands, by variable id.
  std::map<int, std::string> SubstitutedVarNames;
  /// Names for unique, materialized record views, scoped to this function.
  std::map<int, std::string> RecordViewNames;
  /// The temporary read by a counting loop, by id and SSA version.
  std::map<std::pair<int, int>, std::string> LoopIndexNames;
  /// Catch continuations no try falls into: their labels say the runtime
  /// resumes there, since nothing in the C jumps there either.
  std::set<va_t> CatchContinuationLabels;
  /// Prints the statements from \p First up to \p End, where they stand: what
  /// the writer knows of a statement it knows by its address, so no caller
  /// prints a copy of one. Only the complete function body can leave a
  /// void return to be printed by its closing brace.
  const HighStmt *writeStmts(const std::vector<HighStmt> &Stmts, int Indent,
                             size_t End = static_cast<size_t>(-1),
                             size_t First = 0);
  void collectItaniumLoopExits(size_t Index,
                               llvm::SmallVectorImpl<ItaniumInvoke *> &Calls);
  void collectItaniumRunTargets();
  bool tryWriteItaniumRelay(va_t Target, size_t Calls, int Indent);
  bool tryWriteItaniumRetry(size_t &Index, int Indent);
  bool tryWriteItaniumExit(const std::vector<HighStmt> &Body, size_t &Index,
                           size_t End, int Indent, size_t &NextGroup);
  bool tryWriteItaniumRun(const std::vector<HighStmt> &Body, size_t &Index,
                          size_t End, int Indent);
  enum class ItaniumRun : uint8_t { Sequence, Returns, Choice };
  void writeItaniumRun(llvm::ArrayRef<ItaniumInvoke *> Run, int Indent,
                       va_t Target, ItaniumRun Kind,
                       llvm::function_ref<void()> Write);
  bool tryWriteCursorForLoop(const std::vector<HighStmt> &Stmts, size_t I,
                             size_t End, int Indent, size_t &Last);
  /// \p FreshEntry starts from no proved flag. A handler did not run the
  /// assignments of the protected body.
  void writeStmtsIsolated(const std::vector<HighStmt> &Stmts, int Indent,
                          bool FreshEntry = false,
                          size_t End = static_cast<size_t>(-1));
  void writeBracedBody(const std::vector<HighStmt> &Stmts, int Indent);
  void writeTryBody(const std::vector<HighStmt> &Stmts, int Indent,
                    bool FreshEntry = false);
  /// Handler bodies printed outside writeStmtsIsolated. Facts from the
  /// protected body do not reach them, and their assignments do not leak out.
  void writeStmtsUnproved(const std::vector<HighStmt> &Stmts, int Indent);
  void writeTryBodyUnisolated(const std::vector<HighStmt> &Stmts, int Indent);
  bool isCompilerEHStore(const HighStmt &Stmt, const HighExpr &Val) const;
  void emitIndent(int Indent);
  /// Emit a possibly multi-line rendered statement, indenting every line.
  void emitRenderedStatement(int Indent, llvm::StringRef Text);
  void collectGotoTargets(const std::vector<HighStmt> &Stmts,
                          bool TryBody = false);
  /// True when a printed goto may name \p Addr: some goto of the function
  /// targets it, or a handler clause jumps there.
  bool isLabelAddress(va_t Addr) const;
  /// A try body's trailing goto that lands where the try falls through, so
  /// it is not printed.
  bool isFallthroughTryExit(const HighStmt &Stmt) const;
  /// Addresses control reaches by falling off Stmts[Index]; the end of the
  /// list reaches \p Continuation.
  std::vector<va_t>
  fallthroughAddresses(const std::vector<HighStmt> &Stmts, size_t Index,
                       const std::vector<va_t> &Continuation) const;
  void decideTryExits(const std::vector<HighStmt> &Stmts,
                      const std::vector<va_t> &Continuation,
                      std::set<std::pair<va_t, va_t>> &Kept);
  /// Find where the jumps of \p Func that leave a `__try` land in code Clang
  /// would keep in that `__try` (SEHLandings, SEHLandingsBehind).
  void planSEHStates(const HighFunc &Func);
  static std::string sehTestLabel(unsigned Number);
  /// The body of the loop \p Loop, whose head or test a `continue` in it goes
  /// on with.
  void writeLoopBody(const HighStmt &Loop, int Indent);
  /// Where the try \p Stmt, whose clause bodies are all empty, splits at a
  /// jump into its protected body: it prints as consecutive tries.
  std::optional<size_t> sehTrySplitPoint(const HighStmt &Stmt) const;
  /// Find the empty __except arms of \p Func that resume where their try
  /// falls through (FallthroughExceptArms); every other one jumps to its
  /// handler, whose label it registers.
  void decideExceptArms(const HighFunc &Func);
  /// Labels where the try Stmts[Index] falls through that print right after
  /// it: no statement printed earlier, the try included, starts them.
  std::vector<va_t> tryLeaveTargets(const std::vector<HighStmt> &Stmts,
                                    size_t Index) const;

  //--- Expression rendering (HighCExprWriter.cpp) ---
  std::string exprStr(const HighExpr &Expr, int ParentPrec = 0,
                      MemoryLoadDestination *Destination = nullptr,
                      bool InInitializer = false);
  std::string exprStrImpl(const HighExpr &Expr, int ParentPrec,
                          MemoryLoadDestination *Destination,
                          bool InInitializer);
  /// Operands of the integer operator being printed. A string literal among
  /// them is an array in C and prints as its integer address instead.
  std::set<const HighExpr *> LiteralAddressOperands;
  /// Operands of an integer-only C operator (bitwise, shift, multiply,
  /// divide): a frame slot address among them is printed as an integer.
  std::set<const HighExpr *> IntegerViewOperands;
  /// Call arguments whose parameter takes a pointer: a string object (its
  /// array, or a pointer to one) prints there as the pointer it is in C, and
  /// elsewhere as the integer the machine holds.
  std::set<const HighExpr *> PointerArgumentOperands;
  /// Address used by a load/store/atomic. Peels integer views and prints
  /// `base + imm` without sanitizer wrap. Value uses of the same add still
  /// wrap. Segmented offsets disable image backing projection to stay numeric.
  std::string addrStr(const HighExpr &Expr, int ParentPrec = 0,
                      bool ProjectImageBacking = true);
  /// The address of an actual memory access, as distinct from a value
  /// passed to another function or used in pointer arithmetic.
  std::string
  memoryAddress(const HighExpr &Expr,
                NdMemoryAddressSpace Space = NdMemoryAddressSpace::Default);
  std::string addressText(const HighExpr &Expr, int ParentPrec,
                          bool ProjectImageBacking, bool Dereferenced);
  /// Whether the object the unit defines at \p Addr holds more than the
  /// string \p Literal its first bytes spell, which is then no string: a
  /// vector constant whose first lane is 9 is no L"\t".  A sized object
  /// that holds a string's bytes is the string itself, as
  /// imageStringLiteral asks of a symbol.
  bool objectOutgrowsLiteral(va_t Addr, llvm::StringRef Literal) const;
  /// \p Addr inside a narrow string stringLiteral() spells from its start, as
  /// that literal and the byte offset into it, `("text" + 7)`, when every
  /// access at \p Addr stays within the literal's array.
  std::optional<std::string> literalInterior(va_t Addr) const;
  std::string renderUnaryOp(const HighExpr &E, int ParentPrec);
  /// The name a call's target goes by, resolved once for each call address,
  /// indirection and stated target, all it reads of a call: the image and
  /// the debug information do not change while a unit is written.
  std::string resolvedCallTarget(const HighExpr &E) const;
  std::string resolveCallTarget(const HighExpr &E) const;
  /// The name the image lists the function at \p Addr under
  /// (BinaryImage::getFunctionNameAt), looked up once per address: the image
  /// does not change while a unit is written, and each lookup scans every
  /// export and symbol it holds.
  const std::string &imageFunctionNameAt(va_t Addr) const;
  /// Whether this definition supplies the image symbol requested by the
  /// caller. A standalone one-body unit can also infer its own entry.
  bool linksSelectedDefinition(va_t Entry) const {
    return Opts.LinkDefinitionsByImageSymbol &&
           (!Opts.WholeProgram && Opts.PrecallEntry != InvalidVA
                ? Entry == Opts.PrecallEntry
                : DefinedFunctionsByAddress.size() == 1);
  }
  /// A selected Win64 C unit includes local copies of its handlers and
  /// unwind actions. Two separately emitted parents can use the same action.
  bool isLocalWin64Definition(va_t Entry) const {
    return Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::COFF &&
           !Opts.WholeProgram && Opts.LinkDefinitionsByImageSymbol &&
           Opts.PrecallEntry != InvalidVA && Entry != Opts.PrecallEntry;
  }
  /// BinaryImage::findSymbolAt(\p Addr), from the emitter's index of the
  /// image where it prepared one.
  const Symbol *imageSymbolAt(va_t Addr) const;
  const Symbol *imageStorageSymbolAt(va_t Addr) const;
  /// The C identifier a direct call names; see HighCExprWriter.cpp.
  std::string callIdentifier(const HighExpr &E) const;
  std::string computeCallIdentifier(const HighExpr &E) const;
  /// The C name of the import slot call \p E goes through, itself or by the
  /// stub that jumps through it: a function pointer (`__imp_calloc`), or
  /// empty when it calls no import or the format names no slot.
  std::string importSlotIdentifier(const HighExpr &E) const;
  /// The identifier of the import slot at \p Addr when \p Addr is an
  /// import's own slot in the import address table, not a stub that jumps
  /// through it; empty otherwise.
  std::string importDataSlotIdentifier(va_t Addr) const;
  /// importSlotIdentifier's answers, by call address: the image does not
  /// change while a unit is written.
  mutable std::unordered_map<va_t, std::string> ImportSlotIdentifierAt;
  /// An i386 slot is a variable. Its stdcall pointer type does not decorate
  /// the variable's name, so its declaration needs the actual link symbol.
  mutable std::unordered_map<std::string, std::string> StdcallSlotSymbols;
  /// The physical dispatch bridge (x64DispatchFrame) at the entry of a
  /// function the unit writes, read once: a definition asks three times, and
  /// a bridge names two functions of the image.
  const std::optional<X64DispatchFrame> &dispatchFrame(va_t Entry) const;
  mutable std::unordered_map<va_t, std::optional<X64DispatchFrame>>
      DispatchFrames;
  /// The import slot a read of \p Size bytes at \p Address reads as data, a
  /// data import's address: the slot at a constant address, or the slot a
  /// read-only pointer holds (MinGW's `.refptr.__imp__fmode`).
  std::optional<va_t> importDataSlotRead(const HighExpr &Address,
                                         uint16_t Size) const;
  /// Reject file-byte projection of an unbound import value in a compressed
  /// MIPS image, including partial reads and dynamically indexed backing.
  void requireBoundImportMemory(va_t Address, uint64_t Size) const;
  /// The function this file defines that call \p E runs, or null: one named
  /// like it at another address is a different function.
  const HighFunc *calledDefinition(const HighExpr &E) const;
  /// The operands call \p E passes, by index, where it passes one for each
  /// HighIR parameter of a definition in this file: those of the parameters
  /// the definition prints.  Empty where the operands pass in order, as an
  /// AArch64 callee with stack parameters, which has every integer argument
  /// register as one, read or not, does not.
  std::vector<size_t> printedCallOperands(const HighExpr &E) const;
  /// Whether \p Func is the stub of a variadic C library import, which a
  /// call runs as a call through the import's slot.
  bool isVariadicImportStub(const HighFunc &Func) const;
  /// The C library routine \p Func, an import's stub named like its import,
  /// forwards to (`strlen: jmp *strlen@GOT`): a call to the stub reaches the
  /// routine the header declares, by its name, while the stub's definition
  /// takes its address (copiesHeaderRoutine).  Empty for another function.
  std::string headerRoutineOfStub(const HighFunc &Func) const;
  /// Whether a C library's headers declare the routine \p Func defines,
  /// whose prototype the debug context takes from them
  /// (FunctionSym::PrototypeFromCLibrary): its definition steps aside from
  /// the name.
  bool libraryDeclaresDefinition(const HighFunc &Func) const;
  /// The variadic routine this file defines that the stub \p Func jumps to,
  /// through the slot of a symbol the image defines itself, or null.
  const HighFunc *variadicOwnRoutineOfStub(const HighFunc &Func) const;
  std::string renderCallExpr(const HighExpr &E);
  /// AArch64 result storage in X8 (LLVMIndirectResult.h on LLVM C's route).
  /// The integer register \p Func's C takes the storage in, where its last
  /// parameter is the storage, which its symbol's native entry moves X8 to;
  /// none where it takes none. \p Refused says the function takes it where
  /// no entry can move it, after eight integer parameters or a stack one.
  std::optional<unsigned> aarch64ResultEntryRegister(const HighFunc &Func,
                                                     bool &Refused) const;
  /// Whether the call \p E, which names its callee unless \p CalleeIsTarget,
  /// calls the body of a function of this unit that has such an entry.
  bool callsAArch64ResultBody(const HighExpr &E, bool CalleeIsTarget) const;
  /// The call \p E, which hands its callee the storage, through the support
  /// routine neverd_aarch64_call_with_result; none where it calls the body
  /// of a function of this unit that takes it (computeCallIdentifier).
  std::optional<std::string> renderAArch64ResultCall(const HighExpr &E);

  void collectWindowsArguments(const HighExpr &Call,
                               c_detail::CallWrappers<HighFunc> &Wrappers);
  const HighFunc *wrapperTransfer(const HighFunc &Func,
                                  c_detail::ArgumentTransfer &Step,
                                  c_detail::ParameterDomains &Seed) const;
  llvm::DenseMap<std::pair<const HighExpr *, unsigned>, std::string>
      CallArgumentTexts;
  llvm::DenseMap<std::pair<const HighExpr *, unsigned>,
                 c_detail::ArgumentDomain>
      WindowsArgumentDomains;
  c_detail::WindowsConstants WindowsConstants;
  c_detail::WindowsConstants LocalConstants;
  llvm::DenseMap<std::pair<const HighExpr *, const HighExpr *>, std::string>
      LocalArgumentTexts;
  // Inverting a condition copies the comparison, not its operands.
  llvm::DenseMap<std::pair<const HighExpr *, const HighExpr *>, std::string>
      ComparisonTexts;
  llvm::DenseMap<const SwitchCase *, std::string> CaseTexts;
  const std::string *comparisonConstant(const HighExpr &E) const;
  /// Only the format operand of the verified local UCRT forwarder.
  std::optional<std::string> localPrintFormat(const HighExpr &Call) const;
  c_detail::WindowsPrintfCall printfArguments(const HighExpr &Call,
                                              llvm::StringRef Name,
                                              size_t Printed) const;
  void collectPrintfLoadTypes(const HighFunc &Func, const HighExprSet &Calls);
  struct PrintfLoad {
    TypeRef View;
    const HighExpr *Destination = nullptr;
  };
  std::map<std::string, PrintfLoad> PrintfLoads;
  static bool isAnonymousNativeCall(const HighExpr &E,
                                    const SourceCallTypeHint &Hint);
  std::string sourceCallName(const HighExpr &E,
                             const SourceCallTypeHint &Hint) const;
  std::string renderSourceCallExpr(const HighExpr &E);
  const HighFunc *sourceCallDefinition(const SourceCallTypeHint &Hint,
                                       llvm::StringRef Name) const;
  std::string varName(const MedVar &V) const;
  std::string rawVarName(const MedVar &V) const;
  /// The numbers the program's names hold among those of CurrentFunc's
  /// values.
  const HeldValueNumbers &valueNumbers() const;
  TypeRef statedVariableType(const MedVar &V) const;
  TypeRef statedVariableTypeNamed(const std::string &Name) const;
  mutable std::map<std::string, TypeRef> StatedLocalTypes;
  /// The inventory entry varName recorded each value under, by the function
  /// and the value's identity fields (highSourceVariableId).  An emit clears
  /// the inventory before its writers run and erases none of its entries.
  mutable llvm::DenseMap<std::tuple<va_t, int, int, int64_t, int, int>,
                         SourceVariable *>
      RecordedSourceVariables;
  std::map<std::pair<va_t, std::string>, unsigned> SourceLocalClasses;
  /// The C identifier the debug information's name \p Name for a local
  /// spells: \p Name, or, where C cannot spell it, as Go names a variable a
  /// closure captures by reference (`&x`) and an unnamed result (`~r0`), its
  /// canonical C spelling.
  static std::string debugVariableCName(llvm::StringRef Name);
  /// The local the debug information of \p Function puts at \p Disp, counted
  /// from the stack pointer at its entry.
  std::optional<VariableSym> debugLocalAt(const HighFunc &Function,
                                          int64_t Disp) const;
  /// What C calls that local in \p Function: its own name, followed by `_`
  /// where the function gives that to something else. Empty where there is
  /// none.
  std::string debugNameForDisplacement(const HighFunc &Function,
                                       int64_t Disp) const;
  TypeRef debugTypeForDisplacement(const HighFunc &Function,
                                   int64_t Disp) const;
  TypeRef declaredParamType(const MedVar &V) const;
  /// The type \p Func's definition declares its HighIR parameter \p Index
  /// with, which its prototype and every use of the parameter share.
  TypeRef emittedParamType(const HighFunc &Func, size_t Index) const;
  /// The type of the parameter \p Func's definition prints at \p Position,
  /// counted among the parameters it prints (emittedParamCount), as a
  /// prototype and a call's arguments count them, or null past the last.
  TypeRef emittedParamTypeAt(const HighFunc &Func, size_t Position) const;
  /// The type \p Func's definition prints the declared parameter \p Index
  /// of its signature with, which its code never reads.
  TypeRef unreadDeclaredParamType(const HighFunc &Func, size_t Index) const;
  /// What a parameter holds of its function's debug signature, matched by
  /// where the convention passes each (SourceParameterPlacement), never by
  /// position: System V passes `f(double x, int n)` with n in the first
  /// integer register.
  using DebugParamBinding = neverd::DebugParamBinding;
  DebugParamBinding debugParamBinding(const HighFunc &Func, size_t Index) const;
  /// The name \p Func's parameter \p Index reads as by its debug signature:
  /// the debug parameter's, `<name>_<offset>` for a later piece of one, or
  /// empty.
  std::string debugParamName(const HighFunc &Func, size_t Index) const;
  /// Whether a call passes \p FS's parameters in signature order: one
  /// integer or one floating value each, and no hidden result pointer.  A
  /// call's arguments come in the convention's order, integer registers
  /// first, so another signature cannot type them by position.
  bool positionalDebugSignature(const FunctionSym &FS,
                                const HighExpr *Call = nullptr) const;
  /// The types of the scalar signature a direct \p Call is bound to as a
  /// whole.  They declare a callee that nothing else does: C passes a float to
  /// a function declared without parameters as a double.
  std::optional<FloatingCallTypes> boundCallTypes(const HighExpr &Call) const;
  /// Whether \p Bound declares the callee \p Identifier names.  A special
  /// member's synthetic prototype does unless the member takes a float.
  bool boundCallDeclares(llvm::StringRef Identifier,
                         const std::optional<FloatingCallTypes> &Bound) const;
  /// The portable declaration the unit declares \p FS by under
  /// \p Identifier (debugExternPrototype), whose parameters' spellings a
  /// call's arguments convert to, or empty.
  llvm::StringRef portableExternDeclaration(const FunctionSym &FS,
                                            llvm::StringRef Identifier) const;
  TypeRef debugParamType(const MedVar &V) const;
  TypeRef declaredRecordPointee(const HighExpr &Base) const;
  std::optional<std::pair<const HighExpr *, uint64_t>>
  typedPointerOffset(const HighExpr &Addr) const;
  /// `base[index]` when Addr is `typed_ptr + index * sizeof(*typed_ptr)`.
  /// ElemType is the loaded pointer/element, not the address of `base`; for
  /// an access of \p AccessSize bytes narrower than a record element, the
  /// element's member at its start that is that wide (Member), whose type
  /// ElemType is then.  None where no scalar member is.
  struct TypedIndexAccess {
    std::string Base;
    std::string Index;
    /// What of the element the access reaches, as C selects it: `.Count`.
    std::string Member;
    TypeRef ElemType;
    std::string text() const { return Base + "[" + Index + "]" + Member; }
  };
  std::optional<TypedIndexAccess>
  typedIndexAccess(const HighExpr &Addr, uint16_t AccessSize = 0,
                   NdAccessClass Class = NdAccessClass::Unknown);
  /// The member \p Load reads: one of its width, else one of another width
  /// it reads as it is, but never a whole record, whose bytes no scalar is.
  std::optional<std::string> loadedMemberAccess(const HighExpr &Load) const;
  /// The type of the member loadedMemberAccess names.
  TypeRef loadedMemberType(const HighExpr &Load) const;
  /// The integer member that starts where \p Load, a narrower integer, does
  /// and whose low bytes it therefore reads.
  std::optional<std::string> widerMemberRead(const HighExpr &Load) const;
  /// Whether the text of a member of the type \p Member, read by \p Read,
  /// has the value of \p Value, integer views of \p Read, wherever C wants an
  /// integer as wide: no view narrows it, and each widens it as C converts
  /// the member.
  static bool readsAsDeclared(const HighExpr &Value, const HighExpr &Read,
                              const TypeRef &Member);
  /// The union alternative of floating type \p Float that holds the bits
  /// the code reads by \p Bits, an ordinary load, or writes to \p Addr, as
  /// `v->d` holds those of `v->i`; none where no such alternative of that
  /// width is there.
  std::optional<std::string> floatAlternative(const HighExpr &Addr,
                                              const NdType &Float) const;
  std::optional<std::string> recordChoiceText(const HighExpr &Choice,
                                              const TypeRef &Pointer);
  std::optional<std::string> renderMemberAccess(const HighExpr &Addr,
                                                uint16_t AccessSize,
                                                NdAccessClass Class,
                                                bool Store = false);
  /// The member at \p Addr an access of \p AccessSize bytes reads or
  /// writes; of a union's alternatives of that width, the one its \p Class
  /// holds (NdType::scalarOfClassAt). Only a real read or write supplies
  /// RenderChoice. Type queries must not render an inline condition.
  std::optional<std::string>
  typedMemberAccess(const HighExpr &Addr, uint16_t AccessSize = 0,
                    bool EnterNestedAtZero = true,
                    NdAccessClass Class = NdAccessClass::Unknown,
                    llvm::function_ref<std::string(const HighExpr &,
                                                   const HighPointerLocation &)>
                        RenderChoice = nullptr,
                    bool Store = false) const;
  std::optional<std::string> recordMemberAccess(const HighExpr &Base,
                                                llvm::StringRef Path,
                                                bool Store) const;
  /// An ordinary read/modify/write which sets or clears one whole bitfield.
  std::optional<std::string> bitFieldUpdate(const HighExpr &Address,
                                            const HighExpr &Value) const;
  std::optional<std::string> bitFieldAccess(const HighExpr &Address,
                                            unsigned Bytes, unsigned First,
                                            unsigned Count,
                                            bool Store = false) const;
  std::optional<std::string> bitFieldRead(const HighExpr &Value);
  void collectBitFieldStatements(const HighFunc &Function);
  std::map<const HighStmt *, std::string> BitFieldStatements;
  std::optional<std::string> typedMemberAddress(const HighExpr &Addr) const;
  /// The type of the member of \p Record that \p Text, as typedMemberAccess
  /// spells one, names at \p Offset, or null.
  TypeRef memberNamedAt(const TypeRef &Record, llvm::StringRef Text,
                        uint64_t Offset) const;
  TypeRef typedMemberType(const HighExpr &Addr, uint16_t AccessSize = 0,
                          NdAccessClass Class = NdAccessClass::Unknown) const;
  /// The function type of the typed member an indirect call's \p Callee
  /// loads its target from (indirectCalleeStr prints it as the member), or
  /// null, also where the call's arguments are not its parameters in turn.
  TypeRef typedSlotFunction(const HighExpr &Callee) const;
  /// Whether \p Addr is a member of a record the unit defines from the
  /// program's local types (RecordDefinitions).
  bool memberOfDefinedRecord(const HighExpr &Addr) const;
  /// \p Type with \p Declarator, by the typedef its declaration names it by
  /// (NdType::TypedefName) where the unit defines that typedef, as IDA
  /// prints `PKDEFERRED_ROUTINE DeferredRoutine`; else as C spells it.
  std::string declaredAs(const TypeRef &Type, llvm::StringRef Declarator) const;
  /// \p Text, a value of type \p From, as the bits of a value of type
  /// \p To where one is floating and the other an integer of its width, four
  /// or eight bytes: a local C declares double that HighIR reads as the
  /// integer of its vector register, or assigns one to.  None for any other
  /// pair, which C converts as values.
  std::optional<std::string> reinterpretedBits(const TypeRef &To,
                                               const TypeRef &From,
                                               const std::string &Text) const;
  /// The typedef declaredAs names \p Type by, if any.
  std::optional<std::string> declaredTypedef(const TypeRef &Type) const;
  /// Frame displacement that is a unique interior field of a named record
  /// slot (`record.p` at wrapper+8). Exact slot addresses stay unnamed here.
  std::optional<std::string>
  frameTypedMemberAccess(int64_t Disp, uint16_t AccessSize = 0) const;
  TypeRef frameTypedMemberType(int64_t Disp, uint16_t AccessSize = 0) const;
  /// Frame displacement of `Base` (or of the slot under `Load(slot)`) plus
  /// `Rel`. Used so a call-site ArgList overlay wins over IR TPtr at +8.
  std::optional<int64_t> frameOverlayDisplacement(const HighExpr &Base,
                                                  uint64_t Rel) const;
  /// `var = 43` on a 16-byte ArgList slot is `var.types_ = 43` when the
  /// stored scalar is smaller than the record and field 0 is int/ptr.
  std::optional<std::string>
  scalarRecordFieldDest(llvm::StringRef SlotName, const HighExpr &Val,
                        llvm::StringRef PrintedValue = {}) const;
  /// Integer-return Call stuffed into a pointer field of a slot that a call
  /// retyped (`ArgList.values_` over `TPtr.p`). Const / `p = 0` / integer
  /// temps keep the PDB name.
  std::optional<std::string>
  callOverlayIntegerMemberStore(llvm::StringRef Member,
                                const HighExpr &Val) const;
  bool isIntegerOverlayStore(const HighExpr &Val) const;
  bool pointerNeedsIntegerView(const TypeRef &Ty) const;
  /// The name of the pointer variable \p E when \p Text is the integer view
  /// it prints with, so an access can take the pointer itself.
  std::optional<std::string> declaredPointerName(const HighExpr &E,
                                                 llvm::StringRef Text) const;
  /// Whether \p Text is the bare name of pointer variable \p E.
  bool isBarePointerName(const HighExpr &E, llvm::StringRef Text) const;
  /// The C type variable \p E named \p Name is declared with, if known.
  TypeRef declaredTypeOf(const HighExpr &E, llvm::StringRef Name) const;
  /// A pointer to void, or to nothing the type records.
  static bool pointsToVoid(const TypeRef &Ty);
  /// Pointer object used as an `INDIR_CALL` base, without `(uintptr_t)`.
  std::string pointerObjectStr(const HighExpr &E);
  /// Fail-closed note: the reason and the instruction address, with no
  /// generic unknown or unresolved wording.
  std::string failClosedComment(llvm::StringRef Reason, va_t Addr) const;
  /// SP-origin original memory under an image has no raw SP to project.
  bool imageReconstructedStackMemory(const HighExpr &E) const;
  /// That access, as a value that fails closed at the instruction address.
  std::string reconstructedStackMemoryText(const HighExpr &E) const;
  /// The same access when its results are intrinsic outputs. Empty when
  /// this call is not that case, so a value use still prints the expression.
  std::string reconstructedStackMemoryStatement(const HighExpr &E);
  /// An unavailable value retains its pointer type as well as its failure.
  std::string unknownValueText(const HighExpr &E, llvm::StringRef Kind);
  /// The failure an unknown value prints at its use, or empty when \p E
  /// names a value the function defines.
  bool isPlatformRegisterEntry(const HighExpr &E) const;
  /// Whether \p Op, an operand no statement assigns, is a register's value
  /// at entry that C prints as something it holds, not as the unknown value:
  /// the link register's return address, the platform register's state, or
  /// the caller's frame (isCallerFrameEntry).
  bool isMeaningfulEntryRegister(const HighExpr *Op) const;
  /// Whether \p E is the frame pointer the function was entered with, kept
  /// as its caller's frame (collectCapturedEntryRegisters): it prints as
  /// `__builtin_frame_address(1)`.
  bool isCallerFrameEntry(const HighExpr &E) const;
  std::string unknownVarUse(const HighExpr &E, const std::string &Name,
                            const std::string &RawName, unsigned Bytes = 0);
  /// What variable \p E prints as where it names a place instead of a value
  /// of its own: a catch object its handler reaches, the frame an EH funclet
  /// or a registration handler is given, the stack pointer the function was
  /// entered with, or an address in the frame storage (a frame alias, whose
  /// assignments print nothing, or a storage slot). None where it prints as
  /// itself. Every printer of a variable asks this before it prints a name.
  std::optional<std::string> placeVarText(const HighExpr &E, int ParentPrec);
  /// The address of the named frame slot variable \p E holds, where the
  /// function uses that slot as memory; none otherwise.
  std::optional<std::string> frameSlotVarText(const HighExpr &E);
  /// Pointer-sized Load chain used as a callee: `*(void **)p` / `**(void
  /// ***)p`. A loaded vtable slot `Load(Load(obj)+imm)` is
  /// `*(void **)((uintptr_t)(*(void **)(obj)) + imm)`, not integer soup.
  TypeRef indirectCallFunctionType(const HighExpr &Call) const;
  TypeRef checkedCalleeFunctionType(const HighExpr &Call,
                                    const FunctionSym &Callee) const;
  void collectVirtualCallees(const std::vector<HighFunc> &Functions);
  struct VirtualCallee {
    FunctionSym Function;
    std::string Symbol;
    uint64_t SlotOffset = 0;
    va_t Caller = 0;
    va_t Table = 0;
    va_t Slot = 0;
    std::string ReceiverType;
    bool Compatible = false;
  };
  std::map<const HighExpr *, VirtualCallee> VirtualCallees;
  TypeRef fixedCalleeFunctionType(const FunctionSym &Callee) const;
  /// The same of a variadic one too, whose ellipsis it keeps.
  TypeRef scalarCalleeFunctionType(const FunctionSym &Callee) const;
  std::string authenticatedCalleeStr(const HighExpr &E,
                                     llvm::StringRef FunctionPointerType);
  /// The Go interface method a call through \p SlotAddr calls, as
  /// `main.Shape.Area`: the slot is the k-th word of an itab's `fun`, the itab
  /// the first word of a parameter the debug information types as that
  /// interface, whose methods the module's type metadata lists
  /// (goInterfaceMethods).  None otherwise.
  std::optional<std::string> goInterfaceMethodCalled(const HighExpr &SlotAddr);
  /// The Go interface whose itab \p Value is, by the name the debug
  /// information gives it: an interface parameter's first word, an
  /// interface member's of a record parameter or of a typed record a load
  /// reads, or what a variable is forwarded from.  Empty otherwise.
  std::string goInterfaceOfTab(const HighExpr &Value, unsigned Depth);
  /// The methods of the image's Go interfaces, read on first use.
  std::optional<std::map<std::string, std::vector<std::string>>> GoInterfaces;
  std::string indirectCalleeStr(const HighExpr &E,
                                const TypeRef &ReturnType = nullptr,
                                const TypeRef &FunctionType = nullptr,
                                std::optional<uint8_t> Regparm = std::nullopt,
                                const libc::LibCPrototype *Prototype = nullptr);
  const HighExpr *unwrapIntegerView(const HighExpr *E) const;
  /// The instruction a call \p E of an intrinsic that keeps its operand was
  /// lifted from (`brk #0x3E8`, intrinsicInstructionText); empty for any
  /// other call.
  std::string intrinsicInstruction(const HighExpr &E) const;
  /// ` /* brk #0x3E8 */` beside a statement calling \p E, whose builtin
  /// leaves out the operand of the instruction it stands for; empty when its
  /// C spells the instruction itself.
  std::string intrinsicInstructionComment(const HighExpr &E) const;
  /// Original instruction and unresolved-target note for an analysis exit.
  std::string analysisDispatchComment(const HighExpr &Call) const;
  /// \p Call as a statement, with the instruction it stands for beside it.
  std::string callStatementText(const HighExpr &Call);
  /// Whether every byte of \p E from \p Bytes up is zero, as far as its
  /// form and forwarded values show: a comparison, a constant, a zero
  /// extension or a mask that fits.
  bool valueFitsInBytes(const HighExpr &E, uint16_t Bytes,
                        unsigned Depth = 0) const;
  /// \p E as a truth test reads it: forwarded values followed, and integer
  /// views dropped while they keep whether it is zero (a widening one, or a
  /// narrowing one of a value that fits).  A narrowing view that may drop a
  /// nonzero byte stays: `test %al, %al` reads one byte of EAX.
  const HighExpr *truthTestedValue(const HighExpr *E) const;
  /// The variable \p E converts between integer or pointer types of one
  /// width, or null when a step changes the width or converts a float: a
  /// narrowed or extended view is another value than the variable it reads
  /// (`(int32_t)(int8_t)v` is not `v`).
  const HighExpr *sameWidthVariable(const HighExpr &E) const;
  const HighExpr *forwardedExpr(const HighExpr *E) const;
  /// The value the variable \p E stands for where it prints as a read of
  /// memory (printedForwardedVar); null for any other expression.
  const HighExpr *forwardedRead(const HighExpr &E) const;
  /// A width-preserving view or arithmetic identity can name the original
  /// comparison operand. All other operations retain their result.
  const HighExpr *comparisonOperand(const HighExpr &E) const;
  bool sameComparisonValue(const HighExpr *A, const HighExpr *B,
                           unsigned Depth = 0) const;
  /// The inclusive comparison in a strict less-than expressed as LE and NE.
  const HighExpr *strictLessComparison(const HighExpr &E) const;
  /// The signed nonpositive comparison expressed as equality or sign.
  ExprPtr nonPositiveComparison(const HighExpr &E) const;
  /// exprStr last printed \p E as text of a wider C type than its value has,
  /// so that reading only the value takes a cast: a name declared wider, a
  /// load of a frame slot's low bytes, or arithmetic with such an operand.
  bool printsWiderThanItsValue(const HighExpr &E) const;
  /// The width a comparison of \p Value with the constant \p Zero tests: the
  /// narrower of the two, since a variable can be typed wider than its test and
  /// a zero wider than a 16-bit value.
  static uint16_t zeroTestBytes(const HighExpr &Value, const HighExpr &Zero);
  /// How many low bytes of the value under \p E reach it, or 0 if unknown. A
  /// comparison with zero reads what its value does.
  unsigned lowBytesRead(const HighExpr *E) const;
  /// Whether two tests of one variable read the same low bytes of it, so that
  /// either's zero test decides the other's. `v` and `(int32_t)v` do not when
  /// `v` is wider.
  bool readsSameBytes(const HighExpr *A, const HighExpr *B) const;
  /// \p Operand's text as an operand of a floating-point operator.  An
  /// operation whose type C may compute wider (CFloatTypes.def) is cast to
  /// that type, which rounds it where the instruction rounded.
  std::string floatOperandStr(const HighExpr &Operand, int ParentPrec);
  /// True when \p E prints as an unsigned integer of exactly \p Width bytes.
  /// Widening views and untyped add/sub/mul stay wrapped.
  bool isSameWidthUnsigned(const HighExpr &E, uint16_t Width) const;
  /// The debug information's function at the address call \p E names,
  /// none for an indirect call whose callee is unknown, which names its own
  /// instruction: debug information gives the caller there.
  std::optional<FunctionSym> debugFunctionCalled(const HighExpr &E) const;
  /// Synthetic source bodies have their own interface, even when their
  /// address marker coincides with a real native debug declaration at zero.
  std::optional<mips::CRecordEntry>
  mipsRecordEntry(const HighFunc &Func, const FunctionSym &DebugFn,
                  const TypeRef &ReturnType) const;
  std::optional<FunctionSym> debugFunction(const HighFunc &Function) const;
  /// The calling convention attribute that \p Func's definition carries,
  /// \p DebugFn being debugFunction(Func): its declarations repeat it, as C
  /// takes no convention a function's first declaration did not state.
  std::string conventionPrefix(const HighFunc &Func,
                               const std::optional<FunctionSym> &DebugFn) const;
  std::optional<FunctionSym> debugCallee(const HighExpr &E) const;
  /// How what \p E calls through a pointer is declared, where the debug
  /// information states it of the call and the call is bound to it; else null.
  const FunctionSym *statedCallSite(const HighExpr &E) const;
  /// The native debug declaration of \p Function, resolved once per
  /// output: the statement tests ask for the current function's on every
  /// line, and resolving it reads names, declarations and prototypes.
  const std::optional<FunctionSym> &
  resolvedFunction(const HighFunc &Function) const;
  /// The pointer type a local is declared with where a typed call's pointer
  /// result declares it (collectCallResultNames, emitLocalDecls), whatever
  /// the type of its machine value; null for any other value or name.
  TypeRef callResultPointerType(const HighExpr &Value) const;
  /// The type of the rendered call result, including a converted record
  /// carrier or an MSVC hidden result pointer; null where C cannot spell it.
  TypeRef callResultType(const HighExpr &Call) const;
  bool sourceRecordCallee(llvm::StringRef Name, const FunctionSym &Callee,
                          const HighFunc *Definition) const;
  /// A header/local record call is converted back to its physical carrier.
  /// Locals and enclosing expressions must observe that converted type.
  TypeRef recordCallResultCarrier(const HighExpr &Call,
                                  const FunctionSym &Callee) const;
  /// A lifted integer carrier of a different width from its C declaration.
  /// Both expression conversion and local storage must keep these bits.
  static TypeRef integerCallResultCarrier(const HighExpr &Call,
                                          const TypeRef &Declared);
  bool debugCallReturnIsDeclared(const HighExpr &Call,
                                 const FunctionSym &Function) const;
  TypeRef callResultPointerTypeNamed(const std::string &Name) const;
  /// The pointer type of the member \p Value reads, where it prints as a
  /// typed record's member (`Format->lpDecimalSep`); null otherwise.
  TypeRef typedPointerMemberLoad(const HighExpr &Value) const;
  /// The pointer type \p Value prints as where its machine value is an
  /// integer: a local a typed call's pointer result declares, a typed
  /// record's pointer member, or an object of the image declared as a
  /// pointer.  An integer it is stored to takes it as the address it is.
  TypeRef printedPointerType(const HighExpr &Value) const;
  /// The declaration of an exactly addressed, full-width global pointer load.
  TypeRef globalPointerType(const HighExpr &Load) const;
  TypeRef globalPointerTypeAt(va_t Address, uint16_t Bytes) const;
  HighPointerTypeFacts
  pointerTypeFacts(const HighFunc &Function, llvm::ArrayRef<TypeRef> Parameters,
                   HighPointerLocations *Locations = nullptr,
                   HighPointerUseLocations *Uses = nullptr) const;
  HighPointerLocations RecordPointerLocations;
  HighPointerUseLocations RecordPointerUses;
  const HighPointerLocation *recordPointerLocation(const HighExpr &Value) const;
  /// An unchanged local pointer behind full-width machine bit views, where
  /// the destination has the same declared pointer type. Never replay its
  /// definition: a captured pointer may outlive a reassignment of its source.
  std::optional<std::string> implicitPointerConversion(const HighExpr &Value,
                                                       const TypeRef &To);
  /// Whether \p Text, as \p Value printed, is a pointer in C: a local the
  /// text declares one, a typed record's pointer member or a pointer object,
  /// as the value or as the definition it is forwarded from.  An integer it
  /// is stored or assigned to takes it as the address it is.
  bool printsPointer(const HighExpr &Value, llvm::StringRef Text) const;
  /// Whether the C of \p Call yields a pointer: its result type is one, or
  /// the unit declares its callee by a portable declaration that returns one
  /// typeToC cannot spell, as an unprototyped function pointer (Windows'
  /// FARPROC, which a program's debug information can give GetProcAddress).
  bool callPrintsPointer(const HighExpr &Call) const;
  /// What \p Value prints as where that is a pointer printedPointerType
  /// knows: the value, the definition it is forwarded from, or the member
  /// load a temporary carries; null otherwise.
  const HighExpr *printedPointerSource(const HighExpr &Value) const;
  /// Whether the debug information declares \p E's callee: it types its
  /// return or parameters, or names it where the unit includes no header
  /// that declares it.  A public symbol's name alone yields to the header's
  /// prototype of a C library routine the unit includes.
  bool debugDeclaresCallee(const HighExpr &E) const;
  /// Whether \p Type names a record a C library header the unit includes
  /// for \p E's callee declares, points to a typedef of it, or is an array
  /// it gives a parameter: the header's `struct stat`, which the unit
  /// neither defines nor names by a typedef, and which a function of the
  /// same name would hide, its time_t, or its jmp_buf, which may be long
  /// where the unit's exact widths say int32_t.
  bool headerTypeOfCallee(const HighExpr &E, const TypeRef &Type) const;
  /// Whether the unit includes the standard header that declares the C
  /// library routine \p Name (libc::headerFor).
  bool includesHeaderOf(llvm::StringRef Name) const;
  /// Whether the user declares the routine the call target \p Name names
  /// (userPrototype): the unit declares it as the user does, not through
  /// the header that declares the C library's routine of the name.
  bool userDeclaresCallee(llvm::StringRef Name) const;
  TypeRef expectedDebugCallArgType(const FunctionSym &FS, size_t Index,
                                   const HighExpr *Call = nullptr) const;
  TypeRef displayCallArgType(const HighExpr &Call, size_t Index) const;
  /// Display-only printed arity from TPI/PDB or \ref msvcCallee.
  /// MSVC member rows live in MsvcCallees.def; `_ctor` keeps this plus a
  /// pointer/string/fill source and drops leftover register clobbers.
  size_t debugCallArgLimit(const HighExpr &E) const;
  /// An upper bound on the operands of call \p E its printed text reads, by
  /// which the analyses decide which call results C assigns: past it, an
  /// operand's value is no use.
  size_t renderedCallOperandBound(const HighExpr &E) const;
  /// The fixed arity of the known function \p Symbol, which the C name
  /// \p Identifier reads; a C++ stem is no name the tables know.  An i386
  /// stdcall routine's names spell it (stdcallPops): a 32-bit argument for
  /// each four bytes the routine pops.
  std::optional<libc::LibCArity> knownArity(llvm::StringRef Symbol,
                                            llvm::StringRef Identifier) const;
  /// The bytes the i386 stdcall routine \p Symbol, which the C name
  /// \p Identifier reads, pops: as its own name spells them (`_Validate@8`)
  /// or the names the image imports it by (StdcallImportPops).
  std::optional<unsigned> stdcallPops(llvm::StringRef Symbol,
                                      llvm::StringRef Identifier) const;
  /// How many arguments the plain declaration of the external function \p E
  /// calls gives it (writeForwardDecls), when its arity is known.
  std::optional<size_t> plainDeclarationArity(const HighExpr &E) const;
  /// The text at one incoming address of a choice. The address still
  /// names the original storage, even when it holds a short string.
  std::string selectedAddressNote(const HighExpr &Value) const;
  /// A comment showing the string the call argument \p Arg points to, as an
  /// address or as a pointer the image holds; empty when it points to none
  /// or prints as a literal already.  With \p Count, the string is that many
  /// bytes, as the length a Go string passes beside its address says.
  std::string stringArgumentNote(const HighExpr &Arg, llvm::StringRef External,
                                 size_t Index, std::optional<uint64_t> Count);
  void collectUnknownOnlyNames(const HighFunc &Func);
  /// Full-width entry GPRs whose only use is to be stored. A context save
  /// stores the caller-saved bank this way; HighC then names those
  /// registers, and the vector registers stored with them, instead of
  /// trapping.
  void collectCapturedEntryRegisters(const HighFunc &Func);
  /// Entry Q registers printed as the value of a store. That spill stays
  /// unknown. A different use of the same register is not in this set.
  void collectEntryVectorSpills(const HighFunc &Func);
  /// Incoming Q register \p V, printed as that architectural register.
  /// Empty for a parameter, a later definition, or any other width.
  std::string entryQRegisterText(const MedVar &V) const;
  /// The incoming architectural register \p Operand still holds, when \p Call
  /// reads it as a 128-bit vector operand or as a pointer-authentication
  /// modifier. Empty for a parameter, a later definition, an address, or a
  /// value this function did not prove.
  std::string provedEntryOperandText(const HighExpr &Call, size_t Index,
                                     const HighExpr &Operand) const;
  void collectDeferredUnknowns(const HighFunc &Func);
  bool writeDeferredUnknownCopy(const HighStmt &Stmt, int Indent,
                                const HighExpr *SelectedAs = nullptr);
  /// What the destination of \p Stmt, a call that returns nothing, holds
  /// after the call: its deferred availability flag clears, or a declared
  /// destination takes an unknown value.
  /// Empty if no assignment survives. Like the ordinary statement
  /// writer, records any change to a deferred flag exactly once.
  std::string voidCallDestinationText(const HighStmt &Stmt);
  void writeVoidCallDestination(const HighStmt &Stmt, int Indent);
  /// A join cannot rely on the old value of a flag written in an arm.
  void forgetProvedFlagsWrittenIn(const std::vector<HighStmt> &Stmts);
  /// The same for the single statement \p Stmt, not for those it holds.
  void forgetProvedFlagsWrittenBy(const HighStmt &Stmt);
  void collectCtorSourceNames(const HighFunc &Func);
  bool isUnknownCallOperand(const HighExpr *Op) const;
  const HighExpr *wholeTransferInput(const HighExpr *Op) const;
  bool isDeferredUnknownInput(const HighExpr *Op) const;
  const HighExpr *deferredLowPart(const HighExpr &Value,
                                  bool RequireIntegerPayload = true) const;
  static unsigned deferredPrefixDemand(const HighExpr &Value,
                                       const HighExpr &Source);
  static bool isDeferredScalarSelect(const HighExpr &Value);
  const HighExpr *deferredScalarSource(const HighExpr &Value) const;
  bool isCtorSourceExpr(const HighExpr *Op) const;
  /// isUnknownCallOperand, asking \p UnknownOnly whether a name is in
  /// UnknownOnlyNames: the one name its answer reads that set for.
  template <typename UnknownOnlyFn>
  bool unknownCallOperand(const HighExpr *Op,
                          UnknownOnlyFn &&UnknownOnly) const;
  /// isCtorSourceExpr, asking \p CtorSource whether a name is in
  /// CtorSourceNames: each name its answer reads that set for.
  template <typename CtorSourceFn>
  bool ctorSourceExpr(const HighExpr *Op, CtorSourceFn &&CtorSource) const;
  bool isCtorDisplayOperand(const HighExpr *Op) const;
  TypeRef knownCallReturnType(const HighExpr &E) const;
  /// A call whose prototype returns nothing: TPI or the C library tables say
  /// `void`, or the callee is a destructor. The result register it leaves
  /// holds no defined value.
  bool knownVoidCall(const HighExpr &E) const;
  const HighExpr *typedCallResult(const HighExpr *E) const;
  const HighExpr *peelIntegerViewOps(const HighExpr *E) const;
  ExprPtr integerCallCapture(const ExprPtr &Value, const TypeRef &To) const;
  /// Peel zext/trunc around a named scalar or field load for x86 intrinsic
  /// snippets. Keep wraps on add/sub/mul.
  std::string intrinsicOperandStr(const HighExpr &E);
  const HighExpr &intrinsicOperandExpr(const HighExpr &E) const;
  std::vector<std::string> x86NativeMemoryArguments(const HighExpr &E);
  /// Cast / zext / `SUBBYTES` 0 of a Var/Phi. Not add/sub/mul, Call, or Load.
  bool isIntegerViewOfScalar(const HighExpr &E) const;
  /// Where \p Bits come from, under views that keep at least the bytes of
  /// \p Float, reinterpretations and forwarded copies: a value of type
  /// \p Float, a call, or the first expression that is neither a view nor a
  /// value; null where a view drops bytes.
  const HighExpr *floatBitsSource(const HighExpr &Bits,
                                  const TypeRef &Float) const;
  /// A source-typed local, field, stack argument or call whose result
  /// \p Bits carry, rendered directly as \p Float when their types agree.
  std::optional<std::string> floatSourceText(const HighExpr &Bits,
                                             const TypeRef &Float);
  /// The value of type \p Float whose bits \p Bits are (floatBitsSource), or
  /// null.
  const HighExpr *floatBitsValue(const HighExpr &Bits,
                                 const TypeRef &Float) const;
  /// The text of that value, or nullopt.
  std::optional<std::string>
  floatBitsText(const HighExpr &Bits, const TypeRef &Float, int ParentPrec = 0);
  /// The floating type of 4 or 8 bytes the definition declares the parameter
  /// \p E names with, or null where \p E is no name of such a parameter.
  TypeRef namedFloatParameter(const HighExpr &E) const;
  /// What \p E reads of the register such a parameter arrives in, as a value
  /// of type \p To and of \p E's width, where that is not the parameter's: its
  /// low bytes, or its bytes with zeros above, which no caller sets.  Null
  /// otherwise.
  std::optional<std::string> floatParameterBits(const HighExpr &E,
                                                const TypeRef &To) const;
  /// The bits of the \p Float that \p Bits are (floatBitsSource): a constant,
  /// or one read from constant data; else nullopt.
  std::optional<uint64_t> floatConstantBits(const HighExpr &Bits,
                                            const TypeRef &Float) const;
  /// The \p Float literal whose bits \p Bits are (floatConstantBits).
  std::optional<std::string> floatConstantBitsText(const HighExpr &Bits,
                                                   const TypeRef &Float) const;
  /// The number whose bits the constant \p Value moves into \p Object, a
  /// floating object as wide.
  std::optional<std::string> storedNumber(const HighExpr &Value,
                                          const TypeRef &Object) const;
  /// The double a constant of single precision is widened to, where the
  /// literal says it as well: `(double)2.5f` is `2.5`.
  std::optional<std::string>
  widenedConstantText(const HighExpr &Widening) const;
  /// How many bytes a character of \p Text has, where it starts with a string
  /// literal; 0 for any other text.
  unsigned stringLiteralUnit(llvm::StringRef Text) const;
  /// The pointer type \p Text, the argument \p E, has in C: a name's, a
  /// loaded member's (`f->file`), as the value or the definition it is
  /// forwarded from, or a member's it is the address of (`&o->m`). Null where
  /// nothing says it; \p Unspelled is set for the address of a member whose
  /// type C cannot spell.
  TypeRef argumentPointerType(const HighExpr &E, llvm::StringRef Text,
                              bool &Unspelled) const;
  /// \p Text, the argument \p E, for a parameter that a header declares a
  /// pointer to the record of \p Expected: an array of them is passed as
  /// itself, a record that begins with one by that member, and a pointer to
  /// anything else as `void *`.
  std::string headerRecordArgument(const HighExpr &E, std::string Text,
                                   const TypeRef &Expected) const;
  /// \p Arg passed to a parameter of floating type \p Expected, when its
  /// integer bits carry the value.
  std::optional<std::string> floatArgumentText(const HighExpr &Arg,
                                               const TypeRef &Expected);
  /// \p E as the argument of a parameter of type \p Expected, which a
  /// prototype declares: an integer converts to a pointer parameter, and a
  /// string or an address to an integer one.  \p Spelled is the type the
  /// declaration spells the parameter by where that is a typedef (a function
  /// this unit defines, declaredAs), which a conversion names too.
  /// \p Declared says \p Expected is the type the callee's own declaration in
  /// the unit gives the parameter, which an object pointer of another type
  /// converts to.
  std::string
  exprStrAsTypedArg(const HighExpr &E, const TypeRef &Expected,
                    const std::optional<std::string> &Spelled = std::nullopt,
                    bool Declared = false);
  /// The text \p E passes to a parameter of type \p Expected, spelled
  /// \p Spelled, before a pointer converts to an integer parameter.
  std::string
  typedArgumentText(const HighExpr &E, const TypeRef &Expected,
                    const std::optional<std::string> &Spelled = std::nullopt);
  /// \p Text, which \p Value prints, as the value an object C declares as
  /// \p Declared is assigned: C converts no integer to a pointer, no pointer
  /// to an integer and no pointer to one of another type by assignment.
  /// The record \p Declared that a call \p Value of a function the unit
  /// defines fills with the integer its definition returns (Rust's
  /// Option<u64> in RAX:RDX, an __int128), as \p Text's bytes: low register
  /// first on a little-endian target. None for any other value.
  std::optional<std::string> recordOfIntegerResult(const TypeRef &Declared,
                                                   const HighExpr &Value,
                                                   llvm::StringRef Text) const;
  std::string assignedText(const TypeRef &Declared, const HighExpr &Value,
                           std::string Text) const;
  /// Whether \p Text, which \p Value prints as, is a pointer an integer
  /// destination takes only by a cast: a string or another address, a
  /// local, an object or a typed record's member declared as a pointer, or
  /// the result of a call returning one.
  bool printsPointerValue(const HighExpr &Value, llvm::StringRef Text) const;
  /// Whether \p Text, which \p Value prints as, is an element of a typed
  /// array of pointers, or a pointer member at an element's start, which the
  /// load of a word prints as it is: `((T **)(uintptr_t)p)[i]`.
  bool printsPointerElement(const HighExpr &Value, llvm::StringRef Text);
  /// \p Text, a pointer, as a value of the integer or pointer type \p Type:
  /// through the address's integer, which the text may print already.
  std::string throughAddressInteger(const TypeRef &Type,
                                    llvm::StringRef Text) const;
  /// The type an image object at \p Addr is declared with, where C can assign
  /// it: its header's for a C library object, otherwise its own.
  TypeRef assignedImageObjectType(va_t Addr) const;
  /// Whether \p E, printed as \p Text, has an integer type in C that a
  /// pointer parameter does not take as it is (not a null pointer constant).
  bool printsAsInteger(const HighExpr &E, llvm::StringRef Text) const;
  /// Whether \p Text prints a pointer: a string, an address, or a name the
  /// function declares as a pointer.
  bool printsAsPointer(llvm::StringRef Text) const;
  /// The type this function declares for the identifier \p Text: a local,
  /// a parameter or a named frame slot; null for anything else.
  TypeRef declaredTypeNamed(llvm::StringRef Text) const;
  bool looksLikeHiddenSretOperand(const HighExpr *Op) const;
  bool debugExternUsesHiddenSret(const FunctionSym &FS,
                                 llvm::StringRef ExternName) const;
  void noteDebugExternCallSret(const std::string &Name, const FunctionSym &FS,
                               const HighExpr &Call);
  /// \p FS declared as \p Identifier. With \p PairResult, the calls read
  /// its result from a register pair, which a return type C cannot spell
  /// then arrives in.
  std::string debugExternPrototype(const FunctionSym &FS,
                                   const std::string &Identifier,
                                   llvm::StringRef ExternName = {},
                                   bool PairResult = false) const;
  static std::string debugSignatureKey(const FunctionSym &FS);
  /// Prefer more TPI params / a typed or sret return when two decorations
  /// collapse to one C identifier. Display-only; does not invent call args.
  int debugSymRichness(const FunctionSym &FS) const;
  /// A signed frame offset, with no overflowing step. Storage projections
  /// require a known root; display-only queries may retain the SSA-0 heuristic.
  std::optional<int64_t> frameDisplacement(const HighExpr &E,
                                           bool RequireKnownRoot = false) const;
  /// Whether the \p Bytes bytes at \p A and those at \p B cannot overlap:
  /// both lie in the frame, are constant addresses, or share an unchanged
  /// full-width base with disjoint constant byte offsets.
  bool disjointMemory(const HighExpr &A, const HighExpr &B,
                      uint64_t Bytes) const;
  bool disjointMemory(const HighExpr &A, const HighExpr &B, uint64_t ABytes,
                      uint64_t BBytes) const;
  std::optional<int64_t>
  certifiedFrameStorageDisplacement(const HighExpr &E) const;
  /// Whether the ABI or the projected frame layout proves the alignment
  /// precondition \p Call without observing a C object's address.
  bool frameStorageAlignmentHolds(const HighExpr &Call) const;
  /// Whether the alignment precondition \p Call tests a fixed address of a
  /// linked image that is aligned there, and so wherever the image is loaded.
  bool imageAddressAlignmentHolds(const HighExpr &Call) const;
  /// Whether the proven va_start forwarder can use a native C va_list in
  /// both its definition and its callers.
  const HighFunc::VaStartForwarder *
  vaStartForwarder(const HighFunc &Func) const;
  mutable std::map<const HighFunc *, bool> VaStartForwarders;
  /// Whether a call of \p Func, a va_start forwarder, passes an operand
  /// that holds one of va_start's areas (HighFunc::VaStartForwarder::Junk).
  bool vaStartJunkPassed(const HighFunc &Func) const;
  /// CurrentFunc's, where it is one.
  const HighFunc::VaStartForwarder *currentVaStart() const {
    return CurrentFunc ? vaStartForwarder(*CurrentFunc) : nullptr;
  }
  /// Whether \p Stmt is a store of CurrentFunc's va_start, which C's
  /// va_start does: a va_list field, a saved argument register, or an
  /// overflow parameter's home.
  bool vaStartStatement(const HighStmt &Stmt) const;
  /// The parameter `va_start` names: CurrentFunc's last named one, as its
  /// header spells it.
  std::string VaStartLastNamed;
  /// Identifier of the native va_list in this definition.
  std::string VaListName;
  /// The operands a call \p E of the va_start forwarder \p Callee passes:
  /// its named parameters, then the integer, vector and stack arguments.
  /// \p Printed, for the call CurrentFunc prints, takes each kind up to the
  /// last the call sets, no vector register past the count it loads, and no
  /// stack argument call recovery only padded the call with; otherwise every
  /// operand that may be passed.
  std::vector<size_t> vaStartCallOperands(const HighExpr &E,
                                          const HighFunc &Callee,
                                          const HighFunc::VaStartForwarder &Va,
                                          bool Printed) const;
  /// Whether \p Op, an argument of a va_start forwarder, is a register the
  /// call never set, seen through the conversions that carry it in its
  /// register (a vector register's double as its bits).
  bool vaStartUnknownOperand(const HighExpr *Op) const;
  /// Whether \p E combines a certified frame address with a run-time value,
  /// so it reaches whichever frame bytes that value selects.
  bool reachesFrameThroughIndex(const HighExpr &E) const;
  /// The C lvalue for the frame slot at \p E.  When \p Access is narrower
  /// than the slot, the access goes through the slot's address so it
  /// changes only those bytes.
  std::optional<std::string> namedFrameSlot(const HighExpr &E,
                                            const TypeRef &Access = {}) const;
  bool isNamedFrameMemory(const HighExpr &E) const;
  std::string constStr(uint64_t Val, TypeRef Type = nullptr);
  /// \p Text as the ordinary render prints it, held in \p Storage when that
  /// differs. A spelling chosen from printed text must read this, so the
  /// source map's delimiters cannot change the source they annotate.
  llvm::StringRef plainText(llvm::StringRef Text, std::string &Storage) const;
  /// c_memory::castOperand of \p Text, decided on its ordinary text.
  std::string castOperandText(std::string Text) const;
  /// \p E prints as a local declared as a \p Width-byte integer of the given
  /// signedness.
  bool declaredLocalInteger(const HighExpr &E, uint16_t Width, bool Signed);
  /// The integer type, as {byte width, signed}, of the text exprStr last
  /// printed for \p E, when that spelling fixes it: a declared local, an
  /// integer cast or carrier arithmetic.
  std::optional<std::pair<uint16_t, bool>>
  printedIntegerType(const HighExpr &E) const;
  /// Record that \p Text, printed for \p E, is a \p Width-byte integer.
  std::string typedText(const HighExpr &E, std::string Text, uint16_t Width,
                        bool Signed);
  /// The signed view of the unsigned carrier \p Value computed for \p E,
  /// whose top operator has precedence \p ValuePrec.  Consumers that convert
  /// the result anyway may read \p Value instead (unsignedCarrierText).
  std::string signedCarrierResult(const HighExpr &E, std::string Value,
                                  int ValuePrec, uint16_t Size);
  /// The unsigned carrier exprStr last printed inside \p E's signed view,
  /// parenthesized for \p ParentPrec.
  std::optional<std::string> unsignedCarrierText(const HighExpr &E,
                                                 int ParentPrec) const;
  /// The expression inside \p E whose conversion to a \p Width-byte integer
  /// gives the same value: integer conversions that keep at least the low
  /// \p Width bytes are looked through.
  const HighExpr &lowBytesSource(const HighExpr &E, uint16_t Width) const;
  /// \p Text, printed for \p E, certainly has an integer type.
  bool integerText(const HighExpr &E, llvm::StringRef Text) const;
  /// Read a scalar's low prefix, checking only the bytes this use observes.
  std::string integerReadText(const HighExpr &E, unsigned Bytes,
                              int ParentPrec);
  /// \p E converted to the integer type \p To, printed as an operand at
  /// \p ParentPrec.  Conversions that keep the bytes \p To holds are left
  /// out, and so is the cast when the text already has that type.
  std::string integerView(const HighExpr &E, const TypeRef &To, int ParentPrec);
  /// \p E, whose low byte is a boolean, as a value C's conversion to a
  /// boolean reads as that one.  The conversion asks whether the whole value
  /// is zero, and a register holds what an earlier value left above the byte.
  std::string booleanText(const HighExpr &E, int ParentPrec = 0);
  /// \p E as the value assigned or returned to the integer type \p To, without
  /// the conversions that C's implicit conversion performs; nullopt when the
  /// text could not be shown to be an integer.
  std::optional<std::string> implicitIntegerConversion(const HighExpr &E,
                                                       const TypeRef &To);
  /// The object of \p Type at \p Address as one C must read, or with
  /// \p Write write, where the program does.
  std::string observedObjectText(const TypeRef &Type, const HighExpr &Address,
                                 bool Write);
  /// \p Value as stored to memory of type \p To with \p Ordering.
  std::string storedValueText(const HighExpr &Value, const TypeRef &To,
                              NdMemoryOrdering Ordering);
  std::string formatReturnExpr(const HighExpr &Expr);
  std::string collapseHiLo(const HighExpr &Expr);
  std::string unwrapCastVar(const HighExpr &E);
  std::string invertCondStr(const HighExpr &E);
  std::string condStr(const HighExpr &E);
  std::string truthOperandStr(const HighExpr &E);
  std::string condStrImpl(const HighExpr &E);
  std::string invertCondStrImpl(const HighExpr &E);
  /// \p E, a choice between a condition and a constant one, as the condition
  /// it is, or as that one's inverse: `a && b == c` for `a ? b == c : 0`. C
  /// evaluates the second operand only where the choice takes it either way.
  /// \p Tested says that only whether \p E is zero matters. None for any other
  /// expression.
  std::optional<std::string> logicalChoiceStr(const HighExpr &E, bool Inverted,
                                              bool Tested, int ParentPrec = 0);
  /// What is known to be set inside the arm of the choice \p E that its
  /// condition takes, or with \p Taken false inside the other.
  std::optional<c_availability::Predicate> availabilityInArm(const HighExpr &E,
                                                             bool Taken) const;
  /// The logical inverse of \p Test as the rendering of \p Node. A value is 0
  /// or 1 and keeps its grouping; only the node a condition is currently
  /// testing may read `!(x == 0)` as plain `x`.
  std::string invertedTruthValue(const HighExpr &Test, const HighExpr &Node,
                                 int ParentPrec);
  /// `!(a <= b && a != b)` is `a >= b`. When both IfElse arms print, Hex-Rays
  /// prefers `if (b > a) else-arm else then-arm`.
  std::optional<std::string> preferGreaterIfElseCond(const HighExpr &E);
  std::string copyForwardName(const std::string &Name) const;
  /// Whether \p E reads a variable whose name is \p Wanted, itself or through
  /// the values already forwarded into it.
  bool anyNameRead(const HighExpr &E,
                   llvm::function_ref<bool(const std::string &)> Wanted) const;
  /// Whether \p E reads \p Name.  A forward that does stands for itself:
  /// printing it in place never ends.
  bool readsThroughForwards(const HighExpr &E, const std::string &Name) const;
  std::optional<std::string>
  forwardedStoreValue(const HighExpr &Addr, const std::string &Printed) const;
  bool isCopyForwardDestination(const MedVar &V) const;
  bool isParamCopy(const HighExpr &E) const;
  /// True when `Name` is an emitted parameter (`arg0`, `this`, `item`, …).
  bool isEmittedParamName(llvm::StringRef Name) const;
  /// Parameter display names (`item`, injected `result`) cannot also name a
  /// frame home. The incoming C parameter already owns that identifier.
  bool isReservedParamDisplayName(llvm::StringRef Name) const;
  /// Whether the unit gives \p Name at file scope to a function or an object
  /// it declares or calls, or to a type it declares a typedef of: a local of
  /// the name would hide it from the function's code.
  bool namesFileScope(llvm::StringRef Name) const;
  /// The names the code of \p Function has at file scope: those of the
  /// routines it calls and of the image's objects it refers to.
  const llvm::StringSet<> &fileScopeNames(const HighFunc &Function) const;
  /// The function of the last answer.
  mutable const HighFunc *FileScopeNamesOf = nullptr;
  mutable va_t FileScopeNamesEntry = 0;
  mutable llvm::StringSet<> FileScopeNames;
  bool isAddressTakenSlot(llvm::StringRef Name) const;
  /// Whether the slot \p Name may change where no statement writes it: through
  /// its address, or in a filter.
  bool slotChangesUnseen(llvm::StringRef Name) const;
  bool hidesAddressTakenParamHome(llvm::StringRef Slot,
                                  const HighExpr &Val) const;
  /// `item = result` / `item = v24` is register-home reuse, not a C
  /// assignment to the incoming parameter.
  bool isIncomingParamReuseAssign(const HighStmt &Stmt) const;
  /// x64 catch funclets receive the parent frame in rdx (`Param` id 1). After
  /// attach that param is not the parent's rdx argument.
  bool isCatchFuncletParentFrame(const MedVar &V) const;
  /// Itanium landing pads and SEH scope bodies run in the printed function;
  /// attached MSVC C++ funclets have their own parameters and return ABI.
  bool exceptionClausesUseFunctionFrame() const;
  bool isRegistrationEstablisherFrame(const MedVar &V) const;
  const HighExpr *parentFrameStoredValue(const HighStmt &Stmt) const;
  std::optional<std::string> copyForwardSource(const HighExpr &E) const;
  bool isHiddenCopyForwardAssign(const HighStmt &Stmt) const;
  /// An unobserved write to a named local, with no other effects.
  struct UnreadFrameWrite {
    const HighStmt &Stmt;
    const HighExpr &Address;
    const HighExpr &Value;
    const std::string &Name;
    int64_t Offset;
  };
  void visitUnreadFrameWrites(
      const HighFunc &Func,
      llvm::function_ref<bool(const std::string &)> Observed,
      llvm::function_ref<void(const UnreadFrameWrite &)> Visit);
  void hideUnusedFrameSlotWrites(const HighFunc &Func);
  void hideX86CallPushSetup(const HighFunc &Func);
  /// What a context save of x86-64 stores of the machine: a general register
  /// at full width, or an SSE register whole (HighC/X86/HighCContextSave.cpp).
  enum class X64MachineRegister { None, General, Vector };
  static X64MachineRegister x64MachineRegister(const MedVar &V);
  /// What an x86-64 function does with the value a register that is no
  /// parameter held at its entry: nothing, only stores of it, or a read.
  enum class X64EntryUse { None, Stored, Read };
  /// Whether an x86-64 function whose entry registers \p Use describes
  /// saves a register no caller gives it a value in: the register
  /// parameters it only stores are then part of a context too.
  static bool
  x64SavesUngivenRegister(llvm::function_ref<X64EntryUse(uint64_t)> Use);
  /// The read of the x86-64 register \p V names as the machine holds it, in
  /// either assembly dialect; empty for any other view.
  static std::string x64MachineRegisterText(const MedVar &V);
  void hideIncrementOnlyLoads(const HighFunc &Func);
  void hideBitClearSlotCopies(const HighFunc &Func);
  void hideCleanupSlotCopyIntoCall(const HighFunc &Func);
  std::optional<std::string>
  namedSlotLoadDisplay(const HighExpr &E, bool *ReadLowBytes = nullptr) const;
  std::optional<std::string> incomingHomeParamName(int64_t Disp) const;
  bool samePeeledAddr(const HighExpr &A, const HighExpr &B) const;
  const HighExpr *asIncrementBase(const HighExpr &Val, int64_t &Delta) const;
  bool incrementBaseMatchesAddr(const HighExpr &Base,
                                const HighExpr &Addr) const;
  bool isInplaceAddStore(const HighStmt &S, int64_t &Delta) const;
  std::string formatInplaceAdd(const TypeRef &Ty, const HighExpr &Addr,
                               int64_t Delta);
  const HighExpr *asAndWithConst(const HighExpr &Val, uint64_t &Mask) const;
  std::string formatBitAndMask(uint64_t Mask, unsigned Size) const;
  std::string formatInplaceAnd(const std::string &Dest, uint64_t Mask,
                               unsigned Size) const;
  bool isInplaceAndStore(const HighStmt &S, uint64_t &Mask) const;
  bool stmtSuppressedAsDead(const HighStmt &Stmt) const;
  bool stmtHiddenFromC(const HighStmt &Stmt) const;
  bool stmtsEffectivelyEmpty(const std::vector<HighStmt> &Stmts) const;
  void markHiddenControlDead(const std::vector<HighStmt> &Stmts,
                             bool Cleanup = false);
  void collectCopyForward(const HighFunc &Func);
  void applyDebugCallSlotTypes(const HighFunc &Func);
  void propagateFrameSlotCopyTypes(const HighFunc &Func);
  void hideInteriorRecordFieldSlots();
  void overlayPackedValueHomes(const HighFunc &Func);
  void collectFieldLoadTypes(const HighFunc &Func);
  /// Spells each forwarded field again once the declarations are settled.
  void respellFieldForwards();
  void collectFieldLoadForward(const HighFunc &Func);
  void collectArgumentDomains(const HighFunc &Func,
                              llvm::ArrayRef<const HighExpr *> Calls,
                              const HighExprSet &Expressions);
  void collectTypedPointerArgDests(const HighFunc &Func);
  void noteDebugExtern(const std::string &Name, const FunctionSym &FS,
                       const HighExpr &Call);
  std::optional<std::string> enumeratorDisplay(const TypeRef &Ty,
                                               uint64_t Val) const;
  TypeRef enumTypeOfExpr(const HighExpr &E) const;
  TypeRef enumTypeForCallArg(const HighExpr &Call, size_t Index,
                             std::optional<uint64_t> Val = std::nullopt) const;
  const std::string *localArgumentConstant(const std::string &Name,
                                           const HighExpr &Value) const;
  std::string argumentOperand(const HighExpr &Owner, const HighExpr &Value,
                              int Precedence);
  bool isForwardableValueExpr(const HighExpr &E) const;
  bool isImageObjectLoad(const HighExpr &E) const;
  bool isTypedMemberLoad(const HighExpr &E) const;
  bool isTypedIndexLoad(const HighExpr &E);
  bool isReloadableLoad(const HighExpr &E) {
    return isImageObjectLoad(E) || isTypedMemberLoad(E) || isTypedIndexLoad(E);
  }
  /// `!(x == 0 || x < 0)` → `!(x <= 0)` so the cond mentions `x` once.
  void foldSignedJleConds(std::vector<HighStmt> &Stmts);
  bool isCxxCatchObjectName(llvm::StringRef Name) const;
  std::optional<std::string> cxxCatchPointerName(const HighExpr &E) const;
  std::optional<std::string> cxxCatchFieldAccess(const HighExpr &Addr) const;
  void collectValueForward(const HighFunc &Func,
                           std::vector<ExprPtr> &CaptureConversions);
  void collectUnusedCallStoreAlias(const HighFunc &Func);
  /// The pairs of the numbered \p Locals of which \p Func sets one while it
  /// may still read the other, the smaller number first; nothing where its
  /// control flow is not known.
  std::optional<std::set<std::pair<unsigned, unsigned>>>
  overwrittenInUse(const HighFunc &Func,
                   const llvm::StringMap<unsigned> &Locals) const;
  void collectCallResultNames(const HighFunc &Func);
  /// \p PrintedFrom receives the expression whose exprStr text is returned.
  std::string printedForwardedVar(const std::string &Name, int ParentPrec,
                                  const HighExpr **PrintedFrom = nullptr);

  //--- Binary expression rendering (HighCExprBinOp.cpp) ---
  std::string renderBinOp(const HighExpr &E, int ParentPrec);
  enum class FoldedRelation { None, GreaterEqual, SwappedGreater };
  std::string renderBinOpOperands(const HighExpr &E, int ParentPrec,
                                  FoldedRelation Fold = FoldedRelation::None);

  //--- State ---
  /// Every member is a value or a pointer into what the writer only reads:
  /// writeFunctionsInParallel copies a prepared writer for each thread.
  RedirectableStream OS;
  /// Declarations skipped because copy forwarding or liveness predicted the
  /// name would not be printed.  Emitted if the rendered body names it anyway.
  /// The C text is built only then: a name that is never printed may carry a
  /// type with no C spelling (a scalable vector temporary).
  struct DeferredDecl {
    TypeRef Type;
    /// Exact declaration text; when empty, `declarationToC(Type, name)`.
    std::string Text;
  };
  std::map<std::string, DeferredDecl> DeferredDecls;
  CProjectionIdentifierAllocator MemoryIdentifiers;
  std::map<std::string, std::string> MemoryTemporaries;
  std::set<std::string> AddressTakenNames;
  std::map<std::string, TypeRef> DeclaredCTypes;
  /// See printedIntegerType.
  std::unordered_map<const HighExpr *, std::pair<uint16_t, bool>>
      PrintedIntegerTypes;
  /// Variables printed as forwarded integer arithmetic of no known C type:
  /// their own types do not decide how the text reads.
  std::unordered_set<const HighExpr *> UntypedArithmeticTexts;
  /// Addresses printed as the `uintptr_t` of a 32-bit target: unsigned
  /// whatever their own types say, and as wide as the host's pointers.
  std::unordered_set<const HighExpr *> AddressNumberTexts;
  /// See signedCarrierResult: the carrier text and its precedence.
  std::unordered_map<const HighExpr *, std::pair<std::string, int>>
      UnsignedCarrierTexts;
  /// Loads printed as a conversion of a wider member (widerMemberRead): the
  /// member's text, for a consumer that converts it otherwise.
  std::unordered_map<const HighExpr *, std::string> WiderMemberTexts;
  /// Calls printed as their declared integer result widened to the register
  /// that carries it: the call alone and its result type, for a consumer of
  /// the result's own bytes.
  std::unordered_map<const HighExpr *, std::pair<std::string, TypeRef>>
      DeclaredResultTexts;
  /// The entry of DeclaredResultTexts that \p E prints, itself or through the
  /// variables a call is printed for, or null.
  const std::pair<std::string, TypeRef> *
  declaredResultText(const HighExpr &E) const;
  CEmitterOptions Opts;
  std::optional<va_t> sourceBodyOrigin(const HighFunc &Function) const {
    if (!Opts.SourceBodyOrigins || Function.Entry)
      return std::nullopt;
    const auto At = Opts.SourceBodyOrigins->find(Function.Name);
    return At == Opts.SourceBodyOrigins->end()
               ? std::nullopt
               : std::optional<va_t>(At->second);
  }
  /// Only native function declarations and frames have this context. Callees
  /// and image types retain the output's shared debug context.
  DebugContext *functionDebugContext(const HighFunc &Function) const {
    if (Function.Entry)
      return Dbg;
    return sourceBodyOrigin(Function) ? nullptr : Dbg;
  }
  DebugContext *Dbg;
  bool NeedsAArch64ShadowStack = false;
  bool GuardAnalysisOnlyFunctions;
  /// When false, emit recovered locals and statements without a C wrapper.
  /// Analysis-only functions nest that listing inside `#if 0` of the trap stub.
  bool EmitFunctionWrapper = true;

  std::set<std::string> ExternFuncs;
  std::map<std::string, const HighFunc *> DefinedFuncs;
  /// The identifiers the unit's code calls or takes the address of.
  std::set<std::string> UnitCallTargets;
  /// True when \p Name is a function this file or the image defines, not a
  /// libc routine of the same name (ntoskrnl implements its own `setjmp`).
  /// A call to the function being written when it is printed as void: its
  /// result cannot be assigned.
  bool isVoidSelfCall(const HighExpr &E) const {
    return E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None &&
           CurrentFunc && InferredVoid &&
           (E.CallAddr == CurrentFunc->Entry ||
            (!E.CallTarget.empty() && E.CallTarget == CurrentFunc->Name));
  }
  bool isOwnFunctionName(llvm::StringRef Name,
                         const std::vector<HighFunc> &Funcs);
  /// The headers writeIncludes included.
  std::set<std::string> IncludedHeaders;
  /// Views remain valid for this writer because its BinaryImage is immutable
  /// for the duration of one emission.
  std::optional<std::unordered_set<std::string_view>> ImageFunctionNames;
  const std::unordered_set<std::string_view> *SharedImageFunctionNames;
  std::map<std::string, const HighFunc *> DefinedFunctionsByIdentifier;
  std::map<va_t, const HighFunc *> DefinedFunctionsByAddress;
  CProjectionIdentifierAllocator GlobalIdentifierAllocator;
  /// The local types' definitions of the records the unit names.
  CRecordDefinitions RecordDefinitions;
  std::map<const HighFunc *, std::string> FunctionIdentifiers;
  /// Checked typed handlers shared by declarations and definitions.
  std::map<const HighFunc *, c_stub::Win32CxxBody> Win32CxxBodies;
  /// Pure jumps to the XMM0 imports admitted by writeForwardDecls.
  std::map<const HighFunc *, c_stub::Win32SSE2Math> Win32MathThunks;
  /// The definitions whose own names are a C library routine's, which they
  /// step aside from (copiesHeaderRoutine, libraryDeclaresDefinition).
  std::set<const HighFunc *> HeaderRoutineCopies;
  /// Linked image callees whose bodies are omitted. Their assembler
  /// labels can match libc, but their signatures belong to the image.
  llvm::StringMap<std::optional<int>> ImageHeaderSymbols;
  /// Whether the signature \p Func is emitted with is one C takes for a
  /// hosted program's main.
  bool takesMainSignature(const HighFunc &Func) const;
  /// Whether \p Func is the main of the whole program the unit is: C allows
  /// its declaration no function specifier, `_Noreturn` among them.
  bool isProgramMain(const HighFunc &Func) const;
  /// Whether an indirect call's raw machine target takes the AArch64
  /// pointer authentication wrapper (__neverd_aarch64_raw_call).
  bool wrapsRawAArch64Calls() const {
    return Opts.TheArch == Arch::AArch64 && !Opts.PortableCarrier;
  }
  /// The C name each defined function's symbol spells, for its comment.
  std::map<const HighFunc *, std::string> FunctionSymbolNames;
  std::map<std::string, std::string, std::less<>>
      FunctionIdentifiersBySourceName;
  std::map<std::string, std::string, std::less<>> ExternalFunctionIdentifiers;
  // External prototypes use projected C names, while call expressions still
  // carry source names. Keep their mapping separate when both _foo and __foo
  // occur in one function.
  std::map<std::string, std::set<std::string>> ExternalCallSources;
  /// What each i386 stdcall routine the image imports pops, by its import
  /// name (c_library::stdcallImportPops).
  c_library::ImportPops StdcallImportPops;
  /// Direct callees whose declarations carry the unit's noreturn proof.
  /// A stop on only some calls stays on those statements instead.
  std::set<std::string> NoReturnCallTargets;
  /// Call identifiers that name an import's slot (importSlotIdentifier):
  /// declared as function pointers, linked by their own names.
  std::set<std::string> ImportSlotIdentifiers;
  /// Import slots the code reads as data (importDataSlotRead), and the
  /// identifiers that read them once declared: a pointer linked by the
  /// slot's own name, or the function pointer a call through it declares.
  std::set<va_t> ImportDataSlotReads;
  std::map<va_t, std::string> ImportDataSlotNames;
  std::map<va_t, TypeRef> ImportDataSlotTypes;
  std::map<std::string, std::string, std::less<>> ExternalSourceIdentifiers;
  /// The identifiers that number a function among others of its name, and
  /// that name (msvcMemberStem).
  std::map<std::string, std::string, std::less<>> NumberedStems;
  /// The identifiers of functions that are not the Microsoft member they look
  /// like (noteFunctionSymbol).
  mutable llvm::StringSet<> OrdinaryFunctions;
  /// The identifiers functionIdentifier() spelled for functions no map
  /// names, and the symbols they stand for (recordSourceNames()).
  mutable std::map<std::string, std::string> ReferencedFunctionSymbols;
  /// The spelling functionIdentifier() gave each source name no map named.
  /// It depends on the name alone, and a call is written many times; the
  /// maps are still read first, so a name a later pass adds keeps its entry.
  mutable llvm::StringMap<std::string> ReferenceIdentifiers;
  /// resolvedFunction()'s answers.
  mutable std::map<va_t, std::optional<FunctionSym>> ResolvedFunctions;
  /// What the debug information states of a call through a pointer, and the
  /// scalars that places where one of them is floating.
  struct StatedCallSite {
    std::optional<FunctionSym> Callee;
    std::optional<FloatingCallArguments> Floating;
  };
  /// statedCallSite()'s answers, by the address of the call.
  mutable std::map<va_t, StatedCallSite> StatedCallSites;
  std::set<va_t> GotoTargets;
  /// How many gotos target each address in the current function.
  std::map<va_t, unsigned> GotoTargetUses;
  /// (address, target) of try-body gotos left out as fall-through exits.
  std::set<std::pair<va_t, va_t>> FallthroughTryExits;
  /// Tries whose empty __except arm resumes where the try falls through, so
  /// the arm prints no jump to its handler.
  std::set<const HighStmt *> FallthroughExceptArms;
  /// The statements, and the loops and switches a `break` leaves, that
  /// c_stub::writeSEHStateReset goes before or behind (planSEHStates).
  std::set<const HighStmt *> SEHLandings;
  std::set<const HighStmt *> SEHLandingsBehind;
  /// The same for the test of a do-while that only such a `continue` reaches,
  /// with the number of the label it jumps to at the end of the body.
  std::map<const HighStmt *, unsigned> SEHLandingsAtTest;
  /// The loop whose body is printing, which a `continue` goes on with.
  const HighStmt *ContinuedLoop = nullptr;
  /// Keep the success continue opposite the break of a failing bridge.
  const HighStmt *ItaniumBreakLoop = nullptr;
  /// While the protected body of a __try prints: the labels where that try
  /// falls through.  A goto there leaves the body as `__leave` does.
  std::vector<va_t> LeaveTargets;
  /// tryLeaveTargets of the try statement writeStmts is about to print.
  std::vector<va_t> NextTryLeaveTargets;
  /// The `__finally` clause being printed, when its jumps leave for the code
  /// around its try (FinallyTransfers).
  struct FinallyClause {
    llvm::ArrayRef<va_t> Exits;
    /// See c_stub::finallyVariable.
    unsigned Number = 0;
    /// While a try of the clause prints that has a `__finally` of its own,
    /// which a jump out runs on its way: the labels behind that try such
    /// jumps go to first, by the number of the exit.
    std::map<size_t, std::string> *Landings = nullptr;
  };
  FinallyClause LeftClause;
  bool FinallyReturns = false;
  /// How many labels of FinallyClause::Landings the function has.
  unsigned FinallyLandings = 0;
  /// The number of \p Target among the exits of LeftClause, or 0.
  size_t finallyExit(va_t Target) const;
  /// The label that the clause's jumps to exit \p Number go to behind the
  /// tries they leave.
  const std::string &finallyLanding(size_t Number);
  /// The statement by which Clang goes on at \p Target from here.
  std::string finallyExitStatement(va_t Target);
  c_stub::SEHTransfer finallyTransfer() const {
    return {std::max<size_t>(LeftClause.Exits.size(), 1), LeftClause.Number};
  }
  /// What the statement of a `__try` with a `__finally` adds for Clang.
  struct FinallyPlan {
    /// The clause leaves for these labels of the code around, or by a return
    /// where there are none (FinallyTransfers).
    bool Transfer = false;
    llvm::ArrayRef<va_t> Exits;
    /// Jumps of the clause around the try out of it run this `__finally` on
    /// their way.
    bool LeavesAround = false;
    /// The clause's one statement where the try itself keeps whether it ended
    /// normally, which that statement asks.
    const HighStmt *Test = nullptr;
    /// The clause runs once, by whichever way comes first.
    bool Once = false;

    c_stub::SEHTransfer transfer(unsigned Number) const {
      return {std::max<size_t>(Exits.size(), 1), Number};
    }
  };
  /// The plan of \p Try inside a clause that leaves for \p Around, if any.
  FinallyPlan planFinally(const HighStmt &Try,
                          llvm::ArrayRef<va_t> Around) const;
  /// The tries inside a `__finally` whose variables the function's own try
  /// statement around them declares, with the numbers that tell them apart.
  std::map<const HighStmt *, unsigned> NestedFinallies;
  /// Declares them around \p Try. False where there are none.
  bool declareNestedFinallies(const HighStmt &Try, const FinallyPlan &Plan,
                              int Indent);
  std::set<const HighExpr *> RegistrationCaptures;
  /// The statements collectRegistrationStatements found.
  std::set<const HighStmt *> RegistrationStatements;
  bool isRegistrationCapture(const HighExpr &Call, bool EH4) const;
  /// The variable that keeps whether the try whose body prints ended normally,
  /// or empty.
  std::string TryEndFlag;
  /// The statement of the clause being printed that asks it, and its variable.
  const HighStmt *FinallyTest = nullptr;
  std::string FinallyTestFlag;
  /// The labels outside its `__finally` that each try's jumps there go to, or
  /// none where the clause returns from the void function.
  std::map<const HighStmt *, llvm::SmallVector<va_t, 1>> FinallyTransfers;
  bool hasWin32HandlerContinuation(const HighFunc &Func) const;
  void planFinallyTransfer(const HighStmt &Stmt);
  /// What \p Func, printed as C, asks of its compiler for a fault that enters
  /// an `__except` (COFFSEHFaults.h). Sets HeldHandlers.
  c_stub::FaultCare careOverFaults(const HighFunc &Func);
  /// The handlers whose `__try`s begin with a hold (COFFSEHHolds.h), and
  /// those of them that a printed one did.
  std::set<va_t> HeldHandlers;
  std::set<va_t> PrintedHolds;
  /// Whether the definition being written has a `__try` that its finished
  /// text tells more of, and what it is finished by.
  bool FinishesText = false;
  std::optional<c_stub::HeldDefinition> Held;
  /// Those of COFFSEHHolds.h that the definitions written since this was last
  /// cleared say.
  c_stub::SEHHoldNames HoldNames;
  /// The names \p Func calls routines by.
  llvm::StringSet<> calledRoutines(const HighFunc &Func) const;
  /// Whether \p Func, printed as \p Tokens, computes with general registers
  /// alone (X86/X64GeneralRegisters.h). It calls the \p Routines.
  bool fitsGeneralRegisters(const HighFunc &Func,
                            llvm::ArrayRef<csyntax::Token> Tokens,
                            const llvm::StringSet<> &Routines) const;
  /// Labels already printed in the current function; C allows each once.
  std::set<va_t> EmittedLabels;
  bool HasCIntrinsics = false;
  /// Handler entry address -> the name its __except arm captures
  /// GetExceptionCode() into, for each handler whose code is read.
  std::map<va_t, std::string> SEHExceptionCodeNames;
  void writeSEHExceptionCodeCapture(va_t HandlerVA, int Indent);
  std::string sehFilterValueText(const HighExpr &Value);
  /// The x87 helpers the output calls, and whether it computes with the
  /// x87 extended `long double`.
  std::set<X87CHelper> X87Helpers;
  std::map<std::tuple<Intrinsic, uint32_t, NdMemoryAddressSpace>, std::string>
      X87ContextHelperNames;
  // Signed IDIV guards by divisor width in bytes. The first use
  // leaves an empty name so a lone check stays inline.
  std::map<unsigned, std::string> X86SignedDivideChecks;
  std::map<std::pair<Intrinsic, unsigned>, std::string> X86FPStateHelpers;
  /// Raises a Windows program's divide error; empty where no division needs it.
  std::string X86DivideErrorHelper;
  /// The two GBA division services differ only in the order of the inputs.
  std::string GBADivisionHelper;
  std::string GBASqrtHelper;
  std::map<std::pair<Intrinsic, unsigned>, std::string> MIPSScalarHelpers;
  bool UsesX87Extended = false;
  /// Checked addition of the dynamic frame's outgoing call storage.
  std::string StackAllocationSizeHelper;
  /// The check for an external, non-returning __stack_chk_fail.
  std::string StackCheckHelper;
  /// The matching lexical check for a frame-backed word on several exits.
  std::string StackExitHelper;
  void writeStackExitHelper(llvm::ArrayRef<HighFunc> Funcs);
  /// Native thread-word notation is local to a simple protected body.
  bool canInlineGuardWord() const;
  bool InlineGuardWord = false;
  /// The bytes a plain access of the C memory type \p Type copies inline: 0
  /// for its whole object, the value's bytes for a bit-precise integer
  /// narrower than its storage on a little-endian target, none when only
  /// the byte-order-aware helper reads it.
  std::optional<unsigned> inlineMemoryBytes(llvm::StringRef Type) const;
  /// Whether plain accesses of the C memory type \p Type go through its load
  /// and store helpers, which copy with memcpy: when no access copies it
  /// inline (inlineMemoryBytes).
  bool accessesThroughHelpers(llvm::StringRef Type) const {
    return !inlineMemoryBytes(Type);
  }
  /// An x87 extended value: what `long double` holds.
  static bool isX87Value(const HighExpr &E);
  /// The x87 helper \p E prints through, if any.
  std::optional<X87CHelper> x87HelperFor(const HighExpr &E) const;
  /// The name of \p Helper, which the output must declare.
  std::string useX87Helper(X87CHelper Helper) const;
  bool NeedsX64SyscallHelper = false;
  bool NeedsX64WindowsSyscallHelper = false;
  /// A function reads a Darwin thread-local variable's address
  /// (Intrinsic::DarwinThreadLocalAddress), whose helper the output defines.
  bool NeedsDarwinThreadLocalHelper = false;
  /// The modeled supervisor calls the output makes, whose helpers it defines.
  std::set<Intrinsic> LinuxSyscallHelpers;
  /// A Windows function renders an <intrin.h>-only intrinsic.
  bool NeedsMsvcIntrinsics = false;
  bool NeedsX86SystemRegisterDispatch = false;
  bool NeedsX86ScalarSystemDispatch = false;
  bool NeedsX86Flags16Dispatch = false;
  bool NeedsX86BoundDispatch = false;
  bool NeedsX86DescriptorStateDispatch = false;
  bool NeedsX86SegmentMoveDispatch = false;
  bool NeedsX86VirtualizationDispatch = false;
  bool NeedsX86SystemStateDispatch = false;
  /// A non-Windows x86 function renders an <x86intrin.h>-only intrinsic.
  bool NeedsGnuX86Intrinsics = false;
  /// A CPUID GCC or Clang compiles, which <cpuid.h> spells.
  bool NeedsCpuid = false;
  /// A Windows function's UD2, which Microsoft's <intrin.h> spells __ud2.
  bool NeedsUd2 = false;
  bool NeedsFEnvAccess = false;
  std::set<std::string> CIntrinsicNames;
  bool NeedsObjCRuntime = false;
  bool NeedsObjCSuper2 = false;
  bool NeedsDarwinLocks = false;
  bool NeedsDarwinBlocks = false;
  bool NeedsDarwinStackGuard = false;
  bool NeedsDarwinStackFailure = false;
  bool NeedsDarwinAffineTransformBridge = false;
  bool NeedsSwiftStringBridge = false;
  std::set<std::string> SwiftBooleanProjectionImports;
  bool NeedsSwiftStringFromNSString = false;
  std::set<std::string> SourceObjectAddressHelpers;
  std::set<std::string> SourceBlockIsaNames;
  std::set<const HighFunc *> SourceAddressDefinitions;
  struct SourceNativeDeclaration {
    const SourceFunctionTypeHint *Signature;
    std::optional<unsigned> VariadicFixedCount;
    bool WeakImport = false;
  };
  std::map<std::string, SourceNativeDeclaration> SourceNativeSignatures;
  std::map<std::string, std::string> SourceRuntimeLinkNames;
  std::map<std::string, std::string> SourceRuntimeDataIdentifiers;
  std::map<std::string, bool> SourceRuntimeDataWeakImports;
  std::set<std::string> ConflictingSourceRuntimeDataIdentities;
  std::map<std::string, bool> SourceCallTermination;
  std::set<std::string> ConflictingSourceNativeSignatures;
  std::map<std::string, FunctionSym> DebugExternSigs;
  std::map<std::string, std::vector<FunctionSym>> DebugExternAlts;
  std::set<std::string> ConflictingDebugExternSigs;
  /// Pointer-to-class TPI callees whose call sites pass a real hidden result.
  std::set<std::string> DebugExternHiddenSret;
  std::set<std::string> MemoryTypes;
  std::map<std::tuple<unsigned, unsigned, bool>, std::string>
      FloatToIntegerHelpers;
  /// The helper rounding a float of the bits it holds to the nearest
  /// integral value, ties to even, whatever the rounding mode
  /// (c_float::writeRoundEven), by those bits (16, 32 or 64).
  std::map<unsigned, std::string> RoundEvenHelpers;
  /// IEEE minimum and maximum by operation and scalar byte width.
  std::map<std::pair<NdOp, unsigned>, std::string> FloatExtremaHelpers;
  /// The helper counting a zero's leading zeros as its width, by the bits it
  /// counts in (32 or 64).
  std::map<unsigned, std::string> LeadingZeroHelpers;
  /// The helper of each x86 saturating lane operation and lane width
  /// (X86SaturatingLanes.def).
  std::map<std::pair<Intrinsic, unsigned>, std::string> SaturatingLaneHelpers;
  /// Compact calls retain the original memory word in a shared C definition.
  std::map<uint32_t, std::string> AArch64MemoryHelpers;
  /// The scalar LSE builtins of NeverD's Clang the output calls, each given
  /// a definition for other compilers (ScalarLSEFallbacks.def).
  std::set<Intrinsic> ScalarLSEBuiltins;
  std::map<std::string, unsigned> PartialIntegerBytes;
  std::set<std::pair<std::string, NdMemoryAddressSpace>> SegmentedMemoryTypes;
  std::set<std::tuple<std::string, NdMemoryOrdering, NdMemoryAddressSpace>>
      AtomicLoadTypes;
  std::set<std::tuple<std::string, NdMemoryOrdering, NdMemoryAddressSpace>>
      AtomicStoreTypes;
  /// Segmented atomics and intrinsics need Clang's address-space builtins.
  bool RequiresClangAddressSpaces = false;
  bool WritesMISA = false;
  /// The scalars ordinary loads and stores access, which are declared when
  /// UseUnalignedPointers is set.
  c_memory::AccessedScalars AccessedScalars;
  /// The aliases were declared; an access spelled through one needs that.
  bool UnalignedTypesWritten = false;
  bool Has256BitInteger = false;
  bool Has512BitInteger = false;
  /// A 16-byte integer on a target whose C has no __int128, which the
  /// prelude then spells as the C23 _BitInt(128).
  bool Int128AsBitInt = false;

  HighCAnalysisState Analysis;
  bool InferredVoid = false;
  /// Address of the statement whose text is being written. A nested
  /// statement with no address keeps the enclosing one.
  va_t EmittingAddr = 0;
  TypeRef FuncReturnType;
  const PreparedPortableX87Function *PortableInterface = nullptr;
  std::string renderPortableX87Call(const HighExpr &Expr);
  const HighFunc *CurrentFunc = nullptr;
  /// What the unit's functions and objects hold of the numbers of values, and
  /// what they and its own variables hold in the function last asked about.
  HeldValueNumbers FileScopeNumbers;
  mutable HeldValueNumbers ValueNumbers;
  mutable const HighFunc *ValueNumbersOf = nullptr;
  mutable va_t ValueNumbersEntry = 0;
  /// The parameter bindings and emitted types of the function last asked
  /// about.
  mutable const HighFunc *ParamCacheOf = nullptr;
  mutable va_t ParamCacheEntry = 0;
  mutable std::vector<DebugParamBinding> ParamBindings;
  mutable std::vector<TypeRef> EmittedParamTypes;
  mutable std::vector<std::string> ParamDebugNames;
  /// The debug type of what each parameter holds whole (boundParamType).
  mutable std::vector<TypeRef> BoundParamTypes;
  /// Whether an original or debug parameter can supply a record declaration.
  /// Completion fills record fields, so unnamed/incomplete records count too.
  mutable bool HasRecordParamTypes = false;
  /// The convention's rules placed the cached function's debug parameters
  /// by where they arrive, rather than by position.
  mutable bool ParamsPlaced = false;
  /// One of the cached function's recovered parameters is its MSVC hidden
  /// result pointer, found where it arrives (bindIndirectReturnByLocation).
  mutable bool IndirectReturnPlaced = false;
  static bool hasDebugParamConvention(const FunctionSym &Function) {
    return Function.PlatformConvention ||
           Function.CallConv == DebugCallConv::GoRegisterABI;
  }
  /// Fills the cache for \p Func.
  void bindParams(const HighFunc &Func) const;
  /// Binds \p Func's parameters where each arrives under \p FS with its
  /// hidden result pointer in its place, where the recovered parameters
  /// are not the declaration's and that pointer; false where they are or
  /// the pointer is not among them.
  bool bindIndirectReturnByLocation(const HighFunc &Func,
                                    const FunctionSym &FS) const;
  /// emittedParamIndices' answers, which walk the function's body.
  mutable std::map<std::pair<const HighFunc *, va_t>, std::vector<size_t>>
      EmittedParamIndices;
  /// The functions whose emittedParamIndices are being computed, whose calls
  /// another's walk takes as passing every operand.
  mutable std::set<const HighFunc *> ParamIndicesInProgress;
  CSourceRecorder *SourceRecorder = nullptr;
  /// Win64 hidden sret parameter name (`result`) when TPI returns a class.
  std::string IndirectReturnName;
  bool PrintedIndirectReturn = false;
  bool highIRIncludesIndirectReturn(const HighFunc &Func,
                                    const FunctionSym &FS) const;
  /// Win64 members keep `this` in rcx; the hidden sret pointer is rdx.
  bool isWin64MemberIndirectReturn(const FunctionSym &FS) const;
  int indirectReturnParamId(const FunctionSym &FS) const;

  struct NamedFrameSlot {
    std::string Name;
    TypeRef Type;
    /// Call-site pointee (`ArgList* args`) kept even when PDB `Type` is richer
    /// (`TPtr`). Interior stores prefer this overlay (`values_` vs `p`).
    TypeRef CallType;
    /// Largest constant byte count when every use of the address is a
    /// noncapturing byte transfer. Zero for any other address use.
    uint64_t BorrowedBytes = 0;
    bool AddressTaken = false;
    bool UsedAsMemory = false;
    /// An `__except` expression writes it, whenever the body it guards raises.
    bool FilterWrites = false;
    /// A run-time choice (`(p & m) | (&slot & ~m)`, `csel` between slots)
    /// picks this slot's address for accesses of the slot's width: it stays a
    /// named local whose address the choice takes, and its writes are kept.
    bool Chosen = false;
    /// For a slot that shares bytes with others: the name of the storage that
    /// holds them all, this slot's byte offset in it, and its access through
    /// it, `(*(T *)((char *)&outer + k))`.
    std::string Outer;
    int64_t OuterOffset = 0;
    std::string Interior;
    /// When no single slot covers an overlapping group, the group's first
    /// slot declares the storage as this many bytes.
    int64_t RegionBytes = 0;
    /// Width of the narrowest store at this displacement, 0 if none.
    unsigned MinStoreSize = 0;
  };
  std::map<int64_t, NamedFrameSlot> FrameSlots;
  // Valid between slot-name mutations. Offsets preserve the original lookup
  // order when two slots have the same display name.
  std::optional<llvm::StringMap<llvm::SmallVector<int64_t, 1>>>
      FrameSlotOffsetsByName;
  void indexFrameSlotNames();
  /// A frame address escapes: it is a value the function computes with,
  /// stores or passes, or a run-time choice picks frame bytes.  The frame is
  /// then one object, and a pointer derived from that address may reach
  /// every slot, not only the one whose address it took.
  bool FrameAddressEscapes = false;
  /// Slot identity retained for value forwarding and catch-object recovery
  /// after their memory representation switches to stack_storage.
  std::map<int64_t, NamedFrameSlot> FrameStorageSlots;
  /// Name lookup for the same immutable snapshot, rebuilt at its owner.
  llvm::StringMap<int64_t> FrameStorageSlotOffsets;
  void setFrameStorageSlots(std::map<int64_t, NamedFrameSlot> Slots);
  const std::pair<const int64_t, NamedFrameSlot> *
  frameStorageSlotNamed(llvm::StringRef Name) const;
  /// Frame storage prints as one record laid out like its bytes, and every
  /// frame access or address with a certified displacement names a member:
  /// - the widest accesses at a displacement, when they cover every access
  ///   overlapping them at an offset aligned to their width, make a scalar
  ///   member: `stack_storage.var_mA0`;
  /// - the other accesses inside it are views of its bytes:
  ///   `*(uint32_t *)&stack_storage.var_mA0`,
  ///   `*(int8_t *)((uint8_t *)&stack_storage.var_mA0 + 2)`;
  /// - accesses that straddle each other, and frame addresses the function
  ///   takes outside any member, make a byte array that runs to the next
  ///   member: `(uintptr_t)&stack_storage.var_m218`.
  /// A same-width read of the other signedness converts the member. A
  /// debug object of another type keeps its bytes raw, as in LLVM C.
  struct FrameRecordMember {
    std::string Name;
    /// The scalar type, or null for a byte array.
    TypeRef Type;
    uint64_t Size = 0;
    /// A local of its own rather than a member: the function hands on no
    /// address of the frame region it lies in (splitFrameStorage).
    bool Alone = false;
  };
  std::map<int64_t, FrameRecordMember> FrameRecordMembers;
  /// The bytes of the frame's objects that no member holds and something uses
  /// all the same, by entry displacement: those an access of the function
  /// covers, and those an address it hands on leads to.
  FrameByteSet FrameReadBytes, FrameReachedBytes;
  /// Entry displacement of the first byte of the emitted record, where the
  /// record holds the whole frame.
  int64_t FrameRecordStart = 0;
  /// The storage where it leaves out the bytes that hold no object. Without a
  /// value it holds the whole frame as the original laid it out.
  std::optional<FrameStorage> CompactStorage;
  /// The place of the byte at \p Disp in the storage, or of the first past a
  /// run that ends there. Storage that leaves bytes out may hold neither.
  std::optional<uint64_t> frameStorageOffset(int64_t Disp) const;
  /// Keep in the storage only the runs of \p Regions the function hands on an
  /// address of, those with one of the \p Alignments the storage keeps their
  /// place against, and make the members of the others locals of their own.
  void splitFrameStorage(llvm::ArrayRef<FrameRegion> Regions,
                         llvm::ArrayRef<uint64_t> Alignments,
                         uint64_t FrameBaseOffset, bool NamesBase);
  /// Whether every byte \p Func goes to from a frame address through its
  /// variables lies in the one of \p Runs the address points into. The
  /// frame's regions hold that for each address that has several places.
  /// Where the function showed that one has a single place, the address says
  /// so itself: one that a variable still carries here is none the storage can
  /// be divided under. Nor is one that moves by what nothing here follows,
  /// unless the regions are \p Indexed: one of them then holds all it reaches.
  /// \p Prints says whether a statement's text appears.
  bool frameAddressesKeepTheirRuns(
      const HighFunc &Func, llvm::ArrayRef<FrameRegion> Runs, bool Indexed,
      llvm::function_ref<bool(const HighStmt &)> Prints) const;
  /// Writes the record of the storage's members in \p Pieces, \p Size bytes.
  /// Up to the closing brace, and aligned to \p Alignment bytes.
  void writeFrameRecord(llvm::StringRef Tag, llvm::ArrayRef<FramePiece> Pieces,
                        uint64_t Size, uint64_t Alignment);
  /// Declares the storage that leaves bytes out, and returns the declaration
  /// of its base for a body that names it.
  std::string writeSplitFrameStorage(const HighFunc &Func,
                                     const std::string &FrameBaseInit);
  /// The member at \p Addr that holds a record's pointer an out-parameter
  /// stores (collectFrameRecordMembers), read whole or at its address.
  const FrameRecordMember *statedFrameRecordMember(const HighExpr &Addr,
                                                   uint16_t AccessSize) const;
  /// The pointer to a named record that a call's `T **` parameter \p Index
  /// stores where it points; null for another parameter.
  TypeRef outParameterRecordPointer(const HighExpr &Call, size_t Index) const;
  /// What each slot was named before frame storage replaced it.
  std::map<int64_t, std::string> FrameSlotNamesBeforeStorage;
  /// The members of the storage, which leaves out every byte outside
  /// \p Regions where each access and address the function forms lies in one.
  void collectFrameRecordMembers(const HighFunc &Func, int64_t FrameBaseOffset,
                                 uint64_t StorageSize,
                                 const FrameRegions &Regions);
  /// A type a member holds or a view reads: a float, a double, or an integer
  /// of a C scalar's width.
  bool frameRecordScalar(const TypeRef &T) const;
  bool frameRecordInteger(const TypeRef &T) const;
  bool frameRecordWideInteger(const TypeRef &T) const;
  /// The member holding the bytes [\p Disp, \p Disp + \p Size), and its
  /// displacement.
  const std::pair<const int64_t, FrameRecordMember> *
  frameRecordMemberHolding(int64_t Disp, uint64_t Size) const;
  /// The lvalue an access of type \p Ty at \p Disp writes or reads: the
  /// member itself or a view of its bytes.
  std::optional<std::string> frameRecordLvalue(int64_t Disp,
                                               const TypeRef &Ty) const;
  /// The value a load of type \p Ty at \p Disp reads, converted when it
  /// reads a whole member that differs only in signedness.
  std::optional<std::string> frameRecordRvalue(int64_t Disp,
                                               const TypeRef &Ty) const;
  /// The address of \p Disp as an operand of a pointer cast, named by the
  /// member holding it: `&stack_storage.var_mA0`, else `(frame_base - 160)`.
  std::string frameRecordPointer(int64_t Disp) const;
  /// The address of \p Disp as an integer: `(uintptr_t)&stack_storage.var_mA0`,
  /// else `(frame_base - 160)`.
  std::string frameRecordAddress(int64_t Disp) const;
  /// The lvalue a slot of type \p Ty at \p Disp names once the storage
  /// replaces it, or a region of \p RegionBytes bytes there.
  std::string frameStorageView(int64_t Disp, const TypeRef &Ty,
                               int64_t RegionBytes) const;
  /// The address \p E computes, of \p Disp, as frameRecordAddress prints it.
  std::string frameAddressText(const HighExpr &E, int64_t Disp);
  /// Writes the store of \p Value, of type \p Ty, at \p Addr as the frame
  /// record's member or bytes there, if a member holds them.
  bool writeFrameRecordStore(const HighExpr &Addr, const TypeRef &Ty,
                             const HighExpr &Value, int Indent,
                             llvm::function_ref<std::string()> ValueText);
  /// The type a member holds an access of type \p Ty as: a scalar's own, or
  /// for a pointer of the host's width, the unsigned integer its bits are.
  TypeRef frameRecordCarrier(const TypeRef &Ty) const;
  /// \p Value, of type \p Ty, as the member's carrier holds it.
  std::string frameRecordStored(const TypeRef &Ty, std::string Value) const;
  /// The value a load of type \p Ty at \p Disp reads from the record.
  std::optional<std::string> frameRecordRead(int64_t Disp,
                                             const TypeRef &Ty) const;
  /// The pointer to the \p Size bytes at \p Addr, when a member holds them.
  std::optional<std::string> frameRecordBytes(const HighExpr &Addr,
                                              uint64_t Size) const;
  /// The lvalue an access of type \p Ty at \p Addr names: what a store or
  /// an in-place update writes.
  std::optional<std::string> frameRecordMember(const HighExpr &Addr,
                                               const TypeRef &Ty) const;
  /// The value a load of type \p Ty at \p Addr reads, converted when the
  /// member it reads whole differs only in signedness.
  std::optional<std::string> frameRecordMemberValue(const HighExpr &Addr,
                                                    const TypeRef &Ty) const;
  std::map<std::string, int64_t> FrameAliases;
  /// The aliases the declaration pass found in each definition
  /// (collectMemoryTypes); a definition with none has no entry.  The analysis
  /// passes that run before a definition collects its frame slots read them,
  /// so every copy of the writer that prints definitions shares the table.
  std::shared_ptr<const std::unordered_map<const HighFunc *,
                                           std::map<std::string, int64_t>>>
      DeclaredFrameAliases;
  /// Bounds nested alignment-to-base certification as well as flat offsets.
  mutable unsigned FrameDisplacementDepth = 0;
  /// Slot names and interior accesses that share storage with another slot;
  /// copy forwarding must not treat them as independent variables.
  std::set<std::string> SharedFrameStorage;
  /// A dynamic address derived from a known frame alias uses the same byte
  /// storage as fixed stack accesses. Keep the alias displacement at uses.
  bool ProjectFrameAliasesIntoStorage = false;
  /// Names assigned both a member address and a frame slot (join PHI).
  std::set<std::string> AmbiguousFrameAliases;
  std::map<std::string, std::string> CopyForward;
  /// Dest assigned in more than one statement (if/else join PHI).
  std::set<std::string> JoinPhiNames;
  /// Temps that only carry `this->field` print as the member at each use.
  std::map<std::string, std::string> FieldForward;
  /// Original load expressions whose field spelling is forwarded at each use.
  std::map<std::string, const HighExpr *> FieldForwardSources;
  std::map<std::string, TypeRef> FieldForwardTypes;
  struct ArgumentLocal {
    TypeRef View;
    const HighExpr *Destination;
  };
  std::map<std::string, ArgumentLocal> ArgumentLocals;
  /// Temps used as a named-class pointer arg (`CStringT_dtor(v26)`).
  std::map<std::string, TypeRef> PointerArgDestTypes;
  /// Single-use call / image-global loads print at the use, not as a temp.
  std::map<std::string, const HighExpr *> ValueForward;
  /// The node whose truth, not value, the enclosing condition reads.
  const HighExpr *TruthTested = nullptr;
  /// Values assigned to each printed variable name in the current function,
  /// built on first use by incrementBaseMatchesAddr.
  mutable std::unordered_map<std::string, std::vector<const HighExpr *>>
      AssignedValuesByName;
  mutable bool AssignedValuesIndexed = false;
  /// imageFunctionNameAt's answers.
  mutable std::unordered_map<va_t, std::string> ListedFunctionNames;
  /// resolvedCallTarget's answers, by call address.
  struct ResolvedCallTarget {
    bool Indirect;
    std::string Target;
    std::string Name;
  };
  mutable std::unordered_map<va_t, llvm::SmallVector<ResolvedCallTarget, 1>>
      ResolvedCallTargets;
  /// callIdentifier's answers while the unit's definitions are written, by
  /// call address. Every identifier it reads is declared once the forward
  /// declarations are written (writeForwardDecls) and no definition adds
  /// one; the passes before them still do, so they compute each answer.
  struct CallIdentifierAnswer {
    bool Indirect;
    size_t Arguments;
    std::string Target;
    std::string Identifier;
  };
  mutable std::optional<
      std::unordered_map<va_t, llvm::SmallVector<CallIdentifierAnswer, 1>>>
      CallIdentifiers;
  /// Printed aliases for captured call results and selected record pointers.
  std::map<std::string, std::string> ProjectedResultNames;
  /// The declaration stays at its original assignment and source location.
  const HighStmt *PointerInitializer = nullptr;
  std::map<std::string, TypeRef> CallResultTypes;
  struct CxxThrowPrint {
    std::string Type;
    std::vector<const HighExpr *> Args;
  };
  std::map<const HighStmt *, CxxThrowPrint> CxxThrowPrints;
  std::map<const HighEHClause *, std::string> CxxCatchNames;
  /// Frame displacement of each named catch object's slot.
  std::map<int64_t, std::string> CxxCatchObjectDisps;
  /// Catch objects in scope at the statement being written: the clauses
  /// whose bodies enclose it.
  std::vector<std::string> OpenCatchObjects;
  std::set<std::string> HiddenCxxCtorIdentifiers;
  std::set<std::string> CatchAliasTemps;
  /// Destinations whose only assignments are Undef / unknown copies of those.
  /// Assigns are hidden; observable uses diagnose missing state.
  std::set<std::string> UnknownOnlyNames;
  /// AArch64 and x86-64 entry register offsets named as the architectural
  /// register: general registers, and the vector registers stored with
  /// them (SSE's on x86-64, Q and D views on AArch64). Empty unless
  /// collectCapturedEntryRegisters proved a context save.
  std::set<uint64_t> CapturedEntryRegisters;
  bool HasInterruptedEntry = false;
  /// The function only stores the frame pointer it was entered with: its
  /// caller's frame (collectCapturedEntryRegisters), on x86-64 and AArch64.
  bool CapturedCallerFrame = false;
  /// The x86 function saves the frame pointer it was entered with where its
  /// code reads it back: that register is its caller's frame, which
  /// __builtin_frame_address(1) reads (collectCapturedEntryRegisters).
  bool SavesCallerFrame = false;
  /// Each action address of the image's direct MSVC x86 C++ frames' unwind
  /// maps, with the entry of the one frame that names it (InvalidVA where
  /// more than one does).  Built once per unit, before definitions.
  std::map<va_t, va_t> X86UnwindActionParents;
  /// x86UnwindActionParent of the function being written.
  va_t UnwindActionParent = InvalidVA;
  /// Peeled entry-Q nodes that are the value of a store or a store intrinsic.
  std::unordered_set<const HighExpr *> EntryVectorSpills;
  /// Availability of mixed known/unknown integer PHIs and their copies.
  std::map<std::string, std::string> DeferredUnknownFlags;
  /// Only values reached by a partially available scalar need a byte count.
  /// Other deferred locals use their ordinary boolean flag.
  std::map<std::string, unsigned> DeferredPartialWidths;
  std::string deferredReadTest(const std::string &Name,
                               unsigned Bytes = 0) const;
  /// Constant availability on this path: true for a complete payload,
  /// false for none. A partial write, join or new entry loses the fact.
  std::map<std::string, bool> DeferredFlagConstants;
  bool ReadingDeferredPayload = false;
  /// FS/GS operands are offsets, not addresses in the flat image. Only the
  /// arithmetic producing the offset inherits this context.
  bool InSegmentOffset = false;
  /// The table address in the memory operand being printed, not other
  /// uses of the same constant (including a text argument).
  const HighExpr *IndexedAddressOperand = nullptr;
  /// Only writeStmt establishes an observation point. Expressions moved by
  /// a statement-list rewrite must not borrow an enclosing statement's facts.
  const HighStmt *EmittingStmt = nullptr;
  /// Only the first keyword shares the preceding "else" line. Keep the
  /// ordinary statement observer and arm-local dataflow for the child.
  const HighStmt *ElseIf = nullptr;
  struct DeferredAssignment {
    c_availability::FlagWrite Availability;
    std::string Source;
    unsigned PrefixDemand = 0;
  };
  DeferredAssignment deferredAssignment(const HighExpr &Value) const;
  void buildAvailabilityFlow(const HighFunc &Func);
  bool deferredValueAvailable(llvm::StringRef Name);
  std::optional<c_availability::Graph> AvailabilityFlow;
  llvm::DenseMap<const HighStmt *, c_availability::Point> AvailabilityPoints;
  llvm::StringMap<c_availability::Value> AvailabilityValues;
  llvm::DenseMap<const HighExpr *, c_availability::Predicate> SelectTests;
  std::optional<c_availability::Predicate> SelectedArm;
  /// Names that appear as assign destinations in this function.
  std::set<std::string> AssignedNames;
  /// Temps assigned a pointer/string/frame address (copy/string ctor src).
  std::set<std::string> CtorSourceNames;
  /// C identifiers actually emitted by `emitLocalDecls` / frame slots.
  std::set<std::string> DeclaredCNames;
  std::map<std::string, std::string> ReachingCatchPtrs;
  std::map<std::string, std::string> ReachingCatchFields;
  struct CatchAliasBinding {
    std::string Name;
    bool IsPointer = false;
  };
  /// Exact definitions certified before named slots become backing storage.
  std::map<const HighStmt *, CatchAliasBinding> CatchAliasDefinitions;
  void foldCxxThrowConstructors(const HighFunc &Func);
  void discoverHiddenCxxThrowCtors(const std::vector<HighFunc> &Funcs);
  void nameCxxCatchObjects(const HighFunc &Func);
  void noteCatchReaching(const HighStmt &Stmt);
  void simulateCatchReaching(const HighFunc &Func);
  std::map<int, std::string> ParamDisplayNames;
  /// Whether a scope table of the unit or of the image names \p Entry as an
  /// out-of-line termination handler or filter callback.  The runtime enters
  /// one with its parent's callee-saved registers restored, so a register it
  /// never sets holds the parent's value, which addresses no slot of the
  /// callback's own.  The tables are read on the first question, once per
  /// unit: a view rarely asks, and a large image's tables cost a view that
  /// reads them all a quarter of a millisecond.
  bool isOutOfLineSEHCallback(va_t Entry) const;
  mutable std::optional<std::set<va_t>> OutOfLineSEHCallbacks;
  const std::vector<HighFunc> *SEHCallbackUnit = nullptr;
  bool InEHClauseBody = false;
  bool InSEHFinally = false;
  bool IndirectFrameRecord = false;
  /// Whether the function prints a `__finally` on 32-bit x86. A frame that is
  /// not split is then aligned by hand (win32AlignedStorage).
  bool Win32Cleanup = false;
  std::string frameMemberName(const FrameRecordMember &Member) const {
    if (Member.Alone)
      return Member.Name;
    return kFrameStorageName.str() + (IndirectFrameRecord ? "->" : ".") +
           Member.Name;
  }
  bool FrameStorageActive = false;
  /// C++ destructor unwind funclets `ret` to the personality, not the parent.
  bool InCxxCleanupBody = false;

  struct ImageObject {
    std::string Name;
    /// The name the user, debug information or a symbol gives it, which
    /// \ref Name is spelled from; empty for a name the emitter made.
    std::string Symbol;
    /// The symbol its name is spelled from, as its language spells it, for
    /// the comment that declares it; empty when the name is the symbol.
    std::string Readable;
    TypeRef Type;
    TypeRef DebugType;
    std::set<uint16_t> MemoryWidths;
    /// The code stores to it.
    bool Written = false;
    /// The type stands in for one the code never read or wrote it with: any
    /// access's type replaces it.
    bool WeakType = false;
    /// The code calls or jumps through the pointer it holds.
    bool CallSlot = false;
    /// The code uses its address as a value, not only to access it there.
    bool AddressTaken = false;
    /// The code tells a string by its address: every use names the object,
    /// which a literal of the same text is not.
    bool Compared = false;
    bool UsesOriginalAddress = false;
    /// The image relocates pointer slots inside it: each holds an address.
    bool HoldsPointers = false;
    /// The code can walk from this address in either direction in a larger
    /// object. Even the last text in the object must retain its offset.
    bool NeedsEnclosingStorage = false;
    /// A string referenced by its address alone: declared as its array, with
    /// \ref ArrayBytes elements' bytes, initialized by the string.
    std::optional<ImageCString> String;
    uint64_t ArrayBytes = 0;
    /// A pointer slot only loaded, holding the address of a read-only string:
    /// declared as that string's pointer, initialized by its literal.
    std::optional<ImageCString> PointsTo;
    /// The code indexes the object (`table[i]`): its whole extent, as the
    /// image's symbol sizes it, is declared, as bytes.
    uint64_t IndexedBytes = 0;
    /// The unit defines the object whole, of the type the debug information
    /// declares it with (\ref Type): an access prints as the member or the
    /// element it reaches (declaredPartAt), any other through its bytes.
    bool Declared = false;
    /// Of a declared object, each address the code reaches in it with the
    /// bytes it reaches from there.
    std::map<va_t, uint64_t> Reached;
    /// A view initializes only the parts of a long declared object it
    /// reaches, each by an address that is a constant.
    bool PartsOnly = false;
    /// The widest atomic access (an ordered load or store, or a
    /// read-modify-write) at its address: C keeps it as aligned as the image.
    uint16_t AtomicBytes = 0;
    /// The widest alignment an access at its address requires (an aligned
    /// vector move faults on a misaligned address): C keeps it as aligned
    /// as the image.
    uint16_t AlignedBytes = 0;
    /// The widest access through an address the code moves over the object,
    /// or the alignment such an access requires; zero where none is moved.
    uint16_t WalkedBytes = 0;
    /// The alignment C gives the object. Bytes an address moves over keep
    /// their address's residue of the strictest one, whatever reads them.
    uint16_t alignment() const {
      return WalkedBytes && !Declared
                 ? std::max<uint16_t>(AlignedBytes,
                                      limits::kMaxEmbeddedDataAlignment)
                 : AlignedBytes;
    }
    /// The C library header that declares the object, as <stdio.h> does
    /// stdin, whose copy the image holds (LibCDataObjects.def): the unit
    /// includes it and declares no object of its own, and the object has the
    /// type the header gives it (HeaderType).  Empty for any other object.
    std::string Header;
    TypeRef HeaderType;
    /// A header's object whose type is none HighC holds, a record's or an
    /// array's (<netinet/in.h>'s in6addr_loopback): the unit reaches it
    /// through its bytes.
    bool HeaderBytes = false;
  };
  std::map<va_t, ImageObject> ImageObjects;
  /// The address of each object that has a type by the name C gives it, once
  /// all have one.
  std::optional<llvm::StringMap<va_t>> ImageObjectsByName;
  /// Whether the unit defines an object as the debug information declares it
  /// (ImageObject::Declared).
  bool HasDeclaredObjects = false;
  /// Whether the unit defines the image's objects as the debug information
  /// declares them.
  bool definesDeclaredObjects() const;
  /// Makes one object, of its declared type, of all the unit reaches in each
  /// data object whose type the debug information states, where C can define
  /// it so: the declaration names every byte that is not zero, and gives
  /// every access the alignment it needs.  Returns whether it changed an
  /// object.  \p Declined keeps the objects it leaves as they are, \p Copied
  /// those the dynamic loader initializes, and \p Guards the alignment the
  /// code tests an address for.
  bool adoptDeclaredObjects(std::set<va_t> &Declined,
                            const std::map<va_t, std::string> &Copied,
                            const std::map<va_t, uint16_t> &Guards);
  /// What the unit asks of the bytes of one object.
  struct DeclaredObjectUse {
    std::map<va_t, uint64_t> Reached;
    /// The strictest alignment an access or a guard in it needs.
    uint64_t Alignment = 1;
    bool Written = false;
    bool AddressTaken = false;
    bool HoldsPointers = false;
    /// An address that varies, or that the code hands on, reaches all of it.
    bool Whole = false;
    /// The widest access through an address that moves over it
    /// (ImageObject::WalkedBytes).
    uint16_t WalkedBytes = 0;
  };
  /// The use of the object from \p Begin to \p End, or none where a part of
  /// it is another object of its own.
  std::optional<DeclaredObjectUse>
  declaredObjectUse(va_t Begin, va_t End,
                    const std::map<va_t, uint16_t> &Guards) const;
  bool canDefineDeclared(va_t Begin, const TypeRef &Type,
                         const DeclaredObjectUse &Use);
  bool definesPartsOnly(va_t Begin, const TypeRef &Type,
                        const DeclaredObjectUse &Use) const;
  bool takeDeclaredObject(va_t Begin, va_t End, const TypeRef &Type,
                          const DeclaredObjectUse &Use);
  /// Makes the declared object \p Obj the bytes it is.
  static void dropDeclaredObject(ImageObject &Obj);
  /// The type of the object the debug information declares at \p Address
  /// with \p Bytes bytes, where the unit can define one of that type; asks
  /// for the records the unit lacks for it (wantRecord).
  TypeRef definableObjectType(va_t Address, uint64_t Bytes);
  /// The object of a declared type that holds \p Address, or null.
  const std::pair<const va_t, ImageObject> *
  declaredObjectAt(va_t Address) const;
  /// Whether the unit notes an object at \p Address, or a part of a declared
  /// one, which a constant of no known provenance is then the address of.
  bool notesImageObject(va_t Address) const;
  /// A part of a declared object, the object itself, a member or an element,
  /// as C names it, and its type.
  struct DeclaredPart {
    std::string Text;
    TypeRef Type;
    /// How far into the part an address lies.
    uint64_t Offset = 0;
  };
  /// The object that holds \p Address, or of an array the element, which is
  /// no array itself.
  std::optional<DeclaredPart> declaredElementAt(va_t Address) const;
  /// The part at \p Address an access of \p AccessSize bytes and \p Class
  /// reads or writes, as typedMemberAccess chooses a record's member.
  /// Without a size the outermost part that begins there and is no array,
  /// or with \p EnterNestedAtZero the innermost.
  std::optional<DeclaredPart>
  declaredPartAt(va_t Address, uint16_t AccessSize, bool EnterNestedAtZero,
                 NdAccessClass Class = NdAccessClass::Unknown) const;
  /// The part of \p Part that declaredPartAt chooses, \p Part being an
  /// object or an element that is no array.
  std::optional<DeclaredPart> declaredPartIn(DeclaredPart Part,
                                             uint16_t AccessSize,
                                             bool EnterNestedAtZero,
                                             NdAccessClass Class) const;
  /// An address as the sum it is: its constants, with the one that is a
  /// declared object's address, and each term that varies, times a stride.
  struct DeclaredObjectSum {
    va_t Constant = 0;
    std::vector<std::pair<const HighExpr *, uint64_t>> Indexes;
  };
  std::optional<DeclaredObjectSum>
  declaredObjectSum(const HighExpr &Addr) const;
  /// The part of a declared object that an address which varies reaches: the
  /// subscripts that vary, and what C writes after the last of them.
  struct DeclaredElement {
    struct Subscript {
      /// What C writes before it.
      std::string Before;
      const HighExpr *Index = nullptr;
      /// The element the constant part of the address lies in.
      uint64_t First = 0;
    };
    std::vector<Subscript> Subscripts;
    std::string After;
    TypeRef Type;
  };
  /// The element or the member of one that an access of \p AccessSize bytes
  /// and \p Class reaches in a declared object by an address that varies:
  /// each term indexes the array whose elements lie its stride apart.
  /// Without a size the outermost part that begins there and is no array.
  std::optional<DeclaredElement> declaredElement(const HighExpr &Addr,
                                                 uint16_t AccessSize,
                                                 NdAccessClass Class) const;
  /// declaredElement as C spells it.
  std::optional<TypedIndexAccess> declaredIndexAccess(const HighExpr &Addr,
                                                      uint16_t AccessSize,
                                                      NdAccessClass Class);
  /// declaredPartAddress for an address that varies.
  std::optional<DeclaredPart>
  declaredElementAddress(const HighExpr &Addr, const TypeRef &Pointee = {});
  /// The address of \p Part, or of the part that begins with it and has the
  /// type \p Pointee, and the pointer C makes of it.
  DeclaredPart partAddress(DeclaredPart Part, const TypeRef &Pointee) const;
  /// The place a plain store assigns, a record's member or an element of a
  /// declared object, as C names it, and its type.
  struct AssignedPlace {
    std::string Text;
    TypeRef Type;
    /// The unit's own definitions declare it with that type.
    bool Defined = false;
  };
  std::optional<AssignedPlace>
  assignedPlace(const HighExpr &Addr, uint16_t AccessSize, NdAccessClass Class);
  /// \p Index, a pointer-wide integer, plus \p First as a C subscript.
  std::string subscriptText(const HighExpr &Index, uint64_t First);
  /// The address in a declared object that \p Addr states, as a constant or
  /// as a local that carries one.  With \p AsValue none where the constant
  /// may be a number instead, which only an access proves an address.
  std::optional<va_t> declaredObjectAddress(const HighExpr &Addr,
                                            bool AsValue) const;
  /// The address of the part that begins at \p Address and the pointer C
  /// makes of it: `&Held.Room[0]`, an `int *`, for an array of integers.
  /// Of several that begin there the one of the type \p Pointee, where one
  /// has it.
  std::optional<DeclaredPart>
  declaredPartAddress(va_t Address, const TypeRef &Pointee = nullptr) const;
  /// The address \p Part (declaredPartAddress) as an operand: an array is its
  /// first element's address.
  static std::string declaredObjectText(const DeclaredPart &Part);
  /// The initializer of the declared object \p Obj at \p Address as the
  /// image holds it, empty where every byte is zero; none where C cannot
  /// spell a byte.  \p Slots names what its relocated slots point to;
  /// without them they hold the image's numbers.
  std::optional<std::string>
  declaredInitializer(va_t Address, const ImageObject &Obj, bool Slots);
  /// Whether a relocated slot of the declared object \p Obj at \p Address
  /// names another object or a function of the unit.
  bool declaredObjectHoldsNames(va_t Address, const ImageObject &Obj) const;
  /// Writes the definition of the declared object \p Obj at \p Address.
  void writeDeclaredObject(va_t Address, const ImageObject &Obj);
  /// Functions keeping an image address as a value that no storage can back,
  /// with the first such address. Each refuses when it renders.
  std::map<const HighFunc *, va_t> UnbackedEscapes;
  /// The callees outside the unit it declares as the pair of registers
  /// they return in: every caller reads the two registers, as one integer
  /// of both or as a record of two integer members, and each call builds
  /// its own record from the pair (registerPairRecord). A C record of two
  /// narrow members is one a compiler returns in the first register alone,
  /// or through a pointer, where the callee filled both.
  std::set<std::string> RegisterPairCallees;
  /// Whether \p Type is a record of two integer members a call reads of the
  /// two registers of a pair.
  bool readsRegisterPair(const TypeRef &Type) const;
  /// Whether a pair of this target's registers is an integer C returns in
  /// those registers: `unsigned __int128` in RDX:RAX and X1:X0, `uint64_t`
  /// in EDX:EAX and R1:R0.
  bool returnsRegisterPairs() const;
  /// Whether a C compiler for the target returns \p Record, one that
  /// readsRegisterPair, with each member in its own register of the pair.
  bool recordFillsRegisterPair(const TypeRef &Record) const;
  /// The record \p Record built from the register pair \p Call returns.
  std::string registerPairRecord(const TypeRef &Record,
                                 const std::string &Call) const;
  /// Functions with a repeated image access past its mapped storage, with
  /// the first such address. Each refuses when it renders.
  std::map<const HighFunc *, va_t> UnmappedRepeatedAccesses;
  /// The access width that names the unnamed object \p Obj at \p Addr, as
  /// the listing names it: the width every access the image's code states
  /// there shares (CEmitterOptions::AccessWidths), else, without those, the
  /// one width the emitted code accesses it with.  None names it unknown.
  std::optional<uint64_t> dataNameWidth(va_t Addr,
                                        const ImageObject &Obj) const;
  /// Bindings for this emission. The emitter's map when it prepared this
  /// image; otherwise OwnedDataSymbolBindings, filled on collection.
  std::map<va_t, DataSymbolBinding> OwnedDataSymbolBindings;
  const std::map<va_t, DataSymbolBinding> *DataSymbolBindings =
      &OwnedDataSymbolBindings;
  std::set<va_t> UsedDataBindings;
  std::map<std::string, std::string> ExternalDataNames;
  // A linker label in .text is an address, not a copy of the instructions.
  std::map<va_t, std::string> TextLabels;
  std::optional<std::string> dataSymbolAddress(va_t Slot) const;
  /// The address \p Load prints as when it reads whole a read-only slot that
  /// a data symbol binds, as an integer conversion of the symbol's address.
  std::optional<std::string> immutableSlotAddress(const HighExpr &Load) const;

  /// The C initializer of an object's scalar value, as the image holds it;
  /// none for zero, for bytes the image does not hold, and for values C
  /// cannot spell exactly.
  std::optional<std::string> imageObjectInitializer(va_t Addr,
                                                    const ImageObject &Obj);
  /// The exact C constant for the float with bits \p Value.
  std::optional<std::string> floatConstantText(uint64_t Value,
                                               const TypeRef &Type) const;
  /// The address constant of an image object (indexedObjectAt) that
  /// \p Address indexes by a variable byte offset (`i + &table`), or null.
  /// The constant may point into the object (`i + &table[2]`).
  const HighExpr *indexedImageBase(const HighExpr &Address) const;
  /// The address and size of the outermost data object, sized by its
  /// symbol, that holds \p Addr.
  std::optional<std::pair<va_t, uint64_t>> sizedObjectAt(va_t Addr) const;
  /// The object code indexes at \p Addr: one a symbol sizes, else the
  /// stretch of its data section between the sized objects around it (a
  /// table a compiler emits under an assembler-local label), cut at the data
  /// symbols around \p Addr, which begin objects even when unsized.
  std::optional<std::pair<va_t, uint64_t>> indexedObjectAt(va_t Addr) const;
  /// The stretch of image data around \p Addr between the symbols that bound
  /// it, as indexedObjectAt() takes it, whatever its length.
  struct DataStretch {
    va_t Begin = InvalidVA;
    va_t End = InvalidVA;
    /// A symbol begins it, or the image says where it starts and ends.
    bool Stated = false;
  };
  std::optional<DataStretch> dataStretchAt(va_t Addr) const;
  /// Whether this unit names the image's own storage at \p Stretch, whose
  /// extent nothing states, instead of defining it (kMaxImageViewStretchLen).
  bool keepsImageStorage(const DataStretch &Stretch) const;
  /// Has what the unit reads and writes beside a pointer to such storage be
  /// the image's too: the pointer may reach it.
  void keepReachedImageStorage();
  /// An instruction of the unit keeps its machine form, whose memory operand
  /// names an object the unit defines: it keeps no storage of the image.
  bool DefinesImageStretches = false;
  /// Whether the stretches asked for hold more than a view defines, by their
  /// bounds.
  mutable std::map<std::pair<va_t, va_t>, bool> LongStretches;
  /// The relocated slots holding a code address no function begins at, as
  /// the labels a computed jump's table holds, in address order. C names no
  /// such address, so no object a whole program's unit defines past
  /// kMaxSingleGlobalEmbedLen holds such a slot: the stretch ends before it
  /// and the next begins after it (indexedObjectAt). Read once the unit's
  /// functions are known (prepareFunctionIdentifiers), for a whole program.
  const std::vector<va_t> &unnamedCodeSlots() const { return UnnamedCodeSlots; }
  void readUnnamedCodeSlots();
  std::vector<va_t> UnnamedCodeSlots;
  /// The relocated slots of such a stretch whose target the unit cannot
  /// name, each with the symbol it is declared to hold instead of the
  /// address the image was linked at: the unit links once something
  /// defines the symbol, and says which slot needs it until then.
  std::map<va_t, std::string> UnboundSlots;
  /// The end of the nonzero bytes the image holds in [\p Begin, \p End):
  /// past it every byte reads as zero.  \p Begin when it holds none.
  va_t imageBytesEnd(va_t Begin, va_t End) const;
  /// The image's data objects, read by collectImageObjects(): those the
  /// emitter prepared for the image when it did (SharedDataObjects), else the
  /// writer's own.  Until then none, as before they were shared.
  const HighCImageDataObjects *SharedDataObjects;
  HighCImageDataObjects OwnDataObjects;
  bool ReadsSharedDataObjects = false;
  const HighCImageDataObjects &dataObjects() const {
    return ReadsSharedDataObjects ? *SharedDataObjects : OwnDataObjects;
  }
  /// The image object a call argument prints as when it is a string: the
  /// array's address, or a load of a pointer to one.  The expression is the
  /// one that prints the object's name.
  std::optional<std::pair<const HighExpr *, const ImageObject *>>
  stringObjectArgument(const HighExpr &Arg);
  /// Whether parameter \p Index of the call \p E takes a pointer as C
  /// passes it: a variadic argument, an unprototyped declaration's, or for
  /// a \p NarrowString a known string parameter.
  bool takesPointerArgument(const HighExpr &E, size_t Index,
                            bool NarrowString) const;
  /// The C library prototype the call \p E's callee is declared with: a
  /// routine no header declares and nothing else gives a signature.
  const libc::LibCPrototype *calleePrototype(const HighExpr &E) const;
  /// The standard C function the call \p E calls, whose header declares its
  /// parameters, or empty.
  llvm::StringRef headerDeclaredCallee(const HighExpr &E) const;
  /// The C library prototype of the routine \p Symbol links to in this
  /// image: an import keeps its export's name, an object symbol the format's
  /// decoration.
  const libc::LibCPrototype *prototypeForSymbol(llvm::StringRef Symbol) const;
  /// The prototype of the external function a call target \p Name names
  /// (writeForwardDecls), by the one symbol its calls link to.
  const libc::LibCPrototype *externalPrototype(const std::string &Name) const;
  /// The headers that declare the external function \p Name, which a unit
  /// that calls it includes: its C library header, and the one its prototype
  /// names types from.
  std::vector<std::string> calleeHeaders(const std::string &Name) const;
  /// The C type \p Type of a prototype on this target: `WINAPI` is stdcall
  /// on 32-bit x86 and nothing elsewhere.
  std::string prototypeType(std::string_view Type) const;
  /// The final C expression of an instruction whose result is unused.
  std::string discardedIntrinsicText(const HighExpr &E, std::string Text) const;
  /// The call a statement makes for its effect alone, whose result no
  /// conversion prints.
  const HighExpr *StatementCall = nullptr;
  /// \p E printed as a statement for its effect alone.
  std::string statementCallText(const HighExpr &E) {
    const HighExpr *Outer = std::exchange(StatementCall, &E);
    std::string Text = exprStr(E);
    StatementCall = Outer;
    return discardedIntrinsicText(E, std::move(Text));
  }
  /// The image's function symbols by address, which noteFunctionAddress()
  /// reads: those the emitter prepared for the image when it did, else the
  /// writer's own, read at the first address it asks about.
  const HighCImageFunctionSymbols *SharedFunctionSymbols;
  /// C names of the image's function symbols, when the emitter prepared
  /// them for this image, format and architecture. Otherwise the writer
  /// builds ImageFunctionLinkNames on the first query.
  const llvm::StringSet<> *SharedFunctionLinkNames;
  /// Loader bindings of this image's data-pointer slots, when the emitter
  /// prepared them. Otherwise collectImageObjects builds the writer's own.
  const std::map<va_t, DataSymbolBinding> *SharedDataSymbolBindings;
  /// The image-wide name index the emitter prepared (symbol and function
  /// names); null when the writer resolves names itself.
  const HighCImageNameIndex *SharedNameIndex;
  const RelocationProvenanceIndex *SharedRelocations;
  std::optional<HighCImageFunctionSymbols> OwnFunctionSymbols;
  /// The image's function symbols by address: the emitter's, else the
  /// writer's own, read at the first question.
  const HighCImageFunctionSymbols &imageFunctionSymbols();
  /// Keep the source identity until declarations have allocated their final
  /// C identifiers. An earlier spelling can later belong to an image object.
  struct FunctionAddressTarget {
    std::string Symbol;
    const HighFunc *Definition = nullptr;
  };
  std::map<va_t, FunctionAddressTarget> FunctionAddressNames;
  mutable std::optional<llvm::DenseMap<llvm::StringRef, va_t>> ELFLinkOwners;
  /// Address-only symbols without a callable signature use a byte alias of
  /// the linker identity. Taking an address cannot invent a return type.
  std::map<std::string, std::string> FunctionAddressAliases;
  std::string
  functionAddressIdentifier(const FunctionAddressTarget &Target) const;
  /// Linker function names cannot also name definitions of reconstructed data.
  /// The image's function link names: the emitter's prepared ones, or read
  /// on the first query (imageFunctionOwnsLinkIdentifier). StringSet owns
  /// the link spellings independently of the source symbol strings.
  std::optional<llvm::StringSet<>> ImageFunctionLinkNames;
  /// The image's name lookups by address, which the emitter prepared for
  /// the image, or null: a unit written alone scans the image for the few
  /// names it asks.
  bool imageFunctionOwnsLinkIdentifier(llvm::StringRef Name);
  /// The symbols of those functions this output does not define, declared as
  /// the functions it calls are.
  std::set<std::string> AddressTakenFunctions;
  /// Those it defines, declared before any body: a use can precede the
  /// definition as a call can.
  std::set<const HighFunc *> AddressTakenDefinitions;
  void noteFunctionAddress(va_t Addr, const std::vector<HighFunc> &Funcs,
                           bool ProvenCodeAddress = false);
  /// A constant known to be an address, which a function entry there makes
  /// that function's.
  static bool isAddressProvenance(ConstantAddressProvenance Provenance) {
    return Provenance == ConstantAddressProvenance::Address ||
           Provenance == ConstantAddressProvenance::CodeAddress;
  }
  /// The constant a call argument prints as when it is a function's address.
  const HighExpr *functionAddressArgument(const HighExpr &Arg);
  /// The entry FunctionAddressNames keys address constant \p Const by: its
  /// value, less the Thumb interworking bit of a certified code address.
  std::optional<va_t> functionAddressKey(const HighExpr &Const) const;
  struct ImageBacking {
    va_t Base;
    va_t End;
    /// The bytes, as an address names them (`table[8]`).
    std::string Name;
    /// A backing that holds relocated pointer slots is a union of words and
    /// bytes: its C object, and the slots, each word-aligned in it.
    std::string Words;
    std::vector<va_t> PointerSlots;
    /// The alignment of the bytes, and the bytes before Base that keep each
    /// address as aligned modulo it as in the image: an atomic access in them
    /// needs that.  1 and 0 for a backing without one.
    unsigned Align = 1;
    uint64_t Pad = 0;
    /// The bytes are a C library header's object (ImageObject::Header),
    /// reached through its address: the unit defines none of its own.
    bool Header = false;
    /// The bytes are the image's own PE headers, the linker's `__ImageBase`
    /// (addImageBaseBacking): the unit declares them and defines none.
    bool External = false;
    /// The bytes are an object's the unit defines as the debug information
    /// declares it (ImageObject::Declared), reached through its address.
    bool Declared = false;
    /// A view addresses the group's bytes in the linked image.
    bool UsesOriginalAddress = false;
  };
  /// In the order of their addresses.
  std::vector<ImageBacking> ImageBackings;
  /// Whether two of them hold one byte, which is the first one's: a linked
  /// object's declaration can reach into the unit's own bytes.
  bool ImageBackingsOverlap = false;
  /// The backing that holds the byte at \p Address, or null.
  const ImageBacking *imageBackingAt(va_t Address) const;
  /// The address \p Address of an object the unit defines, as the part of a
  /// declared one that begins there or a byte of its backing.
  std::optional<std::string> imageStorageAddress(va_t Address) const;
  /// The C object that holds the bytes of \p Backing.
  std::string backingObject(const ImageBacking &Backing) const;
  /// The walk found the unit printing an address in the image's own PE
  /// headers (BinaryImage::imageBaseOffset), and the identifier it declares
  /// `__ImageBase` by, empty while it reaches none.
  bool ReachesImageBase = false;
  std::string ImageBaseIdentifier;
  /// The undefined data symbols of a relocatable object whose storage the
  /// unit prints an address in, by their extern address
  /// (declaredObjectExternAt).  Each is an external backing the unit
  /// declares by the symbol and defines nothing of.
  std::set<va_t> ReachedObjectExterns;
  /// A single function's unit names the program's objects it reaches whose
  /// copy would be another object (collectLinkedDataObjects: copied objects
  /// and those whose identity the C++ ABI compares) by their symbols, as it
  /// does an object's undefined data symbols: by their base, those reached.
  std::set<va_t> ReachedLinkedObjects;
  /// The image's linked objects where the emission's caller keeps none.
  mutable std::optional<std::map<va_t, LinkedDataObject>> OwnLinkedObjects;
  /// The linked object (above) that holds \p Addr, by its base, and the
  /// offset of \p Addr into it; none in a whole program's unit, which
  /// defines them.
  std::optional<std::pair<va_t, uint64_t>> linkedObjectAt(va_t Addr) const;
  /// Note that the unit prints \p Addr, which may lie in such storage.
  void noteObjectExternAddress(va_t Addr);
  /// Add an external backing for each reached symbol, and declare them.
  void addObjectExternBackings();
  void writeObjectExternDeclarations();
  /// The identifier the unit declares data symbol \p Symbol another module
  /// defines by, shared with the GOT slots that bind it (DataSymbolBinding).
  std::string externalDataIdentifier(const std::string &Symbol);
  /// Note that the unit prints \p Addr through `__ImageBase`.
  void noteImageBaseAddress(va_t Addr);
  /// Whether \p E is an address in the image's headers by its provenance.
  bool isImageBaseConstant(const HighExpr &E) const;
  /// Add the `__ImageBase` backing once the walk has found the unit
  /// reaching it, among the image's own backings.
  void addImageBaseBacking();
  /// Declare `__ImageBase` for a unit that reaches it.
  void writeImageBaseDeclaration();
  /// The symbol the object a backing is named after has in its comment, as
  /// the backing's `neverd.image` line names it; empty for a name the
  /// emitter made.
  std::string backingReadable(const ImageBacking &Backing) const;
  /// The initializer of a backing's bytes, if any byte is nonzero: a string
  /// of them within C's translation limits, or a list of them, whichever is
  /// shorter.
  void writeBackingBytes(const ImageBacking &Backing);
  /// The C address a relocated pointer slot holds: the function or data it
  /// names, or none when no C object names it.
  std::optional<std::string> relocatedSlotTarget(va_t Slot) const;
  /// stringLiteralAt() of the image and debug information, which a writer
  /// asks of one address again and again; each answer reads the image's
  /// symbols and relocations.
  std::optional<std::string> stringLiteral(va_t Addr) const;
  mutable CDataSymbolSizes SymbolSizes;
  mutable std::unordered_map<va_t, std::optional<std::string>> StringLiterals;
  /// The string literalInterior() finds an address inside: where it starts,
  /// its literal, and its array's bytes, the terminator included.
  struct InteriorLiteral {
    va_t Start;
    std::string Literal;
    uint64_t ArrayBytes;
  };
  const InteriorLiteral *interiorStringAt(va_t Addr) const;
  mutable std::unordered_map<va_t, std::optional<InteriorLiteral>>
      InteriorLiterals;
  /// The constants a call passes to a narrow string parameter, which print
  /// as narrow literals (imageStringLiteral's Narrow) where the image's
  /// bytes read as wide ones too.
  std::set<const HighExpr *> NarrowStringOperands;
  /// A pointer-sized object at a relocated slot: the address it holds, as
  /// its initializer.
  std::optional<std::string>
  relocatedSlotInitializer(va_t Addr, const ImageObject &Obj) const;
  /// Declares the objects whose relocated pointer slots name other objects:
  /// the backings that hold them, as words, and the single slots \p Deferred.
  void writePointerBackings(const std::vector<va_t> &Deferred);

  std::vector<HiLoPair> HiLoPairs;
};

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_HIGHC_HIGHCWRITER_H
