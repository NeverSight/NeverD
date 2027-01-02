//===- LLVMCWriter.h - Internal LLVM IR C writer class ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal class declaration for the LLVM-IR-to-C source writer.
/// This header is used only within the backend/c library; do not
/// install it in include/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_LLVMC_LLVMCWRITER_H
#define NEVERD_LIB_BACKEND_C_LLVMC_LLVMCWRITER_H

#include "../CIdentifier.h"
#include "../COFFSEHHolds.h"
#include "../CSourceRecorder.h"
#include "../CValueAvailability.h"
#include "../CallArgumentConstants.h"
#include "../DebugParamBinding.h"
#include "../UnalignedMemory.h"
#include "LLVMCSourceFunctions.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/raw_ostream.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

class RelocationProvenanceIndex;
class X86ScalarSystemUses;

namespace c_detail {
struct WindowsPrintfCall;
}

using LLVMCInstructionAddresses =
    llvm::DenseMap<const llvm::Instruction *, std::optional<va_t>>;

/// Retargetable stream so one function can be buffered, then filtered,
/// before it is written to the caller's ostream.
class LLVMCOut {
  llvm::raw_ostream *Target;

public:
  explicit LLVMCOut(llvm::raw_ostream &Primary) : Target(&Primary) {}
  llvm::raw_ostream &stream() const { return *Target; }
  void retarget(llvm::raw_ostream *Next) { Target = Next; }
  template <typename T> llvm::raw_ostream &operator<<(T &&Value) {
    return (*Target) << std::forward<T>(Value);
  }
};

/// The block \p Dest resumes the function at when it is the catch a printed-C
/// `__finally` pad unwinds to for its handler's local unwind
/// (windows_eh_md::HandlerResume), or null.
const llvm::BasicBlock *llvmcHandlerResumeTarget(const llvm::BasicBlock *Dest);

/// What LLVM C prints after the `goto` that ends such a `__finally`.
inline constexpr llvm::StringLiteral LLVMCHandlerResumeNote =
    "/* neverd.seh: the handler's _local_unwind resumes here */";

/// Internal writer that converts LLVM IR modules to C source.
/// Split across LLVMCEmitter.cpp (module-level orchestration),
/// LLVMCFuncWriter.cpp (function rendering), LLVMCStmtWriter.cpp (instruction
/// rendering), and LLVMCExprWriter.cpp (value/expression rendering).
class LLVMCWriter {
public:
  LLVMCWriter(llvm::raw_ostream &OS, const CEmitterOptions &Opts,
              DebugContext *Dbg, const BinaryImage *Img = nullptr,
              bool GuardAnalysisOnlyFunctions = true,
              CSourceRecorder *Recorder = nullptr,
              const LLVMCInstructionAddresses *SourceAddresses = nullptr,
              const RelocationProvenanceIndex *Relocations = nullptr)
      : OS(OS), Opts(Opts), Dbg(Dbg), Img(Img),
        GuardAnalysisOnlyFunctions(GuardAnalysisOnlyFunctions),
        SourceRecorder(Recorder), SourceAddresses(SourceAddresses),
        Relocations(Relocations) {
    if (Img)
      this->Opts.Image = Img;
    const BinaryImage *Image = this->Opts.Image;
    KeepPointerStores =
        Opts.Format == BinaryFormat::COFF ||
        (Image && (Image->Arch == Arch::X86 || Image->Arch == Arch::X64) &&
         Image->isELF() && isLinuxKernelTypeImage(*Image));
    if (Img && itaniumCxxOnCOFF(*Img))
      this->Opts.ItaniumCxxABI = true;
    if (Img && importNamesAreCNames(Opts.Format))
      for (const Import &Imp : Img->Imports)
        if (!Imp.Name.empty())
          ImportEntryCNames.insert(Imp.Name);
  }

  /// The C library whose declarations the program's calls follow.
  libc::LibCVariant libcVariant() const {
    return Img ? libc::libcVariantOf(*Img) : Opts.libcVariant();
  }

  //--- Module-level (LLVMCEmitter.cpp) ---
  void writeModule(llvm::Module &Mod, const llvm::Function *Only = nullptr);
  void prepareFunctionIdentifiers(llvm::Module &Mod);
  /// One declaration per imported symbol, admitted only when every printed
  /// call has the header's complete scalar or HFA operand layout.
  void prepareSourceImportPrototypes(llvm::Module &Mod);
  std::optional<FunctionSym>
  boundSourceDeclaration(const llvm::Function &Fn) const;
  TypeRef boundIntegerResult(const llvm::Function &Fn) const;
  llvm::StringRef definitionConvention(const llvm::Function &Fn) const;
  const FunctionSym *sourceImportCallee(const llvm::CallBase &Call) const;
  bool groupedFloatingCall(const llvm::CallBase &Call,
                           const FunctionSym &Function) const;
  std::optional<libc::RecordCallArguments>
  recordCallArguments(const llvm::CallBase &Call,
                      const FunctionSym &Function) const;
  std::string sourceImportDeclaration(const FunctionSym &Function,
                                      llvm::StringRef Name);
  std::map<std::string, FunctionSym> SourceImportPrototypes;
  struct SourcePointerType {
    TypeRef Type;
    std::string Alias;
    std::string declaration(llvm::StringRef Name = {}) const;
  };
  struct DefinitionSourceTypes {
    std::vector<SourcePointerType> Parameters;
    std::map<unsigned, TypeRef> NarrowIntegers;
    SourcePointerType Result;
  };
  /// Source types for selected definitions and typed declaration parameters.
  /// A proved integer word also types a direct call to an unselected body.
  const DefinitionSourceTypes &
  definitionSourceTypes(const llvm::Function &Fn) const;
  mutable std::map<const llvm::Function *, DefinitionSourceTypes>
      DefinitionTypesByFunction;
  std::optional<DebugParamBindings>
  debugArgumentBindings(const llvm::Function &Fn,
                        const FunctionSym &Signature) const;
  bool recordsSourceNames() const;
  /// Records which symbol each function identifier stands for
  /// (CSourceMap::Names), as HighC does, from the ordinary render.
  void recordSourceNames(const llvm::Module &Mod);
  std::string functionIdentifier(const llvm::Function &Fn) const;
  /// Throws, in a unit that leaves out and names the definitions it cannot
  /// write, for an LLVM intrinsic that C spells neither by a name of its own
  /// nor by a helper of the unit: its sanitized name declares nothing, and a
  /// call to it would fail the unit's build. Any other text, as one function
  /// shown alone, keeps that name, which says what the code does.
  void requireCSpelling(const llvm::Function &Callee) const;
  std::string sourceScalarType(llvm::Type *Type, bool Signed) const;
  std::string sourceFunctionResultType(const llvm::Function &Function) const;
  static bool canNarrowIntegerParameter(const llvm::Argument &Arg,
                                        const NdType &Declared);
  struct PrototypeParameters {
    unsigned Fixed;
    bool Variadic;
  };
  /// \p Fn's C declaration of \p Declarator, with the projected parameters
  /// when a source prototype decides which arguments it takes.
  std::string sourceFunctionDeclaration(
      const llvm::Function &Fn, llvm::StringRef Declarator,
      std::optional<PrototypeParameters> Params = std::nullopt);
  /// The C name of global \p Name: the module names a global by its symbol
  /// (cNameOfLLVMName), but a declaration of an import by the name its
  /// import entry lists, which is already the C name on some formats.
  llvm::StringRef cNameOfGlobal(llvm::StringRef Name, bool Declaration) const;
  void writeIncludes(llvm::Module &Mod, X86ScalarSystemUses &ScalarSystem);
  /// What writeModule writes after the includes.
  void writeModuleBody(llvm::Module &Mod);
  /// The program's records \p Text names, as its local types define them
  /// (CEmitterOptions::RecordDefinitions), and the typedefs of their tags
  /// it spells them by; a record only a pointer names, which they do not
  /// define, is declared incomplete.
  void writeRecordDefinitions(std::string &Text);
  /// A pointer to \p Record, by its tag, which the unit then declares; empty
  /// when the record has no C name.
  std::string recordPointerSpelling(const NdType &Record);
  /// Record the types required by a named C declaration.
  void noteDeclarationType(const TypeRef &Type);
  /// Records whose size is required by an emitted object, including arrays.
  void noteRecordValue(TypeRef Type) const;
  void writeStructDefs(llvm::Module &Mod);
  std::string aggregateMemberPath(llvm::Type *Ty,
                                  llvm::ArrayRef<unsigned> Indices);
  void writeGlobals(llvm::Module &Mod);
  /// Finds the globals that hold addresses of one function's blocks and that
  /// only that function uses. C names a label inside its function alone, so
  /// each is defined there, as a static object (writeLabelTables), where its
  /// initializer spells a block's address as `&&label`.
  void collectLabelTables(const llvm::Module &Mod);
  void writeLabelTables(const llvm::Function &Fn);
  void writeImageByteArray(const llvm::GlobalVariable &Global,
                           llvm::StringRef Name);
  /// Declare the image objects \p Fns read or write, and those whose
  /// addresses alone their printed \p Text names, with each pointer mirror
  /// the text names that the environment holds rather than the module.
  void writeReferencedImageObjects(llvm::ArrayRef<const llvm::Function *> Fns,
                                   llvm::StringRef Text,
                                   llvm::StringRef Globals);
  bool isLinuxVerwObject(const llvm::Function &Fn) const;
  void writeForwardDecls(llvm::Module &Mod);
  const char *mipsModeAttribute(const llvm::Function &Function, bool HasBody);

  //--- PE image headers (COFF/LLVMCImageBase.cpp) ---
  /// Whether \p Global is the linker's `__ImageBase`, through which the
  /// module reaches the image's own PE headers
  /// (MedLLVMEmitter::tryResolveImageHeaderData), not a data symbol binding.
  static bool isImageBaseDeclaration(const llvm::GlobalVariable &Global);
  /// Name \p Global `__ImageBase` in C, or another identifier when a name
  /// the unit already gave holds that spelling.
  void allocateImageBaseIdentifier(const llvm::GlobalVariable &Global);
  /// Declare `__ImageBase` as \p Identifier, bound to the linker's symbol.
  void writeImageBaseDeclaration(llvm::StringRef Identifier);

