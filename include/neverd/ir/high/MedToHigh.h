//===- MedToHigh.h - MedIR to HighIR conversion -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares MedToHighConverter which transforms a MedFunc into a HighFunc
/// by building expression trees, structuring control flow (if/while/switch),
/// inferring types, and performing cleanup passes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_MEDTOHIGH_H
#define NEVERD_IR_HIGH_MEDTOHIGH_H

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedDispatchSlots.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedOwnFramePlaces.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace neverd {

struct DarwinVariadicStackValue;

struct BinaryImage;
struct CompareTreeSwitch;
namespace detail {
class FunctionLookups;
class HighEntryStackOffsets;
class HighSemanticSimplifier;
} // namespace detail

Intrinsic intrinsicId(const MedOp &Op);
std::string intrinsicName(const MedOp &Op);
TypeRef inferReturnType(const MedFunc &Med);
TypeRef inferReturnType(const MedFunc &Med, uint64_t ReturnRegister);
std::set<uint64_t> detectPtrParamRegs(const MedFunc &Med);
/// Stack-passed parameter ids (`MedVar::Param`) used as memory addresses.
std::set<int> detectPtrParamIds(const MedFunc &Med);

/// Rewrite expressions by what they compute rather than by how they are
/// written, replacing each with the shortest equivalent the symbolic engine
/// can find.
///
/// This is what reaches a mixture of arithmetic and bitwise operators, where
/// every rewrite either algebra can state is blocked by an operator belonging
/// to the other — the shape obfuscation is built out of, and the one a
/// peephole pass cannot touch.  Only whole-word bitvector arithmetic is
/// carried across; a load, a call, a cast or a comparison becomes one opaque
/// input and comes back untouched.
///
/// The standard HighIR cleanup runs this after copy propagation, dead-code
/// elimination and renaming have assembled the final expression DAG.  A
/// rewrite must strictly improve the engine's rendered-tree cost, which avoids
/// replacing a compact shared form with text that repeats one of its
/// subexpressions.
void simplifyExprSemantics(std::vector<HighStmt> &Stmts);

/// Allow independent scalar-definition segments of a large function to run
/// concurrently. MaxThreads is bounded by the process-wide thread setting and
/// four workers; zero or one keeps the serial path. The caller must reserve
/// this allowance outside any enclosing parallel function batch.
void simplifyExprSemantics(std::vector<HighStmt> &Stmts, unsigned MaxThreads);

/// Fold shared branch continuations after dead assignments have been removed.
/// Preserve external entries and require exact fallthrough destinations.
void foldStructuredContinuations(HighFunc &Func, const MedFunc *Med = nullptr);

/// Replace `goto L` with a copy of L's tail when L is a few pure
/// assignments followed by a return, or ending in a call that never returns.
/// The original stays for other paths. Returns true when a goto was replaced.
/// With \p PrintedSize, a temporary read once later in the tail does not
/// count toward the limit, since it prints inside that read; that is meant
/// for the jumps left once structuring is done, where each copy removes one.
/// A tail neither starts at nor crosses a label in \p DispatcherEntries:
/// the dispatcher enters it without a jump. Copying its code to every
/// ordinary jump would leave the original unreferenced.
bool duplicateSmallReturnTails(std::vector<HighStmt> &Body,
                               bool PrintedSize = false,
                               const std::set<va_t> &DispatcherEntries = {});

/// Move the jump that ends a `__try` body after the try statement when every
/// `__except` body ends in a jump or return of its own, so the protected code
/// is unchanged.  Returns true when a jump moved.
bool hoistTryExitJumps(std::vector<HighStmt> &Body,
                       const std::set<va_t> &DispatcherEntries = {});

/// Late goto reduction: merge conditional jumps to one target, move a block
/// entered by a single forward jump into that `if`, and turn a jump over the
/// fall-through path into `if`/`else`.  Returns true when anything changed.
/// With \p SpliceRegions, a single-use label may also start a multi-block
/// region that is entered only from inside itself; that region moves too.
/// \p DispatcherEntries names the addresses that something other than a jump
/// in \p Body enters, such as the landing pads the unwinder runs.  Each keeps
/// its place and its label, as an `__except` handler does.
bool reduceSingleUseGotos(std::vector<HighStmt> &Body,
                          bool SpliceRegions = false,
                          const std::set<va_t> &DispatcherEntries = {});
/// Share one body among switch cases that go to the same place, and drop
/// cases that go where `default` goes.
bool groupSwitchCases(std::vector<HighStmt> &Body,
                      const std::set<va_t> &DispatcherEntries = {});
/// Splice the statements of each non-empty block into the list holding it;
/// a block entered by a jump or the dispatcher keeps an anchor ahead of them.
/// Returns true when a block went.
bool flattenBlocks(std::vector<HighStmt> &Body,
                   const std::set<va_t> &DispatcherEntries = {});
/// Replace each jump to a label nothing falls into with a copy of its tail
/// when that tail is a few pure assignments followed by a forward jump or by
/// the next label. Returns true when a jump was replaced.  A label in
/// \p DispatcherEntries starts no tail, and a jump at one of those addresses
/// leaves an anchor ahead of its copy.
bool duplicateSmallJumpTails(std::vector<HighStmt> &Body,
                             const std::set<va_t> &DispatcherEntries = {});
/// Remove a goto whose target is exactly the next statement in its list,
/// when no other statement starts at that address. Returns true when a goto
/// was removed.
bool dropJumpsToTheNextStatement(std::vector<HighStmt> &Body,
                                 const std::set<va_t> &DispatcherEntries = {});
/// A goto at loop or switch level whose target is what runs after the loop
/// or switch, exactly as falling out of it would, becomes `break`. Code that
/// runs only after a loop's one break or a switch's one falling case moves
/// there first. Returns true when anything changed.
/// `switch (..) { ..goto J.. } C...; J:` where more of the switch's jumps go
/// to J than reach C: C moves into the switch at one of its ways out, the
/// others jump to C, and J becomes what follows the switch, so
/// breakToTheLoopFollow turns the jumps to J into breaks.  C runs past the
/// end of its list where nothing else falls into what follows: a block's
/// body, or an if/else arm whose other arm never falls out.  Nothing outside
/// the switch and C may enter C.  Returns true when a switch changed.
bool busiestExitFollowsTheSwitch(std::vector<HighStmt> &Body,
                                 const std::set<va_t> &DispatcherEntries = {});
bool breakToTheLoopFollow(std::vector<HighStmt> &Body,
                          const std::set<va_t> &DispatcherEntries = {});
/// `X: S...` where jumps from inside S return to X becomes
/// `while (1) { S...; break; }` with those jumps as `continue`. A jump to X
/// from elsewhere still lands on the first statement of the loop body. Where
/// S is a try that starts at X and runs a termination handler when it is left,
/// the jumps from its protected code stay in it, and so does their loop.
bool loopifyBackwardGotos(std::vector<HighStmt> &Body);
/// A label on the first statement of a `while (1)` or do-while body that is
/// entered only from outside the loop moves onto the loop statement.
bool hoistLoopEntryLabels(std::vector<HighStmt> &Body);
/// `while (1) { S1; X: S2 }` whose top is reached neither by fall-through nor
/// by a jump, entered at X, becomes `while (1) { X: S2; S1 }`.
bool rotateLoopsToTheirEntry(std::vector<HighStmt> &Body,
                             const std::set<va_t> &DispatcherEntries = {});
/// An endless loop that begins with `if (c) goto X;` becomes
/// `while (!c) {..} goto X;`; one that ends with it, `do {..} while (!c);`.
bool hoistLoopExitTests(std::vector<HighStmt> &Body,
                        const std::set<va_t> &DispatcherEntries = {});
/// `while (1) { ..break..; X: .. } T...` where T never falls through and
/// jumps back to X: T moves to the break, its only way in.
bool moveLoopTailsToTheirBreak(std::vector<HighStmt> &Body,
                               const std::set<va_t> &DispatcherEntries = {});
/// `switch (..) { ..break.. default: .. } T...` where one break, or one
/// case running off its end, is the switch's only way out and T never falls
/// through: T moves there, so `case 18: break; } return f();` reads
/// `case 18: return f(); }`.  T is straight-line code that nothing jumps
/// into.
bool moveSwitchTailsToTheirExit(std::vector<HighStmt> &Body,
                                const std::set<va_t> &DispatcherEntries = {});
/// `if (c) { switch (x) {..} } D...` where every case label passes c and the
/// default runs D (a jump to it or a copy of it): a value that fails c
/// matches no case and reaches D through the default anyway, so the switch
/// alone does the same.  This drops the range check a jump table needs.
bool absorbSwitchRangeGuards(std::vector<HighStmt> &Body,
                             const std::set<va_t> &DispatcherEntries = {});
/// `t = e; S...; x = t;` where t has no other use and S neither touches x
/// nor t, nor leaves nor is entered: `x = e; S...;`.  Out of SSA a loop
/// update reads `t = i + 1; ...; i = t;`; it reads `i = i + 1;`.
bool foldCopiesIntoDefinitions(HighFunc &Func);
/// `t = *p; S;` where t has no other use and S, the next statement, reads
/// its operands before any effect of its own: S reads *p in t's place, as
/// `*q = *p;`.  The read keeps its place among the program's effects; a
/// loop condition, which runs again, never takes it.
bool inlineAdjacentLoads(HighFunc &Func);
/// A loop whose body never reaches its end and has no break or continue
/// runs its body once: the body replaces the loop.
bool unwrapLoopsThatNeverRepeat(std::vector<HighStmt> &Body,
                                const std::set<va_t> &DispatcherEntries = {});
/// invertSkipGotos (HighIR.h) in a function that something other than a jump
/// enters at \p DispatcherEntries.
void invertSkipGotos(HighFunc &Func, const std::set<va_t> &DispatcherEntries);
/// Run the join-default sink of structureIfElse again on the late tree.
bool sinkJoinDefaultsLate(HighFunc &Func,
                          const std::set<va_t> &DispatcherEntries = {});

/// Once the other rewrites have settled: `if (c) { T; goto L; } S...` ending
/// a list whose fall-through is L, such as a __try body or an __except
/// handler followed by L, becomes `if (c) { T } else { S... }`.
bool elseArmsForFallthroughJumps(HighFunc &Func,
                                 const std::set<va_t> &DispatcherEntries = {});

/// Once the other rewrites have settled: `X: S...; if (c) { T...; goto X; }`
/// becomes `while (1) { S...; if (c) { T...; continue; } break; }`, where X
/// starts exactly one statement and S and T hold no loose break or continue.
bool loopsForArmsJumpingBack(std::vector<HighStmt> &Body,
                             const std::set<va_t> &DispatcherEntries = {});

/// The same for jumps nested deeper: `X: S...; T` where T holds `goto X`
/// inside if/else arms, blocks or switch cases becomes `while (1) { S...; T;
/// break; }` with those jumps turned into `continue`.  X starts exactly one
/// statement and the region holds no loose break or continue.
bool loopsForNestedJumpsBack(std::vector<HighStmt> &Body,
                             const std::set<va_t> &DispatcherEntries = {});

/// Jumps inside a loop that leave it for the statement after it become
/// `break`, and jumps to a while loop's test, or to the top of an always-true
/// loop's body, become `continue`; each target starts exactly one statement.
bool loopJumpsAsBreakAndContinue(std::vector<HighStmt> &Body,
                                 const std::set<va_t> &DispatcherEntries = {});

/// In a run of plain assignments ending in a return, a temporary assigned in
/// the run can only be read in the run, even when copies of the run assign it
/// elsewhere: one read takes its value directly and an unread one goes.
/// A dispatcher may enter between a definition and the return that
/// reads it, bypassing that definition.
bool foldTempsInReturnTails(std::vector<HighStmt> &Body,
                            const std::set<va_t> &DispatcherEntries = {});

/// When NEVERD_HIGH_FLOW_ORACLE is set, print one FLOWPROTECT line for each
/// structured SEH try of \p Func whose guarded range holds code outside its
/// __try that may raise an exception: in C that code runs unprotected.  Run
/// right after structuring the regions: later tail copies take the address
/// of the jump they replace, which may lie in a range they do not belong to.
void reportUnprotectedGuardedCode(const HighFunc &Func, const char *Stage);

/// Once the other rewrites have settled: `if (c) goto L;` followed by an if
/// whose then arm opens with L becomes `if (c || b)`, and one whose else arm
/// opens with L becomes `if (!c && b)`.  L must start exactly one statement,
/// and nothing but the first test may jump to the second if.
bool mergeJumpsIntoNextIfArms(HighFunc &Func,
                              const std::set<va_t> &DispatcherEntries = {});
/// Declares a register or temporary local only as wide as its reads take,
/// when every read takes at most its low N bytes and every definition is an
/// extension from at most N bytes, a call or a constant.  The upper bytes no
/// read sees leave the program, and with them a narrowing at every read.
bool narrowLocals(HighFunc &Func);
/// Declares each register or temporary local signed or unsigned by what most
/// of its uses read, so that wrapping arithmetic, logical shifts and
/// unsigned comparisons print without casts.  Value bits do not change.
void chooseIntegerSignedness(HighFunc &Func);
/// A large value one statement reads several times is assigned to a fresh
/// local before it, when evaluating the value earlier cannot fault or have
/// an effect.  The C writer prints each read of a shared node in full.
bool nameRepeatedValues(HighFunc &Func);
/// Share a terminal if arm with the equivalent fallthrough suffix. Temporary
/// names may differ only when every occurrence stays inside those copies.
/// A function with exception flow (see \p Med) is left unchanged.
bool foldDuplicateTerminalContinuations(HighFunc &Func,
                                        const MedFunc *Med = nullptr);
/// Marks a System V x86-64 variadic function whose va_start builds a va_list
/// only to pass it on (HighFunc::VaStart): every access to the va_list, the
/// register save area and the overflow homes is va_start's own, the va_list's
/// address reaches nothing but call arguments, and no saved parameter is read
/// elsewhere.
void recognizeVaStartForwarder(HighFunc &Func, Arch Architecture);

/// The prologue store that copies an unnamed System V parameter into its
/// own va_list register slot. Saving it does not consume a variable argument.
const HighStmt *variadicIntegerRegisterSave(const HighFunc &Func,
                                            Arch Architecture, size_t Index);
/// `if (a) {..} else { ..; jump; X: S.. }` followed by `if (c) goto X;`
/// becomes `while (c) { S.. }` in place of the test.
bool loopifyTrailingArmBodies(std::vector<HighStmt> &Body,
                              const std::set<va_t> &DispatcherEntries = {});
/// `if (c) { A; X: B } else { C; goto X; }` (or the mirror image) becomes
/// `if (c) { A } else { C }` followed by B.
bool hoistSharedArmTails(std::vector<HighStmt> &Body,
                         const std::set<va_t> &DispatcherEntries = {});
/// The order structureControlFlow emits \p Med's blocks in: reverse
/// postorder from the entry, visiting each block's successors from the
/// highest address down.  Code laid out in source order keeps that order,
/// while a block that a later block reaches by a forward edge, such as cold
/// code moved away from its branch or a tail shared with later code, comes
/// after the blocks that reach it; blocks the entry never reaches follow in
/// address order.  \p Dispatched blocks transfer only explicitly (a compare
/// tree's switch).  Address order when a block's fall-through edge is unknown
/// or the function has exception regions, except that with
/// \p SEHReversePostorder a frame with only Windows SEH scopes keeps reverse
/// postorder when it leaves every guarded range's blocks next to each other,
/// since a __try wraps one run of statements.
std::vector<int> highBlockLayout(const MedFunc &Med,
                                 const std::set<int> &Dispatched,
                                 bool SEHReversePostorder = true);

/// Emit a label-per-block goto/return skeleton.  Used when structuring would
/// exceed SSA limits, or when conversion fails and identity alone would leave
/// an empty HighFunc that HighC can only trap.
void fillUnstructuredGotoSkeleton(HighFunc &Func, const MedFunc &Med);

/// Gives each variadic function whose register save area holds the vector
/// argument registers (System V) one trailing stack parameter per slot its
/// widest direct call stores from the call's stack pointer up, which MedToHigh
/// seeds where its va_arg walk reads its overflow.  For a convention whose
/// calls take their arguments from callee summaries, which recover no call
/// arguments for finalizeVariadicCallees to count.  A slot holding only a
/// scratch register's undefined incoming value under the convention of a
/// \p Format image is no argument (holdsUndefinedIncomingScratch).
void sizeVariadicOverflowFromStores(std::vector<MedFunc> &Funcs, Arch TheArch,
                                    BinaryFormat Format);

/// What its name says of a call target outside \p Funcs, or of one named as
/// a C library routine (markVaListCalls): how many integer parameters it
/// has, where its declaration fixes them, and which of them takes a va_list,
/// where it is the va_list form of a variadic routine
/// (libc::vaListParameter).
struct NamedCallee {
  std::optional<unsigned> IntegerParams;
  std::optional<unsigned> VaList;
};

/// System V x86-64: in each function whose prologue builds a va_list
/// (MedFunc::VaListDisplacement), mark each call that passes the list's
/// address in an integer argument register by whether it passes the va_list
/// (MedFunc::VaListCalls).  A call that alone takes the address does, unless
/// its routine's declaration has no va_list there (\p Named).  Where more
/// calls take it, each parameter taking it must take a va_list: where its
/// routine's name says so, or, for a function in \p Funcs, where it reads
/// and writes only within the list and passes it on only to parameters that
/// take one.
void markVaListCalls(std::vector<MedFunc> &Funcs, Arch TheArch,
                     BinaryFormat Format,
                     llvm::function_ref<NamedCallee(va_t)> Named);

/// A variadic function whose register save area holds the vector argument
/// registers (System V): a call passes it every argument register, then
/// OverflowCount stack slots.  Its named parameters take the first
/// NamedIntegerRegisters integer registers (MedFunc::VaStartNamedGPRs),
/// -1 where its va_start says nothing of them.
struct VariadicVectorCallee {
  int OverflowCount = 0;
  int NamedIntegerRegisters = -1;
};

/// Aim the jump statement \p Goto at the target of \p Med's direct branch
/// \p Branch, or at no label where that address is one a path left the image
/// for (MedFunc::TruncatedPathAddresses): it has no block, and the jump ends
/// in a trap as an indirect branch without a proved target does.
void aimDirectBranch(HighStmt &Goto, const MedFunc &Med, const MedOp &Branch);

class MedToHighConverter {
public:
  /// Reject native call contracts that HighC cannot express, before a batch
  /// worker's best-effort structural recovery can replace a failed body.
  static void validateCallContracts(const MedFunc &Med);

  /// Convert \p Med.  A frame with only Windows SEH scopes is laid out in
  /// reverse postorder; when that leaves a guarded range unstructured, it is
  /// converted again in address order, which is kept only if it leaves fewer
  /// ranges unstructured.
  HighFunc convert(const MedFunc &Med, Arch TheArch = Arch::Unknown);

  void setBinaryImage(const BinaryImage *Img) { Image = Img; }
  /// The 4-byte i386 values a conversion of \p Med reads as numbers, by
  /// varKey: the PC an authenticated get-PC sequence leaves, a constant added
  /// to it, and copies, joins and reloads of its proven spills
  /// (collectI386PcRootedValues).  The return contract, which settles on
  /// MedIR, reads the GOT address from the same proof.
  static std::map<VarKey, uint32_t>
  i386PcRootedNumbers(const MedFunc &Med, Arch TheArch, const BinaryImage *Img);

  /// Reserve workers for semantic rewriting inside this conversion. Keep the
  /// default serial setting when conversions themselves already run in
  /// parallel.
  void setSemanticThreadLimit(unsigned MaxThreads) {
    SemanticThreadLimit = MaxThreads;
  }
  /// Optional algebraic/MBA rewriting. Ordinary source retains basic cleanup.
  void setSymbolicSimplification(bool Enabled) {
    SymbolicSimplification = Enabled;
  }
  /// How many low bytes of the integer result register the declaration of the
  /// function converted next makes its result, or 0 where the body decides.
  void setDeclaredResultBytes(uint16_t Bytes) { DeclaredResultBytes = Bytes; }

  /// The caller proves the original full-width register occurrence and the
  /// debug location's scope. Attach its declaration only to a surviving use
  /// of that same MedIR operand, not to the variable's other occurrences.
  void setSourcePointerResolver(
      std::function<TypeRef(const MedOp &, const MedVar &)> Resolver) {
    SourcePointerResolver = std::move(Resolver);
  }

  /// Observe expression creation without adding metadata to either IR. The
  /// observer must keep weak references: later transformations can replace an
  /// expression, and an expired reference must not map a recycled address.
  void setExpressionObserver(
      std::function<void(const MedOp &, const ExprPtr &)> Observer) {
    ExpressionObserver = std::move(Observer);
  }
  void setExpressionCloneObserver(
      std::function<void(const ExprPtr &, const ExprPtr &)> Observer) {
    ExpressionCloneObserver = std::move(Observer);
  }
  /// When a final branch becomes a loop test or a saved decision, report
  /// the original statement and the statement now evaluating its predicate.
  void setStatementObserver(
      std::function<void(const MedOp &, const HighStmt &)> Observer,
      std::function<void(const HighStmt &, const HighStmt &)> MovingBranch =
          {}) {
    StatementObserver = std::move(Observer);
    MovingBranchObserver = std::move(MovingBranch);
  }
  /// Forget what the observers recorded for the function being converted.
  /// With it, convert() lets the observers watch the conversion it most
  /// likely keeps instead of converting once more only for them.
  void setObservationReset(std::function<void()> Reset) {
    ObservationReset = std::move(Reset);
  }

  void setFuncNames(const std::map<va_t, std::string> *Names) {
    FuncNames = Names;
  }
  /// The name of the function at every address an export or a symbol of the
  /// image names, as functionNamesAt() gives it: resolveCalleeNames() reads
  /// it rather than scanning the image's symbols for its targets.
  void setImageFunctionNames(const std::map<va_t, std::string> *Names) {
    ImageFunctionNames = Names;
  }
  /// Resolve call targets once before parallel conversion. Workers read the
  /// resulting snapshot while lowering functions from the same image.
  void resolveCalleeNames(const std::set<va_t> &Targets,
                          std::map<va_t, std::string> &Names) const;
  void setResolvedCalleeNames(const std::map<va_t, std::string> *Names) {
    ResolvedCalleeNames = Names;
  }
  /// The variadic functions whose register save area holds the vector
  /// argument registers too (MedFunc::VariadicFirstVectorRegister), each
  /// with its overflow parameter count: a call passes each of them every
  /// argument register, then that many stack slots.
  void setVariadicVectorCallees(
      const std::map<va_t, VariadicVectorCallee> *Entries) {
    VariadicVectorCallees = Entries;
  }
  /// The imports, by the stub or slot a call names each by, whose prototype
  /// a user declaration or header record layout specifies
  /// (PipelineResult::CallPrototypeArguments): a call to one
  /// passes what call-ABI recovery gave it, however many arguments a
  /// platform prototype or the arity tables give a routine of the name.
  void setPrototypeArgumentCallees(const std::set<va_t> *Callees) {
    PrototypeArgumentCallees = Callees;
  }

  struct CallIndTarget {
    std::string Name = "indirect";
    va_t Addr = 0;
    bool IsIndirect = true;
    int IndirectParam = -1;
    /// The constant INDIR_CALL input is the slot holding the target, so the
    /// call goes through a load of it.
    bool ThroughSlot = false;
  };

private:
  HighFunc convertOnce(const MedFunc &Med, Arch TheArch);
  /// How a conversion lays out a frame of Windows SEH scopes.
  enum class SEHLayout : uint8_t {
    /// Reverse postorder, which reads best.
    ReversePostorder,
    /// Address order, which keeps a guarded range together.
    AddressOrder,
    /// Address order, with each `__try` installed over the plain blocks
    /// before branches fold into arms that share only part of a range.
    RegionsFirst,
  };
  SEHLayout Layout = SEHLayout::ReversePostorder;
  /// How many tries of the last conversion a jump enters past their start, and
  /// so through a variable that says where it goes on.
  unsigned LateTryEntries = 0;
  void buildExpressions(const MedFunc &Med);
  void structureControlFlow(HighFunc &Func, const MedFunc &Med);
  void structureExceptionRegions(HighFunc &Func, const MedFunc &Med);
  /// Whether \p Size bytes at \p Address are always there for the access:
  /// they lie in the running function's own frame, or in one segment of the
  /// image that allows it.
  bool staysMapped(const HighExpr &Address, uint64_t Size, bool Write);
  /// Whether \p Op of the function being converted may raise an exception.
  bool mayRaise(const MedOp &Op);
  /// Whether \p Med runs code in \p Range that may raise an exception.
  bool guardsAnything(const MedFunc &Med, const ExceptionAddressRange &Range);
  /// A 32-bit variable that neither \p Func nor \p Med uses.
  MedVar takeUnusedFlag(const HighFunc &Func, const MedFunc &Med) const;
  /// Put the copies a handler block's PHIs take on the dispatcher's entry in
  /// the `__except` arm that reaches it (see PhiNode::ExceptionalEntry).
  void attachSEHHandlerEntryCopies(HighFunc &Func, const MedFunc &Med);
  void collectItaniumCallFrameOffsets(HighFunc &Func, const MedFunc &Med);
  void inferTypes(HighFunc &Func);
  void simplifyControlFlow(HighFunc &Func, const MedFunc &Med);
  void inlineGotoReturns(HighFunc &Func, const MedFunc &Med);
  void eliminateDeadStmts(HighFunc &Func,
                          detail::HighSemanticSimplifier &Semantics);
  void stripPrologueEpilogue(HighFunc &Func);
  void ensureTrailingReturn(HighFunc &Func, const MedFunc &Med);

  ExprPtr medOpToExpr(const MedOp &Op);
  ExprPtr medOpToExprImpl(const MedOp &Op);
  ExprPtr sourcePointerOperand(const MedOp &Op, ExprPtr Value) const;
  /// \p Op as stack the function allocates at run time (MedDynamicStack.h):
  /// `sp - size` that becomes the stack pointer is storage the C allocates,
  /// and a later `old_sp - size` the variable holding it; null otherwise.
  ExprPtr dynamicStackExpr(const MedOp &Op);
  void indexDynamicStack();
  const MedFunc *DynamicStackFor = nullptr;
  /// Each allocation's size, and the place of every operation that may
  /// allocate or compute an allocation's base again, in block order.
  std::map<const MedOp *, MedVar> DynamicStackAllocations;
  std::map<const MedOp *, size_t> DynamicStackPlaces;
  /// The first allocation of each size root: its place and its result.
  std::map<std::pair<int, int>, std::pair<size_t, MedVar>> DynamicStackBases;
  std::map<std::tuple<int, int, int>, const PhiNode *> DynamicStackPhis;
  /// The allocation result each later base computation reads.
  std::map<const MedOp *, MedVar> DynamicStackBaseUses;
  ExprPtr medvarToExpr(const MedVar &V);
  /// i386 ELF PIC (I386PicAddresses.cpp): the values the CFG proved to be the
  /// GOT base of an unlinked object, at address zero, and the sums of the
  /// base and terms that are no constants.
  void collectI386GotBase(const MedFunc &Med);
  /// The input of \p Op that is the GOT-relative displacement it adds to
  /// the base, if any.
  std::optional<unsigned> i386GotDisplacement(const MedOp &Op) const;
  /// \p Op, which adds its input \p Displacement to the GOT base: the
  /// address of the data that displacement names.
  ExprPtr i386GotRelativeAddress(const MedOp &Op, unsigned Displacement);
  VarKeySet I386GotBase;
  VarKeySet I386GotRooted;
  /// The values the register of a record's second field holds that nothing
  /// computed for it, where no caller reads the field on the paths they reach
  /// (unreadUnsetValuesOf): they read as zero.
  VarKeySet UnsetHighValues;
  /// i386 PIC (I386PicAddresses.cpp): the values the CFG proved to be the
  /// return address a get-PC call pushed, outside unlinked ELF objects, and
  /// the exact sums of them and constants, such as the GOT address.
  void collectI386PcRootedValues(const MedFunc &Med);
  /// The PC-rooted value \p Op computes, or null.
  ExprPtr i386PcRootedValue(const MedOp &Op) const;
  /// \p Value, a PC-rooted value of \p Size bytes, as an expression.
  ExprPtr i386PcRootedConstant(uint32_t Value, uint16_t Size) const;
  std::unordered_map<VarKey, std::pair<uint32_t, uint16_t>, VarKeyHash>
      I386PcRootedValues;
  /// Stores, by address and origin sequence, that only reads of a PC-rooted
  /// value observe, which read the value above instead: a get-PC call's push,
  /// which only its pop reads, and a spill only reloads read.
  std::set<std::pair<va_t, int>> I386PcRootedStores;
  /// Recover a target-width memory address from the wider LowIR VA carrier
  /// only when an explicit zero extension proves that no high bits are lost.
  ExprPtr darwinVariadicStackAddress(DarwinVariadicStackValue Source);
  ExprPtr memoryAddressExpr(const MedVar &V, bool InlineDefinition = true);
  void indexMedDefinitions();
  const MedOp *uniqueMedDefinition(const MedVar &V);
  const PhiNode *uniqueMedPhi(const MedVar &V);
  /// The bytes a SUBBYTES takes of one member of a call's record of return
  /// registers.  The record's bytes are its members packed in order, while C
  /// pads `{uint32_t, double}` to align the second: the member is the one
  /// packed there.  A floating member's bits come from its value, not from an
  /// integer slice, which C has none of.  Nothing for another operation, for
  /// bytes of two members, and for an integer member of a record C lays out
  /// as it is packed, which a slice of the whole reads.
  ExprPtr packedRecordMember(const MedOp &Op);
  ExprPtr sourceBitSlice(const ExprPtr &Value, uint64_t ByteOffset,
                         uint16_t Bytes, unsigned Depth = 0);
  ExprPtr sourceRecordFromWords(const SourceParameterTypeHint &Parameter,
                                llvm::ArrayRef<MedVar> Words);
  void collectSourcePhiSlices(const MedFunc &Med);
  VarKeyMap<std::map<std::pair<uint64_t, uint16_t>, MedVar>> SourcePhiSlices;
  ExprPtr sourceFloatValue(const MedVar &Value, uint16_t Bytes);
  ExprPtr sourceScalarValue(const MedVar &Value, const TypeRef &Type);
  ExprPtr inlineableDefinition(VarKey Key) const;
  /// Address checks borrow unchanged nodes and leave no source occurrences.
  enum class InlineUse { Output, FrameAddress };
  ExprPtr forceInlineExpr(const ExprPtr &E, InlineUse Use = InlineUse::Output);
  /// Like \ref forceInlineExpr, but a unique Load / add / copy may inline
  /// even when the dest is a memory-read output.  Used for `INDIR_CALL`
  /// callees so HighC prints `(*(*p))(...)` instead of an undeclared temp.
  /// A read inlines only when nothing between it and the call at
  /// \ref CallTargetUse may write memory: the call would otherwise read the
  /// slot again after a store to it.
  ExprPtr forceInlineCallTarget(const ExprPtr &E);
  struct CallTargetUseSite {
    const MedBlock *Block = nullptr;
    size_t CallIdx = 0;
  };
  CallTargetUseSite CallTargetUse;
  /// Incoming restricts the first step to one proved PHI edge. The caller
  /// must establish the same import on every incoming edge before naming it.
  bool memoryReadReachesCallTarget(const MedVar &Value,
                                   bool ImportedSlot = false,
                                   const MedBlock *Incoming = nullptr);

  int regToArgIdx(uint64_t RegOff) const;
  /// Map a MedIR parameter or its entry register to the ABI slot index in
  /// `CurMed->Params`.  MedIR often stores the SSA id in `MedVar::Id`, which
  /// is not the rcx/rdx/r8/r9 (or stack) slot HighC uses.
  int abiParamIndex(const MedVar &V) const;

  /// Prefer a non-synthetic FuncNames entry, then an import or image symbol.
  std::string calleeDisplayName(va_t Target) const;

  /// How many integer parameters the C library import that call \p CallIdx
  /// of \p Ops reaches always reads: a variadic one's fixed parameters,
  /// else all of them; 0 when unknown or when one is floating-point.  The
  /// call names the import by its stub or slot, or through a register
  /// loaded from \p ResolvedSlot.
  unsigned importFixedArgCount(size_t CallIdx, const std::vector<MedOp> &Ops,
                               va_t ResolvedSlot) const;

  /// Leading parameters a jump to an unprototyped import can pass through
  /// unchanged. A returning call also needs a matching explicit setup at a
  /// different call to that import.
  int forwardedParameterCount(size_t CallIdx, const std::vector<MedOp> &Ops,
                              llvm::ArrayRef<uint64_t> ParamRegs) const;

  bool hasDenseIntegerCallStack(const MedCallInfo &Info, size_t Operands) const;

  /// \p ResolvedSlot is the import slot an indirect call was resolved to
  /// through the register it calls, else 0.
  std::vector<ExprPtr> collectCallArgs(const MedBlock &CurBlock, size_t CallIdx,
                                       va_t ResolvedSlot = 0);

  /// Exact arguments of a retained PE32 leaf/throw ABI, from the current SSA
  /// register values. Nullopt leaves unbound callees to ordinary recovery.
  std::optional<std::vector<ExprPtr>>
  collectRegistrationCallArgs(const MedBlock &Block, size_t CallIdx);

  /// Resolve the SSA variable of register \p RegOff reaching the ENTRY of
  /// \p B (its live-in value: a PHI in B, else the single reaching definition
  /// walked back through predecessors).  Used to recover a register call
  /// argument that is live-in to the call block rather than written before the
  /// call.  Returns false when unresolved.  Requires CurMed.
  /// The parameter a register still holds at the function's only call when
  /// the function never writes that register.
  std::optional<MedVar> untouchedParamRegister(uint64_t RegOff) const;
  bool reachingRegAtBlockEntry(const MedBlock &B, uint64_t RegOff,
                               MedVar &Out) const;
  /// True when an immediate predecessor wrote \p LiveIn into \p RegOff
  /// as call setup. Earlier leftover values (Find's nKey still in r9)
  /// are not arguments of a later call. Also covers `lea r8` in the
  /// shared fork of `mov edx; jmp call` join arms.
  bool isCallArgSetupDef(const MedBlock &CallBlk, const MedVar &LiveIn,
                         uint64_t RegOff);

  void lowerStore(HighFunc &Func, const MedOp &CurOp);
  void lowerCall(HighFunc &Func, const MedBlock &CurBlock, const MedOp &CurOp);
  void lowerIntrinsic(HighFunc &Func, const MedBlock &CurBlock,
                      const MedOp &CurOp, size_t OpIdx, uint32_t DispatchBytes);
  void lowerCallInd(HighFunc &Func, const MedBlock &CurBlock,
                    const MedOp &CurOp);
  void lowerCBranch(HighFunc &Func, const MedOp &CurOp);
  void lowerBranch(HighFunc &Func, const MedOp &CurOp);
  void lowerBranchInd(HighFunc &Func, const MedBlock &CurBlock,
                      const MedOp &CurOp, const MedFunc &Med);
  bool lowerSwitchFromJumpTable(HighFunc &Func, const MedBlock &CurBlock,
                                const MedOp &CurOp, const MedFunc &Med,
                                const JumpTable &JT);
  /// The definitions and image the shared dispatch selector recovery
  /// (MedDispatchSlots.h) reads of \p Med.
  MedDispatchContext dispatchContext(const MedFunc &Med);
  /// Give every shared dispatch whose predecessors each select their own
  /// entry one selector variable, which each predecessor sets on its edge:
  /// an exact edge-merged plan, or the -O0 spill of each site's target.
  void planDispatchSelectors(const MedFunc &Med);
  /// Per shared dispatch (jump address, block): its selector variable.
  std::map<std::pair<va_t, int>, MedVar> DispatchSelectorVars;
  /// Per CFG edge into a shared dispatch: the selector assignment.
  std::map<std::pair<int, int>, std::vector<HighStmt>> DispatchSelectorCopies;
  /// Definition index for dispatchContext, built per function.
  std::map<std::tuple<int, int, int>, const MedOp *> DispatchDefs;
  const MedFunc *DispatchDefsFor = nullptr;
  bool lowerX86RegistrationCatchReturn(HighFunc &Func, const MedBlock &CurBlock,
                                       const MedOp &CurOp, const MedFunc &Med);
  void lowerReturn(HighFunc &Func, const MedBlock &CurBlock, const MedOp &CurOp,
                   const MedFunc &Med);
  void lowerGenericAssign(HighFunc &Func, const MedOp &CurOp,
                          const VarKeySet &PhiArgVars);
  using PhiCopyMap =
      std::map<std::pair<int, int>, std::vector<std::pair<MedVar, MedVar>>>;
  void insertPhiCopies(HighFunc &Func, const MedBlock &CurBlock, int BlkIdx,
                       size_t BlkBodyStart, const PhiCopyMap &PhiCopies);
  /// The copies of the joins of the Itanium landing pad \p Call may unwind
  /// into, over that exceptional edge, before the call.
  void insertItaniumPadCopies(HighFunc &Func, const MedBlock &CurBlock,
                              const MedOp &Call, const PhiCopyMap &PhiCopies);
  /// The PHI writes of the CFG edge From -> To, placed at address \p At.
  std::vector<HighStmt> phiCopiesForEdge(int From, int To, va_t At,
                                         const PhiCopyMap &PhiCopies);
  /// Replace a compare tree's branches with one switch at its root: the
  /// interior blocks' operations, then `case V: <PHI writes> goto T;`.
  void lowerCompareTreeSwitch(HighFunc &Func, const MedFunc &Med,
                              const CompareTreeSwitch &Tree,
                              const PhiCopyMap &PhiCopies,
                              const VarKeySet &PhiArgVars);
  /// Move each compare-tree case's own blocks into its case body, once loops
  /// are recovered: the statements whose addresses lie in the blocks the
  /// case target dominates, with jumps for fall-through the move breaks.
  void pullCompareTreeCases(HighFunc &Func, const MedFunc &Med);
  /// Per compare-tree switch address: each case target's entry and the
  /// blocks that target dominates (set by structureControlFlow).
  std::map<va_t, std::vector<std::pair<va_t, std::vector<int>>>> CaseRegions;

  CallIndTarget resolveCallIndTarget(const MedBlock &CurBlock,
                                     const MedOp &CurOp,
                                     const ExprPtr &TargetExpr);

  VarKeyMap<int> UseCount;
  TypeRef sourceCallResultType(const MedOp &Op) const;
  VarKeyMap<ExprPtr> DefExpr;
  VarKeyMap<TypeRef> SourceRecordValues;
  VarKeyMap<TypeRef> SourceFloatCallValues;
  std::vector<SourceABIParameter> SourceParameters;
  VarKeySet CallOutputs;
  VarKeySet PhiOutputVars;
  /// First clobber for each full nonconstant SSA identity. Rebuilt for each
  /// conversion; its pointers borrow the current immutable MedFunc only.
  std::map<std::tuple<MedVar::VarKind, int, int>, const MedCallClobber *>
      CallClobberIndex;
  const MedCallClobber *findCallClobber(const MedVar &V) const;
  /// Per-function indexes for the Win64 callee-save parameter mapping in
  /// medvarToExpr: register COPYs whose source is an entry parameter (in
  /// block/op order, with that parameter's index), and every defined SSA value.
  /// Built lazily for \c ParamCopyIndexFunc.
  const MedFunc *ParamCopyIndexFunc = nullptr;
  std::vector<std::pair<const MedOp *, int>> ParamSourceCopies;
  VarKeySet DefinedVersions;
  /// A native read is evaluated at its statement, then used as an SSA value.
  /// Re-expanding it at a use could cross an aliasing write or repeat the read.
  VarKeySet MemoryReadOutputs;
  /// The function currently being converted; set at the top of convert() so
  /// collectCallArgs can resolve a register argument that is live-in to the
  /// call block (loop-carried via a header PHI) rather than written before the
  /// call.
  /// Late goto reduction on the finished statement tree (tail duplication,
  /// splices, if/else joins, loop recovery), bounded by statement count.
  void reduceLateGotos(HighFunc &Func, llvm::function_ref<void()> RunDCE);
  /// The start of each CurMed block that the exception dispatcher enters:
  /// a landing pad, a handler or a cleanup.  No jump in the body names one.
  std::set<va_t> dispatcherEntries() const;
  /// The addresses that a jump of \p Func or the exception dispatcher enters.
  std::set<va_t> enteredAddresses(const HighFunc &Func) const;
  /// Give each such block whose start address no statement carries an empty
  /// anchor ahead of its first top-level statement, so its label stays.
  void anchorDispatcherEntries(HighFunc &Func) const;
  const MedFunc *CurMed = nullptr;
  /// CurMed's Itanium call-site rows that name a landing pad, as (begin,
  /// end, pad) sorted by begin (cached per function).
  std::vector<std::tuple<va_t, va_t, va_t>> ItaniumPadRows;
  const MedFunc *ItaniumPadRowsFor = nullptr;
  std::set<const MedOp *> ReturnProtectionOps;
  std::map<const MedOp *, MedVar> ReturnProtectionAddressReads;
  llvm::DenseMap<const MedOp *, const MedOp *> AArch64AuthenticatedCalls;
  llvm::SmallPtrSet<const MedOp *, 8> AArch64CallAuthentications;
  /// The words of its frame CurMed uses itself, which are no outgoing
  /// arguments (cached per function).
  std::optional<OwnFramePlaces> OwnPlaces;
  const MedFunc *OwnPlacesFor = nullptr;
  /// What earlier calls left in CurMed's registers, which no call passes on
  /// (cached per function).
  std::optional<ValuesLeftByCalls> LeftByCalls;
  const MedFunc *LeftByCallsFor = nullptr;
  /// Definition index and complete frame-coordinate proofs for one immutable
  /// conversion. A second conversion of the same MedFunc starts fresh.
  std::shared_ptr<detail::HighEntryStackOffsets> EntryStackOffsets;
  const MedFunc *EntryOffsetDefsFor = nullptr;
  /// CurMed's lookups for the walks that follow a register back from a
  /// block, kept for one immutable conversion (detail::FunctionLookups).
  mutable std::shared_ptr<detail::FunctionLookups> RegisterWalks;
  detail::FunctionLookups *registerWalks() const;
  const BinaryImage *Image = nullptr;
  std::function<TypeRef(const MedOp &, const MedVar &)> SourcePointerResolver;
  std::function<void(const MedOp &, const ExprPtr &)> ExpressionObserver;
  std::function<void(const ExprPtr &, const ExprPtr &)> ExpressionCloneObserver;
  std::function<void(const MedOp &, const HighStmt &)> StatementObserver;
  std::function<void(const HighStmt &, const HighStmt &)> MovingBranchObserver;
  std::function<void()> ObservationReset;
  Arch TargetArch = Arch::Unknown;
  const std::map<va_t, std::string> *FuncNames = nullptr;
  const std::map<va_t, std::string> *ResolvedCalleeNames = nullptr;
  const std::map<va_t, std::string> *ImageFunctionNames = nullptr;
  const std::map<va_t, VariadicVectorCallee> *VariadicVectorCallees = nullptr;
  const std::set<va_t> *PrototypeArgumentCallees = nullptr;
  int NextHighTempId = 0;
  std::optional<MedVar> SwiftErrorEntryInput;
  int ExprRecurseDepth = 0;
  static constexpr int kMaxExprDepth = limits::kMaxExprDepth;
  unsigned SemanticThreadLimit =
      ::neverd::limits::ir::kMedToHighSemanticThreadLimit;
  bool SymbolicSimplification = false;
  uint16_t DeclaredResultBytes = 0;
};

} // namespace neverd

#endif // NEVERD_IR_HIGH_MEDTOHIGH_H
