//===- PipelineMixedRecords.cpp - Records in both register banks ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The records of an integer and a floating eightbyte, `struct { long n;
/// double d; }`, that System V x86-64 returns in RAX and XMM0: the registers
/// a function returns a lone integer and a lone double in.
///
/// One call shows little of which of the three its callee returns.  A RETURN
/// names RAX whatever its function returns, and XMM0 not at all, so a caller
/// that hands one of the registers back leaves no trace of whether anyone
/// wants it: `return f() + x;` in a double function and `t = f(); t.d += x;
/// return t;` are the same instructions.  What the caller's own callers read
/// tells them apart, over any number of calls.
///
//===----------------------------------------------------------------------===//

#include "PipelineResultSources.h"
#include "PipelineReturnModelingDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// An eightbyte's bytes in a demand mask.
constexpr MedByteMask kEightbyteMask = 0xFF;

/// What the callers of a function show of its two result registers.
struct ResultReads {
  /// The low bytes of the integer register, and of the vector register's
  /// eightbyte, that something depends on.
  uint16_t Integer = 0, Floating = 0;
  /// The callers that return with the register as the call left it.
  std::set<va_t> IntegerBackBy, FloatingBackBy;
  /// The callers that return a float of their own in the vector register,
  /// over the bytes the call left above it.
  std::set<va_t> UpperBackBy;
};

/// The calls of \p Func, by call site, that something reads the vector result
/// register after where it is not the call's output, as past the call's
/// block: SSA names what a call leaves in a register it may change
/// (MedFunc::CallClobbers).
std::set<uint32_t> callsLeavingFloats(const MedFunc &Func,
                                      const TargetRegInfo &TRI) {
  std::map<std::pair<int, int>, uint32_t> Left;
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Clobber.CallSiteId && isRegisterValue(Clobber.Value, TRI.FPReturnReg))
      Left.emplace(std::pair(Clobber.Value.Id, Clobber.Value.SSAVer),
                   Clobber.CallSiteId);
  std::set<uint32_t> Sites;
  if (Left.empty())
    return Sites;
  const auto Note = [&](const MedVar &Value) {
    if (!isRegisterValue(Value, TRI.FPReturnReg))
      return;
    if (const auto Site = Left.find({Value.Id, Value.SSAVer});
        Site != Left.end())
      Sites.insert(Site->second);
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &Argument : Phi.Args)
        Note(Argument.second);
    for (const MedOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        Note(Op.Inputs[I]);
  }
  return Sites;
}

/// Where the values of a function go as they are: through copies, views and
/// byte merges to the operations that use them and the PHIs that join them
/// with others.
class ValueFlow {
public:
  explicit ValueFlow(const MedFunc &Func);

  struct Join {
    const PhiNode *Phi;
    int Block;
  };
  struct Reached {
    /// The operations that use the value for something before any join.
    llvm::SmallVector<const MedOp *, 4> Uses;
    /// The copies of it no operation reads, as an argument of a later call.
    llvm::SmallVector<MedVar, 2> Copies;
    /// The joins that take it, and those that take it from them.
    llvm::SmallVector<Join, 4> Joins;
  };
  /// Where the low eightbyte of \p Value goes.
  Reached reach(const MedVar &Value) const;

  /// Whether \p Joins take, on some way in, a value the function computes
  /// from something else, or what a call left that \p Supplies accepts.
  bool joinValueOf(llvm::ArrayRef<Join> Joins,
                   llvm::function_ref<bool(const MedOp &)> Supplies) const;

private:
  struct User {
    const MedOp *Op = nullptr;
    unsigned Input = 0;
    Join Merge{nullptr, 0};
  };
  /// Whether \p Op passes bytes of its input \p Input on unchanged.
  static bool carries(const MedOp &Op, unsigned Input) {
    return Op.Opcode == NdOp::CONCAT ||
           (Input == 0 &&
            (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
             (Op.Opcode == NdOp::SUBBYTES && Op.Inputs[1].isConst())));
  }