  //--- Function rendering (LLVMCFuncWriter.cpp) ---
  bool isAnalysisOnlyFunction(const llvm::Function &Fn) const;
  /// A generated helper or a companion co-emitted into a single Win64 unit.
  bool isLocalSourceDefinition(const llvm::Function &Fn) const;
  /// Whether printed code or data names \p Fn: a body's instruction, a
  /// definition's personality or a global's initializer.
  bool isReferencedByProjection(const llvm::Function &Fn) const;
  void writeFunction(llvm::Function &Fn);
  bool writeWin32ContextReport(llvm::Function &Fn, va_t Entry);
  void writeAnalysisOnlyFunction(llvm::Function &Fn);
  void writeFunctionProjection(llvm::Function &Fn);
  void renderFunctionProjection(llvm::Function &Fn);
  /// Put what the `__try`s of \p Fn need into its finished text.
  void finishHolds(const llvm::Function &Fn, std::string &Text);
  /// The names \p Fn calls routines by.
  llvm::StringSet<> calledRoutines(const llvm::Function &Fn) const;
  /// Whether \p Fn, printed as \p Tokens, computes with general registers
  /// alone (X86/X64GeneralRegisters.h). It calls the \p Routines.
  bool fitsGeneralRegisters(const llvm::Function &Fn,
                            llvm::ArrayRef<csyntax::Token> Tokens,
                            const llvm::StringSet<> &Routines) const;
  /// Begin the `__try` whose handler \p Dispatch enters.
  void writeSEHTryOpen(const llvm::BasicBlock *Dispatch, int Indent);
  void setupFunction(llvm::Function &Fn);
  void emitFunctionDecls(llvm::Function &Fn);
  void scanReferencedBlocks(llvm::Function &Fn);
  void writeBlockLabel(const llvm::BasicBlock &BB, int Indent);
  void planExpressionMaterialization(llvm::Function &Fn);
  void collectVectorGathers(llvm::Function &Fn);
  void markInlinable(llvm::Function &Fn);
  static bool isFloatingPointBitcast(const llvm::Instruction &Inst);
  static bool isNativeVectorIntrinsic(const llvm::CallBase &Call, Arch TheArch);
  std::string fcmpInlineText(const llvm::FCmpInst &Compare);
  std::string gepExpr(const llvm::GEPOperator &GEP);
  std::optional<std::pair<va_t, va_t>>
  selectedImageAddresses(const llvm::GEPOperator &GEP) const;
  bool writeRawMemoryCopy(llvm::Instruction &Inst, int Indent);
  void planRawMemoryUpdates(llvm::Function &Fn);
  bool writeRawMemoryUpdate(const llvm::StoreInst &Store, int Indent);
  std::string rawMemoryLoadText(const llvm::LoadInst &Load);
  /// A call whose result is printed at exactly one later instruction is
  /// inlined there. Ctor returns, noreturn, and values with two printed
  /// uses stay assigned. A call that mentions a slot is not moved past a
  /// destructor of that slot.
  void markSinglePrintedUseCalls(llvm::Function &Fn);
  bool sameSlotDestructorBetween(const llvm::CallBase &Call,
                                 const llvm::Instruction &Sink) const;
  void writeExceptionAnnotation(const llvm::Function &Fn);
  bool functionHasWindowsEHPads(const llvm::Function &Fn) const;
  bool functionIsCxxEH(const llvm::Function &Fn) const;
  /// Personality / metadata names a language EH runtime. Unwind-only pdata
  /// (`encoding=unknown` / x64 unwind, empty personality) is not a `try`.
  bool functionNeedsAnalysisOnlyEHWrap(const llvm::Function &Fn) const;
  struct EHWrapClause {
    enum class Kind { SEHExcept, SEHFinally, CxxCatch, CxxCleanup };
    Kind Kind = Kind::SEHExcept;
    std::string Clause;
    const llvm::CatchSwitchInst *Switch = nullptr;
    const llvm::CleanupPadInst *Cleanup = nullptr;
    /// The clause's blocks in the order they print.
    std::vector<const llvm::BasicBlock *> Body;
    /// The block that prints right behind the statement, if one does.
    const llvm::BasicBlock *Follower = nullptr;
  };
  std::vector<EHWrapClause> collectWindowsEHWraps(const llvm::Function &Fn);
  void writeEHWrapOpen(const EHWrapClause &Clause, int Indent);
  void writeEHWrapClose(const EHWrapClause &Clause, int Indent);
  /// Whether writeBasicBlock prints nothing for \p BB: a block folded or
  /// inlined into another statement, or one only passing control on.
  bool writesNoBlock(const llvm::BasicBlock &BB);
  void writeBasicBlock(const llvm::BasicBlock &BB, int Indent);
  /// Plan a complete bounded scalar CFG before rendering nested loops/ifs.
  /// Refusal leaves both the output and writer state unchanged.
  bool tryWriteScalarRegions(llvm::Function &Fn, int Indent);
  bool tryWriteImageRegions(llvm::Function &Fn, int Indent);
  void anchorRegionValue(const llvm::Instruction *I, std::string &Text);
  /// The caller has ruled out any work between this edge's PHI and
  /// the return. The join may still be needed on other edges.
  const llvm::PHINode *tryWritePhiReturn(const llvm::BasicBlock *From,
                                         llvm::BasicBlock *To, int Level);
  bool tryWriteReturnSwitch(llvm::Function &Fn, const llvm::SwitchInst &SW,
                            int Indent);
  void clearRegionPath();
  std::string invertCondition(const llvm::Value *V, std::string Cond);
  void reserveRegionNames(const llvm::Function &Fn);
  void coalesceScalarPhiNames(
      llvm::Function &Fn,
      llvm::DenseMap<const llvm::Value *, unsigned> &PhiGroups);
  /// Typed pure-integer expressions for the admitted scalar source contract.
  /// Unknown nodes or exhausted bounds keep the existing expression writer.
  std::optional<std::string> scalarExpressionText(const llvm::Value *V,
                                                  bool ForceExpression = false,
                                                  bool InvertCompare = false,
                                                  bool Parenthesize = true);
  std::optional<std::string> scalarConditionText(const llvm::Value *V,
                                                 bool Invert = false);
  std::optional<std::string> scalarUpdateText(const llvm::Value *Destination,
                                              const llvm::Value *Incoming);
  struct ScalarConditionalUpdate {
    std::string Initial;
    std::string Condition;
    std::string Update;
  };
  std::optional<ScalarConditionalUpdate>
  scalarConditionalUpdate(const llvm::Value *Destination,
                          const llvm::Value *Incoming);

  static bool isCallClobberName(llvm::StringRef Name) {
    return Name.contains("_call_clobber");
  }

  static bool isCallClobberValue(const llvm::Value *V) {
    return V && V->hasName() && isCallClobberName(V->getName());
  }

  bool isUnknownPlaceholder(const llvm::Value *V) const {
    if (!V)
      return false;
    if (auto It = UnknownPlaceholderCache.find(V);
        It != UnknownPlaceholderCache.end())
      return It->second;
    bool Unknown = llvm_source_unknown::isValue(V) || isCallClobberValue(V) ||
                   llvm::isa<llvm::UndefValue>(V) ||
                   llvm::isa<llvm::PoisonValue>(V);
    if (!Unknown)
      if (const auto *Inst = llvm::dyn_cast<llvm::Instruction>(V);
          Inst && Inst->getNumOperands() == 1 &&
          (llvm::isa<llvm::CastInst>(Inst) ||
           llvm::isa<llvm::FreezeInst>(Inst)))
        Unknown = isUnknownPlaceholder(Inst->getOperand(0));
    UnknownPlaceholderCache.insert({V, Unknown});
    return Unknown;
  }

