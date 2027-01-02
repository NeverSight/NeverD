//===- MedProjectionTests.cpp - Validate byte projections ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file Compare complete scalar SSA on both sides of copy propagation,
/// independently of how a C or LLVM renderer would simplify the result.
///
//===----------------------------------------------------------------------===//

#include "MedProjectionFixture.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/solver/BitVectorSolver.h"
#include "neverd/solver/SatTypes.h"
#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <chrono>
#include <cstdint>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct MedPropagationTestAccess {
  // Feed only the fixture's straight-line operations to the real SSA builder.
  // Keep a deep copy before propagation can replace either input in place.
  static std::pair<MedFunc, MedFunc> capture(const projection_test::Slice &S) {
    const auto Low = S.low();
    LowToMedConverter C;
    C.TargetArch = S.Architecture;
    C.TargetFormat = BinaryFormat::ELF;
    MedFunc F;
    F.Entry = Low.Entry;
    F.Name = Low.Name;
    F.AnalysisOnly = Low.AnalysisOnly;
    F.CompleteLiftCoverage = Low.hasCompleteLiftCoverage();
    auto &Block = F.Blocks.emplace_back();
    const auto &Input = Low.Blocks.front();
    Block.Id = Input.Id;
    Block.StartAddr = Input.StartAddr;
    Block.EndAddr = Input.EndAddr;
    for (const auto &Op : Input.Ops) {
      auto &M = Block.Ops.emplace_back();
      M.Addr = Op.Addr;
      M.Opcode = Op.Opcode;
      M.MemoryOrdering = Op.MemoryOrdering;
      M.MemoryAddressSpace = Op.MemoryAddressSpace;
      if (Op.Output.Size)
        M.Output = C.ndVarToMedVar(Op.Output);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        M.addInput(C.ndVarToMedVar(Op.Inputs[I]));
    }
    C.buildSsa(F, Low);
    auto Before = F;
    C.propagate(F);
    return {std::move(Before), std::move(F)};
  }
};

} // namespace neverd

namespace {
using namespace neverd;
using projection_test::Slice;
using solver::BitVectorModel;
using solver::SatResult;
using solver::SolverOptions;
using symbolic::SymContext;
using symbolic::SymRef;

enum class Verdict {
  Equal,
  Counterexample,
  Unsupported,
  Infeasible,
  Unknown,
  Timeout
};

void PrintTo(Verdict V, std::ostream *Out) {
  switch (V) {
  case Verdict::Equal:
    *Out << "equal";
    break;
  case Verdict::Counterexample:
    *Out << "counterexample";
    break;
  case Verdict::Unsupported:
    *Out << "unsupported";
    break;
  case Verdict::Infeasible:
    *Out << "infeasible";
    break;
  case Verdict::Unknown:
    *Out << "unknown";
    break;
  case Verdict::Timeout:
    *Out << "timeout";
    break;
  }
}

struct Observation {
  SymRef Value;
  SymRef Defined;
};

// An entry must exist. On every defined source input the replacement must
// still have an observation, and it must be the same one. Equality needs the
// reverse implication too. A visible fault belongs in Value, not in Defined.
Verdict compare(SymContext &C, SymRef Pre, Observation A, Observation B,
                BitVectorModel *Witness = nullptr,
                const SolverOptions &Options = SolverOptions::sourceView()) {
  if (!Pre || !A.Value || !B.Value || !A.Defined || !B.Defined ||
      C.width(Pre) != 1 || C.width(A.Defined) != 1 || C.width(B.Defined) != 1 ||
      C.width(A.Value) != C.width(B.Value))
    return Verdict::Unsupported;

  auto Unresolved = [&](SatResult Answer) {
    if (Answer == SatResult::Invalid)
      return Verdict::Unsupported;
    // This fixture's sole SAT interrupt is an expired deadline.
    const auto &Sat = Options.Sat;
    return Sat.Interrupt && Sat.Interrupt(Sat.InterruptContext)
               ? Verdict::Timeout
               : Verdict::Unknown;
  };
  solver::BitVectorSolver Solver(C, Options);
  if (!Solver.assertTrue(Pre))
    return Unresolved(Solver.check());
  const auto Entry = Solver.check();
  if (Entry == SatResult::Unsat)
    return Verdict::Infeasible;
  if (Entry != SatResult::Sat)
    return Unresolved(Entry);

  const auto Different = C.mkNe(A.Value, B.Value);
  for (auto [Src, Dst] : {std::pair{A, B}, std::pair{B, A}}) {
    auto Lost = C.mkOr(C.mkNot(Dst.Defined), Different);
    const auto Answer = Solver.check({Src.Defined, Lost});
    if (Answer == SatResult::Sat) {
      if (Witness)
        *Witness = Solver.model();
      return Verdict::Counterexample;
    }
    if (Answer != SatResult::Unsat)
      return Unresolved(Answer);
  }
  return Verdict::Equal;
}

// Encode each operation separately, not as one expression tree. In particular
// mkExtract must see a fresh SSA name, not mkConcat's expression: folding
// both sides with the same projection rule would hide the bug under test.
struct ProjectionCheck {
  SymContext C;
  SymRef High = C.mkVar("high", 64);
  SymRef Low = C.mkVar("low", 64);
  llvm::SmallVector<SymRef> Equations;
  std::vector<std::pair<uint32_t, symbolic::SymEvalPlan>> Steps;