  MedValueMap<llvm::SmallVector<User, 2>> Users;
  MedValueMap<const MedOp *> Operations;
  MedValueMap<const PhiNode *> Phis;
  /// The call that left each value of a register it may change.
  MedValueMap<const MedOp *> LeftBy;
};

ValueFlow::ValueFlow(const MedFunc &Func) {
  std::unordered_map<uint32_t, const MedOp *> Calls;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      Phis.try_emplace(medValueKey(Phi.Output), &Phi);
      for (const auto &Argument : Phi.Args)
        if (!Argument.second.isConst())
          Users[medValueKey(Argument.second)].push_back(
              {nullptr, 0, {&Phi, Block.Id}});
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Output.Size && !Op.Output.isConst())
        Operations.try_emplace(medValueKey(Op.Output), &Op);
      if (isMedCall(Op) && Op.CallSiteId)
        Calls.emplace(Op.CallSiteId, &Op);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          Users[medValueKey(Op.Inputs[I])].push_back({&Op, I, {nullptr, 0}});
    }
  }
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (const auto Call = Calls.find(Clobber.CallSiteId); Call != Calls.end())
      LeftBy.try_emplace(medValueKey(Clobber.Value), Call->second);
}

ValueFlow::Reached ValueFlow::reach(const MedVar &Value) const {
  Reached Found;
  // Each name the value goes by, and whether it does so past a join.
  std::vector<std::pair<MedVar, bool>> Work{{Value, false}};
  std::set<std::pair<MedValueKey, bool>> Seen{{medValueKey(Value), false}};
  const auto Follow = [&](const MedVar &Next, bool Joined) {
    if (Seen.emplace(medValueKey(Next), Joined).second)
      Work.emplace_back(Next, Joined);
  };
  while (!Work.empty()) {
    const auto [At, Joined] = Work.back();
    Work.pop_back();
    const auto Known = Users.find(medValueKey(At));
    if (Known == Users.end()) {
      if (!Joined)
        Found.Copies.push_back(At);
      continue;
    }
    for (const User &Each : Known->second) {
      if (Each.Merge.Phi) {
        Found.Joins.push_back(Each.Merge);
        Follow(Each.Merge.Phi->Output, true);
      } else if (!carries(*Each.Op, Each.Input)) {
        if (!Joined)
          Found.Uses.push_back(Each.Op);
      } else if (Each.Op->Opcode != NdOp::SUBBYTES ||
                 Each.Op->Inputs[1].ConstVal < kEightbyteBytes) {
        Follow(Each.Op->Output, Joined);
      }
    }
  }
  return Found;
}

bool ValueFlow::joinValueOf(
    llvm::ArrayRef<Join> Joins,
    llvm::function_ref<bool(const MedOp &)> Supplies) const {
  std::vector<MedVar> Work;
  std::set<MedValueKey> Seen;
  // What the function computes from the joined values, as the product a loop
  // carries round, is a use of them and no other value.
  std::set<MedValueKey> Derived;
  for (const Join &Each : Joins)
    if (Derived.insert(medValueKey(Each.Phi->Output)).second)
      Work.push_back(Each.Phi->Output);
  while (!Work.empty()) {
    const auto Known = Users.find(medValueKey(Work.back()));
    Work.pop_back();
    if (Known == Users.end())
      continue;
    for (const User &Each : Known->second) {
      const MedVar &Next =
          Each.Merge.Phi ? Each.Merge.Phi->Output : Each.Op->Output;
      if (Next.Size && !Next.isConst() &&
          Derived.insert(medValueKey(Next)).second)
        Work.push_back(Next);
    }
  }
  const auto Merged = [&](const PhiNode &Phi) {
    for (const auto &Argument : Phi.Args)
      Work.push_back(Argument.second);
  };
  for (const Join &Each : Joins)
    if (Seen.insert(medValueKey(Each.Phi->Output)).second)
      Merged(*Each.Phi);
  while (!Work.empty()) {
    const MedVar Value = Work.back();
    Work.pop_back();
    if (Value.isConst())
      return true;
    const MedValueKey Key = medValueKey(Value);
    if (!Seen.insert(Key).second)
      continue;
    if (const PhiNode *Phi = Phis.lookup(Key)) {
      Merged(*Phi);
      continue;
    }
    const MedOp *Op = Operations.lookup(Key);
    if (!Op || isMedCall(*Op)) {
      // What the function came in with is no value of its own.
      if (const MedOp *Call = Op ? Op : LeftBy.lookup(Key);
          Call && Supplies(*Call))
        return true;
      continue;
    }
    // The low part of a byte merge is its second operand.
    const unsigned Low = Op->Opcode == NdOp::CONCAT ? 1 : 0;
    if (Op->NumInputs && carries(*Op, Low))
      Work.push_back(Op->Inputs[Low]);
    else if (!Derived.count(Key))
      return true;
  }
  return false;
}