  bool isUnknownCopyInst(const llvm::Instruction &Inst) const;
  bool allocaAddressTaken(const llvm::AllocaInst *AI) const;
  /// Same-block `store 0; store computed; load` must reprint the computed
  /// address. A later non-immediate store invalidates `AllocaImmediates`.
  bool computedAllocaLoadIsForwarded(const llvm::LoadInst *LI) const;
  bool allocaLoadHasReachingStore(const llvm::LoadInst *LI) const;
  std::optional<std::pair<const llvm::Value *, uint64_t>>
  peelPointerOffset(const llvm::Value *V) const;
  struct TypedAccess {
    std::string Text;
    TypeRef Type;
    /// The floating object whose bits Text reads or writes as an integer.
    std::string Number;
  };
  /// \p Text, a member of type \p Member that \p Load reads, as the value
  /// the load gives: an integer read of a pointer member converts it, and one
  /// of a whole record takes its bits.
  std::string memberAsAccessed(const llvm::LoadInst &Load, std::string Text,
                               const TypeRef &Member) const;
  /// The record whose bits \p Text, printed for \p Stored, is.
  std::optional<TypedAccess> copiedRecord(const llvm::Value &Stored,
                                          llvm::StringRef Text) const;
  /// \p Text, printed for \p Stored, as what fills \p Object whole where it
  /// is a record: the record it copies, else its bits.
  std::string storedInRecord(const TypedAccess &Object,
                             const llvm::Value &Stored, std::string Text) const;
  /// The type of \p Object for a cast, which C may only name by the object.
  static std::string castTypeOf(const TypedAccess &Object);
  /// The parameters the signature types as pointers, from the debug
  /// information or the local types, which the code computes with as
  /// integers.
  std::set<const llvm::Argument *> PointerParams;
  /// The tags recordPointerSpelling spelled.
  std::set<std::string> RecordPointerTags;
  /// The pointer type the signature returns, where the code returns it as
  /// an integer; empty otherwise.
  std::string PointerReturnType;
  /// The hidden parameter a function returning a record by value takes the
  /// record's address in, which it returns, declared as that pointer.
  const llvm::Argument *IndirectResultParam = nullptr;
  TypeRef typeOfValue(const llvm::Value *V) const;
  std::string indirectCalleeStr(const llvm::Value *Callee,
                                bool MarkChain = false);
  /// The member at \p Ptr an access of \p AccessSize bytes reads or
  /// writes; of a union's alternatives of that width, the one its \p Class
  /// holds (NdType::scalarOfClassAt).
  std::optional<TypedAccess>
  typedRecordAccess(const llvm::Value *Ptr, uint16_t AccessSize,
                    bool EnterNestedAtZero = true,
                    NdAccessClass Class = NdAccessClass::Unknown,
                    bool Store = false) const;
  /// The member whose address valueStr spells as &object->field.
  std::optional<TypedAccess>
  addressedRecordMember(const llvm::Value *Ptr) const;
  /// The member \p LI reads, and the member \p SI writes, as wide as the
  /// value and of its class.
  std::optional<TypedAccess> typedLoadAccess(const llvm::LoadInst &LI) const;
  std::optional<TypedAccess> typedStoreAccess(const llvm::StoreInst &SI) const;
  /// PDB/S_LOCAL or HighC `var_mHEX` name for a synthetic `[N x i8] frame`
  /// GEP.  Address-of a slot is `&record` / `&var_m188`; a load of an
  /// interior field is `record.p`.  `Synthesize` creates a `var_m*` only
  /// for call-argument addresses; unnamed load/store soup stays soup.
  /// `Overlay` uses `CallType` (`ArgList.types_`) on integer stores of a
  /// richer PDB record (`TPtr.p`). Loads and address-of stay the PDB field.
  /// \p ValueType is the type a value access reads or writes; a frame
  /// record member serves only integer accesses.
  std::optional<TypedAccess>
  frameSlotAccess(const llvm::Value *Ptr, uint16_t AccessSize, bool AddressOf,
                  bool Synthesize = false, bool Overlay = false,
                  const llvm::Type *ValueType = nullptr) const;
  /// frameSlotAccess, whatever type the object there has.
  std::optional<TypedAccess> frameSlotObject(const llvm::Value *Ptr,
                                             uint16_t AccessSize,
                                             bool AddressOf, bool Synthesize,
                                             bool Overlay,
                                             const llvm::Type *ValueType) const;
  /// Whether C can rely on \p Address being as aligned as an access of
  /// \p Bytes there states. A local of its own is as aligned as its type,
  /// wherever the original's frame put it.
  bool holdsAlignment(const llvm::Value &Address, uint16_t Bytes,
                      llvm::Align Stated) const;
  /// The assignment that gives a floating object the number whose bits
  /// \p Stored is, where \p Access is of such bits; else none.
  static std::optional<std::string> storedNumber(const TypedAccess &Access,
                                                 const llvm::Value *Stored);
  std::optional<TypedAccess> typedIndexAccess(const llvm::Value *Ptr);
  std::string indexExprStr(const llvm::Value *V);
  bool isComposedRemValue(const llvm::Value *V);
  bool isRedundantFlagAnd(const llvm::Instruction &Inst) const;
  bool usersOnlyFeedInlinable(const llvm::Value *V) const;
  void markComposedPrints(llvm::Function &Fn);
  /// Whether markComposedPrints, which runs later, may print \p Inst inside
  /// the statements of its users instead of in one of its own.
  bool mayPrintComposed(const llvm::Instruction &Inst) const;
  void markRedundantPhiCopies(llvm::Function &Fn);
  /// A temp whose one composed value is copied into another slot, and whose
  /// other uses are only flag tests, is not printed.
  void omitSingleCopyCursorTemp(llvm::Function &Fn);
  /// A field stored beside a dead null arm is the call argument.
  void forwardDeadNullFieldArg(
      llvm::ArrayRef<
          std::pair<const llvm::CallBase *, const llvm::AllocaInst *>>
          Uses);
  std::string composedReprintText(const llvm::Value *V);
  /// The load whose own text composedReprintText gives for \p V: \p V itself,
  /// the one its local home holds, or one of those a PHI joins.
  const llvm::LoadInst *reprintedRead(const llvm::Value *V) const;
  bool isNamedParamValue(const llvm::Value *V) const;
  bool allocaOnlyHoldsImmediates(const llvm::AllocaInst *Slot) const;
  bool allocaLoadsComposeImmediate(const llvm::AllocaInst *Slot) const;
  std::optional<std::string>
  uniqueAllocaImmediate(const llvm::AllocaInst *Slot) const;
  bool isKilledEntryZeroStore(const llvm::StoreInst *Store,
                              const llvm::AllocaInst *Slot) const;
  bool allocaHomeIsNamedParam(const llvm::AllocaInst *Slot) const;
  bool isDeadImmediateInit(const llvm::AllocaInst *Slot,
                           const llvm::Value *Stored) const;
  bool storedTypedMemberLoad(const llvm::Value *Stored) const;
  bool isJoinFieldVsImmediateHome(const llvm::AllocaInst *Slot) const;
  std::optional<std::string>
  joinFieldDefaultText(const llvm::AllocaInst *Slot) const;
  bool isJoinCallArgAlloca(const llvm::AllocaInst *Slot) const;
  bool isJoinArmStore(const llvm::StoreInst *SI);
  bool isJoinArmStored(const llvm::AllocaInst *Slot,
                       const llvm::Value *Stored) const;
  bool allocaHasPrintedLoad(const llvm::AllocaInst *Slot);
  bool allocaStoreIsHidden(const llvm::AllocaInst *Slot,
                           const llvm::Value *Stored);
  bool instructionIsPrinted(const llvm::Instruction &Inst);
  /// Whether \p Address leads through a pointer of the program, and not to an
  /// object the unit names.
  bool isThroughPointer(const llvm::Value *Address) const;
  /// Whether \p Load reads one number through a pointer only for the access to
  /// happen: C names no variable for what it reads.
  bool isDiscardedRead(const llvm::LoadInst &Load) const;
  bool precedesInLayout(const llvm::BasicBlock *Earlier,
                        const llvm::BasicBlock *Later) const;
  bool isPrintPassthrough(const llvm::BasicBlock *BB);
  const llvm::BasicBlock *printBranchTarget(const llvm::BasicBlock *To);
  /// A block that only computes one store and branches to \p Join. Null when
  /// the arm has a call, a phi, or more than one predecessor.
  const llvm::BasicBlock *
  straightAssignArmJoin(const llvm::BasicBlock *Arm) const;
  bool joinPrintsNext(const llvm::BasicBlock *From,
                      const llvm::BasicBlock *Join);
  /// False successor that is not the next block, but whose only predecessor
  /// is \p From and whose unconditional branch targets that next block.
  /// Null when the block is already next, has another entry, or branches
  /// elsewhere.
  const llvm::BasicBlock *elseBodyFallsIntoNext(const llvm::BasicBlock *From,
                                                const llvm::BasicBlock *Else);
  /// True successor with only this edge, printed inside the if. A chain of
  /// print-passthrough hops is followed when the block after them still has
  /// only that edge. Null when another edge enters it, it is an EH pad, or
  /// it has already been printed.
  /// \p InlineAssignArm also accepts one store-only block when the other edge
  /// is not the same assign diamond, the join is not already the next printed
  /// block, and a false-skip does not own the condition.
  const llvm::BasicBlock *straightLineTrueArm(const llvm::BasicBlock *From,
                                              const llvm::BasicBlock *Then,
                                              bool InlineAssignArm = false);
  /// Single-entry blocks reached by an inlined arm, up to a rejoin that
  /// already has another entry. Empty when the tail returns or is shared.
  bool
  singleEntryUncondTail(const llvm::BasicBlock *From,
                        const llvm::BasicBlock *Arm,
                        const llvm::BasicBlock *Edge,
                        llvm::SmallVectorImpl<const llvm::BasicBlock *> &Chain);
  /// Single-entry conditional block whose two arms are straight tails to the
  /// same rejoin. The block is printed at the branch instead of a goto.
  bool singleEntryCondRegion(
      const llvm::BasicBlock *From, const llvm::BasicBlock *Edge,
      const llvm::BasicBlock *&Region,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &TrueChain,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &FalseChain);
  /// Inverted assign, then one or more true-edge assigns, then a default
  /// assign, all to one join. The default may have other entries.
  /// A null-checked cursor loop whose latch only stores that cursor.
  bool cursorForLoop(const llvm::BasicBlock *Header,
                     const llvm::BasicBlock *&Latch,
                     const llvm::BasicBlock *&Exit,
                     const llvm::BasicBlock *&Body,
                     const llvm::AllocaInst *&Slot);
  void writeCursorFor(const llvm::BasicBlock *Header,
                      const llvm::BasicBlock *Latch,
                      const llvm::BasicBlock *Exit,
                      const llvm::BasicBlock *Body,
                      const llvm::AllocaInst *Slot, int Indent);
  /// Cursor loop whose header compares a field. The null test and the
  /// `m_pNext` store sit in a predecessor and a phi latch.
  bool splitPhiCursorLoop(const llvm::BasicBlock *Header,
                          const llvm::BasicBlock *&Latch,
                          const llvm::BasicBlock *&Step,
                          const llvm::AllocaInst *&Slot);
  void writeSplitPhiCursorFor(const llvm::BasicBlock *Header,
                              const llvm::BasicBlock *Latch,
                              const llvm::BasicBlock *Step,
                              const llvm::AllocaInst *Slot, int Indent);
  bool cursorCopyLatch(const llvm::BasicBlock *BB);
  /// Last `->` field load in the block, stopping before `Stop` when set.
  /// Uses the cached load text when the pointer peel needs stores that have
  /// not been visited yet.
  std::string cursorFieldIncText(const llvm::BasicBlock *BB,
                                 const llvm::Instruction *Stop);
  bool assignSelectElseIf(
      const llvm::BasicBlock *From, const llvm::BasicBlock *FirstArm,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Conds,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Arms,
      const llvm::BasicBlock *&Default, const llvm::BasicBlock *&Join);
  /// False successor that is the next printed block. Its true target is the
  /// block printed immediately after it, so the body prints inside `if (!cond)`
  /// and that target falls through. Null when a straight true arm already
  /// owns the if, the body has another entry, or either edge assigns a phi.
  const llvm::BasicBlock *straightLineFalseSkip(const llvm::BasicBlock *From,
                                                const llvm::BasicBlock *Else);
  /// False edge is the next block. Every path through it reaches the true
  /// edge's target, and that target already has another entry. The region
  /// prints once inside the inverted test; the shared target stays outside.
  bool sameTargetReleaseRegion(
      const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
      const llvm::BasicBlock *&Join);
  /// Successive tests whose taken arms return or fall into one shared tail.
  /// The tests print as if/else-if and that tail follows once.
  bool exclusiveSkipElseIf(
      const llvm::BasicBlock *From,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Headers,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Arms,
      llvm::SmallVectorImpl<char> &ArmOnTrue, const llvm::BasicBlock *&Tail,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Owned,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &FlatConds,
      llvm::SmallVectorImpl<char> &FlatTaken,
      llvm::SmallVectorImpl<unsigned> &FlatCounts,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Elided);
  bool writeExclusiveSkip(llvm::ArrayRef<const llvm::BasicBlock *> Headers,
                          llvm::ArrayRef<const llvm::BasicBlock *> Arms,
                          llvm::ArrayRef<char> ArmOnTrue,
                          const llvm::BasicBlock *Tail,
                          llvm::ArrayRef<const llvm::BasicBlock *> Owned,
                          llvm::ArrayRef<const llvm::BasicBlock *> FlatConds,
                          llvm::ArrayRef<char> FlatTaken,
                          llvm::ArrayRef<unsigned> FlatCounts,
                          llvm::ArrayRef<const llvm::BasicBlock *> Elided,
                          int Indent);
  void writeExclusiveArm(
      const llvm::BasicBlock *BB, const llvm::BasicBlock *Tail,
      const llvm::SmallPtrSetImpl<const llvm::BasicBlock *> &Owned,
      const llvm::BasicBlock *Stop,
      llvm::SmallPtrSetImpl<const llvm::BasicBlock *> &Seen, int Indent);
  /// Two or more tests whose arms only reach one private join. The arms
  /// print as if/else and that join stays a single tail.
  bool
  privateJoinElseIf(const llvm::BasicBlock *From,
                    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Conds,
                    llvm::SmallVectorImpl<const llvm::BasicBlock *> &TrueEdges,
                    const llvm::BasicBlock *&ElseEdge,
                    const llvm::BasicBlock *&Join,
                    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Skip);
  /// False edge is a region that ends before the true edge's only block.
  /// The region prints inside the inverted test and that block falls through.
  bool regionBeforeSkipTarget(
      const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
      const llvm::BasicBlock *&SkipTarget);
  /// True arm sits after a fallthrough that reaches the same join, and that
  /// join has no other entry. Both arms print as if/else and the join follows.
  /// \p Region is what prints between the else's braces; an arm of it that is
  /// laid out behind the join is not part of it.
  bool laterTrueArmJoinsFallthrough(
      const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
      llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
      const llvm::BasicBlock *&Arm, const llvm::BasicBlock *&Join);
  /// Two or more condition-only blocks share one false block. The last true
  /// edge is a straight arm to the same join that false block reaches, and
  /// nothing else enters that false block.
  bool conditionChainElse(const llvm::BasicBlock *From,
                          std::vector<const llvm::BasicBlock *> &Conds,
                          const llvm::BasicBlock *&Arm,
                          const llvm::BasicBlock *&Def,
                          const llvm::BasicBlock *&Join, bool &InvertCond);
  bool blockOnlyFeedsBranch(const llvm::BasicBlock *BB);
  bool conditionNeedsStatements(const llvm::BasicBlock *BB);
  std::string nestedConditionText(const llvm::BasicBlock *BB);
  /// Next block's false edge rejoins this condition's true target, which
  /// prints behind it, and its true edge is a straight arm. Null when the
  /// block has a printed statement, another entry, or a different rejoin.
  const llvm::BasicBlock *andRejoinTest(const llvm::BasicBlock *From,
                                        const llvm::BasicBlock *Else);
  /// Next block is only a conditional goto to \p Target, same as \p Pred.
  /// Null when it has a printed statement, another entry, or a different
  /// target.
  bool pureSameTargetSkip(const llvm::BasicBlock *BB,
                          const llvm::BasicBlock *Target,
                          const llvm::BasicBlock *Pred);
  void writeCondTrueEdge(const llvm::BasicBlock *From,
                         const llvm::BasicBlock *Then, int Indent,
                         bool AllowFallthrough = true);
  void writeInvertedFalseSkip(const llvm::BasicBlock *From,
                              const llvm::BasicBlock *Else, int Indent);
  /// Inverted skip whose inner false edge is one assign and whose true
  /// edge is the same assign block as the outer true edge. Both assigns
  /// branch to one join, and nothing else enters the shared block.
  bool sharedAssignElse(const llvm::BasicBlock *From,
                        const llvm::BasicBlock *Body,
                        const llvm::BasicBlock *&Alt,
                        const llvm::BasicBlock *&Def,
                        const llvm::BasicBlock *&Join);
  void writeGoto(const llvm::BasicBlock *From, const llvm::BasicBlock *To,
                 int Indent, bool EmitGoto = true);
  /// Successor to take when this branch repeats a pointer test that already
  /// dominates it and nothing stored that pointer. Null when the test is live.
  const llvm::BasicBlock *
  impliedPointerSuccessor(const llvm::CondBrInst *Br) const;
  /// Untaken edge of an implied pointer test when its printed instructions
  /// only store 0 into slots the taken edge also stores.
  bool
  deadNullAssignBlocks(const llvm::CondBrInst *Br,
                       const llvm::BasicBlock *Taken,
                       llvm::SmallVectorImpl<const llvm::BasicBlock *> &Blocks);
  /// True when \p Succ leaves the cursor for that is currently printing.
  /// The exit can be the next block in layout and still sit outside the
  /// for, so that edge stays a break.
  bool cursorForExitsAt(const llvm::BasicBlock *Succ);
  /// The else edge only continues this loop, and no later loop statement
  /// is printed after the if. The continue is the fallthrough.
  bool redundantLoopElseContinue(const llvm::BasicBlock *From,
                                 const llvm::BasicBlock *Else);
  /// One printed call reached only through conditional passthroughs. Each
  /// edge prints that call, so the shared block is not a goto target.
  const llvm::BasicBlock *duplicatedCallTail(const llvm::BasicBlock *Edge);
  /// One call whose only argument is a slot stored on every incoming edge.
  /// Each edge prints that call with its own stored value. A call with
  /// another printed argument keeps the edge assignments.
  const llvm::BasicBlock *phiFedCallTail(const llvm::BasicBlock *Tail);
  /// The function's only return when its one printed call is a destructor.
  /// A goto to that block prints the destructor and the return.
  const llvm::BasicBlock *sharedReturnEpilogue(const llvm::BasicBlock *Tail);
  bool storeFeedsPhiCallTail(const llvm::StoreInst *SI);
  /// One call laid out immediately before the header it branches to. Its
  /// only way in comes from later code, so the call prints on that back edge.
  bool backEdgeCallBeforeHeader(const llvm::BasicBlock *BB);
  /// Whether some way to \p BB prints no jump, because \p BB prints next
  /// after the block it comes from. Blocks that only jump are no such block.
  bool wayFallsInto(const llvm::BasicBlock *BB);
  /// Unconditional branch into an EH marker printed next by the main walk.
  /// Intervening handler blocks print later inside the exception clause.
  bool uncondBranchFallsIntoEHBoundary(const llvm::BasicBlock *From,
                                       const llvm::BasicBlock *To) const;
  /// Bounded structural proof that the C spelling is already zero or one.
  bool isNormalizedBoolean(const llvm::Value *V) const;
  const llvm::Value *peelIntegerView(const llvm::Value *V) const;
  /// Logical shift whose amount does not fit the peeled source. Keep the
  /// widening cast so `>> 32` is not applied to a 32-bit C operand.
  std::string logicalShiftLhs(const llvm::Instruction &Shift, std::string LHS);
  std::string condStr(const llvm::Value *V);
  std::string condStrImpl(const llvm::Value *V);
  /// Value tested by the x86 `ZF || SF` pattern. `condStr` prints it as
  /// `value <= 0`. Null for every other `or`.
  const llvm::Value *jleZeroCore(const llvm::BinaryOperator *BO);
  /// Swapped relational text for a skip that prints the false body.
  /// Empty when the condition is not one compare, so the caller keeps `!`.
  std::optional<std::string> invertedRelationalText(const llvm::Value *V);
  std::optional<std::string> invertedRelationalTextImpl(const llvm::Value *V);
  uint16_t llvmAccessSize(const llvm::Type *Ty) const;
  void noteAllocaStore(const llvm::AllocaInst *Slot, const llvm::Value *Stored);
  void
  discoverFrameAndCalls(llvm::Function &Fn,
                        llvm::SmallVectorImpl<const llvm::CallBase *> &Calls);
  void collectTypedHomes(llvm::Function &Fn);
  /// The pointer type the callee's prototype gives argument \p Index of
  /// \p Call: its debug information or the MSVC callee table.
  /// Logical scalar carried by a qualified MIPS LLVM operand. Record
  /// parts, padding and hidden storage have no ordinary scalar argument.
  TypeRef mipsRecordScalarOperand(const llvm::CallBase &Call,
                                  unsigned Index) const;
  static llvm::IntegerType *funnelShiftType(const llvm::CallBase &Call);
  TypeRef expectedCallArgType(const llvm::CallBase &Call, unsigned Index) const;
  std::optional<FunctionSym> debugCallee(const llvm::CallBase &Call) const;
  /// The debug information's function, or the prototype of its name, that
  /// \p Callee is: by its original address, its slot, or the address its
  /// name spells.
  std::optional<FunctionSym> debugFunction(const llvm::Function &Callee) const;
  /// Whether the user declares the routine of C name \p CName
  /// (userPrototype): the unit declares it as the user does, not through the
  /// header that declares the C library's routine of the name.
  bool userDeclaresRoutine(llvm::StringRef CName) const;
  /// The parameters the source prototype declares, including the boundary
  /// between named and variadic arguments. None for a machine declaration.
  std::optional<PrototypeParameters>
  prototypeParameters(const llvm::Function &Callee) const;
  bool looksLikeHiddenSretOperand(const llvm::Value *Arg) const;
  std::string printedCalleeName(const llvm::CallBase &Call) const;
  /// The Microsoft special member \p Identifier names, or null.
  const MsvcCallee *msvcMember(llvm::StringRef Identifier) const;
  /// Return the member that \p Symbol and its identifier agree on, or
  /// exclude a spurious match from later calls to msvcMember.
  const MsvcCallee *noteFunctionSymbol(llvm::StringRef Identifier,
                                       llvm::StringRef Symbol) const;
  /// Whether the local function passes its first argument to the UCRT
  /// narrow formatter without using it as a data address.
  bool forwardsPrintFormat(const llvm::CallBase &Call) const;
  /// The C library routine \p Call reaches, directly or through its import,
  /// whose declaration types its arguments and result: one a header the unit
  /// includes declares, or one the runtime's tables type (Prototype), which
  /// the unit declares itself (writeImportCalleeDecls).  Empty for another
  /// call, which passes and returns what the machine did.
  struct LibraryCallee {
    std::string Name;
    const libc::LibCPrototype *Prototype = nullptr;
    explicit operator bool() const { return !Name.empty(); }
  };
  LibraryCallee libraryCallee(const llvm::CallBase &Call) const;
  /// A runtime declaration for an opaque import address, never for a symbol
  /// whose relocation identifies data or whose declaration the user owns.
  const libc::LibCPrototype *
  addressedImportPrototype(const llvm::GlobalVariable &Global) const;
  /// Whether the unit declares \p Call's callee to return nothing where the
  /// call's own type returns a value: a routine declared void, or the
  /// module's definition whose result is settled as none, which prints as
  /// returning void (analyzeVoidReturn) unless it returns a record's address
  /// as an MSVC indirect result.
  bool calleeReturnsNothing(const llvm::CallBase &Call) const;
  /// \p Call's text \p Expr as a value of the call's own type: the pointer a
  /// library routine returns as the integer that holds it, and the result a
  /// callee that returns nothing leaves undefined as zero.
  static bool needsCallSiteCType(const llvm::CallBase &Call);
  std::string callResult(const llvm::CallBase &Call, std::string Expr,
                         const MsvcCallee *Synthetic) const;
  /// MSVC ctor/dtor that returns `this` and whose result is unread. A store
  /// into an alloca that nothing loads does not count. Print the call as a
  /// statement in a non-void function too.
  bool unreadMsvcThisReturn(const llvm::CallBase &Call) const;
  unsigned printedCallArgLimit(const llvm::CallBase &Call,
                               llvm::StringRef CalleeName) const;
  bool isTrailingLiveInCopy(const llvm::Value *V) const;
  /// Whether \p Type is a record, or an array of them, that only a typedef
  /// names: no definition of it has a tag to declare it by.
  static bool lacksTag(const TypeRef &Type);
  /// Whether this unit declares a local of \p Type as its bytes: a record,
  /// or an array of them, that lacks a tag or is in a whole unit given no
  /// record definitions, which declares the record incomplete.
  bool localRecordIsBytes(const TypeRef &Type) const;
  /// \p Type as C declares a local of it: a pointer to what C cannot write,
  /// such as a function that takes a record without a tag, leads to void.
  static TypeRef declarableType(const TypeRef &Type);
  /// The alignment of such bytes: the record's, else the synthetic stack's.
  uint64_t localRecordBytesAlignment(const TypeRef &Type) const;
  /// What the address of a local declared with \p Type is a multiple of.
  uint64_t localAlignment(const TypeRef &Type) const;
  bool valueFeedsPrintedUse(const llvm::Value *V);
  bool loadOnlyUsedAsCallArgs(const llvm::Value *V) const;
  bool isResultParamValue(const llvm::Value *V) const;
  /// Whether a parameter of the function being printed is called \p Name.
  bool namesParameter(llvm::StringRef Name) const;
  /// The names the code of the function being printed has at file scope: those
  /// of the routines it calls and of the image's objects it refers to.
  const llvm::StringSet<> &fileScopeNames() const;
  /// The local the debug information puts at \p Disp, counted from the stack
  /// pointer at the entry. Its name is what C calls it here: its own, followed
  /// by `_` where the code gives that to something else.
  std::optional<VariableSym> debugFrameVariable(int64_t Disp) const;
  /// Where the local that the debug information describes around the byte at
  /// \p Off of the frame ends.
  std::optional<uint64_t> debugObjectEnd(uint64_t Off) const;
  void markIndirectCalleeChains(llvm::Function &Fn);
  bool usersOnlySeeImmediate(const llvm::Value *V) const;
  bool usersAreDeadCopies(const llvm::Value *V) const;
  void collectOmittedUnknowns(llvm::Function &Fn);
  void collectDeferredUnknowns(llvm::Function &Fn);
  c_availability::Assignment
  deferredIncomingAssignment(const llvm::Instruction &Join,
                             const llvm::Value *Incoming) const;
  std::pair<std::string, std::string>
  deferredIncomingText(const llvm::Instruction &Join,
                       const llvm::Value *Incoming);
  std::optional<c_availability::Assignment>
  deferredInstructionAssignment(const llvm::Instruction &Inst) const;
  void buildAvailabilityFlow(const llvm::Function &Fn);
  bool deferredValueAvailable(const llvm::Value *Value);
  /// A read of \p Value, one of DeferredUnknownFlags, that every bit of it
  /// reaches: its name where it is available, else its availability guard.
  std::string deferredValueText(const llvm::Value *Value);
  static std::optional<unsigned>
  deferredUnknownLowBit(const llvm::Value *Value);
  static bool isDeferredUnknownInput(const llvm::Value *Value);
  static const llvm::Value *deferredScalarSource(const llvm::Instruction &Inst);
  bool writeDeferredUnknownCopy(llvm::Instruction &Inst, int Indent);
  void collectOmittedInlinedImmediates(llvm::Function &Fn);

