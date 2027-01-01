//===- PipelineReturnModelingDetail.h - Return ABI helpers ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private declarations shared by the wide-integer and aggregate return
/// recovery implementations and the patch/lift pipeline driver.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINERETURNMODELINGDETAIL_H
#define NEVERD_LIB_PIPELINE_PIPELINERETURNMODELINGDETAIL_H

#include "PipelineSourceStackAccesses.h"

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;
struct LowFunc;
struct MedFunc;
struct MedReturnReg;
struct MedOp;
struct MedVar;
struct OmittedCalleeBodies;
struct PipelineResult;
class DebugContext;

/// The function of this module that a forwarding call \p Call enters: its
/// direct target, or this image's own routine that an import's stub or slot
/// reaches (importOwnRoutine), which sets \p ThroughImport.  Null for another
/// module's routine and for the stub that reaches one.
MedFunc *forwardingCallee(const BinaryImage &Img, const PipelineResult &Result,
                          const std::map<va_t, MedFunc *> &ByEntry,
                          const MedOp &Call, bool *ThroughImport = nullptr);

/// Whether an adjacent call and return forward the callee's physical results
/// before aggregate remodeling. A native tail transfer still forwards them
/// when call-effect recovery removes the default scalar result.
bool forwardsRegisterResults(const MedOp &Call, const MedOp &Return);

/// The call whose physical results the RETURN at op \p ReturnOp of block
/// \p ReturnBlock of \p MF forwards (forwardsRegisterResults): the operation
/// just before it, or a call an only-predecessor chain reaches with no other
/// call between them and no write of a register of \p Fields but the one
/// the RETURN reads, which it then reads from the call itself, as the stack
/// protector's check between the call and the return of `return g(x);`.  A
/// call that may change one of \p Fields at most, a scalar's result register,
/// forwards no record.  Its block and operation indices, or none.
std::optional<std::pair<size_t, size_t>>
forwardingCallBefore(const MedFunc &MF, size_t ReturnBlock, size_t ReturnOp,
                     const std::vector<MedReturnReg> &Fields,
                     const TargetRegInfo &TRI);

/// Widen every callee that returns a 64-bit integer in a register pair to an
/// i64 return, and remodel the call sites (including loop-carried i64
/// accumulators) so both halves flow through.  32-bit targets only.
void modelWideIntReturns(const BinaryImage &Img, PipelineResult &Result,
                         MedStackProjection StackProjection);

/// Under Go's internal ABI (x86-64), return from every direct call of a Go
/// function the results past RAX any of its callers reads, and from an
/// indirect call those its own caller reads, and give the function that
/// record (MedFunc::MultiReturn).  A function whose return hands back what a
/// call it makes returns reads those results of that call.
void materializeGoCallResults(const BinaryImage &Img, PipelineResult &Result,
                              const DebugContext *Dbg);

/// Return, from every Go stack-ABI function, the results it stores in its
/// caller's frame, in the result registers of Go's internal ABI
/// (MedFunc::GoStackResults), and store them in the caller's frame again
/// after each direct call of it: the stack ABI returns nothing in a register,
/// and a C function writes no word of its caller's frame.  A callee the run
/// leaves out is read for its results as the run's call recovery reads it,
/// with the same \p SourceDeclarations and \p SourceParameterReads
/// (recoverModuleCallAbi).
void materializeGoStackResults(const BinaryImage &Img, PipelineResult &Result,
                               bool SourceDeclarations,
                               bool SourceParameterReads);

/// Learn each callee's multi-register return shape from its direct callers'
/// field-extract remodeling and re-type the callee to match.  64-bit targets.
void recoverStructReturnFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result);

/// Whether recoverMixedRecordsFromCallers settles the records of \p Img's
/// functions, so that conversion leaves them to it
/// (LowToMedConverter::setSettlesCalleeRecords).
bool settlesMixedRecords(const BinaryImage &Img);

/// Give a function of this module whose callers read both an integer and a
/// floating result of it the record of the two (MedFunc::MultiReturn), where
/// no one call shows both: a caller that hands a register back as the call
/// left it passes on what its own callers read.  Only where a record's
/// eightbytes come back in both register banks, System V x86-64.
void recoverMixedRecordsFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result);

/// Type a callee that returns a whole vector in its FP return register, as
/// its direct callers read it, Float(16) (MedFunc::ReturnsVectorRegister).
/// Targets whose FP return register is a vector register.
void recoverVectorReturnFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result);

/// A callee the type pass typed a scalar float returns its whole vector
/// register where a direct caller reads the register's other bytes. Only the
/// source routes declare a scalar return narrower than the register; the
/// lift route carries the register whole.
void recoverPackedScalarReturnFromCallers(const BinaryImage &Img,
                                          PipelineResult &Result);

/// Propagate a proven multi-register return shape forward through tail-call
/// forwarders (`struct S f(a){return g(a);}`) to callees reached only that way.
void propagateStructReturnForwarderShapes(const BinaryImage &Img,
                                          PipelineResult &Result);