/// Reads what the functions of a module do with the results of the calls they
/// make of each other.
class MixedRecordReader {
public:
  MixedRecordReader(const BinaryImage &Img, PipelineResult &Result,
                    const TargetRegInfo &TRI);

  /// Settles what the callers of each function a call takes a float from read,
  /// and gives each whose callers read both registers the record of the two.
  void settle();

private:
  using Entries = llvm::SmallVector<va_t, 4>;

  /// The function of the module \p Op calls whose results no declaration
  /// settles.
  MedFunc *calleeOf(const MedOp &Op) const {
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
        Op.SourceCallHint || Op.ScalarCallSignature || Op.IntegerCallSignature)
      return nullptr;
    const auto Callee = Functions.find(Op.Inputs[0].ConstVal);
    return Callee != Functions.end() && !Callee->second->SourceTypeHint &&
                   !Callee->second->SourceParametersBound &&
                   !Stubs.count(Callee->first)
               ? Callee->second
               : nullptr;
  }
  /// Whether the caller's model of \p Call takes something from the vector
  /// result register.  It may do so for lanes a scalar operation carries
  /// along; read() asks for the eightbyte.
  bool takesFloat(const MedOp &Call) const {
    return isRegisterValue(Call.Output, TRI.FPReturnReg) ||
           (Call.RegisterReturnFields &&
            llvm::any_of(*Call.RegisterReturnFields,
                         [&](const MedReturnReg &Field) {
                           return Field.RegOff == TRI.FPReturnReg;
                         }));
  }
  void ask(va_t Entry) {
    if (Asked.insert(Entry).second)
      Work.push_back(Entry);
  }
  void read(const MedFunc &Caller);
  /// Whether \p Value, which a call left in the vector result register and
  /// something in the function depends on, is that call's result: \p Left is
  /// what the callee's body leaves there, and \p Integers name what the call
  /// left in the integer one.
  bool readsResult(const ValueFlow &Flow, const MedByteDemand &Demand,
                   FloatLeft Left, const MedVar &Value,
                   llvm::ArrayRef<MedVar> Integers);
  void spread();

  const TargetRegInfo &TRI;
  /// The registers arguments come in, but for the vector result register.
  llvm::SmallVector<uint64_t, 16> Arguments;
  FloatSources::Module Functions;
  FloatSources::LowModule Instructions;
  FloatSources Sources;
  /// The functions that call one, and those whose vector result one hands
  /// back.
  std::unordered_map<va_t, Entries> Callers, FloatingFrom;
  std::map<va_t, ResultReads> Shown;
  /// The functions declared to return nothing in either register.
  std::set<va_t> Void;
  /// The stubs of imports: each returns what another module's routine does,
  /// which the calls made here do not settle.
  std::unordered_set<va_t> Stubs;
  std::unordered_set<va_t> Asked, Read;
  std::vector<va_t> Work;
};