  /// Omit ABI clobber placeholders and unused copies of them. A use that
  /// remains prints an addressed fail-closed value.
  bool isUnusedCallClobber(const llvm::Instruction &Inst) const {
    return OmittedUnknowns.count(&Inst) != 0 ||
           OmittedInlined.count(&Inst) != 0;
  }

  bool isSimpleEntry(const llvm::BasicBlock *BB, const llvm::Function &Fn) {
    return BB == &Fn.getEntryBlock() && !ReferencedBlocks.count(BB);
  }

  //--- Instruction rendering (LLVMCStmtWriter.cpp) ---
  std::optional<uint64_t> syntheticFrameOwnerOff(const llvm::Value *V) const;
  bool slotIsArgList(uint64_t Off) const;
  bool isLeftoverArgListSibling(uint64_t Off) const;
  const llvm::CallBase *
  leftoverPackedCallResult(const llvm::BasicBlock *BB) const;
  bool priorUnknownStoreTo(const llvm::Instruction *SI, uint64_t Off) const;
  bool peelsToUnknown(const llvm::Value *V) const;
  const llvm::CallBase *
  leftoverPackedSiblingFill(const llvm::StoreInst &SI) const;
  const llvm::CallBase *integerCallValue(const llvm::Value *V) const;
  /// i32 call result stored on a home, then copied with a wide load into the
  /// next ArgList slot. The wide store prints `slot.types_ = call` and the
  /// narrow store is omitted.
  void collectLeftoverNarrowCallStores(llvm::Function &Fn);
  bool storeIsLeftoverHomeUndef(const llvm::StoreInst &SI) const;
  void writeInstruction(llvm::Instruction &Inst, int Indent,
                        const llvm::ExtractValueInst *SuccessOnly = nullptr);
  void writeInstructionImpl(llvm::Instruction &Inst, int Indent,
                            const llvm::ExtractValueInst *SuccessOnly);
  void writeCall(llvm::CallInst &Call, const std::string &Name, int Indent);
  void writeCallLike(llvm::CallBase &Call, const std::string &Name, int Indent);
  /// The call of \p Invoke as a statement of its own, for a form that prints
  /// the block's exits itself.  An invoke is a terminator, which the
  /// instruction writer never sees: this marks its text for the source map as
  /// that writer marks a call's.
  void writeInvokedCall(llvm::InvokeInst &Invoke, int Indent);
  bool writeAnalysisDispatchCall(llvm::CallBase &Call, int Indent);
  /// Join `p ? field : 0` is the PHI dest, not a rematerialized then-arm
  /// field load used as a call arg (`Find(..., this->m.p->id)`).
  const llvm::PHINode *joinPhiForCallArg(const llvm::Value *Arg,
                                         const llvm::BasicBlock *BB);
  bool mixedPredLastStores(const llvm::AllocaInst *Slot,
                           const llvm::BasicBlock *BB) const;
  const llvm::AllocaInst *joinAllocaForCallArg(const llvm::Value *Arg,
                                               const llvm::CallBase &Call);
  bool phiPrintedAsJoinCallArg(const llvm::PHINode *Phi);
  /// \p Arg as the call spells it; \p PointerSpelling, when given, says
  /// whether the text is an address, as valueStr reports it.
  std::string callArgStr(const llvm::Value *Arg, const llvm::CallBase &Call,
                         unsigned ArgIdx, bool *PointerSpelling = nullptr);
  c_detail::WindowsPrintfCall printfArguments(const llvm::CallBase &Call,
                                              llvm::StringRef Name,
                                              unsigned Printed) const;
  void collectPrintfLoadTypes(const llvm::CallBase &Call);
  c_detail::CallWrappers<llvm::Function> Wrappers;
  const llvm::Function *wrapperTransfer(const llvm::Function &Func,
                                        c_detail::ArgumentTransfer &Step,
                                        c_detail::ParameterDomains &Seed) const;
  c_detail::CallRoles windowsCallRoles(const llvm::CallBase &Call,
                                       llvm::StringRef Name,
                                       const FunctionSym *Function,
                                       unsigned Printed);
  void collectArgumentDomains(llvm::ArrayRef<const llvm::CallBase *> Calls);
  c_detail::ArgumentFlow<llvm::Value> ArgumentFlow;
  TypeRef argumentEnum(const llvm::Value *V) const;
  std::string testConstant(const llvm::Value *Value, uint64_t Bits);
  std::string switchSelector(const llvm::SwitchInst &Switch);
  std::string switchLabel(const llvm::SwitchInst &Switch,
                          const llvm::ConstantInt *Value, bool Normalize);
  std::string argumentOperand(const llvm::Instruction &Owner,
                              const llvm::Value *V);
  /// A view of a single-consumer raw read. Does not retype the pointer or IR.
  llvm::DenseMap<const llvm::Value *, TypeRef> PrintfLoadTypes;
  /// Whether the declaration written for \p Call's callee, or the type a
  /// call through a pointer casts it to, is its LLVM prototype, with an
  /// integer parameter at \p ArgIdx: C converts no address to it
  /// implicitly.
  bool declaredParameterIsInteger(const llvm::CallBase &Call,
                                  llvm::StringRef CalleeName,
                                  unsigned ArgIdx) const;
  /// Whether \p Text is how valueStr spells \p Address as one of the frame's
  /// bytes: a pointer to the frame's array, or to a `char` in it.
  bool spellsFrameBytes(const llvm::Value &Address, llvm::StringRef Text);
  /// Convert an object address for an object-pointer parameter. A checked
  /// header must also see the full extent of a synthesized buffer.
  std::string objectAddressArgument(const llvm::Value &Pointer,
                                    std::string Text, const TypeRef &Declared,
                                    bool Header = true) const;
  std::optional<std::string> enumeratorDisplay(const TypeRef &Ty,
                                               uint64_t Val) const;
  TypeRef enumTypeUsedAsCallArg(const llvm::AllocaInst *Slot) const;
  std::string comparedOperandText(const llvm::Value *V,
                                  const llvm::Value *Other);
  std::string enumStoredText(const llvm::AllocaInst *Slot,
                             const llvm::Value *Stored);
  std::string integerCallStoredText(const llvm::Value *Stored,
                                    bool AsInteger = false);
  std::string inplaceIntegerUpdate(const llvm::StoreInst &SI,
                                   llvm::StringRef Dest,
                                   const llvm::Value *Stored);
  void writePhiCopies(const llvm::BasicBlock *From, const llvm::BasicBlock *To,
                      int Indent, bool ForceMaterialized = false,
                      const llvm::PHINode *Deferred = nullptr,
                      const llvm::PHINode *Declare = nullptr);
  bool phiNeedsEdgeValue(const llvm::PHINode *Phi);
  bool phiIncomingIsPrinted(const llvm::PHINode *Phi, llvm::Value *Incoming,
                            bool ForceMaterialized = false);
  bool phiEdgeNeedsMaterialization(const llvm::BasicBlock *From,
                                   const llvm::BasicBlock *To) const;
  bool isReservedEHNormalTarget(const llvm::BasicBlock *BB) const;
  bool edgePrintsPhiCopy(const llvm::BasicBlock *From,
                         const llvm::BasicBlock *To);
  std::string resolveImportCalleeName(const llvm::Value *Callee) const;
  const llvm::LoadInst *n32ExtendedCalleeLoad(const llvm::Value *Callee) const;
  /// resolveImportCalleeName before UserImportIdentifiers renames it.
  std::string importCalleeCName(const llvm::Value *Callee) const;
  bool isNamedImportCalleeUse(const llvm::Use &U) const;
  bool isImportCalleeOnlyCast(const llvm::Instruction &Inst) const;
  bool isImportCalleeOnlyLoad(const llvm::LoadInst *LI) const;
  bool isInlineFrameFill(const llvm::CallBase &Call) const;
  /// The routine that a copy or a fill LLVM knows by itself prints as a call
  /// of. Empty for every other call.
  llvm::StringRef memoryRoutine(const llvm::CallBase &Call) const;
  bool writeIntrinsicCall(llvm::CallBase &Call, int Indent);
  bool writeInlineAsmCall(llvm::CallInst &Call, const std::string &Name,
                          int Indent);
  /// A forward REP STOS or MOVS of \p Element-byte elements (\p Movs) as
  /// the C library's fill or copy, where that writes exactly its bytes, as
  /// HighC prints it (c_memory::fillCall, c_memory::copyCall).  False, with
  /// nothing written, otherwise.
  bool writeFlatStringRoutine(const llvm::CallInst &Call, bool Movs,
                              unsigned Element, int Indent);
  bool callDoesNotReturn(const llvm::CallBase &Call) const;
  void writeGEP(llvm::GetElementPtrInst &GEP, const std::string &Name,
                int Indent);
  void writeReturn(llvm::ReturnInst &Ret, int Indent,
                   std::string EdgeResult = {});
  void writeInvoke(llvm::InvokeInst &Invoke, const std::string &Name,
                   int Indent);
  void writeCatchSwitch(llvm::CatchSwitchInst &CS, int Indent);
  void writeCleanupRet(llvm::CleanupReturnInst &CR, int Indent);
  /// Writes what the catch \p Dispatch, by which a handler's local unwind
  /// resumes the function (llvmcHandlerResumeTarget), computes, and the values
  /// its edge to the resumed block selects.
  void writeHandlerResumeValues(const llvm::BasicBlock &Dispatch, int Indent);
  std::string windowsEHFilterExpr(const llvm::CatchSwitchInst &CS);
  std::string SEHParentFrameName;
  std::string windowsCxxCatchType(const llvm::CatchPadInst &Pad);
  void emitIndent(int N);
  const llvm::AllocaInst *asAllocaPointer(const llvm::Value *V) const;
  const llvm::Value *allocaStoredValueBefore(const llvm::LoadInst *Load,
                                             bool BoundExpansion = true) const;
  bool isThisFieldAddress(const llvm::Value *V) const;
  /// Last home is a load of `this+imm` (the field *value*, not the address).
  bool isThisFieldValueHome(const llvm::AllocaInst *Slot) const;
  /// Last home is a load of a named synthetic-frame record field.
  bool isFrameFieldValueHome(const llvm::AllocaInst *Slot) const;
  TypeRef recordPointerAllocaType(const llvm::AllocaInst *Slot) const;
  bool isTypedRecordCursorSlot(const llvm::AllocaInst *Slot) const;
  bool isTypedRecordCursorValue(const llvm::Value *V) const;
  bool allocaHasLoad(const llvm::AllocaInst *Slot) const;
  bool cursorSlotIsObserved(const llvm::AllocaInst *Slot) const;
  /// \p Type, when given, takes the type the text's field is declared with.
  std::string ultimateComposedText(const llvm::Value *V,
                                   TypeRef *Type = nullptr);