/// A nearby caller of an independently framed implementation of this
/// kernel function's type observes both integer return words.
bool observedTypedKernelPair(const BinaryImage &Image,
                             const PipelineResult &Result, const LowFunc &Leaf,
                             llvm::ArrayRef<MedReturnReg> Pair);

/// What may reveal a callee's multi-register return shape.
enum class StructReturnEvidence : uint8_t {
  /// Only a direct caller's reads of the fields after the call.  A body that
  /// merely writes a second return register, a clobbered scratch, reveals
  /// nothing: C prints the callee's signature, which an extra field changes.
  Callers,
  /// Callers, or else the callee's own writes before each RETURN.  A rewrite
  /// may return an extra register that its callers ignore.
  CallersAndBody,
};

/// Whether every normal return supplies the caller-observed fields. Used for
/// selected definitions and bounded omitted-callee bodies alike. Without
/// \p PreservedArguments (no caller observed the first word), an argument
/// register the callee never writes supplies no field.
/// The routines whose direct calls the fields of \p Shape at \p Function's
/// returns come from, through copies: the record a call returned, which the
/// function passes on, and which that routine's proof must give first.
/// \p ScanOps bounds each walk.
std::set<va_t> forwardedRecordCallees(const MedFunc &Function,
                                      llvm::ArrayRef<MedReturnReg> Shape,
                                      unsigned ScanOps);

/// \p RecordCallees, when given, names routines proven to return \p Shape:
/// a direct call of one writes each field register it leaves, as a call
/// remodeled to return the record does (materializeKnownStructReturnCallSites),
/// where the call's clobber is otherwise no field.
bool returnsStructFields(const MedFunc &Function,
                         llvm::ArrayRef<MedReturnReg> Shape, Arch Architecture,
                         BinaryFormat Format, bool PreservedArguments = true,
                         const std::set<va_t> *RecordCallees = nullptr);

/// Only the particular incoming PHI operand at \p ZeroInput is proven zero.
/// Other edges carrying the same register still need their own writes.
bool returnsStructFields(const MedFunc &Function,
                         llvm::ArrayRef<MedReturnReg> Shape, Arch Architecture,
                         BinaryFormat Format, bool PreservedArguments,
                         const std::set<va_t> *RecordCallees,
                         const MedVar *ZeroInput);

/// AArch64 Rust: prove a tagged pair computed across a shared return.
bool recoverJoinedTaggedPair(MedFunc &F, const TargetRegInfo &TRI,
                             BinaryFormat Format);

/// Recover a multi-register (or single wide-vector) return shape from a
/// callee's own body when no direct caller reveals it.  AArch64 only.
void recoverStructReturnFromBody(const BinaryImage &Img, PipelineResult &Result,
                                 StructReturnEvidence Evidence,
                                 const DebugContext *Dbg = nullptr);

/// A direct call that leaves its result where a later call takes it
/// (inPlaceRecordCalls), and whether that later callee reads the first word
/// too.
struct InPlaceRecordCall {
  const MedOp *Call = nullptr;
  bool FirstWordRead = false;
};

/// The direct calls of \p Caller whose X0:X1 a later direct call takes where
/// they lie, as AArch64 passes a record in the registers it returns one in
/// (`resume_unwind(catch_unwind::cleanup(p))`): a callee that reads X1, but
/// not X7, which a variadic register area's save reads, by \p EntryReads,
/// with no write of X1 between, back through blocks one predecessor enters.
/// A caller of such a callee reads its record, which the callee still
/// proves. AArch64 only.
std::vector<InPlaceRecordCall>
inPlaceRecordCalls(const MedFunc &Caller,
                   const std::map<va_t, GPRReadWidths> &EntryReads,
                   const TargetRegInfo &TRI, BinaryFormat Format);

/// A direct CALL + RETURN that takes a proven AArch64 X0:X1 pair.
/// Argument recovery needs those operations adjacent. It edits the contents
/// of blocks but keeps their identity and the call site.
struct DeferredPairTail {
  MedFunc *Caller;
  size_t Block;
  uint32_t Site;
  va_t Target;
};

/// Materialize the multi-register return at every direct call site to a known
/// register-returning callee, including chained sites whose result no explicit
/// op reads.  AArch64 only.
void materializeKnownStructReturnCallSites(
    const BinaryImage &Img, PipelineResult &Result,
    std::vector<DeferredPairTail> *Tails = nullptr);

/// Materialize retained and proven omitted x64 callees' register fields.
void materializeX64RecordCallSites(
    const BinaryImage &Img, PipelineResult &Result,
    const std::map<va_t, std::vector<MedReturnReg>> &Omitted);