MixedRecordReader::MixedRecordReader(const BinaryImage &Img,
                                     PipelineResult &Result,
                                     const TargetRegInfo &TRI)
    : TRI(TRI), Sources(Img, Functions, Instructions, TRI) {
  for (MedFunc &Func : Result.MedFuncs) {
    Functions.try_emplace(Func.Entry, &Func);
    if (Img.findImportStubAt(Func.Entry))
      Stubs.insert(Func.Entry);
  }
  for (const MedFunc &Func : Result.MedFuncs) {
    const std::set<uint32_t> Leaving = callsLeavingFloats(Func, TRI);
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        const MedFunc *Callee = calleeOf(Op);
        if (!Callee)
          continue;
        Entries &Known = Callers[Callee->Entry];
        if (Known.empty() || Known.back() != Func.Entry)
          Known.push_back(Func.Entry);
        if (takesFloat(Op) || (Op.CallSiteId && Leaving.count(Op.CallSiteId)))
          ask(Callee->Entry);
      }
  }
  if (Work.empty())
    return;
  for (const LowFunc &Func : Result.LowFuncs)
    Instructions.try_emplace(Func.Entry, &Func);
  for (const uint64_t Register : TRI.integerParamRegs(Img.abiFormat()))
    Arguments.push_back(Register);
  for (const uint64_t Register : TRI.floatingParamRegs(Img.abiFormat()))
    if (Register != TRI.FPReturnReg)
      Arguments.push_back(Register);
  // A declaration says what a function's callers read of it.
  for (const MedFunc &Func : Result.MedFuncs)
    if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType) {
      const NdType &Type = *Func.SourceTypeHint->ReturnType;
      if (Type.Kind == NdTypeKind::Int || Type.Kind == NdTypeKind::Ptr)
        Shown[Func.Entry].Integer = std::min(Type.Size, kEightbyteBytes);
      else if (Type.Kind == NdTypeKind::Float)
        Shown[Func.Entry].Floating = std::min(Type.Size, kEightbyteBytes);
      else if (Type.Kind == NdTypeKind::Void)
        Void.insert(Func.Entry);
    }
}

/// Where paths join, a register holds what the last call left in it on a path
/// that set nothing there: `if (ok) x = f(); else g();` before a test of `ok`
/// and a use of `x`, or the payload of a Rust enum on a path that makes a
/// variant without one.  A join therefore reads the result of a function that
/// may leave no float only with the integer the same call returned, or where
/// no other way in brings a value.
bool MixedRecordReader::readsResult(const ValueFlow &Flow,
                                    const MedByteDemand &Demand, FloatLeft Left,
                                    const MedVar &Value,
                                    llvm::ArrayRef<MedVar> Integers) {
  if (Left == FloatLeft::Nothing)
    return false;
  if (Left == FloatLeft::Result)
    return true;
  const ValueFlow::Reached Goes = Flow.reach(Value);
  if (llvm::any_of(Goes.Uses,
                   [&](const MedOp *Op) {
                     return medReadsInputsWhole(*Op) ||
                            Demand.reads(Op->Output);
                   }) ||
      llvm::any_of(Goes.Copies,
                   [&](const MedVar &Copy) { return Demand.reads(Copy); }))
    return true;
  const auto Wanted = [&](const ValueFlow::Join &Each) {
    return Demand.reads(Each.Phi->Output) || Demand.handsBack(Each.Phi->Output);
  };
  llvm::SmallVector<ValueFlow::Join, 4> Joins;
  llvm::copy_if(Goes.Joins, std::back_inserter(Joins), Wanted);
  for (const MedVar &Integer : Integers)
    for (const ValueFlow::Join &With : Flow.reach(Integer).Joins)
      if (Wanted(With) && llvm::any_of(Joins, [&](const ValueFlow::Join &Each) {
            return Each.Block == With.Block;
          }))
        return true;
  return !Flow.joinValueOf(Joins, [&](const MedOp &Call) {
    return Sources.leftBy(Call) == FloatLeft::Result;
  });
}