  //--- Expression rendering (LLVMCExprWriter.cpp) ---
  std::string resolveNdDataName(llvm::StringRef Name) const;
  bool isImageDataAddress(va_t Addr) const;
  /// The address among the code that \p CI holds, which the LLVM emitter
  /// keeps as a number: it gives only data sections globals to point into.
  std::optional<va_t> codeSectionAddress(const llvm::ConstantInt &CI) const;
  std::optional<va_t>
  uniqueAllocaImageImmediate(const llvm::AllocaInst *Slot) const;
  /// The symbol of the original loaded image storage from \p Base, which
  /// its provider defines: `unk_<base>`, as HighC names it too.
  static std::string originalImageStorageSymbol(va_t Base);
  /// Whether \p Addr is the base of the original loaded image storage the
  /// module declares.
  bool isOriginalImageStorageBase(va_t Addr) const;
  /// The note naming the functions the code slots of the image objects in
  /// \p Storage (from \p Base) that the module's code takes the address of
  /// hold: `/* neverd.image-code: 0x<slot>=<symbol> ... */`. Its provider
  /// relocates the image's addresses in the storage, and a code address so
  /// relocated addresses the storage's copy of the code, which does not run;
  /// the note says which function the program runs for each, by the
  /// image's symbol. Empty where none of them holds one, and for Go code.
  std::string imageCodeSlotsNote(const llvm::GlobalVariable &Storage,
                                 va_t Base) const;
  /// The note naming the symbols the loader binds the slots of \p Storage
  /// (from \p Base) that the module's code reads to, which the program can
  /// change after the loader did (collectDataSymbolBindings): `/*
  /// neverd.image-data: 0x<slot>=<symbol> ... */`, a weak symbol's spelled
  /// `weak:<symbol>`, an addend following as `+0x<n>`. Its provider stores
  /// each symbol's address there as the loader does: a GOT slot of an
  /// AArch64 image whose RELRO ends short of a 64 KiB page (lld's layout)
  /// holds `_ZTIi` for a throw. Empty where the code reads none.
  std::string imageDataSlotsNote(const llvm::GlobalVariable &Storage,
                                 va_t Base) const;
  /// The addresses of \p Storage (from \p Base) the module's code takes:
  /// the storage plus a constant, as an address or as an integer.
  std::set<va_t> storageAddressesTaken(const llvm::GlobalVariable &Storage,
                                       va_t Base) const;
  /// The bases of the module's original loaded image storage
  /// (isOriginalImageStorageBase), for the module they were read from.
  mutable const llvm::Module *StorageBasesModule = nullptr;
  mutable std::set<va_t> StorageBases;
  /// The functions the rows of the module's Windows EH function table name,
  /// indexed once per table for isAnalysisOnlyFunction.
  mutable const llvm::NamedMDNode *WindowsEHTableIndexed = nullptr;
  mutable unsigned WindowsEHTableRows = 0;
  mutable llvm::SmallPtrSet<const llvm::Function *, 16> WindowsEHTableFunctions;
  std::string namedImageObject(va_t Addr) const;
  /// The name the user, the debug information or a symbol gives the image
  /// object at \p Addr, and what it is spelled from; both empty where nothing
  /// names it.
  std::pair<std::string, std::string> imageObjectSymbol(va_t Addr) const;
  /// Recognized image text at a proved data address, shared by loads and
  /// pointer arguments even when the image declaration is folded away.
  std::string imagePointerComment(const llvm::Value *Pointer) const;
  /// Annotate a checked pointer argument without replacing its storage.
  std::string imagePointerArgument(const llvm::Value *Pointer,
                                   std::string Text) const;
  std::optional<va_t> imageDataVA(const llvm::Value *V) const;
  static unsigned imageIntegerAccessSize(const llvm::Type *Ty) {
    if (!Ty || !Ty->isIntegerTy())
      return 0;
    const unsigned Bits = Ty->getIntegerBitWidth();
    return Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 || Bits == 80 ||
                   Bits == 128
               ? Bits / 8
               : 0;
  }
  /// A shared image range and byte offset within its IR byte-array global.
  std::optional<std::pair<const llvm::GlobalVariable *, uint64_t>>
  imageByteArrayBacking(const llvm::Value *V, uint64_t AccessSize) const;
  /// Pointer into that backing range.  Interior offsets must not become
  /// independent C globals.
  std::optional<std::string> imageByteArrayPointer(const llvm::Value *V,
                                                   uint64_t AccessSize) const;
  std::optional<uint64_t> foldReadonlyScalar(va_t Addr, uint16_t Size) const;
  std::optional<std::string> foldImmediate(const llvm::Value *V) const;
  /// The image address of the object the unit declares for pointer \p V,
  /// which imageDataCName names; nullopt for none, or for bytes of an array
  /// the module defines.
  std::optional<va_t> declaredImageDataVA(const llvm::Value *V) const;
  std::string imageDataCName(const llvm::Value *V) const;
  std::string getName(const llvm::Value *V);
  std::string rawSourceName(const llvm::Value *V);
  TypeRef statedVariableType(const llvm::Value *V) const;
  std::optional<SourceFunctionTypeHint>
  mipsRecordDeclaration(const llvm::Function &Function) const;
  const SourceCallTypeHint *analystCallHint(const llvm::CallBase &Call) const;
  std::string sourceVariableDeclaration(const llvm::Instruction &I,
                                        llvm::StringRef Name);
  std::map<const llvm::Value *, std::string> SourceValueIds;
  std::string freshVar(const std::string &Hint = "v");
  std::string valueStr(const llvm::Value *V, bool *PointerSpelling = nullptr);
  /// Fallback for a dereferenced machine address, not a pointer value.
  std::string accessPointerStr(const llvm::Value *Address);
  /// valueStr as a value `__builtin_bit_cast` may take: Clang 21-23 read a
  /// vector's first element for the element lvalue `(v)[i]`.
  std::string bitCastSourceStr(const llvm::Value *V);
  std::string globalNameStr(const llvm::GlobalValue *Global);
  /// The identifier of \p Global. Empty where it has no name or stands for an
  /// address of the image.
  std::string globalIdentifier(const llvm::GlobalValue &Global) const;
  const llvm::Constant *foldConstantExpr(const llvm::Constant *C) const;
  /// Integer constants retain their literal bits. Pointer constants carry
  /// their address interpretation explicitly.
  std::string constStr(const llvm::Constant *C,
                       bool *PointerSpelling = nullptr);
  std::string selectExpr(const llvm::SelectInst &Select);
  std::string mergeOperandStr(const llvm::Instruction &Merge,
                              const llvm::Value *Operand);
  std::string blockLabel(const llvm::BasicBlock *BB);
  std::string binopStr(unsigned Opcode, const std::string &LHS,
                       const std::string &RHS, llvm::Type *Ty,
                       const llvm::Value *Right);
  std::string integerPointerOperandStr(const llvm::Value *Operand,
                                       const llvm::CallBase *Call = nullptr,
                                       unsigned ArgIdx = 0);
  std::optional<std::string>
  targetPointerMaskIdentity(const llvm::BinaryOperator &Op);
  std::optional<std::string> lowBitsMaskCast(const llvm::BinaryOperator &Op);
  std::string castStr(unsigned Opcode, const std::string &Src,
                      llvm::Type *SrcTy, llvm::Type *DstTy);
  /// The text \p Cast reads as where its operand reads as \p Text: the
  /// same for a pointer cast, and the conversion the cast makes between an
  /// integer and a pointer or to, from and between floating-point numbers.
  /// Empty where no text states the cast's value, as for the bits of a number
  /// read as another type.
  std::string castOfText(const llvm::CastInst &Cast, const std::string &Text);
  std::string cmpStr(llvm::CmpInst::Predicate Pred, const std::string &LHS,
                     const std::string &RHS, bool IsFP,
                     bool CastUnsigned = true);
  /// Width-aware spelling shared by assigned, inline and inverted icmp.
  /// No outer parentheses; renderInline adds them for expression context.
  std::string icmpInlineText(const llvm::ICmpInst &CI, bool Invert = false);
  /// True when \p V prints as an unsigned integer of exactly \p Bits.
  /// Untyped values and widening views stay cast.
  bool operandIsUnsignedWidth(const llvm::Value *V, unsigned Bits) const;
  std::string unsignedCompareOperand(const llvm::Value *V, std::string Text);
  std::string renderInline(const llvm::Instruction &Inst);
  std::string unknownValueText(llvm::StringRef Reason) const;
  /// Notes, for each missing machine value of \p Fn and each value read from
  /// one (DeferredUnknownFlags), the constant it holds in every bit its
  /// readers observe, where those bits are known whatever the missing state
  /// held: a mask discards them, as Go's runtime.f64equal keeps CL's SETNP
  /// byte alone, or no reader observes a bit of it (observedBitsOf).
  /// valueStr prints that constant rather than an availability guard that
  /// traps on every call. Run once the deferred values are known, before
  /// any statement is written.
  void collectObservedKnownBits(llvm::Function &Fn);
  /// The call argument \p Phi stands for (joinPhiForCallArg) reads every bit
  /// of it, though no reader names it. Refuses the function when that read
  /// observes a bit of missing state collectObservedKnownBits printed as a
  /// constant; the join's own read keeps its guard (deferredValueText).
  void checkJoinCallRead(const llvm::PHINode &Phi);
  std::string renderInlineImpl(const llvm::Instruction &Inst);
  std::optional<std::string> unknownBitwiseText(const llvm::BinaryOperator &Op);
  /// \p Call as C; as a \p Statement, whose value nothing reads.
  std::string callExpr(const llvm::CallBase &Call, bool Statement = false);
  /// \p Call, which hands code of no body of this unit AArch64 result
  /// storage in X8, through the support routine (AArch64ResultStorageC.h).
  std::string aarch64ResultCallText(const llvm::CallBase &Call);
  /// The C function-pointer type of \p Call's callee, from the call's own
  /// type and convention.  \p Strict refuses what shown C may approximate.
  std::string indirectCalleeType(const llvm::CallBase &Call, bool Strict);
  /// Whether \p Call, through a pointer, takes its two pointer-sized integer
  /// results from the register pair that a C integer of twice the width
  /// returns in (r0:r1, EDX:EAX, v0:v1). A C record of the two returns
  /// through memory there, so the call is typed as returning that integer,
  /// whose bytes are the pair's in either byte order. A callee with a
  /// declaration of its own, an import or an analyst's signature, keeps it;
  /// a named callee whose two results the unit carries in that integer
  /// (pairResultCarrier) is called as it is declared.
  bool returnsIntegerRegisterPair(const llvm::CallBase &Call) const;
  /// Whether \p Fn returns two pointer-sized integers in that register pair,
  /// as a Rust function returns a fat pointer, and no header, runtime table
  /// or user declares it otherwise. A record would return through memory
  /// there, which neither native callers nor a native callee use: the unit
  /// declares and defines the function as returning the integer of twice the
  /// width, whose bytes are the record's.
  bool pairResultCarrier(const llvm::Function &Fn) const;
  /// The parameters an indirect \p Call's callee takes where it loads the
  /// callee from a typed record's member that points to a function, as
  /// SystemTable->ConOut->OutputString does; none otherwise.
  std::optional<unsigned> typedSlotParamCount(const llvm::CallBase &Call) const;
  std::string preservedIndirectCalleeStr(const llvm::CallBase &Call);
  std::string atomicRMWText(const llvm::AtomicRMWInst &AI);
  std::string ctorThisAddress(const llvm::CallBase &Call);