  SymRef encode(const MedFunc &F, Arch A);

  Verdict check(SymRef Before, SymRef After,
                BitVectorModel *Witness = nullptr) {
    if (!Before || !After)
      return Verdict::Unsupported;
    return compare(C, C.mkAnd(Equations), {Before, C.mkTrue()},
                   {After, C.mkTrue()}, Witness);
  }

  std::string inputs(const BitVectorModel &Witness) const {
    auto Word = [&](SymRef R) {
      auto Value = Witness.value(C, R);
      return Value ? "0x" + llvm::utohexstr(Value->getZExtValue())
                   : "unconstrained";
    };
    return "high=" + Word(High) + " low=" + Word(Low);
  }

  // Re-evaluate the actual RHS of each captured operation in order. Never
  // read the solver's assignment to a temporary when replaying a witness.
  auto replay(uint64_t H, uint64_t L) {
    llvm::SmallVector<uint64_t> Values(C.numVars());
    Values[C.varId(High)] = H;
    Values[C.varId(Low)] = L;
    for (auto &[Id, RHS] : Steps)
      Values[Id] = RHS.evalU64(Values);
    return Values;
  }

  // Independent byte indexing, from least to most significant. Do not build
  // a concatenation or project a subword from one side of a boundary.
  SymRef expected(const Slice &S) {
    llvm::SmallVector<SymRef> Bytes;
    for (auto [Input, Size] :
         {std::pair{Low, S.LowBytes}, std::pair{High, S.HighBytes}})
      for (unsigned I = 0; I < Size; ++I)
        Bytes.push_back(C.mkExtract(Input, 8 * I, 8));
    SymRef Result = C.mkZero(64);
    for (unsigned I = 0; I < S.Width; ++I) {
      auto Byte = Bytes[S.Offset + I];
      auto Aligned = C.mkShl(C.mkZExt(Byte, 64), C.mkConst(64, 8 * I));
      Result = C.mkOr(Result, Aligned);
    }
    return Result;
  }
};

// This is a closed test domain, not a fallback evaluator for arbitrary MedIR.
// The two live-ins are the fixture's integer arguments, not arbitrary free
// variables assigned to missing definitions. Only a final return is observed.
SymRef ProjectionCheck::encode(const MedFunc &F, Arch A) {
  if (F.AnalysisOnly || !F.CompleteLiftCoverage || F.SkippedSSA ||
      !F.TruncatedPathAddresses.empty() || F.Blocks.size() != 1 ||
      !F.CallInfos.empty() || !F.CallClobbers.empty() ||
      !F.ScalarAddressModels.empty() || F.HasUnresolvedSEHFrame ||
      F.ExceptionMetadata)
    return {};
  // A full-width integer register is not the observation when the ABI
  // instead names a partial, floating, aggregate or stack result.
  if (F.StackArgumentsOnly || F.GoStackResultBuffer ||
      !F.GoStackResults.empty() || F.ReturnsNoValue || F.DoesNotReturn ||
      F.DefinedReturnBytes || !F.MultiReturn.empty() ||
      F.DeclaredFloatReturnBytes || F.CallersReadFloatResult ||
      F.ReturnsVectorRegister || F.FPReturnViaX87 || F.ExplicitX87ReturnValue ||
      (F.ReturnValueEvidence != MedReturnValueEvidence::Unknown &&
       F.ReturnValueEvidence != MedReturnValueEvidence::ReturnsInteger) ||
      F.hasTypeInfo() || !F.TypedParams.empty() || !F.TypedLocals.empty())
    return {};
  const auto &B = F.Blocks.front();
  if (B.Role != MedBlockRole::Machine || B.StartAddr != F.Entry ||
      !B.Phis.empty() || !B.Succs.empty() || !B.Preds.empty() ||
      !B.ExceptionalSuccs.empty() || !B.ExceptionalPreds.empty())
    return {};

  const auto &TRI = getTargetRegInfo(A);
  const auto Args = TRI.integerArgumentLayout(BinaryFormat::ELF).Registers;
  struct Binding {
    MedVar Name;
    SymRef Bits;
  };
  llvm::SmallVector<Binding> Defs;
  // MedVar equality compares kind, id and SSA version, not width.
  auto Lookup = [&](const MedVar &V) {
    return llvm::find_if(Defs, [&](const Binding &D) { return D.Name == V; });
  };
  auto Read = [&](const MedVar &V) -> SymRef {
    auto D = Lookup(V);
    if (D == Defs.end() || D->Name.Size != V.Size ||
        (V.Kind == MedVar::Reg &&
         (V.TheArch != A || D->Name.RegOff != V.RegOff)))
      return {};
    return D->Bits;
  };
  bool Entry = true;
  for (const auto &Op : B.Ops) {
    if (Op.Dead || Op.SourceObserved || Op.SourceCallHint ||
        Op.SourceReturnSlotOffset || Op.DoesNotReturn ||
        Op.HasSourceErrorResult || Op.ExactFloatInputs ||
        Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.IntrinsicOutputs.empty() || Op.ExactPointerInputs ||
        !Op.NumInputs || Op.NumInputs > Op.Inputs.size() ||
        !medScalarByteProjectionIsValid(Op))
      return {};
    const auto &X = Op.Inputs[0];
    const auto &Out = Op.Output;
    if (Op.Opcode == NdOp::RETURN) {
      if (&Op != &B.Ops.back() || Op.NumInputs != 1 || Out.Size ||
          X.Kind != MedVar::Reg || X.RegOff != TRI.IntReturnReg || X.Size != 8)
        return {};
      return Read(X);
    }
    if (Out.Id < 0 || Out.SSAVer < 0 || !Out.Size || Out.Size > 8 ||
        (Out.Kind != MedVar::Temp && Out.Kind != MedVar::Reg) ||
        (Out.Kind == MedVar::Reg && Out.TheArch != A) ||
        Lookup(Out) != Defs.end())
      return {};

    SymRef RHS;
    // buildSsa prefixes each used live-in with an identity COPY. Its input
    // denotes the entry word, not a cycle through its own SSA definition.
    if (Entry && Op.Opcode == NdOp::COPY && X.Kind == MedVar::Reg && X == Out) {
      if (Op.NumInputs != 1 || X.TheArch != A || X.SSAVer != 0 || X.Size != 8 ||
          Out.Size != X.Size || X.RegOff != Out.RegOff ||
          llvm::any_of(Defs, [&](const Binding &D) {
            return D.Name.RegOff == X.RegOff;
          }))
        return {};
      if (X.RegOff == Args[0])
        RHS = High;
      else if (X.RegOff == Args[1])
        RHS = Low;
      else
        return {};
    } else {
      Entry = false;
      if (Out.Kind == MedVar::Reg && Out.RegOff != TRI.IntReturnReg)
        return {};
      auto Left = Read(X);
      if (!Left)
        return {};
      switch (Op.Opcode) {
      case NdOp::COPY:
        if (Op.NumInputs != 1 || X.Size != Out.Size)
          return {};
        RHS = Left;
        break;
      case NdOp::INT_ZEXT:
        if (Op.NumInputs != 1 || X.Size >= Out.Size)
          return {};
        RHS = C.mkZExt(Left, 8 * Out.Size);
        break;
      case NdOp::CONCAT: {
        auto Right = Read(Op.Inputs[1]);
        if (!Right)
          return {};
        RHS = C.mkConcat(Left, Right);
        break;
      }
      case NdOp::SUBBYTES: {
        const auto &Offset = Op.Inputs[1];
        if (Offset.Size != 4 || Offset.AddressOwnerVA != InvalidVA ||
            (Offset.Provenance != ConstantAddressProvenance::Unknown &&
             Offset.Provenance != ConstantAddressProvenance::Scalar))
          return {};
        RHS = C.mkExtract(Left, 8 * Offset.ConstVal, 8 * Out.Size);
        break;
      }
      default:
        return {};
      }
    }
    auto Name = C.mkFreshVar(8 * Out.Size);
    Equations.push_back(C.mkEq(Name, RHS));
    Steps.emplace_back(C.varId(Name), symbolic::SymEvalPlan(C, RHS));
    Defs.push_back({Out, Name});
  }
  return {};
}

void checkSlice(const Slice &S) {
  SCOPED_TRACE(testing::Message()
               << unsigned(S.Architecture) << ':' << S.HighBytes << ':'
               << S.LowBytes << ':' << S.Offset << ':' << S.Width << ':'
               << S.Redefine);
  const auto [Before, After] = MedPropagationTestAccess::capture(S);
  const auto Final =
      LowToMedConverter().convert(S.low(), S.Architecture, BinaryFormat::ELF);
  ASSERT_TRUE(verifyMedFunc(Before, "before propagation"));
  ASSERT_TRUE(verifyMedFunc(After, "after propagation"));
  ASSERT_TRUE(verifyMedFunc(Final, "full conversion"));

  // Pin the observed rewrite. An unchanged function would also be equivalent.
  const auto &Input = Before.Blocks.front().Ops;
  const auto &Output = After.Blocks.front().Ops;
  ASSERT_EQ(Input.size(), Output.size());
  const auto Join = llvm::find_if(
      Input, [](const MedOp &Op) { return Op.Opcode == NdOp::CONCAT; });
  ASSERT_NE(Join, Input.end());
  ASSERT_EQ(Input.end() - Join, S.Redefine ? 6 : 5);
  ASSERT_EQ(Join[1].Opcode, NdOp::COPY);
  ASSERT_EQ(Join[1].Inputs[0], Join->Output);
  if (S.Redefine) {
    ASSERT_EQ(Join[2].Opcode, NdOp::CONCAT);
    ASSERT_EQ(Join[2].Output.Id, Join->Output.Id);
    ASSERT_NE(Join[2].Output.SSAVer, Join->Output.SSAVer);
  }
  const auto At = Input.size() - 3;
  ASSERT_EQ(Input[At].Opcode, NdOp::SUBBYTES);
  ASSERT_EQ(Input[At].Inputs[0], Join[1].Output);
  const auto &Result = Output[At];
  if (S.Offset < S.LowBytes && S.Offset + S.Width > S.LowBytes) {
    EXPECT_EQ(Result.Opcode, NdOp::SUBBYTES);
    EXPECT_EQ(Result.Inputs[0], Join->Output);
    EXPECT_EQ(Result.Inputs[1], Input[At].Inputs[1]);
  } else {
    const auto Part = S.Offset < S.LowBytes ? S.LowBytes : S.HighBytes;
    EXPECT_EQ(Result.Opcode, S.Width == Part ? NdOp::COPY : NdOp::SUBBYTES);
    EXPECT_NE(Result.Inputs[0], Join->Output);
    EXPECT_NE(Result.Inputs[0], Join[1].Output);
  }

  ProjectionCheck Q;
  const auto Src = Q.encode(Before, S.Architecture);
  const auto Dst = Q.encode(After, S.Architecture);
  const auto End = Q.encode(Final, S.Architecture);
  ASSERT_TRUE(Src);
  ASSERT_TRUE(Dst);
  ASSERT_TRUE(End);
  ASSERT_NE(Src, Dst);
  BitVectorModel Witness;
  ASSERT_EQ(Q.check(Src, Dst, &Witness), Verdict::Equal) << Q.inputs(Witness);
  const auto Reference = Q.expected(S);
  ASSERT_EQ(Q.check(Src, Reference, &Witness), Verdict::Equal)
      << Q.inputs(Witness);
  ASSERT_EQ(Q.check(End, Reference, &Witness), Verdict::Equal)
      << Q.inputs(Witness);

  if (S.HighBytes != 1 || S.LowBytes != 1)
    return;
  unsigned Swapped = 0, Pairs = 0;
  for (unsigned H = 0; H < 256; ++H) {
    for (unsigned L = 0; L < 256; ++L) {
      const auto Values = Q.replay(H, L);
      const auto Expected = S.Offset ? H : L;
      for (auto V : {Src, Dst, End})
        ASSERT_EQ(Values[Q.C.varId(V)], Expected) << H << ':' << L;
      Swapped += Values[Q.C.varId(Dst)] != (S.Offset ? L : H);
      ++Pairs;
    }
  }
  EXPECT_EQ(Swapped, 256u * 255u);
  testing::Test::RecordProperty("pairs_at_" + std::to_string(S.Offset),
                                std::to_string(Pairs));
  testing::Test::RecordProperty("swapped_at_" + std::to_string(S.Offset),
                                std::to_string(Swapped));
}

TEST(MedProjection, ExhaustsBothByteSelections) {
  checkSlice({Arch::X64, 1, 1, 0, 1, true});
  checkSlice({Arch::X64, 1, 1, 1, 1, true});
}

TEST(MedProjection, ChecksFullWidthWordSlices) {
  unsigned Cases = 0, Crossing = 0;
  projection_test::forEachWordSlice([&](const Slice &S) {
    ++Cases;
    Crossing += S.Offset == 2 && S.Width == 4;
    checkSlice(S);
  });
  EXPECT_EQ(Cases, 42u);
  EXPECT_EQ(Crossing, 6u);
  RecordProperty("word_slices", std::to_string(Cases));
  RecordProperty("crossing", std::to_string(Crossing));
}

TEST(MedProjection, BoundaryIsTheWidthOfTheLowPart) {
  // Equal halves alone cannot detect using the high part's size as the
  // boundary. Check a whole part, an interior byte and a crossing read.
  checkSlice({Arch::X64, 4, 2, 2, 4, true});
  checkSlice({Arch::X64, 4, 2, 5, 1, true});
  checkSlice({Arch::X64, 2, 4, 3, 2, true});
}

TEST(MedProjection, ReplaysWrongHalfOffsetAndVersion) {
  enum Error { WrongHalf, WrongOffset, WrongVersion };
  for (auto Bug : {WrongHalf, WrongOffset, WrongVersion}) {
    SCOPED_TRACE(unsigned(Bug));
    Slice S{Arch::X64, 4, 4, 2, 2, true};
    if (Bug == WrongHalf)
      S = {Arch::X64, 1, 1, 0, 1, true};
    if (Bug == WrongVersion)
      S.Width = 4;
    auto [Before, After] = MedPropagationTestAccess::capture(S);
    auto &Ops = After.Blocks.front().Ops;
    ASSERT_GE(Ops.size(), 6u);
    const auto At = Ops.size() - 3;
    const auto &Join = Ops[At - 3];
    const auto &Later = Ops[At - 1];
    ASSERT_EQ(Join.Opcode, NdOp::CONCAT);
    ASSERT_EQ(Later.Opcode, NdOp::CONCAT);
    switch (Bug) {
    case WrongHalf:
      // COPY has already propagated to the widening operation.
      ASSERT_EQ(Ops[At + 1].Inputs[0], Join.Inputs[1]);
      Ops[At + 1].Inputs[0] = Join.Inputs[0];
      break;
    case WrongOffset:
      ASSERT_EQ(Ops[At].Opcode, NdOp::SUBBYTES);
      Ops[At].Inputs[1] = MedVar::makeConst(1, 4);
      break;
    case WrongVersion:
      ASSERT_EQ(Ops[At].Inputs[0], Join.Output);
      Ops[At].Inputs[0] = Later.Output;
      break;
    }
    // Well-formed, same-width mutations pass the structural verifier.
    ASSERT_TRUE(verifyMedFunc(After, "mutant"));
    ProjectionCheck Q;
    auto Src = Q.encode(Before, S.Architecture);
    auto Dst = Q.encode(After, S.Architecture);
    BitVectorModel Witness;
    ASSERT_EQ(Q.check(Src, Dst, &Witness), Verdict::Counterexample);
    const auto H = Witness.value(Q.C, Q.High);
    const auto L = Witness.value(Q.C, Q.Low);
    ASSERT_TRUE(H);
    ASSERT_TRUE(L);
    auto Values = Q.replay(H->getZExtValue(), L->getZExtValue());
    auto Original = Values[Q.C.varId(Src)];
    auto Mutant = Values[Q.C.varId(Dst)];
    auto Joined = H->trunc(8 * S.HighBytes).concat(L->trunc(8 * S.LowBytes));
    EXPECT_EQ(Original,
              Joined.extractBitsAsZExtValue(8 * S.Width, 8 * S.Offset));
    EXPECT_NE(Original, Mutant);
    const char *Name = Bug == WrongHalf     ? "wrong_half"
                       : Bug == WrongOffset ? "wrong_offset"
                                            : "wrong_version";
    RecordProperty(Name, Q.inputs(Witness) + " expected=0x" +
                             llvm::utohexstr(Original) + " observed=0x" +
                             llvm::utohexstr(Mutant));
  }
}

TEST(MedProjection, RejectsUnmodeledStateAndAmbiguousDefinitions) {
  const auto [Before, After] =
      MedPropagationTestAccess::capture({Arch::X64, 4, 4, 2, 2, true});
  unsigned Cases = 0;
  auto Reject = [&](const char *Name, auto Change) {
    SCOPED_TRACE(Name);
    ++Cases;
    auto Bad = After;
    Change(Bad);
    ProjectionCheck Q;
    const auto Good = Q.encode(Before, Arch::X64);
    ASSERT_TRUE(Good);
    const auto Invalid = Q.encode(Bad, Arch::X64);
    EXPECT_EQ(Q.check(Good, Invalid), Verdict::Unsupported);
    EXPECT_EQ(Q.check(Invalid, Good), Verdict::Unsupported);
  };
  Reject("display only", [](MedFunc &F) { F.AnalysisOnly = true; });
  Reject("incomplete lift", [](MedFunc &F) { F.CompleteLiftCoverage = false; });
  Reject("skipped SSA", [](MedFunc &F) { F.SkippedSSA = true; });
  Reject("pointer return", [](MedFunc &F) {
    F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  });
  Reject("void return", [](MedFunc &F) { F.ReturnsNoValue = true; });
  Reject("partial result", [](MedFunc &F) { F.DefinedReturnBytes = 1; });
  Reject("record result", [](MedFunc &F) {
    const auto &T = getTargetRegInfo(Arch::X64);
    F.MultiReturn = {{T.IntReturnReg, 8, false}, {T.IntReturnReg2, 8, false}};
  });
  Reject("float declaration",
         [](MedFunc &F) { F.DeclaredFloatReturnBytes = 8; });
  Reject("float result", [](MedFunc &F) { F.CallersReadFloatResult = true; });
  Reject("vector result", [](MedFunc &F) { F.ReturnsVectorRegister = true; });
  Reject("x87 result", [](MedFunc &F) { F.ExplicitX87ReturnValue = true; });
  Reject("x87 ABI", [](MedFunc &F) { F.FPReturnViaX87 = true; });
  Reject("stack arguments", [](MedFunc &F) { F.StackArgumentsOnly = true; });
  Reject("stack result",
         [](MedFunc &F) { F.GoStackResults.push_back({0, 8}); });
  Reject("result buffer", [](MedFunc &F) { F.GoStackResultBuffer = true; });
  Reject("truncated path",
         [](MedFunc &F) { F.TruncatedPathAddresses.insert(0x1004); });
  Reject("call clobber", [](MedFunc &F) { F.CallClobbers.emplace_back(); });
  Reject("PHI", [](MedFunc &F) { F.Blocks.front().Phis.emplace_back(); });
  Reject("successor", [](MedFunc &F) { F.Blocks.front().Succs.push_back(0); });
  Reject("no return", [](MedFunc &F) { F.Blocks.front().Ops.pop_back(); });
  Reject("duplicate definition", [](MedFunc &F) {
    // Same-width duplicate: the second join is unused, so no read or
    // inconsistent size would otherwise give this error away.
    auto &Ops = F.Blocks.front().Ops;
    Ops[Ops.size() - 4].Output = Ops[Ops.size() - 6].Output;
  });
  auto RejectOp = [&](const char *Name, auto Change) {
    Reject(Name, [&](MedFunc &F) {
      auto &Ops = F.Blocks.front().Ops;
      Change(Ops[Ops.size() - 3]);
    });
  };
  RejectOp("pointer operand", [](MedOp &Op) { Op.ExactPointerInputs = 1; });
  RejectOp("missing definition", [](MedOp &Op) { ++Op.Inputs[0].SSAVer; });
  RejectOp("unspecified",
           [](MedOp &Op) { Op.Inputs[0].Kind = MedVar::Unspecified; });
  RejectOp("changed width", [](MedOp &Op) { Op.Inputs[0].Size = 8; });
  RejectOp("out of bounds",
           [](MedOp &Op) { Op.Inputs[1] = MedVar::makeConst(3, 4); });
  RejectOp("dynamic offset", [](MedOp &Op) { Op.Inputs[1] = Op.Inputs[0]; });
  RejectOp("overflowing offset",
           [](MedOp &Op) { Op.Inputs[1] = MedVar::makeConst(UINT64_MAX, 4); });
  RejectOp("address offset", [](MedOp &Op) {
    Op.Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
  });
  RejectOp("missing offset", [](MedOp &Op) { Op.NumInputs = 1; });
  RejectOp("call", [](MedOp &Op) { Op.Opcode = NdOp::CALL; });
  RejectOp("load", [](MedOp &Op) { Op.Opcode = NdOp::LOAD; });
  RejectOp("observed effect", [](MedOp &Op) { Op.SourceObserved = true; });
  RejectOp("ordering",
           [](MedOp &Op) { Op.MemoryOrdering = NdMemoryOrdering::Acquire; });
  RecordProperty("unsupported_shapes", std::to_string(Cases));
}

TEST(MedProjection, LosingDefinedInputsIsNotEquality) {
  SymContext C;
  const auto X = C.mkVar("x", 8);
  const auto Zero = C.mkZero(8);
  const auto Nonzero = C.mkNe(X, Zero);
  const Observation One{C.mkOne(8), C.mkTrue()};
  const Observation Division{C.mkUDiv(X, X), Nonzero};
  EXPECT_EQ(compare(C, Nonzero, One, Division), Verdict::Equal);
  for (bool Reverse : {false, true}) {
    BitVectorModel Witness;
    EXPECT_EQ(compare(C, C.mkTrue(), Reverse ? Division : One,
                      Reverse ? One : Division, &Witness),
              Verdict::Counterexample);
    const auto Input = Witness.value(C, X);
    ASSERT_TRUE(Input);
    EXPECT_TRUE(Input->isZero());
  }
  // An architecturally visible fault is defined, with a distinct observation:
  // (fault, payload). Keep the payload equal so only the tag distinguishes it.
  const Observation Faulting{
      C.mkConcat(C.mkNot(Nonzero), C.mkIte(Nonzero, Division.Value, One.Value)),
      C.mkTrue()};
  const Observation Normal{C.mkOne(9), C.mkTrue()};
  BitVectorModel Witness;
  EXPECT_EQ(compare(C, C.mkTrue(), Faulting, Normal, &Witness),
            Verdict::Counterexample);
  const auto Input = Witness.value(C, X);
  ASSERT_TRUE(Input);
  EXPECT_TRUE(Input->isZero());
}

TEST(MedProjection, EmptyEntryOrUnansweredQueryIsNotEvidence) {
  SymContext C;
  const Observation X{C.mkVar("x", 32), C.mkTrue()};
  const Observation Y{C.mkVar("y", 32), C.mkTrue()};
  EXPECT_EQ(compare(C, C.mkFalse(), X, X), Verdict::Infeasible);
  EXPECT_EQ(compare(C, C.mkTrue(), X, {C.mkOne(8), C.mkTrue()}),
            Verdict::Unsupported);
  // Entry is feasible but there is no budget for the mismatch circuit.
  auto Limited = SolverOptions::sourceView();
  Limited.Blast.MaxGates = 1;
  ASSERT_EQ(solver::checkSat(C, C.mkTrue(), nullptr, Limited), SatResult::Sat);
  EXPECT_EQ(compare(C, C.mkTrue(), X, Y, nullptr, Limited), Verdict::Unknown);

  using Clock = std::chrono::steady_clock;
  auto Deadline = Clock::time_point::min();
  auto Expired = SolverOptions::sourceView();
  Expired.Sat.InterruptContext = &Deadline;
  Expired.Sat.Interrupt = [](void *P) {
    return Clock::now() >= *static_cast<const Clock::time_point *>(P);
  };
  EXPECT_EQ(compare(C, C.mkNe(X.Value, Y.Value), X, X, nullptr, Expired),
            Verdict::Timeout);
}

} // namespace