/// Notes in \ref Shown what \p Caller does with the results of each direct
/// call it makes of a function of the module.
void MixedRecordReader::read(const MedFunc &Caller) {
  if (!Read.insert(Caller.Entry).second)
    return;
  // Where the function returns a float it computed in the vector register,
  // whether anyone wants the bytes above it, which some call may have left,
  // depends on the function's own callers.
  const auto Settle = [&](MedByteDemand &Demand, bool UpperRead) {
    for (const MedBlock &Block : Caller.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        Demand.define(Phi);
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN) {
          if (Op.NumInputs)
            Demand.handBack(Op.Inputs[0]);
        } else if (!Op.PrologueSave) {
          // A push that only aligns the stack stores whatever it holds.
          Demand.define(Op);
        }
    }
    const auto LeaveVector = [&](const MedVar &Value) {
      if (UpperRead)
        Demand.handBack(Value, kEightbyteBytes);
      else
        Demand.handBackLane(Value, kEightbyteBytes);
    };
    // No operation shows who reads a register at a call through a pointer or
    // what a return leaves in the vector one.  A value the function computes
    // into such a register is read by someone all the same; a join of what
    // calls left there may be read by none.
    for (const MedBlock &Block : Caller.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        if (isRegisterValue(Phi.Output, TRI.FPReturnReg) &&
            !Demand.used(Phi.Output))
          LeaveVector(Phi.Output);
      for (const MedOp &Op : Block.Ops)
        if (!isMedCall(Op) && !medReadsInputsWhole(Op) &&
            Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
            !Demand.used(Op.Output) &&
            !(Op.NumInputs &&
              isRegisterValue(Op.Inputs[0], Op.Output.RegOff))) {
          if (llvm::is_contained(Arguments, Op.Output.RegOff))
            Demand.need(Op.Output, medBytesOf(Op.Output));
          else if (Op.Output.RegOff == TRI.FPReturnReg)
            LeaveVector(Op.Output);
        }
    }
    Demand.settle();
  };
  MedByteDemand Demand(TRI, /*OtherRegistersRead=*/false);
  Settle(Demand, /*UpperRead=*/false);
  std::optional<MedByteDemand> WithUpper;
  if (llvm::any_of(Caller.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
          return Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
                 Op.Inputs[1].Size < kEightbyteBytes &&
                 isRegisterValue(Op.Output, TRI.FPReturnReg);
        });
      })) {
    WithUpper.emplace(TRI, /*OtherRegistersRead=*/false);
    Settle(*WithUpper, /*UpperRead=*/true);
  }

  // The names each call's results go by: its output, the fields taken out of
  // the record it writes and what it leaves in a register it clobbers.
  std::map<uint32_t, llvm::SmallVector<MedVar, 2>> Left;
  for (const MedCallClobber &Clobber : Caller.CallClobbers)
    if (Clobber.CallSiteId &&
        (isRegisterValue(Clobber.Value, TRI.IntReturnReg) ||
         isRegisterValue(Clobber.Value, TRI.FPReturnReg)))
      Left[Clobber.CallSiteId].push_back(Clobber.Value);
  const LastWrites Vector = lastWrites(Caller, TRI.FPReturnReg, TRI);
  std::optional<ValueFlow> Flow;
  for (const MedBlock &Block : Caller.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Call = Block.Ops[I];
      const MedFunc *Callee = calleeOf(Call);
      if (!Callee)
        continue;
      ResultReads &Reads = Shown[Callee->Entry];
      // A callee that never writes the integer result register returns nothing
      // there, since no argument comes in it: what this function reads after
      // the call it left there itself, as GCC does across a call to a function
      // it has the body of.
      const bool KeepsInteger =
          callPreservesRegisterBytes(TRI.TheArch, Call.CallPreservedGPRs,
                                     TRI.IntReturnReg, kEightbyteBytes);
      // What the call left in each register, by the names it goes by.
      llvm::SmallVector<MedVar, 4> Integers, Floats;
      const auto Name = [&](const MedVar &Value) {
        if (isRegisterValue(Value, TRI.FPReturnReg))
          Floats.push_back(Value);
        else if (isRegisterValue(Value, TRI.IntReturnReg) && !KeepsInteger)
          Integers.push_back(Value);
      };
      Name(Call.Output);
      for (size_t J = I + 1;
           Call.RegisterReturnFields && J < Block.Ops.size() &&
           Block.Ops[J].NumInputs && Block.Ops[J].Inputs[0] == Call.Output;
           ++J)
        Name(Block.Ops[J].Output);
      if (const auto Names = Left.find(Call.CallSiteId);
          Call.CallSiteId && Names != Left.end())
        for (const MedVar &Value : Names->second)
          Name(Value);
      const auto Widen = [](uint16_t &Bytes, MedByteMask Read) {
        Bytes = std::max<uint16_t>(Bytes,
                                   llvm::PowerOf2Ceil(llvm::Log2_64(Read) + 1));
      };
      bool IntegerBack = false;
      for (const MedVar &Value : Integers) {
        if (const MedByteMask Read = Demand.bytesRead(Value) & kEightbyteMask)
          Widen(Reads.Integer, Read);
        IntegerBack |= Demand.handsBack(Value);
      }
      if (IntegerBack)
        Reads.IntegerBackBy.insert(Caller.Entry);
      const FloatLeft Leaves = Sources.leftBy(Callee->Entry);
      if (Leaves == FloatLeft::Nothing)
        continue;
      for (const MedVar &Value : Floats) {
        if (const MedByteMask Read = Demand.bytesRead(Value) & kEightbyteMask) {
          if (!Flow)
            Flow.emplace(Caller);
          if (readsResult(*Flow, Demand, Leaves, Value, Integers))
            Widen(Reads.Floating, Read);
        }
        if (WithUpper &&
            (WithUpper->bytesRead(Value) & kEightbyteMask &
             ~Demand.bytesRead(Value)) &&
            Reads.UpperBackBy.insert(Caller.Entry).second)
          FloatingFrom[Caller.Entry].push_back(Callee->Entry);
      }
      // A return finds in the register what the last call left there on a way
      // that sets no float too (readsResult).
      if (llvm::is_contained(Vector.Ops, &Call) &&
          (Leaves == FloatLeft::Result || IntegerBack ||
           Sources.leftBy(Caller.Entry) != FloatLeft::Result) &&
          Reads.FloatingBackBy.insert(Caller.Entry).second)
        FloatingFrom[Caller.Entry].push_back(Callee->Entry);
    }
}