  //--- State ---
  LLVMCOut OS;
  CEmitterOptions Opts;
  DebugContext *Dbg;
  const BinaryImage *Img;
  const llvm::Module *CurMod = nullptr;
  bool KeepPointerStores;
  bool NeedsAArch64ShadowStack = false;
  bool GuardAnalysisOnlyFunctions;
  CSourceRecorder *SourceRecorder = nullptr;
  const LLVMCInstructionAddresses *SourceAddresses = nullptr;
  const RelocationProvenanceIndex *Relocations = nullptr;
  mutable CDataSymbolSizes SymbolSizes;
  /// The operation currently consuming an unavailable value. Inline rendering
  /// establishes its own context, so cached expressions never inherit a
  /// caller's address or the unknown seed's definition site.
  const llvm::Instruction *EmittingInstruction = nullptr;
  // An emitted store observes its whole RHS before control reaches a
  // following call. A skipped or folded store cannot establish this.
  const llvm::StoreInst *LastObservedStore = nullptr;
  /// A complete vector assembly observes scalar lanes at this consumer.
  /// Only diagnostic attribution uses it; availability proofs retain the
  /// scalar instruction's own context, and lane spellings are not cached.
  const llvm::Instruction *VectorGatherConsumer = nullptr;
  const llvm::Function *OnlyFunction = nullptr;
  llvmc::SourceFunctions SelectedFunctions;
  std::set<const llvm::GlobalValue *> SelectedGlobals;
  std::set<std::string> EmittedGlobalNames;
  /// The routines writeImportCalleeDecls declares, ordinary identifiers a
  /// record of the same name leaves to its tag (`struct stat64`).
  std::set<std::string> DeclaredCalleeNames;
  /// When false, emit recovered statements without a C wrapper so analysis-only
  /// functions can nest the listing inside `#if 0` of the trap stub.
  bool EmitFunctionWrapper = true;
  CProjectionIdentifierAllocator GlobalIdentifierAllocator;
  std::string Win64CallABI;
  std::map<std::pair<Intrinsic, unsigned>, std::string> FPStateHelperNames;
  /// Raises a Windows program's divide error; empty where no division needs it.
  std::string X86DivideErrorHelper;
  std::map<uint32_t, std::string> AArch64MemoryHelpers;
  /// The helper each modeled supervisor call in the unit prints through.
  std::map<Intrinsic, std::string> SyscallHelperNames;
  struct FunctionSpelling {
    std::string Identifier;
    /// The C name of the symbol, before header aliases and suffixes.
    std::string Symbol;
    /// The original spelling for CSourceName, only in a render that records it.
    std::string Source;
  };
  llvm::DenseMap<const llvm::Function *, FunctionSpelling> FunctionSpellings;
  /// The LLVM intrinsics a helper this unit defines stands for.
  std::set<const llvm::Function *> HelperIntrinsics;
  /// Whether this unit leaves out each definition whose C throws, and names
  /// it (CEmitterOptions::RefusedDefinitions), where nothing follows one
  /// pass's text.
  bool LeavesOutRefusedDefinitions = false;
  /// Includes identifiers reserved before a header forces an alias.
  llvm::StringSet<> FunctionIdentifierNames;
  /// Names whose symbol, checked prototype or observed machine result
  /// rules out the synthetic Microsoft member declaration.
  mutable llvm::StringSet<> OrdinaryFunctions;
  /// The identifier each routine the user declares, called through its
  /// import, takes where a header the unit includes declares the C library's
  /// routine of its name, by that name (writeIncludes), and the name each
  /// such identifier links by.
  std::map<std::string, std::string> UserImportIdentifiers;
  std::map<std::string, std::string> UserImportLinkNames;
  /// Exact projected prototypes captured while rendering definitions. They
  /// include source presentation choices such as inferred void and sret.
  std::map<const llvm::Function *, std::string> DefinitionDeclarations;
  /// One function's text declares a definition it prints before its
  /// definition is written (a recursive call through a thunk): the marker
  /// that declaration holds until the definition gives its prototype, and the
  /// prototype the LLVM types spell, for a definition that is not written.
  std::vector<std::tuple<const llvm::Function *, std::string, std::string>>
      PendingDefinitionDeclarations;
  std::map<const llvm::GlobalVariable *, std::string> ExternalDataIdentifiers;
  /// The identifier of each symbol the module declares as data that a call
  /// calls (an import its GOT mirror names), which writeImportCalleeDecls
  /// declares as a routine: allocated as a function's is, as two imports
  /// can spell one identifier (Mach-O's `__Znwm` and `__ZnwmSt11align_val_t`,
  /// `operator_new` each), and the C name of the symbol it links by.
  std::map<const llvm::GlobalVariable *, std::string> CallableImportIdentifiers;
  std::map<std::string, std::string> CallableImportSymbols;
  /// Global declarations called as code addresses, never data objects.
  std::set<const llvm::GlobalVariable *> CallableGlobalDeclarations;
  /// The image's own copies of C library routines, whose identifiers step
  /// aside from the names the headers declare.
  std::set<const llvm::Function *> HeaderRoutineCopies;
  /// Import entry names that are C names (SymbolDecorations.def).
  llvm::StringSet<> ImportEntryCNames;
  /// The calls a function's next render keeps as statements: its text
  /// printed each other than once where the analysis inlined it.
  std::set<const llvm::CallBase *> StatementCalls;
  // Shared SEH handlers can resume a loop across several protected ranges.
  // Preserve their individual block scopes and explicit CFG edges.
  bool ExplicitSEHBlockScopes = false;
  /// The dispatches whose `__try`s begin with a hold (COFFSEHHolds.h), and
  /// those of them that a printed one did.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 4> HeldDispatches;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 4> PrintedHolds;
  /// What the definition being written asks for besides.
  c_stub::FaultCare HeldCare = c_stub::FaultCare::None;
  /// Those of COFFSEHHolds.h that the unit's definitions say.
  c_stub::SEHHoldNames HoldNames;
  /// Protected memory reads that need their own Win32 unwind edge.
  llvm::SmallPtrSet<const llvm::LoadInst *, 8> RegistrationReads;
  /// Original Win32 CRT captures used by a nested source cleanup.
  llvm::SmallPtrSet<const llvm::CallBase *, 8> RegistrationCaptures;