/// Bind declared scalar floating results to their physical return register,
/// and propagate the resulting types through forwarding calls in both routes.
/// A function \p Dbg declares returning its result in an integer register
/// returns no float, whatever its body leaves in the vector one.  With
/// \p SourceParameterReads, as recoverModuleCallAbi takes it and
/// \p SourceDeclarations, reads the direct callees the run leaves out that
/// take or return floats, and settles their results the same way
/// (OmittedCalleeBodies::FloatResults).
void bindFloatCallResults(const BinaryImage &Img, PipelineResult &Result,
                          const DebugContext *Dbg = nullptr,
                          bool SourceDeclarations = false,
                          bool SourceParameterReads = false);

/// Scalar floating widths settled by this selection, including zero for
/// inferred floating results only observed in the x64 integer register.
std::map<va_t, uint16_t>
omittedFloatResults(const BinaryImage &Img, const PipelineResult &Result,
                    const OmittedCalleeBodies &Omitted);

/// After binding float and record results, keep the caller's value where
/// a callee preserves RAX (x86-64 register summary) or an argument word (ARM
/// leaf).
void keepCallersValueInReturnRegister(const BinaryImage &Img,
                                      PipelineResult &Result);

/// A Microsoft C++ constructor returns the object it was called on, which its
/// callers go on with, and C declares it without a result; a function given
/// room for its result returns that room's address.  Once call recovery has
/// bound the arguments, read the argument for the result: a value of the
/// caller's own, whatever the memory it came from holds after the call.
/// \p Names gives the link names of the run's functions and imports,
/// \p ImageNames those of the image's other functions where they are known;
/// \p Dbg states what other functions return (FunctionSym::ReturnedParameter).
void readReturnedArguments(const BinaryImage &Img, PipelineResult &Result,
                           const std::map<va_t, std::string> &Names,
                           const std::map<va_t, std::string> *ImageNames,
                           const DebugContext *Dbg);

/// Settle which functions return no value a caller could rely on
/// (MedFunc::ReturnsNoValue), once for both C backends.
/// On the source route, also retain any full-width incoming integer
/// parameter proved to reach a returned value without a write.
void settleReturnContracts(
    const BinaryImage &Img, PipelineResult &Result,
    const DebugContext *Dbg = nullptr,
    MedStackProjection Projection = MedStackProjection::Machine);

/// What the returns of \p Func leave in the integer result register, for each
/// that one value reaches. An x86 return names it; elsewhere a return names
/// the address it goes to.
std::vector<MedVar> integerReturnValues(const MedFunc &Func,
                                        const TargetRegInfo &TRI,
                                        const BinaryImage &Img);

/// Whether an instruction of \p Low computes the integer return register for a
/// return alone: from registers, not as a constant or as what another register
/// held on entry, and read by nothing before the return.
bool computesResultForReturn(const LowFunc &Low, const TargetRegInfo &TRI);

/// Source signature probe of one complete arm64 Linux idle poll body. Require
/// an exit that supplies no result. Untyped calls and full-width scratch used
/// inside the body can leave residue on the other exits.
bool provesOmittedIdlePollReturnsNoValue(const BinaryImage &Img,
                                         PipelineResult &Probe,
                                         const DebugContext *Dbg);

/// Mark each function returning an integer and a second integer or float
/// whose returns that leave the second as the function was entered, or as a
/// call left it, give the first one constant, whose address reaches only
/// direct calls the run converted, and whose calls read the second only past
/// a test finding the first other than that constant
/// (MedFunc::UnsetRecordFieldsUnread).  Only on x86-64, and only where
/// \p CallersComplete.
void proveUnsetRecordFieldsUnread(const BinaryImage &Img,
                                  PipelineResult &Result, bool CallersComplete);

/// Passes zero for each argument a declaration gives a direct call that its
/// callee never reads, in a register (PipelineResult::CallUnreadGPRs) or on
/// the stack (PipelineResult::CallUnreadStackWords), where some way into the
/// call brings in no value the caller computed or was given.
void passUnreadArguments(const BinaryImage &Img, PipelineResult &Result);

/// Remodel struct-return tail-call forwarders after call-ABI recovery so the
/// forwarding call produces every field register the RETURN reassembles.
/// 64-bit targets.
void remodelStructReturnForwarderCalls(const BinaryImage &Img,
                                       PipelineResult &Result,
                                       llvm::ArrayRef<DeferredPairTail> Tails);

/// Give a function of this module and each direct call of it one register
/// record.  The passes above type a call by what its own caller reads of
/// each register and the function by one of its callers, so callers that
/// read different widths (`test al, 1` and `test eax, eax` after a call
/// that returns a tag and a value) disagreed with the definition: C then
/// had no one type for the function.  The function returns in each integer
/// register what the widest reading of it reads, every call takes that
/// record, and each caller keeps its own views of it.  x86-64 only.
void unifyRegisterRecordCalls(const BinaryImage &Img, PipelineResult &Result);

} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_PIPELINERETURNMODELINGDETAIL_H