/// Adds to what the reads of each register show what the callers of every
/// caller that hands it back read.
void MixedRecordReader::spread() {
  std::unordered_map<va_t, Entries> HandedBackTo;
  std::vector<va_t> Grown;
  for (const auto &[Entry, Reads] : Shown) {
    if (Reads.Integer || Reads.Floating)
      Grown.push_back(Entry);
    std::set<va_t> By = Reads.IntegerBackBy;
    By.insert(Reads.FloatingBackBy.begin(), Reads.FloatingBackBy.end());
    By.insert(Reads.UpperBackBy.begin(), Reads.UpperBackBy.end());
    for (const va_t Caller : By)
      HandedBackTo[Caller].push_back(Entry);
  }
  while (!Grown.empty()) {
    const va_t Caller = Grown.back();
    Grown.pop_back();
    const auto Callees = HandedBackTo.find(Caller);
    if (Callees == HandedBackTo.end())
      continue;
    const uint16_t Integer = Shown.at(Caller).Integer,
                   Floating = Shown.at(Caller).Floating;
    for (const va_t Callee : Callees->second) {
      ResultReads &Reads = Shown.at(Callee);
      const uint16_t Before[] = {Reads.Integer, Reads.Floating};
      if (Reads.IntegerBackBy.count(Caller))
        Reads.Integer = std::max(Reads.Integer, Integer);
      if (Reads.FloatingBackBy.count(Caller))
        Reads.Floating = std::max(Reads.Floating, Floating);
      if (Floating > kHalfEightbyteBytes && Reads.UpperBackBy.count(Caller))
        Reads.Floating = kEightbyteBytes;
      if (Reads.Integer != Before[0] || Reads.Floating != Before[1])
        Grown.push_back(Callee);
    }
  }
}