  int NextVar = 0;
  std::map<const llvm::Value *, std::string> ValNames;
  /// The names in the scope of the function being printed.
  mutable std::set<std::string> UsedNames;
  const llvm::Function *CurrentFunction = nullptr;
  mutable std::optional<llvm::StringSet<>> FileScopeNames;
  /// Separate FPREM/FNSTSW IR calls whose status was captured inside the
  /// FPREM asm before C compilation can spill and pop the x87 stack.
  std::set<const llvm::CallInst *> CapturedX87StatusCalls;
  std::map<const llvm::BasicBlock *, std::string> BlockLabels;
  std::map<const llvm::BasicBlock *, size_t> DeferredBlockLabels;
  /// The blocks at whose label Clang must be told that a jump there left an
  /// `__except`'s `__try` (COFFSEHStates.h).
  std::set<const llvm::BasicBlock *> SEHLandings;
  std::set<const llvm::BasicBlock *> ReferencedBlocks;
  /// The function each label table is defined in (collectLabelTables).
  llvm::DenseMap<const llvm::GlobalVariable *, const llvm::Function *>
      LabelTables;
  /// The function whose label tables are being written: only there is a
  /// block's address a constant C can spell.
  const llvm::Function *LabelTableOwner = nullptr;
  /// The blocks of the function being written whose address a label table
  /// takes. Each keeps a label wherever its code is laid out.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> AddressLabelBlocks;
  /// Notes that \p Block's code starts at the text written next, when a
  /// label table takes its address: its own statements, or the copies and
  /// jump of its edge when it has none.
  void noteLabelPlace(const llvm::BasicBlock *Block) {
    if (!AddressLabelBlocks.empty() && AddressLabelBlocks.count(Block))
      DeferredBlockLabels.try_emplace(Block, OS.stream().tell());
  }
  /// LLVM block order is immutable during one function projection. Rebuild
  /// once in setupFunction so regional layout queries need no function scan.
  llvm::DenseMap<const llvm::BasicBlock *, size_t> BlockLayout;
  bool HasCIntrinsics = false;
  bool UsesMicroMIPSAttribute = false;
  bool UsesMicroMIPSReferenceAttribute = false;
  bool UsesMIPS16Attribute = false;
  /// The scalars simple loads and stores access, which are declared when
  /// UseUnalignedPointers is set.
  c_memory::AccessedScalars AccessedScalars;
  /// The aliases were declared; an access spelled through one needs that.
  bool UnalignedTypesWritten = false;
  c_detail::WindowsConstants WindowsConstants;
  std::set<std::string> IntrinsicMappedNames;
  LLVMCAnalysisState Analysis;
  llvm::DominatorTree Dominators;
  std::map<const llvm::Value *, std::string> InlineCache;
  /// Fixed expression boundaries, chosen before declarations or assignments
  /// can be omitted and retained by later display-only inlining passes.
  std::set<const llvm::Value *> MaterializedExpressions;
  /// A captured scalar update can move to its own store only after every
  /// remaining SSA use and intervening effect has been checked.
  std::map<const llvm::StoreInst *, const llvm::BinaryOperator *>
      RawMemoryUpdates;
  std::set<const llvm::Instruction *> RawMemoryUpdateInputs;
  std::set<const llvm::LoadInst *> RawMemoryExpressionLoads;
  /// Calls currently being printed as expressions, so a cyclic reprint
  /// falls back to the instruction name.
  std::vector<const llvm::CallBase *> RenderingCalls;
  /// The records whose members the text reads, by their names in the
  /// source, which writeRecordDefinitions has the local types define: the
  /// text reaches them through members and need not spell them.
  mutable std::set<std::string> MemberRecords;
  /// Tags and displayed enumerators supplied by included library headers.
  /// The textual type scan must not request their local definitions again.
  mutable std::set<std::string> HeaderCallRecords;
  /// A header's tag need not also be a typedef with the same name.
  std::map<std::string, std::string> HeaderCallRecordTags;
  mutable std::map<const llvm::Value *, std::string> KnownImmediates;
  bool UseScalarExpressionTypes = false;
  std::set<std::string> ScopedScalarNames;
  mutable std::set<const llvm::Value *> ActiveImmediateFolds;
  mutable unsigned ImmediateFoldWork = 0;
  mutable const llvm::Function *LocalLoadValuesFor = nullptr;
  mutable llvm::DenseMap<const llvm::LoadInst *, const llvm::Value *>
      LocalLoadValues;
  mutable llvm::DenseMap<const llvm::AllocaInst *, bool> ExactLocalLoadSlots;
  /// Exact local definitions for bounded address/type analysis, independent
  /// of the expression-size limit used when printing an expanded value.
  mutable llvm::DenseMap<const llvm::LoadInst *, const llvm::Value *>
      LocalReachingValues;
  mutable llvm::DenseMap<const llvm::LoadInst *, bool> InitializedAllocaLoads;
  mutable llvm::DenseMap<const llvm::LoadInst *, const llvm::Value *>
      CrossBlockLoadValues;
  mutable std::map<const llvm::AllocaInst *, std::string> AllocaImmediates;
  /// Value names and cast operands do not change while this function prints.
  mutable llvm::DenseMap<const llvm::Value *, bool> UnknownPlaceholderCache;
  /// Read-before-overwrite for an entry zero store depends only on immutable
  /// function IR. Clear when setupFunction selects another function.
  mutable llvm::DenseMap<const llvm::StoreInst *, bool> KilledEntryZeroCache;
  /// The LLVM function is immutable while it is projected to C.  Cache the
  /// address-escape classification until setupFunction selects another one.
  mutable llvm::DenseMap<const llvm::AllocaInst *, bool>
      AllocaAddressTakenCache;
  struct AllocaUseFacts {
    llvm::SmallVector<const llvm::LoadInst *, 4> Loads;
    bool OnlyDirectMemoryUsers = true;
    bool OnlyNonvolatileStores = true;
  };
  const AllocaUseFacts &allocaUseFacts(const llvm::AllocaInst *Slot) const;
  // Stable storage permits nested queries for other homes while iterating.
  mutable std::map<const llvm::AllocaInst *, AllocaUseFacts> AllocaUses;
  /// A field/default join needs a store of a load (possibly cast or frozen).
  /// This necessary shape depends only on immutable function IR, not on
  /// current immediate, record, or variable-name projections.
  struct FieldDefaultCandidates {
    llvm::SmallVector<const llvm::StoreInst *, 2> Stores;
    bool Complete = false;
  };
  mutable std::map<const llvm::AllocaInst *, FieldDefaultCandidates>
      FieldStoreCandidates;
  struct ImmediateUser {
    const llvm::StoreInst *Store = nullptr;
    bool IsSelfCopy = false;
  };
  /// Retain ordered non-load users of immutable function IR, but fold their
  /// values against current print state.  Nested walks add other slots, so
  /// their insertion must not invalidate an iterator in the outer walk.
  mutable std::map<const llvm::AllocaInst *,
                   llvm::SmallVector<ImmediateUser, 2>>
      UniqueImmediateUsers;
  /// The headers the output includes.
  std::set<std::string> IncludedHeaders;
  /// Whether an included header declares data object \p Name
  /// (LibCDataObjects.def), which C then reaches as the header declares it.
  bool headerDeclaresObject(llvm::StringRef Name) const {
    const char *Header = libc::headerOfDataObject(Name);
    return Header && IncludedHeaders.count(Header);
  }
  mutable CProjectionIdentifierAllocator ImageIdentifierAllocator;
  // Raw inttoptr constants can address an unnamed read-only table when
  // there is no LLVM global for it. All offsets share the same storage.
  struct ImageTextStorage {
    std::string Name;
    llvm::ArrayRef<uint8_t> Bytes;
  };
  mutable std::map<va_t, ImageTextStorage> ImageTextArrays;
  std::optional<std::string> imageTextAddress(va_t Address) const;
  mutable std::map<va_t, std::string> ImageObjectNames;
  /// The name the image's data symbol at \p Addr gives the object there, and
  /// the symbol as C spells it, which namedImageObject spells an identifier
  /// from; nullopt where the image names no data there.
  std::optional<std::pair<std::string, std::string>>
  imageDataSymbolName(va_t Addr) const;
  /// Original symbol spellings and recognized image text, by identifier.
  mutable std::map<std::string, std::string> ImageObjectSymbols;
  /// Text already scanned while naming an image object, reused at its reads.
  mutable std::map<va_t, std::string> ImageObjectStrings;
  /// Original symbol spelling or recognized text beside an image declaration.
  std::string imageObjectSymbolLine(llvm::StringRef Name) const;
  /// Image data no symbol or debug information names: its name is the
  /// writer's own.
  mutable std::set<va_t> SynthesizedImageObjects;
  /// Whether namedImageObject(\p Addr) is a name the writer made up.
  bool synthesizedImageObject(va_t Addr) const {
    namedImageObject(Addr);
    return SynthesizedImageObjects.count(Addr) != 0;
  }
  /// How the module's code reaches each image data address: the sizes of its
  /// accesses and whether it calls through the pointer there, which name
  /// unnamed data as the listing names it.
  struct ImageDataUse {
    std::set<uint64_t> AccessBytes;
    bool CallSlot = false;
  };
  std::map<va_t, ImageDataUse> ImageDataUses;
  void collectImageDataUses(llvm::Module &Mod);
  /// Declare the imports that calls through slots the loader binds outside
  /// the import table print by name (resolveImportCalleeName), with the type
  /// the calls return.
  void writeImportCalleeDecls(llvm::Module &Mod);
  /// The import a call through a slot the loader binds, or to the symbol
  /// such a slot holds, reaches; empty for any other call.
  std::string boundImportCallee(const llvm::CallBase &Call) const;
  /// Last store in the current block. Cleared with `AllocaImmediates`.
  std::map<const llvm::AllocaInst *, const llvm::Value *> AllocaLastValues;
  /// Last store seen in `collectTypedHomes`. Survives per-block
  /// `AllocaLastValues` resets so a later-block rem can still name
  /// `key % this->m_table.m_nBins`.
  std::map<const llvm::AllocaInst *, const llvm::Value *> AllocaHomeValues;
  /// Allocas stored exactly once. Safe to follow `AllocaHomeValues`
  /// across blocks; reused cursor homes stay out.
  std::set<const llvm::AllocaInst *> UniqueHomes;
  std::set<const llvm::AllocaInst *> JoinCallArgAllocas;
  std::map<const llvm::AllocaInst *, std::set<const llvm::BasicBlock *>>
      JoinArmBlocks;
  /// Blocks printed inside the current braces, and the destination of
  /// a skip that may need an explicit goto immediately after them.
  struct BracedLayout {
    const llvm::SmallPtrSetImpl<const llvm::BasicBlock *> *Blocks = nullptr;
    const llvm::BasicBlock *Skip = nullptr;
  };
  BracedLayout BracedRegion;
  /// Assign-and-branch arms already printed inside a conditional.
  std::set<const llvm::BasicBlock *> FoldedJoinArms;
  /// Single-predecessor else bodies printed at the branch so their later
  /// copy is skipped.
  std::set<const llvm::BasicBlock *> InlinedFallthroughBlocks;
  /// Collect-time immediates for omitted allocas whose every store folds to
  /// the same value. Survives per-block `AllocaImmediates` resets.
  std::map<const llvm::AllocaInst *, std::string> OmittedAllocaImmediates;
  std::optional<FunctionSym> DebugFn;
  /// DebugFn's parameters are the function's arguments in order.
  bool DebugPositional = true;
  TypeRef DebugThisRecord;
  const llvm::Argument *DebugThisArg = nullptr;
  /// The type the debug information gives each parameter.
  std::map<const llvm::Argument *, TypeRef> ParamDebugTypes;
  /// The debug parameter each argument holds, bound by where the convention
  /// passes it (bindDebugParams), and the name each reads as.  Unbound for
  /// an MSVC indirect result, whose arguments keep their positions.
  std::vector<DebugParamBinding> ArgDebugBindings;
  std::vector<std::string> ArgDebugNames;
  bool DebugArgsBound = false;
  /// Binds the debug signature's parameters to \p Fn's arguments.
  void bindDebugArguments(const llvm::Function &Fn);
  /// The name the debug signature gives \p Arg, or empty.
  std::string debugArgumentName(const llvm::Argument &Arg) const;
  /// ArgDebugBindings, where the arguments are bound by where they arrive.
  std::optional<llvm::ArrayRef<DebugParamBinding>> boundDebugArguments() const;
  /// Which argument is the hidden pointer to an MSVC indirect result, and -1
  /// for none.
  int debugResultArgument() const;
  /// The debug parameter argument \p ArgNo holds whole; none when it holds
  /// none.
  std::optional<DebugParamBinding> debugParamBindingOf(unsigned ArgNo) const;
  /// The function's address in the image, which a relocatable object's
  /// first function has as zero; none for a function of no address.
  std::optional<va_t> FunctionEntry;
  const llvm::AllocaInst *SyntheticFrame = nullptr;
  uint64_t FrameBaseOffset = 0;
  /// The regions of the original frame the synthetic one holds, where it
  /// leaves out the bytes that hold no object.
  std::vector<FramePiece> FramePieces;
  /// Whether the function names the address past a region, which the next
  /// one's first byte can have.
  bool NamesRegionEnds = false;
  /// The displacement from the entry stack pointer of the byte at \p Off of
  /// the synthetic frame, and how far past the byte its region goes on.
  int64_t frameDisplacement(uint64_t Off) const;
  uint64_t frameBytesFrom(uint64_t Off) const;
  /// The size of the region that the byte at \p Off begins, where every use of
  /// that address means the region's first byte; else zero.
  uint64_t frameRegionAt(uint64_t Off) const;
  struct NamedFrameSlot {
    uint64_t Off = 0;
    std::string Name;
    TypeRef Type;
    /// Call-site pointee (`ArgList* args`) kept when PDB `Type` is richer
    /// (`TPtr`). Integer stores print `types_` / `values_`; loads stay `.p`.
    TypeRef CallType;
    /// Address used as `&slot` or stored into `values_`. Leftover EAX
    /// siblings sit next to these homes and are not themselves taken.
    bool AddressTaken = false;
    /// In a frame record, the type the member was laid out with. Later
    /// display typing does not move or widen it.
    TypeRef MemberType;
    /// `Type` is a debug symbol's: the object's extent, which a prototype's
    /// pointee (one element of an array, say) must not replace.
    bool DebugType = false;
  };
  mutable std::map<uint64_t, NamedFrameSlot> FrameSlots;
  /// What the object at \p Disp is called: \p Wanted, or by its place where
  /// that is empty or something else in its scope has it. \p Own is what the
  /// object is called already.
  std::string frameObjectName(int64_t Disp, llvm::StringRef Wanted,
                              llvm::StringRef Own = {}) const;
  /// The slot at \p Off, which holds a \p Type where it is new.
  const NamedFrameSlot &accessedSlot(uint64_t Off, const TypeRef &Type) const;
  /// The frame must stay one object (an escape that nothing bounds, a span that
  /// crosses slots): its named slots print as members of one record laid out
  /// exactly like the frame bytes, spelled `FrameRecordName.slot`.
  bool FrameRecord = false;
  bool IndirectFrameRecord = false;
  std::string FrameRecordName;
  /// When all observers are confined to independently accessed words,
  /// the surviving interval in the original alloca's coordinates.
  std::optional<std::pair<uint64_t, uint64_t>> FrameRecordBounds;
  /// Address within the shared storage, not within one of its fields.
  std::string frameRecordByteAddress(uint64_t Off) const;
  /// The objects whose addresses leave the frame, by their first byte in it,
  /// with the type that tells how much of each a callee reaches. Empty where
  /// an address can lead anywhere in the frame, which then stays one.
  std::map<uint64_t, TypeRef> HandedObjects;
  /// Whether the byte at \p Off is in one of them.
  bool inHandedObject(uint64_t Off) const;
  /// Finds the analyst's variables their places before anything else takes the
  /// bytes: as objects beside those above, or as members of a frame's record.
  void placeAnalystVariables();
  /// Whether an access to [\p Begin, \p End) touches bytes of no object, or
  /// of one alone.
  bool keepsToOneObject(uint64_t Begin, uint64_t End) const;
  /// The type of what the debug information puts at \p Disp, a parameter kept
  /// in the frame as well; null where that is nothing or of no known type.
  TypeRef debugTypeAt(int64_t Disp) const;
  /// The places in \p Frame whose addresses the function takes for more than
  /// an access, or a call that fills or copies a constant count of bytes.
  std::set<uint64_t> takenFrameAddresses(const llvm::AllocaInst &Frame) const;
  /// Whether [\p Begin, \p End) can be all that a callee given its address
  /// reaches: what the function keeps behind it follows as closely as its
  /// alignment lets it. Bytes left open between the two are of something
  /// larger that the debug information does not tell of, a temporary say, and
  /// that has its place there in another part of the function. A frame that
  /// stays whole holds saved registers as well, which the function does not
  /// name: nothing is known there of what is left open.
  bool endsWhereNextBegins(uint64_t Begin, uint64_t End) const;
  /// Makes the objects whose addresses leave the frame locals, and each word
  /// the function keeps beside them. False if something needs them together.
  bool separateFrameObjects();
  /// Name a transfer-only range in a retained record as its bytes.
  /// A transfer spanning other fields still uses the record's address.
  void placeFrameTransfers(const std::map<uint64_t, uint64_t> &Borrows);
  /// In a frame record, the record that some bytes of the frame are by the
  /// parameter of a callee their address goes to, by the place of the first.
  /// What the function itself reads and writes there are its fields.
  std::map<uint64_t, TypeRef> FrameArgumentRecords;
  void collectFrameArgumentRecords(const llvm::Function &Fn);
  /// The field of \p Slot, a member of the frame record, that starts \p Rel
  /// bytes into it: its address, or an access of exactly its \p Bytes.
  std::optional<TypedAccess> frameRecordField(const NamedFrameSlot &Slot,
                                              uint64_t Rel, uint16_t Bytes,
                                              bool AddressOf) const;
  /// \p Slot's spelling: its name, or its member of the frame record.
  std::string slotText(const NamedFrameSlot &Slot) const;
  /// The offset in the frame at which the frame record begins.
  uint64_t frameRecordBegin() const;
  /// Whether a member of type \p Ty (`uint64_t` when null) at frame offset
  /// \p Off fits the frame record: inside the frame, aligned for its type,
  /// and clear of every other member.
  bool frameRecordAdmits(uint64_t Off, const TypeRef &Ty) const;
  /// The frame record's declaration, from the members the body printed.
  std::string frameRecordDeclaration(const llvm::AllocaInst &Frame) const;
  /// Whether a named frame slot \p Load reads can print at each use: every
  /// use prints later in its block, and nothing between may write memory.
  /// Otherwise the load reads the slot into its temporary where it is.
  bool slotReadAtUses(const llvm::LoadInst &Load) const;
  mutable std::map<const llvm::LoadInst *, bool> SlotReadAtUses;
  /// Whether something that may write a byte \p Load read can run after the
  /// load and before a statement that would evaluate the read where it
  /// prints at its uses: a store at an address the same value and offsets
  /// name (peelPointerOffset) over those bytes, a store through another
  /// pointer or at a computed index, a call, or an atomic. A member or
  /// element read (typedLoadAccess, typedIndexAccess) prints there as the
  /// member, which would then read what that left: `old = p->next;
  /// p->next = 0; return old;` must not return a second read of `p->next`,
  /// nor `v = n->v; poke(n); return v + n->v;` add the new value twice. Such
  /// a load reads into its temporary where it is, as a frame slot's does
  /// (slotReadAtUses), and a member read is from its statement on one of the
  /// expressions computed where they stand (MaterializedExpressions).
  ///
  /// Memory the read cannot reach is not looked at: a local of the function
  /// whose address never escapes, any local when the read goes through an
  /// argument or a global (those cannot point into a frame that did not
  /// exist yet) or through a pointer the function had before the local's
  /// address could get out (localEscapesBefore), and another global. A read
  /// whose value is also stored to a local is left alone: that local may print
  /// as the member wherever it is read, a form with no temporary to name.
  bool readCrossesItsStore(const llvm::LoadInst &Load) const;
  /// Drops what readCrossesItsStore decided: an address can peel to another
  /// value once more homes and texts are known.
  void forgetReadCrossings() const;
  /// One instruction of a function that may write memory: a store at an
  /// offset from \p Base (\p Bytes of it, any where 0), or anything else
  /// (a call, an atomic, a store whose address does not peel) with no base.
  struct ReadWriter {
    const llvm::Instruction *Inst;
    const llvm::Value *Base = nullptr;
    uint64_t Off = 0;
    uint64_t Bytes = 0;
  };
  struct ReadWriters {
    std::vector<ReadWriter> All;
    /// Indexes into All, in each block's order.
    llvm::DenseMap<const llvm::BasicBlock *, llvm::SmallVector<unsigned, 4>>
        ByBlock;
  };
  /// The writers of \p Fn, kept for the function written last.
  const ReadWriters &functionWriters(const llvm::Function &Fn) const;
  /// Whether the pointer \p At produces may point into \p Local: it is
  /// computed from the local's address, or that address can be in memory, or
  /// with a callee, by the time \p At runs (a store of it or of anything
  /// computed from it, a call or a return that takes such a value, or a use
  /// the walk does not know, that can run before \p At).
  bool localEscapesBefore(const llvm::AllocaInst &Local,
                          const llvm::Instruction &At) const;
  mutable std::map<const llvm::LoadInst *, bool> ReadCrossesItsStore;
  mutable std::optional<std::pair<const llvm::Function *, ReadWriters>>
      ReadWritersOf;
  /// What localEscapesBefore found of a local: the values computed from its
  /// address and the instructions that may let it out, or nothing when the
  /// walk ran out of work.
  struct LocalAddressUses {
    bool Complete = true;
    llvm::SmallPtrSet<const llvm::Value *, 16> Derived;
    std::vector<const llvm::Instruction *> Escapes;
  };
  mutable std::map<const llvm::AllocaInst *, LocalAddressUses> LocalEscapes;
  /// The width of a proven private scalar comes from an independent
  /// full access, not the pointer, transfer length or a narrow update. A word
  /// beside the objects whose addresses leave the frame is one too.
  std::map<uint64_t, uint16_t> FrameScalarWidths;
  /// An access at offset zero need not span the entire scalar alloca.
  /// All views of such a slot share storage, not a scalar SSA home.
  llvm::SmallPtrSet<const llvm::AllocaInst *, 4> PartialAllocas;
  /// Overlapping accesses and a transfer not covered by a scalar
  /// need byte views of the same backing frame, not invented words.
  std::set<uint64_t> OverlappingFrameAccessOffsets;
  /// The byte ranges [begin, end) of the synthetic frame the function's
  /// loads and stores access, sorted.
  std::vector<std::pair<uint64_t, uint64_t>> FrameAccessExtents;
  /// Exact displacement queries only; no emission order depends on this cache.
  /// The zero tag keeps every signed displacement distinct from DenseMap's
  /// empty and tombstone keys, including on hosts with a different int64_t.
  mutable llvm::DenseMap<std::pair<int64_t, unsigned>,
                         std::optional<VariableSym>>
      FrameDebugCache;
  /// Allocas whose current value is exactly `this` (ptrtoint). Survives
  /// per-block `AllocaLastValues` resets so `this+imm` in a later block
  /// still names the field.
  std::set<const llvm::AllocaInst *> ThisHomes;
  std::map<const llvm::Value *, TypeRef> ValueTypes;
  std::map<const llvm::AllocaInst *, TypeRef> AllocaTypes;
  std::map<const llvm::Value *, std::string> ValueTexts;
  std::map<const llvm::AllocaInst *, std::string> AllocaTexts;
  /// The settled source contract does not observe the return carrier. This
  /// remains true when the client preserves its non-void LLVM signature.
  bool ReturnsNoValue = false;
  bool InferredVoid = false;
  bool HasInterruptedEntry = false;
  int EHTryDepth = 0;
  bool InCxxCleanup = false;
  /// Blocks whose terminator is `llvm.seh.try.begin` or `llvm.seh.try.end`.
  std::set<const llvm::BasicBlock *> EHBoundaryBlocks;
  /// Handler/dispatch blocks omitted from the main EH block walk.
  std::set<const llvm::BasicBlock *> EHSkippedMainBlocks;
  /// Current block of that walk; recursive handler/structured prints differ.
  const llvm::BasicBlock *EHMainBlock = nullptr;
  /// Non-fallthrough normal invoke edges in a projected SEH try body.
  std::map<const llvm::BasicBlock *, const llvm::BasicBlock *>
      EHInvokeNormalGotos;
  /// Empty handler blocks whose edge effects still need statements.
  std::set<const llvm::BasicBlock *> EHPrintedPassthroughHandlers;
  /// Calls printed alone although their result has users. A copy that still
  /// reads one reads the undefined value the call left, zero.
  std::set<const llvm::Value *> UnassignedCallResults;
  /// A clause's first block that only jumps, or its pad when the handler is a
  /// block of the normal flow: the clause prints that jump, with a goto where
  /// the value says so. It otherwise leaves its statement for the block printed
  /// next, without the edge's copies.
  std::map<const llvm::BasicBlock *, bool> EHRangeHandlerJumps;
  /// The clause each block of one prints in, and its place in that Body.
  llvm::DenseMap<const llvm::BasicBlock *,
                 std::pair<const EHWrapClause *, size_t>>
      EHClausePlaces;
  /// PHIs in a continuation moved beyond the EH wrap need path-local copies.
  std::set<const llvm::BasicBlock *> EHMovedContinuationBlocks;
  /// Try-end labels whose normal incoming branch was actually printed as
  /// fallthrough. Other printed references are checked after rendering.
  std::set<const llvm::BasicBlock *> EHFallthroughLabelCandidates;
  std::set<const llvm::Value *> OmittedUnknowns;
  /// Availability of mixed known/unknown integer PHIs and their copies.
  std::map<const llvm::Value *, std::string> DeferredUnknownFlags;
  /// The constant bits missing state holds where its readers observe it
  /// (collectObservedKnownBits).
  std::map<const llvm::Value *, llvm::APInt> ObservedKnownBits;
  /// Joins checkJoinCallRead has checked.
  std::set<const llvm::PHINode *> CheckedJoinCallReads;
  /// Complete lane assemblies are pure transports. Spell their scalar
  /// elements at each consumer, preserving any deferred availability guards.
  llvm::DenseMap<const llvm::InsertElementInst *,
                 llvm::SmallVector<const llvm::Value *, 4>>
      VectorGathers;
  bool ReadingDeferredPayload = false;
  /// Built once, on the first observed deferred value, after normalization
  /// and flag materialization. Query contexts are original LLVM instruction
  /// points, including inside cached inline expressions.
  std::optional<c_availability::Graph> AvailabilityFlow;
  const llvm::SelectInst *EmittingSelect = nullptr;
  bool EmittingTrueArm = false;
  llvm::DenseMap<const llvm::Instruction *, c_availability::Point>
      AvailabilityPoints;
  std::set<const llvm::Value *> OmittedInlined;
  std::set<const llvm::StoreInst *> OmittedLeftoverNarrow;
  std::map<const llvm::StoreInst *, const llvm::CallBase *> LeftoverSiblingFill;
  /// True after a noreturn call (`throw`, `__fastfail`, libc abort/exit/…).
  /// The next `return` / `unreachable` / debugtrap is the compiler's
  /// fall-through, not source.
  bool AfterCxxThrow = false;
  /// Condition-chain blocks printed inside one if/else. The head stays.
  std::set<const llvm::BasicBlock *> ConditionChainBodies;
  /// One-line assigns already printed in both elses of an inverted skip.
  std::set<const llvm::BasicBlock *> DuplicatedAssignBlocks;
  /// Call results declared while printing this function. A name the body
  /// never uses is removed before the function text is committed.
  std::vector<std::string> CallDeclNames;
  /// Locals whose only use was folded into a later expression.
  std::vector<std::string> FoldedLocalNames;
  /// One-use assign diamond printed as `cond ? a : b` at that load.
  std::map<const llvm::LoadInst *, std::string> SelectUseText;
  /// A field a call prints in place of the local that holds it, and whether
  /// the field is declared a pointer.
  struct ForwardedField {
    std::string Text;
    bool Pointer = false;
  };
  /// Join slot whose only live value is one field. The call prints that
  /// field and the assignment is omitted.
  std::map<const llvm::AllocaInst *, ForwardedField> ForwardedFieldArgs;
  /// Cleanup-return targets printed after the wrap. The resume goto is omitted.
  std::set<const llvm::BasicBlock *> OmitCleanupRetTo;
  /// While a lexical `__finally` clause prints: its last block, whose
  /// cleanup return ends the clause, and the label at the clause's end that
  /// an earlier way out jumps to, named when one does.
  const llvm::BasicBlock *LexicalFinallyLast = nullptr;
  bool InLexicalFinally = false;
  std::string LexicalFinallyEnd;
  /// While a __try wraps every printed block, the flag a return out of it
  /// sets first, as its __finally reads it: C counts that return as an
  /// abnormal termination, as it does an exception.
  std::string WrappedFinallyNormalExit;
  /// While printing a phi-fed call at an incoming edge, that slot's argument
  /// prints the value stored on the edge.
  const llvm::AllocaInst *PhiTailSlot = nullptr;
  const llvm::Value *PhiTailIncoming = nullptr;
  /// Even without printed values, an unconditional cycle must retain a
  /// control-flow destination. Compute this once per function, including
  /// cycles with multiple external entries and unreachable components.
  std::set<const llvm::BasicBlock *> UnconditionalCycleBlocks;
  /// Named pointer-member views used by this rendering and the subset that
  /// the unit's final declarations actually define. A retry admits that
  /// subset alone and uses the LLVM memory operation for other views.
  mutable std::map<std::string, TypeRef> AccessedRecords;
  std::set<std::string> DefinedAccessedRecords;
  const std::set<std::string> *AllowedAccessedRecords = nullptr;
};

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_LLVMC_LLVMCWRITER_H