void MixedRecordReader::settle() {
  while (!Work.empty()) {
    const va_t Entry = Work.back();
    Work.pop_back();
    // What the function's callers read, and whose callers must be asked in
    // turn: a caller that hands a register back, and a callee whose vector
    // result the function hands back.
    if (const auto Known = Callers.find(Entry); Known != Callers.end())
      for (const va_t Caller : Known->second)
        read(*Functions.at(Caller));
    read(*Functions.at(Entry));
    if (const auto Reads = Shown.find(Entry); Reads != Shown.end()) {
      for (const va_t By : Reads->second.IntegerBackBy)
        ask(By);
      for (const va_t By : Reads->second.FloatingBackBy)
        ask(By);
      for (const va_t By : Reads->second.UpperBackBy)
        ask(By);
    }
    if (const auto From = FloatingFrom.find(Entry); From != FloatingFrom.end())
      for (const va_t Callee : From->second)
        ask(Callee);
  }

  spread();

  const auto ShowsNothing = [&](va_t Entry) {
    const auto Reads = Shown.find(Entry);
    return !Void.count(Entry) &&
           (Reads == Shown.end() ||
            (!Reads->second.Integer && !Reads->second.Floating));
  };
  for (auto &[Entry, Reads] : Shown) {
    MedFunc &Func = *Functions.at(Entry);
    if (!Reads.Floating || Func.SourceTypeHint || Func.SourceParametersBound)
      continue;
    // The callers of an exported function, or of one a pointer reaches, are
    // not all in the module.  Where such a caller hands the integer back, the
    // body tells a record from a double over some call's leftover.
    if (!Reads.Integer && llvm::any_of(Reads.IntegerBackBy, ShowsNothing) &&
        leavesItsOwnInteger(Func, Sources.instructionsOf(Entry), TRI))
      Reads.Integer = kEightbyteBytes;
    if (!Reads.Integer)
      continue;
    const auto Width = [&](uint16_t Read, uint64_t Register) {
      return Read > kHalfEightbyteBytes ||
                     computesUpperHalf(Func, Register, TRI)
                 ? kEightbyteBytes
                 : Read;
    };
    // A lone float in the vector register follows a whole eightbyte: C packs
    // it into the integer register with anything shorter.
    const uint16_t Floating =
        Width(std::max(Reads.Floating, kHalfEightbyteBytes), TRI.FPReturnReg);
    const uint16_t Integer = Floating < kEightbyteBytes
                                 ? kEightbyteBytes
                                 : Width(Reads.Integer, TRI.IntReturnReg);
    std::vector<MedReturnReg> Record{{TRI.IntReturnReg, Integer, false},
                                     {TRI.FPReturnReg, Floating, true}};
    // The calls already made to return the record read what their own block
    // shows, no less than something depends on.
    if (!Func.MultiReturn.empty()) {
      if (Func.MultiReturn.size() != Record.size() ||
          llvm::any_of(
              llvm::zip(Func.MultiReturn, Record), [](const auto &Pair) {
                const auto &[Has, Shows] = Pair;
                return Has.RegOff != Shows.RegOff || Has.IsFP != Shows.IsFP;
              }))
        continue;
      Record[0].Size = std::max(Record[0].Size, Func.MultiReturn[0].Size);
    }
    Func.MultiReturn = std::move(Record);
  }
}

} // namespace

bool settlesMixedRecords(const BinaryImage &Img) {
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  // Go returns a list of values in registers of its own, which its own passes
  // type (materializeGoCallResults).
  return getTargetRegInfo(Img.Arch).VectorReturnFieldsAreEightbytes &&
         !(Convention && Convention->SingleRegisterReturns) &&
         !Img.ExceptionMetadata.GoModule;
}

void recoverMixedRecordsFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result) {
  if (settlesMixedRecords(Img))
    MixedRecordReader(Img, Result, getTargetRegInfo(Img.Arch)).settle();
}

} // namespace neverd
